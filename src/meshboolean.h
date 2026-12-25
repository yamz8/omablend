#pragma once

#include "meshes.h"
#include "meshshape.h"

// Joining solids, and cutting them by one another.
//
// Every decision about which side of what a point lies on is made exactly,
// in whole numbers, so solids that share a face, an edge or a corner, or
// that only just touch, come out as they should rather than by luck. Both
// are put on a grid of about a thirty-millionth of their size first (their
// size being how far they reach from the origin). Then anything closer
// together than about four millionths of it is taken to touch, so a cutter
// turned and moved to lie flush with a surface is flush, and no skin is left
// over it. Solids that are off by just about that much are tried with a
// finer or coarser measure, up to a sixteen-thousandth, until the result
// closes up and holds what it should.

enum class BooleanKind { Union, Difference, Intersection };

// a and b joined, a with b cut out of it, or what they have in common, both
// given in the same space. Each must be closed, with no border, or there is
// no inside to tell; one may be in several parts, and parts that overlap
// count once. A solid whose faces point inward is turned out first.
//
// Faces nothing cut stay the polygons they were. What is left of a cut one
// is joined up again into as few polygons as it takes, with faces of the
// other solid that carry straight on from it, as long as they wear the same
// material, by the numbers both have in "material" (see materialparts.h).
// `faces` are those that came
// from b alone: the walls of a hole it cut, say. It is an error for nothing
// to be left.
ShapeResult meshBoolean(const PolyMesh &a, const PolyMesh &b, BooleanKind kind);
