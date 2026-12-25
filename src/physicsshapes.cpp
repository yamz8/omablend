#include "physicsparts.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <tuple>

// The shapes: their hulls and weights, and where two of them touch.

namespace physics {

Quat unit(const Quat &q) {
    const double l = std::sqrt(q.w * q.w + q.x * q.x + q.y * q.y + q.z * q.z);
    return l > 0 ? Quat{q.w / l, q.x / l, q.y / l, q.z / l} : Quat{};
}

Quat turnBy(const Vec &turn) {
    const double angle = length(turn);
    // sin(x / 2) / x, which for the smallest turns is their half.
    const double part = angle < 1e-6 ? 0.5 : std::sin(angle / 2) / angle;
    return unit(Quat{std::cos(angle / 2), turn.x * part, turn.y * part, turn.z * part});
}

Mat matrix(const Quat &q) {
    Mat m;
    m.row[0] = {1 - 2 * (q.y * q.y + q.z * q.z), 2 * (q.x * q.y - q.w * q.z), 2 * (q.x * q.z + q.w * q.y)};
    m.row[1] = {2 * (q.x * q.y + q.w * q.z), 1 - 2 * (q.x * q.x + q.z * q.z), 2 * (q.y * q.z - q.w * q.x)};
    m.row[2] = {2 * (q.x * q.z - q.w * q.y), 2 * (q.y * q.z + q.w * q.x), 1 - 2 * (q.x * q.x + q.y * q.y)};
    return m;
}

void Box::add(const Vec &p) {
    low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
    high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
}

void Box::add(const Box &b) { add(b.low), add(b.high); }

void Box::grow(double by) { low -= {by, by, by}, high += {by, by, by}; }

bool Box::meets(const Box &b) const {
    return low.x <= b.high.x && b.low.x <= high.x && low.y <= b.high.y && b.low.y <= high.y && low.z <= b.high.z && b.low.z <= high.z;
}

void Tree::build(const std::vector<Box> &boxes) {
    m_boxes = boxes;
    m_order.resize(boxes.size());
    std::iota(m_order.begin(), m_order.end(), 0);
    m_nodes.clear();
    if (boxes.empty())
        return;
    const auto split = [&](const auto &self, int first, int count) -> int {
        const int at = int(m_nodes.size());
        m_nodes.push_back({});
        Box all, middles;
        for (int i = first; i < first + count; ++i) {
            const Box &one = m_boxes[size_t(m_order[size_t(i)])];
            all.add(one);
            middles.add((one.low + one.high) * 0.5);
        }
        m_nodes[size_t(at)].box = all;
        if (count <= 4) {
            m_nodes[size_t(at)].first = first;
            m_nodes[size_t(at)].count = count;
            return at;
        }
        const Vec size = middles.high - middles.low;
        const int axis = size.x >= size.y && size.x >= size.z ? 0 : size.y >= size.z ? 1 : 2;
        const auto from = m_order.begin() + first;
        // By number where two are level, so that the order is always the same.
        std::nth_element(from, from + count / 2, from + count, [&](int a, int b) {
            const double at = m_boxes[size_t(a)].low[axis] + m_boxes[size_t(a)].high[axis], bt = m_boxes[size_t(b)].low[axis] + m_boxes[size_t(b)].high[axis];
            return at != bt ? at < bt : a < b;
        });
        self(self, first, count / 2);
        const int next = self(self, first + count / 2, count - count / 2);
        m_nodes[size_t(at)].next = next;
        return at;
    };
    split(split, 0, int(boxes.size()));
}

void Tree::refit(const std::vector<Box> &boxes) {
    m_boxes = boxes;
    // What a node holds comes after it.
    for (size_t at = m_nodes.size(); at-- > 0;) {
        Node &node = m_nodes[at];
        node.box = {};
        for (int i = node.first; i < node.first + node.count; ++i)
            node.box.add(m_boxes[size_t(m_order[size_t(i)])]);
        if (!node.count)
            node.box.add(m_nodes[at + 1].box), node.box.add(m_nodes[size_t(node.next)].box);
    }
}

Convex ball(const Vec &centre, double radius) {
    Convex made;
    made.kind = Convex::Ball;
    made.centre = centre;
    made.radius = made.margin = radius;
    return made;
}

Convex cylinder(const Vec &centre, const Vec &axis, double radius, double half) {
    Convex made;
    made.kind = Convex::Cylinder;
    made.centre = centre;
    made.axis = unit(axis);
    made.radius = radius;
    made.half = half;
    made.margin = 0.04 * std::min(radius, half);
    return made;
}

namespace {

// How far a shape goes each way from a point, along a direction.
int farthest(const std::vector<Vec> &points, const Vec &way) {
    int best = 0;
    double most = dot(points[0], way);
    for (size_t i = 1; i < points.size(); ++i)
        if (const double far = dot(points[i], way); far > most)
            most = far, best = int(i);
    return best;
}

// Directions spread evenly over a ball.
Vec spread(int i, int count) {
    const double y = 1 - 2 * (i + 0.5) / count, r = std::sqrt(std::max(0.0, 1 - y * y)), turn = i * 2.399963229728653;
    return {r * std::cos(turn), y, r * std::sin(turn)};
}

Vec across(const Vec &way) { return unit(cross(way, std::abs(way.x) < 0.6 ? Vec{1, 0, 0} : Vec{0, 1, 0})); }

double sizeOf(const std::vector<Vec> &points) {
    Box all;
    for (const Vec &p : points)
        all.add(p);
    return points.empty() ? 0 : length(all.high - all.low);
}

} // namespace

Convex hull(const std::vector<Vec> &given) {
    Convex made;
    if (given.empty())
        return made;
    std::vector<Vec> points = given;
    const auto less = [](const Vec &a, const Vec &b) { return a.x != b.x ? a.x < b.x : a.y != b.y ? a.y < b.y : a.z < b.z; };
    std::sort(points.begin(), points.end(), less);
    points.erase(std::unique(points.begin(), points.end(), [](const Vec &a, const Vec &b) { return a.x == b.x && a.y == b.y && a.z == b.z; }), points.end());
    constexpr int most = 200;
    if (points.size() > size_t(most)) {
        std::vector<int> kept;
        for (int i = 0; i < 6; ++i)
            kept.push_back(farthest(points, i % 2 ? Vec{double(i / 2 == 0), double(i / 2 == 1), double(i / 2 == 2)} : Vec{-double(i / 2 == 0), -double(i / 2 == 1), -double(i / 2 == 2)}));
        for (int i = 0; i < most - 6; ++i)
            kept.push_back(farthest(points, spread(i, most - 6)));
        std::sort(kept.begin(), kept.end());
        kept.erase(std::unique(kept.begin(), kept.end()), kept.end());
        std::vector<Vec> fewer;
        for (int i : kept)
            fewer.push_back(points[size_t(i)]);
        points = fewer;
    }
    const double size = std::max(sizeOf(points), 1e-9), flat = size * 1e-5;
    // Four that aren't in a plane; where there are none, it is given some thickness.
    int first[4] = {0, 0, 0, 0};
    for (int tries = 0; tries < 4; ++tries) {
        double best = 0;
        for (size_t i = 1; i < points.size(); ++i)
            if (const double far = length(points[i] - points[0]); far > best)
                best = far, first[1] = int(i);
        const Vec along = unit(points[size_t(first[1])] - points[0], {1, 0, 0});
        double wide = 0, deep = 0;
        Vec side = across(along);
        for (size_t i = 0; i < points.size(); ++i) {
            const Vec off = points[i] - points[0], out = off - along * dot(off, along);
            if (length(out) > wide)
                wide = length(out), first[2] = int(i), side = unit(out);
        }
        const Vec up = cross(along, side);
        for (size_t i = 0; i < points.size(); ++i)
            if (const double far = std::abs(dot(points[i] - points[0], up)); far > deep)
                deep = far, first[3] = int(i);
        const double thin = size * 0.005;
        const Vec grown = best <= flat ? Vec{thin, 0, 0} : wide <= flat ? side * thin : up * thin;
        if (best > flat && wide > flat && deep > flat)
            break;
        const size_t count = points.size();
        for (size_t i = 0; i < count; ++i) {
            points.push_back(points[i] + grown);
            points[i] -= grown;
        }
    }
    // One point after another: the faces it can see go, and it is joined to
    // the outline they leave.
    struct Side {
        int a, b, c;
        Vec normal;
        double at;
    };
    std::vector<Side> sides;
    Vec inside;
    for (int i : first)
        inside += points[size_t(i)] * 0.25;
    const auto side = [&](int a, int b, int c) {
        const Vec n = unit(cross(points[size_t(b)] - points[size_t(a)], points[size_t(c)] - points[size_t(a)]));
        sides.push_back({a, b, c, n, dot(n, points[size_t(a)])});
    };
    for (const std::array<int, 3> &f : {std::array<int, 3>{0, 1, 2}, {0, 1, 3}, {0, 2, 3}, {1, 2, 3}}) {
        int a = first[f[0]], b = first[f[1]], c = first[f[2]];
        if (dot(cross(points[size_t(b)] - points[size_t(a)], points[size_t(c)] - points[size_t(a)]), points[size_t(a)] - inside) < 0)
            std::swap(b, c);
        side(a, b, c);
    }
    const double near = size * 1e-7;
    for (int i = 0; i < int(points.size()); ++i) {
        if (std::find(std::begin(first), std::end(first), i) != std::end(first))
            continue;
        std::map<std::pair<int, int>, int> outline;
        std::vector<Side> kept;
        for (const Side &s : sides) {
            if (dot(s.normal, points[size_t(i)]) - s.at <= near) {
                kept.push_back(s);
                continue;
            }
            for (const std::pair<int, int> &edge : {std::pair<int, int>{s.a, s.b}, {s.b, s.c}, {s.c, s.a}})
                if (!outline.erase({edge.second, edge.first}))
                    outline.insert({edge, 1});
        }
        if (kept.size() == sides.size())
            continue;
        sides = kept;
        for (const auto &edge : outline)
            side(edge.first.first, edge.first.second, i);
    }
    // Triangles in one plane are one face, whose corners go round its middle.
    std::vector<int> number(points.size(), -1);
    std::vector<bool> taken(sides.size());
    for (size_t i = 0; i < sides.size(); ++i) {
        if (taken[i])
            continue;
        // The widest of the triangles in the plane says best which way it looks.
        Vec normal;
        std::vector<int> corners;
        for (size_t j = i; j < sides.size(); ++j) {
            const Side &s = sides[j];
            const bool same = !taken[j] && (j == i || (dot(s.normal, sides[i].normal) > 0.99999
                && std::abs(dot(sides[i].normal, points[size_t(s.a)]) - sides[i].at) < flat && std::abs(dot(sides[i].normal, points[size_t(s.b)]) - sides[i].at) < flat
                && std::abs(dot(sides[i].normal, points[size_t(s.c)]) - sides[i].at) < flat));
            if (!same)
                continue;
            taken[j] = true;
            normal += cross(points[size_t(s.b)] - points[size_t(s.a)], points[size_t(s.c)] - points[size_t(s.a)]);
            corners.insert(corners.end(), {s.a, s.b, s.c});
        }
        std::sort(corners.begin(), corners.end());
        corners.erase(std::unique(corners.begin(), corners.end()), corners.end());
        normal = unit(normal, sides[i].normal);
        Vec middle;
        for (int c : corners)
            middle += points[size_t(c)] * (1.0 / double(corners.size()));
        const Vec u = across(normal), v = cross(normal, u);
        std::vector<std::pair<double, int>> round;
        for (int c : corners)
            round.push_back({std::atan2(dot(points[size_t(c)] - middle, v), dot(points[size_t(c)] - middle, u)), c});
        std::sort(round.begin(), round.end());
        std::vector<int> face;
        for (const auto &one : round) {
            int &at = number[size_t(one.second)];
            if (at < 0) {
                at = int(made.points.size());
                made.points.push_back(points[size_t(one.second)]);
            }
            face.push_back(at);
        }
        made.normals.push_back(normal);
        made.faces.push_back(face);
    }
    made.centre = solidOf(made).centre;
    double inner = 1e300;
    for (size_t f = 0; f < made.faces.size(); ++f)
        inner = std::min(inner, dot(made.normals[f], made.points[size_t(made.faces[f][0])] - made.centre));
    made.margin = std::max(0.0, 0.08 * inner);
    // Each corner is drawn in until it is the margin inside all faces it is a
    // corner of, as near as can be where they are more than three.
    made.core = made.points;
    for (size_t p = 0; p < made.points.size(); ++p) {
        made.radius = std::max(made.radius, length(made.points[p] - made.centre));
        Vec moved;
        for (int round = 0; round < 60; ++round)
            for (size_t f = 0; f < made.faces.size(); ++f)
                if (std::find(made.faces[f].begin(), made.faces[f].end(), int(p)) != made.faces[f].end())
                    if (const double less = dot(moved, made.normals[f]) + made.margin; less > 0)
                        moved -= made.normals[f] * less;
        // A sharp point would be drawn in beyond the middle.
        const double most = 0.5 * length(made.points[p] - made.centre);
        made.core[p] += length(moved) > most ? unit(made.centre - made.points[p]) * most : moved;
    }
    return made;
}

Convex box(const Vec &half) {
    std::vector<Vec> corners;
    for (int i = 0; i < 8; ++i)
        corners.push_back({i & 1 ? half.x : -half.x, i & 2 ? half.y : -half.y, i & 4 ? half.z : -half.z});
    return hull(corners);
}

Convex shapeOf(const std::vector<Vec> &points) {
    Box all;
    for (const Vec &p : points)
        all.add(p);
    if (points.size() >= 30) {
        const Vec middle = (all.low + all.high) * 0.5, half = (all.high - all.low) * 0.5;
        const double r = (half.x + half.y + half.z) / 3;
        if (std::all_of(points.begin(), points.end(), [&](const Vec &p) { return std::abs(length(p - middle) - r) < 0.012 * r; }))
            return ball(middle, r);
    }
    const Convex made = hull(points);
    // A cylinder has two many-sided faces against each other, all of whose corners are as far
    // from the line between them.
    for (size_t f = 0; f < made.faces.size(); ++f) {
        const std::vector<int> &face = made.faces[f];
        if (face.size() < 12 || face.size() * 2 != made.points.size())
            continue;
        Vec middle;
        for (int c : face)
            middle += made.points[size_t(c)] * (1.0 / double(face.size()));
        const Vec axis = made.normals[f];
        const double r = length(made.points[size_t(face[0])] - middle);
        double low = 0;
        for (const Vec &p : made.points)
            low = std::min(low, dot(p - middle, axis));
        const bool round = std::all_of(made.points.begin(), made.points.end(), [&](const Vec &p) {
            const Vec off = p - middle;
            const double along = dot(off, axis);
            return std::abs(length(off - axis * along) - r) < 0.01 * r && (along > -0.001 * r || along < low + 0.001 * r);
        });
        if (round && r > 0 && low < 0)
            return cylinder(middle + axis * (low / 2), axis, r, -low / 2);
    }
    return made;
}

Solid solidOf(const std::vector<Vec> &corners) {
    // Sums over the tetrahedra from the origin to each triangle; those behind
    // count against. About a point near it, for the sake of the digits.
    Solid solid;
    if (corners.empty())
        return solid;
    const Vec from = corners[0];
    double xx = 0, yy = 0, zz = 0, xy = 0, yz = 0, zx = 0;
    Vec sum;
    for (size_t i = 0; i + 2 < corners.size(); i += 3) {
        const Vec a = corners[i] - from, b = corners[i + 1] - from, c = corners[i + 2] - from;
        const double v = dot(a, cross(b, c)) / 6;
        solid.volume += v;
        const Vec s = a + b + c;
        sum += s * (v / 4);
        const auto second = [&](int p, int q) { return v / 20 * (a[p] * a[q] + b[p] * b[q] + c[p] * c[q] + s[p] * s[q]); };
        xx += second(0, 0), yy += second(1, 1), zz += second(2, 2), xy += second(0, 1), yz += second(1, 2), zx += second(2, 0);
    }
    if (solid.volume < 0) {
        solid.volume = -solid.volume, sum = -sum;
        xx = -xx, yy = -yy, zz = -zz, xy = -xy, yz = -yz, zx = -zx;
    }
    if (solid.volume <= 0)
        return {};
    const Vec m = sum * (1 / solid.volume);
    const double v = solid.volume;
    xx -= v * m.x * m.x, yy -= v * m.y * m.y, zz -= v * m.z * m.z, xy -= v * m.x * m.y, yz -= v * m.y * m.z, zx -= v * m.z * m.x;
    solid.centre = from + m;
    solid.inertia = {yy + zz, zz + xx, xx + yy, -xy, -yz, -zx};
    return solid;
}

Solid solidOf(const Convex &shape) {
    Solid solid;
    constexpr double pi = 3.14159265358979323846;
    const double r = shape.radius;
    if (shape.kind == Convex::Ball) {
        solid.volume = 4 * pi / 3 * r * r * r;
        solid.centre = shape.centre;
        const double i = solid.volume * 0.4 * r * r;
        solid.inertia = {i, i, i, 0, 0, 0};
    } else if (shape.kind == Convex::Cylinder) {
        solid.volume = 2 * pi * r * r * shape.half;
        solid.centre = shape.centre;
        const double about = solid.volume * r * r / 2, over = solid.volume * (r * r / 4 + shape.half * shape.half / 3);
        const Vec a = shape.axis;
        const double d = about - over;
        solid.inertia = {over + d * a.x * a.x, over + d * a.y * a.y, over + d * a.z * a.z, d * a.x * a.y, d * a.y * a.z, d * a.z * a.x};
    } else {
        std::vector<Vec> corners;
        for (const std::vector<int> &face : shape.faces)
            for (size_t i = 2; i < face.size(); ++i)
                corners.insert(corners.end(), {shape.points[size_t(face[0])], shape.points[size_t(face[i - 1])], shape.points[size_t(face[i])]});
        return solidOf(corners);
    }
    return solid;
}

double volumeOf(const Convex &shape) { return solidOf(shape).volume; }

bool holds(const Convex &shape, const Vec &point) {
    const Vec off = point - shape.centre;
    if (shape.kind == Convex::Ball)
        return length(off) < shape.radius;
    if (shape.kind == Convex::Cylinder) {
        const double along = dot(off, shape.axis);
        return std::abs(along) < shape.half && length(off - shape.axis * along) < shape.radius;
    }
    for (size_t f = 0; f < shape.faces.size(); ++f)
        if (dot(shape.normals[f], point - shape.points[size_t(shape.faces[f][0])]) >= 0)
            return false;
    return !shape.faces.empty();
}

Solid together(const std::vector<Solid> &solids) {
    Solid all;
    for (const Solid &one : solids) {
        all.volume += one.volume;
        all.centre += one.centre * one.volume;
    }
    if (all.volume <= 0)
        return {};
    all.centre = all.centre * (1 / all.volume);
    for (const Solid &one : solids) {
        const Vec d = one.centre - all.centre;
        const double v = one.volume;
        const std::array<double, 6> moved{v * (d.y * d.y + d.z * d.z), v * (d.z * d.z + d.x * d.x), v * (d.x * d.x + d.y * d.y),
                                          -v * d.x * d.y, -v * d.y * d.z, -v * d.z * d.x};
        for (size_t i = 0; i < 6; ++i)
            all.inertia[i] += one.inertia[i] + moved[i];
    }
    return all;
}

std::vector<Triangle> trianglesOf(const std::vector<Vec> &corners, bool *shut) {
    Box all;
    for (const Vec &p : corners)
        all.add(p);
    const double cell = std::max(corners.empty() ? 0 : length(all.high - all.low) * 1e-6, 1e-300);
    std::map<std::tuple<long long, long long, long long>, int> places;
    std::map<std::pair<int, int>, std::pair<int, int>> edges;
    std::vector<Triangle> made;
    for (size_t i = 0; i + 2 < corners.size(); i += 3) {
        Triangle t;
        for (int c = 0; c < 3; ++c) {
            const Vec p = t.corner[c] = corners[i + size_t(c)];
            t.point[c] = places.insert({{std::llround(p.x / cell), std::llround(p.y / cell), std::llround(p.z / cell)}, int(places.size())}).first->second;
        }
        const Vec n = cross(t.corner[1] - t.corner[0], t.corner[2] - t.corner[0]);
        if (!(length(n) > 0) || t.point[0] == t.point[1] || t.point[1] == t.point[2] || t.point[2] == t.point[0])
            continue;
        t.normal = unit(n);
        t.from = int(i / 3);
        const int which = int(made.size());
        made.push_back(t);
        for (int e = 0; e < 3; ++e) {
            const auto other = edges.find({t.point[(e + 1) % 3], t.point[e]});
            if (other == edges.end()) {
                edges.insert({{t.point[e], t.point[(e + 1) % 3]}, {which, e}});
                continue;
            }
            const auto [beside, f] = other->second;
            edges.erase(other);
            Triangle &o = made[size_t(beside)], &own = made[size_t(which)];
            const bool outward = dot(own.normal, o.corner[(f + 2) % 3] - own.corner[e]) < 0;
            own.bend[e] = o.bend[f] = outward ? dot(own.normal, o.normal) : 1;
            own.sharp[e] = o.sharp[f] = own.bend[e] < 0.9995;
            own.next[e] = beside, o.next[f] = which;
        }
    }
    if (shut)
        *shut = !made.empty() && edges.empty();
    return made;
}

// Touching.

Vec Lying::centre() const {
    return triangle ? (triangle->corner[0] + triangle->corner[1] + triangle->corner[2]) * (1.0 / 3) : turn * shape->centre + at;
}

double Lying::size() const {
    if (triangle)
        return length(triangle->corner[1] - triangle->corner[0]) + length(triangle->corner[2] - triangle->corner[0]);
    return shape->kind == Convex::Cylinder ? shape->radius + shape->half : shape->radius;
}

namespace {

Vec cornerOf(const Triangle &t, const Vec &way) {
    const double a = dot(t.corner[0], way), b = dot(t.corner[1], way), c = dot(t.corner[2], way);
    return t.corner[a >= b && a >= c ? 0 : b >= c ? 1 : 2];
}

Vec roundSupport(const Convex &shape, const Vec &way, double radius, double half) {
    if (shape.kind == Convex::Ball)
        return shape.centre + unit(way) * radius;
    const double along = dot(way, shape.axis);
    const Vec out = way - shape.axis * along;
    const double l = length(out);
    return shape.centre + shape.axis * (along >= 0 ? half : -half) + (l > 1e-9 * length(way) ? out * (radius / l) : Vec{});
}

} // namespace

Vec Lying::support(const Vec &way) const {
    if (triangle)
        return cornerOf(*triangle, way);
    const Vec own = turn.back(way);
    return turn * (shape->kind == Convex::Hull ? shape->points[size_t(farthest(shape->points, own))] : roundSupport(*shape, own, shape->radius, shape->half)) + at;
}

Vec Lying::coreSupport(const Vec &way) const {
    if (triangle)
        return cornerOf(*triangle, way);
    const Vec own = turn.back(way);
    if (shape->kind == Convex::Hull)
        return turn * shape->core[size_t(farthest(shape->core, own))] + at;
    return turn * (shape->kind == Convex::Ball ? shape->centre : roundSupport(*shape, own, shape->radius - shape->margin, shape->half - shape->margin)) + at;
}

Vec nearestOn(const Vec &p, const Vec &a, const Vec &b, const Vec &c, double weights[3]) {
    // Which part of the triangle the point is over (Ericson, Real-Time Collision Detection).
    const auto at = [&](double u, double v, double w) {
        weights[0] = u, weights[1] = v, weights[2] = w;
        return a * u + b * v + c * w;
    };
    const Vec ab = b - a, ac = c - a, ap = p - a;
    const double d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0)
        return at(1, 0, 0);
    const Vec bp = p - b;
    const double d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return at(0, 1, 0);
    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0) {
        const double v = d1 - d3 > 0 ? d1 / (d1 - d3) : 0;
        return at(1 - v, v, 0);
    }
    const Vec cp = p - c;
    const double d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return at(0, 0, 1);
    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0) {
        const double w = d2 - d6 > 0 ? d2 / (d2 - d6) : 0;
        return at(1 - w, 0, w);
    }
    const double va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) {
        const double all = (d4 - d3) + (d5 - d6), w = all > 0 ? (d4 - d3) / all : 0;
        return at(0, 1 - w, w);
    }
    const double all = va + vb + vc;
    if (all <= 0)
        return at(1, 0, 0);
    return at(va / all, vb / all, vc / all);
}

namespace {

struct Corner {
    Vec w, a, b;
};

// The point of the simplex nearest the origin, and only the corners it lies between.
Vec nearestOf(Corner *s, int *count, double *weights) {
    if (*count == 1) {
        weights[0] = 1;
        return s[0].w;
    }
    if (*count == 2) {
        const Vec d = s[1].w - s[0].w;
        const double l = dot(d, d), t = l > 0 ? -dot(s[0].w, d) / l : 0;
        if (t <= 0) {
            *count = 1, weights[0] = 1;
            return s[0].w;
        }
        if (t >= 1) {
            s[0] = s[1], *count = 1, weights[0] = 1;
            return s[0].w;
        }
        weights[0] = 1 - t, weights[1] = t;
        return s[0].w + d * t;
    }
    const auto ofThree = [](Corner *t, int *left, double *w) {
        double all[3];
        const Vec v = nearestOn({}, t[0].w, t[1].w, t[2].w, all);
        int n = 0;
        for (int i = 0; i < 3; ++i)
            if (all[i] > 0)
                t[n] = t[i], w[n++] = all[i];
        *left = n;
        return v;
    };
    if (*count == 3)
        return ofThree(s, count, weights);
    Corner best[4];
    double bestWeights[4] = {}, least = 1e300;
    int bestCount = 0;
    Vec nearest;
    bool outside = false;
    static const int faces[4][4] = {{0, 1, 2, 3}, {0, 1, 3, 2}, {0, 2, 3, 1}, {1, 2, 3, 0}};
    for (const auto &f : faces) {
        const Vec n = cross(s[f[1]].w - s[f[0]].w, s[f[2]].w - s[f[0]].w);
        const double here = -dot(n, s[f[0]].w), there = dot(n, s[f[3]].w - s[f[0]].w);
        if (here * there > 0)
            continue;
        outside = true;
        Corner three[4] = {s[f[0]], s[f[1]], s[f[2]], {}};
        double w[4];
        int left = 3;
        const Vec v = ofThree(three, &left, w);
        if (const double d = dot(v, v); d < least) {
            least = d, nearest = v, bestCount = left;
            std::copy(three, three + 3, best);
            std::copy(w, w + 3, bestWeights);
        }
    }
    if (!outside)
        return {};
    *count = bestCount;
    std::copy(best, best + 3, s);
    std::copy(bestWeights, bestWeights + 3, weights);
    return nearest;
}

// Gilbert, Johnson and Keerthi's way to the nearest points of two shapes'
// cores. False when those are in each other.
bool nearest(const Lying &a, const Lying &b, double size, Vec *onA, Vec *onB) {
    Corner s[4];
    double weights[4] = {1, 0, 0, 0};
    int count = 0;
    Vec v = a.centre() - b.centre();
    if (dot(v, v) < 1e-20 * size * size)
        v = {0, 1, 0};
    const double none = 1e-9 * size;
    for (int round = 0; round < 40; ++round) {
        Corner next;
        next.a = a.coreSupport(-v), next.b = b.coreSupport(v), next.w = next.a - next.b;
        const double vv = dot(v, v);
        if (count && vv - dot(v, next.w) <= 1e-11 * vv)
            break;
        bool had = false;
        for (int i = 0; i < count; ++i)
            had |= dot(next.w - s[i].w, next.w - s[i].w) <= none * none * 1e-4;
        if (had)
            break;
        s[count++] = next;
        v = nearestOf(s, &count, weights);
        if (dot(v, v) <= none * none)
            return false;
    }
    *onA = *onB = {};
    for (int i = 0; i < count; ++i)
        *onA += s[i].a * weights[i], *onB += s[i].b * weights[i];
    return true;
}

// The part of a shape that faces a direction: a polygon with its normal, the
// line along a cylinder, or a point.
struct Part {
    Vec points[64];
    int count = 0;
    Vec normal;
    bool round = false; // A polygon in place of a disc.
};

void partFacing(const Lying &one, const Vec &way, Part *part) {
    if (one.triangle) {
        const bool front = dot(one.triangle->normal, way) >= 0;
        part->normal = front ? one.triangle->normal : -one.triangle->normal;
        for (int i = 0; i < 3; ++i)
            part->points[i] = one.triangle->corner[front ? i : 2 - i];
        part->count = 3;
        return;
    }
    const Convex &shape = *one.shape;
    const Vec own = one.turn.back(way);
    if (shape.kind == Convex::Hull) {
        const int f = farthest(shape.normals, own);
        const std::vector<int> &face = shape.faces[size_t(f)];
        // Of one with very many corners, enough of them.
        const int step = int(face.size() / 33) + 1;
        for (size_t i = 0; i < face.size(); i += size_t(step))
            part->points[part->count++] = one.turn * shape.points[size_t(face[i])] + one.at;
        part->normal = one.turn * shape.normals[size_t(f)];
        return;
    }
    if (shape.kind == Convex::Cylinder) {
        const double along = dot(own, shape.axis) / std::max(length(own), 1e-300);
        const Vec u = across(shape.axis), v = cross(shape.axis, u);
        if (std::abs(along) > 0.95) {
            const double end = along > 0 ? 1 : -1;
            for (int i = 0; i < 16; ++i) {
                const double turn = end * i * 3.14159265358979323846 / 8;
                part->points[part->count++] = one.turn * (shape.centre + shape.axis * (end * shape.half) + (u * std::cos(turn) + v * std::sin(turn)) * shape.radius) + one.at;
            }
            part->normal = one.turn * (shape.axis * end);
            part->round = true;
            return;
        }
        if (std::abs(along) < 0.2) {
            const Vec out = unit(own - shape.axis * dot(own, shape.axis)) * shape.radius;
            part->points[0] = one.turn * (shape.centre + out - shape.axis * shape.half) + one.at;
            part->points[1] = one.turn * (shape.centre + out + shape.axis * shape.half) + one.at;
            part->count = 2;
            part->normal = one.turn * unit(out);
            return;
        }
    }
    part->points[0] = one.support(way);
    part->count = 1;
    part->normal = unit(way);
}

// What of a polygon, or a line, is over another polygon.
void clip(Part *cut, const Part &by) {
    for (int e = 0; e < by.count && cut->count; ++e) {
        const Vec from = by.points[e], out = cross(by.points[(e + 1) % by.count] - from, by.normal);
        const double most = 1e-7 * length(out) * length(out);
        Vec kept[64];
        int count = 0;
        const int sides = cut->count == 2 ? 1 : cut->count;
        if (cut->count == 1) {
            if (dot(cut->points[0] - from, out) > most)
                cut->count = 0;
            continue;
        }
        if (cut->count == 2 && dot(cut->points[0] - from, out) <= most)
            kept[count++] = cut->points[0];
        for (int i = 0; i < sides; ++i) {
            const Vec p = cut->points[i], q = cut->points[(i + 1) % cut->count];
            const double dp = dot(p - from, out) - most, dq = dot(q - from, out) - most;
            if ((dp > 0) != (dq > 0) && count < 64)
                kept[count++] = p + (q - p) * (dp / (dp - dq));
            if (dq <= 0 && count < 64)
                kept[count++] = q;
        }
        std::copy(kept, kept + count, cut->points);
        cut->count = count;
    }
}

} // namespace

void keepFour(std::vector<Touch> *touches, const Vec &normal) {
    if (touches->size() <= 4)
        return;
    std::vector<Touch> &all = *touches;
    const auto take = [&](const auto &worth) {
        size_t best = 0;
        double most = -1e300;
        for (size_t i = 0; i < all.size(); ++i)
            if (const double w = worth(all[i]); w > most)
                most = w, best = i;
        return best;
    };
    // The deepest, the one farthest from it, and the two farthest out on either side of
    // the line between them.
    const Touch a = all[take([](const Touch &t) { return -t.gap; })];
    const Touch b = all[take([&](const Touch &t) { return length(t.onB - a.onB); })];
    const Vec out = cross(b.onB - a.onB, normal);
    const Touch c = all[take([&](const Touch &t) { return dot(t.onB - a.onB, out); })];
    const Touch d = all[take([&](const Touch &t) { return -dot(t.onB - a.onB, out); })];
    all = {a, b, c, d};
}

bool touching(const Lying &a, const Lying &b, double reach, Touching *found) {
    const double size = std::min(a.size(), b.size());
    found->count = 0;
    const auto gapAlong = [&](const Vec &n) { return dot(n, a.support(-n)) - dot(n, b.support(n)); };
    Vec onA, onB, normal;
    double gap;
    const bool apart = nearest(a, b, a.size() + b.size(), &onA, &onB);
    if (apart) {
        normal = unit(onA - onB);
        gap = gapAlong(normal);
        if (gap > reach) {
            found->gap = gap;
            return false;
        }
        if (b.triangle) {
            // The nearest part of the triangle may be an edge that isn't one.
            const Triangle &t = *b.triangle;
            double w[3];
            nearestOn(onB, t.corner[0], t.corner[1], t.corner[2], w);
            bool real = false;
            for (int e = 0; e < 3; ++e)
                real |= t.sharp[e] && w[(e + 2) % 3] < 1e-6;
            if (!real || (w[0] > 1e-6 && w[1] > 1e-6 && w[2] > 1e-6)) {
                double side = dot(normal, t.normal);
                if (std::abs(side) < 0.1)
                    side = dot(a.centre() - t.corner[0], t.normal);
                normal = side >= 0 ? t.normal : -t.normal;
                gap = gapAlong(normal);
            }
        }
    }
    const auto better = [&](const Vec &n, double by) {
        if (const double g = gapAlong(n); g > gap + by)
            gap = g, normal = n;
    };
    if (!apart) {
        // One is deep in the other: out the way that is shortest, of the ways their sides look.
        gap = -1e300;
        if (b.triangle) {
            const Vec n = b.triangle->normal;
            normal = dot(a.centre() - b.triangle->corner[0], n) >= 0 ? n : -n;
            gap = gapAlong(normal);
        } else {
            for (const Lying *one : {&a, &b}) {
                const double sign = one == &a ? -1 : 1;
                if (one->shape->kind == Convex::Hull) {
                    for (const Vec &n : one->shape->normals)
                        better(one->turn * n * sign, 0);
                } else {
                    const Vec off = a.centre() - b.centre();
                    if (one->shape->kind == Convex::Cylinder) {
                        const Vec axis = one->turn * one->shape->axis;
                        better(axis, 0), better(-axis, 0);
                        better(unit(off - axis * dot(off, axis), across(axis)), 0);
                    } else {
                        better(unit(off), 0);
                    }
                }
            }
        }
        const Vec middle = (a.support(-normal) + b.support(normal)) * 0.5;
        onA = onB = middle;
    }
    Part partA, partB;
    partFacing(a, -normal, &partA);
    partFacing(b, normal, &partB);
    // Where a side looks nearly that way, it is what touches: exactly its way
    // keeps things that lie flat from trembling.
    if (apart && !b.triangle) {
        const double near = -1e-4 * size;
        if (partB.count > 2 && dot(partB.normal, normal) > 0.98)
            better(partB.normal, near);
        if (partA.count > 2 && -dot(partA.normal, normal) > 0.98)
            better(-partA.normal, near);
    }
    found->gap = gap;
    if (gap > reach)
        return false;
    found->normal = normal;
    std::vector<Touch> touches;
    const double alongA = partA.count > 2 ? -dot(partA.normal, normal) : 0, alongB = partB.count > 2 ? dot(partB.normal, normal) : 0;
    const double keep = std::max(reach, gap + 0.02 * size);
    if (std::max(alongA, alongB) > 0.95) {
        // The parts of the one that are over the other's side.
        const bool byB = alongB >= alongA - 1e-6;
        const Part &side = byB ? partB : partA;
        Part cut = byB ? partA : partB;
        const Lying &other = byB ? a : b;
        // A disc's lowest point may lie between two of the corners it was given.
        Part lowest;
        if (cut.round) {
            lowest.count = 1;
            lowest.points[0] = other.support(byB ? -normal : normal);
            clip(&lowest, side);
        }
        clip(&cut, side);
        const auto add = [&](const Vec &q) {
            const double by = dot(side.points[0] - q, side.normal) / dot(normal, side.normal);
            const Vec p = q + normal * by; // On the side, straight along the normal.
            const double g = byB ? -by : by;
            if (g <= keep)
                touches.push_back(byB ? Touch{q, p, g} : Touch{p, q, g});
        };
        if (lowest.count)
            add(lowest.points[0]);
        for (int i = 0; i < cut.count; ++i)
            add(cut.points[i]);
        if (touches.empty() && b.triangle && std::abs(dot(normal, b.triangle->normal)) > 0.9999)
            return false;
    } else if (partA.count == 2 && partB.count == 2) {
        const Vec da = partA.points[1] - partA.points[0], db = partB.points[1] - partB.points[0];
        const double la = length(da);
        if (std::abs(dot(da, db)) > 0.998 * la * length(db)) {
            const Vec way = da * (1 / la);
            double t0 = dot(partB.points[0] - partA.points[0], way), t1 = dot(partB.points[1] - partA.points[0], way);
            if (t0 > t1)
                std::swap(t0, t1);
            t0 = std::max(t0, 0.0), t1 = std::min(t1, la);
            for (double t : {t0, t1})
                if (t0 <= t1) {
                    const Vec p = partA.points[0] + way * t;
                    touches.push_back({p, p - normal * gap, gap});
                }
        }
    }
    if (touches.empty()) {
        const Vec middle = (onA + onB) * 0.5;
        const Vec p = middle + normal * (dot(normal, a.support(-normal)) - dot(normal, middle));
        touches.push_back({p, p - normal * gap, gap});
    }
    keepFour(&touches, normal);
    found->count = int(touches.size());
    std::copy(touches.begin(), touches.end(), found->touch);
    return true;
}

} // namespace physics
