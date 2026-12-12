#include "modifiers.h"

#include <algorithm>
#include <cmath>

#include "backend.h"

QString modifierTypeName(Modifier::Type type) { return type == Modifier::Array ? "array" : "mirror"; }

bool modifierTypeFromName(const QString &name, Modifier::Type *type) {
    if (name == "mirror")
        *type = Modifier::Mirror;
    else if (name == "array")
        *type = Modifier::Array;
    else
        return false;
    return true;
}

namespace {

// Whether a mesh this big can grow by so many more vertices and faces and
// stay within the limits; worked out in 64 bits, as a stack of arrays can
// ask for more than an int holds.
bool fits(const PolyMesh &mesh, qint64 moreVertices, qint64 moreFaces) {
    return qint64(mesh.vertices.size()) + moreVertices <= maxEvaluatedVertices
        && qint64(mesh.faces.size()) + moreFaces <= maxEvaluatedFaces;
}

// The mesh and its reflection along one axis, as Modifier describes.
void mirror(PolyMesh *mesh, int axis, bool *cut) {
    const qsizetype vertexCount = mesh->vertices.size(), faceCount = mesh->faces.size();
    QVector<int> copyOf(vertexCount);
    QVector<QVector3D> added;
    for (qsizetype v = 0; v < vertexCount; ++v) {
        const QVector3D &point = mesh->vertices[v];
        if (std::abs(point[axis]) <= mirrorWeld) {
            copyOf[v] = int(v);
            continue;
        }
        QVector3D reflected = point;
        reflected[axis] = -reflected[axis];
        copyOf[v] = int(vertexCount + added.size());
        added << reflected;
    }
    QVector<QVector<int>> faces;
    for (qsizetype f = 0; f < faceCount; ++f) {
        const QVector<int> &face = mesh->faces[f];
        if (std::all_of(face.cbegin(), face.cend(), [&](int v) { return copyOf[v] == v; }))
            continue;
        // Reversed, so the reflected face still faces out.
        QVector<int> reversed;
        reversed.reserve(face.size());
        for (qsizetype c = face.size() - 1; c >= 0; --c)
            reversed << copyOf[face[c]];
        faces << reversed;
    }
    if (!fits(*mesh, added.size(), faces.size())) {
        *cut = true;
        return;
    }
    mesh->vertices += added;
    mesh->faces += faces;
}

// The mesh and count - 1 copies of it, each a step further along.
void array(PolyMesh *mesh, const Modifier &modifier, const QVector3D &scale, bool *cut) {
    const qsizetype vertexCount = mesh->vertices.size(), faceCount = mesh->faces.size();
    if (faceCount == 0 || modifier.count <= 1)
        return;
    QVector3D step;
    for (int i = 0; i < 3; ++i)
        step[i] = scale[i] == 0 ? 0 : modifier.offset[i] / scale[i];
    qint64 copies = modifier.count - 1;
    // As many as fit, the rest left out.
    const qint64 room = std::min((maxEvaluatedVertices - qint64(vertexCount)) / qint64(std::max<qsizetype>(vertexCount, 1)),
                                 (maxEvaluatedFaces - qint64(faceCount)) / qint64(faceCount));
    if (room < copies) {
        *cut = true;
        copies = std::max<qint64>(room, 0);
    }
    mesh->vertices.reserve(vertexCount * (copies + 1));
    mesh->faces.reserve(faceCount * (copies + 1));
    for (qint64 i = 1; i <= copies; ++i) {
        const QVector3D move = step * float(i);
        const int shift = int(vertexCount * i);
        for (qsizetype v = 0; v < vertexCount; ++v)
            mesh->vertices << mesh->vertices[v] + move;
        for (qsizetype f = 0; f < faceCount; ++f) {
            QVector<int> face = mesh->faces[f];
            for (int &corner : face)
                corner += shift;
            mesh->faces << face;
        }
    }
}

bool anyEnabled(const QVector<Modifier> &modifiers) {
    return std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &m) { return m.enabled; });
}

} // namespace

PolyMesh applyModifiers(const PolyMesh &base, const QVector<Modifier> &modifiers, const QVector3D &scale, bool *cut) {
    bool stopped = false;
    PolyMesh mesh = base;
    for (const Modifier &modifier : modifiers) {
        if (!modifier.enabled)
            continue;
        if (modifier.type == Modifier::Mirror) {
            for (int axis = 0; axis < 3; ++axis)
                if (modifier.axes[axis])
                    mirror(&mesh, axis, &stopped);
        } else {
            array(&mesh, modifier, scale, &stopped);
        }
    }
    if (cut)
        *cut = stopped;
    return mesh;
}

PolyMesh evaluatedMesh(const SceneObject &object, bool *cut) {
    if (cut)
        *cut = false;
    if (!object.hasMesh() || !anyEnabled(object.modifiers))
        return object.mesh;
    const std::shared_ptr<const EvaluatedMeshCache> &kept = object.evaluated;
    // Comparing with a mesh that shares its data is instant, so a cache
    // that still holds costs next to nothing to confirm.
    if (!kept || kept->scale != object.scale || kept->modifiers != object.modifiers || kept->base != object.mesh) {
        auto fresh = std::make_shared<EvaluatedMeshCache>();
        fresh->base = object.mesh;
        fresh->modifiers = object.modifiers;
        fresh->scale = object.scale;
        fresh->result = applyModifiers(object.mesh, object.modifiers, object.scale, &fresh->cut);
        object.evaluated = fresh;
    }
    if (cut)
        *cut = object.evaluated->cut;
    return object.evaluated->result;
}
