// Lasting ids, and meshes and materials that objects share: in the scene, in
// its file, in operations, and in what is drawn and exported from it.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "agentcommands.h"
#include "backend.h"
#include "gltfexport.h"
#include "meshedit.h"
#include "pathtrace.h"
#include "scenefile.h"
#include "sceneops.h"

namespace {
QByteArray json(const char *text) { return QByteArray(text).replace('\'', '"'); }
bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}
QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
QJsonArray apply(Backend &backend, const char *ops, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, QJsonDocument::fromJson(json(ops)).array(), &results, &why, &failedAt);
    if (error)
        *error = why;
    else if (!ok)
        qWarning("%s", qPrintable(why));
    return ok ? results : QJsonArray();
}
const SceneObject &named(const Backend &backend, const QString &name) {
    for (const SceneObject &object : backend.storedObjects())
        if (object.name == name)
            return object;
    qFatal("No object named %s", qPrintable(name));
}
PolyMesh taller(PolyMesh mesh) {
    for (QVector3D &v : mesh.vertices)
        v.setY(v.y() * 2);
    return mesh;
}
// What a plain walk of the list finds, against what the Backend keeps.
QString wrong(const Backend &backend) {
    const QVector<SceneObject> &objects = backend.storedObjects();
    QSet<QString> keys;
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        if (!isId(object.key) || keys.contains(object.key))
            return "a bad or repeated id";
        keys << object.key;
        if (backend.rowOf(object.id) != row || backend.withKey(object.key) != object.id)
            return "a lost row or id";
        int meshes = 0, materials = 0, names = 0;
        for (const SceneObject &other : objects) {
            names += other.name == object.name;
            if (!object.hasMesh())
                continue;
            meshes += other.meshId == object.meshId;
            materials += other.materialId == object.materialId;
            if (other.meshId == object.meshId && (other.mesh != object.mesh || other.kind != object.kind))
                return "a shared mesh that differs";
            if (other.materialId == object.materialId && (other.material != object.material || other.color != object.color))
                return "a shared material that differs";
        }
        if (backend.meshUsers(object.id) != meshes || backend.materialUsers(object.id) != materials)
            return "a wrong count of users";
        if (backend.named(object.name).size() != names)
            return "a wrong count of names";
    }
    return {};
}
} // namespace

class SharingTests : public QObject {
    Q_OBJECT

private slots:
    void linkedCopiesChangeTogether() {
        Backend backend;
        const int chair = backend.add("cube");
        const int linked = backend.duplicateLinked(chair), plain = backend.duplicate(chair);
        const auto at = [&](int id) { return backend.storedObjects()[backend.rowOf(id)]; };
        QCOMPARE(backend.meshUsers(chair), 2);
        QCOMPARE(backend.meshUsers(plain), 1);

        const PolyMesh shape = taller(at(chair).mesh);
        QVERIFY(backend.setMesh(linked, shape));
        QVERIFY(at(chair).mesh == shape && at(linked).mesh == shape);
        QVERIFY(at(plain).mesh != shape);
        backend.setColors({chair}, QColor("#aa3322"));
        backend.setMaterial({linked}, "roughness", 0.1);
        QCOMPARE(at(linked).color, QColor("#aa3322"));
        QCOMPARE(at(chair).material.roughness, 0.1f);
        QVERIFY(at(plain).color != at(chair).color && at(plain).material.roughness != 0.1f);

        // Where each is, and its modifiers, stay its own.
        backend.setTransform(chair, {5, 0, 0}, {}, {1, 1, 1});
        backend.addModifier(chair, "mirror");
        QVERIFY(at(linked).position != at(chair).position);
        QVERIFY(at(linked).modifiers.isEmpty());

        // One step each, back to the start and forward again.
        const QVector<SceneObject> end = backend.storedObjects();
        for (int i = 0; i < 5; ++i)
            backend.undo();
        QVERIFY(at(chair).mesh == makePrimitive("cube") && at(linked).mesh == makePrimitive("cube"));
        QCOMPARE(at(linked).color, SceneObject().color);
        for (int i = 0; i < 5; ++i)
            backend.redo();
        QCOMPARE(backend.storedObjects(), end);
        QCOMPARE(wrong(backend), QString());
    }

    void aDragOnOneShowsOnAllAndCancels() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.duplicateLinked(a);
        for (const bool animated : {false, true}) {
            if (animated)
                QVERIFY(backend.setKeyAt(a, "position", 1, {1, 0, 0}, {}));
            backend.previewMaterial({a}, "metallic", 0.8);
            QCOMPARE(backend.objects()[backend.rowOf(b)].material.metallic, 0.8f);
            backend.cancelMaterial();
            QCOMPARE(backend.objects()[backend.rowOf(b)].material.metallic, 0.0f);
            backend.previewMaterial({a}, "metallic", 0.5);
            backend.commitMaterial();
            QCOMPARE(backend.storedObjects()[backend.rowOf(b)].material.metallic, 0.5f);
            backend.undo();
            QCOMPARE(backend.storedObjects()[backend.rowOf(b)].material.metallic, 0.0f);
        }
        const PolyMesh cube = makePrimitive("cube");
        backend.previewMesh(b, taller(cube));
        QVERIFY(backend.storedObjects()[backend.rowOf(a)].mesh == taller(cube));
        backend.cancelTransform(b);
        QVERIFY(backend.storedObjects()[backend.rowOf(a)].mesh == cube);
    }

    void linksAreMadeAndParted() {
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere"), lamp = backend.add("point");
        QVERIFY(!backend.link({lamp}, a, true, true));
        QVERIFY(!backend.link({b}, lamp, true, true));
        QVERIFY(backend.link({b, lamp}, a, true, false));
        QCOMPARE(backend.storedObjects()[1].kind, QString("cube"));
        QCOMPARE(backend.meshUsers(a), 2);
        QCOMPARE(backend.materialUsers(a), 1);
        QVERIFY(!backend.link({b}, a, true, false));
        QVERIFY(backend.unlink({a, b}, true, true));
        QCOMPARE(backend.meshUsers(b), 1);
        QVERIFY(!backend.unlink({a, b}, true, true));
        backend.undo();
        QCOMPARE(backend.meshUsers(b), 2);
        backend.undo();
        QCOMPARE(backend.storedObjects()[1].kind, QString("sphere"));
        QCOMPARE(wrong(backend), QString());
    }

    void bakingAModifierPartsTheMesh() {
        Backend backend;
        const int a = backend.add("cube");
        backend.addModifier(a, "subdivision");
        const int b = backend.duplicateLinked(a);
        const int faces = int(evaluatedMesh(backend.storedObjects()[1]).faces.size());
        QVERIFY(backend.applyModifier(a, 0));
        QCOMPARE(backend.meshUsers(b), 1);
        QCOMPARE(int(backend.storedObjects()[0].mesh.faces.size()), faces);
        // The other still has the modifier, once.
        QCOMPARE(int(evaluatedMesh(backend.storedObjects()[1]).faces.size()), faces);
        QCOMPARE(backend.storedObjects()[1].material.shading, Shading::Auto);
    }

    void theFileKeepsWhatIsShared() {
        QTemporaryDir dir;
        const QString path = dir.filePath("chairs.omablend");
        Backend backend;
        const int chair = backend.add("cube");
        QVERIFY(backend.setMesh(chair, taller(makePrimitive("cube"))));
        const int linked = backend.duplicateLinked(chair), plain = backend.duplicate(chair);
        const int ball = backend.add("sphere");
        backend.duplicateLinked(ball);
        backend.setColors({linked}, QColor("#aa3322"));
        QVERIFY(backend.saveAs(path));

        // The mesh is there once, though three objects have it.
        const QJsonObject root = QJsonDocument::fromJson(read(path)).object();
        QCOMPARE(read(path).count("\"vertices\""), qsizetype(1));
        QCOMPARE(root.value("materials").toObject().size(), qsizetype(2));
        const QJsonArray objects = root.value("objects").toArray();
        QCOMPARE(objects[0].toObject().value("mesh"), objects[1].toObject().value("mesh"));
        QCOMPARE(objects[2].toObject().value("mesh").toObject().value("copyOf"), objects[0].toObject().value("mesh"));
        QVERIFY(!objects[0].toObject().contains("color") && objects[2].toObject().contains("color"));

        Backend again;
        QVERIFY2(again.open(path), qPrintable(again.error()));
        QVERIFY(sameScene(again.storedObjects(), backend.storedObjects()));
        QVERIFY(!again.dirty());
        for (int row = 0; row < backend.count(); ++row) {
            const SceneObject &was = backend.storedObjects()[row], &is = again.storedObjects()[row];
            QCOMPARE(is.key, was.key);
            QCOMPARE(again.meshUsers(is.id), backend.meshUsers(was.id));
        }
        QCOMPARE(again.storedObjects()[0].meshId, backend.storedObjects()[0].meshId);
        // An ordinary copy is still its own.
        QVERIFY(again.setMesh(again.storedObjects()[2].id, makePrimitive("cone")));
        QVERIFY(again.storedObjects()[0].mesh == backend.storedObjects()[0].mesh);
        QVERIFY(backend.rowOf(plain) == 2);
        // Saving what was opened writes the same bytes.
        again.undo();
        QVERIFY(again.saveAs(dir.filePath("again.omablend")));
        QCOMPARE(read(dir.filePath("again.omablend")), read(path));

        // Parting them is a change to save.
        QVERIFY(again.unlink({again.storedObjects()[0].id}, true, true));
        QVERIFY(again.dirty());
    }

    void tenThousandCopiesMakeASmallFile() {
        for (const char *linked : {"true", "false"}) {
            Backend backend;
            backend.keepNoHistory();
            QVERIFY(!apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Chair'},"
                                    " {'op': 'modifier', 'object': 'Chair', 'type': 'subdivision', 'levels': 3},"
                                    " {'op': 'modifier', 'object': 'Chair', 'index': 0, 'apply': true}]").isEmpty());
            QVERIFY(!apply(backend, QByteArray("[{'op': 'duplicate', 'object': 'Chair', 'count': 9999, 'offset': [2, 0, 0], 'linked': ")
                                        .append(linked).append("}]").constData()).isEmpty());
            QCOMPARE(backend.count(), 10000);
            QCOMPARE(backend.storedObjects().last().name, QString("Chair 10000"));
            const QByteArray data = backend.sceneData({});
            QCOMPARE(data.count("\"vertices\""), qsizetype(1));
            QVERIFY(data.size() < 5000000);
            QVector<SceneObject> back;
            SceneError error;
            QVERIFY(sceneFromJson(data, &back, &error));
            QVERIFY(sameScene(back, backend.storedObjects()));
        }
    }

    void idsLast() {
        QTemporaryDir dir;
        const QString path = dir.filePath("scene.omablend");
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'B'},"
                       " {'op': 'add', 'kind': 'cube', 'name': '#odd'}]");
        const QString key = named(backend, "B").key;
        QVERIFY(backend.saveAs(path));
        Backend other;
        QVERIFY(other.open(path));
        const QByteArray ops = "[{'op': 'set', 'object': '#" + key.toUtf8() + "', 'name': 'Renamed'}, {'op': 'remove', 'object': 'A'},"
                               " {'op': 'set', 'object': '#" + key.toUtf8() + "', 'move': [1, 0, 0]}, {'op': 'set', 'object': '#odd', 'move': [0, 1, 0]}]";
        const QJsonArray results = apply(other, ops.constData());
        QCOMPARE(results.size(), 4);
        QCOMPARE(results[2].toObject().value("objects").toArray()[0].toObject(),
                 (QJsonObject{{"id", key}, {"index", 0}, {"name", "Renamed"}}));
        QCOMPARE(named(other, "Renamed").key, key);
        QCOMPARE(resolveObject(other.storedObjects(), "#" + key, nullptr), 0);
        QString error;
        QCOMPARE(resolveObject(other.storedObjects(), QString("#nobody"), &error), -1);
        QVERIFY(error.contains("nobody"));
    }

    void filesWithoutIdsAreGivenTheSameOnes() {
        QTemporaryDir dir;
        const QString path = dir.filePath("old.omablend");
        const QByteArray old = json("{'format': 'omablend', 'version': 2, 'objects': ["
                                    "{'name': 'A', 'kind': 'cube', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff'},"
                                    "{'name': 'A', 'kind': 'cube', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff'}]}");
        QVERIFY(write(path, old));
        Backend one, two;
        QVERIFY(one.open(path) && two.open(path));
        QVERIFY(!one.dirty());
        QCOMPARE(one.storedObjects()[0].key, two.storedObjects()[0].key);
        QCOMPARE(one.storedObjects()[1].key, two.storedObjects()[1].key);
        QCOMPARE(wrong(one), QString());

        // The file as it was is kept, once, and never written over.
        one.setColor(one.storedObjects()[0].id, QColor("#112233"));
        QVERIFY(one.save());
        const QString kept = dir.filePath("old.version-2.omablend");
        QCOMPARE(one.keptOld(), kept);
        QCOMPARE(read(kept), old);
        one.setColor(one.storedObjects()[0].id, QColor("#445566"));
        QVERIFY(one.save());
        QVERIFY(one.keptOld().isEmpty());
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files).size(), 2);
        QVERIFY(write(path, QByteArray(old).replace("#ffffff", "#000000")));
        QVERIFY(two.open(path));
        two.setColor(two.storedObjects()[0].id, QColor("#112233"));
        QVERIFY(two.save());
        QCOMPARE(read(kept), old);
        // Saved elsewhere, the old file is untouched, so none is kept.
        QVERIFY(write(path, old));
        QVERIFY(QFile::remove(kept));
        QVERIFY(two.open(path));
        QVERIFY(two.saveAs(dir.filePath("elsewhere.omablend")));
        QVERIFY(!QFileInfo::exists(kept));
        QCOMPARE(read(path), old);
    }

    void aChangedFileIsMatchedById() {
        QTemporaryDir dir;
        const QString path = dir.filePath("scene.omablend");
        Backend window;
        const int a = window.add("cube"), b = window.add("cube"), c = window.duplicateLinked(b);
        QVERIFY(window.saveAs(path));
        window.select(b);
        Backend agent;
        QVERIFY(agent.open(path));
        apply(agent, "[{'op': 'remove', 'object': 0}, {'op': 'set', 'object': 0, 'name': 'Moved', 'color': '#ff0000'}]");
        QVERIFY(agent.save());
        QVERIFY(window.loadFromDisk());
        QCOMPARE(window.selectedId(), b);
        QCOMPARE(window.storedObjects()[0].name, QString("Moved"));
        QCOMPARE(window.storedObjects()[window.rowOf(c)].color, QColor("#ff0000"));
        QVERIFY(!window.dirty());
        QCOMPARE(wrong(window), QString());
        window.undo();
        QCOMPARE(window.rowOf(a), 0);
        QCOMPARE(wrong(window), QString());
    }

    void badFilesAreRefused_data() {
        QTest::addColumn<QByteArray>("first");
        QTest::addColumn<QByteArray>("second");
        QTest::addColumn<bool>("opens");
        const QByteArray plain = "'color': '#ffffff'";
        QTest::newRow("good") << plain + ", 'id': 'a1', 'mesh': 'm'" << QByteArray("'material': 'glass', 'mesh': {'copyOf': 'm'}, 'parent': 'a1'") << true;
        QTest::newRow("primitive") << plain + ", 'mesh': 'p'" << plain + ", 'mesh': 'p'" << true;
        QTest::newRow("same id") << plain + ", 'id': 'a1'" << plain + ", 'id': 'a1'" << false;
        QTest::newRow("spaced id") << plain + ", 'id': 'a 1'" << plain << false;
        QTest::newRow("number id") << plain + ", 'id': 4" << plain << false;
        QTest::newRow("no such mesh") << plain + ", 'mesh': 'x'" << plain << false;
        QTest::newRow("no such copy") << plain + ", 'mesh': {'copyOf': 'x'}" << plain << false;
        QTest::newRow("bad mesh") << plain + ", 'mesh': 'bad'" << plain << false;
        QTest::newRow("bad primitive") << plain + ", 'mesh': 'odd'" << plain << false;
        QTest::newRow("no such material") << QByteArray("'material': 'x'") << plain << false;
        QTest::newRow("material and colour") << plain + ", 'material': 'glass'" << plain << false;
        QTest::newRow("bad material") << QByteArray("'material': 'rough'") << plain << false;
        QTest::newRow("no such parent") << plain + ", 'parent': 'x'" << plain << false;
        QTest::newRow("own parent") << plain + ", 'id': 'a1', 'parent': 'a1'" << plain << false;
    }

    void badFilesAreRefused() {
        QFETCH(QByteArray, first);
        QFETCH(QByteArray, second);
        QFETCH(bool, opens);
        const QByteArray rest = ", 'kind': 'cube', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], ";
        const QByteArray file = "{'format': 'omablend', 'version': 3, 'objects': [{'name': 'A'" + rest + first + "}, {'name': 'B'" + rest + second
            + "}], 'materials': {'glass': {'color': '#ffffff', 'transmission': 1}, 'rough': {'color': '#ffffff', 'roughness': 3}},"
              " 'meshes': {'m': {'vertices': [[0, 0, 0], [1, 0, 0], [0, 1, 0]], 'faces': [[0, 1, 2]]}, 'p': {'primitive': 'cone'},"
              " 'odd': {'primitive': 'teapot'}, 'bad': {'vertices': [[0, 0, 0]], 'faces': [[0, 1, 2]]}}}";
        QVector<SceneObject> objects;
        SceneError error;
        QCOMPARE(sceneFromJson(json(file.constData()), &objects, &error), opens);
    }

    void operationsSayWhatElseChanged() {
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Chair'}, {'op': 'duplicate', 'object': 'Chair', 'count': 3, 'linked': true},"
                       " {'op': 'add', 'kind': 'point', 'name': 'Lamp'}]");
        QJsonArray results = apply(backend, "[{'op': 'set', 'object': 'Chair', 'color': '#ff0000'},"
                                            " {'op': 'set', 'object': 'Chair', 'move': [0, 1, 0]},"
                                            " {'op': 'bevel', 'objects': ['Chair', 'Chair 2'], 'width': 0.1},"
                                            " {'op': 'unlink', 'object': 'Chair 4', 'share': 'material'},"
                                            " {'op': 'set', 'object': 'Chair 4', 'color': '#00ff00'},"
                                            " {'op': 'link', 'object': 'Chair 4', 'to': 'Chair'}]");
        QCOMPARE(results.size(), 6);
        QCOMPARE(results[0].toObject().value("alsoChanged").toInt(), 3);
        QVERIFY(!results[1].toObject().contains("alsoChanged"));
        QCOMPARE(results[2].toObject().value("alsoChanged").toInt(), 2);
        QVERIFY(!results[4].toObject().contains("alsoChanged"));
        QCOMPARE(named(backend, "Chair 4").color, QColor("#ff0000"));
        // Named twice, the shared mesh was bevelled once.
        Backend alone;
        apply(alone, "[{'op': 'add', 'kind': 'cube'}, {'op': 'bevel', 'object': 0, 'width': 0.1}]");
        QVERIFY(named(backend, "Chair 3").mesh == alone.storedObjects()[0].mesh);
        QCOMPARE(wrong(backend), QString());

        for (const char *bad : {"[{'op': 'link', 'object': 'Lamp', 'to': 'Chair'}]", "[{'op': 'link', 'object': 'Chair', 'to': 'Lamp'}]",
                                "[{'op': 'link', 'object': 'Chair'}]", "[{'op': 'unlink', 'object': 'Chair', 'share': 'colour'}]"}) {
            QString error;
            apply(backend, bad, &error);
            QVERIFY2(!error.isEmpty(), bad);
        }
    }

    // Thousands of changes at random, each followed by a look at everything.
    void whatIsKeptAgreesWithTheList() {
        QRandomGenerator random(7);
        Backend backend;
        backend.add("cube");
        for (int step = 0; step < 1500; ++step) {
            const auto any = [&] { return backend.count() ? backend.storedObjects()[random.bounded(backend.count())].id : -1; };
            switch (random.bounded(16)) {
            case 0: backend.add(QStringList{"cube", "sphere", "point", "camera"}[random.bounded(4)]); break;
            case 1: backend.duplicate(any()); break;
            case 2: case 3: backend.duplicateLinked(any()); break;
            case 4: backend.remove(any()); break;
            case 5: backend.selectObjects({any(), any()}, false); backend.duplicateSelected(random.bounded(2)); break;
            case 6: backend.selectObjects({any(), any()}, false); backend.removeSelected(); break;
            case 7: backend.link({any(), any()}, any(), random.bounded(2), random.bounded(2)); break;
            case 8: backend.unlink({any()}, random.bounded(2), random.bounded(2)); break;
            case 9: backend.setColors({any(), any()}, QColor::fromRgb(random.generate() | 0xff000000)); break;
            case 10: backend.rename(any(), QString("Cube %1").arg(random.bounded(6))); break;
            case 11: backend.setParent({any()}, any()); break;
            case 12: backend.setMesh(any(), taller(makePrimitive(random.bounded(2) ? "cube" : "cone"))); break;
            case 13: case 14: backend.undo(); break;
            case 15: backend.redo(); break;
            }
            if (backend.count() > 40)
                while (backend.count() > 10)
                    backend.remove(any());
            const QString what = wrong(backend);
            QVERIFY2(what.isEmpty(), qPrintable(QString("step %1: %2").arg(step).arg(what)));
        }
    }

    void exportsHoldSharedGeometryOnce() {
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball'}, {'op': 'duplicate', 'object': 'Ball', 'count': 5, 'linked': true},"
                       " {'op': 'duplicate', 'object': 'Ball', 'name': 'Red'}, {'op': 'set', 'object': 'Red', 'color': '#ff0000'}]");
        GltfCounts counts;
        const QByteArray glb = glbBytes(backend.storedObjects(), &counts);
        const quint32 length = qFromLittleEndian<quint32>(glb.constData() + 12);
        const QJsonObject root = QJsonDocument::fromJson(glb.mid(20, length)).object();
        // The red one shares the triangles, but not the material.
        QCOMPARE(root.value("nodes").toArray().size(), 7);
        QCOMPARE(root.value("meshes").toArray().size(), 2);
        QCOMPARE(root.value("accessors").toArray().size(), 3);
        QCOMPARE(counts.objects, 7);
        QCOMPARE(counts.triangles % 7, 0);
    }

    // The same picture whether the tracer holds the copies once or apart.
    void tracedCopiesLookTheSame_data() {
        QTest::addColumn<QByteArray>("look");
        QTest::newRow("matte") << QByteArray("'color': '#cc8844'");
        QTest::newRow("metal") << QByteArray("'metallic': 1, 'roughness': 0.2");
        QTest::newRow("glass") << QByteArray("'transmission': 1, 'roughness': 0");
        QTest::newRow("glowing") << QByteArray("'emission': 2, 'color': '#ffcc88'");
        QTest::newRow("textured") << QByteArray("'texture': {'image': 'builtin:brick'}");
    }

    void tracedCopiesLookTheSame() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QFETCH(QByteArray, look);
        Backend backend;
        // Turned, stretched and mirrored, and over the size held once.
        apply(backend, "[{'op': 'add', 'kind': 'torus', 'name': 'Ring', 'position': [-1.1, 0, 0], 'modifiers': [{'type': 'subdivision', 'levels': 4}]},"
                       " {'op': 'modifier', 'object': 'Ring', 'index': 0, 'apply': true},"
                       " {'op': 'duplicate', 'object': 'Ring', 'count': 2, 'linked': true, 'offset': [1.1, 0, 0]},"
                       " {'op': 'set', 'object': 'Ring', 'rotation': [60, 20, 0]},"
                       " {'op': 'set', 'object': 'Ring 2', 'rotation': [30, 0, 50], 'scale': [1, 2, 0.7]},"
                       " {'op': 'set', 'object': 'Ring 3', 'rotation': [70, 0, 10], 'scale': [-1, 1, 1]},"
                       " {'op': 'add', 'kind': 'sun', 'rotation': [-50, 30, 0]},"
                       " {'op': 'add', 'kind': 'camera', 'position': [0, 0, 5], 'rotation': [0, 0, 0], 'fov': 40}]");
        QVERIFY(!apply(backend, ("[{'op': 'set', 'object': 'Ring', " + look + "}]").constData()).isEmpty());
        QVector<SceneObject> together = backend.storedObjects(), apart = together;
        QVERIFY(together[0].mesh.vertices.size() * 2 >= 100000);
        // Alike, but each with data of its own.
        for (SceneObject &object : apart)
            object.mesh.vertices.detach();
        PathTrace::Settings settings;
        settings.size = {96, 54};
        settings.samples = 32;
        settings.denoise = false;
        const SceneObject camera = together.last();
        const PathTrace::Result one = PathTrace::render(together, camera, {}, settings), two = PathTrace::render(apart, camera, {}, settings);
        QVERIFY2(one.problem.isEmpty() && two.problem.isEmpty(), qPrintable(one.problem + two.problem));
        double sum = 0;
        for (int y = 0; y < 54; ++y)
            for (int x = 0; x < 96; ++x)
                sum += std::abs(qGray(one.image.pixel(x, y)) - qGray(two.image.pixel(x, y)));
        const double apartBy = sum / (96 * 54);
        QVERIFY2(apartBy < 0.6, qPrintable(QString::number(apartBy)));
    }
};

QTEST_MAIN(SharingTests)
#include "sharing_tests.moc"
