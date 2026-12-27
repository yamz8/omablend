// What a scene as a whole has room for (see sceneroom.h): each thing in it below
// its own limit, and all of them too much together. The room is made small here,
// so that a few small things fill it, but for the command itself.

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <csignal>

#include "backend.h"
#include "blend.h"
#include "describe.h"
#include "describeparts.h"
#include "modifiers.h"
#include "scenefile.h"
#include "sceneops.h"
#include "sceneroom.h"
#include "shownscene.h"
#include "slower.h"

namespace {
QJsonObject array(int count, double x, double y, double z) {
    return {{"type", "array"}, {"count", count}, {"offset", QJsonArray{x, y, z}}};
}

// The nth of a row, wearing these.
QJsonObject object(int n, const QJsonArray &modifiers, const QString &kind = "cube") {
    return {{"id", QString("o%1x").arg(n)}, {"name", QString("Thing %1").arg(n)}, {"kind", kind}, {"position", QJsonArray{n * 200.0, 0, 0}},
            {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{1, 1, 1}}, {"color", "#b8bcc4"}, {"modifiers", modifiers}};
}

// A cube has 14 points and faces: the first row of a hundred makes 1400, and ten
// of those 14000, so all it takes is 14 + 1400 + 1400 + 14000 = 16814.
constexpr qint64 oneWall = 16814;
QJsonArray wall(double step) { return {array(100, step, 0, 0), array(10, 0, 1.5, 0)}; }

QByteArray sceneOf(const QJsonArray &objects, const QJsonObject &more = {}) {
    QJsonObject root = more;
    root.insert("format", "omablend");
    root.insert("version", 3);
    root.insert("objects", objects);
    return QJsonDocument(root).toJson();
}

QVector<SceneObject> read(const QByteArray &bytes) {
    QVector<SceneObject> objects;
    SceneError error;
    if (!sceneFromJson(bytes, &objects, &error))
        qWarning() << "scene failed to load:" << error.kind << error.args;
    return objects;
}

QVector<int> leftOutOf(const QVector<SceneObject> &objects) {
    QVector<int> rows;
    for (int row = 0; row < objects.size(); ++row)
        if (isLeftOut(objects[row]))
            rows << row;
    return rows;
}

QJsonArray list(const char *text) {
    QByteArray json(text);
    json.replace('\'', '"');
    return QJsonDocument::fromJson(json).array();
}
} // namespace

class SceneRoomTests : public QObject {
    Q_OBJECT
    QTemporaryDir m_dir;
    const qint64 m_room = sceneRoom;

private slots:
    void initTestCase() { QVERIFY(m_dir.isValid()); }
    void cleanup() { sceneRoom = m_room; }

    // The first two fit, the third doesn't, and of those after it only what is
    // sure to. The same each time, and nothing of any is lost.
    void whatIsOverIsLeftOutInOrder() {
        sceneRoom = 2 * oneWall + 5000;
        const QByteArray bytes = sceneOf({object(0, wall(1.1)), object(1, wall(1.2)), object(2, wall(1.3)), object(3, wall(1.4)),
                                          object(4, {array(3, 1.1, 0, 0)})});
        const QVector<SceneObject> objects = read(bytes);
        QCOMPARE(objects.size(), qsizetype(5));
        QCOMPARE(leftOutOf(objects), (QVector<int>{2, 3}));
        bool cut = false;
        QCOMPARE(evaluatedMesh(objects[1], &cut).faces.size(), qsizetype(6000));
        QVERIFY(!cut);
        QCOMPARE(evaluatedMesh(objects[2], &cut).faces.size(), qsizetype(6));
        QVERIFY(cut);
        QCOMPARE(modifierTroubles(objects[2]).value(0), ModifierTrouble::NoRoom);
        QCOMPARE(evaluatedMesh(objects[4]).faces.size(), qsizetype(18));
        QCOMPARE(leftOutOf(read(bytes)), (QVector<int>{2, 3}));
        const QVector<SceneObject> again = read(sceneToJson(objects));
        QCOMPARE(again.size(), objects.size());
        for (int row = 0; row < again.size(); ++row)
            QCOMPARE(again[row].modifiers, objects[row].modifiers);

        // By name, wherever a scene is told of.
        const QStringList said = leftOutForRoom(objects);
        QCOMPARE(said.size(), qsizetype(2));
        QVERIFY2(said[0].startsWith("Thing 2's modifiers aren't worked out"), qPrintable(said[0]));
        QCOMPARE(cutShort(objects), said);
        QStringList warned;
        for (const QJsonValue &one : describeScene(objects, Timing(), 1, "scene.omablend", DescribeOptions()).value("warnings").toArray())
            if (one.toObject().value("code") == "no-room")
                warned << one.toObject().value("message").toString();
        QCOMPARE(warned.size(), qsizetype(2));
        QVERIFY2(warned[1].contains("Thing 3"), qPrintable(warned[1]));
        // At a frame too.
        QCOMPARE(leftOutOf(shownScene(objects, 5)), (QVector<int>{2, 3}));
    }

    // One that is alike is held once, and counts an eighth.
    void copiesTakeLittle() {
        sceneRoom = 2 * oneWall;
        QJsonArray same, other;
        for (int n = 0; n < 6; ++n) {
            same << object(n, wall(1.1));
            other << object(n, wall(1.1 + n * 0.01));
        }
        QCOMPARE(leftOutOf(read(sceneOf(same))), QVector<int>());
        QCOMPARE(leftOutOf(read(sceneOf(other))), (QVector<int>{2, 3, 4, 5}));
    }

    // The window says so for as long as it is so, and what is made lighter
    // makes room for others.
    void theWindowSaysSoUntilThereIsRoom() {
        sceneRoom = 2 * oneWall;
        Backend backend;
        QVERIFY(backend.openData(sceneOf({object(0, wall(1.1)), object(1, wall(1.2)), object(2, wall(1.3))}), m_dir.filePath("walls.omablend")));
        QCOMPARE(leftOutOf(backend.storedObjects()), QVector<int>{2});
        QVERIFY2(backend.notice().startsWith("Thing 2 isn't shown as it should be"), qPrintable(backend.notice()));
        QVERIFY(!backend.dirty());
        // It can't be applied, as it would leave a single cube for good.
        QVERIFY(!backend.applyModifier(backend.storedObjects()[2].id, 0));
        backend.remove(backend.storedObjects()[0].id);
        QCOMPARE(leftOutOf(backend.storedObjects()), QVector<int>());
        QCOMPARE(evaluatedMesh(backend.objects()[1]).faces.size(), qsizetype(6000));
        QCOMPARE(backend.notice(), QString());
        backend.undo();
        QCOMPARE(leftOutOf(backend.storedObjects()), QVector<int>{2});
        QCOMPARE(evaluatedMesh(backend.objects()[2]).faces.size(), qsizetype(6));
    }

    // Each of a recipe's nodes is within its limit, and all are held at once.
    void theNodesOfARecipeCountTogether() {
        QJsonObject nodes{{"n0", QJsonObject{{"node", "sphere"}, {"size", 1}}}};
        for (int i = 1; i <= 60; ++i)
            nodes.insert(QString("n%1").arg(i), QJsonObject{{"node", "move"}, {"of", QString("n%1").arg(i - 1)}, {"by", QJsonArray{0.01, 0, 0}}});
        const QJsonObject recipes{{"recipes", QJsonObject{{"Long", QJsonObject{{"nodes", nodes}, {"result", "n60"}}}}}};
        const QByteArray bytes = sceneOf({object(0, {QJsonObject{{"type", "recipe"}, {"recipe", "Long"}}})}, recipes);
        const QVector<SceneObject> objects = read(bytes);
        QCOMPARE(leftOutOf(objects), QVector<int>());
        evaluatedMesh(objects[0]);
        const qint64 one = roomOf(evaluatedMesh(objects[0]));
        QVERIFY(one > 100);
        QVERIFY2(objects[0].evaluated->work >= 60 * one, qPrintable(QString::number(objects[0].evaluated->work)));
        sceneRoom = 30 * one;
        QCOMPARE(leftOutOf(read(bytes)), QVector<int>{0});
    }

    // What makes a mesh by itself is left with nothing to draw, and kept.
    void curvesAndBlendsAreMadeWhileThereIsRoom() {
        const auto curve = [](int n) {
            QJsonObject one = object(n, {}, "mesh");
            one.remove("modifiers");
            one.insert("mesh", QJsonObject{{"curve", QJsonObject{{"points", QJsonArray{QJsonArray{0, 0, 0}, QJsonArray{1, 1 + n * 0.1, 0}, QJsonArray{2, 0, 1}}},
                                                                 {"radius", 0.1}, {"steps", 12}, {"sides", 16}}}});
            return one;
        };
        QJsonObject blend = object(4, {}, "mesh");
        blend.remove("modifiers");
        blend.insert("mesh", QJsonObject{{"blend", QJsonObject{{"soft", 0.1}, {"detail", 0.1}, {"parts", QJsonArray{QJsonObject{{"name", "a"}, {"ball", QJsonArray{0.5, 0.5, 0.5}}}}}}}});
        const QByteArray bytes = sceneOf({curve(0), curve(1), curve(2), curve(3), blend});
        const QVector<SceneObject> whole = read(bytes);
        QCOMPARE(leftOutOf(whole), QVector<int>());
        const qint64 one = roomOf(whole[0].mesh);
        QVERIFY(one > 500);
        sceneRoom = one * 5 / 2;
        const QVector<SceneObject> objects = read(bytes);
        QCOMPARE(leftOutOf(objects), (QVector<int>{2, 3, 4}));
        QVERIFY(objects[2].mesh.isEmpty() && objects[2].mesh.curve);
        QVERIFY(objects[4].mesh.isEmpty() && objects[4].mesh.blend);
        QCOMPARE(sceneToJson(objects), sceneToJson(whole));
        QVERIFY2(leftOutForRoom(objects).value(0).startsWith("Thing 2's curve isn't made"), qPrintable(leftOutForRoom(objects).value(0)));
        QVERIFY2(leftOutForRoom(objects).value(2).startsWith("Thing 4's blend isn't made"), qPrintable(leftOutForRoom(objects).value(2)));

        Backend backend;
        QVERIFY(backend.openData(bytes, m_dir.filePath("curves.omablend")));
        QCOMPARE(leftOutOf(backend.storedObjects()), (QVector<int>{2, 3, 4}));
        QVERIFY(!backend.dirty());
        backend.remove(backend.storedObjects()[0].id);
        QCOMPARE(leftOutOf(backend.storedObjects()), (QVector<int>{2, 3}));
        QCOMPARE(backend.storedObjects()[1].mesh, whole[2].mesh);
        QCOMPARE(backend.objects()[1].mesh, whole[2].mesh);

        // How large it came to is remembered, so that it isn't made at every
        // change only to be left out again.
        QVERIFY(objects[2].lacked > sceneRoom - 2 * one);

        // What there is no room for is only read: making it to see whether a
        // shape comes of it takes as long as drawing it. Where there is room
        // it is refused as before.
        QJsonObject nowhere = curve(3);
        nowhere.insert("mesh", QJsonObject{{"curve", QJsonObject{{"points", QJsonArray{QJsonArray{0, 0, 0}, QJsonArray{0, 0, 0}}}, {"radius", 0.1}}}});
        const QByteArray last = sceneOf({curve(0), curve(1), curve(2), nowhere});
        QVector<SceneObject> opened;
        SceneError error;
        QVERIFY(sceneFromJson(last, &opened, &error));
        QCOMPARE(opened.size(), 4);
        sceneRoom = 100 * one;
        QVERIFY(!sceneFromJson(last, &opened, &error));
    }

    // A batch is asked about once it is done, and says what is left out.
    void aBatchIsHeldToItToo() {
        sceneRoom = 2 * oneWall;
        Backend backend;
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(backend, list("[{'op': 'add', 'kind': 'cube', 'name': 'A', 'modifiers': [{'type': 'array', 'count': 100, 'offset': [1.1, 0, 0]},"
                                        " {'type': 'array', 'count': 10, 'offset': [0, 1.5, 0]}]},"
                                        "{'op': 'add', 'kind': 'cube', 'name': 'B', 'modifiers': [{'type': 'array', 'count': 100, 'offset': [1.2, 0, 0]},"
                                        " {'type': 'array', 'count': 10, 'offset': [0, 1.5, 0]}]},"
                                        "{'op': 'add', 'kind': 'cube', 'name': 'C', 'modifiers': [{'type': 'array', 'count': 100, 'offset': [1.3, 0, 0]},"
                                        " {'type': 'array', 'count': 10, 'offset': [0, 1.5, 0]}]}]"),
                          &results, &error, &failedAt),
                 qPrintable(error));
        QCOMPARE(leftOutOf(backend.storedObjects()), QVector<int>{2});
        QVERIFY(cutShort(backend.storedObjects()).value(0).startsWith("C's modifiers aren't worked out"));
    }

    // Boxes with no middle, empty ones and endless ones, among others: each has a
    // place to be sorted by all the same, and the others are found as ever.
    void partsWithNoMiddleAreSortedToo() {
        using describing::Part;
        using describing::PartsByPlace;
        constexpr float inf = std::numeric_limits<float>::infinity();
        QVector<Part> parts(4000);
        for (int i = 0; i < parts.size(); ++i) {
            if (i % 3 == 1)
                continue; // As it is made: from plus to minus infinity.
            const float x = float(i * 7919 % 4000);
            parts[i].box.add(i % 3 ? QVector3D(-inf, -inf, -inf) : QVector3D(x, 0, 0));
            parts[i].box.add(i % 3 ? QVector3D(inf, inf, inf) : QVector3D(x + 0.5f, 1, 1));
        }
        for (const int i : {1, 2})
            for (int axis = 0; axis < 3; ++axis)
                QCOMPARE(PartsByPlace::placeOf(parts[i].box, axis), 0.0f);
        QCOMPARE(PartsByPlace::placeOf(parts[3].box, 0), 2 * float(3 * 7919 % 4000) + 0.5f);
        const PartsByPlace sorted(parts);
        std::vector<int> found;
        for (int i = 0; i < parts.size(); i += 3) {
            sorted.near(parts[i].box, 0.1f, &found);
            QVERIFY(std::binary_search(found.cbegin(), found.cend(), i));
            QVERIFY(std::binary_search(found.cbegin(), found.cend(), 2));
        }
        // And a whole scene of them: a wall as far out as a number goes, made larger yet.
        QJsonObject huge = object(0, {array(100, 1.1, 0, 0), array(10, 0, 1.5, 0)});
        huge.insert("scale", QJsonArray{3e38, 3e38, 3e38});
        const QVector<SceneObject> objects = read(sceneOf({huge, object(1, {})}));
        QCOMPARE(objects.size(), 2);
        QCOMPARE(describeScene(objects, Timing(), 1, "scene.omablend", DescribeOptions()).value("objects").toArray().size(), 2);
    }

    // Two brick walls of thirty thousand each: what is near what is found by
    // place, as every brick by every other is a thousand million, several times.
    void manyPartsAreComparedByPlace() {
        const QJsonArray bricks{array(100, 1.1, 0, 0), array(100, 0, 1.1, 0), array(3, 0, 0, 3)};
        QJsonObject other = object(1, bricks);
        other.insert("position", QJsonArray{0.2, 0, 0.9});
        const QVector<SceneObject> objects = read(sceneOf({object(0, bricks), other}));
        QElapsedTimer timer;
        timer.start();
        const QJsonObject said = describeScene(objects, Timing(), 1, "scene.omablend", DescribeOptions());
        const qint64 took = timer.elapsed();
        const QJsonArray overlaps = said.value("relations").toObject().value("overlaps").toArray();
        QCOMPARE(overlaps.size(), qsizetype(1));
        QVERIFY(std::abs(overlaps[0].toObject().value("depth").toDouble() - 0.1) < 1e-3);
        QVERIFY2(took < 5000 * slower, qPrintable(QString("%1 ms").arg(took)));
    }

    // Many such walls in one another: past so many pairs each two get only some
    // of theirs, which finds that they overlap all the same.
    void wallsInOneAnotherAreSampled() {
        QJsonArray walls;
        for (int n = 0; n < 24; ++n) {
            QJsonObject one = object(n, {array(100, 1.1, 0, 0), array(100, 0, 1.1, 0)});
            one.insert("position", QJsonArray{n * 1.1 + n * 0.01, 0.2 * (n % 3), 0});
            walls << one;
        }
        QElapsedTimer timer;
        timer.start();
        const QJsonObject said = describeScene(read(sceneOf(walls)), Timing(), 1, "scene.omablend", DescribeOptions());
        const qint64 took = timer.elapsed();
        const QJsonArray overlaps = said.value("relations").toObject().value("overlaps").toArray();
        QCOMPARE(overlaps.size(), qsizetype(24 * 23 / 2));
        QVERIFY(overlaps[0].toObject().value("sampled").toBool());
        QVERIFY2(took < 15000 * slower, qPrintable(QString("%1 ms").arg(took)));
    }

    // The command, with the room as it is: forty that each reach their limit.
    void checkSaysWhatIsLeftOut() {
        QJsonArray objects;
        for (int n = 0; n < 40; ++n)
            objects << object(n, {array(100, 1.1 + n * 1e-3, 0, 0), array(100, 0, 1.1, 0), array(4, 0, 0, 1.1)});
        const QString path = m_dir.filePath("many.omablend");
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(sceneOf(objects));
        file.close();
        QProcess process;
        process.start(qEnvironmentVariable("OMABLEND"), {"check", path, "--json"});
        QVERIFY(process.waitForFinished(100000 * slower));
        QCOMPARE(process.exitCode(), 0);
        const QJsonArray warnings = QJsonDocument::fromJson(process.readAllStandardOutput()).object().value("warnings").toArray();
        // 842814 points and faces each, counting what is between the steps.
        QCOMPARE(warnings.size(), qsizetype(40 - sceneRoom / 842814));
        QVERIFY2(warnings[0].toString().contains("room for 16 million points and faces"), qPrintable(warnings[0].toString()));
    }

    // Stopped in the midst of a long change, the scene is as it was, and nothing
    // is left beside it.
    void ctrlCLeavesTheSceneAlone() {
        QTemporaryDir dir;
        const QString path = dir.filePath("s.omablend");
        const QByteArray bytes = sceneOf({object(0, {})});
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(bytes);
        file.close();
        QJsonArray ops;
        for (int n = 0; n < 24; ++n)
            ops << QJsonObject{{"op", "blend"}, {"name", QString("B%1").arg(n)}, {"detail", 0.004},
                               {"parts", QJsonArray{QJsonObject{{"name", "a"}, {"ball", QJsonArray{0.5 + n * 1e-3, 0.5, 0.5}}}}}};
        QProcess process;
        process.start(qEnvironmentVariable("OMABLEND"), {"edit", path, "--json"});
        QVERIFY(process.waitForStarted());
        process.write(QJsonDocument(ops).toJson());
        process.closeWriteChannel();
        QVERIFY2(!process.waitForFinished(700), process.readAllStandardError().constData());
        ::kill(pid_t(process.processId()), SIGINT);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(process.waitForFinished(5000 * slower));
        QVERIFY(timer.elapsed() < 2000 * slower);
        QVERIFY(process.exitStatus() == QProcess::CrashExit || process.exitCode() != 0);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), bytes);
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden), QStringList{"s.omablend"});
    }
};

QTEST_MAIN(SceneRoomTests)
#include "sceneroom_tests.moc"
