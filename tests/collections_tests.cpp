// Collections: that they are kept, undone, hidden and named as they should be.

#include <QAbstractItemModelTester>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include "backend.h"
#include "describe.h"
#include "gltfexport.h"
#include "objecttree.h"
#include "scenefile.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
const SceneObject &at(const Backend &backend, int id) { return backend.objects()[backend.rowOf(id)]; }

// Applies operations written with ' for ", and gives the error, or nothing.
QString run(Backend &backend, QByteArray ops, QJsonArray *results = nullptr) {
    QJsonArray made;
    QString error;
    int failed = -1;
    const QJsonDocument document = QJsonDocument::fromJson(ops.replace('\'', '"'));
    if (!document.isArray())
        return "not JSON";
    const bool ok = applyOps(backend, document.array(), &made, &error, &failed);
    if (results)
        *results = made;
    return ok ? QString() : error.isEmpty() ? QString("failed") : error;
}
} // namespace

class CollectionsTests : public QObject {
    Q_OBJECT

private slots:
    void hidingOneHidesAllInIt() {
        Backend backend;
        const int cube = backend.add("cube"), ball = backend.add("sphere"), lamp = backend.add("point"), free = backend.add("cone");
        const QString house = backend.addCollection("House"), kitchen = backend.addCollection("Kitchen", house);
        backend.setCollection({cube}, house);
        backend.setCollection({ball, lamp}, kitchen);
        backend.setVisible(ball, false);
        QCOMPARE(backend.lightCount(), 1);
        backend.selectAll();
        QSignalSpy told(&backend, &QAbstractItemModel::dataChanged);
        backend.setCollectionVisible(house, false);
        QVERIFY(!told.isEmpty());
        for (int id : {cube, ball, lamp})
            QVERIFY(!at(backend, id).visible);
        QVERIFY(at(backend, free).visible);
        // It lights nothing, and what is hidden isn't selected.
        QCOMPARE(backend.lightCount(), 0);
        QCOMPARE(backend.selectedIds(), QList<int>{free});
        // What each says of itself is as it was.
        QVERIFY(backend.storedObjects()[backend.rowOf(cube)].visible);
        backend.setVisible(cube, false);
        backend.setCollectionVisible(house, true);
        QVERIFY(!at(backend, cube).visible);
        QVERIFY(!at(backend, ball).visible);
        QVERIFY(at(backend, lamp).visible);
        backend.undo();
        backend.undo();
        backend.undo();
        QVERIFY(at(backend, cube).visible);
        QVERIFY(at(backend, lamp).visible);
        QCOMPARE(backend.lightCount(), 1);
    }

    void keysDoNotShowWhatIsHidden() {
        Backend backend;
        const int cube = backend.add("cube");
        const QString key = backend.addCollection();
        backend.setKeyAt(cube, "visible", 1, {1, 0, 0}, "constant");
        backend.setCollection({cube}, key);
        backend.setCollectionVisible(key, false);
        QVERIFY(!at(backend, cube).visible);
        QVERIFY(!backend.shownAt(10)[0].visible);
        backend.setCollectionVisible(key, true);
        QVERIFY(at(backend, cube).visible);
    }

    void namesAndNesting() {
        Backend backend;
        const QString a = backend.addCollection("Chairs"), b = backend.addCollection("Chairs");
        QCOMPARE(backend.collections()[1].name, "Chairs 2");
        QVERIFY(backend.moveCollection(b, a));
        // In another the name is free, but it keeps the one it has.
        const QString c = backend.addCollection("Chairs", a);
        QCOMPARE(collectionPath(backend.collections(), c), "Chairs / Chairs");
        const int before = backend.canUndo();
        QVERIFY(!backend.moveCollection(a, c));
        QVERIFY(!backend.moveCollection(a, a));
        QVERIFY(!backend.moveCollection(a, "nosuch"));
        QCOMPARE(int(backend.canUndo()), before);
        QVERIFY(backend.addCollection("X", "nosuch").isEmpty());
        QCOMPARE(collectionTree(backend.collections(), a).size(), 3);
        const QVariantList list = backend.collectionList();
        QCOMPARE(list.size(), 3);
        QCOMPARE(list[0].toMap().value("depth").toInt(), 0);
        QCOMPARE(list[1].toMap().value("depth").toInt(), 1);
        QCOMPARE(list[1].toMap().value("key").toString(), c);
    }

    void removingOneKeepsOrTakesWhatIsInIt() {
        Backend backend;
        const int parent = backend.add("cube"), child = backend.add("cube"), other = backend.add("cube");
        backend.setParent({child}, parent);
        const QString house = backend.addCollection("House"), room = backend.addCollection("Room", house),
                      shelf = backend.addCollection("Shelf", room);
        backend.setCollection({parent}, room);
        backend.setCollection({other}, shelf);
        const QVector<SceneObject> objects = backend.storedObjects();
        const Collections all = backend.collections();
        backend.removeCollection(room);
        QCOMPARE(at(backend, parent).collection, house);
        QCOMPARE(at(backend, other).collection, shelf);
        QCOMPARE(collectionPath(backend.collections(), shelf), "House / Shelf");
        backend.undo();
        QCOMPARE(backend.storedObjects(), objects);
        QCOMPARE(backend.collections(), all);
        backend.removeCollection(house, true);
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.objects()[0].id, child);
        QCOMPARE(backend.objects()[0].parent, 0);
        QVERIFY(backend.collections().isEmpty());
        backend.undo();
        QCOMPARE(backend.storedObjects(), objects);
        QCOMPARE(backend.collections(), all);
    }

    void theFileKeepsThem() {
        QTemporaryDir dir;
        const QString path = dir.filePath("c.omablend");
        Backend backend;
        const int cube = backend.add("cube");
        backend.add("sphere");
        const QByteArray plain = sceneToJson(backend.storedObjects());
        QVERIFY(!plain.contains("collection"));
        const QString house = backend.addCollection("House"), room = backend.addCollection("Room", house);
        backend.setCollection({cube}, room);
        backend.setCollectionVisible(house, false);
        QVERIFY(backend.saveAs(path));
        QVERIFY(!backend.dirty());
        Backend other;
        QVERIFY(other.open(path));
        QCOMPARE(other.collections(), backend.collections());
        QVERIFY(sameScene(other.storedObjects(), backend.storedObjects()));
        QVERIFY(!other.objects()[0].visible);
        QVERIFY(other.objects()[1].visible);
        QVERIFY(!other.dirty());
        // A change to a collection alone is one to save, until it is undone.
        other.renameCollection(room, "Hall");
        QVERIFY(other.dirty());
        other.undo();
        QVERIFY(!other.dirty());
        // The window takes what an agent wrote.
        run(other, "[{'op': 'collection', 'name': 'House', 'visible': true}]");
        QVERIFY(other.save());
        QVERIFY(backend.loadFromDisk());
        QVERIFY(backend.objects()[0].visible);
        backend.undo();
        QVERIFY(!backend.objects()[0].visible);
        // And a new scene has none.
        backend.newScene();
        QVERIFY(backend.collections().isEmpty());
    }

    void aBadFileIsRefused_data() {
        QTest::addColumn<QByteArray>("collections");
        QTest::addColumn<QByteArray>("object");
        QTest::newRow("no list") << QByteArray("{}") << QByteArray();
        QTest::newRow("no id") << QByteArray("[{'name': 'A'}]") << QByteArray();
        QTest::newRow("no name") << QByteArray("[{'id': 'a'}]") << QByteArray();
        QTest::newRow("same id") << QByteArray("[{'id': 'a', 'name': 'A'}, {'id': 'a', 'name': 'B'}]") << QByteArray();
        QTest::newRow("in none") << QByteArray("[{'id': 'a', 'name': 'A', 'parent': 'b'}]") << QByteArray();
        QTest::newRow("in itself") << QByteArray("[{'id': 'a', 'name': 'A', 'parent': 'a'}]") << QByteArray();
        QTest::newRow("a loop") << QByteArray("[{'id': 'a', 'name': 'A', 'parent': 'b'}, {'id': 'b', 'name': 'B', 'parent': 'a'}]") << QByteArray();
        QTest::newRow("visible") << QByteArray("[{'id': 'a', 'name': 'A', 'visible': 1}]") << QByteArray();
        QTest::newRow("object in none") << QByteArray("[{'id': 'a', 'name': 'A'}]") << QByteArray("'b'");
    }

    void aBadFileIsRefused() {
        QFETCH(QByteArray, collections);
        QFETCH(QByteArray, object);
        QByteArray scene = "{'format': 'omablend', 'version': 3, 'objects': [{'name': 'C', 'kind': 'cube', 'position': [0,0,0], "
                           "'rotation': [0,0,0], 'scale': [1,1,1], 'color': '#ffffff'" + (object.isEmpty() ? QByteArray() : ", 'collection': " + object)
            + "}], 'collections': " + collections + "}";
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(!sceneFromJson(scene.replace('\'', '"'), &read, &error));
        QCOMPARE(error.kind, object.isEmpty() ? SceneError::BadCollection : SceneError::BadField);
    }

    void unknownFieldsStay() {
        QByteArray scene = "{'format': 'omablend', 'version': 3, 'objects': [], 'collections': [{'id': 'a', 'name': 'A', 'colour': 'red'}]}";
        QVector<SceneObject> read;
        SceneError error;
        Collections all;
        QVERIFY(sceneFromJson(scene.replace('\'', '"'), &read, &error, nullptr, nullptr, nullptr, nullptr, &all));
        QVERIFY(sceneToJson(read, {}, {}, {}, {}, all).contains("\"colour\": \"red\""));
    }

    void operations_data() {
        QTest::addColumn<bool>("history");
        QTest::newRow("as the window") << true;
        // `omablend edit` keeps no steps to undo.
        QTest::newRow("as the command") << false;
    }

    void operations() {
        QFETCH(bool, history);
        Backend backend;
        if (!history)
            backend.keepNoHistory();
        QJsonArray results;
        QCOMPARE(run(backend, "[{'op': 'collection', 'name': 'House'}, {'op': 'collection', 'name': 'Kitchen', 'in': 'House'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Table', 'collection': 'Kitchen'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Roof', 'collection': 'House'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Tree'},"
                              "{'op': 'collection', 'name': 'Garden', 'objects': ['Tree']},"
                              "{'op': 'collection', 'name': 'Garden / Kitchen'},"
                              "{'op': 'set', 'objects': [{'collection': 'House'}], 'color': '#ff0000'}]", &results), QString());
        const auto &objects = backend.storedObjects();
        QCOMPARE(collectionPath(backend.collections(), objects[0].collection), "House / Kitchen");
        QCOMPARE(collectionPath(backend.collections(), objects[2].collection), "Garden");
        // All in it at any depth, and nothing else.
        QCOMPARE(objects[0].color, QColor("#ff0000"));
        QCOMPARE(objects[1].color, QColor("#ff0000"));
        QVERIFY(objects[2].color != QColor("#ff0000"));
        // A second Kitchen in the garden, which a path tells from the first.
        QCOMPARE(backend.collections().size(), 4);
        QVERIFY(run(backend, "[{'op': 'set', 'object': 'Tree', 'collection': 'Kitchen'}]").contains("Garden / Kitchen"));
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Tree', 'collection': 'Garden/Kitchen'}]"), QString());
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Tree', 'collection': null}]"), QString());
        QVERIFY(backend.storedObjects()[2].collection.isEmpty());
        QVERIFY(run(backend, "[{'op': 'set', 'object': 'Tree', 'collection': 'Gardn'}]").contains("Did you mean \"Garden\"?"));
        QVERIFY(!run(backend, "[{'op': 'collection', 'name': 'House', 'in': 'House / Kitchen'}]").isEmpty());
        QVERIFY(!run(backend, "[{'op': 'collection'}]").isEmpty());
        QVERIFY(!run(backend, "[{'op': 'collection', 'name': 'Attic', 'remove': true}]").isEmpty());
        QVERIFY(!run(backend, "[{'op': 'collection', 'name': 'House', 'remove': true, 'visible': true}]").isEmpty());
        QCOMPARE(run(backend, "[{'op': 'collection', 'name': 'House', 'visible': false, 'rename': 'Home'}]"), QString());
        const QJsonObject d = describeScene(backend.storedObjects(), {}, 1, "x", [&] {
            DescribeOptions options;
            options.collections = backend.collections();
            return options;
        }());
        const QJsonObject table = d.value("objects").toArray()[0].toObject();
        QCOMPARE(table.value("collection").toString(), "Home / Kitchen");
        QVERIFY(table.value("hiddenByCollection").toBool());
        QVERIFY(!table.value("visible").toBool());
        QCOMPARE(d.value("collections").toArray().size(), 4);
        QVERIFY(describeText(d).contains("hidden by its collection"));
        QCOMPARE(run(backend, "[{'op': 'collection', 'name': 'Home', 'removeObjects': true}]"), QString());
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.collections().size(), 2);
    }

    // What is to go in a collection there isn't one of has it made, and says so. A name that is
    // likely a slip for another is refused, and one told apart by its number is no slip.
    void oneThatIsNamedIsMade() {
        Backend backend;
        QJsonArray results;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Table', 'collection': 'House / Kitchen'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Chair', 'collection': 'Kitchen'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Seat 1', 'collection': 'Front row 1'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Seat 2', 'collection': 'Front row 2'},"
                              "{'op': 'collection', 'name': 'Shed', 'in': 'Garden'}]", &results), QString());
        const QVector<SceneObject> &objects = backend.storedObjects();
        QCOMPARE(collectionPath(backend.collections(), objects[0].collection), "House / Kitchen");
        QCOMPARE(objects[1].collection, objects[0].collection);
        QCOMPARE(collectionPath(backend.collections(), objects[3].collection), "Front row 2");
        QCOMPARE(backend.collections().size(), 6);
        const QJsonArray said = results[0].toObject().value("said").toArray();
        QCOMPARE(said.size(), 2);
        QVERIFY(said[1].toString().contains("House / Kitchen"));
        QVERIFY(!results[1].toObject().contains("said"));
        const QString slip = run(backend, "[{'op': 'set', 'object': 'Chair', 'collection': 'Kichen'}]");
        QVERIFY2(slip.contains("Did you mean \"Kitchen\"?"), qPrintable(slip));
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Chair', 'collection': 'Attic'}]"), QString());
        // What only reads one still needs it to be there, and so does a lasting id.
        QVERIFY(!run(backend, "[{'op': 'set', 'objects': [{'collection': 'Cellar'}], 'color': '#ff0000'}]").isEmpty());
        QVERIFY(!run(backend, "[{'op': 'set', 'object': 'Chair', 'collection': '#nosuch'}]").isEmpty());
        QCOMPARE(backend.collections().size(), 7);
    }

    // One collection is exported alone, still moved by what is outside it.
    void oneIsExportedAlone() {
        Backend backend;
        const int cart = backend.add("cube"), box = backend.add("cube");
        backend.add("sphere");
        backend.setParent({box}, cart);
        backend.setTiming({1, 10, 24});
        backend.setKeyAt(cart, "position", 1, {0, 0, 0});
        backend.setKeyAt(cart, "position", 10, {5, 0, 0});
        backend.setCollection({box}, backend.addCollection("Load"));
        QTemporaryDir dir;
        QCOMPARE(meshObjects(backend.storedObjects()).size(), 3);
        backend.exportOnly({box});
        QCOMPARE(meshObjects(backend.storedObjects()).size(), 1);
        GltfCounts counts;
        const QByteArray glb = sceneGlbBytes(backend.storedObjects(), backend.timing(), &counts);
        QCOMPARE(counts.animated, 1);
        QCOMPARE(counts.frames, 10);
        const int length = int(uchar(glb[12]) | uchar(glb[13]) << 8 | uchar(glb[14]) << 16);
        const QJsonObject json = QJsonDocument::fromJson(glb.mid(20, length)).object();
        QCOMPARE(json.value("nodes").toArray().size(), 1);
        QCOMPARE(json.value("nodes").toArray()[0].toObject().value("name").toString(), backend.get(box).value("name").toString());
        QVERIFY(backend.exportStl(dir.filePath("a.stl")));
        QCOMPARE(QFileInfo(dir.filePath("a.stl")).size(), 84 + 12 * 50);
    }

    void copiesStayInIt() {
        Backend backend;
        const int cube = backend.add("cube");
        const QString key = backend.addCollection("A");
        backend.setCollection({cube}, key);
        backend.select(cube);
        backend.duplicateSelected();
        QCOMPARE(backend.objects()[1].collection, key);
        const QString made = backend.collectSelected("B");
        QCOMPARE(collectionPath(backend.collections(), made), "A / B");
        backend.selectCollection(key);
        QCOMPARE(backend.selectedIds().size(), 2);
        backend.undo();
        QCOMPARE(backend.collections().size(), 1);
    }

    void theListHasFolders() {
        Backend backend;
        ObjectTree tree;
        tree.setScene(&backend);
        const auto rows = [&] {
            QStringList names;
            for (int row = 0; row < tree.rowCount(); ++row)
                names << QString(tree.data(tree.index(row), ObjectTree::DepthRole).toInt(), ' ')
                        + tree.data(tree.index(row), Backend::NameRole).toString();
            return names;
        };
        const int a = backend.add("cube"), b = backend.add("sphere"), c = backend.add("cone");
        QCOMPARE(rows(), (QStringList{"Cube", "Sphere", "Cone"}));
        const QString house = backend.addCollection("House"), room = backend.addCollection("Attic", house);
        backend.setCollection({c}, room);
        backend.setCollection({b}, house);
        QCOMPARE(rows(), (QStringList{"House", " Attic", "  Cone", " Sphere", "Cube"}));
        QCOMPARE(tree.data(tree.index(0), ObjectTree::CountRole).toInt(), 2);
        backend.select(c);
        QCOMPARE(tree.activeRow(), 2);
        tree.step(1);
        QCOMPARE(backend.selectedId(), b);
        tree.step(1);
        tree.step(1);
        QCOMPARE(backend.selectedId(), c);
        // Closed, the folder stands for what is in it.
        tree.toggle(house);
        QCOMPARE(rows(), (QStringList{"House", "Cube"}));
        QCOMPARE(tree.activeRow(), 0);
        QCOMPARE(tree.reveal(room), 1);
        QCOMPARE(rows().size(), 5);
        backend.setCollectionVisible(house, false);
        QVERIFY(tree.data(tree.index(1), ObjectTree::WithheldRole).toBool());
        QVERIFY(!tree.data(tree.index(0), ObjectTree::WithheldRole).toBool());
        // Everything shown again is one step.
        backend.setVisible(a, false);
        backend.showAll();
        QVERIFY(at(backend, a).visible && at(backend, b).visible && at(backend, c).visible);
        backend.undo();
        QVERIFY(!at(backend, a).visible && !at(backend, b).visible);
        backend.redo();
        QVERIFY(at(backend, a).visible && at(backend, b).visible);
        for (int i = 0; i < 20 && backend.canUndo(); ++i)
            backend.undo();
        QCOMPARE(tree.rowCount(), 0);
    }

    // The list's rows, kept as the scene changes, are those a new list has.
    void theListKeepsUp() {
        QRandomGenerator random(9);
        Backend backend;
        ObjectTree tree;
        tree.setScene(&backend);
        QAbstractItemModelTester tester(&tree, QAbstractItemModelTester::FailureReportingMode::QtTest);
        QStringList closed;
        for (int step = 0; step < 500; ++step) {
            const auto any = [&] { return backend.count() ? backend.objects()[random.bounded(backend.count())].id : -1; };
            const auto group = [&] {
                const int row = random.bounded(int(backend.collections().size()) + 1);
                return row < backend.collections().size() ? backend.collections()[row].key : QString();
            };
            switch (random.bounded(13)) {
            case 0: case 1: case 2: backend.add("cube"); break;
            case 3: backend.addCollection("C", group()); break;
            case 4: case 5: backend.setCollection({any(), any()}, group()); break;
            case 6: backend.moveCollection(group(), group()); break;
            case 7: backend.removeCollection(group(), random.bounded(3) == 0); break;
            case 8: backend.undo(); break;
            case 9: backend.redo(); break;
            case 10: backend.remove(any()); break;
            case 11: backend.select(any()); break;
            case 12:
                if (const QString key = group(); !key.isEmpty()) {
                    tree.toggle(key);
                    if (!closed.removeOne(key))
                        closed << key;
                }
            }
            ObjectTree fresh;
            fresh.setScene(&backend);
            for (const QString &key : std::as_const(closed))
                fresh.toggle(key);
            QCOMPARE(tree.rowCount(), fresh.rowCount());
            QCOMPARE(tree.activeRow(), fresh.activeRow());
            for (int row = 0; row < tree.rowCount(); ++row)
                for (const int role : tree.roleNames().keys())
                    QCOMPARE(tree.data(tree.index(row), role), fresh.data(fresh.index(row), role));
        }
    }

    // Steps at random: undone one by one they go back through what was, and
    // what is shown is always what the collections say.
    void anyStepIsUndone() {
        QTest::failOnWarning();
        QRandomGenerator random(5);
        Backend backend;
        QVector<QPair<QVector<SceneObject>, Collections>> was;
        QVector<int> kinds;
        for (int step = 0; step < 600; ++step) {
            const auto any = [&] { return backend.count() ? backend.objects()[random.bounded(backend.count())].id : -1; };
            const auto group = [&] {
                const int row = random.bounded(int(backend.collections().size()) + 1);
                return row < backend.collections().size() ? backend.collections()[row].key : QString();
            };
            const QPair<QVector<SceneObject>, Collections> before{backend.storedObjects(), backend.collections()};
            const int kind = random.bounded(11);
            switch (kind) {
            case 10:
                // A drag in steps, which the shown list follows.
                if (const int id = any(); id >= 0) {
                    const float x = float(random.bounded(100)) + 1;
                    for (int i = 1; i <= 3; ++i) {
                        backend.previewTransform(id, {x * i, 0, 0}, {}, {1, 1, 1});
                        QCOMPARE(at(backend, id).position, backend.storedObjects()[backend.rowOf(id)].position);
                    }
                    backend.commitTransforms();
                }
                break;
            case 0: case 1: backend.add(random.bounded(2) ? "cube" : "point"); break;
            case 2: backend.addCollection("C", group()); break;
            case 3: case 4: backend.setCollection({any(), any(), any()}, group()); break;
            case 5: backend.setCollectionVisible(group(), random.bounded(2)); break;
            case 6: backend.moveCollection(group(), group()); break;
            case 7: backend.removeCollection(group(), random.bounded(3) == 0); break;
            case 8: backend.setVisible(any(), random.bounded(2)); break;
            case 9: backend.remove(any()); break;
            }
            if (before.first != backend.storedObjects() || before.second != backend.collections())
                was << before, kinds << kind;
            QCOMPARE(backend.canUndo(), !was.isEmpty());
            const QSet<QString> hidden = hiddenCollections(backend.collections());
            int lights = 0;
            for (const SceneObject &object : backend.storedObjects()) {
                const bool shown = object.visible && !hidden.contains(object.collection);
                QCOMPARE(at(backend, object.id).visible, shown);
                QCOMPARE(at(backend, object.id).position, object.position);
                QVERIFY(object.collection.isEmpty() || collectionRow(backend.collections(), object.collection) >= 0);
                QVERIFY(shown || !backend.selectedIds().contains(object.id) || step < 0);
                lights += shown && object.isLight();
            }
            QCOMPARE(backend.lightCount(), lights);
        }
        while (!was.isEmpty()) {
            backend.undo();
            QVERIFY2(backend.storedObjects() == was.last().first && backend.collections() == was.last().second,
                     qPrintable(QString("undoing change %1, a %2").arg(was.size()).arg(kinds.last())));
            was.removeLast();
            kinds.removeLast();
        }
        QVERIFY(!backend.canUndo());
    }
};

QTEST_MAIN(CollectionsTests)
#include "collections_tests.moc"
