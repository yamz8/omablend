// What describe --motion says is wrong in an animation. Every fault is made by
// hand with a size that is known, beside a twin that is the same without it, and
// the twin must come out clean. The report is made on a Backend, and the command
// is run through the built binary, as an agent runs it.

#include <QFile>
#include <QJsonArray>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "motionmeasure.h"
#include "motionreport.h"
#include "sceneops.h"

namespace {
QJsonArray ops(const QString &text) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8(), &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("Bad test JSON: %s in %s", qPrintable(error.errorString()), qPrintable(text));
    return document.array();
}

bool apply(Backend &backend, const QJsonArray &list, QString *error) {
    QJsonArray results;
    int failedAt = -1;
    return applyOps(backend, list, &results, error, &failedAt);
}

const QString stage = "{'op': 'scene', 'first': 1, 'last': 48, 'fps': 24}, {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [30, 1, 30]}";
QString cube(const QString &name, const QString &at, const QString &more = {}) {
    return QString(", {'op': 'add', 'kind': 'cube', 'name': '%1', 'position': [%2]%3}").arg(name, at, more);
}
QString ball(const QString &at) { return QString(", {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [%1]}").arg(at); }
QString keys(const QString &name, const QString &channel, const QString &list) {
    return QString(", {'op': 'key', 'object': '%1', 'channel': '%2', 'keys': [%3]}").arg(name, channel, list);
}
QString key(int frame, const QString &value, const QString &ease = "smooth") {
    return QString("{'frame': %1, 'value': [%2], 'ease': '%3'}").arg(frame).arg(value, ease);
}

// A pipe that stands up, a unit to each of its bones, B0 at the bottom.
QJsonArray pipe(int bones, const QString &method) {
    constexpr int round = 12, rings = 8;
    QJsonArray vertices, faces, bottom, top;
    for (int j = 0; j <= rings * bones; ++j)
        for (int i = 0; i < round; ++i)
            vertices << QJsonArray{0.15 * std::cos(2 * M_PI * i / round), double(j) / rings, 0.15 * std::sin(2 * M_PI * i / round)};
    for (int j = 0; j < rings * bones; ++j)
        for (int i = 0; i < round; ++i) {
            const int next = (i + 1) % round;
            faces << QJsonArray{j * round + i, (j + 1) * round + i, (j + 1) * round + next, j * round + next};
        }
    for (int i = 0; i < round; ++i) {
        bottom << i;
        top << rings * bones * round + round - 1 - i;
    }
    faces << bottom << top;
    QJsonArray skeleton;
    for (int b = 0; b < bones; ++b) {
        QJsonObject bone{{"name", QString("B%1").arg(b)}, {"head", QJsonArray{0, b, 0}}, {"tail", QJsonArray{0, b + 1, 0}}};
        if (b)
            bone.insert("parent", QString("B%1").arg(b - 1));
        skeleton << bone;
    }
    return {QJsonObject{{"op", "scene"}, {"first", 1}, {"last", 48}, {"fps", 24}},
            QJsonObject{{"op", "add"}, {"kind", "mesh"}, {"name", "Pipe"}, {"mesh", QJsonObject{{"vertices", vertices}, {"faces", faces}}}},
            QJsonObject{{"op", "skeleton"}, {"bones", skeleton}}, QJsonObject{{"op", "skin"}, {"object", "Pipe"}, {"root", "B0"}, {"method", method}}};
}
QJsonArray operator+(QJsonArray one, const QJsonArray &other) {
    for (const QJsonValue &value : other)
        one << value;
    return one;
}

// The walker of the guide on characters, as agents copy it.
QJsonArray walker() {
    QFile file(QFINDTESTDATA("../src/guide/characters.md"));
    if (!file.open(QFile::ReadOnly))
        qFatal("No guide");
    const QString text = QString::fromUtf8(file.readAll());
    const qsizetype from = text.indexOf("```json") + 7;
    return ops(text.mid(from, text.indexOf("```", from) - from)) + ops("[{'op': 'scene', 'first': 1, 'last': 25, 'fps': 24}]");
}

QStringList kindsIn(const QJsonObject &report) {
    QStringList kinds;
    for (const QJsonValue &fault : report["faults"].toArray())
        kinds << fault["kind"].toString() + (fault["code"].isString() ? ":" + fault["code"].toString() : QString());
    return kinds;
}
const QJsonObject faultIn(const QJsonObject &report, const QString &kind) {
    for (const QJsonValue &fault : report["faults"].toArray())
        if (fault["kind"].toString() == kind)
            return fault.toObject();
    return {};
}
QByteArray said(const QJsonObject &report) { return motionText(report).toUtf8(); }
} // namespace

class MotionCheckTests : public QObject {
    Q_OBJECT

    static QJsonObject reportOf(const QJsonArray &list, MotionOptions options = {}) {
        Backend backend;
        QString error;
        if (!apply(backend, list, &error))
            qFatal("%s", qPrintable(error));
        options.first = backend.timing().first;
        options.last = backend.timing().last;
        options.rules = backend.rules();
        return motionReport(backend.storedObjects(), backend.timing(), options, "test");
    }
    static QJsonObject reportOf(const QString &list) { return reportOf(ops("[" + stage + list + "]")); }

private slots:
    void cleanMotionsAreClean_data() {
        QTest::addColumn<QString>("list");
        QTest::newRow("rolling ball") << ball("0, 0.5, 0") + keys("Ball", "position", key(1, "0, 0.5, 0", "linear") + "," + key(48, "4, 0.5, 0"))
                + keys("Ball", "rotation", key(1, "0, 0, 0", "linear") + "," + key(48, "0, 0, -458.366"));
        QTest::newRow("falls and bounces") << ball("0, 0.5, 0")
                + keys("Ball", "position", key(1, "0, 3, 0", "easeIn") + "," + key(12, "0.5, 0.5, 0", "easeOut") + "," + key(20, "0.9, 1.8, 0", "easeIn") + "," + key(28, "1.3, 0.5, 0"));
        QTest::newRow("a cut") << ball("0, 0.5, 0")
                + keys("Ball", "position", key(1, "0, 0.5, 0", "constant") + "," + key(20, "2, 0.5, 0", "linear") + "," + key(40, "4.8, 0.5, 0"));
        QTest::newRow("comes up against it") << cube("A", "0, 0.5, 0") + cube("B", "3, 0.5, 0")
                + keys("B", "position", key(1, "3, 0.5, 0") + "," + key(24, "1, 0.5, 0") + "," + key(48, "3, 0.5, 0"));
        QTest::newRow("through its keys") << cube("B", "0, 0.5, 0")
                + keys("B", "position", key(1, "0, 0.5, 0", "through") + "," + key(24, "2, 0.5, 0", "through") + "," + key(48, "4, 0.5, 0", "through"));
        QTest::newRow("rides along") << cube("Belt", "0, 0.1, 0", ", 'scale': [4, 0.2, 1]") + cube("Box", "0, 0.7, 0")
                + keys("Belt", "position", key(1, "0, 0.1, 0") + "," + key(48, "3, 0.1, 0")) + keys("Box", "position", key(1, "0, 0.7, 0") + "," + key(48, "3, 0.7, 0"));
        QTest::newRow("comes out of the ground") << cube("Post", "0, 0.5, 0") + keys("Post", "position", key(1, "0, -0.6, 0") + "," + key(40, "0, 0.5, 0"));
        // A puff begins as next to nothing over the chimney of an engine that goes on.
        QTest::newRow("smoke") << cube("Chimney", "0, 0.5, 0", ", 'scale': [0.3, 1, 0.3]") + ", {'op': 'add', 'kind': 'sphere', 'name': 'Puff', 'position': [0.2, 1.03, 0], 'scale': 0.02}"
                + keys("Chimney", "position", key(1, "0, 0.5, 0", "linear") + "," + key(48, "1, 0.5, 0"))
                + keys("Puff", "position", key(1, "0.2, 1.03, 0", "linear") + "," + key(48, "0.8, 3, 0"))
                + keys("Puff", "scale", key(1, "0.02, 0.02, 0.02", "linear") + "," + key(5, "0.7, 0.7, 0.7", "linear") + "," + key(48, "1, 1, 1"));
        QTest::newRow("a wheel on its cart") << cube("Cart", "0, 0.7, 0", ", 'scale': [1, 0.4, 2]")
                + ", {'op': 'add', 'kind': 'cylinder', 'name': 'Wheel', 'position': [0, 0.5, 0.6], 'rotation': [0, 0, 90], 'scale': [1, 1.4, 1], 'parent': 'Cart'}"
                + keys("Cart", "position", key(1, "0, 0.7, 0", "linear") + "," + key(48, "0, 0.7, 3"))
                + keys("Wheel", "rotation", key(1, "0, 0, 90", "linear") + "," + key(48, "343.775, 0, 90"));
    }
    void cleanMotionsAreClean() {
        QFETCH(QString, list);
        const QJsonObject report = reportOf(list);
        QVERIFY2(report["faults"].toArray().isEmpty(), said(report));
        QVERIFY(!report["moves"].toArray().isEmpty());
    }

    void aWheelThatTurnsTooLittleSlides() {
        const QJsonObject report = reportOf(ball("0, 0.5, 0") + keys("Ball", "position", key(1, "0, 0.5, 0", "linear") + "," + key(48, "4, 0.5, 0"))
                                            + keys("Ball", "rotation", key(1, "0, 0, 0", "linear") + "," + key(48, "0, 0, -229.183")));
        QCOMPARE(kindsIn(report), QStringList{"slides:wheel"});
        const QJsonObject fault = faultIn(report, "slides");
        QVERIFY2(std::abs(fault["amount"].toDouble() - 2) < 0.02, said(report));
        QVERIFY(std::abs(fault["wouldRoll"].toDouble() - 458.4) < 4);
    }

    void jumpsAreToldWithTheirSize() {
        const QString before = ball("0, 0.5, 0") + ", {'op': 'set', 'object': 'Ball', 'name': 'Ball'}";
        QJsonObject report = reportOf(before + keys("Ball", "position", key(1, "0, 0.5, 0", "linear") + "," + key(20, "2, 0.5, 0", "linear") + "," + key(21, "2.8, 0.5, 0", "linear") + "," + key(40, "4.8, 0.5, 0")));
        QCOMPARE(kindsIn(report), QStringList{"jumps:place"});
        QCOMPARE(faultIn(report, "jumps")["worst"].toInt(), 21);
        QVERIFY(std::abs(faultIn(report, "jumps")["by"][0].toDouble() - 0.8) < 1e-4);
        QVERIFY(report["cuts"].toArray().isEmpty());
        // Off for one frame, and back.
        report = reportOf(before + keys("Ball", "position", key(1, "0, 2, 0", "linear") + "," + key(20, "2, 2, 0", "linear") + "," + key(21, "2.1, 2.7, 0", "linear") + "," + key(22, "2.2, 2, 0", "linear") + "," + key(40, "4, 2, 0")));
        QCOMPARE(kindsIn(report), QStringList{"jumps:place"});
        QCOMPARE(faultIn(report, "jumps")["back"].toBool(), true);
        // The same step by a key that holds is a cut.
        report = reportOf(before + keys("Ball", "position", key(1, "0, 0.5, 0", "constant") + "," + key(20, "2, 0.5, 0", "linear") + "," + key(40, "4.8, 0.5, 0")));
        QCOMPARE(report["cuts"].toArray().size(), 1);
        QCOMPARE(report["cuts"][0]["frame"].toInt(), 20);
    }

    void smoothKeysOnTheWayAreStops() {
        const QJsonObject report = reportOf(cube("B", "0, 0.5, 0") + keys("B", "position", key(1, "0, 0.5, 0") + "," + key(24, "2, 0.5, 0") + "," + key(48, "4, 0.5, 0")));
        QCOMPARE(kindsIn(report), QStringList{"jerks:stops"});
        QCOMPARE(faultIn(report, "jerks")["worst"].toInt(), 24);
    }

    // Curves that come to rest are stops as smooth is, those that don't aren't,
    // and one that goes too far is seen where it is.
    void curvesAreFollowed() {
        const auto keyed = [](const QString &first, const QString &second, const QString &height = "0.5") {
            return reportOf(cube("B", "0, 0.5, 0") + QString(", {'op': 'key', 'object': 'B', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0], 'ease': %1},"
                            " {'frame': 24, 'value': [2, %3, 0], 'ease': %2}, {'frame': 48, 'value': [4, 0.5, 0]}]}").arg(first, second, height));
        };
        QCOMPARE(kindsIn(keyed("[0.42, 0, 0.58, 1]", "[0.42, 0, 0.58, 1]")), QStringList{"jerks:stops"});
        QCOMPARE(kindsIn(keyed("[0.42, 0, 0.7, 0.7]", "[0.3, 0.3, 0.58, 1]")), QStringList());
        // Down from a height, a tenth of it past the floor.
        const auto fall = [](const QString &ease) {
            return kindsIn(reportOf(cube("B", "0, 2.5, 0") + QString(", {'op': 'key', 'object': 'B', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 2.5, 0], 'ease': %1},"
                                    " {'frame': 30, 'value': [0, 0.5, 0]}]}").arg(ease)));
        };
        QVERIFY(fall("[0.3, 1.8, 0.6, 1]").join(' ').contains("into"));
        QVERIFY(!fall("[0.3, 0, 0.6, 1]").join(' ').contains("into"));
    }

    void tremblingIsTold() {
        QStringList list;
        for (int frame = 1; frame <= 48; ++frame)
            list << key(frame, frame % 2 ? "0.02, 0.5, 0" : "-0.02, 0.5, 0", "linear");
        const QJsonObject report = reportOf(cube("B", "0, 0.5, 0") + keys("B", "position", list.join(",")));
        QCOMPARE(kindsIn(report), QStringList{"jerks:trembles"});
        QVERIFY(std::abs(faultIn(report, "jerks")["amount"].toDouble() - 0.04) < 0.001);
    }

    void howDeepTheyGoIntoEachOther() {
        const auto to = [](const QString &x) {
            return cube("A", "0, 0.5, 0") + cube("B", "3, 0.5, 0") + keys("B", "position", key(1, "3, 0.5, 0") + "," + key(24, x + ", 0.5, 0") + "," + key(48, "3, 0.5, 0"));
        };
        const QJsonObject report = reportOf(to("0.9")), fault = faultIn(report, "into");
        QCOMPARE(kindsIn(report), QStringList{"into:pair"});
        QCOMPARE(fault["object"]["name"].toString(), "B");
        QCOMPARE(fault["with"]["name"].toString(), "A");
        QCOMPARE(fault["worst"].toInt(), 24);
        QVERIFY(std::abs(fault["amount"].toDouble() - 0.1) < 0.002);
        QVERIFY(std::abs(fault["out"][0].toDouble() - 0.1) < 0.002);
        // Mended by what it says.
        QCOMPARE(kindsIn(reportOf(to("1.0"))), QStringList());
    }

    void belowTheFloorAndJustOverIt() {
        const auto at = [](const QString &low) {
            return QString("[{'op': 'scene', 'first': 1, 'last': 48, 'fps': 24}") + cube("B", "0, 0.5, 0")
                + keys("B", "position", key(1, "3, 0.5, 0") + "," + key(24, "1, " + low + ", 0") + "," + key(48, "3, 0.5, 0")) + "]";
        };
        QJsonObject report = reportOf(ops(at("0.38")));
        QCOMPARE(kindsIn(report), QStringList{"into:floor"});
        QVERIFY(std::abs(faultIn(report, "into")["amount"].toDouble() - 0.12) < 0.001);
        QCOMPARE(kindsIn(reportOf(ops(at("0.5")))), QStringList());

        report = reportOf(cube("B", "3, 0.53, 0") + keys("B", "position", key(1, "3, 0.53, 0") + "," + key(48, "0, 0.53, 0")));
        QCOMPARE(kindsIn(report), QStringList{"hovers"});
        QVERIFY(std::abs(faultIn(report, "hovers")["amount"].toDouble() - 0.03) < 0.001);
        // What flies high was never meant to stand.
        QCOMPARE(kindsIn(reportOf(cube("B", "3, 2, 0") + keys("B", "position", key(1, "3, 2, 0") + "," + key(48, "0, 2, 0")))), QStringList());
    }

    void theGuidesWalkerIsCleanAndASlidingFootIsTold() {
        QJsonObject report = reportOf(walker());
        QVERIFY2(report["faults"].toArray().isEmpty(), said(report));
        QVERIFY(said(report).contains("Foot.L [4] of Walker [0] on Floor"));
        // The left foot stands from 1 to 13, and is a tenth farther on at 13.
        const QJsonArray slid = walker() + ops("[{'op': 'pose', 'frame': 13, 'bones': {'Step.L': {'move': [0, 0, 0.35]}}}]");
        report = reportOf(slid);
        const QJsonObject fault = faultIn(report, "slides");
        QVERIFY2(!fault.isEmpty(), said(report));
        QCOMPARE(fault["bone"]["name"].toString(), "Foot.L");
        // Its last two frames there are taken for the start of the next step.
        QVERIFY2(fault["amount"].toDouble() > 0.06 && fault["amount"].toDouble() < 0.11, said(report));
        QVERIFY(fault["mend"].toString().contains("Step.L"));
        QCOMPARE(kindsIn(report).count("slides:foot"), 1);
        // Asked about the other foot alone there is nothing to say.
        Backend backend;
        QString error;
        QVERIFY2(apply(backend, slid, &error), qPrintable(error));
        MotionOptions options;
        options.last = 25;
        for (int row = 0; row < backend.storedObjects().size(); ++row)
            if (backend.storedObjects()[row].name == "Foot.R")
                options.only = {row};
        QVERIFY(motionReport(backend.storedObjects(), backend.timing(), options, "test")["faults"].toArray().isEmpty());
    }

    void aFootGoesAlongWithWhatItStandsOn() {
        const auto on = [](const QString &left) {
            QJsonArray list;
            for (const QJsonValue &op : walker())
                if (op["op"].toString() != "pose" && op["name"].toString() != "Floor")
                    list << op;
            return list + ops("[{'op': 'add', 'kind': 'cube', 'name': 'Lift', 'position': [0, -0.1, 0], 'scale': [3, 0.2, 3]}" + keys("Lift", "position", key(1, "0, -0.1, 0") + "," + key(25, "1, -0.1, 0"))
                              + ", {'op': 'pose', 'frame': 1, 'bones': {'Hips': {'move': [0, -0.06, 0]}, 'Step.L': {'move': [0, 0, 0]}, 'Step.R': {'move': [0, 0, 0]}}}"
                              + ", {'op': 'pose', 'frame': 25, 'bones': {'Hips': {'move': [1, -0.06, 0]}, 'Step.L': {'move': [" + left + ", 0, 0]}, 'Step.R': {'move': [1, 0, 0]}}}]");
        };
        QJsonObject report = reportOf(on("1"));
        QVERIFY2(report["faults"].toArray().isEmpty(), said(report));
        report = reportOf(on("0.7"));
        QVERIFY2(std::abs(faultIn(report, "slides")["amount"].toDouble() - 0.3) < 0.02, said(report));
        QCOMPARE(faultIn(report, "slides")["with"]["name"].toString(), "Lift");
    }

    void whatStandsOnAThingThatMovesIsLeftBehind() {
        const auto on = [](const QString &more) {
            return cube("Tray", "0, 0.1, 0", ", 'scale': [3, 0.2, 2]") + cube("Cup", "1, 0.45, 0", ", 'scale': [0.3, 0.5, 0.3]" + more) + keys("Tray", "position", key(1, "0, 0.1, 0") + "," + key(48, "0.5, 0.1, 0"));
        };
        const QJsonObject report = reportOf(on(""));
        QCOMPARE(kindsIn(report), QStringList{"slides:left"});
        QVERIFY2(std::abs(faultIn(report, "slides")["amount"].toDouble() - 0.5) < 0.01, said(report));
        QCOMPARE(kindsIn(reportOf(on(", 'parent': 'Tray'"))), QStringList());
    }

    void aLegTooShortForItsTarget() {
        // The hips are lifted by more than the knees give.
        const QJsonObject report = reportOf(walker() + ops("[{'op': 'pose', 'frame': 13, 'bones': {'Hips': {'move': [0, 0.1, 0.5]}}}]"));
        const QJsonObject fault = faultIn(report, "jerks");
        QVERIFY2(fault["code"].toString() == "reach", said(report));
        QVERIFY(fault["lower"].toDouble() > 0.01);
        QVERIFY(fault["mend"].toString().startsWith("Hips lower by"));
    }

    void jointsThatCaveIn() {
        const auto twisted = [](const QString &method) {
            return pipe(2, method) + ops("[{'op': 'pose', 'frame': 1, 'bones': {'B1': {'turn': [0, 0, 0]}}}, {'op': 'pose', 'frame': 24, 'bones': {'B1': {'turn': [0, 170, 0]}}}]");
        };
        const QJsonObject report = reportOf(twisted("linear"));
        QCOMPARE(kindsIn(report), QStringList{"bends:room"});
        // Turned half round, the linear way draws a joint in to a point.
        QVERIFY(faultIn(report, "bends")["amount"].toDouble() > 0.9);
        QCOMPARE(faultIn(report, "bends")["bone"]["name"].toString(), "B1");
        const auto bent = [](const QString &method, int by) {
            return pipe(2, method) + ops(QString("[{'op': 'pose', 'frame': 1, 'bones': {'B1': {'turn': [0, 0, 0]}}}, {'op': 'pose', 'frame': 24, 'bones': {'B1': {'turn': [%1, 0, 0]}}}]").arg(by));
        };
        QCOMPARE(kindsIn(reportOf(bent("volume", 90))), QStringList());
        QCOMPARE(kindsIn(reportOf(bent("linear", 60))), QStringList());
    }

    void aBodyInItself() {
        const auto coiled = [](int by) {
            return pipe(4, "volume") + ops(QString("[{'op': 'pose', 'frame': 1, 'bones': {'B1': {'turn': [0, 0, 0]}, 'B2': {'turn': [0, 0, 0]}, 'B3': {'turn': [0, 0, 0]}}}, "
                                                   "{'op': 'pose', 'frame': 24, 'bones': {'B1': {'turn': [%1, 0, 0]}, 'B2': {'turn': [%1, 0, 0]}, 'B3': {'turn': [%1, 0, 0]}}}]").arg(by));
        };
        const QJsonObject report = reportOf(coiled(100));
        QVERIFY2(kindsIn(report).contains("into:itself"), said(report));
        QVERIFY(!kindsIn(reportOf(coiled(60))).contains("into:itself"));
    }

    void loopsThatDoNotClose() {
        const auto ends = [](const QString &x) { return cube("B", "0, 0.5, 0") + keys("B", "position", key(1, "0, 0.5, 0") + "," + key(24, "2, 0.5, 0") + "," + key(48, x + ", 0.5, 0")); };
        MotionOptions loop;
        loop.loop = true;
        const QJsonObject report = reportOf(ops("[" + stage + ends("0.1") + "]"), loop);
        QCOMPARE(kindsIn(report), QStringList{"loops:place"});
        QVERIFY(std::abs(faultIn(report, "loops")["away"].toDouble() - 0.1) < 0.02);
        QCOMPARE(kindsIn(reportOf(ops("[" + stage + ends("0") + "]"), loop)), QStringList());
        // Nothing says it was to be a loop.
        QCOMPARE(kindsIn(reportOf(ends("0.1"))), QStringList());
        QVERIFY2(reportOf(walker(), loop)["faults"].toArray().isEmpty(), said(reportOf(walker(), loop)));
    }

    // A key on what is one number.
    static QString one(int frame, const QString &value, const QString &ease = "smooth") { return key(frame, value, ease).remove('[').remove(']'); }
    // A camera at z = 10 that looks at Near, 4 ahead of it, with Far beside it 12 ahead.
    static QString filmed(const QString &more = {}) {
        return cube("Near", "0, 0.3, 6", ", 'scale': 0.6") + cube("Far", "1.5, 0.3, -2", ", 'scale': 0.6")
            + ", {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0.3, 10], 'rotation': [0, 0, 0], 'fov': 40, 'active': true" + more + "}";
    }

    void aLensUsedWellIsNotAFault_data() {
        QTest::addColumn<QString>("list");
        QTest::newRow("zoom") << filmed() + keys("Eye", "fov", one(1, "50") + "," + one(48, "20"));
        QTest::newRow("quick zoom") << filmed() + keys("Eye", "fov", one(20, "50") + "," + one(26, "20"));
        QTest::newRow("cut zoom") << filmed() + keys("Eye", "fov", one(1, "50", "constant") + "," + one(20, "20"));
        QTest::newRow("rack focus") << filmed(", 'focus': 4, 'blur': 0.6") + keys("Eye", "focus", one(10, "3.7") + "," + one(30, "12"));
        QTest::newRow("opens out of focus") << filmed(", 'focus': 4, 'blur': 0.6") + keys("Eye", "focus", one(1, "1") + "," + one(30, "3.7"));
        QTest::newRow("follows it") << filmed(", 'focus': 3.7, 'blur': 0.6") + keys("Near", "position", key(1, "0, 0.3, 6", "linear") + "," + key(48, "0, 0.3, 2"))
                + keys("Eye", "focus", one(1, "3.7", "linear") + "," + one(48, "7.7"));
        QTest::newRow("no blur") << filmed(", 'focus': 3.7") + keys("Near", "position", key(1, "0, 0.3, 6") + "," + key(48, "0, 0.3, -10"));
        QTest::newRow("of the far one all along") << filmed(", 'focus': 12, 'blur': 0.6") + keys("Far", "position", key(1, "1.5, 0.3, -2") + "," + key(48, "2, 0.3, -2"));
    }
    void aLensUsedWellIsNotAFault() {
        QFETCH(QString, list);
        const QJsonObject report = reportOf(list);
        QVERIFY2(kindsIn(report).filter(QRegularExpression("focus|zoom")).isEmpty(), said(report));
    }

    void whatTheLensDoesIsTold() {
        QJsonObject report = reportOf(filmed(", 'focus': 4, 'blur': 0.6") + keys("Eye", "fov", one(1, "50", "linear") + "," + one(41, "30")));
        const QJsonObject fov = report["lens"][0]["fov"].toObject();
        QCOMPARE(fov["from"].toDouble(), 50.0);
        QCOMPARE(fov["to"].toDouble(), 30.0);
        QCOMPARE(fov["frames"].toArray(), (QJsonArray{1, 41}));
        QVERIFY(std::abs(fov["fastest"]["perFrame"].toDouble() - 0.5) < 1e-3);
        QVERIFY2(said(report).contains("Eye [3]: fov 50 to 30 in 1-41"), said(report));

        // Twenty degrees in a frame, among steps of none.
        report = reportOf(filmed() + keys("Eye", "fov", one(1, "50", "linear") + "," + one(20, "50", "linear") + "," + one(21, "30", "linear") + "," + one(48, "30")));
        QCOMPARE(kindsIn(report), QStringList{"jumps:zoom"});
        QCOMPARE(faultIn(report, "jumps")["worst"].toInt(), 21);
        report = reportOf(filmed(", 'focus': 4, 'blur': 0.6") + keys("Eye", "focus", one(1, "3.7", "linear") + "," + one(20, "3.7", "linear") + "," + one(21, "12", "linear") + "," + one(48, "12")));
        QCOMPARE(kindsIn(report), QStringList{"jumps:focus"});
    }

    void aFocusLeftBehindIsTold() {
        // It walks away from where the focus was put.
        const QString walks = filmed(", 'focus': 3.7, 'blur': 0.6") + keys("Near", "position", key(1, "0, 0.3, 6", "linear") + "," + key(48, "0, 0.3, -3"));
        QJsonObject report = reportOf(walks);
        const QJsonObject fault = faultIn(report, "focus");
        QCOMPARE(fault["object"]["name"].toString(), QString("Eye"));
        QVERIFY2(fault["worst"].toInt() == 48 && said(report).contains("Near [1] is what it looks at"), said(report));
        // Where another camera is looked through there is nothing to see.
        report = reportOf(walks + ", {'op': 'add', 'kind': 'camera', 'name': 'Other', 'position': [0, 3, 10], 'lookAt': [0, 0, 0], 'active': true}");
        QVERIFY2(faultIn(report, "focus").isEmpty(), said(report));
        // It can be meant.
        report = reportOf(walks + ", {'op': 'rule', 'rule': 'accept', 'object': 'Eye', 'what': 'focus'}");
        QVERIFY2(faultIn(report, "focus").isEmpty(), said(report));
    }

    void whatIsMeantIsQuietUntilItIsWorse() {
        const auto slid = [](const QString &by) { return QString("{'op': 'pose', 'frame': 13, 'bones': {'Step.L': {'move': [0, 0, %1]}}}").arg(by); };
        Backend backend;
        QString error;
        QVERIFY2(apply(backend, walker() + ops("[" + slid("0.35") + ", {'op': 'rule', 'rule': 'accept', 'object': 'Walker', 'what': 'slides'}]"), &error), qPrintable(error));
        MotionOptions options;
        options.last = 25;
        const auto report = [&] {
            options.rules = backend.rules();
            return motionReport(backend.storedObjects(), backend.timing(), options, "test");
        };
        QVERIFY(!kindsIn(report()).contains("slides:foot"));
        QCOMPARE(report()["accepted"].toArray().size(), 1);
        QVERIFY2(apply(backend, ops("[" + slid("0.55") + "]"), &error), qPrintable(error));
        QVERIFY(faultIn(report(), "slides")["acceptedAt"].toDouble() > 0.06);
        QVERIFY(!apply(backend, ops("[{'op': 'rule', 'rule': 'accept', 'object': 'Floor', 'what': 'jumps'}]"), &error));
        QVERIFY(error.contains("nothing of that"));
        QVERIFY(!apply(backend, ops("[{'op': 'rule', 'rule': 'accept', 'what': 'wobbles'}]"), &error));
        QVERIFY(error.contains("slides"));
    }

    void theCommandSaysTheSameOnOneProcessorAsOnMany() {
        QTemporaryDir dir;
        const QString scene = dir.filePath("walk.omablend"), list = dir.filePath("ops.json");
        QFile file(list);
        QVERIFY(file.open(QFile::WriteOnly));
        file.write(QJsonDocument(walker()).toJson());
        file.close();
        const auto run = [](const QString &program, const QStringList &arguments, int code = 0) {
            QProcess process;
            process.start(program, arguments);
            if (!process.waitForFinished(120000) || process.exitCode() != code)
                qWarning("%s: %d %s", qPrintable(arguments.join(' ')), process.exitCode(), process.readAllStandardError().constData());
            return process.exitCode() == code ? process.readAllStandardOutput() + process.readAllStandardError() : QByteArray();
        };
        const QString omablend = qEnvironmentVariable("OMABLEND");
        QVERIFY(!run(omablend, {"edit", scene, "--new", "--ops", list}).isEmpty());
        const QByteArray many = run(omablend, {"describe", scene, "--motion", "--json"});
        QVERIFY(QJsonDocument::fromJson(many).object()["ok"].toBool());
        if (const QByteArray one = run("taskset", {"-c", "0", omablend, "describe", scene, "--motion", "--json"}); !one.isEmpty())
            QCOMPARE(one, many);
        QVERIFY(run(omablend, {"describe", scene, "--motion"}).contains("Nothing looks wrong."));
        QVERIFY(run(omablend, {"describe", scene, "--motion", "--frames", "1-5000"}, 1).contains("2000 frames at most"));
        QVERIFY(run(omablend, {"describe", scene, "--motion", "--frames", "1,5"}, 1).contains("one range"));
        QVERIFY(run(omablend, {"describe", scene, "--motion", "--frame", "3"}, 1).contains("--frame"));
        QVERIFY(run(omablend, {"describe", scene, "--loop"}, 1).contains("--motion"));
    }

    void tooMuchToLookAtIsLookedAtInFewerFrames() {
        const auto fine = [](const QString &name, const QString &x) {
            return QString(", {'op': 'add', 'kind': 'sphere', 'name': '%1', 'position': [%2, 1, 0], 'modifiers': [{'type': 'subdivision', 'levels': 1}]}").arg(name, x)
                + keys(name, "position", key(1, x + ", 1, 0", "linear") + "," + key(240, "0, 1.1, 0.1")) + keys(name, "rotation", key(1, "0, 0, 0", "linear") + "," + key(240, "900, 40, 0"));
        };
        MotionOptions options;
        options.work = 2e8;
        const QJsonObject report = reportOf(ops("[{'op': 'scene', 'first': 1, 'last': 240, 'fps': 24}" + fine("A", "3") + fine("B", "-3") + fine("C", "2") + "]"), options);
        QVERIFY2(report["every"].toInt() > 1, said(report));
        QVERIFY(!report["skipped"].toArray().isEmpty());
        QVERIFY(kindsIn(report).contains("into:pair"));
    }

    // 400 balls in a heap, each going its own way for 2000 frames, are tens of thousands
    // of pairs in each other in every frame: more than an hour's work, all told.
    void aHeapTakesNoMoreThanItsShareAndSaysWhatWasLeftOut() {
        QStringList balls{"{'op': 'scene', 'first': 1, 'last': 2000, 'fps': 24}"};
        quint32 seed = 7;
        const auto some = [&](double from, double to) {
            seed = seed * 1664525u + 1013904223u;
            return QString::number(from + (to - from) * double(seed >> 8) / double(1 << 24), 'f', 4);
        };
        for (int i = 0; i < 400; ++i) {
            const auto place = [&] { return some(-2, 2) + ", " + some(0, 2) + ", " + some(-2, 2); };
            const QString name = QString("S%1").arg(i), at = place();
            balls << QString("{'op': 'add', 'kind': 'sphere', 'name': '%1', 'position': [%2], 'scale': 0.7}").arg(name, at)
                    + keys(name, "position", key(1, at) + "," + key(1000, place()) + "," + key(2000, place()));
        }
        MotionOptions options;
        options.work = 3e9;
        QElapsedTimer time;
        time.start();
        const QJsonObject report = reportOf(ops("[" + balls.join(", ") + "]"), options);
        // Some seconds, on however slow a computer.
        QVERIFY2(time.elapsed() < 90000, qPrintable(QString::number(time.elapsed())));
        QVERIFY(report["every"].toInt() > 1);
        const QByteArray text = said(report);
        QVERIFY2(text.contains("pairs whose boxes overlap were left out"), text.left(3000));
        QVERIFY(text.indexOf("were left out") < text.indexOf("Looks wrong"));
        QVERIFY(kindsIn(report).contains("into:pair"));
        QVERIFY(report["contacts"].toArray().size() <= 6000);
    }

    // Balls side by side whose boxes meet at the corners and that don't: with no
    // work allowed for, not all of them can be looked at, and it isn't said that all is well.
    void nothingIsSaidToBeRightThatWasNotLookedAt() {
        QString balls = "{'op': 'scene', 'first': 1, 'last': 24, 'fps': 24}";
        for (int i = 0; i < 100; ++i) {
            const QString x = QString::number((i % 10) * 0.76), z = QString::number((i / 10) * 1.52 + (i % 2) * 0.76), name = QString("B%1").arg(i);
            const QString y = QString::number(3 + i % 3);
            balls += QString(", {'op': 'add', 'kind': 'sphere', 'name': '%1', 'position': [%2, %3, %4]}").arg(name, x, y, z)
                + keys(name, "position", key(1, x + "," + y + "," + z, "linear") + "," + key(24, x + "," + y + ".2," + z));
        }
        const QJsonObject whole = reportOf(ops("[" + balls + "]"));
        QVERIFY2(said(whole).contains("Nothing looks wrong."), said(whole).left(2000));
        QVERIFY(whole["skipped"].toArray().isEmpty());
        MotionOptions options;
        options.work = 1e6;
        const QJsonObject report = reportOf(ops("[" + balls + "]"), options);
        QVERIFY(report["faults"].toArray().isEmpty());
        QVERIFY(!report["skipped"].toArray().isEmpty());
        QVERIFY(!said(report).contains("Nothing looks wrong."));
        QVERIFY2(said(report).contains("Nothing looks wrong in what was looked at"), said(report).left(2000));
    }

    // Twenty of the guide's walkers, a step apart, all with a skin.
    static QJsonArray crowd(int last) {
        QJsonArray all = ops(QString("[{'op': 'scene', 'first': 1, 'last': %1, 'fps': 24}, {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [60, 1, 60]}]").arg(last));
        for (int k = 0; k < 20; ++k) {
            const double x = (k % 5) * 0.9, z = (k / 5) * 1.1;
            // Each has bones of its own names.
            QString text = QString::fromUtf8(QJsonDocument(walker()).toJson(QJsonDocument::Compact));
            text.replace(QRegularExpression("\"(Walker|Hips)\""), QString("\"\\1%1\"").arg(k));
            text.replace(QRegularExpression("\"(Thigh|Shin|Foot|Step)\\.([LR])\""), QString("\"\\1%1.\\2\"").arg(k));
            for (const QJsonValue &op : QJsonDocument::fromJson(text.toUtf8()).array())
                if (const QString what = op["op"].toString(), kind = op["kind"].toString(); what != "pose" && what != "scene" && kind != "plane" && kind != "sun" && kind != "camera")
                    all << op;
            for (int from = 1; from < last; from += 24) {
                const double on = from / 24 + z;
                const auto pose = [&](int frame, double low, double hips, double left, double lifted, double right, double raised) {
                    all << ops(QString("[{'op': 'pose', 'frame': %1, 'ease': 'through', 'bones': {'Hips%2': {'move': [%3, %4, %5]}, 'Step%2.L': {'move': [%3, %6, %7]}, "
                                       "'Step%2.R': {'move': [%3, %8, %9]}}}]")
                                   .arg(from + frame).arg(k).arg(x).arg(low).arg(on + hips).arg(lifted).arg(on + left).arg(raised).arg(on + right))[0];
                };
                pose(0, -0.06, 0, 0.25, 0, -0.25, 0);
                pose(6, -0.02, 0.25, 0.25, 0, 0.25, 0.1);
                pose(12, -0.06, 0.5, 0.25, 0, 0.75, 0);
                pose(18, -0.02, 0.75, 0.75, 0.1, 0.75, 0);
            }
        }
        return all;
    }
    void aCrowdOfWalkersIsLookedAtInEveryFrame() {
        const QJsonObject report = reportOf(crowd(48));
        QCOMPARE(report["every"].toInt(), 1);
        QVERIFY2(said(report).contains("Nothing looks wrong."), said(report));
        QVERIFY(said(report).contains("Foot19.L") || report["contacts"].toArray().size() >= 40);
        // One of them slides.
        const QJsonArray slid = crowd(48) + ops("[{'op': 'pose', 'frame': 13, 'bones': {'Step7.L': {'move': [1.8, 0, 1.7]}}}]");
        const QJsonObject wrong = reportOf(slid);
        QCOMPARE(faultIn(wrong, "slides")["bone"]["name"].toString(), QString("Foot7.L"));
    }
    // Boxes about a walker need little, and leave their part of the work to the walker's feet.
    void theWalkerAmongBoxesIsLookedAtInFull() {
        QString boxes = "{'op': 'scene', 'first': 1, 'last': 48, 'fps': 24}";
        for (int i = 0; i < 60; ++i) {
            const QString name = QString("Box%1").arg(i), at = QString("%1, %2, %3").arg(4 + i % 6).arg(0.2 + i % 3).arg(i / 6);
            boxes += QString(", {'op': 'add', 'kind': 'cube', 'name': '%1', 'position': [%2], 'scale': 0.4}").arg(name, at)
                + keys(name, "rotation", key(1, "0, 0, 0", "linear") + "," + key(48, "0, 90, 0"));
        }
        boxes += ", {'op': 'add', 'kind': 'sphere', 'name': 'Fine', 'position': [-4, 0.5, 0]}, {'op': 'modifier', 'object': 'Fine', 'type': 'subdivision', 'levels': 2}"
            + keys("Fine", "position", key(1, "-4, 0.5, 0", "linear") + "," + key(48, "-4, 0.5, 3"));
        MotionOptions options;
        options.work = 6e8;
        const QJsonArray skipped = reportOf(ops("[" + boxes + "]"), options)["skipped"].toArray();
        for (const QJsonValue &one : skipped)
            QVERIFY2(!one.toString().contains("some of the points"), qPrintable(one.toString()));
    }
    void aLongCrowdTakesNoMoreThanItsShare() {
        MotionOptions options;
        options.work = 3e9;
        QElapsedTimer time;
        time.start();
        const QJsonObject report = reportOf(crowd(500), options);
        QVERIFY2(time.elapsed() < 90000, qPrintable(QString::number(time.elapsed())));
        QVERIFY(report["every"].toInt() > 1);
        QVERIFY(!report["skipped"].toArray().isEmpty());
        QVERIFY2(!kindsIn(report).contains("slides:foot"), said(report));
        QVERIFY(!said(report).contains("Nothing looks wrong."));
    }

    // Sails go round on their hub, which nobody asks about, and a box is put down on a table.
    void onlyWhatStandsIsToldOfInTheText() {
        const QJsonObject report = reportOf(cube("Hub", "0, 1.4, 0", ", 'scale': 0.3") + cube("Sail", "0, 3, 0", ", 'scale': [3, 0.2, 0.1]")
                                            + keys("Sail", "rotation", key(1, "0, 0, 0", "linear") + "," + key(48, "0, 0, 360")) + cube("Table", "5, 0.5, 0")
                                            + cube("Box", "5, 3, 0", ", 'scale': 0.4") + keys("Box", "position", key(1, "5, 3, 0", "easeIn") + "," + key(20, "5, 1.2, 0")));
        QVERIFY2(said(report).contains("Box [4] on Table"), said(report));
        QVERIFY2(!said(report).contains("Sail [2] on"), said(report));
        const QJsonArray contacts = report["contacts"].toArray();
        QVERIFY(std::any_of(contacts.cbegin(), contacts.cend(), [](const QJsonValue &one) { return one["object"]["name"] == "Sail" && one["brushes"].toBool(); }));
    }
};

QTEST_GUILESS_MAIN(MotionCheckTests)
#include "motioncheck_tests.moc"
