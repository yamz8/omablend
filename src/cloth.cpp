#include <algorithm>
#include <cstdint>
#include <map>
#include <set>

#include "parallel.h"
#include "physics.h"
#include "physicsparts.h"

// Cloth (see physics.h).

namespace physics {

namespace {

struct Thread {
    int a, b;
    double length, loose; // How much it gives: 0 is as stiff as can be.
    double give = 0;      // One over how freely its ends move, with that; 0 for one that can't.
};

// Two triangles that meet at an edge: how far from flat they are is a sum of
// their four corners, each so many times (Bergou and others, "A Quadratic Bending
// Model for Inextensible Surfaces", 2006).
struct Fold {
    int point[4];
    double part[4];
    double flat, loose, give;
};

// Something of the cloth that may touch something of a surface before long: a
// point a triangle, a thread an edge, or a triangle a corner.
struct Close {
    enum Kind : std::uint8_t { PointOnFace, ThreadOnEdge, FaceOnCorner } kind;
    int own;
    Vec other[3]; // The triangle, the edge with one of its sides' normals, or the corner.
    Vec way;      // Of a triangle, its normal on the side the cloth is on; else outward, or none.
    int face;     // The triangle's number.
    double sign;  // Whether it is right over it, so that it can go through: 0 when it isn't.
};

struct Both {
    int a, b;
    double apart;
};

// A point can't be farther from one that is pinned than the cloth between them
// is long. What hangs from a few points would stretch without this, as each
// thread hears of the pull only from the next.
struct Tether {
    int pin, point;
    double most;
};

struct Edge {
    Vec from, to, out, side; // Outward, and the normal of one of its two sides.
    // Whether a way from it leads into what it is the edge of.
    static bool inward(const Vec &d, const Vec &out, const Vec &side) {
        return dot(out, out) > 0 && dot(d, side) < 0 && dot(d, out * (2 * dot(out, side)) - side) < 0;
    }
};

// Where two lines come nearest, as parts of each.
void nearestParts(const Vec &p, const Vec &q, const Vec &a, const Vec &b, double *s, double *t) {
    const Vec d = q - p, e = b - a, r = p - a;
    const double dd = dot(d, d), ee = dot(e, e), f = dot(e, r), c = dot(d, r), de = dot(d, e), across = dd * ee - de * de;
    *s = across > 1e-12 * dd * ee ? std::clamp((de * f - c * ee) / across, 0.0, 1.0) : 0.5;
    *t = ee > 0 ? (de * *s + f) / ee : 0;
    if (*t < 0 || *t > 1) {
        *t = std::clamp(*t, 0.0, 1.0);
        *s = dd > 0 ? std::clamp((de * *t - c) / dd, 0.0, 1.0) : 0;
    }
}

bool goesThrough(const Vec &p, const Vec &q, const Vec &a, const Vec &b, const Vec &c) {
    const Vec n = cross(b - a, c - a);
    const double dp = dot(p - a, n), dq = dot(q - a, n);
    if ((dp > 0) == (dq > 0) || dp == dq)
        return false;
    const Vec at = p + (q - p) * (dp / (dp - dq));
    return dot(cross(b - a, at - a), n) > 0 && dot(cross(c - b, at - b), n) > 0 && dot(cross(a - c, at - c), n) > 0;
}

class Draping {
public:
    Draping(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity);
    Settled settle(double seconds);

private:
    void tie();
    void lookAround(double atLeast = 0);
    void step(double h);
    void push(const int *points, const double *parts, int count, const Vec &way, double by);
    void keepOut(const Close &close);
    int throughSurfaces() const;
    int throughItself() const;

    const Cloth &m_cloth;
    Vec m_gravity;
    std::vector<Vec> x, before, v;
    std::vector<double> light; // One over the mass; 0 for a pinned point.
    std::vector<Thread> threads;
    std::vector<Fold> folds;
    std::vector<std::array<int, 2>> own; // Every edge of its triangles, once.
    std::vector<std::vector<int>> facesOf;
    double spacing = 0, reach = 0, apart = 0;
    double shallow = 0; // What is no deeper than this in something came in there.

    std::vector<Triangle> surface;
    std::vector<bool> shut;
    Tree faceTree, edgeTree;
    std::vector<Edge> edges;
    struct Tip { Vec at, out; };
    std::vector<Tip> tips;

    std::vector<Close> close;
    std::vector<Both> both;
    double room = 0, used = 0;
    std::vector<Tether> tethers;
    bool looked = false;
};

Draping::Draping(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity) : m_cloth(cloth), m_gravity(gravity) {
    x = before = cloth.points;
    const size_t count = x.size();
    v.resize(count);
    std::vector<double> mass(count);
    facesOf.resize(count);
    std::map<std::pair<int, int>, std::pair<int, int>> sides; // An edge: a triangle and its corner across.
    const double bending = 1e-6 * std::pow(10.0, 4 * std::clamp(cloth.stiffness, 0.0, 1.0));
    for (size_t f = 0; f < cloth.triangles.size(); ++f) {
        const auto &t = cloth.triangles[f];
        const Vec a = x[size_t(t[0])], b = x[size_t(t[1])], c = x[size_t(t[2])];
        const double area = length(cross(b - a, c - a)) / 2;
        for (int i = 0; i < 3; ++i) {
            mass[size_t(t[size_t(i)])] += area * cloth.weight / 3;
            facesOf[size_t(t[size_t(i)])].push_back(int(f));
            const int p = t[size_t(i)], q = t[size_t((i + 1) % 3)], r = t[size_t((i + 2) % 3)];
            const auto [found, fresh] = sides.insert({{std::min(p, q), std::max(p, q)}, {r, int(f)}});
            if (fresh) {
                own.push_back({p, q});
                continue;
            }
            // The cotangents of the angles at the edge's ends.
            const int s = found->second.first;
            const auto cot = [&](int at, int to, int other) {
                const Vec d = x[size_t(to)] - x[size_t(at)], e = x[size_t(other)] - x[size_t(at)];
                return dot(d, e) / std::max(length(cross(d, e)), 1e-12 * (dot(d, d) + dot(e, e)) + 1e-300);
            };
            Fold fold;
            const int points[4] = {p, q, r, s};
            std::copy(points, points + 4, fold.point);
            const double c1 = cot(p, q, r), c2 = cot(p, q, s), c3 = cot(q, p, r), c4 = cot(q, p, s);
            const double parts[4] = {c3 + c4, c1 + c2, -c1 - c3, -c2 - c4};
            std::copy(parts, parts + 4, fold.part);
            Vec bent;
            for (int k = 0; k < 4; ++k)
                bent += x[size_t(points[k])] * parts[k];
            const Vec sp = x[size_t(q)] - x[size_t(p)], sr = x[size_t(s)] - x[size_t(p)];
            const double other = length(cross(sp, sr)) / 2;
            fold.flat = length(bent) > 1e-4 * length(b - a) ? length(bent) : 0;
            fold.loose = (area + other) / (3 * bending);
            folds.push_back(fold);
        }
    }
    for (size_t i = 0; i < count; ++i)
        light.push_back(mass[i] > 0 ? 1 / mass[i] : 0);
    for (int p : cloth.pinned)
        light[size_t(p)] = 0;
    double all = 0;
    for (const auto &t : cloth.threads) {
        const double l = length(x[size_t(t[0])] - x[size_t(t[1])]);
        threads.push_back({t[0], t[1], l, 0, 0});
        all += l;
    }
    spacing = threads.empty() ? 1 : all / double(threads.size());
    for (const auto &t : cloth.slants)
        threads.push_back({t[0], t[1], length(x[size_t(t[0])] - x[size_t(t[1])]), 0.01, 0});
    tie();
    shallow = 0.2 * spacing;
    reach = cloth.thickness / 2;
    // Its points as balls that none of the others fits between.
    apart = std::max(cloth.thickness, 0.75 * spacing);

    for (const std::vector<Vec> &one : surfaces) {
        bool closed = false;
        const int first = int(surface.size());
        std::map<int, std::pair<Vec, std::pair<Vec, int>>> corners;
        for (Triangle t : trianglesOf(one, &closed)) {
            for (int &n : t.next)
                n = n < 0 ? n : n + first;
            for (int c = 0; c < 3; ++c) {
                auto &corner = corners[t.point[c]];
                corner.first = t.corner[c];
                corner.second.first += t.normal;
                ++corner.second.second;
            }
            surface.push_back(t);
            shut.push_back(closed);
        }
        // Edges and corners that a cloth's own points could straddle.
        for (size_t i = size_t(first); i < surface.size(); ++i)
            for (int e = 0; e < 3; ++e) {
                const Triangle &t = surface[i];
                if (t.next[e] < 0 || (t.next[e] > int(i) && t.bend[e] < 0.966))
                    edges.push_back({t.corner[e], t.corner[(e + 1) % 3], closed ? unit(t.normal + surface[size_t(t.next[e])].normal, t.normal) : Vec{}, t.normal});
            }
        for (const auto &corner : corners)
            if (const auto &[sum, number] = corner.second.second; length(sum) < 0.9 * number || !closed)
                tips.push_back({corner.second.first, closed ? unit(sum) : Vec{}});
    }
    std::vector<Box> boxes;
    for (const Triangle &t : surface) {
        Box box;
        for (const Vec &c : t.corner)
            box.add(c);
        boxes.push_back(box);
    }
    faceTree.build(boxes);
    boxes.clear();
    for (const Edge &e : edges) {
        Box box;
        box.add(e.from), box.add(e.to);
        boxes.push_back(box);
    }
    edgeTree.build(boxes);
}

void Draping::tie() {
    if (m_cloth.pinned.empty())
        return;
    std::vector<std::vector<std::pair<int, double>>> beside(x.size());
    for (const Thread &t : threads) {
        beside[size_t(t.a)].push_back({t.b, t.length});
        beside[size_t(t.b)].push_back({t.a, t.length});
    }
    // From a few pins of many, spread over them.
    const size_t step = m_cloth.pinned.size() / 12 + 1;
    for (size_t i = 0; i < m_cloth.pinned.size(); i += step) {
        const int pin = m_cloth.pinned[i];
        std::vector<double> way(x.size(), 1e300);
        std::set<std::pair<double, int>> open{{0, pin}};
        way[size_t(pin)] = 0;
        while (!open.empty()) {
            const auto [far, p] = *open.begin();
            open.erase(open.begin());
            for (const auto &[q, l] : beside[size_t(p)])
                if (far + l < way[size_t(q)]) {
                    open.erase({way[size_t(q)], q});
                    way[size_t(q)] = far + l;
                    open.insert({far + l, q});
                }
        }
        // Along threads and slants it is up to 8 % farther than straight across.
        for (size_t p = 0; p < x.size(); ++p)
            if (light[p] > 0 && way[p] < 1e299)
                tethers.push_back({pin, int(p), std::max(length(x[p] - x[size_t(pin)]), 0.924 * way[p])});
    }
}

// Finds what may touch before the points have used up the room given them. Until then only
// those pairs are looked at.
void Draping::lookAround(double atLeast) {
    double fastest = 0;
    for (const Vec &one : v)
        fastest = std::max(fastest, dot(one, one));
    room = std::max({0.3 * spacing, std::sqrt(fastest) / 120, atLeast});
    used = 0;
    // For how long that will do.
    const double lasts = fastest > 0 ? std::min(room / std::sqrt(fastest), 0.05) : 0.05;
    const double near = reach + 2 * room;
    std::vector<Close> onFaces;
    onFaces.swap(close);
    onFaces.erase(std::find_if(onFaces.begin(), onFaces.end(), [](const Close &one) { return one.kind != Close::PointOnFace; }), onFaces.end());
    std::vector<std::vector<Close>> found{size_t(mostRuns())};
    std::vector<std::vector<Both>> pairs{size_t(mostRuns())};
    // The points in cells as wide as two can be apart and still meet.
    const double cell = apart + 2 * room;
    const auto cellOf = [&](const Vec &p, int dx, int dy, int dz) {
        const auto part = [&](double c, int d) { return std::uint64_t(std::int64_t(std::floor(c / cell)) + d + (1 << 20)) & 0x1fffff; };
        return part(p.x, dx) << 42 | part(p.y, dy) << 21 | part(p.z, dz);
    };
    std::vector<std::pair<std::uint64_t, int>> cells;
    for (size_t i = 0; i < x.size(); ++i)
        cells.push_back({cellOf(x[i], 0, 0, 0), int(i)});
    std::sort(cells.begin(), cells.end());
    const std::vector<Vec> &rest = m_cloth.points;
    inRuns(qsizetype(x.size()), 500, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<int> triangles;
        for (qsizetype i = begin; i < end; ++i) {
            const Vec p = x[size_t(i)];
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy) {
                    // Cells that follow each other along z lie together in the list, but where the numbers wrap.
                    const std::uint64_t from = cellOf(p, dx, dy, -1), to = cellOf(p, dx, dy, 1);
                    for (auto it = std::lower_bound(cells.begin(), cells.end(), std::make_pair(from, -1)); it != cells.end() && it->first <= to; ++it) {
                        const int j = it->second;
                        if (j <= int(i) || (light[size_t(i)] == 0 && light[size_t(j)] == 0))
                            continue;
                        const Vec d = x[size_t(j)] - p;
                        if (dot(d, d) > cell * cell)
                            continue;
                        const double least = std::min(apart, length(rest[size_t(j)] - rest[size_t(i)]));
                        // Most fall side by side, and won't meet however far they fall.
                        if (length(d) - least > 2 * lasts * length(v[size_t(j)] - v[size_t(i)]) + 0.6 * spacing)
                            continue;
                        pairs[size_t(run)].push_back({int(i), j, least});
                    }
                }
            if (light[size_t(i)] == 0)
                continue;
            Box box;
            box.add(p);
            box.grow(near);
            triangles.clear();
            faceTree.near(box, [&](int t) { triangles.push_back(t); });
            if (triangles.empty())
                continue;
            std::sort(triangles.begin(), triangles.end());
            // Whether it is inside, by the triangle it is nearest to.
            struct Seen { int t; Vec on; double far, side; bool over; };
            std::vector<Seen> seen;
            int nearest = -1;
            for (int t : triangles) {
                const Triangle &one = surface[size_t(t)];
                double w[3];
                const Vec on = nearestOn(p, one.corner[0], one.corner[1], one.corner[2], w), d = p - on;
                const double far = length(d);
                if (far > near)
                    continue;
                seen.push_back({t, on, far, dot(d, one.normal), w[0] > 1e-9 && w[1] > 1e-9 && w[2] > 1e-9});
                // Of two as near, the one it is most in front of or behind.
                const Seen &now = seen.back();
                if (nearest < 0 || far < seen[size_t(nearest)].far - 1e-9 * spacing
                    || (far < seen[size_t(nearest)].far + 1e-9 * spacing && std::abs(now.side) > std::abs(seen[size_t(nearest)].side)))
                    nearest = int(seen.size()) - 1;
            }
            if (nearest < 0)
                continue;
            const Seen first = seen[size_t(nearest)];
            const bool inside = shut[size_t(first.t)] && first.side < 0;
            for (const Seen &one : seen) {
                const Triangle &t = surface[size_t(one.t)];
                if (inside && one.t != first.t)
                    continue;
                double side = inside || one.side >= 0 ? 1 : -1;
                // What has no inside is come through by a hair now and then: it stays on the side it was on.
                if (!shut[size_t(one.t)] && one.far < shallow) {
                    const auto had = std::lower_bound(onFaces.begin(), onFaces.end(), std::make_pair(int(i), one.t), [](const Close &c, const std::pair<int, int> &key) {
                        return std::make_pair(c.own, c.face) < key;
                    });
                    if (had != onFaces.end() && had->own == int(i) && had->face == one.t)
                        side = dot(had->way, t.normal) > 0 ? 1 : -1;
                }
                found[size_t(run)].push_back({Close::PointOnFace, int(i), {t.corner[0], t.corner[1], t.corner[2]}, t.normal * side, one.t, one.over || inside ? 1.0 : 0.0});
            }
        }
    });
    both.clear();
    const auto collect = [&] {
        for (auto &some : found)
            close.insert(close.end(), some.begin(), some.end()), some.clear();
    };
    collect();
    for (const auto &some : pairs)
        both.insert(both.end(), some.begin(), some.end());
    if (!edges.empty())
        inRuns(qsizetype(own.size()), 1000, [&](qsizetype begin, qsizetype end, int run) {
            std::vector<int> some;
            for (qsizetype i = begin; i < end; ++i) {
                const Vec p = x[size_t(own[size_t(i)][0])], q = x[size_t(own[size_t(i)][1])];
                Box box;
                box.add(p), box.add(q);
                box.grow(near);
                some.clear();
                edgeTree.near(box, [&](int e) { some.push_back(e); });
                std::sort(some.begin(), some.end());
                for (int e : some) {
                    const Edge &edge = edges[size_t(e)];
                    double s, t;
                    nearestParts(p, q, edge.from, edge.to, &s, &t);
                    const Vec d = p + (q - p) * s - edge.from - (edge.to - edge.from) * t;
                    if (length(d) > near)
                        continue;
                    // Where they cross, the way between them is square to both.
                    double side = 0;
                    if (s > 0 && s < 1 && t > 0 && t < 1) {
                        const bool in = length(d) < shallow && Edge::inward(d, edge.out, edge.side);
                        side = dot(cross(q - p, edge.to - edge.from), in ? edge.out : d) >= 0 ? 1 : -1;
                    }
                    found[size_t(run)].push_back({Close::ThreadOnEdge, int(i), {edge.from, edge.to, edge.side}, edge.out, -1, side});
                }
            }
        });
    collect();
    // A corner is near the triangles round the points near it.
    std::vector<int> some;
    for (const Tip &tip : tips) {
        some.clear();
        const double far = near + 1.5 * spacing;
        const int cellsOut = int(std::ceil(far / cell));
        for (int dx = -cellsOut; dx <= cellsOut; ++dx)
            for (int dy = -cellsOut; dy <= cellsOut; ++dy) {
                const std::uint64_t from = cellOf(tip.at, dx, dy, -cellsOut), to = cellOf(tip.at, dx, dy, cellsOut);
                for (auto it = std::lower_bound(cells.begin(), cells.end(), std::make_pair(from, -1)); it != cells.end() && it->first <= to; ++it)
                    some.insert(some.end(), facesOf[size_t(it->second)].begin(), facesOf[size_t(it->second)].end());
            }
        std::sort(some.begin(), some.end());
        some.erase(std::unique(some.begin(), some.end()), some.end());
        for (int f : some) {
            const auto &t = m_cloth.triangles[size_t(f)];
            double w[3];
            const Vec d = nearestOn(tip.at, x[size_t(t[0])], x[size_t(t[1])], x[size_t(t[2])], w) - tip.at;
            if (length(d) > near)
                continue;
            const Vec a = x[size_t(t[0])];
            const bool in = length(d) < shallow && dot(d, tip.out) < -0.6 * length(d);
            const double side = dot(cross(x[size_t(t[1])] - a, x[size_t(t[2])] - a), in ? tip.out : d) >= 0 ? 1 : -1;
            close.push_back({Close::FaceOnCorner, f, {tip.at, {}, {}}, tip.out, -1, w[0] > 0 && w[1] > 0 && w[2] > 0 ? side : 0});
        }
    }
}

// Moves a place between points, and holds it back from sliding as far as it is
// pressed.
void Draping::push(const int *points, const double *parts, int count, const Vec &way, double by) {
    double whole = 0;
    Vec slid;
    for (int i = 0; i < count; ++i) {
        const size_t p = size_t(points[i]);
        whole += parts[i] * parts[i] * light[p];
        slid += (x[p] - before[p]) * parts[i];
    }
    if (whole <= 0)
        return;
    const double came = std::max(0.0, -dot(slid, way));
    slid -= way * dot(slid, way);
    const double far = length(slid), most = m_cloth.friction * by;
    const Vec move = way * by - slid * (far > most ? most / far : 1);
    // What it was in already it comes out of without gaining speed.
    const Vec still = way * std::max(0.0, by - came);
    for (int i = 0; i < count; ++i) {
        const double part = parts[i] * light[size_t(points[i])] / whole;
        x[size_t(points[i])] += move * part;
        before[size_t(points[i])] += still * part;
    }
}

void Draping::keepOut(const Close &one) {
    int points[3];
    double parts[3];
    int count = 0;
    Vec d, way = one.way;
    bool over = one.sign != 0;
    if (one.kind == Close::PointOnFace) {
        points[count] = one.own, parts[count++] = 1;
        const Vec p = x[size_t(one.own)];
        double w[3];
        d = p - nearestOn(p, one.other[0], one.other[1], one.other[2], w);
        over = over && w[0] > 0 && w[1] > 0 && w[2] > 0;
        // Beside it and behind: the triangle it is over sees to it, and this one
        // would push it on through.
        if (!over && dot(d, way) < 0)
            return;
    } else {
        Vec square;
        if (one.kind == Close::ThreadOnEdge) {
            const auto &edge = own[size_t(one.own)];
            const Vec p = x[size_t(edge[0])], q = x[size_t(edge[1])], along = one.other[1] - one.other[0];
            double s, t;
            nearestParts(p, q, one.other[0], one.other[1], &s, &t);
            // At its ends its points see to it.
            if (s <= 0 || s >= 1 || t <= 0 || t >= 1)
                return;
            points[0] = edge[0], points[1] = edge[1], parts[0] = 1 - s, parts[1] = s, count = 2;
            d = p + (q - p) * s - one.other[0] - along * t;
            // Two that run side by side don't cross, whichever way they are off.
            square = cross(q - p, along);
            square = square * (1 / std::max(length(square), 1e-300)) * (length(square) > 0.3 * length(q - p) * length(along) ? 1 : 0);
        } else {
            const auto &t = m_cloth.triangles[size_t(one.own)];
            const Vec a = x[size_t(t[0])], b = x[size_t(t[1])], c = x[size_t(t[2])];
            d = nearestOn(one.other[0], a, b, c, parts) - one.other[0];
            if (parts[0] <= 0 || parts[1] <= 0 || parts[2] <= 0)
                return;
            std::copy(t.begin(), t.end(), points), count = 3;
            square = unit(cross(b - a, c - a), {});
        }
        // To the side it was on when last looked for; or, where it has come over it
        // since, outward.
        if (one.sign != 0) {
            way = square * one.sign;
        } else if (length(d) < shallow && (one.kind == Close::ThreadOnEdge ? Edge::inward(d, one.way, one.other[2]) : dot(d, one.way) < -0.6 * length(d))) {
            way = square * (dot(square, one.way) >= 0 ? 1.0 : -1.0);
        } else {
            way = {};
        }
        over = dot(way, way) > 0;
    }
    const double far = length(d);
    if (over && dot(d, way) < 0) {
        if (far < spacing)
            push(points, parts, count, way, reach - dot(d, way));
    } else if (far < reach) {
        push(points, parts, count, unit(d, way), reach - far);
    }
}

void Draping::step(double h) {
    if (!looked || used > room)
        lookAround();
    looked = true;
    const double slow = std::exp(-1.0 * h);
    double most = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        before[i] = x[i];
        if (light[i] <= 0)
            continue;
        v[i] = (v[i] + m_gravity * h) * slow;
        x[i] += v[i] * h;
    }
    const auto hold = [&](const Thread &t) {
        Vec &a = x[size_t(t.a)], &b = x[size_t(t.b)];
        const Vec d = b - a;
        const double l = std::max(length(d), 1e-300);
        const Vec by = d * ((1 - t.length / l) * t.give);
        a += by * light[size_t(t.a)], b -= by * light[size_t(t.b)];
    };
    for (const Tether &t : tethers) {
        const Vec d = x[size_t(t.point)] - x[size_t(t.pin)];
        if (const double l = length(d); l > t.most)
            x[size_t(t.point)] -= d * ((l - t.most) / l);
    }
    // To and fro, so that a pull goes as far both ways, the slants once. The same every step:
    // one way in each step by turns would leave it trembling.
    for (const Thread &t : threads)
        hold(t);
    for (size_t i = m_cloth.threads.size(); i-- > 0;)
        hold(threads[i]);
    for (const Fold &fold : folds) {
        Vec &a = x[size_t(fold.point[0])], &b = x[size_t(fold.point[1])], &c = x[size_t(fold.point[2])], &d = x[size_t(fold.point[3])];
        const Vec bent = a * fold.part[0] + b * fold.part[1] + c * fold.part[2] + d * fold.part[3];
        // One that was flat needs no root.
        const Vec by = bent * (fold.flat > 0 ? (1 - fold.flat / std::max(length(bent), 1e-300)) * fold.give : fold.give);
        for (int k = 0; k < 4; ++k)
            x[size_t(fold.point[k])] -= by * (fold.part[k] * light[size_t(fold.point[k])]);
    }
    for (const Both &two : both) {
        Vec &a = x[size_t(two.a)], &b = x[size_t(two.b)];
        const Vec d = b - a;
        const double dd = dot(d, d);
        if (dd >= two.apart * two.apart || dd <= 0)
            continue;
        const double wa = light[size_t(two.a)], wb = light[size_t(two.b)], l = std::sqrt(dd);
        if (wa + wb <= 0)
            continue;
        Vec by = d * ((two.apart - l) / (l * (wa + wb)));
        // They rub: what they slide past each other is taken back in part.
        const Vec slid = (b - before[size_t(two.b)]) - (a - before[size_t(two.a)]);
        const double came = -dot(slid, d) / l;
        const Vec along = slid - d * (dot(slid, d) / dd);
        const Vec still = d * (std::max(0.0, two.apart - l - std::max(came, 0.0)) / (l * (wa + wb)));
        before[size_t(two.a)] -= still * wa, before[size_t(two.b)] += still * wb;
        by -= along * (0.5 * m_cloth.friction / (wa + wb));
        a -= by * wa, b += by * wb;
    }
    for (size_t i = 0; i < x.size(); ++i) {
        const Vec moved = x[i] - before[i];
        most = std::max(most, dot(moved, moved));
    }
    // A corner that whips round goes farther than it was given room for: what it may
    // have gone through is looked for from where it was.
    if (most = std::sqrt(most); used + most > 1.8 * room) {
        x.swap(before);
        lookAround(1.2 * most);
        x.swap(before);
    }
    for (const Close &one : close)
        keepOut(one);
    most = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        const Vec moved = x[i] - before[i];
        v[i] = moved * (1 / h);
        most = std::max(most, dot(moved, moved));
    }
    used += std::sqrt(most);
}

int Draping::throughSurfaces() const {
    int count = 0;
    std::vector<int> some;
    for (const auto &edge : own) {
        const Vec p = x[size_t(edge[0])], q = x[size_t(edge[1])];
        Box box;
        box.add(p), box.add(q);
        bool through = false;
        faceTree.near(box, [&](int t) {
            const Triangle &one = surface[size_t(t)];
            through = through || goesThrough(p, q, one.corner[0], one.corner[1], one.corner[2]);
        });
        count += through;
    }
    // And the surfaces' edges through the cloth between its threads.
    std::vector<Box> boxes;
    for (const auto &t : m_cloth.triangles) {
        Box box;
        for (int p : t)
            box.add(x[size_t(p)]);
        boxes.push_back(box);
    }
    Tree tree;
    tree.build(boxes);
    for (const Edge &edge : edges) {
        Box box;
        box.add(edge.from), box.add(edge.to);
        tree.near(box, [&](int f) {
            const auto &t = m_cloth.triangles[size_t(f)];
            count += goesThrough(edge.from, edge.to, x[size_t(t[0])], x[size_t(t[1])], x[size_t(t[2])]);
        });
    }
    return count;
}

int Draping::throughItself() const {
    std::vector<Box> boxes;
    for (const auto &t : m_cloth.triangles) {
        Box box;
        for (int p : t)
            box.add(x[size_t(p)]);
        boxes.push_back(box);
    }
    Tree tree;
    tree.build(boxes);
    int count = 0;
    for (const auto &edge : own) {
        const Vec p = x[size_t(edge[0])], q = x[size_t(edge[1])];
        Box box;
        box.add(p), box.add(q);
        bool through = false;
        tree.near(box, [&](int f) {
            const auto &t = m_cloth.triangles[size_t(f)];
            if (std::find(t.begin(), t.end(), edge[0]) == t.end() && std::find(t.begin(), t.end(), edge[1]) == t.end())
                through = through || goesThrough(p, q, x[size_t(t[0])], x[size_t(t[1])], x[size_t(t[2])]);
        });
        count += through;
    }
    return count;
}

Settled Draping::settle(double seconds) {
    constexpr double rate = 480;
    for (Thread &t : threads)
        if (const double w = light[size_t(t.a)] + light[size_t(t.b)]; w > 0)
            t.give = 1 / (w + t.loose * rate * rate);
    for (Fold &fold : folds) {
        double w = 0;
        for (int k = 0; k < 4; ++k)
            w += fold.part[k] * fold.part[k] * light[size_t(fold.point[k])];
        fold.give = w > 0 ? 1 / (w + fold.loose * rate * rate) : 0;
    }
    Settled done;
    const double slow = 0.05 * std::sqrt(length(m_gravity) * spacing);
    double calm = 0;
    for (int i = 0; i < int(seconds * rate) && !done.rests; ++i) {
        step(1 / rate);
        done.seconds = (i + 1) / rate;
        double sum = 0;
        for (const Vec &one : v)
            sum += dot(one, one);
        done.fastest = std::sqrt(sum / double(std::max<size_t>(v.size(), 1)));
        calm = done.fastest < slow ? calm + 1 / rate : 0;
        done.rests = calm >= 0.3;
    }
    std::vector<double> longer;
    for (size_t i = 0; i < m_cloth.threads.size(); ++i)
        if (const Thread &t = threads[i]; t.length > 0)
            longer.push_back(length(x[size_t(t.a)] - x[size_t(t.b)]) / t.length - 1);
    if (!longer.empty()) {
        const auto most = longer.begin() + std::ptrdiff_t((longer.size() - 1) * 99 / 100);
        std::nth_element(longer.begin(), most, longer.end());
        done.stretched = std::max(*most, 0.0);
    }
    done.through = throughSurfaces();
    done.crossed = throughItself();
    done.points = x;
    return done;
}

} // namespace

Settled settle(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity, double seconds) {
    if (cloth.points.empty())
        return {};
    return Draping(cloth, surfaces, gravity).settle(seconds);
}

} // namespace physics
