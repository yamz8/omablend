#include <QElapsedTimer>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QRandomGenerator>
#include <QTest>

#include <algorithm>
#include <cmath>

#include "meshboolean.h"
#include "meshshape.h"
#include "slower.h"

namespace {

const double Pi = 3.14159265358979323846;

// Twice a face's area, along its normal. In doubles: faceNormal() takes a
// face of a few square millimetres for one of none.
struct Across {
    double x = 0, y = 0, z = 0;
    double length() const { return std::sqrt(x * x + y * y + z * z); }
    double along(const QVector3D &v) const { return (x * v.x() + y * v.y() + z * v.z()) / length(); }
};
Across across(const PolyMesh &mesh, int face) {
    const QVector<int> &corners = mesh.faces[face];
    Across sum;
    const QVector3D o = mesh.vertices[corners[0]];
    for (qsizetype i = 1; i + 1 < corners.size(); ++i) {
        const QVector3D a = mesh.vertices[corners[i]] - o, b = mesh.vertices[corners[i + 1]] - o;
        sum.x += double(a.y()) * b.z() - double(a.z()) * b.y();
        sum.y += double(a.z()) * b.x() - double(a.x()) * b.z();
        sum.z += double(a.x()) * b.y() - double(a.y()) * b.x();
    }
    return sum;
}

// Why a mesh is no good, or nothing. Every edge of a closed one is used
// exactly twice, once each way; every face has corners of its own and some
// area, and every vertex has a face.
QString problemWith(const PolyMesh &mesh, bool closed = true) {
    if (mesh.faces.isEmpty())
        return "has no faces";
    if (!isValidMesh(mesh))
        return "isn't a valid mesh";
    QSet<int> used;
    QHash<QPair<int, int>, int> walked;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const QVector<int> &face = mesh.faces[f];
        for (qsizetype i = 0; i < face.size(); ++i) {
            used.insert(face[i]);
            if (++walked[{face[i], face[(i + 1) % face.size()]}] > 1)
                return QString("walks the edge %1 to %2 twice the same way").arg(face[i]).arg(face[(i + 1) % face.size()]);
        }
        double around = 0;
        for (qsizetype i = 0; i < face.size(); ++i)
            around += mesh.vertices[face[i]].distanceToPoint(mesh.vertices[face[(i + 1) % face.size()]]);
        if (across(mesh, f).length() <= 1e-8 * around * around)
            return QString("has no area in face %1").arg(f);
    }
    if (used.size() != mesh.vertices.size())
        return "has vertices no face uses";
    for (const QVector3D &v : mesh.vertices)
        if (!std::isfinite(v.x()) || !std::isfinite(v.y()) || !std::isfinite(v.z()))
            return "has a vertex that isn't three numbers";
    if (closed) {
        for (auto it = walked.cbegin(); it != walked.cend(); ++it)
            if (!walked.contains({it.key().second, it.key().first}))
                return QString("is open at the edge %1 to %2").arg(it.key().first).arg(it.key().second);
        if (meshVolume(mesh) <= 0)
            return "is inside out";
    }
    return QString();
}

// The furthest any corner is from the plane of its face.
double bentBy(const PolyMesh &mesh) {
    double most = 0;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Across normal = across(mesh, f);
        const QVector3D centre = faceCenter(mesh, f);
        for (int corner : mesh.faces[f])
            most = std::max(most, std::abs(normal.along(mesh.vertices[corner] - centre)));
    }
    return most;
}

// How many times over the mesh surrounds a point, as the window will draw
// it: by its triangles.
double windingAt(const Mesh &mesh, const QVector3D &point) {
    double sum = 0;
    for (qsizetype i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const QVector3D a = mesh.positions[mesh.indices[i]] - point, b = mesh.positions[mesh.indices[i + 1]] - point,
                        c = mesh.positions[mesh.indices[i + 2]] - point;
        const double la = a.length(), lb = b.length(), lc = c.length();
        const double top = QVector3D::dotProduct(a, QVector3D::crossProduct(b, c));
        const double under = la * lb * lc + QVector3D::dotProduct(a, b) * lc + QVector3D::dotProduct(b, c) * la
                           + QVector3D::dotProduct(c, a) * lb;
        sum += 2 * std::atan2(top, under);
    }
    return sum / (4 * Pi);
}

Mesh drawn(const PolyMesh &mesh) { return triangulate(mesh, Shading::Flat); }

PolyMesh moved(PolyMesh mesh, const QMatrix4x4 &by) {
    for (QVector3D &v : mesh.vertices)
        v = by.map(v);
    return mesh;
}

PolyMesh box(const QVector3D &low, const QVector3D &high) {
    PolyMesh mesh = makePrimitive("cube");
    for (QVector3D &v : mesh.vertices)
        v = low + (v + QVector3D(0.5f, 0.5f, 0.5f)) * (high - low);
    return mesh;
}

// The two meshes as one.
PolyMesh both(PolyMesh a, const PolyMesh &b) {
    const int first = int(a.vertices.size());
    a.vertices += b.vertices;
    for (QVector<int> face : b.faces) {
        for (int &corner : face)
            corner += first;
        a.faces << face;
    }
    return a;
}

double between(QRandomGenerator &random, double low, double high) { return low + (high - low) * random.generateDouble(); }

QQuaternion anyTurn(QRandomGenerator &random) {
    return QQuaternion(float(between(random, -1, 1)), float(between(random, -1, 1)), float(between(random, -1, 1)),
                       float(between(random, -1, 1)))
        .normalized();
}

double polygonArea(const QVector<QPointF> &points) {
    double sum = 0;
    for (qsizetype i = 0; i < points.size(); ++i) {
        const QPointF a = points[i], b = points[(i + 1) % points.size()];
        sum += a.x() * b.y() - a.y() * b.x();
    }
    return sum / 2;
}

QVector<QPointF> circle(double radius, int sides, QPointF centre = {}) {
    QVector<QPointF> points;
    for (int i = 0; i < sides; ++i)
        points << centre + QPointF(radius * std::cos(2 * Pi * i / sides), radius * std::sin(2 * Pi * i / sides));
    return points;
}

double area(const PolyMesh &mesh, const QSet<int> &faces) {
    double sum = 0;
    for (int f : faces)
        sum += across(mesh, f).length() / 2;
    return sum;
}

QSet<MeshEdge> allEdges(const PolyMesh &mesh) {
    const QVector<MeshEdge> edges = meshEdges(mesh);
    return QSet<MeshEdge>(edges.cbegin(), edges.cend());
}

int faceUp(const PolyMesh &mesh) {
    for (int f = 0; f < mesh.faces.size(); ++f)
        if (faceNormal(mesh, f).y() > 0.99f)
            return f;
    return -1;
}

const QStringList Solids{"cube", "sphere", "cylinder", "cone", "torus"};

QString nameOf(BooleanKind kind) {
    return kind == BooleanKind::Union ? "union" : kind == BooleanKind::Difference ? "difference" : "intersection";
}

} // namespace

#define FINE(mesh, ...)                                                                                                \
    do {                                                                                                               \
        const QString problem = problemWith(mesh, ##__VA_ARGS__);                                                      \
        QVERIFY2(problem.isEmpty(), qPrintable(where + ": the result " + problem));                                    \
    } while (false)
#define NEAR(actual, expected, by)                                                                                     \
    do {                                                                                                               \
        const double x = (actual), y = (expected);                                                                     \
        QVERIFY2(std::abs(x - y) <= (by), qPrintable(QString("%1: %2 is %3, not %4").arg(where, #actual).arg(x, 0, 'g', 10).arg(y, 0, 'g', 10))); \
    } while (false)
#define DONE(result) QVERIFY2((result).ok(), qPrintable(where + ": " + (result).error))

class MeshShapeTests : public QObject {
    Q_OBJECT

private:
    // That the solid is nowhere folded through itself: every point is
    // outside it or inside it once.
    void checkInsides(const PolyMesh &mesh, const QString &where, int points, quint32 seed) {
        QRandomGenerator random(seed);
        QVector3D low = mesh.vertices.first(), high = low;
        for (const QVector3D &v : mesh.vertices)
            for (int axis = 0; axis < 3; ++axis)
                low[axis] = std::min(low[axis], v[axis]), high[axis] = std::max(high[axis], v[axis]);
        const Mesh triangles = drawn(mesh);
        for (int p = 0; p < points; ++p) {
            QVector3D at;
            for (int axis = 0; axis < 3; ++axis)
                at[axis] = float(between(random, low[axis], high[axis]));
            const double w = windingAt(triangles, at);
            QVERIFY2(std::abs(w) < 0.05 || std::abs(w - 1) < 0.05,
                     qPrintable(QString("%1: winding %2 at %3, %4, %5").arg(where).arg(w).arg(at.x()).arg(at.y()).arg(at.z())));
        }
    }

    // All three booleans of two solids, checked against each other's
    // volumes and, at random points, against the solids themselves.
    void checkBooleans(const PolyMesh &a, const PolyMesh &b, const QString &where, int points = 24, double common = -1,
                       quint32 seed = 1) {
        const double va = std::abs(meshVolume(a)), vb = std::abs(meshVolume(b));
        const ShapeResult u = meshBoolean(a, b, BooleanKind::Union), d = meshBoolean(a, b, BooleanKind::Difference),
                          i = meshBoolean(a, b, BooleanKind::Intersection);
        // What is closer than four millionths of their size may be joined,
        // so no surface moves by more.
        double extent = 0, surface = 0;
        for (const PolyMesh *mesh : {&a, &b}) {
            for (const QVector3D &v : mesh->vertices)
                extent = std::max(extent, double(std::max({std::abs(v.x()), std::abs(v.y()), std::abs(v.z())})));
            for (int f = 0; f < mesh->faces.size(); ++f)
                surface += across(*mesh, f).length() / 2;
        }
        const double most = std::max(1e-5 * (va + vb), 4e-6 * extent * surface);
        QVERIFY2(u.ok(), qPrintable(where + " union: " + u.error));
        const double vi = i.ok() ? meshVolume(i.mesh) : 0, vd = d.ok() ? meshVolume(d.mesh) : 0;
        if (common >= 0)
            NEAR(vi, common, most);
        // Nothing left is an error, and only right when nothing should be.
        QVERIFY2(i.ok() || i.error.contains("don't overlap"), qPrintable(where + " intersection: " + i.error));
        QVERIFY2(d.ok() || d.error.contains("Nothing is left"), qPrintable(where + " difference: " + d.error));
        NEAR(meshVolume(u.mesh), va + vb - vi, most);
        NEAR(vd, va - vi, most);
        QRandomGenerator random(seed);
        QVector3D low = b.vertices.first(), high = low;
        for (const QVector3D &v : b.vertices)
            for (int axis = 0; axis < 3; ++axis)
                low[axis] = std::min(low[axis], v[axis]), high[axis] = std::max(high[axis], v[axis]);
        const Mesh drawnA = drawn(a), drawnB = drawn(b);
        for (const ShapeResult *result : {&u, &d, &i}) {
            if (!result->ok())
                continue;
            const BooleanKind kind = result == &u ? BooleanKind::Union : result == &d ? BooleanKind::Difference : BooleanKind::Intersection;
            const QString problem = problemWith(result->mesh);
            QVERIFY2(problem.isEmpty(), qPrintable(where + " " + nameOf(kind) + ": the result " + problem));
            const Mesh mesh = drawn(result->mesh);
            for (int p = 0; p < points; ++p) {
                QVector3D at;
                for (int axis = 0; axis < 3; ++axis)
                    at[axis] = float(between(random, low[axis] - 0.1 * (high[axis] - low[axis]), high[axis] + 0.1 * (high[axis] - low[axis])));
                const double wa = std::abs(windingAt(drawnA, at)), wb = std::abs(windingAt(drawnB, at));
                // Too near a surface for the sum of angles to say.
                if (std::abs(wa - std::round(wa)) > 0.01 || std::abs(wb - std::round(wb)) > 0.01)
                    continue;
                const bool inA = wa > 0.5, inB = wb > 0.5;
                const bool in = kind == BooleanKind::Union ? inA || inB : kind == BooleanKind::Difference ? inA && !inB : inA && inB;
                const double w = windingAt(mesh, at);
                QVERIFY2(std::abs(w - (in ? 1 : 0)) < 0.05,
                         qPrintable(QString("%1 %2: winding %3 at %4, %5, %6, where it should be %7")
                                        .arg(where, nameOf(kind)).arg(w).arg(at.x()).arg(at.y()).arg(at.z()).arg(in ? 1 : 0)));
            }
        }
    }

private slots:
    void theHelpersKnowGoodFromBad() {
        for (const QString &kind : Solids)
            QCOMPARE(problemWith(makePrimitive(kind)), QString());
        PolyMesh open = makePrimitive("cube");
        open.faces.removeLast();
        QVERIFY(!problemWith(open).isEmpty());
        QVERIFY(!isClosedMesh(open));
        PolyMesh turned = makePrimitive("cube");
        QVector<int> over = turned.faces[0];
        std::reverse(over.begin(), over.end());
        turned.faces[0] = over;
        QVERIFY(!problemWith(turned).isEmpty());
        QCOMPARE(meshVolume(makePrimitive("cube")), 1.0);
        QVERIFY(std::abs(windingAt(drawn(makePrimitive("cube")), {0.1f, 0.2f, 0.3f}) - 1) < 1e-4);
        QVERIFY(std::abs(windingAt(drawn(makePrimitive("cube")), {1.1f, 0.2f, 0.3f})) < 1e-4);
    }

    // Insets.

    void insettingAFaceDrawsABorderInsideIt() {
        const QString where = "cube";
        const PolyMesh cube = makePrimitive("cube");
        const int top = faceUp(cube);
        const ShapeResult result = insetFaces(cube, {top}, 0.1f);
        DONE(result);
        FINE(result.mesh);
        QCOMPARE(result.faces, QSet<int>{top});
        QCOMPARE(result.mesh.faces.size(), 10);
        QCOMPARE(result.used, 0.1f);
        NEAR(meshVolume(result.mesh), 1, 1e-6);
        NEAR(area(result.mesh, result.faces), 0.64, 1e-6);
        QVERIFY(bentBy(result.mesh) < 1e-6);
    }

    void facesThatShareAnEdgeAreInsetTogether() {
        const QString where = "two faces of a cut cube";
        const PolyMesh cube = makePrimitive("cube");
        QSet<int> newFaces;
        const PolyMesh grid = subdivideFaces(cube, {faceUp(cube)}, &newFaces);
        const ShapeResult result = insetFaces(grid, newFaces, 0.1f);
        DONE(result);
        FINE(result.mesh);
        // Eight sides round the four, and nothing between them.
        QCOMPARE(result.mesh.faces.size(), grid.faces.size() + 8);
        NEAR(area(result.mesh, result.faces), 0.64, 1e-6);
        // Two that only touch at a corner go in on their own.
        QVector<int> corner;
        for (int f : std::as_const(newFaces))
            if (faceCenter(grid, f).x() * faceCenter(grid, f).z() > 0)
                corner << f;
        QCOMPARE(corner.size(), 2);
        const ShapeResult apart = insetFaces(grid, {corner[0], corner[1]}, 0.1f);
        DONE(apart);
        FINE(apart.mesh);
        QCOMPARE(apart.mesh.faces.size(), grid.faces.size() + 8);
        NEAR(area(apart.mesh, apart.faces), 2 * 0.3 * 0.3, 1e-6);
    }

    void aLargeInsetStopsShort() {
        const PolyMesh cube = makePrimitive("cube");
        for (float amount : {0.45f, 0.5f, 0.7f, 5.0f, 1e6f}) {
            const QString where = QString("inset by %1").arg(double(amount));
            const ShapeResult result = insetFaces(cube, {faceUp(cube)}, amount);
            DONE(result);
            FINE(result.mesh);
            QVERIFY(result.used <= 0.5f && result.used >= 0.45f);
            NEAR(area(result.mesh, result.faces), std::pow(1 - 2 * result.used, 2), 1e-5);
        }
    }

    void insetsKeepEveryShapeClosed() {
        QRandomGenerator random(7);
        for (const QString &kind : Solids) {
            const PolyMesh mesh = makePrimitive(kind);
            for (int round = 0; round < 40; ++round) {
                const double share = between(random, 0.02, 0.9);
                QSet<int> faces;
                for (int f = 0; f < mesh.faces.size(); ++f)
                    if (random.generateDouble() < share)
                        faces << f;
                if (faces.isEmpty() || faces.size() == mesh.faces.size())
                    faces = {int(random.bounded(int(mesh.faces.size())))};
                const float amount = float(std::pow(10, between(random, -4, 0.5)));
                const QString where = QString("%1, %2 faces, by %3").arg(kind).arg(faces.size()).arg(double(amount));
                const ShapeResult result = insetFaces(mesh, faces, amount);
                DONE(result);
                FINE(result.mesh);
                QVERIFY(result.used > 0 && result.used <= amount);
                QCOMPARE(result.faces, faces);
            }
        }
        const QString where = "plane";
        const ShapeResult plane = insetFaces(makePrimitive("plane"), {0}, 0.2f);
        DONE(plane);
        FINE(plane.mesh, false);
        NEAR(area(plane.mesh, {0}), 0.36, 1e-6);
    }

    void insetsThatCantBeDoneSayWhy() {
        const PolyMesh cube = makePrimitive("cube");
        for (float amount : {0.0f, -1.0f, NAN, INFINITY})
            QVERIFY(insetFaces(cube, {0}, amount).error.contains("above 0"));
        QVERIFY(insetFaces(cube, {}, 0.1f).error.contains("no faces"));
        QVERIFY(insetFaces(cube, {99}, 0.1f).error.contains("no faces"));
        QVERIFY(insetFaces(cube, facesWithin(cube, verticesOf(cube, {0, 1, 2, 3, 4, 5})), 0.1f).error.contains("closed surface"));
        QVERIFY(insetFaces(cube, {}, 0.1f).mesh.isEmpty());
    }

    // Bevels.

    void bevellingOneEdgeCutsAWedgeOff() {
        const PolyMesh cube = makePrimitive("cube");
        for (const MeshEdge &edge : meshEdges(cube)) {
            for (float width : {0.01f, 0.1f, 0.4f, 0.9f}) {
                const QString where = QString("edge %1-%2 by %3").arg(edge.a).arg(edge.b).arg(double(width));
                const ShapeResult flat = bevelEdges(cube, {edge}, width);
                DONE(flat);
                FINE(flat.mesh);
                QCOMPARE(flat.mesh.faces.size(), 7);
                QCOMPARE(flat.faces.size(), 1);
                QVERIFY(bentBy(flat.mesh) < 1e-6);
                NEAR(meshVolume(flat.mesh), 1 - width * width / 2.0, 1e-6);
                const ShapeResult round = bevelEdges(cube, {edge}, width, 32);
                DONE(round);
                FINE(round.mesh);
                QCOMPARE(round.faces.size(), 32);
                NEAR(meshVolume(round.mesh), 1 - width * width * (1 - Pi / 4), 1e-3 * width * width);
            }
        }
    }

    void bevellingEveryEdgeOfACube() {
        const PolyMesh cube = makePrimitive("cube");
        for (float width : {0.01f, 0.1f, 0.25f, 0.45f}) {
            const QString where = QString("by %1").arg(double(width));
            const double w = width, in = 1 - 2 * w;
            const ShapeResult flat = bevelEdges(cube, allEdges(cube), width);
            DONE(flat);
            FINE(flat.mesh);
            QCOMPARE(flat.mesh.faces.size(), 6 + 12 + 8);
            QCOMPARE(flat.mesh.vertices.size(), 24);
            NEAR(meshVolume(flat.mesh), 1 - 6 * w * w * in - 8 * w * w * w * 5 / 6, 1e-6);
            const ShapeResult round = bevelEdges(cube, allEdges(cube), width, 12);
            DONE(round);
            FINE(round.mesh);
            const double ball = in * in * in + 6 * w * in * in + 3 * Pi * w * w * in + 4 * Pi / 3 * w * w * w;
            // Twelve flat strips hold a little less than what is round.
            NEAR(meshVolume(round.mesh), ball, 0.04 * w * w);
        }
    }

    void aWideBevelStopsShort() {
        const PolyMesh cube = makePrimitive("cube");
        for (float width : {0.5f, 1.0f, 100.0f}) {
            const QString where = QString("by %1").arg(double(width));
            for (int segments : {1, 5}) {
                const ShapeResult all = bevelEdges(cube, allEdges(cube), width, segments);
                DONE(all);
                FINE(all.mesh);
                QVERIFY(all.used < 0.5f && all.used > 0.4f);
                const ShapeResult one = bevelEdges(cube, {meshEdges(cube).first()}, width, segments);
                DONE(one);
                FINE(one.mesh);
                QVERIFY(one.used <= width && one.used < 1.0f);
            }
        }
    }

    void bevelsKeepEveryShapeClosed() {
        QRandomGenerator random(11);
        QVector<QPair<QString, PolyMesh>> meshes;
        for (const QString &kind : Solids)
            meshes.append({kind, makePrimitive(kind)});
        const PolyMesh cube = makePrimitive("cube");
        meshes.append({"cut cube", subdivideFaces(cube, {0, 1, 2, 3, 4, 5})});
        const Extrusion step = extrudeFaces(subdivideFaces(cube, {faceUp(cube)}), {faceUp(cube)});
        PolyMesh steps = step.mesh;
        for (int v : step.vertices)
            steps.vertices[v] += QVector3D(0, 0.5f, 0);
        meshes.append({"step", steps});
        for (const auto &[name, mesh] : std::as_const(meshes)) {
            const QVector<MeshEdge> edges = meshEdges(mesh);
            for (int round = 0; round < 20; ++round) {
                const double share = round == 0 ? 1 : between(random, 0.01, 1);
                QSet<MeshEdge> chosen;
                for (const MeshEdge &edge : edges)
                    if (random.generateDouble() < share)
                        chosen << edge;
                if (chosen.isEmpty())
                    chosen << edges.first();
                const float width = float(std::pow(10, between(random, -3.5, 0)));
                const int segments = 1 + int(random.bounded(6));
                const QString where = QString("%1, round %2, %3 edges, by %4, %5 segments")
                                          .arg(name).arg(round).arg(chosen.size()).arg(double(width)).arg(segments);
                const ShapeResult result = bevelEdges(mesh, chosen, width, segments);
                DONE(result);
                FINE(result.mesh);
                QVERIFY(!result.faces.isEmpty());
                checkInsides(result.mesh, where, 20, quint32(round));
                if (QTest::currentTestFailed())
                    return;
                // Only the shapes with no hollows are sure to lose by it.
                if (name != "torus" && name != "step")
                    QVERIFY2(meshVolume(result.mesh) < meshVolume(mesh) + 1e-6, qPrintable(where));
            }
        }
    }

    void bevelsPassOverBorders() {
        const QString where = "a plane in four";
        const PolyMesh plane = subdivideFaces(makePrimitive("plane"), {0});
        const ShapeResult result = bevelEdges(plane, allEdges(plane), 0.1f, 2);
        DONE(result);
        FINE(result.mesh, false);
        NEAR(area(result.mesh, facesWithin(result.mesh, [&] {
            QSet<int> all;
            for (int v = 0; v < result.mesh.vertices.size(); ++v)
                all << v;
            return all;
        }())), 1, 1e-5);
        QVERIFY(bevelEdges(makePrimitive("plane"), allEdges(makePrimitive("plane")), 0.1f).error.contains("both sides"));
        const PolyMesh cube = makePrimitive("cube");
        QVERIFY(bevelEdges(cube, {}, 0.1f).error.contains("both sides"));
        QVERIFY(bevelEdges(cube, allEdges(cube), 0).error.contains("above 0"));
        QVERIFY(bevelEdges(cube, allEdges(cube), 0.1f, 0).error.contains("1 to 32"));
        QVERIFY(bevelEdges(cube, allEdges(cube), 0.1f, 33).error.contains("1 to 32"));
    }

    // Loop cuts.

    void aLoopCutGoesRoundACube() {
        const PolyMesh cube = makePrimitive("cube");
        for (const MeshEdge &edge : meshEdges(cube)) {
            for (int cuts : {1, 2, 7}) {
                for (float slide : {0.0f, 0.5f, -0.9f, 3.0f}) {
                    const QString where = QString("edge %1-%2, %3 cuts, slid %4").arg(edge.a).arg(edge.b).arg(cuts).arg(double(slide));
                    const ShapeResult result = loopCut(cube, edge, cuts, slide);
                    DONE(result);
                    FINE(result.mesh);
                    QCOMPARE(result.mesh.faces.size(), 6 + 4 * cuts);
                    QCOMPARE(result.edges.size(), 4 * cuts);
                    QVERIFY(edgesOf(result.mesh, {}).isEmpty());
                    for (const MeshEdge &made : result.edges)
                        QVERIFY(allEdges(result.mesh).contains(made));
                    NEAR(meshVolume(result.mesh), 1, 1e-6);
                    QVERIFY(bentBy(result.mesh) < 1e-6);
                    // Toward the end named second for a positive slide.
                    const QVector3D a = cube.vertices[edge.a], b = cube.vertices[edge.b];
                    double middle = 0;
                    for (const MeshEdge &made : result.edges)
                        middle += QVector3D::dotProduct(result.mesh.vertices[made.a] - a, b - a) / result.edges.size();
                    NEAR(middle, 0.5 + std::clamp(slide, -0.98f, 0.98f) / (cuts + 1), 1e-5);
                }
            }
        }
    }

    void aLoopCutStopsAtFacesThatArentQuads() {
        const PolyMesh cylinder = makePrimitive("cylinder");
        for (const MeshEdge &edge : meshEdges(cylinder)) {
            const QString where = QString("cylinder %1-%2").arg(edge.a).arg(edge.b);
            const bool upright = std::abs(cylinder.vertices[edge.a].y() - cylinder.vertices[edge.b].y()) > 0.5f;
            const ShapeResult result = loopCut(cylinder, edge, 2);
            DONE(result);
            FINE(result.mesh);
            // Up an upright edge it goes round; from a rim it cuts one side.
            QCOMPARE(result.edges.size(), upright ? 64 : 2);
            QCOMPARE(result.mesh.faces.size(), cylinder.faces.size() + (upright ? 64 : 2));
            NEAR(meshVolume(result.mesh), meshVolume(cylinder), 1e-5);
        }
        for (const QString &kind : QStringList{"sphere", "torus", "cone"}) {
            const PolyMesh mesh = makePrimitive(kind);
            const QVector<MeshEdge> edges = meshEdges(mesh);
            for (int e = 0; e < edges.size(); e += 7) {
                const MeshEdge edge = edges[e];
                const QString where = QString("%1 %2-%3").arg(kind).arg(edge.a).arg(edge.b);
                const ShapeResult result = loopCut(mesh, edge, 1, 0.3f);
                if (kind == "cone") {
                    QVERIFY(result.error.contains("quad"));
                    continue;
                }
                if (!result.ok()) {
                    QVERIFY(result.error.contains("quad"));
                    continue;
                }
                FINE(result.mesh);
            }
        }
        const QString where = "plane";
        const PolyMesh plane = subdivideFaces(makePrimitive("plane"), {0});
        const ShapeResult result = loopCut(plane, meshEdges(plane).first(), 3);
        DONE(result);
        FINE(result.mesh, false);
        QCOMPARE(result.mesh.faces.size(), 4 + 6);
    }

    void aLoopCutThatCrossesItselfStillCloses() {
        // Three quads round a corner make a ring that comes back across.
        for (const QString &kind : QStringList{"cube", "cylinder", "cone"}) {
            const PolyMesh mesh = [&] {
                const PolyMesh start = makePrimitive(kind);
                QSet<int> all;
                for (int f = 0; f < start.faces.size(); ++f)
                    all << f;
                return subdivideFaces(start, all);
            }();
            for (const MeshEdge &edge : meshEdges(mesh)) {
                const QString where = QString("divided %1 %2-%3").arg(kind).arg(edge.a).arg(edge.b);
                const ShapeResult result = loopCut(mesh, edge, 2, -0.4f);
                if (!result.ok()) {
                    QVERIFY(kind == "cone" && result.error.contains("quad"));
                    continue;
                }
                FINE(result.mesh);
            }
        }
    }

    void loopCutsThatCantBeDoneSayWhy() {
        const PolyMesh cube = makePrimitive("cube");
        QVERIFY(loopCut(cube, {0, 7}).error.contains("no edge"));
        QVERIFY(loopCut(cube, meshEdges(cube).first(), 0).error.contains("1 to 100"));
        QVERIFY(loopCut(cube, meshEdges(cube).first(), 1, NAN).error.contains("-1 to 1"));
    }

    // Solids from points.

    void aLatheTurnsAProfileIntoASolid() {
        for (int segments : {3, 4, 7, 32, 200}) {
            for (float degrees : {360.0f, 359.0f, 270.0f, 180.0f, 90.0f, 1.0f}) {
                const QString where = QString("%1 segments, %2 degrees").arg(segments).arg(double(degrees));
                // What a unit of radius squared sweeps, in flat slices.
                const double sweeps = segments * std::sin(degrees * Pi / 180 / segments) / 2;
                const bool whole = degrees == 360;
                struct Case {
                    QString name;
                    QVector<QPointF> profile;
                    double volume;
                    int faces;
                };
                const QVector<Case> cases{
                    {"cylinder", {{1, 0}, {1, 2}}, 2 * sweeps, segments + 2 + (whole ? 0 : 2)},
                    {"cylinder downward", {{1, 2}, {1, 0}}, 2 * sweeps, segments + 2 + (whole ? 0 : 2)},
                    {"cone", {{1, 0}, {0, 3}}, sweeps, segments + 1 + (whole ? 0 : 2)},
                    {"bicone", {{0, -1}, {1, 0}, {0, 1}}, 2 * sweeps / 3, 2 * segments + (whole ? 0 : 2)},
                    {"pipe", {{1, 0}, {2, 0}, {2, 1}, {1, 1}, {1, 0}}, 3 * sweeps, 4 * segments + (whole ? 0 : 2)},
                    {"hourglass", {{1, -1}, {0, 0}, {1, 1}}, 2 * sweeps / 3, 2 * segments + 2 + (whole ? 0 : 4)},
                    {"cup", {{0, 0}, {1, 0}, {1, 2}, {0.5, 2}, {0.5, 1}, {0, 1}}, (2 - 0.25) * sweeps,
                     3 * segments + 2 + (whole ? 0 : 2)},
                };
                for (const Case &c : cases) {
                    const QString where = QString("%1, %2 segments, %3 degrees").arg(c.name).arg(segments).arg(double(degrees));
                    const ShapeResult result = lathe(c.profile, segments, degrees);
                    DONE(result);
                    FINE(result.mesh);
                    NEAR(meshVolume(result.mesh), c.volume, 1e-5 * std::max(1.0, c.volume));
                    QCOMPARE(result.mesh.faces.size(), c.faces);
                    QCOMPARE(result.faces.size(), c.faces);
                    QVERIFY(bentBy(result.mesh) < 1e-5);
                }
            }
        }
        const QString where = "torus";
        QVector<QPointF> tube = circle(0.25, 16, {1, 0});
        const ShapeResult torus = lathe(tube << tube.first(), 48);
        DONE(torus);
        FINE(torus.mesh);
        QCOMPARE(torus.mesh.faces.size(), 48 * 16);
        QVERIFY(bentBy(torus.mesh) < 1e-5);
    }

    void randomProfilesTurnIntoClosedSolids() {
        QRandomGenerator random(3);
        for (int round = 0; round < 300; ++round) {
            // Always upward, so never across itself, and back to the axis
            // now and then.
            QVector<QPointF> profile;
            double y = between(random, -3, 3);
            const int count = 2 + int(random.bounded(12));
            for (int i = 0; i < count; ++i) {
                profile << QPointF(random.bounded(5) == 0 ? 0 : between(random, 0.05, 2), y);
                y += random.bounded(6) == 0 ? 0 : between(random, 0.05, 1);
            }
            const int segments = 3 + int(random.bounded(40));
            const float degrees = random.bounded(3) == 0 ? float(between(random, 5, 359)) : 360;
            const QString where = QString("round %1, %2 segments, %3 degrees").arg(round).arg(segments).arg(double(degrees));
            double volume = 0;
            for (int i = 0; i + 1 < profile.size(); ++i) {
                const double r = profile[i].x(), s = profile[i + 1].x();
                volume += (profile[i + 1].y() - profile[i].y()) * (r * r + r * s + s * s) / 3;
            }
            volume *= segments * std::sin(degrees * Pi / 180 / segments) / 2;
            const ShapeResult result = lathe(profile, segments, degrees);
            if (volume == 0) {
                QVERIFY(!result.ok());
                continue;
            }
            // Points level with each other can double back on themselves.
            if (!result.ok() && result.error.contains("itself"))
                continue;
            DONE(result);
            FINE(result.mesh);
            NEAR(meshVolume(result.mesh), volume, 2e-5 * std::max(1.0, volume));
        }
    }

    // Each number within its bounds, and all memory filled by what they come to together.
    void shapesTooLargeToMakeAreRefused() {
        QVector<QPointF> profile;
        QVector<QVector3D> path;
        for (int i = 0; i < 8000; ++i) {
            const double turn = i * 2 * M_PI / 8000;
            profile << QPointF(2 + std::cos(turn), std::sin(turn));
            path << QVector3D(float(i) * 10, 0, 0);
        }
        QVERIFY(sweep(profile, path, false, 0, {}).error.contains("points"));
        QVERIFY(lathe(profile, 512, 360, 0).error.contains("segments"));
    }

    void lathesThatCantBeDoneSayWhy() {
        QVERIFY(lathe({{1, 0}, {1, 1}}, 2).error.contains("3 to 512"));
        QVERIFY(lathe({{1, 0}, {1, 1}}, 8, 0).error.contains("360"));
        QVERIFY(lathe({{1, 0}, {1, 1}}, 8, 400).error.contains("360"));
        QVERIFY(lathe({{-1, 0}, {1, 1}}).error.contains("below 0"));
        QVERIFY(lathe({}).error.contains("two points"));
        QVERIFY(lathe({{1, 1}}).error.contains("two points"));
        QVERIFY(lathe({{0, 0}, {0, 1}}).error.contains("two points"));
        QVERIFY(lathe({{0, 0}, {2, 0}, {0, 1}, {2, 1}, {0.5, -1}}).error.contains("itself"));
        QVERIFY(lathe({{1, 0}, {NAN, 1}}).error.contains("two numbers"));
    }

    void anOutlineWithHolesBecomesASolid() {
        const QVector<QPointF> square{{0, 0}, {4, 0}, {4, 4}, {0, 4}};
        QVector<QPointF> clockwise = square;
        std::reverse(clockwise.begin(), clockwise.end());
        const QVector<QPointF> window{{1, 1}, {2, 1}, {2, 2}, {1, 2}};
        for (const QVector<QPointF> &outline : {square, clockwise}) {
            const QString where = "square";
            const ShapeResult plain = extrudeProfile(outline, {}, 0.5f);
            DONE(plain);
            FINE(plain.mesh);
            QCOMPARE(plain.mesh.faces.size(), 6);
            QCOMPARE(plain.faces.size(), 1);
            QVERIFY(faceNormal(plain.mesh, *plain.faces.cbegin()).z() > 0.99f);
            NEAR(meshVolume(plain.mesh), 8, 1e-5);
            const ShapeResult holed = extrudeProfile(outline, {window, circle(0.7, 24, {3, 3})}, 0.5f);
            DONE(holed);
            FINE(holed.mesh);
            NEAR(meshVolume(holed.mesh), (16 - 1 - polygonArea(circle(0.7, 24))) / 2, 1e-5);
            NEAR(area(holed.mesh, holed.faces), 16 - 1 - polygonArea(circle(0.7, 24)), 1e-5);
            // Two holes need a cut or two, not a triangle to every side.
            QVERIFY2(holed.faces.size() <= 4, qPrintable(QString::number(holed.faces.size())));
        }
    }

    void randomOutlinesWithRandomHoles() {
        QRandomGenerator random(5);
        for (int round = 0; round < 300; ++round) {
            // A ragged star, with ragged holes in the cells of a grid that
            // fits inside it.
            const double size = std::pow(10, between(random, -2, 3));
            QVector<QPointF> outline;
            const int sides = 5 + int(random.bounded(60));
            for (int i = 0; i < sides; ++i) {
                const double angle = 2 * Pi * (i + between(random, 0, 0.8)) / sides;
                outline << QPointF(std::cos(angle), std::sin(angle)) * (between(random, 1.6, 4) * size);
            }
            QVector<QVector<QPointF>> holes;
            double expected = std::abs(polygonArea(outline));
            const QPointF shift = QPointF(between(random, -1, 1), between(random, -1, 1)) * size;
            for (QPointF &p : outline)
                p += shift;
            const int cells = 1 + int(random.bounded(4));
            const double cell = 1.0 * size / cells;
            for (int x = 0; x < cells; ++x) {
                for (int y = 0; y < cells; ++y) {
                    if (random.bounded(3) == 0)
                        continue;
                    QVector<QPointF> hole;
                    const int corners = 3 + int(random.bounded(20));
                    for (int i = 0; i < corners; ++i) {
                        const double angle = 2 * Pi * (i + between(random, 0, 0.5)) / corners;
                        hole << QPointF(std::cos(angle), std::sin(angle)) * (cell * between(random, 0.2, 0.48));
                    }
                    expected -= std::abs(polygonArea(hole));
                    const QPointF at(-0.5 * size + (x + 0.5) * cell, -0.5 * size + (y + 0.5) * cell);
                    for (QPointF &p : hole)
                        p += at + shift;
                    if (random.bounded(2))
                        std::reverse(hole.begin(), hole.end());
                    holes << hole;
                }
            }
            const float depth = float(between(random, 0.1, 2) * size);
            const QString where = QString("round %1, %2 sides, %3 holes, size %4").arg(round).arg(sides).arg(holes.size()).arg(size);
            // A star with corners this close can still cross itself.
            const ShapeResult result = extrudeProfile(outline, holes, depth);
            DONE(result);
            FINE(result.mesh);
            NEAR(meshVolume(result.mesh) / (expected * depth), 1, 1e-4);
            NEAR(area(result.mesh, result.faces) / expected, 1, 1e-4);
            QVERIFY2(result.faces.size() <= 2 * holes.size() + 1, qPrintable(where + QString(": %1 faces").arg(result.faces.size())));
        }
    }

    void outlinesThatCantBeDoneSayWhy() {
        const QVector<QPointF> square{{0, 0}, {4, 0}, {4, 4}, {0, 4}}, small{{1, 1}, {2, 1}, {2, 2}, {1, 2}};
        QVERIFY(extrudeProfile(square, {}, 0).error.contains("depth"));
        QVERIFY(extrudeProfile({{0, 0}, {1, 1}}, {}, 1).error.contains("three points"));
        QVERIFY(extrudeProfile({{0, 0}, {1, 1}, {2, 2}}, {}, 1).error.contains("itself"));
        QVERIFY(extrudeProfile({{0, 0}, {1, 1}, {1, 0}, {0, 1}}, {}, 1).error.contains("itself"));
        QVERIFY(extrudeProfile(small, {square}, 1).error.contains("outside"));
        QVERIFY(extrudeProfile(square, {{{3, 3}, {5, 3}, {5, 5}}}, 1).error.contains("crosses or touches the outline"));
        QVERIFY(extrudeProfile(square, {{{0, 1}, {1, 1}, {1, 2}}}, 1).error.contains("crosses or touches the outline"));
        QVERIFY(extrudeProfile(square, {small, small}, 1).error.contains("Hole 2 crosses or touches hole 1"));
        QVERIFY(extrudeProfile(square, {{{0.5, 0.5}, {3, 0.5}, {3, 3}, {0.5, 3}}, small}, 1).error.contains("inside the other"));
        QVERIFY(extrudeProfile({{0, 0}, {1, 0}, {NAN, 1}}, {}, 1).error.contains("two numbers"));
    }

    void aSweepAlongAStraightPathIsAPrism() {
        QRandomGenerator random(9);
        const QVector<QPointF> profile = circle(0.3, 9);
        const double around = polygonArea(profile);
        for (int round = 0; round < 60; ++round) {
            const QVector3D way = anyTurn(random).rotatedVector({0, 0, 1}) * 5;
            const QString where = QString("round %1").arg(round);
            const ShapeResult result = sweep(profile, {{1, 2, 3}, QVector3D(1, 2, 3) + way});
            DONE(result);
            FINE(result.mesh);
            QCOMPARE(result.mesh.faces.size(), 9 + 2);
            NEAR(meshVolume(result.mesh), around * 5, 1e-4);
            QVERIFY(bentBy(result.mesh) < 1e-5);
            const ShapeResult cone = sweep(profile, {{1, 2, 3}, QVector3D(1, 2, 3) + way}, false, 0, {1, 0});
            DONE(cone);
            FINE(cone.mesh);
            QCOMPARE(cone.mesh.faces.size(), 9 + 1);
            NEAR(meshVolume(cone.mesh), around * 5 / 3, 1e-4);
        }
        // Up is up and right is right for a path coming toward the viewer,
        // as an outline made thick is.
        const QString where = "toward the viewer";
        const ShapeResult ahead = sweep({{0, 0}, {2, 0}, {0, 1}}, {{0, 0, 0}, {0, 0, 1}});
        DONE(ahead);
        float right = 0, up = 0;
        for (const QVector3D &v : ahead.mesh.vertices)
            right = std::max(right, v.x()), up = std::max(up, v.y());
        QCOMPARE(right, 2.0f);
        QCOMPARE(up, 1.0f);
    }

    void aSweepKeepsItsThicknessRoundCorners() {
        const QVector<QPointF> profile{{-0.1, -0.1}, {0.1, -0.1}, {0.1, 0.1}, {-0.1, 0.1}};
        const QString where = "frame";
        // Mitred and centred, a corner takes off inside what it adds outside.
        const ShapeResult frame = sweep(profile, {{0, 0, 0}, {2, 0, 0}, {2, 1, 0}, {0, 1, 0}}, true);
        DONE(frame);
        FINE(frame.mesh);
        QCOMPARE(frame.mesh.faces.size(), 16);
        NEAR(meshVolume(frame.mesh), 0.04 * 6, 1e-5);
        QVERIFY(bentBy(frame.mesh) < 1e-5);
        const ShapeResult elbow = sweep(profile, {{0, 0, 0}, {2, 0, 0}, {2, 0, 3}});
        DONE(elbow);
        FINE(elbow.mesh);
        NEAR(meshVolume(elbow.mesh), 0.04 * 5, 1e-5);
    }

    void randomPathsSweepClosedSolids() {
        QRandomGenerator random(13);
        int refused = 0;
        for (int round = 0; round < 300; ++round) {
            const bool closed = random.bounded(2);
            const int count = 3 + int(random.bounded(40));
            QVector<QVector3D> path;
            double length = 0;
            for (int i = 0; i < count; ++i) {
                const double angle = 2 * Pi * i / count;
                path << QVector3D(float(3 * std::cos(angle)), float(between(random, -0.2, 0.2) + std::sin(2 * angle)), float(3 * std::sin(angle)));
                if (i > 0)
                    length += (path[i] - path[i - 1]).length();
            }
            if (closed)
                length += (path.first() - path.last()).length();
            const QVector<QPointF> profile = circle(0.08, 3 + int(random.bounded(20)));
            const float twist = random.bounded(2) ? 0 : closed ? 360.0f * (int(random.bounded(5)) - 2) : float(between(random, -900, 900));
            QVector<float> scales;
            if (random.bounded(3) == 0)
                for (int i = 0; i < count; ++i)
                    scales << float(between(random, 0.5, 1.2));
            const QString where = QString("round %1, %2 points, %3, twisted %4, %5 scales").arg(round).arg(count)
                                      .arg(closed ? "closed" : "open").arg(double(twist)).arg(scales.size());
            const ShapeResult result = sweep(profile, path, closed, twist, scales);
            if (!result.ok()) {
                QVERIFY2(result.error.contains("bends too tightly") || result.error.contains("doubles back"), qPrintable(where + result.error));
                ++refused;
                continue;
            }
            FINE(result.mesh);
            checkInsides(result.mesh, where, 6, quint32(round));
            if (QTest::currentTestFailed())
                return;
            if (scales.isEmpty() && twist == 0)
                NEAR(meshVolume(result.mesh) / (polygonArea(profile) * length), 1, 0.01);
        }
        QVERIFY2(refused < 30, qPrintable(QString::number(refused)));
    }

    void sweepsThatCantBeDoneSayWhy() {
        const QVector<QPointF> profile = circle(0.3, 8);
        QVERIFY(sweep({{0, 0}, {1, 1}}, {{0, 0, 0}, {1, 0, 0}}).error.contains("three points"));
        QVERIFY(sweep({{0, 0}, {1, 1}, {1, 0}, {0, 1}}, {{0, 0, 0}, {1, 0, 0}}).error.contains("itself"));
        QVERIFY(sweep(profile, {{0, 0, 0}}).error.contains("two points"));
        QVERIFY(sweep(profile, {}).error.contains("two points"));
        QVERIFY(sweep(profile, {{1, 1, 1}, {1, 1, 1}}).error.contains("two points"));
        QVERIFY(sweep(profile, {{0, 0, 0}, {1, 0, 0}}, true).error.contains("three points"));
        QVERIFY(sweep(profile, {{0, 0, 0}, {5, 0, 0}, {0, 0, 0.01f}}).error.contains("doubles back"));
        QVERIFY(sweep(profile, {{0, 0, 0}, {0.1f, 0, 0}, {0.1f, 0.1f, 0}, {0, 0.1f, 0}}, true).error.contains("bends too tightly"));
        QVERIFY(sweep(profile, {{0, 0, 0}, {3, 0, 0}, {3, 3, 0}}, true, 90).error.contains("whole turns"));
        QVERIFY(sweep(profile, {{0, 0, 0}, {3, 0, 0}, {3, 3, 0}}, false, 0, {1, 1, 1, 1}).error.contains("3 points and 4 scales"));
        QVERIFY(sweep(profile, {{0, 0, 0}, {3, 0, 0}, {3, 3, 0}}, false, 0, {1, 0, 1}).error.contains("only the ends"));
        QVERIFY(sweep(profile, {{0, 0, 0}, {3, 0, 0}}, false, 0, {-1}).error.contains("below 0"));
    }

    // Booleans.

    void boxesThatOverlapTouchOrShareFaces() {
        const PolyMesh cube = makePrimitive("cube");
        struct Case {
            QString name;
            QVector3D low, high;
            double common;
            int united, cut; // Faces, or 0 for whatever it takes.
        };
        const QVector<Case> cases{
            {"over a corner", {0, 0, 0}, {1, 1, 1}, 0.125, 12, 9},
            {"through", {-0.2f, -1, -0.2f}, {0.2f, 1, 0.2f}, 0.16, 0, 0},
            {"the same", {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}, 1, 6, 0},
            {"side by side", {0.5f, -0.5f, -0.5f}, {1.5f, 0.5f, 0.5f}, 0, 6, 6},
            {"overlapping in line", {0, -0.5f, -0.5f}, {1.5f, 0.5f, 0.5f}, 0.5, 6, 6},
            {"a pocket flush with the top", {-0.2f, 0, -0.2f}, {0.2f, 0.5f, 0.2f}, 0.08, 6, 0},
            {"a notch flush with three sides", {0, 0, 0}, {0.5f, 0.5f, 0.5f}, 0.125, 6, 9},
            {"a slot flush with both ends", {-0.5f, 0, -0.2f}, {0.5f, 0.5f, 0.2f}, 0.2, 6, 10},
            {"standing on the top", {-0.2f, 0.5f, -0.2f}, {0.2f, 1, 0.2f}, 0, 0, 6},
            {"standing on the edge of the top", {0.1f, 0.5f, -0.2f}, {0.5f, 1, 0.2f}, 0, 0, 6},
            {"edge to edge", {0.5f, 0.5f, -0.5f}, {1.5f, 1.5f, 0.5f}, 0, 12, 6},
            {"corner to corner", {0.5f, 0.5f, 0.5f}, {1.5f, 1.5f, 1.5f}, 0, 12, 6},
            {"apart", {2, 2, 2}, {3, 3, 3}, 0, 12, 6},
            {"inside", {-0.1f, -0.1f, -0.1f}, {0.1f, 0.1f, 0.1f}, 0.008, 6, 12},
            {"round it", {-1, -1, -1}, {1, 1, 1}, 1, 6, 0},
        };
        for (const Case &c : cases) {
            const PolyMesh other = box(c.low, c.high);
            checkBooleans(cube, other, c.name, 60, c.common);
            const ShapeResult united = meshBoolean(cube, other, BooleanKind::Union), cut = meshBoolean(cube, other, BooleanKind::Difference);
            QVERIFY(!QTest::currentTestFailed());
            if (c.united)
                QVERIFY2(united.mesh.faces.size() == c.united, qPrintable(QString("%1: %2 faces united").arg(c.name).arg(united.mesh.faces.size())));
            if (c.cut)
                QVERIFY2(cut.mesh.faces.size() == c.cut, qPrintable(QString("%1: %2 faces cut").arg(c.name).arg(cut.mesh.faces.size())));
            QVERIFY2(bentBy(united.mesh) < 1e-6, qPrintable(c.name));
        }
    }

    // The same, turned and moved so that nothing is quite where it was: what
    // was flush is only so to a float's rounding.
    void flushStaysFlushHoweverItsTurned() {
        QRandomGenerator random(21);
        const PolyMesh cube = makePrimitive("cube");
        const QVector<QPair<QVector3D, QVector3D>> boxes{
            {{-0.2f, 0, -0.2f}, {0.2f, 0.5f, 0.2f}},     {{0, 0, 0}, {0.5f, 0.5f, 0.5f}},
            {{-0.5f, 0, -0.2f}, {0.5f, 0.5f, 0.2f}},     {{0.5f, -0.5f, -0.5f}, {1.5f, 0.5f, 0.5f}},
            {{-0.2f, 0.5f, -0.2f}, {0.2f, 1, 0.2f}},     {{0, -0.5f, -0.5f}, {1.5f, 0.5f, 0.5f}},
            {{-0.2f, -0.5f, -0.2f}, {0.2f, 0.5f, 0.2f}}, {{-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}},
        };
        const QVector<int> cutFaces{0, 9, 10, 6, 6, 6, 0, 0};
        for (int round = 0; round < 40; ++round) {
            const double size = std::pow(10, between(random, -2, 2));
            QMatrix4x4 by;
            by.translate(QVector3D(float(between(random, -3, 3)), float(between(random, -3, 3)), float(between(random, -3, 3))) * float(size));
            by.rotate(anyTurn(random));
            by.scale(float(size));
            for (int i = 0; i < boxes.size(); ++i) {
                const QString where = QString("round %1, box %2, size %3").arg(round).arg(i).arg(size);
                const QVector3D span = boxes[i].second - boxes[i].first;
                // The second goes there by a way of its own, as an object
                // with its own turn and size does.
                QMatrix4x4 other = by;
                other.translate((boxes[i].first + boxes[i].second) / 2);
                other.scale(span);
                const PolyMesh a = moved(cube, by), b = moved(cube, other);
                const double volume = size * size * size;
                const double common = i == 3 || i == 4 ? 0 : i == 5 ? 0.5 : i == 7 ? 1 : double(span.x()) * span.y() * span.z();
                checkBooleans(a, b, where, 6, common * volume, quint32(round));
                if (QTest::currentTestFailed())
                    return;
                const ShapeResult cut = meshBoolean(a, b, BooleanKind::Difference);
                if (cutFaces[i])
                    QVERIFY2(cut.mesh.faces.size() == cutFaces[i], qPrintable(QString("%1: %2 faces").arg(where).arg(cut.mesh.faces.size())));
            }
        }
    }

    // Off by anything from nothing to a thousandth, where what counts as
    // touching and what doesn't meet.
    void almostFlushIsFlushOrIsnt() {
        QRandomGenerator random(31);
        // A cube costs next to nothing, so it is tried far more often.
        for (int round = 0; round < 340; ++round) {
            const QString kind = round < 40 ? Solids[random.bounded(int(Solids.size()))] : QString("cube");
            const double off = std::pow(10, between(random, -8, -3));
            const auto little = [&] { return float(between(random, -off, off)); };
            const PolyMesh solid = makePrimitive(kind);
            // The same again, nearly where it was, or a box nearly flush
            // with the top or bottom of it.
            QMatrix4x4 by;
            if (round % 2) {
                by.translate(little(), little(), little());
                by.rotate(float(off * 57), float(between(random, -1, 1)), float(between(random, -1, 1)), 1);
                by.scale(1 + little(), 1 + little(), 1 + little());
            } else {
                by.translate(little(), (random.bounded(2) ? 0.5f : -0.5f) * float(random.bounded(2) ? 1.5 : 0.5) + little(), little());
                by.scale(random.bounded(2) ? 1 : 0.5f, 0.5f, 1);
            }
            checkBooleans(solid, moved(round % 2 ? solid : makePrimitive("cube"), by),
                          QString("round %1, %2 off by %3").arg(round).arg(kind).arg(off), 6, -1, quint32(round));
            if (QTest::currentTestFailed())
                return;
        }
    }

    void aCylinderThroughAWall() {
        const PolyMesh wall = box({-2, -1.5f, -0.1f}, {2, 1.5f, 0.1f});
        const PolyMesh cylinder = makePrimitive("cylinder");
        const double round = 32 * std::sin(2 * Pi / 32) / 2 * 0.25;
        for (float length : {1.0f, 0.2f, 0.15f}) {
            const QString where = QString("%1 long").arg(double(length));
            QMatrix4x4 by;
            by.translate(0.3f, 0.2f, 0);
            by.rotate(90, 1, 0, 0);
            by.scale(1, length, 1);
            const PolyMesh drill = moved(cylinder, by);
            checkBooleans(wall, drill, where, 60, round * std::min(0.2, double(length)));
            if (QTest::currentTestFailed())
                return;
            const ShapeResult hole = meshBoolean(wall, drill, BooleanKind::Difference);
            if (length < 0.2f)
                continue;
            // The hole's walls are the drill's sides, whole; the front and
            // back are split only as a hole makes them.
            QCOMPARE(hole.faces.size(), 32);
            QVERIFY2(hole.mesh.faces.size() <= 32 + 4 + 4, qPrintable(QString::number(hole.mesh.faces.size())));
            QCOMPARE(hole.mesh.vertices.size(), 8 + 64);
            for (int f : hole.faces)
                QCOMPARE(hole.mesh.faces[f].size(), 4);
        }
    }

    void ballsThatOverlap() {
        const PolyMesh ball = makePrimitive("sphere");
        QRandomGenerator random(17);
        for (float apart : {0.0f, 0.001f, 0.1f, 0.5f, 0.99f, 1.0f}) {
            for (int axis = 0; axis < 3; ++axis) {
                QMatrix4x4 by;
                QVector3D way;
                way[axis] = apart;
                by.translate(way);
                checkBooleans(ball, moved(ball, by), QString("%1 apart along %2").arg(double(apart)).arg(axis), 20);
                if (QTest::currentTestFailed())
                    return;
            }
        }
    }

    void everySolidWithEveryOther() {
        QRandomGenerator random(19);
        for (int round = 0; round < 1; ++round) {
            for (const QString &first : Solids) {
                for (const QString &second : Solids) {
                    QMatrix4x4 by;
                    by.translate(QVector3D(float(between(random, -0.6, 0.6)), float(between(random, -0.6, 0.6)), float(between(random, -0.6, 0.6))));
                    by.rotate(anyTurn(random));
                    by.scale(float(between(random, 0.3, 1.5)));
                    checkBooleans(makePrimitive(first), moved(makePrimitive(second), by),
                                  QString("%1 and %2, round %3").arg(first, second).arg(round), 12, -1, quint32(round));
                    if (QTest::currentTestFailed())
                        return;
                }
            }
        }
        // Lined up, turned by quarters and moved by halves, so that faces,
        // edges and corners fall on one another.
        for (const QString &first : Solids) {
            for (const QString &second : Solids) {
                for (int place : {0, 3, 5}) {
                    QMatrix4x4 by;
                    by.translate(place & 1 ? 0.5f : 0, place & 2 ? 0.5f : 0, place & 4 ? 0.5f : 0);
                    by.rotate(90, place & 1, (place & 2) / 2, place == 0 || (place & 4));
                    if (place % 3 == 0)
                        by.scale(0.5f);
                    checkBooleans(makePrimitive(first), moved(makePrimitive(second), by),
                                  QString("%1 and %2, place %3").arg(first, second).arg(place), 6);
                    if (QTest::currentTestFailed())
                        return;
                }
            }
        }
    }

    // Bevelled, turned, extruded and swept solids of any size and
    // proportion, cut by one another.
    void whatTheOthersMakeCanBeCut() {
        QRandomGenerator random(29);
        const auto any = [&](QString *name) {
            const PolyMesh cube = makePrimitive("cube");
            switch (random.bounded(5)) {
            case 0:
                *name = "bevelled";
                return bevelEdges(cube, allEdges(cube), float(between(random, 0.02, 0.45)), 1 + int(random.bounded(5))).mesh;
            case 1: {
                *name = "turned";
                QVector<QPointF> profile;
                for (int i = 0; i < 5; ++i)
                    profile << QPointF(random.bounded(4) == 0 ? 0 : between(random, 0.1, 0.5), 0.25 * i - 0.5);
                profile[2].setX(0.4);
                return lathe(profile, 3 + int(random.bounded(40)), random.bounded(2) ? 360 : float(between(random, 20, 340))).mesh;
            }
            case 2:
                *name = "extruded";
                return extrudeProfile(circle(0.5, 3 + int(random.bounded(30))), {circle(0.1, 12), circle(0.07, 5, {0.0, 0.17})},
                                      float(between(random, 0.1, 1))).mesh;
            case 3:
                *name = "swept";
                return sweep(circle(0.1, 3 + int(random.bounded(9))), {{-0.5f, 0, 0}, {0, 0.3f, 0}, {0.3f, 0, 0.4f}, {0, -0.4f, 0}},
                             random.bounded(2), random.bounded(2) ? 360 : 0).mesh;
            default:
                *name = "plain";
                return makePrimitive(Solids[random.bounded(int(Solids.size()))]);
            }
        };
        const auto size = [&] { return float(std::pow(10, between(random, -1.5, 0.5))); };
        for (int round = 0; round < 40; ++round) {
            QString first, second;
            PolyMesh a = any(&first), b = any(&second);
            QMatrix4x4 stretch, by;
            stretch.scale(size() * 4, size() * 4, size() * 4);
            a = moved(a, stretch);
            // Somewhere on the first, most often its surface.
            by.translate(a.vertices[random.bounded(int(a.vertices.size()))] * float(random.bounded(2) ? 1 : between(random, 0, 1)));
            if (random.bounded(2))
                by.rotate(anyTurn(random));
            by.scale(size() * 2, size() * 2, size() * 2);
            b = moved(b, by);
            // And both well away from the origin, now and then.
            QMatrix4x4 away;
            if (random.bounded(4) == 0)
                away.translate(40, -20, 30);
            checkBooleans(moved(a, away), moved(b, away), QString("round %1, %2 and %3").arg(round).arg(first, second), 12, -1, quint32(round));
            if (QTest::currentTestFailed())
                return;
        }
    }

    // One cut after another, each into what the last one left.
    void cutsOnCutsOnCuts() {
        QRandomGenerator random(23);
        for (int run = 0; run < 2; ++run) {
            PolyMesh mesh = makePrimitive("cube");
            for (int step = 0; step < 10; ++step) {
                const QString kind = Solids[random.bounded(int(Solids.size()))];
                QMatrix4x4 by;
                const bool square = random.bounded(2);
                const auto along = [&] { return square ? float(random.bounded(5)) / 4 - 0.5f : float(between(random, -0.6, 0.6)); };
                by.translate(along(), along(), along());
                if (!square)
                    by.rotate(anyTurn(random));
                by.scale(square ? 0.25f * (1 + random.bounded(3)) : float(between(random, 0.1, 0.6)));
                const PolyMesh tool = moved(makePrimitive(kind), by);
                const QString where = QString("run %1, step %2, %3").arg(run).arg(step).arg(kind);
                checkBooleans(mesh, tool, where, 8, -1, quint32(step));
                if (QTest::currentTestFailed())
                    return;
                const ShapeResult next = meshBoolean(mesh, tool, random.bounded(3) == 0 ? BooleanKind::Union : BooleanKind::Difference);
                DONE(next);
                mesh = next.mesh;
            }
        }
    }

    void whatNothingCutStaysAsItWas() {
        const PolyMesh ball = makePrimitive("sphere");
        const ShapeResult far = meshBoolean(ball, box({3, 3, 3}, {4, 4, 4}), BooleanKind::Difference);
        QVERIFY(far.ok());
        QCOMPARE(far.mesh.faces.size(), ball.faces.size());
        QCOMPARE(far.mesh.vertices.size(), ball.vertices.size());
        QVERIFY(far.faces.isEmpty());
        // A cube with a loop cut keeps the loop where the cutter isn't.
        const PolyMesh cube = makePrimitive("cube");
        const ShapeResult looped = loopCut(cube, meshEdges(cube).first(), 1);
        const ShapeResult notched = meshBoolean(looped.mesh, box({0.4f, 0.4f, 0.4f}, {1, 1, 1}), BooleanKind::Difference);
        QVERIFY(notched.ok());
        QCOMPARE(notched.mesh.faces.size(), looped.mesh.faces.size() + 3);
        QCOMPARE(notched.faces.size(), 3);
    }

    void solidsInSeveralPartsOrInsideOut() {
        const QString where = "parts";
        // Two boxes in one mesh that overlap count once where they do.
        const PolyMesh cross = both(box({-1, -0.2f, -0.2f}, {1, 0.2f, 0.2f}), box({-0.2f, -1, -0.2f}, {0.2f, 1, 0.2f}));
        const ShapeResult joined = meshBoolean(cross, box({5, 5, 5}, {6, 6, 6}), BooleanKind::Difference);
        DONE(joined);
        FINE(joined.mesh);
        NEAR(meshVolume(joined.mesh), 2 * 0.32 - 0.064, 1e-5);
        PolyMesh inward = makePrimitive("cube");
        inward.faces.turnOver();
        checkBooleans(inward, box({0, 0, 0}, {1, 1, 1}), "inside out", 30, 0.125);
        // A shell: a ball with a ball-shaped hollow.
        QMatrix4x4 half;
        half.scale(0.8f);
        const ShapeResult shell = meshBoolean(makePrimitive("sphere"), moved(makePrimitive("sphere"), half), BooleanKind::Difference);
        DONE(shell);
        checkBooleans(shell.mesh, box({0, 0, 0}, {1, 1, 1}), "shell", 60);
    }

    void booleansThatCantBeDoneSayWhy() {
        const PolyMesh cube = makePrimitive("cube");
        PolyMesh open = cube;
        open.faces.removeLast();
        for (BooleanKind kind : {BooleanKind::Union, BooleanKind::Difference, BooleanKind::Intersection}) {
            QVERIFY(meshBoolean(open, cube, kind).error.contains("first solid is open"));
            QVERIFY(meshBoolean(cube, makePrimitive("plane"), kind).error.contains("second solid is open"));
            QVERIFY(meshBoolean(cube, {}, kind).error.contains("no faces"));
            QVERIFY(meshBoolean(open, cube, kind).mesh.isEmpty());
        }
        const PolyMesh far = box({3, 3, 3}, {4, 4, 4});
        QVERIFY(meshBoolean(cube, far, BooleanKind::Intersection).error.contains("don't overlap"));
        QVERIFY(meshBoolean(cube, box({-1, -1, -1}, {1, 1, 1}), BooleanKind::Difference).error.contains("Nothing is left"));
        PolyMesh lost = cube;
        lost.vertices[0].setX(NAN);
        QVERIFY(meshBoolean(lost, cube, BooleanKind::Union).error.contains("three numbers"));
    }

    void theSameSolidsGiveTheSameAnswer() {
        const PolyMesh ball = makePrimitive("sphere");
        QMatrix4x4 by;
        by.translate(0.3f, 0.2f, 0.1f);
        const PolyMesh other = moved(makePrimitive("torus"), by);
        const ShapeResult once = meshBoolean(ball, other, BooleanKind::Difference);
        for (int i = 0; i < 3; ++i) {
            const ShapeResult again = meshBoolean(ball, other, BooleanKind::Difference);
            QVERIFY(again.mesh == once.mesh);
            QCOMPARE(again.faces, once.faces);
        }
        const PolyMesh cube = makePrimitive("cube");
        QVERIFY(bevelEdges(cube, allEdges(cube), 0.1f, 4).mesh == bevelEdges(cube, allEdges(cube), 0.1f, 4).mesh);
    }

    void largeSolidsDontTakeLong() {
        const auto ball = [](int rings, const QVector3D &at) {
            QVector<QPointF> half;
            for (int i = 0; i <= rings; ++i)
                half << QPointF(i == 0 || i == rings ? 0 : std::sin(Pi * i / rings), -std::cos(Pi * i / rings));
            PolyMesh mesh = lathe(half, 2 * rings).mesh;
            for (QVector3D &v : mesh.vertices)
                v += at;
            return mesh;
        };
        const PolyMesh a = ball(60, {}), b = ball(60, {0.7f, 0.31f, 0.22f});
        QElapsedTimer timer;
        timer.start();
        const ShapeResult result = meshBoolean(a, b, BooleanKind::Difference);
        const qint64 took = timer.elapsed();
        QVERIFY2(result.ok(), qPrintable(result.error));
        qInfo("%lld faces less %lld in %lld ms", qlonglong(a.faces.size()), qlonglong(b.faces.size()), qlonglong(took));
        QVERIFY2(took < 5000 * slower, qPrintable(QString::number(took)));
    }
};

QTEST_MAIN(MeshShapeTests)
#include "meshshape_tests.moc"
