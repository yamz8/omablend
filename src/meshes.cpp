#include "meshes.h"

#include <QHash>
#include <QPointF>

#include <array>
#include <cmath>

namespace {

const int Segments = 32;
const float Pi = 3.14159265358979323846f;

// A point on the circle around the Y axis.
QVector3D ring(int segment, float radius, float y) {
    const float angle = 2 * Pi * float(segment % Segments) / Segments;
    return {radius * std::cos(angle), y, radius * std::sin(angle)};
}

// Segment s counts up around Y from +X toward +Z, which is clockwise seen
// from above, so a polygon facing up lists the ring backwards.
QVector<int> capFace(int first, bool up) {
    QVector<int> face;
    for (int s = 0; s < Segments; ++s)
        face << first + (up ? Segments - 1 - s : s);
    return face;
}

PolyMesh cube() {
    PolyMesh mesh;
    const float h = 0.5f;
    // Vertex i has x, y and z positive where bits 1, 2 and 4 are set.
    for (int i = 0; i < 8; ++i)
        mesh.vertices << QVector3D(i & 1 ? h : -h, i & 2 ? h : -h, i & 4 ? h : -h);
    mesh.faces = {{4, 5, 7, 6}, {1, 0, 2, 3}, {5, 1, 3, 7}, {0, 4, 6, 2}, {6, 7, 3, 2}, {0, 1, 5, 4}};
    return mesh;
}

PolyMesh plane() {
    PolyMesh mesh;
    const float h = 0.5f;
    mesh.vertices = {{-h, 0, h}, {h, 0, h}, {h, 0, -h}, {-h, 0, -h}};
    mesh.faces = {{0, 1, 2, 3}};
    return mesh;
}

// Quads between rings of latitude, and triangles around a single vertex at
// each pole.
PolyMesh sphere() {
    PolyMesh mesh;
    const int rings = Segments / 2;
    mesh.vertices << QVector3D(0, 0.5f, 0);
    for (int r = 1; r < rings; ++r) {
        const float polar = Pi * float(r) / rings;
        for (int s = 0; s < Segments; ++s)
            mesh.vertices << ring(s, 0.5f * std::sin(polar), 0.5f * std::cos(polar));
    }
    mesh.vertices << QVector3D(0, -0.5f, 0);
    const int bottom = int(mesh.vertices.size()) - 1;
    auto at = [](int r, int s) { return 1 + (r - 1) * Segments + s % Segments; };
    for (int s = 0; s < Segments; ++s)
        mesh.faces << QVector<int>{0, at(1, s + 1), at(1, s)};
    for (int r = 1; r + 1 < rings; ++r)
        for (int s = 0; s < Segments; ++s)
            mesh.faces << QVector<int>{at(r, s), at(r, s + 1), at(r + 1, s + 1), at(r + 1, s)};
    for (int s = 0; s < Segments; ++s)
        mesh.faces << QVector<int>{at(rings - 1, s), at(rings - 1, s + 1), bottom};
    return mesh;
}

PolyMesh cylinder() {
    PolyMesh mesh;
    for (int s = 0; s < Segments; ++s)
        mesh.vertices << ring(s, 0.5f, -0.5f);
    for (int s = 0; s < Segments; ++s)
        mesh.vertices << ring(s, 0.5f, 0.5f);
    for (int s = 0; s < Segments; ++s) {
        const int next = (s + 1) % Segments;
        mesh.faces << QVector<int>{s, Segments + s, Segments + next, next};
    }
    mesh.faces << capFace(Segments, true) << capFace(0, false);
    return mesh;
}

PolyMesh cone() {
    PolyMesh mesh;
    for (int s = 0; s < Segments; ++s)
        mesh.vertices << ring(s, 0.5f, -0.5f);
    mesh.vertices << QVector3D(0, 0.5f, 0);
    for (int s = 0; s < Segments; ++s)
        mesh.faces << QVector<int>{s, Segments, (s + 1) % Segments};
    mesh.faces << capFace(0, false);
    return mesh;
}

PolyMesh torus() {
    PolyMesh mesh;
    const float major = 0.375f, minor = 0.125f;
    const int tube = Segments / 2;
    for (int s = 0; s < Segments; ++s) {
        const QVector3D out = ring(s, 1, 0);
        for (int t = 0; t < tube; ++t) {
            const float angle = 2 * Pi * float(t) / tube;
            mesh.vertices << out * major + (out * std::cos(angle) + QVector3D(0, std::sin(angle), 0)) * minor;
        }
    }
    auto at = [tube](int s, int t) { return (s % Segments) * tube + t % tube; };
    for (int s = 0; s < Segments; ++s)
        for (int t = 0; t < tube; ++t)
            mesh.faces << QVector<int>{at(s, t), at(s, t + 1), at(s + 1, t + 1), at(s + 1, t)};
    return mesh;
}

// The polygon cut into triangles by ear clipping, in its own plane, as
// triples of corner numbers. Ears are cut only where the corner is convex
// and no other corner lies inside, so a polygon pushed out of shape by
// editing still fills only itself. Corners on a straight line, which
// subdividing a neighbour leaves, are never cut alone, so they make no
// sliver triangles while there is any other choice.
QVector<std::array<int, 3>> earClip(const QVector<QVector3D> &points, const QVector3D &normal) {
    const int n = int(points.size());
    QVector<std::array<int, 3>> triangles;
    if (n < 3)
        return triangles;
    if (n == 3 || normal.lengthSquared() < 1e-20f) {
        for (int i = 1; i + 1 < n; ++i)
            triangles.append({0, i, i + 1});
        return triangles;
    }
    // A basis for the plane, turned so the polygon runs counter-clockwise.
    const QVector3D w = unitVector(normal);
    const QVector3D u = (std::abs(w.x()) < 0.9f ? QVector3D::crossProduct(w, {1, 0, 0}) : QVector3D::crossProduct(w, {0, 1, 0})).normalized();
    const QVector3D v = QVector3D::crossProduct(w, u);
    QVector<QPointF> p;
    double extent = 0;
    for (const QVector3D &point : points) {
        p << QPointF(QVector3D::dotProduct(point, u), QVector3D::dotProduct(point, v));
        extent = qMax(extent, qMax(std::abs(p.last().x()), std::abs(p.last().y())));
    }
    const double eps = 1e-10 * qMax(extent * extent, 1e-12);
    auto cross = [&](int a, int b, int c) {
        return (p[b].x() - p[a].x()) * (p[c].y() - p[a].y()) - (p[b].y() - p[a].y()) * (p[c].x() - p[a].x());
    };
    // On the triangle's edge counts as inside: a corner lying on the cut
    // would be left with a sliver, or folded over, after it.
    auto inside = [&](int a, int b, int c, int q) {
        if (p[q] == p[a] || p[q] == p[b] || p[q] == p[c])
            return false;
        return cross(a, b, q) >= -eps && cross(b, c, q) >= -eps && cross(c, a, q) >= -eps;
    };

    QVector<int> left;
    for (int i = 0; i < n; ++i)
        left << i;
    while (left.size() > 3) {
        const int m = int(left.size());
        int cut = -1;
        for (int i = 0; i < m && cut < 0; ++i) {
            const int a = left[(i + m - 1) % m], b = left[i], c = left[(i + 1) % m];
            if (cross(a, b, c) <= eps)
                continue;
            bool empty = true;
            for (int q : std::as_const(left)) {
                if (q != a && q != b && q != c && inside(a, b, c, q)) {
                    empty = false;
                    break;
                }
            }
            if (empty)
                cut = i;
        }
        // Nothing convex and empty is left: the rest is a straight line or
        // folded over itself, and any cut is as good as another.
        if (cut < 0) {
            for (int i = 0; i < m && cut < 0; ++i)
                if (std::abs(cross(left[(i + m - 1) % m], left[i], left[(i + 1) % m])) <= eps)
                    cut = i;
            if (cut < 0) {
                for (int i = 1; i + 1 < m; ++i)
                    triangles.append({left[0], left[i], left[i + 1]});
                return triangles;
            }
        }
        triangles.append({left[(cut + m - 1) % m], left[cut], left[(cut + 1) % m]});
        left.remove(cut);
    }
    triangles.append({left[0], left[1], left[2]});
    return triangles;
}

float cornerAngle(const QVector3D &previous, const QVector3D &at, const QVector3D &next) {
    const QVector3D a = unitVector(previous - at), b = unitVector(next - at);
    return std::acos(qBound(-1.0f, QVector3D::dotProduct(a, b), 1.0f));
}

} // namespace

QStringList meshKinds() { return {"cube", "sphere", "cylinder", "cone", "torus", "plane"}; }

// Each is made once and shared, so telling an object nobody has edited from
// its primitive is comparing a mesh with its own copy.
PolyMesh makePrimitive(const QString &kind) {
    static const QHash<QString, PolyMesh> primitives{{"cube", cube()}, {"sphere", sphere()}, {"cylinder", cylinder()},
                                                     {"cone", cone()}, {"torus", torus()},   {"plane", plane()}};
    return primitives.value(kind);
}

QVector3D unitVector(const QVector3D &vector) {
    const double x = vector.x(), y = vector.y(), z = vector.z();
    const double length = std::sqrt(x * x + y * y + z * z);
    return length < 1e-12 ? QVector3D() : QVector3D(float(x / length), float(y / length), float(z / length));
}

QVector3D faceNormal(const PolyMesh &mesh, int face) {
    const QVector<int> &corners = mesh.faces[face];
    // Measured from the centre, which keeps the sum precise far from the
    // origin.
    const QVector3D center = faceCenter(mesh, face);
    QVector3D sum;
    for (qsizetype i = 0; i < corners.size(); ++i) {
        const QVector3D a = mesh.vertices[corners[i]] - center;
        const QVector3D b = mesh.vertices[corners[(i + 1) % corners.size()]] - center;
        sum += QVector3D::crossProduct(a, b);
    }
    return unitVector(sum);
}

QVector3D faceCenter(const PolyMesh &mesh, int face) {
    const QVector<int> &corners = mesh.faces[face];
    QVector3D sum;
    for (int corner : corners)
        sum += mesh.vertices[corner];
    return corners.isEmpty() ? sum : sum / float(corners.size());
}

QVector<QVector<QVector3D>> cornerNormals(const PolyMesh &mesh, Shading shading) {
    const qsizetype faceCount = mesh.faces.size();
    QVector<QVector3D> normals(faceCount);
    for (int f = 0; f < faceCount; ++f)
        normals[f] = faceNormal(mesh, f);

    // Every corner at each vertex, as its face and its angle there.
    struct Corner {
        int face;
        float angle;
        // How far the face runs from here: the shorter of its two edges.
        float reach;
    };
    QVector<QVector<Corner>> around(mesh.vertices.size());
    for (int f = 0; f < faceCount; ++f) {
        const QVector<int> &face = mesh.faces[f];
        const qsizetype n = face.size();
        for (qsizetype c = 0; c < n; ++c) {
            const QVector3D &previous = mesh.vertices[face[(c + n - 1) % n]];
            const QVector3D &next = mesh.vertices[face[(c + 1) % n]];
            const QVector3D &here = mesh.vertices[face[c]];
            around[face[c]] << Corner{f, cornerAngle(previous, here, next), std::min((previous - here).length(), (next - here).length())};
        }
    }
    // Faces that lie flat together are one surface, however it was cut up,
    // so each reaches as far as the farthest of them.
    for (QVector<Corner> &corners : around) {
        const QVector<Corner> own = corners;
        for (Corner &corner : corners)
            for (const Corner &other : own)
                if (other.reach > corner.reach && QVector3D::dotProduct(normals[corner.face], normals[other.face]) > 0.99999f)
                    corner.reach = other.reach;
    }
    // A face much shorter than the longest it meets has no say in the normal
    // they share. Without this the narrow strips of a rounded edge tip the
    // normals of the wide faces beside them, and a flat side looks dished. A
    // sphere's faces, and any even mesh's, are near enough of a length that
    // all have their full say.
    const auto say = [](const Corner &corner, float longest) {
        return corner.angle * std::clamp(corner.reach / std::max(longest, 1e-12f) * 4 - 1, 0.0f, 1.0f);
    };

    // How alike two faces' directions must be to share a normal: exactly
    // alike for flat, anything at all for smooth.
    const float limit = shading == Shading::Flat ? 2.0f : shading == Shading::Smooth ? -2.0f : std::cos(smoothAngle * Pi / 180);
    QVector<QVector<QVector3D>> result(faceCount);
    for (int f = 0; f < faceCount; ++f) {
        const QVector<int> &face = mesh.faces[f];
        QVector<QVector3D> &out = result[f];
        out.resize(face.size());
        for (qsizetype c = 0; c < face.size(); ++c) {
            const auto shares = [&](const Corner &corner) {
                return corner.face == f || QVector3D::dotProduct(normals[f], normals[corner.face]) >= limit;
            };
            float longest = 0;
            for (const Corner &corner : std::as_const(around[face[c]]))
                if (shares(corner))
                    longest = std::max(longest, corner.reach);
            QVector3D sum;
            for (const Corner &corner : std::as_const(around[face[c]]))
                if (shares(corner))
                    sum += normals[corner.face] * say(corner, longest);
            // A face with no area has no direction of its own to share.
            const QVector3D shared = unitVector(sum);
            out[c] = shared.isNull() ? normals[f] : shared;
        }
    }
    return result;
}

namespace {
Mesh triangulateWith(const PolyMesh &mesh, Shading shading, const QVector<QVector<QVector2D>> *texcoords) {
    Mesh out;
    const QVector<QVector<QVector3D>> normals = cornerNormals(mesh, shading);
    // The drawn vertices made so far for each mesh vertex, to share one
    // between corners that have the same normal (and coordinate).
    QHash<int, QVector<quint32>> made;
    auto vertexFor = [&](int vertex, const QVector3D &normal, const QVector2D &uv) {
        QVector<quint32> &list = made[vertex];
        for (quint32 index : std::as_const(list))
            if ((out.normals[index] - normal).lengthSquared() < 1e-10f
                && (!texcoords || (out.texcoords[index] - uv).lengthSquared() < 1e-12f))
                return index;
        out.positions << mesh.vertices[vertex];
        out.normals << normal;
        if (texcoords)
            out.texcoords << uv;
        list << quint32(out.positions.size() - 1);
        return list.last();
    };
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const QVector<int> &face = mesh.faces[f];
        QVector<QVector3D> points;
        for (int corner : face)
            points << mesh.vertices[corner];
        for (const auto &triangle : earClip(points, faceNormal(mesh, f))) {
            for (int corner : triangle)
                out.indices << vertexFor(face[corner], normals[f][corner],
                                         texcoords ? (*texcoords)[f].value(corner) : QVector2D());
            out.faceOf << f;
        }
    }
    if (!texcoords)
        return out;

    // Each vertex's tangent and binormal: how position changes with U and
    // with V over the triangles around it, summed, then made square to the
    // normal, as normal maps expect.
    const qsizetype count = out.positions.size();
    QVector<QVector3D> du(count), dv(count);
    for (qsizetype t = 0; t + 2 < out.indices.size(); t += 3) {
        const quint32 a = out.indices[t], b = out.indices[t + 1], c = out.indices[t + 2];
        const QVector3D e1 = out.positions[b] - out.positions[a], e2 = out.positions[c] - out.positions[a];
        const QVector2D s1 = out.texcoords[b] - out.texcoords[a], s2 = out.texcoords[c] - out.texcoords[a];
        const float det = s1.x() * s2.y() - s2.x() * s1.y();
        if (std::abs(det) < 1e-12f)
            continue;
        const QVector3D tangent = (e1 * s2.y() - e2 * s1.y()) / det;
        const QVector3D binormal = (e2 * s1.x() - e1 * s2.x()) / det;
        for (quint32 v : {a, b, c})
            du[v] += tangent, dv[v] += binormal;
    }
    out.tangents.resize(count);
    out.binormals.resize(count);
    for (qsizetype v = 0; v < count; ++v) {
        const QVector3D n = out.normals[v];
        QVector3D tangent = du[v] - n * QVector3D::dotProduct(n, du[v]);
        if (tangent.lengthSquared() < 1e-20f) {
            // No coordinates to go by: any direction along the surface.
            tangent = QVector3D::crossProduct(n, std::abs(n.y()) < 0.9f ? QVector3D(0, 1, 0) : QVector3D(1, 0, 0));
        }
        tangent.normalize();
        QVector3D binormal = QVector3D::crossProduct(n, tangent);
        // The binormal follows V; where the coordinates are mirrored it
        // points the other way.
        if (QVector3D::dotProduct(binormal, dv[v]) < 0)
            binormal = -binormal;
        out.tangents[v] = tangent;
        out.binormals[v] = binormal;
    }
    return out;
}
} // namespace

Mesh triangulate(const PolyMesh &mesh, Shading shading) { return triangulateWith(mesh, shading, nullptr); }

Mesh triangulate(const PolyMesh &mesh, Shading shading, const QVector<QVector<QVector2D>> &texcoords) {
    return triangulateWith(mesh, shading, &texcoords);
}

QString shadingName(Shading shading) {
    switch (shading) {
    case Shading::Flat: return QStringLiteral("flat");
    case Shading::Smooth: return QStringLiteral("smooth");
    case Shading::Auto: break;
    }
    return QStringLiteral("auto");
}

bool shadingFromName(const QString &name, Shading *shading) {
    for (Shading each : {Shading::Auto, Shading::Flat, Shading::Smooth}) {
        if (name == shadingName(each)) {
            *shading = each;
            return true;
        }
    }
    return false;
}

Mesh makeMesh(const QString &kind) { return triangulate(makePrimitive(kind)); }
