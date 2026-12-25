// Shapes (see shapekeys.h): the forms a mesh can take, how much of each shows,
// and their way to glTF and back, with the motion of everything else.

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>

#include "backend.h"
#include "describe.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "gltfstage.h"
#include "importmotion.h"
#include "modifiers.h"
#include "objimport.h"
#include "picking.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shapekeys.h"
#include "shownscene.h"

namespace {
QJsonArray apply(Backend &backend, const QByteArray &ops, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"'));
    if (!document.isArray())
        qFatal("not JSON: %s", ops.constData());
    Backend copy;
    copy.startFrom(backend);
    const bool ok = applyOps(copy, document.array(), &results, &why, &failedAt);
    if (ok)
        backend.takeFrom(copy, int(document.array().size()));
    if (error)
        *error = why;
    else if (!ok) // A test that went on would check a scene nothing was done to.
        qFatal("refused: %s", qPrintable(why));
    return ok ? results : QJsonArray();
}
const SceneObject &named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return object;
    qFatal("No object named %s", qPrintable(name));
}
const SceneObject &named(const Backend &backend, const QString &name) { return named(backend.storedObjects(), name); }
SceneObject shownAt(const Backend &backend, const QString &name, double frame) { return named(shownScene(backend.storedObjects(), frame), name); }
bool near(const QVector3D &a, const QVector3D &b, float off = 1e-4f) { return (a - b).length() < off; }
#define COMPARE_AT(actual, wantX, wantY, wantZ, off) \
    do { \
        const QVector3D is = (actual), want(wantX, wantY, wantZ); \
        QVERIFY2(near(is, want, off), qPrintable(QString("%1 %2 %3").arg(is.x()).arg(is.y()).arg(is.z()))); \
    } while (false)

// A plate of four points, and one with its last point a unit higher.
const QByteArray plates =
    "{'op':'add','kind':'mesh','name':'Flat','mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,-1],[0,0,-1]],'faces':[[0,1,2,3]]}},"
    "{'op':'add','kind':'mesh','name':'Bent','mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,-1],[0,1,-1]],'faces':[[0,1,2,3]]}}";

void startPlates(Backend &backend, const QByteArray &more = {}) {
    backend.newScene();
    apply(backend, "[" + plates + ",{'op':'shape','object':'Flat','name':'up','from':'Bent'},{'op':'remove','object':'Bent'}" + (more.isEmpty() ? "" : "," + more) + "]");
}

// Moves a point in the mesh of cloth would make: all of them, by odd amounts.
QVector<QVector3D> waves(int side, double phase) {
    QVector<QVector3D> moves;
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            moves << QVector3D(float(0.02 * std::sin(x * 0.31 + phase)), float(0.1 * std::sin(x * 0.13 + y * 0.07 + phase)), float(0.03 * std::cos(y * 0.21 + phase * 2)));
    return moves;
}

QVector<SceneObject> reloaded(const Backend &backend) {
    const QByteArray json = sceneToJson(backend.storedObjects());
    QVector<SceneObject> objects;
    SceneError error;
    if (!sceneFromJson(json, &objects, &error))
        qFatal("The scene didn't open again: %s", qPrintable(error.args.join(' ')));
    return objects;
}

ObjImport throughGltf(const Backend &backend, const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        qFatal("can't write");
    file.write(sceneGlbBytes(backend.storedObjects(), backend.timing()));
    file.close();
    ObjImport model;
    QStringList leftOut;
    readGltf(path, &model, nullptr, &leftOut);
    model.leftOut = leftOut;
    return model;
}

// Where each point of an object is in the scene.
QVector<QVector3D> worldPoints(const SceneObject &object) {
    const QMatrix4x4 at = objectTransform(object);
    QVector<QVector3D> points;
    for (const QVector3D &v : evaluatedMesh(object).vertices)
        points << at.map(v);
    return points;
}
// How far the farthest of some points is from the nearest of the others.
float apart(const QVector<QVector3D> &some, const QVector<QVector3D> &others) {
    float most = 0;
    for (const QVector3D &point : some) {
        float least = 1e9f;
        for (const QVector3D &other : others)
            least = std::min(least, (point - other).length());
        most = std::max(most, least);
    }
    return most;
}
} // namespace

class ShapeTests : public QObject {
    Q_OBJECT
private slots:
    void aShapeIsWhatDiffers() {
        Backend backend;
        startPlates(backend);
        const SceneObject &flat = named(backend, "Flat");
        QCOMPARE(flat.mesh.shapes.size(), 1);
        QCOMPARE(flat.mesh.shapes[0].points, QVector<int>{3});
        QCOMPARE(evaluatedMesh(flat).vertices[3], QVector3D(0, 0, -1));
        apply(backend, "[{'op':'shape','object':'Flat','name':'up','weight':0.5}]");
        COMPARE_AT(evaluatedMesh(named(backend, "Flat")).vertices[3], 0, 0.5, -1, 1e-5f);
        // Further than all of it, and the other way.
        apply(backend, "[{'op':'shape','object':'Flat','name':'up','weight':-1.5}]");
        COMPARE_AT(evaluatedMesh(named(backend, "Flat")).vertices[3], 0, -1.5, -1, 1e-5f);
        // Taken from itself, as its shapes add up to now.
        apply(backend, "[{'op':'shape','object':'Flat','name':'down','from':'Flat'}]");
        QCOMPARE(named(backend, "Flat").mesh.shapes.size(), 2);
        COMPARE_AT(movesOf(named(backend, "Flat").mesh.shapes[1], 4)[3], 0, -1.5, 0, 1e-5f);
    }

    void refusals() {
        Backend backend;
        startPlates(backend, "{'op':'add','kind':'cube','name':'Box'},{'op':'add','kind':'camera','name':'Eye'}");
        QString error;
        apply(backend, "[{'op':'shape','object':'Flat','name':'box','from':'Box'}]", &error);
        QVERIFY2(error.contains("points"), qPrintable(error));
        apply(backend, "[{'op':'shape','object':'Eye','name':'box'}]", &error);
        QVERIFY2(error.contains("no shapes"), qPrintable(error));
        apply(backend, "[{'op':'shape','object':'Flat','name':'gone','remove':true}]", &error);
        QVERIFY2(error.contains("no shape \"gone\""), qPrintable(error));
        apply(backend, "[{'op':'shape','object':'Flat','name':'up','weight':'min(bend / 90, 1)'}]", &error);
        QVERIFY2(error.contains("bone"), qPrintable(error));
        apply(backend, "[{'op':'key','object':'Flat','channel':'shape.gone','frame':1,'value':1}]", &error);
        QVERIFY2(!error.isEmpty(), "a key for a shape there isn't");
    }

    void keysAndFormulas() {
        Backend backend;
        startPlates(backend, "{'op':'key','object':'Flat','channel':'shape.up','keys':[{'frame':1,'value':0,'ease':'linear'},{'frame':11,'value':1}]},"
                             "{'op':'add','kind':'mesh','name':'Other','mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,-1],[0,1,-1]],'faces':[[0,1,2,3]]}},"
                             "{'op':'shape','object':'Other','name':'s','from':'Flat','weight':'frame / 10'}");
        COMPARE_AT(evaluatedMesh(shownAt(backend, "Flat", 6)).vertices[3], 0, 0.5, -1, 1e-4f);
        COMPARE_AT(evaluatedMesh(shownAt(backend, "Other", 5)).vertices[3], 0, 0.5, -1, 1e-4f);
        // A weight that has keys isn't set by hand.
        QString error;
        apply(backend, "[{'op':'shape','object':'Flat','name':'up','weight':1}]", &error);
        QVERIFY2(error.contains("keys"), qPrintable(error));
        // A new name takes the keys along, and removing takes them away.
        apply(backend, "[{'op':'shape','object':'Flat','name':'up','rename':'lift.L'}]");
        COMPARE_AT(evaluatedMesh(shownAt(backend, "Flat", 6)).vertices[3], 0, 0.5, -1, 1e-4f);
        const SceneObject back = named(reloaded(backend), "Flat"), was = named(backend, "Flat");
        QVERIFY(back.mesh == was.mesh);
        QVERIFY(back.tracks == was.tracks);
        QVERIFY(back.rig == was.rig);
        apply(backend, "[{'op':'shape','object':'Flat','name':'lift.L','remove':true}]");
        QVERIFY(named(backend, "Flat").tracks.isEmpty());
        QVERIFY(named(backend, "Flat").mesh.shapes.isEmpty());
        backend.undo();
        QCOMPARE(named(backend, "Flat").tracks.size(), 1);
    }

    void sharedMeshesShareShapesNotWeights() {
        Backend backend;
        startPlates(backend, "{'op':'duplicate','object':'Flat','name':'Twin','linked':true},{'op':'shape','object':'Twin','name':'up','weight':1}");
        COMPARE_AT(evaluatedMesh(named(backend, "Flat")).vertices[3], 0, 0, -1, 1e-5f);
        COMPARE_AT(evaluatedMesh(named(backend, "Twin")).vertices[3], 0, 1, -1, 1e-5f);
        apply(backend, "[{'op':'shape','object':'Flat','name':'up','rename':'high'}]");
        QCOMPARE(named(backend, "Twin").rig.shapes.keys(), QStringList{"high"});
        COMPARE_AT(evaluatedMesh(named(backend, "Twin")).vertices[3], 0, 1, -1, 1e-5f);
    }

    // What the panel does: a drag of a slider is one step, and with keys sets one.
    void weightsFromTheWindow() {
        Backend backend;
        startPlates(backend);
        const int id = named(backend, "Flat").id;
        backend.select(id);
        const auto weight = [&] { return named(backend.objects(), "Flat").rig.shapes.value("up").value; };
        for (double at : {0.2, 0.5, 0.8})
            backend.previewShapeWeight(id, "up", at);
        QCOMPARE(weight(), 0.8);
        backend.commitMaterial();
        QCOMPARE(weight(), 0.8);
        backend.undo();
        QCOMPARE(weight(), 0.0);
        QVERIFY(backend.setShapeWeight(id, "up", 0.5));
        QVERIFY(backend.insertKey("shape.up"));
        backend.setCurrentFrame(10);
        for (double at : {0.7, 1.0})
            backend.previewShapeWeight(id, "up", at);
        backend.commitMaterial();
        const Track *track = trackFor(named(backend, "Flat").tracks, {Channel::Shape, "up"});
        QVERIFY(track);
        QCOMPARE(track->keys.size(), 2);
        QCOMPARE(track->keys[1].value.x(), 1.0f);
        QVERIFY(!backend.setShapeWeight(id, "gone", 1));
        QVERIFY(backend.setFormula(id, "number.w", "0.25"));
        QVERIFY(backend.removeShape(id, "up"));
        QVERIFY(named(backend, "Flat").tracks.isEmpty());
        // The form of the other one selected.
        apply(backend, "[{'op':'add','kind':'mesh','name':'Bent','mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,-1],[0,1,-1]],'faces':[[0,1,2,3]]}}]");
        backend.select(named(backend, "Bent").id);
        QCOMPARE(backend.shapeToTake(backend.selectedIds()), -1);
        backend.toggleSelected(id);
        QCOMPARE(backend.shapeToTake(backend.selectedIds()), named(backend, "Bent").id);
        QVERIFY(backend.takeShape());
        QCOMPARE(named(backend, "Flat").rig.shapes.value("Bent").value, 1.0);
        QVERIFY(shapeNamed(named(backend, "Flat").mesh, "Bent"));
    }

    // The file gives back the very same numbers, however few or many move.
    void packedAndBack() {
        for (int side : {1, 5, 37}) {
            const ShapeKey all = shapeKeyOf("all", waves(side, 0.4));
            ShapeKey back;
            QVERIFY(unpacked(packed(all), side * side, &back));
            back.name = all.name;
            QVERIFY(back == all);
            QVector<QVector3D> few(side * side);
            for (int i = 0; i < few.size(); i += 7)
                few[i] = {0.1f * i, -3.0f, 1e-5f};
            const ShapeKey some = shapeKeyOf("some", few);
            QCOMPARE(movedBy(some), (few.size() + 6) / 7);
            QVERIFY(unpacked(packed(some), few.size(), &back));
            back.name = some.name;
            QVERIFY(back == some);
        }
    }

    // A file from a stranger can say anything; none of it may read past its end.
    void brokenShapesAreRefused() {
        const PackedShape good = packed(shapeKeyOf("x", waves(20, 1)));
        ShapeKey shape;
        for (int size = 0; size < good.moves.size(); size += 13) {
            PackedShape cut = good;
            cut.moves.truncate(size);
            QVERIFY(!unpacked(cut, 400, &shape));
        }
        for (qsizetype moved : {qsizetype(-1), qsizetype(401), qsizetype(1) << 40}) {
            PackedShape wrong = good;
            wrong.moved = moved;
            QVERIFY(!unpacked(wrong, 400, &shape));
        }
        for (int i = 0; i < 3000; ++i) {
            PackedShape noise = good;
            noise.moves[i % noise.moves.size()] = char(i * 37);
            noise.step = i % 7 ? noise.step : i - 1500;
            if (unpacked(noise, 400, &shape))
                for (const QVector3D &move : std::as_const(shape.moves))
                    QVERIFY(std::isfinite(move.x()) && std::isfinite(move.y()) && std::isfinite(move.z()));
        }
        Backend backend;
        startPlates(backend);
        QJsonObject scene = QJsonDocument::fromJson(sceneToJson(backend.storedObjects())).object();
        const QByteArray text = QJsonDocument(scene).toJson();
        QVERIFY(text.contains("\"moved\": 1"));
        QVector<SceneObject> objects;
        SceneError error;
        QVERIFY(!sceneFromJson(QByteArray(text).replace("\"moved\": 1", "\"moved\": 5"), &objects, &error));
    }

    // What 100 frames of a cloth of 10,000 points cost.
    void aHundredShapesOfCloth() {
        constexpr int side = 100;
        SceneObject cloth;
        cloth.kind = "mesh";
        cloth.name = "Cloth";
        cloth.key = "cloth";
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x)
                cloth.mesh.vertices << QVector3D(x * 0.01f, 0, y * 0.01f);
        for (int y = 0; y + 1 < side; ++y)
            for (int x = 0; x + 1 < side; ++x)
                cloth.mesh.faces << QVector<int>{y * side + x, (y + 1) * side + x, (y + 1) * side + x + 1, y * side + x + 1};
        const qsizetype bare = sceneToJson({cloth}).size();
        qint64 held = 0;
        for (int i = 0; i < 100; ++i) {
            cloth.mesh.shapes << shapeKeyOf(QString("frame %1").arg(i), waves(side, i * 0.07));
            held += cloth.mesh.shapes.last().moves.capacity() * qint64(sizeof(QVector3D)) + cloth.mesh.shapes.last().points.capacity() * qint64(sizeof(int));
        }
        QElapsedTimer timer;
        timer.start();
        const QByteArray json = sceneToJson({cloth});
        const qint64 wrote = timer.restart();
        QVector<SceneObject> back;
        SceneError error;
        QVERIFY(sceneFromJson(json, &back, &error));
        const qint64 read = timer.restart();
        QVERIFY(back[0].mesh.shapes == cloth.mesh.shapes);
        QVector<float> weights(100, 0);
        weights[40] = weights[41] = 0.5f;
        timer.restart();
        const PolyMesh shaped = shapedBy(cloth.mesh, weights);
        qInfo("100 shapes of 10,000 points: %lld bytes held, %lld in the file; written in %lld ms, read in %lld ms, two mixed in %lld us", held,
              qint64(json.size() - bare), wrote, read, timer.nsecsElapsed() / 1000);
        QCOMPARE(shaped.vertices.size(), side * side);
        QVERIFY(held <= 12 * 1000 * 1000 + 100 * 64);
        QVERIFY(json.size() - bare < 9 * 1000 * 1000);
    }

    // What makes other points takes the shapes along, or says why it can't.
    void otherPointsCarryThemAlong() {
        Backend backend;
        backend.newScene();
        apply(backend, "[{'op':'add','kind':'sphere','name':'Ball'},"
                       "{'op':'sculpt','object':'Ball','shape':'nose','strokes':[{'brush':'draw','at':['front',0,0],'radius':0.3,'amount':0.2}]}]");
        const auto reach = [&](float weight) {
            SceneObject ball = named(backend, "Ball");
            ball.rig.shapes["nose"].value = weight;
            float most = 0;
            for (const QVector3D &v : evaluatedMesh(ball).vertices)
                most = std::max(most, objectTransform(ball).map(v).z() - ball.position.z());
            return most;
        };
        const float plain = reach(0), nosed = reach(1);
        QVERIFY(nosed - plain > 0.1f);
        for (const char *op : {"[{'op':'remesh','object':'Ball','size':0.06}]", "[{'op':'simplify','object':'Ball','faces':900}]",
                               "[{'op':'inset','object':'Ball','faces':[0],'amount':0.001}]"}) {
            apply(backend, op);
            QCOMPARE(named(backend, "Ball").mesh.shapes.size(), 1);
            QVERIFY2(std::abs(reach(0) - plain) < 0.03f, op);
            QVERIFY2(std::abs(reach(1) - nosed) < 0.05f, qPrintable(QString("%1: %2 for %3").arg(op).arg(reach(1)).arg(nosed)));
        }
        QString error;
        apply(backend, "[{'op':'add','kind':'cube','name':'Tool','position':[0,3,0]},{'op':'boolean','object':'Ball','with':['Tool'],'how':'union'}]", &error);
        QVERIFY2(!error.isEmpty() || named(backend, "Ball").mesh.shapes.size() == 1, "a shape went without a word");
    }

    void sculptingIntoAShapeLeavesTheBase() {
        Backend backend;
        backend.newScene();
        apply(backend, "[{'op':'add','kind':'sphere','name':'Ball'}]");
        const PolyMesh before = named(backend, "Ball").mesh;
        apply(backend, "[{'op':'sculpt','object':'Ball','shape':'a','strokes':[{'brush':'draw','at':['front',0,0],'radius':0.3,'amount':0.2}]},"
                       "{'op':'sculpt','object':'Ball','shape':'a','strokes':[{'brush':'draw','at':['front',0.3,0],'radius':0.2,'amount':0.1}]}]");
        const PolyMesh after = named(backend, "Ball").mesh;
        QCOMPARE(after.vertices, before.vertices);
        QCOMPARE(after.shapes.size(), 1);
        QVERIFY(!after.shapes[0].points.isEmpty()); // Only what the brush reached.
        // Sculpting the base then takes the shape along.
        apply(backend, "[{'op':'sculpt','object':'Ball','strokes':[{'brush':'inflate','at':'all','radius':0.2,'amount':0.1}]}]");
        QVERIFY(named(backend, "Ball").mesh.vertices != before.vertices);
        QCOMPARE(named(backend, "Ball").mesh.shapes, after.shapes);
    }

    // An elbow that fills out as it bends, all from a formula.
    void anElbowMendsItself() {
        Backend backend;
        backend.newScene();
        for (const char *scale : {"[0.3,2,0.3]", "[0.5,2,0.2]"}) {
            backend.newScene();
            apply(backend, QByteArray("[{'op':'add','kind':'cube','name':'Arm','position':[0,1,0],'scale':") + scale + "},"
                           "{'op':'skeleton','bones':[{'name':'Upper','head':[0,0,0],'tail':[0,1,0]},{'name':'Lower','parent':'Upper','tail':[0,2,0]}]},"
                           "{'op':'skin','object':'Arm','root':'Upper'},"
                           "{'op':'sculpt','object':'Arm','shape':'elbow','strokes':[{'brush':'grab','at':[0,2,0.1],'radius':3,'move':[0,0,0.2]}]},"
                           "{'op':'shape','object':'Arm','name':'elbow','weight':'min(bend / 90, 1)','bone':'Lower'},"
                           "{'op':'pose','frame':1,'bones':{'Lower':null}},{'op':'pose','frame':11,'bones':{'Lower':[45,0,0]}},"
                           "{'op':'pose','frame':21,'bones':{'Lower':[90,0,0],'Upper':[0,0,30]}}]");
            QCOMPARE(shownAt(backend, "Arm", 1).rig.shapes["elbow"].value, 0.0);
            QVERIFY(std::abs(shownAt(backend, "Arm", 11).rig.shapes["elbow"].value - 0.5) < 1e-3);
            QVERIFY(std::abs(shownAt(backend, "Arm", 21).rig.shapes["elbow"].value - 1) < 1e-3);
            QVERIFY(evaluatedMesh(shownAt(backend, "Arm", 21)).vertices != evaluatedMesh(shownAt(backend, "Arm", 1)).vertices);
        }
        const QString file = reloaded(backend)[0].rig.shapes["elbow"].bone;
        QCOMPARE(file, named(backend, "Lower").key);
        QVERIFY(QJsonDocument(describeScene(backend.storedObjects(), backend.timing(), 21, "x")).toJson().contains("elbow"));
    }

    // What two agents did to one object: one its weight, the other its place.
    void changesAreToldAndMerged() {
        Backend base;
        startPlates(base);
        Backend mine, theirs;
        mine.startFrom(base);
        theirs.startFrom(base);
        apply(mine, "[{'op':'set','object':'Flat','position':[0,3,0]}]");
        apply(theirs, "[{'op':'shape','object':'Flat','name':'up','weight':0.5}]");
        const QByteArray told = QJsonDocument(diffScenes(SceneState::of(base), SceneState::of(theirs))).toJson();
        QVERIFY2(told.contains("shapes"), told.constData());
        const MergeResult merged = mergeScenes(SceneState::of(base), SceneState::of(mine), SceneState::of(theirs));
        QCOMPARE(merged.conflicts.size(), 0);
        QCOMPARE(merged.scene.objects[0].position.y(), 3.0f);
        QCOMPARE(merged.scene.objects[0].rig.shapes["up"].value, 0.5);
    }

    // The steps to undo weigh what shapes keep.
    void undoCountsWhatShapesKeep() {
        Backend backend;
        backend.newScene();
        apply(backend, "[{'op':'add','kind':'sphere','name':'Ball'},{'op':'remesh','object':'Ball','size':0.02}]");
        const qint64 before = backend.undoBytes();
        apply(backend, "[{'op':'sculpt','object':'Ball','shape':'a','strokes':[{'brush':'inflate','at':'all','radius':0.2,'amount':0.1}]}]");
        apply(backend, "[{'op':'shape','object':'Ball','name':'a','remove':true}]");
        QVERIFY(backend.undoBytes() - before >= named(backend, "Ball").mesh.vertices.size() * qint64(sizeof(QVector3D)));
    }

    // What the window and a plain render draw is the mesh as the frame has it,
    // with nothing cutting or bending it, and by a formula as by keys.
    void drawnAsTheFrameHasIt() {
        Backend backend;
        startPlates(backend, "{'op':'key','object':'Flat','channel':'shape.up','keys':[{'frame':1,'value':0,'ease':'linear'},{'frame':11,'value':1}]},"
                             "{'op':'add','kind':'mesh','name':'Other','mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,-1],[0,1,-1]],'faces':[[0,1,2,3]]}},"
                             "{'op':'shape','object':'Other','name':'s','from':'Flat','weight':'frame / 10'}");
        for (const char *name : {"Flat", "Other"}) {
            int row = 0;
            while (row < backend.rowCount() && backend.storedObjects()[row].name != QLatin1String(name))
                ++row;
            QVERIFY(row < backend.rowCount());
            QVector<QVector<QVector3D>> drawn;
            for (int frame : {1, 6, 11}) {
                backend.setCurrentFrame(frame);
                drawn << backend.data(backend.index(row), Backend::MeshRole).value<PolyMesh>().vertices;
                QCOMPARE(drawn.last(), evaluatedMesh(shownAt(backend, name, frame)).vertices);
            }
            QVERIFY(drawn[0] != drawn[1]);
            QVERIFY(drawn[1] != drawn[2]);
        }
    }

    void toGltfAndBack() {
        QTemporaryDir folder;
        Backend backend;
        startPlates(backend, "{'op':'set','object':'Flat','position':[1,2,3],'rotation':[0,40,0],'scale':[2,1,0.5]},"
                             "{'op':'shape','object':'Flat','name':'still','from':'Flat','weight':0.25},"
                             "{'op':'scene','first':1,'last':21},"
                             "{'op':'key','object':'Flat','channel':'shape.up','keys':[{'frame':1,'value':0},{'frame':21,'value':1}]}");
        const ObjImport model = throughGltf(backend, folder.filePath("plate.glb"));
        QVERIFY2(model.ok(), qPrintable(model.error.args.join(' ')));
        QCOMPARE(model.leftOut, QStringList());
        QCOMPARE(model.objects.size(), 1);
        const SceneObject &back = model.objects[0];
        QCOMPARE(back.mesh.shapes.size(), 2);
        QCOMPARE(back.mesh.shapes[0].name, QString("up"));
        QCOMPARE(back.rig.shapes["still"].value, 0.25);
        QVERIFY(model.keyed);
        QCOMPARE(model.timing.last, 21);
        for (double frame : {1.0, 6.0, 13.0, 21.0})
            QVERIFY(apart(worldPoints(shownAt(backend, "Flat", frame)), worldPoints(shownScene(model.objects, frame)[0])) < 2e-3f);
    }

    // A figure that walks, with a parent that turns, one that hangs from it, and bones.
    void motionComesBackAsKeys() {
        QTemporaryDir folder;
        Backend backend;
        backend.newScene();
        apply(backend, "[{'op':'add','kind':'cube','name':'Body','position':[0,1,0],'scale':[0.3,2,0.3]},"
                       "{'op':'skeleton','bones':[{'name':'Upper','head':[0,0,0],'tail':[0,1,0]},{'name':'Lower','parent':'Upper','tail':[0,2,0.3]}]},"
                       "{'op':'skin','object':'Body','root':'Upper'},{'op':'scene','first':1,'last':25,'fps':24},"
                       "{'op':'pose','frame':1,'bones':{'Lower':null,'Upper':null}},"
                       "{'op':'pose','frame':25,'bones':{'Lower':[80,10,0],'Upper':{'turn':[0,0,40],'move':[1,0,0]}}},"
                       "{'op':'add','kind':'cube','name':'Table','position':[3,0,0],'rotation':[0,20,0]},"
                       "{'op':'add','kind':'cone','name':'Cup','position':[4,1,0],'rotation':[10,0,30],'parent':'Table'},"
                       "{'op':'key','object':'Table','channel':'rotation','keys':[{'frame':1,'value':[0,20,0],'ease':'linear'},{'frame':25,'value':[0,740,0]}]},"
                       "{'op':'key','object':'Cup','channel':'position','keys':[{'frame':1,'value':[4,1,0]},{'frame':25,'value':[4,2,1]}]},"
                       "{'op':'key','object':'Cup','channel':'scale','keys':[{'frame':1,'value':[1,1,1]},{'frame':25,'value':[0.5,2,0.5]}]}]");
        const ObjImport model = throughGltf(backend, folder.filePath("walk.glb"));
        QVERIFY2(model.ok(), qPrintable(model.error.args.join(' ')));
        QVERIFY(model.keyed && model.timing.fps == 24 && model.timing.last == 25);
        Backend other;
        other.newScene();
        QVERIFY(other.importModel(folder.filePath("walk.glb")));
        QCOMPARE(other.timing().last, 25);
        for (double frame : {1.0, 7.0, 16.0, 25.0})
            for (const char *name : {"Body", "Table", "Cup"}) {
                const float off = apart(worldPoints(shownAt(backend, name, frame)), worldPoints(shownAt(other, name, frame)));
                QVERIFY2(off < 5e-3f, qPrintable(QString("%1 is %2 away at %3").arg(name).arg(off).arg(frame)));
            }
        // Two turns round are two turns round still, and a line takes few keys.
        const Track *turn = trackFor(named(other, "Table").tracks, Channel::Rotation);
        QVERIFY(turn);
        QVERIFY2(turn->keys.size() < 6, qPrintable(QString::number(turn->keys.size())));
        QVERIFY(std::abs(turn->keys.last().value.y() - turn->keys.first().value.y() - 720) < 1);
        // One step to undo, the range and all.
        other.undo();
        QCOMPARE(other.storedObjects().size(), Backend().storedObjects().size());
        // A scene that moves already keeps its own range, and it is said that the speeds differ.
        Backend busy;
        busy.newScene();
        apply(busy, "[{'op':'scene','first':10,'last':100,'fps':48},{'op':'add','kind':'cube','name':'Box'},"
                    "{'op':'key','object':'Box','channel':'position','keys':[{'frame':10,'value':[0,0,0]},{'frame':90,'value':[9,0,0]}]}]");
        QCOMPARE(busy.leftOutOf(model).size(), 1);
        QVERIFY(busy.importModel(folder.filePath("walk.glb")));
        QCOMPARE(busy.timing().first, 10);
        QVERIFY(apart(worldPoints(shownAt(backend, "Cup", 13)), worldPoints(shownAt(busy, "Cup", 13))) < 5e-3f);
    }

    // Numbers changed at random in a file that moves: whatever they say, it is
    // read or refused, and nothing outside it is looked at.
    void brokenMotionIsReadOrRefused() {
        QTemporaryDir folder;
        Backend backend;
        startPlates(backend, "{'op':'scene','first':1,'last':9},"
                             "{'op':'key','object':'Flat','channel':'rotation','keys':[{'frame':1,'value':[0,0,0]},{'frame':9,'value':[90,0,0]}]},"
                             "{'op':'key','object':'Flat','channel':'shape.up','keys':[{'frame':1,'value':0},{'frame':9,'value':1}]}");
        const QByteArray whole = sceneGlbBytes(backend.storedObjects(), backend.timing());
        const qsizetype text = 20, size = qFromLittleEndian<quint32>(whole.constData() + 12);
        QVector<qsizetype> digits;
        for (qsizetype i = text; i < text + size; ++i)
            if (whole[i] >= '0' && whole[i] <= '9')
                digits << i;
        quint32 seed = 7;
        const auto next = [&seed](qsizetype below) { return qsizetype((seed = seed * 1664525u + 1013904223u) >> 8) % below; };
        int read = 0;
        const QString path = folder.filePath("broken.glb");
        for (int i = 0; i < 1500; ++i) {
            QByteArray broken = whole;
            for (int k = 0; k <= i % 3; ++k)
                broken[digits[next(digits.size())]] = char('0' + next(10));
            for (int k = 0; k < i % 5; ++k) // And in the numbers themselves.
                broken[text + size + 8 + next(broken.size() - text - size - 8)] = char(next(256));
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(broken);
            file.close();
            ObjImport model;
            if (!readGltf(path, &model))
                continue;
            ++read;
            for (const SceneObject &object : std::as_const(model.objects)) {
                QVERIFY(shapesFit(object.mesh));
                for (const Track &track : object.tracks)
                    for (const Key &key : track.keys)
                        QVERIFY(key.frame >= 1 && std::isfinite(key.value.x()) && std::isfinite(key.value.y()) && std::isfinite(key.value.z()));
            }
            shownScene(model.objects, 5);
        }
        QVERIFY(read > 100);
    }

    void keysOnlyWhereALineIsWrong() {
        SceneObject object;
        object.kind = "cube";
        SeenMotion seen;
        for (int i = 0; i < 101; ++i) {
            seen.positions << QVector3D(i < 50 ? i : 50, 0, 0);
            seen.rotations << QVector3D();
            seen.scales << object.scale;
        }
        QVector<SceneObject> objects{object};
        giveMotion(&objects, {seen}, 1);
        QCOMPARE(objects[0].tracks.size(), 1);
        QCOMPARE(objects[0].tracks[0].keys.size(), 3);
        QCOMPARE(objects[0].tracks[0].keys[1].frame, 51);
        QCOMPARE(frameRateOf({0, 0.04, 0.08, 2}), 25);
        QCOMPARE(frameRateOf({0, 0.0417, 1.0 / 12}), 24);
    }
};

QTEST_GUILESS_MAIN(ShapeTests)
#include "shape_tests.moc"
