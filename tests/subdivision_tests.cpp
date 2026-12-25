// Catmull-Clark subdivision on its own: the exact points one level gives on
// meshes whose answer is known by hand, the shape of the result (all quads,
// closed where the input was, the same topology to Euler, facing the same
// way), the boundary and crease rules for meshes that aren't closed solids,
// input that is out of shape, the order the vertices come in, and the size
// a caller can predict before paying for it.
//
// Nothing here needs a window: the function takes a mesh and gives one.

#include <QElapsedTimer>
#include <QHash>
#include <QTest>

#include <algorithm>
#include <cmath>

#include "meshedit.h"
#include "meshes.h"
#include "slower.h"
#include "subdivision.h"

namespace {

bool near(const QVector3D &a, const QVector3D &b, float tolerance = 1e-5f) { return (a - b).length() <= tolerance; }
QString str(const QVector3D &v) { return QString("(%1, %2, %3)").arg(v.x()).arg(v.y()).arg(v.z()); }
#define COMPARE_VECTOR(actual, expected)                                                                               \
    QVERIFY2(near((actual), (expected)), qPrintable(QString("%1, expected %2").arg(str(actual), str(expected))))

// Closed and consistently wound: every edge is walked once each way, by
// exactly two faces.
bool closed(const PolyMesh &mesh) {
    QHash<QPair<int, int>, int> walked;
    for (const QVector<int> &face : mesh.faces)
        for (qsizetype i = 0; i < face.size(); ++i)
            ++walked[{face[i], face[(i + 1) % face.size()]}];
    for (auto it = walked.cbegin(); it != walked.cend(); ++it)
        if (it.value() != 1 || walked.value({it.key().second, it.key().first}) != 1)
            return false;
    return !mesh.faces.isEmpty();
}

int euler(const PolyMesh &mesh) { return int(mesh.vertices.size() - meshEdges(mesh).size() + mesh.faces.size()); }

bool allQuads(const PolyMesh &mesh) {
    return std::all_of(mesh.faces.cbegin(), mesh.faces.cend(), [](const QVector<int> &f) { return f.size() == 4; });
}

// For a convex mesh: every face faces away from the middle.
bool facesOutward(const PolyMesh &mesh) {
    QVector3D middle;
    for (const QVector3D &v : mesh.vertices)
        middle += v;
    middle /= float(mesh.vertices.size());
    for (int f = 0; f < mesh.faces.size(); ++f)
        if (QVector3D::dotProduct(faceNormal(mesh, f), faceCenter(mesh, f) - middle) <= 0)
            return false;
    return true;
}

// The edges only one face has.
QVector<MeshEdge> boundaryEdges(const PolyMesh &mesh) {
    QHash<MeshEdge, int> uses;
    for (const QVector<int> &face : mesh.faces)
        for (qsizetype i = 0; i < face.size(); ++i)
            ++uses[makeEdge(face[i], face[(i + 1) % face.size()])];
    QVector<MeshEdge> boundary;
    for (const MeshEdge &edge : meshEdges(mesh))
        if (uses.value(edge) == 1)
            boundary << edge;
    return boundary;
}

// How far the vertices are from the origin, nearest and furthest.
QPair<float, float> distanceRange(const PolyMesh &mesh) {
    float low = 1e30f, high = 0;
    for (const QVector3D &v : mesh.vertices) {
        low = qMin(low, v.length());
        high = qMax(high, v.length());
    }
    return {low, high};
}

} // namespace

class SubdivisionTests : public QObject {
    Q_OBJECT

private slots:
    // The exact answers, worked out by hand.

    void cubeLevelOneLandsOnTheKnownPoints() {
        // The unit cube has corners at +-1/2. Its face points are the faces'
        // centres, +-1/2 on one axis. An edge point averages the edge's two
        // ends with the two faces' centres: for the edge from (1/2, 1/2, -1/2)
        // to (1/2, 1/2, 1/2) that is ((1, 1, 0) + (1/2, 0, 0) + (0, 1/2, 0)) / 4,
        // which is (3/8, 3/8, 0), so 3/4 of the edge's midpoint. A corner has
        // three edges: with F the mean of its faces' centres, (1/6, 1/6, 1/6),
        // and R the mean of its edges' midpoints, (1/3, 1/3, 1/3), it goes to
        // (F + 2R + 0P) / 3 = 5/18 on each axis, so 5/9 of where it was.
        const PolyMesh cube = makePrimitive("cube");
        const PolyMesh once = subdivided(cube, 1);
        QCOMPARE(once.vertices.size(), 8 + 12 + 6);
        QCOMPARE(once.faces.size(), 24);
        QVERIFY(allQuads(once));

        for (int v = 0; v < 8; ++v) {
            COMPARE_VECTOR(once.vertices[v], cube.vertices[v] * (5.0f / 9.0f));
            for (int axis = 0; axis < 3; ++axis)
                QVERIFY(qAbs(qAbs(once.vertices[v][axis]) - 5.0f / 18.0f) < 1e-6f);
        }
        // The edge points follow in the order meshEdges() lists the edges.
        const QVector<MeshEdge> edges = meshEdges(cube);
        QCOMPARE(edges.size(), 12);
        for (int e = 0; e < 12; ++e) {
            const QVector3D middle = (cube.vertices[edges[e].a] + cube.vertices[edges[e].b]) / 2;
            COMPARE_VECTOR(once.vertices[8 + e], middle * 0.75f);
        }
        // Then the face points, in the order of the faces.
        for (int f = 0; f < 6; ++f)
            COMPARE_VECTOR(once.vertices[20 + f], faceCenter(cube, f));

        const PolyMesh twice = subdivided(cube, 2);
        QCOMPARE(twice.vertices.size(), 98);
        QCOMPARE(twice.faces.size(), 96);
        QVERIFY(allQuads(twice));
    }

    void planeBoundaryFollowsTheBoundaryRule() {
        // The plane is one quad, every edge of it a boundary. A boundary edge
        // point is the edge's midpoint, and a boundary vertex goes to 3/4 of
        // itself and 1/8 of each neighbour along the boundary: the corner at
        // (-1/2, 0, 1/2), between (1/2, 0, 1/2) and (-1/2, 0, -1/2), goes to
        // (-3/8, 0, 3/8). The middle of the face stays at the origin.
        const PolyMesh plane = makePrimitive("plane");
        const PolyMesh once = subdivided(plane, 1);
        QCOMPARE(once.vertices.size(), 4 + 4 + 1);
        QCOMPARE(once.faces.size(), 4);
        for (int v = 0; v < 4; ++v)
            COMPARE_VECTOR(once.vertices[v], plane.vertices[v] * 0.75f);
        COMPARE_VECTOR(once.vertices[0], QVector3D(-0.375f, 0, 0.375f));
        const QVector<MeshEdge> edges = meshEdges(plane);
        for (int e = 0; e < 4; ++e)
            COMPARE_VECTOR(once.vertices[4 + e], (plane.vertices[edges[e].a] + plane.vertices[edges[e].b]) / 2);
        COMPARE_VECTOR(once.vertices[8], QVector3D(0, 0, 0));
        // It still faces up.
        for (int f = 0; f < once.faces.size(); ++f)
            COMPARE_VECTOR(faceNormal(once, f), QVector3D(0, 1, 0));
        QCOMPARE(boundaryEdges(once).size(), 8);
    }

    void boundaryIgnoresTheInside() {
        // Lift the middle of a subdivided plane well off it. A boundary
        // vertex's rule looks only along the boundary, so the next level's
        // outline stays flat at y = 0 rather than being pulled toward the
        // lifted point, and lands exactly where the rule puts it: the
        // boundary vertex at (0, 0, 1/2), between (-3/8, 0, 3/8) and
        // (3/8, 0, 3/8), goes to 3/4 (0, 0, 1/2) + 1/8 (0, 0, 3/4), which is
        // (0, 0, 15/32).
        PolyMesh grid = subdivided(makePrimitive("plane"), 1);
        grid.vertices[8] = QVector3D(0, 1, 0);
        const PolyMesh next = subdivided(grid, 1);
        const QVector<MeshEdge> boundary = boundaryEdges(next);
        QCOMPARE(boundary.size(), 16);
        for (int v : verticesOf(QSet<MeshEdge>(boundary.cbegin(), boundary.cend())))
            QCOMPARE(next.vertices[v].y(), 0.0f);
        // Vertex 4 of the grid is the plane's first edge point, which
        // meshEdges() puts first: the edge from corner 0 at (-1/2, 0, 1/2)
        // to corner 1 at (1/2, 0, 1/2).
        COMPARE_VECTOR(grid.vertices[4], QVector3D(0, 0, 0.5f));
        COMPARE_VECTOR(next.vertices[4], QVector3D(0, 0, 15.0f / 32.0f));
        // The inside did rise.
        QVERIFY(next.vertices[8].y() > 0.1f);
    }

    void openCubeKeepsItsRim() {
        // A cube with its top deleted. The rim is a boundary loop, so it
        // stays in the plane the top was in at every level, and stays wide:
        // the rim's limit is the cubic B-spline with the square as its
        // control polygon. Its nearest point to the axis is midway along a
        // side, 1/48 + 23/48 + 23/48 + 1/48 of the four nearest corners,
        // which is 11/24 (0.458) out; the corners' limits, at (1/3, 1/3),
        // are 0.471 out.
        const PolyMesh cube = makePrimitive("cube");
        int top = -1;
        for (int f = 0; f < cube.faces.size(); ++f)
            if (faceCenter(cube, f).y() > 0.49f)
                top = f;
        QVERIFY(top >= 0);
        const PolyMesh open = deleteFaces(cube, {top});
        QCOMPARE(open.vertices.size(), 8);
        QCOMPARE(boundaryEdges(open).size(), 4);
        for (int level = 1; level <= 3; ++level) {
            const PolyMesh result = subdivided(open, level);
            QVERIFY(allQuads(result));
            const QVector<MeshEdge> rim = boundaryEdges(result);
            QCOMPARE(rim.size(), 4 << level);
            // One loop: as many vertices as edges, each on two of them.
            QHash<int, int> ends;
            for (const MeshEdge &edge : rim)
                ++ends[edge.a], ++ends[edge.b];
            QCOMPARE(ends.size(), rim.size());
            for (int count : std::as_const(ends))
                QCOMPARE(count, 2);
            for (auto it = ends.cbegin(); it != ends.cend(); ++it) {
                const QVector3D &v = result.vertices[it.key()];
                QVERIFY2(qAbs(v.y() - 0.5f) < 1e-6f, qPrintable(str(v)));
                QVERIFY2(std::hypot(v.x(), v.z()) > 0.45f, qPrintable(str(v)));
            }
            // An open box has a disc's Euler characteristic.
            QCOMPARE(euler(result), 1);
        }
        // The rim's corners, between two rim edges, go along the rim only:
        // (-1/2, 1/2, -1/2) to (-3/8, 1/2, -3/8).
        const PolyMesh once = subdivided(open, 1);
        COMPARE_VECTOR(once.vertices[2], QVector3D(-0.375f, 0.5f, -0.375f));
    }

    // The shape of the result.

    void closedMeshesKeepTheirTopology() {
        // Each level splits faces and edges and adds vertices, but a ball
        // stays a ball (V - E + F = 2) and the torus keeps its hole (0).
        for (const QString &kind : meshKinds()) {
            if (kind == "plane")
                continue;
            const PolyMesh mesh = makePrimitive(kind);
            for (int level = 1; level <= 3; ++level) {
                const PolyMesh result = subdivided(mesh, level);
                QVERIFY2(euler(result) == (kind == "torus" ? 0 : 2), qPrintable(QString("%1 %2").arg(kind).arg(level)));
            }
        }
    }

    void everyFaceIsAQuadFacingOut() {
        // The convex primitives stay convex enough that every face of the
        // result faces away from the middle, which only holds if each quad
        // turns the way the face it came from turned.
        for (const QString kind : {"cube", "sphere", "cylinder", "cone"}) {
            const PolyMesh mesh = makePrimitive(kind);
            QVERIFY(facesOutward(mesh));
            for (int level = 1; level <= 2; ++level) {
                const PolyMesh result = subdivided(mesh, level);
                QVERIFY2(allQuads(result), qPrintable(kind));
                QVERIFY2(facesOutward(result), qPrintable(QString("%1 %2").arg(kind).arg(level)));
            }
        }
        QVERIFY(allQuads(subdivided(makePrimitive("torus"), 1)));
    }

    void closedMeshesStayClosedAndManifold() {
        // Every edge of the result is shared by exactly two faces, walked
        // once each way, and no vertex is left over.
        for (const QString &kind : meshKinds()) {
            if (kind == "plane")
                continue;
            for (int level = 1; level <= 2; ++level) {
                const PolyMesh result = subdivided(makePrimitive(kind), level);
                QVERIFY2(closed(result), qPrintable(QString("%1 %2").arg(kind).arg(level)));
                QVERIFY2(isValidMesh(result), qPrintable(kind));
                QCOMPARE(withoutUnusedVertices(result).vertices.size(), result.vertices.size());
            }
        }
    }

    void polygonsAndTrianglesSplitIntoQuads() {
        // A cylinder's caps are 32-cornered polygons: each becomes 32 quads
        // around a face point at the cap's centre.
        const PolyMesh cylinder = makePrimitive("cylinder");
        const PolyMesh once = subdivided(cylinder, 1);
        QCOMPARE(once.vertices.size(), 64 + 96 + 34);
        QCOMPARE(once.faces.size(), 32 * 4 + 2 * 32);
        QVERIFY(allQuads(once));
        COMPARE_VECTOR(once.vertices[64 + 96 + 32], QVector3D(0, 0.5f, 0));
        COMPARE_VECTOR(once.vertices[64 + 96 + 33], QVector3D(0, -0.5f, 0));

        // A lone triangle: three quads, its corners pulled in along its
        // edges, its face point at its centroid.
        PolyMesh triangle;
        triangle.vertices = {{0, 0, 0}, {1, 0, 0}, {0, 0, -1}};
        triangle.faces = {{0, 1, 2}};
        const PolyMesh split = subdivided(triangle, 1);
        QCOMPARE(split.vertices.size(), 3 + 3 + 1);
        QCOMPARE(split.faces.size(), 3);
        COMPARE_VECTOR(split.vertices[0], QVector3D(0.125f, 0, -0.125f));
        COMPARE_VECTOR(split.vertices[6], QVector3D(1.0f / 3, 0, -1.0f / 3));
        for (int f = 0; f < split.faces.size(); ++f)
            COMPARE_VECTOR(faceNormal(split, f), QVector3D(0, 1, 0));

        // A tetrahedron, all triangles and closed.
        PolyMesh tetra;
        tetra.vertices = {{1, 1, 1}, {1, -1, -1}, {-1, 1, -1}, {-1, -1, 1}};
        tetra.faces = {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}};
        QVERIFY(facesOutward(tetra));
        const PolyMesh smooth = subdivided(tetra, 2);
        QCOMPARE(smooth.faces.size(), 12 * 4);
        QVERIFY(closed(smooth));
        QCOMPARE(euler(smooth), 2);
        QVERIFY(facesOutward(smooth));
    }

    void nonManifoldEdgeIsACrease() {
        // Three triangles fanned around one edge, which no solid has. The
        // edge is treated as a crease: its point is its midpoint, and its
        // ends, where it meets the fins' boundaries in four sharp edges,
        // stay where they are.
        PolyMesh fins;
        fins.vertices = {{0, 0, 0}, {1, 0, 0}, {0.5f, 1, 0}, {0.5f, -1, 0}, {0.5f, 0, 1}};
        fins.faces = {{0, 1, 2}, {1, 0, 3}, {0, 1, 4}};
        const PolyMesh once = subdivided(fins, 1);
        QCOMPARE(once.faces.size(), 9);
        QVERIFY(allQuads(once));
        QVERIFY(isValidMesh(once));
        COMPARE_VECTOR(once.vertices[0], fins.vertices[0]);
        COMPARE_VECTOR(once.vertices[1], fins.vertices[1]);
        // The edge from 0 to 1 is the first edge.
        QCOMPARE(meshEdges(fins).first(), makeEdge(0, 1));
        COMPARE_VECTOR(once.vertices[5], QVector3D(0.5f, 0, 0));
        // The fins' tips are on two boundary edges each, and follow them.
        COMPARE_VECTOR(once.vertices[2], fins.vertices[2] * 0.75f + (fins.vertices[0] + fins.vertices[1]) * 0.125f);
        QCOMPARE(subdividedFaceCount(fins, 3), subdivided(fins, 3).faces.size());
    }

    void outOfShapeInputIsCleanedNotFatal() {
        // A face of two corners, faces with repeated corners, corners that
        // don't exist, an empty face, and a vertex nothing uses. Neighbouring
        // repeats are merged ({0, 1, 1, 2} and {2, 3, 4, 2} become
        // triangles); a face still out of shape after that is left out; the
        // unused vertex stays where it is. The two triangles that are left
        // touch only at vertex 2, where four boundary edges meet, so it is a
        // corner and stays put too.
        PolyMesh broken;
        broken.vertices = {{0, 0, 0}, {1, 0, 0}, {1, 0, -1}, {2, 0, -1}, {2, 0, -2}, {5, 5, 5}};
        broken.faces = {{0, 1}, {0, 1, 1, 2}, {2, 3, 4, 2}, {3, 4, 3, 5}, {0, 1, 99}, {-1, 0, 1}, {}};
        QVERIFY(!isValidMesh(broken));

        // Level 0 hands it back untouched, as it hands back anything.
        QCOMPARE(subdivided(broken, 0), broken);

        const PolyMesh once = subdivided(broken, 1);
        QCOMPARE(once.vertices.size(), 6 + 6 + 2);
        QCOMPARE(once.faces.size(), 6);
        QVERIFY(isValidMesh(once));
        QVERIFY(allQuads(once));
        COMPARE_VECTOR(once.vertices[5], broken.vertices[5]);
        COMPARE_VECTOR(once.vertices[2], broken.vertices[2]);
        QCOMPARE(subdividedFaceCount(broken, 1), 6);
        QCOMPARE(subdividedFaceCount(broken, 3), subdivided(broken, 3).faces.size());

        // Nothing at all to subdivide: the vertices stay, with no faces.
        PolyMesh points;
        points.vertices = {{1, 2, 3}, {4, 5, 6}};
        points.faces = {{0, 1}, {0, 0, 0}};
        const PolyMesh none = subdivided(points, 2);
        QCOMPARE(none.vertices, points.vertices);
        QVERIFY(none.faces.isEmpty());
        QCOMPARE(subdividedFaceCount(points, 2), 0);
        QVERIFY(subdivided(PolyMesh(), 3).vertices.isEmpty());
        QVERIFY(subdivided(PolyMesh(), 3).faces.isEmpty());

        // Faces wound against each other still subdivide, and the result is
        // still closed to a count of faces per edge.
        PolyMesh flipped = makePrimitive("cube");
        QVector<int> over = flipped.faces[0];
        std::reverse(over.begin(), over.end());
        flipped.faces[0] = over;
        const PolyMesh mixed = subdivided(flipped, 2);
        QCOMPARE(mixed.faces.size(), 96);
        QCOMPARE(euler(mixed), 2);
    }

    // Order, determinism and levels.

    void originalVerticesComeFirstInOrder() {
        // On the sphere, each of the first vertices is its original moved a
        // little, closer to it than to any other original; each edge point
        // lies near its edge's midpoint in meshEdges() order; each face
        // point is its face's centre; and each face's quads start at its own
        // corners in turn.
        const PolyMesh sphere = makePrimitive("sphere");
        const PolyMesh once = subdivided(sphere, 1);
        const int v = int(sphere.vertices.size());
        const QVector<MeshEdge> edges = meshEdges(sphere);
        const int e = int(edges.size());
        QCOMPARE(once.vertices.size(), v + e + sphere.faces.size());
        for (int i = 0; i < v; ++i) {
            const float moved = (once.vertices[i] - sphere.vertices[i]).length();
            QVERIFY(moved < 0.02f);
        }
        COMPARE_VECTOR(once.vertices[0] * QVector3D(1, 0, 1), QVector3D(0, 0, 0));
        QVERIFY(once.vertices[0].y() > 0.49f);
        for (int i = 0; i < e; ++i) {
            const QVector3D a = sphere.vertices[edges[i].a], b = sphere.vertices[edges[i].b];
            QVERIFY((once.vertices[v + i] - (a + b) / 2).length() < (a - b).length() / 4);
        }
        for (int f = 0; f < sphere.faces.size(); ++f)
            COMPARE_VECTOR(once.vertices[v + e + f], faceCenter(sphere, f));
        int quad = 0;
        for (const QVector<int> &face : sphere.faces)
            for (int corner : face)
                QCOMPARE(once.faces[quad++][0], corner);

        // It holds level after level: the first vertices of level 2 are
        // level 1's, moved.
        const PolyMesh twice = subdivided(sphere, 2);
        for (int i = 0; i < once.vertices.size(); ++i)
            QVERIFY((twice.vertices[i] - once.vertices[i]).length() < 0.02f);
    }

    void sameInputSameOutput() {
        // Results are saved, exported and compared, so a second run, and a
        // run on a deep copy that shares nothing with the first, give the
        // same mesh to the bit.
        for (const QString &kind : meshKinds()) {
            const PolyMesh mesh = makePrimitive(kind);
            PolyMesh copy;
            for (const QVector3D &p : mesh.vertices)
                copy.vertices << p;
            for (const QVector<int> &face : mesh.faces)
                copy.faces << QVector<int>(face.cbegin(), face.cend());
            const PolyMesh first = subdivided(mesh, 3);
            QCOMPARE(subdivided(mesh, 3), first);
            QCOMPARE(subdivided(copy, 3), first);
        }
    }

    void levelZeroIsTheMeshAndLevelsClamp() {
        const PolyMesh cube = makePrimitive("cube");
        QCOMPARE(subdivided(cube, 0), cube);
        QCOMPARE(subdivided(cube, -3), cube);
        QCOMPARE(maxSubdivisionLevel, 4);
        const PolyMesh most = subdivided(cube, maxSubdivisionLevel);
        QCOMPARE(most.faces.size(), 6 * 256);
        QCOMPARE(subdivided(cube, 9), most);
        QCOMPARE(subdividedFaceCount(cube, 9), 6 * 256);
        QCOMPARE(subdividedFaceCount(cube, -1), 6);
    }

    // The size, before paying for it.

    void faceCountIsPredicted() {
        for (const QString &kind : meshKinds()) {
            const PolyMesh mesh = makePrimitive(kind);
            for (int level = 0; level <= maxSubdivisionLevel; ++level)
                QVERIFY2(subdividedFaceCount(mesh, level) == subdivided(mesh, level).faces.size(),
                         qPrintable(QString("%1 %2").arg(kind).arg(level)));
        }
        // The sphere at the highest level is the size the limit is for.
        QCOMPARE(subdividedFaceCount(makePrimitive("sphere"), 4), (32 * 14 * 4 + 64 * 3) * 64);
    }

    void vertexCountIsPredicted() {
        // Every shape, at every level, and the awkward ones: fins around a
        // crease, faces out of shape and a vertex nothing uses, a cloud of
        // points with no face, and a mesh with no vertices at all.
        QVector<PolyMesh> meshes;
        for (const QString &kind : meshKinds())
            meshes << makePrimitive(kind);
        PolyMesh fins;
        fins.vertices = {{0, 0, 0}, {1, 0, 0}, {0.5f, 1, 0}, {0.5f, -1, 0}, {0.5f, 0, 1}};
        fins.faces = {{0, 1, 2}, {1, 0, 3}, {0, 1, 4}};
        PolyMesh broken;
        broken.vertices = {{0, 0, 0}, {1, 0, 0}, {1, 0, -1}, {2, 0, -1}, {2, 0, -2}, {5, 5, 5}};
        broken.faces = {{0, 1}, {0, 1, 1, 2}, {2, 3, 4, 2}, {3, 4, 3, 5}, {0, 1, 99}, {-1, 0, 1}, {}};
        PolyMesh points;
        points.vertices = {{1, 2, 3}, {4, 5, 6}};
        meshes << fins << broken << points << PolyMesh();
        for (int m = 0; m < meshes.size(); ++m)
            for (int level = 0; level <= maxSubdivisionLevel; ++level)
                QVERIFY2(subdividedVertexCount(meshes[m], level) == subdivided(meshes[m], level).vertices.size(),
                         qPrintable(QString("mesh %1 level %2").arg(m).arg(level)));
        // Clamped as the levels are; a cube's, by hand: 8, 26, 98, 386.
        const PolyMesh cube = makePrimitive("cube");
        QCOMPARE(subdividedVertexCount(cube, -1), 8);
        QCOMPARE(subdividedVertexCount(cube, 1), 26);
        QCOMPARE(subdividedVertexCount(cube, 3), 386);
        QCOMPARE(subdividedVertexCount(cube, 9), subdividedVertexCount(cube, maxSubdivisionLevel));
    }

    void limitStopsAtTheHighestLevelUnderIt() {
        // The cube has 6, 24, 96, 384 and 1536 faces at levels 0 to 4.
        const PolyMesh cube = makePrimitive("cube");
        QCOMPARE(subdivisionLevelWithin(cube, 4, 1536), 4);
        QCOMPARE(subdivisionLevelWithin(cube, 4, 1535), 3);
        // The limit is a most, so a count exactly at it is allowed.
        QCOMPARE(subdivisionLevelWithin(cube, 4, 384), 3);
        QCOMPARE(subdivisionLevelWithin(cube, 4, 383), 2);
        // It never goes past the level asked for, or the clamp.
        QCOMPARE(subdivisionLevelWithin(cube, 2, 1000000), 2);
        QCOMPARE(subdivisionLevelWithin(cube, 9, 1000000), 4);
        QCOMPARE(subdivisionLevelWithin(cube, 0, 1000000), 0);
        // Level 0 is always allowed, even for a mesh already over the
        // limit: it is the mesh as it is.
        QCOMPARE(subdivisionLevelWithin(cube, 4, 23), 0);
        QCOMPARE(subdivisionLevelWithin(cube, 4, 5), 0);

        int used = -1;
        const PolyMesh capped = subdividedWithin(cube, 4, 500, &used);
        QCOMPARE(used, 3);
        QCOMPARE(capped, subdivided(cube, 3));
        QCOMPARE(subdividedWithin(cube, 4, 5, &used), cube);
        QCOMPARE(used, 0);

        // A 100k cap takes the sphere to level 3, one short of its 127k.
        const PolyMesh sphere = makePrimitive("sphere");
        QCOMPARE(subdivisionLevelWithin(sphere, 4, 100000), 3);
    }

    // The surface it converges to.

    void cubeRoundsTowardASphere() {
        // Each level pulls the cube's corners in more than its face middles,
        // so the furthest vertex comes nearer the centre every level. The
        // corners all start the same distance away, so the spread between
        // nearest and furthest first opens, at level 1 (to 0.049, a tenth of
        // the size), and then closes as the shape rounds out: 0.016 at level
        // 2, 0.0123 at level 3. It doesn't close for ever. The surface
        // Catmull-Clark converges to from a cube is round but not a sphere
        // (at level 4 the points lie between 0.421 and 0.433 from the
        // centre), and once the points are near it the spread is that
        // surface's own: level 4 measures 0.0125,
        // a hair more than level 3 as points fill in where it bulges. So
        // the spread is checked to shrink up to level 3 and then to hold
        // within a tenth.
        const PolyMesh cube = makePrimitive("cube");
        QPair<float, float> last = distanceRange(cube);
        float lastSpread = -1;
        for (int level = 1; level <= maxSubdivisionLevel; ++level) {
            const QPair<float, float> range = distanceRange(subdivided(cube, level));
            QVERIFY2(range.second < last.second, qPrintable(QString::number(level)));
            const float spread = range.second - range.first;
            const QString message = QString("%1: %2 after %3").arg(level).arg(spread).arg(lastSpread);
            if (level == 2 || level == 3)
                QVERIFY2(spread < lastSpread, qPrintable(message));
            else if (level > 3)
                QVERIFY2(qAbs(spread - lastSpread) < 0.1f * lastSpread, qPrintable(message));
            last = range;
            lastSpread = spread;
        }
        // At the last level the shape is round to within 3% of its size: no
        // box comes near that, as a cube's corners are 73% further out than
        // its face middles.
        QVERIFY(lastSpread / last.second < 0.03f);
    }

    void largeResultsAreFast() {
        // The timings, best of three, for the cube and the sphere at every
        // level. The sphere at level 4 has 126,976 faces, and has to come in
        // well under a second for a modifier to keep up with editing.
        for (const QString kind : {"cube", "sphere"}) {
            const PolyMesh mesh = makePrimitive(kind);
            for (int level = 1; level <= maxSubdivisionLevel; ++level) {
                qint64 best = -1;
                qsizetype faces = 0;
                for (int run = 0; run < 3; ++run) {
                    QElapsedTimer timer;
                    timer.start();
                    faces = subdivided(mesh, level).faces.size();
                    const qint64 took = timer.nsecsElapsed();
                    best = best < 0 ? took : qMin(best, took);
                }
                qInfo("%s level %d: %lld faces in %.2f ms", qPrintable(kind), level, qint64(faces), double(best) / 1e6);
                if (kind == QLatin1String("sphere") && level == maxSubdivisionLevel)
                    QVERIFY2(best < qint64(500) * 1000 * 1000 * slower, qPrintable(QString::number(double(best) / 1e6)));
            }
        }
    }
};

QTEST_MAIN(SubdivisionTests)
#include "subdivision_tests.moc"
