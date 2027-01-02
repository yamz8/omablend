#pragma once

#include <array>
#include <cmath>
#include <functional>
#include <vector>

// Things that fall, stack and collide, and cloth that settles over them, on
// their own: no scene, no window, no Qt. The `simulate` and `drape` operations
// (see sceneopsphysics.cpp) are what the app does with it.
//
// Both take many small steps. Cloth is XPBD, by Macklin and Müller (2016): a
// step moves every point by its speed, puts right what is stretched or in
// something, and takes the speed from where the points came to be. Rigid
// bodies were first done that way too ("Detailed Rigid Body Simulation with
// Extended Position Based Dynamics", 2020), and a stack of ten boxes didn't
// stand, however often a step was worked through. They are done by impulses,
// kept from one step to the next: the "soft step" of Catto's Solver2D (2024).
//
// The same input gives the same result to the bit, on every run and with any
// number of threads: threads only look for what touches, each writing where the
// order of the work says, and what touches is put right one after another.
//
// Lengths are scene units, taken as metres; seconds, kilograms and radians.

namespace physics {

struct Vec {
    double x = 0, y = 0, z = 0;
    double &operator[](int axis) { return axis == 0 ? x : axis == 1 ? y : z; }
    double operator[](int axis) const { return axis == 0 ? x : axis == 1 ? y : z; }
    Vec operator+(const Vec &o) const { return {x + o.x, y + o.y, z + o.z}; }
    Vec operator-(const Vec &o) const { return {x - o.x, y - o.y, z - o.z}; }
    Vec operator-() const { return {-x, -y, -z}; }
    Vec operator*(double s) const { return {x * s, y * s, z * s}; }
    Vec &operator+=(const Vec &o) { return *this = *this + o; }
    Vec &operator-=(const Vec &o) { return *this = *this - o; }
};
inline double dot(const Vec &a, const Vec &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec cross(const Vec &a, const Vec &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline double length(const Vec &a) { return std::sqrt(dot(a, a)); }
// One long, or the other when it has no direction.
inline Vec unit(const Vec &a, const Vec &other = {0, 1, 0}) {
    const double l = length(a);
    return l > 1e-300 ? a * (1 / l) : other;
}

struct Quat {
    double w = 1, x = 0, y = 0, z = 0;
    Quat operator*(const Quat &o) const {
        return {w * o.w - x * o.x - y * o.y - z * o.z, w * o.x + x * o.w + y * o.z - z * o.y, w * o.y - x * o.z + y * o.w + z * o.x,
                w * o.z + x * o.y - y * o.x + z * o.w};
    }
    Quat inverse() const { return {w, -x, -y, -z}; }
};
Quat unit(const Quat &q);
// The turn by |turn| radians about the vector.
Quat turnBy(const Vec &turn);

// Three rows.
struct Mat {
    std::array<Vec, 3> row{Vec{1, 0, 0}, Vec{0, 1, 0}, Vec{0, 0, 1}};
    Vec operator*(const Vec &v) const { return {dot(row[0], v), dot(row[1], v), dot(row[2], v)}; }
    // The transposed times the vector, which for a turn is the turn back.
    Vec back(const Vec &v) const { return row[0] * v.x + row[1] * v.y + row[2] * v.z; }
};
Mat matrix(const Quat &q);

struct Box {
    Vec low{1e300, 1e300, 1e300}, high{-1e300, -1e300, -1e300};
    void add(const Vec &p);
    void add(const Box &b);
    void grow(double by);
    // Here, as looking for what is near does little else.
    bool meets(const Box &b) const {
        return low.x <= b.high.x && b.low.x <= high.x && low.y <= b.high.y && b.low.y <= high.y && low.z <= b.high.z && b.low.z <= high.z;
    }
};

// Boxes sorted into boxes, to find those near something without trying all.
class Tree {
public:
    void build(const std::vector<Box> &boxes);
    // For as many boxes as before that have moved a little: the same are found near anything,
    // in another order, and it takes a tenth of the time.
    void refit(const std::vector<Box> &boxes);
    template <typename Found>
    void near(const Box &box, const Found &found) const {
        if (m_nodes.empty())
            return;
        int stack[64], top = 0;
        stack[top++] = 0;
        while (top) {
            const Node &node = m_nodes[size_t(stack[--top])];
            if (!node.box.meets(box))
                continue;
            if (node.count) {
                for (int i = node.first; i < node.first + node.count; ++i)
                    if (m_boxes[size_t(m_order[size_t(i)])].meets(box))
                        found(m_order[size_t(i)]);
            } else {
                stack[top++] = node.next;
                stack[top++] = int(&node - m_nodes.data()) + 1;
            }
        }
    }

private:
    struct Node {
        Box box;
        int first = 0, count = 0, next = 0;
    };
    std::vector<Box> m_boxes;
    std::vector<int> m_order;
    std::vector<Node> m_nodes;
};

// A shape with no hollows: what a moving thing is made of, one or several.
struct Convex {
    enum Kind { Ball, Cylinder, Hull };
    Kind kind = Hull;
    Vec centre;
    double radius = 0;       // Of a ball or a cylinder; of a hull, how far its points are from the centre.
    Vec axis{0, 1, 0};       // Of a cylinder, with half its length.
    double half = 0;
    double margin = 0;       // How far in the core lies, from which directions are measured.
    std::vector<Vec> points; // Of a hull, and the same drawn in to its core.
    std::vector<Vec> core;
    std::vector<Vec> normals;
    std::vector<std::vector<int>> faces; // Counter-clockwise from outside.
};
Convex ball(const Vec &centre, double radius);
Convex cylinder(const Vec &centre, const Vec &axis, double radius, double half);
// The hull of the points, of 200 of them at most. Points in a plane, or on a
// line, are given a little thickness.
Convex hull(const std::vector<Vec> &points);
Convex box(const Vec &half);
// The one of these the points are the corners of: round things are found to be round,
// so that they roll as they should.
Convex shapeOf(const std::vector<Vec> &points);
double volumeOf(const Convex &shape);
bool holds(const Convex &shape, const Vec &point);

// How much space is inside, its middle, and how hard it is to turn about that
// at a density of 1: xx, yy, zz, xy, yz, zx of the inertia.
struct Solid {
    double volume = 0;
    Vec centre;
    std::array<double, 6> inertia{};
};
Solid solidOf(const Convex &shape);
// Of a closed surface, three corners a triangle.
Solid solidOf(const std::vector<Vec> &corners);
Solid together(const std::vector<Solid> &solids);

struct Stuff {
    double density = 600;
    double friction = 0.5;
    double bounce = 0.2;   // The part of its speed it comes back up with.
    double rolling = 0.015; // What slows a ball, as a part of its radius.
};

struct Place {
    Vec at;
    Quat turn;
};

struct Body {
    bool moves = true;
    // Of these, or for one that stands still or is moved by keys, of any
    // surface: three corners a triangle. Both about the body's own origin.
    std::vector<Convex> pieces;
    std::vector<Vec> surface;
    // Its weight's place, when that isn't what the pieces come to: a bowl's hull
    // is full, the bowl isn't.
    Solid solid;
    Stuff stuff;
    Place start;
    Vec speed, spin; // Spin in radians a second, about its middle.
    // For one that is moved: where it is every pathStep seconds from the start.
    std::vector<Place> path;
    double pathStep = 0;
    // For one that stands still and bends, as what bones or shapes move: gives the corners of its
    // surface, as many and in the same order as above, that many pathSteps from the start. It is
    // asked for each step once it comes, as all of them would fill the memory. False when it has
    // none: then it stays as it was.
    std::function<bool(int step, std::vector<Vec> *corners)> bent;
};

// Two that were in each other when it began, and how deep.
struct Overlap {
    int a = -1, b = -1;
    double depth = 0;
};

class World {
public:
    explicit World(const Vec &gravity = {0, -9.81, 0}, double stepsASecond = 480);
    ~World();
    World(const World &) = delete;
    World &operator=(const World &) = delete;

    int add(const Body &body); // All before the first advance().
    std::vector<Overlap> overlaps(double deeperThan);
    void advance(double seconds);

    Place place(int body) const;
    Vec speed(int body) const; // Of its middle.
    Vec spin(int body) const;
    double mass(int body) const;
    Vec middle(int body) const;
    // Whether it lies still and is no longer worked out, until something hits it.
    bool rests(int body) const;
    // Moving and lifted, all together, for tests.
    double energy() const;
    // How many contacts there were in the last step.
    int contacts() const;

private:
    struct State;
    State *m;
};

// Cloth: points held apart by threads.
struct Cloth {
    std::vector<Vec> points;
    std::vector<std::array<int, 3>> triangles;
    std::vector<std::array<int, 2>> threads; // The edges.
    std::vector<std::array<int, 2>> slants;  // Across four-sided faces, which hold it square.
    std::vector<int> pinned;
    double thickness = 0.01;
    double weight = 0.2;    // Kilograms a square unit.
    double stiffness = 0.4; // Against folding, 0 to 1.
    double friction = 0.5;
};

struct Settled {
    std::vector<Vec> points;
    double seconds = 0; // How long it took to come to rest, or all it was given.
    bool rests = false;
    double fastest = 0;   // How fast its points still move, as a mean.
    double stretched = 0; // How much of their length its threads are off, all but one in a thousand: 0.02 is 2 %.
    int through = 0;      // How many of its threads go through what it lies on,
    int crossed = 0;      // and through the cloth itself.
    bool lost = false;    // It was thrown too far or too fast to be followed, and has no points.
    bool crowded = false; // It lies on others in more places than can be followed, and has none either.
};
// Lets it fall on the surfaces, three corners a triangle, until it lies still.
Settled settle(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity, double seconds);

// Cloth that moves over frames, while what it hits, what it hangs from and the
// air move as well.
struct Flow {
    int frames = 0;
    double frameSeconds = 1.0 / 24;
    double before = 0; // Seconds it is given first, with all else as it is at the beginning.
    Vec wind;          // Units a second.
    double gust = 0;   // How much of the wind comes and goes, 0 to 1.
    bool bends = false; // Whether a surface changes its shape, not only its place.
    // The surfaces at a frame from 1 on, with as many corners as at first, and the
    // places of the pinned points in their order. In between they go straight.
    std::function<void(int frame, std::vector<std::vector<Vec>> *surfaces, std::vector<Vec> *pinned)> at;
    // Told of each frame as it is done, from 0. To stop, false.
    std::function<bool(int frame, const std::vector<Vec> &points)> done;
};
struct Flowed {
    double stretched = 0; // How much longer its threads are than they were, all but one in a hundred, at the worst frame.
    int through = 0, throughAt = 0; // The most threads in something at one frame, and which.
    int crossed = 0, crossedAt = 0;
    int throughFrom = -1, crossedFrom = -1; // The first frame at which it was so, or -1,
    int throughAtEnd = 0, crossedAtEnd = 0; // and how it is at the last.
    double fastest = 0; // How fast its points move at the end, as a mean.
    bool lost = false, crowded = false; // As Settled has it, and on the way to which frame.
    int lostAt = 0;
};
Flowed flow(const Cloth &cloth, const std::vector<std::vector<Vec>> &surfaces, const Vec &gravity, const Flow &how);

// Several cloths that meet each other. Each is as it would be by itself, to the last bit, until
// it touches another. Those that flow have the same frames and the same time before them.
struct Falling {
    const Cloth *cloth = nullptr; // With points.
    const std::vector<std::vector<Vec>> *surfaces = nullptr;
    const Flow *how = nullptr; // Only for flow().
};
// How it went between two of them: threads of either through the other, as Flowed has it.
struct Met {
    int a = 0, b = 0;
    int crossed = 0, crossedAt = 0, crossedFrom = -1, crossedAtEnd = 0;
};
// `going` is told now and then how much of the time has gone, 0 to 1; false stops it
// there, and what comes back is of no use then.
std::vector<Settled> settle(const std::vector<Falling> &all, const Vec &gravity, double seconds, std::vector<Met> *met,
                            const std::function<bool(double)> &going = {});
std::vector<Flowed> flow(const std::vector<Falling> &all, const Vec &gravity, std::vector<Met> *met);

} // namespace physics
