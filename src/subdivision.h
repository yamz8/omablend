#pragma once

#include <QtGlobal>

#include "meshes.h"

// Catmull-Clark subdivision: the smoothing a Subdivision modifier applies,
// as a function from one mesh to the next so it can be tested without a
// window and evaluated again whenever the mesh under it changes.
//
// Each level turns every polygon of n corners into n quads, one at each
// corner, and moves the points toward the smooth surface the cage stands
// for. One level of a mesh with V vertices, E edges and F faces has
// V + E + F vertices, laid out so a caller can find its way back:
//
//   - first the mesh's own vertices, one for one and in their order, each
//     moved to its new place;
//   - then one point on each edge, in the order of the edges sorted by
//     their lower vertex then their higher (the order meshEdges() gives for
//     a valid mesh);
//   - then one point in the middle of each face, in the order of the faces.
//
// The quads come face by face, in the order of the faces, and within a face
// corner by corner from its first: {corner, its edge to the next corner,
// the face's middle, its edge from the previous corner}. Each turns the way
// its face turned, so the normals keep pointing the way they did. The same
// mesh always gives the same result, to the bit: nothing depends on the
// order of a hash.
//
// The rules where a mesh is not a closed surface:
//
//   - An edge with one face is a boundary. Its point is its midpoint, and a
//     vertex with two boundary edges moves only along them, to 3/4 of
//     itself and 1/8 of each neighbour along the boundary. An open outline
//     shrinks to a smooth curve that stays where the outline was, rather
//     than being pulled in toward the inside; a plane's corners round off.
//   - An edge with three or more faces, which no solid has, is treated as a
//     boundary of each: a crease, sharp, its point the midpoint.
//   - A vertex where only one boundary or crease edge ends is smoothed as
//     if it had none, and one where three or more meet stays where it is:
//     the usual rules for a dart and a corner.
//   - A face is subdivided only if it has three or more corners, each a
//     vertex that exists, none twice. Neighbouring corners that repeat are
//     merged first, so {0, 1, 1, 2} is the triangle {0, 1, 2}; a face that
//     is still out of shape after that is left out of the result. A vertex
//     no face kept uses stays where it was, unused, so the vertices still
//     line up one for one.

// Levels above this are taken as this: each level has four times the faces
// of the last, and a fifth would turn a sphere into half a million quads.
constexpr int maxSubdivisionLevel = 4;

// The mesh subdivided levels times, the levels clamped to 0 through
// maxSubdivisionLevel. Level 0 is the mesh itself, untouched, even when it
// has faces the first level would leave out.
PolyMesh subdivided(const PolyMesh &mesh, int levels);

// How many faces subdivided(mesh, levels) has, counted without making it:
// the corners of the faces the first level keeps, times four for each level
// after it. A caller can check this against a limit before paying for the
// result.
qsizetype subdividedFaceCount(const PolyMesh &mesh, int levels);

// How many vertices subdivided(mesh, levels) has, counted without making
// it: each level adds a point on every edge and in every face to the
// vertices it had. Like the face count, it lets a caller check a limit
// first, as a mesh can carry vertices no face uses.
qsizetype subdividedVertexCount(const PolyMesh &mesh, int levels);

// The highest level from 0 up to levels (clamped as above) whose result has
// at most maxFaces faces. Level 0 is always allowed, even for a mesh that is
// already over the limit, since it costs nothing.
int subdivisionLevelWithin(const PolyMesh &mesh, int levels, qsizetype maxFaces);

// subdivided(mesh, subdivisionLevelWithin(mesh, levels, maxFaces)), with
// the level it stopped at in *levelUsed if given.
PolyMesh subdividedWithin(const PolyMesh &mesh, int levels, qsizetype maxFaces, int *levelUsed = nullptr);
