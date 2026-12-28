// Edit mode: the mesh operations on their own, the scene's edit mode with
// its selection and undo, picking elements, files and export of edited
// meshes, and the window driven in edit mode with QTest, failing on any QML
// warning.
//
// As in the viewport's tests, nothing here looks at pixels: Qt Quick 3D
// draws nothing on the software renderer the tests run on, so everything
// edit mode computes is computed in C++ and checked here directly.

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineF>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "animationrender.h"
#include "texcoords.h"
#include "attributes.h"
#include "editblocks.h"
#include "backend.h"
#include "blend.h"
#include "sceneops.h"
#include "curve.h"
#include "picking.h"
#include "livesurface.h"
#include "meshedit.h"
#include "meshes.h"
#include "meshgeometry.h"
#include "objexport.h"
#include "orbitcamera.h"
#include "picking.h"
#include "qmltypes.h"
#include "subdivision.h"
#include "theme.h"
#include "transformtool.h"
#include "translator.h"
#include "viewportgeometry.h"

namespace {

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool near(const QVector3D &a, const QVector3D &b, float tolerance = 1e-4f) { return (a - b).length() <= tolerance; }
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

// The volume a closed mesh holds, positive when its faces face out.
float volume(const PolyMesh &mesh) {
    const Mesh triangles = triangulate(mesh);
    float sum = 0;
    for (qsizetype i = 0; i < triangles.indices.size(); i += 3) {
        const QVector3D &a = triangles.positions[triangles.indices[i]];
        const QVector3D &b = triangles.positions[triangles.indices[i + 1]];
        const QVector3D &c = triangles.positions[triangles.indices[i + 2]];
        sum += QVector3D::dotProduct(a, QVector3D::crossProduct(b, c)) / 6;
    }
    return sum;
}

QQuickItem *findItem(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = findItem(child, name))
            return found;
    }
    return nullptr;
}

int euler(const PolyMesh &mesh) { return int(mesh.vertices.size() - meshEdges(mesh).size() + mesh.faces.size()); }

bool noStrays(const PolyMesh &mesh) { return withoutUnusedVertices(mesh).vertices.size() == mesh.vertices.size(); }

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

// The cube's top face, the one facing +Y.
int topFace(const PolyMesh &mesh) {
    for (int f = 0; f < mesh.faces.size(); ++f)
        if (near(faceNormal(mesh, f), {0, 1, 0}) && faceCenter(mesh, f).y() > 0.49f)
            return f;
    return -1;
}

QSet<int> set(std::initializer_list<int> items) { return QSet<int>(items); }

const QByteArray versionOne = R"({
  "format": "omablend",
  "version": 1,
  "objects": [
    {"name": "Cube", "kind": "cube", "position": [0, 0.5, 0], "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#ff0000"},
    {"name": "Ball", "kind": "sphere", "position": [2, 0.5, 0], "rotation": [0, 0, 0], "scale": [1, 2, 1], "color": "#0000ff"}
  ]
})";

// The real window, as the window's own tests load it: Main.qml with the
// real Theme, Translator (reading a temp language file) and Backend,
// collecting every QML warning.
struct WindowUnderTest {
    QTemporaryDir dir;
    Translator translator;
    Theme theme;
    Backend backend;
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;

    WindowUnderTest() : translator((write(dir.filePath("language"), "en\n"), dir.filePath("language"))), theme(dir.path()) {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
    }
    ~WindowUnderTest() {
        QCoreApplication::removeTranslator(&translator);
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QGuiApplication::setLayoutDirection(Qt::LeftToRight);
    }

    bool load() {
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("animationRender", new AnimationRender(&backend, nullptr, &engine));
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return false;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window || !QTest::qWaitForWindowExposed(window))
            return false;
        window->requestActivate();
        return QTest::qWaitForWindowActive(window);
    }

    QQuickItem *item(const QString &name) const {
        // Popups' content lives in the window's overlay, beside contentItem.
        for (QQuickItem *root : {window->contentItem(), window->contentItem()->parentItem()})
            if (root)
                if (auto *found = findItem(root, name))
                    return found;
        return nullptr;
    }
    QObject *popup(const QString &name) const { return window->findChild<QObject *>(name); }
    TransformTool *tool() const { return window->findChild<TransformTool *>("tool"); }
    OrbitCamera *orbit() const { return window->findChild<OrbitCamera *>("orbit"); }
    // A scene point in the window's pixels: the viewport sits at its top left.
    QPoint at(const QVector3D &point) const {
        QQuickItem *viewport = item("viewport");
        return viewport->mapToScene(orbit()->project(point)).toPoint();
    }
    QString status() const { return item("statusMode")->property("text").toString(); }

    bool clean() const {
        if (!warnings.isEmpty())
            qWarning().noquote() << warnings.join('\n');
        return warnings.isEmpty();
    }
};

} // namespace

class EditTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { registerQmlTypes(); }

    // The primitives as meshes.

    void primitivesAreWeldedAndClosed() {
        for (const QString &kind : meshKinds()) {
            const PolyMesh mesh = makePrimitive(kind);
            QVERIFY2(isValidMesh(mesh), qPrintable(kind));
            QVERIFY2(noStrays(mesh), qPrintable(kind));
            if (kind == "plane") {
                QCOMPARE(mesh.vertices.size(), 4);
                QCOMPARE(mesh.faces.size(), 1);
                QVERIFY(!closed(mesh));
                continue;
            }
            QVERIFY2(closed(mesh), qPrintable(kind));
            QVERIFY2(volume(mesh) > 0, qPrintable(kind));
            // A torus has a hole; everything else is a ball to Euler.
            QCOMPARE(euler(mesh), kind == "torus" ? 0 : 2);
        }
        const PolyMesh cube = makePrimitive("cube");
        QCOMPARE(cube.vertices.size(), 8);
        QCOMPARE(meshEdges(cube).size(), 12);
        QCOMPARE(cube.faces.size(), 6);
        QVERIFY(std::all_of(cube.faces.cbegin(), cube.faces.cend(), [](const QVector<int> &f) { return f.size() == 4; }));
        QVERIFY(qAbs(volume(cube) - 1) < 1e-5f);
        // A cylinder's caps are one polygon each, and its sides quads.
        const PolyMesh cylinder = makePrimitive("cylinder");
        QCOMPARE(cylinder.faces.size(), 32 + 2);
        QCOMPARE(cylinder.faces.last().size(), 32);
        // A sphere has one vertex at each pole.
        const PolyMesh sphere = makePrimitive("sphere");
        QCOMPARE(sphere.vertices.size(), 32 * 15 + 2);
        QVERIFY(makePrimitive("teapot").isEmpty());
    }

    void normalsAreSmoothOrSharpByAngle() {
        // The cube's edges are sharp: each corner has its face's normal.
        const PolyMesh cube = makePrimitive("cube");
        const auto cubeNormals = cornerNormals(cube);
        for (int f = 0; f < cube.faces.size(); ++f)
            for (const QVector3D &n : cubeNormals[f])
                COMPARE_VECTOR(n, faceNormal(cube, f));
        QCOMPARE(triangulate(cube).positions.size(), 24);

        // A sphere is smooth: every corner at a vertex shares one normal,
        // pointing out from the centre.
        const PolyMesh sphere = makePrimitive("sphere");
        const auto sphereNormals = cornerNormals(sphere);
        for (int f = 0; f < sphere.faces.size(); ++f)
            for (int c = 0; c < sphere.faces[f].size(); ++c)
                QVERIFY(QVector3D::dotProduct(sphereNormals[f][c], sphere.vertices[sphere.faces[f][c]].normalized()) > 0.99f);
        QCOMPARE(triangulate(sphere).positions.size(), sphere.vertices.size());

        // A cylinder is round on its side and crisp at its caps.
        const PolyMesh cylinder = makePrimitive("cylinder");
        const auto cylinderNormals = cornerNormals(cylinder);
        for (const QVector3D &n : cylinderNormals[0])
            QVERIFY(qAbs(n.y()) < 1e-5f);
        for (const QVector3D &n : cylinderNormals[32])
            COMPARE_VECTOR(n, QVector3D(0, 1, 0));
    }

    void tinyFacesHaveADirection() {
        // A face's direction comes from a cross product as small as its
        // area, down to where QVector3D::normalized() answers zero.
        for (const float size : {0.01f, 0.002f, 0.0005f, 0.00005f}) {
            PolyMesh tiny = makePrimitive("cube");
            for (QVector3D &vertex : tiny.vertices)
                vertex *= size;
            const PolyMesh cube = makePrimitive("cube");
            for (int f = 0; f < cube.faces.size(); ++f)
                COMPARE_VECTOR(faceNormal(tiny, f), faceNormal(cube, f));
            for (const QVector3D &normal : triangulate(tiny).normals)
                QVERIFY2(qAbs(normal.length() - 1) < 1e-5f, qPrintable(QString::number(size)));
        }
        QVERIFY(unitVector({}).isNull());
    }

    void triangulationFillsOnlyThePolygon() {
        // An L, which a fan from its first corner would spill out of.
        PolyMesh l;
        l.vertices = {{0, 0, 0}, {2, 0, 0}, {2, 0, -1}, {1, 0, -1}, {1, 0, -2}, {0, 0, -2}};
        l.faces = {{0, 1, 2, 3, 4, 5}};
        QCOMPARE(faceNormal(l, 0), QVector3D(0, 1, 0));
        const Mesh triangles = triangulate(l);
        QCOMPARE(triangles.indices.size(), 4 * 3);
        float area = 0;
        for (qsizetype i = 0; i < triangles.indices.size(); i += 3) {
            const QVector3D &a = triangles.positions[triangles.indices[i]];
            const QVector3D &b = triangles.positions[triangles.indices[i + 1]];
            const QVector3D &c = triangles.positions[triangles.indices[i + 2]];
            const QVector3D cross = QVector3D::crossProduct(b - a, c - a);
            // Each faces the same way as the polygon, so none folds over.
            QVERIFY(cross.y() > 0);
            area += cross.length() / 2;
        }
        QVERIFY(qAbs(area - 3) < 1e-5f);
        QCOMPARE(triangles.faceOf, QVector<int>(4, 0));
    }

    // Extruding.

    void extrudingAFaceKeepsTheCubeClosed() {
        const PolyMesh cube = makePrimitive("cube");
        const int top = topFace(cube);
        const Extrusion extrusion = extrudeFaces(cube, {top});
        const PolyMesh &mesh = extrusion.mesh;
        // Four new vertices, four walls, and the top face keeps its number.
        QCOMPARE(mesh.vertices.size(), 12);
        QCOMPARE(mesh.faces.size(), 10);
        QCOMPARE(meshEdges(mesh).size(), 20);
        QCOMPARE(euler(mesh), 2);
        QCOMPARE(extrusion.faces, set({top}));
        QCOMPARE(extrusion.vertices.size(), 4);
        COMPARE_VECTOR(extrusion.normal, QVector3D(0, 1, 0));
        QVERIFY(closed(mesh));
        QVERIFY(noStrays(mesh));

        // Pulled out along its normal, it makes a box twice as tall, with
        // every face facing out.
        PolyMesh pulled = mesh;
        for (int v : extrusion.vertices)
            pulled.vertices[v] += extrusion.normal;
        QVERIFY(closed(pulled));
        QVERIFY(qAbs(volume(pulled) - 2) < 1e-5f);
        QVERIFY(facesOutward(pulled));
        for (int f = 0; f < pulled.faces.size(); ++f)
            QCOMPARE(pulled.faces[f].size(), 4);
    }

    void extrudingARegionMovesItAsOne() {
        // The top cut into four: extruded together they get walls only
        // around their border, and the vertex in their middle moves rather
        // than being copied.
        const PolyMesh cube = makePrimitive("cube");
        QSet<int> four;
        const PolyMesh cut = subdivideFaces(cube, {topFace(cube)}, &four);
        QCOMPARE(four.size(), 4);
        QCOMPARE(cut.vertices.size(), 13);
        const Extrusion extrusion = extrudeFaces(cut, four);
        QCOMPARE(extrusion.mesh.vertices.size(), 13 + 8);
        QCOMPARE(extrusion.mesh.faces.size(), cut.faces.size() + 8);
        QCOMPARE(extrusion.vertices.size(), 9);
        QVERIFY(closed(extrusion.mesh));
        QCOMPARE(euler(extrusion.mesh), 2);
        QVERIFY(noStrays(extrusion.mesh));
        PolyMesh pulled = extrusion.mesh;
        for (int v : extrusion.vertices)
            pulled.vertices[v] += QVector3D(0, 0.5f, 0);
        QVERIFY(qAbs(volume(pulled) - 1.5f) < 1e-5f);

        // Two faces apart, each is its own region.
        const int top = topFace(cube);
        int bottom = -1;
        for (int f = 0; f < cube.faces.size(); ++f)
            if (near(faceNormal(cube, f), {0, -1, 0}))
                bottom = f;
        const Extrusion both = extrudeFaces(cube, {top, bottom});
        QCOMPARE(both.mesh.faces.size(), 6 + 8);
        QVERIFY(closed(both.mesh));
        // Facing opposite ways, they have no one way to go.
        QVERIFY(both.normal.isNull());
    }

    void extrudingAnOpenPlaneLeavesItOpen() {
        const Extrusion extrusion = extrudeFaces(makePrimitive("plane"), {0});
        QCOMPARE(extrusion.mesh.vertices.size(), 8);
        QCOMPARE(extrusion.mesh.faces.size(), 5);
        QVERIFY(noStrays(extrusion.mesh));
        QVERIFY(!closed(extrusion.mesh));
        COMPARE_VECTOR(extrusion.normal, QVector3D(0, 1, 0));
    }

    void extrudingEdgesMakesQuads() {
        const PolyMesh cube = makePrimitive("cube");
        const MeshEdge edge = makeEdge(6, 7); // The top front edge.
        const Extrusion extrusion = extrudeEdges(cube, {edge});
        QCOMPARE(extrusion.mesh.vertices.size(), 10);
        QCOMPARE(extrusion.mesh.faces.size(), 7);
        QCOMPARE(extrusion.edges, QSet<MeshEdge>({makeEdge(8, 9)}));
        QVERIFY(extrusion.normal.isNull());
        // The new quad runs the edge the other way from the face beside it.
        const QVector<int> &quad = extrusion.mesh.faces.last();
        QCOMPARE(quad.size(), 4);
        QVERIFY(isValidMesh(extrusion.mesh));
        QVERIFY(extrudeEdges(cube, {}).mesh == cube);
    }

    // Deleting.

    void deletingTakesWhatDependsOnIt() {
        const PolyMesh cube = makePrimitive("cube");
        const PolyMesh noTop = deleteFaces(cube, {topFace(cube)});
        QCOMPARE(noTop.faces.size(), 5);
        QCOMPARE(noTop.vertices.size(), 8);
        QVERIFY(isValidMesh(noTop));

        // A corner takes its three faces and itself.
        const PolyMesh noCorner = deleteVertices(cube, {0});
        QCOMPARE(noCorner.faces.size(), 3);
        QCOMPARE(noCorner.vertices.size(), 7);
        QVERIFY(isValidMesh(noCorner) && noStrays(noCorner));
        QVERIFY(!noCorner.vertices.contains(cube.vertices[0]));

        // An edge takes its two faces; every vertex is still used.
        const PolyMesh noEdge = deleteEdges(cube, {makeEdge(0, 1)});
        QCOMPARE(noEdge.faces.size(), 4);
        QCOMPARE(noEdge.vertices.size(), 8);

        // Two opposite faces leave four vertices behind them used, and a
        // face's own vertices go when nothing else uses them.
        const PolyMesh plane = deleteFaces(makePrimitive("plane"), {0});
        QVERIFY(plane.isEmpty());
        QVERIFY(plane.vertices.isEmpty());
        const PolyMesh cone = deleteVertices(makePrimitive("cone"), {32});
        QCOMPARE(cone.faces.size(), 1);
        QCOMPARE(cone.vertices.size(), 32);
    }

    // Subdividing.

    void subdividingTheWholeCube() {
        const PolyMesh cube = makePrimitive("cube");
        QSet<int> made;
        const PolyMesh mesh = subdivideFaces(cube, {0, 1, 2, 3, 4, 5}, &made);
        QCOMPARE(mesh.vertices.size(), 8 + 12 + 6);
        QCOMPARE(mesh.faces.size(), 24);
        QCOMPARE(meshEdges(mesh).size(), 48);
        QCOMPARE(euler(mesh), 2);
        QCOMPARE(made.size(), 24);
        QVERIFY(closed(mesh));
        QVERIFY(qAbs(volume(mesh) - 1) < 1e-5f);
        QVERIFY(std::all_of(mesh.faces.cbegin(), mesh.faces.cend(), [](const QVector<int> &f) { return f.size() == 4; }));
    }

    void subdividingOneFaceLeavesNoCracks() {
        // The four sides around the top gain the middle of their top edge:
        // five corners, one on a straight line, and still no hole.
        const PolyMesh cube = makePrimitive("cube");
        const PolyMesh mesh = subdivideFaces(cube, {topFace(cube)});
        QVERIFY(closed(mesh));
        QCOMPARE(euler(mesh), 2);
        QVERIFY(qAbs(volume(mesh) - 1) < 1e-5f);
        int pentagons = 0;
        for (const QVector<int> &face : mesh.faces)
            pentagons += face.size() == 5;
        QCOMPARE(pentagons, 4);
        // Drawn, the straight corner makes no sliver triangle.
        const Mesh triangles = triangulate(mesh);
        for (qsizetype i = 0; i < triangles.indices.size(); i += 3) {
            const QVector3D &a = triangles.positions[triangles.indices[i]];
            const QVector3D &b = triangles.positions[triangles.indices[i + 1]];
            const QVector3D &c = triangles.positions[triangles.indices[i + 2]];
            QVERIFY(QVector3D::crossProduct(b - a, c - a).length() > 1e-4f);
        }

        // A triangle becomes four.
        const PolyMesh cone = makePrimitive("cone");
        QSet<int> made;
        const PolyMesh cut = subdivideFaces(cone, {0}, &made);
        QCOMPARE(made.size(), 4);
        QCOMPARE(cut.faces.size(), cone.faces.size() + 3);
        QVERIFY(closed(cut));
        QCOMPARE(euler(cut), 2);
    }

    // The scene's edit mode.

    void editModeBelongsToTheSelectedObject() {
        Backend backend;
        QSignalSpy editing(&backend, &Backend::editingChanged);
        backend.setEditing(true);
        QVERIFY(!backend.editing()); // Nothing selected.
        const int cube = backend.add("cube");
        const int ball = backend.add("sphere");
        backend.select(cube);
        backend.toggleEditing();
        QVERIFY(backend.editing());
        QCOMPARE(backend.editId(), cube);
        QCOMPARE(editing.count(), 1);
        QCOMPARE(backend.editCounts().value("vertices").toInt(), 8);
        QCOMPARE(backend.editCounts().value("edges").toInt(), 12);
        QCOMPARE(backend.editCounts().value("faces").toInt(), 6);
        // Entering it is not a change to the scene.
        const bool couldUndo = backend.canUndo();
        QVERIFY(!backend.dirty() || couldUndo);

        // Selecting another object leaves it.
        backend.select(ball);
        QVERIFY(!backend.editing());
        QVERIFY(backend.editCounts().isEmpty());

        // So does its object going.
        backend.setEditing(true);
        QVERIFY(backend.editing());
        backend.remove(ball);
        QVERIFY(!backend.editing());

        // And undoing the add that made it.
        backend.select(cube);
        backend.setEditing(true);
        backend.undo(); // The removal.
        QVERIFY(backend.editing());
        backend.undo(); // The ball's add.
        backend.undo(); // The cube's add.
        QVERIFY(!backend.editing());
        QCOMPARE(backend.count(), 0);
    }

    void selectingElementsIsNoStep() {
        Backend backend;
        backend.add("cube");
        backend.setEditing(true);
        const int steps = backend.canUndo();
        QSignalSpy undo(&backend, &Backend::undoChanged);
        backend.selectElement(3);
        QCOMPARE(backend.elements().vertices, set({3}));
        backend.selectElement(5, true);
        QCOMPARE(backend.elements().vertices, set({3, 5}));
        backend.selectElement(3, true);
        QCOMPARE(backend.elements().vertices, set({5}));
        backend.selectElement(-1, true); // A toggling click on nothing.
        QCOMPARE(backend.elements().vertices, set({5}));
        backend.selectElement(99);
        QCOMPARE(backend.elements().vertices, set({5}));
        backend.selectAllElements();
        QCOMPARE(backend.editCounts().value("selectedVertices").toInt(), 8);
        QCOMPARE(backend.editCounts().value("selectedFaces").toInt(), 6);
        backend.clearElements();
        QVERIFY(!backend.hasElements());
        backend.selectElement(2);
        backend.selectElement(-1);
        QVERIFY(!backend.hasElements());
        QCOMPARE(undo.count(), 0);
        QCOMPARE(int(backend.canUndo()), steps);
        QVERIFY(!backend.dirty() || steps);
    }

    void switchingElementModesKeepsWhatIsCovered() {
        Backend backend;
        backend.add("cube");
        backend.setEditing(true);
        const PolyMesh &mesh = backend.editObject()->mesh;
        const int top = topFace(mesh);
        backend.setElementMode("face");
        QCOMPARE(backend.elementMode(), QString("face"));
        backend.selectElement(top);
        QCOMPARE(backend.editCounts().value("selectedVertices").toInt(), 4);
        QCOMPARE(backend.editCounts().value("selectedEdges").toInt(), 4);
        backend.setElementMode("vertex");
        QCOMPARE(backend.elements().vertices, verticesOf(mesh, {top}));
        backend.setElementMode("edge");
        QCOMPARE(backend.elements().edges.size(), 4);
        backend.setElementMode("face");
        QCOMPARE(backend.elements().faces, set({top}));
        // Two vertices cover an edge but no face.
        backend.setElementMode("vertex");
        backend.selectElement(6);
        backend.selectElement(7, true);
        QCOMPARE(backend.editCounts().value("selectedEdges").toInt(), 1);
        backend.setElementMode("face");
        QVERIFY(!backend.hasElements());
        backend.setElementMode("nonsense");
        QCOMPARE(backend.elementMode(), QString("face"));
    }

    void deletingIsOneStep() {
        Backend backend;
        const int id = backend.add("cube");
        backend.setEditing(true);
        QVERIFY(!backend.deleteElements()); // Nothing selected.
        const PolyMesh before = backend.editObject()->mesh;
        backend.selectElement(0);
        QVERIFY(backend.deleteElements());
        QCOMPARE(backend.editObject()->mesh.faces.size(), 3);
        QVERIFY(!backend.hasElements());
        QVERIFY(backend.dirty());
        backend.undo();
        QVERIFY(backend.editing());
        QCOMPARE(backend.get(id).value("kind").toString(), QString("cube"));
        QVERIFY(backend.editObject()->mesh == before);
        // The selection it was made from comes back with it.
        QCOMPARE(backend.elements().vertices, set({0}));
        backend.redo();
        QCOMPARE(backend.editObject()->mesh.faces.size(), 3);

        // Deleting everything leaves an object with an empty mesh, which
        // still saves, frames and picks nothing.
        backend.selectAllElements();
        QVERIFY(backend.deleteElements());
        QVERIFY(backend.editObject()->mesh.isEmpty());
        QCOMPARE(backend.editCounts().value("vertices").toInt(), 0);
        QVERIFY(pickObject(backend.objects(), Ray{{0, 5, 0}, {0, -1, 0}}) < 0);
        QCOMPARE(boundingSphere(*backend.editObject()).second, 0.0f);
    }

    void subdividingIsOneStep() {
        Backend backend;
        backend.add("cube");
        backend.setEditing(true);
        backend.setElementMode("face");
        QVERIFY(!backend.subdivideElements());
        backend.selectAllElements();
        QVERIFY(backend.subdivideElements());
        QCOMPARE(backend.editObject()->mesh.faces.size(), 24);
        QCOMPARE(backend.elements().faces.size(), 24);
        backend.undo();
        QCOMPARE(backend.editObject()->mesh.faces.size(), 6);
        QCOMPARE(backend.elements().faces.size(), 6);
    }

    void extrudingThenMovingIsOneStep() {
        Backend backend;
        const int id = backend.add("cube");
        backend.setEditing(true);
        backend.setElementMode("face");
        const PolyMesh before = backend.editObject()->mesh;
        const int top = topFace(before);
        backend.selectElement(top);
        QVERIFY(backend.extrude());
        QCOMPARE(backend.editObject()->mesh.faces.size(), 10);
        QCOMPARE(backend.elements().faces, set({top}));
        // Cancelled, both the extrusion and the selection go back.
        backend.cancelTransform(id);
        QVERIFY(backend.editObject()->mesh == before);
        QCOMPARE(backend.elements().faces, set({top}));
        QVERIFY(!backend.dirty() || backend.canUndo());

        // Committed after a move, they are one step.
        const bool undoBefore = backend.canUndo();
        Q_UNUSED(undoBefore);
        QVERIFY(backend.extrude());
        PolyMesh moved = backend.editObject()->mesh;
        for (int v : verticesOf(moved, {top}))
            moved.vertices[v] += QVector3D(0, 1, 0);
        backend.previewMesh(id, moved);
        backend.commitTransform(id);
        QVERIFY(closed(backend.editObject()->mesh));
        QVERIFY(qAbs(volume(backend.editObject()->mesh) - 2) < 1e-5f);
        backend.undo();
        QVERIFY(backend.editObject()->mesh == before);
        backend.redo();
        QVERIFY(backend.editObject()->mesh == moved);

        // Edges, with no faces covered, extrude as edges.
        backend.setElementMode("edge");
        backend.clearElements();
        QVERIFY(!backend.extrude());
        backend.selectElement(0);
        QVector3D normal(1, 1, 1);
        QVERIFY(backend.extrude(&normal));
        QVERIFY(normal.isNull());
        QCOMPARE(backend.elements().edges.size(), 1);
        backend.cancelTransform(id);
        QVERIFY(backend.editObject()->mesh == moved);
    }

    void theSelectionNeverOutlivesItsMesh() {
        // Whoever hears of a change to the edited mesh (the overlay, the
        // counts) finds only elements the mesh has, through undo and redo
        // of steps that change how many there are.
        Backend backend;
        EditOverlayGeometry wire, chosen, faces;
        chosen.setScene(&backend);
        chosen.setPart("chosen");
        wire.setScene(&backend);
        faces.setScene(&backend);
        faces.setPart("faces");
        QStringList problems;
        auto check = [&] {
            const SceneObject *object = backend.editObject();
            if (!object)
                return;
            for (int f : backend.elements().faces)
                if (f >= object->mesh.faces.size())
                    problems << QString("face %1 of %2").arg(f).arg(object->mesh.faces.size());
            for (int v : backend.elements().vertices)
                if (v >= object->mesh.vertices.size())
                    problems << QString("vertex %1 of %2").arg(v).arg(object->mesh.vertices.size());
        };
        connect(&backend, &QAbstractItemModel::dataChanged, this, check);
        connect(&backend, &QAbstractItemModel::modelReset, this, check);
        connect(&backend, &Backend::elementsChanged, this, check);

        backend.add("cube");
        backend.setEditing(true);
        backend.setElementMode("face");
        backend.selectAllElements();
        QVERIFY(backend.subdivideElements());
        backend.undo();
        backend.redo();
        backend.undo();
        backend.selectElement(5);
        QVERIFY(backend.deleteElements());
        backend.undo();
        backend.redo();
        backend.setElementMode("vertex");
        backend.selectAllElements();
        QVERIFY(backend.deleteElements());
        backend.undo();
        backend.redo();
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join(", ")));
    }

    void leavingEditModeMidMoveTakesItBack() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int cube = backend.add("cube", {0, 0.5f, 0});
        const int other = backend.add("cone", {3, 0.5f, 0});
        backend.select(cube);
        backend.setEditing(true);
        backend.setElementMode("face");
        const PolyMesh before = backend.editObject()->mesh;
        backend.selectElement(topFace(before));
        const bool couldUndo = backend.canUndo();
        const QPointF center = camera.project({0, 1, 0});
        QVERIFY(tool.extrude(center));
        tool.move(center + QPointF(0, -60));
        // Picking another object in the list mid-move.
        backend.select(other);
        QCOMPARE(tool.mode(), QString(""));
        QVERIFY(!backend.editing());
        QVERIFY(backend.objects()[0].mesh == before);
        QCOMPARE(backend.canUndo(), couldUndo);
        backend.undo();
        QCOMPARE(backend.count(), 1); // The cone's add was the last step.
    }

    void dirtyFollowsTheMesh() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        QVERIFY(!backend.dirty());
        backend.setEditing(true);
        QVERIFY(!backend.dirty());
        backend.selectElement(0);
        QVERIFY(!backend.dirty());
        backend.deleteElements();
        QVERIFY(backend.dirty());
        backend.undo();
        QVERIFY(!backend.dirty());
    }

    // Files and export.

    void versionOneScenesOpenWithTheirPrimitives() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("old.omablend"), versionOne));
        Backend backend;
        QVERIFY(backend.open(dir.filePath("old.omablend")));
        QCOMPARE(backend.count(), 2);
        QVERIFY(backend.objects()[0].mesh == makePrimitive("cube"));
        QVERIFY(backend.objects()[1].mesh == makePrimitive("sphere"));
        QVERIFY(!backend.dirty());

        // Saved again, it is version 3, and reads back the same.
        QVERIFY(backend.saveAs(dir.filePath("new.omablend")));
        const QByteArray data = read(dir.filePath("new.omablend"));
        const QJsonObject root = QJsonDocument::fromJson(data).object();
        QCOMPARE(root.value("version").toInt(), 3);
        // Neither has been edited, so neither needs its mesh written.
        QVERIFY(!root.value("objects").toArray()[0].toObject().contains("mesh"));
        // Lists of numbers sit on one line each.
        QVERIFY(data.contains("\"position\": [0, 0.5, 0]"));
        Backend other;
        QVERIFY(other.open(dir.filePath("new.omablend")));
        for (int i = 0; i < 2; ++i)
            QVERIFY(other.objects()[i].sameContent(backend.objects()[i]));
    }

    void anEditedMeshRoundTrips() {
        QTemporaryDir dir;
        Backend backend;
        const int id = backend.add("cube");
        backend.rename(id, "[1, 2]"); // A name like a list stays as it is.
        backend.setEditing(true);
        backend.setElementMode("face");
        backend.selectElement(topFace(backend.editObject()->mesh));
        QVERIFY(backend.extrude());
        backend.commitTransform(id);
        backend.subdivideElements();
        QVERIFY(backend.saveAs(dir.filePath("edited.omablend")));
        Backend other;
        QVERIFY(other.open(dir.filePath("edited.omablend")));
        QVERIFY(other.objects()[0].sameContent(backend.objects()[0]));
        QCOMPARE(other.objects()[0].name, QString("[1, 2]"));
    }

    void badMeshesAreRefused_data() {
        QTest::addColumn<QByteArray>("mesh");
        QTest::newRow("not an object") << QByteArray("3");
        QTest::newRow("no faces") << QByteArray(R"({"vertices": [[0, 0, 0]]})");
        QTest::newRow("corner out of range") << QByteArray(R"({"vertices": [[0,0,0],[1,0,0],[0,1,0]], "faces": [[0, 1, 3]]})");
        QTest::newRow("negative corner") << QByteArray(R"({"vertices": [[0,0,0],[1,0,0],[0,1,0]], "faces": [[0, 1, -1]]})");
        QTest::newRow("fractional corner") << QByteArray(R"({"vertices": [[0,0,0],[1,0,0],[0,1,0]], "faces": [[0, 1, 1.5]]})");
        QTest::newRow("two corners") << QByteArray(R"({"vertices": [[0,0,0],[1,0,0],[0,1,0]], "faces": [[0, 1]]})");
        QTest::newRow("a corner twice") << QByteArray(R"({"vertices": [[0,0,0],[1,0,0],[0,1,0]], "faces": [[0, 1, 1]]})");
        QTest::newRow("short vertex") << QByteArray(R"({"vertices": [[0,0],[1,0,0],[0,1,0]], "faces": [[0, 1, 2]]})");
        QTest::newRow("string corner") << QByteArray(R"({"vertices": [[0,0,0],[1,0,0],[0,1,0]], "faces": [[0, 1, "2"]]})");
    }

    void badMeshesAreRefused() {
        QFETCH(QByteArray, mesh);
        QTemporaryDir dir;
        const QByteArray scene = R"({"format": "omablend", "version": 2, "objects": [{"name": "A", "kind": "cube",
            "position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1], "color": "#ffffff", "mesh": )" + mesh + "}]}";
        QVERIFY(write(dir.filePath("bad.omablend"), scene));
        Backend backend;
        const int kept = backend.add("cone");
        QVERIFY(!backend.open(dir.filePath("bad.omablend")));
        QCOMPARE(backend.errorKind().kind, SceneError::BadMesh);
        QVERIFY(!backend.errorKind().args.last().isEmpty()); // What is wrong.
        // Nothing changed.
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.objects()[0].id, kept);
    }

    void aVersionTwoObjectWithoutAMeshGetsItsPrimitive() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("a.omablend"), QByteArray(versionOne).replace("\"version\": 1", "\"version\": 2")));
        Backend backend;
        QVERIFY(backend.open(dir.filePath("a.omablend")));
        QVERIFY(backend.objects()[1].mesh == makePrimitive("sphere"));
        // Vertices no face uses are dropped.
        const QByteArray stray = R"({"format": "omablend", "version": 2, "objects": [{"name": "A", "kind": "plane",
            "position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1], "color": "#ffffff",
            "mesh": {"vertices": [[9, 9, 9], [0, 0, 0], [1, 0, 0], [0, 0, -1]], "faces": [[1, 2, 3]]}}]})";
        QVERIFY(write(dir.filePath("b.omablend"), stray));
        QVERIFY(backend.open(dir.filePath("b.omablend")));
        QCOMPARE(backend.objects()[0].mesh.vertices.size(), 3);
        QCOMPARE(backend.objects()[0].mesh.faces[0], QVector<int>({0, 1, 2}));
    }

    void exportWritesTheEditedPolygons() {
        QTemporaryDir dir;
        Backend backend;
        const int id = backend.add("cube");
        backend.setTransform(id, {1, 0, 0}, {}, {1, 1, 1});
        backend.setEditing(true);
        backend.setElementMode("face");
        backend.selectElement(topFace(backend.editObject()->mesh));
        QVERIFY(backend.extrude());
        PolyMesh moved = backend.editObject()->mesh;
        for (int v : backend.coveredVertices())
            moved.vertices[v] += QVector3D(0, 1, 0);
        backend.previewMesh(id, moved);
        backend.commitTransform(id);
        QVERIFY(backend.exportObj(dir.filePath("out.obj")));
        const QStringList lines = QString::fromUtf8(read(dir.filePath("out.obj"))).split('\n');
        QStringList faces, vertices;
        for (const QString &line : lines) {
            if (line.startsWith("f "))
                faces << line;
            if (line.startsWith("v "))
                vertices << line;
        }
        QCOMPARE(vertices.size(), 12);
        QCOMPARE(faces.size(), 10);
        for (const QString &face : std::as_const(faces))
            QCOMPARE(face.count(' '), 4);
        // The top was pulled up a unit, and the object moved one along X.
        QVERIFY(vertices.contains("v 1.500000 1.500000 0.500000"));
        const ObjCounts counts = countObj(backend.objects());
        QCOMPARE(counts.vertices, 12);
        QCOMPARE(counts.faces, 10);
        QCOMPARE(counts.triangles, 20);
    }

    // Picking elements.

    void pickingElementsUnderThePointer() {
        OrbitCamera camera;
        camera.view("front");
        SceneObject cube;
        cube.id = 1, cube.mesh = makePrimitive("cube");
        // Looking along -Z at the cube: the front face is under the middle.
        const int front = 0;
        QCOMPARE(faceNormal(cube.mesh, front), QVector3D(0, 0, 1));
        QCOMPARE(pickFace(cube, camera, camera.project({0, 0, 0.5f})), front);
        QCOMPARE(pickFace(cube, camera, {5, 5}), -1);

        // The front top right corner, and near it within the tolerance.
        const QPointF corner = camera.project({0.5f, 0.5f, 0.5f});
        QCOMPARE(pickVertex(cube, camera, corner), 7);
        QCOMPARE(pickVertex(cube, camera, corner + QPointF(6, -6)), 7);
        QCOMPARE(pickVertex(cube, camera, corner + QPointF(40, 0)), -1);
        // Right on the hidden corner behind it, the visible one is picked.
        const QPointF hidden = camera.project({0.5f, 0.5f, -0.5f});
        QVERIFY(QLineF(hidden, corner).length() < elementTolerance);
        QCOMPARE(pickVertex(cube, camera, hidden), 7);

        // The front top edge, by its middle; and the hidden back one gives
        // way to it.
        const QVector<MeshEdge> edges = meshEdges(cube.mesh);
        const int frontTop = int(edges.indexOf(makeEdge(6, 7)));
        QCOMPARE(pickEdge(cube, camera, camera.project({0, 0.5f, 0.5f})), frontTop);
        QCOMPARE(pickEdge(cube, camera, camera.project({0, 0.5f, -0.5f})), frontTop);
        QCOMPARE(pickEdge(cube, camera, {5, 5}), -1);

        // Turned and moved, picking follows the object.
        cube.position = {3, 0, 0};
        cube.rotation = {0, 90, 0};
        QCOMPARE(pickFace(cube, camera, camera.project({3, 0, 0.5f})), int(3)); // -X faces the camera now.
    }

    void theToolPicksAndTogglesElements() {
        OrbitCamera camera;
        camera.view("front");
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        backend.add("cube", {0, 0, 0});
        // Not in edit mode, nothing is picked.
        QCOMPARE(tool.pickElement(camera.project({0.5f, 0.5f, 0.5f})), -1);
        backend.setEditing(true);
        QCOMPARE(tool.pickElement(camera.project({0.5f, 0.5f, 0.5f})), 7);
        QCOMPARE(backend.elements().vertices, set({7}));
        tool.pickElement(camera.project({-0.5f, 0.5f, 0.5f}), true);
        QCOMPARE(backend.elements().vertices, set({6, 7}));
        tool.pickElement(camera.project({0.5f, 0.5f, 0.5f}), true);
        QCOMPARE(backend.elements().vertices, set({6}));
        // A toggling click on nothing keeps the selection; a plain one
        // clears it.
        tool.pickElement({5, 5}, true);
        QCOMPARE(backend.elements().vertices, set({6}));
        tool.pickElement({5, 5});
        QVERIFY(!backend.hasElements());
        backend.setElementMode("face");
        QCOMPARE(tool.pickElement(camera.project({0, 0, 0.5f})), 0);
        QCOMPARE(backend.elements().faces, set({0}));
    }

    // Moving elements with the tool.

    void grabbingElementsMovesOnlyThem() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("cube", {0, 0.5f, 0});
        backend.setEditing(true);
        QVERIFY(!tool.begin("grab", {400, 300})); // Nothing selected.
        backend.setElementMode("face");
        const PolyMesh before = backend.editObject()->mesh;
        const int top = topFace(before);
        backend.selectElement(top);

        const QPointF center = camera.project({0, 1, 0});
        QVERIFY(tool.begin("grab", center));
        // The pivot is the face's centre in the scene.
        COMPARE_VECTOR(tool.origin(), QVector3D(0, 1, 0));
        tool.toggleAxis("y");
        tool.move(center + QPointF(0, -60));
        const PolyMesh moved = backend.editObject()->mesh;
        const QSet<int> topVertices = verticesOf(before, {top});
        float rise = 0;
        for (int v = 0; v < before.vertices.size(); ++v) {
            if (topVertices.contains(v)) {
                rise = moved.vertices[v].y() - before.vertices[v].y();
                QCOMPARE(moved.vertices[v].x(), before.vertices[v].x());
                QCOMPARE(moved.vertices[v].z(), before.vertices[v].z());
            } else {
                QCOMPARE(moved.vertices[v], before.vertices[v]);
            }
        }
        QVERIFY(rise > 0.2f);
        // Snapping moves in quarter units along the axis.
        tool.move(center + QPointF(0, -60), true);
        const float snapped = backend.editObject()->mesh.vertices[*topVertices.cbegin()].y() - 0.5f;
        QCOMPARE(snapped, std::round(snapped * 4) / 4);

        // Escape puts it back and leaves no step.
        const bool couldUndo = backend.canUndo();
        tool.cancel();
        QVERIFY(backend.editObject()->mesh == before);
        QCOMPARE(backend.canUndo(), couldUndo);

        // Confirmed, it is one step; confirmed without moving, none.
        QVERIFY(tool.begin("grab", center));
        tool.confirm();
        QVERIFY(backend.editObject()->mesh == before);
        QVERIFY(tool.begin("grab", center));
        tool.move(center + QPointF(30, 0));
        tool.confirm();
        QVERIFY(backend.editObject()->mesh != before);
        backend.undo();
        QVERIFY(backend.editObject()->mesh == before);
        QCOMPARE(backend.get(id).value("position").value<QVector3D>(), QVector3D(0, 0.5f, 0));
    }

    void scalingAndRotatingAboutTheCentre() {
        OrbitCamera camera;
        camera.view("top");
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        backend.add("cube", {0, 0.5f, 0});
        backend.setEditing(true);
        backend.setElementMode("face");
        const PolyMesh before = backend.editObject()->mesh;
        const int top = topFace(before);
        backend.selectElement(top);
        const QSet<int> topVertices = verticesOf(before, {top});

        // Halving the pointer's distance from the centre halves the face.
        const QPointF center = camera.project({0, 1, 0});
        QVERIFY(tool.begin("scale", center + QPointF(100, 0)));
        tool.move(center + QPointF(50, 0));
        for (int v : topVertices) {
            const QVector3D p = backend.editObject()->mesh.vertices[v];
            QCOMPARE(std::abs(p.x()), 0.25f);
            QCOMPARE(std::abs(p.z()), 0.25f);
            QCOMPARE(p.y(), 0.5f);
        }
        // Locked to X it stretches along X only.
        tool.toggleAxis("x");
        for (int v : topVertices) {
            const QVector3D p = backend.editObject()->mesh.vertices[v];
            QCOMPARE(std::abs(p.x()), 0.25f);
            QCOMPARE(std::abs(p.z()), 0.5f);
        }

        // A quarter turn about Y keeps the square's corners on the square.
        QVERIFY(tool.begin("rotate", center + QPointF(100, 0)));
        tool.toggleAxis("y");
        tool.move(center + QPointF(0, -100));
        for (int v : topVertices) {
            const QVector3D p = backend.editObject()->mesh.vertices[v];
            QVERIFY(qAbs(std::abs(p.x()) - 0.5f) < 1e-4f && qAbs(std::abs(p.z()) - 0.5f) < 1e-4f);
            QVERIFY(qAbs(p.y() - 0.5f) < 1e-5f);
            QVERIFY(!near(p, before.vertices[v], 0.1f));
        }
        tool.cancel();
        QVERIFY(backend.editObject()->mesh == before);
    }

    void extrudingWithTheToolMovesAlongTheNormal() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("cube", {0, 0.5f, 0});
        // A cube turned on its side: its top now faces +X.
        backend.setTransform(id, {0, 0.5f, 0}, {0, 0, -90}, {1, 1, 1});
        backend.setEditing(true);
        QVERIFY(!tool.extrude({400, 300})); // Nothing selected.
        backend.setElementMode("face");
        const PolyMesh before = backend.editObject()->mesh;
        const int top = topFace(before);
        backend.selectElement(top);

        const QPointF center = camera.project({0.5f, 0.5f, 0});
        QVERIFY(tool.extrude(center));
        QCOMPARE(tool.mode(), QString("grab"));
        QCOMPARE(tool.axis(), QString("normal"));
        COMPARE_VECTOR(tool.axisVector(), QVector3D(1, 0, 0));
        tool.move(center + QPointF(80, 0));
        // In the cube's own space the face moved straight up.
        const PolyMesh moved = backend.editObject()->mesh;
        QCOMPARE(moved.faces.size(), 10);
        for (int v : verticesOf(moved, {top})) {
            QVERIFY(moved.vertices[v].y() > 0.6f);
            QVERIFY(qAbs(std::abs(moved.vertices[v].x()) - 0.5f) < 1e-4f);
            QVERIFY(qAbs(std::abs(moved.vertices[v].z()) - 0.5f) < 1e-4f);
        }
        QVERIFY(closed(moved));
        QVERIFY(volume(moved) > 1.1f);

        // Escape takes back the move and the extrusion.
        tool.cancel();
        QVERIFY(backend.editObject()->mesh == before);
        QCOMPARE(backend.elements().faces, set({top}));

        // Confirmed, the two are one step.
        QVERIFY(tool.extrude(center));
        tool.move(center + QPointF(80, 0));
        tool.confirm();
        QCOMPARE(backend.editObject()->mesh.faces.size(), 10);
        backend.undo();
        QVERIFY(backend.editObject()->mesh == before);
        QVERIFY(backend.editing());
    }

    void facesKeepTheirCornersInOneArray() {
        FaceList faces{{0, 1, 2}, {2, 1, 3, 4}};
        const FaceList before = faces;
        QVERIFY(faces.isSameAs(before));
        // One that grows moves to the end; the others, and copies, stay.
        faces[0] = QVector<int>{5, 6, 7, 8, 9};
        QCOMPARE(faces[0].toVector(), (QVector<int>{5, 6, 7, 8, 9}));
        QCOMPARE(faces[1].toVector(), (QVector<int>{2, 1, 3, 4}));
        QCOMPARE(before[0].toVector(), (QVector<int>{0, 1, 2}));
        faces[0] = QVector<int>{1, 2, 3};
        QCOMPARE(faces.cornerCount(), 7);
        // Equal however the corners came to lie.
        QVERIFY(faces == (FaceList{{1, 2, 3}, {2, 1, 3, 4}}));
        // A list may be given its own faces, which move as it grows.
        for (int i = 0; i < 100; ++i)
            faces << faces.at(1);
        QCOMPARE(faces.last().toVector(), (QVector<int>{2, 1, 3, 4}));
        faces += faces;
        QCOMPARE(faces.size(), 204);
        QVERIFY(faces.mid(102, 102) == faces.mid(0, 102));
        faces.turnOver();
        QCOMPARE(faces[1].toVector(), (QVector<int>{4, 3, 1, 2}));
        faces.renumber([](int vertex) { return vertex + 10; });
        QCOMPARE(faces[203].toVector(), (QVector<int>{14, 13, 11, 12}));
    }

    void aLargeMeshIsWorkedOnByManyThreads() {
        // Enough faces that every threaded part shares them out.
        const int n = 200;
        PolyMesh mesh;
        for (int z = 0; z <= n; ++z)
            for (int x = 0; x <= n; ++x)
                mesh.vertices << QVector3D(x, 0, z);
        for (int z = 0; z < n; ++z)
            for (int x = 0; x < n; ++x) {
                const int a = z * (n + 1) + x;
                mesh.faces << QVector<int>{a, a + n + 1, a + n + 2, a + 1};
            }
        Backend backend;
        EditOverlayGeometry wire, chosen;
        wire.setScene(&backend);
        chosen.setScene(&backend);
        chosen.setPart("chosen");
        QVERIFY(backend.addMesh(mesh) >= 0);
        backend.setEditing(true);
        const int edges = 2 * n * (n + 1);
        for (int round = 0; round < 10; ++round) {
            backend.setElementMode("face");
            backend.selectElement(round);
            QCOMPARE(wire.triangleCount(), edges * 2);
            QCOMPARE(chosen.triangleCount(), 4 * 2);
            backend.setElementMode("vertex");
            QCOMPARE(wire.triangleCount(), (edges + (n + 1) * (n + 1)) * 2);
        }
        const Mesh drawn = triangulate(mesh);
        QCOMPARE(drawn.faceOf.size(), n * n * 2);
        QCOMPARE(drawn.positions.size(), mesh.vertices.size());
        QVERIFY(std::is_sorted(drawn.faceOf.cbegin(), drawn.faceOf.cend()));
        for (int face : {0, 12345, n * n - 1}) {
            int triangle = -1;
            const Ray down{QVector3D(face % n + 0.5f, 5, face / n + 0.25f), {0, -1, 0}};
            QCOMPARE(rayHitsMesh(down, drawn, QMatrix4x4(), &triangle), 5.0f);
            QCOMPARE(drawn.faceOf[triangle], face);
        }
        // Moving a vertex isn't answered with what was worked out before.
        mesh.vertices[0].setY(3);
        QVERIFY(!drawn.positions.contains(mesh.vertices[0]));
        QVERIFY(triangulate(mesh).positions.contains(mesh.vertices[0]));
    }

    void theOverlayDrawsTheEditedMesh() {
        Backend backend;
        EditOverlayGeometry wire, chosen, faces;
        chosen.setScene(&backend);
        chosen.setPart("chosen");
        wire.setScene(&backend);
        faces.setScene(&backend);
        faces.setPart("faces");
        backend.add("cube");
        QCOMPARE(wire.triangleCount(), 0); // Not in edit mode.
        backend.setEditing(true);
        // Twelve edges and eight vertices, each two triangles.
        QCOMPARE(wire.triangleCount(), (12 + 8) * 2);
        QCOMPARE(faces.triangleCount(), 0);
        backend.setElementMode("face");
        QCOMPARE(wire.triangleCount(), 12 * 2);
        backend.selectElement(0);
        QCOMPARE(faces.triangleCount(), 2);
        QCOMPARE(chosen.triangleCount(), 4 * 2);
        // Moving the object moves the overlay, and builds nothing anew.
        const QByteArray built = wire.vertexData();
        backend.setTransform(backend.editId(), {3, 0, 0}, {}, {1, 1, 1});
        QCOMPARE(wire.toScene().map(QVector3D()), QVector3D(3, 0, 0));
        QVERIFY(wire.vertexData().isSharedWith(built));
        backend.setEditing(false);
        QCOMPARE(wire.triangleCount(), 0);
        QCOMPARE(chosen.triangleCount(), 0);
        QCOMPARE(faces.triangleCount(), 0);
    }

    void aVeryLargeMeshIsDrawnInBlocks() {
        // A sheet with a wave in it, 360,000 faces.
        const int n = 600;
        PolyMesh mesh;
        for (int z = 0; z <= n; ++z)
            for (int x = 0; x <= n; ++x)
                mesh.vertices << QVector3D(x * 0.01f, 0.1f * std::sin(x * 0.1f), z * 0.01f);
        for (int z = 0; z < n; ++z)
            for (int x = 0; x < n; ++x) {
                const int a = z * (n + 1) + x;
                mesh.faces << QVector<int>{a, a + n + 1, a + n + 2, a + 1};
            }
        Backend backend;
        OrbitCamera camera;
        EditOverlayGeometry wire;
        wire.setScene(&backend);
        EditBlocks blocks;
        blocks.setScene(&backend);
        QVERIFY(backend.addMesh(mesh) >= 0);
        QVERIFY(blocks.blocks().isEmpty()); // Not in edit mode.
        backend.setEditing(true);
        QVERIFY(wire.compact());
        QVERIFY(wire.vertexData().isEmpty());
        const QList<QObject *> made = blocks.blocks();
        QVERIFY2(made.size() > 8 && made.size() < 200, qPrintable(QString::number(made.size())));

        // Every edge once between them, where the mesh has it.
        const auto points = [](const QQuick3DGeometry *geometry) {
            const QByteArray data = geometry->vertexData();
            const auto *at = reinterpret_cast<const QVector3D *>(data.constData());
            return QVector<QVector3D>(at, at + data.size() / qsizetype(sizeof(QVector3D)));
        };
        const auto drawnLength = [&](const QList<QObject *> &all, qsizetype *count) {
            double length = 0;
            *count = 0;
            for (QObject *each : all) {
                auto *geometry = static_cast<EditBlock *>(each)->edges();
                const QVector<QVector3D> places = points(geometry);
                const QByteArray order = geometry->indexData();
                const auto *at = reinterpret_cast<const quint32 *>(order.constData());
                for (qsizetype i = 0; i < order.size() / 8; ++i, ++*count)
                    length += double((places.at(at[i * 2]) - places.at(at[i * 2 + 1])).length());
            }
            return length;
        };
        const auto meshLength = [](const PolyMesh &of) {
            double length = 0;
            for (const MeshEdge &edge : meshEdges(of))
                length += double((of.vertices.at(edge.a) - of.vertices.at(edge.b)).length());
            return length;
        };
        qsizetype count = 0;
        QVERIFY(std::abs(drawnLength(made, &count) - meshLength(mesh)) < 0.01);
        QCOMPARE(count, meshEdges(mesh).size());

        // A drag writes only the blocks the vertex is in.
        QVector<QByteArray> before;
        for (QObject *each : made)
            before << static_cast<EditBlock *>(each)->edges()->vertexData();
        PolyMesh dragged = mesh;
        dragged.vertices[n / 2 * (n + 1) + n / 2].setY(1);
        backend.previewMesh(backend.editId(), dragged);
        QCOMPARE(blocks.blocks(), made);
        int written = 0;
        for (qsizetype b = 0; b < made.size(); ++b)
            written += static_cast<EditBlock *>(made[b])->edges()->vertexData() != before[b];
        QVERIFY2(written >= 1 && written <= 4, qPrintable(QString::number(written)));
        QVERIFY(std::abs(drawnLength(made, &count) - meshLength(dragged)) < 0.01);
        backend.cancelTransform(backend.editId());
        QVERIFY(std::abs(drawnLength(blocks.blocks(), &count) - meshLength(mesh)) < 0.01);

        // Far off, the edges would only cover the surface; near, those in
        // view show, and closer still the vertices.
        const auto shown = [&] {
            QPair<int, int> number;
            for (QObject *each : blocks.blocks()) {
                number.first += static_cast<EditBlock *>(each)->edgesShown();
                number.second += static_cast<EditBlock *>(each)->pointsShown();
            }
            return number;
        };
        const int all = int(blocks.blocks().size());
        QCOMPARE(shown(), qMakePair(all, all)); // No camera: everything.
        camera.setTarget({3, 0, 3});
        camera.setPitch(-60);
        camera.setDistance(50);
        blocks.setCamera(&camera);
        QCOMPARE(shown(), qMakePair(0, 0));
        blocks.setAlways(true);
        QCOMPARE(shown(), qMakePair(all, 0));
        blocks.setAlways(false);
        camera.setDistance(1);
        QVERIFY(shown().first > 0 && shown().first < all);
        QVERIFY(shown().second > 0);
        backend.setElementMode("face");
        QCOMPARE(shown().second, 0);
        // Looking the other way there is nothing of it.
        camera.setTarget({3, 50, 3});
        camera.setPitch(80);
        QCOMPARE(shown(), qMakePair(0, 0));
        backend.setEditing(false);
        QVERIFY(blocks.blocks().isEmpty());
    }

    // Seen in a scale that mirrors, every triangle still has its front where
    // its normals point: made anew, followed as it is dragged, and in blocks.
    void whatIsMirroredKeepsItsFrontsOut_data() {
        QTest::addColumn<int>("finer");
        QTest::newRow("small") << 0;
        QTest::newRow("followed") << 4;
        QTest::newRow("in blocks") << 8;
    }
    void whatIsMirroredKeepsItsFrontsOut() {
        QFETCH(int, finer);
        PolyMesh mesh = makePrimitive("cube");
        for (int levels = finer; levels > 0; levels -= 4)
            mesh = subdivided(mesh, 4);
        MeshGeometry geometry;
        geometry.setInBlocks(true);
        geometry.setMesh(QVariant::fromValue(mesh));
        QCOMPARE(geometry.blocks().isEmpty(), finer < 8);
        // How many triangles are wound against their normals, and with them.
        const auto wound = [&] {
            QList<const QQuick3DGeometry *> all{&geometry};
            for (QObject *each : geometry.blocks())
                all << static_cast<QQuick3DGeometry *>(each);
            qsizetype with = 0, against = 0;
            for (const QQuick3DGeometry *one : std::as_const(all)) {
                const QByteArray vertices = one->vertexData(), order = one->indexData();
                const auto *index = reinterpret_cast<const quint32 *>(order.constData());
                const auto at = [&](quint32 i, int from) {
                    const auto *f = reinterpret_cast<const float *>(vertices.constData() + qsizetype(i) * one->stride()) + from;
                    return QVector3D(f[0], f[1], f[2]);
                };
                for (qsizetype t = 0; t < order.size() / 12; ++t) {
                    const QVector3D a = at(index[t * 3], 0), b = at(index[t * 3 + 1], 0), c = at(index[t * 3 + 2], 0);
                    ++(QVector3D::dotProduct(QVector3D::crossProduct(b - a, c - a), at(index[t * 3], 3)) > 0 ? with : against);
                }
            }
            return std::pair(with, against);
        };
        const qsizetype all = wound().first;
        QVERIFY(all > 0);
        const std::pair<qsizetype, qsizetype> out{all, 0}, turned{0, all};
        QVERIFY(wound() == out);
        geometry.setObjectScale({-1, 1, 1});
        QVERIFY(wound() == turned);
        for (int step = 0; step < 2; ++step) {
            for (QVector3D &v : mesh.vertices)
                v *= 1.01f;
            geometry.setMesh(QVariant::fromValue(mesh));
            QVERIFY(wound() == turned);
        }
        geometry.setObjectScale({-1, -1, 1});
        QVERIFY(wound() == out);
        geometry.setObjectScale({-1, -1, -2});
        QVERIFY(wound() == turned);
    }

    void aVeryLargeSurfaceIsDrawnInBlocks_data() {
        QTest::addColumn<bool>("textured");
        QTest::newRow("plain") << false;
        QTest::newRow("textured") << true;
    }
    void aVeryLargeSurfaceIsDrawnInBlocks() {
        QFETCH(bool, textured);
        PolyMesh mesh = subdivided(makePrimitive("cube"), 4);
        mesh = subdivided(mesh, 4); // 393,216 faces.
        QVERIFY(mesh.faces.size() * 2 > MeshGeometry::manyTriangles);
        if (textured) {
            Attribute uv{uvName, AttributeOn::Corner, AttributeType::Vector2, {}};
            for (const Face face : mesh.faces)
                for (int v : face)
                    uv.values << mesh.vertices[v].x() + 0.5f << mesh.vertices[v].y() + 0.5f;
            mesh.attributes << uv;
        }
        // Every triangle's corners as they are drawn, put in an order of
        // their own, since blocks have another.
        const auto triangles = [](const QList<const QQuick3DGeometry *> &all) {
            std::vector<QByteArray> found;
            for (const QQuick3DGeometry *geometry : all) {
                const QByteArray vertices = geometry->vertexData(), order = geometry->indexData();
                const auto *at = reinterpret_cast<const quint32 *>(order.constData());
                const int stride = geometry->stride();
                for (qsizetype t = 0; t < order.size() / 12; ++t) {
                    QByteArray one;
                    for (int k = 0; k < 3; ++k)
                        one += vertices.mid(qsizetype(at[t * 3 + k]) * stride, 12);
                    found.push_back(one);
                }
            }
            std::sort(found.begin(), found.end());
            return found;
        };
        const auto blocksOf = [](const MeshGeometry &geometry) {
            QList<const QQuick3DGeometry *> all;
            for (QObject *each : geometry.blocks())
                all << static_cast<QQuick3DGeometry *>(each);
            return all;
        };
        const auto give = [&](MeshGeometry *geometry) {
            if (textured)
                geometry->setTexture({{"image", "builtin:checker"}, {"size", 1.0}});
            geometry->setMesh(QVariant::fromValue(mesh));
        };
        MeshGeometry blocks, whole;
        blocks.setInBlocks(true);
        give(&blocks);
        give(&whole);
        QVERIFY(blocks.vertexData().isEmpty());
        QVERIFY(blocksOf(blocks).size() > 4);
        QVERIFY(whole.blocks().isEmpty());
        QVERIFY(triangles(blocksOf(blocks)) == triangles({&whole}));

        // Dragged, bending it sharply so corners part, it stays the same
        // surface, and only the blocks it touches are written.
        for (int step = 0; step < 4; ++step) {
            QVector<QByteArray> before;
            for (const auto *each : blocksOf(blocks))
                before << each->vertexData();
            mesh.vertices[1000] += QVector3D(0.01f, 0.02f, 0) * float(step + 1);
            blocks.setMesh(QVariant::fromValue(mesh));
            whole.setMesh(QVariant::fromValue(mesh));
            QVERIFY(triangles(blocksOf(blocks)) == triangles({&whole}));
            if (step == 0)
                continue; // The first makes the surface that is followed.
            int written = 0;
            for (qsizetype b = 0; b < before.size(); ++b)
                written += blocksOf(blocks)[b]->vertexData() != before[b];
            QVERIFY2(written >= 1 && written <= 4, qPrintable(QString::number(written)));
        }
        // A smaller mesh is drawn whole again.
        blocks.setMesh(QVariant::fromValue(makePrimitive("cube")));
        QVERIFY(blocks.blocks().isEmpty());
        QVERIFY(!blocks.vertexData().isEmpty());
    }

    void aDraggedSurfaceIsTheOneMadeAnew() {
        // Followed through many drags, each surface is the one triangulate()
        // makes of the same mesh, triangle for triangle.
        PolyMesh ball = subdivided(makePrimitive("cube"), 4);
        // A bend sharp enough that corners part and join as things move.
        PolyMesh block = subdivided(makePrimitive("cylinder"), 1);
        for (const PolyMesh &start : {ball, block, makePrimitive("cylinder")}) {
            for (Shading shading : {Shading::Auto, Shading::Flat, Shading::Smooth}) {
                PolyMesh mesh = start;
                LiveSurface live;
                QVERIFY(!live.update(mesh, shading));
                bool parted = false;
                quint32 seed = 7;
                const auto next = [&](int below) {
                    seed = seed * 1664525u + 1013904223u;
                    return int((seed >> 8) % quint32(below));
                };
                for (int step = 0; step < 60; ++step) {
                    const qsizetype before = live.drawn().positions.size();
                    for (int k = 0; k < 1 + step % 3; ++k)
                        mesh.vertices[next(int(mesh.vertices.size()))] += QVector3D(next(9) - 4, next(9) - 4, next(9) - 4) * 0.05f;
                    QVERIFY(live.update(mesh, shading));
                    parted |= live.drawn().positions.size() != before;
                    const Mesh &a = live.drawn(), b = triangulate(mesh, shading);
                    QCOMPARE(a.faceOf, b.faceOf);
                    for (qsizetype i = 0; i < b.indices.size(); ++i) {
                        QCOMPARE(a.positions[a.indices[i]], b.positions[b.indices[i]]);
                        const QVector3D apart = a.normals[a.indices[i]] - b.normals[b.indices[i]];
                        QVERIFY2(apart.length() < 3e-5f, qPrintable(QString("step %1, off by %2").arg(step).arg(apart.length())));
                    }
                }
                if (shading == Shading::Auto)
                    QVERIFY(parted);
            }
        }
    }

    void aTexturedSurfaceFollowsADragToo() {
        // With coordinates of its own, parted along every fourth face's
        // border as a seam parts them.
        const PolyMesh start = subdivided(makePrimitive("cube"), 3);
        QVector<QVector2D> uvs;
        QVector<QVector<QVector2D>> byFace;
        for (int f = 0; f < start.faces.size(); ++f) {
            QVector<QVector2D> face;
            for (int v : start.faces.at(f)) {
                const QVector3D &p = start.vertices[v];
                face << QVector2D(p.x() + p.z() * 0.3f + (f % 4 == 0 ? 3 : 0), p.y() - p.z() * 0.6f);
            }
            uvs += face;
            byFace << face;
        }
        PolyMesh mesh = start;
        LiveSurface live;
        QVERIFY(!live.update(mesh, Shading::Auto, uvs));
        for (int step = 0; step < 40; ++step) {
            mesh.vertices[step * 37 % mesh.vertices.size()] += QVector3D(0.02f, -0.01f, 0.03f) * float(step % 3 - 1);
            QVERIFY(live.update(mesh, Shading::Auto, uvs));
            const Mesh &a = live.drawn(), b = triangulate(mesh, Shading::Auto, byFace);
            QCOMPARE(a.faceOf, b.faceOf);
            QCOMPARE(a.tangents.size(), a.positions.size());
            for (qsizetype i = 0; i < b.indices.size(); ++i) {
                const quint32 x = a.indices[i], y = b.indices[i];
                QCOMPARE(a.positions[x], b.positions[y]);
                QCOMPARE(a.texcoords[x], b.texcoords[y]);
                QVERIFY((a.normals[x] - b.normals[y]).length() < 1e-4f);
                QVERIFY2((a.tangents[x] - b.tangents[y]).length() < 1e-2f, qPrintable(QString("step %1 index %2").arg(step).arg(i)));
                QVERIFY((a.binormals[x] - b.binormals[y]).length() < 1e-2f);
            }
        }
        // Other coordinates are not gone on from.
        uvs[0] += QVector2D(1, 0);
        QVERIFY(!live.update(mesh, Shading::Auto, uvs));
    }

    void theDrawnSurfaceFollowsADrag_data() {
        QTest::addColumn<bool>("textured");
        QTest::newRow("plain") << false;
        QTest::newRow("textured") << true;
    }
    void theDrawnSurfaceFollowsADrag() {
        QFETCH(bool, textured);
        // What reaches the graphics card, patched, says the same as one
        // built from nothing.
        PolyMesh mesh = subdivided(makePrimitive("cube"), 4);
        QVERIFY(mesh.faces.size() >= 1000);
        const QVariantMap texture{{"image", "builtin:checker"}, {"size", 0.5}, {"rotation", 30}};
        if (textured) {
            Attribute uv{"uv", AttributeOn::Corner, AttributeType::Vector2, {}};
            for (const Face face : std::as_const(mesh.faces))
                for (int v : face)
                    uv.values << mesh.vertices[v].x() + mesh.vertices[v].z() << mesh.vertices[v].y();
            mesh.attributes << uv;
        }
        MeshGeometry followed;
        if (textured)
            followed.setTexture(texture);
        followed.setMesh(QVariant::fromValue(mesh));
        const int floats = textured ? 14 : 6;
        const auto corners = [floats](const MeshGeometry &geometry) {
            const QByteArray points = geometry.vertexData(), order = geometry.indexData();
            const auto *p = reinterpret_cast<const float *>(points.constData());
            const auto *index = reinterpret_cast<const quint32 *>(order.constData());
            QVector<QVector3D> out;
            for (qsizetype i = 0; i < order.size() / 4; ++i)
                for (int k = 0; k < floats; k += k == 6 ? 2 : 3)
                    out << QVector3D(p[index[i] * floats + k], p[index[i] * floats + k + 1], k == 6 ? 0 : p[index[i] * floats + k + 2]);
            return out;
        };
        for (int step = 0; step < 20; ++step) {
            mesh.vertices[step * 7] += QVector3D(0.1f, 0.2f, -0.1f);
            followed.setMesh(QVariant::fromValue(mesh));
            MeshGeometry fresh;
            if (textured)
                fresh.setTexture(texture);
            fresh.setMesh(QVariant::fromValue(mesh));
            const QVector<QVector3D> a = corners(followed), b = corners(fresh);
            QCOMPARE(a.size(), b.size());
            for (qsizetype i = 0; i < a.size(); ++i)
                QVERIFY((a[i] - b[i]).length() < 1e-2f);
        }
        // Another shape altogether, then back to following.
        followed.setMesh(QVariant::fromValue(makePrimitive("cube")));
        QCOMPARE(corners(followed).size(), 36 * (textured ? 5 : 2));
    }

    void aFewElementsAreFoundAsAllAre() {
        // Small selections are looked up around their vertices and large ones
        // by walking the mesh; both ways give the same.
        const PolyMesh mesh = subdivided(makePrimitive("cube"), 4);
        const QVector<MeshEdge> edges = meshEdges(mesh);
        for (int few : {1, 9, 60}) {
            QSet<int> vertices;
            for (int f = 0; f < few / 4 + 1; ++f)
                for (int v : mesh.faces.at(f))
                    vertices.insert(v);
            QSet<int> faces;
            QSet<MeshEdge> within;
            for (int f = 0; f < mesh.faces.size(); ++f) {
                const Face face = mesh.faces.at(f);
                if (std::all_of(face.begin(), face.end(), [&](int v) { return vertices.contains(v); }))
                    faces.insert(f);
            }
            for (const MeshEdge &edge : edges)
                if (vertices.contains(edge.a) && vertices.contains(edge.b))
                    within.insert(edge);
            QCOMPARE(facesWithin(mesh, vertices), faces);
            QCOMPARE(edgesWithin(mesh, vertices), within);
            QVERIFY(facesWithin(mesh, within).contains(faces));
        }
    }

    // The window.

    void tabEntersAndLeavesEditMode() {
        WindowUnderTest w;
        QVERIFY(w.load());
        QCOMPARE(w.status(), QString("Object mode"));
        // With nothing selected, Tab does nothing.
        QTest::keyClick(w.window, Qt::Key_Tab);
        QVERIFY(!w.backend.editing());
        w.backend.add("cube");
        QTest::keyClick(w.window, Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        QCOMPARE(w.status(), QString("Edit mode: vertices"));
        QVERIFY(w.item("editInfo")->isVisible());
        QTest::keyClick(w.window, Qt::Key_2);
        QCOMPARE(w.backend.elementMode(), QString("edge"));
        QCOMPARE(w.status(), QString("Edit mode: edges"));
        QTest::keyClick(w.window, Qt::Key_3);
        QCOMPARE(w.backend.elementMode(), QString("face"));
        QTest::keyClick(w.window, Qt::Key_1);
        QCOMPARE(w.backend.elementMode(), QString("vertex"));
        // The views moved to Alt, which works in both modes.
        OrbitCamera *orbit = w.orbit();
        QTest::keyClick(w.window, Qt::Key_7, Qt::AltModifier);
        QCOMPARE(orbit->pitch(), -90.0);
        QTest::keyClick(w.window, Qt::Key_1, Qt::AltModifier);
        QCOMPARE(orbit->pitch(), 0.0);
        QTest::keyClick(w.window, Qt::Key_Tab);
        QVERIFY(!w.backend.editing());
        QVERIFY(!w.item("editInfo")->isVisible());
        // In object mode the plain digits are the views again.
        QTest::keyClick(w.window, Qt::Key_7);
        QCOMPARE(orbit->pitch(), -90.0);
        QCOMPARE(w.backend.elementMode(), QString("vertex"));
        QTest::keyClick(w.window, Qt::Key_3, Qt::AltModifier);
        QCOMPARE(orbit->yaw(), 90.0);
        QVERIFY(w.clean());
    }

    void linkedCopiesAreMadeAndPartedFromTheWindow() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube");
        QVERIFY(!w.item("sharing")->isVisible());
        QTest::keyClick(w.window, Qt::Key_D, Qt::AltModifier);
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(w.backend.meshUsers(cube), 2);
        QTRY_VERIFY(w.item("sharing")->isVisible());
        QCOMPARE(w.item("sharingText")->property("text").toString(), QString("Shares its shape and material with 1 other."));
        // Above what it is about.
        QVERIFY(w.item("sharing")->mapToScene({}).y() < w.item("colorField")->mapToScene({}).y());
        QTest::keyClick(w.window, Qt::Key_U, Qt::AltModifier);
        QCOMPARE(w.backend.meshUsers(cube), 1);
        QTRY_VERIFY(!w.item("sharing")->isVisible());
        w.backend.undo();
        QTRY_VERIFY(w.item("sharing")->isVisible());
        QVERIFY(QMetaObject::invokeMethod(w.item("makeOwn"), "clicked"));
        QCOMPARE(w.backend.meshUsers(cube), 1);
        QVERIFY(w.clean());
    }

    void editKeysSelectDeleteAndUndo() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube");
        w.backend.add("sphere");
        w.backend.select(cube);
        QTest::keyClick(w.window, Qt::Key_Tab);
        QTest::keyClick(w.window, Qt::Key_3);
        QTest::keyClick(w.window, Qt::Key_A);
        QCOMPARE(w.backend.editCounts().value("selectedFaces").toInt(), 6);
        QCOMPARE(w.item("editSelectedFaces")->property("text").toString(), QString("6 of 6"));
        QTest::keyClick(w.window, Qt::Key_A, Qt::AltModifier);
        QVERIFY(!w.backend.hasElements());
        QTest::keyClick(w.window, Qt::Key_A);
        // Escape clears the elements, not the object.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QVERIFY(!w.backend.hasElements());
        QCOMPARE(w.backend.selectedId(), cube);
        QVERIFY(w.backend.editing());

        // Subdivide with W, then delete one face with X: two steps, each
        // undone in turn, all without leaving edit mode.
        QTest::keyClick(w.window, Qt::Key_A);
        QTest::keyClick(w.window, Qt::Key_W);
        QCOMPARE(w.backend.editObject()->mesh.faces.size(), 24);
        w.backend.selectElement(0);
        QTest::keyClick(w.window, Qt::Key_X);
        QCOMPARE(w.backend.editObject()->mesh.faces.size(), 23);
        QCOMPARE(w.backend.count(), 2); // The object stays.
        w.backend.selectElement(0);
        QTest::keyClick(w.window, Qt::Key_Delete);
        QTest::keyClick(w.window, Qt::Key_Backspace); // Nothing left selected.
        QCOMPARE(w.backend.editObject()->mesh.faces.size(), 22);
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.editObject()->mesh.faces.size(), 23);
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.editObject()->mesh.faces.size(), 6);
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(w.backend.editObject()->mesh.faces.size(), 24);
        QVERIFY(w.backend.editing());

        // Object keys are off in edit mode: no add menu, no duplicate.
        QTest::keyClick(w.window, Qt::Key_Space);
        QTest::keyClick(w.window, Qt::Key_D, Qt::ShiftModifier);
        QTest::qWait(100);
        QVERIFY(!w.popup("addMenu")->property("visible").toBool());
        QCOMPARE(w.backend.count(), 2);

        // Down walks the list, and leaves edit mode.
        QTest::keyClick(w.window, Qt::Key_Down);
        QVERIFY(!w.backend.editing());
        QVERIFY(w.backend.selectedId() != cube);
        // Back in object mode, Escape clears the object selection again.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(w.backend.selectedId(), -1);
        QVERIFY(w.clean());
    }

    void extrudeFromTheKeyboard() {
        WindowUnderTest w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTest::keyClick(w.window, Qt::Key_Tab);
        QTest::keyClick(w.window, Qt::Key_3);
        const PolyMesh before = w.backend.editObject()->mesh;
        w.backend.selectElement(topFace(before));
        const QPoint top = w.at({0, 1, 0});
        QTest::mouseMove(w.window, top);
        QTest::keyClick(w.window, Qt::Key_E);
        QCOMPARE(w.tool()->mode(), QString("grab"));
        QCOMPARE(w.tool()->axis(), QString("normal"));
        QVERIFY(w.item("statusHint")->isVisible());
        QVERIFY(w.item("statusHint")->property("text").toString().startsWith("Moving along the normal"));
        QTest::mouseMove(w.window, top + QPoint(0, -50));
        QVERIFY(w.backend.editObject()->mesh.vertices.last().y() > 0.6f);
        // Escape takes it all back, and the edit keys come back.
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(w.tool()->mode(), QString(""));
        QVERIFY(w.backend.editObject()->mesh == before);
        QVERIFY(w.backend.hasElements());
        // So does Ctrl+Z, leaving edit mode on and the history as it was.
        QTest::keyClick(w.window, Qt::Key_E);
        QTest::mouseMove(w.window, top + QPoint(0, -50));
        QVERIFY(!(w.backend.editObject()->mesh == before));
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.tool()->mode(), QString(""));
        QVERIFY(w.backend.editing());
        QVERIFY(w.backend.editObject()->mesh == before);
        QVERIFY(w.backend.hasElements());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.canUndo());

        QTest::keyClick(w.window, Qt::Key_E);
        QTest::mouseMove(w.window, top + QPoint(0, -50));
        // X locks to X instead of deleting mid-move.
        QTest::keyClick(w.window, Qt::Key_X);
        QCOMPARE(w.tool()->axis(), QString("x"));
        QTest::keyClick(w.window, Qt::Key_X);
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(w.backend.editObject()->mesh.faces.size(), 10);
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.backend.editObject()->mesh == before);
        QCOMPARE(w.backend.selectedId(), cube);
        QVERIFY(w.clean());
    }

    void clickingPicksElements() {
        WindowUnderTest w;
        QVERIFY(w.load());
        w.backend.add("cube", {0, 0.5f, 0});
        const int other = w.backend.add("cube", {3, 0.5f, 0});
        const int cube = w.backend.objects().first().id;
        w.backend.select(cube);
        QTest::keyClick(w.window, Qt::Key_Tab);
        QTest::keyClick(w.window, Qt::Key_3);
        // A click on the top face picks it; Shift+click on the front one
        // adds it; a click on the other object picks nothing of it.
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({0, 1, 0}));
        QCOMPARE(w.backend.elements().faces.size(), 1);
        QCOMPARE(faceNormal(w.backend.editObject()->mesh, *w.backend.elements().faces.cbegin()), QVector3D(0, 1, 0));
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ShiftModifier, w.at({0.1f, 0.5f, 0.5f}));
        QCOMPARE(w.backend.elements().faces.size(), 2);
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ShiftModifier, w.at({3, 1, 0}));
        QCOMPARE(w.backend.elements().faces.size(), 2);
        QCOMPARE(w.backend.selectedId(), cube);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({3, 1, 0}));
        QVERIFY(!w.backend.hasElements());
        QVERIFY(w.backend.editing());
        QCOMPARE(w.backend.selectedId(), cube);
        Q_UNUSED(other);

        // G on the selection, a click confirms; right click cancels.
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({0, 1, 0}));
        const PolyMesh before = w.backend.editObject()->mesh;
        const QPoint start = w.at({0, 1, 0});
        QTest::mouseMove(w.window, start);
        QTest::keyClick(w.window, Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(40, 0));
        QTest::mouseClick(w.window, Qt::RightButton, {}, start + QPoint(40, 0));
        QVERIFY(w.backend.editObject()->mesh == before);
        QTest::mouseMove(w.window, start);
        QTest::keyClick(w.window, Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(40, 0));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, start + QPoint(40, 0));
        QVERIFY(w.backend.editObject()->mesh != before);
        QVERIFY(w.clean());
    }

    void helpListsTheEditKeys() {
        WindowUnderTest w;
        QVERIFY(w.load());
        QObject *help = w.popup("help");
        QTest::keyClick(w.window, '?');
        QTRY_VERIFY(help->property("opened").toBool());
        const QVariantList groups = help->property("groups").toList();
        QStringList titles;
        for (const QVariant &group : groups)
            titles << group.toMap().value("title").toString();
        QVERIFY(titles.contains("Edit mode"));
        QTest::keyClick(w.window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());
        QVERIFY(w.clean());
    }

    // A curve in the window: its points and handles under the mouse, and its
    // keys.
    void textIsTypedInTheWindow() {
        WindowUnderTest w;
        QVERIFY(w.load());
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(w.popup("addMenu")->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_T);
        QTRY_COMPARE(w.backend.count(), 1);
        const auto text = [&] { return w.backend.storedObjects()[0].mesh.text; };
        QVERIFY(text());
        // It stands on the ground.
        QCOMPARE(w.backend.storedObjects()[0].position.y(), 0.0f);
        // It is there to be typed over, and shows what is typed at once.
        QQuickItem *words = w.item("textWords");
        QTRY_VERIFY(words->hasActiveFocus());
        for (char letter : QByteArray("Hi"))
            QTest::keyClick(w.window, letter);
        QCOMPARE(text()->string, QString("Hi"));
        QTest::keyClick(w.window, Qt::Key_Return);
        QTest::keyClick(w.window, 'x');
        QCOMPARE(text()->string, QString("Hi\nx"));
        QTest::keyClick(w.window, Qt::Key_Return, Qt::ControlModifier);
        QVERIFY(!words->hasActiveFocus());
        // All of it one step.
        w.backend.undo();
        QCOMPARE(text()->string, QString("Text"));
        w.backend.redo();
        QCOMPARE(text()->string, QString("Hi\nx"));

        // Tab goes to the words, as there are no points to edit, and Escape
        // takes the typing back.
        QTest::keyClick(w.window, Qt::Key_Tab);
        QTRY_VERIFY(words->hasActiveFocus());
        QVERIFY(!w.backend.editing());
        QTest::keyClick(w.window, 'q');
        QCOMPARE(text()->string, QString("q"));
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(text()->string, QString("Hi\nx"));
        QCOMPARE(words->property("text").toString(), QString("Hi\nx"));
        // With nothing typed the last words stay.
        QTest::keyClick(w.window, Qt::Key_Tab);
        QTRY_VERIFY(words->hasActiveFocus());
        QTest::keyClick(w.window, Qt::Key_Backspace);
        QTest::keyClick(w.window, Qt::Key_Return, Qt::ControlModifier);
        QCOMPARE(text()->string, QString("Hi\nx"));

        const int id = w.backend.selectedId();
        QVERIFY(w.backend.setTextValue(id, "bold", true));
        QVERIFY(text()->bold);
        QVERIFY(!w.backend.setTextValue(id, "size", -1));
        QCOMPARE(text()->size, 1.0f);
        QVERIFY(w.backend.setTextValue(id, "font", "No Such Font Anywhere"));
        QTRY_VERIFY(w.item("textFontMissing")->isVisible());

        // A mesh of it has corners to edit.
        QVERIFY(w.backend.textToMesh(id));
        QVERIFY(!text());
        QTest::keyClick(w.window, Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        w.backend.undo();
        QVERIFY(text());
    }

    // A blend's softness, of all of it and of each part, in the panel.
    void aBlendIsSoftenedInTheWindow() {
        WindowUnderTest w;
        QVERIFY(w.load());
        QJsonArray results;
        QString why;
        int at = -1;
        const QJsonArray parts{QJsonObject{{"name", "body"}, {"ball", 0.5}},
                               QJsonObject{{"name", "neck"}, {"from", QJsonArray{0, 0, 0}}, {"to", QJsonArray{0, 1, 0}}, {"radius", 0.15}, {"soft", 0.2}},
                               QJsonObject{{"name", "heart"}, {"ball", 0.1}}};
        QVERIFY2(applyOps(w.backend, {QJsonObject{{"op", "blend"}, {"name", "Bird"}, {"soft", 0.1}, {"detail", 0.05}, {"parts", parts}}}, &results, &why, &at), qPrintable(why));
        const int id = w.backend.objects()[0].id;
        w.backend.select(id);
        const auto now = [&] { return w.backend.storedObjects()[0].mesh.blend; };
        QTRY_VERIFY(w.item("blendSection")->isVisible());
        QCOMPARE(w.item("blendPart_1")->property("text").toString(), QString("neck"));
        QCOMPARE(w.item("blendPart_2")->property("text").toString(), QString("heart (can't be seen)"));
        QCOMPARE(w.item("blendSoft_1")->property("text").toString(), QString("0.200"));
        const auto type = [&](const QString &field, const char *text) {
            QQuickItem *item = w.item(field);
            item->forceActiveFocus();
            QMetaObject::invokeMethod(item, "selectAll");
            for (const char *letter = text; *letter; ++letter)
                QTest::keyClick(w.window, *letter);
            QTest::keyClick(w.window, Qt::Key_Return);
        };
        type("blendSoft_1", "0.05");
        QCOMPARE(now()->parts[1].soft, 0.05);
        type("blend_soft", "0.12");
        QCOMPARE(now()->soft, 0.12);
        type("blend_detail", "0.08");
        QCOMPARE(now()->detail, 0.08);
        // One that can't be made changes nothing, and the field says what is.
        type("blend_detail", "0.0001");
        QCOMPARE(now()->detail, 0.08);
        QTRY_COMPARE(w.item("blend_detail")->property("text").toString(), QString("0.080"));
        w.backend.undo();
        QCOMPARE(now()->detail, 0.05);
        QVERIFY(w.backend.blendToMesh(id));
        QTRY_VERIFY(!w.item("blendSection")->isVisible());
        w.backend.undo();
        QVERIFY(now());
        if (const QString out = qEnvironmentVariable("OMABLEND_SHOT"); !out.isEmpty())
            w.window->grabWindow().save(out);
        QVERIFY(w.clean());
    }

    void edgesAreMarkedWithTheKeys() {
        WindowUnderTest w;
        QVERIFY(w.load());
        w.backend.addMesh(makePrimitive("cube"));
        const PolyMesh before = w.backend.storedObjects()[0].mesh;
        QTest::keyClick(w.window, Qt::Key_Tab);
        QTRY_VERIFY(w.backend.editing());
        QTest::keyClick(w.window, Qt::Key_2);
        w.backend.selectElement(0);
        w.backend.selectElement(5, true);
        const auto marked = [&](const char *name) {
            for (const Attribute &one : w.backend.storedObjects()[0].mesh.attributes)
                if (one.name == name)
                    return int(one.values.count(1));
            return 0;
        };
        QTest::keyClick(w.window, Qt::Key_M, Qt::ShiftModifier);
        QCOMPARE(marked("sharp"), 2);
        QCOMPARE(marked("seam"), 0);
        QTest::keyClick(w.window, Qt::Key_M);
        QCOMPARE(marked("sharp"), 2);
        QCOMPARE(marked("seam"), 2);
        if (const QString out = qEnvironmentVariable("OMABLEND_SHOT"); !out.isEmpty()) {
            w.backend.clearElements();
            QTest::qWait(300);
            w.window->grabWindow().save(out);
        }
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QTest::keyClick(w.window, Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.storedObjects()[0].mesh, before);
        QVERIFY(w.clean());
    }

    void aCurveIsBentWithTheMouse() {
        WindowUnderTest w;
        QVERIFY(w.load());
        // From the menu, on a key of its own.
        QTest::keyClick(w.window, Qt::Key_Space);
        QTRY_VERIFY(w.popup("addMenu")->property("opened").toBool());
        QTest::keyClick(w.window, Qt::Key_C);
        QTRY_COMPARE(w.backend.count(), 1);
        QTRY_VERIFY(!w.popup("addMenu")->property("visible").toBool());
        const int id = w.backend.selectedId();
        const auto curve = [&]() -> const Curve & { return *w.backend.storedObjects()[0].mesh.curve; };
        const auto placed = [&](int control) {
            return w.at(objectTransform(w.backend.storedObjects()[0]).map(curveControls(curve())[control]));
        };
        const auto chosen = [&] { return w.backend.elements().vertices; };
        const auto drag = [&](const QPoint &from, const QPoint &by) {
            QTest::mousePress(w.window, Qt::LeftButton, {}, from);
            QTest::mouseMove(w.window, from + by / 2);
            QTest::mouseMove(w.window, from + by);
            QTest::mouseRelease(w.window, Qt::LeftButton, {}, from + by);
        };
        // Whether one step back is this.
        const auto stepFrom = [&](const Curve &old) {
            w.backend.undo();
            const bool same = curve() == old;
            w.backend.redo();
            return same;
        };
        QTest::keyClick(w.window, '.'); // Near enough to hit the handles.
        QTest::keyClick(w.window, Qt::Key_Tab);
        QCOMPARE(w.status(), QString("Edit mode: curve"));
        QVERIFY(w.item("curveSection")->isVisible());
        QVERIFY(!w.item("editInfo")->isVisible());

        // A point is dragged in one go, as one step.
        const Curve start = curve();
        const QPoint from = placed(3), by(24, -30);
        const QVector3D was = curve().points[1].at;
        drag(from, by);
        QCOMPARE(chosen(), QSet<int>{3});
        QVERIFY(curve().points[1].at != was);
        QVERIFY((placed(3) - from - by).manhattanLength() <= 2);
        QCOMPARE(w.tool()->mode(), QString());
        QVERIFY(stepFrom(start));
        // Its handles are on show now, and go the same way.
        const Curve second = curve();
        const QPoint handle = placed(3 + OutPart);
        drag(handle, {10, 25});
        QCOMPARE(chosen(), QSet<int>{3 + OutPart});
        QCOMPARE(curve().points[1].handles, CurvePoint::Free);
        QVERIFY((placed(3 + OutPart) - handle - QPoint(10, 25)).manhattanLength() <= 2);
        QVERIFY(stepFrom(second));
        const Curve third = curve();
        // Escape puts it back, and it stays there with the button held.
        QTest::mousePress(w.window, Qt::LeftButton, {}, placed(0));
        QTest::mouseMove(w.window, placed(0) + QPoint(20, 20));
        QVERIFY(!(curve() == third));
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(curve(), third);
        QTest::mouseMove(w.window, placed(0) + QPoint(40, 20));
        QCOMPARE(curve(), third);
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, placed(0) + QPoint(40, 20));
        QCOMPARE(curve(), third);
        // A click is no drag, and one on nothing chooses nothing.
        QTest::mouseClick(w.window, Qt::LeftButton, {}, placed(6));
        QCOMPARE(chosen(), QSet<int>{6});
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ShiftModifier, placed(3));
        QCOMPARE(chosen(), (QSet<int>{3, 6}));
        QCOMPARE(curve(), third);
        // Two of them together.
        const QPoint other = placed(6);
        drag(placed(3), {0, 20});
        QCOMPARE(chosen(), (QSet<int>{3, 6}));
        QVERIFY((placed(6) - other - QPoint(0, 20)).manhattanLength() <= 3);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, placed(6));
        QCOMPARE(chosen(), QSet<int>{6}); // The one clicked, of the two.
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.item("viewport")->mapToScene({20, 20}).toPoint());
        QVERIFY(chosen().isEmpty());

        // Ctrl+click: on the path, and past its end.
        const CurvePath path = curvePath(curve());
        const QPoint on = w.at(objectTransform(w.backend.storedObjects()[0]).map(path.places[6]));
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ControlModifier, on);
        QCOMPARE(curve().points.size(), 5);
        QCOMPARE(chosen(), QSet<int>{3});
        QVERIFY((placed(3) - on).manhattanLength() <= 4);
        const QPoint past = placed(12) + QPoint(40, 40);
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ControlModifier, past);
        QCOMPARE(curve().points.size(), 6);
        QVERIFY((placed(15) - past).manhattanLength() <= 3);

        // E draws the end further, and Escape takes the point away again.
        QTest::mouseMove(w.window, past);
        QTest::keyClick(w.window, Qt::Key_E);
        QCOMPARE(w.tool()->mode(), QString("grab"));
        QTest::mouseMove(w.window, past + QPoint(20, -40));
        QCOMPARE(curve().points.size(), 7);
        QTest::keyClick(w.window, Qt::Key_Escape);
        QCOMPARE(curve().points.size(), 6);
        QCOMPARE(chosen(), QSet<int>{15});

        // How thick and how turned, typed.
        QTest::keyClick(w.window, Qt::Key_S, Qt::AltModifier);
        QCOMPARE(w.tool()->mode(), QString("size"));
        QTest::keyClick(w.window, Qt::Key_3);
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(curve().points[5].size, 3.0f);
        QTest::keyClick(w.window, Qt::Key_T, Qt::ControlModifier);
        QTest::keyClick(w.window, Qt::Key_4);
        QTest::keyClick(w.window, Qt::Key_5);
        QTest::keyClick(w.window, Qt::Key_Return);
        QCOMPARE(curve().points[5].tilt, 45.0f);
        QTest::keyClick(w.window, Qt::Key_V);
        QCOMPARE(curve().points[5].handles, CurvePoint::Corner);
        QTest::keyClick(w.window, Qt::Key_C);
        QVERIFY(curve().closed);
        QTest::keyClick(w.window, Qt::Key_E); // It has no end to extend.
        QCOMPARE(w.tool()->mode(), QString());
        QTRY_VERIFY(w.item("statusNotice")->property("text").toString().contains("open curve"));
        QTest::keyClick(w.window, Qt::Key_X);
        QCOMPARE(curve().points.size(), 5);
        // A mesh's own keys do nothing to it.
        const PolyMesh mesh = w.backend.storedObjects()[0].mesh;
        for (Qt::Key key : {Qt::Key_1, Qt::Key_2, Qt::Key_3, Qt::Key_I, Qt::Key_M, Qt::Key_U})
            QTest::keyClick(w.window, key);
        QCOMPARE(w.backend.storedObjects()[0].mesh, mesh);
        QTest::keyClick(w.window, Qt::Key_Tab);
        QVERIFY(!w.backend.editing());
        QCOMPARE(w.backend.selectedId(), id);
        QVERIFY(w.backend.storedObjects()[0].mesh.curve != nullptr);
        QVERIFY(w.clean());
    }
};

QTEST_MAIN(EditTests)
#include "edit_tests.moc"
