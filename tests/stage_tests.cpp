// Lights, cameras and the render without a window: adding, changing,
// undoing and saving them, the files they are read from, picking their
// gizmos, looking through a camera, and the render's settings and saving.
//
// Nothing here draws: the tests run on Qt Quick's software renderer, where
// Qt Quick 3D draws nothing. The render's pixels are checked by cli_tests,
// which skips that one check where there is no GPU renderer at all.

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlListReference>
#include <QtQuick3D/QQuick3DObject>
#include <QPointer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtMath>
#include <QtTest>
#include <memory>

#include "backend.h"
#include "filepicker.h"
#include "lights.h"
#include "meshes.h"
#include "orbitcamera.h"
#include "picking.h"
#include "qmltypes.h"
#include "sceneimagetexture.h"
#include "scenefile.h"
#include "shadowfit.h"
#include "transformtool.h"

namespace {
class FakePicker : public FilePicker {
public:
    using FilePicker::FilePicker;
    void openScene(const QString &) override {}
    void saveScene(const QString &) override {}
    void exportObj(const QString &) override {}
    void importModel(const QString &) override {}
    void exportGltf(const QString &) override {}
    void exportStl(const QString &) override {}
    void saveRender(const QString &path) override { asked = "render", suggested = path; }
    void choose(const QString &path) { emit chosen(QUrl::fromLocalFile(path)); }
    QString asked, suggested;
};

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// A scene file of these objects, each given the fields every object has.
QByteArray sceneOf(const QJsonArray &objects, const QJsonObject &render = {}, int version = 2) {
    QJsonArray full;
    for (const QJsonValue &value : objects) {
        QJsonObject object = value.toObject();
        for (const char *field : {"position", "rotation"})
            if (!object.contains(field))
                object.insert(field, QJsonArray{0, 0, 0});
        if (!object.contains("scale"))
            object.insert("scale", QJsonArray{1, 1, 1});
        if (!object.contains("color"))
            object.insert("color", "#ffffff");
        if (!object.contains("name"))
            object.insert("name", object.value("kind").toString());
        full << object;
    }
    QJsonObject root{{"format", "omablend"}, {"version", version}, {"objects", full}};
    if (!render.isEmpty())
        root.insert("render", render);
    return QJsonDocument(root).toJson();
}

QJsonObject object(const QString &kind, const QJsonObject &extra = {}) {
    QJsonObject result{{"kind", kind}};
    for (auto it = extra.begin(); it != extra.end(); ++it)
        result.insert(it.key(), it.value());
    return result;
}

float number(const Backend &backend, int id, const char *field) { return backend.get(id).value(field).toFloat(); }

// The camera of the viewport's tests: 800 by 600, the first view.
void setUp(OrbitCamera &camera) {
    camera.setViewWidth(800);
    camera.setViewHeight(600);
}
} // namespace

class StageTests : public QObject {
    Q_OBJECT

private slots:
    void lightsAndCamerasAreObjectsWithoutMeshes() {
        Backend backend;
        QSignalSpy stage(&backend, &Backend::stageChanged);
        QCOMPARE(backend.lightAndCameraKindList(), (QStringList{"sun", "point", "spot", "area", "camera"}));
        QVERIFY(!backend.sceneLit());
        QCOMPARE(backend.activeCameraId(), -1);

        backend.add("cube");
        const int sun = backend.add("sun"), point = backend.add("point"), spot = backend.add("spot");
        const int camera = backend.add("camera", {1, 0, 2});
        QCOMPARE(backend.get(sun).value("name").toString(), QString("Sun"));
        QCOMPARE(backend.get(point).value("name").toString(), QString("Point light"));
        QCOMPARE(backend.get(spot).value("name").toString(), QString("Spot light"));
        QCOMPARE(backend.get(camera).value("name").toString(), QString("Camera"));
        const int point2 = backend.add("point");
        QCOMPARE(backend.get(point2).value("name").toString(), QString("Point light 2"));
        for (const SceneObject &object : backend.objects()) {
            QCOMPARE(object.mesh.vertices.isEmpty(), !object.hasMesh());
            if (!object.hasMesh())
                QCOMPARE(object.scale, QVector3D(1, 1, 1));
        }

        // Lights come above the ground and aimed down, white; a camera
        // back from where it was dropped, looking at it.
        QCOMPARE(backend.get(sun).value("position").value<QVector3D>().y(), 4.0f);
        QVERIFY(backend.get(spot).value("rotation").value<QVector3D>().x() < -80);
        QCOMPARE(backend.get(sun).value("color").value<QColor>(), QColor(Qt::white));
        QCOMPARE(number(backend, sun, "strength"), 1.0f);
        QCOMPARE(number(backend, spot, "strength"), 4.0f);
        QCOMPARE(number(backend, spot, "spotAngle"), 45.0f);
        QVERIFY(backend.get(spot).value("castsShadow").toBool());
        QCOMPARE(number(backend, camera, "fieldOfView"), 50.0f);
        const QVector3D eye = backend.get(camera).value("position").value<QVector3D>();
        QVERIFY(eye.z() > 2 && eye.y() > 0);
        const QVector3D ahead = QQuaternion::fromEulerAngles(backend.get(camera).value("rotation").value<QVector3D>())
                                    .rotatedVector({0, 0, -1});
        QVERIFY(QVector3D::crossProduct(ahead, (QVector3D(1, 0, 2) - eye).normalized()).length() < 1e-3f);

        QCOMPARE(backend.lightCount(), 4);
        QVERIFY(backend.sceneLit());
        QCOMPARE(backend.cameraCount(), 1);
        QCOMPARE(backend.activeCameraId(), camera);
        QCOMPARE(backend.activeCamera().value("id").toInt(), camera);
        QVERIFY(stage.count() >= 4);

        // A hidden light doesn't shine; with none showing, the studio
        // lighting is back.
        backend.setVisible(sun, false);
        QCOMPARE(backend.lightCount(), 3);
        for (int id : {point, spot, point2})
            backend.setVisible(id, false);
        QVERIFY(!backend.sceneLit());
        backend.undo();
        QVERIFY(backend.sceneLit());
    }

    void lightSettingsGoToTheSelectedLights() {
        Backend backend;
        const int cube = backend.add("cube"), sun = backend.add("sun"), spot = backend.add("spot");
        const int camera = backend.add("camera");
        const float cameraStrength = number(backend, camera, "strength");
        backend.setStrength({cube, sun, spot, camera}, 3.5);
        QCOMPARE(number(backend, sun, "strength"), 3.5f);
        QCOMPARE(number(backend, spot, "strength"), 3.5f);
        QCOMPARE(number(backend, cube, "strength"), 1.0f);
        QCOMPARE(number(backend, camera, "strength"), cameraStrength);
        QVERIFY(backend.canUndo());
        backend.undo();
        QCOMPARE(number(backend, sun, "strength"), 1.0f);
        QCOMPARE(number(backend, spot, "strength"), 4.0f);
        backend.redo();

        // Out of range is brought in; not a number changes nothing.
        backend.setStrength({sun}, -4);
        QCOMPARE(number(backend, sun, "strength"), 0.0f);
        backend.setStrength({sun}, 1e9);
        QCOMPARE(number(backend, sun, "strength"), maxStrength);
        backend.setStrength({sun}, qQNaN());
        QCOMPARE(number(backend, sun, "strength"), maxStrength);

        // A cone only on a spot.
        backend.setSpotAngle({sun, spot}, 300);
        QCOMPARE(number(backend, spot, "spotAngle"), maxSpotAngle);
        QCOMPARE(number(backend, sun, "spotAngle"), 45.0f);
        backend.setSpotAngle({spot}, 0);
        QCOMPARE(number(backend, spot, "spotAngle"), minSpotAngle);

        backend.setCastsShadow({cube, sun, spot}, false);
        QVERIFY(!backend.get(sun).value("castsShadow").toBool());
        QVERIFY(!backend.get(spot).value("castsShadow").toBool());
        QVERIFY(backend.get(cube).value("castsShadow").toBool());

        // A field of view only on a camera.
        backend.setFieldOfView({sun, camera}, 1);
        QCOMPARE(number(backend, camera, "fieldOfView"), minFieldOfView);
        QCOMPARE(number(backend, sun, "fieldOfView"), 50.0f);
        backend.setFieldOfView({camera}, 500);
        QCOMPARE(number(backend, camera, "fieldOfView"), maxFieldOfView);

        // Asking for what is already there is no step.
        QSignalSpy undoChanged(&backend, &Backend::undoChanged);
        backend.setFieldOfView({camera}, maxFieldOfView);
        backend.setCastsShadow({sun}, false);
        QCOMPARE(undoChanged.count(), 0);
        QVERIFY(backend.dirty());

        // The rows say so too.
        const QModelIndex row = backend.index(2);
        QCOMPARE(backend.data(row, Backend::SpotAngleRole).toFloat(), minSpotAngle);
        QCOMPARE(backend.roleNames().value(Backend::StrengthRole), QByteArray("itemStrength"));
        QCOMPARE(backend.roleNames().value(Backend::ActiveCameraRole), QByteArray("itemActiveCamera"));
    }

    void lightsAndCamerasHaveNoScaleOrEditMode() {
        Backend backend;
        const int sun = backend.add("sun");
        backend.setTransform(sun, {1, 2, 3}, {10, 0, 0}, {4, 4, 4});
        QCOMPARE(backend.get(sun).value("position").value<QVector3D>(), QVector3D(1, 2, 3));
        QCOMPARE(backend.get(sun).value("scale").value<QVector3D>(), QVector3D(1, 1, 1));
        backend.select(sun);
        backend.setEditing(true);
        QVERIFY(!backend.editing());
        const int cube = backend.add("cube");
        backend.select(cube);
        backend.setEditing(true);
        QVERIFY(backend.editing());
    }

    void oneCameraRenders() {
        Backend backend;
        const int first = backend.add("camera"), second = backend.add("camera");
        QCOMPARE(backend.activeCameraId(), first);
        QVERIFY(backend.get(first).value("activeCamera").toBool());
        QVERIFY(!backend.get(second).value("activeCamera").toBool());

        backend.setActiveCamera(second);
        QCOMPARE(backend.activeCameraId(), second);
        QVERIFY(!backend.get(first).value("activeCamera").toBool());
        backend.undo();
        QCOMPARE(backend.activeCameraId(), first);
        backend.redo();
        QCOMPARE(backend.activeCameraId(), second);

        // Not a camera: nothing changes.
        const int cube = backend.add("cube");
        backend.setActiveCamera(cube);
        QCOMPARE(backend.activeCameraId(), second);

        // A copy of the camera that renders doesn't take over.
        const int copy = backend.duplicate(second);
        QCOMPARE(backend.activeCameraId(), second);
        QVERIFY(!backend.objects().last().activeCamera);
        QCOMPARE(backend.objects().last().id, copy);

        // Removing it hands over to the first camera left.
        backend.remove(second);
        QCOMPARE(backend.activeCameraId(), first);
        backend.remove(first);
        QCOMPARE(backend.activeCameraId(), copy);
        backend.remove(copy);
        QCOMPARE(backend.activeCameraId(), -1);
        QVERIFY(backend.activeCamera().isEmpty());
    }

    void placingTheCameraAtTheView() {
        Backend backend;
        // With none, one is added there, as one step.
        const int camera = backend.placeCamera({1, 2, 3}, {-10, 20, 0});
        QVERIFY(camera >= 0);
        QCOMPARE(backend.activeCameraId(), camera);
        QCOMPARE(backend.selectedId(), camera);
        QCOMPARE(backend.get(camera).value("position").value<QVector3D>(), QVector3D(1, 2, 3));
        QCOMPARE(backend.get(camera).value("rotation").value<QVector3D>(), QVector3D(-10, 20, 0));
        backend.undo();
        QCOMPARE(backend.count(), 0);
        backend.redo();

        // With one, it is moved there.
        QCOMPARE(backend.placeCamera({4, 5, 6}, {0, 90, 0}), camera);
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.get(camera).value("position").value<QVector3D>(), QVector3D(4, 5, 6));
        backend.undo();
        QCOMPARE(backend.get(camera).value("position").value<QVector3D>(), QVector3D(1, 2, 3));
    }

    void lightsCamerasAndTheRenderRoundTrip() {
        QTemporaryDir dir;
        const QString path = dir.filePath("lit.omablend");
        Backend backend;
        backend.add("cube");
        const int sun = backend.add("sun"), spot = backend.add("spot"), point = backend.add("point");
        const int first = backend.add("camera"), second = backend.add("camera");
        backend.setStrength({sun}, 2.5);
        backend.setSpotAngle({spot}, 30);
        backend.setCastsShadow({point}, false);
        backend.setFieldOfView({second}, 35);
        backend.setActiveCamera(second);
        backend.setColor(spot, QColor("#ff8800"));
        backend.setRenderSize(640, 480);
        backend.setRenderBackground(QColor("#102030"));
        backend.setRenderTransparent(true);
        QVERIFY(backend.saveAs(path));
        QVERIFY(!backend.dirty());

        const QJsonObject root = QJsonDocument::fromJson(read(path)).object();
        QCOMPARE(root.value("version").toInt(), 3);
        const QJsonArray objects = root.value("objects").toArray();
        // No mesh for what has none, and only what differs from the
        // defaults.
        for (int i = 1; i < objects.size(); ++i)
            QVERIFY(!objects[i].toObject().contains("mesh"));
        QCOMPARE(objects[1].toObject().value("light").toObject(), (QJsonObject{{"strength", 2.5}}));
        QCOMPARE(objects[2].toObject().value("light").toObject(), (QJsonObject{{"angle", 30}, {"strength", 4}}));
        QCOMPARE(objects[3].toObject().value("light").toObject(), (QJsonObject{{"shadows", false}, {"strength", 4}}));
        QVERIFY(!objects[4].toObject().contains("camera"));
        QCOMPARE(objects[5].toObject().value("camera").toObject(), (QJsonObject{{"fov", 35}, {"active", true}}));
        QCOMPARE(root.value("render").toObject(),
                 (QJsonObject{{"width", 640}, {"height", 480}, {"background", "#102030"}, {"transparent", true}}));

        Backend other;
        QVERIFY(other.open(path));
        QVERIFY(sameScene(other.objects(), backend.objects()));
        QCOMPARE(other.renderSettings(), backend.renderSettings());
        QCOMPARE(other.activeCameraId(), other.objects()[5].id);
        QVERIFY(!other.dirty());
        Q_UNUSED(first);

        // A new scene starts with a new one's settings again.
        other.newScene();
        QCOMPARE(other.renderSettings(), RenderSettings::forNewScene());
    }

    void aSceneWithoutThemSavesAsBefore() {
        // Nothing new is written for a scene with no lights, no camera and
        // the render's defaults, so its file is what it always was.
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        backend.add("torus", {1, 0, 0});
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        const QByteArray saved = read(dir.filePath("a.omablend"));
        for (const char *field : {"render", "light", "camera", "strength", "fov"})
            QVERIFY2(!saved.contains(field), field);
        QCOMPARE(sceneToJson(backend.objects()), saved);

        // And it reads back to the same bytes.
        Backend other;
        QVERIFY(other.open(dir.filePath("a.omablend")));
        QVERIFY(other.saveAs(dir.filePath("b.omablend")));
        QCOMPARE(read(dir.filePath("b.omablend")), saved);
    }

    void olderFilesStillOpen() {
        QTemporaryDir dir;
        const QString path = dir.filePath("old.omablend");
        QVERIFY(write(path, sceneOf({object("cube"), object("sphere")}, {}, 1)));
        Backend backend;
        QVERIFY(backend.open(path));
        QCOMPARE(backend.count(), 2);
        QCOMPARE(backend.renderSettings(), RenderSettings());
        QVERIFY(!backend.sceneLit());
        QCOMPARE(backend.activeCameraId(), -1);
    }

    void badLightsCamerasAndRendersAreRefused_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::addColumn<int>("kind");
        const int bad = SceneError::BadField, badRender = SceneError::BadRenderSetting;
        auto one = [](const QJsonObject &o) { return sceneOf({o}); };
        const QJsonObject mesh{{"vertices", QJsonArray{QJsonArray{0, 0, 0}, QJsonArray{1, 0, 0}, QJsonArray{0, 1, 0}}},
                               {"faces", QJsonArray{QJsonArray{0, 1, 2}}}};
        QTest::newRow("light with a mesh") << one(object("sun", {{"mesh", mesh}})) << bad;
        QTest::newRow("light not an object") << one(object("sun", {{"light", 3}})) << bad;
        QTest::newRow("negative strength") << one(object("point", {{"light", QJsonObject{{"strength", -1}}}})) << bad;
        QTest::newRow("huge strength") << one(object("point", {{"light", QJsonObject{{"strength", 1e6}}}})) << bad;
        QTest::newRow("text strength") << one(object("point", {{"light", QJsonObject{{"strength", "2"}}}})) << bad;
        QTest::newRow("wide cone") << one(object("spot", {{"light", QJsonObject{{"angle", 200}}}})) << bad;
        QTest::newRow("text shadows") << one(object("spot", {{"light", QJsonObject{{"shadows", "no"}}}})) << bad;
        QTest::newRow("narrow camera") << one(object("camera", {{"camera", QJsonObject{{"fov", 1}}}})) << bad;
        QTest::newRow("text active") << one(object("camera", {{"camera", QJsonObject{{"active", "yes"}}}})) << bad;
        QTest::newRow("two active cameras")
            << sceneOf({object("camera", {{"camera", QJsonObject{{"active", true}}}}),
                        object("camera", {{"camera", QJsonObject{{"active", true}}}})})
            << bad;
        QTest::newRow("camera on a light") << one(object("sun", {{"camera", QJsonObject{{"fov", 40}}}})) << bad;
        QTest::newRow("light on a cube") << one(object("cube", {{"light", QJsonObject{{"strength", 2}}}})) << bad;
        // A light or a camera has no surface, so no material either.
        QTest::newRow("metallic sun") << one(object("sun", {{"metallic", 1}})) << bad;
        QTest::newRow("rough spot") << one(object("spot", {{"roughness", 0.2}})) << bad;
        QTest::newRow("glowing point") << one(object("point", {{"emission", 2}})) << bad;
        QTest::newRow("smooth camera") << one(object("camera", {{"shading", "smooth"}})) << bad;
        QTest::newRow("small render") << sceneOf({object("cube")}, {{"width", 8}, {"height", 8}}) << badRender;
        QTest::newRow("huge render") << sceneOf({object("cube")}, {{"width", 100000}, {"height", 8}}) << badRender;
        QTest::newRow("fractional render") << sceneOf({object("cube")}, {{"width", 640.5}, {"height", 480}}) << badRender;
        QTest::newRow("named background") << sceneOf({object("cube")}, {{"background", "red"}}) << badRender;
        QTest::newRow("number transparent") << sceneOf({object("cube")}, {{"transparent", 1}}) << badRender;
    }

    void badLightsCamerasAndRendersAreRefused() {
        QFETCH(QByteArray, contents);
        QFETCH(int, kind);
        QTemporaryDir dir;
        const QString path = dir.filePath("bad.omablend");
        QVERIFY(write(path, contents));
        Backend backend;
        const int kept = backend.add("cube");
        QVERIFY(!backend.open(path));
        QCOMPARE(int(backend.errorKind().kind), kind);
        QVERIFY(!backend.error().isEmpty());
        // What was open stays.
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.objects().first().id, kept);
    }

    void materialsAreTheMeshesAlone() {
        // Lights and cameras have no surface: a material edit over a mixed
        // selection reaches the meshes only, as one step, and one over
        // lights and cameras alone changes nothing and makes no step.
        Backend backend;
        const int cube = backend.add("cube");
        const int sun = backend.add("sun");
        const int camera = backend.add("camera");
        const QList<int> all{cube, sun, camera};
        backend.setMaterial(all, "metallic", 1);
        backend.setMaterial(all, "emission", 3);
        backend.setShading(all, "flat");
        auto material = [&](int id) {
            for (const SceneObject &object : backend.objects())
                if (object.id == id)
                    return object.material;
            return SurfaceMaterial();
        };
        QCOMPARE(material(cube).metallic, 1.0f);
        QCOMPARE(material(cube).emission, 3.0f);
        QCOMPARE(material(cube).shading, Shading::Flat);
        for (int id : {sun, camera}) {
            QVERIFY(material(id).isDefault());
            // Nor do they show one.
            QVERIFY(!backend.get(id).contains("metallic"));
            QVERIFY(!backend.get(id).contains("shading"));
        }
        backend.undo();
        QCOMPARE(material(cube).shading, Shading::Auto);
        backend.redo();

        // Lights alone: no step, nothing unsaved, no drag left open.
        const QVector<SceneObject> before = backend.objects();
        QSignalSpy steps(&backend, &Backend::undoChanged);
        backend.setMaterial({sun, camera}, "roughness", 0.1);
        backend.setShading({sun}, "smooth");
        backend.previewMaterial({sun, camera}, "metallic", 0.5);
        backend.commitMaterial();
        QCOMPARE(backend.objects(), before);
        QCOMPARE(steps.count(), 0);

        // The panel's material is the active mesh's, else the first selected
        // mesh's, and none with only lights and cameras selected.
        backend.selectObjects({sun, camera});
        QVERIFY(backend.selectedMaterial().isEmpty());
        QSignalSpy shown(&backend, &Backend::selectedMaterialChanged);
        backend.selectObjects({sun, cube, camera});
        backend.select(sun);
        backend.selectObjects({sun, cube, camera});
        QCOMPARE(backend.selectedId(), sun);
        QCOMPARE(backend.selectedMaterial().value("id").toInt(), cube);
        QCOMPARE(backend.selectedMaterial().value("metallic").toFloat(), 1.0f);
        QVERIFY(shown.count() > 0);
        // It follows an edit to that mesh even though it isn't the active one.
        shown.clear();
        backend.setMaterial(backend.selectedIds(), "metallic", 0.25);
        QVERIFY(shown.count() > 0);
        QCOMPARE(backend.selectedMaterial().value("metallic").toFloat(), 0.25f);
        backend.select(cube);
        QCOMPARE(backend.selectedMaterial().value("id").toInt(), cube);
    }

    void lightsAndCamerasNeverWriteAMaterial() {
        // Even a light that somehow carries one writes none, so the file
        // always opens again.
        SceneObject sun;
        sun.name = "Sun";
        sun.kind = "sun";
        sun.material.metallic = 1;
        sun.material.shading = Shading::Smooth;
        SceneObject cube;
        cube.name = "Cube";
        cube.kind = "cube";
        cube.mesh = makePrimitive("cube");
        cube.material.metallic = 1;
        const QJsonArray objects =
            QJsonDocument::fromJson(sceneToJson({sun, cube}, RenderSettings())).object().value("objects").toArray();
        QVERIFY(!objects[0].toObject().contains("metallic"));
        QVERIFY(!objects[0].toObject().contains("shading"));
        QCOMPARE(objects[1].toObject().value("metallic").toDouble(), 1.0);
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(sceneToJson({sun, cube}, RenderSettings()), &read, &error));
        QVERIFY(read[0].material.isDefault());
    }

    void aLightsScaleInAFileIsIgnored() {
        QTemporaryDir dir;
        const QString path = dir.filePath("scaled.omablend");
        QVERIFY(write(path, sceneOf({object("sun", {{"scale", QJsonArray{3, 3, 3}}})})));
        Backend backend;
        QVERIFY(backend.open(path));
        QCOMPARE(backend.objects().first().scale, QVector3D(1, 1, 1));
    }

    void renderSettingsAreStepsAndDirty() {
        Backend backend;
        QSignalSpy changed(&backend, &Backend::renderSettingsChanged);
        QCOMPARE(backend.renderWidth(), 1920);
        QCOMPARE(backend.renderHeight(), 1080);
        QVERIFY(!backend.dirty());
        backend.setRenderSize(1280, 720);
        QCOMPARE(backend.renderWidth(), 1280);
        QVERIFY(backend.dirty());
        QCOMPARE(changed.count(), 1);
        backend.setRenderSize(5, 99999);
        QCOMPARE(backend.renderWidth(), RenderSettings::minSize);
        QCOMPARE(backend.renderHeight(), RenderSettings::maxSize);
        backend.setRenderTransparent(true);
        QVERIFY(backend.renderTransparent());
        // A background is a colour without alpha.
        backend.setRenderBackground(QColor(10, 20, 30, 40));
        QCOMPARE(backend.renderBackground(), QColor(10, 20, 30));
        backend.setRenderBackground(QColor());
        QCOMPARE(backend.renderBackground(), QColor(10, 20, 30));

        backend.undo();
        backend.undo();
        QVERIFY(!backend.renderTransparent());
        backend.undo();
        backend.undo();
        QCOMPARE(backend.renderSettings(), RenderSettings());
        QVERIFY(!backend.dirty());
        QVERIFY(!backend.canUndo());
    }

    void aRenderNeedsACameraThenAGpu() {
        Backend backend;
        // No camera is said first, whatever draws.
        QVERIFY(!backend.startRender(false));
        QCOMPARE(backend.errorKind().kind, SceneError::NoCamera);
        QVERIFY(!backend.startRender(true));
        QCOMPARE(backend.errorKind().kind, SceneError::NoCamera);
        QVERIFY(!backend.lookThroughCamera());
        QCOMPARE(backend.errorKind().kind, SceneError::NoCamera);
        backend.add("camera");
        QVERIFY(backend.lookThroughCamera());
        QCOMPARE(backend.errorKind().kind, SceneError::None);
        QVERIFY(!backend.startRender(false));
        QCOMPARE(backend.errorKind().kind, SceneError::RenderNeedsGpu);
        QVERIFY(backend.error().contains("GPU"));
        QVERIFY(backend.startRender(true));
        QVERIFY(backend.error().isEmpty());
        // A hidden camera still renders: only its gizmo hides.
        backend.setVisible(backend.activeCameraId(), false);
        QVERIFY(backend.startRender(true));
    }

    // New lamps start dimmer than the format's first ones did, and a file
    // that gives a lamp no strength still means what it meant then.
    void aFileWithoutAStrengthKeepsItsLook() {
        QTemporaryDir dir;
        Backend backend;
        const int lamp = backend.add("point");
        QCOMPARE(number(backend, lamp, "strength"), 4.0f);
        const QString path = dir.filePath("lamp.omablend");
        QVERIFY(backend.saveAs(path));
        QVERIFY(read(path).contains("\"strength\""));

        Backend again;
        QVERIFY(again.open(path));
        QCOMPARE(again.objects().first().strength, 4.0f);

        const QString old = dir.filePath("old.omablend");
        QFile file(old);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{\"format\": \"omablend\", \"version\": 2, \"objects\": [{\"name\": \"Lamp\", \"kind\": \"point\","
                   " \"position\": [0, 2, 0], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1], \"color\": \"#ffffff\"}]}");
        file.close();
        QVERIFY2(again.open(old), qPrintable(again.error()));
        QCOMPARE(again.objects().first().strength, 10.0f);
    }

    void aRenderIsSavedWhereTheDialogSays() {
        QTemporaryDir dir;
        FakePicker picker;
        Backend backend(&picker);
        backend.add("camera");
        QVERIFY(backend.saveAs(dir.filePath("shot.omablend")));
        QSignalSpy finished(&backend, &Backend::finished);

        // A grab that failed says so and finishes.
        backend.chooseSaveRender(QVariant());
        QCOMPARE(backend.errorKind().kind, SceneError::RenderFailed);
        QCOMPARE(finished.count(), 1);
        QCOMPARE(finished.last(), (QVariantList{"render", false}));
        QVERIFY(picker.asked.isEmpty());

        // The grab of a display scaled 1.6 comes back that much too large;
        // the file is the size the scene asks for all the same.
        backend.setRenderSize(64, 32);
        QImage image(103, 52, QImage::Format_ARGB32);
        image.fill(QColor(255, 0, 0, 128));
        image.setDevicePixelRatio(1.6);
        backend.chooseSaveRender(QVariant::fromValue(image));
        QCOMPARE(picker.asked, QString("render"));
        QCOMPARE(picker.suggested, dir.filePath("shot.png"));
        // A name typed without an extension gets .png, and the file is
        // written off the window's thread.
        picker.choose(dir.filePath("out"));
        QVERIFY(QTest::qWaitFor([&] { return finished.count() == 2; }));
        QCOMPARE(finished.last(), (QVariantList{"render", true}));
        QVERIFY(!backend.savingRender());
        const QImage saved(dir.filePath("out.png"));
        QCOMPARE(saved.size(), QSize(64, 32));
        QCOMPARE(saved.devicePixelRatio(), 1.0);
        QVERIFY(qAbs(saved.pixelColor(3, 3).alpha() - 128) <= 1);
        QVERIFY(backend.error().isEmpty());
    }

    void aRenderNeverReplacesTheScene() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("camera");
        const QString scene = dir.filePath("scene.omablend");
        QVERIFY(backend.saveAs(scene));
        const QByteArray before = read(scene);
        QImage image(16, 16, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(!backend.saveRender(image, scene));
        QCOMPARE(backend.errorKind().kind, SceneError::RenderOverScene);
        QVERIFY(backend.error().contains("scene.omablend"));
        QCOMPARE(read(scene), before);
        QVERIFY(!backend.saveRender(QImage(), dir.filePath("empty.png")));
        QCOMPARE(backend.errorKind().kind, SceneError::RenderFailed);
        QVERIFY(!QFile::exists(dir.filePath("empty.png")));
        QVERIFY(!backend.saveRender(image, dir.filePath("missing/folder/x.png")));
        QCOMPARE(backend.errorKind().kind, SceneError::RenderSaveFailed);
        QVERIFY(backend.saveRender(image, dir.filePath("x.png")));
        QCOMPARE(QImage(dir.filePath("x.png")).size(), QSize(16, 16));
    }

    void gizmosAreDrawnLines() {
        for (const QString &kind : lightAndCameraKinds()) {
            const QVector<QVector3D> lines = gizmoLines(kind, 45, 50, 16.0f / 9);
            QVERIFY2(!lines.isEmpty() && lines.size() % 2 == 0, qPrintable(kind));
        }
        QVERIFY(gizmoLines("cube", 45, 50, 1).isEmpty());

        // A spot's cone opens to its angle, edge to edge: its farthest
        // points along -Z make that angle with the axis, halved.
        for (float angle : {20.0f, 45.0f, 120.0f}) {
            float widest = 0;
            for (const QVector3D &p : gizmoLines("spot", angle, 50, 1))
                if (p.z() < -0.5f)
                    widest = qMax(widest, qRadiansToDegrees(std::atan2(QVector2D(p.x(), p.y()).length(), -p.z())));
            QVERIFY2(qAbs(widest - angle / 2) < 0.5f, qPrintable(QString::number(angle)));
        }

        // A camera's frame is as wide as the render, and as tall as its
        // field of view.
        const QVector<QVector3D> frustum = gizmoLines("camera", 45, 40, 2);
        float right = 0, top = 0, depth = 0;
        for (const QVector3D &p : frustum)
            right = qMax(right, p.x()), depth = qMax(depth, -p.z());
        // The corners, not the triangle above them that says which way is up.
        for (const QVector3D &p : frustum)
            if (qAbs(p.x() - right) < 1e-6f)
                top = qMax(top, p.y());
        QVERIFY(qAbs(right / top - 2) < 0.05f);
        QVERIFY(qAbs(qRadiansToDegrees(2 * std::atan(top / depth)) - 40) < 0.5f);
    }

    void gizmosArePickedOnScreen() {
        OrbitCamera camera;
        setUp(camera);
        Backend backend;
        const int cube = backend.add("cube", {0, 0.5f, 0});
        const int sun = backend.add("point", {3, 0.5f, 0});
        const SceneObject light = backend.objects()[1];
        const float aspect = 16.0f / 9;
        QPointF middle = camera.project(light.position);

        // Its middle, or near enough; not far off.
        QCOMPARE(pickObject(backend.objects(), camera, middle, aspect), sun);
        QCOMPARE(pickObject(backend.objects(), camera, middle + QPointF(8, 0), aspect), sun);
        QCOMPARE(pickObject(backend.objects(), camera, middle + QPointF(80, 80), aspect), -1);
        QVERIFY(gizmoUnder(light, camera, middle, aspect));
        // The same size on screen however far: the ray along X is under
        // the pointer most of the way out, and past its end nothing is.
        for (float distance : {4.0f, 40.0f}) {
            camera.setDistance(distance);
            const float unit = float(camera.unitsPerPixel(light.position) * gizmoPixels);
            QVERIFY(gizmoUnder(light, camera, camera.project(light.position + QVector3D(0.7f * unit, 0, 0)), aspect));
            QVERIFY(!gizmoUnder(light, camera, camera.project(light.position + QVector3D(1.4f * unit, 0, 0)), aspect));
        }
        camera.reset();
        setUp(camera);
        middle = camera.project(light.position);

        // The cube is still the cube.
        QCOMPARE(pickObject(backend.objects(), camera, camera.project({0, 0.5f, 0}), aspect), cube);

        // In front of a mesh the gizmo wins; behind it, the mesh.
        backend.setTransform(sun, camera.position() + (QVector3D(0, 0.5f, 0) - camera.position()) * 0.5f, {}, {1, 1, 1});
        QCOMPARE(pickObject(backend.objects(), camera, camera.project({0, 0.5f, 0}), aspect), sun);
        backend.setTransform(sun, camera.position() + (QVector3D(0, 0.5f, 0) - camera.position()) * 1.3f, {}, {1, 1, 1});
        QCOMPARE(pickObject(backend.objects(), camera, camera.project({0, 0.5f, 0}), aspect), cube);

        // Hidden, it isn't there.
        backend.setTransform(sun, light.position, {}, {1, 1, 1});
        backend.setVisible(sun, false);
        QCOMPARE(pickObject(backend.objects(), camera, middle, aspect), -1);
        backend.setVisible(sun, true);

        // A box takes it in by its middle, or by a line through it.
        QCOMPARE(objectsInRect(backend.objects(), camera, QRectF(middle - QPointF(5, 5), QSizeF(10, 10)), aspect),
                 QList<int>{sun});
        const float unit = float(camera.unitsPerPixel(light.position) * gizmoPixels);
        const QPointF onRay = camera.project(light.position - QVector3D(0, 0.65f * unit, 0));
        QVERIFY(QLineF(onRay, middle).length() > gizmoCenterTolerance + 4);
        QCOMPARE(objectsInRect(backend.objects(), camera, QRectF(onRay - QPointF(2, 2), QSizeF(4, 4)), aspect),
                 QList<int>{sun});
        QCOMPARE(objectsInRect(backend.objects(), camera, QRectF(middle + QPointF(60, 60), QSizeF(10, 10)), aspect),
                 QList<int>{});
    }

    void aSunsRayAndACamerasFrustumArePicked() {
        OrbitCamera camera;
        setUp(camera);
        Backend backend;
        // A sun pointing along +X from the side: its ray runs to the right.
        const int sun = backend.add("sun");
        backend.setTransform(sun, {0, 1, 0}, {0, -90, 0}, {1, 1, 1});
        camera.view("front");
        const SceneObject object = backend.objects().first();
        const QPointF middle = camera.project(object.position);
        QVERIFY(gizmoUnder(object, camera, middle + QPointF(3 * gizmoPixels, 0), 1));
        QVERIFY(!gizmoUnder(object, camera, middle + QPointF(-3 * gizmoPixels, 0), 1));

        // A camera seen from the side: its frustum reaches forward.
        const int eye = backend.add("camera");
        backend.setTransform(eye, {0, 1, 0}, {0, -90, 0}, {1, 1, 1});
        backend.setVisible(sun, false);
        const SceneObject lens = backend.objects().last();
        float depth = 0;
        for (const QVector3D &p : gizmoLines("camera", 45, lens.fieldOfView, 16.0f / 9))
            depth = qMax(depth, -p.z());
        // Where the frame is, seen edge on.
        QVERIFY(gizmoUnder(lens, camera, middle + QPointF(depth * gizmoPixels, 0), 16.0f / 9));
        QVERIFY(!gizmoUnder(lens, camera, middle + QPointF(-depth * gizmoPixels, 0), 16.0f / 9));
    }

    void lookingThroughACamera() {
        OrbitCamera camera;
        setUp(camera);
        QSignalSpy changed(&camera, &OrbitCamera::changed);
        QVERIFY(!camera.lookingThrough());
        QVERIFY(camera.frameRect().isEmpty());
        QCOMPARE(camera.fieldOfView(), OrbitCamera::freeFieldOfView);

        const QVector3D eye(2, 3, 6), turn(-20, 15, 0);
        camera.lookThrough(eye, turn, 40, 16.0 / 9);
        QVERIFY(camera.lookingThrough());
        QCOMPARE(changed.count(), 1);
        QCOMPARE(camera.position(), eye);
        QVERIFY(qFuzzyCompare(camera.rotation(), QQuaternion::fromEulerAngles(turn)));
        // The render's frame, wider than the 4:3 view, fills 0.9 of its
        // width, in the middle; the view shows a little more around it.
        const QRectF frame = camera.frameRect();
        QVERIFY(qAbs(frame.width() - 800 * OrbitCamera::frameFill) < 0.01);
        QVERIFY(qAbs(frame.width() / frame.height() - 16.0 / 9) < 1e-6);
        QVERIFY(qAbs(frame.center().x() - 400) < 1e-6 && qAbs(frame.center().y() - 300) < 1e-6);
        QVERIFY(camera.fieldOfView() > 40);
        // What the camera sees at the top of its frame is at the frame's
        // top on screen.
        const QQuaternion q = QQuaternion::fromEulerAngles(turn);
        const double half = std::tan(qDegreesToRadians(40.0) / 2);
        const QVector3D top = eye + q.rotatedVector(QVector3D(0, float(half), -1) * 5);
        QVERIFY(qAbs(camera.project(top).y() - frame.top()) < 0.01);
        QVERIFY(qAbs(camera.project(eye + q.rotatedVector({0, 0, -5})).x() - 400) < 0.01);
        // A screen point turns back into the ray through it.
        const Ray ray = camera.ray(frame.topLeft());
        QVERIFY((ray.origin - eye).length() < 1e-5f);

        // A tall render fills the view's height instead.
        camera.lookThrough(eye, turn, 40, 0.5);
        QVERIFY(qAbs(camera.frameRect().height() - 600 * OrbitCamera::frameFill) < 0.01);
        // The same again is no change.
        const int before = changed.count();
        camera.lookThrough(eye, turn, 40, 0.5);
        QCOMPARE(changed.count(), before);

        // Anything that moves the view leaves it, carrying on from where
        // the camera was, looking the same way.
        const QVector3D ahead = q.rotatedVector({0, 0, -1});
        camera.orbit(0, 0);
        QVERIFY(!camera.lookingThrough());
        QVERIFY((camera.position() - eye).length() < 1e-3f);
        QVERIFY((camera.rotation().rotatedVector({0, 0, -1}) - ahead).length() < 1e-3f);
        QCOMPARE(camera.fieldOfView(), OrbitCamera::freeFieldOfView);
        for (auto move : {+[](OrbitCamera &c) { c.zoom(1); }, +[](OrbitCamera &c) { c.pan(3, 0); },
                          +[](OrbitCamera &c) { c.view("top"); }, +[](OrbitCamera &c) { c.frame({}, 1); },
                          +[](OrbitCamera &c) { c.reset(); }}) {
            camera.lookThrough(eye, turn, 40, 1);
            move(camera);
            QVERIFY(!camera.lookingThrough());
        }
    }

    void framingTakesInLightsAndCameras() {
        // . frames a light or a camera from a sensible distance, and a
        // light with a mesh takes in both.
        OrbitCamera camera;
        setUp(camera);
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int sun = backend.add("sun", {});
        backend.setTransform(sun, {5, 4, -3}, {}, {1, 1, 1});
        backend.select(sun);
        tool.frameSelected();
        QCOMPARE(camera.target(), QVector3D(5, 4, -3));
        QVERIFY(camera.distance() > 2 && camera.distance() < 6);
        const int cube = backend.add("cube", {-5, 0.5f, 3});
        backend.selectObjects({sun, cube});
        tool.frameSelected();
        QVERIFY(camera.distance() > 8);
        QVERIFY((camera.target() - QVector3D(0, 2.25f, 0)).length() < 0.6f);
    }

    void unitsPerPixelIsTheViewsScale() {
        OrbitCamera camera;
        setUp(camera);
        const QVector3D point = camera.position() + camera.rotation().rotatedVector({0, 0, -10});
        const double expected = 2 * 10 * std::tan(qDegreesToRadians(OrbitCamera::freeFieldOfView) / 2) / 600;
        QVERIFY(qAbs(camera.unitsPerPixel(point) - expected) < 1e-6);
        // A unit there of that many pixels is that many pixels across.
        const QVector3D right = camera.rotation().rotatedVector({1, 0, 0});
        const double pixels = camera.project(point + right * float(camera.unitsPerPixel(point) * 50)).x()
                            - camera.project(point).x();
        QVERIFY(qAbs(pixels - 50) < 0.01);
    }

    // How large a small scene is drawn so its shadows show (shadowfit.h).
    void shadowsSuitTheSceneSize() {
        QCOMPARE(shadowShare(0), 1.0);
        QCOMPARE(shadowShare(4), 1.0);
        QCOMPARE(shadowShare(200), 1.0);
        QCOMPARE(shadowMargin(5), 1.0);
        QCOMPARE(shadowMargin(30), 1.0);
        QCOMPARE(shadowMargin(60), 2.0);
        QCOMPARE(shadowMargin(1e9), 8.0);
        QCOMPARE(shadowShare(0.1), 0.1 / 16);
        for (double reach = 0.01; reach < 5; reach *= 1.1) // Never a jump, never less for more.
            QVERIFY(shadowShare(reach * 1.1) >= shadowShare(reach) && shadowShare(reach * 1.1) < shadowShare(reach) * 1.25);

        Backend backend;
        QSignalSpy fitted(&backend, &Backend::shadowFitChanged);
        const auto fit = [&] { return backend.shadowFit(); };
        QCOMPARE(fit().value("scale").toDouble(), 1.0); // Nothing in it.
        const int cube = backend.add("cube"), lamp = backend.add("point");
        const auto put = [&](int id, const QVector3D &position, float size) {
            backend.previewTransform(id, position, {}, QVector3D(size, size, size));
            backend.commitTransform(id);
        };
        // Said once for all that changed together.
        QVERIFY(fitted.wait());
        QCOMPARE(fitted.count(), 1);
        put(lamp, {0, 5, 0}, 1);
        QCOMPARE(fit().value("scale").toDouble(), 1.0);
        QCOMPARE(fit().value("lamps").toMap().value(QString::number(lamp)).toDouble(), 1.0);
        // The lamp half a unit off a small cube: drawn 32 times larger.
        put(lamp, {0, 0.5f, 0}, 1);
        put(cube, {0, 0, 0}, 0.1f);
        QCOMPARE(fit().value("scale").toDouble(), 32.0);
        QCOMPARE(fit().value("lamps").toMap().value(QString::number(lamp)).toDouble(), 1 / 32.0);
        QVERIFY(qAbs(fit().value("sun").toDouble() - 0.1 / 16) < 1e-6);
        // One that casts no shadow, or is hidden, asks for nothing; nor does a sun.
        backend.setVisible(lamp, false);
        QCOMPARE(fit().value("scale").toDouble(), 1.0);
        backend.add("sun");
        QCOMPARE(fit().value("scale").toDouble(), 1.0);
        backend.setVisible(lamp, true);
        QCOMPARE(fit().value("scale").toDouble(), 32.0);
        backend.undo();
        QCOMPARE(fit().value("scale").toDouble(), 1.0);
    }

    // An image is on the graphics card once however many show it, each of
    // another size and so drawn by itself, and gone when none does.
    void oneImageServesAll() {
        registerQmlTypes();
        Backend backend;
        for (int i = 0; i < 6; ++i) {
            const int id = backend.add("cube");
            backend.setTransform(id, {}, {}, QVector3D(1, 1 + i, 1));
            QVERIFY(backend.setTexture({id}, QVariantMap{{"image", "builtin:wood"}}));
        }
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl("qrc:/RenderScene.qml"));
        std::unique_ptr<QObject> view(component.createWithInitialProperties({{"objects", QVariant::fromValue(&backend)}}));
        QVERIFY2(view, qPrintable(component.errorString()));
        const auto shown = [&] {
            QCoreApplication::processEvents();
            QSet<QObject *> images;
            int wearing = 0;
            for (auto *image : view->findChildren<SharedImage *>())
                if (image->source() == "builtin:wood" && image->texture()) {
                    images << image->texture();
                    ++wearing;
                }
            return QPair<int, int>(wearing, int(images.size()));
        };
        QCOMPARE(shown(), (QPair<int, int>(6, 1)));
        QPointer<QQuick3DTextureData> image;
        for (auto *one : view->findChildren<SharedImage *>())
            if (one->texture())
                image = one->texture();
        QVERIFY(image);
        backend.setTexture({backend.objects()[0].id}, QVariant());
        QCOMPARE(shown(), (QPair<int, int>(5, 1)));
        QVERIFY(image);
        for (const SceneObject &object : backend.objects())
            backend.setTexture({object.id}, QVariant());
        QCOMPARE(shown().first, 0);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!image);
    }

    // One file that is wanted as colours, for its grey alone and with its clear
    // parts cut out: each form is there once, and nobody gets another's.
    void oneImageInSeveralForms() {
        registerQmlTypes();
        QTemporaryDir folder;
        const QString path = folder.filePath("both.png");
        QImage both(8, 8, QImage::Format_RGBA8888);
        both.fill(QColor(200, 100, 50));
        for (int y = 0; y < 8; ++y)
            both.setPixelColor(0, y, QColor(0, 0, 0, 0));
        QVERIFY(both.save(path));
        Backend backend;
        const QList<QVariantMap> worn{{{"image", path}, {"alpha", "solid"}}, {{"image", path}, {"alpha", "cut"}}, {{"image", path}, {"alpha", "soft"}},
                                      {{"roughness", path}}, {{"metallic", path}, {"occlusion", path}}, {{"image", path}, {"opacity", path}, {"alpha", "cut"}}};
        for (int i = 0; i < 2 * worn.size(); ++i) {
            const int id = backend.add("cube");
            backend.setTransform(id, {}, {}, QVector3D(1, 1 + i, 1));
            QVERIFY(backend.setTexture({id}, worn[i % worn.size()]));
        }
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl("qrc:/RenderScene.qml"));
        std::unique_ptr<QObject> view(component.createWithInitialProperties({{"objects", QVariant::fromValue(&backend)}}));
        QVERIFY2(view, qPrintable(component.errorString()));
        QCoreApplication::processEvents();
        QSet<QQuick3DTextureData *> solid, grey, byAlpha, byGrey;
        int wearing = 0;
        for (auto *image : view->findChildren<SharedImage *>()) {
            if (image->source() != path)
                continue;
            QQuick3DTextureData *texture = image->texture();
            QVERIFY(texture);
            ++wearing;
            QCOMPARE(texture->format(), image->grey() ? QQuick3DTextureData::R8 : QQuick3DTextureData::RGBA8);
            QCOMPARE(texture->textureData().size(), image->grey() ? 64 : 256);
            QCOMPARE(texture->hasTransparency(), !image->holes().isEmpty());
            // The second pixel is there to see, and as solid as its form says.
            const QByteArray data = texture->textureData();
            if (!image->grey())
                QCOMPARE(int(uchar(data[7])), image->holes().isEmpty() || image->byAlpha() ? 255 : 200);
            QCOMPARE(int(uchar(data[image->grey() ? 1 : 4])), 200);
            (image->grey() ? grey : image->holes().isEmpty() ? solid : image->byAlpha() ? byAlpha : byGrey) << texture;
        }
        QCOMPARE(wearing, 14);
        QCOMPARE(solid.size(), 1);
        QCOMPARE(grey.size(), 1);
        QCOMPARE(byAlpha.size(), 1);
        QCOMPARE(byGrey.size(), 1);
        QCOMPARE((solid + grey + byAlpha + byGrey).size(), 4);
    }

    void theRenderSceneLoadsCleanly() {
        // The render's QML, with lights, cameras and a hidden object, loads
        // without a warning even where it can't draw.
        registerQmlTypes();
        Backend backend;
        backend.add("cube");
        backend.add("sun");
        backend.add("spot");
        backend.add("point");
        const int hidden = backend.add("sphere");
        backend.setVisible(hidden, false);
        backend.add("camera");
        QQmlEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const QQmlError &error : errors)
                warnings << error.toString();
        });
        QQmlComponent component(&engine, QUrl("qrc:/RenderScene.qml"));
        std::unique_ptr<QObject> view(component.createWithInitialProperties({{"objects", QVariant::fromValue(&backend)}}));
        QVERIFY2(view, qPrintable(component.errorString()));
        QVERIFY(view->property("hasCamera").toBool());
        QVERIFY(view->property("sceneLit").toBool());
        QCoreApplication::processEvents();

        // It is lit as the material preview is: the studio image for
        // reflections, dimmer under the scene's lights, and the glow from
        // the objects' emission rather than Qt's own.
        auto *environment = view->property("environment").value<QObject *>();
        QVERIFY(environment);
        QVERIFY(environment->property("lightProbe").value<QObject *>());
        QCOMPARE(QQmlListReference(environment, "effects").count(), 1);
        QVERIFY(!environment->property("glowEnabled").toBool());
        QCOMPARE(environment->property("probeExposure").toFloat(), 0.35f);
        // Each mesh has its whole material and its shading; a light none.
        const int shiny = backend.objects().first().id;
        backend.setMaterial({shiny}, "metallic", 1);
        backend.setMaterial({shiny}, "emission", 4);
        backend.setShading({shiny}, "smooth");
        auto *objects = view->findChild<QObject *>("renderObjects");
        QVERIFY(objects);
        auto delegate = [&](int row) {
            QQuick3DObject *object = nullptr;
            QMetaObject::invokeMethod(objects, "objectAt", Q_RETURN_ARG(QQuick3DObject *, object), Q_ARG(int, row));
            return object;
        };
        QObject *cube = delegate(0);
        QVERIFY(cube && cube->property("visible").toBool());
        const QQmlListReference materials(cube, "materials");
        QCOMPARE(materials.count(), 1);
        QObject *material = materials.at(0);
        QCOMPARE(material->property("viewMode").toString(), QString("material"));
        QCOMPARE(material->property("metalness").toFloat(), 1.0f);
        QVERIFY(material->property("emissiveFactor").value<QVector3D>().length() > 1);
        QCOMPARE(cube->property("geometry").value<QObject *>()->property("shading").toString(), QString("smooth"));
        QVERIFY(!delegate(1)->property("visible").toBool());
        QVERIFY(!delegate(5)->property("visible").toBool());
        backend.setVisible(backend.objects()[1].id, false);
        backend.setVisible(backend.objects()[2].id, false);
        backend.setVisible(backend.objects()[3].id, false);
        QVERIFY(!view->property("sceneLit").toBool());
        QCoreApplication::processEvents();
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }
};

QTEST_MAIN(StageTests)
#include "stage_tests.moc"
