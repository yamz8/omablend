#pragma once

#include <QString>
#include <QVector2D>
#include <QVector3D>
#include <QVector>

#include "meshes.h"

// Texture coordinates made for any mesh, with nothing for the user to
// unwrap, at a real size: one tile covers `size` scene units on the
// surface whatever the object's scale, so a plank keeps its grain when its
// box is stretched.
//
// Why this way: the coordinates are baked into the geometry by projection,
// rather than worked out in a triplanar shader, because glTF and OBJ can
// carry baked coordinates and must show what the window shows, because a
// normal map needs tangents, which baked coordinates give, and because
// objects without a texture then keep exactly the geometry, and the
// pixels, they had. Each face is projected on its own:
//
// - Box projection, for most meshes: a face is projected along the axis
//   its normal is nearest, in the object's scaled space, so a box's six
//   sides each show the image flat and unstretched, with the seams on its
//   edges, where they don't show. On a rounded mesh (a subdivided cube) the
//   seams fall where the faces turn past 45 degrees.
// - A sphere, and a cylinder's or cone's side, still shaped as their kind
//   made them, wrap the image around instead, with one seam at the back
//   (-Z) and a whole number of tiles around so it meets itself; a sphere's
//   poles pinch, as a globe's do. Their caps are projected from above.
//
// The grain: on each face, the image's horizontal (U) runs along the longer
// of the object's two sides in that face's plane, when one is clearly
// longer (by a quarter), so wood runs along a plank or a table leg. On the
// level, or for a pattern with an up (bricks, tiles: `upright`), a wall's
// U stays horizontal. The image is never seen mirrored from outside.
// `rotation` turns it on the surface, counter-clockwise in degrees.
struct TextureMapping {
    QString kind;          // The object's kind, for the sphere and cylinder wraps.
    QVector3D scale{1, 1, 1};
    float size = 1;        // Scene units per tile.
    float rotation = 0;    // Degrees.
    bool upright = false;
};

// The attribute (see attribute.h) that holds a mesh's own texture
// coordinates: a vector2 on its corners, U along the image and V up it.
inline const QString uvName = QStringLiteral("uv");
// That attribute, or null for a mesh that has none, whose coordinates are
// worked out from its shape.
const Attribute *ownTextureCoordinates(const PolyMesh &mesh);

// One coordinate per corner of each face (result[face][corner]), in tiles:
// 1 is one tile across. V runs up the image.
QVector<QVector<QVector2D>> textureCoordinates(const PolyMesh &mesh, const TextureMapping &mapping);

// triangulate() with those coordinates and their tangents.
Mesh triangulateTextured(const PolyMesh &mesh, Shading shading, const TextureMapping &mapping);
