// Letting things fall, or be cloth, beside a scene that goes on being worked
// on: the FallJob of the window, on its own. The physics itself is
// physics_tests'; the window's dialog and card are window_tests'.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSemaphore>
#include <QTemporaryDir>
#include <QtTest>
#include <new>

#include "backend.h"
#include "falljob.h"
#include "modifiers.h"
#include "recovery.h"
#include "scenediff.h"
#include "sceneops.h"
#include "shapekeys.h"
#include "shownscene.h"

namespace {
QJsonArray json(const char *text) { return QJsonDocument::fromJson(QByteArray(text).replace('\'', '"')).array(); }

bool apply(Backend &backend, const char *text) {
    QJsonArray results;
    QString error;
    int failedAt = -1;
    const bool ok = applyOps(backend, json(text), &results, &error, &failedAt);
    if (!ok)
        qWarning("%s", qPrintable(error));
    return ok;
}

// As a window takes an agent's edit; see LiveSession::edit().
bool applyAsAgent(Backend &backend, const char *text) {
    Backend copy;
    copy.keepNoHistory();
    copy.startFrom(backend);
    if (!apply(copy, text))
        return false;
    backend.takeFrom(copy, 1);
    return true;
}

// Two balls over a floor, with a lamp beside them, and a job that waits at its
// second step until it is let go, so what happens meanwhile happens then.
struct Falling {
    Backend backend;
    FallJob job;
    QSemaphore begun, go;
    bool holds = true;

    explicit Falling(const char *scene = "[{'op': 'scene', 'first': 1, 'last': 30, 'fps': 24},"
                                         " {'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.5, 0], 'scale': [10, 1, 10]},"
                                         " {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 2, 0]},"
                                         " {'op': 'add', 'kind': 'sphere', 'name': 'Other', 'position': [3, 2, 0]},"
                                         " {'op': 'add', 'kind': 'point', 'name': 'Lamp', 'position': [0, 5, 0]}]") {
        Backend made;
        if (apply(made, scene))
            backend.startWith(SceneState::of(made));
        job.setScene(&backend);
        job.onStep = [this, steps = std::make_shared<int>(0)](double) {
            if (++*steps != 2 || !holds)
                return;
            begun.release();
            go.acquire();
        };
    }
    ~Falling() { go.release(100); }

    int id(const char *name) const { return backend.named(name).value(0, -1); }
    const SceneObject &object(const char *name) const { return backend.storedObjects()[backend.rowOf(id(name))]; }
    bool start(const char *kind = "simulate", const QStringList &names = {"Ball", "Other"}, QVariantMap choices = {}) {
        QVariantList ids;
        for (const QString &name : names)
            ids << id(qPrintable(name));
        choices.insert("kind", kind);
        choices.insert("ids", ids);
        if (!choices.contains("made"))
            choices.insert("made", QByteArray(kind) == "simulate" ? "wood" : "cotton");
        return job.begin(choices);
    }
    // Until it is in the middle of its work.
    bool underWay() { return begun.tryAcquire(1, 60000); }
    bool ends(const QString &state) {
        go.release(100);
        const bool ended = QTest::qWaitFor([&] { return job.state() != "working"; }, 120000);
        if (ended && job.state() == state)
            return true;
        qWarning("%s: %s", qPrintable(job.state()), qPrintable(job.trouble().value("text").toString() + job.trouble().value("names").toStringList().join(", ")));
        return false;
    }
};
} // namespace

class FallJobTests : public QObject {
    Q_OBJECT

private slots:
    // The operation's own result, as one step, and no change to look over.
    void itIsTheOperation() {
        Falling f;
        f.holds = false;
        Backend other;
        other.startWith(SceneState::of(f.backend));
        QVERIFY(apply(other, "[{'op': 'simulate', 'objects': ['Ball', 'Other'], 'made': 'wood', 'from': 1, 'to': 30}]"));
        const auto before = f.backend.storedObjects();
        QSignalSpy progress(&f.job, &FallJob::progressChanged);
        QVERIFY(f.start());
        QCOMPARE(f.job.state(), QString("working"));
        QVERIFY(!f.start());
        QVERIFY(f.ends("done"));
        QVERIFY(progress.size() > 5);
        QVERIFY(!f.object("Ball").tracks.isEmpty());
        QCOMPARE(f.backend.storedObjects(), other.storedObjects());
        QVERIFY(!f.job.stale());
        QVERIFY(f.job.result().contains("simulated"));
        QVERIFY(f.backend.dirty());
        QVERIFY(f.backend.change().isEmpty());
        f.backend.undo();
        QCOMPARE(f.backend.storedObjects(), before);
        QVERIFY(!f.backend.canUndo());
    }

    void stoppedItLeavesNothing() {
        Falling f;
        const auto before = f.backend.storedObjects();
        QVERIFY(f.start());
        QVERIFY(f.underWay());
        f.job.stop();
        QCOMPARE(f.job.state(), QString());
        f.go.release(100);
        QTest::qWait(300);
        QCOMPARE(f.job.state(), QString());
        QCOMPARE(f.backend.storedObjects(), before);
        QVERIFY(!f.backend.canUndo());
        // And it can begin anew.
        QVERIFY(f.job.again());
        QVERIFY(f.ends("done"));
    }

    // What was done beside it stays, and what is laid in is one step on top.
    void theSceneGoesOnBesideIt() {
        Falling f;
        QVERIFY(f.start());
        QVERIFY(f.underWay());
        QVERIFY(applyAsAgent(f.backend, "[{'op': 'set', 'object': 'Lamp', 'position': [1, 6, 0]}, {'op': 'set', 'object': 'Ball', 'color': '#ff0000', 'roughness': 0.9},"
                                        " {'op': 'add', 'kind': 'point', 'name': 'New'}]"));
        const auto then = f.backend.storedObjects();
        QVERIFY(f.ends("done"));
        QVERIFY(!f.job.stale());
        QVERIFY(!f.object("Ball").tracks.isEmpty() && !f.object("Other").tracks.isEmpty());
        QCOMPARE(f.object("Ball").color, QColor("#ff0000"));
        QCOMPARE(f.object("Lamp").position, QVector3D(1, 6, 0));
        QVERIFY(f.id("New") > 0);
        f.backend.undo();
        QCOMPARE(f.backend.storedObjects(), then);
    }

    // One of two moved: neither gets any keys.
    void itIsAllOrNothing() {
        Falling f;
        QVERIFY(f.start());
        QVERIFY(f.underWay());
        QVERIFY(applyAsAgent(f.backend, "[{'op': 'set', 'object': 'Other', 'position': [4, 2, 0]}]"));
        const auto then = f.backend.storedObjects();
        QVERIFY(f.ends("dropped"));
        QCOMPARE(f.backend.storedObjects(), then);
        QCOMPARE(f.job.trouble().value("names").toStringList(), QStringList{"Other"});
        // Again is with the scene as it is now.
        f.holds = false;
        QVERIFY(f.job.again());
        QVERIFY(f.ends("done"));
        QVERIFY(!f.object("Ball").tracks.isEmpty() && !f.object("Other").tracks.isEmpty());

        // Taken away, the same.
        Falling gone;
        QVERIFY(gone.start());
        QVERIFY(gone.underWay());
        QVERIFY(applyAsAgent(gone.backend, "[{'op': 'remove', 'object': 'Other'}]"));
        QVERIFY(gone.ends("dropped"));
        QVERIFY(gone.object("Ball").tracks.isEmpty());
    }

    // An agent that lets the same things fall isn't kept waiting, and its is kept.
    void anAgentsIsKept() {
        Falling f;
        QVERIFY(f.start());
        QVERIFY(f.underWay());
        QVERIFY(applyAsAgent(f.backend, "[{'op': 'simulate', 'objects': ['Ball'], 'made': 'rubber'}]"));
        const auto then = f.backend.storedObjects();
        QVERIFY(!f.object("Ball").tracks.isEmpty());
        QVERIFY(f.ends("dropped"));
        QCOMPARE(f.backend.storedObjects(), then);
    }

    void whatItLandsOnMayHaveChanged() {
        for (const char *change : {"[{'op': 'set', 'object': 'Floor', 'position': [0, -1, 0]}]", "[{'op': 'remove', 'object': 'Floor'}]",
                                   "[{'op': 'scene', 'last': 40}]", "[{'op': 'set', 'object': 'Floor', 'visible': false}]", "[{'op': 'add', 'kind': 'cube', 'position': [0, 1, 0]}]"}) {
            Falling f;
            QVERIFY(f.start());
            QVERIFY(f.underWay());
            QVERIFY(applyAsAgent(f.backend, change));
            QVERIFY(f.ends("done"));
            QVERIFY2(f.job.stale(), change);
            QVERIFY(!f.object("Ball").tracks.isEmpty());
        }
        // What it lands on goes by others: by its parent, or by what its formulas read.
        for (const char *by : {"{'op': 'parent', 'object': 'Floor', 'parent': 'Lamp'}",
                               "{'op': 'drive', 'object': 'Floor', 'reads': {'up': {'object': 'Lamp', 'channel': 'position.y'}}, 'drives': {'position.y': 'up - 5.5'}}"})
            for (const bool moved : {true, false}) {
                Falling f;
                QVERIFY(applyAsAgent(f.backend, qPrintable(QString("[%1]").arg(by))));
                QVERIFY(f.start());
                QVERIFY(f.underWay());
                QVERIFY(applyAsAgent(f.backend, moved ? "[{'op': 'set', 'object': 'Lamp', 'position': [0, 7, 0]}]" : "[{'op': 'set', 'object': 'Lamp', 'color': '#ff0000'}]"));
                QVERIFY(f.ends("done"));
                QCOMPARE(f.job.stale(), moved);
            }
        // Only what it was told to land on counts, where it was told.
        Falling f;
        QVERIFY(f.start("simulate", {"Ball"}, {{"hits", QVariantList{f.id("Floor")}}}));
        QVERIFY(f.underWay());
        QVERIFY(applyAsAgent(f.backend, "[{'op': 'set', 'object': 'Other', 'position': [5, 1, 0]}]"));
        QVERIFY(f.ends("done"));
        QVERIFY(!f.job.stale());
    }

    // Saved in the middle: saved without it, and unsaved again once it is in.
    void savedMeanwhile() {
        Falling f;
        QTemporaryDir dir;
        QVERIFY(f.start());
        QVERIFY(f.underWay());
        QVERIFY(f.backend.saveAs(dir.filePath("s.omablend")));
        QVERIFY(!f.backend.dirty());
        Backend saved;
        QVERIFY(saved.open(dir.filePath("s.omablend")));
        for (const SceneObject &object : saved.storedObjects())
            QVERIFY(object.tracks.isEmpty());
        QVERIFY(f.ends("done"));
        QVERIFY(f.backend.dirty());
    }

    void itWaitsForThePerson() {
        Falling f;
        QVERIFY(f.start());
        QVERIFY(f.underWay());
        f.backend.select(f.id("Floor"));
        f.backend.setEditing(true);
        QVERIFY(f.ends("waiting"));
        QVERIFY(f.object("Ball").tracks.isEmpty());
        f.job.setHeld(true);
        f.backend.setEditing(false);
        QTest::qWait(50);
        QCOMPARE(f.job.state(), QString("waiting"));
        f.job.setHeld(false);
        QTRY_COMPARE(f.job.state(), QString("done"));
        QVERIFY(!f.object("Ball").tracks.isEmpty());
        // One stopped while it waits never goes in.
        Falling stopped;
        stopped.job.setHeld(true);
        QVERIFY(stopped.start());
        QVERIFY(stopped.underWay());
        QVERIFY(stopped.ends("waiting"));
        stopped.job.stop();
        stopped.job.setHeld(false);
        QTest::qWait(50);
        QVERIFY(stopped.object("Ball").tracks.isEmpty());
    }

    void anotherSceneEndsIt() {
        Falling f;
        QVERIFY(f.start());
        QVERIFY(f.underWay());
        f.backend.newScene();
        QCOMPARE(f.job.state(), QString());
        f.go.release(100);
        QTest::qWait(300);
        QCOMPARE(f.backend.count(), 0);
        QVERIFY(!f.job.again());
        // One that ends as the window does is waited for.
        Falling closed;
        QVERIFY(closed.start());
        QVERIFY(closed.underWay());
    }

    void outOfMemory() {
        Falling f;
        const auto before = f.backend.storedObjects();
        f.job.onStep = [](double) { throw std::bad_alloc(); };
        QVERIFY(f.start());
        QVERIFY(f.ends("failed"));
        QCOMPARE(f.job.trouble().value("kind").toString(), QString("memory"));
        QCOMPARE(f.backend.storedObjects(), before);
    }

    // Unsaved work is on the disk before the first step.
    void aCopyIsKeptFirst() {
        Falling f;
        QTemporaryDir dir;
        Recovery recovery(&f.backend, dir.path(), 600000);
        f.job.setBefore([&](const std::function<void()> &then) { recovery.keepNow(then); });
        const auto copies = [&] { return QDir(dir.path()).entryList({"*.json"}).size(); };
        bool there = false;
        f.job.onStep = [&](double) { there = there || copies() == 1; };
        f.backend.select(f.id("Lamp"));
        f.backend.add("cube", {5, 0, 0});
        QCOMPARE(copies(), 0);
        QVERIFY(f.start());
        QVERIFY(f.ends("done"));
        QVERIFY(there);
        // With nothing unsaved there is nothing to keep, and it goes at once.
        QVERIFY(f.backend.saveAs(dir.filePath("s.omablend")));
        QVERIFY(f.job.again());
        QVERIFY(f.ends("done"));
    }

    // Each refusal the window can bring about says of what kind it is.
    void whatIsWrongHasAKind() {
        const auto kindOf = [](const char *scene, const char *kind, const QVariantMap &choices = {}) {
            Falling f(scene);
            f.holds = false;
            if (!f.start(kind, {"It"}, choices) || !f.ends("failed"))
                return QString("not refused");
            const QVariantMap trouble = f.job.trouble();
            return trouble.value("text").toString().isEmpty() ? QString("no words") : trouble.value("kind").toString();
        };
        QCOMPARE(kindOf("[{'op': 'add', 'kind': 'point', 'name': 'It'}]", "simulate"), QString("nothing"));
        QCOMPARE(kindOf("[{'op': 'add', 'kind': 'point', 'name': 'It'}]", "drape"), QString("nothing"));
        QCOMPARE(kindOf("[{'op': 'add', 'kind': 'cube', 'name': 'Up'}, {'op': 'add', 'kind': 'cube', 'name': 'It'}, {'op': 'parent', 'object': 'It', 'parent': 'Up'},"
                        " {'op': 'key', 'object': 'Up', 'frame': 1, 'channel': 'position', 'value': [0, 0, 0]}, {'op': 'key', 'object': 'Up', 'frame': 9, 'channel': 'position', 'value': [1, 0, 0]}]", "simulate"), QString("carried"));
        QCOMPARE(kindOf("[{'op': 'add', 'kind': 'plane', 'name': 'It'}, {'op': 'modifier', 'object': 'It', 'type': 'array'}]", "drape"), QString("modifiers"));
        QCOMPARE(kindOf("[{'op': 'add', 'kind': 'cube', 'name': 'It'}, {'op': 'drive', 'object': 'It', 'drives': {'rotation.y': 'frame * 3'}}]", "simulate"), QString("driven"));
        QCOMPARE(kindOf("[{'op': 'add', 'kind': 'cube', 'name': 'It'}]", "simulate", {{"from", 1}, {"to", 90000}}), QString("frames"));
    }

    // Cloth: held where the window says, and its shapes come with their keys.
    void aCurtainAndACover() {
        const char *hung = "[{'op': 'scene', 'first': 1, 'last': 30, 'fps': 24},"
                           " {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 3, 0], 'rotation': [90, 0, 0], 'scale': [2, 1, 2]}]";
        for (const char *pins : {"edge", "corners"}) {
            Falling f(hung);
            f.holds = false;
            QVERIFY(f.start("cloth", {"Cloth"}, {{"pins", pins}, {"detail", 10}, {"wind", QVector3D(0, 0, 5)}}));
            QVERIFY(f.ends("done"));
            const SceneObject &cloth = f.object("Cloth");
            QCOMPARE(cloth.mesh.shapes.size(), cloth.tracks.size());
            QCOMPARE(cloth.tracks.size(), 29);
            const QVariantMap told = f.job.result().value("cloth").toList().value(0).toMap();
            const int pinned = told.value("pinned").toInt();
            QVERIFY2(QByteArray(pins) == "corners" ? pinned == 2 : pinned > 8, qPrintable(QString("%1 %2").arg(pins).arg(pinned)));
        }
        // Moved while it was worked out: no shapes, and no keys.
        Falling moved(hung);
        QVERIFY(moved.start("cloth", {"Cloth"}, {{"pins", "edge"}, {"detail", 10}}));
        QVERIFY(moved.underWay());
        QVERIFY(applyAsAgent(moved.backend, "[{'op': 'set', 'object': 'Cloth', 'position': [0, 9, 0]}]"));
        QVERIFY(moved.ends("dropped"));
        QVERIFY(moved.object("Cloth").mesh.shapes.isEmpty() && moved.object("Cloth").tracks.isEmpty());
        // Again, it is held by its edge where that is now.
        QVERIFY(moved.job.again());
        QVERIFY(moved.ends("done"));
        QVERIFY(moved.job.result().value("cloth").toList().value(0).toMap().value("pinned").toInt() > 8);

        // Laid over a thing, with a roughness given meanwhile, which stays.
        Falling laid("[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 0.5, 0]},"
                     " {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 1.2, 0], 'scale': [2, 1, 2]}]");
        QVERIFY(laid.start("drape", {"Cloth"}, {{"detail", 15}}));
        QVERIFY(laid.underWay());
        QVERIFY(applyAsAgent(laid.backend, "[{'op': 'set', 'object': 'Cloth', 'roughness': 0.9}]"));
        QVERIFY(laid.ends("done"));
        QVERIFY(laid.object("Cloth").mesh.vertices.size() > 100);
        QCOMPARE(laid.object("Cloth").material.roughness, 0.9f);
        QCOMPARE(laid.object("Cloth").material.shading, Shading::Smooth);
    }

    // The scene edited, played and looked at in full while the thread works on
    // its copy, which shares its meshes and all that is worked out from them.
    // Run it under the thread sanitizer (OMABLEND_SANITIZE=thread) too.
    void besideASceneInUse() {
        Falling f("[{'op': 'scene', 'first': 1, 'last': 40, 'fps': 24},"
                  " {'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.5, 0], 'scale': [10, 1, 10]},"
                  " {'op': 'add', 'kind': 'cube', 'name': 'Mill', 'position': [-3, 1, 0]},"
                  " {'op': 'key', 'object': 'Mill', 'frame': 1, 'channel': 'rotation', 'value': [0, 0, 0]}, {'op': 'key', 'object': 'Mill', 'frame': 40, 'channel': 'rotation', 'value': [0, 0, 90]},"
                  " {'op': 'text', 'name': 'Words', 'string': 'falls', 'position': [2, 1, 2]},"
                  " {'op': 'modifier', 'object': 'Words', 'type': 'bevel'},"
                  " {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 2, 0]},"
                  " {'op': 'modifier', 'object': 'Ball', 'type': 'subdivision', 'levels': 2},"
                  " {'op': 'add', 'kind': 'torus', 'name': 'Other', 'position': [0.2, 4, 0]},"
                  " {'op': 'modifier', 'object': 'Other', 'type': 'subdivision', 'levels': 2},"
                  " {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [2, 3, 2], 'scale': [2, 1, 2]}]");
        f.holds = false;
        for (const char *kind : {"simulate", "cloth", "drape"}) {
            const bool solid = QByteArray(kind) == "simulate";
            QVERIFY(f.start(kind, solid ? QStringList{"Ball", "Other"} : QStringList{"Cloth"}, {{"detail", 20}, {"from", 1}, {"to", 40}}));
            int turns = 0;
            for (; f.job.state() == "working" && turns < 100000; ++turns) {
                f.backend.setCurrentFrame(1 + turns % 40);
                for (const SceneObject &object : f.backend.objects())
                    if (object.hasMesh())
                        QVERIFY(!evaluatedMesh(object).vertices.isEmpty());
                if (turns % 5 == 0)
                    f.backend.setColor(f.id("Mill"), QColor::fromHsv(turns % 360, 200, 200));
                if (turns % 7 == 0)
                    QVERIFY(apply(f.backend, f.object("Mill").modifiers.isEmpty() ? "[{'op': 'modifier', 'object': 'Mill', 'type': 'subdivision', 'levels': 1}]"
                                                                                  : "[{'op': 'modifier', 'object': 'Mill', 'index': 0, 'remove': true}]"));
                if (turns % 7 == 3)
                    f.backend.undo();
                if (turns % 11 == 0)
                    diffScenes(SceneState::of(f.backend), SceneState::of(f.backend));
                QCoreApplication::processEvents();
            }
            QVERIFY(turns > 1);
            QTRY_VERIFY(f.job.state() != "working" && f.job.state() != "waiting");
            QVERIFY2(f.job.state() == "done", qPrintable(QString("%1 in %2 turns: %3").arg(kind).arg(turns).arg(f.job.trouble().value("names").toStringList().join(", "))));
        }
    }
};

QTEST_MAIN(FallJobTests)
#include "falljob_tests.moc"
