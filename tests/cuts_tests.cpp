// Booleans that stay editable: objects cut by, joined with or kept within
// others, through moves, undo, the file, operations, copies and versions.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QSignalSpy>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "gltfexport.h"
#include "meshedit.h"
#include "picking.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
QByteArray json(const char *text) { return QByteArray(text).replace('\'', '"'); }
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
const SceneObject &named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return object;
    qFatal("No object named %s", qPrintable(name));
}
const SceneObject &named(const Backend &backend, const QString &name) { return named(backend.storedObjects(), name); }
double volume(const SceneObject &object) {
    return std::abs(meshVolume(evaluatedMesh(object)) * object.scale.x() * object.scale.y() * object.scale.z());
}
bool near(double a, double b, double within = 1e-3) { return std::abs(a - b) <= within; }

// A wall 4 by 3 by 0.5, and a window 1 by 1 through it.
const char *wall = "[{'op':'add','kind':'cube','name':'Wall','position':[0,1.5,0],'scale':[4,3,0.5]},"
                   " {'op':'add','kind':'cube','name':'Window','position':[0,1.5,0],'scale':[1,1,2]},"
                   " {'op':'boolean','object':'Wall','with':['Window'],'live':true}]";

// The scene read back from its own file.
QVector<SceneObject> reread(const Backend &backend) {
    QVector<SceneObject> objects;
    SceneError error;
    if (!sceneFromJson(backend.sceneData({}), &objects, &error))
        qWarning("not read back: %d %s", int(error.kind), qPrintable(error.args.join(", ")));
    return objects;
}
SceneError readError(const QByteArray &data) {
    QVector<SceneObject> objects;
    SceneError error;
    sceneFromJson(data, &objects, &error);
    return error;
}
} // namespace

class CutsTests : public QObject {
    Q_OBJECT

private slots:
    void aHoleFollowsWhatMakesIt() {
        Backend scene;
        QVERIFY(!apply(scene, wall).isEmpty());
        QCOMPARE(scene.count(), 2);
        QVERIFY(near(volume(named(scene, "Wall")), 5.5));
        QCOMPARE(named(scene, "Wall").mesh, makePrimitive("cube"));
        QVERIFY(named(scene, "Window").tool);
        QCOMPARE(named(scene, "Window").parent, named(scene, "Wall").id);

        // Moved half out of the wall's edge, reshaped, removed.
        apply(scene, "[{'op':'set','object':'Window','position':[2,1.5,0]}]");
        QVERIFY(near(volume(named(scene, "Wall")), 5.75));
        apply(scene, "[{'op':'set','object':'Window','position':[0,1.5,0],'scale':[2,1,2]}]");
        QVERIFY(near(volume(named(scene, "Wall")), 5));
        scene.setMesh(named(scene, "Window").id, makePrimitive("cylinder"));
        QVERIFY(volume(named(scene, "Wall")) > 5.01);
        scene.undo();
        QVERIFY(near(volume(named(scene, "Wall")), 5));
        scene.undo();
        QVERIFY(near(volume(named(scene, "Wall")), 5.75));
        scene.remove(named(scene, "Window").id);
        QVERIFY(near(volume(named(scene, "Wall")), 6));
        QVERIFY(named(scene, "Wall").modifiers.isEmpty());
        scene.undo();
        QVERIFY(near(volume(named(scene, "Wall")), 5.75));
        scene.redo();
        QVERIFY(near(volume(named(scene, "Wall")), 6));
    }

    void bothMovedTogetherIsNoNewCut() {
        Backend scene;
        apply(scene, wall);
        const PolyMesh was = evaluatedMesh(named(scene, "Wall"));
        // By odd amounts: the hole is its child, and goes with it.
        const int id = named(scene, "Wall").id;
        int same = 0;
        for (int i = 1; i <= 20; ++i) {
            scene.setTransform(id, {i * 0.37f, 1.5f + i * 0.013f, i * -0.71f}, {}, {4, 3, 0.5f});
            same += evaluatedMesh(named(scene, "Wall")).vertices.constData() == was.vertices.constData();
        }
        QVERIFY2(same >= 15, qPrintable(QString::number(same)));
        // Turned as well, it is the same shape to within what a float holds.
        for (int i = 1; i <= 20; ++i) {
            scene.setTransform(id, {i * 0.37f, 1.5f, 0}, {0, float(i * 7), 0}, {4, 3, 0.5f});
            QCOMPARE(evaluatedMesh(named(scene, "Wall")).vertices.size(), was.vertices.size());
            QVERIFY(near(volume(named(scene, "Wall")), 5.5, 1e-4));
        }
    }

    void joinsAndOverlaps() {
        Backend scene;
        apply(scene, "[{'op':'add','kind':'cube','name':'A'},{'op':'add','kind':'cube','name':'B','position':[0.5,0,0]},"
                     " {'op':'modifier','object':'A','type':'boolean','with':'B','how':'union'}]");
        QVERIFY(near(volume(named(scene, "A")), 1.5));
        apply(scene, "[{'op':'modifier','object':'A','index':0,'how':'intersection'}]");
        QVERIFY(near(volume(named(scene, "A")), 0.5));
        // Turned inside out, the other still cuts.
        apply(scene, "[{'op':'modifier','object':'A','index':0,'how':'difference'},{'op':'set','object':'B','scale':[-1,1,1]}]");
        QVERIFY(near(volume(named(scene, "A")), 0.5));
        // Off, it is whole, and the other stays out of sight.
        apply(scene, "[{'op':'modifier','object':'A','index':0,'enabled':false}]");
        QVERIFY(near(volume(named(scene, "A")), 1));
        QVERIFY(named(scene, "B").tool);
        apply(scene, "[{'op':'modifier','object':'A','index':0,'keep':true}]");
        QVERIFY(!named(scene, "B").tool);
        apply(scene, "[{'op':'modifier','object':'A','index':0,'remove':true}]");
        QVERIFY(!named(scene, "B").tool && !hasCuts(scene.storedObjects()));
    }

    void whatCutsMayBeCutAndRepeated() {
        Backend scene;
        // A row of three windows, made of one; each a frame's inside.
        apply(scene, wall);
        apply(scene, "[{'op':'set','object':'Window','position':[-1.2,1.5,0],'scale':[0.5,1,2]},"
                     " {'op':'modifier','object':'Window','type':'array','count':3,'offset':[1.2,0,0]}]");
        QVERIFY(near(volume(named(scene, "Wall")), 6 - 3 * 0.25));
        apply(scene, "[{'op':'add','kind':'cube','name':'Bar','position':[-1.2,1.5,0],'scale':[3,0.2,3]},"
                     " {'op':'modifier','object':'Window','type':'boolean','with':'Bar'}]");
        QCOMPARE(scene.count(), 3);
        // The bar crosses the first window, and reaches into the second.
        const double left = volume(named(scene, "Window"));
        QVERIFY(left < 3 && left > 2);
        const double whole = volume(named(scene, "Wall"));
        QVERIFY(whole > 6 - 3 * 0.25 + 0.04);
        apply(scene, "[{'op':'set','object':'Bar','position':[-1.2,9,0]}]");
        QVERIFY(near(volume(named(scene, "Wall")), 6 - 3 * 0.25));

        // Round in a circle it can't go.
        QString error;
        apply(scene, "[{'op':'modifier','object':'Bar','type':'boolean','with':'Wall'}]", &error);
        QVERIFY2(error.contains("itself shaped by"), qPrintable(error));
        apply(scene, "[{'op':'modifier','object':'Bar','type':'boolean','with':'Bar'}]", &error);
        QVERIFY2(error.contains("the object itself"), qPrintable(error));
        QCOMPARE(scene.addBoolean(named(scene, "Bar").id, named(scene, "Wall").id, "union"), -1);
    }

    void whatIsWrongIsSaid() {
        Backend scene;
        apply(scene, wall);
        QJsonArray results = apply(scene, "[{'op':'add','kind':'plane','name':'Sheet'},"
                                          " {'op':'modifier','object':'Wall','type':'boolean','with':'Sheet'}]");
        QVERIFY(results[1].toObject()["trouble"].toArray()[0].toString().contains("open surface"));
        QVERIFY(near(volume(named(scene, "Wall")), 5.5));
        results = apply(scene, "[{'op':'modifier','object':'Wall','index':1,'remove':true},"
                               " {'op':'add','kind':'cube','name':'All','position':[0,1.5,0],'scale':[9,9,9]},"
                               " {'op':'modifier','object':'Wall','type':'boolean','with':'All'}]");
        QVERIFY(results[2].toObject()["trouble"].toArray()[0].toString().contains("nothing would be left"));
        QString error;
        apply(scene, "[{'op':'modifier','object':'Wall','index':1,'apply':true}]", &error);
        QVERIFY2(error.contains("does nothing"), qPrintable(error));
        apply(scene, "[{'op':'set','object':'All','position':[30,0,0]}]");
        const QVector<ModifierTrouble> troubles = modifierTroubles(named(scene, "Wall"));
        QCOMPARE(troubles, (QVector<ModifierTrouble>{ModifierTrouble::None, ModifierTrouble::Missed}));
        apply(scene, "[{'op':'add','kind':'sun','name':'Sun'},{'op':'modifier','object':'Wall','type':'boolean','with':'Sun'}]", &error);
        QVERIFY2(error.contains("no shape"), qPrintable(error));
        apply(scene, "[{'op':'modifier','object':'Wall','type':'boolean'}]", &error);
        QVERIFY2(error.contains("with"), qPrintable(error));
        apply(scene, "[{'op':'modifier','object':'Wall','type':'array','with':'All'}]", &error);
        QVERIFY2(error.contains("a boolean's"), qPrintable(error));
    }

    void bakedItTakesWhatMadeItAlong() {
        Backend scene;
        apply(scene, wall);
        const QJsonArray results = apply(scene, "[{'op':'modifier','object':'Wall','index':0,'apply':true}]");
        QCOMPARE(results[0].toObject()["removedWithIt"].toArray(), QJsonArray{"Window"});
        QCOMPARE(scene.count(), 1);
        QVERIFY(near(volume(named(scene, "Wall")), 5.5));
        QVERIFY(named(scene, "Wall").modifiers.isEmpty());
        scene.undo();
        QCOMPARE(scene.count(), 2);
        QVERIFY(near(volume(named(scene, "Wall")), 5.5));
    }

    void itIsNotDrawnNorExported() {
        Backend scene;
        apply(scene, wall);
        const QVector<SceneObject> &shown = scene.objects();
        QVERIFY(!named(shown, "Window").visible && named(shown, "Window").outlined);
        QVERIFY(named(scene, "Window").visible);
        QVERIFY(!named(scene, "Window").isExported() && named(scene, "Wall").isExported());
        // Taken hold of in the window all the same.
        QCOMPARE(pickObject(shown, Ray{{0, 1.5f, 10}, {0, 0, -1}}), named(scene, "Window").id);
        // Hidden by hand it is gone from there, and cuts still.
        scene.setVisible(named(scene, "Window").id, false);
        QVERIFY(!named(scene.objects(), "Window").outlined);
        QVERIFY(near(volume(named(scene.objects(), "Wall")), 5.5));
        scene.showAll();
        QVERIFY(named(scene.objects(), "Window").outlined);

        const QByteArray glb = sceneGlbBytes(scene.storedObjects(), scene.timing());
        QVERIFY(glb.contains("Wall") && !glb.contains("\"Window\""));
    }

    void theFileKeepsIt() {
        Backend scene;
        apply(scene, wall);
        apply(scene, "[{'op':'modifier','object':'Wall','index':0,'keep':true}]");
        const QVector<SceneObject> back = reread(scene);
        QCOMPARE(back.size(), 2);
        QVERIFY(sameScene(back, scene.storedObjects()));
        QCOMPARE(evaluatedMesh(back[0]), evaluatedMesh(scene.storedObjects()[0]));

        // By place, for one written by hand, and what is no such object.
        const auto file = [](const QByteArray &modifier) {
            return json("{'format':'omablend','version':3,'objects':[{'name':'A','kind':'cube','position':[0,0,0],'rotation':[0,0,0],"
                        "'scale':[1,1,1],'color':'#ffffff','modifiers':[MOD]},{'name':'B','kind':'cube','position':[0.5,0,0],"
                        "'rotation':[0,0,0],'scale':[1,1,1],'color':'#ffffff'}]}").replace("MOD", QByteArray(modifier).replace('\'', '"'));
        };
        QVector<SceneObject> objects;
        SceneError error;
        QVERIFY(sceneFromJson(file("{'type':'boolean','with':1}"), &objects, &error));
        QVERIFY(near(volume(objects[0]), 0.5));
        QCOMPARE(objects[0].modifiers[0].with, objects[1].key);
        for (const char *bad : {"{'type':'boolean'}", "{'type':'boolean','with':0}", "{'type':'boolean','with':2}", "{'type':'boolean','with':-1}",
                                "{'type':'boolean','with':'nobody'}", "{'type':'boolean','with':1,'how':'glue'}",
                                "{'type':'boolean','with':1,'keep':3}", "{'type':'boolean','with':1,'count':3}", "{'type':'mirror','axes':[true,false,false],'with':1}"}) {
            const SceneError what = readError(file(bad));
            QVERIFY2(what.kind == SceneError::BadModifier, bad);
            QCOMPARE(what.args.value(0), QString("1"));
        }
    }

    void copiesAreCutByTheirOwn() {
        Backend scene;
        apply(scene, wall);
        scene.selectObjects({named(scene, "Wall").id, named(scene, "Window").id});
        scene.duplicateSelected();
        QCOMPARE(scene.count(), 4);
        const SceneObject copy = named(scene, "Wall 2");
        QCOMPARE(copy.modifiers[0].with, named(scene, "Window 2").key);
        apply(scene, "[{'op':'set','object':'Window 2','scale':[2,1,2]}]");
        QVERIFY(near(volume(named(scene, "Wall 2")), 5));
        QVERIFY(near(volume(named(scene, "Wall")), 5.5));

        // The same by an operation, twice over; and the wall alone, which is
        // still cut by what cuts the first.
        apply(scene, "[{'op':'duplicate','objects':['Wall','Window'],'offset':[0,0,5],'count':2}]");
        QCOMPARE(scene.count(), 8);
        for (int row = 4; row < 8; ++row) {
            const SceneObject &object = scene.storedObjects()[row];
            if (object.modifiers.isEmpty())
                continue;
            QVERIFY(near(volume(object), 5.5));
            QVERIFY(scene.rowOf(scene.withKey(object.modifiers[0].with)) >= 4);
        }
        apply(scene, "[{'op':'duplicate','object':'Wall','name':'Alone'}]");
        QCOMPARE(named(scene, "Alone").modifiers, named(scene, "Wall").modifiers);
    }

    void itMovesWithTheFrames() {
        Backend scene;
        apply(scene, wall);
        apply(scene, "[{'op':'key','object':'Window','channel':'position','keys':[{'frame':1,'value':[0,1.5,0],'ease':'linear'},"
                     "{'frame':11,'value':[10,1.5,0]}]}]");
        QVERIFY(near(volume(named(scene.shownAt(1), "Wall")), 5.5));
        QVERIFY(near(volume(named(scene.shownAt(3), "Wall")), 5.75));
        QVERIFY(near(volume(named(scene.shownAt(11), "Wall")), 6));
        QSignalSpy told(&scene, &QAbstractItemModel::dataChanged);
        scene.setCurrentFrame(3);
        bool mesh = false;
        for (const QList<QVariant> &one : told)
            mesh |= one[0].toModelIndex().row() == 0 && one[2].value<QList<int>>().contains(Backend::MeshRole);
        QVERIFY(mesh);
        const PolyMesh role = scene.data(scene.index(0), Backend::MeshRole).value<PolyMesh>();
        QVERIFY(near(std::abs(meshVolume(role)) * 6, 5.75));
    }

    void versionsComeTogether() {
        Backend scene;
        apply(scene, wall);
        const SceneState base = SceneState::of(scene);
        Backend theirs;
        theirs.startWith(base);
        apply(theirs, "[{'op':'add','kind':'cube','name':'Door','position':[1.4,1,0],'scale':[0.5,1,2]},"
                      " {'op':'modifier','object':'Wall','type':'boolean','with':'Door'}]");
        apply(scene, "[{'op':'set','object':'Window','position':[-1,1.5,0]}]");
        MergeResult merged = mergeScenes(base, SceneState::of(scene), SceneState::of(theirs), {});
        QVERIFY(merged.conflicts.isEmpty());
        QVERIFY(near(volume(named(merged.scene.objects, "Wall")), 5.25));
        QCOMPARE(named(merged.scene.objects, "Window").position.x(), -1.0f);
        // Only the wall asked for, its new door comes along.
        MergeOptions only;
        only.only = {named(scene, "Wall").key};
        merged = mergeScenes(base, SceneState::of(scene), SceneState::of(theirs), only);
        QCOMPARE(merged.scene.objects.size(), 3);
        QVERIFY(near(volume(named(merged.scene.objects, "Wall")), 5.25));

        // One took the window away, the other cut something more by it.
        Backend mine;
        mine.startWith(base);
        apply(mine, "[{'op':'remove','object':'Window'}]");
        theirs.startWith(base);
        apply(theirs, "[{'op':'add','kind':'cube','name':'Post'},{'op':'modifier','object':'Post','type':'boolean','with':'Window'}]");
        merged = mergeScenes(base, SceneState::of(mine), SceneState::of(theirs), {});
        QVERIFY(!merged.conflicts.isEmpty());
        QVERIFY(named(merged.scene.objects, "Post").modifiers.isEmpty());
        // Each cut one of two by the other.
        Backend both;
        apply(both, "[{'op':'add','kind':'cube','name':'A'},{'op':'add','kind':'cube','name':'B','position':[0.5,0,0]}]");
        const SceneState two = SceneState::of(both);
        mine.startWith(two), theirs.startWith(two);
        apply(mine, "[{'op':'modifier','object':'A','type':'boolean','with':'B'}]");
        apply(theirs, "[{'op':'modifier','object':'B','type':'boolean','with':'A'}]");
        merged = mergeScenes(two, SceneState::of(mine), SceneState::of(theirs), {});
        QVERIFY(!merged.conflicts.isEmpty());
        QCOMPARE(cutBy(merged.scene.objects[0]).size() + cutBy(merged.scene.objects[1]).size(), 1);
    }

    // One that takes long is made aside, and the drag goes on.
    void aSlowCutDoesNotHoldUpADrag() {
        Backend scene;
        apply(scene, wall);
        apply(scene, "[{'op':'add','kind':'sphere','name':'Ball'},{'op':'modifier','object':'Ball','type':'subdivision','levels':3},"
                     "{'op':'modifier','object':'Wall','index':0,'with':'Ball'},"
                     "{'op':'set','object':'Ball','position':[0,1.5,0]}]");
        const int ball = named(scene, "Ball").id;
        const PolyMesh start = evaluatedMesh(named(scene, "Wall"));
        const auto drag = [&](float x) { scene.previewTransforms({{ball, {x, 1.5f, 0}, {}, {1, 1, 1}}}); };
        drag(0.1f);
        QElapsedTimer took;
        took.start();
        for (int i = 0; i < 50; ++i)
            drag(0.2f + i * 0.01f);
        const qint64 all = took.elapsed();
        // The hole gets there while the drag is still going on.
        drag(1.75f);
        QTRY_VERIFY_WITH_TIMEOUT(volume(named(scene, "Wall")) > 5.65 && volume(named(scene, "Wall")) < 5.95, 60000);
        QTRY_COMPARE_WITH_TIMEOUT(named(scene, "Wall").pieces[0].into(0, 3), 1.75f / 4, 60000);
        const double there = volume(named(scene, "Wall"));
        QVERIFY2(all < 1000, qPrintable(QString::number(all)));
        // Dropped somewhere else, it is there at once; taken back, as it was.
        drag(0.5f);
        scene.commitTransforms();
        QCOMPARE(named(scene, "Wall").pieces[0].into(0, 3), 0.5f / 4);
        QVERIFY(near(volume(named(scene, "Wall")), std::abs(meshVolume(start)) * 6, 1e-3));
        QVERIFY(volume(named(scene, "Wall")) < there + 1);
        drag(1.0f), drag(1.2f);
        scene.cancelTransforms();
        QCOMPARE(named(scene, "Wall").pieces[0].into(0, 3), 0.5f / 4);
        // And nothing late comes after it.
        QTest::qWait(400);
        QCOMPARE(named(scene, "Wall").pieces[0].into(0, 3), 0.5f / 4);
        QVERIFY(!named(scene, "Window").tool);
        // Closed in the middle of it, no harm is done.
        auto closing = std::make_unique<Backend>();
        closing->startWith(SceneState::of(scene));
        const int id = closing->storedObjects()[closing->rowOf(closing->withKey(named(scene, "Ball").key))].id;
        for (int i = 0; i < 5; ++i)
            closing->previewTransforms({{id, {0.1f * i, 1.5f, 0}, {}, {1, 1, 1}}});
        closing.reset();
        QTest::qWait(50);
    }

    // Whatever is done, in whatever order, what is shown is what the file
    // read afresh shows, and undone it is what it was.
    void aNewReadingAlwaysAgrees() {
        QRandomGenerator random(7);
        for (int scene = 0; scene < 12; ++scene) {
            Backend backend;
            for (int i = 0; i < 6; ++i) {
                const int id = backend.add(i % 2 ? "cube" : "cylinder", {i * 0.6f, 0, 0});
                backend.setTransform(id, {i * 0.6f, 0.1f * i, 0}, {0, 10.0f * i, 0}, {1, 1 + 0.2f * i, 1});
            }
            const auto meshes = [](const QVector<SceneObject> &objects) {
                QVector<PolyMesh> all;
                for (const SceneObject &object : objects)
                    all << evaluatedMesh(object);
                return all;
            };
            int made = 0;
            for (int step = 0; step < 40 && backend.count() > 2; ++step) {
                const QVector<SceneObject> objects = backend.storedObjects();
                const auto any = [&] { return objects[random.bounded(int(objects.size()))]; };
                const SceneObject one = any(), other = any();
                const QVector<PolyMesh> before = meshes(objects);
                const QVector<SceneObject> was = objects;
                switch (random.bounded(9)) {
                case 0: case 1: case 2:
                    made += backend.addBoolean(one.id, other.id, QStringList{"difference", "union", "intersection"}[random.bounded(3)]) >= 0;
                    break;
                case 3: case 4: {
                    const QVector3D by(random.bounded(2.0) - 1, random.bounded(1.0) - 0.5, random.bounded(1.0) - 0.5);
                    backend.setTransform(one.id, one.position + by, one.rotation + by * 40, one.scale);
                    break;
                }
                case 5: backend.setModifierEnabled(one.id, 0, random.bounded(2)); break;
                case 6: backend.removeModifier(one.id, 0); break;
                case 7: if (objects.size() > 4) backend.remove(one.id); else backend.duplicate(one.id); break;
                case 8: backend.setParent({one.id}, other.id); break;
                }
                const QVector<SceneObject> now = backend.storedObjects();
                const QVector<SceneObject> back = reread(backend);
                QCOMPARE(back.size(), now.size());
                for (int row = 0; row < now.size(); ++row) {
                    QVERIFY(evaluatedMesh(back[row]) == evaluatedMesh(now[row]));
                    QCOMPARE(back[row].tool, now[row].tool);
                    QCOMPARE(modifierTroubles(back[row]), modifierTroubles(now[row]));
                    QCOMPARE(evaluatedMesh(backend.objects()[row]), evaluatedMesh(now[row]));
                }
                if (!sameScene(was, now) && random.bounded(3) == 0) {
                    backend.undo();
                    QVERIFY(meshes(backend.storedObjects()) == before);
                    backend.redo();
                    QVERIFY(meshes(backend.storedObjects()) == meshes(now));
                }
            }
            QVERIFY(made > 0);
        }
    }

    // A baked boolean works on the object as it is seen, whatever its
    // modifiers make of it.
    void bakedOnesSeeTheModifiers() {
        const char *two = "[{'op':'add','kind':'cube','name':'A','modifiers':[{'type':'array','count':2,'offset':[2,0,0]}]},"
                          " {'op':'add','kind':'cube','name':'B','position':[2.5,0,0],'scale':[1,0.5,0.5]},"
                          " {'op':'boolean','object':'A','with':['B'],'how':'%1'}]";
        for (const auto &[how, left] : {std::pair{"difference", 2 - 0.125}, {"union", 2 + 0.125}, {"intersection", 0.125}}) {
            Backend scene;
            QString error;
            const QJsonArray done = apply(scene, qPrintable(QString(two).arg(how)), &error);
            QVERIFY2(!done.isEmpty(), qPrintable(error));
            QCOMPARE(done.last().toObject().value("modifiersApplied").toArray(), QJsonArray{"array"});
            QVERIFY(named(scene, "A").modifiers.isEmpty());
            QVERIFY2(qAbs(volume(named(scene, "A")) - left) < 1e-3, qPrintable(QString("%1: %2").arg(how).arg(volume(named(scene, "A")))));
        }
        // In the window the same, as one step.
        Backend window;
        apply(window, "[{'op':'add','kind':'cube','name':'A','modifiers':[{'type':'array','count':2,'offset':[2,0,0]}]},"
                      " {'op':'add','kind':'cube','name':'B','position':[2.5,0,0],'scale':[1,0.5,0.5]}]");
        const QVector<SceneObject> before = window.storedObjects();
        window.select(before[0].id);
        window.selectObjects({before[1].id, before[0].id});
        QVERIFY2(window.combineSelected("difference"), qPrintable(window.error()));
        QCOMPARE(window.count(), 1);
        QVERIFY(qAbs(volume(window.storedObjects()[0]) - (2 - 0.125)) < 1e-3);
        window.undo();
        QCOMPARE(window.storedObjects(), before);

        // Linked ones keep their own modifiers and shape.
        Backend linked;
        apply(linked, "[{'op':'add','kind':'cube','name':'A','modifiers':[{'type':'array','count':2,'offset':[2,0,0]}]},"
                      " {'op':'duplicate','object':'A','offset':[0,5,0],'linked':true,'name':'L'},"
                      " {'op':'add','kind':'cube','name':'B','position':[2.5,0,0],'scale':[1,0.5,0.5]},"
                      " {'op':'boolean','object':'A','with':['B']}]");
        QVERIFY(qAbs(volume(named(linked, "L")) - 2) < 1e-3);
        QCOMPARE(named(linked, "L").modifiers.size(), 1);
    }

    // A live cut comes to the same before another cut as after, so it stays.
    void aLiveCutStaysThroughABakedOne() {
        Backend scene;
        const QJsonArray done = apply(scene, "[{'op':'add','kind':'cube','name':'Wall','scale':[4,2,0.2]},"
                                             " {'op':'add','kind':'cube','name':'Window','position':[-1,0,0],'scale':0.5},"
                                             " {'op':'add','kind':'cube','name':'Door','position':[1,0,0],'scale':0.5},"
                                             " {'op':'boolean','object':'Wall','with':['Window'],'live':true},"
                                             " {'op':'boolean','object':'Wall','with':['Door']}]");
        QVERIFY(!done.isEmpty() && !done.last().toObject().contains("modifiersApplied"));
        QCOMPARE(named(scene, "Wall").modifiers.size(), 1);
        QCOMPARE(scene.count(), 2);
        QVERIFY(qAbs(volume(named(scene, "Wall")) - (1.6 - 2 * 0.05)) < 1e-3);
    }
};

QTEST_GUILESS_MAIN(CutsTests)
#include "cuts_tests.moc"
