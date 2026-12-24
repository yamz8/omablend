// The short reading of a scene: what it puts first, what it takes for one
// thing, and what the scene has accepted.

#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>

#include "backend.h"
#include "describe.h"
#include "describeremarks.h"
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

QJsonObject described(const Backend &backend) {
    return describeScene(backend.storedObjects(), backend.timing(), backend.timing().first, "scene.omablend", describeOptions(backend));
}

SceneReading read(const Backend &backend, const QVector<int> &scope = {}) { return readScene(described(backend), backend.rules(), scope); }

// The remarks worth a look, in their order.
QStringList worst(const Backend &backend) {
    QStringList texts;
    for (const Remark &remark : read(backend).remarks)
        if (remark.weight >= worthALook)
            texts << remark.text;
    return texts;
}

// A room with a floor, a wall, a table in one piece, a lamp of three parts,
// and a camera and a light so that nothing else is worth saying.
const char room[] = "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'scale': [6, 0.1, 6], 'position': [0, -0.05, 0]},"
                    "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'scale': [6, 2.5, 0.1], 'position': [0, 1.25, -3.05]},"
                    "{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.5, 0]},"
                    "{'op': 'add', 'kind': 'cylinder', 'name': 'Lamp foot', 'scale': [0.2, 0.02, 0.2], 'restOn': 'Table'},"
                    "{'op': 'add', 'kind': 'cylinder', 'name': 'Lamp pole', 'scale': [0.02, 0.4, 0.02], 'restOn': 'Lamp foot', 'parent': 'Lamp foot'},"
                    "{'op': 'add', 'kind': 'cube', 'name': 'Lamp head', 'scale': [0.2, 0.1, 0.2], 'position': [0.105, 1.38, 0], 'parent': 'Lamp foot'},"
                    "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 2, 8], 'lookAt': [0, 0.5, 0]},"
                    "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'position': [2, 5, 2], 'lookAt': [0, 0, 0]}]";
} // namespace

class ReadingTests : public QObject {
    Q_OBJECT

private slots:
    void aSoundSceneHasNothingToLookAt() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(worst(backend), QStringList());
        // The head floats over the foot, and is held by the pole it touches.
        const SceneReading reading = read(backend);
        bool head = false;
        for (const Finding &one : reading.findings)
            if (one.kind == "floats" && one.text.startsWith("Lamp head")) {
                head = true;
                QVERIFY(!one.loose);
            }
        QVERIFY(head);
    }

    void whatHangsLooseComesFirst() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'set', 'objects': ['Lamp foot'], 'move': [0, 0.03, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Cloud', 'position': [0, 40, 0]}]"), QString());
        const QStringList first = worst(backend);
        QCOMPARE(first.size(), 1);
        QVERIFY2(first[0].startsWith("Lamp foot [3] floats 0.03 above Table [2] and touches nothing but 2 that hang with it"), qPrintable(first[0]));
    }

    void aChairInTheWallIsWorthALook() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Chair', 'scale': 0.5, 'position': [1, 0.25, -2.8]}]"), QString());
        // A little into it is less likely a mistake than most of the way through.
        QCOMPARE(worst(backend).size(), 1);
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Chair', 'move': [0, 0, -0.2]}]"), QString());
        QVERIFY(worst(backend).value(0).startsWith("Chair [8] and Wall [1] overlap"));
    }

    // Inside one thing, parts may pass into each other as they please.
    void partsOfOneThingMayOverlap() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Lamp head', 'position': [0, 1.3, 0]}]"), QString());
        QCOMPARE(worst(backend), QStringList());
        QVERIFY(listText("overlaps", described(backend), read(backend)).contains("Lamp"));
    }

    void whatIsAlikeIsToldOnce() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Book 1', 'scale': 0.2, 'position': [-2, 0.12, 0]},"
                              "{'op': 'duplicate', 'object': 'Book 1', 'count': 6, 'offset': [0.4, 0, 0.3]}]"), QString());
        const QStringList first = worst(backend);
        QVERIFY2(first.size() == 1, qPrintable(first.join('\n')));
        QVERIFY2(first[0].contains("more like it"), qPrintable(first[0]));
    }

    void whatMovesInOnePieceIsOneThing() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'collection', 'name': 'Shell', 'objects': ['Floor', 'Wall']}]"), QString());
        QStringList things;
        for (const Thing &thing : read(backend).things)
            things << QString("%1 %2 %3").arg(thing.name).arg(thing.rows.size()).arg(thing.ask);
        QCOMPARE(things, (QStringList{"Shell 2 --collection \"Shell\"", "Table 1 --object 2", "Lamp foot 3 --tree 3"}));
    }

    // Trees of two parts each, more of them than there are lines for.
    void manyAlikeAreOneThing() {
        Backend backend;
        QByteArray ops = "[{'op': 'add', 'kind': 'cube', 'name': 'Ground', 'position': [0, -0.5, 0], 'scale': [90, 1, 9]}";
        for (int i = 0; i < 30; ++i) {
            const QByteArray n = QByteArray::number(i), x = QByteArray::number(i * 2 - 30);
            ops += ", {'op': 'add', 'kind': 'cylinder', 'name': 'Trunk " + n + "', 'position': [" + x + ", 0.5, 0]}"
                   ", {'op': 'add', 'kind': 'cone', 'name': 'Crown " + n + "', 'position': [" + x + ", 1.5, 0], 'parent': 'Trunk " + n + "'}";
        }
        QCOMPARE(run(backend, ops + "]"), QString());
        const QVector<Thing> things = read(backend).things;
        QCOMPARE(things.size(), qsizetype(2));
        QCOMPARE(things[1].name, QString("Trunk 0 and 29 like it"));
        QCOMPARE(things[1].rows.size(), qsizetype(60));
    }

    void anAcceptedCaseIsQuietUntilItChanges() {
        QTemporaryDir folder;
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Magnet', 'scale': 0.3, 'position': [2, 0.2, 0]}]"), QString());
        QCOMPARE(worst(backend).size(), 1);
        QCOMPARE(run(backend, "[{'op': 'rule', 'rule': 'accept', 'object': 'Magnet', 'what': 'floats', 'note': 'It levitates'}]"), QString());
        QCOMPARE(worst(backend), QStringList());
        QVERIFY(listText("accepted", described(backend), read(backend)).startsWith("Magnet [8] floats 0.05"));
        QVERIFY(!describeText(described(backend), quietOf(read(backend))).contains("floats 0.05 above Floor"));
        // It is kept with the scene.
        QVERIFY(backend.saveAs(folder.filePath("a.omablend")));
        Backend again;
        QVERIFY2(again.open(folder.filePath("a.omablend")), qPrintable(again.error()));
        QCOMPARE(again.rules(), backend.rules());
        QCOMPARE(worst(again), QStringList());
        // Moved along the floor it is as it was; higher up it isn't.
        QCOMPARE(run(again, "[{'op': 'set', 'object': 'Magnet', 'move': [0.2, 0, 0]}]"), QString());
        QCOMPARE(worst(again), QStringList());
        QCOMPARE(run(again, "[{'op': 'set', 'object': 'Magnet', 'move': [0, 0.05, 0]}]"), QString());
        QCOMPARE(worst(again).size(), 1);
        QVERIFY2(worst(again)[0].contains("(accepted at 0.05)"), qPrintable(worst(again)[0]));
    }

    void theWholeSceneOrACollectionIsAccepted() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'scale': 0.3, 'position': [2, 0.2, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'B', 'scale': 0.3, 'position': [-2, 0.2, 0]},"
                              "{'op': 'collection', 'name': 'Drones', 'objects': ['A']},"
                              "{'op': 'rule', 'rule': 'accept', 'collection': 'Drones'}]"), QString());
        QCOMPARE(worst(backend).size(), 1);
        QCOMPARE(run(backend, "[{'op': 'rule', 'rule': 'accept'}]"), QString());
        QCOMPARE(worst(backend), QStringList());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'C', 'scale': 0.3, 'position': [0, 0.2, 2]}]"), QString());
        QCOMPARE(worst(backend).size(), 1);
    }

    // What is sunk into a thing overlaps it too: one case, told once, however
    // many ways the description says it.
    void theCountIsOfCases() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Sunk', 'scale': [0.3, 0.3, 0.3], 'position': [0.3, 1.1, 0.3]}]"), QString());
        const SceneReading before = read(backend);
        QVERIFY(std::any_of(before.findings.cbegin(), before.findings.cend(), [](const Finding &one) { return one.kind == "sunk" && one.b >= 0; }));
        QCOMPARE(run(backend, "[{'op': 'rule', 'rule': 'accept', 'what': 'overlaps'}]"), QString());
        const SceneReading after = read(backend);
        const int cases = int(backend.rules().first().cases.size());
        QVERIFY(cases > 0);
        QCOMPARE(acceptedCases(after), cases);
        QCOMPARE(int(listText("accepted", described(backend), after).split('\n').size()), cases);
        QVERIFY(std::none_of(after.findings.cbegin(), after.findings.cend(), [](const Finding &one) { return one.kind == "sunk" && one.b >= 0 && !one.accepted; }));
    }

    // Beads on a line go through it, and stones are given the ground: meant.
    void whatARecipeIsGivenIsMeant() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'curve', 'name': 'Line', 'points': [[-1, 2, 1], [1, 2, 1]], 'radius': 0.05},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Beads', 'modifiers': [{'type': 'recipe', 'recipe': 'builtin:along_curve', 'inputs': {'curve': 'Line', 'size': 0.2}}]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Stones', 'modifiers': [{'type': 'recipe', 'recipe': 'builtin:scattered', 'inputs': {'surface': 'Floor', 'count': 9, 'size': 0.1}}]}]"), QString());
        const QJsonObject description = described(backend);
        bool said = false;
        for (const QJsonValue &pair : description.value("relations").toObject().value("overlaps").toArray())
            said = said || (pair.toObject().value("madeWith").toBool() && pair.toObject().value("b").toObject().value("name").toString() == "Beads");
        QVERIFY(said);
        QVERIFY(describeText(description).contains("one made with the other"));
        const SceneReading reading = read(backend);
        for (const Finding &one : reading.findings)
            QVERIFY2(one.kind != "overlaps" || one.weight < worthALook, qPrintable(one.text));
        // They hang in the air together, which is told once and of both.
        QCOMPARE(worst(backend).size(), 1);
        QVERIFY2(worst(backend)[0].contains("but 1 that hangs with it"), qPrintable(worst(backend)[0]));
    }

    void aRecipeThatCantBeMadeComesFirst() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Magnet', 'scale': 0.3, 'position': [2, 0.2, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Low', 'position': [2, -9, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Stones', 'position': [-2, 0.5, 0], 'modifiers': [{'type': 'recipe', 'recipe': 'builtin:scattered'}]}]"), QString());
        const QStringList first = worst(backend);
        QVERIFY(first.size() > 1);
        QVERIFY2(first[0].contains("can't be made"), qPrintable(first.join('\n')));
    }

    void nothingToAcceptIsRefused() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QVERIFY(run(backend, "[{'op': 'rule', 'rule': 'accept', 'object': 'Table'}]").contains("nothing of that to accept"));
        QVERIFY(run(backend, "[{'op': 'rule', 'rule': 'accept', 'what': 'flies'}]").contains("all or one of floats"));
        QVERIFY(run(backend, "[{'op': 'rule', 'rule': 'accept', 'must': true}]").contains("promises nothing"));
    }

    void theShortReadingIsShort() {
        Backend backend;
        QCOMPARE(run(backend, room), QString());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Pebble 1', 'scale': 0.02, 'position': [-2.5, 0.3, -2.5]},"
                              "{'op': 'duplicate', 'object': 'Pebble 1', 'count': 400, 'offset': [0.01, 0, 0.012]}]"), QString());
        const QJsonObject description = described(backend);
        const QString text = briefText(description, read(backend));
        QVERIFY2(text.count('\n') < 60, qPrintable(text));
        QVERIFY(text.contains("--list floats"));
        // Named alone, they are all there is.
        const QVector<int> two{2, 3};
        QCOMPARE(onlyRows(description, two).value("objects").toArray().size(), 2);
        for (const Finding &one : read(backend, two).findings)
            QVERIFY(two.contains(one.a) || two.contains(one.b) || one.a < 0);
    }
};

QTEST_GUILESS_MAIN(ReadingTests)
#include "reading_tests.moc"
