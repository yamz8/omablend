#pragma once

#include <QString>
#include <QVector3D>
#include <QVector>
#include <memory>

#include "meshes.h"

struct SceneObject;

// A modifier changes how an object's mesh is drawn, exported and picked
// without changing the mesh itself, which edit mode goes on editing. An
// object keeps an ordered list of them, applied first to last.
//
// Mirror adds a copy of the mesh reflected about the object's own origin
// along each of its chosen axes, X, then Y, then Z, each axis mirroring
// what the ones before it made. A copy's faces are wound the other way, so
// they still face out. A vertex lying on the mirror plane, within
// mirrorWeld of it, is shared by the copy rather than doubled, so half a
// shape whose open side lies on the plane mirrors into a closed one with no
// seam; a face lying wholly on the plane isn't copied, as its copy would be
// the same face turned over.
//
// Array adds count - 1 copies of the mesh, copy i moved i * offset. The
// offset is in scene units along the object's own axes, so the object's
// scale is taken out of it: in the mesh's own space copy i moves
// i * offset / scale, and an axis scaled to nothing moves none. A table leg
// scaled to 0.1 across with an offset of 2.2 has its copy 2.2 units away.
struct Modifier {
    enum Type { Mirror, Array };

    Type type = Mirror;
    bool enabled = true;
    // A mirror's axes, X, Y and Z.
    bool axes[3] = {true, false, false};
    // An array's copies, counting the original, and the step between them.
    int count = 2;
    QVector3D offset{1, 0, 0};

    bool operator==(const Modifier &other) const {
        return type == other.type && enabled == other.enabled && axes[0] == other.axes[0]
            && axes[1] == other.axes[1] && axes[2] == other.axes[2] && count == other.count && offset == other.offset;
    }
    bool operator!=(const Modifier &other) const { return !(*this == other); }
};

// The limits. An array of 100 is far more than a scene needs; more
// modifiers on one object than maxModifiers are refused, as is an offset
// further than maxArrayOffset. Arrays stacked on arrays multiply, so the
// evaluated mesh is capped too: evaluation stops adding copies once the
// next one would take it past maxEvaluatedFaces faces or
// maxEvaluatedVertices vertices, and says it was cut short.
constexpr int maxModifiers = 16;
constexpr int maxArrayCount = 100;
constexpr float maxArrayOffset = 10000;
constexpr int maxEvaluatedFaces = 250000;
constexpr int maxEvaluatedVertices = 1000000;
// How near the mirror plane a vertex must be, in the mesh's own units, to
// be welded to its copy.
constexpr float mirrorWeld = 1e-4f;

// "mirror" and "array", as files and QML name them; false for anything else.
QString modifierTypeName(Modifier::Type type);
bool modifierTypeFromName(const QString &name, Modifier::Type *type);

// The enabled modifiers of the list applied to base, in order, for an
// object of this scale. The result starts with base's vertices and faces in
// their own order, the copies after them, so a vertex or face number of the
// base names the same one in the result. cut, if given, says whether a
// limit stopped it adding copies.
PolyMesh applyModifiers(const PolyMesh &base, const QVector<Modifier> &modifiers, const QVector3D &scale,
                        bool *cut = nullptr);

// The object's mesh as drawn, exported and picked: its own mesh with its
// modifiers applied. With none enabled it is the object's mesh itself,
// sharing its data. The result is kept with the object and worked out again
// only when its mesh, its modifiers or its scale change.
PolyMesh evaluatedMesh(const SceneObject &object, bool *cut = nullptr);

// What evaluatedMesh() keeps with an object: the inputs it was worked out
// from, to tell whether it still holds, and the result.
struct EvaluatedMeshCache {
    PolyMesh base;
    QVector<Modifier> modifiers;
    QVector3D scale;
    PolyMesh result;
    bool cut = false;
};
