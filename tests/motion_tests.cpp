// Timing: turns keyed the short way round, the eases, keys retimed, cuts
// between cameras, and what an animation becomes in a .glb and in a diff. The
// operations go through applyOps() on a Backend, and the commands through the
// built binary, as an agent drives it.

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDir>
#include <QProcess>
#include <QQuaternion>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>
#include <cstring>

#include "animation.h"
#include "backend.h"
#include "describe.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "gpu.h"
#include "modifiers.h"
#include "retime.h"
#include "scenediff.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
QJsonArray ops(const char *text) {
    QByteArray json(text);
    json.replace('\'', '"');
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("Bad test JSON: %s in %s", qPrintable(error.errorString()), json.constData());
    return document.array();
}

struct Applied {
    bool ok = false;
    QJsonArray results;
    QString error;
    QJsonObject retimed(int i = 0) const { return results[i].toObject().value("retimed").toObject(); }
};

Applied apply(Backend &backend, const char *text) {
    Applied applied;
    int failedAt = -1;
    applied.ok = applyOps(backend, ops(text), &applied.results, &applied.error, &failedAt);
    return applied;
}

Track track(Channel channel, const QVector<Key> &keys) { return {channel, keys}; }
Key key(int frame, float value, Ease ease = Ease::Smooth) { return {frame, {value, 0, 0}, ease}; }

double at(const Track &track, double frame) {
    QVector3D value;
    valueAt(track, frame, &value);
    return value.x();
}

QVector<int> frames(const Backend &backend, const QString &name, Channel channel) {
    QVector<int> list;
    for (const SceneObject &object : backend.storedObjects())
        if (object.name == name)
            if (const Track *found = trackFor(object.tracks, channel))
                for (const Key &key : found->keys)
                    list << key.frame;
    return list;
}

const SceneObject &object(const Backend &backend, const QString &name) {
    for (const SceneObject &one : backend.storedObjects())
        if (one.name == name)
            return one;
    qFatal("No object %s", qPrintable(name));
}

// Where an object faces at a frame.
QVector3D facing(const Backend &backend, const QString &name, double frame) {
    for (const SceneObject &one : shownScene(backend.storedObjects(), frame))
        if (one.name == name)
            return QQuaternion::fromEulerAngles(one.rotation).rotatedVector({0, 0, -1});
    return {};
}

struct Glb {
    QJsonObject json;
    QByteArray bin;

    explicit Glb(const QByteArray &bytes) {
        const auto word = [&](qsizetype place) { return qFromLittleEndian<quint32>(bytes.constData() + place); };
        const quint32 size = word(12);
        json = QJsonDocument::fromJson(bytes.mid(20, size)).object();
        if (bytes.size() > 28 + size)
            bin = bytes.mid(28 + size);
    }
    QVector<QVector3D> vectors(int accessor) const {
        const QJsonObject entry = json.value("accessors").toArray()[accessor].toObject();
        const QJsonObject view = json.value("bufferViews").toArray()[entry.value("bufferView").toInt()].toObject();
        const char *from = bin.constData() + view.value("byteOffset").toInt() + entry.value("byteOffset").toInt();
        QVector<QVector3D> list(entry.value("count").toInt());
        for (qsizetype i = 0; i < list.size(); ++i)
            for (int k = 0; k < 3; ++k) {
                float value;
                std::memcpy(&value, from + (i * 3 + k) * 4, 4);
                list[i][k] = value;
            }
        return list;
    }
    // A node's sampler for a path, or an empty one.
    QJsonObject sampler(const QString &node, const QString &path) const {
        const QJsonObject animation = json.value("animations").toArray()[0].toObject();
        const QJsonArray nodes = json.value("nodes").toArray();
        for (const QJsonValue &value : animation.value("channels").toArray()) {
            const QJsonObject target = value.toObject().value("target").toObject();
            if (target.value("path").toString() == path && nodes[target.value("node").toInt()].toObject().value("name").toString() == node)
                return animation.value("samplers").toArray()[value.toObject().value("sampler").toInt()].toObject();
        }
        return {};
    }
};

struct Result {
    int code = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};

// A cube that goes, waits, turns at 88 and goes on, and one that follows.
const char *const film =
    "[{'op': 'add', 'kind': 'cube', 'name': 'Train'}, {'op': 'add', 'kind': 'cube', 'name': 'Bird'},"
    " {'op': 'scene', 'first': 1, 'last': 216},"
    " {'op': 'key', 'object': 'Train', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]},"
    "  {'frame': 40, 'value': [4, 0, 0]}, {'frame': 88, 'value': [9, 0, 0]}, {'frame': 216, 'value': [20, 0, 0]}]},"
    " {'op': 'key', 'object': 'Bird', 'channel': 'position', 'keys': [{'frame': 60, 'value': [0, 1, 0]},"
    "  {'frame': 120, 'value': [0, 5, 0]}, {'frame': 200, 'value': [0, 9, 0]}]},"
    " {'op': 'key', 'object': 'Bird', 'channel': 'visible', 'keys': [{'frame': 1, 'value': false}, {'frame': 60, 'value': true}]}]";
} // namespace

class MotionTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;

    QString path(const QString &name) const { return m_dir.filePath(name); }

    Result run(const QStringList &arguments, const QByteArray &input = {}) {
        QProcess process;
        process.setWorkingDirectory(m_dir.path());
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        process.write(input);
        process.closeWriteChannel();
        Result result;
        if (!process.waitForFinished(120000)) {
            process.kill();
            process.waitForFinished();
            return result;
        }
        result.code = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
        result.out = process.readAllStandardOutput();
        result.err = process.readAllStandardError();
        return result;
    }

    // What a frame makes anew is drawn anew. Each stands in a square of its
    // own, and nothing but the frame moves it: a recipe given the frame, one
    // given a number with keys, copies as far apart whatever their size, a hole
    // cut by what goes past, one cut by a recipe, hair on what grows, and
    // copies of it among particles.
    static bool startFollowers(Backend &backend) {
        const QString tower = "'modifiers': [{'type': 'recipe', 'recipe': {'name': 'Tower', 'inputs': {'now': 1}, 'nodes': {'box': {'node': 'cube', 'size': [0.4, '0.3 + 0.015 * now', 0.4]}}, 'result': 'box'}, 'inputs': {'now': '%1'}}]";
        const QString byFrame = tower.arg("frame");
        QString text = "[{'op': 'scene', 'width': 640, 'height': 360, 'transparent': true, 'first': 1, 'last': 60},"
            "{'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 10], 'rotation': [0, 0, 0], 'height': 3.6},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Given', 'position': [-2.4, 0.9, 0], " + byFrame + "},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Keyed', 'position': [-0.8, 0.9, 0], " + tower.arg("1") + "},"
            "{'op': 'number', 'object': 'Keyed', 'numbers': {'t': 1}}, {'op': 'modifier', 'object': 'Keyed', 'index': 0, 'inputs': {'now': 't'}},"
            "{'op': 'key', 'object': 'Keyed', 'channel': 'number.t', 'keys': [{'frame': 1, 'value': 1}, {'frame': 60, 'value': 60}]},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Copies', 'position': [0.4, 0.9, 0], 'scale': 0.1, 'modifiers': [{'type': 'array', 'count': 2, 'offset': [0.7, 0, 0]}]},"
            "{'op': 'key', 'object': 'Copies', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [0.1, 0.1, 0.1]}, {'frame': 60, 'value': [0.6, 0.6, 0.6]}]},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Gate', 'position': [2.4, 0.9, 0]}, {'op': 'add', 'kind': 'cube', 'name': 'Passer', 'position': [4, 0.9, 0], 'scale': [0.8, 0.8, 3]},"
            "{'op': 'key', 'object': 'Passer', 'channel': 'position', 'keys': [{'frame': 1, 'value': [4, 0.9, 0], 'ease': 'linear'}, {'frame': 59, 'value': [0.8, 0.9, 0]}]},"
            "{'op': 'boolean', 'object': 'Gate', 'with': ['Passer'], 'live': true},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [-2.4, -0.9, 0]}, {'op': 'add', 'kind': 'cube', 'name': 'Borer', 'position': [-2.4, -0.9, 0], 'scale': [1.5, 0.8, 3], " + byFrame + "},"
            "{'op': 'boolean', 'object': 'Wall', 'with': ['Borer'], 'live': true},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Furry', 'position': [-0.8, -0.9, 0], " + byFrame + "},"
            "{'op': 'hair', 'object': 'Furry', 'strands': 3000, 'length': 0.05},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Seed', 'position': [30, 0, 0], " + byFrame + "},"
            "{'op': 'add', 'kind': 'sphere', 'name': 'Source', 'position': [0.8, -0.9, 0], 'scale': 0.01},"
            "{'op': 'particles', 'object': 'Source', 'name': 'Seeds', 'copies': 'Seed', 'emitFrom': 'point', 'showEmitter': false, 'count': 1, 'from': -5, 'to': -4, 'life': 100, 'speed': 0, 'gravity': 0, 'size': 1}]";
        const Applied made = apply(backend, text.toUtf8().constData());
        if (!made.ok)
            qWarning().noquote() << made.error;
        return made.ok;
    }

    // What the keys say at every frame is in both files, and in the scenes made
    // of them again.
    void checkBaked(Backend &backend) {
        // The way there is far from straight, or this would say nothing.
        const Track keyed = object(backend, "A").tracks[0];
        double bent = 0;
        for (int frame = 1; frame < 21; ++frame)
            bent = std::max(bent, std::abs(at(keyed, frame) - (frame - 1) / 20.0));
        QVERIFY(bent > 0.2);
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing()));
        const QVector<QVector3D> places = glb.vectors(glb.sampler("A", "translation").value("output").toInt());
        QCOMPARE(places.size(), 81);
        for (int frame = 1; frame <= 81; ++frame) {
            QVector3D want;
            valueAt(object(backend, "A").tracks[0], frame, &want);
            QVERIFY((places[frame - 1] - want).length() < 1e-5f);
        }
        // And in USD, whose samples are at the same frames.
        QVERIFY(backend.saveAs(path("e.omablend")));
        QCOMPARE(run({"export", "e.omablend", "e.usda"}).code, 0);
        QFile usd(path("e.usda"));
        QVERIFY(usd.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(usd.readAll());
        const auto sample = [&](int frame) {
            const qsizetype from = text.indexOf("translate.timeSamples");
            const QRegularExpression entry(QString("[{,] %1: \\(([^)]*)\\)").arg(frame));
            const QStringList parts = entry.match(text, from).captured(1).split(',');
            return parts.size() == 3 ? QVector3D(parts[0].toFloat(), parts[1].toFloat(), parts[2].toFloat()) : QVector3D(99, 99, 99);
        };
        for (int frame : {11, 30, 41, 50, 72}) {
            QVector3D want;
            valueAt(object(backend, "A").tracks[0], frame, &want);
            QVERIFY2((sample(frame) - want).length() < 1e-4f, qPrintable(QString::number(frame)));
        }
        backend.saveAs(path("e.omablend"));
        QCOMPARE(run({"export", "e.omablend", "e.glb"}).code, 0);
        for (const char *made : {"e.glb", "e.usda"}) {
            const Result imported = run({"import", made, "back.omablend", "--force"});
            QVERIFY2(imported.code == 0, imported.err.constData());
            Backend again;
            QVERIFY(again.open(path("back.omablend")));
            for (int frame = 1; frame <= 81; ++frame) {
                QVector3D want, got(99, 99, 99);
                valueAt(object(backend, "A").tracks[0], frame, &want);
                // glTF counts from time 0, which is the first frame.
                const QVector<SceneObject> shown = shownScene(again.storedObjects(), frame - backend.timing().first + again.timing().first);
                for (const SceneObject &one : shown)
                    if (one.name == "A")
                        got = one.position;
                QVERIFY2((got - want).length() < 5e-3f, qPrintable(QString("%1 at %2: %3 off").arg(made).arg(frame).arg((got - want).length())));
            }
        }
    }

private slots:
    // ---- Turns.

    // The film maker's reproduction: a camera that goes past, looking at one
    // point, keyed 168.69 and then -168.69, so that half way it looked away.
    void lookAtTakesTheShortWayRound() {
        Backend backend;
        const Applied applied = apply(backend,
            "[{'op': 'add', 'kind': 'camera', 'name': 'Cam', 'position': [1, 1, -5]},"
            " {'op': 'key', 'object': 'Cam', 'channel': 'position', 'keys': [{'frame': 1, 'value': [1, 1, -5]}, {'frame': 25, 'value': [-1, 1, -5]}]},"
            " {'op': 'key', 'object': 'Cam', 'channel': 'rotation', 'frame': 1},"
            " {'op': 'set', 'object': 'Cam', 'frame': 1, 'lookAt': [0, 1, 0]},"
            " {'op': 'set', 'object': 'Cam', 'frame': 25, 'lookAt': [0, 1, 0]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const Track *turn = trackFor(object(backend, "Cam").tracks, Channel::Rotation);
        QVERIFY(turn && turn->keys.size() == 2);
        QVERIFY2(std::abs(turn->keys[1].value.y() - turn->keys[0].value.y()) < 30,
                 qPrintable(QString("%1 to %2").arg(turn->keys[0].value.y()).arg(turn->keys[1].value.y())));
        QVERIFY(facing(backend, "Cam", 13).z() > 0.99f);
        QVERIFY(facing(backend, "Cam", 25).z() > 0.9f);
    }

    // A key put between two others, and one before the first, go by those next
    // to them, and one that was keyed the long way is mended by asking again.
    void lookAtGoesByTheKeysOnBothSides() {
        Backend backend;
        QVERIFY(apply(backend,
            "[{'op': 'add', 'kind': 'camera', 'name': 'Cam', 'position': [0, 0, -5]},"
            " {'op': 'key', 'object': 'Cam', 'channel': 'rotation', 'keys': [{'frame': 10, 'value': [0, 530, 0]}, {'frame': 30, 'value': [0, 550, 0]}]},"
            " {'op': 'set', 'object': 'Cam', 'frame': 20, 'lookAt': [0, 0, 0]},"
            " {'op': 'set', 'object': 'Cam', 'frame': 1, 'lookAt': [0.5, 0, 0]}]").ok);
        const Track *turn = trackFor(object(backend, "Cam").tracks, Channel::Rotation);
        QCOMPARE(turn->keys.size(), 4);
        QVERIFY(std::abs(turn->keys[2].value.y() - 540) < 0.01);
        QVERIFY(std::abs(turn->keys[0].value.y() - 540) < 10);

        Backend wrong;
        QVERIFY(apply(wrong,
            "[{'op': 'add', 'kind': 'camera', 'name': 'Cam', 'position': [-1, 1, -5]},"
            " {'op': 'key', 'object': 'Cam', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 168.6901, 0]}, {'frame': 25, 'value': [0, -168.6901, 0]}]},"
            " {'op': 'set', 'object': 'Cam', 'frame': 25, 'lookAt': [0, 1, 0]}]").ok);
        QVERIFY(std::abs(trackFor(object(wrong, "Cam").tracks, Channel::Rotation)->keys[1].value.y() - 191.3099) < 0.01);
    }

    // What someone typed is kept, whole turns and all, by key and by set.
    void typedTurnsStay() {
        Backend backend;
        QVERIFY(apply(backend,
            "[{'op': 'add', 'kind': 'cube', 'name': 'Wheel'},"
            " {'op': 'key', 'object': 'Wheel', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 0], 'ease': 'linear'}, {'frame': 49, 'value': [0, 720, 0]}]},"
            " {'op': 'set', 'object': 'Wheel', 'frame': 97, 'rotation': [0, -1080, 0]}]").ok);
        const Track *turn = trackFor(object(backend, "Wheel").tracks, Channel::Rotation);
        QCOMPARE(turn->keys[1].value, QVector3D(0, 720, 0));
        QCOMPARE(turn->keys[2].value, QVector3D(0, -1080, 0));
        QVector3D value;
        valueAt(*turn, 25, &value);
        QCOMPARE(value.y(), 360.0f);
    }

    // The window's Ctrl+Alt+0 works its turning out too.
    void theWindowsCameraTakesTheShortWay() {
        Backend backend;
        QVERIFY(apply(backend,
            "[{'op': 'add', 'kind': 'camera', 'name': 'Cam'},"
            " {'op': 'key', 'object': 'Cam', 'channel': 'rotation', 'frame': 1, 'value': [0, 170, 0]},"
            " {'op': 'key', 'object': 'Cam', 'channel': 'position', 'frame': 1, 'value': [0, 0, 0]}]").ok);
        backend.setCurrentFrame(24);
        backend.placeCamera({1, 0, 0}, {0, -170, 0});
        const Track *turn = trackFor(object(backend, "Cam").tracks, Channel::Rotation);
        QCOMPARE(turn->keys.size(), 2);
        QVERIFY(std::abs(turn->keys[1].value.y() - 190) < 0.01);
    }

    // ---- Eases.

    void easeNamesAreKept() {
        for (const QString &name : easeNames()) {
            Ease ease;
            QVERIFY(easeFromName(name, &ease));
            QCOMPARE(easeName(ease), name);
        }
        Ease none;
        QVERIFY(!easeFromName("wobble", &none));
        // What a key is with nothing said, and so what every old file means.
        QCOMPARE(Key().ease, Ease::Smooth);
        const Track old = track(Channel::Position, {key(0, 0), key(10, 1), key(20, 2)});
        QVERIFY(std::abs(at(old, 10) - 1) < 1e-6);
        QVERIFY(at(old, 10.01) - at(old, 10) < 1e-4); // Stops at the key.
    }

    // Past the key at speed, never past a value, still at turns and ends.
    void throughGoesOnWithoutOvershooting() {
        const Track way = track(Channel::Position, {key(0, 0, Ease::Through), key(10, 1, Ease::Through), key(40, 2, Ease::Through),
                                                    key(50, 6, Ease::Through), key(60, 6, Ease::Through), key(80, 1, Ease::Through)});
        const auto speed = [&](double frame, double h = 1e-3) { return (at(way, frame + h) - at(way, frame - h)) / (2 * h); };
        for (const Key &one : way.keys)
            QVERIFY(std::abs(at(way, one.frame) - one.value.x()) < 1e-5);
        QVERIFY(speed(10) > 0.03);
        QVERIFY(speed(40) > 0.03);
        // The same coming in as going out.
        QVERIFY(std::abs((at(way, 10) - at(way, 9.99)) - (at(way, 10.01) - at(way, 10))) < 1e-4);
        QVERIFY(std::abs(speed(50)) < 2e-3);
        for (double frame = 0; frame < 50; frame += 0.25)
            QVERIFY2(at(way, frame + 0.25) >= at(way, frame) - 1e-5, qPrintable(QString::number(frame)));
        for (double frame = 50; frame <= 60; frame += 0.5)
            QVERIFY(std::abs(at(way, frame) - 6) < 1e-5);
        QVERIFY(at(way, 0.5) < 0.05); // From rest.
    }

    void theOtherEases() {
        const auto between = [](Ease ease, double t) { return at(track(Channel::Position, {key(0, 0, ease), key(100, 1)}), t * 100); };
        for (Ease ease : {Ease::EaseIn, Ease::EaseOut, Ease::Overshoot, Ease::Bounce}) {
            QVERIFY(std::abs(between(ease, 0)) < 1e-5);
            QVERIFY(std::abs(between(ease, 1) - 1) < 1e-5);
        }
        QVERIFY(between(Ease::EaseIn, 0.5) < 0.3 && between(Ease::EaseOut, 0.5) > 0.7);
        double most = 0, bounced = 0;
        for (double t = 0; t <= 1; t += 0.01) {
            most = std::max(most, between(Ease::Overshoot, t));
            bounced = std::max(bounced, between(Ease::Bounce, t));
        }
        QVERIFY(most > 1.09 && most < 1.11);
        QVERIFY(bounced <= 1.00001);
        // Never past what the channel can be, nor a size inside out.
        const Track rough = track(Channel::Roughness, {key(0, 0, Ease::Overshoot), key(100, 1)});
        const Track size{Channel::Scale, {Key{0, {1, 1, 1}, Ease::Overshoot}, Key{100, {0, 0, 0}}}};
        for (int frame = 0; frame <= 100; ++frame) {
            QVERIFY(at(rough, frame) <= 1);
            QVERIFY(at(size, frame) >= 0);
        }
    }

    // A key put in a run of through keys doesn't stop it, unless asked to.
    void aNewKeyKeepsTheWayGoing() {
        Backend backend;
        QVERIFY(apply(backend,
            "[{'op': 'add', 'kind': 'cube', 'name': 'A'},"
            " {'op': 'key', 'object': 'A', 'channel': 'position', 'ease': 'through', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 41, 'value': [4, 0, 0]}]},"
            " {'op': 'key', 'object': 'A', 'channel': 'position', 'frame': 21},"
            " {'op': 'key', 'object': 'A', 'channel': 'position', 'frame': 30, 'ease': 'smooth'}]").ok);
        const QVector<Key> keys = object(backend, "A").tracks[0].keys;
        QCOMPARE(keys[1].ease, Ease::Through);
        QCOMPARE(keys[2].ease, Ease::Smooth);
        const Applied wrong = apply(backend, "[{'op': 'key', 'object': 'A', 'channel': 'position', 'frame': 9, 'ease': 'throuh'}]");
        QVERIFY(!wrong.ok);
        QVERIFY2(wrong.error.contains("through"), qPrintable(wrong.error));
        // Saved and opened again, they are what they were.
        QVERIFY(backend.saveAs(path("ease.omablend")));
        Backend again;
        QVERIFY(again.open(path("ease.omablend")));
        QCOMPARE(object(again, "A").tracks, object(backend, "A").tracks);
    }

    // Everywhere an ease can be given, a curve can be, and it comes back as it
    // was written, from the file too.
    void aCurveGoesWhereverAnEaseDoes() {
        Backend backend;
        const Applied applied = apply(backend,
            "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'skeleton', 'bones': [{'name': 'Hip', 'head': [0, 0, 3], 'tail': [0, 1, 3]}]},"
            " {'op': 'key', 'object': 'A', 'channel': 'position', 'ease': [0.7, 0, 0.1, 1], 'keys': [{'frame': 1, 'value': [0, 0, 0]},"
            "  {'frame': 21, 'value': [4, 0, 0], 'ease': [0.6, -0.4, 0.3, 1]}, {'frame': 41, 'value': [4, 2, 0], 'ease': 'elastic'}, {'frame': 61, 'value': [0, 0, 0]}]},"
            " {'op': 'key', 'object': 'A', 'channel': 'roughness', 'frame': 1, 'value': 0.2, 'ease': [0.16, 1, 0.3, 1]},"
            " {'op': 'set', 'object': 'A', 'frame': 30, 'roughness': 0.8, 'move': [1, 0, 0], 'ease': [0, 0.5, 1, 0.5]},"
            " {'op': 'pose', 'frame': 5, 'ease': [0.3, 1.8, 0.6, 1], 'bones': {'Hip': {'turn': [20, 0, 0], 'move': [0, 0.1, 0]}}},"
            " {'op': 'duplicate', 'object': 'A', 'offset': [0, 0, 5], 'name': 'B'}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const Ease whip(0.7f, 0, 0.1f, 1), back(0.6f, -0.4f, 0.3f, 1), given(0, 0.5f, 1, 0.5f);
        const Track place = *trackFor(object(backend, "A").tracks, Channel::Position), rough = *trackFor(object(backend, "A").tracks, Channel::Roughness);
        QCOMPARE(place.keys.size(), 5);
        QCOMPARE(place.keys[0].ease, whip);
        QCOMPARE(place.keys[1].ease, back);
        QCOMPARE(place.keys[2].ease, given);
        QCOMPARE(place.keys[3].ease, Ease::Elastic);
        QCOMPARE(place.keys[4].ease, whip);
        QCOMPARE(rough.keys[0].ease, Ease(0.16f, 1, 0.3f, 1));
        QCOMPARE(rough.keys[1].ease, given);
        for (const Track &track : object(backend, "Hip").tracks)
            QCOMPARE(track.keys[0].ease, Ease(0.3f, 1.8f, 0.6f, 1));
        QCOMPARE(object(backend, "Hip").tracks.size(), 2);
        const Track *copied = trackFor(object(backend, "B").tracks, Channel::Position);
        for (int i = 0; i < 5; ++i)
            QCOMPARE(copied->keys[i].ease, place.keys[i].ease);
        // Another value at the same frame leaves the ease, and an ease the value.
        QVERIFY(apply(backend, "[{'op': 'key', 'object': 'A', 'channel': 'position', 'frame': 1, 'value': [0, 1, 0]}]").ok);
        QCOMPARE(object(backend, "A").tracks[0].keys[0].ease, whip);

        QVERIFY(backend.saveAs(path("curve.omablend")));
        QFile file(path("curve.omablend"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray written = file.readAll();
        QByteArray tight = written;
        tight.replace(" ", "").replace("\n", "");
        QVERIFY(tight.contains("\"ease\":[0.7,0,0.1,1]"));
        QVERIFY(tight.contains("\"ease\":[0.6,-0.4,0.3,1]"));
        Backend again;
        QVERIFY(again.open(path("curve.omablend")));
        for (const char *name : {"A", "B", "Hip"})
            QCOMPARE(object(again, name).tracks, object(backend, name).tracks);
        QVERIFY(again.saveAs(path("curve2.omablend")));
        QFile second(path("curve2.omablend"));
        QVERIFY(second.open(QIODevice::ReadOnly));
        QCOMPARE(second.readAll(), written);

        // describe gives the numbers, as a list and in words.
        const Result said = run({"describe", "curve.omablend"});
        QVERIFY2(said.out.contains("[0.7, 0, 0.1, 1]") && said.out.contains("elastic"), said.out.constData());
        const Result json = run({"describe", "curve.omablend", "--json"});
        QByteArray listed = json.out;
        listed.replace(" ", "").replace("\n", "");
        QVERIFY(listed.contains("[0.7,0,0.1,1]"));
        // Two that differ by their numbers alone are a change.
        const SceneState before = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op': 'key', 'object': 'A', 'channel': 'position', 'frame': 21, 'ease': [0.6, -0.4, 0.3, 0.9]}]").ok);
        QVERIFY(QJsonDocument(diffScenes(before, SceneState::of(backend), false)).toJson(QJsonDocument::Compact).contains("\"changed\":[21]"));
    }

    void aWrongCurveSaysWhatIsRight() {
        for (const auto &[ease, said] : {std::pair("[0.3, 0, 1.2, 1]", "x2 is 1.2 and must be from 0 to 1"), std::pair("[-0.1, 0, 0.2, 1]", "x1 is -0.1 and must be from 0 to 1"),
                                         std::pair("[0.3, 0, 0.2]", "this has 3"), std::pair("[0.3, 0, 'a', 1]", "its x2"), std::pair("0.3", "[0.3, 0, 0.1, 1]"),
                                         std::pair("null", "[0.3, 0, 0.1, 1]"), std::pair("'cubic-bezier(0.4, 0, 0.2, 1)'", "Write its numbers by themselves: [0.4, 0, 0.2, 1]"),
                                         std::pair("'cubic-bezier(1.4, 0, 0.2, 1)'", "x1 is 1.4"), std::pair("'easeInBack'", "Did you mean \"anticipate\"?"),
                                         std::pair("'ease-in-out'", "Did you mean \"smooth\"?"), std::pair("'elastc'", "Did you mean \"elastic\"?")}) {
            for (const char *op : {"{'op': 'key', 'object': 'A', 'channel': 'position', 'frame': 9, 'ease': %1}",
                                   "{'op': 'key', 'object': 'A', 'channel': 'position', 'keys': [{'frame': 9, 'ease': %1}]}",
                                   "{'op': 'set', 'object': 'A', 'position': [1, 0, 0], 'frame': 9, 'ease': %1}",
                                   "{'op': 'pose', 'frame': 9, 'ease': %1, 'bones': {'A': [1, 0, 0]}}"}) {
                Backend backend;
                QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}]").ok);
                const Applied applied = apply(backend, QString("[%1]").arg(QString(op).arg(ease)).toUtf8().constData());
                QVERIFY(!applied.ok);
                QVERIFY2(applied.error.contains(said), qPrintable(applied.error));
                QVERIFY2(*ease == '\'' || !applied.error.contains("Did you mean"), qPrintable(applied.error));
                QVERIFY(object(backend, "A").tracks.isEmpty());
            }
        }
        Backend backend;
        const Applied applied = apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'set', 'object': 'A', 'position': [1, 0, 0], 'ease': 'linear'}]");
        QVERIFY(!applied.ok && applied.error.contains("give frame"));
    }

    // What is simulated from where its keys had it goes on at the curve's speed.
    void aSimulationGoesOnFromACurve() {
        Backend backend;
        const Applied applied = apply(backend,
            "[{'op': 'scene', 'first': 1, 'last': 40}, {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 5, 0]},"
            " {'op': 'key', 'object': 'Ball', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 5, 0], 'ease': [0.7, 0, 0.84, 0]}, {'frame': 31, 'value': [6, 5, 0]}]},"
            " {'op': 'simulate', 'object': 'Ball', 'from': 25, 'to': 40, 'gravity': [0, 0, 0]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const Track keyed = track(Channel::Position, {{1, {0, 5, 0}, Ease(0.7f, 0, 0.84f, 0)}, {31, {6, 5, 0}}});
        const double speed = 2 * (at(keyed, 25) - at(keyed, 24.5)); // A frame.
        QVERIFY(speed > 0.3); // Evenly it would be 0.2.
        const Track now = *trackFor(object(backend, "Ball").tracks, Channel::Position);
        QVERIFY2(std::abs(at(now, 30) - at(now, 25) - 5 * speed) < 0.02 * 5 * speed, qPrintable(QString("%1, not %2").arg(at(now, 30) - at(now, 25)).arg(5 * speed)));
        // And before it, it is as it was.
        for (int frame = 1; frame <= 25; ++frame)
            QVERIFY2(std::abs(at(now, frame) - at(keyed, frame)) < 1e-3, qPrintable(QString::number(frame)));
    }

    // ---- Retiming.

    // Slower or faster, a curve is the same curve; stopped half way, it is
    // where it was at every frame, before and after.
    void aCurveIsRetimedWhole() {
        const Ease own(0.68f, -0.6f, 0.32f, 1.6f);
        const Track was = track(Channel::Position, {key(1, 0, own), key(21, 10, Ease::Elastic), key(41, 0)});
        QVector<QVector<Track>> all{{was}};
        Retime how;
        how.from = 1, how.to = 41, how.stretch = true, how.length = 100;
        RetimeReport report;
        RetimeProblem problem;
        QVERIFY(retime(&all, how, &report, &problem));
        QCOMPARE(all[0][0].keys.size(), 3);
        QCOMPARE(all[0][0].keys[0].ease, own);
        for (double frame = 1; frame <= 41; frame += 0.5)
            QVERIFY(std::abs(at(all[0][0], how.moved(frame)) - at(was, frame)) < 1e-4);
        for (int stop : {8, 30}) {
            all = {{was}};
            how = {};
            how.from = stop, how.shift = 12, how.hold = true;
            QVERIFY(retime(&all, how, &report, &problem));
            for (int frame = 1; frame <= 41; ++frame)
                QVERIFY2(std::abs(at(all[0][0], frame <= stop ? frame : frame + 12) - at(was, frame)) < 1e-4, qPrintable(QString::number(frame)));
            QVERIFY(std::abs(at(all[0][0], stop + 7) - at(was, stop)) < 1e-4);
        }
    }

    // "Everything after the turn half a second later."
    void laterFromTheTurn() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        const Applied applied = apply(backend, "[{'op': 'retime', 'from': 88, 'shift': 12}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        // The train has come to its turn at 88 and waits there.
        QCOMPARE(frames(backend, "Train", Channel::Position), (QVector<int>{1, 40, 88, 100, 228}));
        QCOMPARE(frames(backend, "Bird", Channel::Position), (QVector<int>{60, 132, 212}));
        QCOMPARE(frames(backend, "Bird", Channel::Visible), (QVector<int>{1, 60}));
        QCOMPARE(backend.timing().last, 228);
        const Track &train = object(backend, "Train").tracks[0];
        QCOMPARE(at(train, 94), 9.0);
        // The bird was half way: said, as it takes longer.
        const QJsonObject told = applied.retimed();
        QCOMPARE(told.value("last").toObject().value("to").toInt(), 228);
        QCOMPARE(told.value("held").toArray().size(), 1);
        QVERIFY(!told.value("held").toArray()[0].toObject().value("midMove").toBool());
        QCOMPARE(told.value("held").toArray()[0].toObject().value("object").toString(), QString("Train"));
        const QJsonObject longer = told.value("longer").toArray()[0].toObject();
        QCOMPARE(longer.value("object").toString(), QString("Bird"));
        QCOMPARE(longer.value("from").toArray(), (QJsonArray{60, 120}));
        QCOMPARE(longer.value("to").toArray(), (QJsonArray{60, 132}));
        // One step, taken back whole.
        backend.undo();
        QCOMPARE(backend.timing().last, 216);
        QCOMPARE(frames(backend, "Train", Channel::Position), (QVector<int>{1, 40, 88, 216}));
    }

    // With hold, what is half way is the same before and after, frame by frame.
    void laterWithHold() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        const Track was = object(backend, "Bird").tracks[0];
        const Applied applied = apply(backend, "[{'op': 'retime', 'from': 88, 'shift': 12, 'hold': true}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const Track &now = object(backend, "Bird").tracks[0];
        const auto height = [](const Track &track, double frame) {
            QVector3D value;
            valueAt(track, frame, &value);
            return value.y();
        };
        for (int frame = 60; frame <= 200; ++frame) {
            const int then = frame <= 88 ? frame : frame + 12;
            QVERIFY2(std::abs(height(now, then) - height(was, frame)) < 1e-4, qPrintable(QString::number(frame)));
        }
        for (int frame = 88; frame <= 100; ++frame)
            QCOMPARE(height(now, frame), height(was, 88));
        QVERIFY(!applied.retimed().contains("longer"));
    }

    // "20% slower, but the ending stays in sync."
    void slowerWithTheRestCarriedAlong() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        const Applied applied = apply(backend, "[{'op': 'retime', 'from': 40, 'to': 90, 'stretch': 1.2}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        // 60 → 64, 88 → 97.6 → 98; what follows, ten frames later, all of it.
        QCOMPARE(frames(backend, "Train", Channel::Position), (QVector<int>{1, 40, 98, 226}));
        QCOMPARE(frames(backend, "Bird", Channel::Position), (QVector<int>{64, 130, 210}));
        QCOMPARE(frames(backend, "Bird", Channel::Visible), (QVector<int>{1, 64}));
        QCOMPARE(backend.timing().last, 226);

        Backend left;
        QVERIFY(apply(left, film).ok);
        QVERIFY(apply(left, "[{'op': 'retime', 'from': 40, 'to': 90, 'length': 60, 'ripple': false}]").ok);
        QCOMPARE(frames(left, "Train", Channel::Position), (QVector<int>{1, 40, 98, 216}));
        QCOMPARE(frames(left, "Bird", Channel::Position), (QVector<int>{64, 120, 200}));
        QCOMPARE(left.timing().last, 216);
    }

    // Only some objects: the scene is made longer only when they need it.
    void someObjectsOrACollection() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        QVERIFY(apply(backend, "[{'op': 'collection', 'name': 'Birds', 'objects': ['Bird']},"
                               " {'op': 'retime', 'objects': [{'collection': 'Birds'}], 'from': 100, 'shift': 12}]").ok);
        QCOMPARE(frames(backend, "Bird", Channel::Position), (QVector<int>{60, 132, 212}));
        QCOMPARE(frames(backend, "Train", Channel::Position), (QVector<int>{1, 40, 88, 216}));
        QCOMPARE(backend.timing().last, 216);
        QVERIFY(apply(backend, "[{'op': 'retime', 'object': 'Bird', 'from': 212, 'shift': 20}]").ok);
        QCOMPARE(backend.timing().last, 232);
    }

    // Keys in the way are named, and go only when told to.
    void nothingIsLostWithoutAWord() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        const Applied refused = apply(backend, "[{'op': 'retime', 'object': 'Train', 'from': 88, 'shift': -50}]");
        QVERIFY(!refused.ok);
        QVERIFY2(refused.error.contains("Train") && refused.error.contains("position") && refused.error.contains("40") && refused.error.contains("replace"),
                 qPrintable(refused.error));
        QCOMPARE(frames(backend, "Train", Channel::Position), (QVector<int>{1, 40, 88, 216}));
        const Applied replaced = apply(backend, "[{'op': 'retime', 'object': 'Train', 'from': 88, 'shift': -50, 'replace': true}]");
        QVERIFY(replaced.ok);
        QCOMPARE(frames(backend, "Train", Channel::Position), (QVector<int>{1, 38, 166}));
        QCOMPARE(replaced.retimed().value("replaced").toArray()[0].toObject().value("frames").toArray(), (QJsonArray{40}));
        const Applied squeezed = apply(backend, "[{'op': 'key', 'object': 'Bird', 'channel': 'scale', 'keys': [{'frame': 10}, {'frame': 12}, {'frame': 14}]},"
                                                " {'op': 'retime', 'object': 'Bird', 'from': 10, 'to': 14, 'length': 1}]");
        QVERIFY(!squeezed.ok);
        const Applied gone = apply(backend, "[{'op': 'retime', 'from': 1, 'shift': -5}]");
        QVERIFY2(!gone.ok && gone.error.contains("-4"), qPrintable(gone.error));
    }

    void askedForNonsense() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        for (const char *wrong : {"[{'op': 'retime'}]", "[{'op': 'retime', 'shift': 0}]", "[{'op': 'retime', 'shift': 3, 'stretch': 2}]",
                                  "[{'op': 'retime', 'stretch': 1}]", "[{'op': 'retime', 'from': 9, 'to': 4, 'shift': 2}]",
                                  "[{'op': 'retime', 'shift': 3, 'ripple': false}]", "[{'op': 'retime', 'from': 5000, 'shift': 3}]",
                                  "[{'op': 'retime', 'from': 10, 'to': 10, 'stretch': 2}]", "[{'op': 'retime', 'object': 'Nobody', 'shift': 2}]"}) {
            const Applied applied = apply(backend, wrong);
            QVERIFY2(!applied.ok && !applied.error.isEmpty(), wrong);
        }
    }

    // A key on every frame stays one, smoothly, and its jumps stay jumps.
    void aRecordingIsRecordedAnew() {
        Track baked{Channel::Position, {}};
        for (int frame = 1; frame <= 61; ++frame)
            baked.keys << key(frame, frame <= 30 ? float(frame) : 100 + float(frame), frame == 30 ? Ease::Constant : Ease::Linear);
        QVector<QVector<Track>> all{{baked}};
        Retime how;
        how.from = 1;
        how.to = 61;
        how.stretch = true;
        how.length = 72;
        RetimeReport report;
        RetimeProblem problem;
        QVERIFY(retime(&all, how, &report, &problem));
        const Track &now = all[0][0];
        QCOMPARE(now.keys.size(), 73);
        QCOMPARE(report.recorded.size(), 1);
        for (int i = 1; i < now.keys.size(); ++i) {
            QCOMPARE(now.keys[i].frame, now.keys[i - 1].frame + 1);
            const double step = now.keys[i].value.x() - now.keys[i - 1].value.x();
            QVERIFY2((step > 0.2 && step < 1.01) || step > 99, qPrintable(QString("%1: %2").arg(now.keys[i].frame).arg(step)));
        }
        int jumps = 0;
        for (const Key &one : now.keys)
            jumps += one.ease == Ease::Constant;
        QVERIFY(jumps >= 1 && jumps <= 2);
    }

    // Every retiming keeps keys sorted, one to a frame, and says each it drops.
    void anyRetimingIsSound() {
        quint32 seed = 7;
        const auto next = [&seed](int below) {
            seed = seed * 1664525u + 1013904223u;
            return int((seed >> 8) % quint32(below));
        };
        for (int round = 0; round < 4000; ++round) {
            QVector<QVector<Track>> all;
            for (int o = 0; o < 2; ++o) {
                Track one{Channel::Position, {}};
                for (int frame = next(10), n = 1 + next(12); n > 0; --n, frame += 1 + next(next(2) ? 1 : 12) + next(3))
                    one.keys << key(frame, float(next(5)), next(12) ? Ease(Ease::Kind(next(11))) : Ease(0.6f, -0.4f, 0.3f, 1));
                all << QVector<Track>{one};
            }
            Retime how;
            how.from = next(40);
            how.stretch = next(2);
            how.to = how.stretch || next(2) ? how.from + next(40) : -1;
            how.shift = next(41) - 20;
            how.length = next(60);
            how.ripple = next(3);
            how.hold = next(2);
            how.replace = next(2);
            const QVector<QVector<Track>> was = all;
            RetimeReport report;
            RetimeProblem problem;
            if (!retime(&all, how, &report, &problem)) {
                QVERIFY(all == was && problem.kind != RetimeProblem::None);
                continue;
            }
            for (int o = 0; o < 2; ++o) {
                qsizetype lost = 0;
                for (const RetimeLost &note : std::as_const(report.replaced))
                    lost += note.object == o ? note.frames.size() : 0;
                QVERIFY(how.replace || lost == 0);
                const QVector<Key> &keys = all[o][0].keys;
                bool anew = false;
                for (const RetimeRecorded &note : std::as_const(report.recorded))
                    anew |= note.object == o;
                QVERIFY(anew || keys.size() + lost >= was[o][0].keys.size());
                for (qsizetype i = 0; i < keys.size(); ++i) {
                    QVERIFY(keys[i].frame >= 0 && std::isfinite(keys[i].value.x()));
                    QVERIFY(i == 0 || keys[i].frame > keys[i - 1].frame);
                }
            }
        }
    }

    // The timeline's own way in.
    void theWindowRetimes() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        backend.selectObjects({object(backend, "Bird").id});
        const QVariantMap done = backend.retimeKeys("stretch", 60, 120, 1.5, true, false);
        QVERIFY(done.value("ok").toBool());
        QVERIFY(!done.value("text").toString().isEmpty());
        QCOMPARE(frames(backend, "Bird", Channel::Position), (QVector<int>{60, 150, 230}));
        QCOMPARE(frames(backend, "Train", Channel::Position), (QVector<int>{1, 40, 88, 216}));
        QVERIFY(!backend.retimeKeys("shift", 88, -1, -60, false, false).value("ok").toBool());
        QVERIFY(!backend.retimeKeys("shift", 88, -1, 0, false, false).value("ok").toBool());
    }

    // ---- Cuts between cameras.

    void cutsBetweenCameras() {
        Backend backend;
        const Applied applied = apply(backend,
            "[{'op': 'add', 'kind': 'camera', 'name': 'Wide'}, {'op': 'add', 'kind': 'camera', 'name': 'Close', 'fov': 20},"
            " {'op': 'set', 'object': 'Wide', 'active': true},"
            " {'op': 'key', 'object': 'Close', 'channel': 'active', 'frame': 50},"
            " {'op': 'key', 'object': 'Wide', 'channel': 'active', 'frame': 80, 'value': true}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const int wide = object(backend, "Wide").id, close = object(backend, "Close").id;
        for (const auto &[frame, camera] : QVector<QPair<int, int>>{{1, wide}, {49, wide}, {50, close}, {79, close}, {80, wide}, {120, wide}}) {
            backend.setCurrentFrame(frame);
            QCOMPARE(backend.activeCameraId(), camera);
        }
        // Dressed for the window: "Use" cuts at the frame shown.
        backend.setCurrentFrame(100);
        backend.useCamera(close);
        QCOMPARE(frames(backend, "Close", Channel::Active), (QVector<int>{50, 100}));
        QCOMPARE(backend.activeCameraId(), close);
        // A copy of a camera is not cut to.
        const int copy = backend.duplicate(close);
        QVERIFY(!trackFor(backend.storedObjects()[backend.rowOf(copy)].tracks, Channel::Active));
        QVERIFY(!apply(backend, "[{'op': 'key', 'object': 'Wide', 'channel': 'active', 'frame': 5, 'value': false}]").ok);
        const SceneState state = SceneState::of(backend);
        QCOMPARE(cameraCuts(state.objects).size(), 3);
        QVERIFY(backend.saveAs(path("cuts.omablend")));
        Backend again;
        QVERIFY(again.open(path("cuts.omablend")));
        QCOMPARE(cameraCuts(again.storedObjects()).size(), 3);
        // In describe, and rendered through.
        const QJsonObject said = run({"describe", "cuts.omablend", "--json"}).json();
        const QJsonArray cuts = said.value("animation").toObject().value("cuts").toArray();
        QCOMPARE(cuts.size(), 3);
        QCOMPARE(cuts[0].toObject().value("camera").toObject().value("name").toString(), QString("Close"));
        const QJsonObject later = run({"describe", "cuts.omablend", "--json", "--frame", "60"}).json();
        QCOMPARE(later.value("camera").toObject().value("name").toString(), QString("Close"));
    }

    // ---- The .glb.

    void aGlbHasCamerasAndLights() {
        Backend backend;
        QVERIFY(apply(backend,
            "[{'op': 'scene', 'width': 1000, 'height': 500}, {'op': 'add', 'kind': 'cube', 'name': 'A'},"
            " {'op': 'add', 'kind': 'camera', 'name': 'Other', 'position': [5, 5, 5]},"
            " {'op': 'add', 'kind': 'camera', 'name': 'Cam', 'position': [0, 1, 6], 'fov': 40, 'focus': 6, 'blur': 0.2},"
            " {'op': 'set', 'object': 'Cam', 'active': true},"
            " {'op': 'add', 'kind': 'sun', 'name': 'Sun', 'strength': 2, 'color': '#ff8000', 'position': [1, 3, 2], 'lookAt': [0, 0, 0]},"
            " {'op': 'add', 'kind': 'point', 'name': 'Lamp', 'strength': 3, 'shadows': false},"
            " {'op': 'add', 'kind': 'spot', 'name': 'Spot', 'angle': 60, 'strength': 7}]").ok);
        GltfCounts counts;
        QStringList leftOut;
        const QByteArray bytes = sceneGlbBytes(backend.storedObjects(), backend.timing(), &counts, 2, &leftOut);
        QCOMPARE(counts.objects, 1);
        QCOMPARE(counts.lights, 3);
        QCOMPARE(counts.cameras, 2);
        const Glb glb(bytes);
        const QJsonArray cameras = glb.json.value("cameras").toArray();
        QCOMPARE(cameras.size(), 2);
        const QJsonObject lens = cameras[1].toObject().value("perspective").toObject();
        QVERIFY(std::abs(lens.value("yfov").toDouble() - 40 * M_PI / 180) < 1e-6);
        QCOMPARE(lens.value("aspectRatio").toDouble(), 2.0);
        const QJsonArray lights = glb.json.value("extensions").toObject().value("KHR_lights_punctual").toObject().value("lights").toArray();
        QCOMPARE(lights.size(), 3);
        QCOMPARE(lights[0].toObject().value("type").toString(), QString("directional"));
        QVERIFY(std::abs(lights[0].toObject().value("intensity").toDouble() - 2 * M_PI) < 1e-6);
        QVERIFY(std::abs(lights[1].toObject().value("intensity").toDouble() - 15 * M_PI) < 1e-5);
        QVERIFY(std::abs(lights[2].toObject().value("spot").toObject().value("outerConeAngle").toDouble() - M_PI / 6) < 1e-6);
        QVERIFY(glb.json.value("extensionsUsed").toArray().contains("KHR_lights_punctual"));
        QVERIFY(!glb.json.value("extensionsRequired").toArray().contains("KHR_lights_punctual"));
        QVERIFY(leftOut.join('\n').contains("depth of field"));

        // And they come back as they were.
        QFile file(path("stage.glb"));
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
        file.close();
        Backend back;
        QVERIFY2(back.importModel(path("stage.glb")), qPrintable(back.error()));
        for (const char *name : {"Other", "Cam", "Sun", "Lamp", "Spot"}) {
            const SceneObject was = object(backend, name), now = object(back, name);
            QCOMPARE(now.kind, was.kind);
            QVERIFY((now.position - was.position).length() < 1e-4);
            QVERIFY(was.isCamera() || now.strength == was.strength);
            QCOMPARE(now.castsShadow, was.castsShadow);
            QCOMPARE(now.activeCamera, was.activeCamera);
            QVERIFY(std::abs(now.fieldOfView - was.fieldOfView) < 1e-3);
            QVERIFY(std::abs(now.spotAngle - was.spotAngle) < 1e-3);
            QCOMPARE(now.focus, was.focus);
            QCOMPARE(now.blur, was.blur);
            const auto forward = [](const SceneObject &o) { return QQuaternion::fromEulerAngles(o.rotation).rotatedVector({0, 0, -1}); };
            QVERIFY((forward(now) - forward(was)).length() < 1e-4);
        }
        QVERIFY(object(back, "Sun").color == object(backend, "Sun").color);
    }

    // The film maker's other file: what blinks shrinks to nothing, in a step,
    // and what glTF can't animate is named.
    void aGlbSaysWhatItLacks() {
        Backend backend;
        QVERIFY(apply(backend,
            "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'scale': 2}, {'op': 'scene', 'first': 1, 'last': 20},"
            " {'op': 'key', 'object': 'A', 'channel': 'visible', 'keys': [{'frame': 1, 'value': false}, {'frame': 10, 'value': true}]},"
            " {'op': 'key', 'object': 'A', 'channel': 'emission', 'keys': [{'frame': 1, 'value': 0}, {'frame': 10, 'value': 2}]},"
            " {'op': 'add', 'kind': 'camera', 'name': 'Cam'}, {'op': 'add', 'kind': 'camera', 'name': 'Two'},"
            " {'op': 'key', 'object': 'Two', 'channel': 'active', 'frame': 10},"
            " {'op': 'add', 'kind': 'point', 'name': 'Lamp'}, {'op': 'key', 'object': 'Lamp', 'channel': 'visible', 'frame': 5, 'value': false}]").ok);
        QStringList leftOut;
        const Glb glb(sceneGlbBytes(backend.storedObjects(), backend.timing(), nullptr, 2, &leftOut));
        const QJsonObject sampler = glb.sampler("A", "scale");
        QCOMPARE(sampler.value("interpolation").toString(), QString("STEP"));
        const QVector<QVector3D> scales = glb.vectors(sampler.value("output").toInt());
        QCOMPARE(scales.size(), 20);
        QCOMPARE(scales[8], QVector3D(0, 0, 0));
        QCOMPARE(scales[9], QVector3D(2, 2, 2));
        const QString said = leftOut.join('\n');
        QVERIFY2(said.contains("A (emission)"), qPrintable(said));
        QVERIFY(said.contains("Lamp"));
        QVERIFY(said.contains("1 cut"));
        QVERIFY(!said.contains("A (visible"));

        QVERIFY(backend.saveAs(path("g.omablend")));
        const Result exported = run({"export", "g.omablend", "g.glb", "--json"});
        QCOMPARE(exported.code, 0);
        QCOMPARE(exported.json().value("cameras").toInt(), 2);
        QCOMPARE(exported.json().value("lights").toInt(), 1);
        QCOMPARE(exported.json().value("leftOut").toArray().size(), leftOut.size());
    }

    // The new eases are in the .glb exactly, frame by frame.
    void easesAreBaked() {
        Backend backend;
        QVERIFY(apply(backend,
            "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'scene', 'first': 1, 'last': 81},"
            " {'op': 'key', 'object': 'A', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0], 'ease': 'easeIn'},"
            "  {'frame': 21, 'value': [1, 0, 0], 'ease': 'through'}, {'frame': 41, 'value': [3, 1, 0], 'ease': 'overshoot'},"
            "  {'frame': 61, 'value': [4, 0, 0], 'ease': 'bounce'}, {'frame': 81, 'value': [5, -1, 0]}]}]").ok);
        checkBaked(backend);
        // And those of a key's own, with the ready ones that go too far.
        QVERIFY(apply(backend,
            "[{'op': 'key', 'object': 'A', 'channel': 'position', 'keys': [{'frame': 1, 'ease': [0.7, 0, 0.1, 1]}, {'frame': 21, 'ease': [0.68, -0.6, 0.32, 1.6]},"
            " {'frame': 41, 'ease': 'elastic'}, {'frame': 61, 'ease': 'anticipateOvershoot'}]}]").ok);
        checkBaked(backend);
    }

    // ---- Diff and render.

    void diffSaysWhichKeysMoved() {
        Backend backend;
        QVERIFY(apply(backend, film).ok);
        const SceneState before = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op': 'retime', 'object': 'Bird', 'from': 100, 'shift': 12},"
                               " {'op': 'key', 'object': 'Train', 'channel': 'position', 'frame': 40, 'value': [5, 0, 0]},"
                               " {'op': 'unkey', 'object': 'Train', 'channel': 'position', 'frame': 88},"
                               " {'op': 'key', 'object': 'Train', 'channel': 'position', 'frame': 150, 'value': [15, 0, 0]}]").ok);
        const QJsonObject diff = diffScenes(before, SceneState::of(backend), false);
        const auto channel = [&](int i) {
            return diff.value("changed").toArray()[i].toObject().value("fields").toObject().value("keys").toObject().value("channels").toArray()[0].toObject();
        };
        QCOMPARE(channel(0).value("changed").toArray(), (QJsonArray{40}));
        QCOMPARE(channel(0).value("removed").toArray(), (QJsonArray{88}));
        QCOMPARE(channel(0).value("added").toArray(), (QJsonArray{150}));
        const QJsonObject moved = channel(1).value("moved").toArray()[0].toObject();
        QCOMPARE(moved.value("first").toInt(), 120);
        QCOMPARE(moved.value("last").toInt(), 200);
        QCOMPARE(moved.value("by").toInt(), 12);
        // A run that stands still and comes later is one that moved.
        QVector<Track> still{track(Channel::Position, {})}, later;
        for (int frame = 10; frame < 30; ++frame)
            still[0].keys << key(frame, frame < 15 ? float(frame) : 15, Ease::Linear);
        later = still;
        for (Key &one : later[0].keys)
            one.frame += 5;
        SceneState a = before, b = before;
        a.objects[0].tracks = still;
        b.objects[0].tracks = later;
        const QJsonObject run = diffScenes(a, b, false).value("changed").toArray()[0].toObject().value("fields").toObject()
                                    .value("keys").toObject().value("channels").toArray()[0].toObject();
        QCOMPARE(run.keys(), (QStringList{"channel", "moved"}));
        QCOMPARE(run.value("moved").toArray().size(), 1);
        const QString text = diffText(diff);
        QVERIFY2(text.contains("120-200 12 later"), qPrintable(text));
        QVERIFY(text.contains("changed 40"));
    }

    void rendersAListOfFrames() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube'}, {'op': 'add', 'kind': 'camera', 'position': [0, 0, 5]},"
                               " {'op': 'scene', 'width': 64, 'height': 64}]").ok);
        QVERIFY(backend.saveAs(path("r.omablend")));
        // Refused before anything is drawn, so with no GPU too.
        for (const char *wrong : {"5-1", "1-10/0", "1,,2", "1-2-3", "4,", "1-999999999"}) {
            const Result refused = run({"render", "r.omablend", "b/x.png", "--frames", wrong});
            QVERIFY2(refused.code != 0, wrong);
            QVERIFY2(refused.err.contains("--frames"), refused.err.constData());
        }
        const Result video = run({"render", "r.omablend", "v.mp4", "--frames", "1,5"});
        QVERIFY(video.code != 0);
        QVERIFY2(video.err.contains("video"), video.err.constData());
        QDir(m_dir.path()).mkdir("a");
        const Result list = run({"render", "r.omablend", "a/f.png", "--frames", "40,1,90,40", "--json"});
        if (list.err.contains("needs a GPU"))
            SKIP_WITHOUT_GPU("No GPU renderer here, so no frames are drawn.");
        QVERIFY2(list.code == 0, list.err.constData());
        QCOMPARE(QDir(path("a")).entryList(QDir::Files).size(), 3);
        QCOMPARE(list.json().value("rendered").toArray(), (QJsonArray{1, 40, 90}));
        QDir(m_dir.path()).mkdir("b");
        QCOMPARE(run({"render", "r.omablend", "b/f.png", "--frames", "1-60/24"}).code, 0);
        QStringList files = QDir(path("b")).entryList(QDir::Files);
        QCOMPARE(files.size(), 3);
        QVERIFY2(files.join(' ').contains("49"), qPrintable(files.join(' ')));
    }

    // Every view that is drawn asks the model, and asks again when it is told.
    void theModelTellsOfWhatAFrameMakes() {
        Backend backend;
        QVERIFY(startFollowers(backend));
        QHash<int, PolyMesh> drawn;
        const auto ask = [&](int row) { drawn[row] = backend.data(backend.index(row), Backend::MeshRole).value<PolyMesh>(); };
        for (int row = 0; row < backend.rowCount(); ++row)
            ask(row);
        const QHash<int, PolyMesh> before = drawn;
        connect(&backend, &QAbstractItemModel::dataChanged, this, [&](const QModelIndex &from, const QModelIndex &to, const QList<int> &roles) {
            for (int row = from.row(); row <= to.row(); ++row)
                if (roles.isEmpty() || roles.contains(Backend::MeshRole))
                    ask(row);
        });
        for (const int frame : {30, 45, 1}) {
            backend.setCurrentFrame(frame);
            int changed = 0;
            for (int row = 0; row < backend.rowCount(); ++row) {
                SceneObject shown = backend.shownAt(frame)[row];
                if (!shown.hasMesh())
                    continue;
                shown.evaluated = nullptr;
                QVERIFY2(drawn[row] == drawnMesh(shown), qPrintable(QString("%1 at frame %2").arg(shown.name).arg(frame)));
                changed += !(drawn[row] == before[row]);
            }
            QCOMPARE(changed, frame == 1 ? 0 : 8);
        }
    }

    // And the quick render shows what the traced one does, which has always
    // gone by the scene at the frame.
    void theQuickRenderShowsTheFrame() {
        Backend backend;
        QVERIFY(startFollowers(backend));
        QVERIFY(backend.saveAs(path("f.omablend")));
        const Result quick = run({"render", "f.omablend", "quick.png", "--frames", "1,30"});
        if (quick.err.contains("needs a GPU"))
            SKIP_WITHOUT_GPU("No GPU renderer here, so no frames are drawn.");
        QVERIFY2(quick.code == 0, quick.err.constData());
        const Result traced = run({"render", "f.omablend", "traced.png", "--frame", "30", "--traced", "--samples", "8", "--no-denoise"});
        QVERIFY2(traced.code == 0, traced.err.constData());
        const QImage first(path("quick-0001.png")), then(path("quick-0030.png")), right(path("traced.png"));
        QCOMPARE(then.size(), QSize(640, 360));
        QCOMPARE(right.size(), QSize(640, 360));
        const char *names[] = {"Given", "Keyed", "Copies", "Gate", "Wall", "Furry", "Seeds"};
        for (int i = 0; i < 7; ++i) {
            const auto covered = [&](const QImage &image) {
                double sum = 0;
                for (int y = 0; y < 180; ++y)
                    for (int x = 0; x < 160; ++x)
                        sum += image.pixelColor(i % 4 * 160 + x, i / 4 * 180 + y).alphaF();
                return sum;
            };
            const double was = covered(first), is = covered(then), should = covered(right);
            const QString said = QString("%1 covers %2 pixels, traced %3, and %4 at the first frame").arg(names[i]).arg(is).arg(should).arg(was);
            QVERIFY2(should > 500 && std::abs(is - should) < 0.05 * should, qPrintable(said));
            QVERIFY2(std::abs(was - should) > 0.15 * should, qPrintable(said));
        }
    }
};

QTEST_MAIN(MotionTests)
#include "motion_tests.moc"
