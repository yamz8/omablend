#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <set>

#include "clothmeet.h"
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

// Threads that run on from one to the next in a line, and its points. A pull goes along all of it
// at once: thread by thread it would get only so far in one step, and the finer the cloth, the
// more it would stretch under its own weight.
struct Line {
    std::vector<int> points;
    std::vector<double> lengths;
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
    int face;     // The triangle's number, or the edge's or the corner's.
    double sign;  // Whether it is right over it, so that it can go through: 0 when it isn't.
    bool within = false; // Of a point: in the surface already when it was found.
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
    int triangle = 0, number = 0; // Whose edge it is, and which.
    // Whether a way from it leads into what it is the edge of.
    static bool inward(const Vec &d, const Vec &out, const Vec &side) {
        return dot(out, out) > 0 && dot(d, side) < 0 && dot(d, out * (2 * dot(out, side)) - side) < 0;
    }
};

} // namespace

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

// How far a flat thread sinks past a sharp tip at this distance: the tip's
// neighbourhood is narrower than the thread, so the middle comes through.
double pastTip(double spacing, double dist) {
    dist = std::max(dist, 0.25 * spacing);
    return std::min(spacing * spacing / (2 * dist), 0.5 * spacing);
}

bool goesThrough(const Vec &p, const Vec &q, const Vec &a, const Vec &b, const Vec &c) {
    const Vec n = cross(b - a, c - a);
    const double dp = dot(p - a, n), dq = dot(q - a, n);
    if ((dp > 0) == (dq > 0) || dp == dq)
        return false;
    const Vec at = p + (q - p) * (dp / (dp - dq));
    return dot(cross(b - a, at - a), n) > 0 && dot(cross(c - b, at - b), n) > 0 && dot(cross(a - c, at - c), n) > 0;
}

namespace {

class Draping {
public:
    Draping(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity, const Flow *flow = nullptr);
    Sheet sheet();
    // A step in parts, between which cloths that meet are held apart: the cloth's own way, what it
    // lies on, and the speeds that come of it. What it lies on is seen to before as well where it
    // touches another cloth: one that sank and slid as fast as what is on it would not hold that back. freed are the points its own thickness doesn't
    // hold for now, or none.
    void begin(double h, const std::vector<char> &freed);
    void lie(double h);
    void finish(double h, bool pushed);
    void tame();

    // Cloth that is watched: what goes before the first frame, and from one frame to the next.
    double startFlow(); // Gives how long a step is.
    int stepsToAFrame() const { return steps; }
    void openFrame(int frame);
    void pull(int step, double h); // Where what holds it goes in that step of the frame.
    void tick(double h) { clock += h; }
    // Whether to go on. crossed says how often it goes through itself.
    bool closeFrame(int frame, int *crossed);
    bool isLost() const { return lost; }
    const std::vector<Vec> &points() const { return x; }
    int throughItself() const;
    // Has points that are deep in something drawn out of it, until none are.
    bool drawOut(); // Whether there are any, and they weren't being drawn out already.
    Flowed done;

    // Cloth that only has to come to rest.
    void startSettling();
    double speed() const; // Of its points, as a mean.
    bool isSlow(double fastest) const { return fastest < 0.05 * std::sqrt(length(m_gravity) * spacing); }
    // Each step pulls it into what it lies on and pushes it out again, which leaves the threads
    // there a little too long: an edge carries all that hangs below it. Once this is called steps
    // only put that right, with nothing that weighs, rubs, bends or moves, so that they end.
    void startTrimming() { trimmed = true, std::fill(v.begin(), v.end(), Vec{}), keepBest(); }
    // Where nothing lets them all have their length, as over the point of a cone, going on can also
    // make it worse, or pull it farther onto what it is caught on. It ends as it was at its best. Gives whether it is right, or gets no better.
    bool keepBest();
    void takeBest() {
        if (!best.empty())
            x = before = best;
    }
    double offLength(double most) const; // How much of their length that many of its threads are off at most.
    void stop() { before = x, std::fill(v.begin(), v.end(), Vec{}); }
    Settled settled(double seconds, bool rests, double fastest) const;

private:
    void tie();
    void findLines();
    void straighten(const Line &line);
    void lookAround(double atLeast = 0, double h = 0);
    void pace();
    double roomOf(int point) const { return how ? rooms[size_t(point)] : room; }
    // Beside that, how much nearer a triangle may come by itself.
    double comes(int triangle) const { return facePace.empty() ? 0 : 2 * facePace[size_t(triangle)] * lasts; }
    bool usedUp(double most, double seconds) const;
    void setRate(double rate);
    void sortSurfaces(bool moved = false); // Or, where they only moved a little since, sees to that alone.
    void moveSurfaces(double part, double h);
    void blow(double h);
    double stretched() const;
    // carried is how far what it is pushed by went in this step.
    void push(const int *points, const double *parts, int count, const Vec &way, double by, const Vec &carried);
    void keepOut(const Close &close);
    // A pinned thread that has gone through a face, which the contacts do not see once the pin is inside.
    void pullThreadsOut();
    bool insideFold(const Close &close, const Vec &d, const double *parts) const;
    int throughSurfaces() const;
    void findDeep();
    bool isInside(const Vec &p, int *in) const;

    const Cloth &m_cloth;
    Vec m_gravity;
    std::vector<Vec> x, before, v;
    std::vector<double> light; // One over the mass; 0 for a pinned point.
    std::vector<Vec> backed;   // For cloths that meet: which way each point was pushed by what it lies on.
    std::vector<Thread> threads;
    std::vector<Line> lines; // Of the threads, each once. The slants are threads beyond these.
    std::vector<double> lineRow; // What straighten() works in.
    std::vector<Vec> lineWay;
    std::vector<Fold> folds;
    std::vector<std::array<int, 2>> own; // Every edge of its triangles, once.
    std::vector<std::vector<int>> facesOf;
    double spacing = 0, reach = 0, apart = 0;
    double pulse = 0;    // About how fast it swings as a whole, in radians a second.
    bool gently = false; // Whether its threads are put right one by one from now on: see begin().
    bool trimmed = false; // See startTrimming().
    std::vector<Vec> best;
    double bestOff = 0;
    int bestPierced = 0;
    int noNearer = 0;
    double farthest = 0; // A point that goes this far in one step is thrown about, not falling.
    double shallow = 0; // What is no deeper than this in something came in there.

    std::vector<Triangle> surface;
    std::vector<bool> shut;
    Tree faceTree, edgeTree;
    std::vector<Edge> edges;
    double crease = 0; // Two triangles more alike than this have no edge between them.
    struct Tip {
        Vec at, out;
        int triangle = 0, number = 0; // One that has it for a corner, and which,
        std::vector<int> around;      // and all that do.
        double agree = 1;             // How far its faces' normals agree: 1 when they all look the same way.
        bool point = false;           // Of a cone: a tip with no crease that leads to it, which nothing else would hold.
    };
    std::vector<Tip> tips;
    // How much further a point stays off each face at each of its corners, where a
    // flat thread would sink into a round one. Between them it is in between, so
    // that nothing jumps where a point goes from one face to the next.
    std::vector<std::array<double, 3>> lifts;
    double maxLift = 0;
    double liftAt(int face, const double *w, const Vec &p) const {
        const std::array<double, 3> &lift = lifts[size_t(face)];
        double most = w[0] * lift[0] + w[1] * lift[1] + w[2] * lift[2];
        if (const int tip = faceTip[size_t(face)]; tip >= 0)
            most += pastTip(spacing, length(p - tips[size_t(tip)].at));
        return most;
    }
    std::vector<int> faceTip; // The point of a cone this face runs into, or -1.
    Box whole; // All of the surfaces, when points in them are looked for.

    std::vector<Close> close;
    std::vector<Both> both;
    double room = 0, used = 0;
    // Of cloth that is watched each point and each triangle has room of its own: one that whips
    // round, or a foot that swings, must not have everything looked at as if it all went as fast.
    // How fast they go is beside the cloth as a whole, as what wears it mostly goes along.
    std::vector<double> rooms, facePace;
    std::vector<Vec> lookedAt;
    Vec drift;
    double lasts = 0;
    std::atomic<long> kept{0};
    bool tamed = false; // Pushed by other cloth, or tangled (see tame()).
    bool lost = false; // Thrown so far or so fast that it can't be followed.
    std::vector<Tether> tethers;
    bool looked = false;

    // Points deeper in something than what it lies on is felt from, and the triangle each is nearest to.
    struct Deep {
        int point, triangle;
    };
    std::vector<Deep> deep;
    bool crowds = false; // Whether it came near so much, as it comes to rest, that it must go slower.
    bool sunk = false; // Whether such are looked for, how many steps ago that was last done,
    int sinceDeep = 0, noBetter = 0; // for how many steps they have got no nearer to its surface,
    double leastDeep = 0;            // and how deep all are together.

    // What moves. Without it, all of this is empty.
    const Flow *how = nullptr;
    std::vector<int> cornersFrom;       // Where each surface's corners begin among all of them,
    std::vector<int> surfaceOfTriangle; // and which surface a triangle is of.
    std::vector<Vec> cornersNow, cornersNext, pinnedNow, pinnedNext;
    std::vector<char> moves;            // Of each triangle, in this frame.
    std::vector<std::array<Vec, 3>> went; // How far its corners went in this step.
    double surfaceSpeed = 0, clock = 0, m_part = 0;
    int steps = 1; // To a frame.
};

Draping::Draping(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity, const Flow *flow)
    : m_cloth(cloth), m_gravity(gravity), how(flow) {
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
    if (!how)
        findLines();
    tie();
    Box extent;
    for (const Vec &p : x)
        extent.add(p);
    farthest = 20 * length(extent.high - extent.low);
    pulse = std::sqrt(length(gravity) / std::max(length(extent.high - extent.low), 1e-9));
    shallow = 0.2 * spacing;
    reach = cloth.thickness / 2;
    // Its points as balls that none of the others fits between.
    apart = std::max(cloth.thickness, 0.75 * spacing);

    std::vector<std::map<int, std::vector<int>>> arounds; // Of each surface, the triangles round each corner.
    for (const std::vector<Vec> &one : surfaces) {
        bool closed = false;
        const int first = int(surface.size());
        const int which = int(cornersFrom.size());
        cornersFrom.push_back(int(cornersNow.size()));
        cornersNow.insert(cornersNow.end(), one.begin(), one.end());
        std::map<int, std::pair<Vec, std::pair<Vec, int>>> corners;
        std::map<int, std::vector<int>> &around = arounds.emplace_back();
        for (Triangle t : trianglesOf(one, &closed)) {
            for (int &n : t.next)
                n = n < 0 ? n : n + first;
            for (int c = 0; c < 3; ++c) {
                auto &corner = corners[t.point[c]];
                corner.first = t.corner[c];
                corner.second.first += t.normal;
                ++corner.second.second;
                around[t.point[c]].push_back(int(surface.size()));
            }
            surface.push_back(t);
            surfaceOfTriangle.push_back(which);
            shut.push_back(closed);
        }
        // Edges and corners that a cloth's own points could straddle. A thread from one side
        // of a crease to the other dips under it by more the longer it is and the sharper the crease.
        const double dips = std::min(1.0, 0.5 * reach / (0.7 * spacing));
        crease = how ? std::max(0.966, 1 - 2 * dips * dips) : 0.966;
        for (size_t i = size_t(first); i < surface.size(); ++i)
            for (int e = 0; e < 3; ++e) {
                const Triangle &t = surface[i];
                // One that bends may have an edge where it was flat.
                if (t.next[e] < 0 || (t.next[e] > int(i) && (t.bend[e] < crease || (how && how->bends))))
                    edges.push_back({t.corner[e], t.corner[(e + 1) % 3], closed ? unit(t.normal + surface[size_t(t.next[e])].normal, t.normal) : Vec{}, t.normal, int(i), e});
            }
        for (const auto &corner : corners)
            if (const auto &[sum, number] = corner.second.second; length(sum) < 0.9 * number || !closed || (how && how->bends)) {
                const std::vector<int> &all = around[corner.first];
                const Triangle &t = surface[size_t(all[0])];
                const double agree = number > 0 ? length(sum) / double(number) : 1;
                tips.push_back({corner.second.first, closed ? unit(sum) : Vec{}, all[0], t.point[0] == corner.first ? 0 : t.point[1] == corner.first ? 1 : 2, all, agree});
            }
    }
    // A flat thread between points that sit on a round face sinks in by about
    // spacing² / (8R), the diagonal of a square by twice that, and the middle of
    // a square with both by a little more. A face's roundness is the angle to the
    // next over the way across the two; a crease is left to its edge, or a flat
    // face beside one would hold cloth off a table.
    constexpr double creased = 0.966;
    const auto smooth = [&](const Triangle &t, int e) { return t.next[e] >= 0 && t.bend[e] >= creased; };
    lifts.assign(surface.size(), {0, 0, 0});
    std::vector<double> round(surface.size(), 0);
    const auto across = [](const Triangle &t, int e) {
        const Vec edge = t.corner[(e + 1) % 3] - t.corner[e];
        return length(cross(edge, t.corner[(e + 2) % 3] - t.corner[e])) / std::max(length(edge), 1e-12);
    };
    // Between two slivers a hair's turn looks as round as a needle. A thread feels
    // the turn over its own length, so where the faces are smaller than that, they
    // are no rounder than the surface about them: all its edges turn, over its area.
    struct Turned {
        double turn = 0, area = 0;
    };
    std::map<std::array<int, 3>, Turned> patches;
    const auto patchOf = [&](const Triangle &t, int e) {
        const Vec middle = (t.corner[e] + t.corner[(e + 1) % 3]) * (0.5 / spacing);
        const auto cell = [](double v) { return int(std::floor(std::clamp(v, -1e9, 1e9))); };
        return std::array<int, 3>{cell(middle.x), cell(middle.y), cell(middle.z)};
    };
    const auto eachEdge = [&](const auto &with) {
        for (size_t i = 0; i < surface.size(); ++i)
            for (int e = 0; e < 3; ++e) {
                const Triangle &t = surface[i];
                if (!smooth(t, e))
                    continue;
                const Triangle &other = surface[size_t(t.next[e])];
                int back = 0;
                while (back < 2 && other.next[back] != int(i))
                    ++back;
                const double way = 0.5 * (across(t, e) + across(other, back));
                if (way > 1e-8)
                    with(i, e, way, std::acos(std::clamp(t.bend[e], -1.0, 1.0)));
            }
    };
    eachEdge([&](size_t i, int e, double way, double turn) {
        if (way >= 0.5 * spacing)
            return;
        const Triangle &t = surface[i];
        const double along = length(t.corner[(e + 1) % 3] - t.corner[e]);
        Turned &patch = patches[patchOf(t, e)];
        patch.turn += turn * along, patch.area += way * along / 3; // Each face is met at its three edges.
    });
    std::map<std::array<int, 3>, double> patchRound;
    for (const auto &patch : patches) {
        Turned all;
        for (int n = 0; n < 27; ++n)
            if (const auto near = patches.find({patch.first[0] + n % 3 - 1, patch.first[1] + n / 3 % 3 - 1, patch.first[2] + n / 9 - 1}); near != patches.end())
                all.turn += near->second.turn, all.area += near->second.area;
        patchRound[patch.first] = all.turn / all.area;
    }
    eachEdge([&](size_t i, int e, double way, double turn) {
        round[i] = std::max(round[i], way >= 0.5 * spacing ? turn / way : std::min(turn / way, patchRound[patchOf(surface[i], e)]));
    });
    // The faces round a corner that go over into each other without a crease.
    for (const auto &around : arounds)
        for (const auto &corner : around)
            for (const int f : corner.second) {
                std::vector<int> fan{f};
                double most = 0;
                for (size_t n = 0; n < fan.size(); ++n) {
                    const Triangle &t = surface[size_t(fan[n])];
                    most = std::max(most, round[size_t(fan[n])]);
                    for (int e = 0; e < 3; ++e)
                        if ((t.point[e] == corner.first || t.point[(e + 1) % 3] == corner.first) && smooth(t, e) && std::find(fan.begin(), fan.end(), t.next[e]) == fan.end())
                            fan.push_back(t.next[e]);
                }
                const Triangle &t = surface[size_t(f)];
                for (int c = 0; c < 3; ++c)
                    if (t.point[c] == corner.first) {
                        lifts[size_t(f)][size_t(c)] = std::min(spacing * spacing * most / 2, 0.5 * spacing);
                        maxLift = std::max(maxLift, lifts[size_t(f)][size_t(c)]);
                    }
            }
    // The faces of a cone run together in its point, and a thread across them there
    // sinks in by more the closer it is, which the angles between them don't say.
    faceTip.assign(surface.size(), -1);
    for (size_t i = 0; i < tips.size(); ++i) {
        Tip &tip = tips[i];
        tip.point = tip.agree < 0.9 && dot(tip.out, tip.out) > 0;
        const int own = surface[size_t(tip.triangle)].point[tip.number];
        for (const int f : tip.around)
            for (int e = 0; e < 3; ++e) {
                const Triangle &t = surface[size_t(f)];
                tip.point = tip.point && ((t.point[e] != own && t.point[(e + 1) % 3] != own) || smooth(t, e));
            }
        if (tip.point)
            for (const int f : tip.around)
                faceTip[size_t(f)] = int(i);
        if (tip.point)
            maxLift = std::max(maxLift, 0.5 * spacing);
    }
    sortSurfaces();
}

void Draping::sortSurfaces(bool moved) {
    std::vector<Box> boxes;
    boxes.reserve(std::max(surface.size(), edges.size()));
    for (const Triangle &t : surface) {
        Box box;
        for (const Vec &c : t.corner)
            box.add(c);
        box.grow(comes(int(boxes.size())));
        boxes.push_back(box);
    }
    moved ? faceTree.refit(boxes) : faceTree.build(boxes);
    boxes.clear();
    for (const Edge &e : edges) {
        Box box;
        box.add(e.from), box.add(e.to);
        box.grow(comes(e.triangle));
        boxes.push_back(box);
    }
    moved ? edgeTree.refit(boxes) : edgeTree.build(boxes);
}

// A thread goes on in the one across from it: of those at its end, the one that goes most nearly
// straight on and that it is likewise the straightest for.
void Draping::findLines() {
    const int count = int(m_cloth.threads.size());
    std::vector<std::vector<int>> at(x.size());
    for (int t = 0; t < count; ++t)
        at[size_t(threads[size_t(t)].a)].push_back(t), at[size_t(threads[size_t(t)].b)].push_back(t);
    const auto away = [&](int t, int from) {
        const Thread &one = threads[size_t(t)];
        return unit(x[size_t(one.a == from ? one.b : one.a)] - x[size_t(from)], {});
    };
    const auto onward = [&](int t, int end) {
        int best = -1;
        double least = -0.8;
        for (const int other : at[size_t(end)])
            if (const double turn = other == t ? 1 : dot(away(t, end), away(other, end)); turn < least)
                least = turn, best = other;
        return best;
    };
    std::vector<char> used(size_t(count), 0);
    const auto follow = [&](int t, int end, std::vector<int> *points, std::vector<double> *lengths) {
        for (;;) {
            const int next = onward(t, end);
            if (next < 0 || used[size_t(next)] || onward(next, end) != t)
                return;
            used[size_t(next)] = 1;
            const Thread &one = threads[size_t(next)];
            end = one.a == end ? one.b : one.a, t = next;
            points->push_back(end), lengths->push_back(one.length);
        }
    };
    size_t longest = 0;
    for (int t = 0; t < count; ++t) {
        if (used[size_t(t)])
            continue;
        used[size_t(t)] = 1;
        const Thread &one = threads[size_t(t)];
        Line line, back;
        follow(t, one.a, &back.points, &back.lengths);
        line.points.assign(back.points.rbegin(), back.points.rend());
        line.lengths.assign(back.lengths.rbegin(), back.lengths.rend());
        line.points.push_back(one.a), line.points.push_back(one.b), line.lengths.push_back(one.length);
        follow(t, one.b, &line.points, &line.lengths);
        longest = std::max(longest, line.lengths.size());
        lines.push_back(std::move(line));
    }
    lineRow.resize(2 * longest), lineWay.resize(longest);
}

// Gives every thread of a line its length: how hard each pulls follows from all the others, as a
// row of equations in which each has only its two neighbours, solved there and back.
void Draping::straighten(const Line &line) {
    const size_t count = line.lengths.size();
    double *after = lineRow.data(), *pull = after + count;
    const auto lightAt = [&](size_t i) { return light[size_t(line.points[i])]; };
    for (size_t i = 0; i < count; ++i) {
        const Vec d = x[size_t(line.points[i + 1])] - x[size_t(line.points[i])];
        const double l = std::max(length(d), 1e-300);
        lineWay[i] = d * (1 / l);
        const double before = i ? -lightAt(i) * dot(lineWay[i - 1], lineWay[i]) : 0;
        // A hair of give, so that a line with both ends held has an answer.
        double own = (lightAt(i) + lightAt(i + 1)) * (1 + 1e-6) - (i ? before * after[i - 1] : 0);
        own = own > 0 ? 1 / own : 0;
        const double next = i + 1 < count ? -lightAt(i + 1) * dot(lineWay[i], unit(x[size_t(line.points[i + 2])] - x[size_t(line.points[i + 1])], {})) : 0;
        after[i] = next * own;
        pull[i] = (l - line.lengths[i] - (i ? before * pull[i - 1] : 0)) * own;
    }
    for (size_t i = count; i-- > 0;) {
        if (i + 1 < count)
            pull[i] -= after[i] * pull[i + 1];
        const Vec by = lineWay[i] * pull[i];
        x[size_t(line.points[i])] += by * lightAt(i);
        x[size_t(line.points[i + 1])] -= by * lightAt(i + 1);
    }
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

// Whether a point has gone so many times as far as the room it was given.
bool Draping::usedUp(double most, double seconds) const {
    for (size_t i = 0; i < x.size(); ++i)
        if (const Vec d = x[i] - lookedAt[i] - drift * seconds; dot(d, d) > most * most * rooms[i] * rooms[i])
            return true;
    return false;
}

// More touches than this take half a gigabyte, and are never of cloth that hangs together:
// a cape of 5 000 points has 30 000.
constexpr long mostClose = 3000000;

// Finds what may touch before the points have used up the room given them. Until then only
// those pairs are looked at.
void Draping::lookAround(double atLeast, double h) {
    double fastest = 0;
    drift = {};
    if (how) {
        for (const Vec &one : v)
            drift += one * (1 / double(v.size()));
        pace();
    }
    for (const Vec &one : v)
        fastest = std::max(fastest, dot(one - drift, one - drift));
    used = 0;
    if (how) {
        // For some four steps, longer where all goes slowly, and shorter where something would
        // go far past its neighbours in that time.
        double nearing = std::sqrt(fastest);
        for (double one : facePace)
            nearing = std::max(nearing, one);
        const double passes = spacing / std::max(nearing, 1e-9);
        lasts = std::clamp(passes, how->frameSeconds / steps, std::clamp(0.15 * passes, 1.0 / 120, 0.05));
        room = 0;
        rooms.resize(x.size());
        for (size_t i = 0; i < x.size(); ++i) {
            rooms[i] = std::max({0.3 * spacing, length(v[i] - drift) * lasts, atLeast > 0 ? 1.2 * length(before[i] - x[i] - drift * h) : 0.0});
            room = std::max(room, rooms[i]);
        }
        lookedAt = x;
    } else {
        room = std::max({0.3 * spacing, std::sqrt(fastest) / 120, atLeast});
        // For how long that will do.
        lasts = fastest > 0 ? std::min(room / std::sqrt(fastest), 0.05) : 0.05;
    }
    if (how)
        sortSurfaces(true);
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
    Tree points;
    if (how) {
        // Few go fast, and cells would have to be as wide as those need.
        std::vector<Box> boxes(x.size());
        for (size_t i = 0; i < x.size(); ++i)
            boxes[i].add(x[i]), boxes[i].grow(apart / 2 + rooms[i]);
        points.build(boxes);
    } else {
        for (size_t i = 0; i < x.size(); ++i)
            cells.push_back({cellOf(x[i], 0, 0, 0), int(i)});
        std::sort(cells.begin(), cells.end());
    }
    kept = 0;
    const std::vector<Vec> &rest = m_cloth.points;
    inRuns(qsizetype(x.size()), 500, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<int> triangles;
        for (qsizetype i = begin; i < end && kept < mostClose; ++i) {
            const Vec p = x[size_t(i)];
            const size_t had = pairs[size_t(run)].size();
            const double near = reach + 2 * roomOf(int(i));
            const auto meets = [&](int j, double far) {
                if (j <= int(i) || (light[size_t(i)] == 0 && light[size_t(j)] == 0))
                    return;
                const Vec d = x[size_t(j)] - p;
                if (dot(d, d) > far * far)
                    return;
                const double least = std::min(apart, length(rest[size_t(j)] - rest[size_t(i)]));
                // Most fall side by side, and won't meet however far they fall.
                if (length(d) - least > 2 * lasts * length(v[size_t(j)] - v[size_t(i)]) + 0.6 * spacing)
                    return;
                pairs[size_t(run)].push_back({int(i), j, least});
            };
            if (how) {
                Box box;
                box.add(p);
                box.grow(apart / 2 + rooms[size_t(i)]);
                points.near(box, [&](int j) { meets(j, apart + rooms[size_t(i)] + rooms[size_t(j)]); });
            } else {
                for (int dx = -1; dx <= 1; ++dx)
                    for (int dy = -1; dy <= 1; ++dy) {
                        // Cells that follow each other along z lie together in the list, but where the numbers wrap.
                        const std::uint64_t from = cellOf(p, dx, dy, -1), to = cellOf(p, dx, dy, 1);
                        for (auto it = std::lower_bound(cells.begin(), cells.end(), std::make_pair(from, -1)); it != cells.end() && it->first <= to; ++it)
                            meets(it->second, cell);
                    }
            }
            kept += long(pairs[size_t(run)].size() - had) / 8; // They are as much smaller.
            if (light[size_t(i)] == 0)
                continue;
            Box box;
            box.add(p);
            box.grow(near + maxLift);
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
                // A round face is felt from further off, by as much as a flat thread sinks in.
                // A flat one is unchanged, so the wider box does not take in faces it would have missed.
                const double extra = liftAt(t, w, p);
                if (far > near + extra + comes(t))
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
            // A finely divided surface has dozens of triangles within the room a
            // point is given, and while it settles they push the same way. The
            // nearest stands for those in its plane; one that faces another way,
            // as at a corner, is kept. Cloth that is watched keeps them all: a
            // foot or a ball of small faces would otherwise pass between looks.
            if (!how && seen.size() > 6) {
                const Seen nearestSeen = seen[size_t(nearest)];
                const Vec n0 = surface[size_t(nearestSeen.t)].normal;
                std::vector<Seen> other, near;
                for (const Seen &one : seen) {
                    if (one.t == nearestSeen.t)
                        continue;
                    if (dot(surface[size_t(one.t)].normal, n0) < 0.98)
                        other.push_back(one);
                    else if (one.far <= reach)
                        near.push_back(one);
                }
                std::sort(near.begin(), near.end(), [](const Seen &a, const Seen &b) { return a.far < b.far; });
                if (near.size() > 4)
                    near.resize(4);
                std::vector<Seen> fewer{nearestSeen};
                fewer.insert(fewer.end(), other.begin(), other.end());
                fewer.insert(fewer.end(), near.begin(), near.end());
                seen.swap(fewer);
                nearest = 0;
            }
            const Seen first = seen[size_t(nearest)];
            const bool inside = shut[size_t(first.t)] && first.side < 0;
            for (const Seen &one : seen) {
                const Triangle &t = surface[size_t(one.t)];
                // The one it is nearest to sees it out; one beside that must know of it, as it may slide there.
                const bool aside = inside && one.t != first.t;
                if (aside && !how)
                    continue;
                // Outside something round and near it, it is behind the planes of most of its triangles: of
                // those of a closed surface out is always the way of the normal, or it is drawn in as it slides on.
                const bool beyond = how && shut[size_t(one.t)] && one.side < 0 && !inside;
                double side = inside || beyond || one.side >= 0 ? 1 : -1;
                // What has no inside is come through in one step, not only by a hair. The side
                // it had at the start of that step is the one it belongs on, while that place
                // is still near the plane: a corner of a silk napkin otherwise lands on the
                // shared edge of the floor and stays on the back. In the look that swaps before
                // with where the step ends, before is that end, and a back side there is not a
                // reason to put a point that is still in front onto the back. One that has slid
                // off the face and hangs behind the plane belongs there: forcing the front would
                // drag a cloth back up a ramp it has already left.
                if (!shut[size_t(one.t)]) {
                    const double then = dot(before[size_t(i)] - t.corner[0], t.normal);
                    if (one.far < shallow && !(then < -1e-9 && one.side >= 0)) {
                        if (std::abs(then) > 1e-9)
                            side = then > 0 ? 1 : -1;
                        else {
                            const auto had = std::lower_bound(onFaces.begin(), onFaces.end(), std::make_pair(int(i), one.t), [](const Close &c, const std::pair<int, int> &key) {
                                return std::make_pair(c.own, c.face) < key;
                            });
                            if (had != onFaces.end() && had->own == int(i) && had->face == one.t)
                                side = dot(had->way, t.normal) > 0 ? 1 : -1;
                        }
                    } else if (then > 1e-9 && then < 2 * room && one.over) {
                        side = 1;
                    }
                }
                found[size_t(run)].push_back({Close::PointOnFace, int(i), {t.corner[0], t.corner[1], t.corner[2]}, t.normal * side, one.t, !aside && ((one.over && !beyond) || inside) ? 1.0 : 0.0, inside});
            }
            kept += long(seen.size());
        }
    });
    both.clear();
    const auto collect = [&] {
        size_t all = close.size();
        for (const auto &some : found)
            all += some.size();
        close.reserve(all);
        for (auto &some : found)
            close.insert(close.end(), some.begin(), some.end()), std::vector<Close>().swap(some);
    };
    collect();
    for (const auto &some : pairs)
        both.insert(both.end(), some.begin(), some.end());
    // Of a surface that bends every edge is kept, and those looked at that are folded now.
    const bool bends = how && how->bends;
    const auto folded = [&](const Edge &edge) {
        const Triangle &t = surface[size_t(edge.triangle)];
        if (t.next[edge.number] < 0)
            return true;
        const Triangle &o = surface[size_t(t.next[edge.number])];
        if (dot(t.normal, o.normal) >= crease)
            return false;
        for (int c = 0; c < 3; ++c)
            if (o.next[c] == edge.triangle)
                return dot(t.normal, o.corner[(c + 2) % 3] - edge.from) < 0;
        return true;
    };
    if (!edges.empty())
        inRuns(qsizetype(own.size()), 1000, [&](qsizetype begin, qsizetype end, int run) {
            std::vector<int> some;
            for (qsizetype i = begin; i < end && kept < mostClose; ++i) {
                const Vec p = x[size_t(own[size_t(i)][0])], q = x[size_t(own[size_t(i)][1])];
                const double near = reach + 2 * std::max(roomOf(own[size_t(i)][0]), roomOf(own[size_t(i)][1]));
                const size_t had = found[size_t(run)].size();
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
                    if (length(d) > near + comes(edge.triangle) || (bends && !folded(edge)))
                        continue;
                    // Where they cross, the way between them is square to both.
                    double side = 0;
                    if (s > 0 && s < 1 && t > 0 && t < 1) {
                        const bool in = length(d) < shallow && Edge::inward(d, edge.out, edge.side);
                        side = dot(cross(q - p, edge.to - edge.from), in ? edge.out : d) >= 0 ? 1 : -1;
                    }
                    found[size_t(run)].push_back({Close::ThreadOnEdge, int(i), {edge.from, edge.to, edge.side}, edge.out, e, side});
                }
                kept += long(found[size_t(run)].size() - had);
            }
        });
    collect();
    // A corner is near the triangles round the points near it.
    std::vector<int> some;
    Tree sheet;
    if (how && !tips.empty()) {
        std::vector<Box> boxes;
        for (const auto &t : m_cloth.triangles) {
            Box box;
            for (int p : t)
                box.add(x[size_t(p)]);
            box.grow(2 * std::max({rooms[size_t(t[0])], rooms[size_t(t[1])], rooms[size_t(t[2])]}));
            boxes.push_back(box);
        }
        sheet.build(boxes);
    }
    for (size_t number = 0; number < tips.size() && kept < mostClose; ++number) {
        const Tip &tip = tips[number];
        some.clear();
        if (bends && shut[size_t(tip.triangle)]) {
            Vec sum;
            for (int t : tip.around)
                sum += surface[size_t(t)].normal;
            if (length(sum) >= 0.9 * double(tip.around.size()))
                continue;
        }
        if (how) {
            Box box;
            box.add(tip.at);
            box.grow(reach + comes(tip.triangle));
            sheet.near(box, [&](int f) { some.push_back(f); });
        }
        const double far = reach + 2 * room + 1.5 * spacing;
        const int cellsOut = how ? -1 : int(std::ceil(far / cell));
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
            // A sharp tip is held from a thread's length away, or the cloth slides off it
            // between looks and the threads cut the faces below.
            const double hold = tip.point ? reach + spacing : reach;
            if (length(d) > hold + 2 * std::max({roomOf(t[0]), roomOf(t[1]), roomOf(t[2])}) + comes(tip.triangle))
                continue;
            ++kept;
            const Vec a = x[size_t(t[0])];
            const bool in = length(d) < shallow && dot(d, tip.out) < -0.6 * length(d);
            const double side = dot(cross(x[size_t(t[1])] - a, x[size_t(t[2])] - a), in ? tip.out : d) >= 0 ? 1 : -1;
            close.push_back({Close::FaceOnCorner, f, {tip.at, {}, {}}, tip.out, int(number), w[0] > 0 && w[1] > 0 && w[2] > 0 ? side : 0});
        }
    }
    // A surface edge through the middle of a cloth triangle is neither a thread
    // crossing that edge nor a corner in the triangle, and is counted as going
    // through. The place it crosses is held out as a corner would be. A silk
    // napkin over a small floor otherwise hangs through the floor's edge. Cloth
    // that is watched already has those edges as threads meet them; adding them
    // here would move a ball that cloth never touches.
    if (!how && !edges.empty() && kept < mostClose) {
        const double nearEdge = reach + 2 * room;
        for (size_t f = 0; f < m_cloth.triangles.size() && kept < mostClose; ++f) {
            const auto &tri = m_cloth.triangles[f];
            const Vec a = x[size_t(tri[0])], b = x[size_t(tri[1])], c = x[size_t(tri[2])];
            const Vec n = cross(b - a, c - a);
            const double nn = dot(n, n);
            if (!(nn > 0))
                continue;
            Box box;
            box.add(a), box.add(b), box.add(c);
            box.grow(nearEdge);
            edgeTree.near(box, [&](int e) {
                if (kept >= mostClose)
                    return;
                const Edge &edge = edges[size_t(e)];
                const Vec along = edge.to - edge.from;
                const double denom = dot(along, n);
                if (!(std::abs(denom) > 1e-8 * std::sqrt(std::max(dot(along, along), 0.0) * nn)))
                    return;
                const double u = dot(a - edge.from, n) / denom;
                if (u <= 0 || u >= 1)
                    return;
                if (!goesThrough(edge.from, edge.to, a, b, c))
                    return;
                const Vec at = edge.from + along * u;
                // Out of a closed edge, or onto the front of an open one. Where the cloth
                // sits now is the wrong side to ask: that is how it came to hang through.
                const Vec prefer = length(edge.out) > 0 ? edge.out : length(edge.side) > 0 ? edge.side : unit(n);
                const double sign = dot(n, prefer) >= 0 ? 1.0 : -1.0;
                close.push_back({Close::FaceOnCorner, int(f), {at, {}, {}}, prefer, e, sign});
                ++kept;
            });
        }
    }
    // What slides off an edge whips its corners round, and the faster they go the wider it has
    // to look: that ends in more than can be looked at.
    crowds = crowds || (!how && kept >= mostClose / 6);
    lost = lost || kept >= mostClose;
}

// Moves a place between points, and holds it back from sliding as far as it is
// pressed.
void Draping::push(const int *points, const double *parts, int count, const Vec &way, double by, const Vec &carried) {
    double whole = 0, lightest = 0;
    bool pinned = false;
    Vec slid = -carried;
    for (int i = 0; i < count; ++i) {
        const size_t p = size_t(points[i]);
        whole += parts[i] * parts[i] * light[p], lightest = std::max(lightest, light[p]);
        pinned = pinned || light[p] <= 0;
        slid += (x[p] - before[p]) * parts[i];
    }
    if (whole <= 0)
        return;
    // Beside a pinned point the free end of a thread would be thrown far, and farther every
    // time where the pin itself lies on what is hit, as a flag's do on its pole.
    if (tamed || pinned)
        whole = std::max(whole, 0.2 * lightest);
    const double came = std::max(0.0, -dot(slid, way));
    slid -= way * dot(slid, way);
    const double far = length(slid), most = trimmed ? 0 : m_cloth.friction * by;
    const Vec move = way * by - slid * (far > most ? most / far : 1);
    // What it was in already it comes out of without gaining speed.
    const Vec still = way * std::max(0.0, by - came);
    for (int i = 0; i < count; ++i) {
        const double part = parts[i] * light[size_t(points[i])] / whole;
        x[size_t(points[i])] += move * part;
        before[size_t(points[i])] += still * part;
        if (parts[i] > 0.2)
            backed[size_t(points[i])] = way;
    }
}

// In the hollow of a fold, as under an arm, what is inside can be nearest to the edge itself, and
// over neither side of it. Then it is behind both.
bool Draping::insideFold(const Close &one, const Vec &d, const double *parts) const {
    const Triangle &t = surface[size_t(one.face)];
    for (int e = 0; e < 3; ++e) {
        if (parts[(e + 2) % 3] > 0)
            continue;
        if (t.next[e] < 0)
            return false;
        const Vec along = t.corner[(e + 1) % 3] - t.corner[e], beside = surface[size_t(t.next[e])].normal;
        // The way from the edge into the triangle beside: what is that way is over that one.
        if (dot(d, beside) >= 0 || dot(d, cross(along, beside)) > 0)
            return false;
    }
    return true;
}

void Draping::keepOut(const Close &one) {
    int points[3];
    double parts[3];
    int count = 0;
    Vec d, way = one.way, carried;
    bool over = one.sign != 0;
    // An open face, and this point has come through from its front: it is put back
    // even on the boundary, where a weight is 0. Closed faces keep the spacing limit.
    bool across = false;
    if (one.kind == Close::PointOnFace) {
        points[count] = one.own, parts[count++] = 1;
        const Vec p = x[size_t(one.own)];
        double w[3];
        d = p - nearestOn(p, one.other[0], one.other[1], one.other[2], w);
        over = over && w[0] > 0 && w[1] > 0 && w[2] > 0;
        if (how && moves[size_t(one.face)])
            for (int i = 0; i < 3; ++i)
                carried += went[size_t(one.face)][size_t(i)] * w[i];
        if (how && !over && dot(d, way) < 0) {
            // Whether it is just in, or came in this step, most of the way: over a round surface
            // of small faces it was a little behind this one's plane already.
            const Vec had = before[size_t(one.own)] - one.other[0] + (moves[size_t(one.face)] ? went[size_t(one.face)][0] : Vec{});
            const bool enters = dot(had, way) >= 0.5 * dot(d, way) || (one.within && length(d) < shallow);
            if (w[0] > 0 && w[1] > 0 && w[2] > 0) {
                // It was beside it when last looked for, and has gone in over an edge since.
                over = enters;
            } else if (shut[size_t(one.face)] && (enters || one.sign != 0) && length(d) < spacing && insideFold(one, d, w)) {
                push(points, parts, count, unit(d) * -1, reach + length(d), carried);
                return;
            }
        }
        // Beside it and behind: the triangle it is over sees to it, and this one
        // would push it on through. An open face still holds a point that sits on
        // its boundary, where a weight is 0, once that point has come through from
        // the front. One that began behind is left, and one whose projection is off
        // the triangle is not this face's to move.
        if (!shut[size_t(one.face)]) {
            const Vec n = cross(one.other[1] - one.other[0], one.other[2] - one.other[0]);
            const double nn = dot(n, n);
            if (nn > 1e-24 && dot(way, n) > 0) {
                const Vec unitN = n * (1 / std::sqrt(nn));
                const double began = dot(before[size_t(one.own)] - one.other[0], unitN);
                const double along = dot(d, unitN);
                const double beside = std::sqrt(std::max(0.0, dot(d, d) - along * along));
                across = began >= -1e-9 && beside <= 1e-5;
            }
        }
        if (!over && dot(d, way) < 0 && !across)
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
            if (const Edge &e = edges[size_t(one.face)]; how && moves[size_t(e.triangle)]) {
                const auto &far = went[size_t(e.triangle)];
                carried = far[size_t(e.number)] * (1 - t) + far[size_t((e.number + 1) % 3)] * t;
            }
            // Two that run side by side don't cross, whichever way they are off.
            square = cross(q - p, along);
            square = square * (1 / std::max(length(square), 1e-300)) * (length(square) > 0.3 * length(q - p) * length(along) ? 1 : 0);
        } else {
            const auto &t = m_cloth.triangles[size_t(one.own)];
            const Vec a = x[size_t(t[0])], b = x[size_t(t[1])], c = x[size_t(t[2])];
            d = nearestOn(one.other[0], a, b, c, parts) - one.other[0];
            // The point of a cone holds a thread and a corner too, or the cloth slides
            // off it and leaves a hole. What it has come through goes back along its
            // axis; what lies beside it is left to the cone's faces.
            // (An edge held here has its own number, which may be that of a tip elsewhere.)
            if (size_t(one.face) < tips.size() && tips[size_t(one.face)].point && length(one.other[0] - tips[size_t(one.face)].at) < 1e-6) {
                const Tip &tip = tips[size_t(one.face)];
                const double along = dot(d, tip.out), off = length(d);
                const bool through = along < -std::sqrt(std::max(0.0, 1 - tip.agree * tip.agree)) * off;
                if (off <= reach + spacing && (through || off < reach)) {
                    if (how && moves[size_t(tip.triangle)])
                        carried = went[size_t(tip.triangle)][size_t(tip.number)];
                    std::copy(t.begin(), t.end(), points);
                    push(points, parts, 3, through ? tip.out : unit(d, tip.out), reach - (through ? along : off), carried);
                }
                return;
            }
            if (parts[0] <= 0 || parts[1] <= 0 || parts[2] <= 0)
                return;
            std::copy(t.begin(), t.end(), points), count = 3;
            // A surface edge held here has no tip: its face is the edge's number.
            if (how && size_t(one.face) < tips.size())
                if (const Tip &tip = tips[size_t(one.face)]; moves[size_t(tip.triangle)])
                    carried = went[size_t(tip.triangle)][size_t(tip.number)];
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
    // On a round face the points stay further off, by as much as the flat thread between them sinks.
    double gap = reach;
    if (one.kind == Close::PointOnFace) {
        const Vec p = x[size_t(one.own)];
        double w[3];
        nearestOn(p, one.other[0], one.other[1], one.other[2], w);
        gap += liftAt(one.face, w, p);
    }
    if ((over || across) && dot(d, way) < 0) {
        // A step can carry a point farther through an open face than the cloth's
        // own spacing, and still less than the room it was given. A closed face
        // keeps the shorter limit: what is deeper than that came in another way.
        const double limit = across ? std::max(spacing, 2 * room) : spacing;
        if (far < limit)
            push(points, parts, count, way, gap - dot(d, way), carried);
    } else if (far < gap) {
        push(points, parts, count, unit(d, way), gap - far, carried);
    }
}

// A pin that lies on an edge of what it hits is a hair inside one face, from the faces
// being flat and from rounding, and the thread from it then counts as through. The pin
// is put just outside. It is put back on its line at the next step, so this is not the
// cloth's thickness, which would throw the thread beside it. A free point is left alone:
// pulling it out by its depth folds a cloth that is pressed onto a ball through itself.
// Nothing is done where the thread does not actually cross, so a near miss is left to
// keepOut. Cloth that only settles is not scanned here; that would look at every edge
// of a drape over a fine surface.
void Draping::pullThreadsOut() {
    if (!how || surface.empty())
        return;
    const double cap = std::max(spacing, reach);
    const double hair = std::max(1e-6, 1e-4 * spacing);
    for (const auto &edge : own) {
        const int ia = edge[0], ib = edge[1];
        // A pin meets a free thread. Two pins, or two free ends, are not this.
        if ((light[size_t(ia)] <= 0) == (light[size_t(ib)] <= 0))
            continue;
        const int pin = light[size_t(ia)] <= 0 ? ia : ib;
        Box box;
        box.add(x[size_t(ia)]), box.add(x[size_t(ib)]);
        faceTree.near(box, [&](int t) {
            const Triangle &tri = surface[size_t(t)];
            if (!goesThrough(x[size_t(ia)], x[size_t(ib)], tri.corner[0], tri.corner[1], tri.corner[2]))
                return;
            const double depth = -dot(x[size_t(pin)] - tri.corner[0], tri.normal);
            if (!(depth > 0))
                return;
            const Vec delta = tri.normal * std::min(std::max(depth, hair), cap);
            x[size_t(pin)] += delta;
            before[size_t(pin)] += delta;
        });
    }
}

Sheet Draping::sheet() {
    backed.resize(x.size());
    return {&x, &before, &m_cloth.points, &backed, &light, &m_cloth.triangles, &own, m_cloth.thickness, spacing, m_cloth.friction};
}

void Draping::begin(double h, const std::vector<char> &freed) {
    if (!looked || (how ? used > lasts || usedUp(1, used) : used > room)) {
        lookAround();
        if (!how)
            gently = gently || std::any_of(close.begin(), close.end(), [&](const Close &one) {
                if (one.kind == Close::ThreadOnEdge && size_t(one.face) < edges.size())
                    return surface[size_t(edges[size_t(one.face)].triangle)].next[edges[size_t(one.face)].number] < 0;
                return one.kind == Close::FaceOnCorner && size_t(one.face) < tips.size() && tips[size_t(one.face)].point;
            });
    }
    looked = true;
    if (lost)
        return;
    // One that only has to come to rest is slowed whatever it does; one that is watched, by the air.
    const double slow = std::exp((how ? -0.1 : -1.0) * h);
    // Once it goes nowhere as a whole it only swings, which would take longer to end than all before
    // it: that is slowed harder, and harder the longer it goes on. Long cloth swings more slowly,
    // and is given longer. What still falls or slides must not be held up, or it ends in a heap.
    double calmer = 1;
    Vec whole;
    if (!how) {
        for (const Vec &one : v)
            whole += one * (1 / double(v.size()));
        clock = length(whole) * pulse > 0.05 * length(m_gravity) ? 0 : clock + h;
        calmer = std::exp(-pulse * std::clamp(clock * pulse - 1, 0.0, 12.0) * h);
    }
    if (how)
        blow(h);
    double most = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        before[i] = x[i];
        // A pinned point goes where it is taken.
        if (light[i] <= 0) {
            if (how)
                x[i] += v[i] * h;
            continue;
        }
        if (trimmed)
            continue;
        v[i] = (whole + (v[i] - whole) * calmer + m_gravity * h) * slow;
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
    // Wind pulls at light cloth many times harder than its weight does, and what
    // moves pushes it: then a pull must go farther in one step.
    // Of cloth that comes to rest a whole line of threads is put right at once, so that it isn't
    // stretched on its way down and has nothing to crease when that is taken back. What lies in a
    // heap or a tangle may be kept trembling by it, so one that is caught or takes long goes on
    // thread by thread, and so does one over the point of a cone, or over the rim of an open sheet,
    // which has no inside that it could be pushed out of again.
    gently = gently || !freed.empty() || clock * pulse > 8;
    const bool byLines = !how && (trimmed || !gently);
    if (byLines) {
        for (size_t i = m_cloth.threads.size(); i < threads.size(); ++i)
            hold(threads[i]);
        for (const Line &line : lines)
            straighten(line);
    }
    for (int again = 0; again < (how ? 4 : 1) && !byLines; ++again) {
        for (const Thread &t : threads)
            hold(t);
        for (size_t i = m_cloth.threads.size(); i-- > 0;)
            hold(threads[i]);
    }
    for (size_t i = 0; i < folds.size() && !trimmed; ++i) {
        const Fold &fold = folds[i];
        Vec &a = x[size_t(fold.point[0])], &b = x[size_t(fold.point[1])], &c = x[size_t(fold.point[2])], &d = x[size_t(fold.point[3])];
        const Vec bent = a * fold.part[0] + b * fold.part[1] + c * fold.part[2] + d * fold.part[3];
        // One that was flat needs no root.
        const Vec by = bent * (fold.flat > 0 ? (1 - fold.flat / std::max(length(bent), 1e-300)) * fold.give : fold.give);
        for (int k = 0; k < 4; ++k)
            x[size_t(fold.point[k])] -= by * (fold.part[k] * light[size_t(fold.point[k])]);
    }
    for (const Both &two : both) {
        if (!freed.empty() && (freed[size_t(two.a)] || freed[size_t(two.b)]))
            continue;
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
    if (most = std::sqrt(most); how ? usedUp(1.8, used + h) : used + most > 1.8 * room) {
        x.swap(before);
        lookAround(1.2 * most, h);
        x.swap(before);
        if (lost)
            return;
    }
}

// Whether a point is in something closed, by how often the way out of it goes through its surface.
bool Draping::isInside(const Vec &p, int *in) const {
    // Aslant, so that it meets no edge of what is square to the axes.
    const Vec far{0.0137, 1, 0.0071};
    Box box;
    box.add(p);
    const double up = std::max(0.0, whole.high.y - p.y) + 1e-6;
    box.add(p + far * up);
    std::map<int, int> times;
    faceTree.near(box, [&](int t) {
        const Triangle &one = surface[size_t(t)];
        if (shut[size_t(t)] && goesThrough(p, p + far * up, one.corner[0], one.corner[1], one.corner[2]))
            ++times[surfaceOfTriangle[size_t(t)]];
    });
    for (const auto &[which, often] : times)
        if (often % 2) {
            *in = which;
            return true;
        }
    return false;
}

void Draping::findDeep() {
    deep.clear();
    double all = 0;
    sinceDeep = 0;
    whole = {};
    for (const Triangle &t : surface)
        for (const Vec &c : t.corner)
            whole.add(c);
    // The tree is as it was when last looked, which the room around its boxes makes up for
    // only while cloth is near: where something moves it is made anew.
    if (surfaceSpeed > 0)
        sortSurfaces(true);
    for (size_t i = 0; i < x.size(); ++i) {
        Box box;
        box.add(x[i]);
        int in = -1;
        if (light[i] <= 0 || !whole.meets(box) || !isInside(x[i], &in))
            continue;
        const double most = 2 * length(whole.high - whole.low);
        int nearest = -1;
        double least = 1e300;
        for (double far = spacing; nearest < 0 && far < 2 * most; far *= 2) {
            box = {};
            box.add(x[i]);
            box.grow(far);
            faceTree.near(box, [&](int t) {
                if (surfaceOfTriangle[size_t(t)] != in)
                    return;
                const Triangle &one = surface[size_t(t)];
                double w[3];
                const double l = length(x[i] - nearestOn(x[i], one.corner[0], one.corner[1], one.corner[2], w));
                if (l <= far && (l < least || (l == least && t < nearest)))
                    least = l, nearest = t;
            });
        }
        if (nearest >= 0 && least > 0.5 * spacing)
            deep.push_back({int(i), nearest}), all += least;
    }
    if (!(leastDeep > 0) || all < 0.95 * leastDeep)
        leastDeep = all, noBetter = 0;
}

bool Draping::drawOut() {
    if (sunk || surface.empty())
        return false;
    findDeep();
    return sunk = !deep.empty();
}

void Draping::lie(double h) {
    if (lost)
        return;
    std::fill(backed.begin(), backed.end(), Vec{});
    if (sunk) {
        if (++sinceDeep >= 10)
            findDeep();
        sunk = !deep.empty();
        // What holds it there, as pins do, is stronger: pulling on would only shake it.
        if (++noBetter < 480)
            for (const Deep &one : deep) {
                const Triangle &t = surface[size_t(one.triangle)];
                const size_t p = size_t(one.point);
                double w[3];
                const Vec d = nearestOn(x[p], t.corner[0], t.corner[1], t.corner[2], w) - x[p];
                // Its speed is what it was, so that it isn't thrown out.
                const Vec by = unit(d, t.normal) * std::min(length(d) + reach, 20 * spacing * h);
                x[p] += by, before[p] += by;
            }
    }
    // Only now, so that which side of it the cloth is on was seen with both where they were.
    if (how && surfaceSpeed > 0)
        moveSurfaces(m_part, h);
    for (const Close &one : close)
        keepOut(one);
    pullThreadsOut();
}

// Where cloth is pinched between others, or drawn out of a tangle, what pushes it apart and what
// holds it together can throw the same points to and fro, a little faster every time. Nothing
// goes faster than what drives it by much: that bounds it, and leaves all that is right alone.
void Draping::tame() {
    Vec mean;
    double driven = 0;
    for (size_t i = 0; i < v.size(); ++i) {
        mean += v[i] * (1 / double(v.size()));
        if (light[i] <= 0)
            driven = std::max(driven, length(v[i]));
    }
    if (how)
        driven = std::max({driven, surfaceSpeed, length(how->wind)});
    // How it comes to rest is no one's concern, so one that takes too much is held harder.
    const double most = crowds ? 1.5 : 2 + 3 * std::max(driven, length(mean));
    for (size_t i = 0; i < v.size(); ++i)
        if (const Vec own = v[i] - mean; light[i] > 0 && dot(own, own) > most * most)
            v[i] = mean + own * (most / length(own));
}

void Draping::finish(double h, bool pushed) {
    if (lost)
        return;
    double most = 0;
    for (size_t i = 0; i < x.size(); ++i) {
        const Vec moved = x[i] - before[i];
        v[i] = moved * (1 / h);
        most = std::max(most, dot(moved, moved));
        lost = lost || !(dot(moved, moved) <= farthest * farthest);
    }
    used += how ? h : std::sqrt(most);
    tamed = pushed || sunk;
    if ((tamed || crowds) && !lost)
        tame();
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

void Draping::setRate(double rate) {
    for (Thread &t : threads)
        if (const double w = light[size_t(t.a)] + light[size_t(t.b)]; w > 0)
            t.give = 1 / (w + t.loose * rate * rate);
    for (Fold &fold : folds) {
        double w = 0;
        for (int k = 0; k < 4; ++k)
            w += fold.part[k] * fold.part[k] * light[size_t(fold.point[k])];
        fold.give = w > 0 ? 1 / (w + fold.loose * rate * rate) : 0;
    }
}

double Draping::stretched() const {
    std::vector<double> longer;
    for (size_t i = 0; i < m_cloth.threads.size(); ++i)
        if (const Thread &t = threads[i]; t.length > 0)
            longer.push_back(length(x[size_t(t.a)] - x[size_t(t.b)]) / t.length - 1);
    if (longer.empty())
        return 0;
    const auto most = longer.begin() + std::ptrdiff_t((longer.size() - 1) * 99 / 100);
    std::nth_element(longer.begin(), most, longer.end());
    return std::max(*most, 0.0);
}

double Draping::offLength(double most) const {
    std::vector<double> off;
    for (size_t i = 0; i < m_cloth.threads.size(); ++i)
        if (const Thread &t = threads[i]; t.length > 0)
            off.push_back(std::abs(length(x[size_t(t.a)] - x[size_t(t.b)]) / t.length - 1));
    if (off.empty())
        return 0;
    const auto at = off.begin() + std::ptrdiff_t(double(off.size() - 1) * most);
    std::nth_element(off.begin(), at, off.end());
    return *at;
}

bool Draping::keepBest() {
    const double off = offLength(0.999);
    const int pierced = best.empty() || off < 0.98 * bestOff ? throughSurfaces() : 0;
    if (best.empty() || (off < 0.98 * bestOff && pierced <= bestPierced))
        best = x, bestOff = off, bestPierced = pierced, noNearer = 0;
    else
        ++noNearer;
    return noNearer >= 5 || offLength(1) < 0.005;
}

// How fast the corners of every triangle go, beside the cloth.
void Draping::pace() {
    facePace.assign(surface.size(), length(drift));
    for (size_t i = 0; i < surface.size() && !cornersNext.empty(); ++i) {
        const size_t first = size_t(cornersFrom[size_t(surfaceOfTriangle[i])] + 3 * surface[i].from);
        double most = 0;
        for (size_t c = 0; c < 3; ++c)
            most = std::max(most, length((cornersNext[first + c] - cornersNow[first + c]) * (1 / how->frameSeconds) - drift));
        facePace[i] = most;
    }
}

// The part of the way from this frame to the next that the surfaces have come.
void Draping::moveSurfaces(double part, double h) {
    for (size_t i = 0; i < surface.size(); ++i) {
        if (!moves[i])
            continue;
        Triangle &t = surface[i];
        const size_t first = size_t(cornersFrom[size_t(surfaceOfTriangle[i])] + 3 * t.from);
        for (size_t c = 0; c < 3; ++c) {
            const Vec way = cornersNext[first + c] - cornersNow[first + c];
            t.corner[c] = cornersNow[first + c] + way * part;
            went[i][c] = way * (h / how->frameSeconds);
        }
        t.normal = unit(cross(t.corner[1] - t.corner[0], t.corner[2] - t.corner[0]), t.normal);
    }
    for (Edge &edge : edges) {
        if (!moves[size_t(edge.triangle)])
            continue;
        const Triangle &t = surface[size_t(edge.triangle)];
        edge.from = t.corner[edge.number], edge.to = t.corner[(edge.number + 1) % 3], edge.side = t.normal;
        if (shut[size_t(edge.triangle)])
            edge.out = unit(t.normal + surface[size_t(t.next[edge.number])].normal, t.normal);
    }
    for (Tip &tip : tips) {
        if (!moves[size_t(tip.triangle)])
            continue;
        tip.at = surface[size_t(tip.triangle)].corner[tip.number];
        if (shut[size_t(tip.triangle)]) {
            Vec sum;
            for (int t : tip.around)
                sum += surface[size_t(t)].normal;
            tip.out = unit(sum);
        }
    }
    for (Close &one : close) {
        if (one.kind == Close::PointOnFace) {
            if (!moves[size_t(one.face)])
                continue;
            const Triangle &t = surface[size_t(one.face)];
            std::copy(t.corner, t.corner + 3, one.other);
            one.way = t.normal * (dot(one.way, t.normal) >= 0 ? 1 : -1);
        } else if (one.kind == Close::ThreadOnEdge) {
            const Edge &edge = edges[size_t(one.face)];
            one.other[0] = edge.from, one.other[1] = edge.to, one.other[2] = edge.side, one.way = edge.out;
        } else if (size_t(one.face) < tips.size()) {
            one.other[0] = tips[size_t(one.face)].at, one.way = tips[size_t(one.face)].out;
        }
    }
}

// The air pushes on every triangle as it goes past, and most when it meets it flat. Still
// air does so too, which is why silk sinks and a stone falls.
void Draping::blow(double h) {
    const double strength = length(how->wind);
    const Vec ahead = unit(how->wind, {}), across = cross(ahead, {0, 1, 0});
    for (const auto &t : m_cloth.triangles) {
        const size_t a = size_t(t[0]), b = size_t(t[1]), c = size_t(t[2]);
        const Vec n = cross(x[b] - x[a], x[c] - x[a]);
        const double twice = length(n);
        if (!(twice > 0))
            continue;
        Vec air = how->wind;
        if (strength > 0 && how->gust > 0) {
            // Gusts that go with the wind, in sizes that never come together again.
            const Vec at = (x[a] + x[b] + x[c]) * (1.0 / 3);
            const double along = dot(at, ahead) - strength * clock, up = at.y, side = dot(at, across);
            const double swell = 0.5 * std::sin(0.9 * along + 0.7 * side) + 0.3 * std::sin(2.3 * along - 1.7 * up + 1.3) + 0.2 * std::sin(5.1 * along + 3.1 * side + 2.9 * up);
            const double turn = 0.6 * std::sin(1.3 * along + 0.8 * up + 0.5) + 0.4 * std::sin(3.7 * along - 2.1 * side + 4.0);
            air = air * (1 + how->gust * swell) + (across * turn + Vec{0, 1, 0} * (0.4 * swell)) * (0.5 * how->gust * strength);
        }
        const Vec past = air - (v[a] + v[b] + v[c]) * (1.0 / 3), flat = n * (1 / twice);
        // Half the air's weight, 1.2 kilograms, times the triangle, times how fast, times how squarely;
        // and a little along it.
        const double fast = length(past), square = dot(past, flat);
        const Vec pull = (flat * (1.2 * square) + (past - flat * square) * 0.03) * (0.6 * twice / 2 * fast * h / 3);
        for (size_t p : {a, b, c}) {
            // Never so much that the cloth would outrun the air.
            const Vec by = pull * light[p];
            const double most = 0.3 * fast, much = length(by);
            v[p] += much > most ? by * (most / much) : by;
        }
    }
}

double Draping::startFlow() {
    // As many steps to a frame as make 480 or more a second.
    steps = std::max(1, int(std::ceil(480 * how->frameSeconds - 1e-6)));
    const double h = how->frameSeconds / steps;
    setRate(1 / h);
    moves.assign(surface.size(), 0);
    went.resize(surface.size());
    for (int p : m_cloth.pinned)
        pinnedNow.push_back(m_cloth.points[size_t(p)]);
    return h;
}

void Draping::openFrame(int frame) {
    std::vector<std::vector<Vec>> next;
    pinnedNext.clear();
    how->at(frame, &next, &pinnedNext);
    cornersNext.clear();
    for (const std::vector<Vec> &one : next)
        cornersNext.insert(cornersNext.end(), one.begin(), one.end());
    double fastest = 0;
    for (size_t i = 0; i < surface.size(); ++i) {
        const size_t first = size_t(cornersFrom[size_t(surfaceOfTriangle[i])] + 3 * surface[i].from);
        double far = 0;
        for (size_t c = 0; c < 3; ++c)
            far = std::max(far, length(cornersNext[first + c] - cornersNow[first + c]));
        moves[i] = far > 0;
        fastest = std::max(fastest, far);
    }
    // What was found near was found for the speeds of the frame before.
    looked = looked && !(fastest > 0 || surfaceSpeed > 0);
    surfaceSpeed = fastest / how->frameSeconds;
}

void Draping::pull(int step, double h) {
    m_part = double(step) / steps;
    for (size_t p = 0; p < pinnedNow.size(); ++p) {
        const Vec at = pinnedNow[p] + (pinnedNext[p] - pinnedNow[p]) * m_part;
        v[size_t(m_cloth.pinned[p])] = (at - x[size_t(m_cloth.pinned[p])]) * (1 / h);
    }
}

bool Draping::closeFrame(int frame, int *crossed) {
    cornersNow = cornersNext, pinnedNow = pinnedNext;
    sortSurfaces();
    done.stretched = std::max(done.stretched, stretched());
    done.throughAtEnd = throughSurfaces();
    if (done.throughAtEnd > done.through)
        done.through = done.throughAtEnd, done.throughAt = frame;
    if (done.throughAtEnd) {
        drawOut();
        if (done.throughFrom < 0)
            done.throughFrom = frame;
    }
    *crossed = done.crossedAtEnd = throughItself();
    if (*crossed && !done.crossed && done.crossedFrom < 0)
        done.crossedFrom = frame;
    if (*crossed > done.crossed)
        done.crossed = *crossed, done.crossedAt = frame;
    return how->done(frame, x);
}

double Draping::speed() const {
    double sum = 0;
    for (const Vec &one : v)
        sum += dot(one, one);
    return std::sqrt(sum / double(std::max<size_t>(v.size(), 1)));
}

constexpr double settlingRate = 480;
constexpr int mostTrims = 800;

void Draping::startSettling() { setRate(settlingRate); }

Settled Draping::settled(double seconds, bool rests, double fastest) const {
    Settled is;
    if (is.lost = lost; lost)
        return is;
    is.seconds = seconds, is.rests = rests, is.fastest = fastest;
    is.stretched = offLength(0.999);
    is.through = throughSurfaces();
    is.crossed = throughItself();
    is.points = x;
    return is;
}

std::vector<std::unique_ptr<Draping>> drapingsOf(const std::vector<Falling> &all, const Vec &gravity) {
    std::vector<std::unique_ptr<Draping>> made;
    for (const Falling &one : all)
        made.push_back(std::make_unique<Draping>(*one.cloth, *one.surfaces, gravity, one.how));
    return made;
}

Meeting meetingOf(const std::vector<std::unique_ptr<Draping>> &all) {
    std::vector<Sheet> sheets;
    for (const auto &one : all)
        sheets.push_back(one->sheet());
    return Meeting(sheets);
}

// Does for every cloth what needs only that one, at the same time where they are worth a thread.
template <typename Work>
void each(const std::vector<std::unique_ptr<Draping>> &cloths, const Work &work) {
    size_t points = 0;
    for (const auto &one : cloths)
        points += one->points().size();
    inRuns(qsizetype(cloths.size()), points < 1500 * cloths.size() ? qsizetype(cloths.size()) : 1, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i)
            work(size_t(i));
    });
}

std::vector<Met> pairsOf(size_t count) {
    std::vector<Met> pairs;
    for (int a = 0; a < int(count); ++a)
        for (int b = a + 1; b < int(count); ++b)
            pairs.push_back({a, b});
    return pairs;
}

} // namespace

std::vector<Settled> settle(const std::vector<Falling> &all, const Vec &gravity, double seconds, std::vector<Met> *met,
                            const std::function<bool(double)> &going) {
    std::vector<std::unique_ptr<Draping>> cloths = drapingsOf(all, gravity);
    const size_t count = cloths.size();
    Meeting meeting = meetingOf(cloths);
    // One that lies still waits there, as it was, until another that moves comes to it.
    std::vector<double> calm(count), fastest(count), took(count);
    std::vector<char> still(count);
    for (size_t i = 0; i < count; ++i) {
        cloths[i]->startSettling();
        cloths[i]->drawOut();
        if (cloths[i]->throughItself())
            meeting.untangle(int(i));
    }
    // Looking for tangles costs as much as some steps, so it is done when all else is, and once
    // on the way there for cloth that takes all the time it is given.
    const auto tangled = [&] {
        bool any = false;
        for (size_t i = 0; i < count; ++i) {
            const bool crossed = cloths[i]->throughItself() > 0 && meeting.untangle(int(i));
            const bool in = cloths[i]->drawOut();
            if (crossed || in)
                any = true, still[i] = 0, calm[i] = 0;
        }
        return any;
    };
    constexpr double h = 1 / settlingRate;
    for (int step = 0; step < int(seconds * settlingRate); ++step) {
        if (going && !going(step / (seconds * settlingRate)))
            break;
        each(cloths, [&](size_t i) {
            if (still[i])
                return;
            cloths[i]->begin(h, meeting.freed(int(i)));
            if (meeting.touches(int(i)))
                cloths[i]->lie(h);
        });
        meeting.keepApart(h);
        for (size_t i = 0; i < count; ++i) {
            for (size_t j = 0; j < count && still[i]; ++j)
                if (!still[j] && meeting.near(int(i), int(j)))
                    still[i] = 0, calm[i] = 0;
        }
        each(cloths, [&](size_t i) {
            if (!still[i])
                cloths[i]->lie(h);
        });
        meeting.check(h);
        for (size_t i = 0; i < count; ++i) {
            if (still[i])
                continue;
            cloths[i]->finish(h, meeting.pushes(int(i)));
            if (cloths[i]->isLost() || meeting.tooMany()) {
                std::vector<Settled> lost(count);
                for (size_t j = 0; j < count; ++j)
                    lost[j].lost = cloths[j]->isLost(), lost[j].crowded = meeting.tooMany() && int(j) == meeting.busiest(), lost[j].seconds = (step + 1) / settlingRate;
                return lost;
            }
            fastest[i] = cloths[i]->speed();
            took[i] = (step + 1) / settlingRate;
            calm[i] = cloths[i]->isSlow(fastest[i]) ? calm[i] + 1 / settlingRate : 0;
        }
        if (step == int(seconds * settlingRate / 2))
            tangled();
        bool all = true;
        for (size_t i = 0; i < count; ++i) {
            if (!still[i] && calm[i] >= 0.3) {
                bool rests = true;
                for (size_t j = 0; j < count; ++j)
                    rests = rests && (still[j] || calm[j] >= 0.3 || !meeting.near(int(i), int(j)));
                if (rests && count > 1)
                    cloths[i]->stop();
                still[i] = rests;
            }
            all = all && still[i];
        }
        if (all && !tangled())
            break;
    }
    for (const auto &one : cloths)
        one->startTrimming();
    bool right = false;
    for (int again = 1; again <= mostTrims && !right; ++again) {
        each(cloths, [&](size_t i) { cloths[i]->begin(h, meeting.freed(int(i))); });
        meeting.keepApart(h);
        each(cloths, [&](size_t i) { cloths[i]->lie(h); });
        meeting.check(h);
        right = again % 20 == 0;
        for (size_t i = 0; i < count; ++i) {
            cloths[i]->finish(h, meeting.pushes(int(i)));
            if (again % 20 == 0 && !cloths[i]->keepBest())
                right = false;
        }
    }
    for (const auto &one : cloths)
        one->takeBest();
    std::vector<Settled> done;
    for (size_t i = 0; i < count; ++i)
        done.push_back(cloths[i]->settled(took[i], still[i], fastest[i]));
    if (met) {
        *met = pairsOf(count);
        for (Met &one : *met)
            one.crossed = one.crossedAtEnd = meeting.crossings(one.a, one.b);
    }
    return done;
}

std::vector<Flowed> flow(const std::vector<Falling> &all, const Vec &gravity, std::vector<Met> *met) {
    std::vector<std::unique_ptr<Draping>> cloths = drapingsOf(all, gravity);
    const size_t count = cloths.size();
    Meeting meeting = meetingOf(cloths);
    const Flow &how = *all.front().how;
    std::vector<Met> pairs = pairsOf(count);
    double h = 0;
    for (const auto &one : cloths)
        h = one->startFlow();
    const auto lost = [&] { return meeting.tooMany() || std::any_of(cloths.begin(), cloths.end(), [](const auto &one) { return one->isLost(); }); };
    const auto step = [&] {
        each(cloths, [&](size_t i) { cloths[i]->begin(h, meeting.freed(int(i))); });
        each(cloths, [&](size_t i) {
            if (meeting.touches(int(i)))
                cloths[i]->lie(h);
        });
        meeting.keepApart(h);
        each(cloths, [&](size_t i) { cloths[i]->lie(h); });
        meeting.check(h);
        for (size_t i = 0; i < count; ++i)
            cloths[i]->finish(h, meeting.pushes(int(i))), cloths[i]->tick(h);
    };
    const auto ended = [&](int frame) {
        std::vector<Flowed> done;
        for (const auto &one : cloths) {
            one->done.crowded = meeting.tooMany() && one == cloths[size_t(meeting.busiest())];
            if (one->isLost() || one->done.crowded)
                one->done.lost = one->isLost(), one->done.lostAt = frame;
            one->done.fastest = one->speed();
            done.push_back(one->done);
        }
        if (met)
            *met = pairs;
        return done;
    };
    const auto cross = [&](int frame) {
        for (Met &one : pairs) {
            one.crossedAtEnd = meeting.crossings(one.a, one.b);
            if (one.crossedAtEnd && one.crossedFrom < 0)
                one.crossedFrom = frame;
            if (one.crossedAtEnd > one.crossed)
                one.crossed = one.crossedAtEnd, one.crossedAt = frame;
        }
    };
    for (const auto &one : cloths)
        one->drawOut();
    for (size_t i = 0; i < count; ++i)
        if (cloths[i]->throughItself())
            meeting.untangle(int(i)), cloths[i]->done.crossedFrom = 0;
    cross(0);
    for (int i = 0; i < int(how.before / h) && !lost(); ++i)
        step();
    if (lost())
        return ended(0);
    bool more = true;
    for (size_t i = 0; i < count; ++i)
        more = all[i].how->done(0, cloths[i]->points()) && more;
    for (int frame = 1; frame <= how.frames && more; ++frame) {
        for (const auto &one : cloths)
            one->openFrame(frame);
        for (int i = 1; i <= cloths.front()->stepsToAFrame() && !lost(); ++i) {
            for (const auto &one : cloths)
                one->pull(i, h);
            step();
        }
        if (lost())
            return ended(frame);
        // An intersection that formed in the last steps of the frame has not yet been
        // drawn out. Do that before it is reported, or a cape in a gust ends the frame
        // tangled when the next step would have freed it.
        for (int extra = 0; extra < 16 && !lost(); ++extra) {
            std::vector<char> tangled(count);
            bool any = false;
            for (size_t i = 0; i < count; ++i)
                any = (tangled[i] = cloths[i]->throughItself() > 0) || any;
            if (!any)
                break;
            for (size_t i = 0; i < count; ++i)
                if (tangled[i])
                    meeting.untangle(int(i));
            meeting.keepApart(h);
            meeting.check(h);
        }
        for (size_t i = 0; i < count; ++i) {
            int crossed = 0;
            more = cloths[i]->closeFrame(frame, &crossed) && more;
            if (crossed)
                meeting.untangle(int(i));
        }
        cross(frame);
    }
    return ended(how.frames);
}

Settled settle(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity, double seconds) {
    if (cloth.points.empty())
        return {};
    return settle({{&cloth, &surfaces, nullptr}}, gravity, seconds, nullptr).front();
}

Flowed flow(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity, const Flow &how) {
    if (cloth.points.empty())
        return {};
    return flow({{&cloth, &surfaces, &how}}, gravity, nullptr).front();
}

} // namespace physics
