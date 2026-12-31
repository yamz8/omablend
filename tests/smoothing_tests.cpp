// Edges marked sharp: what light does at them, that every way of drawing agrees,
// how they are set, and how they go in and out of files.

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <random>

#include "attributes.h"
#include "backend.h"
#include "describe.h"
#include "environment.h"
#include "gltfstage.h"
#include "hair.h"
#include "leftout.h"
#include "importparts.h"
#include "livesurface.h"
#include "meshboolean.h"
#include "meshedit.h"
#include "meshshape.h"
#include "modelling.h"
#include "modifiers.h"
#include "objexport.h"
#include "objimport.h"
#include "pathtrace.h"
#include "remesh.h"
#include "scenefile.h"
#include "sceneops.h"
#include "smoothing.h"
#include "subdivision.h"
#include "viewportgeometry.h"

namespace {
using Normals = QVector<QVector<QVector3D>>;

PolyMesh withMarks(const PolyMesh &mesh, const QSet<MeshEdge> &edges) { return withEdgesMarked(mesh, sharpName, edges, true); }
QSet<MeshEdge> allEdges(const PolyMesh &mesh) {
    const QVector<MeshEdge> all = meshEdges(mesh);
    return {all.cbegin(), all.cend()};
}
int markCount(const PolyMesh &mesh) {
    const QVector<float> *marks = sharpMarks(mesh);
    return marks ? int(marks->count(1)) : 0;
}
// How long the marked edges are together, which cutting them up doesn't change.
float markLength(const PolyMesh &mesh) {
    const QVector<MeshEdge> edges = meshEdges(mesh);
    const QVector<float> *marks = sharpMarks(mesh);
    float length = 0;
    for (qsizetype e = 0; marks && e < edges.size(); ++e)
        if (marks->at(e) != 0)
            length += (mesh.vertices[edges[e].a] - mesh.vertices[edges[e].b]).length();
    return length;
}
double apart(const QVector3D &a, const QVector3D &b) { return double((a - b).length()); }
double apart(const Normals &a, const Normals &b) {
    double most = a.size() == b.size() ? 0 : 1e9;
    for (qsizetype f = 0; f < a.size() && most < 1e9; ++f)
        for (qsizetype c = 0; c < a[f].size(); ++c)
            most = std::max(most, apart(a[f][c], b[f][c]));
    return most;
}

// Faces round one point, the first, each with a corner there. open leaves out
// the one that closes the ring.
PolyMesh fanOf(int faces, float height, bool open = false) {
    PolyMesh mesh;
    mesh.vertices << QVector3D(0, height, 0);
    for (int i = 0; i < faces; ++i) {
        const float turn = float(2 * M_PI * i / faces);
        mesh.vertices << QVector3D(std::cos(turn), 0, -std::sin(turn));
    }
    for (int i = 0; i < faces - open; ++i)
        mesh.faces << QVector<int>{0, i + 1, (i + 1) % faces + 1};
    return mesh;
}
// Triangles that share a point and nothing else, every way at once, and all as long.
PolyMesh burstOf(int faces) {
    std::mt19937 random(5);
    std::uniform_real_distribution<float> any(-1, 1);
    const auto way = [&] {
        QVector3D v;
        do
            v = {any(random), any(random), any(random)};
        while (v.length() < 0.1f || v.length() > 1);
        return v.normalized();
    };
    PolyMesh mesh;
    mesh.vertices << QVector3D();
    for (int f = 0; f < faces; ++f) {
        const QVector3D a = way();
        const QVector3D b = QVector3D::crossProduct(a, way()).normalized();
        mesh.vertices << a << (a * 0.5f + b * 0.86602540f);
        mesh.faces << QVector<int>{0, 2 * f + 1, 2 * f + 2};
    }
    return mesh;
}

bool apply(Backend &backend, QString ops, QJsonArray *results = nullptr, QString *why = nullptr) {
    QJsonArray had;
    QString error;
    int at = 0;
    const QJsonDocument read = QJsonDocument::fromJson(ops.replace('\'', '"').toUtf8());
    const bool done = !read.isNull() && applyOps(backend, read.array(), results ? results : &had, &error, &at);
    if (why)
        *why = error;
    else if (!done)
        qWarning("%s", qPrintable(read.isNull() ? "not JSON: " + ops : error));
    return done;
}
const SceneObject *named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return &object;
    return nullptr;
}
const SceneObject *named(const Backend &backend, const QString &name) { return named(backend.objects(), name); }
QJsonObject described(const Backend &backend, const QString &name) {
    const QJsonObject all = describeScene(backend.storedObjects(), {}, 0, "x.omablend");
    for (const QJsonValue &one : all.value("objects").toArray())
        if (one.toObject().value("name").toString() == name)
            return one.toObject();
    return {};
}

// Six sides and two ends, one of each shading where a single one can't tell it.
const char *const things =
    "[{'op': 'add', 'kind': 'cylinder', 'name': 'Half', 'shading': 'smooth'},"
    "{'op': 'sharpen', 'object': 'Half', 'faces': 'top'},"
    "{'op': 'add', 'kind': 'cube', 'name': 'One side', 'shading': 'smooth', 'position': [2, 0, 0]},"
    "{'op': 'sharpen', 'object': 'One side', 'faces': [0]},"
    "{'op': 'add', 'kind': 'sphere', 'name': 'Cut', 'shading': 'smooth', 'position': [4, 0, 0], 'scale': [2, 2, 2]},"
    "{'op': 'sharpen', 'object': 'Cut', 'faces': 'top'},"
    "{'op': 'add', 'kind': 'cube', 'name': 'Plain', 'position': [6, 0, 0]},"
    "{'op': 'add', 'kind': 'cylinder', 'name': 'Round', 'shading': 'smooth', 'position': [8, 0, 0]}]";

// The normals of an object by where its corners are in the scene.
QMap<QString, QVector<QVector3D>> placedNormals(const SceneObject &object) {
    QMap<QString, QVector<QVector3D>> out;
    const QQuaternion turned = QQuaternion::fromEulerAngles(object.rotation);
    const Normals normals = cornerNormals(object.mesh, object.material.shading);
    for (qsizetype f = 0; f < object.mesh.faces.size(); ++f) {
        const Face face = object.mesh.faces.at(f);
        for (qsizetype c = 0; c < face.size(); ++c) {
            const QVector3D at = object.position + turned.rotatedVector(object.mesh.vertices[face[c]] * object.scale);
            const auto near = [](float v) { return QString::number(std::round(double(v) * 1000) + 0.0); };
            out[near(at.x()) + ' ' + near(at.y()) + ' ' + near(at.z())] << turned.rotatedVector(normals[f][c] / object.scale).normalized();
        }
    }
    return out;
}
} // namespace

class SmoothingTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;
    QString write(const QByteArray &bytes, const QString &name) {
        QFile file(m_folder.filePath(name));
        if (!file.open(QIODevice::WriteOnly))
            return {};
        file.write(bytes);
        return file.fileName();
    }

private slots:
    void initTestCase() { QVERIFY(m_folder.isValid()); }

    // With smooth only marked edges are sharp, with auto those by their angle
    // too, and flat has them all sharp already.
    void whatAMarkDoes() {
        const PolyMesh cube = makePrimitive("cube");
        const PolyMesh boxed = withMarks(cube, outlineOf(cube, {0}));
        QCOMPARE(markCount(boxed), 4);
        const Normals smooth = cornerNormals(cube, Shading::Smooth), flat = cornerNormals(cube, Shading::Flat), marked = cornerNormals(boxed, Shading::Smooth);
        for (int c = 0; c < 4; ++c)
            QVERIFY(apart(marked[0][c], faceNormal(cube, 0)) < 1e-6);
        for (int f = 1; f < 6; ++f)
            for (int c = 0; c < 4; ++c) {
                const bool atTheMark = cube.faces.at(0).contains(cube.faces.at(f)[c]);
                // Those that meet it share with each other what they did, less that face.
                QCOMPARE(apart(marked[f][c], smooth[f][c]) > 0.1, atTheMark);
                QVERIFY(apart(marked[f][c], flat[f][c]) > 0.1);
                QVERIFY(!atTheMark || std::abs(QVector3D::dotProduct(marked[f][c], faceNormal(cube, 0))) < 1e-6f);
            }
        QCOMPARE(cornerNormals(boxed, Shading::Flat), flat);
        QCOMPARE(cornerNormals(boxed, Shading::Auto), cornerNormals(cube, Shading::Auto));
        // On a round thing auto finds none by itself.
        const PolyMesh ball = makePrimitive("sphere");
        const PolyMesh cut = withMarks(ball, outlineOf(ball, facesToward([&] { SceneObject object; object.mesh = ball; return object; }(), "top")));
        QVERIFY(markCount(cut) > 0);
        QVERIFY(apart(cornerNormals(cut, Shading::Auto), cornerNormals(ball, Shading::Auto)) > 0.05);
        // All of them marked is flat, to the bit.
        for (const char *kind : {"cube", "sphere", "cylinder", "cone", "torus"}) {
            const PolyMesh mesh = makePrimitive(kind);
            QCOMPARE(cornerNormals(withMarks(mesh, allEdges(mesh)), Shading::Smooth), cornerNormals(mesh, Shading::Flat));
        }
    }

    // A mark that ends inside a surface parts nothing at its end, as there is a
    // way round it; one that goes on does.
    void aMarkThatEnds() {
        const PolyMesh fan = fanOf(8, 0.6f);
        const Normals whole = cornerNormals(fan, Shading::Smooth);
        QCOMPARE(cornerNormals(withMarks(fan, {makeEdge(0, 1)}), Shading::Smooth)[3][0], whole[3][0]);
        const Normals halves = cornerNormals(withMarks(fan, {makeEdge(0, 1), makeEdge(0, 5)}), Shading::Smooth);
        for (int f = 0; f < 8; ++f)
            QCOMPARE(halves[f][0], halves[f < 4 ? 0 : 4][0]);
        QVERIFY(apart(halves[0][0], halves[4][0]) > 0.3);
        QVERIFY(apart((halves[0][0] + halves[4][0]).normalized(), whole[0][0]) < 1e-5);
        // An open one has its border to part it, so one mark does.
        const Normals open = cornerNormals(withMarks(fanOf(8, 0.6f, true), {makeEdge(0, 4)}), Shading::Smooth);
        QVERIFY(apart(open[0][0], open[6][0]) > 0.3);
    }

    // Marks that aren't of its edges are of no mesh, and nothing goes by them.
    void marksThatDontFit() {
        const PolyMesh cube = makePrimitive("cube");
        const Normals before = cornerNormals(cube, Shading::Smooth);
        for (const Attribute &wrong : {Attribute{sharpName, AttributeOn::Edge, AttributeType::Flag, {1, 1}},
                                       Attribute{sharpName, AttributeOn::Edge, AttributeType::Flag, QVector<float>(500, 1)},
                                       Attribute{sharpName, AttributeOn::Edge, AttributeType::Flag, QVector<float>(12, 0)},
                                       Attribute{sharpName, AttributeOn::Edge, AttributeType::Number, QVector<float>(12, 1)},
                                       Attribute{sharpName, AttributeOn::Point, AttributeType::Flag, QVector<float>(8, 1)}}) {
            PolyMesh mesh = cube;
            mesh.attributes << wrong;
            QCOMPARE(cornerNormals(mesh, Shading::Smooth), before);
        }
        // Nor does marking an edge that isn't there.
        QVERIFY(withMarks(cube, {makeEdge(0, 700), makeEdge(-4, 3), makeEdge(2, 2)}) == cube);
    }

    // Very many faces at one point are looked up, which must come to what
    // holding each against every other does.
    void manyFacesAtAPoint() {
        for (const int faces : {200, 257, 3000}) {
            const PolyMesh burst = burstOf(faces);
            const Normals normals = cornerNormals(burst, Shading::Auto);
            QVector<QVector3D> ways;
            for (int f = 0; f < faces; ++f)
                ways << faceNormal(burst, f);
            const float limit = std::cos(smoothAngle * 3.14159265358979323846f / 180);
            double most = 0;
            for (int f = 0; f < faces; ++f) {
                double sum[3] = {};
                for (int g = 0; g < faces; ++g)
                    if (f == g || QVector3D::dotProduct(ways[f], ways[g]) >= limit)
                        for (int a = 0; a < 3; ++a)
                            sum[a] += double(ways[g][a]);
                most = std::max(most, apart(normals[f][0], QVector3D(float(sum[0]), float(sum[1]), float(sum[2])).normalized()));
            }
            QVERIFY2(most < 1e-3, qPrintable(QString("%1 faces: off by %2").arg(faces).arg(most)));
        }
        // Past 16384 those that face nearly the same way have one answer between
        // them, which is still near to it for every one. On a cone that is not what
        // each has by itself, as all it shares with lean to the same side.
        for (const int faces : {17000, 40000, 70000}) {
            const PolyMesh burst = fanOf(faces, 1.5f);
            const Normals normals = cornerNormals(burst, Shading::Auto);
            std::vector<QVector3D> ways;
            for (int f = 0; f < faces; ++f)
                ways.push_back(faceNormal(burst, f));
            const float limit = std::cos(smoothAngle * 3.14159265358979323846f / 180);
            double most = 0;
            for (int f = 0; f < faces; f += faces / 500) {
                QVector3D sum;
                for (int g = 0; g < faces; ++g)
                    if (f == g || QVector3D::dotProduct(ways[size_t(f)], ways[size_t(g)]) >= limit)
                        sum += ways[size_t(g)];
                most = std::max(most, apart(normals[f][0], sum.normalized()));
            }
            QVERIFY2(most < 0.01, qPrintable(QString("%1 faces: off by %2").arg(faces).arg(most)));
        }
        // Marks part them as they do few, and a shallow one is all one to auto.
        const PolyMesh wide = fanOf(4000, 0.2f);
        QVERIFY(apart(cornerNormals(wide, Shading::Auto), cornerNormals(wide, Shading::Smooth)) < 1e-4);
        const Normals halves = cornerNormals(withMarks(wide, {makeEdge(0, 1), makeEdge(0, 2001)}), Shading::Auto);
        QCOMPARE(halves[0][0], halves[1999][0]);
        QVERIFY(apart(halves[0][0], halves[2000][0]) > 0.1);
        QElapsedTimer timer;
        timer.start();
        const PolyMesh great = burstOf(60000);
        for (const Shading shading : {Shading::Auto, Shading::Smooth, Shading::Flat})
            QCOMPARE(triangulate(great, shading).indices.size(), 180000);
        // Held each against every other it took minutes.
        QVERIFY2(timer.elapsed() < 30000, qPrintable(QString::number(timer.elapsed())));
    }

    // What the window drags follows as it does without marks, and hears of new ones.
    void aDraggedSurfaceKeepsItsMarks() {
        const PolyMesh ball = subdivided(makePrimitive("cube"), 3);
        const QVector<MeshEdge> edges = meshEdges(ball);
        QSet<MeshEdge> some;
        for (qsizetype e = 0; e < edges.size(); e += 3)
            some << edges[e];
        for (const Shading shading : {Shading::Auto, Shading::Smooth, Shading::Flat}) {
            PolyMesh mesh = withMarks(ball, some);
            LiveSurface live;
            QVERIFY(!live.update(mesh, shading));
            for (int step = 0; step < 30; ++step) {
                mesh.vertices[step * 37 % mesh.vertices.size()] += QVector3D(0.1f, -0.05f, 0.08f) * float(step % 5 - 2);
                QVERIFY(live.update(mesh, shading));
                const Mesh &a = live.drawn(), b = triangulate(mesh, shading);
                QCOMPARE(a.faceOf, b.faceOf);
                for (qsizetype i = 0; i < b.indices.size(); ++i) {
                    QCOMPARE(a.positions[a.indices[i]], b.positions[b.indices[i]]);
                    QVERIFY(apart(a.normals[a.indices[i]], b.normals[b.indices[i]]) < 3e-5);
                }
            }
            QVERIFY(!live.update(withMarks(mesh, {edges[1]}), shading));
        }
    }

    // Every edit takes the marks along where the edges are, and says it when not.
    void editsCarryThem() {
        const PolyMesh cube = makePrimitive("cube");
        const PolyMesh one = withMarks(cube, outlineOf(cube, {0}));
        QCOMPARE(markLength(one), 4.0f);
        QCOMPARE(markLength(extrudeFaces(one, {1}).mesh), 4.0f);
        QCOMPARE(markLength(subdivideFaces(one, {0, 1, 2, 3, 4, 5})), 4.0f);
        QCOMPARE(markCount(subdivideFaces(one, {0, 1, 2, 3, 4, 5})), 8);
        // Rounded off, and still marked all the way along.
        QCOMPARE(markCount(subdivided(one, 2)), 16);
        Modifier mirror;
        QCOMPARE(markCount(applyModifiers(one, {mirror}, {1, 1, 1})) >= 4, true);
        Modifier array;
        array.type = Modifier::Array;
        array.count = 3;
        array.offset = {2, 0, 0};
        QCOMPARE(markCount(applyModifiers(one, {array}, {1, 1, 1})), 12);
        const ShapeResult inset = insetFaces(one, {0}, 0.1f);
        QVERIFY(inset.ok());
        QCOMPARE(markLength(inset.mesh), 4.0f);
        // Joined with another, both keep theirs.
        PolyMesh other = one;
        for (QVector3D &v : other.vertices)
            v += {3, 0, 0};
        const ShapeResult joined = meshBoolean(one, other, BooleanKind::Union);
        QVERIFY(joined.ok());
        QVERIFY(std::abs(markLength(joined.mesh) - 8) < 1e-3f);
        // A form made anew has none of its edges, and says so.
        QVERIFY(remeshed(one, 0.1f).lost.contains("sharp"));
        QVERIFY(simplified(withMarks(subdivided(cube, 3), {meshEdges(subdivided(cube, 3)).first()}), 60).lost.contains("sharp"));
    }

    void theOperation() {
        Backend backend;
        QJsonArray results;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cylinder', 'name': 'Can', 'shading': 'smooth'}, {'op': 'sharpen', 'object': 'Can', 'angle': 40}]", &results));
        const int rims = results.last().toObject().value("sharpEdges").toArray().first().toInt();
        QVERIFY(rims > 10);
        const PolyMesh both = named(backend, "Can")->mesh;
        QCOMPARE(markCount(both), rims);
        // With its rims marked, smooth is what auto was.
        QVERIFY(apart(cornerNormals(both, Shading::Smooth), cornerNormals(makePrimitive("cylinder"), Shading::Auto)) < 1e-6);
        const QJsonArray attributes = described(backend, "Can").value("attributes").toArray();
        QCOMPARE(attributes.size(), 1);
        QCOMPARE(attributes.first().toObject().value("name").toString(), "sharp");
        QCOMPARE(attributes.first().toObject().value("marked").toInt(), rims);
        const QJsonObject all = describeScene(backend.storedObjects(), {}, 0, "x.omablend");
        QVERIFY2(describeText(all).contains(QString("%1 marked").arg(rims)), qPrintable(describeText(all)));

        // The same again changes nothing, the outline of one end takes half of
        // them, and the last is by the two ends of an edge.
        QVERIFY(apply(backend, "[{'op': 'sharpen', 'object': 'Can', 'angle': 40}]"));
        QVERIFY(named(backend, "Can")->mesh == both);
        QVERIFY(apply(backend, "[{'op': 'sharpen', 'object': 'Can', 'faces': 'top', 'clear': true}]", &results));
        QCOMPARE(markCount(named(backend, "Can")->mesh), rims / 2);
        backend.undo();
        QVERIFY(named(backend, "Can")->mesh == both);
        QVERIFY(apply(backend, "[{'op': 'sharpen', 'object': 'Can', 'clear': true}]"));
        QVERIFY(named(backend, "Can")->mesh.attributes.isEmpty());
        const MeshEdge edge = meshEdges(both).first();
        QVERIFY(apply(backend, QString("[{'op': 'sharpen', 'object': 'Can', 'edges': [[%1, %2]]}]").arg(edge.b).arg(edge.a)));
        QCOMPARE(markCount(named(backend, "Can")->mesh), 1);
        QVERIFY(apply(backend, "[{'op': 'sharpen', 'object': 'Can', 'edges': 'top'}]"));
        QCOMPARE(markCount(named(backend, "Can")->mesh), rims / 2 + 1);
        // On a flat one it is kept, and said to do nothing yet.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Can', 'shading': 'flat'}, {'op': 'sharpen', 'object': 'Can', 'angle': 40}]", &results));
        QVERIFY2(QJsonDocument(results).toJson().contains("flat"), QJsonDocument(results).toJson().constData());
    }

    void theOperationsErrors_data() {
        QTest::addColumn<QString>("op");
        QTest::addColumn<QString>("said");
        QTest::newRow("nothing said") << "" << "edges, angle";
        QTest::newRow("two ways") << "'angle': 30, 'faces': 'top'" << "angle";
        QTest::newRow("no such edge") << "'edges': [[0, 6]]" << "0 and 6";
        QTest::newRow("no such vertex") << "'edges': [[0, 99999999]]" << "99999999";
        QTest::newRow("below the first") << "'edges': [[-1, 2]]" << "edges";
        QTest::newRow("no such face") << "'faces': [77]" << "77";
        QTest::newRow("all faces") << "'faces': 'all'" << "outline";
        QTest::newRow("none turn so far") << "'angle': 120" << "120";
        QTest::newRow("an angle too far") << "'angle': 200" << "180";
    }
    void theOperationsErrors() {
        QFETCH(QString, op);
        QFETCH(QString, said);
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}]"));
        QString why;
        QVERIFY(!apply(backend, "[{'op': 'sharpen', 'object': 'Box'" + (op.isEmpty() ? op : ", " + op) + "}]", nullptr, &why));
        QVERIFY2(why.contains(said), qPrintable(why));
        QVERIFY(named(backend, "Box")->mesh.attributes.isEmpty());
    }

    void inTheWindow() {
        Backend backend;
        const int id = backend.addMesh(makePrimitive("cube"));
        const PolyMesh before = backend.objects().first().mesh;
        QVERIFY(!backend.toggleSharp()); // Not in edit mode.
        backend.setEditing(true);
        backend.setElementMode("face");
        EditOverlayGeometry shown, seams;
        shown.setScene(&backend), shown.setPart("sharp");
        seams.setScene(&backend), seams.setPart("seams");
        QVERIFY(!backend.toggleSharp());
        backend.selectElement(0);
        QVERIFY(backend.toggleSharp());
        const PolyMesh after = backend.objects().first().mesh;
        QCOMPARE(markCount(after), 4);
        QVERIFY(shown.triangleCount() > 0);
        QCOMPARE(seams.triangleCount(), 0);
        QVERIFY(backend.toggleSharp());
        QVERIFY(backend.objects().first().mesh == before);
        QCOMPARE(shown.triangleCount(), 0);
        backend.undo();
        QVERIFY(backend.objects().first().mesh == after);
        backend.undo();
        QVERIFY(backend.objects().first().mesh == before);
        backend.redo();
        QVERIFY(backend.objects().first().mesh == after);
        Q_UNUSED(id)
    }

    // Hair leans with the surface it grows on, which is parted at the marks.
    void hairPartsAtThem() {
        SceneObject object;
        object.mesh = makePrimitive("cube");
        Hair coat;
        coat.strands = 200;
        object.hairs << coat;
        object.material.shading = Shading::Flat;
        const auto flat = hairStrands(object, 0);
        object.material.shading = Shading::Smooth;
        const auto smooth = hairStrands(object, 0);
        object.mesh = withMarks(object.mesh, allEdges(object.mesh));
        const auto marked = hairStrands(object, 0);
        QVERIFY(flat && smooth && marked && flat->count == 200);
        double most = 0, least = 0;
        for (size_t i = 0; i < 200; ++i) {
            most = std::max(most, apart(marked->normals[i], flat->normals[i]));
            least = std::max(least, apart(marked->normals[i], smooth->normals[i]));
        }
        QVERIFY2(most < 1e-5 && least > 0.3, qPrintable(QString("%1 %2").arg(most).arg(least)));
    }

    void theTracedRenderSeesThem() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const auto drawn = [&](const QString &shading, const QString &more) {
            Backend backend;
            if (!apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'shading': '" + shading + "'},"
                                "{'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 4]}" + more + "]"))
                return QImage();
            PathTrace::Settings settings;
            settings.size = {64, 64};
            settings.samples = 16;
            settings.denoise = false;
            return PathTrace::render(backend.objects(), *named(backend, "Eye"), Environment(), settings).image;
        };
        const QImage smooth = drawn("smooth", ""), flat = drawn("flat", ""), marked = drawn("smooth", ",{'op': 'sharpen', 'object': 'Ball', 'angle': 0}");
        QVERIFY(!flat.isNull());
        QCOMPARE(marked, flat);
        QVERIFY(marked != smooth);
    }

    void filesBringThemBack_data() {
        QTest::addColumn<QString>("name");
        for (const char *name : {"things.usda", "things.usdz", "things.glb", "things.gltf", "things.obj"})
            QTest::newRow(name) << name;
    }
    void filesBringThemBack() {
        QFETCH(QString, name);
        Backend backend;
        QVERIFY(apply(backend, things));
        const QString path = m_folder.filePath(name);
        QVERIFY2(name.contains(".usd") ? backend.exportUsd(path) : name.endsWith(".obj") ? backend.exportObj(path) : backend.exportGltf(path), qPrintable(backend.error()));
        const ObjImport back = readModel(path);
        QVERIFY(back.ok());
        // A glTF is of triangles, and a round end cut into them weighs otherwise
        // against the sides it is smoothed into than it did whole. So two of these
        // have it sharp instead, which is auto; the poles of the ball lean
        // otherwise by a few degrees.
        const bool cut = name.contains(".gl");
        QVERIFY2(back.leftOut.join(' ').contains("normals") == cut, qPrintable(back.leftOut.join('\n')));
        for (const SceneObject &was : backend.objects()) {
            const SceneObject *is = named(back.objects, name.endsWith(".obj") ? QString(was.name).replace(' ', '_') : was.name);
            QVERIFY2(is, qPrintable(was.name));
            QVERIFY(attributesFit(is->mesh));
            if (cut && (was.name == "Half" || was.name == "Round")) {
                QCOMPARE(is->material.shading, Shading::Auto);
                QCOMPARE(markCount(is->mesh), 0);
                continue;
            }
            QCOMPARE(markCount(is->mesh), markCount(was.mesh));
            if (sharpMarks(was.mesh))
                QCOMPARE(is->material.shading, Shading::Smooth);
            // And it is lit as it was, wherever its corners now are in the list.
            const auto before = placedNormals(was), after = placedNormals(*is);
            QCOMPARE(after.keys(), before.keys());
            for (auto it = before.cbegin(); it != before.cend(); ++it)
                for (const QVector3D &normal : *it)
                    QVERIFY2(std::any_of(after[it.key()].cbegin(), after[it.key()].cend(), [&](const QVector3D &one) { return apart(one, normal) < (cut ? 0.1 : 0.01); }),
                             qPrintable(was.name + " at " + it.key()));
        }
    }

    // The normals say all there is to say of them, but on a flat object, where
    // they do nothing until it is shaded otherwise.
    void whatIsLeftOut() {
        Backend backend;
        QVERIFY(apply(backend, things));
        QVERIFY(!objLeftOut(backend.objects()).join(' ').contains("sharp"));
        QVERIFY(!gltfLeftOut(backend.objects()).join(' ').contains("sharp"));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Half', 'shading': 'flat'}]"));
        QVERIFY(objLeftOut(backend.objects()).join(' ').contains("sharp"));
        QVERIFY(gltfLeftOut(backend.objects()).join(' ').contains("sharp"));
    }

    // A smooth file that weighs a flat end against the slope round it otherwise than
    // is done here: the end is kept flat, which it nearly is there, and not ribbed.
    void aFlatEndIsNotRibbed() {
        PolyMesh mesh = subdivided(makePrimitive("cube"), 4);
        const int first = int(mesh.vertices.size()), ballFaces = int(mesh.faces.size());
        for (const auto &[radius, height] : {std::pair(1.0f, 0.0f), std::pair(1.25f, -0.25f)})
            for (int i = 0; i < 6; ++i)
                mesh.vertices << QVector3D(5 + radius * std::cos(float(i * M_PI / 3)), height, -radius * std::sin(float(i * M_PI / 3)));
        QVector<int> end;
        for (int i = 0; i < 6; ++i)
            end << first + i;
        mesh.faces << end;
        for (int i = 0; i < 6; ++i)
            mesh.faces << QVector<int>{first + i, first + 6 + i, first + 6 + (i + 1) % 6, first + (i + 1) % 6};
        QVector<QVector3D> normals;
        const Normals smooth = cornerNormals(mesh, Shading::Smooth);
        for (qsizetype f = 0; f < mesh.faces.size(); ++f)
            for (qsizetype c = 0; c < mesh.faces[f].size(); ++c)
                normals << (f >= ballFaces && end.contains(mesh.faces.at(f)[c]) ? QVector3D(0, 1, 0) : smooth[f][c]);
        QVERIFY(apart(smooth[ballFaces][0], {0, 1, 0}) > 0.18);
        const ShadingFound found = shadingBy(mesh, normals, plainShadings());
        QVERIFY(found.near);
        QCOMPARE(found.shading, Shading::Smooth);
        QCOMPARE(found.sharp.count(1), 6);
        SceneObject object;
        object.mesh = mesh;
        shadeBy(&object, found);
        QVERIFY(apart(cornerNormals(object.mesh, Shading::Smooth)[ballFaces][0], {0, 1, 0}) < 1e-6);
    }

    // A cylinder smooth on one side and flat on the other, its ends smoothed into
    // the smooth one and then cut into triangles: the side is not fluted, and
    // stays half flat.
    void aCutEndLeavesTheSideEven() {
        constexpr int sides = 24;
        PolyMesh whole;
        QVector<int> top, bottom;
        for (int i = 0; i < sides; ++i) {
            const float x = float(std::cos(2 * M_PI * i / sides)), z = float(std::sin(2 * M_PI * i / sides));
            whole.vertices << QVector3D(x, -1, z) << QVector3D(x, 1, z);
            bottom << 2 * i, top.prepend(2 * i + 1);
            const int next = (i + 1) % sides;
            whole.faces << QVector<int>{2 * i, 2 * i + 1, 2 * next + 1, 2 * next};
        }
        whole.faces << top << bottom;
        const QVector<MeshEdge> edges = meshEdges(whole);
        QVector<float> flatHalf(edges.size(), 0);
        for (qsizetype e = 0; e < edges.size(); ++e)
            flatHalf[e] = whole.vertices[edges[e].a].x() + whole.vertices[edges[e].b].x() > 0.01f;
        SceneObject object;
        object.mesh = whole;
        shadeBy(&object, {Shading::Smooth, flatHalf});
        const Normals was = cornerNormals(object.mesh, Shading::Smooth);
        PolyMesh cut;
        cut.vertices = whole.vertices;
        QVector<QVector3D> normals;
        for (qsizetype f = 0; f < whole.faces.size(); ++f) {
            const Face face = whole.faces[f];
            for (qsizetype c = 1; c + 1 < face.size(); ++c) {
                cut.faces << QVector<int>{face[0], face[c], face[c + 1]};
                normals << was[f][0] << was[f][c] << was[f][c + 1];
            }
        }
        object.mesh = cut;
        shadeBy(&object, shadingBy(cut, normals, plainShadings()));
        QCOMPARE(object.material.shading, Shading::Smooth);
        const Normals now = cornerNormals(object.mesh, object.material.shading);
        // What the side has at each vertex: one normal between them, or two.
        QVector<QVector<QVector3D>> at(cut.vertices.size());
        for (int f = 0; f < int(cut.faces.size()); ++f) {
            const QVector3D way = faceNormal(cut, f);
            for (qsizetype c = 0; c < 3; ++c) {
                QVERIFY2(std::abs(now[f][c].y() - way.y()) < 1e-3f, qPrintable(QString("face %1 leans %2").arg(f).arg(double(now[f][c].y()))));
                if (std::abs(way.y()) < 0.5f)
                    at[cut.faces.at(f)[c]] << now[f][c];
            }
        }
        for (qsizetype v = 0; v < at.size(); ++v) {
            const bool shared = std::all_of(at[v].cbegin(), at[v].cend(), [&](const QVector3D &one) { return apart(one, at[v].first()) < 1e-3; });
            QVERIFY2(shared == (cut.vertices[v].x() < 0.005f), qPrintable(QString("vertex %1").arg(v)));
        }
    }

    // A tent of 60 degrees: one that is smooth across its ridge, one that isn't,
    // and one with no word of it.
    void objNormals_data() {
        QTest::addColumn<QByteArray>("faces");
        QTest::addColumn<Shading>("shading");
        QTest::addColumn<bool>("near");
        QTest::newRow("none") << QByteArray("f 1 2 5 4\nf 2 3 6 5\n") << Shading::Auto << true;
        QTest::newRow("smooth") << QByteArray("f 1//1 2//3 5//3 4//1\nf 2//3 3//2 6//2 5//3\n") << Shading::Smooth << true;
        QTest::newRow("sharp") << QByteArray("f 1//1 2//1 5//1 4//1\nf 2//2 3//2 6//2 5//2\n") << Shading::Auto << true;
        QTest::newRow("counted back") << QByteArray("f 1//-5 2//-3 5//-3 4//-5\nf 2//-3 3//-4 6//-4 5//-3\n") << Shading::Smooth << true;
        QTest::newRow("with coordinates") << QByteArray("f 1/1/1 2/1/3 5/1/3 4/1/1\nf 2/1/3 3/1/2 6/1/2 5/1/3\n") << Shading::Smooth << true;
        QTest::newRow("out of range") << QByteArray("f 1//99 2//0 5//-70 4//4000000000\nf 2//99999999999999999999 3//x 6// 5//5\n") << Shading::Auto << true;
        QTest::newRow("some of them") << QByteArray("f 1//1 2//3 5//99 4\nf 2//3 3 6 5\n") << Shading::Smooth << true;
        QTest::newRow("a way of their own") << QByteArray("f 1//4 2//4 5//4 4//4\nf 2//4 3//4 6//4 5//4\n") << Shading::Smooth << false;
    }
    void objNormals() {
        QFETCH(QByteArray, faces);
        QFETCH(Shading, shading);
        QFETCH(bool, near);
        const QString path = write("o Tent\nv -0.8660254 0 1\nv 0 0.5 1\nv 0.8660254 0 1\nv -0.8660254 0 -1\nv 0 0.5 -1\nv 0.8660254 0 -1\nvt 0 0\n"
                                   "vn -5 8.660254 0\nvn 0.5 0.8660254 0\nvn 0 1e20 0\nvn 0 0.1 1\nvn nan 0 0\n" + faces, "tent.obj");
        const ObjImport model = readObj(path);
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].material.shading, shading);
        QCOMPARE(markCount(model.objects[0].mesh), 0);
        QCOMPARE(!model.leftOut.join(' ').contains("normals of their own"), near);
    }

    // Three quads in a row. The same smoothing group shares the edge; another
    // group, or off, does not. A file that never says `s` is left to auto, and
    // normals still win where the file has them.
    void objSmoothingGroups() {
        const QByteArray vertices = "v 0 0 0\nv 1 0 0\nv 2 0 0\nv 3 0 0\nv 0 1 0\nv 1 1 0\nv 2 1 0\nv 3 1 0\n";
        const QByteArray faces = "f 1 2 6 5\nf 2 3 7 6\nf 3 4 8 7\n";
        const auto imported = [&](const QByteArray &body) { return readObj(write(vertices + body, "groups.obj")); };
        const ObjImport same = imported("s 1\n" + faces);
        QVERIFY(same.ok());
        QCOMPARE(same.objects[0].material.shading, Shading::Smooth);
        QCOMPARE(markCount(same.objects[0].mesh), 0);

        const ObjImport parted = imported("s 1\nf 1 2 6 5\ns 2\nf 2 3 7 6\nf 3 4 8 7\n");
        QVERIFY(parted.ok());
        QCOMPARE(parted.objects[0].material.shading, Shading::Smooth);
        QCOMPARE(markCount(parted.objects[0].mesh), 1);
        const QVector<MeshEdge> edges = meshEdges(parted.objects[0].mesh);
        QCOMPARE(sharpMarks(parted.objects[0].mesh)->at(edgeNumber(edges, makeEdge(1, 5))), 1.0f);
        // A group number is itself, not a mask of bits: 3 does not share with 1.
        const ObjImport numbered = imported("s 1\nf 1 2 6 5\ns 3\nf 2 3 7 6\n");
        QVERIFY(numbered.ok());
        QCOMPARE(numbered.objects[0].material.shading, Shading::Smooth);
        QCOMPARE(markCount(numbered.objects[0].mesh), 1);
        // A face before any `s`, once another of the object was stated, shares with none.
        const ObjImport leading = imported("f 1 2 6 5\ns 1\nf 2 3 7 6\nf 3 4 8 7\n");
        QVERIFY(leading.ok());
        QCOMPARE(leading.objects[0].material.shading, Shading::Smooth);
        QCOMPARE(markCount(leading.objects[0].mesh), 1);

        // off and 0 share with nothing, so every edge of the strip is sharp.
        for (const char *line : {"s off\n", "s 0\n", "s\n", "s not-a-group\n"}) {
            const ObjImport flat = imported(QByteArray(line) + faces);
            QVERIFY2(flat.ok(), line);
            QCOMPARE(flat.objects[0].material.shading, Shading::Flat);
            QCOMPARE(markCount(flat.objects[0].mesh), 0);
        }
        // A face named in two groups shares an edge with either of them. Reading only
        // the first number would part these.
        const ObjImport both = imported("s 1 2\nf 1 2 6 5\ns 2\nf 2 3 7 6\n");
        QVERIFY(both.ok());
        QCOMPARE(both.objects[0].material.shading, Shading::Smooth);
        QCOMPARE(markCount(both.objects[0].mesh), 0);

        const ObjImport unspoken = imported(faces);
        QVERIFY(unspoken.ok());
        QCOMPARE(unspoken.objects[0].material.shading, Shading::Auto);
        QCOMPARE(markCount(unspoken.objects[0].mesh), 0);

        // The same split, but the normals say the faces lie flat together.
        const ObjImport normals = imported("vn 0 0 1\ns 1\nf 1//1 2//1 6//1 5//1\ns 2\nf 2//1 3//1 7//1 6//1\ns 3\nf 3//1 4//1 8//1 7//1\n");
        QVERIFY(normals.ok());
        QCOMPARE(normals.objects[0].material.shading, Shading::Auto);
        QCOMPARE(markCount(normals.objects[0].mesh), 0);
    }

    // What is written comes back: groups where the file has no normals, and the
    // normals themselves where it does.
    void objSmoothingGroupsRoundTrip() {
        const auto saved = [&](const SceneObject &object, const QString &name) {
            QString detail;
            const QString path = m_folder.filePath(name);
            if (!writeObj({object}, path, &detail))
                return QByteArray();
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        SceneObject box;
        box.name = "Box";
        box.kind = "cube";
        box.mesh = makePrimitive("cube");
        box.material.shading = Shading::Smooth;
        const QByteArray smooth = saved(box, "smooth-groups.obj");
        QVERIFY(smooth.contains("\ns 1\n"));
        QVERIFY(!smooth.contains("\ns off\n"));
        box.material.shading = Shading::Flat;
        const QByteArray flat = saved(box, "flat-groups.obj");
        QVERIFY(flat.contains("\ns off\n"));
        QVERIFY(!flat.contains("\ns 1\n"));
        // Auto parts a cube's right angles, so it is off, the same as flat.
        box.material.shading = Shading::Auto;
        const QByteArray automatic = saved(box, "auto-groups.obj");
        QVERIFY(automatic.contains("\ns off\n"));
        QVERIFY(!automatic.contains("\ns 1\n"));

        box.material.shading = Shading::Smooth;
        const QVector<MeshEdge> edges = meshEdges(box.mesh);
        box.mesh = withMarks(box.mesh, {edges[0]});
        const QByteArray mixed = saved(box, "mixed-groups.obj");
        QVERIFY(mixed.contains("\ns "));
        QByteArray stripped;
        for (const QByteArray &line : mixed.split('\n'))
            if (!line.startsWith("vn "))
                stripped += line + '\n';
        const ObjImport back = readObj(write(stripped, "mixed-stripped.obj"));
        QVERIFY(back.ok());
        QCOMPARE(back.objects.size(), 1);
        QCOMPARE(back.objects[0].material.shading, Shading::Smooth);
        QCOMPARE(markCount(back.objects[0].mesh), 1);
        const QVector<MeshEdge> again = meshEdges(back.objects[0].mesh);
        QCOMPARE(sharpMarks(back.objects[0].mesh)->at(edgeNumber(again, edges[0])), 1.0f);
        QVERIFY(apart(cornerNormals(box.mesh, Shading::Smooth), cornerNormals(back.objects[0].mesh, back.objects[0].material.shading)) < 1e-4);
    }

    // What a scene file may say of them, and what is refused.
    void hostileScenes() {
        const auto opened = [](const QByteArray &edges, const QByteArray &values, QVector<SceneObject> *objects) {
            QByteArray file = "{'format': 'omablend', 'version': 2, 'objects': [{'name': 'Box', 'kind': 'mesh', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'mesh': {"
                              "'vertices': [[0,0,0],[1,0,0],[1,1,0],[0,1,0]], 'faces': [[0,1,2,3]],"
                              "'attributes': [{'name': 'sharp', 'on': 'edge', 'type': 'flag', 'edges': " + edges + ", 'values': " + values + "}]}}]}";
            SceneError error;
            const bool read = sceneFromJson(file.replace('\'', '"'), objects, &error);
            if (!read)
                qInfo("%s", qPrintable(error.args.join(' ')));
            return read;
        };
        QVector<SceneObject> objects;
        QVERIFY(opened("[[0,1],[3,0]]", "[true,true]", &objects));
        QCOMPARE(markCount(objects[0].mesh), 2);
        QCOMPARE(cornerNormals(objects[0].mesh, Shading::Smooth)[0].size(), 4);
        for (const char *edges : {"[[0,2]]", "[[0,4]]", "[[0,99999999999]]", "[[-1,0]]", "[[1,1]]", "[[0]]", "[0]", "[[0,1.5]]"})
            QVERIFY2(!opened(edges, "[true]", &objects), edges);
        QVERIFY(!opened("[[0,1]]", "[true,true]", &objects));
        // Twice the same is one edge, or none of it: never two.
        objects.clear();
        if (opened("[[0,1],[1,0]]", "[true,true]", &objects))
            QCOMPARE(markCount(objects[0].mesh), 1);
        // One edge many faces share, and faces that go over it twice.
        PolyMesh odd;
        odd.vertices = {{0, 0, 0}, {0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, 0}};
        odd.faces << QVector<int>{0, 1, 2} << QVector<int>{0, 1, 3} << QVector<int>{0, 1, 4} << QVector<int>{0, 1, 0, 1} << QVector<int>{0, 5, 1};
        for (const Shading shading : {Shading::Auto, Shading::Smooth, Shading::Flat}) {
            const PolyMesh marked = withMarks(odd, {makeEdge(0, 1)});
            QCOMPARE(cornerNormals(marked, shading).size(), 5);
            QVERIFY(!triangulate(marked, shading).indices.isEmpty());
        }
    }
};

QTEST_MAIN(SmoothingTests)
#include "smoothing_tests.moc"
