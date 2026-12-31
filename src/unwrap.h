#pragma once

#include <QString>

#include "meshes.h"

// Lays a mesh's surface out flat for a texture. The surface is parted into
// islands, each flattened with as little stretching as it can be, and all
// packed into the square from 0 to 1 at one scale, none over another.
//
// It parts along the edges marked in the flag attribute "seam", and where
// that isn't enough for a piece to lie flat, by which way its faces look.
// A face is never parted: a corner holds one coordinate.
struct UnwrapOptions {
    // How far, in degrees, a face may lean from its island's direction.
    // More makes fewer islands, stretched more. A piece bounded by seams
    // that lies flat without overlapping is kept whole whatever it leans.
    float angle = 66;
    // The least space between islands, as a part of the square's side.
    float margin = 0.01f;
};

struct Unwrapped {
    PolyMesh mesh; // With its coordinates in the "uv" attribute.
    QString error; // In English, when it can't be done.
    int islands = 0;
    // How much of the square the islands cover, 0 to 1.
    float coverage = 0;
    // How much longer the surface is one way than the other, on average,
    // for a square drawn on the texture: 1 is not stretched at all.
    float stretch = 1;
    bool ok() const { return error.isEmpty(); }
};

inline const QString seamName = QStringLiteral("seam");

Unwrapped unwrapped(const PolyMesh &mesh, const UnwrapOptions &options = {});

// A layout for pictures. Charts of faces that look one way are projected along
// that way, at their size, and packed as unwrapped() packs. A chart may
// stretch, but no face is given less than about half the texels per length of
// one looking straight along, and two faces of a chart are not laid on each
// other. A mesh of few faces is given to unwrapped(), which is already quick
// there and leaves fewer seams. The same mesh always gives the same layout.
Unwrapped charted(const PolyMesh &mesh, const UnwrapOptions &options = {});

// Checks the last charted() on this thread made, so a test can bound the cost
// without a clock. Zero when the mesh was small enough to keep unwrapped().
qint64 chartWork();
