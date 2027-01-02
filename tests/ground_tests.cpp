// Feet that find the ground: the ground operation, set's onSurface and lean, and
// describe --at. The grounds here are planes, waves and steps whose height is known
// at every place, so that what is measured is measured against that.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QTest>
#include <cmath>
#include <csignal>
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
#include "stepfit.h"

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
// The same walker, walking on.
QJsonArray walkOn(int cycles) {
    QJsonArray list;
    for (const QJsonValue &op : walker())
        if (op["op"].toString() == "skin") {
            QJsonObject full = op.toObject();
            full["method"] = "volume";
            list << full;
        } else if (op["op"].toString() != "pose") {
            list << op;
        }
    const auto pose = [&](int frame, double y, double z, double leftY, double leftZ, double leftTurn, double rightY, double rightZ, double rightTurn) {
        const auto bone = [](double up, double on, double turn) { return QJsonObject{{"move", QJsonArray{0, up, on}}, {"turn", QJsonArray{turn, 0, 0}}}; };
        list << QJsonObject{{"op", "pose"}, {"frame", frame}, {"ease", "through"},
                            {"bones", QJsonObject{{"Hips", QJsonObject{{"move", QJsonArray{0, y, z}}}}, {"Step.L", bone(leftY, leftZ, leftTurn)}, {"Step.R", bone(rightY, rightZ, rightTurn)}}}};
    };
    for (int c = 0; c <= cycles; ++c) {
        const int f = 1 + 24 * c;
        pose(f, -0.06, c, 0, c + 0.25, 0, 0, c - 0.25, -20);
        if (c == cycles)
            break;
        pose(f + 6, -0.02, c + 0.25, 0, c + 0.25, 0, 0.1, c + 0.25, -25);
        pose(f + 12, -0.06, c + 0.5, 0, c + 0.25, -20, 0, c + 0.75, 0);
        pose(f + 18, -0.02, c + 0.75, 0.1, c + 0.75, -25, 0, c + 0.75, 0);
    }
    return list + ops(QString("[{'op': 'scene', 'first': 1, 'last': %1, 'fps': 24}]").arg(1 + 24 * cycles));
}
// Up some stairs from z on, over a landing and down again, and how high that is.
double flightAt(double at, double z, double tread, double rise, int count, double landing) {
    const double up = std::floor((at - z) / tread) + 1, down = std::floor((at - z - (count - 1) * tread - landing) / tread) + 1;
    return rise * std::clamp(std::min(up, count - down), 0.0, double(count));
}
QJsonArray flight(double z, double tread, double rise, int count, double landing) {
    QJsonArray list = ops("[{'op': 'collection', 'name': 'Stairs'}]");
    const auto block = [&](double from, double to) {
        const double top = flightAt((from + to) / 2, z, tread, rise, count, landing);
        list << QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", QString("Block %1").arg(list.size())}, {"collection", "Stairs"},
                            {"position", QJsonArray{0, top / 2 - 0.1, (from + to) / 2}}, {"scale", QJsonArray{2, top + 0.2, to - from}}};
    };
    block(-3, z);
    for (int k = 0; k < count - 1; ++k)
        block(z + k * tread, z + (k + 1) * tread);
    const double top = z + (count - 1) * tread;
    block(top, top + landing);
    for (int k = 0; k < count - 1; ++k)
        block(top + landing + k * tread, top + landing + (k + 1) * tread);
    block(top + landing + (count - 1) * tread, top + landing + 30);
    return list;
}
// A way from above, by how far along it is: where, and how many degrees round from +Z.
struct Spot {
    double x = 0, z = 0, turn = 0;
};
using Way = std::function<Spot(double)>;
// Round to the left about a middle beside it, from straight ahead on.
Way roundAbout(double radius) {
    return [=](double along) { return Spot{radius * (1 - std::cos(along / radius)), radius * std::sin(along / radius), qRadiansToDegrees(along / radius)}; };
}
struct Paw {
    QString name;
    double side = 0, ahead = 0, phase = 0;
};
// A walk of a stride a cycle along a way, each foot half the time on the ground. The
// targets are bones along +Z, and so is the body, unless it is upright.
QJsonArray paced(const QVector<Paw> &paws, const QString &body, QVector3D rest, bool upright, double stride, int cycle, int cycles, const Way &way) {
    QJsonArray list;
    const auto keyed = [&](const QString &name, const QVector<std::array<double, 5>> &at, bool up) {
        QJsonArray places, turns;
        for (const auto &[frame, side, height, along, steep] : at) {
            const Spot spot = way(along);
            const double turn = qDegreesToRadians(spot.turn);
            places << QJsonObject{{"frame", frame}, {"value", QJsonArray{spot.x + side * std::cos(turn), height, spot.z - side * std::sin(turn)}}};
            turns << QJsonObject{{"frame", frame}, {"value", up ? QJsonArray{0, spot.turn, 0} : QJsonArray{-90 - steep, 180 + spot.turn, 0}}};
        }
        list << QJsonObject{{"op", "key"}, {"object", name}, {"channel", "position"}, {"ease", "through"}, {"keys", places}}
             << QJsonObject{{"op", "key"}, {"object", name}, {"channel", "rotation"}, {"ease", "through"}, {"keys", turns}};
    };
    const int last = 1 + cycle * cycles;
    for (const Paw &paw : paws) {
        QVector<std::array<double, 5>> at;
        for (int k = -1; k <= cycles; ++k) {
            const double from = 1 + cycle * (k + paw.phase), along = stride * (k + paw.phase + 0.25) + paw.ahead;
            for (const auto &[frame, height, on] : {std::array<double, 3>{from, 0, 0}, {from + cycle / 2, 0, 0}, {from + cycle * 3 / 4, 0.12 * stride, stride / 2}})
                if (frame >= 1 && frame <= last)
                    at << std::array<double, 5>{frame, paw.side, height, along + on, 0};
        }
        keyed(paw.name, at, false);
    }
    QVector<std::array<double, 5>> at;
    for (int k = 0; k <= 4 * cycles; ++k)
        at << std::array<double, 5>{1.0 + cycle * k / 4, double(rest.x()), double(rest.y()), stride * k / 4 + double(rest.z()), 0};
    keyed(body, at, upright);
    return list + ops(QString("[{'op': 'scene', 'first': 1, 'last': %1, 'fps': 24}]").arg(last));
}
// The guide's walker along a way.
QJsonArray walkAlong(const Way &way, int cycles) {
    QJsonArray list;
    for (const QJsonValue &op : walker())
        if (op["op"].toString() != "pose")
            list << op;
    return list + paced({{"Step.L", 0.18, 0.25, 0}, {"Step.R", -0.18, 0.25, 0.5}}, "Hips", {0, 0.74f, 0}, true, 1, 24, cycles, way);
}

// A beast on four legs that trots straight on.
QJsonArray beast(int cycles) {
    QJsonArray list = ops("[{'op': 'skeleton', 'bones': [{'name': 'Back', 'head': [0, 0.5, -0.35], 'tail': [0, 0.5, 0.35]}]},"
                          "{'op': 'add', 'kind': 'cube', 'name': 'Trunk', 'position': [0, 0.61, 0], 'scale': [0.16, 0.16, 0.8], 'parent': 'Back'}]");
    QVector<Paw> paws;
    for (const QString &leg : {QString("FL"), QString("FR"), QString("HL"), QString("HR")}) {
        const double x = leg.endsWith('L') ? 0.1 : -0.1, z = leg.startsWith('F') ? 0.28 : -0.28, bend = leg.startsWith('F') ? -0.07 : 0.07;
        list = list + ops(QString("[{'op': 'skeleton', 'parent': 'Back', 'bones': [{'name': 'Upper.%1', 'head': [%2, 0.48, %3], 'tail': [%2, 0.27, %4]},"
                                  "{'name': 'Lower.%1', 'parent': 'Upper.%1', 'tail': [%2, 0.05, %3]}, {'name': 'Paw.%1', 'parent': 'Lower.%1', 'tail': [%2, 0.02, %5]}]},"
                                  "{'op': 'skeleton', 'bones': [{'name': 'Aim.%1', 'head': [%2, 0, %5], 'tail': [%2, 0, %6]}]},"
                                  "{'op': 'add', 'kind': 'cube', 'name': 'Pad.%1', 'position': [%2, 0.025, %7], 'scale': [0.06, 0.05, 0.1], 'parent': 'Paw.%1'},"
                                  "{'op': 'reach', 'object': 'Paw.%1', 'target': 'Aim.%1', 'turn': true}]")
                              .arg(leg).arg(x).arg(z).arg(z + bend).arg(z + 0.07).arg(z + 0.15).arg(z + 0.02));
        paws << Paw{"Aim." + leg, x, z + 0.07, leg == "FL" || leg == "HR" ? 0.0 : 0.5};
    }
    return list + paced(paws, "Back", {0, 0.47f, -0.35f}, false, 0.6, 16, cycles, [](double along) { return Spot{0, along, 0}; });
}

const QString undo = "[{'op': 'ground', 'objects': ['Step.L', 'Step.R'], 'undo': true}]";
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
        QVector<MergeConflict> conflicts, ungrounded;
        void merge(bool preferTheirs, Scene *scene) {
            MergeOptions options;
            options.preferTheirs = preferTheirs;
            const MergeResult result = mergeScenes(base, SceneState::of(mine.backend), SceneState::of(theirs.backend), options);
            conflicts = result.conflicts, ungrounded = result.ungrounded;
            scene->backend.startWith(result.scene);
        }
        QStringList told(const QString &name) const {
            QStringList fields;
            for (const MergeConflict &one : conflicts)
                if (one.name == name)
                    fields << one.field;
            return fields;
        }
    };
    static void begin(Versions *versions, bool onTheHill = true, const QString &more = {}) {
        Scene scene;
        const QJsonArray grounds = field("Hill", [](double, double z) { return 0.1 * z; }) + field("Bumps", [](double x, double z) { return 0.1 * std::sin(2 * z) + 0.05 * x; });
        QVERIFY2(scene.apply(walker() + grounds), qPrintable(scene.error));
        if (onTheHill)
            QVERIFY2(scene.apply("[" + feet + "'on': ['Hill']" + more + "}]"), qPrintable(scene.error));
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

    static QString words(const Scene &scene) {
        QStringList all;
        for (const QJsonValue &one : scene.last["said"].toArray())
            all << one.toString();
        return all.join("\n");
    }
    static QJsonObject told(const QStringList &arguments) {
        QProcess program;
        program.start(qEnvironmentVariable("OMABLEND"), arguments);
        program.waitForFinished();
        return QJsonDocument::fromJson(program.readAllStandardOutput()).object();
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

    // Feet that go round a bend turn by more than a half turn, and are no wheels for it.
    void aBendOnASlopeIsNoBall() {
        Scene scene;
        QVERIFY2(scene.apply(walkAlong(roundAbout(1.5), 5) + field("Hill", [](double, double z) { return 0.3 * z; }, -4, 6, 20)), qPrintable(scene.error));
        QVERIFY2(scene.apply("[" + feet + "'on': ['Hill'], 'tilt': true}]"), qPrintable(scene.error));
        QVERIFY2(!words(scene, "said").contains("turns over"), qPrintable(words(scene, "said")));
        const QVector3D up = QVector3D(0, 1, -0.3f).normalized();
        for (int frame = 5; frame <= 120; frame += 24) {
            // The sole was level at rest, where its own Z looked down or up.
            const QQuaternion rest = QQuaternion::fromEulerAngles(scene.named("Step.L").rotation), now = QQuaternion::fromEulerAngles(scene.at("Step.L", frame).rotation);
            QVERIFY2(QVector3D::dotProduct((now * rest.inverted()).rotatedVector({0, 1, 0}), up) > 0.999f, qPrintable(QString::number(frame)));
        }
    }

    // A beast goes up a hill along it. Level, its forelegs were folded up until they
    // turned over, and its hind legs had to be longer than they are.
    void aBeastLeansWithTheGround() {
        const QString paws = "[{'op': 'ground', 'objects': ['Aim.FL', 'Aim.FR', 'Aim.HL', 'Aim.HR'], 'on': ['Hill']";
        const auto lean = [](const Scene &scene, int frame) {
            const QQuaternion rest = QQuaternion::fromEulerAngles(scene.named("Back").rotation), now = QQuaternion::fromEulerAngles(scene.at("Back", frame).rotation);
            return qRadiansToDegrees(std::asin(double((now * rest.inverted()).rotatedVector({0, 0, 1}).y())));
        };
        Scene flat, scene, level;
        QVERIFY2(flat.apply(beast(6)), qPrintable(flat.error));
        QVERIFY2(scene.apply(beast(6) + field("Hill", [](double, double z) { return 0.45 * std::max(0.0, z); })), qPrintable(scene.error));
        QVERIFY2(scene.apply(paws + ", 'tilt': true}]"), qPrintable(scene.error));
        QVERIFY2(std::abs(lean(scene, 70) - qRadiansToDegrees(std::atan(0.45))) < 1.5, qPrintable(QString::number(lean(scene, 70))));
        QVERIFY(std::abs(scene.last["grounded"].toArray().last()["tilted"].toDouble() - qRadiansToDegrees(std::atan(0.45))) < 1.5);
        QVERIFY2(!kinds(scene).contains("jerks") && !kinds(scene).contains("slides") && !kinds(scene).contains("hovers"), said(scene));
        for (const char *name : {"Upper.FL", "Upper.FR", "Upper.HL", "Upper.HR"})
            for (int frame = 2; frame <= 97; ++frame) {
                const QQuaternion before = QQuaternion::fromEulerAngles(scene.at(name, frame - 1).rotation), now = QQuaternion::fromEulerAngles(scene.at(name, frame).rotation);
                QVERIFY2(std::abs(QQuaternion::dotProduct(before, now)) > 0.93f, qPrintable(QString("%1 turns over at %2").arg(name).arg(frame)));
            }
        // No more than it may, and not at all on the level.
        QVERIFY(scene.apply(paws + ", 'most': 10}]"));
        QVERIFY2(std::abs(lean(scene, 70) - 10) < 0.5, qPrintable(QString::number(lean(scene, 70))));
        QVERIFY(level.apply(beast(6) + field("Hill", [](double, double) { return 0.5; })) && level.apply(paws + "}]"));
        QVERIFY(trackFor(level.named("Back").tracks, Channel::Rotation)->keys == trackFor(flat.named("Back").tracks, Channel::Rotation)->keys);
        // And undone it is as it was.
        QVERIFY(scene.apply("[{'op': 'ground', 'objects': ['Aim.FL'], 'undo': true}]"));
        for (const char *name : {"Back", "Aim.FL", "Aim.HR"})
            QVERIFY(scene.named(name).tracks == flat.named(name).tracks);
    }

    void theGuidesExample() {
        // The guide's lists as they are printed there: its walker, put on a hill, and a
        // walk made for it.
        QFile file(QFINDTESTDATA("../src/guide/characters.md"));
        QVERIFY(file.open(QFile::ReadOnly));
        const QStringList blocks = QString::fromUtf8(file.readAll()).split("```");
        Scene scene;
        QVERIFY(blocks.size() >= 7 && blocks[1].startsWith("json") && blocks[3].startsWith("json") && blocks[5].startsWith("json"));
        QVERIFY2(scene.apply(ops(blocks[1].mid(4))), qPrintable(scene.error));
        QVERIFY2(scene.apply(ops(blocks[7].mid(4)) + ops("[{'op': 'scene', 'first': 1, 'last': 25, 'fps': 24}]")), qPrintable(scene.error));
        QVERIFY(scene.at("Step.L", 25).position.y() > scene.at("Step.L", 1).position.y() + 0.1f);
        QVERIFY2(kinds(scene).isEmpty(), said(scene));
        Scene goes;
        QVERIFY(goes.apply(ops(blocks[1].mid(4))));
        QVERIFY2(goes.apply(ops(blocks[3].mid(4))), qPrintable(goes.error));
        QVERIFY(goes.apply(QString("[{'op': 'scene', 'last': %1}]").arg(goes.last["walk"].toObject()["frames"][1].toInt())));
        QVERIFY2(kinds(goes).isEmpty(), said(goes));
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

    static QString words(const Scene &scene, const char *what) {
        QStringList all;
        for (const QJsonValue &one : scene.last[QString(what)].toArray())
            all << one.toString();
        return all.join("; ");
    }

    void stepsThatFitTheTreads() {
        const auto height = [](double z) { return flightAt(z, 1.3, 0.6, 0.16, 5, 1.2); };
        const auto op = [](const QString &more) { return "[" + feet + "'on': [{'collection': 'Stairs'}]" + more + "}]"; };
        Scene flat, scene;
        QVERIFY2(flat.apply(walkOn(8)), qPrintable(flat.error));
        QVERIFY2(scene.apply(walkOn(8) + flight(1.3, 0.6, 0.16, 5, 1.2)) && scene.apply(op("")), qPrintable(scene.error));
        // Without it, what would help is named.
        QVERIFY(words(scene, "trouble").contains("over an edge"));
        QVERIFY2(words(scene, "said").contains("give \"stride\": 15"), qPrintable(words(scene, "said")));

        QVERIFY2(scene.apply(op(", 'stride': 25")), qPrintable(scene.error));
        QVERIFY2(!scene.last.contains("trouble"), qPrintable(words(scene, "trouble")));
        // No calf goes into the step behind it either.
        QVERIFY2(kinds(scene).isEmpty(), said(scene));
        const QJsonObject steps = scene.last["steps"][0].toObject();
        QVERIFY(!steps.contains("unfitted") && steps["changed"][0].toDouble() >= -25 && steps["changed"][1].toDouble() <= 25);
        // Every foot that stands stays where it is, on one tread but for a heel or toes that
        // hang over its edge by a little, and no step is more than a quarter off the one there was.
        for (const QString &name : {QString("Step.L"), QString("Step.R")}) {
            double before = 0;
            for (int stand = 0; stand < 8; ++stand) {
                const int from = (name == "Step.L" ? 1 : 13) + 24 * stand;
                QVERIFY(strays(scene, name, from, from + 12) < 1e-3);
                const QVector3D at = scene.at(name, from).position;
                const SceneObject worn = shownScene(scene.backend.storedObjects(), from + 3)[scene.row("Walker")];
                int sole = 0;
                for (const QVector3D &p : evaluatedMesh(worn).vertices) {
                    const QVector3D q = objectTransform(worn).map(p);
                    if ((q.x() > 0) != (name == "Step.L") || std::abs(q.y() - at.y()) > 0.02f)
                        continue;
                    ++sole;
                    // A few millimetres are nothing.
                    const double off = std::min(std::abs(height(double(q.z()) - 0.003) - double(at.y())), std::abs(height(double(q.z()) + 0.003) - double(at.y())));
                    const bool hangs = height(double(q.z())) < double(at.y()) && std::max(height(double(q.z()) - 0.15), height(double(q.z()) + 0.15)) - double(at.y()) < 2e-3
                        && std::min(std::abs(height(double(q.z()) - 0.15) - double(at.y())), std::abs(height(double(q.z()) + 0.15) - double(at.y()))) < 2e-3;
                    QVERIFY2(off < 2e-3 || hangs, qPrintable(QString("%1 from %2: at %3, and a point at %4").arg(name).arg(from).arg(at.y()).arg(q.z())));
                }
                QVERIFY(sole > 8);
                QVERIFY(stand == 0 || (double(at.z()) - before > 0.74 && double(at.z()) - before < 1.26));
                before = double(at.z());
            }
        }
        // It began and ended in one pose, and does so still, where it says.
        const int last = 193;
        const QVector3D went = scene.at("Hips", last).position - scene.at("Hips", 1).position;
        QVERIFY(std::abs(went.z() - 8 - float(steps["moved"].toDouble())) < 1e-3f && std::abs(went.z() - 8) > 0.1f);
        QVERIFY(std::abs(scene.at("Hips", last).position.z() - float(steps["ends"][2].toDouble())) < 1e-3f);
        for (const char *name : {"Step.L", "Step.R"}) {
            QVERIFY((scene.at(name, last).position - scene.at(name, 1).position - went).length() < 2e-3f);
            QVERIFY((scene.at(name, last).rotation - scene.at(name, 1).rotation).length() < 0.1f);
        }
        QVERIFY(words(scene, "said").contains("farther along its way"));

        // Again with others begins from the level walk, and so does undoing it.
        Scene other;
        QVERIFY(other.apply(walkOn(8) + flight(1.3, 0.6, 0.16, 5, 1.2)) && other.apply(op(", 'stride': 40")));
        QVERIFY(scene.apply(op(", 'stride': 40")));
        for (const char *name : {"Step.L", "Step.R", "Hips"})
            QVERIFY(scene.named(name).tracks == other.named(name).tracks);
        QVERIFY(scene.apply(undo));
        for (const char *name : {"Step.L", "Step.R", "Hips"})
            QVERIFY(scene.named(name).tracks == flat.named(name).tracks);
    }

    // Up stairs that wind round a post, over themselves at the end: each foot is on one
    // tread, as far from the post as it was, and points along the way there.
    void stepsRoundAWindingStair() {
        const double radius = 2.2;
        // It walks round the post at the origin from +Z on, over to +X.
        const Way way = [=](double along) { const double turn = (along - 0.3) / radius; return Spot{radius * std::sin(turn), radius * std::cos(turn), qRadiansToDegrees(turn) + 90}; };
        Scene scene;
        QVERIFY2(scene.apply(walkAlong(way, 16) + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Stairs', 'modifiers': [{'type': 'recipe', 'recipe': 'builtin:spiral_stairs',"
            "'inputs': {'steps': 32, 'rise': 0.15, 'radius': 3.2, 'degrees': 15.5, 'rail': 0}}]}]")), qPrintable(scene.error));
        QVERIFY2(scene.apply("[" + feet + "'on': ['Stairs'], 'stride': 30}]"), qPrintable(scene.error));
        const QJsonArray unfitted = scene.last["steps"][0]["unfitted"].toArray();
        QVERIFY2(unfitted.isEmpty() || unfitted.last().toInt() < 14, qPrintable(words(scene, "trouble")));
        for (const QString &name : {QString("Step.L"), QString("Step.R")}) {
            double before = 0;
            for (int stand = 1; stand < 16; ++stand) {
                const int from = (name == "Step.L" ? 1 : 13) + 24 * stand;
                QVERIFY(strays(scene, name, from, from + 12) < 2e-3);
                const QVector3D at = scene.at(name, from + 4).position;
                const double turn = qRadiansToDegrees(std::atan2(double(at.x()), double(at.z()))), out = std::hypot(double(at.x()), double(at.z()));
                // The last go farther round than the walk did, where its way is a guess.
                QVERIFY2(std::abs(out - radius - (name == "Step.L" ? -0.18 : 0.18)) < 0.1, qPrintable(QString("%1 at %2: %3 from the post").arg(name).arg(from).arg(out)));
                const QVector3D ahead = QQuaternion::fromEulerAngles(scene.at(name, from + 4).rotation).rotatedVector({0, 1, 0});
                const double off = std::remainder(qRadiansToDegrees(std::atan2(double(ahead.x()), double(ahead.z()))) - turn - 90, 360);
                QVERIFY2(std::abs(off) < 4, qPrintable(QString("%1 at %2 is %3 degrees off").arg(name).arg(from).arg(off)));
                // Higher each time, by one tread or so, also where there is another turn overhead.
                const double rise = double(at.y()) - before;
                QVERIFY2(stand == 1 || (rise > 0.05 && rise < 0.5), qPrintable(QString("%1 at %2 goes up %3").arg(name).arg(from).arg(rise)));
                const double tread = double(at.y()) / 0.15;
                QVERIFY2(std::abs(tread - std::round(tread)) < 0.03, qPrintable(QString("%1 at %2 is at %3").arg(name).arg(from).arg(at.y())));
                before = double(at.y());
            }
        }
        QVERIFY2(!kinds(scene).contains("jumps") && !kinds(scene).contains("slides"), said(scene));
    }

    // The walk operation makes what was keyed by hand above, for any number of feet.
    void aWalkIsMade() {
        const auto unkeyed = [](const QJsonArray &list) {
            QJsonArray still;
            for (const QJsonValue &op : list)
                if (op["op"].toString() != "pose" && op["op"].toString() != "key")
                    still << op;
            return still + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Yard', 'position': [0, -0.5, 0], 'scale': [30, 1, 30]}]");
        };
        struct Case {
            QJsonArray figure;
            QString body, gait;
            QStringList feet;
        };
        const QStringList paws{"Aim.FL", "Aim.FR", "Aim.HL", "Aim.HR"};
        for (const Case &one : {Case{unkeyed(walker()), "Hips", "walk", {"Step.L", "Step.R"}}, Case{unkeyed(beast(1)), "Back", "walk", paws}, Case{unkeyed(beast(1)), "Back", "trot", paws}}) {
            Scene scene;
            QVERIFY2(scene.apply(one.figure), qPrintable(scene.error));
            Scene rest;
            QVERIFY(rest.apply(one.figure));
            QVERIFY2(scene.apply(QString("[{'op': 'walk', 'object': '%1', 'gait': '%2', 'points': [[0, 3], [2, 5]]}]").arg(one.body, one.gait)), qPrintable(scene.error));
            const QJsonObject walk = scene.last["walk"].toObject();
            QCOMPARE(walk["feet"].toArray().size(), one.feet.size());
            const int last = walk["frames"][1].toInt();
            QVERIFY(last > scene.backend.timing().last && words(scene, "said").contains(QString("\"last\": %1").arg(last)));
            QVERIFY(scene.apply(QString("[{'op': 'scene', 'first': 1, 'last': %1}]").arg(last)));
            for (const char *bad : {"slides", "jerks", "short", "hovers"})
                QVERIFY2(!kinds(scene).contains(bad), said(scene));
            // It sets off as it stands, and comes to stand the same way, turned.
            const QQuaternion turn = QQuaternion::fromEulerAngles(scene.at(one.body, last).rotation) * QQuaternion::fromEulerAngles(rest.at(one.body, 1).rotation).inverted();
            const QVector3D ahead = turn.rotatedVector({0, 0, 1});
            QVERIFY(ahead.x() > 0.6f && ahead.z() > 0.3f);
            for (const QString &foot : one.feet) {
                QVERIFY((scene.at(foot, 1).position - rest.at(foot, 1).position).length() < 1e-4f);
                const QVector3D off = turn.rotatedVector(rest.at(foot, 1).position - rest.at(one.body, 1).position), is = scene.at(foot, last).position - scene.at(one.body, last).position;
                QVERIFY2(std::hypot(is.x() - off.x(), is.z() - off.z()) < 0.01, qPrintable(foot));
            }
            // At any time enough of them stand, and over the whole walk each has gone.
            size_t fewest = 9;
            for (int frame = 2; frame <= last; ++frame) {
                size_t stand = 0;
                for (const QString &foot : one.feet)
                    stand += (scene.at(foot, frame).position - scene.at(foot, frame - 1).position).length() < 1e-4f;
                fewest = std::min(fewest, stand);
            }
            QCOMPARE(fewest, size_t(one.feet.size() == 2 ? 1 : 2));
            // Another begins where that ended, and what came before is kept.
            const QVector<Track> had = scene.named(one.feet[0]).tracks;
            const Pose stood = scene.at(one.feet[0], last);
            QVERIFY2(scene.apply(QString("[{'op': 'walk', 'object': '%1', 'points': [[4, 5]], 'frame': %2}]").arg(one.body).arg(last)), qPrintable(scene.error));
            QVERIFY((scene.at(one.feet[0], last).position - stood.position).length() < 0.02f && (scene.at(one.feet[0], last).rotation - stood.rotation).length() < 1);
            QVERIFY(scene.named(one.feet[0]).tracks[0].keys.first().value == had[0].keys.first().value && scene.named(one.feet[0]).tracks[0].keys.size() > had[0].keys.size());
        }

        // As fast, and with steps as long, as asked for.
        Scene scene;
        QVERIFY(scene.apply(unkeyed(walker()) + ops("[{'op': 'walk', 'object': 'Hips', 'points': [[0, 6]], 'speed': 0.9, 'stride': 0.8}]")));
        QCOMPARE(scene.last["walk"].toObject()["stride"].toDouble(), 0.8);
        QVERIFY(std::abs(scene.last["walk"].toObject()["speed"].toDouble() - 0.9) < 1e-3);
        const QVector3D went = scene.at("Hips", 90).position - scene.at("Hips", 66).position;
        QVERIFY2(std::abs(went.z() - 0.9f) < 0.02f, qPrintable(QString::number(went.z())));

        // Twice round a ring, without spinning back where the circle closes.
        QVERIFY(scene.apply("[{'op': 'curve', 'name': 'Ring', 'points': [[0, 0, 0], [3, 0, 3], [0, 0, 6], [-3, 0, 3]], 'closed': true, 'radius': 0.01}, {'op': 'walk', 'object': 'Hips', 'path': 'Ring'}]"));
        const int round = scene.last["walk"].toObject()["frames"][1].toInt();
        QVERIFY2(scene.apply(QString("[{'op': 'walk', 'object': 'Hips', 'path': 'Ring', 'frame': %1}, {'op': 'scene', 'last': %2}]").arg(round).arg(2 * round)), qPrintable(scene.error));
        for (int frame = 2; frame < 2 * round - 1; ++frame)
            QVERIFY2(std::abs(scene.at("Hips", frame).rotation.y() - scene.at("Hips", frame - 1).rotation.y()) < 20, qPrintable(QString::number(frame)));
        QVERIFY(std::abs(std::abs(scene.at("Hips", 2 * round - 1).rotation.y() - scene.at("Hips", 1).rotation.y()) - 720) < 30);

        // What it can't do, it says, and nothing is changed.
        const auto refused = [&](const QString &op, const char *why) {
            Scene other;
            const bool made = other.apply(unkeyed(walker())) && other.apply(op);
            if (made || !other.error.contains(why))
                qWarning() << other.error;
            return !made && other.error.contains(why);
        };
        QVERIFY(refused("[{'op': 'walk', 'object': 'Hips'}]", "points"));
        // Each is told at once, and not after every step of it.
        QVERIFY(refused("[{'op': 'walk', 'object': 'Hips', 'points': [[0, 100000]]}]", "the last there is"));
        QVERIFY(refused("[{'op': 'walk', 'object': 'Hips', 'points': [[0, 3]], 'speed': 0.0001}]", "the last there is"));
        {
            Scene lying;
            QVERIFY2(lying.apply("[{'op': 'skeleton', 'mirror': true, 'bones': [{'name': 'Hips', 'head': [0, 0.2, 0], 'tail': [0, 0.2, -0.5]}, {'name': 'Thigh.L', 'parent': 'Hips', 'head': [0.18, 0.2, 0], 'tail': [0.18, 0.2, 0.4]},"
                "{'name': 'Shin.L', 'parent': 'Thigh.L', 'tail': [0.18, 0.2, 0.8]}, {'name': 'Foot.L', 'parent': 'Shin.L', 'tail': [0.18, 0.2, 1]}, {'name': 'Step.L', 'head': [0.18, 0.2, 0.8], 'tail': [0.18, 0.2, 1]}]},"
                "{'op': 'reach', 'object': 'Foot.L', 'target': 'Step.L'}, {'op': 'reach', 'object': 'Foot.R', 'target': 'Step.R'}]"), qPrintable(lying.error));
            QVERIFY(!lying.apply("[{'op': 'walk', 'object': 'Hips', 'points': [[0, 3]]}]"));
            QVERIFY2(lying.error.contains("lie flat"), qPrintable(lying.error));
        }
        QVERIFY(refused("[{'op': 'walk', 'object': 'Hips', 'points': [[0, 2]], 'gait': 'hop'}]", "trot"));
        QVERIFY(refused("[{'op': 'walk', 'object': 'Yard', 'points': [[0, 2]]}]", "reaches for"));
        QVERIFY(refused("[{'op': 'set', 'object': 'Step.L', 'parent': 'Hips'}, {'op': 'walk', 'object': 'Hips', 'points': [[0, 2]]}]", "Step.L"));
    }

    // Steps as long as two treads are deep, so that one foot after the other takes the
    // next, on stairs where the walk of every day would land on edges.
    void aWalkMadeForStairs() {
        QJsonArray figure;
        for (const QJsonValue &op : walker())
            if (op["op"].toString() != "pose")
                figure << op;
        Scene scene;
        QVERIFY2(scene.apply(figure + flight(1.3, 0.45, 0.12, 6, 1.35) + ops("[{'op': 'walk', 'object': 'Hips', 'points': [[0, 7.5]], 'stride': 0.9}]")), qPrintable(scene.error));
        const int last = scene.last["walk"].toObject()["frames"][1].toInt();
        QVERIFY(scene.apply(QString("[{'op': 'scene', 'first': 1, 'last': %1}]").arg(last)));
        QVERIFY2(scene.apply("[" + feet + "'on': [{'collection': 'Stairs'}], 'stride': 25}]"), qPrintable(scene.error));
        QVERIFY2(!scene.last["steps"][0].toObject().contains("unfitted") && !words(scene, "trouble").contains("edge"), qPrintable(words(scene, "trouble")));
        for (const char *bad : {"slides", "jerks", "short"})
            QVERIFY2(!kinds(scene).contains(bad), said(scene));
        // Each tread is stepped on, by one foot after the other.
        QSet<int> heights;
        for (const char *foot : {"Step.L", "Step.R"})
            for (int frame = 2; frame <= last; ++frame)
                if (const QVector3D at = scene.at(foot, frame).position; (at - scene.at(foot, frame - 1).position).length() < 1e-4f)
                    heights << qRound(at.y() / 0.12);
        QCOMPARE(heights.size(), 7);
    }

    void stepsThatNeedNoFitting() {
        const QJsonArray hill = field("Hill", [](double x, double z) { return 0.2 * z + 0.03 * x; }, -2, 6, 80);
        Scene as, fitted;
        QVERIFY(as.apply(walkOn(2) + hill) && fitted.apply(walkOn(2) + hill));
        QVERIFY(as.apply("[" + feet + "'on': ['Hill']}]") && fitted.apply("[" + feet + "'on': ['Hill'], 'stride': 50}]"));
        for (const char *name : {"Step.L", "Step.R", "Hips"})
            for (int frame = 1; frame <= 49; ++frame)
                QVERIFY((as.at(name, frame).position - fitted.at(name, frame).position).length() < 1e-4f);
        QVERIFY(!as.last.contains("steps") && fitted.last["steps"][0]["moved"].toDouble() == 0);
    }

    // The guide's beast, which faces +X, and the same turned to face +Z: they walk alike, each
    // foot is well over the ground while it goes on, and up the steps nothing is wrong.
    void aBeastWalksWhicheverWayItFaces() {
        QFile file(QFINDTESTDATA("../src/guide/characters.md"));
        QVERIFY(file.open(QFile::ReadOnly));
        QJsonArray beast;
        for (const QString &block : QString::fromUtf8(file.readAll()).split("```json").sliced(1))
            if (const QJsonArray list = QJsonDocument::fromJson(block.section("```", 0, 0).toUtf8()).array(); block.contains("Thigh.HL"))
                beast = list;
        QVERIFY(beast.size() > 8);
        const auto turned = [](const QJsonValue &at) { return QJsonArray{at[2].toDouble() * -1, at[1], at[0]}; };
        QJsonArray other, level;
        for (const QJsonValue &one : std::as_const(beast)) {
            QJsonObject op = one.toObject();
            if (op["op"] == "ground" || op["op"] == "add")
                continue;
            level << op;
            if (op["op"] == "skeleton") {
                QJsonArray bones;
                for (const QJsonValue &each : op["bones"].toArray()) {
                    QJsonObject bone = each.toObject();
                    for (const char *end : {"head", "tail"})
                        if (bone.contains(QLatin1String(end)))
                            bone[QLatin1String(end)] = turned(bone[QLatin1String(end)]);
                    bones << bone;
                }
                op["bones"] = bones;
            } else if (op["op"] == "walk") {
                op["points"] = QJsonArray{QJsonArray{0, op["points"][0][0]}};
            }
            other << op;
        }
        Scene one, two, stairs;
        QVERIFY2(one.apply(level), qPrintable(one.error));
        QVERIFY2(two.apply(other), qPrintable(two.error));
        const int last = one.backend.timing().last;
        for (const char *name : {"Body", "Step.HL", "Step.HR", "Step.FL", "Step.FR"}) {
            QVector3D before;
            for (int frame = 1; frame <= last; ++frame) {
                const QVector3D a = one.at(name, frame).position, b = two.at(name, frame).position;
                QVERIFY2((QVector3D(-a.z(), a.y(), a.x()) - b).length() < 2e-3f, qPrintable(QString("%1 at %2: %3 %4 and %5 %6").arg(name).arg(frame).arg(a.x()).arg(a.z()).arg(b.x()).arg(b.z())));
                if (frame > 1 && name[0] == 'S' && a.y() < 0.01f)
                    QVERIFY2((a - before).length() < 0.03f, qPrintable(QString("%1 drags at %2 by %3").arg(name).arg(frame).arg((a - before).length())));
                before = a;
            }
        }
        QVERIFY2(stairs.apply(beast), qPrintable(stairs.error));
        QVERIFY2(!stairs.last.contains("trouble"), qPrintable(words(stairs, "trouble")));
        // It begins as it stands at rest, and a foot is where it stands until it is clear of the ground.
        Scene still;
        QVERIFY2(still.apply(QJsonArray{beast.first()}), qPrintable(still.error));
        for (const char *name : {"Body", "Shin.HL", "Shin.FR"})
            QVERIFY2((stairs.at(name, 1).position - still.at(name, 1).position).length() < 1e-4f, name);
        for (const char *name : {"Step.HL", "Step.HR", "Step.FL", "Step.FR"})
            for (int frame = 2; frame <= last; ++frame) {
                const QVector3D a = stairs.at(name, frame - 1).position, b = stairs.at(name, frame).position;
                const auto over = [](const QVector3D &p) { return p.y() - (p.x() < 1.4f ? 0 : p.x() < 1.9f ? 0.12f : p.x() < 2.4f ? 0.24f : 0.36f); };
                QVERIFY2(std::min(over(a), over(b)) > 0.01f || QVector2D(a.x() - b.x(), a.z() - b.z()).length() < 0.002f, qPrintable(QString("%1 at %2").arg(name).arg(frame)));
            }
        // With a skin on it no leg goes into another or a step, no knee pinches and nothing jumps.
        QJsonArray all = ops(R"([{'op': 'blend', 'name': 'Beast', 'detail': 0.03, 'parts': [
            {'points': [[0, 1.07, 0], [0.45, 1.06, 0], [0.92, 1.09, 0]], 'radius': [0.2, 0.205, 0.21]},
            {'from': [1, 1.15, 0], 'to': [1.28, 1.45, 0], 'radius': [0.15, 0.1], 'soft': 0.1},
            {'from': [0, 0.05, 0.2], 'to': [0, 0.95, 0.2], 'radius': 0.06, 'mirror': 'z', 'soft': 0.03},
            {'from': [0.9, 0.05, 0.2], 'to': [0.9, 0.95, 0.2], 'radius': 0.06, 'mirror': 'z', 'soft': 0.03},
            {'box': [0.2, 0.08, 0.14], 'at': [0.02, 0.04, 0.2], 'round': 0.02, 'mirror': 'z', 'soft': 0.03},
            {'box': [0.2, 0.08, 0.14], 'at': [0.92, 0.04, 0.2], 'round': 0.02, 'mirror': 'z', 'soft': 0.03}]}])");
        for (const QJsonValue &one : std::as_const(beast)) {
            all << one;
            if (one["op"] == "skeleton")
                all << QJsonObject{{"op", "skin"}, {"object", "Beast"}, {"root", "Body"}, {"method", "volume"}};
        }
        Scene skinned;
        QVERIFY2(skinned.apply(all), qPrintable(skinned.error));
        QVERIFY2(kinds(skinned).isEmpty(), said(skinned));
        QVERIFY(std::abs(stairs.at("Step.HL", last).position.y() - 0.36f) < 1e-3f && std::abs(stairs.at("Step.FR", last).position.y() - 0.36f) < 1e-3f);
    }

    // Up onto the landing, and down from it, neither calf nor foot goes through an edge as it swings.
    void aLegGoesOverAStep() {
        Scene scene;
        QVERIFY(scene.apply(walkOn(8) + flight(0.9, 0.55, 0.18, 5, 1.3)) && scene.apply("[" + feet + "'on': [{'collection': 'Stairs'}], 'tilt': true, 'stride': 25}]"));
        QVERIFY2(!words(scene, "trouble").contains("The leg of"), qPrintable(words(scene, "said") + "; " + words(scene, "trouble")));
        QVERIFY2(!kinds(scene).contains("into") && !kinds(scene).contains("jumps"), said(scene));
    }

    // Down a steep slope the skin by the ankle goes with the foot as much as with the calf.
    // It is said to be in the ground by as much as what is drawn is, whichever way it bends.
    void aLegOverASlope() {
        for (const QString &method : {QString("volume"), QString("linear")}) {
            for (const bool tilt : {true, false}) {
                Scene scene;
                QVERIFY(scene.apply(walkOn(3) + field("Hill", [](double, double z) { return -0.53 * z; }, -3, 7, 80)
                    + ops("[{'op': 'skin', 'object': 'Walker', 'root': 'Hips', 'method': '" + method + "'}]")));
                QVERIFY(scene.apply("[" + feet + "'on': ['Hill'], 'tilt': " + (tilt ? "true" : "false") + "}]"));
                double deepest = 0;
                for (int frame = 1; frame <= 73; ++frame) {
                    const SceneObject worn = shownScene(scene.backend.storedObjects(), frame)[scene.row("Walker")];
                    for (const QVector3D &p : evaluatedMesh(worn).vertices) {
                        const QVector3D q = objectTransform(worn).map(p);
                        deepest = std::max(deepest, -0.53 * double(q.z()) - double(q.y()));
                    }
                }
                const QString trouble = words(scene, "trouble");
                const auto found = QRegularExpression("The leg of [^;]*by as much as ([0-9.]+)").match(trouble);
                const QByteArray told = QString("%1, tilt %2: %3 deep; %4").arg(method).arg(tilt).arg(deepest).arg(trouble).toUtf8();
                QVERIFY2(found.hasMatch() ? std::abs(found.captured(1).toDouble() - deepest) < 0.004 : deepest < 0.02, told.constData());
            }
        }
    }

    void stepsThatCantBeFitted() {
        Scene shallow, bound, moving, ball;
        QVERIFY(shallow.apply(walkOn(4) + flight(1.3, 0.25, 0.1, 5, 1.2)) && shallow.apply("[" + feet + "'on': [{'collection': 'Stairs'}], 'stride': 25}]"));
        QVERIFY2(words(shallow, "trouble").contains("has no tread to step on") && words(shallow, "trouble").contains("level for about 0.2"), qPrintable(words(shallow, "trouble")));
        QVERIFY(!shallow.last["steps"][0]["unfitted"].toArray().isEmpty());
        QVERIFY(bound.apply(walkOn(8) + flight(1.3, 0.72, 0.14, 5, 1.1)) && bound.apply("[" + feet + "'on': [{'collection': 'Stairs'}], 'stride': 5}]"));
        QVERIFY2(words(bound, "trouble").contains("by more than 5 percent"), qPrintable(words(bound, "trouble")));
        QVERIFY(moving.apply(walkOn(2) + flight(1.3, 0.6, 0.1, 3, 1)
            + ops("[{'op': 'key', 'object': 'Block 3', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 2.2]}, {'frame': 49, 'value': [0.5, 0, 2.2]}]}]")));
        QVERIFY(moving.apply("[" + feet + "'on': [{'collection': 'Stairs'}], 'stride': 25}]"));
        QVERIFY2(words(moving, "trouble").contains("the ground moves"), qPrintable(words(moving, "trouble")));
        QVERIFY(ball.apply(ops("[{'op': 'add', 'kind': 'plane', 'name': 'Land', 'scale': [9, 1, 9]}, {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 0.5, 0]},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0], 'ease': 'linear'}, {'frame': 24, 'value': [3, 0.5, 0]}]}]")));
        QVERIFY(ball.apply("[{'op': 'ground', 'object': 'Ball', 'on': ['Land'], 'stride': 25}]"));
        QVERIFY2(words(ball, "trouble").contains("nothing here takes steps"), qPrintable(words(ball, "trouble")));
    }

    void whatWentAlongIsNamed() {
        Scene scene;
        QVERIFY(scene.apply(walkOn(8) + flight(1.3, 0.6, 0.16, 5, 1.2)
            + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Bag', 'position': [0.6, 0.6, 0]}, {'op': 'add', 'kind': 'cube', 'name': 'Bird', 'position': [0, 3, 0]},"
                  "{'op': 'key', 'object': 'Bag', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0.6, 0.6, 0], 'ease': 'linear'}, {'frame': 193, 'value': [0.6, 0.6, 8]}]},"
                  "{'op': 'key', 'object': 'Bird', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 3, 8], 'ease': 'linear'}, {'frame': 193, 'value': [0, 3, 0]}]}]")));
        QVERIFY(scene.apply("[" + feet + "'on': [{'collection': 'Stairs'}], 'stride': 25}]"));
        const QString trouble = words(scene, "trouble");
        QVERIFY2(trouble.contains("\"Bag\" went along with \"Hips\"") && !trouble.contains("Bird"), qPrintable(trouble));
    }

    void stepsAreChosenTogether() {
        // Places a unit apart where only every 1.2 is good: all of them get longer at once.
        std::vector<StepAsk> asked(12, StepAsk{1, false, false});
        asked[0].fixed = true;
        const auto spaced = [](size_t step, double by) {
            const double at = (double(step) + by) / 1.2;
            return step < 3 || std::abs(at - std::round(at)) < 0.02 ? 0.0 : 1.0;
        };
        const std::vector<double> by = fitSteps(asked, 0.25, 0.01, spaced);
        QCOMPARE(by[0], 0.0);
        for (size_t i = 1; i < by.size(); ++i) {
            QVERIFY(std::abs(by[i] - by[i - 1]) <= 0.25 + 1e-9);
            QCOMPARE(spaced(i, by[i]), 0.0);
        }
        // What it takes to be there is spread over the steps before.
        QVERIFY(std::abs(by[1] - by[0]) > 0.02 && std::abs(by[2] - by[1]) > 0.02);
        // With no way there it is as good as can be, and those that end together stay so.
        QCOMPARE(spaced(5, fitSteps(asked, 0.01, 0.01, spaced)[5]), 1.0);
        asked[11].together = true;
        const std::vector<double> together = fitSteps(asked, 0.25, 0.01, spaced);
        QCOMPARE(together[11], together[10]);

        // Round a bend it goes on along that, and straight on past its end.
        std::vector<QVector3D> places;
        for (int f = 0; f <= 100; ++f)
            places.push_back({float(3 * std::cos(f * M_PI / 200)), 0, float(3 * std::sin(f * M_PI / 200))});
        const StepWay way(places, 0);
        const double half = way.at(50);
        QVERIFY(std::abs((places[50] + way.between(half, half - 1).by(places[50])).length() - 3) < 0.01f);
        // What is beside it stays as far beside it, and turns with it.
        const QVector3D beside = places[50] * 1.1f, there = beside + way.between(half, half + 1).by(beside);
        QVERIFY(std::abs(there.length() - 3.3f) < 0.02f);
        QVERIFY(std::abs(qRadiansToDegrees(std::acos(QVector3D::dotProduct(there.normalized(), beside.normalized()))) - qRadiansToDegrees(1.0 / 3)) < 1);
        QVERIFY(std::abs(way.nearest(places[70] * 1.2f, 60, 2) - way.at(70)) < 0.02);
        QVERIFY(way.between(way.length(), way.length() + 1).by(places[100]).x() < -0.95f);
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
        // With a key of the ground's taken away, it can't be told apart.
        int added = -1;
        for (const Key &key : trackFor(scene.named("Step.R").tracks, Channel::Position)->keys)
            if (key.frame > 13)
                added = key.frame;
        QVERIFY(scene.apply(QString("[{'op': 'unkey', 'object': 'Step.R', 'channel': 'position', 'frame': %1}]").arg(added)));
        QVERIFY(!scene.apply(op.arg("")));
        QVERIFY2(scene.error.contains("\"from\": \"before\""), qPrintable(scene.error));
        QVERIFY2(scene.apply(op.arg(", 'from': 'before'")), qPrintable(scene.error));
        QVERIFY(std::abs(scene.at("Step.R", 7).position.y() - before - 0.1f) < 0.01f);
    }

    void bothDoneAgainOnAnotherSurface() {
        Versions v;
        begin(&v);
        QVERIFY(v.mine.apply("[" + feet + "'on': ['Bumps']}]"));
        QVERIFY(v.theirs.apply("[" + feet + "'on': ['Hill'], 'level': 0.3}]"));
        Scene flat;
        QVERIFY(flat.apply(walker()));
        for (const bool theirs : {false, true}) {
            Scene scene;
            v.merge(theirs, &scene);
            for (const char *name : {"Step.L", "Step.R", "Hips"})
                QCOMPARE(v.told(name), QStringList{"animation"});
            QVERIFY(v.ungrounded.isEmpty());
            QVERIFY(sameWalk(scene, theirs ? v.theirs : v.mine));
            // Done again and undone it is as either of them would be.
            Scene again;
            again.backend.startWith(SceneState::of(scene.backend));
            QVERIFY2(again.apply("[" + feet + "'on': ['Bumps']}]"), qPrintable(again.error));
            QVERIFY(sameWalk(again, v.mine));
            QVERIFY(scene.apply(undo));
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
        QVERIFY(v.mine.apply("[" + feet + "'on': ['Bumps']}]"));
        raise(&v.theirs, "Step.R", 7, 0.1f);
        Scene flat;
        QVERIFY(flat.apply(walker()));
        for (const bool theirs : {false, true}) {
            Scene scene;
            v.merge(theirs, &scene);
            QCOMPARE(v.told("Step.R"), QStringList{"animation"});
            // Only one of them touched the others.
            QVERIFY(v.told("Step.L").isEmpty() && v.told("Hips").isEmpty() && v.ungrounded.isEmpty());
            QVERIFY(scene.named("Step.L").tracks == v.mine.named("Step.L").tracks);
            const SceneObject like = (theirs ? v.theirs : v.mine).named("Step.R");
            QVERIFY(scene.named("Step.R").tracks == like.tracks);
            QVERIFY(scene.named("Step.R").ground == like.ground);
            QVERIFY2(scene.apply(undo), qPrintable(scene.error));
            // Without the ground nothing is left but what was changed by hand.
            for (int frame = 1; frame <= 25; ++frame) {
                const float up = scene.at("Step.R", frame).position.y() - flat.at("Step.R", frame).position.y();
                if (frame == 7)
                    QVERIFY2(std::abs(up - (theirs ? 0.1f : 0)) < 0.001f, qPrintable(QString::number(up)));
                else
                    QVERIFY2(up > -0.04f && up < (theirs ? 0.1f : 0.001f), qPrintable(QString("%1 at %2").arg(up).arg(frame)));
            }
        }
    }

    void undoneInOneAndAKeyChangedInTheOther() {
        Versions v;
        begin(&v);
        QVERIFY(v.mine.apply(undo));
        raise(&v.theirs, "Step.R", 7, 0.1f);
        for (const bool theirs : {false, true}) {
            Scene scene;
            v.merge(theirs, &scene);
            QCOMPARE(v.told("Step.R"), QStringList{"animation"});
            QCOMPARE(scene.named("Step.R").ground.isSet(), theirs);
            QVERIFY(!scene.named("Step.L").ground.isSet());
        }
    }

    void someKeysOfEachForgetTheGround() {
        Versions v;
        begin(&v);
        QVERIFY(v.mine.apply("[" + feet + "'on': ['Hill'], 'level': 0.3}]"));
        QVERIFY(v.theirs.apply("[{'op': 'key', 'object': 'Step.R', 'channel': 'rotation', 'frame': 7, 'value': [0, 20, 0]}]"));
        Scene scene;
        v.merge(false, &scene);
        QVERIFY(v.conflicts.isEmpty());
        QCOMPARE(scene.at("Step.R", 7).rotation, v.theirs.at("Step.R", 7).rotation);
        QCOMPARE(scene.at("Step.R", 7).position, v.mine.at("Step.R", 7).position);
        QCOMPARE(v.ungrounded.size(), 1);
        QCOMPARE(v.ungrounded.first().name, QString("Step.R"));
        QVERIFY(!scene.named("Step.R").ground.isSet());
        QVERIFY(scene.named("Step.L").ground == v.mine.named("Step.L").ground);
        // On the ground once more it would be raised twice, which is said.
        Scene again;
        again.backend.startWith(SceneState::of(scene.backend));
        QVERIFY(again.apply("[" + feet + "'on': ['Hill']}]"));
        QVERIFY(again.last["trouble"].toArray()[0].toString().contains("twice"));
        // Those left are taken off the ground, and that the other isn't is said.
        QVERIFY(scene.apply("[{'op': 'ground', 'object': 'Step.L', 'undo': true}]"));
        QVERIFY2(words(scene).contains("Step.R"), qPrintable(words(scene)));
        // One that nobody else touched comes as it is.
        v.mine.backend.startWith(v.base);
        QVERIFY(v.theirs.apply("[" + feet + "'on': ['Hill'], 'tilt': true}]"));
        v.merge(false, &scene);
        QVERIFY(v.conflicts.isEmpty() && v.ungrounded.isEmpty());
        QVERIFY(sameWalk(scene, v.theirs));
        // Both changed a key of what was on the ground in both: it is so still.
        v.mine.backend.startWith(v.base), v.theirs.backend.startWith(v.base);
        raise(&v.mine, "Step.R", 7, 0.1f);
        QVERIFY(v.theirs.apply("[{'op': 'key', 'object': 'Step.R', 'channel': 'rotation', 'frame': 7, 'value': [0, 20, 0]}]"));
        v.merge(false, &scene);
        QVERIFY(v.ungrounded.isEmpty() && scene.named("Step.R").ground.isSet());
    }

    // Two feet, and two things that may go up and down with them.
    static void company(Scene *scene, const QString &more) {
        QVERIFY2(scene->apply(field("Hill", [](double, double z) { return 0.2 * z; }) + ops(hops({"A", "B", "X", "Y"}))), qPrintable(scene->error));
        QVERIFY2(scene->apply("[{'op': 'ground', 'objects': ['A', 'B'], 'on': ['Hill']" + more + "}]"), qPrintable(scene->error));
    }
    static QString hops(const QStringList &names) {
        QStringList list;
        for (const QString &name : names)
            list << QString("{'op': 'add', 'kind': 'cube', 'name': '%1', 'position': [%2, 0.1, 0], 'scale': [0.2, 0.2, 0.2]}, {'op': 'key', 'object': '%1', 'channel': 'position', 'keys': ["
                            "{'frame': 1, 'value': [%2, 0.1, 0]}, {'frame': 6, 'value': [%2, 0.1, 0]}, {'frame': 10, 'value': [%2, 0.4, 1]}, {'frame': 14, 'value': [%2, 0.1, 2]}, {'frame': 20, 'value': [%2, 0.1, 2]}]}")
                        .arg(name).arg(0.5 * double(list.size()));
        return "[" + list.join(", ") + ", {'op': 'scene', 'first': 1, 'last': 20}]";
    }

    // The eases of the level walk are what comes back, their numbers and all, though the
    // ground needed keys of its own between them.
    void aWalkWithCurvesOfItsOwn() {
        QString walk = hops({"A", "B", "X"});
        walk.replace("0.4, 1]}", "0.4, 1], 'ease': [0.2, 0.7, 0.3, 1.2]}").replace("'frame': 6, 'value'", "'ease': [0.6, 0, 0.9, 0.5], 'frame': 6, 'value'");
        const Height hill = [](double x, double z) { return 0.2 * z + 0.1 * std::sin(3 * z + x); };
        const QString again = "[{'op': 'ground', 'objects': ['A', 'B'], 'on': ['Hill'], 'body': ['X']}]", undo = "[{'op': 'ground', 'object': 'A', 'undo': true}]";
        Scene flat, scene;
        QVERIFY2(flat.apply(walk), qPrintable(flat.error));
        QVERIFY2(scene.apply(field("Hill", hill)) && scene.apply(walk) && scene.apply(again), qPrintable(scene.error));
        QCOMPARE(trackFor(flat.named("A").tracks, Channel::Position)->keys[1].ease, Ease(0.6f, 0, 0.9f, 0.5f));
        QVERIFY(scene.keyCount("A") > flat.keyCount("A"));
        for (const char *name : {"A", "B"})
            for (int frame : {1, 6, 14, 20})
                QVERIFY2(std::abs(scene.over(name, frame, hill)) < 0.02, qPrintable(QString("%1 at %2: %3").arg(name).arg(frame).arg(scene.over(name, frame, hill))));
        const QStringList names{"A", "B", "X"};
        QVector<QVector<Track>> once;
        for (const QString &name : names)
            once << scene.named(name).tracks;
        // From a file too, as that has the curves in what is remembered as well.
        QTemporaryDir folder;
        QVERIFY(scene.backend.saveAs(folder.filePath("s.omablend")));
        Scene read;
        QVERIFY2(read.backend.open(folder.filePath("s.omablend")), qPrintable(read.backend.error()));
        for (Scene *one : {&scene, &read}) {
            QVERIFY2(one->apply(again), qPrintable(one->error));
            for (int i = 0; i < names.size(); ++i)
                QVERIFY2(one->named(names[i]).tracks == once[i], qPrintable(names[i]));
            QVERIFY2(one->apply(undo), qPrintable(one->error));
            for (const QString &name : names)
                QVERIFY2(one->named(name).tracks == flat.named(name).tracks, qPrintable(name));
        }
    }

    // An ease pulled at in the window is a change by hand, and only once it is let go.
    void aCurvePulledAtInTheWindow() {
        const QString again = "[{'op': 'ground', 'object': 'A', 'on': ['Hill']}]", undo = "[{'op': 'ground', 'object': 'A', 'undo': true}]";
        Scene flat, scene;
        QVERIFY(flat.apply(hops({"A"})));
        QVERIFY2(scene.apply(field("Hill", [](double, double z) { return 0.2 * z; })) && scene.apply(hops({"A"})) && scene.apply(again), qPrintable(scene.error));
        const SceneObject once = scene.named("A");
        const auto easeAt10 = [&] {
            for (const Key &key : trackFor(scene.named("A").tracks, Channel::Position)->keys)
                if (key.frame == 10)
                    return key.ease;
            return Ease(Ease::Constant);
        };
        QVERIFY(easeAt10() != Ease::Constant);
        scene.backend.select(once.id);
        scene.backend.previewKeyEase({10}, "[0.2, 0.7, 0.3, 1]");
        QVERIFY(scene.named("A").ground == once.ground);
        scene.backend.cancelKeyEase();
        QVERIFY(scene.named("A").tracks == once.tracks && scene.named("A").ground == once.ground);
        scene.backend.previewKeyEase({10}, "[0.9, 0, 1, 0.1]");
        scene.backend.previewKeyEase({10}, "[0.2, 0.7, 0.3, 1]");
        scene.backend.commitKeyEase();
        const Ease pulled(0.2f, 0.7f, 0.3f, 1);
        QVERIFY(easeAt10() == pulled);
        QVERIFY(scene.named("A").ground == once.ground);
        // The one ease is kept, over the whole of the move as it was on level ground.
        QVERIFY2(scene.apply(undo), qPrintable(scene.error));
        QVector<Track> wanted = flat.named("A").tracks;
        QVERIFY(setEase(&wanted, 10, pulled));
        QVERIFY(scene.named("A").tracks == wanted);
        QVERIFY(!scene.named("A").ground.isSet());
    }

    void whatWentTogetherStaysTogether() {
        Scene flat;
        QVERIFY(flat.apply(hops({"A", "B", "X", "Y"})));
        const auto isFlat = [&](const Scene &scene, const QString &name) { return !scene.named(name).ground.isSet() && scene.named(name).tracks == flat.named(name).tracks; };
        {
            Scene scene;
            company(&scene, ", 'body': ['X']");
            QVERIFY(scene.named("X").ground.isSet() && !isFlat(scene, "X"));
            QVERIFY(scene.apply("[{'op': 'ground', 'objects': ['A', 'B'], 'undo': true}]"));
            for (const char *name : {"A", "B", "X", "Y"})
                QVERIFY2(isFlat(scene, name), name);
        }
        {
            // Again with another body, of one of the feet, after a file.
            QTemporaryDir folder;
            Scene first, scene, like;
            company(&first, ", 'body': ['X']");
            QVERIFY(first.backend.saveAs(folder.filePath("s.omablend")));
            QVERIFY(scene.backend.open(folder.filePath("s.omablend")));
            QVERIFY(scene.named("A").ground == first.named("A").ground && scene.named("X").ground == first.named("X").ground);
            QVERIFY2(scene.apply("[{'op': 'ground', 'objects': ['A'], 'on': ['Hill'], 'body': ['Y']}]"), qPrintable(scene.error));
            QVERIFY(isFlat(scene, "X"));
            QVERIFY(words(scene).contains("\"B\"") && words(scene).contains("\"X\""));
            company(&like, ", 'body': ['Y']");
            for (const char *name : {"A", "B", "Y"})
                QVERIFY2(scene.named(name).tracks == like.named(name).tracks, name);
            // And without naming it, it is the last one.
            QVERIFY(scene.apply("[{'op': 'ground', 'objects': ['A', 'B'], 'on': ['Hill']}]"));
            QVERIFY(scene.named("Y").tracks == like.named("Y").tracks && scene.named("Y").ground.isSet());
        }
        {
            // One of them is gone.
            Scene scene;
            company(&scene, ", 'body': ['X']");
            QVERIFY(scene.apply("[{'op': 'remove', 'object': 'B'}]"));
            QVERIFY2(scene.apply("[{'op': 'ground', 'object': 'A', 'undo': true}]"), qPrintable(scene.error));
            QVERIFY(isFlat(scene, "A") && isFlat(scene, "X"));
            QVERIFY2(words(scene).contains("no more"), qPrintable(words(scene)));
        }
        {
            // What no body is over has nothing to do with the others.
            Scene scene;
            company(&scene, "");
            QVERIFY(scene.apply("[{'op': 'ground', 'object': 'A', 'undo': true}]"));
            QVERIFY(isFlat(scene, "A") && scene.named("B").ground.isSet());
        }
    }

    void eachBodyGoesWithItsOwnFeet() {
        // Two walkers in one go, one of them on a step: the other's hips stay where they are.
        Scene scene, flat;
        QVERIFY(flat.apply(walker()));
        QVERIFY(scene.apply(walker()));
        QStringList names;
        for (const SceneObject &object : scene.backend.storedObjects())
            names << "'" + object.name + "'";
        QVERIFY2(scene.apply("[{'op': 'duplicate', 'objects': [" + names.join(", ") + "], 'offset': [6, 0, 0]}]"), qPrintable(scene.error));
        QVERIFY(scene.apply(ops("[{'op': 'add', 'kind': 'cube', 'name': 'Low', 'position': [0, -0.5, 0], 'scale': [4, 1, 9]}, {'op': 'add', 'kind': 'cube', 'name': 'High', 'position': [6, 0, 0], 'scale': [4, 1, 9]}]")));
        QStringList steps, hips;
        for (const SceneObject &object : scene.backend.storedObjects()) {
            if (object.name.startsWith("Step"))
                steps << "'" + object.name + "'";
            if (object.name.startsWith("Hips") && object.name != "Hips")
                hips << object.name;
        }
        QCOMPARE(steps.size(), 4);
        QCOMPARE(hips.size(), 1);
        QVERIFY2(scene.apply("[{'op': 'ground', 'objects': [" + steps.join(", ") + "], 'on': ['Low', 'High']}]"), qPrintable(scene.error));
        QVERIFY(std::abs(scene.at("Hips", 7).position.y() - flat.at("Hips", 7).position.y()) < 1e-3f);
        QVERIFY(std::abs(scene.at(hips.first(), 7).position.y() - flat.at("Hips", 7).position.y() - 0.5f) < 1e-3f);
    }

    void whatIsHiddenIsNoGround() {
        const QString shelf = "[{'op': 'collection', 'name': 'Land'}, {'op': 'add', 'kind': 'cube', 'name': 'Low', 'position': [0, -0.5, 1], 'scale': [9, 1, 9], 'collection': 'Land'},"
                              " {'op': 'add', 'kind': 'cube', 'name': 'Shelf', 'position': [0, 1, 1], 'scale': [9, 0.2, 9], 'visible': false, 'collection': 'Land'},"
                              " {'op': 'add', 'kind': 'cube', 'name': 'Crate', 'position': [2, 5, 0]}]";
        Scene scene;
        QVERIFY2(scene.apply(shelf) && scene.apply(hops({"A"})), qPrintable(scene.error));
        QVERIFY2(scene.apply("[{'op': 'ground', 'object': 'A', 'on': [{'collection': 'Land'}]}]"), qPrintable(scene.error));
        QVERIFY(std::abs(scene.at("A", 1).position.y() - 0.1f) < 1e-4f);
        QVERIFY(scene.apply("[{'op': 'set', 'object': 'Crate', 'onSurface': {'collection': 'Land'}}]"));
        QVERIFY(std::abs(scene.named("Crate").position.y() - 0.5f) < 1e-4f);
        QTemporaryDir folder;
        QVERIFY(scene.backend.saveAs(folder.filePath("s.omablend")));
        QCOMPARE(told({"describe", folder.filePath("s.omablend"), "--at", "0,0", "--collection", "Land", "--json"})["heights"].toArray()[0].toObject()["height"].toDouble(), 0.0);
        // Named by itself it counts, with a word on it.
        QVERIFY(scene.apply("[{'op': 'ground', 'object': 'A', 'on': ['Shelf']}]"));
        QVERIFY(std::abs(scene.at("A", 1).position.y() - 1.2f) < 1e-4f);
        QVERIFY2(words(scene).contains("hidden"), qPrintable(words(scene)));
        QVERIFY(scene.apply("[{'op': 'set', 'object': 'Crate', 'onSurface': 'Shelf'}]"));
        QVERIFY(std::abs(scene.named("Crate").position.y() - 1.6f) < 1e-4f);
        QVERIFY2(words(scene).contains("hidden"), qPrintable(words(scene)));
        const QJsonObject named = told({"describe", folder.filePath("s.omablend"), "--at", "0,0", "--object", "Shelf", "--json"});
        QVERIFY(std::abs(named["heights"].toArray()[0].toObject()["height"].toDouble() - 1.1) < 1e-5);
        QVERIFY(named["said"].toArray()[0].toString().contains("hidden"));
        // All of it is hidden, as its collection is.
        QVERIFY2(scene.apply("[{'op': 'collection', 'name': 'Land', 'visible': false}]"), qPrintable(scene.error));
        for (const char *op : {"[{'op': 'ground', 'object': 'A', 'on': [{'collection': 'Land'}]}]", "[{'op': 'set', 'object': 'Crate', 'onSurface': {'collection': 'Land'}}]"}) {
            QVERIFY(!scene.apply(op));
            QVERIFY2(scene.error.contains("hidden"), qPrintable(scene.error));
        }
        QVERIFY(scene.backend.saveAs(folder.filePath("s.omablend")));
        QProcess program;
        program.start(qEnvironmentVariable("OMABLEND"), {"describe", folder.filePath("s.omablend"), "--at", "0,0", "--collection", "Land"});
        QVERIFY(program.waitForFinished());
        QCOMPARE(program.exitCode(), 1);
        QVERIFY(program.readAllStandardError().contains("hidden"));
    }

    void aMovingGroundIsAsThatOfEachFrame_data() {
        QTest::addColumn<QString>("more");
        QTest::addColumn<bool>("bends");
        QTest::newRow("turned and moved") << "{'op': 'key', 'object': 'Land', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 40, 'value': [1, 2, -1]}]},"
                                             "{'op': 'key', 'object': 'Land', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 40, 'value': [25, 70, -20]}]}" << false;
        QTest::newRow("sized") << "{'op': 'key', 'object': 'Land', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [1, 1, -1]}, {'frame': 40, 'value': [1.5, 3, -0.7]}]}" << false;
        QTest::newRow("sized with a modifier") << "{'op': 'modifier', 'object': 'Land', 'type': 'solidify', 'thickness': 0.1},"
                                                  "{'op': 'key', 'object': 'Land', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [1, 1, 1]}, {'frame': 40, 'value': [1.5, 3, 0.7]}]}" << true;
        QTest::newRow("cut by what moves") << "{'op': 'add', 'kind': 'cube', 'name': 'Tool', 'position': [0, 0, 0]}, {'op': 'modifier', 'object': 'Post', 'type': 'boolean', 'with': 'Tool'},"
                                              "{'op': 'key', 'object': 'Tool', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 1, 0]}, {'frame': 40, 'value': [2, 1, 0]}]}" << true;
    }
    void aMovingGroundIsAsThatOfEachFrame() {
        QFETCH(QString, more);
        QFETCH(bool, bends);
        Scene scene;
        QVERIFY2(scene.apply(field("Land", [](double x, double z) { return 0.3 * std::sin(2 * x) + 0.2 * std::cos(3 * z); }, -2, 2, 100) + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Post', 'position': [1, 1, 0]}, " + more + ", {'op': 'scene', 'first': 1, 'last': 100}]")),
                 qPrintable(scene.error));
        const QVector<SceneObject> &stored = scene.backend.storedObjects();
        const QVector<int> rows{scene.row("Land"), scene.row("Post")};
        MovingGround ground(stored, rows, {}, 1);
        QVERIFY(ground.moves());
        // Of the other only a corner is kept, and it knows of the rest all the same.
        MovingGround part(stored, rows, {}, 1);
        for (int frame = 1; frame <= 100; ++frame) {
            ground.addFrame(shownPoses(stored, frame));
            part.addFrame(shownPoses(stored, frame), {{-1, 0, -1, 0}, {-0.5, 1, -0.5, 0}});
        }
        for (const int frame : {1, 9, 22, 39, 40, 9}) {
            const Ground still(shownScene(stored, frame), rows);
            const std::shared_ptr<const Ground> here = ground.at(size_t(frame - 1)), near = part.at(size_t(frame - 1));
            for (double x = -1.9137; x < 2; x += 0.1301)
                for (double z = -1.8871; z < 2; z += 0.1703) {
                    const Ground::Spot a = still.at(x, z), b = here->at(x, z);
                    QCOMPARE(b.row, a.row);
                    QCOMPARE(near->at(x, z).row, a.row);
                    QVERIFY(std::abs(near->at(x, z).height - a.height) < 1e-4);
                    QVERIFY2(std::abs(a.height - b.height) < 1e-4, qPrintable(QString("%1 and %2 at %3, %4").arg(a.height).arg(b.height).arg(x).arg(z)));
                    QVERIFY2(!a.found() || (a.normal - b.normal).length() < 0.1f, qPrintable(QString("%1 %2 %3 and %4 %5 %6 at %7, %8, frame %9").arg(a.normal.x()).arg(a.normal.y()).arg(a.normal.z()).arg(b.normal.x()).arg(b.normal.y()).arg(b.normal.z()).arg(x).arg(z).arg(frame)));
                    QVERIFY(here->topOver(float(x), float(x) + 0.1f, float(z), float(z) + 0.1f) >= b.height - 1e-4 || !b.found());
                }
        }
        // Not all that was asked for is kept: once what keeps its shape, and of what doesn't so many frames.
        for (size_t frame = 0; frame < 100; ++frame)
            ground.at(frame);
        const qsizetype one = 20000;
        QVERIFY2(ground.held() < (bends ? 1100000 : 2 * one), qPrintable(QString::number(ground.held())));
    }

    void whatIsStoppedLeavesTheFileAlone() {
        QTemporaryDir folder;
        const QString path = folder.filePath("s.omablend"), list = folder.filePath("ops.json");
        {
            Scene scene;
            const QString big = "[{'op': 'add', 'kind': 'sphere', 'name': 'Hill', 'position': [0, -1, 1], 'scale': [6, 2, 6], 'modifiers': [{'type': 'subdivision', 'levels': 4}]},"
                                " {'op': 'key', 'object': 'Hill', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [6, 2, 6]}, {'frame': 900, 'value': [7, 2.1, 7]}]}]";
            QVERIFY2(scene.apply(big) && scene.apply(hops({"A"})) && scene.apply("[{'op': 'scene', 'last': 900}]"), qPrintable(scene.error));
            QVERIFY(scene.backend.saveAs(path));
            QFile file(list);
            QVERIFY(file.open(QFile::WriteOnly));
            file.write("[{\"op\": \"ground\", \"object\": \"A\", \"on\": [\"Hill\"]}]");
        }
        const auto read = [&] {
            QFile file(path);
            return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray();
        };
        const QByteArray before = read();
        const QStringList inside = QDir(folder.path()).entryList(QDir::Files | QDir::Hidden);
        QProcess program;
        program.start(qEnvironmentVariable("OMABLEND"), {"edit", path, "--ops", list});
        QVERIFY(program.waitForStarted());
        QTest::qWait(700);
        QVERIFY2(program.state() == QProcess::Running, "it was done before it could be stopped");
        QElapsedTimer clock;
        clock.start();
        ::kill(pid_t(program.processId()), SIGINT);
        QVERIFY(program.waitForFinished(5000));
        QVERIFY(clock.elapsed() < 2000);
        QVERIFY(program.exitStatus() == QProcess::CrashExit || program.exitCode() != 0);
        QCOMPARE(read(), before);
        // Nothing is in the way of the next one either.
        QVERIFY(told({"check", path, "--json"})["ok"].toBool());
        for (const QString &one : QDir(folder.path()).entryList(QDir::Files | QDir::Hidden))
            QVERIFY2(inside.contains(one) || one.contains("lock"), qPrintable(one));
    }

    void theMemoryGoesWithTheKeys() {
        Scene flat;
        QVERIFY(flat.apply(hops({"A", "B", "X", "Y"})));
        const QString all = "'objects': ['A', 'B', 'X']";
        // Copies somewhere else, which are a company of their own.
        {
            Scene scene;
            company(&scene, ", 'body': ['X']");
            QVERIFY(scene.apply("[{'op': 'duplicate', " + all + ", 'offset': [0, 0, 1], 'count': 2}]"));
            const QVector<Track> was = scene.named("A").tracks;
            QVERIFY2(scene.apply("[{'op': 'ground', 'object': 'A 3', 'undo': true}]"), qPrintable(scene.error));
            QVERIFY2(!scene.last.contains("said") || !words(scene).contains("otherwise"), qPrintable(words(scene)));
            for (const char *name : {"A", "B", "X"}) {
                const Track *copy = trackFor(scene.named(QString(name) + " 3").tracks, Channel::Position), *one = trackFor(flat.named(name).tracks, Channel::Position);
                QCOMPARE(copy->keys.size(), one->keys.size());
                for (qsizetype i = 0; i < one->keys.size(); ++i)
                    QVERIFY((copy->keys[i].value - one->keys[i].value - QVector3D(0, 0, 2)).length() < 1e-5f);
            }
            QVERIFY(scene.named("A").tracks == was && scene.named("A 2").ground.isSet());
        }
        // The window's own copies.
        {
            Scene scene;
            company(&scene, ", 'body': ['X']");
            scene.backend.selectObjects({scene.named("A").id, scene.named("X").id});
            const QList<int> copies = scene.backend.duplicateSelected(false);
            QCOMPARE(copies.size(), 2);
            const QString name = scene.backend.storedObjects()[scene.backend.rowOf(copies[0])].name;
            QVERIFY2(scene.apply("[{'op': 'ground', 'object': '" + name + "', 'undo': true}]"), qPrintable(scene.error));
            for (int id : copies)
                QVERIFY(!scene.backend.storedObjects()[scene.backend.rowOf(id)].ground.isSet());
            QCOMPARE(scene.keyCount(name), flat.keyCount("A"));
        }
        // Moved in time, and slower.
        for (const char *how : {"'shift': 10", "'from': 1, 'to': 20, 'stretch': 2"}) {
            const QString op = QString("[{'op': 'retime', 'objects': ['A', 'B', 'X', 'Y'], %1}]").arg(how);
            Scene scene, like;
            company(&scene, ", 'body': ['X']");
            QVERIFY(like.apply(hops({"A", "B", "X", "Y"})) && like.apply(op));
            QVERIFY2(scene.apply(op), qPrintable(scene.error));
            QVERIFY(!scene.last.contains("said"));
            QVERIFY2(scene.apply("[{'op': 'ground', 'object': 'A', 'undo': true}]"), qPrintable(scene.error));
            for (const char *name : {"A", "B", "X"})
                QVERIFY2(scene.named(name).tracks == like.named(name).tracks, how);
        }
        {
            Scene scene, like;
            company(&scene, "");
            QVERIFY(like.apply(hops({"A"})));
            for (Scene *one : {&scene, &like}) {
                one->backend.selectObjects({one->named("A").id});
                QVERIFY(one->backend.moveKeys(one->backend.keyFrames(), 3));
            }
            QVERIFY(scene.apply("[{'op': 'ground', 'object': 'A', 'undo': true}]"));
            QVERIFY(scene.named("A").tracks == like.named("A").tracks);
        }
        // Time put in where the ground set a key of its own: there it waits, and the walk of
        // before goes on slowly, so the one is no longer the other on the ground.
        {
            Scene scene;
            company(&scene, "");
            int added = -1;
            for (const Key &key : trackFor(scene.named("A").tracks, Channel::Position)->keys)
                if (!hasKey(flat.named("A").tracks, Channel::Position, key.frame))
                    added = key.frame;
            QVERIFY(added > 0);
            QVERIFY(scene.apply(QString("[{'op': 'retime', 'object': 'A', 'from': %1, 'shift': 5}]").arg(added)));
            QVERIFY(!scene.named("A").ground.isSet() && scene.named("B").ground.isSet());
            QVERIFY2(words(scene).contains("\"A\""), qPrintable(words(scene)));
        }
    }

    // An older Omablend keeps what it doesn't know as it is, whatever it does to the keys.
    void keysChangedByAnOlderProgram() {
        QTemporaryDir folder;
        const QString path = folder.filePath("s.omablend");
        Scene flat;
        QVERIFY(flat.apply(hops({"A"})));
        const auto changed = [&](Scene *read, const std::function<void(QJsonObject *)> &change) {
            Scene scene;
            QVERIFY(scene.apply(field("Hill", [](double, double z) { return 0.2 * z; })) && scene.apply(hops({"A"})) && scene.apply("[{'op': 'ground', 'object': 'A', 'on': ['Hill']}]"));
            QVERIFY(scene.backend.saveAs(path));
            QFile file(path);
            QVERIFY(file.open(QFile::ReadOnly));
            QJsonObject json = QJsonDocument::fromJson(file.readAll()).object();
            file.close();
            QJsonArray objects = json["objects"].toArray();
            for (int i = 0; i < objects.size(); ++i)
                if (QJsonObject one = objects[i].toObject(); one["name"] == "A") {
                    QVERIFY(one["ground"].isObject());
                    change(&one);
                    objects[i] = one;
                }
            json["objects"] = objects;
            QVERIFY(file.open(QFile::WriteOnly));
            file.write(QJsonDocument(json).toJson());
            file.close();
            QVERIFY2(read->backend.open(path), qPrintable(read->backend.error()));
        };
        const auto rekey = [](QJsonObject *one, const std::function<void(QJsonArray *)> &change) {
            QJsonArray tracks = (*one)["tracks"].toArray();
            QJsonObject track = tracks[0].toObject();
            QJsonArray keys = track["keys"].toArray();
            change(&keys);
            track["keys"] = keys, tracks[0] = track, (*one)["tracks"] = tracks;
        };
        const QString take = "[{'op': 'ground', 'object': 'A', 'undo': true}]";
        {
            // One raised by hand is so still without the ground.
            Scene read;
            changed(&read, [&](QJsonObject *one) {
                rekey(one, [](QJsonArray *keys) {
                    QJsonObject first = (*keys)[0].toObject();
                    QJsonArray value = first["value"].toArray();
                    value[1] = value[1].toDouble() + 0.25, first["value"] = value, (*keys)[0] = first;
                });
            });
            QVERIFY2(read.apply(take), qPrintable(read.error));
            QVERIFY(std::abs(read.at("A", 1).position.y() - 0.35f) < 1e-4f && std::abs(read.at("A", 20).position.y() - 0.1f) < 1e-4f);
        }
        {
            Scene read;
            changed(&read, [&](QJsonObject *one) { rekey(one, [](QJsonArray *keys) { keys->removeAt(1); }); });
            QVERIFY(!read.apply(take));
            QVERIFY2(read.error.contains("\"from\": \"before\""), qPrintable(read.error));
        }
        {
            Scene read;
            changed(&read, [&](QJsonObject *one) { one->remove("tracks"); });
            QVERIFY(!read.named("A").ground.isSet());
        }
    }

    void withoutItsKeysThereIsNoMemory() {
        for (const char *op : {"{'op': 'clearAnimation', 'object': 'A'}", "{'op': 'unkey', 'object': 'A', 'channel': 'position'}", "{'op': 'simulate', 'object': 'A', 'still': ['Hill']}",
                               "{'op': 'simulate', 'object': 'A', 'still': ['Hill'], 'from': 10}"}) {
            Scene scene;
            company(&scene, "");
            QVERIFY2(scene.apply(QString("[%1]").arg(op)), qPrintable(scene.error));
            QVERIFY2(!scene.named("A").ground.isSet(), op);
            QVERIFY(scene.named("B").ground.isSet());
            QCOMPARE(words(scene).contains("no longer remembered"), QString(op).contains("from"));
        }
        // By the window.
        Scene scene;
        company(&scene, "");
        scene.backend.selectObjects({scene.named("A").id});
        QVERIFY(scene.backend.deleteKeys(scene.backend.keyFrames()));
        QVERIFY(!scene.named("A").ground.isSet());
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
        for (const char *ease : {"constant", "linear", "smooth", "through", "easeIn", "easeOut", "overshoot", "bounce", "anticipate", "anticipateOvershoot", "elastic"})
            QTest::newRow(ease) << QString("'%1'").arg(ease);
        QTest::newRow("a curve") << "[0.3, 0, 0.1, 1]";
        QTest::newRow("a curve that goes too far") << "[0.4, -0.3, 0.6, 1.3]";
    }
    void keysOfEveryEase() {
        // A box that hops from place to place, standing a while at each.
        QFETCH(QString, ease);
        const Height bumps = [](double x, double z) { return 0.2 * std::sin(1.3 * x) + 0.05 * z; };
        QStringList keys;
        for (const auto &[frame, x, y] : {std::tuple(1, 0.0, 0.25), std::tuple(6, 0.0, 0.25), std::tuple(12, 1.0, 1.25), std::tuple(18, 2.0, 0.25), std::tuple(24, 2.0, 0.25), std::tuple(36, 4.0, 0.25), std::tuple(40, 4.0, 0.25)})
            keys << QString("{'frame': %1, 'value': [%2, %3, 0], 'ease': %4}").arg(frame).arg(x).arg(y).arg(ease);
        Scene scene;
        QVERIFY2(scene.apply(field("Bumps", bumps) + ops("[{'op': 'scene', 'first': 1, 'last': 40}, {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 0.25, 0], 'scale': 0.5},"
            "{'op': 'key', 'object': 'Box', 'channel': 'position', 'keys': [" + keys.join(", ") + "]}, {'op': 'ground', 'object': 'Box', 'on': ['Bumps'], 'tilt': true}]")), qPrintable(scene.error));
        QVERIFY(strays(scene, "Box", 1, 6) < 1e-4);
        QVERIFY(strays(scene, "Box", 18, 24) < 1e-4);
        QVERIFY(strays(scene, "Box", 36, 40) < 1e-4);
        for (int frame = 1; frame <= 40; ++frame) {
            const double over = scene.over("Box", frame, bumps);
            // Some take it below the level ground by themselves, or nearly.
            const double under = ease == "'elastic'" ? -0.4 : ease.contains("vershoot") || ease.contains("anticipate") || ease.contains("-") ? -0.2 : -0.03;
            QVERIFY2(over > under, qPrintable(QString("%1 at %2").arg(over).arg(frame)));
            if (frame <= 6 || (frame >= 18 && frame <= 24) || frame >= 36)
                QVERIFY2(std::abs(over) < 0.02, qPrintable(QString("%1 at %2").arg(over).arg(frame)));
        }
        QVERIFY2(ease != "'constant'" || scene.keyCount("Box") == 7, qPrintable(QString::number(scene.keyCount("Box"))));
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

    // Under a bridge it goes on below, and over it on top, as it began.
    void underABridgeAndOverIt() {
        const auto bridge = [](double from, double to) {
            return ops(QString("[{'op': 'add', 'kind': 'plane', 'name': 'Land', 'scale': [20, 1, 20]}, {'op': 'add', 'kind': 'cube', 'name': 'Bridge', 'position': [0, 2.5, %1], 'scale': [3, 0.2, %2]}]")
                           .arg((from + to) / 2).arg(to - from));
        };
        Scene under, over;
        QVERIFY(under.apply(walkOn(4) + bridge(1.5, 3)) && under.apply("[" + feet + "'on': ['Land', 'Bridge']}]"));
        QVERIFY(over.apply(walkOn(4) + bridge(-2, 8)) && over.apply("[" + feet + "'on': ['Land', 'Bridge']}]"));
        for (const char *name : {"Step.L", "Step.R"})
            for (int frame = 1; frame <= 97; ++frame) {
                QVERIFY2(under.at(name, frame).position.y() < 0.15f, qPrintable(QString("%1 at %2").arg(name).arg(frame)));
                QVERIFY(over.at(name, frame).position.y() > 2.59f);
            }
        QVERIFY2(kinds(under).isEmpty(), said(under));
        // So it is where the bridge is mirrored, or a sheet with no underside.
        for (const char *deck : {"{'op': 'set', 'object': 'Bridge', 'scale': [-3, 0.2, 1.5]}", "{'op': 'remove', 'object': 'Bridge'}, {'op': 'add', 'kind': 'plane', 'name': 'Bridge', 'position': [0, 2.5, 2.25], 'scale': [3, 1, 1.5]}"}) {
            Scene scene;
            QVERIFY2(scene.apply(walkOn(4) + bridge(1.5, 3) + ops("[" + QString(deck) + "]")) && scene.apply("[" + feet + "'on': ['Land', 'Bridge']}]"), qPrintable(scene.error));
            for (const char *name : {"Step.L", "Step.R"})
                for (int frame = 1; frame <= 97; ++frame)
                    QVERIFY2(scene.at(name, frame).position.y() < 0.15f, qPrintable(QString("%1 at %2, %3").arg(name).arg(frame).arg(deck)));
        }
    }

    void floorsOfWhatIsMirroredMovedOrFarUp() {
        Scene scene;
        QVERIFY(scene.apply("[{'op': 'add', 'kind': 'cube', 'name': 'Low', 'scale': [4, 1, 4]}, {'op': 'add', 'kind': 'cube', 'name': 'High', 'position': [0, 3, 0], 'scale': [-2, 1, 2]}, {'op': 'add', 'kind': 'cube', 'name': 'Buried', 'position': [0, -0.1, 0], 'scale': [1, 0.2, 1]},"
            "{'op': 'add', 'kind': 'plane', 'name': 'Sheet', 'position': [0, 6, 0], 'scale': [2, 1, 2]}, {'op': 'add', 'kind': 'plane', 'name': 'Peak', 'position': [0, 3000, 0], 'scale': [4, 1, 5]}]"));
        const QVector<SceneObject> objects = scene.backend.storedObjects();
        QCOMPARE(Ground(objects, {0, 1}).floors(0.1, 0.2, 1.9), (std::vector<double>{3.5, 0.5}));
        QCOMPARE(Ground(objects, {0, 3}).floors(0.1, 0.2, 1.9), (std::vector<double>{6, 0.5}));
        // What is within something solid is no floor.
        QCOMPARE(Ground(objects, {0, 2}).floors(0.1, 0.2, 0.1), std::vector<double>{0.5});
        QCOMPARE(Ground(objects, {4}).floors(0.1, 0.2, 1), std::vector<double>{3000});
        // One that moves is mirrored as it is carried.
        QVERIFY(scene.apply("[{'op': 'key', 'object': 'High', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 3, 0]}, {'frame': 10, 'value': [0, 4, 0]}]}]"));
        MovingGround moving(scene.backend.storedObjects(), {0, 1}, {}, 1);
        moving.addFrame(shownPoses(scene.backend.storedObjects(), 1), {});
        QCOMPARE(moving.at(0)->floors(0.1, 0.2, 1.9), (std::vector<double>{3.5, 0.5}));
    }

    void floorsOverEachOther() {
        Scene scene;
        QVERIFY(scene.apply("[{'op': 'add', 'kind': 'cube', 'name': 'Low', 'position': [0, 0, 0], 'scale': [4, 1, 4]}, {'op': 'add', 'kind': 'cube', 'name': 'High', 'position': [0, 3, 0], 'scale': [2, 1, 2]}]"));
        const Ground ground(scene.backend.storedObjects(), {0, 1});
        QCOMPARE(ground.at(0.1, 0.2).height, 3.5);
        QCOMPARE(ground.at(0.1, 0.2, 2).height, 0.5);
        // What begins in something is on top of it.
        QCOMPARE(ground.at(0.1, 0.2, 3).height, 3.5);
        QCOMPARE(ground.floors(0.1, 0.2, 1.9), (std::vector<double>{3.5, 0.5}));
        QCOMPARE(ground.floors(0.1, 0.2, 2.1), std::vector<double>{3.5});
        QCOMPARE(ground.floors(1.5, 0.2, 2), std::vector<double>{0.5});
        QVERIFY(ground.floors(5, 0, 1).empty());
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
