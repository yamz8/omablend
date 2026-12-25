#pragma once

#include <QString>

#include "meshes.h"

// The shapes that the Bevel and Solidify modifiers make (see modifiers.h),
// each a function from one mesh to the next in the mesh's own units.

struct BevelOptions {
    float width = 0.05f; // From each edge, along the faces beside it.
    int segments = 1;
    // Which edges: those whose faces turn by more than this many degrees, or,
    // with a name, those that have a value above 0 in this attribute on the
    // edges, which is the share of the width each gets.
    float angle = 30;
    QString marks;
    // How much the result may have at most; fewer segments are made to stay
    // within it.
    qint64 mostFaces = 250000, mostVertices = 1000000;
};

struct SolidifyOptions {
    float thickness = 0.05f;
    // Which side of the surface the wall is on: -1 behind it, 1 in front of
    // it, 0 half each, or anything between.
    float side = -1;
    bool rims = true; // Whether the open edges are closed between the walls.
    // Whether the walls stay the thickness apart where faces meet, so a corner
    // moves further than a flat does, or every point moves as far.
    bool even = true;
};

struct EdgeResult {
    enum Came {
        Made,
        NoEdges, // There is none to bevel, so the mesh is as it was.
        NoMarks, // Nothing on the edges has the name.
        TooMany, // A limit stopped it, or had it make fewer segments.
        Failed,  // The mesh is as it was.
    };
    PolyMesh mesh;
    Came came = Made;
    // The least share of the width or thickness that some corner got: below 1
    // where the whole of it would have run into something.
    float least = 1;
};

// Cuts the edges back as bevelEdges() does, but for a mesh nobody chose the
// edges of by hand, and so with less to go wrong: flat faces that only a cut
// has split are taken as one where the split is in the way, faces with no
// width at all are passed over, and where the width has no room only the
// corners there give way. A closed mesh stays closed.
EdgeResult bevelled(const PolyMesh &mesh, const BevelOptions &options);

// The mesh as two walls, the one in front first and with the mesh's own
// vertices and faces in their order, then the one behind, turned round, then
// the rims. One with open edges becomes a closed solid, and one that was
// closed gets a hollow inside. Where a face has no room to move so far, its
// corners are drawn together or move less, rather than turning it over.
EdgeResult solidified(const PolyMesh &mesh, const SolidifyOptions &options);
