#pragma once

#include <functional>

#include "unwrap.h"
#include "backend.h"
#include "meshboolean.h"
#include "meshshape.h"

// meshshape.h's and meshboolean.h's operations on the scene's objects, for
// the window's tools and `omablend edit` alike. Those work in a mesh's own
// space; here a width is in scene units, whatever the object's scale is.

// The operation done on the mesh as large as the object shows it, and the
// result put back at the mesh's own size, so a bevel on a cube stretched into
// a table top is as wide along it as across it.
ShapeResult shapedAtScale(const SceneObject &object, const std::function<ShapeResult(const PolyMesh &)> &shape);

// The object's mesh laid out for a texture as large as the object shows it,
// so the image isn't stretched where its scale is uneven.
Unwrapped unwrappedAtScale(const SceneObject &object, const UnwrapOptions &options = {});

// The edges where two faces meet at more than this many degrees: what "the
// edges" of a thing usually means, and never the seams of a smooth surface.
QSet<MeshEdge> sharpEdges(const SceneObject &object, float degrees = 30);

// The faces turned toward a side of the scene: "top", "bottom", "left",
// "right", "front" (+Z, toward the front view), "back", or "all".
const QStringList &sideNames();
QSet<int> facesToward(const SceneObject &object, const QString &side);

// The object's stored mesh joined with, cut by or kept only inside the
// others, as they stand in the scene with their modifiers; its own modifiers
// stay on it and work on the result. In the object's own space.
ShapeResult combined(const SceneObject &object, const QVector<SceneObject> &others, BooleanKind kind);
bool booleanFromName(const QString &name, BooleanKind *kind);
