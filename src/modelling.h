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

// The edges between these faces and the others.
QSet<MeshEdge> outlineOf(const PolyMesh &mesh, const QSet<int> &faces);
// The mesh with these edges of its own marked in the flag attribute of this name,
// or unmarked. One that then marks none is gone.
PolyMesh withEdgesMarked(const PolyMesh &mesh, const QString &name, const QSet<MeshEdge> &edges, bool mark);

// The faces turned toward a side of the scene: "top", "bottom", "left",
// "right", "front" (+Z, toward the front view), "back", or "all".
const QStringList &sideNames();
QSet<int> facesToward(const SceneObject &object, const QString &side);

// Whether the object's own modifiers may stay on it when it is combined, as
// working on the result they come to the same: only cuts do, for a cut or for
// keeping what is inside. A copy, a mirror or a smoothing would do to the
// others' shapes what it does to its own, so those are baked first.
bool modifiersCanStay(const SceneObject &object, BooleanKind kind);
// The last one to bake where they can't: a skin after it stays, as the weights are
// in the mesh that is baked.
int lastToBake(const SceneObject &object);
// The object joined with, cut by or kept only inside the others, all as they
// stand in the scene with their modifiers; its own are left out where they can
// stay on it. In the object's own space. `parts` are then the object's parts
// that the result's faces are numbered by, those that came along among them.
ShapeResult combined(const SceneObject &object, const QVector<SceneObject> &others, BooleanKind kind, Modifier::Wears wears,
                     QVector<MaterialPart> *parts);
bool booleanFromName(const QString &name, BooleanKind *kind);
