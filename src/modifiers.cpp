#include "modifiers.h"

#include "attributes.h"

#include <QMultiHash>
#include <QMutex>
#include <algorithm>
#include <cmath>

#include "backend.h"

QString modifierTypeName(Modifier::Type type) {
    switch (type) {
    case Modifier::Array: return QStringLiteral("array");
    case Modifier::Subdivision: return QStringLiteral("subdivision");
    case Modifier::Mirror: break;
    }
    return QStringLiteral("mirror");
}

bool modifierTypeFromName(const QString &name, Modifier::Type *type) {
    if (name == "mirror")
        *type = Modifier::Mirror;
    else if (name == "array")
        *type = Modifier::Array;
    else if (name == "subdivision")
        *type = Modifier::Subdivision;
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
    Origins origins = Origins::same(*mesh);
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
        origins.addVertex(int(v));
    }
    FaceList faces;
    for (qsizetype f = 0; f < faceCount; ++f) {
        const Face face = mesh->faces[f];
        if (std::all_of(face.cbegin(), face.cend(), [&](int v) { return copyOf[v] == v; }))
            continue;
        // Reversed, so the reflected face still faces out.
        QVector<int> reversed;
        reversed.reserve(face.size());
        for (qsizetype c = face.size() - 1; c >= 0; --c)
            reversed << copyOf[face[c]];
        faces << reversed;
        origins.addFace(int(f));
    }
    if (!fits(*mesh, added.size(), faces.size())) {
        *cut = true;
        return;
    }
    const PolyMesh before = *mesh;
    mesh->vertices += added;
    mesh->faces += faces;
    carry(before, mesh, origins);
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
    const PolyMesh before = *mesh;
    Origins origins = Origins::same(before);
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
        for (qsizetype v = 0; v < vertexCount; ++v)
            origins.addVertex(int(v));
        for (qsizetype f = 0; f < faceCount; ++f)
            origins.addFace(int(f));
    }
    carry(before, mesh, origins);
}

// The mesh subdivided, at the highest level up to the one asked for whose
// result stays within the limits, found from the counts before any of it is
// made.
void subdivide(PolyMesh *mesh, int levels, bool *cut, bool *subdividedOut) {
    levels = qBound(0, levels, maxSubdivisionLevel);
    int level = subdivisionLevelWithin(*mesh, levels, maxEvaluatedFaces);
    while (level > 0 && subdividedVertexCount(*mesh, level) > maxEvaluatedVertices)
        --level;
    if (level < levels)
        *cut = true;
    if (level == 0)
        return;
    *mesh = subdivided(*mesh, level);
    *subdividedOut = true;
}

bool anyEnabled(const QVector<Modifier> &modifiers) {
    return std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &m) { return m.enabled; });
}

} // namespace

PolyMesh applyModifiers(const PolyMesh &base, const QVector<Modifier> &modifiers, const QVector3D &scale, bool *cut,
                        bool *subdividedOut) {
    bool stopped = false, smoothed = false;
    PolyMesh mesh = base;
    for (const Modifier &modifier : modifiers) {
        if (!modifier.enabled)
            continue;
        switch (modifier.type) {
        case Modifier::Mirror:
            for (int axis = 0; axis < 3; ++axis)
                if (modifier.axes[axis])
                    mirror(&mesh, axis, &stopped);
            break;
        case Modifier::Array:
            array(&mesh, modifier, scale, &stopped);
            break;
        case Modifier::Subdivision:
            subdivide(&mesh, modifier.levels, &stopped, &smoothed);
            break;
        }
    }
    if (cut)
        *cut = stopped;
    if (subdividedOut)
        *subdividedOut = smoothed;
    return mesh;
}

namespace {
// What objects have worked out lately, found by the mesh it was made from, so
// a thousand copies of one chair smooth it once. Only looked at while an
// object still holds the result, so nothing is kept for its own sake.
struct Lately {
    QMutex mutex;
    QMultiHash<const void *, std::weak_ptr<const EvaluatedMeshCache>> results;
    qsizetype tidyAt = 256;
};
Lately &lately() {
    static Lately all;
    return all;
}

std::shared_ptr<const EvaluatedMeshCache> keptLike(const SceneObject &object) {
    Lately &all = lately();
    const QMutexLocker lock(&all.mutex);
    const void *base = object.mesh.vertices.constData();
    for (auto it = all.results.constFind(base); it != all.results.constEnd() && it.key() == base; ++it)
        if (const auto kept = it.value().lock(); kept && kept->scale == object.scale && kept->modifiers == object.modifiers
            && kept->base == object.mesh)
            return kept;
    return nullptr;
}

void keep(const std::shared_ptr<const EvaluatedMeshCache> &made) {
    Lately &all = lately();
    const QMutexLocker lock(&all.mutex);
    if (all.results.size() >= all.tidyAt) {
        all.results.removeIf([](const auto &entry) { return entry.value().expired(); });
        all.tidyAt = std::max<qsizetype>(256, 2 * all.results.size());
    }
    all.results.insert(made->base.vertices.constData(), made);
}
} // namespace

PolyMesh evaluatedMesh(const SceneObject &object, bool *cut) {
    if (cut)
        *cut = false;
    if (!object.hasMesh() || !anyEnabled(object.modifiers))
        return object.mesh;
    const std::shared_ptr<const EvaluatedMeshCache> &kept = object.evaluated;
    // Comparing with a mesh that shares its data is instant, so a cache
    // that still holds costs next to nothing to confirm.
    if (!kept || kept->scale != object.scale || kept->modifiers != object.modifiers || kept->base != object.mesh) {
        if (auto like = keptLike(object)) {
            object.evaluated = like;
            if (cut)
                *cut = like->cut;
            return like->result;
        }
        auto fresh = std::make_shared<EvaluatedMeshCache>();
        fresh->base = object.mesh;
        fresh->modifiers = object.modifiers;
        fresh->scale = object.scale;
        fresh->result = applyModifiers(object.mesh, object.modifiers, object.scale, &fresh->cut, &fresh->subdivided);
        object.evaluated = fresh;
        keep(fresh);
    }
    if (cut)
        *cut = object.evaluated->cut;
    return object.evaluated->result;
}

Shading drawnShading(const SceneObject &object) {
    const Shading chosen = object.material.shading;
    if (chosen != Shading::Auto || !object.hasMesh() || !anyEnabled(object.modifiers))
        return chosen;
    evaluatedMesh(object);
    return object.evaluated && object.evaluated->subdivided ? Shading::Smooth : chosen;
}
