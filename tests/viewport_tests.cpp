// The viewport: its camera, picking and transform math tested directly, and
// Viewport.qml in a window with the real Theme and Backend, driven with QTest
// mouse and key events, failing on any QML warning.
//
// Tests run on Qt Quick's software renderer, where Qt Quick 3D draws nothing
// (and says so on stderr), as it does on CI, which has no GPU. So nothing
// here depends on pixels or on View3D.pick(): what the viewport computes is
// computed in C++ (OrbitCamera, TransformTool, picking.h), and the window's
// part is only to hand it the pointer.

#include <QFile>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuick3DObject>
#include <QQuickItem>
#include <QQuickView>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWheelEvent>
#include <QtMath>
#include <qfloat16.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

#include "backend.h"
#include "orbitcamera.h"
#include "picking.h"
#include "qmltypes.h"
#include "theme.h"
#include "transformtool.h"
#include "viewportgeometry.h"
#include "meshgeometry.h"
#include "materialparts.h"
#include "meshshape.h"
#include "studioprobe.h"

namespace {

bool near(const QVector3D &a, const QVector3D &b, float tolerance = 1e-3f) { return (a - b).length() <= tolerance; }
bool near(const QPointF &a, const QPointF &b, double tolerance = 0.01) { return QLineF(a, b).length() <= tolerance; }
QString str(const QVector3D &v) { return QString("(%1, %2, %3)").arg(v.x()).arg(v.y()).arg(v.z()); }

#define COMPARE_VECTOR(actual, expected)                                                                               \
    QVERIFY2(near((actual), (expected)), qPrintable(QString("%1, expected %2").arg(str(actual), str(expected))))

QVector3D position(const Backend &backend, int id) { return backend.get(id).value("position").value<QVector3D>(); }
QVector3D rotation(const Backend &backend, int id) { return backend.get(id).value("rotation").value<QVector3D>(); }
QVector3D scale(const Backend &backend, int id) { return backend.get(id).value("scale").value<QVector3D>(); }

// Viewport.qml in an 800 by 600 window, with the real Theme and Backend.
struct Window {
    QTemporaryDir dir;
    Theme theme{dir.path()};
    Backend backend;
    QQuickView view;
    QStringList warnings;
    QQuickItem *root = nullptr;
    OrbitCamera *orbit = nullptr;
    TransformTool *tool = nullptr;

    bool load() {
        QObject::connect(view.engine(), &QQmlEngine::warnings, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        view.rootContext()->setContextProperty("theme", &theme);
        view.rootContext()->setContextProperty("backend", &backend);
        view.setResizeMode(QQuickView::SizeRootObjectToView);
        view.resize(800, 600);
        view.setSource(QUrl("qrc:/Viewport.qml"));
        if (view.status() != QQuickView::Ready)
            return false;
        view.show();
        view.requestActivate();
        if (!QTest::qWaitForWindowActive(&view))
            return false;
        root = view.rootObject();
        orbit = root->findChild<OrbitCamera *>("orbit");
        tool = root->findChild<TransformTool *>("tool");
        return orbit && tool && orbit->viewWidth() == 800 && orbit->viewHeight() == 600;
    }

    QPoint at(const QVector3D &point) const { return orbit->project(point).toPoint(); }
    QVector3D dropPoint() const {
        QVariant point;
        QMetaObject::invokeMethod(root, "dropPoint", Q_RETURN_ARG(QVariant, point));
        return point.value<QVector3D>();
    }
    void wheel(const QPoint &at, int angle) {
        QWheelEvent event(at, view.mapToGlobal(at), {}, {0, angle}, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&view, &event);
    }
};

} // namespace

class ViewportTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { registerQmlTypes(); }

    // A piece for each material some face wears, which stay as an object is
    // dragged: making them anew for every step of it would be slow.
    void anObjectsMaterialsAreDrawnInPieces() {
        Window w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube");
        const int plain = w.backend.add("sphere");
        QVERIFY(w.backend.paint(cube, "Lid", [](MaterialPart &part) { part.color = QColor("#ff0000"); }, {4}));
        QTest::qWait(50);
        auto *objects = w.root->findChild<QObject *>("meshObjects");
        QVERIFY(objects);
        const auto pieces = [&](int row) {
            QQuick3DObject *object = nullptr;
            QMetaObject::invokeMethod(objects, "objectAt", Q_RETURN_ARG(QQuick3DObject *, object), Q_ARG(int, row));
            QVector<QPair<QObject *, qsizetype>> found;
            for (MeshGeometry *geometry : object->findChildren<MeshGeometry *>())
                if (geometry->part() >= 0)
                    found << qMakePair(geometry, geometry->indexData().size() / 12);
            std::sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
            return found;
        };
        const auto before = pieces(0);
        QCOMPARE(before.size(), 2);
        QCOMPARE(before[0].second, 2);
        QCOMPARE(before[1].second, 10);
        QVERIFY(pieces(1).isEmpty());
        w.backend.previewTransform(cube, {1, 2, 3}, {}, {1, 1, 1});
        w.backend.previewTransform(cube, {1.5f, 2, 3}, {0, 20, 0}, {1, 1, 1});
        w.backend.setTransform(plain, {3, 2, 3}, {}, {1, 1, 1});
        QTest::qWait(50);
        QCOMPARE(pieces(0), before);
        QVERIFY2(w.warnings.isEmpty(), qPrintable(w.warnings.join('\n')));
    }

    // The camera.

    void theFirstViewLooksAtTheOriginFromAbove() {
        OrbitCamera camera;
        QVERIFY(camera.pitch() < -10 && camera.pitch() > -60);
        QVERIFY(camera.position().y() > 1);
        // The origin is near the middle of the view.
        bool ok = false;
        const QPointF origin = camera.project({0, 0, 0}, &ok);
        QVERIFY(ok);
        QVERIFY(QLineF(origin, QPointF(400, 300)).length() < 150);
    }

    void theRayThroughAPixelProjectsBackOntoIt() {
        OrbitCamera camera;
        camera.setViewWidth(1000);
        camera.setViewHeight(500);
        for (const QPointF pixel : {QPointF(500, 250), QPointF(0, 0), QPointF(1000, 500), QPointF(123, 456)}) {
            const Ray ray = camera.ray(pixel);
            QVERIFY(qFuzzyCompare(ray.direction.length(), 1.0f));
            COMPARE_VECTOR(ray.origin, camera.position());
            QVERIFY(near(camera.project(ray.origin + ray.direction * 7), pixel));
        }
        // The middle of the view looks straight at the target.
        COMPARE_VECTOR(camera.ray({500, 250}).direction, camera.forward());
        // A point behind the camera isn't in view.
        bool ok = true;
        camera.project(camera.position() - camera.forward(), &ok);
        QVERIFY(!ok);
    }

    void theFieldOfViewIsVertical() {
        // PerspectiveCamera's default orientation: the top edge of the view
        // is half the field of view above the middle, whatever the width.
        OrbitCamera camera;
        camera.setViewWidth(1600);
        const Ray top = camera.ray({800, 0});
        const double angle = qRadiansToDegrees(std::acos(QVector3D::dotProduct(top.direction, camera.forward())));
        QVERIFY(qAbs(angle - camera.fieldOfView() / 2) < 0.01);
    }

    void orbitingStopsAtThePoles() {
        OrbitCamera camera;
        camera.orbit(0, 10000);
        QCOMPARE(camera.pitch(), -90.0);
        camera.orbit(0, -10000);
        QCOMPARE(camera.pitch(), 90.0);
        // Yaw goes round and round without growing.
        camera.orbit(100000, 0);
        QVERIFY(qAbs(camera.yaw()) <= 180);
        // The target stays put, at the same distance.
        COMPARE_VECTOR(camera.target(), QVector3D(0, 0.5f, 0));
        QVERIFY(qFuzzyCompare(float((camera.position() - camera.target()).length()), float(camera.distance())));
    }

    void zoomingNeverReachesTheTarget() {
        OrbitCamera camera;
        const double before = camera.distance();
        camera.zoom(1);
        QVERIFY(camera.distance() < before);
        camera.zoom(1000);
        QCOMPARE(camera.distance(), OrbitCamera::minDistance);
        camera.zoom(-1000);
        QCOMPARE(camera.distance(), OrbitCamera::maxDistance);
    }

    void panningKeepsThePointUnderThePointer() {
        OrbitCamera camera;
        const QPointF from(400, 300), to(460, 260);
        const QVector3D target = camera.target();
        const QPointF before = camera.project(target);
        QVERIFY(near(before, from));
        camera.pan(to.x() - from.x(), to.y() - from.y());
        // The old target moved with the pointer.
        QVERIFY(near(camera.project(target), to, 0.5));
    }

    void namedViewsLookAlongTheAxes() {
        OrbitCamera camera;
        camera.view("front");
        COMPARE_VECTOR(camera.forward(), QVector3D(0, 0, -1));
        camera.view("right");
        COMPARE_VECTOR(camera.forward(), QVector3D(-1, 0, 0));
        camera.view("top");
        COMPARE_VECTOR(camera.forward(), QVector3D(0, -1, 0));
        // From the top, X points right and -Z up, as in Blender.
        COMPARE_VECTOR(camera.right(), QVector3D(1, 0, 0));
        COMPARE_VECTOR(camera.up(), QVector3D(0, 0, -1));
        camera.reset();
        QCOMPARE(camera.pitch(), -25.0);
    }

    void framingFitsTheSphereInView() {
        OrbitCamera camera;
        camera.frame({3, 1, -2}, 2);
        COMPARE_VECTOR(camera.target(), QVector3D(3, 1, -2));
        // The sphere's edge, every way, is inside the view.
        for (const QVector3D &edge : {camera.right(), camera.up(), -camera.right(), -camera.up()}) {
            const QPointF p = camera.project(camera.target() + edge * 2);
            QVERIFY(p.x() > 0 && p.x() < 800 && p.y() > 0 && p.y() < 600);
        }
    }

    void theGroundUnderAPixel() {
        OrbitCamera camera;
        const QPointF pixel(300, 450);
        const QVector3D ground = camera.groundPoint(pixel);
        QVERIFY(qAbs(ground.y()) < 1e-4f);
        QVERIFY(near(camera.project(ground), pixel, 0.05));
        // Above the horizon the ray never meets the ground: the answer is
        // still on the ground, not far away, in the direction looked.
        const QVector3D sky = camera.groundPoint({400, 0});
        QCOMPARE(sky.y(), 0.0f);
        QVERIFY(QVector3D(sky.x(), 0, sky.z()).length() <= 1.5f * float(camera.distance()) + 0.01f);
        QVERIFY(QVector3D::dotProduct(sky, camera.forward()) > 0);
        // Looking straight down, the ground is right below.
        camera.view("top");
        COMPARE_VECTOR(camera.groundPoint({400, 300}), QVector3D(0, 0, 0));
    }

    // Picking.

    void raysPickTheNearestObject() {
        QVector<SceneObject> objects(2);
        objects[0].id = 1, objects[0].kind = "cube", objects[0].position = {0, 0.5f, 0};
        objects[0].mesh = makePrimitive("cube");
        objects[1].id = 2, objects[1].kind = "sphere", objects[1].position = {0, 0.5f, -3};
        objects[1].mesh = makePrimitive("sphere");
        const Ray ray{{0, 0.5f, 10}, {0, 0, -1}};
        QCOMPARE(pickObject(objects, ray), 1);
        QCOMPARE(rayHitsMesh(ray, makeMesh("cube"), objectTransform(objects[0])), 9.5f);
        // With the cube out of the way, the sphere behind it is hit.
        objects[0].position = {2, 0.5f, 0};
        QCOMPARE(pickObject(objects, ray), 2);
        QCOMPARE(pickObject(objects, Ray{{0, 5, 10}, {0, 0, -1}}), -1);
        QCOMPARE(pickObject({}, ray), -1);
    }

    void pickingFollowsTheObjectsTransform() {
        SceneObject plane;
        plane.id = 7, plane.kind = "plane", plane.position = {0, 0, 0};
        plane.mesh = makePrimitive("plane");
        // A plane lying flat is hit from above and from below.
        QCOMPARE(pickObject({plane}, Ray{{0.2f, 3, 0.2f}, {0, -1, 0}}), 7);
        QCOMPARE(pickObject({plane}, Ray{{0.2f, -3, 0.2f}, {0, 1, 0}}), 7);
        // Edge on, it's nothing at all.
        QCOMPARE(pickObject({plane}, Ray{{-5, 0.01f, 0}, {1, 0, 0}}), -1);
        // Stood up by a quarter turn about X and stretched, it is hit where
        // it now stands.
        plane.rotation = {90, 0, 0};
        plane.scale = {4, 1, 4};
        QCOMPARE(pickObject({plane}, Ray{{1.8f, 1.8f, 5}, {0, 0, -1}}), 7);
        QCOMPARE(pickObject({plane}, Ray{{2.2f, 0, 5}, {0, 0, -1}}), -1);
        // Squashed to nothing, it can't be hit.
        plane.scale = {0, 0, 0};
        QCOMPARE(pickObject({plane}, Ray{{0, 0, 5}, {0, 0, -1}}), -1);
    }

    void aTorusHasAHole() {
        SceneObject torus;
        torus.id = 3, torus.kind = "torus";
        torus.mesh = makePrimitive("torus");
        QCOMPARE(pickObject({torus}, Ray{{0, 5, 0}, {0, -1, 0}}), -1);
        QCOMPARE(pickObject({torus}, Ray{{0.38f, 5, 0}, {0, -1, 0}}), 3);
    }

    void pickingUsesTheObjectsOwnMesh() {
        // A cube whose top was pulled up is hit where its top now is, and
        // one with no faces left is never hit.
        SceneObject cube;
        cube.id = 4, cube.kind = "cube", cube.mesh = makePrimitive("cube");
        const Ray down{{0, 5, 0}, {0, -1, 0}};
        QCOMPARE(rayHitsMesh(down, triangulate(cube.mesh), objectTransform(cube)), 4.5f);
        for (QVector3D &vertex : cube.mesh.vertices)
            if (vertex.y() > 0)
                vertex.setY(2);
        QCOMPARE(rayHitsMesh(down, triangulate(cube.mesh), objectTransform(cube)), 3.0f);
        QCOMPARE(pickObject({cube}, Ray{{0, 1.5f, 5}, {0, 0, -1}}), 4);
        cube.mesh = {};
        QCOMPARE(pickObject({cube}, down), -1);
    }

    void hiddenObjectsAreNeverPicked() {
        QVector<SceneObject> objects(2);
        objects[0].id = 1, objects[0].kind = "cube", objects[0].position = {0, 0.5f, 0};
        objects[0].mesh = makePrimitive("cube");
        objects[1].id = 2, objects[1].kind = "sphere", objects[1].position = {0, 0.5f, -3};
        objects[1].mesh = makePrimitive("sphere");
        const Ray ray{{0, 0.5f, 10}, {0, 0, -1}};
        // The hidden cube neither is picked nor hides the sphere behind it.
        objects[0].visible = false;
        QCOMPARE(pickObject(objects, ray), 2);
        objects[1].visible = false;
        QCOMPARE(pickObject(objects, ray), -1);
    }

    void aBoxTakesWhatItTouches() {
        OrbitCamera camera;
        camera.view("front");
        QVector<SceneObject> objects(3);
        for (int i = 0; i < 3; ++i) {
            objects[i].id = i + 1, objects[i].kind = "cube", objects[i].mesh = makePrimitive("cube");
            objects[i].position = {float(i - 1) * 3, 0.5f, 0};
        }
        auto box = [&](const QVector3D &a, const QVector3D &b) { return QRectF(camera.project(a), camera.project(b)); };

        // Around the middle cube alone, whichever way the box was dragged.
        QCOMPARE(objectsInRect(objects, camera, box({-1, 1.5f, 0}, {1, -0.5f, 0})), QList<int>{2});
        QCOMPARE(objectsInRect(objects, camera, box({1, -0.5f, 0}, {-1, 1.5f, 0})), QList<int>{2});
        // Touching is enough: a box over only a corner of the left cube and
        // across the middle cube's left edge, with none of its corners in.
        QCOMPARE(objectsInRect(objects, camera, box({-2.4f, 1.2f, 0}, {-1.2f, 0.9f, 0})), QList<int>{1});
        QCOMPARE(objectsInRect(objects, camera, box({-0.7f, 0.6f, 0}, {-0.3f, 0.4f, 0})), QList<int>{2});
        // A box well inside a large object's face takes it, by the face
        // behind its middle.
        objects[1].scale = {2, 2, 2};
        QCOMPARE(objectsInRect(objects, camera, box({-0.1f, 0.6f, 0}, {0.1f, 0.4f, 0})), QList<int>{2});
        objects[1].scale = {1, 1, 1};
        // A box over all of them takes all, in list order.
        QCOMPARE(objectsInRect(objects, camera, box({-5, 2, 0}, {5, -1, 0})), (QList<int>{1, 2, 3}));
        // Hidden objects and empty meshes are never taken.
        objects[0].visible = false;
        objects[2].mesh = {};
        QCOMPARE(objectsInRect(objects, camera, box({-5, 2, 0}, {5, -1, 0})), QList<int>{2});
        // Nor what is behind the camera, though it projects into the box.
        objects[0].visible = true;
        objects[0].mesh = makePrimitive("cube");
        objects[0].position = camera.position() - camera.forward() * 3;
        QCOMPARE(objectsInRect(objects, camera, QRectF(0, 0, 800, 600)), QList<int>{2});
        // An empty box takes nothing.
        QCOMPARE(objectsInRect(objects, camera, QRectF(camera.project({0, 0.5f, 0}), camera.project({0, 0.5f, 0}))), QList<int>());
    }

    void theModifiersCopiesArePickedFramedAndBoxed() {
        // An array puts a copy of the cube 3 units over, where the cube
        // itself isn't: a ray, a box, and framing all find the copy, as it
        // is drawn there.
        QVector<SceneObject> objects(1);
        objects[0].id = 4, objects[0].kind = "cube", objects[0].mesh = makePrimitive("cube");
        objects[0].scale = {0.5f, 1, 1};
        Modifier array;
        array.type = Modifier::Array;
        array.offset = {3, 0, 0};
        objects[0].modifiers = {array};
        const Ray atCopy{{3, 0, 10}, {0, 0, -1}};
        QCOMPARE(pickObject(objects, atCopy), 4);
        QCOMPARE(pickObject(objects, Ray{{1.5f, 0, 10}, {0, 0, -1}}), -1);
        OrbitCamera camera;
        camera.view("front");
        const QRectF aroundCopy(camera.project({2.8f, 0.2f, 0}), camera.project({3.2f, -0.2f, 0}));
        QCOMPARE(objectsInRect(objects, camera, aroundCopy), QList<int>{4});
        // Without the array, nothing is there.
        objects[0].modifiers[0].enabled = false;
        QCOMPARE(pickObject(objects, atCopy), -1);
        QCOMPARE(objectsInRect(objects, camera, aroundCopy), QList<int>());
        objects[0].modifiers[0].enabled = true;
        // The bounding sphere takes in both: its middle halfway.
        const auto [center, radius] = boundingSphere(objects[0]);
        QVERIFY(near(center, QVector3D(1.5f, 0, 0)));
        QVERIFY(radius > 1.6f);

        // Through the window's tool: Home and framing the selection.
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int cube = backend.add("cube", {0, 0.5f, 0});
        backend.addModifier(cube, "array");
        backend.setArrayOffset(cube, 0, {6, 0, 0});
        tool.frameSelected();
        COMPARE_VECTOR(camera.target(), QVector3D(3, 0.5f, 0));
        backend.select(-1);
        tool.frameAll();
        COMPARE_VECTOR(camera.target(), QVector3D(3, 0.5f, 0));
        const QPointF copy = camera.project({6.5f, 0.5f, 0});
        QVERIFY(copy.x() > 0 && copy.x() < 800);
    }

    void aSubdividedObjectIsPickedAndFramedAsDrawn() {
        // Subdivision rounds the cube inward: a ray through the cube's
        // corner region, near its edge, hits the cube but passes the
        // rounded shape by, and framing takes the smaller bounds.
        QVector<SceneObject> objects(1);
        objects[0].id = 7, objects[0].kind = "cube", objects[0].mesh = makePrimitive("cube");
        const Ray nearCorner{{0.45f, 0.45f, 10}, {0, 0, -1}};
        const Ray throughMiddle{{0.1f, 0.1f, 10}, {0, 0, -1}};
        QCOMPARE(pickObject(objects, nearCorner), 7);
        const auto [cubeCenter, cubeRadius] = boundingSphere(objects[0]);
        Modifier smooth;
        smooth.type = Modifier::Subdivision;
        smooth.levels = 2;
        objects[0].modifiers = {smooth};
        QCOMPARE(pickObject(objects, nearCorner), -1);
        QCOMPARE(pickObject(objects, throughMiddle), 7);
        OrbitCamera camera;
        camera.view("front");
        const QRectF aroundCorner(camera.project({0.42f, 0.48f, 0}), camera.project({0.48f, 0.42f, 0}));
        QCOMPARE(objectsInRect(objects, camera, aroundCorner), QList<int>());
        const auto [center, radius] = boundingSphere(objects[0]);
        QVERIFY(near(center, cubeCenter));
        QVERIFY2(radius < cubeRadius * 0.75f, qPrintable(QString("%1 of %2").arg(radius).arg(cubeRadius)));
        // Through the window's tool, framing the rounded cube comes in
        // closer than framing the cube.
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int cube = backend.add("cube", {0, 0.5f, 0});
        tool.frameSelected();
        const float cubeDistance = camera.distance();
        backend.addModifier(cube, "subdivision");
        backend.setSubdivisionLevels(cube, 0, 2);
        tool.frameSelected();
        COMPARE_VECTOR(camera.target(), QVector3D(0, 0.5f, 0));
        QVERIFY2(camera.distance() < cubeDistance * 0.75f, qPrintable(QString("%1 of %2").arg(camera.distance()).arg(cubeDistance)));
    }

    // Transforms, without a window.

    void grabbingMovesInTheViewPlane() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);

        QVERIFY(!tool.begin("grab", {400, 300}));
        const int id = backend.add("cube", {0, 0.5f, 0});
        const QPointF center = camera.project({0, 0.5f, 0});
        QVERIFY(tool.begin("grab", center));
        QCOMPARE(tool.mode(), "grab");
        COMPARE_VECTOR(tool.origin(), QVector3D(0, 0.5f, 0));

        // The object follows the pointer across the screen, staying at the
        // same depth.
        const QPointF to = center + QPointF(80, -40);
        tool.move(to);
        const QVector3D moved = position(backend, id);
        QVERIFY(near(camera.project(moved), to, 0.05));
        QVERIFY(qAbs(QVector3D::dotProduct(moved - QVector3D(0, 0.5f, 0), camera.forward())) < 1e-4f);

        // Locked to X, only X changes, and the object lands where the X
        // axis passes closest under the pointer.
        tool.toggleAxis("x");
        QCOMPARE(tool.axis(), "x");
        const QVector3D onX = position(backend, id);
        QVERIFY(onX.x() > 0.3f);
        QCOMPARE(onX.y(), 0.5f);
        QCOMPARE(onX.z(), 0.0f);
        // Y, too, and pressing it again unlocks.
        tool.toggleAxis("y");
        QCOMPARE(position(backend, id).x(), 0.0f);
        QVERIFY(position(backend, id).y() > 0.5f);
        tool.toggleAxis("y");
        QCOMPARE(tool.axis(), "");
        COMPARE_VECTOR(position(backend, id), moved);

        // Snapping moves in quarter units.
        tool.toggleAxis("x");
        tool.move(to, true);
        const float x = position(backend, id).x();
        QCOMPARE(x, std::round(onX.x() * 4) / 4);

        tool.confirm();
        QCOMPARE(tool.mode(), "");
        QCOMPARE(tool.axis(), "");
        QCOMPARE(position(backend, id).x(), x);
    }

    void grabbingAlongTheLineOfSightStillMoves() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        camera.view("front");
        const int id = backend.add("cube", {0, 0.5f, 0});
        QVERIFY(tool.begin("grab", {400, 300}));
        tool.toggleAxis("z");
        tool.move({400, 250});
        const QVector3D moved = position(backend, id);
        // Pointer up brings it nearer, and nothing turns to NaN.
        QVERIFY(moved.z() > 0.1f);
        QCOMPARE(moved.x(), 0.0f);
        QCOMPARE(moved.y(), 0.5f);
    }

    void rotatingTurnsAsThePointerCircles() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("cone", {0, 0.5f, 0});
        const QPointF center = camera.project({0, 0.5f, 0});

        QVERIFY(tool.begin("rotate", center + QPointF(100, 0)));
        tool.toggleAxis("y");
        // A quarter turn counterclockwise on screen, seen from above, is a
        // quarter turn counterclockwise about Y.
        tool.move(center + QPointF(70, -70));
        tool.move(center + QPointF(0, -100));
        COMPARE_VECTOR(rotation(backend, id), QVector3D(0, 90, 0));
        // And on round, through the half turn and back to the start: a whole
        // turn, not nothing.
        tool.move(center + QPointF(-100, 0));
        tool.move(center + QPointF(0, 100));
        tool.move(center + QPointF(100, 1));
        QVERIFY(qAbs(rotation(backend, id).y()) < 1);
        // Snapping turns in steps of 15 degrees.
        tool.move(center + QPointF(100, -20), true);
        COMPARE_VECTOR(rotation(backend, id), QVector3D(0, 15, 0));
        tool.cancel();
        COMPARE_VECTOR(rotation(backend, id), QVector3D(0, 0, 0));

        // Unlocked, it turns about the line of sight, keeping its center.
        QVERIFY(tool.begin("rotate", center + QPointF(100, 0)));
        tool.move(center + QPointF(0, -100));
        const QQuaternion turned = QQuaternion::fromEulerAngles(rotation(backend, id));
        const QVector3D toViewer = (camera.position() - QVector3D(0, 0.5f, 0)).normalized();
        COMPARE_VECTOR(turned.rotatedVector(toViewer), toViewer);
        QVERIFY(qAbs(QVector3D::dotProduct(turned.rotatedVector(camera.right()), camera.up()) - 1) < 1e-3f);
        COMPARE_VECTOR(position(backend, id), QVector3D(0, 0.5f, 0));
    }

    void rotatingAboutXOrZKeepsOneAngle() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("cylinder", {0, 0.5f, 0});
        const QPointF center = camera.project({0, 0.5f, 0});
        QVERIFY(tool.begin("rotate", center + QPointF(100, 0)));
        tool.toggleAxis("x");
        tool.move(center + QPointF(0, 100), true);
        const QVector3D r = rotation(backend, id);
        QCOMPARE(r.y(), 0.0f);
        QCOMPARE(r.z(), 0.0f);
        QCOMPARE(qAbs(r.x()), 90.0f);
    }

    void scalingFollowsTheDistanceFromTheCenter() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("sphere", {0, 0.5f, 0});
        const QPointF center = camera.project({0, 0.5f, 0});

        QVERIFY(tool.begin("scale", center + QPointF(50, 0)));
        tool.move(center + QPointF(100, 0));
        COMPARE_VECTOR(scale(backend, id), QVector3D(2, 2, 2));
        tool.move(center + QPointF(103, 0), true);
        COMPARE_VECTOR(scale(backend, id), QVector3D(2.1f, 2.1f, 2.1f));
        tool.toggleAxis("y");
        COMPARE_VECTOR(scale(backend, id), QVector3D(1, 2.1f, 1));
        // Right on the center the object shrinks a long way, but never to
        // nothing.
        tool.move(center);
        QVERIFY(scale(backend, id).y() > 0.1f);
        tool.cancel();
        COMPARE_VECTOR(scale(backend, id), QVector3D(1, 1, 1));

        // Starting right on the center divides by nothing without care.
        QVERIFY(tool.begin("scale", center));
        tool.move(center + QPointF(30, 0));
        const QVector3D s = scale(backend, id);
        QVERIFY(std::isfinite(s.x()) && s.x() >= 1);
        tool.cancel();
    }

    void aTransformWithoutAPointerStartsAtTheFirstMove() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("cube", {0, 0.5f, 0});
        QVERIFY(tool.begin("grab", {}, false));
        tool.move({700, 100});
        COMPARE_VECTOR(position(backend, id), QVector3D(0, 0.5f, 0));
        tool.move({710, 100});
        QVERIFY(position(backend, id).x() > 0);
    }

    void switchingModeStartsOver() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("cube", {0, 0.5f, 0});
        const QPointF center = camera.project({0, 0.5f, 0});
        QVERIFY(tool.begin("grab", center + QPointF(40, 0)));
        tool.move(center + QPointF(140, 0));
        QVERIFY(tool.begin("scale", center + QPointF(140, 0)));
        QCOMPARE(tool.mode(), "scale");
        COMPARE_VECTOR(position(backend, id), QVector3D(0, 0.5f, 0));
        tool.cancel();
    }

    void theTransformEndsWhenItsObjectGoes() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int first = backend.add("cube", {0, 0.5f, 0});
        const int second = backend.add("cube", {3, 0.5f, 0});

        // Selecting another object puts the first back.
        QVERIFY(tool.begin("grab", {400, 300}));
        tool.move({500, 300});
        QVERIFY(position(backend, second) != QVector3D(3, 0.5f, 0));
        backend.select(first);
        QCOMPARE(tool.mode(), "");
        COMPARE_VECTOR(position(backend, second), QVector3D(3, 0.5f, 0));

        // Removing it just ends the transform.
        QVERIFY(tool.begin("grab", {400, 300}));
        backend.remove(first);
        QCOMPARE(tool.mode(), "");
    }

    void severalObjectsMoveTogether() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int left = backend.add("cube", {-1, 0.5f, 0});
        const int right = backend.add("sphere", {1, 0.5f, 2});
        const int other = backend.add("cone", {4, 0.5f, 0});
        backend.selectObjects({left, right});
        QCOMPARE(backend.selectedCount(), 2);

        // They move by the same amount, from the middle of their positions.
        const QPointF center = camera.project({0, 0.5f, 1});
        QVERIFY(tool.begin("grab", center));
        COMPARE_VECTOR(tool.origin(), QVector3D(0, 0.5f, 1));
        tool.move(center + QPointF(60, -20));
        const QVector3D delta = position(backend, left) - QVector3D(-1, 0.5f, 0);
        QVERIFY(delta.length() > 0.2f);
        COMPARE_VECTOR(position(backend, right) - QVector3D(1, 0.5f, 2), delta);
        COMPARE_VECTOR(position(backend, other), QVector3D(4, 0.5f, 0));
        tool.toggleAxis("x");
        QCOMPARE(position(backend, left).z(), 0.0f);
        QCOMPARE(position(backend, right).z(), 2.0f);
        tool.confirm();

        // One step for both: undo takes both back.
        QCOMPARE(backend.selectedIds(), (QList<int>{left, right}));
        backend.undo();
        COMPARE_VECTOR(position(backend, left), QVector3D(-1, 0.5f, 0));
        COMPARE_VECTOR(position(backend, right), QVector3D(1, 0.5f, 2));
        backend.undo();
        QCOMPARE(backend.count(), 2);

        // Cancelling puts both back exactly, with no step.
        backend.redo();
        backend.selectObjects({left, right});
        QVERIFY(tool.begin("grab", center));
        tool.move(center + QPointF(80, 30));
        tool.cancel();
        QCOMPARE(position(backend, left), QVector3D(-1, 0.5f, 0));
        QCOMPARE(position(backend, right), QVector3D(1, 0.5f, 2));
        backend.undo();
        QCOMPARE(backend.count(), 2);

        // Selecting something else mid-transform puts them back too.
        backend.redo();
        backend.selectObjects({left, right});
        QVERIFY(tool.begin("grab", center));
        tool.move(center + QPointF(80, 30));
        backend.toggleSelected(other);
        QCOMPARE(tool.mode(), "");
        QCOMPARE(position(backend, left), QVector3D(-1, 0.5f, 0));
        QCOMPARE(position(backend, right), QVector3D(1, 0.5f, 2));
    }

    void severalObjectsTurnAndScaleAboutTheirCentre() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int left = backend.add("cube", {-1, 0.5f, 0});
        const int right = backend.add("cube", {1, 0.5f, 0});
        backend.setTransform(right, {1, 0.5f, 0}, {0, 0, 30}, {1, 1, 1});
        backend.selectAll();
        const QPointF center = camera.project({0, 0.5f, 0});

        // A quarter turn about Y swings them round the centre between them,
        // and turns each the same.
        QVERIFY(tool.begin("rotate", center + QPointF(100, 0)));
        tool.toggleAxis("y");
        tool.move(center + QPointF(70, -70));
        tool.move(center + QPointF(0, -100));
        COMPARE_VECTOR(position(backend, left), QVector3D(0, 0.5f, 1));
        COMPARE_VECTOR(position(backend, right), QVector3D(0, 0.5f, -1));
        COMPARE_VECTOR(rotation(backend, left), QVector3D(0, 90, 0));
        COMPARE_VECTOR(rotation(backend, right), QVector3D(0, 90, 30));
        tool.cancel();
        QCOMPARE(position(backend, left), QVector3D(-1, 0.5f, 0));
        QCOMPARE(rotation(backend, right), QVector3D(0, 0, 30));

        // Twice the size, from the centre: each twice as far from it.
        QVERIFY(tool.begin("scale", center + QPointF(50, 0)));
        tool.move(center + QPointF(100, 0));
        COMPARE_VECTOR(position(backend, left), QVector3D(-2, 0.5f, 0));
        COMPARE_VECTOR(position(backend, right), QVector3D(2, 0.5f, 0));
        COMPARE_VECTOR(scale(backend, left), QVector3D(2, 2, 2));
        // Locked to Y, the centre and the objects lie along X, so only
        // their height grows.
        tool.toggleAxis("y");
        COMPARE_VECTOR(position(backend, left), QVector3D(-1, 0.5f, 0));
        COMPARE_VECTOR(scale(backend, right), QVector3D(1, 2, 1));
        tool.confirm();
        backend.undo();
        QCOMPARE(scale(backend, left), QVector3D(1, 1, 1));
        QCOMPARE(scale(backend, right), QVector3D(1, 1, 1));
        QCOMPARE(rotation(backend, right), QVector3D(0, 0, 30));

        // Begun and confirmed without moving, nothing changes by even a
        // rounding error, so there is no step: the scale undone above can
        // still be redone.
        backend.selectAll();
        QVERIFY(backend.canRedo());
        for (const char *mode : {"grab", "rotate", "scale"}) {
            QVERIFY(tool.begin(mode, center + QPointF(37, 23)));
            tool.move(center + QPointF(37, 23));
            tool.confirm();
        }
        QCOMPARE(position(backend, left), QVector3D(-1, 0.5f, 0));
        QCOMPARE(position(backend, right), QVector3D(1, 0.5f, 0));
        QCOMPARE(rotation(backend, right), QVector3D(0, 0, 30));
        QVERIFY(backend.canRedo());
    }

    void aSelectedParentAndChildAreEachTransformedOnce() {
        // G, R and S turn the whole selection about one centre, each object
        // placed by the tool itself. A selected child is placed with the
        // rest and not carried by its selected parent as well, so it moves
        // once; only what isn't selected is carried.
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int body = backend.add("cube", {-1, 0.5f, 0});
        const int arm = backend.add("cube", {1, 0.5f, 0});
        const int hand = backend.add("cube", {1, 1.5f, 0});
        backend.setParent({arm}, body);
        backend.setParent({hand}, arm);
        backend.selectObjects({body, arm});
        const QPointF center = camera.project({0, 0.5f, 0});

        QVERIFY(tool.begin("grab", center));
        tool.move(center + QPointF(60, -20));
        const QVector3D delta = position(backend, body) - QVector3D(-1, 0.5f, 0);
        QVERIFY(delta.length() > 0.2f);
        COMPARE_VECTOR(position(backend, arm) - QVector3D(1, 0.5f, 0), delta);
        COMPARE_VECTOR(position(backend, hand) - QVector3D(1, 1.5f, 0), delta);
        tool.cancel();
        QCOMPARE(position(backend, arm), QVector3D(1, 0.5f, 0));
        QCOMPARE(position(backend, hand), QVector3D(1, 1.5f, 0));

        // A quarter turn about Y: the child swings once round the centre,
        // as it would unlinked, and the hand goes round with it.
        QVERIFY(tool.begin("rotate", center + QPointF(100, 0)));
        tool.toggleAxis("y");
        tool.move(center + QPointF(70, -70));
        tool.move(center + QPointF(0, -100));
        COMPARE_VECTOR(position(backend, body), QVector3D(0, 0.5f, 1));
        COMPARE_VECTOR(position(backend, arm), QVector3D(0, 0.5f, -1));
        COMPARE_VECTOR(rotation(backend, arm), QVector3D(0, 90, 0));
        COMPARE_VECTOR(position(backend, hand), QVector3D(0, 1.5f, -1));
        COMPARE_VECTOR(rotation(backend, hand), QVector3D(0, 90, 0));
        // Switching to scale starts over from where they were, the hand too.
        QVERIFY(tool.begin("scale", center + QPointF(50, 0)));
        QCOMPARE(position(backend, hand), QVector3D(1, 1.5f, 0));
        QCOMPARE(rotation(backend, hand), QVector3D(0, 0, 0));

        // Twice the size: the child twice as far from the centre and twice
        // its size, not four times; the hand twice as far from the child.
        tool.move(center + QPointF(100, 0));
        COMPARE_VECTOR(position(backend, arm), QVector3D(2, 0.5f, 0));
        COMPARE_VECTOR(scale(backend, arm), QVector3D(2, 2, 2));
        COMPARE_VECTOR(position(backend, hand), QVector3D(2, 2.5f, 0));
        COMPARE_VECTOR(scale(backend, hand), QVector3D(2, 2, 2));
        tool.confirm();
        // One step for all three.
        backend.undo();
        QCOMPARE(position(backend, arm), QVector3D(1, 0.5f, 0));
        QCOMPARE(position(backend, hand), QVector3D(1, 1.5f, 0));
        QCOMPARE(scale(backend, hand), QVector3D(1, 1, 1));

        // Begun and confirmed without moving, the carried hand doesn't
        // change by a rounding error either, so there is no step.
        backend.selectObjects({body, arm});
        QVERIFY(backend.canRedo());
        for (const char *mode : {"grab", "rotate", "scale"}) {
            QVERIFY(tool.begin(mode, center + QPointF(37, 23)));
            tool.move(center + QPointF(37, 23));
            tool.confirm();
        }
        QCOMPARE(position(backend, hand), QVector3D(1, 1.5f, 0));
        QVERIFY(backend.canRedo());
    }

    // Home: the first view's angle, backed off until the scene fits, whatever
    // is selected, and without what is hidden.
    void homeShowsTheWholeScene() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const double first = camera.distance();
        const double yaw = camera.yaw();
        camera.orbit(120, 40);
        tool.frameAll();
        QCOMPARE(camera.yaw(), yaw);
        QCOMPARE(camera.distance(), first);

        const int nearCube = backend.add("cube", {0, 0.5f, 0});
        const int far = backend.add("cube", {30, 0.5f, 0});
        backend.select(nearCube);
        camera.orbit(120, 40);
        tool.frameAll();
        QCOMPARE(camera.yaw(), yaw);
        COMPARE_VECTOR(camera.target(), QVector3D(15, 0.5f, 0));
        QVERIFY(camera.distance() > first);
        const double wide = camera.distance();

        backend.setVisible(far, false);
        tool.frameAll();
        COMPARE_VECTOR(camera.target(), QVector3D(0, 0.5f, 0));
        QVERIFY(camera.distance() < wide);
    }

    void framingTheSelection() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        tool.frameSelected();
        COMPARE_VECTOR(camera.target(), QVector3D(0, 0.5f, 0));

        const int id = backend.add("sphere", {5, 0.5f, 5});
        backend.setTransform(id, {5, 0.5f, 5}, {}, {4, 4, 4});
        tool.frameSelected();
        COMPARE_VECTOR(camera.target(), QVector3D(5, 0.5f, 5));
        const double big = camera.distance();
        backend.add("sphere", {5, 0.5f, 5});
        tool.frameSelected();
        QVERIFY(camera.distance() < big);

        // With nothing selected, everything is framed.
        backend.add("cube", {-5, 0.5f, -5});
        backend.select(-1);
        tool.frameSelected();
        QVERIFY(near(camera.target(), QVector3D(0, 0.5f, 0), 1));
    }

    void framingSeveral() {
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int a = backend.add("cube", {-4, 0.5f, 0});
        const int b = backend.add("cube", {4, 0.5f, 0});
        const int far = backend.add("cube", {40, 0.5f, 40});
        backend.selectObjects({a, b});
        tool.frameSelected();
        COMPARE_VECTOR(camera.target(), QVector3D(0, 0.5f, 0));
        // Both are in view.
        for (const QVector3D &p : {QVector3D(-4.5f, 0.5f, 0), QVector3D(4.5f, 0.5f, 0)}) {
            const QPointF at = camera.project(p);
            QVERIFY(at.x() > 0 && at.x() < 800 && at.y() > 0 && at.y() < 600);
        }
        // With nothing selected, a hidden object isn't part of everything.
        backend.setVisible(far, false);
        backend.select(-1);
        tool.frameSelected();
        COMPARE_VECTOR(camera.target(), QVector3D(0, 0.5f, 0));
    }

    // The line drawings.

    void theSelectionBoxSurroundsThePrimitive() {
        SelectionBoxGeometry box;
        box.setMesh(QVariant::fromValue(makePrimitive("cube")));
        QCOMPARE(box.primitiveType(), QQuick3DGeometry::PrimitiveType::Lines);
        // Twelve edges.
        QCOMPARE(box.vertexData().size(), qsizetype(24 * 3 * sizeof(float)));
        QVERIFY(box.boundsMin().x() < -0.5f && box.boundsMax().y() > 0.5f);
        // As far outside in the scene whatever the object's scale, on every
        // side, and nearer on one smaller than a unit.
        const auto outside = [&](const QVector3D &scale) {
            box.setObjectScale(scale);
            return (box.boundsMax() - QVector3D(0.5f, 0.5f, 0.5f)) * scale;
        };
        QVERIFY(near(outside({1, 1, 1}), {0.04f, 0.04f, 0.04f}));
        QVERIFY(near(outside({10, 1, 0.1f}), {0.04f, 0.04f, 0.04f}));
        QVERIFY(near(outside({200, 1, 0.1f}), {0.6f, 0.6f, 0.6f}));
        QVERIFY(near(outside({0.1f, 0.05f, 0.1f}), {0.004f, 0.004f, 0.004f}, 1e-5f));
        QVERIFY(qIsFinite(outside({1, 0, 1}).y()) && qIsFinite(box.boundsMax().y()));
        GroundGridGeometry grid;
        QCOMPARE(grid.primitiveType(), QQuick3DGeometry::PrimitiveType::Lines);
        QVERIFY(!grid.vertexData().isEmpty());
    }

    // The real Viewport.qml.

    void loadsWithoutWarnings() {
        Window window;
        QVERIFY(window.load());
        // The software renderer can't draw Qt Quick 3D, and the viewport
        // says so for the window to show.
        QCOMPARE(window.root->property("canRender").toBool(), false);
        QCOMPARE(window.root->property("mode").toString(), "");
        QCOMPARE(window.root->property("axis").toString(), "");
        window.backend.add("torus", {0, 0.5f, 0});
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void clickingSelects() {
        Window window;
        QVERIFY(window.load());
        const int first = window.backend.add("cube", {0, 0.5f, 0});
        const int second = window.backend.add("sphere", {2, 0.5f, 0});
        QCOMPARE(window.backend.selectedId(), second);

        QTest::mouseClick(&window.view, Qt::LeftButton, {}, window.at({0, 0.5f, 0}));
        QCOMPARE(window.backend.selectedId(), first);
        QTest::mouseClick(&window.view, Qt::LeftButton, {}, window.at({2, 0.5f, 0}));
        QCOMPARE(window.backend.selectedId(), second);
        // A click on nothing clears the selection.
        QTest::mouseClick(&window.view, Qt::LeftButton, {}, QPoint(20, 20));
        QCOMPARE(window.backend.selectedId(), -1);
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void shiftClickAndBoxSelect() {
        Window window;
        QVERIFY(window.load());
        auto &backend = window.backend;
        window.orbit->view("front");
        const int first = backend.add("cube", {-2, 0.5f, 0});
        const int second = backend.add("sphere", {0, 0.5f, 0});
        const int third = backend.add("cone", {2, 0.5f, 0});

        // Shift+click adds an object, making it the active one, and takes
        // it out again; Shift+click on nothing changes nothing.
        QTest::mouseClick(&window.view, Qt::LeftButton, {}, window.at({-2, 0.5f, 0}));
        QTest::mouseClick(&window.view, Qt::LeftButton, Qt::ShiftModifier, window.at({2, 0.5f, 0}));
        QCOMPARE(backend.selectedIds(), (QList<int>{first, third}));
        QCOMPARE(backend.selectedId(), third);
        QTest::mouseClick(&window.view, Qt::LeftButton, Qt::ShiftModifier, QPoint(20, 20));
        QCOMPARE(backend.selectedIds(), (QList<int>{first, third}));
        QTest::mouseClick(&window.view, Qt::LeftButton, Qt::ShiftModifier, window.at({2, 0.5f, 0}));
        QCOMPARE(backend.selectedIds(), QList<int>{first});
        QCOMPARE(backend.selectedId(), first);

        // A drag on empty space draws a box and selects what it takes in.
        auto *box = window.root->findChild<QQuickItem *>("selectionBox");
        QVERIFY(box);
        const QPoint from = window.at({-0.9f, 1.6f, 0}) + QPoint(0, -20);
        const QPoint to = window.at({2.8f, -0.4f, 0}) + QPoint(0, 20);
        QTest::mousePress(&window.view, Qt::LeftButton, {}, from);
        QTest::mouseMove(&window.view, (from + to) / 2);
        QVERIFY(box->isVisible());
        // Mid-box, G starts nothing.
        QTest::keyClick(&window.view, Qt::Key_G);
        QCOMPARE(window.root->property("mode").toString(), "");
        QTest::mouseMove(&window.view, to);
        QTest::mouseRelease(&window.view, Qt::LeftButton, {}, to);
        QVERIFY(!box->isVisible());
        QCOMPARE(backend.selectedIds(), (QList<int>{second, third}));
        // With Shift it adds; the active object stays.
        QTest::mouseClick(&window.view, Qt::LeftButton, {}, window.at({0, 0.5f, 0}));
        const QPoint left = window.at({-2.9f, 1.6f, 0}) + QPoint(0, -20);
        const QPoint leftEnd = window.at({-1.1f, -0.4f, 0}) + QPoint(0, 20);
        QTest::mousePress(&window.view, Qt::LeftButton, Qt::ShiftModifier, left);
        QTest::mouseMove(&window.view, leftEnd);
        QTest::mouseRelease(&window.view, Qt::LeftButton, Qt::ShiftModifier, leftEnd);
        QCOMPARE(backend.selectedIds(), (QList<int>{first, second}));
        QCOMPARE(backend.selectedId(), second);

        // A drag that starts on an object selects it and draws no box.
        QTest::mousePress(&window.view, Qt::LeftButton, {}, window.at({2, 0.5f, 0}));
        QTest::mouseMove(&window.view, window.at({2, 0.5f, 0}) + QPoint(-200, 40));
        QVERIFY(!box->isVisible());
        QTest::mouseRelease(&window.view, Qt::LeftButton, {}, window.at({2, 0.5f, 0}) + QPoint(-200, 40));
        QCOMPARE(backend.selectedIds(), QList<int>{third});

        // A drag on empty space that takes in nothing clears, as a click does.
        QTest::mousePress(&window.view, Qt::LeftButton, {}, QPoint(10, 10));
        QTest::mouseMove(&window.view, QPoint(60, 40));
        QTest::mouseRelease(&window.view, Qt::LeftButton, {}, QPoint(60, 40));
        QCOMPARE(backend.selectedCount(), 0);

        // A hidden object is passed over by a click and a box alike.
        backend.setVisible(second, false);
        QTest::mouseClick(&window.view, Qt::LeftButton, {}, window.at({0, 0.5f, 0}));
        QCOMPARE(backend.selectedId(), -1);
        QTest::mousePress(&window.view, Qt::LeftButton, {}, from);
        QTest::mouseMove(&window.view, to);
        QTest::mouseRelease(&window.view, Qt::LeftButton, {}, to);
        QCOMPARE(backend.selectedIds(), QList<int>{third});
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void selectAllAndNoneFromTheKeyboard() {
        Window window;
        QVERIFY(window.load());
        auto &backend = window.backend;
        const int a = backend.add("cube", {-2, 0.5f, 0});
        const int b = backend.add("sphere", {0, 0.5f, 0});
        const int c = backend.add("cube", {2, 0.5f, 0});
        backend.setVisible(b, false);
        backend.select(c);
        // A selects every visible object, keeping the active one.
        QTest::keyClick(&window.view, Qt::Key_A);
        QCOMPARE(backend.selectedIds(), (QList<int>{a, c}));
        QCOMPARE(backend.selectedId(), c);
        // . frames them all.
        QTest::keyClick(&window.view, Qt::Key_Period);
        COMPARE_VECTOR(window.orbit->target(), QVector3D(0, 0.5f, 0));
        // Alt+A selects none.
        QTest::keyClick(&window.view, Qt::Key_A, Qt::AltModifier);
        QCOMPARE(backend.selectedCount(), 0);
        QCOMPARE(backend.selectedId(), -1);
        // In edit mode A is the mesh's: the object selection stays.
        backend.select(a);
        backend.setEditing(true);
        QTest::keyClick(&window.view, Qt::Key_A);
        QCOMPARE(backend.selectedIds(), QList<int>{a});
        QVERIFY(backend.hasElements());
        QTest::keyClick(&window.view, Qt::Key_A, Qt::AltModifier);
        QVERIFY(!backend.hasElements());
        QCOMPARE(backend.selectedIds(), QList<int>{a});
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void newObjectsLandUnderThePointer() {
        Window window;
        QVERIFY(window.load());
        // Not over the view: the ground under its middle. (The pointer an
        // earlier test left behind enters the new window.)
        QEvent leave(QEvent::Leave);
        QCoreApplication::sendEvent(&window.view, &leave);
        const QVector3D middle = window.orbit->groundPoint({400, 300});
        COMPARE_VECTOR(window.dropPoint(), QVector3D(middle.x(), 0.5f, middle.z()));
        // Over it: the ground under the pointer, raised half a unit.
        QTest::mouseMove(&window.view, QPoint(200, 500));
        const QVector3D under = window.orbit->groundPoint({200, 500});
        COMPARE_VECTOR(window.dropPoint(), QVector3D(under.x(), 0.5f, under.z()));
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void grabbingFromTheKeyboard() {
        Window window;
        QVERIFY(window.load());
        auto &backend = window.backend;
        const QPoint center = window.at({0, 0.5f, 0});

        // Nothing selected: G does nothing.
        QTest::mouseMove(&window.view, center);
        QTest::keyClick(&window.view, Qt::Key_G);
        QCOMPARE(window.root->property("mode").toString(), "");

        const int id = backend.add("cube", {0, 0.5f, 0});
        QTest::keyClick(&window.view, Qt::Key_G);
        QCOMPARE(window.root->property("mode").toString(), "grab");
        // The pointer moves the object with no button held.
        QTest::mouseMove(&window.view, center + QPoint(60, 0));
        QVERIFY(position(backend, id).x() > 0.2f);
        QTest::keyClick(&window.view, Qt::Key_X);
        QCOMPARE(window.root->property("axis").toString(), "x");
        QCOMPARE(position(backend, id).z(), 0.0f);
        QTest::keyClick(&window.view, Qt::Key_X);
        QCOMPARE(window.root->property("axis").toString(), "");
        QTest::keyClick(&window.view, Qt::Key_Z);
        QCOMPARE(window.root->property("axis").toString(), "z");
        // Return confirms.
        QTest::keyClick(&window.view, Qt::Key_Return);
        QCOMPARE(window.root->property("mode").toString(), "");
        const QVector3D placed = position(backend, id);
        QVERIFY(placed.z() != 0);

        // Escape cancels.
        QTest::keyClick(&window.view, Qt::Key_R);
        QCOMPARE(window.root->property("mode").toString(), "rotate");
        QTest::mouseMove(&window.view, center + QPoint(0, -80));
        QVERIFY(rotation(backend, id) != QVector3D());
        QTest::keyClick(&window.view, Qt::Key_Escape);
        QCOMPARE(window.root->property("mode").toString(), "");
        COMPARE_VECTOR(rotation(backend, id), QVector3D());
        COMPARE_VECTOR(position(backend, id), placed);

        // The numpad's Enter confirms too.
        QTest::keyClick(&window.view, Qt::Key_S);
        QTest::mouseMove(&window.view, center + QPoint(0, -79));
        QTest::mouseMove(&window.view, center + QPoint(0, -160));
        const QVector3D s = scale(backend, id);
        QVERIFY(s.x() > 1.5f);
        QTest::keyClick(&window.view, Qt::Key_Enter, Qt::KeypadModifier);
        QCOMPARE(window.root->property("mode").toString(), "");
        COMPARE_VECTOR(scale(backend, id), s);
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void clicksConfirmOrCancelATransform() {
        Window window;
        QVERIFY(window.load());
        const int id = window.backend.add("cube", {0, 0.5f, 0});
        const QPoint center = window.at({0, 0.5f, 0});
        QTest::mouseMove(&window.view, center);

        QTest::keyClick(&window.view, Qt::Key_G);
        QTest::mouseMove(&window.view, center + QPoint(50, 0));
        const QVector3D moved = position(window.backend, id);
        // A left click confirms, and doesn't pick what's under it.
        QTest::mouseClick(&window.view, Qt::LeftButton, {}, center + QPoint(50, 0));
        QCOMPARE(window.root->property("mode").toString(), "");
        COMPARE_VECTOR(position(window.backend, id), moved);
        QCOMPARE(window.backend.selectedId(), id);

        QTest::keyClick(&window.view, Qt::Key_G);
        QTest::mouseMove(&window.view, center + QPoint(150, 0));
        QVERIFY(!near(position(window.backend, id), moved));
        QTest::mouseClick(&window.view, Qt::RightButton, {}, center + QPoint(150, 0));
        QCOMPARE(window.root->property("mode").toString(), "");
        COMPARE_VECTOR(position(window.backend, id), moved);

        // Ctrl snaps the grab to the grid.
        QTest::mouseMove(&window.view, center);
        QTest::keyClick(&window.view, Qt::Key_G);
        QTest::keyClick(&window.view, Qt::Key_X);
        QTest::mouseMove(&window.view, center + QPoint(90, 3));
        QTest::mouseEvent(QTest::MouseMove, &window.view, Qt::NoButton, Qt::ControlModifier, center + QPoint(91, 3));
        const float dx = position(window.backend, id).x() - moved.x();
        QVERIFY(dx > 0.2f);
        QCOMPARE(std::round(dx * 4) / 4, dx);
        QTest::keyClick(&window.view, Qt::Key_Escape);
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void keysOffMeansNoTransform() {
        Window window;
        QVERIFY(window.load());
        const int id = window.backend.add("cube", {0, 0.5f, 0});
        QTest::mouseMove(&window.view, window.at({0, 0.5f, 0}));
        QTest::keyClick(&window.view, Qt::Key_G);
        QTest::mouseMove(&window.view, window.at({0, 0.5f, 0}) + QPoint(80, 0));
        // A dialog taking the keyboard puts the object back.
        window.root->setProperty("keysEnabled", false);
        QCOMPARE(window.root->property("mode").toString(), "");
        COMPARE_VECTOR(position(window.backend, id), QVector3D(0, 0.5f, 0));
        QTest::keyClick(&window.view, Qt::Key_G);
        QCOMPARE(window.root->property("mode").toString(), "");
        QTest::keyClick(&window.view, Qt::Key_7);
        QCOMPARE(window.orbit->pitch(), -25.0);
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void viewKeys() {
        Window window;
        QVERIFY(window.load());
        OrbitCamera *orbit = window.orbit;
        QTest::keyClick(&window.view, Qt::Key_7);
        QCOMPARE(orbit->pitch(), -90.0);
        QTest::keyClick(&window.view, Qt::Key_3);
        QCOMPARE(orbit->yaw(), 90.0);
        QTest::keyClick(&window.view, Qt::Key_1);
        QCOMPARE(orbit->yaw(), 0.0);
        QCOMPARE(orbit->pitch(), 0.0);
        // The numpad's digits too.
        QTest::keyClick(&window.view, Qt::Key_7, Qt::KeypadModifier);
        QCOMPARE(orbit->pitch(), -90.0);
        QTest::keyClick(&window.view, Qt::Key_3, Qt::KeypadModifier);
        QCOMPARE(orbit->yaw(), 90.0);
        QTest::keyClick(&window.view, Qt::Key_Home);
        QCOMPARE(orbit->pitch(), -25.0);
        QCOMPARE(orbit->yaw(), 35.0);

        window.backend.add("cube", {6, 0.5f, 6});
        QTest::keyClick(&window.view, Qt::Key_Period);
        COMPARE_VECTOR(orbit->target(), QVector3D(6, 0.5f, 6));
        QMetaObject::invokeMethod(window.root, "resetView");
        COMPARE_VECTOR(orbit->target(), QVector3D(0, 0.5f, 0));
        QMetaObject::invokeMethod(window.root, "frameSelected");
        COMPARE_VECTOR(orbit->target(), QVector3D(6, 0.5f, 6));

        // Mid-transform the view stays put.
        QTest::keyClick(&window.view, Qt::Key_G);
        QTest::keyClick(&window.view, Qt::Key_7);
        QCOMPARE(orbit->pitch(), -25.0);
        QTest::keyClick(&window.view, Qt::Key_Escape);
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    void mouseMovesTheCamera() {
        Window window;
        QVERIFY(window.load());
        OrbitCamera *orbit = window.orbit;
        const QPoint middle(400, 300);

        // Middle drag orbits.
        QTest::mousePress(&window.view, Qt::MiddleButton, {}, middle);
        QTest::mouseMove(&window.view, middle + QPoint(50, 20));
        QTest::mouseRelease(&window.view, Qt::MiddleButton, {}, middle + QPoint(50, 20));
        QCOMPARE(orbit->yaw(), 15.0);
        QCOMPARE(orbit->pitch(), -33.0);
        COMPARE_VECTOR(orbit->target(), QVector3D(0, 0.5f, 0));

        // Alt and left drag orbits too, without selecting.
        window.backend.add("cube", {0, 0.5f, 0});
        const int selected = window.backend.selectedId();
        QTest::mousePress(&window.view, Qt::LeftButton, Qt::AltModifier, QPoint(10, 10));
        QTest::mouseMove(&window.view, QPoint(60, 10));
        QTest::mouseRelease(&window.view, Qt::LeftButton, Qt::AltModifier, QPoint(60, 10));
        QCOMPARE(orbit->yaw(), -5.0);
        QCOMPARE(window.backend.selectedId(), selected);

        // With Shift, either pans.
        QTest::mousePress(&window.view, Qt::MiddleButton, Qt::ShiftModifier, middle);
        QTest::mouseMove(&window.view, middle + QPoint(40, 0));
        QTest::mouseRelease(&window.view, Qt::MiddleButton, Qt::ShiftModifier, middle + QPoint(40, 0));
        QVERIFY(!near(orbit->target(), QVector3D(0, 0.5f, 0)));
        const QVector3D panned = orbit->target();
        QTest::mousePress(&window.view, Qt::LeftButton, Qt::AltModifier | Qt::ShiftModifier, middle);
        QTest::mouseMove(&window.view, middle + QPoint(0, 40));
        QTest::mouseRelease(&window.view, Qt::LeftButton, Qt::AltModifier | Qt::ShiftModifier, middle + QPoint(0, 40));
        QVERIFY(!near(orbit->target(), panned));
        QCOMPARE(orbit->yaw(), -5.0);

        // The wheel zooms.
        const double distance = orbit->distance();
        window.wheel(middle, 120);
        QVERIFY(orbit->distance() < distance);
        window.wheel(middle, -240);
        QVERIFY(orbit->distance() > distance);
        QVERIFY2(window.warnings.isEmpty(), qPrintable(window.warnings.join('\n')));
    }

    // The material preview's light and the views' geometry, which tests
    // can check as data though nothing here can see them drawn.

    void theStudioLightsFromAbove() {
        StudioProbe probe;
        QCOMPARE(probe.size(), QSize(StudioProbe::width, StudioProbe::height));
        QCOMPARE(probe.format(), QQuick3DTextureData::RGBA32F);
        QCOMPARE(probe.textureData().size(), qsizetype(StudioProbe::width * StudioProbe::height * 4 * sizeof(float)));
        // The first row of the data is the image's bottom, as Qt Quick 3D
        // reads it: it looks straight down, and the last straight up.
        QVERIFY(StudioProbe::direction(0, 0).y() < -0.99f);
        QVERIFY(StudioProbe::direction(0, StudioProbe::height - 1).y() > 0.99f);
        QVERIFY(std::abs(StudioProbe::direction(17, 40).length() - 1) < 1e-5f);
        // Brighter above than below, grey rather than tinted away from the
        // key light, and nowhere black or out of range.
        const QVector3D up = StudioProbe::radiance({0, 1, 0}), down = StudioProbe::radiance({0, -1, 0});
        QVERIFY(up.x() > 2 * down.x());
        QVERIFY(std::abs(up.x() - up.z()) < 0.1f);
        const auto *pixels = reinterpret_cast<const float *>(probe.textureData().constData());
        float brightest = 0;
        for (int i = 0; i < StudioProbe::width * StudioProbe::height * 4; ++i) {
            QVERIFY(std::isfinite(pixels[i]) && pixels[i] > 0);
            brightest = std::max(brightest, pixels[i]);
        }
        // The key light stands out, as reflections of it need.
        QVERIFY(brightest > 4 * up.x());
    }

    // The studio as the window and the render use it: baked by
    // tools/bake-studio-probe.py into a KTX that Qt Quick 3D takes as it is.
    // Qt only skips its own prefiltering for a cube map with its baker's
    // key and at least five levels; the sharpest level must still be the
    // image radiance() defines, or the file is stale and needs baking again.
    void theBakedStudioIsTheStudio() {
        QFile file(":/studio.ktx");
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray data = file.readAll();
        QVERIFY(data.startsWith("\xABKTX 11\xBB\r\n\x1A\n"));
        quint32 header[13];
        std::memcpy(header, data.constData() + 12, sizeof header);
        const quint32 rgba16f = 0x881A, width = header[6], faces = header[10], levels = header[11];
        QCOMPARE(header[4], rgba16f);
        QCOMPARE(faces, 6u);
        QVERIFY(levels >= 5);
        const qsizetype keys = 64 + qsizetype(header[12]);
        QVERIFY(data.mid(64, header[12]).contains("QT_IBL_BAKER_VERSION"));
        quint32 faceBytes = 0;
        std::memcpy(&faceBytes, data.constData() + keys, 4);
        QCOMPARE(faceBytes, width * width * 8);
        QVERIFY(data.size() >= keys + 4 + 6 * qsizetype(faceBytes));
        const auto *level0 = reinterpret_cast<const qfloat16 *>(data.constData() + keys + 4);

        // A direction's texel, by OpenGL's cube map rules; Qt's baker
        // turns the panorama so that the image's x is the cube's -z and its
        // z the cube's -x.
        const auto texel = [&](const QVector3D &way) {
            const float x = -way.z(), y = way.y(), z = -way.x();
            const float ax = std::abs(x), ay = std::abs(y), az = std::abs(z);
            int face;
            float s, t, major;
            if (ax >= ay && ax >= az)
                face = x > 0 ? 0 : 1, s = x > 0 ? -z : z, t = -y, major = ax;
            else if (ay >= az)
                face = y > 0 ? 2 : 3, s = x, t = y > 0 ? z : -z, major = ay;
            else
                face = z > 0 ? 4 : 5, s = z > 0 ? x : -x, t = -y, major = az;
            const int i = std::min(int(width) - 1, int((s / major + 1) / 2 * width));
            const int j = std::min(int(width) - 1, int((t / major + 1) / 2 * width));
            const qfloat16 *p = level0 + (qsizetype(face) * width * width + qsizetype(j) * width + i) * 4;
            return QVector3D(float(p[0]), float(p[1]), float(p[2]));
        };
        // Directions all round; a texel is a few degrees wide, so where the
        // image changes sharply (the horizon, a light's rim) a few differ.
        QVector<float> errors;
        for (int a = 0; a < 72; ++a) {
            for (int b = 1; b < 36; ++b) {
                const float around = qDegreesToRadians(a * 5.0f + 2.5f), up = qDegreesToRadians(b * 5.0f - 90);
                const QVector3D way(std::cos(up) * std::sin(around), std::sin(up), std::cos(up) * std::cos(around));
                const QVector3D baked = texel(way), made = StudioProbe::radiance(way);
                float error = 0;
                for (int c = 0; c < 3; ++c)
                    error = std::max(error, std::abs(baked[c] - made[c]) / (0.05f + made[c]));
                errors << error;
            }
        }
        std::sort(errors.begin(), errors.end());
        QVERIFY2(errors[errors.size() / 2] < 0.02f, qPrintable(QString::number(errors[errors.size() / 2])));
        QVERIFY2(errors[errors.size() * 95 / 100] < 0.08f, qPrintable(QString::number(errors[errors.size() * 95 / 100])));
    }

    void theWireframeDrawsEveryEdgeOnce() {
        MeshWireGeometry wire;
        wire.setMesh(QVariant::fromValue(makePrimitive("cube")));
        QCOMPARE(wire.lineCount(), 12);
        QCOMPARE(wire.primitiveType(), QQuick3DGeometry::PrimitiveType::Lines);
        // A quad's sides only: no diagonal where it would be cut in two.
        wire.setMesh(QVariant::fromValue(makePrimitive("plane")));
        QCOMPARE(wire.lineCount(), 4);
    }

    // A rounded edge leaves the wide faces beside it flat: every corner of
    // one points straight out of it, while the edge itself still turns.
    void wideFacesStayFlatBesideARoundedEdge() {
        const PolyMesh cube = makePrimitive("cube");
        const QVector<MeshEdge> edges = meshEdges(cube);
        const ShapeResult rounded = bevelEdges(cube, QSet<MeshEdge>(edges.cbegin(), edges.cend()), 0.05f, 3);
        QVERIFY2(rounded.ok(), qPrintable(rounded.error));
        const QVector<QVector<QVector3D>> normals = cornerNormals(rounded.mesh, Shading::Auto);
        int wide = 0, turning = 0;
        for (int f = 0; f < rounded.mesh.faces.size(); ++f) {
            const QVector3D n = faceNormal(rounded.mesh, f);
            const bool flat = qMax(qMax(qAbs(n.x()), qAbs(n.y())), qAbs(n.z())) > 0.9999f;
            wide += flat;
            for (const QVector3D &corner : normals[f]) {
                if (flat)
                    QVERIFY2(QVector3D::dotProduct(corner, n) > 0.99999f, qPrintable(QString::number(QVector3D::dotProduct(corner, n))));
                else
                    turning += QVector3D::dotProduct(corner, n) < 0.999f;
            }
        }
        QCOMPARE(wide, 6);
        QVERIFY(turning > 50);
        // A ball is as round as it was: every normal points from its middle.
        const PolyMesh ball = makePrimitive("sphere");
        const QVector<QVector<QVector3D>> round = cornerNormals(ball, Shading::Auto);
        for (int f = 0; f < ball.faces.size(); ++f)
            for (int c = 0; c < ball.faces[f].size(); ++c)
                QVERIFY(QVector3D::dotProduct(round[f][c], ball.vertices[ball.faces[f][c]].normalized()) > 0.995f);
    }

    void theDrawnMeshFollowsTheShading() {
        MeshGeometry geometry;
        auto vertices = [&] { return geometry.vertexData().size() / geometry.stride(); };
        QSignalSpy shadingChanged(&geometry, &MeshGeometry::shadingChanged);
        geometry.setShading("smooth"); // Before the mesh: kept for it.
        geometry.setMesh(QVariant::fromValue(makePrimitive("cube")));
        QCOMPARE(vertices(), 8);
        geometry.setShading("auto");
        QCOMPARE(vertices(), 24);
        geometry.setShading("flat");
        QCOMPARE(vertices(), 24);
        geometry.setShading("glossy"); // Not a shading: no change.
        QCOMPARE(geometry.shading(), QString("flat"));
        QCOMPARE(shadingChanged.count(), 3);
    }

    // The last pictures stay up while new ones are made, so the layout can be
    // for a mesh this one no longer is. Using it would read past its faces.
    void aMeshWithOtherFacesThanTheLayoutIsDrawnPlainly() {
        const auto pack = [](const QVector<QVector<QVector2D>> &coordinates) {
            QByteArray bytes;
            const auto put = [&](const void *data, int size) { bytes.append(static_cast<const char *>(data), size); };
            const int faces = int(coordinates.size());
            put(&faces, int(sizeof faces));
            for (const QVector<QVector2D> &face : coordinates) {
                const int corners = int(face.size());
                put(&corners, int(sizeof corners));
                for (const QVector2D &at : face) {
                    const float u = at.x(), v = at.y();
                    put(&u, int(sizeof u));
                    put(&v, int(sizeof v));
                }
            }
            return bytes;
        };
        const PolyMesh cube = makePrimitive("cube");
        const PolyMesh sphere = makePrimitive("sphere");
        QVector<QVector<QVector2D>> cubeLayout(cube.faces.size());
        for (int f = 0; f < cube.faces.size(); ++f)
            for (int c = 0; c < cube.faces[f].size(); ++c)
                cubeLayout[f] << QVector2D(0.2f * f, 0.1f * c);

        MeshGeometry plain;
        plain.setMesh(QVariant::fromValue(sphere));
        MeshGeometry stale;
        stale.setMesh(QVariant::fromValue(cube));
        stale.setLayout(pack(cubeLayout));
        stale.setMesh(QVariant::fromValue(sphere));
        QCOMPARE(stale.vertexData(), plain.vertexData());
        QCOMPARE(stale.indexData(), plain.indexData());

        // Same faces, one corner short: still not this mesh.
        QVector<QVector<QVector2D>> shortFace(cube.faces.size());
        for (int f = 0; f < cube.faces.size(); ++f)
            for (int c = 0; c < cube.faces[f].size() - (f == 0 ? 1 : 0); ++c)
                shortFace[f] << QVector2D(0.3f, 0.4f);
        MeshGeometry plainCube;
        plainCube.setMesh(QVariant::fromValue(cube));
        MeshGeometry corners;
        corners.setLayout(pack(shortFace));
        corners.setMesh(QVariant::fromValue(cube));
        QCOMPARE(corners.vertexData(), plainCube.vertexData());

        // A layout that matches the faces is still what the pictures were laid on.
        MeshGeometry laid;
        laid.setMesh(QVariant::fromValue(cube));
        laid.setLayout(pack(cubeLayout));
        QVERIFY(laid.stride() > plainCube.stride());
        QVERIFY(laid.vertexData() != plainCube.vertexData());
    }
};

QTEST_MAIN(ViewportTests)
#include "viewport_tests.moc"
