// Bones (see bones.h): objects with a length in place of a mesh.

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "bones.h"
#include "describe.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "gltfstage.h"
#include "leftout.h"
#include "lights.h"
#include "materialparts.h"
#include "look.h"
#include "picking.h"
#include "reach.h"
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
    else if (!ok) // A test that went on would check a scene nothing was done to.
        qFatal("refused: %s", qPrintable(why));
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

// A square column with a ring of points every quarter of a unit, two long.
QByteArray column(double width = 1, double height = 1) {
    QByteArray points, faces = "[3,2,1,0]";
    for (int ring = 0; ring <= 8; ++ring)
        for (const auto &[x, z] : {std::pair(-0.5, 0.5), std::pair(0.5, 0.5), std::pair(0.5, -0.5), std::pair(-0.5, -0.5)})
            points += QString("%1[%2,%3,%4]").arg(points.isEmpty() ? "" : ",").arg(x * width).arg((ring / 8.0 - 0.5) * height).arg(z * width).toLatin1();
    for (int ring = 0; ring < 8; ++ring)
        for (int side = 0; side < 4; ++side) {
            const int a = 4 * ring + side, b = 4 * ring + (side + 1) % 4;
            faces += QString(",[%1,%2,%3,%4]").arg(a).arg(b).arg(b + 4).arg(a + 4).toLatin1();
        }
    return "{'vertices': [" + points + "], 'faces': [" + faces + ",[32,33,34,35]]}";
}
const QByteArray arm = "[{'op': 'add', 'kind': 'mesh', 'mesh': " + column() + ", 'name': 'Arm', 'position': [0, 1, 0], 'scale': [0.3, 2, 0.3]},"
    "{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [0, 2, 0]}]},"
    "{'op': 'skin', 'object': 'Arm', 'root': 'Upper'}]";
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

    // Skins.

    void followsItsBones() {
        Backend backend;
        apply(backend, arm);
        const SceneObject &stored = named(backend, "Arm");
        QCOMPARE(stored.modifiers.size(), 1);
        QVERIFY(stored.hasSkin() && !named(backend, "Lower").tool);
        // At rest it is as it was made, to the last digit.
        QCOMPARE(evaluatedMesh(stored).vertices, stored.mesh.vertices);
        QVERIFY(attributeNamed(stored.mesh, "weight:Upper") && attributeNamed(stored.mesh, "weight:Lower"));
        apply(backend, "[{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 11, 'bones': {'Lower': [90, 0, 0]}}]");
        QCOMPARE(evaluatedMesh(named(shownScene(backend.storedObjects(), 1), "Arm")).vertices, stored.mesh.vertices);
        const SceneObject bent = named(shownScene(backend.storedObjects(), 11), "Arm");
        const PolyMesh mesh = evaluatedMesh(bent);
        QCOMPARE(mesh.faces, stored.mesh.faces);
        // Its end was at the top and is now out in front, its foot where it was.
        float front = 0, top = 0;
        for (qsizetype v = 0; v < mesh.vertices.size(); ++v) {
            const QVector3D at = objectTransform(bent).map(mesh.vertices[v]);
            front = std::max(front, at.z()), top = std::max(top, at.y());
            if (stored.mesh.vertices[v].y() < -0.49f)
                QVERIFY(near(mesh.vertices[v], stored.mesh.vertices[v], 0.02f));
        }
        QVERIFY2(std::abs(front - 1) < 0.02f && top < 1.2f, qPrintable(QString("%1 %2").arg(front).arg(top)));
        QCOMPARE(shownScene(backend.storedObjects(), 11).size(), backend.count());
    }

    // Moved along whole, by what everything hangs from, it keeps its shape.
    void goesAlongWhole() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'set', 'object': 'Arm', 'parent': 'Upper'},"
                       "{'op': 'pose', 'frame': 1, 'bones': {'Upper': [0, 0, 0]}}, {'op': 'pose', 'frame': 11, 'bones': {'Upper': {'turn': [30, 20, 10], 'move': [3, 1, 2]}}}]");
        const SceneObject shown = named(shownScene(backend.storedObjects(), 11), "Arm");
        QVERIFY(shown.position.x() > 2);
        QVERIFY(shown.posed.isEmpty());
    }

    // With no parent it is taken along by its bones all the same.
    void isTakenAlong() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'pose', 'frame': 1, 'bones': {'Upper': {'move': [0, 0, 0]}}}, {'op': 'pose', 'frame': 11, 'bones': {'Upper': {'move': [3, 0, 0]}}}]");
        const PolyMesh rest = named(backend, "Arm").mesh, moved = evaluatedMesh(named(shownScene(backend.storedObjects(), 11), "Arm"));
        const QMatrix4x4 place = objectTransform(named(backend, "Arm"));
        for (qsizetype v = 0; v < rest.vertices.size(); ++v)
            QVERIFY(near(place.map(moved.vertices[v]), place.map(rest.vertices[v]) + QVector3D(3, 0, 0)));
    }

    // Half a body mirrored is held by the bones of both sides.
    void swapsSidesInAMirror() {
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Half', 'position': [1, 0, 0], 'scale': [0.4, 1, 0.4]},"
                       "{'op': 'skeleton', 'mirror': true, 'bones': [{'name': 'Leg.L', 'head': [1, 0.5, 0], 'tail': [1, -0.5, 0]}]}]");
        const int half = named(backend, "Half").id;
        // Its origin in the middle of the two.
        PolyMesh mesh = named(backend, "Half").mesh;
        Attribute weights;
        weights.name = "weight:Leg.L";
        weights.values = QVector<float>(mesh.vertices.size(), 1);
        mesh.attributes << weights;
        Modifier mirror;
        const PolyMesh both = applyModifiers([&] { PolyMesh moved = mesh; for (QVector3D &v : moved.vertices) v += QVector3D(2, 0, 0); return moved; }(), {mirror}, {1, 1, 1});
        const Attribute *left = attributeNamed(both, "weight:Leg.L"), *right = attributeNamed(both, "weight:Leg.R");
        QVERIFY(half > 0 && left && right);
        for (qsizetype v = 0; v < both.vertices.size(); ++v) {
            QCOMPARE(left->values[v], both.vertices[v].x() > 0 ? 1.f : 0.f);
            QCOMPARE(right->values[v], both.vertices[v].x() > 0 ? 0.f : 1.f);
        }
    }

    // As a person does it: the bone chosen first, the mesh last. Then the
    // window hears of a new shape at each frame.
    void skinsWhatIsSelected() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'modifier', 'object': 'Arm', 'index': 0, 'remove': true}]");
        const int mesh = named(backend, "Arm").id;
        backend.select(named(backend, "Upper").id);
        QVERIFY(!backend.skinSelected());
        backend.toggleSelected(mesh);
        QVERIFY(backend.skinSelected());
        QCOMPARE(named(backend, "Arm").modifiers.first().bones.size(), 2);
        apply(backend, "[{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 11, 'bones': {'Lower': [90, 0, 0]}}]");
        const QModelIndex row = backend.index(backend.rowOf(mesh));
        const auto points = [&] { return row.data(Backend::MeshRole).value<PolyMesh>().vertices; };
        backend.setCurrentFrame(1);
        const QVector<QVector3D> rest = points();
        int heard = 0;
        connect(&backend, &QAbstractItemModel::dataChanged, this, [&](const QModelIndex &from, const QModelIndex &, const QList<int> &roles) {
            heard += from.row() == row.row() && roles.contains(Backend::MeshRole);
        });
        backend.setCurrentFrame(11);
        QCOMPARE(heard, 1);
        QVERIFY(points() != rest);
        backend.setCurrentFrame(1);
        QCOMPARE(points(), rest);
    }

    void savesItsSkin() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'modifier', 'object': 'Arm', 'index': 0, 'method': 'volume'}]");
        QCOMPARE(named(backend, "Arm").modifiers.first().method, SkinMethod::DualQuaternion);
        QString why;
        apply(backend, "[{'op': 'modifier', 'object': 'Arm', 'index': 0, 'method': 'round'}]", &why);
        QVERIFY2(why.contains("linear, or volume"), qPrintable(why));
        const QByteArray file = sceneToJson(backend.storedObjects());
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(file, &read, &error));
        QVERIFY(named(read, "Arm").modifiers == named(backend, "Arm").modifiers);
        QCOMPARE(sceneToJson(read), file);
        // One whose bone isn't there is refused.
        QVERIFY(!sceneFromJson(QByteArray(file).replace("\"kind\": \"bone\"", "\"kind\": \"sun\""), &read, &error));
    }

    void losesABone() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'remove', 'object': 'Lower'}]");
        QCOMPARE(named(backend, "Arm").modifiers.first().bones.size(), 1);
        apply(backend, "[{'op': 'remove', 'object': 'Upper'}]");
        QVERIFY(named(backend, "Arm").modifiers.isEmpty());
        backend.undo();
        QCOMPARE(named(backend, "Arm").modifiers.size(), 1);
    }

    void copiesFollowTheirOwnBones() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'duplicate', 'objects': ['Arm', 'Upper', 'Lower']}]");
        const SceneObject &copy = named(backend, "Arm 2");
        QCOMPARE(copy.modifiers.first().bones.size(), 2);
        QCOMPARE(copy.modifiers.first().bones.first().bone, named(backend, "Upper 2").key);
        QCOMPARE(copy.modifiers.first().bones.first().weights, QString("weight:Upper"));
    }

    // A step turned round is the same step with the other foot.
    void flipsAPose() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'pose', 'frame': 1, 'bones': {'Thigh.L': [30, 10, 15], 'Shin.L': [-20, 0, 0], 'Thigh.R': [-25, 0, 0], 'Hips': {'turn': [5, 12, 3], 'move': [0.1, -0.05, 0.2]}}},"
                       "{'op': 'pose', 'frame': 13, 'from': 1, 'flip': true}]");
        const QVector<SceneObject> one = shownScene(backend.storedObjects(), 1), other = shownScene(backend.storedObjects(), 13);
        for (const auto &[a, b] : {qMakePair("Shin.L", "Shin.R"), qMakePair("Shin.R", "Shin.L"), qMakePair("Hips", "Hips"), qMakePair("Thigh.L", "Thigh.R")}) {
            const QVector3D was = tailOf(named(one, a)), is = tailOf(named(other, b));
            QVERIFY2(near({-was.x(), was.y(), was.z()}, is, 1e-3f), a);
        }
    }

    // What is joined to a mesh that bends keeps its colour, also while both change.
    void bendsWhatIsJoinedToIt() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Knob', 'position': [0, 0.3, 0.5], 'scale': [0.4, 0.4, 0.4], 'color': '#ff0000'},"
                       "{'op': 'modifier', 'object': 'Arm', 'type': 'boolean', 'with': 'Knob', 'how': 'union'},"
                       "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 21, 'bones': {'Lower': [60, 0, 0]}},"
                       "{'op': 'key', 'object': 'Knob', 'channel': 'color', 'frame': 1, 'value': '#ff0000'}, {'op': 'key', 'object': 'Knob', 'channel': 'color', 'frame': 21, 'value': '#0000ff'}]");
        const SceneObject straight = named(shownScene(backend.storedObjects(), 1), "Arm"), bent = named(shownScene(backend.storedObjects(), 21), "Arm");
        QVERIFY(evaluatedMesh(straight).vertices != evaluatedMesh(bent).vertices);
        QCOMPARE(shownParts(straight).size(), 1);
        QCOMPARE(shownParts(straight).first().color, QColor("#ff0000"));
        QCOMPARE(shownParts(bent).size(), 1);
        QCOMPARE(shownParts(bent).first().color, QColor("#0000ff"));
    }

    // How an object is stretched is no part of how it bends: one scaled as an
    // arm is bends as one made that long.
    void bendsAlikeHoweverItIsScaled_data() {
        QTest::addColumn<QString>("method");
        QTest::newRow("linear") << "linear";
        QTest::newRow("volume") << "volume";
    }
    void bendsAlikeHoweverItIsScaled() {
        QFETCH(QString, method);
        const auto bent = [&](bool made) {
            Backend backend;
            apply(backend, made ? QByteArray(arm).replace(column(), column(0.3, 2)).replace("'scale': [0.3, 2, 0.3]", "'scale': [1, 1, 1]") : arm);
            apply(backend, "[{'op': 'skin', 'object': 'Arm', 'root': 'Upper', 'method': '" + method.toLatin1() + "'},"
                           "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 21, 'bones': {'Lower': [70, 0, 20]}}]");
            const SceneObject shown = named(shownScene(backend.storedObjects(), 21), "Arm");
            QVector<QVector3D> points = evaluatedMesh(shown).vertices;
            for (QVector3D &point : points)
                point = objectTransform(shown).map(point);
            return points;
        };
        const QVector<QVector3D> scaled = bent(false), made = bent(true);
        QCOMPARE(scaled.size(), made.size());
        QVERIFY((made.last() - QVector3D(0, 2, 0)).length() > 0.5f); // It did bend.
        for (int i = 0; i < made.size(); ++i)
            QVERIFY2(near(scaled[i], made[i], 1e-3f), qPrintable(QString("point %1 is off by %2").arg(i).arg((scaled[i] - made[i]).length())));
    }

    // Cut for good, a mesh still follows its bones.
    void keepsItsSkinWhenCut() {
        Backend backend;
        apply(backend, arm);
        const qsizetype before = named(backend, "Arm").mesh.faces.size();
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Hole', 'position': [0, 0.3, 0], 'scale': [0.1, 0.1, 5]},"
                       "{'op': 'boolean', 'object': 'Arm', 'with': ['Hole'], 'how': 'difference'},"
                       "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 21, 'bones': {'Lower': [60, 0, 0]}}]");
        QVERIFY(named(backend, "Arm").mesh.faces.size() > before);
        QVERIFY(named(backend, "Arm").hasSkin());
        QVERIFY(evaluatedMesh(named(shownScene(backend.storedObjects(), 21), "Arm")).vertices != named(backend, "Arm").mesh.vertices);
    }

    // What is made of parts, a curve or words holds the weights in its points, so it is a
    // plain mesh from then on, and that is said.
    void skinsWhatIsMadeFromSomethingElse_data() {
        QTest::addColumn<QByteArray>("made");
        QTest::addColumn<QString>("told");
        QTest::newRow("blend") << QByteArray("{'op': 'blend', 'name': 'Arm', 'parts': [{'name': 'a', 'from': [0, 0, 0], 'to': [0, 2, 0], 'radius': 0.15}]}") << "noLongerBlend";
QTest::newRow("curve") << QByteArray("{'op': 'curve', 'name': 'Arm', 'radius': 0.15, 'points': [[0, 0, 0], [0, 0.7, 0], [0, 1.3, 0], [0, 2, 0]]}") << "noLongerCurve";
    }

    void skinsWhatIsMadeFromSomethingElse() {
        QFETCH(QByteArray, made);
        QFETCH(QString, told);
        Backend backend;
        apply(backend, QByteArray("[" + made + "]").constData());
        const QJsonArray results = apply(backend,
              "[{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [0, 2, 0]}]},"
              "{'op': 'skin', 'object': 'Arm', 'root': 'Upper'},"
              "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 21, 'bones': {'Lower': [60, 0, 0]}}]");
        QVERIFY(results[1].toObject().value(told).toArray() == QJsonArray{"Arm"});
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(sceneToJson(backend.storedObjects()), &read, &error));
        const SceneObject &arm = named(read, "Arm");
        QVERIFY(arm.mesh.attributes.size() >= 2);
        QVERIFY(evaluatedMesh(named(shownScene(read, 21), "Arm")).vertices != evaluatedMesh(named(shownScene(read, 1), "Arm")).vertices);
    }

    // While only the bones move, nothing but the points is made again.
    void playsQuickly() {
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cylinder', 'name': 'Arm', 'position': [0, 1, 0], 'scale': [0.3, 2, 0.3]},"
                       "{'op': 'modifier', 'object': 'Arm', 'type': 'subdivision', 'levels': 4}, {'op': 'modifier', 'object': 'Arm', 'type': 'subdivision', 'levels': 1},"
                       "{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [0, 2, 0]}]},"
                       "{'op': 'skin', 'object': 'Arm', 'root': 'Upper'},"
                       "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 21, 'bones': {'Lower': [90, 0, 0]}}]");
        const SceneObject &stored = named(backend, "Arm");
        QVERIFY(stored.evaluated && stored.evaluated->skin);
        const auto base = stored.evaluated->skin;
        QElapsedTimer timer;
        timer.start();
        for (int frame = 2; frame <= 21; ++frame) {
            const SceneObject shown = named(shownScene(backend.storedObjects(), frame), "Arm");
            const PolyMesh mesh = evaluatedMesh(shown);
            QCOMPARE(shown.evaluated->skin, base);
            QCOMPARE(mesh.faces, base->mesh.faces);
        }
        qInfo("%d points: %.1f ms a frame", int(base->mesh.vertices.size()), double(timer.elapsed()) / 20);
    }

    void saysWhatIsWrongWithASkin_data() {
        QTest::addColumn<QString>("op");
        QTest::addColumn<QString>("said");
        QTest::newRow("no bones") << "{'op': 'skin', 'object': 'Arm'}" << "root, for a bone";
        QTest::newRow("no bone") << "{'op': 'skin', 'object': 'Arm', 'root': 'Arm'}" << "not a bone";
        QTest::newRow("a bone") << "{'op': 'skin', 'object': 'Upper', 'root': 'Upper'}" << "only objects with a mesh";
        QTest::newRow("method") << "{'op': 'skin', 'object': 'Arm', 'root': 'Upper', 'method': 'soft'}" << "linear, or volume";
        QTest::newRow("as a modifier") << "{'op': 'modifier', 'object': 'Arm', 'type': 'skin'}" << "with the skin operation";
        QTest::newRow("applied") << "{'op': 'modifier', 'object': 'Arm', 'index': 0, 'apply': true}" << "nothing to bake at rest";
        QTest::newRow("no pose") << "{'op': 'pose', 'frame': 3}" << "pose needs bones";
        QTest::newRow("posing a mesh") << "{'op': 'pose', 'bones': {'Arm': [0, 0, 0]}}" << "not a bone";
    }
    void saysWhatIsWrongWithASkin() {
        QFETCH(QString, op);
        QFETCH(QString, said);
        Backend backend;
        apply(backend, arm);
        QString error;
        apply(backend, qPrintable("[" + op + "]"), &error);
        QVERIFY2(error.contains(said), qPrintable(error));
    }

    // Every bone keeps its length and the end comes to the place, where it can.
    void bendsLimbs_data() {
        QTest::addColumn<QVector<QVector3D>>("joints");
        QTest::addColumn<QVector3D>("goal");
        const QVector<QVector3D> leg{{0, 1, 0}, {0, 0.55f, 0.02f}, {0, 0.1f, 0}}, straight{{0, 1, 0}, {0, 0.55f, 0}, {0, 0.1f, 0}},
            tail{{0, 0, 0}, {0.3f, 0, 0}, {0.6f, 0.05f, 0}, {0.8f, 0.05f, 0.1f}, {1, 0, 0.1f}, {1.1f, 0, 0}}, hock{{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {3, 0.2f, 0}},
            rope{{0, 0, 0}, {0, -1, 0}, {0, -2, 0}, {0, -3, 0}, {0, -4, 0}};
        QTest::newRow("leg up") << leg << QVector3D(0, 0.5f, 0.2f);
        QTest::newRow("leg behind") << leg << QVector3D(0.1f, 0.3f, -0.4f);
        QTest::newRow("leg overhead") << leg << QVector3D(0, 1.8f, 0);
        QTest::newRow("straight leg") << straight << QVector3D(0, 0.4f, 0);
        QTest::newRow("tail in") << tail << QVector3D(0.2f, 0.1f, 0);
        QTest::newRow("tail about") << tail << QVector3D(-0.5f, 0.5f, 0.3f);
        QTest::newRow("one bend") << hock << QVector3D(0.3f, 0, 0.1f);
        QTest::newRow("rope") << rope << QVector3D(0, -1.5f, 0);
        QTest::newRow("rope aside") << rope << QVector3D(2, 1, -1);
    }
    void bendsLimbs() {
        QFETCH(QVector<QVector3D>, joints);
        QFETCH(QVector3D, goal);
        QVector<QVector3D> now = joints;
        double longer = 0;
        const QVector<QQuaternion> turns = reachTurns(&now, goal, {0, 0, 1}, false, &longer);
        QCOMPARE(longer, 1.0);
        QVERIFY2(near(now.last(), goal, 1e-3f), qPrintable(QString::number((now.last() - goal).length())));
        QCOMPARE(now.first(), joints.first());
        for (int i = 0; i < turns.size(); ++i)
            QVERIFY(near(turns[i].rotatedVector(joints[i + 1] - joints[i]), now[i + 1] - now[i], 1e-4f));
        // A little further on, it is a little different: nothing jumps.
        QVector<QVector3D> next = joints;
        reachTurns(&next, goal + QVector3D(0.002f, 0.001f, 0), {0, 0, 1}, false, &longer);
        for (int i = 0; i < now.size(); ++i)
            QVERIFY2(near(now[i], next[i], 0.03f), qPrintable(QString("%1: %2").arg(i).arg((now[i] - next[i]).length())));
        // What is there already stays, to the last digit.
        QVector<QVector3D> still = joints;
        for (const QQuaternion &turn : reachTurns(&still, joints.last(), {0, 0, 1}, false, &longer))
            QVERIFY(turn.isIdentity());
        // Too far off, it is held out straight, or grows.
        const QVector3D far = joints.first() + QVector3D(3, 8, -5);
        QVector<QVector3D> out = joints, grown = joints;
        reachTurns(&out, far, {0, 0, 1}, false, &longer);
        double length = 0;
        for (int i = 0; i + 1 < joints.size(); ++i)
            length += (joints[i + 1] - joints[i]).length();
        QVERIFY(near(out.last(), out.first() + (far - out.first()).normalized() * float(length), 2e-3f));
        reachTurns(&grown, far, {0, 0, 1}, true, &longer);
        QVERIFY(near(grown.last(), far, 1e-2f) && longer > 1);
    }

    // The target stands well off the foot: at rest nothing moves, and then the foot
    // does what the target does.
    void reachesForItsTarget() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'skeleton', 'parent': 'Shin.L', 'bones': [{'name': 'Foot.L', 'head': [0.1, 0.1, 0], 'tail': [0.1, 0, 0.15]},"
                       "{'name': 'Toe.L', 'parent': 'Foot.L', 'tail': [0.1, 0, 0.22]}]},"
                       "{'op': 'skeleton', 'bones': [{'name': 'Aim', 'head': [0.7, 0, 0.3], 'tail': [0.7, 0, 0.5]}, {'name': 'Knee', 'head': [0.4, 0.5, 1], 'tail': [0.4, 0.6, 1]}]},"
                       "{'op': 'add', 'kind': 'cube', 'name': 'Pad', 'position': [0.1, 0.5, 0.1], 'scale': 0.1, 'parent': 'Shin.L'},"
                       "{'op': 'reach', 'object': 'Foot.L', 'target': 'Aim', 'pole': 'Knee', 'turn': true},"
                       "{'op': 'key', 'object': 'Hips', 'channel': 'position', 'frame': 1, 'value': [0, 1, 0]}, {'op': 'key', 'object': 'Hips', 'channel': 'position', 'frame': 11, 'value': [0, 0.8, 0.1]},"
                       "{'op': 'pose', 'frame': 11, 'bones': {'Aim': {'turn': [0, 0, 0], 'move': [0, 0, 0]}}},"
                       "{'op': 'pose', 'frame': 21, 'bones': {'Aim': {'turn': [30, 0, 0], 'move': [0, 0.2, 0.2]}}}]");
        const QVector<SceneObject> rest = backend.storedObjects(), one = shownScene(rest, 1), low = shownScene(rest, 11), up = shownScene(rest, 21);
        for (int row = 0; row < rest.size(); ++row) {
            QCOMPARE(one[row].position, rest[row].position);
            QCOMPARE(one[row].rotation, rest[row].rotation);
        }
        // The hips sink and the foot stays, flat; the knee goes out to the front.
        QCOMPARE(named(low, "Foot.L").position, named(rest, "Foot.L").position);
        QCOMPARE(named(low, "Foot.L").rotation, named(rest, "Foot.L").rotation);
        QVERIFY(near(tailOf(named(low, "Shin.L")), named(low, "Foot.L").position, 1e-3f));
        QVERIFY(near(tailOf(named(low, "Thigh.L")), named(low, "Shin.L").position, 1e-3f));
        QVERIFY(named(low, "Shin.L").position.z() > 0.2f);
        QCOMPARE(named(low, "Shin.L").scale, QVector3D(1, 1, 1));
        // What hangs on the shin, and comes before the foot in the list or after it, goes with the bent one.
        const QVector3D pad = objectTransform(named(rest, "Shin.L")).inverted().map(named(rest, "Pad").position);
        QVERIFY(near(objectTransform(named(low, "Shin.L")).map(pad), named(low, "Pad").position, 1e-3f));
        QVERIFY(near(tailOf(named(low, "Foot.L")), named(low, "Toe.L").position, 1e-4f));
        // Up with the target, and turned about it as a child would be.
        const SceneObject child = carried(named(rest, "Foot.L"), named(rest, "Aim"), named(up, "Aim"));
        QVERIFY(near(named(up, "Foot.L").position, child.position, 1e-4f));
        QVERIFY(near(named(up, "Foot.L").rotation, child.rotation, 1e-2f));
        // All of it is known to move, for what only draws those that do.
        const QVector<bool> moving = animatedRows(rest);
        for (int row = 0; row < rest.size(); ++row)
            QCOMPARE(moving[row], !QStringList({"Knee"}).contains(rest[row].name));
        QVERIFY(rigTroubles(rest, 0).isEmpty());
    }

    // With the hips still, a target or a pole that moves is enough to move the limb.
    void movesWithTheTargetAlone() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'skeleton', 'parent': 'Shin.L', 'bones': [{'name': 'Foot.L', 'head': [0.1, 0.1, 0], 'tail': [0.1, 0, 0.15]}]}, {'op': 'skeleton', 'bones': [{'name': 'Knee', 'head': [0.1, 0.5, 1], 'tail': [0.1, 0.6, 1]},"
                       "{'name': 'Aim', 'head': [0.1, 0.1, 0], 'tail': [0.1, 0.1, 0.1]}]}, {'op': 'reach', 'object': 'Foot.L', 'target': 'Aim', 'pole': 'Knee'},"
                       "{'op': 'key', 'object': 'Knee', 'channel': 'position', 'frame': 1, 'value': [0.1, 0.5, 1]}, {'op': 'key', 'object': 'Knee', 'channel': 'position', 'frame': 11, 'value': [1.1, 0.5, 0]}]");
        const QVector<SceneObject> rest = backend.storedObjects(), aside = shownScene(rest, 11);
        const QVector<bool> moving = animatedRows(rest);
        for (const char *name : {"Hips", "Thigh.L", "Shin.L", "Foot.L"})
            QCOMPARE(moving[&named(rest, name) - rest.constData()], qstrcmp(name, "Hips") != 0);
        // The knee has gone from the front to the side, and no further out than it was.
        const QVector3D knee = named(aside, "Shin.L").position, was = named(rest, "Shin.L").position;
        QVERIFY2(near(knee, {0.1f + was.z(), was.y(), 0}, 1e-3f), qPrintable(QString("%1 %2 %3").arg(knee.x()).arg(knee.y()).arg(knee.z())));
        QVERIFY(near(named(aside, "Foot.L").position, named(rest, "Foot.L").position));
        // Without a turn of its own, the end goes about with the limb.
        QVERIFY(!near(named(aside, "Foot.L").rotation, named(rest, "Foot.L").rotation, 1));
    }

    void keepsReaches() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'skeleton', 'bones': [{'name': 'Aim', 'head': [0.1, 0, 0], 'tail': [0.1, 0, 0.1]}, {'name': 'Pole', 'head': [0.1, 0.5, 1], 'tail': [0.1, 0.5, 1.1]}]}]");
        const QJsonArray said = apply(backend, "[{'op': 'reach', 'object': 'Shin.L', 'target': 'Aim', 'bones': 1, 'pole': 'Pole', 'stretch': true, 'turn': true}]");
        QVERIFY(!said.isEmpty());
        const RigReach reach = named(backend, "Shin.L").rig.reach;
        QCOMPARE(reach.target, named(backend, "Aim").key);
        QVERIFY(reach.stretch && reach.turn && reach.bones == 1 && !reach.pole.isEmpty());
        // The file.
        QVector<SceneObject> read;
        SceneError wrong;
        QVERIFY(sceneFromJson(sceneToJson(backend.storedObjects()), &read, &wrong));
        QVERIFY(named(read, "Shin.L").rig.reach == reach);
        // describe.
        const QJsonObject described = describeScene(backend.storedObjects(), Timing(), 1, "x");
        bool found = false;
        for (const QJsonValue &value : described["objects"].toArray())
            if (value.toObject()["name"] == "Shin.L")
                found = value.toObject()["reach"].toObject()["target"].toObject()["name"] == "Aim";
        QVERIFY(found);
        // Copied with its target, the copy reaches for the copy.
        apply(backend, "[{'op': 'duplicate', 'objects': ['Hips', 'Thigh.L', 'Shin.L', 'Aim', 'Pole'], 'offset': [2, 0, 0]}]");
        const SceneObject copy = named(backend, "Shin.L 2");
        QCOMPARE(copy.rig.reach.target, named(backend, "Aim 2").key);
        QCOMPARE(copy.rig.reach.pole, named(backend, "Pole 2").key);
        // Without the pole it goes on, and without the target it stops.
        apply(backend, "[{'op': 'remove', 'object': 'Pole'}]");
        QVERIFY(named(backend, "Shin.L").rig.reach.isSet() && named(backend, "Shin.L").rig.reach.pole.isEmpty());
        apply(backend, "[{'op': 'remove', 'object': 'Aim'}, {'op': 'reach', 'object': 'Shin.L 2', 'target': null}]");
        QVERIFY(!named(backend, "Shin.L").rig.reach.isSet() && !named(backend, "Shin.L 2").rig.reach.isSet());
    }

    void refusesReachesThatCannotBe_data() {
        QTest::addColumn<QString>("op");
        QTest::addColumn<QString>("said");
        QTest::newRow("no bone") << "'object': 'Box', 'target': 'Aim'" << "is no bone";
        QTest::newRow("no target") << "'object': 'Shin.L', 'bones': 1" << "give target";
        QTest::newRow("nothing") << "'object': 'Shin.L'" << "changes nothing";
        QTest::newRow("too many") << "'object': 'Shin.L', 'target': 'Aim', 'bones': 3" << "only 2 above";
        QTest::newRow("itself") << "'object': 'Shin.L', 'target': 'Shin.L'" << "lead back to itself";
        QTest::newRow("its child") << "'object': 'Shin.L', 'target': 'Box'" << "lead back to itself";
        QTest::newRow("its pole") << "'object': 'Shin.L', 'target': 'Aim', 'pole': 'Thigh.L'" << "lead back to itself";
        QTest::newRow("one another") << "'object': 'Shin.R', 'target': 'Shin.L', 'bones': 1" << "wait for each other";
        QTest::newRow("bent already") << "'object': 'Other', 'target': 'Aim', 'bones': 1" << "bent by another";
    }
    void refusesReachesThatCannotBe() {
        QFETCH(QString, op);
        QFETCH(QString, said);
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'skeleton', 'bones': [{'name': 'Aim', 'head': [0.1, 0, 0], 'tail': [0.1, 0, 0.1]}]}, {'op': 'skeleton', 'parent': 'Thigh.R', 'bones': [{'name': 'Other', 'head': [0, 0, 0], 'tail': [0, 0, 1]}]},"
                       "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'parent': 'Shin.L'}]");
        if (op.contains("Shin.R"))
            apply(backend, "[{'op': 'reach', 'object': 'Shin.L', 'target': 'Shin.R', 'bones': 1}]");
        if (op.contains("Other"))
            apply(backend, "[{'op': 'reach', 'object': 'Shin.R', 'target': 'Aim', 'bones': 1}]");
        QString error;
        apply(backend, qPrintable("[{'op': 'reach', " + op + "}]"), &error);
        QVERIFY2(error.contains(said), qPrintable(error));
    }

    // A figure whose target is afterwards hung on its own foot stays as it is, and says why.
    void survivesAReachThatLeadsBack() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'skeleton', 'bones': [{'name': 'Aim', 'head': [0.1, 0, 0], 'tail': [0.1, 0, 0.1]}]}, {'op': 'reach', 'object': 'Shin.L', 'target': 'Aim', 'bones': 1},"
                       "{'op': 'key', 'object': 'Hips', 'channel': 'position', 'frame': 11, 'value': [0, 2, 0]}]");
        apply(backend, "[{'op': 'parent', 'object': 'Aim', 'parent': 'Shin.L'}]");
        const QVector<SceneObject> all = backend.storedObjects();
        const int row = &named(all, "Shin.L") - all.constData();
        QVERIFY(rigTroubles(all, row).join(' ').contains("goes where it goes"));
        shownScene(all, 5);
    }

    // Half a character and its mirror, joined with something: the mirror is baked and
    // the skin stays, each side still held by its own bone.
    void joinsAMirroredCharacter() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Unused', 'position': [9, 0, 0]}, {'op': 'add', 'kind': 'mesh', 'name': 'Leg', 'mesh': {'vertices': [[0.05, 0.1, -0.05], [0.15, 0.1, -0.05], [0.15, 0.1, 0.05], [0.05, 0.1, 0.05],"
                       "[0.05, 1, -0.05], [0.15, 1, -0.05], [0.15, 1, 0.05], [0.05, 1, 0.05]], 'faces': [[0, 1, 2, 3], [7, 6, 5, 4], [0, 4, 5, 1], [1, 5, 6, 2], [2, 6, 7, 3], [3, 7, 4, 0]]}},"
                       "{'op': 'modifier', 'object': 'Leg', 'type': 'mirror'}, {'op': 'skin', 'object': 'Leg', 'root': 'Hips'},"
                       "{'op': 'add', 'kind': 'cube', 'name': 'Strap', 'position': [0.1, 0.5, 0], 'scale': [0.2, 0.05, 0.2]}]");
        const QJsonArray said = apply(backend, "[{'op': 'boolean', 'object': 'Leg', 'with': ['Strap'], 'how': 'union'}]");
        QCOMPARE(said.first().toObject()["modifiersApplied"].toArray(), QJsonArray{"mirror"});
        const SceneObject leg = named(backend, "Leg");
        QCOMPARE(leg.modifiers.size(), 1);
        QVERIFY(leg.modifiers[0].type == Modifier::Skin && leg.modifiers[0].bones.size() >= 4);
        apply(backend, "[{'op': 'pose', 'frame': 1, 'bones': {'Thigh.R': [80, 0, 0], 'Shin.R': [0, 0, 0]}}]");
        const PolyMesh bent = evaluatedMesh(named(shownScene(backend.storedObjects(), 1), "Leg"));
        float left = 0, right = 0;
        for (const QVector3D &point : bent.vertices)
            (point.x() > 0 ? left : right) = std::max(point.x() > 0 ? left : right, point.z());
        QVERIFY2(left < 0.2f && right > 0.6f, qPrintable(QString("%1 %2").arg(left).arg(right)));
    }

    // In the window, a bone dragged with no keys on it bends the mesh there and then: it gets a
    // key at the frame shown. With the skin off it is moved in the mesh, as before.
    void posesABoneDragged() {
        Backend backend;
        apply(backend, arm);
        const int lower = named(backend, "Lower").id;
        const SceneObject rest = named(backend, "Lower");
        const QVector3D bent = turnedBy(QQuaternion::fromAxisAndAngle(1, 0, 0, 90), rest.rotation);
        const auto furthest = [&] {
            float most = 0;
            for (const QVector3D &point : evaluatedMesh(named(backend.objects(), "Arm")).vertices)
                most = std::max(most, point.z());
            return most;
        };
        const float before = furthest();
        backend.setCurrentFrame(5);
        backend.previewTransform(lower, rest.position, bent, rest.scale);
        QVERIFY(furthest() > before + 1); // While it is dragged,
        backend.commitTransforms();
        QVERIFY(furthest() > before + 1); // and when it is let go.
        QCOMPARE(named(backend, "Lower").rotation, rest.rotation);
        QCOMPARE(named(backend, "Lower").tracks.size(), 1);
        QCOMPARE(named(backend, "Lower").tracks[0].keys.size(), 1);
        QCOMPARE(named(backend, "Lower").tracks[0].keys[0].frame, 5);
        backend.undo();
        QVERIFY(named(backend, "Lower").tracks.isEmpty());
        QCOMPARE(furthest(), before);
        // Typed, the same; and cancelled, nothing.
        backend.previewTransform(lower, rest.position, bent, rest.scale);
        backend.cancelTransforms();
        QVERIFY(named(backend, "Lower").tracks.isEmpty() && furthest() == before);
        backend.typeTransform(lower, rest.position, bent, rest.scale);
        QVERIFY(furthest() > before + 1);
        backend.undo();
        backend.setModifierEnabled(named(backend, "Arm").id, 0, false);
        backend.previewTransform(lower, rest.position, bent, rest.scale);
        backend.commitTransforms();
        QVERIFY(named(backend, "Lower").tracks.isEmpty());
        QVERIFY(near(named(backend, "Lower").rotation, bent));
    }

    // A foot that reaches takes its target along, so it goes where it is dragged.
    void dragsAReachingFoot() {
        Backend backend;
        apply(backend, legs);
        apply(backend, "[{'op': 'skeleton', 'parent': 'Shin.L', 'bones': [{'name': 'Foot.L', 'head': [0.1, 0.1, 0], 'tail': [0.1, 0, 0.15]}]},"
                       "{'op': 'skeleton', 'bones': [{'name': 'Aim', 'head': [0.1, 0, 0.1], 'tail': [0.1, 0, 0.3]}]}, {'op': 'reach', 'object': 'Foot.L', 'target': 'Aim', 'turn': true}]");
        const SceneObject foot = named(backend, "Foot.L");
        const QVector3D to(0.15f, 0.3f, 0.2f);
        for (int step = 1; step <= 3; ++step) // Each preview from where the drag began.
            backend.previewTransform(foot.id, foot.position + (to - foot.position) * (step / 3.0f), foot.rotation, foot.scale);
        QVERIFY(near(named(backend.objects(), "Foot.L").position, to));
        backend.commitTransforms();
        QVERIFY(near(named(backend.objects(), "Foot.L").position, to));
        QVERIFY(near(named(backend.objects(), "Shin.L").scale, {1, 1, 1}));
        QVERIFY(named(backend, "Foot.L").tracks.isEmpty());
        QCOMPARE(named(backend, "Aim").tracks.size(), 1);
        backend.undo();
        QVERIFY(near(named(backend.objects(), "Foot.L").position, foot.position));
    }

    // Written as glTF and read back, a figure has its bones, and bends as it did.
    void readsSkinsFromGltf() {
        QTemporaryDir folder;
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'set', 'object': 'Upper', 'rotation': [10, 20, 0]}, {'op': 'skeleton', 'parent': 'Lower', 'bones': [{'name': 'Tip', 'head': [0.4, 2.2, 0], 'tail': [0.4, 2.2, 0.4]}]},"
                       "{'op': 'skin', 'object': 'Arm', 'root': 'Upper'}]");
        const QString path = folder.filePath("arm.glb");
        const auto write = [&](const QByteArray &bytes) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(bytes);
        };
        const auto parentOf = [](const Backend &one, const SceneObject &child) {
            for (const SceneObject &object : one.storedObjects())
                if (object.id == child.parent)
                    return object.name;
            return QString();
        };
        const QByteArray glb = sceneGlbBytes(backend.storedObjects(), {}, nullptr, 1.5f, nullptr);
        for (const bool ours : {true, false}) {
            // Another program's file says nothing of how long a bone is.
            write(ours ? glb : QByteArray(glb).replace("\"length\"", "\"lengqh\""));
            ObjImport read;
            SceneError wrong;
            QStringList left;
            QVERIFY(readGltf(path, &read, &wrong, &left));
            QVERIFY2(left.isEmpty(), qPrintable(left.join(' ')));
            Backend back;
            back.addObjects(read.objects);
            for (const char *name : {"Upper", "Lower", "Tip"}) {
                const SceneObject was = named(backend, name), now = named(back, name);
                QVERIFY(now.isBone());
                QVERIFY(near(was.position, now.position));
                if (ours) {
                    QVERIFY(near(tailOf(was), tailOf(now)));
                    QVERIFY(near(objectTransform(was).mapVector({0, 0, 1}), objectTransform(now).mapVector({0, 0, 1}), 1e-3f));
                }
                QCOMPARE(parentOf(back, now), parentOf(backend, was));
            }
            if (!ours) // It ends where the next begins.
                QVERIFY(std::abs(named(back, "Lower").length - (named(backend, "Tip").position - named(backend, "Lower").position).length()) < 1e-3f);
            const SceneObject skinned = named(back, "Arm");
            QCOMPARE(skinned.modifiers.size(), 1);
            QCOMPARE(skinned.modifiers[0].bones.size(), named(backend, "Arm").modifiers[0].bones.size());
            // The same turn, about the scene's own X, bends both alike.
            const auto bent = [](Backend &one) {
                const SceneObject lower = named(one, "Lower");
                one.typeTransform(lower.id, lower.position, turnedBy(QQuaternion::fromAxisAndAngle(1, 0, 0, 70), lower.rotation), lower.scale);
                const SceneObject shown = named(one.objects(), "Arm");
                QVector<QVector3D> points;
                for (const QVector3D &point : evaluatedMesh(shown).vertices)
                    points << objectTransform(shown).map(point);
                one.undo();
                return points;
            };
            const QVector<QVector3D> here = bent(backend), there = bent(back);
            QCOMPARE(there.size(), here.size());
            for (const QVector3D &point : here)
                QVERIFY(std::any_of(there.cbegin(), there.cend(), [&](const QVector3D &other) { return near(point, other, 1e-3f); }));
        }
    }

    // An OBJ has neither the bones nor the bend, and says so, but not that the
    // weights are gone, as they mean nothing without the bones.
    void saysWhatAnObjLacks() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 11, 'bones': {'Lower': [90, 0, 0]}}]");
        const QString said = objLeftOut(backend.storedObjects()).join('\n');
        QVERIFY2(said.contains("no bones, so these are left out: \"Upper\" and \"Lower\""), qPrintable(said));
        QVERIFY2(said.contains("at rest: \"Arm\""), qPrintable(said));
        QVERIFY2(!said.contains("weight:"), qPrintable(said));
    }

    // glTF: bones are nodes, and a skin's mesh is held by them.
    void exportsSkinsToGltf() {
        Backend backend;
        apply(backend, arm);
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Plain'}, {'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 11, 'bones': {'Lower': [90, 0, 0]}}]");
        QStringList left;
        const QByteArray glb = sceneGlbBytes(backend.storedObjects(), {}, nullptr, 1.5f, &left);
        QVERIFY2(left.isEmpty(), qPrintable(left.join(' ')));
        const quint32 size = qFromLittleEndian<quint32>(glb.constData() + 12);
        const QJsonObject root = QJsonDocument::fromJson(glb.mid(20, size)).object();
        const QByteArray bin = glb.mid(28 + size);
        const QJsonArray nodes = root["nodes"].toArray(), skins = root["skins"].toArray();
        QCOMPARE(skins.size(), 1);
        int armNode = -1, plain = -1;
        for (int i = 0; i < nodes.size(); ++i)
            (nodes[i].toObject()["name"] == "Arm" ? armNode : nodes[i].toObject()["name"] == "Plain" ? plain : i) = i;
        QCOMPARE(nodes[armNode].toObject()["skin"].toInt(-1), 0);
        QVERIFY(!nodes[plain].toObject().contains("skin"));
        const QJsonArray joints = skins[0].toObject()["joints"].toArray();
        QCOMPARE(joints.size(), 2);
        QCOMPARE(nodes[joints[0].toInt()].toObject()["name"].toString(), QString("Upper"));
        QCOMPARE(nodes[joints[0].toInt()].toObject()["children"].toArray(), QJsonArray{joints[1]});
        QVERIFY(root["animations"].toArray().size() == 1);

        const auto floats = [&](int accessor, int at) {
            const QJsonObject one = root["accessors"].toArray()[accessor].toObject();
            const int from = root["bufferViews"].toArray()[one["bufferView"].toInt()].toObject()["byteOffset"].toInt();
            return qFromLittleEndian<float>(bin.constData() + from + 4 * at);
        };
        const QJsonObject held = root["meshes"].toArray()[nodes[armNode].toObject()["mesh"].toInt()].toObject()["primitives"].toArray()[0].toObject()["attributes"].toObject();
        const int count = root["accessors"].toArray()[held["POSITION"].toInt()].toObject()["count"].toInt();
        QCOMPARE(root["accessors"].toArray()[held["JOINTS_0"].toInt()].toObject()["count"].toInt(), count);
        // A viewer puts a point at joint * inverse bind * point: at rest that
        // is where the object has it.
        const SceneObject &stored = named(backend, "Arm");
        const QMatrix4x4 place = objectTransform(stored);
        const QMatrix4x4 bone[2] = {objectTransform(named(backend, "Upper")), objectTransform(named(backend, "Lower"))};
        const int binds = skins[0].toObject()["inverseBindMatrices"].toInt();
        for (int j = 0; j < 2; ++j) {
            float columns[16];
            for (int i = 0; i < 16; ++i)
                columns[i] = floats(binds, 16 * j + i);
            const QMatrix4x4 bind = QMatrix4x4(columns).transposed();
            QVERIFY(near((bone[j] * bind).map(QVector3D(0.3f, 0.5f, -0.2f)), place.map(QVector3D(0.3f, 0.5f, -0.2f)), 1e-4f));
        }
        for (int v = 0; v < count; ++v) {
            float sum = 0;
            for (int i = 0; i < 4; ++i)
                sum += floats(held["WEIGHTS_0"].toInt(), 4 * v + i);
            QVERIFY(std::abs(sum - 1) < 1e-5f);
        }
    }
};

QTEST_GUILESS_MAIN(BonesTests)
#include "bones_tests.moc"
