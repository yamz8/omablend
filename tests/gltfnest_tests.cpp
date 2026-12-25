// The glTF file as another program goes on with it: what hangs from what,
// still or moving, everything where it was, and materials with names that say
// what wears them. And an STL at a scale.

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>
#include <cstring>

#include "backend.h"
#include "gltfanim.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "meshes.h"
#include "sceneops.h"
#include "shownscene.h"
#include "stlexport.h"

namespace {
QString run(Backend &backend, QByteArray ops) {
    QJsonArray results;
    QString error;
    int failed = -1;
    const QJsonDocument document = QJsonDocument::fromJson(ops.replace('\'', '"'));
    if (!document.isArray())
        return "not JSON";
    return applyOps(backend, document.array(), &results, &error, &failed) ? QString() : error.isEmpty() ? QString("failed") : error;
}

struct Glb {
    QJsonObject json;
    QByteArray bin;

    explicit Glb(const QByteArray &file) {
        const quint32 length = qFromLittleEndian<quint32>(file.constData() + 12);
        json = QJsonDocument::fromJson(file.mid(20, length)).object();
        bin = file.mid(20 + length + 8);
    }
    QJsonArray list(const char *key) const { return json.value(QLatin1String(key)).toArray(); }
    int node(const QString &name) const {
        const QJsonArray nodes = list("nodes");
        for (int i = 0; i < nodes.size(); ++i)
            if (nodes[i].toObject().value("name").toString() == name)
                return i;
        return -1;
    }
    int above(int node) const {
        const QJsonArray nodes = list("nodes");
        for (int i = 0; i < nodes.size(); ++i)
            if (nodes[i].toObject().value("children").toArray().contains(node))
                return i;
        return -1;
    }
    QVector<float> floats(int accessor, int key, int count) const {
        const QJsonObject entry = list("accessors")[accessor].toObject();
        const qint64 start = list("bufferViews")[entry.value("bufferView").toInt()].toObject().value("byteOffset").toInteger();
        QVector<float> out;
        for (int i = 0; i < count; ++i) {
            const quint32 bits = qFromLittleEndian<quint32>(bin.constData() + start + 4 * (qint64(key) * count + i));
            float value;
            memcpy(&value, &bits, 4);
            out << value;
        }
        return out;
    }
    // What a viewer shows a node with: its own values, or its keys', under
    // all that is above it.
    QMatrix4x4 shown(int node, int key) const {
        const QJsonObject entry = list("nodes")[node].toObject();
        QVector<float> values[3];
        const char *const paths[3] = {"translation", "rotation", "scale"};
        for (int p = 0; p < 3; ++p) {
            for (const QJsonValue &value : entry.value(QLatin1String(paths[p])).toArray())
                values[p] << float(value.toDouble());
            if (list("animations").isEmpty())
                continue;
            const QJsonObject animation = list("animations")[0].toObject();
            for (const QJsonValue &channel : animation.value("channels").toArray()) {
                const QJsonObject target = channel.toObject().value("target").toObject();
                if (target.value("node").toInt() == node && target.value("path").toString() == QLatin1String(paths[p]))
                    values[p] = floats(animation.value("samplers").toArray()[channel.toObject().value("sampler").toInt()].toObject().value("output").toInt(), key, p == 1 ? 4 : 3);
            }
        }
        QMatrix4x4 matrix;
        matrix.translate(values[0][0], values[0][1], values[0][2]);
        matrix.rotate(QQuaternion(values[1][3], values[1][0], values[1][1], values[1][2]));
        matrix.scale(values[2][0], values[2][1], values[2][2]);
        const int parent = above(node);
        return parent < 0 ? matrix : shown(parent, key) * matrix;
    }
    // A node's mesh as shown: the box round its points, low then high.
    QVector<QVector3D> box(int node, int key) const {
        const int mesh = list("nodes")[node].toObject().value("mesh").toInt(-1);
        const int positions = list("meshes")[mesh].toObject().value("primitives").toArray()[0].toObject().value("attributes").toObject().value("POSITION").toInt();
        const QMatrix4x4 matrix = shown(node, key);
        QVector<QVector3D> box;
        for (int i = 0; i < list("accessors")[positions].toObject().value("count").toInt(); ++i) {
            const QVector<float> p = floats(positions, i, 3);
            const QVector3D point = matrix.map(QVector3D(p[0], p[1], p[2]));
            if (box.isEmpty())
                box = {point, point};
            for (int c = 0; c < 3; ++c) {
                box[0][c] = std::min(box[0][c], point[c]);
                box[1][c] = std::max(box[1][c], point[c]);
            }
        }
        return box;
    }
};

QVector<QVector3D> boxOf(const SceneObject &object, const Pose &pose) {
    QMatrix4x4 matrix;
    matrix.translate(pose.position);
    matrix.rotate(QQuaternion::fromEulerAngles(pose.rotation));
    matrix.scale(pose.scale);
    QVector<QVector3D> box;
    const PolyMesh mesh = evaluatedMesh(object);
    for (const QVector3D &vertex : mesh.vertices) {
        const QVector3D point = matrix.map(vertex);
        if (box.isEmpty())
            box = {point, point};
        for (int c = 0; c < 3; ++c) {
            box[0][c] = std::min(box[0][c], point[c]);
            box[1][c] = std::max(box[1][c], point[c]);
        }
    }
    return box;
}

// Every object with a mesh, in every frame, where the scene shows it.
QString misplaced(const Backend &backend, const Glb &glb) {
    const QVector<SceneObject> objects = backend.storedObjects();
    const Timing timing = backend.timing();
    for (int frame = timing.first; frame <= timing.last; ++frame) {
        const QVector<Pose> poses = posesAt(animatedNodes(objects), frame);
        for (int row = 0; row < objects.size(); ++row) {
            const int node = glb.node(objects[row].name);
            if (node < 0 || !objects[row].hasMesh() || !poses[row].visible)
                continue;
            const QVector<QVector3D> want = boxOf(objects[row], poses[row]), have = glb.box(node, frame - timing.first);
            for (int i = 0; i < 2; ++i)
                if ((want[i] - have[i]).length() > 2e-3f)
                    return QString("%1 at frame %2: %3 %4 %5, not %6 %7 %8").arg(objects[row].name).arg(frame)
                        .arg(have[i].x()).arg(have[i].y()).arg(have[i].z()).arg(want[i].x()).arg(want[i].y()).arg(want[i].z());
        }
    }
    return {};
}

// A car turned and stretched, with a wheel, a cap on the wheel, and a mirrored lamp.
const char car[] = "{'op': 'add', 'kind': 'cube', 'name': 'Car', 'position': [1, 1, 0], 'rotation': [0, 30, 10], 'scale': [4, 1, 2], 'color': '#cc2200'},"
                   "{'op': 'add', 'kind': 'cylinder', 'name': 'Wheel 1', 'position': [2, 0.4, 1], 'rotation': [90, 0, 0], 'scale': [0.8, 0.2, 0.8], 'color': '#111111', 'parent': 'Car'},"
                   "{'op': 'add', 'kind': 'cylinder', 'name': 'Wheel 2', 'position': [0, 0.4, 1], 'rotation': [90, 0, 0], 'scale': [0.8, 0.2, 0.8], 'color': '#111111', 'parent': 'Car'},"
                   "{'op': 'add', 'kind': 'cone', 'name': 'Cap', 'position': [2, 0.4, 1.2], 'scale': [0.2, 0.3, 0.1], 'color': '#dddddd', 'parent': 'Wheel 1'}";
} // namespace

class GltfNestTests : public QObject {
    Q_OBJECT

private slots:
    void childrenHangFromTheirParents() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + car + "]"), QString());
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing()));
        QCOMPARE(glb.above(glb.node("Car")), -1);
        QCOMPARE(glb.above(glb.node("Wheel 1")), glb.node("Car"));
        QCOMPARE(glb.above(glb.node("Cap")), glb.node("Wheel 1"));
        QCOMPARE(glb.list("scenes")[0].toObject().value("nodes").toArray(), QJsonArray{glb.node("Car")});
        QCOMPARE(misplaced(backend, glb), QString());
    }

    void whatMovesKeepsItsPlaceToo() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + car +
                                  ", {'op': 'scene', 'first': 1, 'last': 20},"
                                  "{'op': 'key', 'object': 'Car', 'channel': 'position', 'keys': [{'frame': 1, 'value': [1, 1, 0]}, {'frame': 20, 'value': [9, 1, 3]}]},"
                                  "{'op': 'key', 'object': 'Car', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 30, 10]}, {'frame': 20, 'value': [0, 200, 0]}]},"
                                  "{'op': 'key', 'object': 'Wheel 1', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [90, 0, 0]}, {'frame': 20, 'value': [90, 0, 720]}]}]"), QString());
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing()));
        QCOMPARE(glb.above(glb.node("Wheel 1")), glb.node("Car"));
        QCOMPARE(misplaced(backend, glb), QString());
        // The second wheel is only carried, which its parent's keys say.
        for (const QJsonValue &channel : glb.list("animations")[0].toObject().value("channels").toArray())
            QVERIFY(channel.toObject().value("target").toObject().value("node").toInt() != glb.node("Wheel 2"));
    }

    // A size that changes would be the children's too, and stretch them.
    void oneThatGrowsCarriesNoneInTheFile() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + car +
                                  ", {'op': 'scene', 'first': 1, 'last': 10},"
                                  "{'op': 'key', 'object': 'Wheel 1', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [0.8, 0.2, 0.8]}, {'frame': 10, 'value': [1.6, 0.4, 1.6]}]}]"), QString());
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing()));
        QCOMPARE(glb.above(glb.node("Wheel 1")), glb.node("Car"));
        QCOMPARE(glb.above(glb.node("Cap")), glb.node("Car"));
        QCOMPARE(misplaced(backend, glb), QString());
    }

    // Cameras and lights hang from what they are parented to, and carry what is
    // parented to them.
    void camerasAndLightsAreInTheTree() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + car +
                                  ", {'op': 'add', 'kind': 'point', 'name': 'Headlight', 'position': [3, 1, 0.5], 'parent': 'Car'},"
                                  "{'op': 'add', 'kind': 'cube', 'name': 'Moth', 'position': [3, 1.5, 0.5], 'scale': 0.1, 'parent': 'Headlight'},"
                                  "{'op': 'add', 'kind': 'camera', 'name': 'Chase', 'position': [-4, 3, 0], 'lookAt': 'Car', 'parent': 'Car'},"
                                  "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'position': [0, 9, 0], 'lookAt': [1, 0, 1]},"
                                  "{'op': 'scene', 'first': 1, 'last': 12},"
                                  "{'op': 'key', 'object': 'Car', 'channel': 'position', 'keys': [{'frame': 1, 'value': [1, 1, 0]}, {'frame': 12, 'value': [9, 1, 3]}]},"
                                  "{'op': 'key', 'object': 'Car', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 30, 10]}, {'frame': 12, 'value': [0, 200, 0]}]}]"), QString());
        QStringList leftOut;
        const QByteArray bytes = sceneGlbBytes(backend.storedObjects(), backend.timing(), nullptr, 1.5f, &leftOut);
        const Glb glb(bytes);
        QCOMPARE(glb.above(glb.node("Headlight")), glb.node("Car"));
        QCOMPARE(glb.above(glb.node("Moth")), glb.node("Headlight"));
        QCOMPARE(glb.above(glb.node("Chase")), glb.node("Car"));
        QCOMPARE(glb.above(glb.node("Sun")), -1);
        QCOMPARE(misplaced(backend, glb), QString());
        QVERIFY2(!leftOut.join('\n').contains("hang"), qPrintable(leftOut.join('\n')));
        const QVector<SceneObject> objects = backend.storedObjects();
        for (int frame = 1; frame <= 12; ++frame) {
            const QVector<Pose> poses = posesAt(animatedNodes(objects), frame);
            for (int row = 0; row < objects.size(); ++row) {
                if (objects[row].hasMesh())
                    continue;
                const QMatrix4x4 there = glb.shown(glb.node(objects[row].name), frame - 1);
                const QVector3D ahead = QQuaternion::fromEulerAngles(poses[row].rotation).rotatedVector({0, 0, -1});
                QVERIFY2((there.map(QVector3D()) - poses[row].position).length() < 2e-3f, qPrintable(objects[row].name));
                QVERIFY2((there.mapVector({0, 0, -1}).normalized() - ahead).length() < 2e-3f, qPrintable(objects[row].name));
            }
        }
        // And back.
        QTemporaryDir folder;
        QFile file(folder.filePath("stage.glb"));
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        Backend back;
        QVERIFY2(back.importModel(file.fileName()), qPrintable(back.error()));
        const auto parentOf = [&](const QString &name) {
            const QVector<SceneObject> &list = back.storedObjects();
            for (const SceneObject &object : list)
                if (object.name == name)
                    return object.parent > 0 ? list[back.rowOf(object.parent)].name : QString();
            return QString("missing");
        };
        QCOMPARE(parentOf("Headlight"), QString("Car"));
        QCOMPARE(parentOf("Moth"), QString("Headlight"));
        QCOMPARE(parentOf("Chase"), QString("Car"));
    }

    // Who hangs from another than its parent is said, and why.
    void whatHangsElsewhereIsSaid() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + car +
                                  ", {'op': 'add', 'kind': 'cube', 'name': 'Drill', 'scale': [0.1, 3, 0.1], 'position': [1, 1, 0]},"
                                  "{'op': 'add', 'kind': 'cube', 'name': 'Dust', 'scale': 0.1, 'position': [1, 3, 0], 'parent': 'Drill'},"
                                  "{'op': 'boolean', 'object': 'Car', 'with': ['Drill'], 'how': 'difference', 'live': true},"
                                  "{'op': 'scene', 'first': 1, 'last': 10},"
                                  "{'op': 'key', 'object': 'Wheel 1', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [0.8, 0.2, 0.8]}, {'frame': 10, 'value': [1.6, 0.4, 1.6]}]}]"), QString());
        QStringList leftOut;
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing(), nullptr, 1.5f, &leftOut));
        QCOMPARE(glb.node("Drill"), -1);
        QCOMPARE(glb.above(glb.node("Dust")), glb.node("Car"));
        QStringList said;
        for (const QString &sentence : std::as_const(leftOut))
            if (sentence.contains("hang"))
                said << sentence;
        QCOMPARE(said.size(), 2);
        QVERIFY2(said[0].contains("size is animated") && said[0].endsWith(": \"Cap\"."), qPrintable(said[0]));
        QVERIFY2(said[1].contains("isn't in the file") && said[1].endsWith(": \"Dust\"."), qPrintable(said[1]));
    }

    // What a formula changes is baked or said as what keys change is.
    void formulasAreAsKeys() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'scene', 'first': 1, 'last': 4},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Late'},"
                              "{'op': 'drive', 'object': 'Late', 'drives': {'visible': 'frame > 2'}},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Pulse'},"
                              "{'op': 'drive', 'object': 'Pulse', 'drives': {'emission': 'frame / 4'}},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Slider'},"
                              "{'op': 'drive', 'object': 'Slider', 'drives': {'position.x': 'frame'}},"
                              "{'op': 'add', 'kind': 'point', 'name': 'Beacon'},"
                              "{'op': 'drive', 'object': 'Beacon', 'drives': {'visible': 'frame > 2'}}]"), QString());
        QStringList leftOut;
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing(), nullptr, 1.5f, &leftOut));
        const auto size = [&](int frame) { return glb.shown(glb.node("Late"), frame).map(QVector3D(1, 1, 1)).length(); };
        QVERIFY(size(0) < 1e-6f && size(1) < 1e-6f);
        QVERIFY(size(2) > 1 && size(3) > 1);
        const QString said = leftOut.join('\n');
        QVERIFY2(said.contains("\"Pulse (emission)\""), qPrintable(said));
        QVERIFY2(said.contains("always on: \"Beacon\""), qPrintable(said));
        QVERIFY2(!said.contains("Late") && !said.contains("Slider") && !said.contains("no light"), qPrintable(said));
        const QJsonObject lamp = glb.json.value("extensions").toObject().value("KHR_lights_punctual").toObject().value("lights").toArray()[0].toObject();
        QVERIFY(lamp.value("intensity").toDouble() > 0);
    }

    void aMirroredParentFacesOut() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Up', 'scale': [-2, 1, 1]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Under', 'position': [0, 2, 0], 'parent': 'Up'}]"), QString());
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing()));
        QCOMPARE(misplaced(backend, glb), QString());
        const int node = glb.node("Up");
        QVERIFY(glb.shown(node, 0).determinant() > 0);
        // Each triangle's own side agrees with its points' normals.
        const QJsonObject primitive = glb.list("meshes")[glb.list("nodes")[node].toObject().value("mesh").toInt()].toObject().value("primitives").toArray()[0].toObject();
        const QJsonObject attributes = primitive.value("attributes").toObject();
        const int indices = primitive.value("indices").toInt();
        const qint64 start = glb.list("bufferViews")[glb.list("accessors")[indices].toObject().value("bufferView").toInt()].toObject().value("byteOffset").toInteger();
        const auto vector = [&](const char *name, int i) {
            const QVector<float> v = glb.floats(attributes.value(QLatin1String(name)).toInt(), i, 3);
            return QVector3D(v[0], v[1], v[2]);
        };
        for (int i = 0; i + 2 < glb.list("accessors")[indices].toObject().value("count").toInt(); i += 3) {
            int corner[3];
            for (int c = 0; c < 3; ++c)
                corner[c] = int(qFromLittleEndian<quint32>(glb.bin.constData() + start + 4 * (i + c)));
            const QVector3D side = QVector3D::crossProduct(vector("POSITION", corner[1]) - vector("POSITION", corner[0]), vector("POSITION", corner[2]) - vector("POSITION", corner[0]));
            QVERIFY(QVector3D::dotProduct(side, vector("NORMAL", corner[0])) > 0);
        }
    }

    void itComesBackWithItsParents() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + car + "]"), QString());
        QTemporaryDir folder;
        QFile file(folder.filePath("car.glb"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(sceneGlbBytes(backend.storedObjects(), backend.timing()));
        file.close();
        ObjImport import;
        QVERIFY(readGltf(file.fileName(), &import));
        QHash<QString, QString> above;
        for (const SceneObject &object : std::as_const(import.objects))
            above.insert(object.name, object.parent > 0 ? import.objects[object.parent - 1].name : QString());
        QCOMPARE(above.value("Car"), QString());
        QCOMPARE(above.value("Wheel 1"), QString("Car"));
        QCOMPARE(above.value("Wheel 2"), QString("Car"));
        QCOMPARE(above.value("Cap"), QString("Wheel 1"));
        const QVector<SceneObject> before = backend.storedObjects();
        for (const SceneObject &object : std::as_const(import.objects))
            for (const SceneObject &old : before)
                if (old.name == object.name) {
                    const QVector<QVector3D> a = boxOf(old, Pose{old.position, old.rotation, old.scale}), b = boxOf(object, Pose{object.position, object.rotation, object.scale});
                    QVERIFY2((a[0] - b[0]).length() < 2e-3f && (a[1] - b[1]).length() < 2e-3f, qPrintable(object.name));
                }
    }

    void materialsAreNamedAfterWhatWearsThem() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + car + "]"), QString());
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing()));
        QStringList names;
        for (const QJsonValue &material : glb.list("materials"))
            names << material.toObject().value("name").toString();
        QCOMPARE(names, (QStringList{"Car", "Wheel", "Cap"}));
    }

    void anStlIsWrittenAtAScale() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': [0.1, 0.2, 0.3]}]"), QString());
        QVector3D size;
        int triangles = 0;
        const QVector<SceneObject> objects = backend.storedObjects();
        const QByteArray large = stlBytes(objects, &triangles, 1000, &size);
        QCOMPARE(triangles, 12);
        QVERIFY2((size - QVector3D(100, 300, 200)).length() < 0.01f, qPrintable(QString("%1 %2 %3").arg(size.x()).arg(size.y()).arg(size.z())));
        QCOMPARE(large.size(), stlBytes(objects).size());
        QVERIFY(large != stlBytes(objects));
        QCOMPARE(stlBytes(objects, nullptr, 1), stlBytes(objects));
    }
};

QTEST_GUILESS_MAIN(GltfNestTests)
#include "gltfnest_tests.moc"
