#include "meshes.h"

#include <cmath>

namespace {

const int Segments = 32;
const float Pi = 3.14159265358979323846f;

quint32 addVertex(Mesh &mesh, const QVector3D &position, const QVector3D &normal) {
    mesh.positions << position;
    mesh.normals << normal.normalized();
    return quint32(mesh.positions.size() - 1);
}

void addTriangle(Mesh &mesh, quint32 a, quint32 b, quint32 c) { mesh.indices << a << b << c; }

// A flat four-cornered face, its corners given counter-clockwise as seen from
// the side the normal points to.
void addQuad(Mesh &mesh, const QVector3D &a, const QVector3D &b, const QVector3D &c, const QVector3D &d) {
    const QVector3D normal = QVector3D::crossProduct(b - a, c - a);
    const quint32 first = addVertex(mesh, a, normal);
    addVertex(mesh, b, normal);
    addVertex(mesh, c, normal);
    addVertex(mesh, d, normal);
    addTriangle(mesh, first, first + 1, first + 2);
    addTriangle(mesh, first, first + 2, first + 3);
}

// A point on the unit-diameter circle around the Y axis.
QVector3D ring(int segment, float radius, float y) {
    const float angle = 2 * Pi * float(segment) / Segments;
    return {radius * std::cos(angle), y, radius * std::sin(angle)};
}

// A flat disc around the Y axis, facing up or down.
void addCap(Mesh &mesh, float y, bool up) {
    const QVector3D normal(0, up ? 1 : -1, 0);
    const quint32 center = addVertex(mesh, {0, y, 0}, normal);
    for (int i = 0; i <= Segments; ++i)
        addVertex(mesh, ring(i, 0.5f, y), normal);
    for (quint32 i = 0; i < quint32(Segments); ++i) {
        if (up)
            addTriangle(mesh, center, center + 2 + i, center + 1 + i);
        else
            addTriangle(mesh, center, center + 1 + i, center + 2 + i);
    }
}

Mesh cube() {
    Mesh mesh;
    const float h = 0.5f;
    addQuad(mesh, {-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h});     // +Z
    addQuad(mesh, {h, -h, -h}, {-h, -h, -h}, {-h, h, -h}, {h, h, -h}); // -Z
    addQuad(mesh, {h, -h, h}, {h, -h, -h}, {h, h, -h}, {h, h, h});     // +X
    addQuad(mesh, {-h, -h, -h}, {-h, -h, h}, {-h, h, h}, {-h, h, -h}); // -X
    addQuad(mesh, {-h, h, h}, {h, h, h}, {h, h, -h}, {-h, h, -h});     // +Y
    addQuad(mesh, {-h, -h, -h}, {h, -h, -h}, {h, -h, h}, {-h, -h, h}); // -Y
    return mesh;
}

Mesh plane() {
    Mesh mesh;
    const float h = 0.5f;
    addQuad(mesh, {-h, 0, h}, {h, 0, h}, {h, 0, -h}, {-h, 0, -h});
    return mesh;
}

Mesh sphere() {
    Mesh mesh;
    const int rings = Segments / 2;
    for (int r = 0; r <= rings; ++r) {
        const float polar = Pi * float(r) / rings;
        for (int s = 0; s <= Segments; ++s) {
            const QVector3D normal = ring(s, std::sin(polar), std::cos(polar));
            addVertex(mesh, normal * 0.5f, normal);
        }
    }
    const quint32 row = Segments + 1;
    for (quint32 r = 0; r < quint32(rings); ++r) {
        for (quint32 s = 0; s < quint32(Segments); ++s) {
            const quint32 a = r * row + s, b = a + row;
            addTriangle(mesh, a, a + 1, b);
            addTriangle(mesh, a + 1, b + 1, b);
        }
    }
    return mesh;
}

// The sloped or straight wall between a bottom ring and a top ring.
void addWall(Mesh &mesh, float bottomRadius, float topRadius) {
    const quint32 first = quint32(mesh.positions.size());
    // The wall leans in by the difference in radius over its unit height.
    const float lean = bottomRadius - topRadius;
    for (int s = 0; s <= Segments; ++s) {
        const QVector3D out = ring(s, 1, 0);
        const QVector3D normal(out.x(), lean, out.z());
        addVertex(mesh, ring(s, bottomRadius, -0.5f), normal);
        addVertex(mesh, ring(s, topRadius, 0.5f), normal);
    }
    for (quint32 s = 0; s < quint32(Segments); ++s) {
        const quint32 a = first + s * 2;
        addTriangle(mesh, a, a + 1, a + 2);
        addTriangle(mesh, a + 1, a + 3, a + 2);
    }
}

Mesh cylinder() {
    Mesh mesh;
    addWall(mesh, 0.5f, 0.5f);
    addCap(mesh, 0.5f, true);
    addCap(mesh, -0.5f, false);
    return mesh;
}

Mesh cone() {
    Mesh mesh;
    addWall(mesh, 0.5f, 0);
    addCap(mesh, -0.5f, false);
    return mesh;
}

Mesh torus() {
    Mesh mesh;
    const float major = 0.375f, minor = 0.125f;
    const int tube = Segments / 2;
    for (int s = 0; s <= Segments; ++s) {
        const QVector3D out = ring(s, 1, 0);
        for (int t = 0; t <= tube; ++t) {
            const float angle = 2 * Pi * float(t) / tube;
            const QVector3D normal = out * std::cos(angle) + QVector3D(0, std::sin(angle), 0);
            addVertex(mesh, out * major + normal * minor, normal);
        }
    }
    const quint32 row = tube + 1;
    for (quint32 s = 0; s < quint32(Segments); ++s) {
        for (quint32 t = 0; t < quint32(tube); ++t) {
            const quint32 a = s * row + t, b = a + row;
            addTriangle(mesh, a, a + 1, b);
            addTriangle(mesh, a + 1, b + 1, b);
        }
    }
    return mesh;
}

} // namespace

QStringList meshKinds() { return {"cube", "sphere", "cylinder", "cone", "torus", "plane"}; }

Mesh makeMesh(const QString &kind) {
    if (kind == "cube")
        return cube();
    if (kind == "sphere")
        return sphere();
    if (kind == "cylinder")
        return cylinder();
    if (kind == "cone")
        return cone();
    if (kind == "torus")
        return torus();
    if (kind == "plane")
        return plane();
    return {};
}
