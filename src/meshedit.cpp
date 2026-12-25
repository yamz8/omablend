#include "meshedit.h"

#include <QHash>

#include <algorithm>
#include <vector>

#include "attributes.h"
#include "recent.h"
#include "topology.h"

namespace {
QVector<MeshEdge> edgesIn(const PolyMesh &mesh) {
    // Put by their lower vertex, then each vertex's few in order, which is
    // far less work than sorting them all together.
    const qsizetype vertexCount = mesh.vertices.size();
    std::vector<int> firstAt(size_t(vertexCount) + 1, 0);
    const auto each = [&](const auto &take) {
        for (const Face face : mesh.faces) {
            int previous = face.isEmpty() ? 0 : face.last();
            for (int corner : face) {
                take(std::min(previous, corner), std::max(previous, corner));
                previous = corner;
            }
        }
    };
    each([&](int low, int) { ++firstAt[size_t(low) + 1]; });
    for (size_t v = 1; v < firstAt.size(); ++v)
        firstAt[v] += firstAt[v - 1];
    std::vector<int> highs(size_t(firstAt.back())), next(firstAt.begin(), firstAt.end() - 1);
    each([&](int low, int high) { highs[size_t(next[size_t(low)]++)] = high; });
    QVector<MeshEdge> edges;
    edges.reserve(qsizetype(highs.size() / 2 + 16));
    for (qsizetype v = 0; v < vertexCount; ++v) {
        const auto begin = highs.begin() + firstAt[size_t(v)], end = highs.begin() + firstAt[size_t(v) + 1];
        std::sort(begin, end);
        for (auto high = begin; high != end; ++high)
            if (high == begin || *high != *(high - 1))
                edges << MeshEdge{int(v), *high};
    }
    return edges;
}
} // namespace

QVector<MeshEdge> meshEdges(const PolyMesh &mesh) {
    // Moving vertices leaves the edges what they were.
    static Recent<FaceList, QVector<MeshEdge>> recent;
    return recent.get(mesh.faces, mesh.faces.size(), [&] { return edgesIn(mesh); });
}

bool isValidMesh(const PolyMesh &mesh) {
    const int count = int(mesh.vertices.size());
    for (const Face face : mesh.faces) {
        if (face.size() < 3)
            return false;
        // Pair by pair for the small faces nearly every mesh is made of.
        QSet<int> corners;
        const bool small = face.size() <= 16;
        for (qsizetype i = 0; i < face.size(); ++i) {
            const int corner = face[i];
            if (corner < 0 || corner >= count
                || (small ? std::find(face.begin(), face.begin() + i, corner) != face.begin() + i : corners.contains(corner)))
                return false;
            if (!small)
                corners.insert(corner);
        }
    }
    return true;
}

PolyMesh withoutUnusedVertices(const PolyMesh &mesh, QVector<int> *remap) {
    QVector<int> renumber(mesh.vertices.size(), -1);
    for (const Face face : mesh.faces)
        for (int corner : face)
            renumber[corner] = 0;
    PolyMesh out;
    for (int v = 0; v < mesh.vertices.size(); ++v) {
        if (renumber[v] < 0)
            continue;
        renumber[v] = int(out.vertices.size());
        out.vertices << mesh.vertices[v];
    }
    // Nothing dropped: the mesh is its own answer, and stays shared.
    if (out.vertices.size() == mesh.vertices.size()) {
        if (remap)
            *remap = renumber;
        return mesh;
    }
    out.faces = mesh.faces;
    out.faces.renumber([&](int vertex) { return renumber[vertex]; });
    if (!mesh.attributes.isEmpty() || !mesh.shapes.isEmpty()) {
        Origins origins;
        for (int v = 0; v < renumber.size(); ++v)
            if (renumber[v] >= 0)
                origins.addVertex(v);
        for (int f = 0; f < mesh.faces.size(); ++f)
            origins.addFace(f);
        carry(mesh, &out, origins);
    }
    if (remap)
        *remap = renumber;
    return out;
}

namespace {
// Whether a selection is small enough that asking what is around each of its
// elements beats walking the whole mesh.
bool isFew(qsizetype chosen, const PolyMesh &mesh) { return chosen * 16 < mesh.faces.size(); }
} // namespace

QSet<int> facesWithin(const PolyMesh &mesh, const QSet<int> &vertices) {
    QSet<int> faces;
    const auto consider = [&](int f) {
        const Face face = mesh.faces[f];
        if (std::all_of(face.cbegin(), face.cend(), [&](int v) { return vertices.contains(v); }))
            faces.insert(f);
    };
    if (isFew(vertices.size(), mesh)) {
        const auto around = vertexFaces(mesh);
        for (int v : vertices)
            for (const VertexFaces::Corner &corner : around->at(v))
                consider(corner.face);
    } else {
        for (int f = 0; f < mesh.faces.size(); ++f)
            consider(f);
    }
    return faces;
}

QSet<int> facesWithin(const PolyMesh &mesh, const QSet<MeshEdge> &edges) {
    QSet<int> faces;
    const auto consider = [&](int f) {
        const Face face = mesh.faces[f];
        bool all = true;
        for (qsizetype i = 0; i < face.size() && all; ++i)
            all = edges.contains(makeEdge(face[i], face[(i + 1) % face.size()]));
        if (all)
            faces.insert(f);
    };
    if (isFew(edges.size(), mesh)) {
        const auto around = vertexFaces(mesh);
        for (const MeshEdge &edge : edges)
            for (const VertexFaces::Corner &corner : around->at(edge.a))
                consider(corner.face);
    } else {
        for (int f = 0; f < mesh.faces.size(); ++f)
            consider(f);
    }
    return faces;
}

QSet<MeshEdge> edgesWithin(const PolyMesh &mesh, const QSet<int> &vertices) {
    QSet<MeshEdge> edges;
    const auto consider = [&](const Face &face, qsizetype i) {
        const int a = face[i], b = face[(i + 1) % face.size()];
        if (vertices.contains(a) && vertices.contains(b))
            edges.insert(makeEdge(a, b));
    };
    if (isFew(vertices.size(), mesh)) {
        // Each edge starts at one of them on every face it is on.
        const auto around = vertexFaces(mesh);
        for (int v : vertices)
            for (const VertexFaces::Corner &corner : around->at(v))
                consider(mesh.faces[corner.face], corner.corner);
    } else {
        for (const Face face : mesh.faces)
            for (qsizetype i = 0; i < face.size(); ++i)
                consider(face, i);
    }
    return edges;
}

// Faces a selection names that the mesh no longer has are passed over.
QSet<int> verticesOf(const PolyMesh &mesh, const QSet<int> &faces) {
    QSet<int> vertices;
    for (int f : faces)
        for (int corner : mesh.faces.value(f))
            vertices.insert(corner);
    return vertices;
}

QSet<int> verticesOf(const QSet<MeshEdge> &edges) {
    QSet<int> vertices;
    for (const MeshEdge &edge : edges)
        vertices << edge.a << edge.b;
    return vertices;
}

QSet<MeshEdge> edgesOf(const PolyMesh &mesh, const QSet<int> &faces) {
    QSet<MeshEdge> edges;
    for (int f : faces) {
        const QVector<int> face = mesh.faces.value(f);
        for (qsizetype i = 0; i < face.size(); ++i)
            edges.insert(makeEdge(face[i], face[(i + 1) % face.size()]));
    }
    return edges;
}

Extrusion extrudeFaces(const PolyMesh &mesh, const QSet<int> &faces) {
    Extrusion result;
    result.mesh = mesh;
    if (faces.isEmpty())
        return result;

    // How many of the region's faces use each edge: one means it is on the
    // region's border, where a wall goes.
    QHash<MeshEdge, int> uses;
    for (int f : faces) {
        const Face face = mesh.faces[f];
        for (qsizetype i = 0; i < face.size(); ++i)
            ++uses[makeEdge(face[i], face[(i + 1) % face.size()])];
    }
    // A vertex stays behind, and is copied for the region, when something
    // outside the region still needs it there: a face that isn't moving, or
    // a wall on the border.
    QSet<int> stays;
    for (int f = 0; f < mesh.faces.size(); ++f)
        if (!faces.contains(f))
            for (int corner : mesh.faces[f])
                stays.insert(corner);
    for (auto it = uses.cbegin(); it != uses.cend(); ++it)
        if (it.value() == 1)
            stays << it.key().a << it.key().b;

    Origins origins = Origins::same(mesh);
    QHash<int, int> moved;
    auto movedOf = [&](int v) {
        auto it = moved.find(v);
        if (it != moved.end())
            return *it;
        int to = v;
        if (stays.contains(v)) {
            to = int(result.mesh.vertices.size());
            result.mesh.vertices << mesh.vertices[v];
            origins.addVertex(v);
        }
        moved.insert(v, to);
        result.vertices.insert(to);
        return to;
    };

    // Faces in order, so the vertices are copied in an order that depends
    // only on the mesh and the selection.
    QVector<int> ordered(faces.cbegin(), faces.cend());
    std::sort(ordered.begin(), ordered.end());
    QVector3D sum;
    for (int f : std::as_const(ordered)) {
        sum += faceNormal(mesh, f);
        const Face face = mesh.faces[f];
        QVector<int> lifted;
        for (int corner : face)
            lifted << movedOf(corner);
        // The wall on edge u to v faces the same way as this face: it runs
        // u, v up to the copies and back, so it meets the face that stayed
        // across u-v and the lifted face across their copies the right way
        // round.
        for (qsizetype i = 0; i < face.size(); ++i) {
            const int u = face[i], v = face[(i + 1) % face.size()];
            if (uses.value(makeEdge(u, v)) == 1) {
                result.mesh.faces << QVector<int>{u, v, movedOf(v), movedOf(u)};
                origins.addFace(f);
            }
        }
        result.mesh.faces[f] = lifted;
        result.faces.insert(f);
    }
    if (sum.lengthSquared() > 1e-12f)
        result.normal = sum.normalized();
    carry(mesh, &result.mesh, origins);
    return result;
}

Extrusion extrudeEdges(const PolyMesh &mesh, const QSet<MeshEdge> &edges) {
    Extrusion result;
    result.mesh = mesh;
    if (edges.isEmpty())
        return result;
    // Which way each edge runs in a face that has it, so its quad can run
    // the other way and sit beside that face the right way round.
    QHash<MeshEdge, bool> forward;
    // And which face that is, for the quad to take after.
    QHash<MeshEdge, int> beside;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        for (qsizetype i = 0; i < face.size(); ++i) {
            const int u = face[i], v = face[(i + 1) % face.size()];
            const MeshEdge edge = makeEdge(u, v);
            if (edges.contains(edge) && !forward.contains(edge)) {
                forward.insert(edge, u == edge.a);
                beside.insert(edge, f);
            }
        }
    }
    Origins origins = Origins::same(mesh);
    QHash<int, int> copies;
    auto copyOf = [&](int v) {
        auto it = copies.find(v);
        if (it != copies.end())
            return *it;
        const int to = int(result.mesh.vertices.size());
        result.mesh.vertices << mesh.vertices[v];
        origins.addVertex(v);
        copies.insert(v, to);
        result.vertices.insert(to);
        return to;
    };
    QVector<MeshEdge> ordered(edges.cbegin(), edges.cend());
    std::sort(ordered.begin(), ordered.end(), [](const MeshEdge &x, const MeshEdge &y) {
        return x.a != y.a ? x.a < y.a : x.b < y.b;
    });
    for (const MeshEdge &edge : std::as_const(ordered)) {
        if (!forward.contains(edge))
            continue;
        // The face has u to v, so the quad has v to u.
        const int u = forward.value(edge) ? edge.a : edge.b;
        const int v = u == edge.a ? edge.b : edge.a;
        result.mesh.faces << QVector<int>{v, u, copyOf(u), copyOf(v)};
        origins.addFace(beside.value(edge));
        result.edges.insert(makeEdge(copyOf(u), copyOf(v)));
    }
    carry(mesh, &result.mesh, origins);
    return result;
}

PolyMesh deleteFaces(const PolyMesh &mesh, const QSet<int> &faces) {
    if (faces.isEmpty())
        return mesh;
    PolyMesh out;
    out.vertices = mesh.vertices;
    Origins origins;
    for (int v = 0; v < mesh.vertices.size(); ++v)
        origins.addVertex(v);
    for (int f = 0; f < mesh.faces.size(); ++f) {
        if (faces.contains(f))
            continue;
        out.faces << mesh.faces[f];
        origins.addFace(f);
    }
    carry(mesh, &out, origins);
    return withoutUnusedVertices(out);
}

PolyMesh deleteVertices(const PolyMesh &mesh, const QSet<int> &vertices) {
    QSet<int> faces;
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (int corner : mesh.faces[f])
            if (vertices.contains(corner))
                faces.insert(f);
    return deleteFaces(mesh, faces);
}

PolyMesh deleteEdges(const PolyMesh &mesh, const QSet<MeshEdge> &edges) {
    QSet<int> faces;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        for (qsizetype i = 0; i < face.size(); ++i)
            if (edges.contains(makeEdge(face[i], face[(i + 1) % face.size()])))
                faces.insert(f);
    }
    return deleteFaces(mesh, faces);
}

PolyMesh subdivideFaces(const PolyMesh &mesh, const QSet<int> &faces, QSet<int> *newFaces) {
    if (newFaces)
        newFaces->clear();
    if (faces.isEmpty())
        return mesh;
    PolyMesh out;
    out.vertices = mesh.vertices;
    // The middle of each edge of a face being cut, made once and shared by
    // both faces along it.
    QHash<MeshEdge, int> middles;
    Origins origins;
    for (int v = 0; v < mesh.vertices.size(); ++v)
        origins.addVertex(v);
    QVector<int> ordered(faces.cbegin(), faces.cend());
    std::sort(ordered.begin(), ordered.end());
    for (int f : std::as_const(ordered)) {
        const Face face = mesh.faces[f];
        for (qsizetype i = 0; i < face.size(); ++i) {
            const MeshEdge edge = makeEdge(face[i], face[(i + 1) % face.size()]);
            if (!middles.contains(edge)) {
                middles.insert(edge, int(out.vertices.size()));
                out.vertices << (mesh.vertices[edge.a] + mesh.vertices[edge.b]) / 2;
                origins.addVertexAmong({edge.a, edge.b});
            }
        }
    }

    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        const qsizetype n = face.size();
        if (!faces.contains(f)) {
            // A neighbour gains the middles of its edges that were split.
            QVector<int> kept;
            for (qsizetype i = 0; i < n; ++i) {
                kept << face[i];
                const auto middle = middles.constFind(makeEdge(face[i], face[(i + 1) % n]));
                if (middle != middles.constEnd())
                    kept << *middle;
            }
            out.faces << kept;
            origins.addFace(f);
            continue;
        }
        QVector<int> middle(n);
        for (qsizetype i = 0; i < n; ++i)
            middle[i] = middles.value(makeEdge(face[i], face[(i + 1) % n]));
        const int first = int(out.faces.size());
        if (n == 3) {
            out.faces << QVector<int>{face[0], middle[0], middle[2]} << QVector<int>{face[1], middle[1], middle[0]}
                      << QVector<int>{face[2], middle[2], middle[1]} << QVector<int>{middle[0], middle[1], middle[2]};
        } else {
            const int center = int(out.vertices.size());
            out.vertices << faceCenter(mesh, f);
            origins.addVertexAmong(face);
            for (qsizetype i = 0; i < n; ++i)
                out.faces << QVector<int>{face[i], middle[i], center, middle[(i + n - 1) % n]};
        }
        for (int g = first; g < out.faces.size(); ++g) {
            origins.addFace(f);
            if (newFaces)
                newFaces->insert(g);
        }
    }
    carry(mesh, &out, origins);
    return out;
}
