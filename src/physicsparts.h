#pragma once

#include <vector>

#include "physics.h"

// What the parts of the physics share: how two shapes with no hollows touch.

namespace physics {

// A triangle of a surface, and which of its edges are really there: one with a
// flat neighbour is no edge, and must not catch what slides over it.
struct Triangle {
    Vec corner[3];
    Vec normal;
    bool sharp[3] = {true, true, true}; // From corner i to the next.
    int next[3] = {-1, -1, -1};         // The triangle on the other side of it,
    double bend[3] = {-1, -1, -1};      // and how alike the two look, 1 for flat or bent inward.
    int point[3] = {0, 0, 0};           // Corners in one place have one number.
    int from = 0;                       // Which it was of the triangles given.
};
// The surface's triangles, less those of no size. shut says whether every
// edge has a triangle on both sides, so that there is an inside.
std::vector<Triangle> trianglesOf(const std::vector<Vec> &corners, bool *shut = nullptr);

// A shape as it lies in the world, or a triangle, which lies as it is.
struct Lying {
    const Convex *shape = nullptr;
    const Triangle *triangle = nullptr;
    Mat turn;
    Vec at;
    Vec centre() const;
    Vec support(const Vec &way) const;
    Vec coreSupport(const Vec &way) const;
    double size() const;
};

struct Touch {
    Vec onA, onB; // In the world.
    double gap = 0;
    Vec goes;     // How fast the surface of B itself goes there, where it bends.
};

struct Touching {
    Vec normal; // From B to A.
    double gap = 0;
    int count = 0;
    Touch touch[4];
};

// Where A and B touch or are closer than reach. False when they aren't, with a
// distance they are at least apart in `gap`.
bool touching(const Lying &a, const Lying &b, double reach, Touching *found);

// Leaves the four that hold best of a list.
void keepFour(std::vector<Touch> *touches, const Vec &normal);

Vec nearestOn(const Vec &p, const Vec &a, const Vec &b, const Vec &c, double weights[3]);

} // namespace physics
