#include "subdivision.h"

#include "attributes.h"

#include <algorithm>
#include <vector>

namespace {

int clampLevels(int levels) { return qBound(0, levels, maxSubdivisionLevel); }

// Points are summed in double, so a vertex with many neighbours lands where
// the rules say to the last bit a float can hold, and the result is the
// same however large the sums grow.
struct Point {
    double x = 0, y = 0, z = 0;
    Point() = default;
    explicit Point(const QVector3D &v) : x(v.x()), y(v.y()), z(v.z()) {}
    Point &operator+=(const Point &o) { x += o.x, y += o.y, z += o.z; return *this; }
    Point operator+(const Point &o) const { Point p = *this; return p += o; }
    Point operator*(double s) const { Point p = *this; p.x *= s, p.y *= s, p.z *= s; return p; }
    QVector3D toVector() const { return QVector3D(float(x), float(y), float(z)); }
};

// Whether the face can be subdivided as it is: three or more corners, each
// a vertex that exists, none twice.
bool isCleanFace(const Face &face, int vertexCount) {
    const qsizetype n = face.size();
    if (n < 3)
        return false;
    for (int corner : face)
        if (corner < 0 || corner >= vertexCount)
            return false;
    // Small faces, which are nearly all of them, are checked pair by pair
    // with nothing allocated; a large polygon is sorted instead, so an
    // imported thousand-cornered face costs no more than it should.
    if (n <= 16) {
        for (qsizetype i = 0; i < n; ++i)
            for (qsizetype j = i + 1; j < n; ++j)
                if (face[i] == face[j])
                    return false;
        return true;
    }
    QVector<int> sorted = face;
    std::sort(sorted.begin(), sorted.end());
    return std::adjacent_find(sorted.cbegin(), sorted.cend()) == sorted.cend();
}

// The faces the first level subdivides, as the header describes: a face
// that is fine is kept as it is (and stays shared with the input), one with
// neighbouring corners repeated has them merged, and anything else is left
// out.
// from gets which of the mesh's faces each was.
FaceList keptFaces(const PolyMesh &mesh, std::vector<int> *from = nullptr) {
    const int vertexCount = int(mesh.vertices.size());
    FaceList kept;
    kept.reserve(mesh.faces.size());
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        if (isCleanFace(face, vertexCount)) {
            kept << face;
            if (from)
                from->push_back(f);
            continue;
        }
        QVector<int> merged;
        for (int corner : face)
            if (merged.isEmpty() || merged.last() != corner)
                merged << corner;
        // The polygon closes, so its last corner neighbours its first.
        while (merged.size() > 1 && merged.first() == merged.last())
            merged.removeLast();
        if (isCleanFace(merged, vertexCount)) {
            kept << merged;
            if (from)
                from->push_back(f);
        }
    }
    return kept;
}

qsizetype cornerCount(const FaceList &faces) {
    qsizetype corners = 0;
    for (const Face face : faces)
        corners += face.size();
    return corners;
}

// One level of Catmull-Clark over faces that are all clean, which the
// first level's keptFaces() makes sure of and every later level's quads are
// by construction.
PolyMesh subdivideOnce(const QVector<QVector3D> &vertices, const FaceList &faces) {
    const int vertexCount = int(vertices.size());
    const int faceCount = int(faces.size());

    std::vector<Point> points(vertexCount);
    for (int v = 0; v < vertexCount; ++v)
        points[v] = Point(vertices[v]);

    // Where each face's corners start in one list of every corner.
    std::vector<int> firstCorner(faceCount + 1, 0);
    for (int f = 0; f < faceCount; ++f)
        firstCorner[f + 1] = firstCorner[f] + int(faces[f].size());
    const int corners = firstCorner[faceCount];

    // Each face's middle.
    std::vector<Point> facePoints(faceCount);
    for (int f = 0; f < faceCount; ++f) {
        Point sum;
        for (int corner : faces[f])
            sum += points[corner];
        facePoints[f] = sum * (1.0 / double(faces[f].size()));
    }

    // Every corner's edge to the next corner, sorted by the edge's two
    // vertices and then by face, so the edges come out numbered the same
    // way every time and the faces along each are found with one sort
    // rather than a lookup per corner. A clean face has each edge once, so
    // no two entries tie and the order is the same whatever sort is used.
    struct Use {
        quint64 edge;
        int face;
        int corner;
    };
    std::vector<Use> uses;
    uses.reserve(corners);
    for (int f = 0; f < faceCount; ++f) {
        const Face face = faces[f];
        const qsizetype n = face.size();
        for (qsizetype i = 0; i < n; ++i) {
            const quint32 a = quint32(face[i]), b = quint32(face[(i + 1) % n]);
            const quint64 edge = a < b ? (quint64(a) << 32 | b) : (quint64(b) << 32 | a);
            uses.push_back({edge, f, firstCorner[f] + int(i)});
        }
    }
    std::sort(uses.begin(), uses.end(), [](const Use &x, const Use &y) {
        return x.edge != y.edge ? x.edge < y.edge : x.face < y.face;
    });

    // The edges, each with its vertices and the faces along it.
    struct Edge {
        int a, b;
        int faces;
        int first, second; // The first two faces along it.
    };
    std::vector<Edge> edges;
    edges.reserve(corners);
    std::vector<int> cornerEdge(corners);
    for (size_t i = 0; i < uses.size();) {
        size_t j = i;
        Edge edge{int(uses[i].edge >> 32), int(uses[i].edge & 0xffffffffu), 0, uses[i].face, -1};
        for (; j < uses.size() && uses[j].edge == uses[i].edge; ++j) {
            if (j == i + 1)
                edge.second = uses[j].face;
            ++edge.faces;
            cornerEdge[uses[j].corner] = int(edges.size());
        }
        edges.push_back(edge);
        i = j;
    }
    const int edgeCount = int(edges.size());

    // Only an edge between exactly two faces is smooth. One face makes a
    // boundary, and three or more a crease, and either way the edge stays
    // straight and its point is its midpoint.
    auto smooth = [](const Edge &edge) { return edge.faces == 2; };

    // What each vertex's new place is made of: the middles of the faces and
    // edges around it, and its neighbours along sharp edges.
    struct Around {
        Point faceSum, middleSum, sharpSum;
        int faces = 0, edges = 0, sharp = 0;
    };
    std::vector<Around> around(vertexCount);
    for (int f = 0; f < faceCount; ++f) {
        for (int corner : faces[f]) {
            around[corner].faceSum += facePoints[f];
            ++around[corner].faces;
        }
    }
    for (const Edge &edge : edges) {
        const Point middle = (points[edge.a] + points[edge.b]) * 0.5;
        for (int end : {edge.a, edge.b}) {
            around[end].middleSum += middle;
            ++around[end].edges;
        }
        if (!smooth(edge)) {
            around[edge.a].sharpSum += points[edge.b];
            around[edge.b].sharpSum += points[edge.a];
            ++around[edge.a].sharp;
            ++around[edge.b].sharp;
        }
    }

    PolyMesh out;
    out.vertices.reserve(vertexCount + edgeCount + faceCount);
    for (int v = 0; v < vertexCount; ++v) {
        const Around &a = around[v];
        const Point &p = points[v];
        if (a.edges == 0 || a.sharp >= 3) {
            // Unused, or a corner where three or more sharp edges meet: it
            // stays put.
            out.vertices << vertices[v];
        } else if (a.sharp == 2) {
            // On a boundary or crease: it moves along it only.
            out.vertices << (p * 0.75 + a.sharpSum * 0.125).toVector();
        } else {
            // Inside the surface, or a dart with one sharp edge, which
            // smooths as if it had none: (F + 2R + (n - 3)P) / n, with F the
            // mean of the faces' middles, R of the edges' midpoints, and n
            // the edges at the vertex.
            const double n = a.edges;
            const Point f = a.faceSum * (1.0 / a.faces);
            const Point r = a.middleSum * (1.0 / n);
            out.vertices << ((f + r * 2.0 + p * (n - 3)) * (1.0 / n)).toVector();
        }
    }
    for (const Edge &edge : edges) {
        Point sum = points[edge.a] + points[edge.b];
        if (smooth(edge))
            out.vertices << ((sum + facePoints[edge.first] + facePoints[edge.second]) * 0.25).toVector();
        else
            out.vertices << (sum * 0.5).toVector();
    }
    for (const Point &middle : facePoints)
        out.vertices << middle.toVector();

    // A quad at each corner, turning the way its face turns: from the
    // corner along its edge to the next corner, in to the face's middle,
    // and back out along its edge from the previous corner.
    out.faces.reserve(corners);
    const int edgeBase = vertexCount, faceBase = vertexCount + edgeCount;
    for (int f = 0; f < faceCount; ++f) {
        const Face face = faces[f];
        const int n = int(face.size());
        const int start = firstCorner[f];
        for (int i = 0; i < n; ++i)
            out.faces << QVector<int>{face[i], edgeBase + cornerEdge[start + i], faceBase + f,
                                      edgeBase + cornerEdge[start + (i + n - 1) % n]};
    }
    return out;
}

} // namespace

PolyMesh subdivided(const PolyMesh &mesh, int levels) {
    levels = clampLevels(levels);
    if (levels == 0)
        return mesh;
    if (!mesh.shapes.isEmpty()) {
        // Smoothing adds up, so what a shape does to the smooth mesh is the
        // smoothed shape less the smoothed mesh.
        PolyMesh result = subdivided(withoutShapes(mesh), levels);
        const PolyMesh bare = withoutAttributes(withoutShapes(mesh)), smooth = subdivided(bare, levels);
        for (const ShapeKey &shape : mesh.shapes) {
            PolyMesh moved = bare;
            const QVector<QVector3D> far = movesOf(shape, bare.vertices.size());
            for (qsizetype i = 0; i < far.size(); ++i)
                moved.vertices[i] += far[i];
            moved = subdivided(moved, levels);
            QVector<QVector3D> moves(smooth.vertices.size());
            for (qsizetype i = 0; i < moves.size() && i < moved.vertices.size(); ++i)
                moves[i] = moved.vertices[i] - smooth.vertices[i];
            result.shapes << shapeKeyOf(shape.name, moves);
        }
        return result;
    }
    if (mesh.attributes.isEmpty()) {
        PolyMesh result = subdivideOnce(mesh.vertices, keptFaces(mesh));
        for (int level = 1; level < levels; ++level)
            result = subdivideOnce(result.vertices, result.faces);
        return result;
    }
    // The faces that are subdivided, with what they have.
    PolyMesh result;
    std::vector<int> from;
    result.vertices = mesh.vertices;
    result.faces = keptFaces(mesh, &from);
    Origins kept;
    for (int v = 0; v < mesh.vertices.size(); ++v)
        kept.addVertex(v);
    for (int f : from)
        kept.addFace(f);
    carry(mesh, &result, kept);
    for (int level = 0; level < levels; ++level) {
        const PolyMesh before = result;
        result = subdivideOnce(before.vertices, before.faces);
        // The new vertices are the old ones, then the edges' middles in the
        // order of meshEdges(), then the faces'; the new faces are each old
        // one's corners. Values are blended evenly rather than smoothed as
        // the shape is, so a texture stays within its bounds.
        Origins origins;
        for (int v = 0; v < before.vertices.size(); ++v)
            origins.addVertex(v);
        for (const MeshEdge &edge : meshEdges(before))
            origins.addVertexAmong({edge.a, edge.b});
        for (int f = 0; f < before.faces.size(); ++f) {
            origins.addVertexAmong(before.faces.at(f));
            for (qsizetype c = 0; c < before.faces.at(f).size(); ++c)
                origins.addFace(f);
        }
        carry(before, &result, origins);
    }
    return result;
}

qsizetype subdividedFaceCount(const PolyMesh &mesh, int levels) {
    levels = clampLevels(levels);
    if (levels == 0)
        return mesh.faces.size();
    // Every face after the first level is a quad, and a quad makes four.
    return cornerCount(keptFaces(mesh)) << (2 * (levels - 1));
}

qsizetype subdividedVertexCount(const PolyMesh &mesh, int levels) {
    levels = clampLevels(levels);
    if (levels == 0)
        return mesh.vertices.size();
    const FaceList faces = keptFaces(mesh);
    // The first level's edges, each once, as subdivideOnce() numbers them.
    std::vector<quint64> edges;
    edges.reserve(cornerCount(faces));
    for (const Face face : faces) {
        const qsizetype n = face.size();
        for (qsizetype i = 0; i < n; ++i) {
            const quint32 a = quint32(face[i]), b = quint32(face[(i + 1) % n]);
            edges.push_back(a < b ? (quint64(a) << 32 | b) : (quint64(b) << 32 | a));
        }
    }
    std::sort(edges.begin(), edges.end());
    // Each level: a vertex for each vertex, edge and face; every edge split
    // in two and one more from each corner to its face's middle; a quad at
    // each corner.
    qint64 vertexCount = mesh.vertices.size();
    qint64 edgeCount = std::unique(edges.begin(), edges.end()) - edges.begin();
    qint64 faceCount = faces.size(), corners = cornerCount(faces);
    for (int level = 0; level < levels; ++level) {
        vertexCount += edgeCount + faceCount;
        edgeCount = 2 * edgeCount + corners;
        faceCount = corners;
        corners = 4 * faceCount;
    }
    return qsizetype(vertexCount);
}

int subdivisionLevelWithin(const PolyMesh &mesh, int levels, qsizetype maxFaces) {
    levels = clampLevels(levels);
    if (levels == 0)
        return 0;
    const qsizetype first = cornerCount(keptFaces(mesh));
    for (int level = levels; level >= 1; --level)
        if ((first << (2 * (level - 1))) <= maxFaces)
            return level;
    return 0;
}

PolyMesh subdividedWithin(const PolyMesh &mesh, int levels, qsizetype maxFaces, int *levelUsed) {
    const int level = subdivisionLevelWithin(mesh, levels, maxFaces);
    if (levelUsed)
        *levelUsed = level;
    return subdivided(mesh, level);
}
