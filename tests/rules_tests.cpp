// The promises a scene keeps: kept in the file, checked, and undone.

#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>
#include <thread>

#include "modifiers.h"
#include "scenediff.h"
#include "scenefile.h"
#include "sceneops.h"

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
// Which of the scene's rules hold, as "10?".
QString held(const Backend &backend) {
    QString text;
    for (const RuleState &one : checkRules(SceneState::of(backend)))
        text += !one.checked ? '?' : one.ok ? '1' : '0';
    return text;
}
} // namespace

class RulesTests : public QObject {
    Q_OBJECT

private slots:
    void eachKind_data() {
        QTest::addColumn<QByteArray>("rule");
        QTest::addColumn<QByteArray>("change");
        // A table at the origin with a cup on it, and a chair at x = 3.
        const auto add = [](const char *name, const char *rule, const char *change) {
            QTest::newRow(name) << QByteArray("[{'op': 'rule', ") + rule + "}]" << QByteArray("[") + change + "]";
        };
        add("rests on, lifted", "'rule': 'restsOn', 'object': 'Cup', 'with': 'Table'", "{'op': 'set', 'object': 'Cup', 'move': [0, 0.1, 0]}");
        add("rests on, moved from under", "'rule': 'restsOn', 'object': 'Cup', 'with': 'Table'", "{'op': 'set', 'object': 'Table', 'move': [2, 0, 0]}");
        add("rests on, sunk", "'rule': 'restsOn', 'object': 'Cup', 'with': 'Table'", "{'op': 'set', 'object': 'Cup', 'move': [0, -0.1, 0]}");
        add("rests on, gone", "'rule': 'restsOn', 'object': 'Cup', 'with': 'Table'", "{'op': 'remove', 'object': 'Table'}");
        add("on the floor", "'rule': 'onFloor', 'object': 'Table'", "{'op': 'set', 'object': 'Table', 'move': [0, 0.2, 0]}");
        add("on the floor, gone", "'rule': 'onFloor', 'object': 'Table'", "{'op': 'remove', 'object': 'Table'}");
        add("touches", "'rule': 'touches', 'object': 'Table', 'with': 'Cup'", "{'op': 'set', 'object': 'Cup', 'move': [5, 0, 0]}");
        add("apart from all", "'rule': 'apart', 'object': 'Chair'", "{'op': 'set', 'object': 'Table', 'move': [2.5, 0, 0]}");
        add("apart from what comes", "'rule': 'apart', 'object': 'Chair'", "{'op': 'add', 'kind': 'cube', 'position': [3.2, 0.5, 0]}");
        add("apart from one", "'rule': 'apart', 'object': 'Chair', 'with': 'Table'", "{'op': 'set', 'object': 'Chair', 'move': [-2.5, 0, 0]}");
        add("size", "'rule': 'size', 'object': 'Table', 'axis': 'x', 'is': 1", "{'op': 'set', 'object': 'Table', 'scaleBy': [1.1, 1, 1]}");
        add("size, by a modifier", "'rule': 'size', 'object': 'Table', 'axis': 'x', 'max': 1", "{'op': 'modifier', 'object': 'Table', 'type': 'array', 'count': 2}");
        add("top", "'rule': 'top', 'object': 'Table', 'min': 0.9, 'max': 1.05", "{'op': 'set', 'object': 'Table', 'position': [0, 0.6, 0]}");
        add("gap", "'rule': 'gap', 'object': 'Chair', 'with': 'Table', 'axis': 'x', 'is': 2", "{'op': 'set', 'object': 'Chair', 'move': [0.5, 0, 0]}");
        add("place", "'rule': 'place', 'object': 'Chair'", "{'op': 'set', 'object': 'Chair', 'move': [0, 0, 0.1]}");
        add("in view", "'rule': 'inView', 'object': 'Table'", "{'op': 'set', 'object': 'Camera', 'rotate': [0, 180, 0]}");
        add("a collection", "'rule': 'onFloor', 'collection': 'Furniture'", "{'op': 'set', 'object': 'Chair', 'move': [0, 1, 0]}");
        add("one that joins a collection", "'rule': 'onFloor', 'collection': 'Furniture'", "{'op': 'set', 'object': 'Cup', 'collection': 'Furniture'}");
        add("a collection, gone", "'rule': 'onFloor', 'collection': 'Furniture'", "{'op': 'collection', 'name': 'Furniture', 'remove': true}");
    }

    void eachKind() {
        QFETCH(QByteArray, rule);
        QFETCH(QByteArray, change);
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'collection', 'name': 'Furniture'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.5, 0], 'collection': 'Furniture'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Cup', 'scale': 0.2, 'position': [0, 1.1, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Chair', 'position': [3, 0.5, 0], 'collection': 'Furniture'},"
                              "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 2, 8], 'lookAt': [0, 0.5, 0]}]"), QString());
        QCOMPARE(run(backend, rule), QString());
        QCOMPARE(held(backend), "1");
        const SceneState before = SceneState::of(backend);
        QCOMPARE(run(backend, change), QString());
        QCOMPARE(held(backend), "0");
        const QJsonObject rules = diffScenes(before, SceneState::of(backend)).value("rules").toObject();
        QCOMPARE(rules.value("broken").toArray().size(), 1);
        QVERIFY(!rules.value("broken").toArray()[0].toObject().value("why").toString().isEmpty());
        QCOMPARE(diffScenes(SceneState::of(backend), before).value("rules").toObject().value("keptAgain").toArray().size(), 1);
        while (backend.canUndo() && held(backend) == "0")
            backend.undo();
        QCOMPARE(held(backend), "1");
    }

    void theFileKeepsThem() {
        QTemporaryDir dir;
        Backend backend;
        const int a = backend.add("cube", {0, 0.5f, 0}), b = backend.add("cube", {0, 1.5f, 0});
        QVERIFY(backend.keepRule("restsOn", b, a));
        QVERIFY(!backend.keepRule("restsOn", b, a));
        QVERIFY(backend.keepRule("size", a, -1, "y"));
        QVERIFY(backend.keepRule("place", a));
        backend.setRuleMust(backend.rules()[1].key, true);
        QCOMPARE(*backend.rules()[1].is, 1.0);
        QCOMPARE(held(backend), "111");
        QVERIFY(backend.saveAs(dir.filePath("a.omablend")));
        Backend other;
        QVERIFY(other.open(dir.filePath("a.omablend")));
        QCOMPARE(other.rules(), backend.rules());
        QVERIFY(!other.dirty());
        other.removeRule(other.rules()[0].key);
        QVERIFY(other.dirty());
        other.undo();
        QVERIFY(!other.dirty());
        QCOMPARE(other.rules(), backend.rules());
        // A window takes them from an agent's edit of the file.
        QCOMPARE(run(other, "[{'op': 'rule', 'rule': 'onFloor', 'object': 0, 'note': 'so it stands'}]"), QString());
        QVERIFY(other.save());
        QVERIFY(backend.loadFromDisk());
        QCOMPARE(backend.rules().size(), 4);
        backend.newScene();
        QVERIFY(backend.rules().isEmpty());
        QVERIFY(!backend.sceneData({}).contains("rules"));
    }

    // An object that moves is where its first frame has it.
    void aPlaceIsOfTheFirstFrame() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'position': [5, 0.5, 0]},"
                              "{'op': 'key', 'object': 0, 'channel': 'position', 'frame': 1, 'value': [1, 0.5, 0]},"
                              "{'op': 'key', 'object': 0, 'channel': 'position', 'frame': 20, 'value': [3, 0.5, 0]}]"), QString());
        QVERIFY(backend.keepRule("place", backend.storedObjects().first().id));
        QCOMPARE(backend.rules()[0].at, QVector3D(1, 0.5f, 0));
        QCOMPARE(run(backend, "[{'op': 'rule', 'rule': 'place', 'object': 0, 'note': 'again'}]"), QString());
        QCOMPARE(held(backend), "11");
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 0, 'frame': 1, 'position': [2, 0.5, 0]}]"), QString());
        QCOMPARE(held(backend), "00");
    }

    void badOnesAreRefused() {
        Backend backend;
        backend.add("cube");
        backend.add("sphere");
        for (const char *rule : {"'rule': 'rests'", "'rule': 'restsOn'", "'rule': 'restsOn', 'object': 0", "'rule': 'onFloor', 'object': 0, 'with': 1",
                                 "'rule': 'size', 'object': 0, 'is': 1", "'rule': 'size', 'object': 0, 'axis': 'x'", "'rule': 'top', 'object': 0, 'is': 1, 'min': 1",
                                 "'rule': 'top', 'object': 0, 'min': 2, 'max': 1", "'rule': 'touches', 'object': 0, 'with': 0", "'rule': 'onFloor', 'object': 0, 'is': 1",
                                 "'rule': 'onFloor', 'object': 0, 'at': [0, 0, 0]", "'remove': '#nosuch12'", "'rule': 'onFloor', 'object': 9"})
            QVERIFY2(!run(backend, QByteArray("[{'op': 'rule', ") + rule + "}]").isEmpty(), rule);
        QVERIFY(backend.rules().isEmpty());
        const auto read = [](QByteArray rules) {
            QVector<SceneObject> objects;
            SceneError error;
            return sceneFromJson("{\"format\": \"omablend\", \"version\": 3, \"objects\": [], \"rules\": " + rules.replace('\'', '"') + "}", &objects, &error)
                ? SceneError::None : error.kind;
        };
        QCOMPARE(read("[{'id': 'a', 'rule': 'onFloor', 'object': 'b'}]"), SceneError::None);
        for (const char *rules : {"{}", "[{'rule': 'onFloor', 'object': 'b'}]", "[{'id': 'a', 'rule': 'x', 'object': 'b'}]", "[{'id': 'a', 'rule': 'top', 'object': 'b', 'is': '1'}]",
                                  "[{'id': 'a', 'rule': 'place', 'object': 'b'}]", "[{'id': 'a', 'rule': 'onFloor', 'object': 'b', 'must': 1}]"})
            QCOMPARE(read(rules), SceneError::BadRule);
    }

    void oneThatMustHoldRefuses() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'position': [0, 0.5, 0]},"
                              "{'op': 'rule', 'rule': 'onFloor', 'object': 0, 'must': true, 'note': 'it is heavy'}]"), QString());
        const SceneState before = SceneState::of(backend);
        QVERIFY(refusedByRules(diffScenes(before, before)).isEmpty());
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 0, 'move': [0, 1, 0]}]"), QString());
        const SceneState lifted = SceneState::of(backend);
        const QString refused = refusedByRules(diffScenes(before, lifted));
        QVERIFY2(refused.contains("Cube is on the floor") && refused.contains("it is heavy"), qPrintable(refused));
        // Broken already, it doesn't stop work on something else.
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cone'}]"), QString());
        QVERIFY(refusedByRules(diffScenes(lifted, SceneState::of(backend))).isEmpty());
        // Nor does ending it.
        const QByteArray key = backend.rules()[0].key.toUtf8();
        QCOMPARE(run(backend, "[{'op': 'rule', 'remove': '#" + key + "'}]"), QString());
        const QJsonObject diff = diffScenes(lifted, SceneState::of(backend));
        QVERIFY(diff.value("summary").toString().contains("removed 1 rule"));
    }

    // A rule is about one thing, whatever the size of the scene; one about
    // too much says that it wasn't checked.
    void onlyWhatIsNamedIsMeasured() {
        Backend backend;
        QVector<SceneObject> many;
        for (int i = 0; i < 1500; ++i) {
            SceneObject object;
            object.kind = object.name = "cube";
            object.mesh = makePrimitive("cube");
            object.position = {float(i) * 2, 0.5f, 0};
            many << object;
        }
        backend.addObjects(many);
        QCOMPARE(run(backend, "[{'op': 'rule', 'rule': 'apart', 'object': 7}]"), QString());
        QCOMPARE(held(backend), "1");
        backend.selectAll();
        backend.collectSelected("All");
        QCOMPARE(run(backend, "[{'op': 'rule', 'rule': 'onFloor', 'collection': 'All'}]"), QString());
        QCOMPARE(held(backend), "??");
        QVERIFY(rulesText(rulesReport(SceneState::of(backend)), false).first().contains("not checked"));
    }

    // The measuring half goes on on another thread while the scene is worked
    // on, and answers for the scene as it was. Run under the thread
    // sanitizer, this also says whether the two share anything they write.
    void aCheckHoldsWhatItMeasures() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'sphere', 'position': [0, 0.5, 0], 'modifiers': [{'type': 'subdivision', 'levels': 2}]},"
                              "{'op': 'add', 'kind': 'sphere', 'position': [1.5, 0.5, 0], 'modifiers': [{'type': 'subdivision', 'levels': 2}]},"
                              "{'op': 'rule', 'rule': 'onFloor', 'object': 0}, {'op': 'rule', 'rule': 'apart', 'object': 1}]"), QString());
        const auto check = ruleCheck(SceneState::of(backend));
        QVector<RuleState> states;
        std::thread other([&] { states = check(); });
        for (int i = 1; i <= 20; ++i) {
            run(backend, "[{'op': 'set', 'object': 0, 'move': [0.1, 0.1, 0]}, {'op': 'set', 'object': 1, 'scaleBy': 1.05}]");
            for (const SceneObject &object : backend.storedObjects())
                evaluatedMesh(object);
        }
        other.join();
        QCOMPARE(states.size(), 2);
        QVERIFY(states[0].ok && states[1].ok);
        QVERIFY(held(backend).startsWith('0'));
    }

    void theWindowIsToldOnceAtRest() {
        Backend backend;
        const int cube = backend.add("cube", {0, 0.5f, 0});
        backend.keepRule("onFloor", cube);
        QTRY_COMPARE(backend.ruleList().size(), 1);
        QCOMPARE(backend.brokenRules(), 0);
        backend.setTransform(cube, {0, 2, 0}, {}, {1, 1, 1});
        QTRY_COMPARE(backend.brokenRules(), 1);
        backend.undo();
        QTRY_COMPARE(backend.brokenRules(), 0);
        backend.undo();
        QTRY_VERIFY(backend.ruleList().isEmpty());
    }
};

QTEST_MAIN(RulesTests)
#include "rules_tests.moc"
