#pragma once

#include <QHash>
#include <QVector>

#include "meshshape.h"

// The bevel under both bevelEdges() and the Bevel modifier (edgemodifiers.h).

struct BevelAsk {
    // The faces to cut back. With `regions` they are outlines instead: those
    // of one number bound one flat face together, the first of them outside
    // and the others, which go the other way round, its holes.
    PolyMesh mesh;
    QVector<int> regions;
    QVector<QVector3D> normals; // Of the outlines, given with regions.
    // The edges, each with the share of the width that it gets.
    QHash<MeshEdge, float> shares;
    float width = 0;
    int segments = 1;
    // Where the full width has no room, whether only the corners there give
    // way, so the bevel narrows toward them, or all of it does alike.
    bool locally = false;
};

struct BevelCut {
    ShapeResult shape; // Without attributes; its first faces are the mesh's.
    // The corners that got less than the full width, and what share of it.
    QHash<int, float> held;
};

BevelCut bevelCut(const BevelAsk &ask);
