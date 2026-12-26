#include "modelling.h"

#include <QtMath>
#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "meshes.h"
#include "picking.h"

namespace {
// The normal of a polygon that needn't be flat (Newell), as long as twice
// its area.
QVector3D normalOf(const QVector<QVector3D> &points, const QVector<int> &face) {
    QVector3D normal;
    for (qsizetype i = 0; i < face.size(); ++i)
        normal += QVector3D::crossProduct(points[face[i]], points[face[(i + 1) % face.size()]]);
    return normal;
}

QVector<QVector3D> inScene(const SceneObject &object) {
    const QMatrix4x4 place = objectTransform(object);
    QVector<QVector3D> points;
    points.reserve(object.mesh.vertices.size());
    for (const QVector3D &vertex : object.mesh.vertices)
        points << place.map(vertex);
    return points;
}

// 1 where the object is turned inside out by a scale below zero, or -1.
float facing(const SceneObject &object) { return object.scale.x() * object.scale.y() * object.scale.z() < 0 ? -1.f : 1.f; }
} // namespace

ShapeResult shapedAtScale(const SceneObject &object, const std::function<ShapeResult(const PolyMesh &)> &shape) {
    // Which way round doesn't matter to a width, so only sizes are used and
    // the faces keep facing as they did.
    const QVector3D scale(std::abs(object.scale.x()), std::abs(object.scale.y()), std::abs(object.scale.z()));
    if (scale.x() < 1e-6f || scale.y() < 1e-6f || scale.z() < 1e-6f) {
        ShapeResult flat;
        flat.error = "its scale is 0 along an axis, which leaves it no shape to work on";
        return flat;
    }
    if (scale == QVector3D(1, 1, 1))
        return shape(object.mesh);
    PolyMesh sized = object.mesh;
    for (QVector3D &vertex : sized.vertices)
        vertex *= scale;
    if (!sized.shapes.isEmpty()) {
        QMatrix4x4 larger;
        larger.scale(scale);
        transformShapes(&sized, larger);
    }
    ShapeResult result = shape(sized);
    if (!result.mesh.shapes.isEmpty()) {
        QMatrix4x4 smaller;
        smaller.scale(QVector3D(1, 1, 1) / scale);
        transformShapes(&result.mesh, smaller);
    }
    for (qsizetype i = 0; i < result.mesh.vertices.size(); ++i) {
        // A vertex left where it was goes back exactly, not nearly.
        QVector3D &vertex = result.mesh.vertices[i];
        vertex = i < sized.vertices.size() && vertex == sized.vertices[i] ? object.mesh.vertices[i] : vertex / scale;
    }
    return result;
}

Unwrapped unwrappedAtScale(const SceneObject &object, const UnwrapOptions &options) {
    Unwrapped result;
    const ShapeResult laid = shapedAtScale(object, [&](const PolyMesh &mesh) {
        result = unwrapped(mesh, options);
        ShapeResult shape;
        shape.mesh = result.mesh;
        shape.error = result.error;
        return shape;
    });
    result.error = laid.error;
    // Only the coordinates are new; the shape is the object's own.
    result.mesh = object.mesh;
    if (laid.ok())
        result.mesh.attributes = laid.mesh.attributes;
    return result;
}

QSet<MeshEdge> sharpEdges(const SceneObject &object, float degrees) {
    const QVector<QVector3D> points = inScene(object);
    QHash<MeshEdge, QVector<QVector3D>> beside;
    for (const Face face : object.mesh.faces) {
        const QVector3D normal = unitVector(normalOf(points, face));
        for (qsizetype i = 0; i < face.size(); ++i)
            beside[makeEdge(face[i], face[(i + 1) % face.size()])] << normal;
    }
    const float limit = std::cos(qDegreesToRadians(degrees));
    QSet<MeshEdge> sharp;
    for (auto it = beside.cbegin(); it != beside.cend(); ++it)
        if (it->size() == 2 && QVector3D::dotProduct(it->at(0), it->at(1)) < limit)
            sharp.insert(it.key());
    return sharp;
}

QSet<MeshEdge> outlineOf(const PolyMesh &mesh, const QSet<int> &faces) {
    QSet<MeshEdge> of, others;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = std::as_const(mesh.faces)[f];
        QSet<MeshEdge> &to = faces.contains(f) ? of : others;
        for (qsizetype c = 0; c < face.size(); ++c)
            to.insert(makeEdge(face[c], face[(c + 1) % face.size()]));
    }
    return of & others;
}

PolyMesh withEdgesMarked(const PolyMesh &mesh, const QString &name, const QSet<MeshEdge> &edges, bool mark) {
    PolyMesh out = mesh;
    const QVector<MeshEdge> all = meshEdges(mesh);
    Attribute marks{name, AttributeOn::Edge, AttributeType::Flag, QVector<float>(all.size(), 0)};
    if (const Attribute *old = attributeNamed(mesh, name); old && old->isLike(marks))
        marks.values = old->values;
    for (const MeshEdge &edge : edges)
        if (const qsizetype at = edgeNumber(all, edge); at >= 0)
            marks.values[at] = mark ? 1 : 0;
    out.attributes.removeIf([&](const Attribute &old) { return old.name == name; });
    if (marks.values.contains(1.0f))
        out.attributes << marks;
    return out;
}

const QStringList &sideNames() {
    static const QStringList names{"top", "bottom", "left", "right", "front", "back", "all"};
    return names;
}

QSet<int> facesToward(const SceneObject &object, const QString &side) {
    static const QHash<QString, QVector3D> ways{{"top", {0, 1, 0}},   {"bottom", {0, -1, 0}}, {"left", {-1, 0, 0}},
                                                {"right", {1, 0, 0}}, {"front", {0, 0, 1}},   {"back", {0, 0, -1}}};
    const QVector<QVector3D> points = inScene(object);
    const QVector3D way = ways.value(side) * facing(object);
    const float limit = std::cos(qDegreesToRadians(20.0f));
    QSet<int> faces;
    for (int i = 0; i < object.mesh.faces.size(); ++i)
        if (side == "all" || QVector3D::dotProduct(unitVector(normalOf(points, object.mesh.faces[i])), way) > limit)
            faces.insert(i);
    return faces;
}

int lastToBake(const SceneObject &object) {
    int last = int(object.modifiers.size()) - 1;
    while (last >= 0 && (!object.modifiers[last].enabled || object.modifiers[last].type == Modifier::Skin))
        --last;
    return last;
}

bool modifiersCanStay(const SceneObject &object, BooleanKind kind) {
    return std::all_of(object.modifiers.cbegin(), object.modifiers.cend(), [kind](const Modifier &one) {
        // A skin does nothing at rest, which is where this is worked out.
        return !one.enabled || one.type == Modifier::Skin || (kind != BooleanKind::Union && one.type == Modifier::Boolean && one.how != BooleanKind::Union);
    });
}

ShapeResult combined(const SceneObject &object, const QVector<SceneObject> &others, BooleanKind kind, Modifier::Wears wears,
                     QVector<MaterialPart> *parts) {
    ShapeResult result;
    bool invertible = false;
    const QMatrix4x4 back = objectTransform(object).inverted(&invertible);
    if (!invertible) {
        result.error = object.name + "'s scale is 0 along an axis, which leaves it no inside";
        return result;
    }
    const bool stay = modifiersCanStay(object, kind);
    result.mesh = stay ? object.mesh : evaluatedMesh(object);
    *parts = stay ? object.parts : shownParts(object);
    for (const SceneObject &other : others) {
        const QMatrix4x4 into = back * objectTransform(other);
        // Its numbers name its own materials, not this object's.
        PolyMesh mesh = withoutShapes(withoutParts(evaluatedMesh(other)));
        for (QVector3D &vertex : mesh.vertices)
            vertex = into.map(vertex);
        const PolyMesh before = result.mesh;
        result = Modifier::broughtFor(kind, wears)
            ? joinWithLooks(before, mesh, kind, broughtBy(other), object.scale, ownLook(object), parts)
            : meshBoolean(before, mesh, kind);
        if (!result.ok())
            return result;
        // A cutter that never reaches the solid, or only touches a face of
        // it, leaves it as it was. The cutter would be gone and nothing cut,
        // so that is an error rather than a success that did nothing.
        if (kind == BooleanKind::Difference && result.faces.isEmpty()) {
            const double was = std::abs(meshVolume(before));
            if (std::abs(was - std::abs(meshVolume(result.mesh))) <= was * 1e-6) {
                result.missed = other.name;
                result.error = '"' + other.name + "\" doesn't reach into it, so there is nothing to cut out";
                return result;
            }
        }
    }
    return result;
}

bool booleanFromName(const QString &name, BooleanKind *kind) {
    if (name == "union")
        *kind = BooleanKind::Union;
    else if (name == "difference")
        *kind = BooleanKind::Difference;
    else if (name == "intersection")
        *kind = BooleanKind::Intersection;
    else
        return false;
    return true;
}
