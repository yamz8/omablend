#pragma once

#include <QVector3D>
#include <QtGlobal>

#include <array>
#include <functional>
#include <vector>

#include "meshes.h"

// The surface between the inside and the outside of a solid told by the nodes
// of a grid, in quads: what a remesh and a blend have in common.

struct GridNodes {
    std::array<int, 3> count{}; // Along x, y and z.
    std::vector<quint64> in;    // A bit for each: whether it is inside. None on the grid's border may be.

    qint64 total() const { return qint64(count[0]) * count[1] * count[2]; }
    qint64 at(int x, int y, int z) const { return x + qint64(count[0]) * (y + qint64(count[1]) * z); }
    bool isIn(qint64 node) const { return in[size_t(node >> 6)] >> (node & 63) & 1; }
};

// Where the surface passes between a node and the next along an axis, in cells
// from the grid's first node, when it goes in there, or out. Asked by several
// threads at once.
using GridCrossing = std::function<float(int axis, const std::array<int, 3> &node, bool goesIn)>;

// A quad round every edge of the grid that goes through the surface, facing
// out, between points in the cells, each at the middle of where its cell's
// edges go through: in cells from the first node. All of it is closed and no
// edge has more than two faces, for which a few nodes may be taken out. Empty
// when nothing is inside.
PolyMesh gridSurface(GridNodes *nodes, const GridCrossing &crossing);

// Draws every point of a mesh of quads this share of the way towards the
// middle of those it has edges with, and then has `settled` put it back on the
// surface: given its number, where it was and where it would go.
void easeQuads(PolyMesh *mesh, float share, const std::function<QVector3D(qsizetype, const QVector3D &was, const QVector3D &to)> &settled);
