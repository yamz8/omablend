#pragma once

#include <QMatrix4x4>
#include <QSet>

#include "meshshape.h"

// What is done to each face by itself, as to panels, tiles, keys and windows,
// where insetFaces() and extrudeFaces() take faces that share an edge together.
// `omablend edit` and the recipes' nodes both use them.

// Each face drawn in from its own edge and then lifted out by amount, or pushed
// in when that is below 0. The faces keep their numbers and are the result's
// `faces`; what is round them comes after the others. An inset a face has no
// room for is refused, with how much there is room for. Straight has the border
// stay flat and the sides upright; without it the sides slope from the one edge
// to the other.
ShapeResult raiseEach(const PolyMesh &mesh, const QSet<int> &faces, float inset, float amount, bool straight = false);

// How faces are cut up: into so many across and up, or into pieces about so
// large when size is above 0.
struct FaceGrid {
    static constexpr int most = 1000;
    int across = 1, up = 1;
    float size = 0;
};
// Each face with four corners cut into rows and columns. Seen from the space
// `into` puts the mesh in, up is upright on a wall, and along Z on what lies
// flat; across is the other way. Points along a straight side are no corners of
// it, so a face beside one that was cut before can be cut as well. The first
// piece keeps the face's number and the rest come after all others; `faces` are
// all of them. The faces round them get the points on their edges, so a closed
// mesh stays closed. *left gets how many of the faces haven't four corners, or
// are bent in on themselves, and were left whole. More than `limit` faces in all
// is refused.
ShapeResult divideFaces(const PolyMesh &mesh, const QSet<int> &faces, const FaceGrid &grid, const QMatrix4x4 &into, qint64 limit, int *left);
