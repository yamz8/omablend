// Bones (see bones.h): objects with a length in place of a mesh.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "bones.h"
#include "describe.h"
#include "gltfexport.h"
#include "gltfstage.h"
#include "lights.h"
#include "look.h"
#include "picking.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
QJsonArray apply(Backend &backend, const char *ops, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"'));
    if (!document.isArray())
        qFatal("not JSON: %s", ops);
    Backend copy;
    copy.startFrom(backend);
    const bool ok = applyOps(copy, document.array(), &results, &why, &failedAt);
    if (ok)
        backend.takeFrom(copy, int(document.array().size()));
    if (error)
        *error = why;
    else if (!ok)
        qWarning("%s", qPrintable(why));
    return ok ? results : QJsonArray();
}
const SceneObject &named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return object;
    qFatal("No object named %s", qPrintable(name));
}
const SceneObject &named(const Backend &backend, const QString &name) { return named(backend.storedObjects(), name); }
QVector3D tailOf(const SceneObject &bone) { return boneTail(bone.position, bone.rotation, bone.scale, bone.length); }
bool near(const QVector3D &a, const QVector3D &b, float off = 1e-4f) { return (a - b).length() < off; }
#define COMPARE_AT(actual, wantX, wantY, wantZ) \
    do { const QVector3D at = (actual); \
        QVERIFY2(near(at, QVector3D(wantX, wantY, wantZ)), qPrintable(QString("%1 %2 %3").arg(at.x()).arg(at.y()).arg(at.z()))); } while (false)

const char *const legs = R"([{'op': 'skeleton', 'mirror': true, 'bones': [
    {'name': 'Hips', 'head': [0, 1, 0], 'tail': [0, 1.2, 0]},
    {'name': 'Shin.L', 'parent': 'Thigh.L', 'tail': [0.1, 0.1, 0]},
    {'name': 'Thigh.L', 'parent': 'Hips', 'head': [0.1, 1, 0], 'tail': [0.1, 0.55, 0.02]}]}])";
} // namespace

class BonesTests : public QObject {
    Q_OBJECT

private slots:
    // A positive turn about a bone's own X swings its tail to the front,
    // whichever way it points.
    void turnsToTheFront_data() {
        QTest::addColumn<QVector3D>("way");
        QTest::newRow("up") << QVector3D(0, 1, 0);
        QTest::newRow("down") << QVector3D(0, -1, 0);
        QTest::newRow("left") << QVector3D(1, 0, 0);
        QTest::newRow("right") << QVector3D(-1, 0, 0);
        QTest::newRow("slanting") << QVector3D(0.3f, -2, 0.4f);
        QTest::newRow("foot") << QVector3D(0.1f, -0.3f, 1);
    }
    void turnsToTheFront() {
        QFETCH(QVector3D, way);
        const QQuaternion rest = QQuaternion::fromEulerAngles(boneRotation(way));
        QVERIFY(near(rest.rotatedVector({0, 1, 0}), way.normalized()));
        const QVector3D bent = (rest * QQuaternion::fromEulerAngles(20, 0, 0)).rotatedVector({0, 1, 0});
        QVERIFY2(bent.z() > way.normalized().z(), qPrintable(QString::number(bent.z())));
        // Straight at the front, that is up.
        const QQuaternion ahead = QQuaternion::fromEulerAngles(boneRotation({0, 0, 1}));
        QVERIFY(near(ahead.rotatedVector({0, 1, 0}), {0, 0, 1}));
        QVERIFY((ahead * QQuaternion::fromEulerAngles(20, 0, 0)).rotatedVector({0, 1, 0}).y() > 0.3f);
        // The roll turns it about itself, and its way stays.
        QVERIFY(near(QQuaternion::fromEulerAngles(boneRotation(way, 35)).rotatedVector({0, 1, 0}), way.normalized()));
    }

    void namesTheOtherSide() {
        QCOMPARE(otherSide("Hand.L"), QString("Hand.R"));
        QCOMPARE(otherSide("Hand.R"), QString("Hand.L"));
        QCOMPARE(otherSide("finger_l.003"), QString("finger_r.003"));
        QCOMPARE(otherSide("mixamorig:LeftArm"), QString("mixamorig:RightArm"));
        QCOMPARE(otherSide("Hand Right"), QString("Hand Left"));
        for (const char *none : {"Hips", "Skull", "Bright", "Leftover", "", "L", "Tail"})
            QCOMPARE(otherSide(none), QString());
    }

    void isAnObjectWithoutAMesh() {
        Backend backend;
        const int id = backend.add(boneKind, {1, 0.5f, 2});
        QVERIFY(id > 0);
        const SceneObject bone = named(backend, "Bone");
        QVERIFY(bone.isBone() && !bone.hasMesh() && !bone.isLight() && !bone.isCamera() && bone.hasScale() && !bone.isExported());
        QVERIFY(bone.meshId.isEmpty() && bone.materialId.isEmpty() && bone.mesh.isEmpty());
        COMPARE_AT(bone.position, 1, 0, 2);
        COMPARE_AT(tailOf(bone), 1, 1, 2);
        backend.setBoneLength({id}, 0.25);
        QCOMPARE(named(backend, "Bone").length, 0.25f);
        QCOMPARE(backend.selected().value("length").toDouble(), 0.25);
        QCOMPARE(backend.activeCameraId(), -1);
        QCOMPARE(backend.lightCount(), 0);
        // The next goes on from its end and is its child.
        const int next = backend.addBoneAfter(id);
        QCOMPARE(backend.parentOf(next), id);
        COMPARE_AT(named(backend, "Bone 2").position, 1, 0.25f, 2);
        backend.undo();
        backend.undo();
        QCOMPARE(named(backend, "Bone").length, 1.0f);
        // What has no surface takes none of what a surface has.
        QCOMPARE(backend.addModifier(id, "array"), -1);
    }

    void isAddedByItsEnds() {
        Backend backend;
        const QJsonArray results = apply(backend, "[{'op': 'add', 'kind': 'bone', 'name': 'Neck', 'head': [0, 1, 0], 'tail': [0, 1.2, 0.1]}]");
        QCOMPARE(results.size(), 1);
        COMPARE_AT(named(backend, "Neck").position, 0, 1, 0);
        COMPARE_AT(tailOf(named(backend, "Neck")), 0, 1.2f, 0.1f);
        apply(backend, "[{'op': 'set', 'object': 'Neck', 'length': 2, 'scale': 0.5}]");
        QCOMPARE(named(backend, "Neck").length, 2.0f);
        QVERIFY(near(tailOf(named(backend, "Neck")), QVector3D(0, 1, 0) + QVector3D(0, 0.2f, 0.1f).normalized()));
        QString error;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'tail': [0, 1, 0]}]", &error);
        QVERIFY2(error.contains("\"tail\" is for a bone, and this is a cube"), qPrintable(error));
        apply(backend, "[{'op': 'add', 'kind': 'bone', 'head': [0, 1, 0]}]", &error);
        QVERIFY2(error.contains("give tail"), qPrintable(error));
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'length': 2}]", &error);
        QVERIFY2(error.contains("length is for bones"), qPrintable(error));
        apply(backend, "[{'op': 'set', 'object': 'Neck', 'color': '#ff0000'}]", &error);
        QVERIFY2(error.contains("Neck\" is a bone"), qPrintable(error));
    }

    void makesASkeleton() {
        Backend backend;
        const QJsonArray results = apply(backend, legs);
        QCOMPARE(results.first()["objects"].toArray().size(), 5);
        COMPARE_AT(named(backend, "Shin.L").position, 0.1f, 0.55f, 0.02f);
        COMPARE_AT(named(backend, "Shin.R").position, -0.1f, 0.55f, 0.02f);
        COMPARE_AT(tailOf(named(backend, "Shin.R")), -0.1f, 0.1f, 0);
        QCOMPARE(backend.parentOf(named(backend, "Shin.R").id), named(backend, "Thigh.R").id);
        QCOMPARE(backend.parentOf(named(backend, "Thigh.R").id), named(backend, "Hips").id);
        QCOMPARE(backend.parentOf(named(backend, "Hips").id), -1);
        // As one step.
        backend.undo();
        QCOMPARE(backend.count(), 0);
    }

    void saysWhatIsWrongWithASkeleton_data() {
        QTest::addColumn<QString>("bones");
        QTest::addColumn<QString>("said");
        QTest::newRow("none") << "[]" << "at least one";
        QTest::newRow("no tail") << "[{'name': 'A', 'head': [0, 0, 0]}]" << "\"A\" has no tail";
        QTest::newRow("no head") << "[{'name': 'A', 'tail': [0, 1, 0]}]" << "\"A\" has no head";
        QTest::newRow("twice") << "[{'name': 'A', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'A', 'head': [0, 0, 0], 'tail': [0, 1, 0]}]" << "there twice";
        QTest::newRow("no such parent") << "[{'name': 'Arm', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Hand', 'parent': 'Amr', 'tail': [0, 2, 0]}]" << "parent \"Amr\" is not in the list. Did you mean \"Arm\"?";
        QTest::newRow("loop") << "[{'name': 'A', 'parent': 'B', 'tail': [0, 1, 0]}, {'name': 'B', 'parent': 'A', 'tail': [0, 1, 0]}]" << "lead back";
        QTest::newRow("a slip") << "[{'name': 'A', 'head': [0, 0, 0], 'tial': [0, 1, 0]}]" << "\"tial\"";
        QTest::newRow("no length") << "[{'name': 'A', 'head': [0, 1, 0], 'tail': [0, 1, 0]}]" << "\"A\" is 0 long";
    }
    void saysWhatIsWrongWithASkeleton() {
        QFETCH(QString, bones);
        QFETCH(QString, said);
        Backend backend;
        QString error;
        apply(backend, qPrintable("[{'op': 'skeleton', 'bones': " + bones + "}]"), &error);
        QVERIFY2(error.contains(said), qPrintable(error));
        QCOMPARE(backend.count(), 0);
    }

    // Turned, a bone takes what hangs from it along, by keys and at rest.
    void carriesItsChildren() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'key', 'object': 'Hips', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 11, 'value': [0, 90, 0]}]}]");
        const QVector<SceneObject> shown = shownScene(backend.storedObjects(), 11);
        COMPARE_AT(named(shown, "Thigh.L").position, 0, 1, -0.1f);
        COMPARE_AT(tailOf(named(shown, "Shin.L")), 0, 0.1f, -0.1f);
        apply(backend, "[{'op': 'key', 'object': 'Hips', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [1, 1, 1]}, {'frame': 11, 'value': [2, 2, 2]}]}]");
        const QVector<SceneObject> grown = shownScene(backend.storedObjects(), 11);
        COMPARE_AT(tailOf(named(grown, "Shin.L")), 0, -0.8f, -0.2f);
    }

    void isSavedAndRead() {
        Backend backend;
        apply(backend, legs);
        const QVector<SceneObject> before = backend.storedObjects();
        const QByteArray file = sceneToJson(before);
        QVERIFY(!file.contains("\"mesh\"") && !file.contains("\"camera\""));
        QVector<SceneObject> after;
        SceneError error;
        QVERIFY(sceneFromJson(file, &after, &error));
        QCOMPARE(after.size(), before.size());
        for (int i = 0; i < after.size(); ++i) {
            QCOMPARE(after[i].length, before[i].length);
            QCOMPARE(after[i].rotation, before[i].rotation);
            QCOMPARE(after[i].name, before[i].name);
        }
        QCOMPARE(sceneToJson(after), file);
    }

    void refusesWhatABoneCannotHave_data() {
        QTest::addColumn<QByteArray>("fields");
        QTest::addColumn<QString>("field");
        QTest::newRow("no length") << QByteArray("") << "length";
        QTest::newRow("too short") << QByteArray(", \"length\": 0") << "length";
        QTest::newRow("a mesh") << QByteArray(", \"length\": 1, \"mesh\": {\"vertices\": [], \"faces\": []}") << "mesh";
        QTest::newRow("a light") << QByteArray(", \"length\": 1, \"light\": {}") << "light";
        QTest::newRow("roughness") << QByteArray(", \"length\": 1, \"roughness\": 0.5") << "roughness";
    }
    void refusesWhatABoneCannotHave() {
        QFETCH(QByteArray, fields);
        QFETCH(QString, field);
        const QByteArray file = "{\"format\": \"omablend\", \"version\": 3, \"objects\": [{\"name\": \"B\", \"kind\": \"bone\", \"position\": [0, 0, 0], "
                                "\"rotation\": [0, 0, 0], \"scale\": [1, 1, 1], \"color\": \"#ffffff\"" + fields + "}]}";
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(!sceneFromJson(file, &read, &error));
        QCOMPARE(error.kind, SceneError::BadField);
        QCOMPARE(error.args.last(), field);
    }

    void isDrawnAndPicked() {
        const QVector<QVector3D> lines = gizmoLines(boneKind, 0, 0, 1);
        QCOMPARE(lines.size(), 26);
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'position': [0, 0.5, 0]}, {'op': 'add', 'kind': 'bone', 'head': [0, 0.1, 0], 'tail': [0, 0.9, 0]}]");
        OrbitCamera camera;
        camera.setViewWidth(800), camera.setViewHeight(600);
        camera.view("front");
        camera.setTarget({0, 0.5f, 0});
        camera.setDistance(4);
        bool front = false;
        const QPointF middle = camera.project({0, 0.6f, 0}, &front);
        QVERIFY(front);
        // Inside the cube, and still what is taken hold of.
        QCOMPARE(pickObject(backend.objects(), camera, middle, 1.5f), named(backend, "Bone").id);
        QCOMPARE(pickObject(backend.objects(), camera, camera.project({0.4f, 0.6f, 0}, &front), 1.5f), named(backend, "Cube").id);
    }

    void isToldOfButNotMeasured() {
        Backend backend;
        apply(backend, legs);
        const QJsonObject said = describeScene(backend.storedObjects(), Timing(), 1, "x");
        const QJsonObject shin = said["objects"].toArray()[1].toObject();
        QCOMPARE(shin["kind"].toString(), QString("bone"));
        QVERIFY(std::abs(shin["bone"]["tail"].toArray()[1].toDouble() - 0.1) < 1e-4);
        QVERIFY(shin["below"].isNull());
        const QString text = describeText(said);
        QVERIFY2(text.contains("Shin.L  bone  at") && text.contains("  to 0.1 0.1 0") && !text.contains("floats"), qPrintable(text));
        QVERIFY(said["warnings"].toArray().size() <= 2);
    }

    void isMergedAndCompared() {
        Backend backend;
        apply(backend, legs);
        const QVector<SceneObject> base = backend.storedObjects();
        QVector<SceneObject> mine = base, theirs = base;
        mine[0].length = 0.5f;
        theirs[0].name = "Pelvis";
        QVERIFY(!mine[0].sameContent(base[0]));
        SceneState a, b, c;
        a.objects = base, b.objects = mine, c.objects = theirs;
        const MergeResult merged = mergeScenes(a, b, c);
        QCOMPARE(merged.scene.objects[0].length, 0.5f);
        QCOMPARE(merged.scene.objects[0].name, QString("Pelvis"));
        QCOMPARE(merged.scene.objects[0].kind, boneKind);
    }

    void isLeftOutOfExportsAndSaidSo() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'parent': 'Hips'}]");
        const QStringList left = gltfLeftOut(backend.storedObjects());
        QVERIFY2(left.join(' ').contains("Hips"), qPrintable(left.join(' ')));
        const QByteArray glb = sceneGlbBytes(backend.storedObjects(), {});
        QVERIFY(glb.contains("Cube") && !glb.contains("cameras"));
    }
};

QTEST_GUILESS_MAIN(BonesTests)
#include "bones_tests.moc"
