// Two versions of a scene brought together (scenemerge.h), and the variants
// beside a scene that are taken back that way (variants.h).

#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>

#include "livesession.h"
#include "scenefile.h"
#include "sceneops.h"
#include "variantboard.h"
#include "variants.h"

namespace {
QByteArray json(const char *text) { return QByteArray(text).replace('\'', '"'); }

const SceneObject *named(const SceneState &state, const QString &name) {
    for (const SceneObject &object : state.objects)
        if (object.name == name)
            return &object;
    return nullptr;
}

// A scene, and copies of it that go their own ways.
struct Scene {
    Backend backend;
    Scene() { backend.keepNoHistory(); }
    explicit Scene(const Scene &from) : Scene() { backend.startFrom(from.backend); }
    SceneState state() const { return SceneState::of(backend); }
    QString edit(const QByteArray &ops) {
        QJsonArray results;
        QString error;
        int failed = -1;
        applyOps(backend, QJsonDocument::fromJson(ops).array(), &results, &error, &failed);
        return error;
    }
};
#define EDIT(scene, ops) QCOMPARE((scene).edit(json(ops)), QString())

// The scene as a file has it: whatever the merge made must be one that opens
// again as the same.
QByteArray fileOf(const SceneState &state) {
    return sceneToJson(state.objects, state.render, state.timing, {}, {}, state.collections, state.rules);
}
QString problemOf(const SceneState &state) {
    QVector<SceneObject> objects;
    SceneError error;
    RenderSettings render;
    Timing timing;
    Collections collections;
    Rules rules;
    if (!sceneFromJson(fileOf(state), &objects, &error, &render, &timing, nullptr, nullptr, &collections, &rules))
        return QString("doesn't open: %1 %2").arg(int(error.kind)).arg(error.args.join(", "));
    if (sceneToJson(objects, render, timing, {}, {}, collections, rules) != fileOf(state))
        return "opens as another";
    return {};
}
bool same(const SceneState &a, const SceneState &b) { return diffScenes(a, b, false).value("same").toBool() && a.rules == b.rules; }

struct Run {
    int code;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};
Run run(const QStringList &arguments, const QByteArray &input = {}) {
    QProcess process;
    process.start(qEnvironmentVariable("OMABLEND"), arguments);
    process.write(input);
    process.closeWriteChannel();
    // While it asks a window, the window here must answer.
    if (!QTest::qWaitFor([&] { return process.state() == QProcess::NotRunning; }, 30000))
        return {-1, {}, "no end"};
    return {process.exitCode(), process.readAllStandardOutput(), process.readAllStandardError()};
}
} // namespace

class VariantsTests : public QObject {
    Q_OBJECT
    std::unique_ptr<QTemporaryDir> m_dir, m_runtime;

private slots:
    void init() {
        m_dir = std::make_unique<QTemporaryDir>();
        m_runtime = std::make_unique<QTemporaryDir>();
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(m_runtime->path()));
        // Dropped variants go to this trash, not to the person's.
        qputenv("XDG_DATA_HOME", QFile::encodeName(m_runtime->filePath("data")));
    }

    void eachSidesOwnChangesAreKept() {
        Scene base;
        EDIT(base, "[{'op': 'add', 'kind': 'cube', 'name': 'Chair'}, {'op': 'add', 'kind': 'sphere', 'name': 'Lamp'}, {'op': 'add', 'kind': 'cone', 'name': 'Old'}]");
        Scene mine(base), theirs(base);
        EDIT(mine, "[{'op': 'set', 'object': 'Chair', 'position': [3, 0, 0]}, {'op': 'add', 'kind': 'torus', 'name': 'Mine'}]");
        EDIT(theirs, "[{'op': 'set', 'object': 'Chair', 'color': '#ff0000', 'name': 'Seat'}, {'op': 'remove', 'object': 'Old'},"
                     " {'op': 'add', 'kind': 'cube', 'name': 'Theirs', 'parent': 'Lamp'}]");
        const MergeResult merged = mergeScenes(base.state(), mine.state(), theirs.state());
        QVERIFY(merged.conflicts.isEmpty());
        QCOMPARE(problemOf(merged.scene), QString());
        const SceneObject *seat = named(merged.scene, "Seat");
        QVERIFY(seat);
        QCOMPARE(seat->position, QVector3D(3, 0, 0));
        QCOMPARE(seat->color, QColor("#ff0000"));
        QVERIFY(!named(merged.scene, "Old") && named(merged.scene, "Mine"));
        QCOMPARE(named(merged.scene, "Theirs")->parent, named(merged.scene, "Lamp")->id);
    }

    void aGroundThatIsForgottenIsTold() {
        const QString path = m_dir->filePath("s.omablend");
        {
            Scene base;
            EDIT(base, "[{'op': 'add', 'kind': 'cube', 'name': 'Land', 'scale': [9, 1, 9]}, {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 0.5, 0]},"
                       " {'op': 'key', 'object': 'Box', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0.5, 0]}, {'frame': 9, 'value': [2, 0.5, 0]}]},"
                       " {'op': 'ground', 'object': 'Box', 'on': ['Land']}]");
            QVERIFY(base.backend.saveAs(path));
        }
        QCOMPARE(run({"variant", "new", path, "turned"}).code, 0);
        const QString variant = m_dir->filePath("s.variants/turned.omablend");
        QCOMPARE(run({"edit", variant}, json("[{'op': 'key', 'object': 'Box', 'channel': 'rotation', 'frame': 5, 'value': [0, 20, 0]}]")).code, 0);
        QCOMPARE(run({"edit", path}, json("[{'op': 'ground', 'object': 'Box', 'on': ['Land'], 'level': 0.2}]")).code, 0);
        const Run dry = run({"variant", "take", path, "turned", "--dry-run", "--json"});
        QCOMPARE(dry.code, 0);
        QVERIFY(dry.json()["conflicts"].toArray().isEmpty());
        QCOMPARE(dry.json()["ungrounded"][0]["name"].toString(), QString("Box"));
        const Run taken = run({"variant", "take", path, "turned"});
        QCOMPARE(taken.code, 0);
        QVERIFY2(taken.out.contains("\"Box\"") && taken.out.contains("no longer remembered"), taken.out.constData());
        const Run undone = run({"edit", path}, json("[{'op': 'ground', 'object': 'Box', 'undo': true}]"));
        QVERIFY2(undone.code == 1 && undone.err.contains("not been put on the ground"), undone.err.constData());
    }

    void whatBothChangedIsTold() {
        Scene base;
        EDIT(base, "[{'op': 'add', 'kind': 'cube', 'name': 'Chair'}, {'op': 'add', 'kind': 'sphere', 'name': 'Lamp'}]");
        Scene mine(base), theirs(base);
        EDIT(mine, "[{'op': 'set', 'object': 'Chair', 'position': [3, 0, 0]}, {'op': 'remove', 'object': 'Lamp'}]");
        EDIT(theirs, "[{'op': 'set', 'object': 'Chair', 'position': [5, 0, 0]}, {'op': 'set', 'object': 'Lamp', 'color': '#00ff00'}]");
        MergeResult merged = mergeScenes(base.state(), mine.state(), theirs.state());
        QCOMPARE(conflictsText(merged.conflicts), "Chair: position; Lamp: removed");
        QVERIFY(same(merged.scene, mine.state()));
        MergeOptions options;
        options.preferTheirs = true;
        merged = mergeScenes(base.state(), mine.state(), theirs.state(), options);
        QCOMPARE(merged.conflicts.size(), 2);
        QCOMPARE(named(merged.scene, "Chair")->position, QVector3D(5, 0, 0));
        QVERIFY(named(merged.scene, "Lamp"));
        // Both the same way is no conflict.
        QVERIFY(mergeScenes(base.state(), mine.state(), mine.state()).conflicts.isEmpty());
    }

    void sharingHolds() {
        Scene base;
        EDIT(base, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'duplicate', 'object': 'A', 'name': 'B', 'linked': true}]");
        const auto shares = [](const SceneState &state, const char *a, const char *b) { return named(state, a)->materialId == named(state, b)->materialId; };
        QVERIFY(shares(base.state(), "A", "B"));
        Scene mine(base), theirs(base);
        EDIT(mine, "[{'op': 'duplicate', 'object': 'A', 'name': 'C', 'linked': true}]");
        EDIT(theirs, "[{'op': 'set', 'object': 'A', 'color': '#ff0000'}]");
        // One made here of what was changed there follows it.
        MergeResult merged = mergeScenes(base.state(), mine.state(), theirs.state());
        QCOMPARE(named(merged.scene, "C")->color, QColor("#ff0000"));
        QVERIFY(shares(merged.scene, "A", "C") && shares(merged.scene, "A", "B"));
        QCOMPARE(problemOf(merged.scene), QString());
        // Taken for one alone, it parts from the others, which stay.
        MergeOptions options;
        options.only = {named(base.state(), "A")->key};
        merged = mergeScenes(base.state(), mine.state(), theirs.state(), options);
        QCOMPARE(named(merged.scene, "A")->color, QColor("#ff0000"));
        QCOMPARE(named(merged.scene, "B")->color, named(base.state(), "B")->color);
        QVERIFY(!shares(merged.scene, "A", "B") && shares(merged.scene, "B", "C"));
        QCOMPARE(problemOf(merged.scene), QString());
    }

    void parentsNeverGoRound() {
        Scene base;
        EDIT(base, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'B'}]");
        Scene mine(base), theirs(base);
        EDIT(mine, "[{'op': 'set', 'object': 'A', 'parent': 'B'}]");
        EDIT(theirs, "[{'op': 'set', 'object': 'B', 'parent': 'A'}]");
        const MergeResult merged = mergeScenes(base.state(), mine.state(), theirs.state());
        QCOMPARE(problemOf(merged.scene), QString());
        QVERIFY(!merged.conflicts.isEmpty());
    }

    // Whatever was done on either side: with one side untouched the merge is
    // the other, and with both it is a scene that opens again as the same.
    void anyTwoComeTogether() {
        for (quint32 seed = 1; seed <= 150; ++seed) {
            QRandomGenerator random(seed);
            int made = 0;
            const auto change = [&](Scene &scene, int steps) {
                for (int i = 0; i < steps; ++i) {
                    Backend &b = scene.backend;
                    const QVector<SceneObject> objects = b.storedObjects();
                    const auto any = [&] { return objects[random.bounded(int(objects.size()))].id; };
                    const float x = float(random.bounded(100)) / 10;
                    switch (objects.size() < 3 ? 0 : random.bounded(11)) {
                    case 0: b.rename(b.add(random.bounded(2) ? "cube" : "camera", {x, 0, 0}), QString("New %1").arg(++made)); break;
                    case 1: b.remove(any()); break;
                    case 2: b.setTransform(any(), {x, x, 0}, {0, x, 0}, {1, 1, 1}); break;
                    case 3: b.setColors({any()}, QColor::fromHsv(random.bounded(360), 200, 200)); break;
                    case 4: b.rename(any(), QString("Named %1").arg(random.bounded(1000))); break;
                    case 5: b.setParent({any()}, any()); break;
                    case 6: b.setCollection({any()}, b.addCollection(QString("Group %1").arg(random.bounded(5)))); break;
                    case 7: b.setMaterial({any()}, "metallic", x / 10); break;
                    case 8: QCOMPARE(scene.edit(QString("[{\"op\": \"duplicate\", \"object\": %1, \"linked\": true}]").arg(random.bounded(int(objects.size()))).toUtf8()), QString()); break;
                    case 9: QCOMPARE(scene.edit(QString("[{\"op\": \"rule\", \"rule\": \"top\", \"is\": %2, \"object\": %1}]").arg(random.bounded(int(objects.size()))).arg(x).toUtf8()), QString()); break;
                    case 10: b.setVisible(any(), random.bounded(2)); break;
                    }
                }
            };
            Scene base;
            change(base, 12);
            Scene mine(base), theirs(base);
            change(mine, 6);
            change(theirs, 6);
            const QByteArray at = "seed " + QByteArray::number(seed);
            QVERIFY2(same(mergeScenes(base.state(), base.state(), theirs.state()).scene, theirs.state()), at);
            QVERIFY2(same(mergeScenes(base.state(), mine.state(), base.state()).scene, mine.state()), at);
            for (const bool prefer : {false, true}) {
                MergeOptions options;
                options.preferTheirs = prefer;
                const SceneState merged = mergeScenes(base.state(), mine.state(), theirs.state(), options).scene;
                QVERIFY2(problemOf(merged).isEmpty(), at + ": " + problemOf(merged).toUtf8());
                // Taken again with nothing new, it changes nothing and asks nothing.
                const SceneState taken = theirs.state();
                options.taken = &taken;
                options.preferTheirs = false;
                if (prefer) {
                    const MergeResult again = mergeScenes(base.state(), merged, theirs.state(), options);
                    QVERIFY2(same(again.scene, merged), at + ": again: " + diffText(diffScenes(merged, again.scene, false)).toUtf8());
                }
            }
            // Of some objects only, no other changes.
            MergeOptions some;
            some.only = {theirs.state().objects[0].key};
            const SceneState part = mergeScenes(base.state(), mine.state(), theirs.state(), some).scene;
            QVERIFY2(problemOf(part).isEmpty(), at + ": " + problemOf(part).toUtf8());
            const QJsonObject diff = diffScenes(mine.state(), part, false);
            for (const char *list : {"added", "removed", "changed"})
                for (const QJsonValue &one : diff.value(QLatin1String(list)).toArray())
                    QVERIFY2(some.only.contains(one.toObject().value("id").toString()), at + ": " + diffText(diff).toUtf8());
        }
    }

    void aVariantFromTheCommandLine() {
        const QString scene = m_dir->filePath("room.omablend"), cosy = m_dir->filePath("room.variants/cosy.omablend");
        QCOMPARE(run({"edit", scene, "--new"}, json("[{'op': 'add', 'kind': 'cube', 'name': 'Sofa'}, {'op': 'add', 'kind': 'sphere', 'name': 'Lamp'}]")).code, 0);
        Run made = run({"variant", "new", scene, "cosy", "--note", "Warmer", "--json"});
        QCOMPARE(made.code, 0);
        QCOMPARE(made.json().value("variant").toObject().value("file").toString(), cosy);
        const QString picture = m_dir->filePath("compare.png");
        QVERIFY(QFile::link(cosy, picture));
        QVERIFY(run({"variant", "look", scene, picture}).err.contains("over variant"));
        const QString old = m_dir->filePath("old.png");
        QVERIFY(QFile::link(m_dir->filePath("room.variants/.begun/cosy.omablend"), old));
        QVERIFY(run({"variant", "look", scene, old}).err.contains("over variant"));
        QVERIFY(run({"variant", "new", scene, "cosy"}).err.contains("already"));
        QVERIFY(run({"variant", "new", scene, "../out"}).err.contains("can't name"));
        QVERIFY(run({"variant", "new", cosy, "more"}).err.contains("itself a variant"));

        QCOMPARE(run({"edit", cosy}, json("[{'op': 'set', 'object': 'Sofa', 'color': '#aa3322'}, {'op': 'set', 'object': 'Lamp', 'move': [1, 0, 0]}]")).code, 0);
        QCOMPARE(run({"edit", scene}, json("[{'op': 'set', 'object': 'Sofa', 'move': [0, 0, 2]}]")).code, 0);
        const QJsonObject listed = run({"variant", "list", scene, "--json"}).json().value("variants").toArray().at(0).toObject();
        QCOMPARE(listed.value("note").toString(), "Warmer");
        QCOMPARE(listed.value("changes").toObject().value("summary").toString(), "recoloured 1, moved 1, 1 overlap gone");

        QByteArray was;
        const auto bytes = [&] {
            QFile file(scene);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        was = bytes();
        QCOMPARE(run({"variant", "take", scene, "cosy", "--dry-run"}).code, 0);
        QVERIFY(run({"variant", "diff", scene, "cosy"}).out.contains("ecoloured 1"));
        QCOMPARE(bytes(), was);
        QCOMPARE(run({"variant", "take", scene, "cosy", "--only", "Sofa"}).code, 0);
        Backend now;
        QVERIFY(now.open(scene));
        QCOMPARE(now.storedObjects()[0].color, QColor("#aa3322"));
        QCOMPARE(now.storedObjects()[0].position.z(), 2.0f);
        const float x = now.storedObjects()[1].position.x();

        // Worked on after it was taken, it is taken again without a question.
        QCOMPARE(run({"edit", cosy}, json("[{'op': 'set', 'object': 'Sofa', 'color': '#2233aa'}]")).code, 0);
        const Run again = run({"variant", "take", scene, "cosy"});
        QVERIFY2(again.code == 0, again.err);
        QVERIFY(now.open(scene));
        QCOMPARE(now.storedObjects()[0].color, QColor("#2233aa"));
        QCOMPARE(now.storedObjects()[1].position.x(), x + 1);

        // Both changed one thing.
        QCOMPARE(run({"edit", cosy}, json("[{'op': 'set', 'object': 'Lamp', 'position': [9, 0, 0]}]")).code, 0);
        QCOMPARE(run({"edit", scene}, json("[{'op': 'set', 'object': 'Lamp', 'position': [7, 0, 0]}]")).code, 0);
        was = bytes();
        const Run asked = run({"variant", "take", scene, "cosy", "--json"});
        QCOMPARE(asked.code, 1);
        QCOMPARE(asked.json().value("conflicts").toArray().at(0).toObject().value("field").toString(), "position");
        QCOMPARE(bytes(), was);
        const Run update = run({"variant", "update", scene, "cosy", "--prefer", "scene"});
        QVERIFY2(update.code == 0, update.err);
        Backend variant;
        QVERIFY(variant.open(cosy));
        QCOMPARE(variant.storedObjects()[1].position.x(), 7.0f);
        QVERIFY(run({"variant", "diff", scene, "cosy"}).out.contains("Nothing changed"));

        QCOMPARE(run({"variant", "drop", scene, "cosy"}).code, 0);
        QVERIFY(!QFileInfo::exists(m_dir->filePath("room.variants")));
        QVERIFY(run({"variant", "take", scene, "cosy"}).err.contains("no variant"));
    }

    void aVariantOfAVariantKeepsItsChanges() {
        const QString scene = m_dir->filePath("room.omablend");
        QCOMPARE(run({"edit", scene, "--new"}, json("[{'op': 'add', 'kind': 'cube', 'name': 'Sofa'}]")).code, 0);
        QCOMPARE(run({"variant", "new", scene, "one"}).code, 0);
        QCOMPARE(run({"edit", m_dir->filePath("room.variants/one.omablend")}, json("[{'op': 'add', 'kind': 'cone', 'name': 'Tree'}]")).code, 0);
        QCOMPARE(run({"variant", "new", scene, "two", "--from", "one"}).code, 0);
        QCOMPARE(run({"variant", "take", scene, "two"}).code, 0);
        Backend now;
        QVERIFY(now.open(scene));
        QCOMPARE(now.count(), 2);
    }

    void aMustRuleHoldsThroughATake() {
        const QString scene = m_dir->filePath("room.omablend");
        QCOMPARE(run({"edit", scene, "--new"}, json("[{'op': 'add', 'kind': 'cube', 'name': 'Sofa', 'position': [0, 0.5, 0]}]")).code, 0);
        QCOMPARE(run({"variant", "new", scene, "up"}).code, 0);
        QCOMPARE(run({"edit", m_dir->filePath("room.variants/up.omablend")}, json("[{'op': 'set', 'object': 'Sofa', 'move': [0, 2, 0]}]")).code, 0);
        QCOMPARE(run({"variant", "take", scene, "up", "--dry-run"}).code, 0);
        QCOMPARE(run({"edit", scene}, json("[{'op': 'rule', 'rule': 'onFloor', 'object': 'Sofa', 'must': true}]")).code, 0);
        const Run refused = run({"variant", "take", scene, "up"});
        QCOMPARE(refused.code, 1);
        QVERIFY2(refused.err.contains("must hold"), refused.err);
    }

    // Beside each other they are seen at the frame the scene is.
    void theBoardIsAtTheScenesFrame() {
        const QString scene = m_dir->filePath("room.omablend");
        QCOMPARE(run({"edit", scene, "--new"}, json("[{'op': 'add', 'kind': 'cube', 'name': 'Sofa'}, {'op': 'key', 'object': 'Sofa', 'channel': 'position', 'keys': ["
                                                    "{'frame': 1, 'value': [0, 0, 0], 'ease': 'linear'}, {'frame': 41, 'value': [40, 0, 0]}]}]")).code, 0);
        QCOMPARE(run({"variant", "new", scene, "red"}).code, 0);
        Backend window;
        QVERIFY(window.open(scene));
        window.setCurrentFrame(21);
        VariantBoard board;
        board.setScene(&window);
        QCOMPARE(board.open(), 1);
        QTRY_VERIFY(!board.entries().isEmpty() && board.entries()[0].toMap().value("ready").toBool());
        const auto *red = board.entries()[0].toMap().value("scene").value<Backend *>();
        QVERIFY(red);
        QCOMPARE(red->objects()[0].position, QVector3D(20, 0, 0));
        // And all are in view there.
        QCOMPARE(board.center().x(), 20.0f);
        window.setCurrentFrame(11);
        QCOMPARE(red->objects()[0].position, QVector3D(10, 0, 0));
        // The view goes along, or they would be out of it.
        QCOMPARE(board.center().x(), 10.0f);
        board.close();
    }

    // In the window it is one step, and the person's unsaved work is kept.
    void theWindowTakesOne() {
        const QString scene = m_dir->filePath("room.omablend");
        QCOMPARE(run({"edit", scene, "--new"}, json("[{'op': 'add', 'kind': 'cube', 'name': 'Sofa'}, {'op': 'add', 'kind': 'sphere', 'name': 'Lamp'}]")).code, 0);
        QCOMPARE(run({"variant", "new", scene, "red"}).code, 0);
        QCOMPARE(run({"edit", m_dir->filePath("room.variants/red.omablend")}, json("[{'op': 'set', 'object': 'Sofa', 'color': '#ff0000'}]")).code, 0);
        Backend window;
        QVERIFY(window.open(scene));
        LiveSession session(&window);
        window.rename(window.storedObjects()[1].id, "My lamp");
        const Run take = run({"variant", "take", scene, "red", "--json"});
        QVERIFY2(take.code == 0, take.err);
        QCOMPARE(take.json().value("inWindow").toBool(), true);
        QCOMPARE(take.json().value("written"), QJsonValue(false));
        QCOMPARE(window.storedObjects()[0].color, QColor("#ff0000"));
        QCOMPARE(window.storedObjects()[1].name, "My lamp");
        QCOMPARE(window.change().value("changed").toInt(), 1);
        window.undo();
        QVERIFY(window.storedObjects()[0].color != QColor("#ff0000"));
        // Taken back, it can be taken again.
        QCOMPARE(run({"variant", "take", scene, "red"}).code, 0);
        QCOMPARE(window.storedObjects()[0].color, QColor("#ff0000"));
    }
};

QTEST_MAIN(VariantsTests)
#include "variants_tests.moc"
