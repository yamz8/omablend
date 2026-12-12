#include "picking.h"

#include <QHash>

#include <cmath>

const Mesh &cachedMesh(const QString &kind) {
    static QHash<QString, Mesh> meshes;
    auto it = meshes.find(kind);
    if (it == meshes.end())
        it = meshes.insert(kind, makeMesh(kind));
    return *it;
}

float meshRadius(const QString &kind) {
    static QHash<QString, float> radii;
    if (const auto it = radii.constFind(kind); it != radii.constEnd())
        return *it;
    float radius = 0;
    for (const QVector3D &p : cachedMesh(kind).positions)
        radius = qMax(radius, p.length());
    radii.insert(kind, radius);
    return radius;
}

QMatrix4x4 objectTransform(const SceneObject &object) {
    QMatrix4x4 matrix;
    matrix.translate(object.position);
    matrix.rotate(QQuaternion::fromEulerAngles(object.rotation));
    matrix.scale(object.scale);
    return matrix;
}

float rayHitsMesh(const Ray &ray, const Mesh &mesh, const QMatrix4x4 &transform) {
    bool invertible = false;
    const QMatrix4x4 inverse = transform.inverted(&invertible);
    if (!invertible || mesh.positions.isEmpty())
        return -1;
    // The ray moved into the mesh's own space keeps its parameter: a point t
    // along it there is the point t along it in the scene.
    const QVector3D origin = inverse.map(ray.origin);
    const QVector3D direction = inverse.mapVector(ray.direction);

    // Most rays miss most objects; a bounding sphere turns them away cheaply.
    float radius = 0;
    for (const QVector3D &p : mesh.positions)
        radius = qMax(radius, p.lengthSquared());
    radius = std::sqrt(radius) * 1.001f;
    const float a = QVector3D::dotProduct(direction, direction);
    const float b = QVector3D::dotProduct(origin, direction);
    const float c = QVector3D::dotProduct(origin, origin) - radius * radius;
    if (b * b - a * c < 0 || (c > 0 && b > 0))
        return -1;

    // Möller and Trumbore's ray-triangle test.
    float nearest = -1;
    const auto &p = mesh.positions;
    for (qsizetype i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const QVector3D &v0 = p[mesh.indices[i]], &v1 = p[mesh.indices[i + 1]], &v2 = p[mesh.indices[i + 2]];
        const QVector3D e1 = v1 - v0, e2 = v2 - v0;
        const QVector3D h = QVector3D::crossProduct(direction, e2);
        const float det = QVector3D::dotProduct(e1, h);
        if (std::abs(det) < 1e-12f)
            continue;
        const float f = 1 / det;
        const QVector3D s = origin - v0;
        const float u = f * QVector3D::dotProduct(s, h);
        if (u < 0 || u > 1)
            continue;
        const QVector3D q = QVector3D::crossProduct(s, e1);
        const float v = f * QVector3D::dotProduct(direction, q);
        if (v < 0 || u + v > 1)
            continue;
        const float t = f * QVector3D::dotProduct(e2, q);
        if (t > 1e-5f && (nearest < 0 || t < nearest))
            nearest = t;
    }
    return nearest;
}

int pickObject(const QVector<SceneObject> &objects, const Ray &ray) {
    int picked = -1;
    float nearest = -1;
    for (const SceneObject &object : objects) {
        const float t = rayHitsMesh(ray, cachedMesh(object.kind), objectTransform(object));
        if (t >= 0 && (nearest < 0 || t < nearest)) {
            nearest = t;
            picked = object.id;
        }
    }
    return picked;
}
