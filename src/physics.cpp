#include "physics.h"

#include <algorithm>
#include <map>
#include <numeric>
#include <tuple>

#include "parallel.h"
#include "physicsparts.h"

// Rigid bodies (see physics.h).

namespace physics {

namespace {

// The inertia's inverse, of a density of 1, or none for what can't turn.
Mat inverted(const std::array<double, 6> &i) {
    const Vec a{i[0], i[3], i[5]}, b{i[3], i[1], i[4]}, c{i[5], i[4], i[2]};
    const double d = dot(a, cross(b, c));
    Mat m;
    if (!(std::abs(d) > 0)) {
        m.row = {Vec{}, Vec{}, Vec{}};
        return m;
    }
    m.row = {cross(b, c) * (1 / d), cross(c, a) * (1 / d), cross(a, b) * (1 / d)};
    return m;
}

struct Thing {
    Body body;
    Vec middle; // Its weight's place, from its own origin.
    double mass = 0, lightness = 0, size = 0;
    Mat inertia, looseness; // About its middle, along its own axes; the second is the first's inverse.
    std::vector<Convex> pieces; // About its middle.
    std::vector<Triangle> surface;
    Tree surfaceTree;
    bool round = false;
    // Of one that bends, its corners at both ends of the part of its path it is in, three to a
    // triangle of the surface. In between they go straight.
    std::vector<Vec> cornersFrom, cornersTo;
    std::vector<double> fastest; // How fast each triangle's fastest corner goes there.
    int part = -1;
    bool stirs = false; // Whether any of it goes anywhere there.

    Vec x; // Where its middle is.
    Quat q;
    Mat m;
    Vec v, w;
    bool asleep = false;
    bool held = false; // Whether something pushed it in the last step.
    int bed = -1;   // Which of those that fell asleep together it is one of.
    double calm = 0; // For how long it has hardly moved.
    Box box;        // With some room round it, as when those near were last found.
    Vec boxed;      // Where it was then.
    Quat boxedTurn;
    double room = 0;

    bool fixed() const { return !body.moves; }
    bool bends() const { return bool(body.bent); }
    bool still() const { return !body.moves || asleep; }
    // Whether it neither falls nor is taken anywhere: two that lie can't come to touch.
    bool lies() const { return asleep || (!body.moves && !stirs && length(v) + length(w) < 1e-9); }
    double slack() const { return still() ? 0 : lightness; }
    // How freely it turns about an axis.
    double freely(const Vec &axis) const {
        if (still())
            return 0;
        const Vec own = m.back(axis);
        return dot(own, looseness * own);
    }
    Vec turned(const Vec &impulse) const { return still() ? Vec{} : m * (looseness * m.back(impulse)); }
};

// Two pieces that may touch, with what was found when they were last looked at.
struct Near {
    int a, b;       // Things; a moves.
    int pa, pb;     // The piece of each, or the triangle of b.
    bool known = false, touch = false;
    Vec at;         // How a lay seen from b.
    Quat turn;
    double gap = 0;
    Touching last;  // Its points in a's and b's own places, its normal in b's.
    double when = 0; // At what time it was looked at.
};

struct Point {
    Vec a, b;           // On each, in its own place.
    double pushed = 0;  // The impulse apart, kept from one step to the next.
    Vec rubbed;         // And along, in the world.
    double most = 0;    // The most it was pushed in this step.
    double closing = 0; // How fast they came together before.
    Vec goes;           // How fast the surface of b goes there by bending.
};

struct Contact {
    int a, b;
    Vec normal;
    int count = 0;
    Point points[4];
    Vec rolled; // The impulse against rolling.
    bool struck = false; // Whether it came together fast in this step.
};

} // namespace

struct World::State {
    Vec gravity;
    double rate;
    std::vector<Thing> things;
    std::vector<Near> near;
    std::vector<Contact> contacts;
    double time = 0;
    double looked = 0; // The time what bends is seen at: things are where they were when a step began.
    int beds = 0;
    bool ready = false;
    bool turned = false; // Whether something bends another way than when those near were found.

    void prepare();
    void findNear();
    void look(Near *one, double h) const;
    void findContacts(double h);
    // Both return the most they changed a speed by.
    double solve(double h, bool apart, bool struckOnly = false);
    double bounceOff();
    // Faster than this it is a hit, not weight that settles.
    double slow(double h) const { return std::max(3 * length(gravity) * h, 1e-6); }
    void rest(double h);
    void wake(int bed);
    void step(double h);
    void carry(Thing *thing, double at) const;
    void bend(double at);
    Triangle bentTriangle(const Thing &thing, int triangle, double at) const;
    // Whether what a touches is taken along by a surface that bends. What is worked out in single
    // precision trembles, and that must not keep things awake.
    bool taken(const Contact &c) const {
        return things[size_t(c.b)].stirs && std::any_of(c.points, c.points + c.count, [&](const Point &p) { return length(p.goes) > 1e-4 * things[size_t(c.a)].size; });
    }
    Box boxOf(const Thing &thing) const;
};

World::World(const Vec &gravity, double stepsASecond) : m(new State) {
    m->gravity = gravity;
    m->rate = stepsASecond;
}

World::~World() { delete m; }

int World::add(const Body &body) {
    Thing thing;
    thing.body = body;
    std::vector<Solid> solids;
    for (const Convex &piece : body.pieces) {
        solids.push_back(solidOf(piece));
        thing.round |= piece.kind != Convex::Hull;
    }
    Solid solid = body.solid.volume > 0 ? body.solid : together(solids);
    if (body.moves) {
        thing.middle = solid.centre;
        thing.mass = std::max(solid.volume * body.stuff.density, 1e-12);
        thing.lightness = 1 / thing.mass;
        std::array<double, 6> inertia = solid.inertia;
        for (double &i : inertia)
            i *= thing.mass / std::max(solid.volume, 1e-300);
        thing.inertia.row = {Vec{inertia[0], inertia[3], inertia[5]}, Vec{inertia[3], inertia[1], inertia[4]}, Vec{inertia[5], inertia[4], inertia[2]}};
        thing.looseness = inverted(inertia);
    }
    thing.pieces = body.pieces;
    for (Convex &piece : thing.pieces) {
        piece.centre -= thing.middle;
        for (Vec &p : piece.points)
            p -= thing.middle;
        for (Vec &p : piece.core)
            p -= thing.middle;
        thing.size = std::max(thing.size, length(piece.centre) + (piece.kind == Convex::Cylinder ? std::hypot(piece.radius, piece.half) : piece.radius));
    }
    thing.q = unit(body.start.turn);
    thing.m = matrix(thing.q);
    thing.x = body.start.at + thing.m * thing.middle;
    // Speeds are kept as they are half a step on, which has a thing in the air follow
    // its parabola exactly, not a little below it.
    thing.v = body.speed - (body.moves ? m->gravity * (0.5 / m->rate) : Vec{});
    thing.w = body.spin;
    if (!body.surface.empty()) {
        std::vector<Vec> corners = body.surface;
        Box all;
        for (Vec &p : corners)
            all.add(p -= thing.middle);
        thing.size = length(all.high - all.low);
        thing.surface = trianglesOf(corners);
        std::vector<Box> boxes;
        for (const Triangle &t : thing.surface) {
            Box box;
            for (const Vec &c : t.corner)
                box.add(c);
            boxes.push_back(box);
        }
        thing.surfaceTree.build(boxes);
    }
    m->things.push_back(thing);
    return int(m->things.size()) - 1;
}

Box World::State::boxOf(const Thing &thing) const {
    Box box;
    for (const std::vector<Vec> *corners : {&thing.cornersFrom, &thing.cornersTo})
        for (const Vec &c : *corners)
            box.add(c);
    if (thing.bends())
        return box;
    for (const Convex &piece : thing.pieces) {
        const Lying lying{&piece, nullptr, thing.m, thing.x};
        for (int axis = 0; axis < 3; ++axis) {
            Vec way;
            way[axis] = 1;
            box.add(Vec{axis == 0 ? lying.support(way).x : lying.centre().x, axis == 1 ? lying.support(way).y : lying.centre().y, axis == 2 ? lying.support(way).z : lying.centre().z});
            box.add(Vec{axis == 0 ? lying.support(-way).x : lying.centre().x, axis == 1 ? lying.support(-way).y : lying.centre().y, axis == 2 ? lying.support(-way).z : lying.centre().z});
        }
    }
    for (const Triangle &t : thing.surface)
        for (const Vec &c : t.corner)
            box.add(thing.m * c + thing.x);
    return box;
}

// Has what bends be in the part of its path that a time is in.
void World::State::bend(double at) {
    for (Thing &thing : things) {
        if (!thing.bends())
            continue;
        const int part = std::max(0, int(std::floor(at / thing.body.pathStep)));
        if (part == thing.part)
            continue;
        std::vector<Vec> corners;
        const auto take = [&](int step, std::vector<Vec> *into) {
            corners.clear();
            if (!thing.body.bent(step, &corners) || corners.size() != thing.body.surface.size())
                return false;
            into->clear();
            for (const Triangle &t : thing.surface)
                for (size_t c = 0; c < 3; ++c)
                    into->push_back(corners[3 * size_t(t.from) + c]);
            return true;
        };
        if (part == thing.part + 1 && !thing.cornersTo.empty())
            thing.cornersFrom.swap(thing.cornersTo);
        else if (!take(part, &thing.cornersFrom) && thing.cornersFrom.empty())
            for (const Triangle &t : thing.surface)
                thing.cornersFrom.insert(thing.cornersFrom.end(), t.corner, t.corner + 3);
        if (!take(part + 1, &thing.cornersTo))
            thing.cornersTo = thing.cornersFrom;
        thing.part = part;
        thing.stirs = false;
        thing.fastest.assign(thing.surface.size(), 0);
        // What it sweeps over until the next part is all looked at as one.
        std::vector<Box> boxes(thing.surface.size());
        for (size_t i = 0; i < thing.surface.size(); ++i) {
            Triangle &t = thing.surface[i];
            for (size_t c = 0; c < 3; ++c) {
                const Vec &from = thing.cornersFrom[3 * i + c], &to = thing.cornersTo[3 * i + c];
                boxes[i].add(from), boxes[i].add(to);
                thing.fastest[i] = std::max(thing.fastest[i], length(to - from) / thing.body.pathStep);
                t.corner[c] = (from + to) * 0.5;
            }
            thing.stirs |= thing.fastest[i] > 0;
            t.normal = unit(cross(t.corner[1] - t.corner[0], t.corner[2] - t.corner[0]), t.normal);
        }
        thing.surfaceTree.refit(boxes);
        // What was flat may be an edge now, and the other way round.
        for (Triangle &t : thing.surface)
            for (int e = 0; e < 3; ++e)
                if (t.next[e] >= 0) {
                    const Triangle &o = thing.surface[size_t(t.next[e])];
                    double out = 0;
                    for (const Vec &c : o.corner)
                        out = std::min(out, dot(t.normal, c - t.corner[e]));
                    t.bend[e] = out < 0 ? dot(t.normal, o.normal) : 1;
                    t.sharp[e] = t.bend[e] < 0.9995;
                }
        turned = true;
    }
}

Triangle World::State::bentTriangle(const Thing &thing, int triangle, double at) const {
    Triangle t = thing.surface[size_t(triangle)];
    const double along = std::clamp(at / thing.body.pathStep - thing.part, 0.0, 1.0);
    for (size_t c = 0; c < 3; ++c) {
        const Vec &from = thing.cornersFrom[3 * size_t(triangle) + c];
        t.corner[c] = from + (thing.cornersTo[3 * size_t(triangle) + c] - from) * along;
    }
    t.normal = unit(cross(t.corner[1] - t.corner[0], t.corner[2] - t.corner[0]), t.normal);
    return t;
}

// Which could touch before long: each has some room round it, and they are
// looked for again once one has used up its own.
void World::State::findNear() {
    std::vector<Box> boxes;
    for (Thing &thing : things) {
        if (!thing.fixed() || !ready || !thing.body.path.empty() || thing.bends()) {
            thing.box = boxOf(thing);
            thing.room = 0.05 * (thing.fixed() ? 0 : thing.size) + 0.02 * (length(thing.v) + length(thing.w) * thing.size);
            thing.box.grow(thing.room);
            thing.boxed = thing.x, thing.boxedTurn = thing.q;
        }
        boxes.push_back(thing.box);
    }
    Tree tree;
    tree.build(boxes);
    std::vector<std::vector<Near>> found{size_t(mostRuns())};
    inRuns(qsizetype(things.size()), 64, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<int> others, triangles;
        for (qsizetype i = begin; i < end; ++i) {
            const Thing &a = things[size_t(i)];
            if (a.fixed())
                continue;
            others.clear();
            tree.near(a.box, [&](int j) {
                if (things[size_t(j)].fixed() || j > int(i))
                    others.push_back(j);
            });
            std::sort(others.begin(), others.end());
            for (int j : others) {
                const Thing &b = things[size_t(j)];
                for (size_t pa = 0; pa < a.pieces.size(); ++pa) {
                    const Lying lying{&a.pieces[pa], nullptr, a.m, a.x};
                    for (size_t pb = 0; pb < b.pieces.size(); ++pb) {
                        const Lying other{&b.pieces[pb], nullptr, b.m, b.x};
                        const double far = std::hypot(lying.shape->radius, lying.shape->half) + std::hypot(other.shape->radius, other.shape->half);
                        if (length(lying.centre() - other.centre()) <= far + a.room + b.room)
                            found[size_t(run)].push_back({int(i), j, int(pa), int(pb), false, false, {}, {}, 0, {}});
                    }
                    if (b.surface.empty())
                        continue;
                    // The piece's box, seen from the surface.
                    Box box;
                    for (int axis = 0; axis < 3; ++axis) {
                        Vec way;
                        way[axis] = 1;
                        const Vec out = b.m * way;
                        const double high = dot(out, lying.support(out) - b.x), low = dot(out, lying.support(-out) - b.x);
                        box.low[axis] = low, box.high[axis] = high;
                    }
                    box.grow(a.room + b.room);
                    triangles.clear();
                    b.surfaceTree.near(box, [&](int t) { triangles.push_back(t); });
                    std::sort(triangles.begin(), triangles.end());
                    for (int t : triangles)
                        found[size_t(run)].push_back({int(i), j, int(pa), t, false, false, {}, {}, 0, {}});
                }
            }
        }
    });
    near.clear();
    for (const std::vector<Near> &some : found)
        near.insert(near.end(), some.begin(), some.end());
}

// Where two pieces touch as they are now. While they lie as they did to each
// other what was found last still holds, which is most of the time.
void World::State::look(Near *one, double h) const {
    const Thing &a = things[size_t(one->a)], &b = things[size_t(one->b)];
    if (a.lies() && b.lies())
        return;
    const Vec at = b.m.back(a.x - b.x);
    const Quat turn = b.q.inverse() * a.q;
    const double goes = b.bends() ? b.fastest[size_t(one->pb)] : 0;
    const double reach = 0.002 * a.size + 2 * h * length(a.v - b.v) * 0.5 + h * goes;
    if (one->known) {
        const Quat d = one->turn.inverse() * turn;
        const double moved = length(at - one->at) + 2 * std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) * (a.size + a.size) + goes * (looked - one->when);
        if (one->touch ? moved < 2e-4 * a.size : one->gap - moved > reach)
            return;
    }
    one->known = true;
    one->at = at, one->turn = turn, one->when = looked;
    Lying la{&a.pieces[size_t(one->pa)], nullptr, a.m, a.x}, lb;
    Triangle triangle;
    if (one->pb < int(b.pieces.size()) && b.surface.empty()) {
        lb = {&b.pieces[size_t(one->pb)], nullptr, b.m, b.x};
    } else if (b.bends()) {
        triangle = bentTriangle(b, one->pb, looked);
        lb.triangle = &triangle;
    } else {
        triangle = b.surface[size_t(one->pb)];
        for (Vec &c : triangle.corner)
            c = b.m * c + b.x;
        triangle.normal = b.m * triangle.normal;
        lb.triangle = &triangle;
    }
    one->last.gap = 0;
    one->touch = touching(la, lb, reach, &one->last);
    one->gap = one->last.gap;
    if (!one->touch)
        return;
    one->last.normal = b.m.back(one->last.normal);
    for (int i = 0; i < one->last.count; ++i) {
        Touch &t = one->last.touch[i];
        t.goes = {};
        if (goes > 0) {
            double parts[3];
            nearestOn(t.onB, triangle.corner[0], triangle.corner[1], triangle.corner[2], parts);
            for (size_t c = 0; c < 3; ++c)
                t.goes += (b.cornersTo[3 * size_t(one->pb) + c] - b.cornersFrom[3 * size_t(one->pb) + c]) * (parts[c] / b.body.pathStep);
        }
        t.onA = a.m.back(t.onA - a.x);
        t.onB = b.m.back(t.onB - b.x);
    }
}

void World::State::findContacts(double h) {
    const auto rebuild = [&] {
        for (const Thing &thing : things) {
            if (thing.asleep || (thing.fixed() && thing.body.path.empty()))
                continue;
            const Quat d = thing.boxedTurn.inverse() * thing.q;
            if (length(thing.x - thing.boxed) + 2 * std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) * thing.size > thing.room)
                return true;
        }
        return false;
    };
    if (!ready || turned || rebuild())
        findNear();
    ready = true, turned = false;
    inRuns(qsizetype(near.size()), 1024, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i)
            look(&near[size_t(i)], h);
    });
    std::vector<Contact> had;
    had.swap(contacts);
    std::vector<Contact> flat;
    std::vector<Touch> touches;
    for (size_t i = 0; i < near.size();) {
        // All triangles of a surface that one piece touches, together: those that look one way are one side.
        size_t end = i + 1;
        const bool surface = !things[size_t(near[i].b)].surface.empty();
        while (surface && end < near.size() && near[end].a == near[i].a && near[end].b == near[i].b && near[end].pa == near[i].pa)
            ++end;
        const Thing &a = things[size_t(near[i].a)], &b = things[size_t(near[i].b)];
        const size_t first = i;
        i = end;
        if (a.lies() && b.lies())
            continue;
        if (!surface || end == first + 1) {
            const Near &one = near[first];
            if (!one.touch)
                continue;
            Contact c{one.a, one.b, b.m * one.last.normal, one.last.count, {}, {}};
            for (int p = 0; p < c.count; ++p)
                c.points[p] = {one.last.touch[p].onA, one.last.touch[p].onB, 0, {}, 0, 0, one.last.touch[p].goes};
            contacts.push_back(c);
            continue;
        }
        std::vector<bool> used(end - first);
        for (size_t j = first; j < end; ++j) {
            if (!near[j].touch || used[j - first])
                continue;
            const Vec normal = near[j].last.normal;
            touches.clear();
            for (size_t k = j; k < end; ++k)
                if (near[k].touch && !used[k - first] && dot(near[k].last.normal, normal) > 0.9998) {
                    used[k - first] = true;
                    for (int p = 0; p < near[k].last.count; ++p) {
                        Touch t = near[k].last.touch[p];
                        t.gap = dot(b.m.back(a.m * t.onA + a.x - b.x) - t.onB, normal);
                        touches.push_back(t);
                    }
                }
            keepFour(&touches, normal);
            Contact c{near[j].a, near[j].b, b.m * normal, int(touches.size()), {}, {}};
            for (int p = 0; p < c.count; ++p)
                c.points[p] = {touches[size_t(p)].onA, touches[size_t(p)].onB, 0, {}, 0, 0, touches[size_t(p)].goes};
            contacts.push_back(c);
        }
    }
    // From the ground up, so that what a pile stands on is put right first.
    const Vec up = unit(-gravity);
    std::vector<std::pair<double, int>> order;
    for (size_t i = 0; i < contacts.size(); ++i) {
        const Contact &c = contacts[i];
        order.push_back({things[size_t(c.b)].fixed() ? -1e300 : dot(things[size_t(c.a)].x + things[size_t(c.b)].x, up), int(i)});
    }
    std::sort(order.begin(), order.end());
    flat.reserve(contacts.size());
    for (const auto &one : order)
        flat.push_back(contacts[size_t(one.second)]);
    contacts.swap(flat);
    // Each begins with what held it in the step before, which is what keeps a
    // pile standing: found by the two things and where on the one it is.
    std::vector<std::tuple<int, int, int>> before;
    for (size_t i = 0; i < had.size(); ++i)
        before.push_back({had[i].a, had[i].b, int(i)});
    std::sort(before.begin(), before.end());
    for (Contact &c : contacts)
        for (auto it = std::lower_bound(before.begin(), before.end(), std::make_tuple(c.a, c.b, -1)); it != before.end() && std::get<0>(*it) == c.a && std::get<1>(*it) == c.b; ++it) {
            Contact &old = had[size_t(std::get<2>(*it))];
            // Nor is a blow what holds it: carried over, it would throw it a second time.
            if (old.struck || dot(old.normal, c.normal) < 0.9)
                continue;
            const double near = 0.05 * things[size_t(c.a)].size;
            for (int i = 0; i < c.count; ++i) {
                Point &p = c.points[i];
                if (p.pushed > 0)
                    continue;
                int best = -1;
                double least = near;
                for (int j = 0; j < old.count; ++j)
                    if (const double far = length(old.points[j].a - p.a); old.points[j].pushed > 0 && far < least)
                        least = far, best = j;
                if (best < 0)
                    continue;
                p.pushed = old.points[best].pushed;
                p.rubbed = old.points[best].rubbed - c.normal * dot(old.points[best].rubbed, c.normal);
                old.points[best].pushed = 0;
            }
            c.rolled = old.rolled;
            old.rolled = {};
        }
}

namespace {

// An impulse at a point, on the one, and against it on the other.
void hit(Thing *a, Thing *b, const Vec &ra, const Vec &rb, const Vec &impulse) {
    if (!a->still())
        a->v += impulse * a->lightness, a->w += a->turned(cross(ra, impulse));
    if (!b->still())
        b->v -= impulse * b->lightness, b->w -= b->turned(cross(rb, impulse));
}

double give(const Thing &a, const Thing &b, const Vec &ra, const Vec &rb, const Vec &way) {
    return a.slack() + b.slack() + a.freely(cross(ra, way)) + b.freely(cross(rb, way));
}

double rub(const Thing &a, const Thing &b) { return std::sqrt(a.body.stuff.friction * b.body.stuff.friction); }

} // namespace

// Finds the impulses that stop things from going into each other. With apart,
// what is in another already is pushed out as by a stiff, heavily damped
// spring; without, that push is taken out of the speeds again, so that being
// put right makes nothing fly. (The "soft step" of Catto's Solver2D, 2024.)
double World::State::solve(double h, bool apart, bool struckOnly) {
    const double beat = 2 * 3.14159265358979323846 * std::min(60.0, rate / 8), damping = 10;
    const double a1 = 2 * damping + h * beat, a2 = h * beat * a1, a3 = 1 / (1 + a2);
    double changed = 0;
    for (Contact &c : contacts) {
        if (struckOnly && !c.struck)
            continue;
        Thing &a = things[size_t(c.a)], &b = things[size_t(c.b)];
        const double friction = rub(a, b), fastest = std::max(std::sqrt(length(gravity) * a.size), 0.5 * a.size);
        double pressed = 0;
        for (int i = 0; i < c.count; ++i)
            pressed += c.points[i].pushed;
        if (a.round || b.round) {
            const double size = std::min(a.round ? a.size : 1e300, b.round ? b.size : 1e300);
            const double most = std::max(a.body.stuff.rolling, b.body.stuff.rolling) * size * pressed;
            const Vec spin = a.w - b.w;
            if (const double fast = length(spin); fast > 1e-12) {
                const Vec way = spin * (1 / fast);
                Vec rolled = c.rolled - spin * (1 / (a.freely(way) + b.freely(way)));
                if (const double l = length(rolled); l > most)
                    rolled = rolled * (most / l);
                a.w += a.turned(rolled - c.rolled);
                b.w -= b.turned(rolled - c.rolled);
                c.rolled = rolled;
            }
        }
        for (int i = 0; i < c.count; ++i) {
            Point &p = c.points[i];
            const Vec ra = a.m * p.a, rb = b.m * p.b;
            const double w = give(a, b, ra, rb, c.normal);
            if (w <= 0)
                continue;
            const double gap = dot(a.x + ra - b.x - rb, c.normal);
            double more = 0, whole = 1, less = 0;
            if (gap > 0)
                more = gap / h; // It may come as near as that.
            else if (apart)
                more = std::max(beat / a1 * gap, -fastest), whole = a2 * a3, less = a3;
            const double now = dot(a.v + cross(a.w, ra) - b.v - cross(b.w, rb) - p.goes, c.normal);
            const double pushed = std::max(p.pushed - (now + more) * whole / w - less * p.pushed, 0.0);
            hit(&a, &b, ra, rb, c.normal * (pushed - p.pushed));
            changed = std::max(changed, std::abs(pushed - p.pushed) * w);
            p.pushed = pushed;
            p.most = std::max(p.most, pushed);
            Vec slide = a.v + cross(a.w, ra) - b.v - cross(b.w, rb) - p.goes;
            slide -= c.normal * dot(slide, c.normal);
            const double fast = length(slide);
            if (fast <= 1e-14 && length(p.rubbed) <= friction * pushed)
                continue;
            const double wt = give(a, b, ra, rb, fast > 1e-14 ? slide * (1 / fast) : unit(p.rubbed));
            Vec rubbed = p.rubbed - slide * (1 / wt);
            if (const double l = length(rubbed); l > friction * pushed)
                rubbed = rubbed * (friction * pushed / l);
            hit(&a, &b, ra, rb, rubbed - p.rubbed);
            p.rubbed = rubbed;
        }
    }
    return changed;
}

// What came down fast enough goes back up at its part of that speed.
double World::State::bounceOff() {
    double changed = 0;
    for (Contact &c : contacts) {
        if (!c.struck)
            continue;
        Thing &a = things[size_t(c.a)], &b = things[size_t(c.b)];
        const double bounce = std::max(a.body.stuff.bounce, b.body.stuff.bounce);
        for (int i = 0; i < c.count; ++i) {
            Point &p = c.points[i];
            if (p.most <= 0 || p.closing >= 0 || bounce <= 0)
                continue;
            const Vec ra = a.m * p.a, rb = b.m * p.b;
            const double w = give(a, b, ra, rb, c.normal), now = dot(a.v + cross(a.w, ra) - b.v - cross(b.w, rb) - p.goes, c.normal);
            const double pushed = w > 0 ? std::max(p.pushed - (now + bounce * p.closing) / w, 0.0) : p.pushed;
            hit(&a, &b, ra, rb, c.normal * (pushed - p.pushed));
            changed = std::max(changed, std::abs(pushed - p.pushed) * w);
            p.pushed = pushed;
        }
    }
    return changed;
}

void World::State::wake(int bed) {
    for (Thing &thing : things)
        if (thing.asleep && thing.bed == bed)
            thing.asleep = false, thing.calm = 0;
}

// Those that lean on each other fall asleep together, once none has moved for
// a while. What sleeps isn't worked out, and stays exactly where it is.
void World::State::rest(double h) {
    std::vector<int> with(things.size());
    std::iota(with.begin(), with.end(), 0);
    const auto top = [&](int i) {
        while (with[size_t(i)] != i)
            i = with[size_t(i)] = with[size_t(with[size_t(i)])];
        return i;
    };
    std::vector<bool> carried(things.size());
    for (Thing &thing : things)
        thing.held = false;
    for (const Contact &c : contacts) {
        bool touch = false;
        for (int i = 0; i < c.count; ++i)
            touch |= c.points[i].pushed > 0;
        if (!touch)
            continue;
        Thing &b = things[size_t(c.b)];
        things[size_t(c.a)].held = b.held = true;
        if (!b.fixed()) {
            with[size_t(top(c.a))] = top(c.b);
        } else if (!b.body.path.empty() && (length(b.v) > 1e-9 || length(b.w) > 1e-9)) {
            carried[size_t(c.a)] = true;
        } else if (taken(c)) {
            carried[size_t(c.a)] = true;
        }
    }
    std::vector<double> calm(things.size(), 1e300);
    for (size_t i = 0; i < things.size(); ++i) {
        Thing &thing = things[i];
        if (thing.still())
            continue;
        const double slow = 0.02 * std::sqrt(length(gravity) * thing.size);
        const bool calmNow = !carried[i] && length(thing.v) < slow && length(thing.w) * thing.size < slow;
        thing.calm = calmNow ? thing.calm + h : 0;
        double &all = calm[size_t(top(int(i)))];
        all = std::min(all, thing.calm);
    }
    std::map<int, int> bed;
    for (size_t i = 0; i < things.size(); ++i) {
        Thing &thing = things[i];
        const int which = top(int(i));
        if (thing.still() || calm[size_t(which)] < 0.5)
            continue;
        thing.asleep = true;
        thing.bed = bed.insert({which, beds}).first->second;
        if (thing.bed == beds)
            ++beds;
        thing.v = thing.w = {};
    }
}

// Where one moved by keys is at a time, and how fast it goes there.
void World::State::carry(Thing *thing, double at) const {
    const std::vector<Place> &path = thing->body.path;
    const double where = std::clamp(at / thing->body.pathStep, 0.0, double(path.size() - 1));
    const size_t i = std::min(size_t(where), path.size() - 1), j = std::min(i + 1, path.size() - 1);
    const double t = where - double(i);
    Quat a = path[i].turn, b = path[j].turn;
    if (a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z < 0)
        b = {-b.w, -b.x, -b.y, -b.z};
    thing->x = path[i].at * (1 - t) + path[j].at * t;
    thing->q = unit(Quat{a.w * (1 - t) + b.w * t, a.x * (1 - t) + b.x * t, a.y * (1 - t) + b.y * t, a.z * (1 - t) + b.z * t});
    thing->m = matrix(thing->q);
}

namespace {
Vec spinBetween(const Quat &from, const Quat &to, double h) {
    const Quat d = to * from.inverse();
    const Vec part{d.x, d.y, d.z};
    const double sine = length(part), angle = 2 * std::atan2(sine, std::abs(d.w));
    return part * ((d.w < 0 ? -1 : 1) * (sine > 1e-9 ? angle / sine : 2) / h);
}
} // namespace

void World::State::step(double h) {
    time += h;
    for (Thing &thing : things) {
        if (thing.fixed()) {
            if (thing.body.path.empty())
                continue;
            // It goes where it is taken while the others move, below.
            const Vec x = thing.x;
            const Quat q = thing.q;
            carry(&thing, time);
            thing.v = (thing.x - x) * (1 / h);
            thing.w = spinBetween(q, thing.q, h);
            thing.x = x, thing.q = q, thing.m = matrix(q);
        } else if (!thing.asleep) {
            thing.v += gravity * h;
        }
    }
    bend(time - h / 2);
    looked = time - h;
    findContacts(h);
    // What hits a sleeper wakes all it leans on.
    std::vector<int> woken;
    for (const Contact &c : contacts) {
        const Thing &a = things[size_t(c.a)], &b = things[size_t(c.b)];
        if (a.asleep && taken(c))
            woken.push_back(a.bed);
        for (const auto &[one, other] : {std::pair<const Thing &, const Thing &>{a, b}, {b, a}})
            if (one.asleep && !other.asleep && (!other.fixed() || length(other.v) + length(other.w) > 1e-9))
                woken.push_back(one.bed);
    }
    for (int bed : woken)
        wake(bed);
    double hardest = 0;
    for (Contact &c : contacts) {
        Thing &a = things[size_t(c.a)], &b = things[size_t(c.b)];
        for (int i = 0; i < c.count; ++i) {
            Point &p = c.points[i];
            p.closing = dot(a.v + cross(a.w, a.m * p.a) - b.v - cross(b.w, b.m * p.b) - p.goes, c.normal);
            // Two steps ahead, as the speeds are gone over again once all have moved.
            if (p.closing < -slow(h) && dot(a.x + a.m * p.a - b.x - b.m * p.b, c.normal) < -2 * p.closing * h)
                c.struck = true, hardest = std::max(hardest, -p.closing);
        }
    }
    for (Contact &c : contacts) {
        Thing &a = things[size_t(c.a)], &b = things[size_t(c.b)];
        for (int i = 0; i < c.count; ++i)
            hit(&a, &b, a.m * c.points[i].a, b.m * c.points[i].b, c.normal * c.points[i].pushed + c.points[i].rubbed);
        a.w += a.turned(c.rolled);
        b.w -= b.turned(c.rolled);
    }
    // Corners that hit together share the blow only after several rounds: after one
    // the first has taken most of it, and a box that fell flat comes up tumbling.
    const auto even = [&](const auto &round) {
        for (int i = 0; hardest > 0 && i < 100 && round() > 1e-4 * hardest; ++i) {
        }
    };
    solve(h, true);
    even([&] { return solve(h, true, true); });
    for (Thing &thing : things) {
        if (thing.fixed()) {
            if (!thing.body.path.empty())
                carry(&thing, time);
            continue;
        }
        if (thing.asleep)
            continue;
        thing.x += thing.v * h;
        // What turns keeps how much it turns, not how fast: as a long thing
        // swings round, so does the axis it turns about.
        const Vec swing = thing.m * (thing.inertia * thing.m.back(thing.w));
        const Mat half = matrix(turnBy(thing.w * (h / 2)) * thing.q);
        thing.q = unit(turnBy(half * (thing.looseness * half.back(swing)) * h) * thing.q);
        thing.m = matrix(thing.q);
        thing.w = thing.m * (thing.looseness * thing.m.back(swing));
    }
    for (Contact &c : contacts)
        if (things[size_t(c.b)].stirs)
            for (int i = 0; i < c.count; ++i)
                c.points[i].b += c.points[i].goes * h;
    if (!contacts.empty()) {
        solve(h, false);
        even([&] { return solve(h, false, true); });
        even([&] { return bounceOff(); });
    }
    rest(h);
}

void World::advance(double seconds) {
    const int steps = std::max(1, int(std::lround(seconds * m->rate)));
    for (int i = 0; i < steps; ++i)
        m->step(seconds / steps);
}

std::vector<Overlap> World::overlaps(double deeperThan) {
    m->bend(0);
    m->findContacts(1e-9);
    std::map<std::pair<int, int>, double> deep;
    for (const Contact &c : m->contacts) {
        const Thing &a = m->things[size_t(c.a)], &b = m->things[size_t(c.b)];
        for (int i = 0; i < c.count; ++i) {
            const double depth = -dot(a.x + a.m * c.points[i].a - b.x - b.m * c.points[i].b, c.normal);
            double &most = deep[{c.a, c.b}];
            most = std::max(most, depth);
        }
    }
    std::vector<Overlap> found;
    for (const auto &one : deep)
        if (one.second > deeperThan)
            found.push_back({one.first.first, one.first.second, one.second});
    return found;
}

Place World::place(int body) const {
    const Thing &thing = m->things[size_t(body)];
    return {thing.x - thing.m * thing.middle, thing.q};
}

Vec World::speed(int body) const {
    const Thing &thing = m->things[size_t(body)];
    return thing.still() || thing.held ? thing.v : thing.v + m->gravity * (0.5 / m->rate);
}

Vec World::spin(int body) const { return m->things[size_t(body)].w; }
double World::mass(int body) const { return m->things[size_t(body)].mass; }
Vec World::middle(int body) const { return m->things[size_t(body)].x; }
bool World::rests(int body) const { return m->things[size_t(body)].asleep; }
int World::contacts() const { return int(m->contacts.size()); }

double World::energy() const {
    double all = 0;
    for (size_t i = 0; i < m->things.size(); ++i) {
        const Thing &thing = m->things[i];
        if (thing.fixed())
            continue;
        const Vec v = speed(int(i)), own = thing.m.back(thing.w);
        all += thing.mass * (dot(v, v) / 2 - dot(m->gravity, thing.x)) + dot(own, thing.inertia * own) / 2;
    }
    return all;
}

} // namespace physics
