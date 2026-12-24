// What diffScenes() says of two versions of a scene.

#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QElapsedTimer>
#include <QTest>

#include "describe.h"
#include "scenediff.h"
#include "sceneops.h"

namespace {
QStringList names(const QJsonValue &list) {
    QStringList names;
    for (const QJsonValue &one : list.toArray())
        names << one.toObject().value("name").toString();
    return names;
}
} // namespace

class DiffTests : public QObject {
    Q_OBJECT

private slots:
    void nothingIsNothing() {
        Backend backend;
        backend.add("cube");
        const QJsonObject diff = diffScenes(SceneState::of(backend), SceneState::of(backend));
        QVERIFY(diff.value("same").toBool());
        QCOMPARE(diffText(diff), "Nothing changed");
    }

    void eachChangeIsNamed() {
        Backend backend;
        const int cube = backend.add("cube", {0, 0.5f, 0}), ball = backend.add("sphere", {5, 0.5f, 0}), gone = backend.add("cone", {9, 0.5f, 0});
        const SceneState before = SceneState::of(backend);
        backend.setTransform(cube, {0, 3, 0}, {0, 90, 0}, {1, 1, 1});
        backend.setColors({ball}, QColor("#ff0000"));
        backend.rename(ball, "Sun ball");
        backend.setMaterial({ball}, "metallic", 1);
        backend.setVisible(cube, false);
        backend.setCollection({cube}, backend.addCollection("House"));
        backend.setParent({ball}, cube);
        backend.remove(gone);
        backend.add("torus", {-9, 0.5f, 0});
        const QJsonObject diff = diffScenes(before, SceneState::of(backend));
        QVERIFY(!diff.value("same").toBool());
        QCOMPARE(names(diff.value("removed")), QStringList{"Cone"});
        QCOMPARE(names(diff.value("added")), QStringList{"Torus"});
        const QJsonArray changed = diff.value("changed").toArray();
        QCOMPARE(changed.size(), 2);
        const QJsonObject fields = changed[0].toObject().value("fields").toObject();
        QCOMPARE(fields.value("position").toObject().value("to").toArray()[1].toDouble(), 3.0);
        QCOMPARE(fields.value("collection").toObject().value("to").toString(), "House");
        QVERIFY(fields.value("collection").toObject().value("from").isNull());
        QCOMPARE(changed[1].toObject().value("fields").toObject().value("parent").toObject().value("to").toString(), "Cube");
        const QString summary = diff.value("summary").toString();
        for (const char *part : {"added 1", "removed 1", "moved 1", "turned 1", "hid 1", "regrouped 1", "renamed 1", "recoloured 1",
                                 "changed the material of 1", "relinked 1", "changed 1 collection"})
            QVERIFY2(summary.contains(part), qPrintable(summary));
    }

    void contactsBrokenAndMade() {
        Backend backend;
        const int table = backend.add("cube", {0, 0.5f, 0}), cup = backend.add("cube", {0, 1.5f, 0}), wall = backend.add("cube", {5, 0.5f, 0});
        const SceneState before = SceneState::of(backend);
        // Lifted off the table.
        backend.setTransform(cup, {0, 1.7f, 0}, {}, {1, 1, 1});
        QJsonObject contacts = diffScenes(before, SceneState::of(backend)).value("contacts").toObject();
        QCOMPARE(contacts.value("broken").toArray().size(), 1);
        QCOMPARE(contacts.value("made").toArray().size(), 0);
        QVERIFY(diffText(diffScenes(before, SceneState::of(backend))).contains("! Cube [0] and Cube 2 [1] no longer touch"));
        // The table moved from under it breaks the same one, and into the
        // wall is an overlap.
        backend.undo();
        backend.setTransform(table, {4.5f, 0.5f, 0}, {}, {1, 1, 1});
        contacts = diffScenes(before, SceneState::of(backend)).value("contacts").toObject();
        QCOMPARE(contacts.value("broken").toArray().size(), 1);
        QCOMPARE(contacts.value("overlapsMade").toArray().size(), 1);
        QCOMPARE(contacts.value("overlapsMade").toArray()[0].toObject().value("b").toObject().value("name").toString(),
                 backend.get(wall).value("name").toString());
        // What goes away breaks nothing: it is told of as removed.
        backend.undo();
        backend.remove(cup);
        QCOMPARE(diffScenes(before, SceneState::of(backend)).value("contacts").toObject().value("broken").toArray().size(), 0);
    }

    // Only what is near is measured, and it finds what measuring all does.
    void nearIsEnough() {
        QRandomGenerator random(3);
        int found = 0;
        for (int round = 0; round < 40; ++round) {
            Backend backend;
            // On a grid of halves, so that many just touch.
            const auto spot = [&] { return QVector3D(random.bounded(12) / 2.f, 0.5f + random.bounded(6) / 2.f, random.bounded(12) / 2.f); };
            QList<int> ids;
            for (int i = 0; i < 25; ++i)
                ids << backend.add(random.bounded(3) ? "cube" : "sphere", spot());
            const SceneState before = SceneState::of(backend);
            QSet<int> moved;
            for (int i = 0; i < 4; ++i) {
                const int row = random.bounded(25);
                moved << row;
                backend.setTransform(ids[row], spot(), {0, random.bounded(2) * 30.f, 0}, {1, 1, 1});
            }
            const auto pairsOf = [&](const SceneState &state, const char *kind) {
                QSet<QPair<int, int>> pairs;
                const QJsonObject all = describeScene(state.objects, state.timing, 1, {}).value("relations").toObject();
                for (const QJsonValue &one : all.value(kind).toArray()) {
                    const int a = one.toObject().value("a").toObject().value("index").toInt(), b = one.toObject().value("b").toObject().value("index").toInt();
                    if (moved.contains(a) || moved.contains(b))
                        pairs << qMakePair(std::min(a, b), std::max(a, b));
                }
                return pairs;
            };
            const SceneState after = SceneState::of(backend);
            const auto touchA = pairsOf(before, "touching"), touchB = pairsOf(after, "touching"), overA = pairsOf(before, "overlaps"), overB = pairsOf(after, "overlaps");
            const QJsonObject contacts = diffScenes(before, after).value("contacts").toObject();
            const auto said = [&](const char *key) {
                QSet<QPair<int, int>> pairs;
                for (const QJsonValue &one : contacts.value(key).toArray())
                    pairs << qMakePair(one.toObject().value("a").toObject().value("index").toInt(), one.toObject().value("b").toObject().value("index").toInt());
                return pairs;
            };
            QCOMPARE(said("broken"), touchA - touchB - overB);
            QCOMPARE(said("made"), touchB - touchA - overA);
            QCOMPARE(said("overlapsMade"), overB - overA);
            QCOMPARE(said("overlapsGone"), overA - overB);
            found += int(said("broken").size() + said("made").size());
        }
        QVERIFY(found > 40);
    }

    // Saved and opened again it is the same scene, whatever numbers the
    // running app gives its objects.
    void aSavedSceneIsTheSame() {
        QTemporaryDir dir;
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere");
        backend.setParent({b}, a);
        backend.remove(backend.add("cone"));
        backend.setCollection({b}, backend.addCollection("A"));
        backend.setTransform(b, {0.1f, 1 / 3.f, 7}, {10, 20, 30}, {1, 2, 3});
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        Backend other;
        other.add("torus");
        QVERIFY(other.open(dir.filePath("a.omablend")));
        const QJsonObject diff = diffScenes(SceneState::of(backend), SceneState::of(other));
        QVERIFY2(diff.value("same").toBool(), qPrintable(diffText(diff)));
    }

    // Hundreds of objects that move as one are compared with what they left and
    // came to, and not with each other.
    void aLargeAssemblyThatMovesIsCompared() {
        Backend backend;
        const int floor = backend.add("cube", {0, -0.5f, 0});
        backend.setTransform(floor, {0, -0.5f, 0}, {}, {100, 1, 100});
        const int post = backend.add("cube", {-1, 0.5f, 0});
        QList<int> ids;
        for (int i = 0; i < 600; ++i)
            ids << backend.add("cube", {float(i % 20), 0.5f + float(i / 400), float(i / 20 % 20)});
        const SceneState before = SceneState::of(backend);
        for (int id : std::as_const(ids))
            backend.setTransform(id, backend.storedObjects()[backend.rowOf(id)].position + QVector3D(3, 0, 0), {}, {1, 1, 1});
        QElapsedTimer timer;
        timer.start();
        const QJsonObject contacts = diffScenes(before, SceneState::of(backend)).value("contacts").toObject();
        qInfo("600 moved as one compared in %lld ms", timer.elapsed());
        // The post stood against one of them, and met three along an edge or at
        // a corner; the floor is still under them all.
        QCOMPARE(contacts.value("broken").toArray().size(), 4);
        QCOMPARE(contacts.value("broken").toArray()[0].toObject().value("a").toObject().value("index").toInt(), backend.rowOf(post));
        QCOMPARE(contacts.value("made").toArray().size(), 0);
        QCOMPARE(contacts.value("notCompared").toInt(), 0);
    }

    // Beads that a line carries off have changed without a change of their own.
    void whatIsMadeWithTheMovedIsComparedToo() {
        Backend backend;
        QJsonArray results;
        QString error;
        int failed = -1;
        QVERIFY2(applyOps(backend, QJsonDocument::fromJson(R"([
            {"op": "curve", "name": "Line", "points": [[-1, 2, 0], [1, 2, 0]], "radius": 0.05},
            {"op": "add", "kind": "cube", "name": "Beads", "modifiers": [{"type": "recipe", "recipe": "builtin:along_curve", "inputs": {"curve": "Line", "size": 0.2}}]},
            {"op": "add", "kind": "cube", "name": "Shelf", "position": [0, 1.95, 0.55]}])").array(), &results, &error, &failed), qPrintable(error));
        const SceneState before = SceneState::of(backend);
        const int line = backend.storedObjects()[0].id;
        const auto moved = [&](const QVector3D &by) { return backend.storedObjects()[0].position + by; };
        backend.setTransform(line, moved({0, 3, 0}), {}, {1, 1, 1});
        const QJsonObject contacts = diffScenes(before, SceneState::of(backend)).value("contacts").toObject();
        const auto tells = [](const QJsonArray &pairs) {
            for (const QJsonValue &pair : pairs)
                if (pair.toObject().value("a").toObject().value("name") == "Beads" && pair.toObject().value("b").toObject().value("name") == "Shelf")
                    return true;
            return false;
        };
        QVERIFY2(tells(contacts.value("broken").toArray()) || tells(contacts.value("overlapsGone").toArray()), QJsonDocument(contacts).toJson().constData());
        // And that they go through their own line is never news.
        const SceneState apart = SceneState::of(backend);
        backend.setTransform(line, moved({0, -3, 0}), {}, {1, 1, 1});
        for (const QJsonValue &pair : diffScenes(apart, SceneState::of(backend)).value("contacts").toObject().value("overlapsMade").toArray())
            QVERIFY(pair.toObject().value("a").toObject().value("name") != "Line" || pair.toObject().value("b").toObject().value("name") != "Beads");
    }

    void whatIsNotComparedIsSaid() {
        Backend backend;
        QList<int> ids;
        for (int i = 0; i < 150; ++i)
            ids << backend.add("cube", {0, float(i) * 2, 0});
        const SceneState before = SceneState::of(backend);
        // Each its own way, and all of them into one another.
        for (int i = 0; i < ids.size(); ++i)
            backend.setTransform(ids[i], {i * 0.001f, 5, 0}, {0, float(i), 0}, {1, 1, 1});
        const QJsonObject diff = diffScenes(before, SceneState::of(backend));
        const int pairs = 150 * 149 / 2;
        const QJsonObject contacts = diff.value("contacts").toObject();
        QCOMPARE(contacts.value("notCompared").toInt(), pairs - int(maxComparedPairs));
        QCOMPARE(contacts.value("overlapsMade").toArray().size(), int(maxComparedPairs));
        QVERIFY(diffText(diff, 100000).contains(QString("%1 more pairs near each other weren't").arg(pairs - maxComparedPairs)));
    }
};

QTEST_GUILESS_MAIN(DiffTests)
#include "diff_tests.moc"
