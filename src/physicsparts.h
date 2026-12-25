#pragma once

#include <vector>

#include "physics.h"

// What the parts of the physics share: how two shapes with no hollows touch.

namespace physics {

// The corners of a triangle a body can touch, and which of its edges are
// really there: one with a flat neighbour is no edge, and must not catch what slides over it.
struct Triangle {
    Vec corner[3];
    Vec normal;
    bool sharp[3] = {true, true, true}; // From corner i to the next.
};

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
