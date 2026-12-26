// Feet that find the ground: the ground operation, set's onSurface and lean, and
// describe --at. The grounds here are planes, waves and steps whose height is known
// at every place, so that what is measured is measured against that.

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <functional>

#include "backend.h"
#include "ground.h"
#include "modifiers.h"
#include "motionmeasure.h"
#include "motionreport.h"
#include "picking.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
QJsonArray ops(const QString &text) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8(), &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("Bad test JSON: %s in %s", qPrintable(error.errorString()), qPrintable(text));
    return document.array();
}
QJsonArray operator+(QJsonArray one, const QJsonArray &other) {
    for (const QJsonValue &value : other)
        one << value;
    return one;
}

struct Scene {
    Backend backend;
    QString error;
    QJsonObject last; // What the last operation said.

    bool apply(const QJsonArray &list) {
        QJsonArray results;
        int failedAt = -1;
        error.clear();
        const bool done = applyOps(backend, list, &results, &error, &failedAt);
        last = results.isEmpty() ? QJsonObject() : results.last().toObject();
        return done;
    }
    bool apply(const QString &text) { return apply(ops(text)); }
    const SceneObject &named(const QString &name) const {
        for (const SceneObject &object : backend.storedObjects())
            if (object.name == name)
                return object;
        qFatal("No %s", qPrintable(name));
    }
    int row(const QString &name) const { return int(&named(name) - backend.storedObjects().constData()); }
    Pose at(const QString &name, double frame) const { return shownPoses(backend.storedObjects(), frame)[row(name)]; }
    int keyCount(const QString &name) const {
        const Track *track = trackFor(named(name).tracks, Channel::Position);
        return track ? int(track->keys.size()) : 0;
    }
    // The lowest of the mesh over the ground, or below 0 by how far it is in it.
    double over(const QString &name, double frame, const std::function<double(double, double)> &height) const {
        const SceneObject shown = shownScene(backend.storedObjects(), frame)[row(name)];
        double least = 1e9;
        for (const QVector3D &p : evaluatedMesh(shown).vertices) {
            const QVector3D q = objectTransform(shown).map(p);
            least = std::min(least, double(q.y()) - height(double(q.x()), double(q.z())));
        }
        return least;
    }
    QJsonObject motion() const {
        MotionOptions options;
        options.first = backend.timing().first;
        options.last = backend.timing().last;
        return motionReport(backend.storedObjects(), backend.timing(), options, "test");
    }
};
using Height = std::function<double(double, double)>;

// A mesh of squares a tenth wide whose points are at a known height.
QJsonArray field(const QString &name, const Height &height, double low = -2, double high = 5, int parts = 70) {
    QJsonArray points, faces;
    for (int j = 0; j <= parts; ++j)
        for (int i = 0; i <= parts; ++i) {
            const double x = low + (high - low) * i / parts, z = low + (high - low) * j / parts;
            points << QJsonArray{x, height(x, z), z};
        }
    for (int j = 0; j < parts; ++j)
        for (int i = 0; i < parts; ++i) {
            const int a = j * (parts + 1) + i;
            faces << QJsonArray{a, a + parts + 1, a + parts + 2, a + 1};
        }
    return {QJsonObject{{"op", "add"}, {"kind", "mesh"}, {"name", name}, {"mesh", QJsonObject{{"vertices", points}, {"faces", faces}}}}};
}

// The walker of the guide on characters without its floor.
QJsonArray walker() {
    QFile file(QFINDTESTDATA("../src/guide/characters.md"));
    if (!file.open(QFile::ReadOnly))
        qFatal("No guide");
    const QString text = QString::fromUtf8(file.readAll());
    const qsizetype from = text.indexOf("```json") + 7;
    QJsonArray list;
    for (const QJsonValue &op : ops(text.mid(from, text.indexOf("```", from) - from)))
        if (op["name"].toString() != "Floor")
            list << op;
    return list + ops("[{'op': 'scene', 'first': 1, 'last': 25, 'fps': 24}]");
}

// Treads half a unit deep, as the walker's steps are long, from z on.
QJsonArray stairs(int count, double rise, double z) {
    QJsonArray list = ops("[{'op': 'collection', 'name': 'Stairs'}, {'op': 'add', 'kind': 'cube', 'name': 'Yard', 'position': [0, -0.05, 0], 'scale': [2, 0.1, 9], 'collection': 'Stairs'}]");
    for (int k = 1; k <= count; ++k)
        list << QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", QString("Stair %1").arg(k)}, {"collection", "Stairs"},
                            {"position", QJsonArray{0, k * rise / 2, z + 0.5 * (k - 1) + 2}}, {"scale", QJsonArray{2, k * rise, 4}}};
    return list;
}
const QString feet = "{'op': 'ground', 'objects': ['Step.L', 'Step.R'], ";
} // namespace

class GroundTests : public QObject {
    Q_OBJECT

    static void grounded(Scene *scene, const QJsonArray &ground, const QString &on, const QString &more = {}) {
        QVERIFY2(scene->apply(walker() + ground), qPrintable(scene->error));
        QVERIFY2(scene->apply("[" + feet + "'on': [" + on + "]" + more + "}]"), qPrintable(scene->error));
    }
    // How far a target is from its place at one frame at any of the others.
    static double strays(const Scene &scene, const QString &name, int first, int last) {
        double most = 0;
        const QVector3D from = scene.at(name, first).position;
        for (double frame = first; frame <= last; frame += 0.5)
            most = std::max(most, double((scene.at(name, frame).position - from).length()));
        return most;
    }
    static QByteArray said(const Scene &scene) { return motionText(scene.motion()).toUtf8(); }
    static QStringList kinds(const Scene &scene) {
        QStringList all;
        for (const QJsonValue &fault : scene.motion()["faults"].toArray())
            all << fault["kind"].toString();
        return all;
    }

    // Two versions of one scene, both of a walk that was on a hill already.
    struct Versions {
        SceneState base;
        Scene mine, theirs;
        QVector<MergeConflict> conflicts;
        Scene merged(bool preferTheirs) {
            MergeOptions options;
            options.preferTheirs = preferTheirs;
            const MergeResult result = mergeScenes(base, SceneState::of(mine.backend), SceneState::of(theirs.backend), options);
            conflicts = result.conflicts;
            Scene scene;
            scene.backend.startWith(result.scene);
            return scene;
        }
        QStringList told(const QString &name) const {
            QStringList fields;
            for (const MergeConflict &one : conflicts)
                if (one.name == name)
                    fields << one.field;
            return fields;
        }
    };
    static void begin(Versions *versions, bool onTheHill = true) {
        Scene scene;
        const QJsonArray grounds = field("Hill", [](double, double z) { return 0.1 * z; }) + field("Bumps", [](double x, double z) { return 0.1 * std::sin(2 * z) + 0.05 * x; });
        QVERIFY2(scene.apply(walker() + grounds), qPrintable(scene.error));
        if (onTheHill)
            QVERIFY2(scene.apply("[" + feet + "'on': ['Hill'], 'tilt': true}]"), qPrintable(scene.error));
        versions->base = SceneState::of(scene.backend);
        versions->mine.backend.startWith(versions->base);
        versions->theirs.backend.startWith(versions->base);
    }
    static void raise(Scene *scene, const QString &name, int frame, float by) {
        const QVector3D at = scene->at(name, frame).position;
        QVERIFY2(scene->apply(QString("[{'op': 'key', 'object': '%1', 'channel': 'position', 'frame': %2, 'value': [%3, %4, %5], 'ease': 'through'}]").arg(name).arg(frame).arg(at.x()).arg(at.y() + by).arg(at.z())), qPrintable(scene->error));
    }
    static bool sameWalk(const Scene &one, const Scene &other) {
        for (const char *name : {"Step.L", "Step.R", "Hips"})
            if (one.named(name).tracks != other.named(name).tracks || !(one.named(name).ground == other.named(name).ground))
                return false;
        return true;
    }

private slots:
    void onLevelGroundNothingChanges() {
        Scene flat, scene;
        QVERIFY(flat.apply(walker()));
        grounded(&scene, field("Lawn", [](double, double) { return 0; }), "'Lawn'", ", 'tilt': true");
        for (const char *name : {"Step.L", "Step.R", "Hips"})
            for (int frame = 1; frame <= 25; ++frame) {
                QVERIFY((scene.at(name, frame).position - flat.at(name, frame).position).length() < 1e-4f);
                QVERIFY((scene.at(name, frame).rotation - flat.at(name, frame).rotation).length() < 1e-2f);
            }
        QCOMPARE(scene.keyCount("Step.L"), flat.keyCount("Step.L"));
        // Only raised, by a level of its own.
        Scene high;
        grounded(&high, field("Lawn", [](double, double) { return 2; }), "'Lawn'", ", 'level': 0.5");
        QVERIFY(std::abs(high.at("Step.L", 7).position.y() - flat.at("Step.L", 7).position.y() - 1.5f) < 1e-4f);
        QVERIFY(std::abs(high.at("Hips", 7).position.y() - flat.at("Hips", 7).position.y() - 1.5f) < 1e-4f);
    }

    void aWalkUpAHill() {
        const Height hill = [](double, double z) { return 0.5 * std::exp(-std::pow((z - 1.4) / 0.9, 2)); };
        Scene scene;
        grounded(&scene, field("Hill", hill), "'Hill'", ", 'tilt': true");
        // The left foot stands from 1 to 13 and the right one from 13 to 25.
        QVERIFY(strays(scene, "Step.L", 1, 13) < 1e-3);
        QVERIFY(strays(scene, "Step.R", 13, 25) < 1e-3);
        QVERIFY(scene.at("Step.L", 1).position.y() < scene.at("Step.R", 13).position.y() - 0.1f);
        // They lean as the hill does there, and nothing slides, jumps or is out of reach.
        const double z = double(scene.at("Step.R", 16).position.z()), slope = (hill(0, z + 0.05) - hill(0, z - 0.05)) / 0.1;
        const QVector3D front = QQuaternion::fromEulerAngles(scene.at("Step.R", 16).rotation).rotatedVector({0, 0, 1}), was = QQuaternion::fromEulerAngles(scene.named("Step.R").rotation).rotatedVector({0, 0, 1});
        QVERIFY2(std::abs(std::asin(double(front.y())) - std::asin(double(was.y())) - std::atan(slope)) < 0.12 || slope > 0, "leans");
        const QStringList wrong = kinds(scene);
        QVERIFY2(!wrong.contains("slides") && !wrong.contains("jumps") && !wrong.contains("jerks") && !wrong.contains("into"), said(scene));
        // Every frame between, too, is over the ground, but for a hair of its facets.
        for (double frame = 1; frame <= 25; frame += 0.5)
            QVERIFY2(scene.over("Walker", frame, hill) > -0.03, qPrintable(QString("%1 at %2").arg(scene.over("Walker", frame, hill)).arg(frame)));
    }

    void theGuidesExample() {
        // Both of the guide's lists as they are printed there, one after the other.
        QFile file(QFINDTESTDATA("../src/guide/characters.md"));
        QVERIFY(file.open(QFile::ReadOnly));
        const QStringList blocks = QString::fromUtf8(file.readAll()).split("```");
        Scene scene;
        QVERIFY(blocks.size() >= 5 && blocks[1].startsWith("json") && blocks[3].startsWith("json"));
        QVERIFY2(scene.apply(ops(blocks[1].mid(4))), qPrintable(scene.error));
        QVERIFY2(scene.apply(ops(blocks[3].mid(4)) + ops("[{'op': 'scene', 'first': 1, 'last': 25, 'fps': 24}]")), qPrintable(scene.error));
        QVERIFY(scene.at("Step.L", 25).position.y() > scene.at("Step.L", 1).position.y() + 0.1f);
        QVERIFY2(kinds(scene).isEmpty(), said(scene));
    }

    void aWalkUpStairs() {
        Scene scene;
        // The knees bend deeper than the guide's plain skin draws well.
        grounded(&scene, stairs(4, 0.15, 0.12) + ops("[{'op': 'skin', 'object': 'Walker', 'root': 'Hips', 'method': 'volume'}]"), "{'collection': 'Stairs'}");
        QVERIFY(std::abs(scene.at("Step.L", 7).position.y() - 0.15f) < 2e-3f);
        QVERIFY(std::abs(scene.at("Step.R", 19).position.y() - 0.3f) < 2e-3f);
        QVERIFY(strays(scene, "Step.L", 1, 13) < 1e-3);
        QVERIFY(strays(scene, "Step.R", 13, 25) < 1e-3);
        QVERIFY2(kinds(scene).isEmpty(), said(scene));
        // The foot goes over the riser rather than up it from one frame to the next.
        for (int frame = 2; frame <= 25; ++frame)
            QVERIFY(std::abs(scene.at("Step.R", frame).position.y() - scene.at("Step.R", frame - 1).position.y()) < 0.09f);
    }

    void aFootOnTheEdgeOfAStair() {
        // The toes are just over the next step: set down before it. Half the foot over
        // it stands on it, and that is said.
        Scene near, half;
        grounded(&near, stairs(4, 0.15, 0.08), "{'collection': 'Stairs'}");
        QVERIFY(std::abs(near.at("Step.L", 7).position.y() - 0.15f) < 2e-3f);
        QVERIFY(QJsonDocument(near.last["said"].toArray()).toJson().contains("aside from"));
        QVERIFY(strays(near, "Step.L", 1, 13) < 1e-3);
        QVERIFY(!near.last.contains("trouble"));
        grounded(&half, stairs(4, 0.15, 0.33), "{'collection': 'Stairs'}");
        QVERIFY(std::abs(half.at("Step.L", 7).position.y() - 0.15f) < 2e-3f);
        QVERIFY(half.last["trouble"].toArray()[0].toString().contains("\"Step.L\" stands partly over an edge from 1"));
        QVERIFY2(!kinds(half).contains("jumps") && !kinds(half).contains("slides"), said(half));
    }

    void onceHoweverOftenItIsDone() {
        const QString op = "[" + feet + "'on': ['Hill'], 'tilt': true}]";
        const Height hill = [](double x, double z) { return 0.2 * std::sin(z) + 0.05 * x; };
        Scene scene;
        grounded(&scene, field("Hill", hill), "'Hill'", ", 'tilt': true");
        const QVector<Track> once = scene.named("Step.R").tracks, hips = scene.named("Hips").tracks;
        QVERIFY(scene.apply(op));
        QVERIFY(scene.named("Step.R").tracks == once);
        QVERIFY(scene.named("Hips").tracks == hips);
        // The ground changed: as if it had been done there at first.
        Scene other;
        grounded(&other, field("Hill", hill) + ops("[{'op': 'set', 'object': 'Hill', 'move': [0, 0.4, 0]}]"), "'Hill'", ", 'tilt': true");
        QVERIFY(scene.apply("[{'op': 'set', 'object': 'Hill', 'move': [0, 0.4, 0]}]"));
        QVERIFY(scene.apply(op));
        for (int frame = 1; frame <= 25; ++frame)
            QVERIFY((scene.at("Step.R", frame).position - other.at("Step.R", frame).position).length() < 1e-4f);
        // Through a file, and back to what it was.
        QTemporaryDir folder;
        QVERIFY(scene.backend.saveAs(folder.filePath("s.omablend")));
        Scene read, flat;
        QVERIFY(read.backend.open(folder.filePath("s.omablend")));
        QVERIFY(read.named("Step.R").ground == scene.named("Step.R").ground);
        QVERIFY(flat.apply(walker()));
        QVERIFY2(read.apply("[{'op': 'ground', 'objects': ['Step.L', 'Step.R'], 'undo': true}]"), qPrintable(read.error));
        for (const char *name : {"Step.L", "Step.R", "Hips"}) {
            QVERIFY(read.named(name).tracks == flat.named(name).tracks);
            QVERIFY(!read.named(name).ground.isSet());
        }
        QVERIFY(!read.apply("[{'op': 'ground', 'objects': ['Step.L', 'Step.R'], 'undo': true}]"));
        QVERIFY2(read.error.contains("have not been put on the ground"), qPrintable(read.error));
    }

    void whatWasEditedSinceIsKept() {
        const QString op = "[" + feet + "'on': ['Hill']%1}]";
        Scene scene;
        grounded(&scene, field("Hill", [](double, double z) { return 0.1 * z; }), "'Hill'");
        // The step is lifted higher by hand, in the middle of its swing.
        const float before = scene.at("Step.R", 7).position.y();
        const QVector3D at = scene.at("Step.R", 7).position;
        QVERIFY2(scene.apply(QString("[{'op': 'key', 'object': 'Step.R', 'channel': 'position', 'frame': 7, 'value': [%1, %2, %3], 'ease': 'through'}]").arg(at.x()).arg(at.y() + 0.1f).arg(at.z())), qPrintable(scene.error));
        QVERIFY2(scene.apply(op.arg("")), qPrintable(scene.error));
        QVERIFY2(std::abs(scene.at("Step.R", 7).position.y() - before - 0.1f) < 0.01f, qPrintable(QString::number(scene.at("Step.R", 7).position.y() - before)));
        // Moved in time, it can't be told apart.
        QVERIFY(scene.apply("[{'op': 'retime', 'from': 1, 'to': 25, 'stretch': 1.3}]"));
        QVERIFY(!scene.apply(op.arg("")));
        QVERIFY2(scene.error.contains("\"from\": \"before\""), qPrintable(scene.error));
        QVERIFY2(scene.apply(op.arg(", 'from': 'before'")), qPrintable(scene.error));
        QVERIFY(std::abs(scene.at("Step.R", 7).position.y() - before - 0.1f) < 0.01f);
    }

    void bothDoneAgainOnAnotherSurface() {
        Versions v;
        begin(&v);
        QVERIFY(v.mine.apply("[" + feet + "'on': ['Bumps']}]"));
        QVERIFY(v.theirs.apply("[" + feet + "'on': ['Hill'], 'level': 0.3, 'tilt': true}]"));
        Scene flat, bumps;
        QVERIFY(flat.apply(walker()));
        for (const bool theirs : {false, true}) {
            Scene scene = v.merged(theirs);
            // One of the two whole, not the height of one and the lean of the other.
            QVERIFY(sameWalk(scene, theirs ? v.theirs : v.mine));
            for (const char *name : {"Step.L", "Step.R", "Hips"})
                QVERIFY2(v.told(name).contains("ground"), name);
            // Done again and undone it is as either of them would be.
            Scene again;
            again.backend.startWith(SceneState::of(scene.backend));
            QVERIFY2(again.apply("[" + feet + "'on': ['Bumps']}]"), qPrintable(again.error));
            for (int frame = 1; frame <= 25; ++frame)
                QVERIFY((again.at("Step.R", frame).position - v.mine.at("Step.R", frame).position).length() < 1e-4f);
            QVERIFY(scene.apply("[{'op': 'ground', 'objects': ['Step.L', 'Step.R'], 'undo': true}]"));
            for (const char *name : {"Step.L", "Step.R", "Hips"})
                QVERIFY(scene.named(name).tracks == flat.named(name).tracks);
        }
    }

    void oneDoneAgainAndAKeyChangedInTheOther_data() {
        QTest::addColumn<bool>("onTheHill");
        QTest::newRow("done again") << true;
        QTest::newRow("done for the first time") << false;
    }
    void oneDoneAgainAndAKeyChangedInTheOther() {
        QFETCH(bool, onTheHill);
        Versions v;
        begin(&v, onTheHill);
        QVERIFY(v.mine.apply("[" + feet + "'on': ['Bumps'], 'tilt': true}]"));
        raise(&v.theirs, "Step.R", 7, 0.1f);
        Scene flat;
        QVERIFY(flat.apply(walker()));
        for (const bool theirs : {false, true}) {
            Scene scene = v.merged(theirs);
            QVERIFY(v.told("Step.R").contains("animation") && v.told("Step.R").contains("ground"));
            // Only one of them touched the others.
            QVERIFY(v.told("Step.L").isEmpty() && v.told("Hips").isEmpty());
            QVERIFY(scene.named("Step.L").tracks == v.mine.named("Step.L").tracks);
            const SceneObject &like = (theirs ? v.theirs : v.mine).named("Step.R");
            QVERIFY(scene.named("Step.R").tracks == like.tracks);
            QVERIFY(scene.named("Step.R").ground == like.ground);
            QVERIFY2(scene.apply("[{'op': 'ground', 'objects': ['Step.L', 'Step.R'], 'undo': true}]"), qPrintable(scene.error));
            // Without the ground there is nothing left but what was changed by hand.
            for (int frame = 1; frame <= 25; ++frame) {
                const float up = scene.at("Step.R", frame).position.y() - flat.at("Step.R", frame).position.y();
                if (frame == 7)
                    QVERIFY2(std::abs(up - (theirs ? 0.1f : 0)) < 0.001f, qPrintable(QString::number(up)));
                else
                    QVERIFY2(up > -0.03f && up < (theirs ? 0.1f : 0.001f), qPrintable(QString("%1 at %2").arg(up).arg(frame)));
            }
        }
    }

    void undoneInOneAndAKeyChangedInTheOther() {
        Versions v;
        begin(&v);
        QVERIFY(v.mine.apply("[{'op': 'ground', 'objects': ['Step.L', 'Step.R'], 'undo': true}]"));
        raise(&v.theirs, "Step.R", 7, 0.1f);
        for (const bool theirs : {false, true}) {
            const Scene scene = v.merged(theirs);
            QVERIFY(v.told("Step.R").contains("ground"));
            // Theirs is still on the hill, and says so.
            QCOMPARE(scene.named("Step.R").ground.isSet(), theirs);
            QVERIFY(!scene.named("Step.L").ground.isSet());
        }
    }

    // What the two changed has nothing to do with each other, so both are had.
    void aTurnByHandAndAnotherHeight() {
        Versions v;
        {
            Scene scene;
            QVERIFY(scene.apply(walker() + field("Hill", [](double, double z) { return 0.1 * z; })));
            QVERIFY(scene.apply("[" + feet + "'on': ['Hill']}]"));
            v.base = SceneState::of(scene.backend);
        }
        v.mine.backend.startWith(v.base), v.theirs.backend.startWith(v.base);
        QVERIFY(v.mine.apply("[" + feet + "'on': ['Hill'], 'level': 0.3}]"));
        QVERIFY(v.theirs.apply("[{'op': 'key', 'object': 'Step.R', 'channel': 'rotation', 'frame': 7, 'value': [0, 20, 0]}]"));
        Scene scene = v.merged(false);
        QVERIFY(v.conflicts.isEmpty());
        QVERIFY(scene.named("Step.R").ground == v.mine.named("Step.R").ground);
        QCOMPARE(scene.at("Step.R", 7).rotation, v.theirs.at("Step.R", 7).rotation);
        QCOMPARE(scene.at("Step.R", 7).position, v.mine.at("Step.R", 7).position);
        // And one that nobody else touched comes as it is.
        v.mine.backend.startWith(v.base);
        QVERIFY(v.theirs.apply("[" + feet + "'on': ['Hill'], 'tilt': true}]"));
        scene = v.merged(false);
        QVERIFY(v.conflicts.isEmpty());
        QVERIFY(sameWalk(scene, v.theirs));
    }

    void aBallAndACar() {
        const Height bumps = [](double x, double z) { return 0.15 * std::sin(1.9 * x) + 0.03 * std::cos(3 * z); };
        const QString stage = "{'op': 'scene', 'first': 1, 'last': 48, 'fps': 24}, ";
        Scene ball;
        QVERIFY2(ball.apply(field("Bumps", bumps) + ops("[" + stage + "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 0.5, 0]},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0], 'ease': 'linear'}, {'frame': 48, 'value': [4, 0.5, 0]}]},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 0], 'ease': 'linear'}, {'frame': 48, 'value': [0, 0, -458]}]},"
            "{'op': 'ground', 'object': 'Ball', 'on': ['Bumps'], 'tilt': true}]")), qPrintable(ball.error));
        for (double frame = 1; frame <= 48; frame += 0.5) {
            const double over = ball.over("Ball", frame, bumps);
            QVERIFY2(std::abs(over) < 0.02, qPrintable(QString("%1 at %2").arg(over).arg(frame)));
            // As fast along the ground as it was, and its turning left alone.
            QVERIFY(std::abs(double(ball.at("Ball", frame).position.x()) - 4 * (frame - 1) / 47) < 0.01);
        }
        QVERIFY(ball.keyCount("Ball") < 45);
        QCOMPARE(trackFor(ball.named("Ball").tracks, Channel::Rotation)->keys.size(), 2);
        // A car leans with the slope, and the wheels are on it, not the body.
        Scene car;
        const Height ramp = [](double x, double) { return 0.3 * x; };
        QVERIFY2(car.apply(field("Ramp", ramp) + ops("[" + stage + "{'op': 'add', 'kind': 'cube', 'name': 'Car', 'position': [0, 0.5, 0], 'scale': [1.6, 0.4, 0.7]},"
            "{'op': 'add', 'kind': 'cylinder', 'name': 'Front', 'position': [0.5, 0.25, 0], 'rotation': [90, 0, 0], 'scale': [0.5, 0.9, 0.5], 'parent': 'Car'},"
            "{'op': 'add', 'kind': 'cylinder', 'name': 'Back', 'position': [-0.5, 0.25, 0], 'rotation': [90, 0, 0], 'scale': [0.5, 0.9, 0.5], 'parent': 'Car'},"
            "{'op': 'key', 'object': 'Car', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0]}, {'frame': 48, 'value': [3, 0.5, 0]}]},"
            "{'op': 'ground', 'object': 'Car', 'on': ['Ramp'], 'tilt': true}]")), qPrintable(car.error));
        for (int frame : {1, 13, 25, 40, 48}) {
            QVERIFY(std::abs(double(car.at("Car", frame).rotation.z()) - qRadiansToDegrees(std::atan(0.3))) < 1);
            for (const char *wheel : {"Front", "Back"})
                QVERIFY2(std::abs(car.over(wheel, frame, ramp)) < 0.02, qPrintable(QString::number(car.over(wheel, frame, ramp))));
        }
        QCOMPARE(kinds(car).count("into"), 0);
    }

    void keysOfEveryEase_data() {
        QTest::addColumn<QString>("ease");
        for (const char *ease : {"constant", "linear", "smooth", "through", "easeIn", "easeOut", "overshoot", "bounce"})
            QTest::newRow(ease) << ease;
    }
    void keysOfEveryEase() {
        // A box that hops from place to place, standing a while at each.
        QFETCH(QString, ease);
        const Height bumps = [](double x, double z) { return 0.2 * std::sin(1.3 * x) + 0.05 * z; };
        QStringList keys;
        for (const auto &[frame, x, y] : {std::tuple(1, 0.0, 0.25), std::tuple(6, 0.0, 0.25), std::tuple(12, 1.0, 1.25), std::tuple(18, 2.0, 0.25), std::tuple(24, 2.0, 0.25), std::tuple(36, 4.0, 0.25), std::tuple(40, 4.0, 0.25)})
            keys << QString("{'frame': %1, 'value': [%2, %3, 0], 'ease': '%4'}").arg(frame).arg(x).arg(y).arg(ease);
        Scene scene;
        QVERIFY2(scene.apply(field("Bumps", bumps) + ops("[{'op': 'scene', 'first': 1, 'last': 40}, {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 0.25, 0], 'scale': 0.5},"
            "{'op': 'key', 'object': 'Box', 'channel': 'position', 'keys': [" + keys.join(", ") + "]}, {'op': 'ground', 'object': 'Box', 'on': ['Bumps'], 'tilt': true}]")), qPrintable(scene.error));
        QVERIFY(strays(scene, "Box", 1, 6) < 1e-4);
        QVERIFY(strays(scene, "Box", 18, 24) < 1e-4);
        QVERIFY(strays(scene, "Box", 36, 40) < 1e-4);
        for (int frame = 1; frame <= 40; ++frame) {
            const double over = scene.over("Box", frame, bumps);
            // Bounce and overshoot take it below the level ground by themselves, or nearly.
            QVERIFY2(over > (ease == "overshoot" ? -0.2 : -0.03), qPrintable(QString("%1 at %2").arg(over).arg(frame)));
            if (frame <= 6 || (frame >= 18 && frame <= 24) || frame >= 36)
                QVERIFY2(std::abs(over) < 0.02, qPrintable(QString("%1 at %2").arg(over).arg(frame)));
        }
        QVERIFY2(ease != "constant" || scene.keyCount("Box") == 7, qPrintable(QString::number(scene.keyCount("Box"))));
    }

    void whatCreepsDoesntStand() {
        // So slow that it is as good as still from one frame to the next.
        const Height ramp = [](double x, double) { return 0.4 * x; };
        Scene scene;
        QVERIFY2(scene.apply(field("Ramp", ramp) + ops("[{'op': 'scene', 'first': 1, 'last': 200}, {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 0.5, 0]},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0], 'ease': 'linear'}, {'frame': 200, 'value': [0.3, 0.5, 0]}]},"
            "{'op': 'ground', 'object': 'Ball', 'on': ['Ramp']}]")), qPrintable(scene.error));
        QCOMPARE(scene.last["grounded"].toArray().at(0)["stands"].toInt(-1), 0);
        QVERIFY(scene.keyCount("Ball") < 8);
        QVERIFY(std::abs(scene.over("Ball", 100, ramp)) < 0.02);
    }

    void onALiftThatGoesUp() {
        // The ground moves under what stands on it, and it goes up with that.
        Scene scene;
        QVERIFY2(scene.apply(walker() + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Lift', 'position': [0, -0.1, 0], 'scale': [4, 0.2, 6]},"
            "{'op': 'key', 'object': 'Lift', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, -0.1, 0]}, {'frame': 25, 'value': [0, 0.9, 0]}]},"
            + feet + "'on': ['Lift']}]")), qPrintable(scene.error));
        for (int frame = 1; frame <= 13; ++frame)
            QVERIFY(std::abs(scene.at("Step.L", frame).position.y() - scene.at("Lift", frame).position.y() - 0.1f) < 4e-3f);
        QVERIFY2(!kinds(scene).contains("slides") && !kinds(scene).contains("into"), said(scene));
    }

    void aHoleIsToldOf() {
        Scene scene;
        QVERIFY2(scene.apply(field("Short", [](double, double) { return 0.2; }, -2, 2, 10) + ops("[{'op': 'scene', 'first': 1, 'last': 40}, {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 0.5, 0]},"
            "{'op': 'key', 'object': 'Box', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0], 'ease': 'linear'}, {'frame': 40, 'value': [4, 0.5, 0]}]},"
            "{'op': 'ground', 'object': 'Box', 'on': ['Short']}]")), qPrintable(scene.error));
        // Its last corner leaves the ground at 2.5.
        const QString trouble = scene.last["trouble"].toArray()[0].toString();
        QVERIFY2(trouble.startsWith("\"Box\" has no ground under it in 26-40"), qPrintable(trouble));
        QVERIFY(std::abs(scene.at("Box", 40).position.y() - 0.7f) < 1e-3f);
    }

    void underAParentThatMovesAndIsScaled() {
        Scene scene;
        const Height bumps = [](double x, double) { return 0.1 * std::sin(2 * x); };
        QVERIFY2(scene.apply(field("Bumps", bumps) + ops("[{'op': 'scene', 'first': 1, 'last': 40}, {'op': 'add', 'kind': 'cube', 'name': 'Raft', 'position': [0, 3, 0], 'scale': [2, 0.1, 1]},"
            "{'op': 'key', 'object': 'Raft', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 3, 0]}, {'frame': 40, 'value': [2, 3.4, 0]}]},"
            "{'op': 'key', 'object': 'Raft', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 40, 'value': [0, 40, 0]}]},"
            "{'op': 'key', 'object': 'Raft', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [2, 0.1, 1]}, {'frame': 40, 'value': [3, 0.15, 1.5]}]},"
            "{'op': 'add', 'kind': 'sphere', 'name': 'Bob', 'position': [0.8, 0.2, 0], 'scale': 0.4, 'parent': 'Raft'},"
            "{'op': 'key', 'object': 'Bob', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0.8, 0.2, 0]}, {'frame': 40, 'value': [0.8, -0.2, 0]}]}]")), qPrintable(scene.error));
        const Pose before = scene.at("Bob", 1), end = scene.at("Bob", 40);
        QVERIFY2(scene.apply("[{'op': 'ground', 'object': 'Bob', 'on': ['Bumps']}]"), qPrintable(scene.error));
        QVERIFY(std::abs(scene.over("Bob", 1, bumps)) < 0.01);
        // It is raised straight up from where its parent had it.
        QVERIFY(std::hypot(scene.at("Bob", 1).position.x() - before.position.x(), scene.at("Bob", 1).position.z() - before.position.z()) < 1e-3f);
        QVERIFY(std::hypot(scene.at("Bob", 40).position.x() - end.position.x(), scene.at("Bob", 40).position.z() - end.position.z()) < 5e-3f);
    }

    void whatItCantDoIsSaid_data() {
        QTest::addColumn<QString>("op");
        QTest::addColumn<QString>("says");
        QTest::newRow("still") << "{'op': 'ground', 'object': 'Still', 'on': ['Hill']}" << "\"onSurface\": \"Hill\"";
        QTest::newRow("path") << "{'op': 'ground', 'object': 'Rider', 'on': ['Hill']}" << "Raise the path instead";
        QTest::newRow("itself") << "{'op': 'ground', 'object': 'Ball', 'on': ['Ball']}" << "is one of those that are to stand on it";
        QTest::newRow("a light") << "{'op': 'ground', 'object': 'Ball', 'on': ['Lamp']}" << "has no surface";
        QTest::newRow("no ground") << "{'op': 'ground', 'object': 'Ball'}" << "on: say which";
        QTest::newRow("a foot") << "{'op': 'ground', 'object': 'Foot.L', 'on': ['Hill']}" << "goes where \"Step.L\" is";
        QTest::newRow("a formula") << "{'op': 'ground', 'object': 'Driven', 'on': ['Hill']}" << "worked out by a formula";
        QTest::newRow("from") << "{'op': 'ground', 'object': 'Ball', 'on': ['Hill'], 'from': 'then'}" << "\"before\" or \"now\"";
    }
    void whatItCantDoIsSaid() {
        QFETCH(QString, op);
        QFETCH(QString, says);
        Scene scene;
        const QString move = "'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0]}, {'frame': 20, 'value': [1, 0.5, 0]}]}";
        QVERIFY2(scene.apply(walker() + field("Hill", [](double x, double) { return x; }, -2, 2, 4) + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Still'}, {'op': 'add', 'kind': 'sphere', 'name': 'Ball'},"
            "{'op': 'add', 'kind': 'sun', 'name': 'Lamp'}, {'op': 'add', 'kind': 'cube', 'name': 'Rider'}, {'op': 'curve', 'name': 'Way', 'points': [[0, 0, 0], [1, 0, 1], [2, 0, 0]], 'radius': 0.02},"
            "{'op': 'follow', 'object': 'Rider', 'path': 'Way'}, {'op': 'add', 'kind': 'cube', 'name': 'Driven'}, {'op': 'drive', 'object': 'Driven', 'drives': {'position.y': 'frame / 24'}},"
            "{'op': 'key', 'object': 'Ball', " + move + "]")), qPrintable(scene.error));
        QVERIFY(!scene.apply("[" + op + "]"));
        QVERIFY2(scene.error.contains(says), qPrintable(scene.error));
    }

    void whereASurfaceIs() {
        Scene scene;
        QVERIFY(scene.apply(field("Slope", [](double x, double z) { return 0.5 * x + 0.25 * z; }) + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Rock', 'position': [3, 3, 3]}]")));
        const Ground ground(scene.backend.storedObjects(), {0, 1});
        for (double x = -2; x <= 5; x += 0.35)
            for (double z = -2; z <= 5; z += 0.7) {
                if (std::abs(x - 3) < 0.6 && std::abs(z - 3) < 0.6)
                    continue;
                const Ground::Spot spot = ground.at(x, z);
                QVERIFY2(spot.found(), qPrintable(QString("%1 %2").arg(x).arg(z)));
                QVERIFY(std::abs(spot.height - 0.5 * x - 0.25 * z) < 1e-4);
                QVERIFY((spot.normal - QVector3D(-0.5f, 1, -0.25f).normalized()).length() < 1e-3f);
            }
        QCOMPARE(ground.at(3, 3).row, 1);
        QCOMPARE(ground.at(3, 3).height, 3.5);
        QVERIFY(!ground.at(5.2, 0).found());
    }

    void thingsStandOnAHillside() {
        const Height hill = [](double x, double z) { return 0.4 * x + 0.1 * std::sin(z); };
        Scene scene;
        QVERIFY2(scene.apply(field("Hill", hill) + ops("[{'op': 'add', 'kind': 'cylinder', 'name': 'Tree', 'position': [1, 0, 1], 'scale': [0.3, 2, 0.3]}, {'op': 'add', 'kind': 'cone', 'name': 'Crown', 'position': [1, 1.5, 1], 'scale': [1, 2, 1], 'parent': 'Tree'},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Rock', 'position': [2, 0, 0], 'rotation': [0, 30, 0], 'scale': 0.4},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Late', 'position': [0, 0, 2], 'scale': 0.2, 'onSurface': 'Hill', 'lean': 90},"
            "{'op': 'set', 'object': 'Tree', 'onSurface': 'Hill'}, {'op': 'set', 'object': 'Rock', 'onSurface': 'Hill', 'lean': 40}]")), qPrintable(scene.error));
        // The tree is upright, its trunk in the ground on the upper side and with no gap on the lower.
        QCOMPARE(scene.named("Tree").rotation, QVector3D());
        const double foot = double(scene.named("Tree").position.y()) - 1;
        QVERIFY2(std::abs(foot - hill(0.85, 1)) < 0.01, qPrintable(QString::number(foot - hill(0.85, 1))));
        QVERIFY(std::abs(double(scene.named("Crown").position.y()) - foot - 2.5) < 1e-4);
        // The rock lies flat on it, and stays so when that is asked again.
        const QVector3D up = QQuaternion::fromEulerAngles(scene.named("Rock").rotation).rotatedVector({0, 1, 0});
        QVERIFY((up - QVector3D(-0.4f, 1, -0.1f).normalized()).length() < 0.02f);
        QVERIFY(std::abs(scene.over("Rock", 1, hill)) < 0.01);
        QVERIFY(std::abs(scene.over("Late", 1, hill)) < 0.01);
        const QVector3D position = scene.named("Rock").position, rotation = scene.named("Rock").rotation;
        QVERIFY(scene.apply("[{'op': 'set', 'object': 'Rock', 'onSurface': 'Hill', 'lean': 40}]"));
        QVERIFY((scene.named("Rock").position - position).length() < 2e-3f);
        QVERIFY((scene.named("Rock").rotation - rotation).length() < 0.2f);
        // By no more than is allowed.
        QVERIFY(scene.apply("[{'op': 'set', 'object': 'Rock', 'rotation': [0, 30, 0]}, {'op': 'set', 'object': 'Rock', 'onSurface': 'Hill', 'lean': 10}]"));
        QVERIFY(std::abs(qRadiansToDegrees(std::acos(double(QQuaternion::fromEulerAngles(scene.named("Rock").rotation).rotatedVector({0, 1, 0}).y()))) - 10) < 0.1);
        // One that has nowhere to stand is told by name.
        QVERIFY(scene.apply("[{'op': 'set', 'object': 'Late', 'position': [40, 0, 0]}]"));
        QVERIFY(!scene.apply("[{'op': 'set', 'objects': ['Tree', 'Late'], 'move': [1, 0, 0], 'onSurface': 'Hill'}]"));
        QVERIFY2(scene.error.contains("there is no ground under \"Late\""), qPrintable(scene.error));
        QVERIFY(!scene.apply("[{'op': 'set', 'object': 'Tree', 'lean': 10}]"));
        QVERIFY(scene.error.contains("lean goes with onSurface"));
        QVERIFY(!scene.apply("[{'op': 'set', 'object': 'Hill', 'onSurface': 'Hill'}]"));
    }

    void theHeightIsAsked() {
        QTemporaryDir folder;
        const QString path = folder.filePath("s.omablend");
        Scene scene;
        QVERIFY(scene.apply(field("Slope", [](double x, double) { return 0.5 * x; }) + ops("[{'op': 'scene', 'first': 1, 'last': 10}, {'op': 'add', 'kind': 'cube', 'name': 'Lift', 'position': [3, 3, 3]},"
            "{'op': 'key', 'object': 'Lift', 'channel': 'position', 'keys': [{'frame': 1, 'value': [3, 3, 3], 'ease': 'linear'}, {'frame': 10, 'value': [3, 4, 3]}]}]")));
        QVERIFY(scene.backend.saveAs(path));
        const auto ask = [&](const QStringList &more, const QByteArray &input = {}, int code = 0) {
            QProcess process;
            process.start(qEnvironmentVariable("OMABLEND"), QStringList{"describe", path} + more);
            process.write(input);
            process.closeWriteChannel();
            process.waitForFinished(60000);
            const QByteArray out = process.readAllStandardOutput() + process.readAllStandardError();
            if (process.exitCode() != code)
                qWarning() << out;
            return out;
        };
        QCOMPARE(ask({"--at", "-1,2"}), QByteArray("-1, 2: -0.5, on Slope, 26.57 degrees steep\n"));
        QCOMPARE(ask({"--at", "3,3", "--at", "9,9", "--frame", "10"}), QByteArray("3, 3: 4.5, on Lift, 0 degrees steep\n9, 9: nothing there\n"));
        QCOMPARE(ask({"--at", "3,3", "--object", "Slope"}), QByteArray("3, 3: 1.5, on Slope, 26.57 degrees steep\n"));
        const QJsonObject json = QJsonDocument::fromJson(ask({"--at", "-", "--json"}, "[[3, 3], [1, 0], [20, 0]]")).object();
        const QJsonArray heights = json["heights"].toArray();
        QCOMPARE(heights.size(), 3);
        QCOMPARE(heights[0]["height"].toDouble(), 3.5);
        QCOMPARE(heights[0]["object"]["name"].toString(), "Lift");
        QCOMPARE(heights[1]["normal"].toArray().size(), 3);
        QVERIFY(heights[2]["height"].isNull());
        QCOMPARE(ask({"--at", "-"}, "1 0\n2, 0\n").count('\n'), 2);
        QVERIFY(ask({"--at", "here"}, {}, 1).contains("is neither"));
        QVERIFY(ask({"--at", "-"}, "1 0\nx\n", 1).contains("line 2"));
        QVERIFY(ask({"--at", "1,1", "--motion"}, {}, 1).contains("leave out --motion"));
    }
};

QTEST_GUILESS_MAIN(GroundTests)
#include "ground_tests.moc"
