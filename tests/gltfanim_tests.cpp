// glTF animation export on its own: posesAt() against the matrices it must
// agree with, and appendAnimation() against what the glTF specification asks
// of an animation, read back byte by byte, on a document made here and on
// the real exporter's output. No window and no QML.

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QVector4D>
#include <QtEndian>
#include <QtTest>
#include <cmath>

#include "gltfanim.h"
#include "gltfexport.h"
#include "lights.h"
#include "meshes.h"

namespace {
Track linear(Channel channel, QVector<QPair<int, QVector3D>> keys) {
    Track track{channel, {}};
    for (const auto &[frame, value] : keys)
        track.keys << Key{frame, value, Ease::Linear};
    return track;
}

Pose at(const QVector3D &position, const QVector3D &rotation = {}, const QVector3D &scale = {1, 1, 1}) {
    Pose pose;
    pose.position = position;
    pose.rotation = rotation;
    pose.scale = scale;
    return pose;
}

// Scale, then rotation, then position, as Qt Quick 3D places a Node.
QMatrix4x4 matrixOf(const Pose &pose) {
    QMatrix4x4 matrix;
    matrix.translate(pose.position);
    matrix.rotate(QQuaternion::fromEulerAngles(pose.rotation));
    matrix.scale(pose.scale);
    return matrix;
}

// The design's rule: a child is its own pose carried by how far its parent's
// shown pose is from the parent's rest, D = M(shown) · M(rest)⁻¹.
QMatrix4x4 carriedBy(const Pose &parentRest, const Pose &parentShown, const Pose &own) {
    return matrixOf(parentShown) * matrixOf(parentRest).inverted() * matrixOf(own);
}

QString differs(const QMatrix4x4 &got, const QMatrix4x4 &want, float tolerance = 1e-4f) {
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            if (std::abs(got(r, c) - want(r, c)) > tolerance) {
                QString text;
                QDebug(&text) << "got" << got << "want" << want;
                return text;
            }
        }
    }
    return {};
}

#define QCOMPARE_MATRIX(got, want)                                                                                     \
    do {                                                                                                               \
        const QString why = differs(got, want);                                                                        \
        QVERIFY2(why.isEmpty(), qPrintable(why));                                                                      \
    } while (false)

// ---- The .glb container, packed and unpacked as the specification lays it out.

quint32 word(const QByteArray &bytes, qsizetype at) {
    quint32 value = 0;
    if (at >= 0 && at + 4 <= bytes.size())
        memcpy(&value, bytes.constData() + at, 4);
    return qFromLittleEndian(value);
}

float floatAt(const QByteArray &bytes, qsizetype at) {
    const quint32 bits = word(bytes, at);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

void appendWord(QByteArray *bytes, quint32 value) {
    const quint32 little = qToLittleEndian(value);
    bytes->append(reinterpret_cast<const char *>(&little), 4);
}

QByteArray packGlb(const QJsonObject &root, QByteArray bin) {
    QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    while (json.size() % 4)
        json.append(' ');
    while (bin.size() % 4)
        bin.append('\0');
    QByteArray glb;
    appendWord(&glb, 0x46546C67);
    appendWord(&glb, 2);
    appendWord(&glb, quint32(12 + 8 + json.size() + (bin.isEmpty() ? 0 : 8 + bin.size())));
    appendWord(&glb, quint32(json.size()));
    appendWord(&glb, 0x4E4F534A);
    glb += json;
    if (!bin.isEmpty()) {
        appendWord(&glb, quint32(bin.size()));
        appendWord(&glb, 0x004E4942);
        glb += bin;
    }
    return glb;
}

struct Glb {
    QString problem;
    QJsonObject json;
    QByteArray bin;
};

Glb unpackGlb(const QByteArray &bytes) {
    Glb glb;
    if (bytes.size() < 20 || word(bytes, 0) != 0x46546C67 || word(bytes, 4) != 2 || word(bytes, 8) != quint32(bytes.size())
        || word(bytes, 16) != 0x4E4F534A) {
        glb.problem = "not a glb header";
        return glb;
    }
    const quint32 jsonLength = word(bytes, 12);
    glb.json = QJsonDocument::fromJson(bytes.mid(20, jsonLength)).object();
    const qsizetype next = 20 + jsonLength;
    if (next < bytes.size()) {
        if (word(bytes, next + 4) != 0x004E4942 || next + 8 + qsizetype(word(bytes, next)) != bytes.size())
            glb.problem = "a broken BIN chunk";
        glb.bin = bytes.mid(next + 8, word(bytes, next));
    }
    return glb;
}

int components(const QString &type) { return type == "SCALAR" ? 1 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : 0; }

// What the specification asks of the buffer, its views and its accessors,
// and of the animations; empty when it all holds.
QString checkAnimated(const QJsonObject &root, const QByteArray &bin) {
    const QJsonArray buffers = root.value("buffers").toArray();
    if (buffers.size() != 1)
        return "not one buffer";
    const qint64 length = buffers[0].toObject().value("byteLength").toInteger();
    if (length != bin.size() && !(length < bin.size() && bin.size() - length < 4))
        return QString("buffer byteLength %1 for %2 bytes").arg(length).arg(bin.size());
    const QJsonArray views = root.value("bufferViews").toArray();
    for (const QJsonValue &v : views) {
        const QJsonObject view = v.toObject();
        const qint64 offset = view.value("byteOffset").toInteger(), size = view.value("byteLength").toInteger();
        if (view.value("buffer").toInt(-1) != 0 || offset % 4 || size < 1 || offset + size > length)
            return "a buffer view out of its buffer or unaligned";
    }
    const QJsonArray accessors = root.value("accessors").toArray();
    for (const QJsonValue &a : accessors) {
        const QJsonObject accessor = a.toObject();
        const int view = accessor.value("bufferView").toInt(-1);
        if (view < 0 || view >= views.size() || accessor.value("count").toInt() < 1)
            return "an accessor without its view";
        const int size = components(accessor.value("type").toString());
        if (qint64(accessor.value("count").toInt()) * size * 4 != views[view].toObject().value("byteLength").toInteger())
            return "an accessor's count doesn't fill its view";
    }
    const int nodes = int(root.value("nodes").toArray().size());
    for (const QJsonValue &an : root.value("animations").toArray()) {
        const QJsonObject animation = an.toObject();
        const QJsonArray samplers = animation.value("samplers").toArray();
        const QJsonArray channels = animation.value("channels").toArray();
        if (samplers.isEmpty() || channels.isEmpty())
            return "an animation without samplers or channels";
        for (const QJsonValue &s : samplers) {
            const QJsonObject sampler = s.toObject();
            const QJsonObject input = accessors[sampler.value("input").toInt()].toObject();
            const QJsonObject output = accessors[sampler.value("output").toInt()].toObject();
            if (input.value("type").toString() != "SCALAR" || !input.contains("min") || !input.contains("max"))
                return "a sampler input that isn't scalar with min and max";
            if (input.value("count") != output.value("count"))
                return "a sampler whose input and output differ in count";
            if (views[input.value("bufferView").toInt()].toObject().contains("target")
                || views[output.value("bufferView").toInt()].toObject().contains("target"))
                return "an animation view with a target";
        }
        for (const QJsonValue &c : channels) {
            const QJsonObject channel = c.toObject();
            const int node = channel.value("target").toObject().value("node").toInt(-1);
            if (node < 0 || node >= nodes)
                return "a channel's node isn't a node";
            const int sampler = channel.value("sampler").toInt(-1);
            if (sampler < 0 || sampler >= samplers.size())
                return "a channel's sampler isn't a sampler";
        }
    }
    return {};
}

QVector<float> floats(const QJsonObject &root, const QByteArray &bin, int accessor) {
    const QJsonObject a = root.value("accessors").toArray()[accessor].toObject();
    const qint64 offset = root.value("bufferViews").toArray()[a.value("bufferView").toInt()].toObject().value("byteOffset").toInteger();
    const int count = a.value("count").toInt() * components(a.value("type").toString());
    QVector<float> values;
    for (int i = 0; i < count; ++i)
        values << floatAt(bin, offset + 4 * qint64(i));
    return values;
}

// The output accessor driving one path of one node, or -1.
int outputFor(const QJsonObject &root, int node, const QString &path) {
    const QJsonObject animation = root.value("animations").toArray()[0].toObject();
    for (const QJsonValue &c : animation.value("channels").toArray()) {
        const QJsonObject target = c.toObject().value("target").toObject();
        if (target.value("node").toInt() == node && target.value("path").toString() == path)
            return animation.value("samplers").toArray()[c.toObject().value("sampler").toInt()].toObject().value("output").toInt();
    }
    return -1;
}

QVector<QQuaternion> quaternions(const QJsonObject &root, const QByteArray &bin, int accessor) {
    const QVector<float> values = floats(root, bin, accessor);
    QVector<QQuaternion> result;
    for (qsizetype i = 0; i + 3 < values.size(); i += 4)
        result << QQuaternion(values[i + 3], values[i], values[i + 1], values[i + 2]);
    return result;
}

QJsonObject minimalDocument(int nodes) {
    QJsonArray list;
    for (int i = 0; i < nodes; ++i)
        list << QJsonObject{{"name", QString("node %1").arg(i)}};
    return {{"asset", QJsonObject{{"version", "2.0"}}}, {"nodes", list}};
}

SceneObject cubeObject(const QString &name, const QVector3D &position) {
    SceneObject object;
    object.name = name;
    object.kind = "cube";
    object.mesh = makePrimitive("cube");
    object.position = position;
    return object;
}

// The scene the Blender check imports: a cube that moves and turns about Y
// twice over frames 1 to 49, and an unkeyed child beside it.
QVector<AnimatedNode> spinningCube() {
    AnimatedNode cube{at({0, 0, 0}), {}, -1, true};
    cube.tracks << linear(Channel::Position, {{1, {0, 0, 0}}, {49, {4, 0, -2}}})
                << linear(Channel::Rotation, {{1, {0, 0, 0}}, {49, {0, 720, 0}}});
    AnimatedNode child{at({2, 1, 0}), {}, 0, true};
    return {cube, child};
}
} // namespace

class GltfanimTests : public QObject {
    Q_OBJECT
private slots:
    // ---- posesAt

    void noParentsIsPosedPerNode() {
        QVector<AnimatedNode> nodes;
        nodes << AnimatedNode{at({1, 2, 3}, {10, 20, 30}), {linear(Channel::Position, {{1, {0, 0, 0}}, {11, {10, 0, 0}}})}, -1}
              << AnimatedNode{at({0, 0, 0}), {linear(Channel::Rotation, {{5, {0, 0, 0}}, {9, {0, 720, 0}}})}, -1}
              << AnimatedNode{at({-1, 0, 0}, {}, {2, 2, 2}), {}, -1};
        for (double frame : {0.0, 1.0, 6.5, 7.0, 30.0}) {
            const QVector<Pose> poses = posesAt(nodes, frame);
            QCOMPARE(poses.size(), nodes.size());
            for (qsizetype i = 0; i < nodes.size(); ++i) {
                const Pose want = posed(nodes[i].rest, nodes[i].tracks, frame);
                QCOMPARE(poses[i].position, want.position);
                QCOMPARE(poses[i].rotation, want.rotation);
                QCOMPARE(poses[i].scale, want.scale);
            }
        }
        // Rotation isn't wrapped on the way: 720 stays 720.
        QCOMPARE(posesAt(nodes, 9)[1].rotation, QVector3D(0, 720, 0));
    }

    void unkeyedChildFollowsMovingParent() {
        QVector<AnimatedNode> nodes;
        nodes << AnimatedNode{at({0, 0, 0}), {linear(Channel::Position, {{1, {0, 0, 0}}, {11, {10, 0, 0}}})}, -1}
              << AnimatedNode{at({1, 2, 3}, {0, 30, 0}), {}, 0};
        QVector<Pose> poses = posesAt(nodes, 6);
        QCOMPARE(poses[1].position, QVector3D(6, 2, 3));
        QCOMPARE(poses[1].rotation, QVector3D(0, 30, 0));
        QCOMPARE(poses[1].scale, QVector3D(1, 1, 1));
        // At the parent's rest, the child is at its own.
        poses = posesAt(nodes, 1);
        QCOMPARE(poses[1].position, QVector3D(1, 2, 3));
    }

    void wheelSpinsOnMovingCar() {
        // The car drives and turns a quarter; the wheel spins twice about
        // its axle on its own keys.
        AnimatedNode car{at({0, 0, 0}), {}, -1};
        car.tracks << linear(Channel::Position, {{1, {0, 0, 0}}, {25, {12, 0, 4}}})
                   << linear(Channel::Rotation, {{1, {0, 0, 0}}, {25, {0, 90, 0}}});
        AnimatedNode wheel{at({1, -0.5f, 1}, {0, 0, 90}), {}, 0};
        wheel.tracks << linear(Channel::Rotation, {{1, {0, 0, 90}}, {25, {720, 0, 90}}});
        const QVector<AnimatedNode> nodes{car, wheel};
        for (double frame : {1.0, 4.0, 9.5, 13.0, 20.0, 25.0}) {
            const QVector<Pose> poses = posesAt(nodes, frame);
            const Pose own = posed(wheel.rest, wheel.tracks, frame);
            QCOMPARE_MATRIX(matrixOf(poses[1]), carriedBy(car.rest, poses[0], own));
        }
    }

    void chainOfThreeCarriesAllTheWay() {
        // Listed child first, so parents must be found before they're met.
        AnimatedNode child{at({3, 0, 0}, {0, 0, 15}), {}, 1};
        AnimatedNode middle{at({2, 0, 0}), {}, 2};
        AnimatedNode top{at({0, 0, 0}), {}, -1};
        top.tracks << linear(Channel::Rotation, {{1, {0, 0, 0}}, {11, {30, 90, 0}}})
                   << linear(Channel::Position, {{1, {0, 0, 0}}, {11, {0, 5, 0}}});
        const QVector<AnimatedNode> nodes{child, middle, top};
        for (double frame : {1.0, 3.0, 6.0, 11.0}) {
            const QVector<Pose> poses = posesAt(nodes, frame);
            const QMatrix4x4 change = matrixOf(poses[2]) * matrixOf(top.rest).inverted();
            QCOMPARE_MATRIX(matrixOf(poses[1]), change * matrixOf(middle.rest));
            QCOMPARE_MATRIX(matrixOf(poses[0]), change * matrixOf(child.rest));
        }
        // A quarter turn about Y takes the child from x = 3 to z = -3.
        AnimatedNode turning{at({0, 0, 0}), {linear(Channel::Rotation, {{1, {0, 0, 0}}, {2, {0, 90, 0}}})}, -1};
        const QVector<Pose> poses = posesAt({child, middle, turning}, 2);
        QVERIFY((poses[0].position - QVector3D(0, 0, -3)).length() < 1e-4f);
    }

    void parentTurnedAtRest() {
        // The parent rests turned; only its move from there carries the child.
        AnimatedNode parent{at({1, 1, 1}, {0, 0, 90}), {}, -1};
        parent.tracks << linear(Channel::Position, {{1, {1, 1, 1}}, {9, {1, 1, 9}}})
                      << linear(Channel::Rotation, {{1, {0, 0, 90}}, {9, {45, 0, 90}}});
        AnimatedNode child{at({2, 1, 1}, {10, 0, 0}), {}, 0};
        const QVector<AnimatedNode> nodes{parent, child};
        QCOMPARE(posesAt(nodes, 1)[1].position, child.rest.position);
        for (double frame : {2.0, 5.0, 9.0}) {
            const QVector<Pose> poses = posesAt(nodes, frame);
            QCOMPARE_MATRIX(matrixOf(poses[1]), carriedBy(parent.rest, poses[0], child.rest));
        }
    }

    void parentScaledOverTime() {
        AnimatedNode parent{at({0, 0, 0}), {linear(Channel::Scale, {{1, {1, 1, 1}}, {11, {3, 3, 3}}})}, -1};
        AnimatedNode child{at({1, 0, 0}, {0, 45, 0}, {1, 2, 1}), {}, 0};
        // A light carried by a scaling parent moves with it but keeps its size.
        AnimatedNode light{at({0, 2, 0}), {}, 0, false};
        const QVector<AnimatedNode> nodes{parent, child, light};
        for (double frame : {1.0, 6.0, 11.0}) {
            const QVector<Pose> poses = posesAt(nodes, frame);
            QCOMPARE_MATRIX(matrixOf(poses[1]), carriedBy(parent.rest, poses[0], child.rest));
            QCOMPARE(poses[2].scale, QVector3D(1, 1, 1));
        }
        const QVector<Pose> poses = posesAt(nodes, 11);
        QCOMPARE(poses[1].position, QVector3D(3, 0, 0));
        QCOMPARE(poses[2].position, QVector3D(0, 6, 0));
        // Uneven scale along the child's own axes is exact too.
        AnimatedNode stretching{at({0, 0, 0}), {linear(Channel::Scale, {{1, {1, 1, 1}}, {11, {2, 1, 3}}})}, -1};
        AnimatedNode upright{at({1, 1, 1}, {}, {1, 1, 1}), {}, 0};
        const QVector<Pose> stretched = posesAt({stretching, upright}, 11);
        QCOMPARE_MATRIX(matrixOf(stretched[1]), carriedBy(stretching.rest, stretched[0], upright.rest));
    }

    void childKeyedWhileParentMoves() {
        AnimatedNode parent{at({0, 0, 0}), {}, -1};
        parent.tracks << linear(Channel::Position, {{1, {0, 0, 0}}, {21, {0, 0, 10}}})
                      << linear(Channel::Rotation, {{1, {0, 0, 0}}, {21, {0, 180, 0}}});
        AnimatedNode child{at({1, 0, 0}), {}, 0};
        child.tracks << linear(Channel::Position, {{1, {1, 0, 0}}, {21, {1, 4, 0}}})
                     << linear(Channel::Scale, {{1, {1, 1, 1}}, {21, {0.5f, 0.5f, 0.5f}}});
        const QVector<AnimatedNode> nodes{parent, child};
        for (double frame : {1.0, 7.0, 14.5, 21.0}) {
            const QVector<Pose> poses = posesAt(nodes, frame);
            QCOMPARE_MATRIX(matrixOf(poses[1]), carriedBy(parent.rest, poses[0], posed(child.rest, child.tracks, frame)));
        }
    }

    void loopedParentsDoNotHang() {
        QVector<AnimatedNode> nodes;
        nodes << AnimatedNode{at({1, 0, 0}), {linear(Channel::Position, {{1, {1, 0, 0}}, {2, {2, 0, 0}}})}, 1}
              << AnimatedNode{at({0, 1, 0}), {}, 0} << AnimatedNode{at({0, 0, 1}), {}, 7};
        const QVector<Pose> poses = posesAt(nodes, 2);
        QCOMPARE(poses.size(), 3);
        // A parent past the end is no parent.
        QCOMPARE(poses[2].position, QVector3D(0, 0, 1));
        QVERIFY(std::isfinite(poses[0].position.x()) && std::isfinite(poses[1].position.x()));
    }

    void fastEnoughForPlayback() {
        // Hundreds of objects, half of them children, at 60 frames a second.
        QVector<AnimatedNode> nodes;
        for (int i = 0; i < 500; ++i) {
            AnimatedNode node{at({float(i), 0, 0}), {}, i % 2 ? i - 1 : -1};
            if (i % 4 == 0)
                node.tracks << linear(Channel::Position, {{1, {float(i), 0, 0}}, {120, {float(i), 5, 0}}})
                            << linear(Channel::Rotation, {{1, {0, 0, 0}}, {120, {0, 360, 0}}});
            nodes << node;
        }
        QElapsedTimer timer;
        timer.start();
        for (int frame = 1; frame <= 60; ++frame)
            QCOMPARE(posesAt(nodes, frame + 0.5).size(), 500);
        const qint64 elapsed = timer.elapsed();
        qInfo() << "posesAt: 60 frames of 500 objects in" << elapsed << "ms";
        // A second of playback has to cost well under a second.
        QVERIFY2(elapsed < 500, qPrintable(QString::number(elapsed)));
    }

    // ---- appendAnimation

    void bakesMovingNodesOnly() {
        QJsonObject gltf = minimalDocument(4);
        QByteArray bin;
        QVector<AnimatedNode> nodes;
        nodes << AnimatedNode{at({0, 0, 0}), {linear(Channel::Position, {{5, {0, 0, 0}}, {29, {24, 0, 0}}})}, -1}
              << AnimatedNode{at({0, 3, 0}), {}, -1}                            // Never moves.
              << AnimatedNode{at({1, 1, 1}), {}, 0}                             // Carried.
              << AnimatedNode{at({5, 0, 0}), {linear(Channel::Scale, {{1, {2, 2, 2}}})}, -1}; // Keyed off rest, still.
        const Timing timing{5, 29, 24};
        QCOMPARE(appendAnimation(&gltf, &bin, nodes, {}, timing), 3);
        QVERIFY2(checkAnimated(gltf, bin).isEmpty(), qPrintable(checkAnimated(gltf, bin)));
        QCOMPARE(bin.size() % 4, 0);
        QCOMPARE(gltf.value("buffers").toArray()[0].toObject().value("byteLength").toInteger(), bin.size());

        const QJsonArray animations = gltf.value("animations").toArray();
        QCOMPARE(animations.size(), 1);
        const QJsonObject animation = animations[0].toObject();
        QCOMPARE(animation.value("name").toString(), QString("Animation"));
        const QJsonArray channels = animation.value("channels").toArray();
        const QJsonArray samplers = animation.value("samplers").toArray();
        QCOMPARE(channels.size(), 9);
        QCOMPARE(samplers.size(), 9);
        QSet<int> targets;
        QStringList paths;
        for (const QJsonValue &c : channels) {
            const QJsonObject target = c.toObject().value("target").toObject();
            targets.insert(target.value("node").toInt());
            paths << target.value("path").toString();
        }
        QCOMPARE(targets, QSet<int>({0, 2, 3}));
        QCOMPARE(paths.count("translation"), 3);
        QCOMPARE(paths.count("rotation"), 3);
        QCOMPARE(paths.count("scale"), 3);

        // Every sampler shares one time line: 25 frames from 0 a 24th apart.
        const int input = samplers[0].toObject().value("input").toInt();
        for (const QJsonValue &s : samplers) {
            QCOMPARE(s.toObject().value("input").toInt(), input);
            QCOMPARE(s.toObject().value("interpolation").toString(), QString("LINEAR"));
        }
        const QJsonObject time = gltf.value("accessors").toArray()[input].toObject();
        QCOMPARE(time.value("count").toInt(), 25);
        QCOMPARE(time.value("componentType").toInt(), 5126);
        QCOMPARE(time.value("min").toArray()[0].toDouble(), 0.0);
        QCOMPARE(time.value("max").toArray()[0].toDouble(), 1.0);
        const QVector<float> times = floats(gltf, bin, input);
        for (int k = 0; k < times.size(); ++k)
            QCOMPARE(times[k], float(k / 24.0));

        // The values are posesAt()'s at each frame.
        const QVector<float> moved = floats(gltf, bin, outputFor(gltf, 2, "translation"));
        QCOMPARE(moved.size(), 75);
        for (int k = 0; k < 25; ++k) {
            const Pose pose = posesAt(nodes, 5 + k)[2];
            QCOMPARE(QVector3D(moved[3 * k], moved[3 * k + 1], moved[3 * k + 2]), pose.position);
        }
        const QVector<float> scaled = floats(gltf, bin, outputFor(gltf, 3, "scale"));
        QCOMPARE(QVector3D(scaled[0], scaled[1], scaled[2]), QVector3D(2, 2, 2));
        QCOMPARE(outputFor(gltf, 1, "translation"), -1);

        // And the whole of it packs into a .glb that reads back the same.
        const Glb glb = unpackGlb(packGlb(gltf, bin));
        QVERIFY2(glb.problem.isEmpty(), qPrintable(glb.problem));
        QCOMPARE(glb.json, gltf);
        QCOMPARE(glb.bin, bin);
    }

    void targetsTheNodesItIsGiven() {
        QJsonObject gltf = minimalDocument(6);
        QByteArray bin;
        const QVector<AnimatedNode> nodes{
            AnimatedNode{at({0, 0, 0}), {linear(Channel::Position, {{1, {0, 0, 0}}, {3, {1, 0, 0}}})}, -1},
            AnimatedNode{at({0, 0, 0}), {linear(Channel::Rotation, {{1, {0, 0, 0}}, {3, {0, 90, 0}}})}, -1}};
        QCOMPARE(appendAnimation(&gltf, &bin, nodes, {3, 5}, Timing{1, 3, 30}), 2);
        QVERIFY(outputFor(gltf, 3, "translation") >= 0);
        QVERIFY(outputFor(gltf, 5, "rotation") >= 0);
        QCOMPARE(outputFor(gltf, 0, "translation"), -1);
        QCOMPARE(outputFor(gltf, 1, "translation"), -1);
    }

    void aNodeWithoutAGltfNodeCarriesButGetsNoChannels() {
        // A keyed parent the file has no node for (a camera, say) still
        // carries its child, which is animated; it gets no channels itself.
        QJsonObject gltf = minimalDocument(1);
        QByteArray bin;
        const QVector<AnimatedNode> nodes{
            AnimatedNode{at({0, 0, 0}), {linear(Channel::Position, {{1, {0, 0, 0}}, {3, {2, 0, 0}}})}, -1, false},
            AnimatedNode{at({0, 1, 0}), {}, 0}};
        QCOMPARE(appendAnimation(&gltf, &bin, nodes, {-1, 0}, Timing{1, 3, 30}), 1);
        const QJsonArray channels = gltf.value("animations").toArray()[0].toObject().value("channels").toArray();
        QCOMPARE(channels.size(), 3);
        for (const QJsonValue &channel : channels)
            QCOMPARE(channel.toObject().value("target").toObject().value("node").toInt(), 0);
        QVERIFY(outputFor(gltf, 0, "translation") >= 0);

        // When only such nodes move, nothing at all is added.
        QJsonObject still = minimalDocument(1);
        const QJsonObject before = still;
        QByteArray stillBin("abcd");
        const QVector<AnimatedNode> alone{
            AnimatedNode{at({0, 0, 0}), {linear(Channel::Position, {{1, {0, 0, 0}}, {3, {2, 0, 0}}})}, -1, false},
            AnimatedNode{at({5, 0, 0}), {}, -1}};
        QCOMPARE(appendAnimation(&still, &stillBin, alone, {-1, 0}, Timing{1, 3, 30}), 0);
        QCOMPARE(still, before);
        QCOMPARE(stillBin, QByteArray("abcd"));
    }

    void nothingMovingAddsNothing() {
        QJsonObject gltf = minimalDocument(2);
        const QJsonObject before = gltf;
        QByteArray bin("abcdef");
        const QVector<AnimatedNode> nodes{AnimatedNode{at({1, 2, 3}), {}, -1}, AnimatedNode{at({0, 0, 0}), {}, 0}};
        QCOMPARE(appendAnimation(&gltf, &bin, nodes, {}, Timing{}), 0);
        QCOMPARE(gltf, before);
        QCOMPARE(bin, QByteArray("abcdef"));
    }

    void padsAfterWhatIsThere() {
        // A buffer that doesn't end on four bytes is padded before the
        // animation's views, and its length is brought up to date.
        QJsonObject gltf = minimalDocument(1);
        gltf.insert("buffers", QJsonArray{QJsonObject{{"byteLength", 6}}});
        gltf.insert("bufferViews", QJsonArray{QJsonObject{{"buffer", 0}, {"byteOffset", 0}, {"byteLength", 6}}});
        QByteArray bin("abcdef");
        const QVector<AnimatedNode> nodes{
            AnimatedNode{at({0, 0, 0}), {linear(Channel::Position, {{1, {0, 0, 0}}, {2, {1, 0, 0}}})}, -1}};
        QCOMPARE(appendAnimation(&gltf, &bin, nodes, {}, Timing{1, 2, 24}), 1);
        const QJsonArray views = gltf.value("bufferViews").toArray();
        QCOMPARE(views[0].toObject().value("byteLength").toInt(), 6);
        QCOMPARE(views[1].toObject().value("byteOffset").toInt(), 8);
        QCOMPARE(bin.left(8), QByteArray("abcdef\0\0", 8));
        QCOMPARE(gltf.value("buffers").toArray()[0].toObject().value("byteLength").toInteger(), bin.size());
        QCOMPARE(bin.size() % 4, 0);
    }

    void turnsStayWholeAndShort() {
        QJsonObject gltf = minimalDocument(2);
        QByteArray bin;
        const QVector<AnimatedNode> nodes = spinningCube();
        QCOMPARE(appendAnimation(&gltf, &bin, nodes, {}, Timing{1, 49, 24}), 2);
        for (int node : {0, 1}) {
            const QVector<QQuaternion> turns = quaternions(gltf, bin, outputFor(gltf, node, "rotation"));
            QCOMPARE(turns.size(), 49);
            double total = 0;
            for (qsizetype k = 0; k < turns.size(); ++k) {
                QVERIFY(std::abs(turns[k].length() - 1) < 1e-5f);
                // Each the same turn posesAt() gives, either sign.
                const QQuaternion want = QQuaternion::fromEulerAngles(posesAt(nodes, 1 + k)[node].rotation);
                QVERIFY(std::abs(std::abs(QQuaternion::dotProduct(turns[k], want)) - 1) < 1e-5f);
                if (k) {
                    const float dot = QQuaternion::dotProduct(turns[k - 1], turns[k]);
                    QVERIFY2(dot >= 0, "consecutive rotations on opposite sides");
                    total += 2 * std::acos(std::min(1.0f, dot)) * 180 / M_PI;
                }
            }
            // Two whole turns, 15° a frame, and not none.
            QVERIFY2(std::abs(total - 720) < 0.1, qPrintable(QString::number(total)));
        }
    }

    void extendsTheRealExport() {
        // The exporter's own output, read back, animated, and packed again:
        // the seam the exporter will call through.
        QVector<SceneObject> objects{cubeObject("car", {0, 0, 0}), cubeObject("wheel", {1, 0, 1})};
        SceneObject lamp;
        lamp.name = "lamp";
        lamp.kind = lightKinds().first();
        lamp.position = {0, 4, 0};
        objects << lamp;
        Glb glb = unpackGlb(glbBytes(objects));
        QVERIFY2(glb.problem.isEmpty(), qPrintable(glb.problem));
        const QJsonArray meshAccessors = glb.json.value("accessors").toArray();
        const QByteArray meshData = glb.bin;

        QVector<AnimatedNode> nodes;
        nodes << AnimatedNode{at({0, 0, 0}), {linear(Channel::Position, {{1, {0, 0, 0}}, {10, {9, 0, 0}}})}, -1}
              << AnimatedNode{at({1, 0, 1}), {linear(Channel::Rotation, {{1, {0, 0, 0}}, {10, {360, 0, 0}}})}, 0}
              << AnimatedNode{at({0, 4, 0}), {}, -1, false};
        QCOMPARE(appendAnimation(&glb.json, &glb.bin, nodes, {0, 1, 2}, Timing{1, 10, 24}), 2);
        const Glb again = unpackGlb(packGlb(glb.json, glb.bin));
        QVERIFY2(again.problem.isEmpty(), qPrintable(again.problem));
        QVERIFY2(checkAnimated(again.json, again.bin).isEmpty(), qPrintable(checkAnimated(again.json, again.bin)));
        // What the exporter wrote is untouched and where it was.
        QCOMPARE(again.bin.left(meshData.size()), meshData);
        const QJsonArray accessors = again.json.value("accessors").toArray();
        for (qsizetype i = 0; i < meshAccessors.size(); ++i)
            QCOMPARE(accessors[i], meshAccessors[i]);
        QCOMPARE(again.json.value("meshes"), glb.json.value("meshes"));
        QVERIFY(outputFor(again.json, 0, "translation") >= 0);
        QVERIFY(outputFor(again.json, 1, "rotation") >= 0);
        QCOMPARE(outputFor(again.json, 2, "translation"), -1);
        // The wheel is carried along: its last translation is 9 further on.
        const QVector<float> wheel = floats(again.json, again.bin, outputFor(again.json, 1, "translation"));
        QCOMPARE(QVector3D(wheel[27], wheel[28], wheel[29]), QVector3D(10, 0, 1));
    }

    // Writes the file the Blender check imports, and what it should find
    // there, when OMABLEND_GLTFANIM_OUT names a folder. Not a check itself.
    void writeBlenderSample() {
        const QString folder = qEnvironmentVariable("OMABLEND_GLTFANIM_OUT");
        if (folder.isEmpty())
            QSKIP("OMABLEND_GLTFANIM_OUT not set");
        const QVector<AnimatedNode> nodes = spinningCube();
        QVector<SceneObject> objects{cubeObject("Spinner", nodes[0].rest.position), cubeObject("Rider", nodes[1].rest.position)};
        Glb glb = unpackGlb(glbBytes(objects));
        const Timing timing{1, 49, 24};
        QCOMPARE(appendAnimation(&glb.json, &glb.bin, nodes, {}, timing), 2);
        QFile file(folder + "/spin.glb");
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(packGlb(glb.json, glb.bin));
        file.close();

        QJsonArray expected;
        for (int frame : {1, 7, 19, 25, 37, 49}) {
            const QVector<Pose> poses = posesAt(nodes, frame);
            QJsonObject entry{{"frame", frame}};
            for (int i = 0; i < 2; ++i) {
                const QQuaternion q = QQuaternion::fromEulerAngles(poses[i].rotation).normalized();
                entry.insert(objects[i].name,
                             QJsonObject{{"translation", QJsonArray{poses[i].position.x(), poses[i].position.y(), poses[i].position.z()}},
                                         {"rotation", QJsonArray{q.x(), q.y(), q.z(), q.scalar()}}});
            }
            expected << entry;
        }
        QFile json(folder + "/expected.json");
        QVERIFY(json.open(QIODevice::WriteOnly));
        json.write(QJsonDocument(QJsonObject{{"fps", timing.fps}, {"first", timing.first}, {"last", timing.last},
                                             {"frames", expected}})
                       .toJson());
    }
};

QTEST_MAIN(GltfanimTests)
#include "gltfanim_tests.moc"
