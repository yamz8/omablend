// Keyframe animation in the scene, without a window: what the Backend shows
// at a frame, how edits key, the key and timeline actions, playback, and
// the file. animation_tests covers the maths on its own.

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <functional>

#include "animation.h"
#include "backend.h"
#include "orbitcamera.h"
#include "picking.h"
#include "scenefile.h"
#include "shownscene.h"
#include "transformtool.h"

namespace {
QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

const SceneObject &stored(const Backend &backend, int id) {
    for (const SceneObject &object : backend.storedObjects())
        if (object.id == id)
            return object;
    static const SceneObject none;
    return none;
}

const SceneObject &shown(const Backend &backend, int id) {
    for (const SceneObject &object : backend.objects())
        if (object.id == id)
            return object;
    static const SceneObject none;
    return none;
}

int rowOf(const Backend &backend, int id) {
    for (int row = 0; row < backend.count(); ++row)
        if (backend.storedObjects()[row].id == id)
            return row;
    return -1;
}

QVector3D role(const Backend &backend, int id, int which) {
    return backend.data(backend.index(rowOf(backend, id)), which).value<QVector3D>();
}

int keyCount(const SceneObject &object) {
    int keys = 0;
    for (const Track &track : object.tracks)
        keys += int(track.keys.size());
    return keys;
}

bool close(const QVector3D &a, const QVector3D &b, float tolerance = 1e-4f) { return (a - b).length() <= tolerance; }

// A cube selected and keyed on position: (0, 0, 0) at frame 1 and (10, 0, 0)
// at frame 21, linear between, made through the same actions a user has.
int movingCube(Backend &backend) {
    const int id = backend.add("cube");
    backend.setCurrentFrame(1);
    backend.insertKey("position");
    backend.setCurrentFrame(21);
    backend.setTransform(id, {10, 0, 0}, {}, {1, 1, 1});
    backend.setKeyEase({1, 21}, "linear");
    backend.setCurrentFrame(1);
    return id;
}

// A minimal valid scene with one cube, for the file's refusals.
QJsonObject sceneWith(const QJsonObject &cubeExtra, const QJsonObject &rootExtra = {}) {
    QJsonObject cube{{"name", "Cube"}, {"kind", "cube"}, {"position", QJsonArray{0, 0, 0}},
                     {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{1, 1, 1}}, {"color", "#b8bcc4"}};
    for (auto it = cubeExtra.begin(); it != cubeExtra.end(); ++it)
        cube.insert(it.key(), it.value());
    QJsonObject camera{{"name", "Camera"}, {"kind", "camera"}, {"position", QJsonArray{0, 0, 5}},
                       {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{1, 1, 1}}, {"color", "#ffffff"}};
    QJsonObject root{{"format", "omablend"}, {"version", 2}, {"objects", QJsonArray{cube, camera}}};
    for (auto it = rootExtra.begin(); it != rootExtra.end(); ++it)
        root.insert(it.key(), it.value());
    return root;
}

QJsonObject track(const QString &channel, const QJsonArray &keys) { return {{"channel", channel}, {"keys", keys}}; }
QJsonObject key(int frame, const QJsonValue &value, const QString &ease = "smooth") {
    return {{"frame", frame}, {"value", value}, {"ease", ease}};
}
} // namespace

class KeyframeTests : public QObject {
    Q_OBJECT

private slots:
    void shownSceneWithoutTracksIsTheListItself() {
        Backend backend;
        backend.add("cube");
        backend.add("sun");
        const QVector<SceneObject> objects = backend.storedObjects();
        QVERIFY(!isAnimated(objects));
        const QVector<SceneObject> shown = shownScene(objects, 42);
        QCOMPARE(shown, objects);
        // Not a copy: the very same data.
        QCOMPARE(shown.constData(), objects.constData());
        QCOMPARE(&backend.objects(), &backend.storedObjects());
    }

    void shownValuesFollowValueAt() {
        Backend backend;
        const int id = movingCube(backend);
        const Track *track = trackFor(stored(backend, id).tracks, Channel::Position);
        QVERIFY(track);
        QCOMPARE(track->keys.size(), 2);
        for (int frame : {0, 1, 5, 11, 20, 21, 40}) {
            backend.setCurrentFrame(frame);
            QVector3D want;
            QVERIFY(valueAt(*track, frame, &want));
            QCOMPARE(shown(backend, id).position, want);
            QCOMPARE(role(backend, id, Backend::PositionRole), want);
            QCOMPARE(backend.get(id).value("position").value<QVector3D>(), want);
            QCOMPARE(backend.selected().value("position").value<QVector3D>(), want);
            QCOMPARE(backend.shownAt(frame)[0].position, want);
        }
        // The rest pose is never touched by showing a frame.
        QCOMPARE(stored(backend, id).position, QVector3D(0, 0, 0));
        backend.setCurrentFrame(11);
        QCOMPARE(shown(backend, id).position, QVector3D(5, 0, 0));
    }

    void scrubbingChangesNothingStored() {
        QTemporaryDir dir;
        Backend backend;
        const int id = movingCube(backend);
        backend.add("sun");
        backend.select(id);
        const QString path = dir.filePath("scrub.omablend");
        QVERIFY(backend.saveAs(path));
        const QByteArray saved = read(path);
        QVERIFY(!backend.dirty());
        const bool couldUndo = backend.canUndo();
        QSignalSpy dirty(&backend, &Backend::dirtyChanged);
        QSignalSpy undo(&backend, &Backend::undoChanged);
        const QVector<SceneObject> before = backend.storedObjects();
        for (int frame = 0; frame <= 40; ++frame)
            backend.setCurrentFrame(frame);
        backend.setCurrentFrame(13);
        QVERIFY(!backend.dirty());
        QCOMPARE(backend.canUndo(), couldUndo);
        QCOMPARE(dirty.count(), 0);
        QCOMPARE(undo.count(), 0);
        QVERIFY(sameScene(backend.storedObjects(), before));
        QCOMPARE(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()), saved);
        // Undo and redo don't move the frame either.
        backend.undo();
        QCOMPARE(backend.currentFrame(), 13);
        backend.redo();
        QCOMPARE(backend.currentFrame(), 13);
    }

    void frameChangeTellsOnlyTheAnimatedRowsAndNeverTheMesh() {
        Backend backend;
        backend.add("sphere");
        const int id = movingCube(backend);
        const int child = backend.add("cone", {1, 0, 0});
        backend.setParent({child}, id);
        backend.add("torus");
        QSignalSpy data(&backend, &QAbstractItemModel::dataChanged);
        QSignalSpy reset(&backend, &QAbstractItemModel::modelReset);
        backend.setCurrentFrame(11);
        QVERIFY(data.count() > 0);
        QSet<int> rows;
        for (const QList<QVariant> &call : std::as_const(data)) {
            const QList<int> roles = call.at(2).value<QList<int>>();
            QVERIFY(!roles.isEmpty());
            QVERIFY(!roles.contains(Backend::MeshRole));
            for (int row = call.at(0).toModelIndex().row(); row <= call.at(1).toModelIndex().row(); ++row)
                rows.insert(row);
        }
        // The keyed cube and the child it carries; not the sphere or torus.
        QCOMPARE(rows, (QSet<int>{rowOf(backend, id), rowOf(backend, child)}));
        QCOMPARE(reset.count(), 0);
        QCOMPARE(shown(backend, child).position, QVector3D(6, 0, 0));
        // A frame that shows the same says nothing.
        backend.setCurrentFrame(40);
        data.clear();
        backend.setCurrentFrame(41);
        QCOMPARE(data.count(), 0);
    }

    void aSceneWithoutKeysSaysNothingOnAFrameChange() {
        Backend backend;
        backend.add("cube");
        QSignalSpy data(&backend, &QAbstractItemModel::dataChanged);
        QSignalSpy selected(&backend, &Backend::selectedChanged);
        backend.setCurrentFrame(50);
        QCOMPARE(data.count(), 0);
        QCOMPARE(selected.count(), 0);
        QCOMPARE(backend.currentFrame(), 50);
    }

    void aPanelEditOnAKeyedChannelIsOneKeyAndOneStep() {
        Backend backend;
        const int id = movingCube(backend);
        backend.setCurrentFrame(11);
        const SceneObject was = stored(backend, id);
        QSignalSpy undo(&backend, &Backend::undoChanged);
        const QVariantMap map = backend.get(id);
        backend.setTransform(id, {5, 2, 0}, map.value("rotation").value<QVector3D>(),
                             map.value("scale").value<QVector3D>());
        QCOMPARE(undo.count(), 1);
        const SceneObject &now = stored(backend, id);
        // One key, at the frame, on position only; the rest pose stays.
        QCOMPARE(keyCount(now), keyCount(was) + 1);
        QCOMPARE(now.tracks.size(), 1);
        QVERIFY(hasKey(now.tracks, Channel::Position, 11));
        QCOMPARE(now.position, was.position);
        QCOMPARE(now.rotation, was.rotation);
        QCOMPARE(shown(backend, id).position, QVector3D(5, 2, 0));
        // A new key is smooth.
        QCOMPARE(backend.keyEase({11}), QString("smooth"));
        backend.undo();
        QVERIFY(stored(backend, id).sameContent(was));
        QCOMPARE(backend.currentFrame(), 11);
        QCOMPARE(shown(backend, id).position, QVector3D(5, 0, 0));
    }

    void anEditOnAKeyKeepsItsEase() {
        Backend backend;
        const int id = movingCube(backend);
        backend.setCurrentFrame(21);
        backend.setTransform(id, {12, 0, 0}, {}, {1, 1, 1});
        QCOMPARE(backend.keyEase({21}), QString("linear"));
        QCOMPARE(trackFor(stored(backend, id).tracks, Channel::Position)->keys.size(), 2);
    }

    void anEditOnAnUnkeyedChannelEditsTheRestOnly() {
        Backend backend;
        const int id = movingCube(backend);
        backend.setCurrentFrame(11);
        const SceneObject was = stored(backend, id);
        backend.setTransform(id, {5, 0, 0}, {0, 30, 0}, {1, 1, 1});
        const SceneObject &now = stored(backend, id);
        QCOMPARE(now.tracks, was.tracks);
        QCOMPARE(now.rotation, QVector3D(0, 30, 0));
        QCOMPARE(now.position, was.position);
        // The colour too.
        backend.setColor(id, QColor("#ff0000"));
        QCOMPARE(stored(backend, id).color, QColor("#ff0000"));
        QCOMPARE(stored(backend, id).tracks, was.tracks);
    }

    void aDragKeysOnceOnCommitAndNothingOnCancel() {
        Backend backend;
        const int id = movingCube(backend);
        backend.setCurrentFrame(11);
        const SceneObject was = stored(backend, id);
        QSignalSpy undo(&backend, &Backend::undoChanged);
        QSignalSpy keys(&backend, &Backend::keysChanged);
        for (int i = 1; i <= 5; ++i) {
            backend.previewTransform(id, {5, float(i), 0}, {0, float(10 * i), 0}, {1, 1, 1});
            // Shown live, stored untouched: no key, no step, not dirty.
            QCOMPARE(shown(backend, id).position, QVector3D(5, float(i), 0));
            QVERIFY(stored(backend, id).sameContent(was));
            QCOMPARE(undo.count(), 0);
        }
        QCOMPARE(keys.count(), 0);
        backend.commitTransform(id);
        QCOMPARE(undo.count(), 1);
        const SceneObject &now = stored(backend, id);
        // One key on position; the turn had no track, so it went to rest.
        QCOMPARE(keyCount(now), keyCount(was) + 1);
        QCOMPARE(now.rotation, QVector3D(0, 50, 0));
        QCOMPARE(shown(backend, id).position, QVector3D(5, 5, 0));

        // Cancelled, nothing at all.
        const SceneObject committed = stored(backend, id);
        undo.clear();
        backend.setCurrentFrame(15);
        const QVector3D at15 = shown(backend, id).position;
        for (int i = 1; i <= 3; ++i)
            backend.previewTransform(id, {0, 0, float(i)}, {}, {1, 1, 1});
        backend.cancelTransform(id);
        QCOMPARE(undo.count(), 0);
        QVERIFY(stored(backend, id).sameContent(committed));
        QCOMPARE(shown(backend, id).position, at15);
    }

    void aMaterialDragKeysOnceOnCommit() {
        Backend backend;
        const int id = backend.add("cube");
        backend.insertKey("metallic");
        backend.setCurrentFrame(10);
        QSignalSpy undo(&backend, &Backend::undoChanged);
        for (double v : {0.2, 0.4, 0.6})
            backend.previewMaterial({id}, "metallic", v);
        QCOMPARE(shown(backend, id).material.metallic, 0.6f);
        QCOMPARE(trackFor(stored(backend, id).tracks, Channel::Metallic)->keys.size(), 1);
        backend.commitMaterial();
        QCOMPARE(undo.count(), 1);
        QCOMPARE(trackFor(stored(backend, id).tracks, Channel::Metallic)->keys.size(), 2);
        QCOMPARE(stored(backend, id).material.metallic, 0.0f);
        // Roughness has no track: the rest value.
        backend.setMaterial({id}, "roughness", 0.1);
        QCOMPARE(stored(backend, id).material.roughness, 0.1f);
        // Dragged back to where it began, a drag keys nothing.
        undo.clear();
        backend.setCurrentFrame(20);
        const float at20 = shown(backend, id).material.metallic;
        backend.previewMaterial({id}, "metallic", 0.9);
        backend.previewMaterial({id}, "metallic", at20);
        backend.commitMaterial();
        QCOMPARE(undo.count(), 0);
        backend.previewMaterial({id}, "metallic", 0.3);
        backend.cancelMaterial();
        QCOMPARE(shown(backend, id).material.metallic, at20);
        QCOMPARE(undo.count(), 0);
    }

    void anEditDuringAHeldDragKeepsTheDrag() {
        // A drag held apart in an animated scene is stored before anything
        // else edits the object, so neither loses the other.
        Backend backend;
        const int id = backend.add("cube");
        backend.insertKey("metallic");
        backend.setCurrentFrame(10);
        backend.previewMaterial({id}, "metallic", 0.7);
        QVERIFY(backend.addModifier(id, "mirror") >= 0);
        QCOMPARE(shown(backend, id).material.metallic, 0.7f);
        QCOMPARE(stored(backend, id).modifiers.size(), 1);
        QVERIFY(hasKey(stored(backend, id).tracks, Channel::Metallic, 10));
        // Hiding the selection keys visibility where it has a track.
        backend.select(id);
        backend.insertKey("visible");
        backend.setCurrentFrame(20);
        backend.select(id);
        backend.hideSelected();
        QVERIFY(stored(backend, id).visible);
        QVERIFY(!shown(backend, id).visible);
        QCOMPARE(backend.selectedCount(), 0);
        backend.setCurrentFrame(10);
        QVERIFY(shown(backend, id).visible);
        backend.showAll();
        QCOMPARE(trackFor(stored(backend, id).tracks, Channel::Visible)->keys.size(), 2);
    }

    void theToolKeysOnlyWhatItMoves() {
        // The tool reads where objects are shown and gives back placements
        // made from them; only the channel it changed may gain a key.
        OrbitCamera camera;
        Backend backend;
        TransformTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        const int id = backend.add("cube", {0, 0.5f, 0});
        QVERIFY(backend.insertKey());
        backend.setCurrentFrame(21);
        backend.setTransform(id, {2, 0.5f, 0}, {0, 90, 0}, {1, 1, 1});
        backend.setCurrentFrame(11);
        const SceneObject before = stored(backend, id);

        QPointF center = camera.project(shown(backend, id).position);
        QVERIFY(tool.begin("grab", center));
        tool.move(center + QPointF(60, 0));
        QCOMPARE(stored(backend, id).tracks, before.tracks);
        tool.confirm();
        const SceneObject grabbed = stored(backend, id);
        QVERIFY(hasKey(grabbed.tracks, Channel::Position, 11));
        QCOMPARE(*trackFor(grabbed.tracks, Channel::Rotation), *trackFor(before.tracks, Channel::Rotation));
        QCOMPARE(*trackFor(grabbed.tracks, Channel::Scale), *trackFor(before.tracks, Channel::Scale));
        QVERIFY(shown(backend, id).position.x() > 1.5f);

        center = camera.project(shown(backend, id).position);
        QVERIFY(tool.begin("rotate", center + QPointF(60, 0)));
        tool.toggleAxis("y");
        tool.move(center + QPointF(0, -60));
        tool.confirm();
        const SceneObject turned = stored(backend, id);
        QVERIFY(hasKey(turned.tracks, Channel::Rotation, 11));
        QCOMPARE(*trackFor(turned.tracks, Channel::Position), *trackFor(grabbed.tracks, Channel::Position));
        QCOMPARE(*trackFor(turned.tracks, Channel::Scale), *trackFor(before.tracks, Channel::Scale));
        const float y = trackFor(turned.tracks, Channel::Rotation)->keys[1].value.y();
        QVERIFY2(std::abs(y - 45) > 1 && std::abs(y - 45) < 180, qPrintable(QString::number(y)));

        // Cancelled, nothing.
        center = camera.project(shown(backend, id).position);
        QVERIFY(tool.begin("scale", center + QPointF(40, 0)));
        tool.move(center + QPointF(80, 0));
        QVERIFY(shown(backend, id).scale.x() > 1.5f);
        tool.cancel();
        QVERIFY(stored(backend, id).sameContent(turned));
        QCOMPARE(shown(backend, id).scale, QVector3D(1, 1, 1));
    }

    void editModeIsTheSameInAnAnimatedScene() {
        // Edit mode works on the stored mesh; a key elsewhere in the scene
        // changes none of it.
        auto run = [](bool animated) {
            Backend backend;
            if (animated) {
                backend.add("sphere", {3, 0, 0});
                backend.insertKey("position");
                backend.setCurrentFrame(9);
                backend.insertKey("position");
            }
            const int id = backend.add("cube");
            backend.setEditing(true);
            QStringList log;
            auto note = [&] {
                const ElementSelection &e = backend.elements();
                log << QString("%1 vertices, %2 faces; %3 %4 %5 picked")
                           .arg(backend.editObject()->mesh.vertices.size())
                           .arg(backend.editObject()->mesh.faces.size())
                           .arg(e.vertices.size())
                           .arg(e.edges.size())
                           .arg(e.faces.size());
            };
            backend.setElementMode("vertex");
            backend.selectElement(0);
            backend.extrude();
            backend.commitTransform(id);
            note();
            backend.setElementMode("edge");
            backend.selectElement(0);
            backend.extrude();
            backend.commitTransform(id);
            note();
            backend.setElementMode("face");
            backend.selectElement(0);
            backend.subdivideElements();
            note();
            backend.undo();
            note();
            backend.undo();
            note();
            return log;
        };
        QCOMPARE(run(true), run(false));
    }

    void colourStrengthFovAndVisibilityKey() {
        Backend backend;
        const int lamp = backend.add("point");
        backend.insertKey("color");
        backend.insertKey("strength");
        const int camera = backend.add("camera");
        backend.insertKey("fov");
        backend.insertKey("visible");
        backend.setCurrentFrame(10);
        backend.setColors({lamp}, QColor("#ff0000"));
        backend.setStrength({lamp}, 50);
        backend.setFieldOfView({camera}, 30);
        backend.setVisible(camera, false);
        QCOMPARE(trackFor(stored(backend, lamp).tracks, Channel::Color)->keys.size(), 2);
        QCOMPARE(trackFor(stored(backend, lamp).tracks, Channel::Strength)->keys.size(), 2);
        QCOMPARE(trackFor(stored(backend, camera).tracks, Channel::FieldOfView)->keys.size(), 2);
        QCOMPARE(trackFor(stored(backend, camera).tracks, Channel::Visible)->keys.size(), 2);
        QCOMPARE(stored(backend, lamp).color, QColor(Qt::white));
        QCOMPARE(stored(backend, lamp).strength, initialStrength("point"));
        QCOMPARE(stored(backend, camera).fieldOfView, 50.0f);
        QVERIFY(stored(backend, camera).visible);
        QCOMPARE(shown(backend, lamp).color, QColor("#ff0000"));
        QCOMPARE(shown(backend, lamp).strength, 50.0f);
        QCOMPARE(backend.activeCamera().value("fieldOfView").toFloat(), 30.0f);
        QVERIFY(!shown(backend, camera).visible);
        backend.setCurrentFrame(1);
        QVERIFY(shown(backend, camera).visible);
        QCOMPARE(backend.activeCamera().value("fieldOfView").toFloat(), 50.0f);
        // An edit that shows what is already shown keys nothing.
        QSignalSpy undo(&backend, &Backend::undoChanged);
        backend.setStrength({lamp}, shown(backend, lamp).strength);
        backend.setVisible(camera, true);
        QCOMPARE(undo.count(), 0);
    }

    void aChildOfAKeyedParentIsCarriedAndEditedWhereShown() {
        Backend backend;
        const int parent = movingCube(backend);
        const int child = backend.add("cone", {1, 0, 0});
        backend.setParent({child}, parent);
        backend.setCurrentFrame(11);
        QCOMPARE(shown(backend, child).position, QVector3D(6, 0, 0));
        QCOMPARE(stored(backend, child).position, QVector3D(1, 0, 0));
        // Put where the user put it, stored back through the parent's carry.
        backend.setTransform(child, {7, 1, 0}, {}, {1, 1, 1});
        QCOMPARE(shown(backend, child).position, QVector3D(7, 1, 0));
        QCOMPARE(stored(backend, child).position, QVector3D(2, 1, 0));
        QVERIFY(stored(backend, child).tracks.isEmpty());
        // Carried on at other frames.
        backend.setCurrentFrame(21);
        QCOMPARE(shown(backend, child).position, QVector3D(12, 1, 0));
        // A keyed child keeps where its keys say, carried by its parent.
        backend.select(child);
        backend.insertKey("position");
        backend.setCurrentFrame(11);
        backend.setTransform(child, {8, 1, 0}, {}, {1, 1, 1});
        QCOMPARE(shown(backend, child).position, QVector3D(8, 1, 0));
        QVERIFY(hasKey(stored(backend, child).tracks, Channel::Position, 11));
        QCOMPARE(stored(backend, child).position, QVector3D(2, 1, 0));
    }

    void aParentKeyEditDoesNotCarryTwice() {
        Backend backend;
        const int parent = movingCube(backend);
        const int child = backend.add("cone", {1, 0, 0});
        backend.setParent({child}, parent);
        backend.setCurrentFrame(1);
        backend.setTransform(parent, {3, 0, 0}, {}, {1, 1, 1});
        QVERIFY(hasKey(stored(backend, parent).tracks, Channel::Position, 1));
        // The parent's rest didn't move, so the child's didn't either: it is
        // carried once, when shown.
        QCOMPARE(stored(backend, child).position, QVector3D(1, 0, 0));
        QCOMPARE(shown(backend, child).position, QVector3D(4, 0, 0));
        // A dragged parent the same.
        backend.previewTransform(parent, {4, 0, 0}, {}, {1, 1, 1});
        QCOMPARE(shown(backend, child).position, QVector3D(5, 0, 0));
        backend.commitTransform(parent);
        QCOMPARE(stored(backend, child).position, QVector3D(1, 0, 0));
        QCOMPARE(shown(backend, child).position, QVector3D(5, 0, 0));
        // The parent's rest turned (no rotation track) carries the child's
        // rest as it always did, and its shown place with it.
        backend.setTransform(parent, {4, 0, 0}, {0, 90, 0}, {1, 1, 1});
        QCOMPARE(stored(backend, parent).rotation, QVector3D(0, 90, 0));
        QVERIFY(close(stored(backend, child).position, QVector3D(0, 0, -1)));
        QVERIFY(close(shown(backend, child).position, QVector3D(4, 0, -1)));
    }

    void bothParentAndChildDraggedTogetherMoveTogether() {
        Backend backend;
        const int parent = movingCube(backend);
        const int child = backend.add("cone", {1, 0, 0});
        backend.setParent({child}, parent);
        backend.setCurrentFrame(11);
        const QVector3D parentAt = shown(backend, parent).position, childAt = shown(backend, child).position;
        const QVector3D step(0, 0, 2);
        backend.previewTransforms({{parent, parentAt + step, {}, {1, 1, 1}}, {child, childAt + step, {}, {1, 1, 1}}});
        backend.commitTransforms();
        QVERIFY(close(shown(backend, child).position, childAt + step));
        // The parent keyed; the child, carried by it, needed nothing.
        QVERIFY(stored(backend, child).tracks.isEmpty());
        QVERIFY(close(stored(backend, child).position, QVector3D(1, 0, 0)));
    }

    void aNudgedSpinStaysUnwrapped() {
        Backend backend;
        const int id = backend.add("cube");
        backend.insertKey("rotation");
        backend.setCurrentFrame(21);
        backend.setTransform(id, {}, {0, 720, 0}, {1, 1, 1});
        backend.setKeyEase({1, 21}, "linear");
        backend.setCurrentFrame(11);
        QCOMPARE(shown(backend, id).rotation, QVector3D(0, 360, 0));
        // A drag gives the turn back wrapped.
        backend.previewTransforms({{id, {}, {0, 5, 0}, {1, 1, 1}}});
        backend.commitTransforms();
        const Track *track = trackFor(stored(backend, id).tracks, Channel::Rotation);
        QCOMPARE(track->keys.size(), 3);
        QCOMPARE(track->keys[1].frame, 11);
        QCOMPARE(track->keys[1].value, QVector3D(0, 365, 0));
        QCOMPARE(track->keys[2].value, QVector3D(0, 720, 0));
        // Typed numbers are kept as typed.
        backend.setTransform(id, {}, {0, 5, 0}, {1, 1, 1});
        QCOMPARE(trackFor(stored(backend, id).tracks, Channel::Rotation)->keys[1].value, QVector3D(0, 5, 0));
    }

    void insertKeyTakesWhatIsShownBackThroughTheParent() {
        Backend backend;
        const int parent = movingCube(backend);
        const int child = backend.add("cone", {1, 2, 3});
        backend.setParent({child}, parent);
        backend.setCurrentFrame(11);
        backend.select(child);
        QSignalSpy undo(&backend, &Backend::undoChanged);
        QVERIFY(backend.insertKey());
        QCOMPARE(undo.count(), 1);
        const SceneObject &object = stored(backend, child);
        QCOMPARE(object.tracks.size(), 3);
        QCOMPARE(trackFor(object.tracks, Channel::Position)->keys[0].value, QVector3D(1, 2, 3));
        QCOMPARE(shown(backend, child).position, QVector3D(6, 2, 3));
        // Again at the same frame changes nothing, so no step.
        QVERIFY(!backend.insertKey());
        QCOMPARE(undo.count(), 1);
        // A light gets no scale key; a channel it can't have is passed over.
        const int lamp = backend.add("sun");
        QVERIFY(backend.insertKey());
        QVERIFY(!trackFor(stored(backend, lamp).tracks, Channel::Scale));
        QVERIFY(!backend.insertKey("fov"));
        QVERIFY(!backend.insertKey("nonsense"));
    }

    void keyStateFollowsSelectionAndFrame() {
        Backend backend;
        const int a = movingCube(backend);
        const int b = backend.add("sphere");
        backend.setCurrentFrame(5);
        backend.insertKey("color");
        backend.select(a);
        QCOMPARE(backend.keyFrames(), (QList<int>{1, 21}));
        QCOMPARE(backend.otherKeyFrames(), (QList<int>{5}));
        backend.setCurrentFrame(21);
        QVERIFY(backend.keyedAtFrame());
        QVariantMap channels = backend.channelKeys();
        QCOMPARE(channels.value("position").toString(), QString("keyed"));
        QCOMPARE(channels.value("rotation").toString(), QString());
        QVERIFY(channels.contains("metallic"));
        QVERIFY(!channels.contains("fov"));
        backend.setCurrentFrame(11);
        QVERIFY(!backend.keyedAtFrame());
        QCOMPARE(backend.channelKeys().value("position").toString(), QString("animated"));
        backend.selectObjects({a, b});
        QCOMPARE(backend.keyFrames(), (QList<int>{1, 5, 21}));
        QCOMPARE(backend.otherKeyFrames(), QList<int>());
        QVERIFY(backend.animated());
        backend.select(-1);
        QVERIFY(backend.channelKeys().isEmpty());
    }

    // Four numbers from the window, set at once or pulled about first.
    void aCurveIsPulledAsADrag() {
        Backend backend;
        const int id = movingCube(backend);
        const int other = backend.add("cube");
        backend.setKeyAt(other, "position", 1, {0, 0, 0});
        backend.setKeyAt(other, "position", 21, {4, 0, 0});
        const int still = backend.add("cube");
        backend.selectObjects({id, other, still}, id);
        backend.setKeyEase({1}, "linear");
        backend.setCurrentFrame(5);
        const auto x = [&](int which) { return backend.get(which).value("position").value<QVector3D>().x(); };
        for (const char *wrong : {"", "sideways", "[1, 2]", "[2, 0, 0, 1]", "[0, 0, 0, ", "{}"}) {
            QVERIFY(!backend.setKeyEase({1}, wrong));
            backend.previewKeyEase({1}, wrong);
            QVERIFY(!backend.easeCurve(wrong).value("points").toList().isEmpty());
        }
        const QByteArray before = sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing());
        const float was = x(id), otherWas = x(other);
        backend.previewKeyEase({1}, "[0, 1, 0, 1]");
        QVERIFY(x(id) > was + 1);
        QVERIFY(x(other) > otherWas + 1);
        backend.previewKeyEase({1}, "[1, 0, 1, 0]");
        QVERIFY(x(id) < was);
        backend.cancelKeyEase();
        QCOMPARE(x(id), was);
        QCOMPARE(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()), before);
        // Pulled away and back again is no step.
        const QString old = backend.keyEase({1});
        backend.previewKeyEase({1}, "[1, 0, 1, 0]");
        backend.previewKeyEase({1}, old);
        backend.commitKeyEase();
        QCOMPARE(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()), before);
        backend.previewKeyEase({1}, "[0, 1, 0, 1]");
        backend.previewKeyEase({1}, "[0.3, 0, 0.1, 1]");
        backend.commitKeyEase();
        QCOMPARE(backend.keyEase({1}), QString("[0.3, 0, 0.1, 1]"));
        backend.undo();
        QCOMPARE(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()), before);
        QVERIFY(backend.setKeyEase({1, 21}, "[0.7, 0, 0.1, 1]"));
        QCOMPARE(backend.keyEase({1, 21}), QString("[0.7, 0, 0.1, 1]"));
        const QVariantMap curve = backend.easeCurve("[0.7, 0, 0.1, 1]");
        QCOMPARE(curve.value("handles").toList(), (QVariantList{0.7, 0.0, 0.1, 1.0}));
        QCOMPARE(curve.value("points").toList().first().toPointF(), QPointF(0, 0));
        QCOMPARE(curve.value("points").toList().last().toPointF(), QPointF(1, 1));
    }

    // An agent's curve, and an ease with no button, through all that is done to
    // keys in the window.
    void aCurveIsKeptInTheWindow() {
        Backend backend;
        const int id = movingCube(backend);
        const Ease own(0.68f, -0.6f, 0.32f, 1.6f);
        QVERIFY(backend.setKeyAt(id, "position", 1, {0, 0, 0}, easeToJson(own)));
        QVERIFY(backend.setKeyAt(id, "position", 21, {10, 0, 0}, "elastic"));
        backend.select(id);
        const auto easeAt = [&](int frame) {
            for (const SceneObject &object : backend.storedObjects())
                if (backend.selectedIds().contains(object.id))
                    for (const Key &key : object.tracks[0].keys)
                        if (key.frame == frame)
                            return key.ease;
            return Ease(Ease::Constant);
        };
        QCOMPARE(backend.keyEase({1}), QString("[0.68, -0.6, 0.32, 1.6]"));
        QCOMPARE(backend.keyEase({21}), QString("elastic"));
        QCOMPARE(backend.keyEase({1, 21}), QString());
        QVERIFY(backend.moveKeys({1}, 4));
        QCOMPARE(easeAt(5), own);
        QVERIFY(backend.copyKeys({5}, 30));
        QCOMPARE(easeAt(35), own);
        QCOMPARE(backend.keyEase({5, 35}), QString("[0.68, -0.6, 0.32, 1.6]"));
        // Another place at the key, dragged there or keyed anew.
        backend.setCurrentFrame(5);
        backend.setTransform(id, {1, 2, 3}, {}, {1, 1, 1});
        backend.insertKey("position");
        QCOMPARE(easeAt(5), own);
        QVERIFY(backend.retimeKeys("shift", 1, 1, 3, false, false).value("ok").toBool());
        QCOMPARE(easeAt(8), own);
        const int copy = backend.duplicate(id);
        backend.select(copy);
        QCOMPARE(easeAt(8), own);
        QCOMPARE(easeAt(38), own);
        backend.select(id);
        // One of the buttons takes its place, and undo gives it back.
        QVERIFY(backend.setKeyEase({8}, "linear"));
        QCOMPARE(easeAt(8), Ease(Ease::Linear));
        backend.undo();
        QCOMPARE(easeAt(8), own);
    }

    void keyActionsMoveCopyDeleteAndEase() {
        Backend backend;
        const int id = movingCube(backend);
        backend.select(id);
        QSignalSpy undo(&backend, &Backend::undoChanged);
        // Moved onto each other's frames, both arrive.
        QVERIFY(backend.moveKeys({1, 21}, 20));
        QCOMPARE(backend.keyFrames(), (QList<int>{21, 41}));
        QCOMPARE(undo.count(), 1);
        QVERIFY(backend.copyKeys({21}, -10));
        QCOMPARE(backend.keyFrames(), (QList<int>{11, 21, 41}));
        // A target out of range changes nothing, and makes no step.
        QVERIFY(!backend.moveKeys({11}, -100));
        QVERIFY(!backend.moveKeys({11}, 0));
        QCOMPARE(undo.count(), 2);
        QVERIFY(backend.setKeyEase({11, 21}, "constant"));
        QCOMPARE(backend.keyEase({11, 21}), QString("constant"));
        QCOMPARE(backend.keyEase({11, 41}), QString());
        QVERIFY(!backend.setKeyEase({11}, "constant"));
        QVERIFY(!backend.setKeyEase({11}, "bouncy"));
        QVERIFY(backend.deleteKeys({11, 41}));
        QCOMPARE(backend.keyFrames(), (QList<int>{21}));
        QVERIFY(!backend.deleteKeys({11}));
        QCOMPARE(undo.count(), 4);
        backend.undo();
        QCOMPARE(backend.keyFrames(), (QList<int>{11, 21, 41}));
        // Jumps between keys.
        backend.setCurrentFrame(15);
        QVERIFY(backend.nextKey());
        QCOMPARE(backend.currentFrame(), 21);
        QVERIFY(backend.previousKey());
        QCOMPARE(backend.currentFrame(), 11);
        QVERIFY(!backend.previousKey());
        QCOMPARE(backend.currentFrame(), 11);
        // Removing at the frame, by channel and all.
        backend.setCurrentFrame(21);
        QVERIFY(!backend.removeKey("rotation"));
        QVERIFY(backend.removeKey("position"));
        QCOMPARE(backend.keyFrames(), (QList<int>{11, 41}));
        backend.setCurrentFrame(41);
        QVERIFY(backend.removeKey());
        QCOMPARE(backend.keyFrames(), (QList<int>{11}));
    }

    void clearingKeepsThePoseAtTheFrame() {
        Backend backend;
        const int parent = movingCube(backend);
        const int child = backend.add("cone", {1, 0, 0});
        backend.setParent({child}, parent);
        backend.select(parent);
        backend.setCurrentFrame(11);
        QVERIFY(backend.clearAnimation());
        QVERIFY(stored(backend, parent).tracks.isEmpty());
        QCOMPARE(stored(backend, parent).position, QVector3D(5, 0, 0));
        QCOMPARE(shown(backend, child).position, QVector3D(6, 0, 0));
        QVERIFY(!backend.animated());
        QVERIFY(!backend.clearAnimation());
        backend.undo();
        QVERIFY(backend.animated());
        QCOMPARE(stored(backend, child).position, QVector3D(1, 0, 0));
    }

    void duplicateCopiesTracksNudged() {
        Backend backend;
        const int id = movingCube(backend);
        const int copy = backend.duplicate(id);
        const Track *track = trackFor(stored(backend, copy).tracks, Channel::Position);
        QVERIFY(track);
        QCOMPARE(track->keys[1].value, QVector3D(10.5f, 0, 0.5f));
        backend.setCurrentFrame(21);
        QCOMPARE(shown(backend, copy).position, QVector3D(10.5f, 0, 0.5f));
        backend.select(id);
        const QList<int> copies = backend.duplicateSelected();
        QCOMPARE(stored(backend, copies[0]).tracks.size(), 1);
    }

    void timingIsAStepAndSaved() {
        Backend backend;
        backend.add("cube");
        QSignalSpy timing(&backend, &Backend::timingChanged);
        backend.setFps(30);
        backend.setFrameRange(10, 50);
        QCOMPARE(timing.count(), 2);
        QCOMPARE(backend.fps(), 30);
        QCOMPARE(backend.firstFrame(), 10);
        QCOMPARE(backend.lastFrame(), 50);
        QVERIFY(backend.dirty());
        // Clamped as clamped() clamps.
        backend.setFps(1000);
        QCOMPARE(backend.fps(), Timing::maxFps);
        backend.setLastFrame(3);
        QCOMPARE(backend.lastFrame(), 10);
        backend.setCurrentFrame(7);
        backend.undo();
        backend.undo();
        QCOMPARE(backend.fps(), 30);
        QCOMPARE(backend.lastFrame(), 50);
        backend.undo();
        backend.undo();
        QCOMPARE(backend.timing(), Timing());
        QCOMPARE(backend.currentFrame(), 7);
        // The same again is no step.
        QSignalSpy undo(&backend, &Backend::undoChanged);
        backend.setFps(24);
        QCOMPARE(undo.count(), 0);
        // Frames are held to the limits, not to the range.
        backend.setCurrentFrame(500);
        QCOMPARE(backend.currentFrame(), 500);
        backend.setCurrentFrame(-5);
        QCOMPARE(backend.currentFrame(), Timing::minFrame);
        backend.setCurrentFrame(Timing::maxFrame + 10);
        QCOMPARE(backend.currentFrame(), Timing::maxFrame);
    }

    void playbackFollowsTheClock() {
        Backend backend;
        backend.add("cube");
        backend.setFrameRange(1, 48);
        qint64 clock = 1000;
        backend.setClock([&clock] { return clock; });
        QVERIFY(!backend.playTimerActive());
        // From outside the range, it starts at the first frame.
        backend.setCurrentFrame(100);
        backend.setPlaying(true);
        QVERIFY(backend.playTimerActive());
        QCOMPARE(backend.currentFrame(), 1);
        clock += 500; // 12 frames at 24 fps
        backend.tick();
        QCOMPARE(backend.currentFrame(), 13);
        clock += 10; // within the frame
        backend.tick();
        QCOMPARE(backend.currentFrame(), 13);
        clock += 2000; // 48 more: past the last, round to the first
        backend.tick();
        QCOMPARE(backend.currentFrame(), 13);
        // Moved by hand, it goes on from there.
        backend.setCurrentFrame(40);
        clock += 125; // 3 frames
        backend.tick();
        QCOMPARE(backend.currentFrame(), 43);
        // Without loop it stops at the last frame.
        backend.setLoop(false);
        clock += 1000;
        backend.tick();
        QCOMPARE(backend.currentFrame(), 48);
        QVERIFY(!backend.playing());
        QVERIFY(!backend.playTimerActive());
        // Playing doesn't make steps or dirty the scene.
        QVERIFY(backend.dirty());
        // Edit mode stops it and won't let it start.
        backend.setLoop(true);
        backend.setPlaying(true);
        QVERIFY(backend.playing());
        backend.setEditing(true);
        QVERIFY(!backend.playing());
        backend.setPlaying(true);
        QVERIFY(!backend.playing());
        backend.setEditing(false);
        // A drag stops it.
        backend.togglePlaying();
        QVERIFY(backend.playing());
        backend.previewTransform(backend.selectedId(), {1, 0, 0}, {}, {1, 1, 1});
        QVERIFY(!backend.playing());
        backend.cancelTransform(backend.selectedId());
    }

    void newAndOpenGoBackToTheFirstFrame() {
        QTemporaryDir dir;
        Backend backend;
        movingCube(backend);
        backend.setFrameRange(5, 60);
        const QString path = dir.filePath("first.omablend");
        QVERIFY(backend.saveAs(path));
        backend.setCurrentFrame(30);
        QVERIFY(backend.open(path));
        QCOMPARE(backend.currentFrame(), 5);
        QCOMPARE(backend.firstFrame(), 5);
        QVERIFY(!backend.dirty());
        backend.setCurrentFrame(30);
        backend.newScene();
        QCOMPARE(backend.currentFrame(), 1);
        QCOMPARE(backend.timing(), Timing());
        QVERIFY(!backend.animated());
    }

    void fileRoundTripsAnimation() {
        QTemporaryDir dir;
        Backend backend;
        const int id = movingCube(backend);
        backend.insertKey("visible");
        backend.insertKey("metallic");
        backend.setFps(30);
        const QString path = dir.filePath("anim.omablend");
        QVERIFY(backend.saveAs(path));
        const QByteArray bytes = read(path);
        const QJsonObject root = QJsonDocument::fromJson(bytes).object();
        QCOMPARE(root.value("animation").toObject(), (QJsonObject{{"first", 1}, {"last", 120}, {"fps", 30}}));
        const QJsonArray tracks = root.value("objects").toArray()[0].toObject().value("tracks").toArray();
        QCOMPARE(tracks.size(), 3);
        QCOMPARE(tracks[0].toObject().value("channel").toString(), QString("position"));
        QCOMPARE(tracks[0].toObject().value("keys").toArray()[1].toObject(),
                 (QJsonObject{{"frame", 21}, {"value", QJsonArray{10, 0, 0}}, {"ease", "linear"}}));
        QCOMPARE(tracks[2].toObject().value("keys").toArray()[0].toObject().value("value"), QJsonValue(1));

        Backend again;
        QVERIFY(again.open(path));
        QVERIFY(sameScene(again.storedObjects(), backend.storedObjects()));
        QCOMPARE(again.timing(), backend.timing());
        const QString copy = dir.filePath("copy.omablend");
        QVERIFY(again.saveAs(copy));
        QCOMPARE(read(copy), bytes);
        QCOMPARE(stored(again, again.storedObjects()[0].id).tracks, stored(backend, id).tracks);
    }

    void fileWithoutAnimationIsWrittenAsBefore() {
        // A sample from before animation (written by hand, so laid out
        // otherwise) once saved is written back byte for byte, with neither
        // new field; and its save is just what saving wrote before there
        // was animation, which is the writer with no timing.
        for (const char *name : {"../docs/showcase.omablend", "../docs/table-legs.omablend"}) {
            const QString sample = QFINDTESTDATA(name);
            QVERIFY(!sample.isEmpty());
            QTemporaryDir dir;
            Backend backend;
            QVERIFY(backend.open(sample));
            const QString first = dir.filePath("first.omablend"), second = dir.filePath("second.omablend");
            QVERIFY(backend.saveAs(first));
            Backend again;
            QVERIFY(again.open(first));
            QVERIFY(again.saveAs(second));
            QCOMPARE(read(second), read(first));
            QVERIFY(!read(first).contains("\"animation\""));
            QVERIFY(!read(first).contains("\"tracks\""));
            QCOMPARE(read(first), sceneToJson(backend.storedObjects(), backend.renderSettings()));
        }
    }

    void fileRefusals_data() {
        QTest::addColumn<QJsonObject>("scene");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QStringList>("args");
        auto withTracks = [](const QJsonArray &tracks) { return sceneWith({{"tracks", tracks}}); };
        const QJsonArray position{key(1, QJsonArray{0, 0, 0})};
        QTest::newRow("unknown channel") << withTracks({track("wobble", position)}) << int(SceneError::UnknownChannel)
                                         << QStringList{"1", "1", "wobble"};
        QTest::newRow("unknown ease") << withTracks({track("position", {key(1, QJsonArray{0, 0, 0}, "bouncy")})})
                                      << int(SceneError::UnknownEase) << QStringList{"1", "1", "1", "bouncy"};
        auto withEase = [&](const QJsonValue &ease) {
            return withTracks({track("position", {QJsonObject{{"frame", 1}, {"value", QJsonArray{0, 0, 0}}, {"ease", ease}}})});
        };
        QTest::newRow("curve of three") << withEase(QJsonArray{0.1, 0, 1}) << int(SceneError::BadCurve) << QStringList{"1", "1", "1"};
        QTest::newRow("curve that goes back in time") << withEase(QJsonArray{0.1, 0, 1.5, 1}) << int(SceneError::BadCurve) << QStringList{"1", "1", "1"};
        QTest::newRow("curve not of numbers") << withEase(QJsonArray{0.1, 0, "1", 1}) << int(SceneError::BadCurve) << QStringList{"1", "1", "1"};
        QTest::newRow("ease that is neither") << withEase(7) << int(SceneError::BadKey) << QStringList{"1", "1", "1", "ease"};
        QTest::newRow("channel the object can't have")
            << withTracks({track("fov", {key(1, 50)})}) << int(SceneError::UnfitChannel)
            << QStringList{"1", "cube", "fov"};
        QTest::newRow("duplicate channel") << withTracks({track("position", position), track("position", position)})
                                           << int(SceneError::DuplicateChannel) << QStringList{"1", "position"};
        QTest::newRow("duplicate frame")
            << withTracks({track("position", {key(1, QJsonArray{0, 0, 0}), key(1, QJsonArray{1, 0, 0})})})
            << int(SceneError::UnsortedKeys) << QStringList{"1", "1", "2"};
        QTest::newRow("unsorted frames")
            << withTracks({track("position", {key(5, QJsonArray{0, 0, 0}), key(2, QJsonArray{1, 0, 0})})})
            << int(SceneError::UnsortedKeys) << QStringList{"1", "1", "2"};
        QTest::newRow("frame out of range") << withTracks({track("position", {key(100001, QJsonArray{0, 0, 0})})})
                                            << int(SceneError::BadKey) << QStringList{"1", "1", "1", "frame"};
        QTest::newRow("negative frame") << withTracks({track("position", {key(-1, QJsonArray{0, 0, 0})})})
                                        << int(SceneError::BadKey) << QStringList{"1", "1", "1", "frame"};
        QTest::newRow("fractional frame")
            << withTracks({track("position", {QJsonObject{{"frame", 1.5}, {"value", QJsonArray{0, 0, 0}}}})})
            << int(SceneError::BadKey) << QStringList{"1", "1", "1", "frame"};
        QTest::newRow("short value") << withTracks({track("position", {key(1, QJsonArray{0, 0})})})
                                     << int(SceneError::BadKey) << QStringList{"1", "1", "1", "value"};
        QTest::newRow("scalar as list") << withTracks({track("metallic", {key(1, QJsonArray{0, 0, 0})})})
                                        << int(SceneError::BadKey) << QStringList{"1", "1", "1", "value"};
        QTest::newRow("value not a number") << withTracks({track("position", {key(1, QJsonArray{0, "x", 0})})})
                                            << int(SceneError::BadKey) << QStringList{"1", "1", "1", "value"};
        QTest::newRow("value out of range") << withTracks({track("roughness", {key(1, 2)})}) << int(SceneError::BadKey)
                                            << QStringList{"1", "1", "1", "value"};
        QTest::newRow("visible not 0 or 1") << withTracks({track("visible", {key(1, 0.5)})}) << int(SceneError::BadKey)
                                            << QStringList{"1", "1", "1", "value"};
        QTest::newRow("no keys") << withTracks({track("position", {})}) << int(SceneError::BadTrack)
                                 << QStringList{"1", "1", "keys"};
        QTest::newRow("no channel") << withTracks({QJsonObject{{"keys", position}}}) << int(SceneError::BadTrack)
                                    << QStringList{"1", "1", "channel"};
        QTest::newRow("tracks not a list") << sceneWith({{"tracks", 3}}) << int(SceneError::BadField)
                                           << QStringList{"1", "tracks"};
        QJsonArray many;
        for (int frame = 0; frame <= maxKeysPerTrack; ++frame)
            many << key(frame, 0.5);
        QTest::newRow("too many keys") << withTracks({track("metallic", many)}) << int(SceneError::TooManyKeys)
                                       << QStringList{"1", "1", QString::number(maxKeysPerTrack)};
        QTest::newRow("fps out of limits") << sceneWith({}, {{"animation", QJsonObject{{"fps", 500}}}})
                                           << int(SceneError::BadAnimation) << QStringList{"fps"};
        QTest::newRow("first out of limits") << sceneWith({}, {{"animation", QJsonObject{{"first", -1}}}})
                                             << int(SceneError::BadAnimation) << QStringList{"first"};
        QTest::newRow("last before first")
            << sceneWith({}, {{"animation", QJsonObject{{"first", 50}, {"last", 10}}}}) << int(SceneError::BadAnimation)
            << QStringList{"last"};
        QTest::newRow("animation not an object") << sceneWith({}, {{"animation", 24}}) << int(SceneError::BadAnimation)
                                                 << QStringList{"animation"};
    }

    void fileRefusals() {
        QFETCH(QJsonObject, scene);
        QFETCH(int, kind);
        QFETCH(QStringList, args);
        QVector<SceneObject> objects;
        SceneError error;
        QVERIFY(!sceneFromJson(QJsonDocument(scene).toJson(), &objects, &error));
        QCOMPARE(int(error.kind), kind);
        QCOMPARE(error.args, args);
        // And the window says it in a sentence naming the file.
        QTemporaryDir dir;
        const QString path = dir.filePath("bad.omablend");
        QVERIFY(write(path, QJsonDocument(scene).toJson()));
        Backend backend;
        QVERIFY(!backend.open(path));
        QVERIFY(backend.error().startsWith("bad.omablend: "));
    }

    void fileAcceptsWhatItMayLeaveOut() {
        // An ease left out is smooth, visible may be true or false, tracks
        // in any order read in channel order, a key may lie outside the
        // range, and the camera's fov fits a camera.
        QJsonObject scene = sceneWith(
            {{"tracks", QJsonArray{track("visible", {key(0, false), key(500, true)}),
                                   track("position", {QJsonObject{{"frame", 3}, {"value", QJsonArray{1, 2, 3}}}})}}},
            {{"animation", QJsonObject{{"last", 200}}}});
        QJsonArray objects = scene.value("objects").toArray();
        QJsonObject camera = objects[1].toObject();
        camera.insert("tracks", QJsonArray{track("fov", {key(1, 30), key(10, 60, "linear")})});
        objects[1] = camera;
        scene.insert("objects", objects);
        QVector<SceneObject> read;
        SceneError error;
        Timing timing;
        QVERIFY(sceneFromJson(QJsonDocument(scene).toJson(), &read, &error, nullptr, &timing));
        QCOMPARE(timing.last, 200);
        QCOMPARE(timing.first, 1);
        QCOMPARE(read[0].tracks.size(), 2);
        QCOMPARE(read[0].tracks[0].channel, Channel::Position);
        QCOMPARE(read[0].tracks[0].keys[0].ease, Ease::Smooth);
        QCOMPARE(read[0].tracks[1].keys[1].value.x(), 1.0f);
        QCOMPARE(trackFor(read[1].tracks, Channel::FieldOfView)->keys[1].ease, Ease::Linear);
    }

    void manyObjectsScrubQuickly() {
        // 500 objects, each keyed, half of them carried by a keyed parent:
        // a frame must be shown well within a display refresh.
        Backend backend;
        int parent = -1;
        for (int i = 0; i < 500; ++i) {
            const int id = backend.add("cube", {float(i % 25), 0, float(i / 25)});
            backend.insertKey("position");
            if (i % 2 && parent > 0)
                backend.setParent({id}, parent);
            else
                parent = id;
        }
        backend.setCurrentFrame(40);
        backend.selectAll();
        QVERIFY(backend.insertKey());
        // The first draws in a view would read every row, as here.
        QElapsedTimer timer;
        timer.start();
        for (int frame = 1; frame <= 60; ++frame) {
            backend.setCurrentFrame(frame);
            for (int row = 0; row < backend.count(); ++row)
                backend.data(backend.index(row), Backend::PositionRole);
        }
        const double perFrame = timer.elapsed() / 60.0;
        qInfo("%.2f ms a frame for 500 objects", perFrame);
        QVERIFY2(perFrame < 16, qPrintable(QString("%1 ms a frame").arg(perFrame)));
    }
};

QTEST_MAIN(KeyframeTests)
#include "keyframe_tests.moc"
