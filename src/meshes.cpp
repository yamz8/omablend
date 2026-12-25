#include "meshes.h"

#include <QVarLengthArray>

#include <vector>

#include "livesurface.h"
#include "parallel.h"
#include "recent.h"
#include "topology.h"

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
using Triangles = QVarLengthArray<std::array<int, 3>, 16>;
Triangles earClip(const QVarLengthArray<QVector3D, 16> &points, const QVector3D &normal) {
    const int n = int(points.size());
    Triangles triangles;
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
    QVarLengthArray<QPointF, 16> p;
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

    QVarLengthArray<int, 16> left;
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
    const Face corners = mesh.faces[face];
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
    const Face corners = mesh.faces[face];
    QVector3D sum;
    for (int corner : corners)
        sum += mesh.vertices[corner];
    return corners.isEmpty() ? sum : sum / float(corners.size());
}

namespace {
// Where each face's corners begin when all are numbered one after another,
// and how many there are at the end.
std::vector<int> cornerStarts(const PolyMesh &mesh) {
    std::vector<int> starts;
    starts.reserve(size_t(mesh.faces.size()) + 1);
    int corners = 0;
    for (const Face face : mesh.faces) {
        starts.push_back(corners);
        corners += int(face.size());
    }
    starts.push_back(corners);
    return starts;
}

// Too few faces to share out between threads take less time done at once.
constexpr qsizetype facesPerRun = 4000;

// A face's corner at a vertex.
struct Corner {
    int face;
    float angle;
    // How far the face runs from here: the shorter of its two edges.
    float reach;
};

Corner cornerOf(const PolyMesh &mesh, int f, qsizetype c) {
    const Face face = mesh.faces[f];
    const qsizetype n = face.size();
    const QVector3D &previous = mesh.vertices[face[(c + n - 1) % n]];
    const QVector3D &next = mesh.vertices[face[(c + 1) % n]];
    const QVector3D &here = mesh.vertices[face[c]];
    return {f, cornerAngle(previous, here, next), std::min((previous - here).length(), (next - here).length())};
}

// Faces that lie flat together are one surface, however it was cut up, so of
// the corners at a vertex each reaches as far as the farthest of them.
void joinFlat(Corner *corners, int count, const std::vector<QVector3D> &ways) {
    QVarLengthArray<float, 32> reaches;
    for (int i = 0; i < count; ++i)
        reaches << corners[i].reach;
    for (int i = 0; i < count; ++i)
        for (int j = 0; j < count; ++j)
            if (reaches[j] > corners[i].reach
                && QVector3D::dotProduct(ways[size_t(corners[i].face)], ways[size_t(corners[j].face)]) > 0.99999f)
                corners[i].reach = reaches[j];
}

// How alike two faces' directions must be to share a normal: exactly alike
// for flat, anything at all for smooth.
float sharingLimit(Shading shading) {
    return shading == Shading::Flat ? 2.0f : shading == Shading::Smooth ? -2.0f : std::cos(smoothAngle * Pi / 180);
}

// The normal face f has at a vertex where these corners meet.
QVector3D normalAmong(int f, const Corner *first, const Corner *last, const std::vector<QVector3D> &ways, float limit) {
    // A face much shorter than the longest it meets has no say in the normal
    // they share. Without this the narrow strips of a rounded edge tip the
    // normals of the wide faces beside them, and a flat side looks dished. A
    // sphere's faces, and any even mesh's, are near enough of a length that
    // all have their full say.
    const auto say = [](const Corner &corner, float longest) {
        return corner.angle * std::clamp(corner.reach / std::max(longest, 1e-12f) * 4 - 1, 0.0f, 1.0f);
    };
    const QVector3D &way = ways[size_t(f)];
    const auto shares = [&](const Corner &corner) {
        return corner.face == f || QVector3D::dotProduct(way, ways[size_t(corner.face)]) >= limit;
    };
    float longest = 0;
    for (const Corner *corner = first; corner != last; ++corner)
        if (shares(*corner))
            longest = std::max(longest, corner->reach);
    QVector3D sum;
    for (const Corner *corner = first; corner != last; ++corner)
        if (shares(*corner))
            sum += ways[size_t(corner->face)] * say(*corner, longest);
    // A face with no area has no direction of its own to share.
    const QVector3D shared = unitVector(sum);
    return shared.isNull() ? way : shared;
}

// cornerNormals(), every corner one after another; ways gets each face's own.
std::vector<QVector3D> flatNormals(const PolyMesh &mesh, Shading shading, const std::vector<int> &starts,
                                   std::vector<QVector3D> *ways) {
    const qsizetype faceCount = mesh.faces.size(), vertexCount = mesh.vertices.size();
    ways->resize(size_t(faceCount));
    std::vector<Corner> own(size_t(starts.back()));
    inRuns(faceCount, facesPerRun, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype f = begin; f < end; ++f) {
            (*ways)[size_t(f)] = faceNormal(mesh, int(f));
            for (int corner = starts[size_t(f)]; corner < starts[size_t(f) + 1]; ++corner)
                own[size_t(corner)] = cornerOf(mesh, int(f), corner - starts[size_t(f)]);
        }
    });
    // Put by vertex, the faces at each in order.
    std::vector<int> firstAt(size_t(vertexCount) + 1, 0);
    for (const Face face : mesh.faces)
        for (int vertex : face)
            ++firstAt[size_t(vertex) + 1];
    for (size_t v = 1; v < firstAt.size(); ++v)
        firstAt[v] += firstAt[v - 1];
    std::vector<Corner> around(own.size());
    {
        std::vector<int> next(firstAt.begin(), firstAt.end() - 1);
        size_t corner = 0;
        for (const Face face : mesh.faces)
            for (int vertex : face)
                around[size_t(next[size_t(vertex)]++)] = own[corner++];
    }
    inRuns(vertexCount, facesPerRun, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype v = begin; v < end; ++v)
            joinFlat(around.data() + firstAt[size_t(v)], firstAt[size_t(v) + 1] - firstAt[size_t(v)], *ways);
    });
    const float limit = sharingLimit(shading);
    std::vector<QVector3D> result(own.size());
    inRuns(faceCount, facesPerRun, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype f = begin; f < end; ++f) {
            const Face face = mesh.faces[f];
            for (qsizetype c = 0; c < face.size(); ++c)
                result[size_t(starts[size_t(f)] + c)] =
                    normalAmong(int(f), around.data() + firstAt[size_t(face[c])],
                                around.data() + firstAt[size_t(face[c]) + 1], *ways, limit);
        }
    });
    return result;
}

Triangles cutFace(const PolyMesh &mesh, int face, const QVector3D &way) {
    QVarLengthArray<QVector3D, 16> points;
    for (int corner : mesh.faces[face])
        points << mesh.vertices[corner];
    return earClip(points, way);
}

// Whether two corners at one vertex can be drawn as one.
bool sameNormal(const QVector3D &a, const QVector3D &b) { return (a - b).lengthSquared() < 1e-10f; }
} // namespace

QVector<std::array<int, 3>> faceTriangles(const PolyMesh &mesh, int face) {
    const Face corners = mesh.faces[face];
    QVector<std::array<int, 3>> result;
    for (const auto &cut : cutFace(mesh, face, faceNormal(mesh, face)))
        result.append({corners[cut[0]], corners[cut[1]], corners[cut[2]]});
    return result;
}

QVector<QVector<QVector3D>> cornerNormals(const PolyMesh &mesh, Shading shading) {
    const std::vector<int> starts = cornerStarts(mesh);
    std::vector<QVector3D> ways;
    const std::vector<QVector3D> flat = flatNormals(mesh, shading, starts, &ways);
    QVector<QVector<QVector3D>> result(mesh.faces.size());
    for (qsizetype f = 0; f < result.size(); ++f)
        result[f] = QVector<QVector3D>(flat.begin() + starts[size_t(f)], flat.begin() + starts[size_t(f) + 1]);
    return result;
}

namespace {
// How position changes with U and with V over the triangle whose indices
// start here; false when its coordinates have no area to say, or are so far
// apart that it is beyond counting.
bool acrossTriangle(const Mesh &mesh, qsizetype first, QVector3D *du, QVector3D *dv) {
    const quint32 a = mesh.indices.at(first), b = mesh.indices.at(first + 1), c = mesh.indices.at(first + 2);
    const QVector3D e1 = mesh.positions.at(b) - mesh.positions.at(a), e2 = mesh.positions.at(c) - mesh.positions.at(a);
    const QVector2D s1 = mesh.texcoords.at(b) - mesh.texcoords.at(a), s2 = mesh.texcoords.at(c) - mesh.texcoords.at(a);
    const float det = s1.x() * s2.y() - s2.x() * s1.y();
    if (!(std::abs(det) >= 1e-12f) || !std::isfinite(det))
        return false;
    *du = (e1 * s2.y() - e2 * s1.y()) / det;
    *dv = (e2 * s1.x() - e1 * s2.x()) / det;
    return std::isfinite(du->lengthSquared() + dv->lengthSquared());
}

void squareToNormal(const QVector3D &n, const QVector3D &du, const QVector3D &dv, QVector3D *tangent, QVector3D *binormal) {
    *tangent = du - n * QVector3D::dotProduct(n, du);
    // No coordinates to go by: any direction along the surface.
    if (tangent->lengthSquared() < 1e-20f)
        *tangent = QVector3D::crossProduct(n, std::abs(n.y()) < 0.9f ? QVector3D(0, 1, 0) : QVector3D(1, 0, 0));
    tangent->normalize();
    *binormal = QVector3D::crossProduct(n, *tangent);
    // The binormal follows V; where the coordinates are mirrored it points
    // the other way.
    if (QVector3D::dotProduct(*binormal, dv) < 0)
        *binormal = -*binormal;
}

bool sameCoordinate(const QVector2D &a, const QVector2D &b) { return (a - b).lengthSquared() < 1e-12f; }

Mesh triangulateWith(const PolyMesh &mesh, Shading shading, const QVector<QVector<QVector2D>> *texcoords) {
    Mesh out;
    const std::vector<int> starts = cornerStarts(mesh);
    std::vector<QVector3D> ways;
    const std::vector<QVector3D> normals = flatNormals(mesh, shading, starts, &ways);
    // Each face's triangles, as its corners' numbers there.
    struct Cut {
        int face;
        std::array<int, 3> corners;
    };
    std::vector<std::vector<Cut>> cuts;
    cuts.resize(size_t(mostRuns()));
    const int runs = inRuns(mesh.faces.size(), facesPerRun, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<Cut> &made = cuts[size_t(run)];
        made.reserve(size_t(end - begin) * 2);
        for (qsizetype f = begin; f < end; ++f)
            for (const auto &triangle : cutFace(mesh, int(f), ways[size_t(f)]))
                made.push_back({int(f), triangle});
    });
    size_t triangles = 0;
    for (const std::vector<Cut> &made : cuts)
        triangles += made.size();
    out.indices.reserve(qsizetype(triangles) * 3);
    out.faceOf.reserve(qsizetype(triangles));
    out.positions.reserve(mesh.vertices.size());
    out.normals.reserve(mesh.vertices.size());

    // The drawn vertices made so far for each mesh vertex, the first of them
    // and from each the next, to share one between corners that have the same
    // normal (and coordinate).
    std::vector<int> firstOf(size_t(mesh.vertices.size()), -1), nextOf;
    nextOf.reserve(size_t(mesh.vertices.size()));
    auto vertexFor = [&](int vertex, const QVector3D &normal, const QVector2D &uv) {
        int last = -1;
        for (int index = firstOf[size_t(vertex)]; index >= 0; index = nextOf[size_t(index)]) {
            if (sameNormal(out.normals.at(index), normal)
                && (!texcoords || sameCoordinate(out.texcoords.at(index), uv)))
                return quint32(index);
            last = index;
        }
        const int made = int(out.positions.size());
        out.positions << mesh.vertices[vertex];
        out.normals << normal;
        if (texcoords)
            out.texcoords << uv;
        (last < 0 ? firstOf[size_t(vertex)] : nextOf[size_t(last)]) = made;
        nextOf.push_back(-1);
        return quint32(made);
    };
    for (int run = 0; run < runs; ++run)
        for (const Cut &cut : cuts[size_t(run)]) {
            const Face face = mesh.faces[cut.face];
            for (int corner : cut.corners)
                out.indices << vertexFor(face[corner], normals[size_t(starts[size_t(cut.face)] + corner)],
                                         texcoords ? (*texcoords)[cut.face].value(corner) : QVector2D());
            out.faceOf << cut.face;
        }
    if (!texcoords)
        return out;

    // Each vertex's tangent and binormal: how position changes with U and
    // with V over the triangles around it, summed, then made square to the
    // normal, as normal maps expect.
    const qsizetype count = out.positions.size();
    QVector<QVector3D> du(count), dv(count);
    for (qsizetype t = 0; t + 2 < out.indices.size(); t += 3) {
        QVector3D tangent, binormal;
        if (!acrossTriangle(out, t, &tangent, &binormal))
            continue;
        for (qsizetype k = t; k < t + 3; ++k)
            du[out.indices[k]] += tangent, dv[out.indices[k]] += binormal;
    }
    out.tangents.resize(count);
    out.binormals.resize(count);
    for (qsizetype v = 0; v < count; ++v)
        squareToNormal(out.normals.at(v), du.at(v), dv.at(v), &out.tangents[v], &out.binormals[v]);
    return out;
}
} // namespace

namespace {
struct ShadedMesh {
    PolyMesh mesh;
    Shading shading;
    bool isSameAs(const ShadedMesh &other) const {
        return shading == other.shading && mesh.vertices.constData() == other.mesh.vertices.constData()
            && mesh.vertices.size() == other.mesh.vertices.size() && mesh.faces.isSameAs(other.mesh.faces);
    }
};
} // namespace

Mesh triangulate(const PolyMesh &mesh, Shading shading) {
    static Recent<ShadedMesh, Mesh> recent;
    return recent.get({mesh, shading}, mesh.faces.size(), [&] { return triangulateWith(mesh, shading, nullptr); });
}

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

void LiveSurface::build(const PolyMesh &mesh, Shading shading, const QVector<QVector2D> &uvs) {
    m_mesh = mesh;
    m_shading = shading;
    m_uvs = uvs;
    m_starts = cornerStarts(mesh);
    if (uvs.isEmpty()) {
        m_drawn = triangulate(mesh, shading);
    } else {
        QVector<QVector<QVector2D>> byFace(mesh.faces.size());
        for (qsizetype f = 0; f < byFace.size(); ++f)
            byFace[f] = uvs.mid(m_starts[size_t(f)], m_starts[size_t(f) + 1] - m_starts[size_t(f)]);
        m_drawn = triangulate(mesh, shading, byFace);
    }
    const qsizetype faceCount = mesh.faces.size(), triangles = m_drawn.faceOf.size();
    m_ways.resize(size_t(faceCount));
    m_firstTriangle.assign(size_t(faceCount) + 1, 0);
    for (int face : std::as_const(m_drawn.faceOf))
        ++m_firstTriangle[size_t(face) + 1];
    for (size_t f = 1; f < m_firstTriangle.size(); ++f)
        m_firstTriangle[f] += m_firstTriangle[f - 1];
    m_cuts.resize(size_t(triangles));
    m_positionOf.assign(size_t(m_starts.back()), -1);
    const quint32 *indices = m_drawn.indices.constData();
    inRuns(faceCount, facesPerRun, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype f = begin; f < end; ++f) {
            m_ways[size_t(f)] = faceNormal(mesh, int(f));
            int triangle = m_firstTriangle[size_t(f)];
            for (const auto &cut : cutFace(mesh, int(f), m_ways[size_t(f)])) {
                for (size_t k = 0; k < 3; ++k)
                    m_positionOf[size_t(m_starts[size_t(f)] + cut[k])] = int(indices[size_t(triangle) * 3 + k]);
                m_cuts[size_t(triangle++)] = cut;
            }
        }
    });
    m_firstOf.assign(size_t(mesh.vertices.size()), -1);
    m_nextOf.assign(size_t(m_drawn.positions.size()), -1);
    m_vertexOf.assign(size_t(m_drawn.positions.size()), 0);
    for (qsizetype f = 0; f < faceCount; ++f) {
        const Face face = mesh.faces[f];
        for (qsizetype c = 0; c < face.size(); ++c) {
            const int position = m_positionOf[size_t(m_starts[size_t(f)] + c)];
            if (position < 0)
                continue;
            int *link = &m_firstOf[size_t(face[c])];
            while (*link >= 0 && *link != position)
                link = &m_nextOf[size_t(*link)];
            *link = position;
            m_vertexOf[size_t(position)] = face[c];
        }
    }
    m_built = true;
}

// The directions of U and V at one of a vertex's positions, from the
// triangles that use it.
void LiveSurface::setTangent(int vertex, int position, const VertexFaces &around) {
    QVector3D du, dv;
    for (const VertexFaces::Corner &corner : around.at(vertex)) {
        if (m_positionOf[size_t(m_starts[size_t(corner.face)] + corner.corner)] != position)
            continue;
        for (int triangle = m_firstTriangle[size_t(corner.face)]; triangle < m_firstTriangle[size_t(corner.face) + 1]; ++triangle) {
            const auto &cut = m_cuts[size_t(triangle)];
            QVector3D alongU, alongV;
            if (std::find(cut.begin(), cut.end(), int(corner.corner)) != cut.end()
                && acrossTriangle(m_drawn, qsizetype(triangle) * 3, &alongU, &alongV))
                du += alongU, dv += alongV;
        }
    }
    squareToNormal(m_drawn.normals.at(position), du, dv, &m_drawn.tangents[position], &m_drawn.binormals[position]);
}

bool LiveSurface::update(const PolyMesh &mesh, Shading shading, const QVector<QVector2D> &uvs) {
    m_changed.clear();
    m_changedTriangles.clear();
    if (!m_built || shading != m_shading || mesh.vertices.size() != m_mesh.vertices.size() || mesh.faces != m_mesh.faces
        || uvs != m_uvs) {
        build(mesh, shading, uvs);
        return false;
    }
    // What moved.
    std::vector<std::vector<int>> found;
    found.resize(size_t(mostRuns()));
    const QVector3D *before = m_mesh.vertices.constData(), *after = mesh.vertices.constData();
    inRuns(mesh.vertices.size(), 50000, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype v = begin; v < end; ++v)
            if (before[v] != after[v])
                found[size_t(run)].push_back(int(v));
    });
    std::vector<int> moved;
    for (const std::vector<int> &some : found)
        moved.insert(moved.end(), some.begin(), some.end());
    if (qsizetype(moved.size()) > mesh.vertices.size() / 8) {
        build(mesh, shading, uvs);
        return false;
    }
    m_mesh = mesh;
    advance(moved);
    return true;
}

// Once m_mesh has these vertices where they have moved to.
void LiveSurface::advance(const std::vector<int> &moved) {
    m_changed.clear();
    m_changedTriangles.clear();
    const PolyMesh &mesh = m_mesh;
    const QVector<QVector2D> &uvs = m_uvs;
    const auto once = [](std::vector<int> *numbers) {
        std::sort(numbers->begin(), numbers->end());
        numbers->erase(std::unique(numbers->begin(), numbers->end()), numbers->end());
    };

    // The faces at what moved have another shape, and so may be cut into
    // other triangles, though always as many.
    const std::shared_ptr<const VertexFaces> around = vertexFaces(mesh);
    std::vector<int> faces;
    for (int v : moved)
        for (const VertexFaces::Corner &corner : around->at(v))
            faces.push_back(corner.face);
    once(&faces);
    std::vector<int> touched = moved;
    for (int f : faces) {
        m_ways[size_t(f)] = faceNormal(mesh, f);
        int triangle = m_firstTriangle[size_t(f)];
        for (const auto &cut : cutFace(mesh, f, m_ways[size_t(f)]))
            m_cuts[size_t(triangle++)] = cut;
        for (int vertex : mesh.faces[f])
            touched.push_back(vertex);
    }
    once(&touched);

    // Every corner at those faces' vertices, on whichever face, has another
    // normal. The positions a vertex has are given out again, with more made
    // when its corners now part in more ways.
    const float limit = sharingLimit(m_shading);
    QVarLengthArray<Corner, 32> corners;
    QVarLengthArray<int, 32> given;
    const bool textured = !uvs.isEmpty();
    std::vector<std::pair<int, int>> turned; // Vertices' positions whose tangents to set.
    for (int v : touched) {
        const VertexFaces::Corners here = around->at(v);
        corners.clear();
        for (const VertexFaces::Corner &corner : here)
            corners << cornerOf(mesh, corner.face, corner.corner);
        joinFlat(corners.data(), int(corners.size()), m_ways);
        given.clear();
        int free = m_firstOf[size_t(v)], last = -1;
        for (const VertexFaces::Corner &corner : here) {
            const int number = m_starts[size_t(corner.face)] + corner.corner;
            int &position = m_positionOf[size_t(number)];
            if (position < 0)
                continue; // On a face too small to draw.
            const QVector3D normal = normalAmong(corner.face, corners.cbegin(), corners.cend(), m_ways, limit);
            int chosen = -1;
            for (int each : std::as_const(given))
                if (sameNormal(m_drawn.normals.at(each), normal)
                    && (!textured || sameCoordinate(m_drawn.texcoords.at(each), uvs.at(number)))) {
                    chosen = each;
                    break;
                }
            if (chosen < 0) {
                if (free >= 0) {
                    chosen = free;
                    free = m_nextOf[size_t(free)];
                    m_drawn.positions[chosen] = mesh.vertices[v];
                    m_drawn.normals[chosen] = normal;
                    if (textured)
                        m_drawn.texcoords[chosen] = uvs.at(number);
                    m_changed.push_back(chosen);
                } else {
                    chosen = int(m_drawn.positions.size());
                    m_drawn.positions << mesh.vertices[v];
                    m_drawn.normals << normal;
                    if (textured) {
                        m_drawn.texcoords << uvs.at(number);
                        m_drawn.tangents << QVector3D();
                        m_drawn.binormals << QVector3D();
                    }
                    m_nextOf.push_back(-1);
                    m_vertexOf.push_back(v);
                    (last < 0 ? m_firstOf[size_t(v)] : m_nextOf[size_t(last)]) = chosen;
                }
                if (textured)
                    turned.push_back({v, chosen});
                last = chosen;
                given << chosen;
            }
            if (chosen != position) {
                position = chosen;
                faces.push_back(corner.face);
            }
        }
    }
    once(&faces);
    for (int f : faces) {
        for (int triangle = m_firstTriangle[size_t(f)]; triangle < m_firstTriangle[size_t(f) + 1]; ++triangle) {
            bool other = false;
            for (size_t k = 0; k < 3; ++k) {
                const quint32 position = quint32(m_positionOf[size_t(m_starts[size_t(f)] + m_cuts[size_t(triangle)][k])]);
                const qsizetype at = qsizetype(triangle) * 3 + qsizetype(k);
                if (m_drawn.indices.at(at) != position) {
                    m_drawn.indices[at] = position;
                    other = true;
                }
            }
            if (other)
                m_changedTriangles.push_back(triangle);
        }
    }
    // Last, when every triangle has its corners.
    for (const auto &[vertex, position] : turned)
        setTangent(vertex, position, *around);
}
