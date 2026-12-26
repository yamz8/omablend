// Numbers, formulas and paths (see rig.h): what follows what, through edits,
// undo, the file, copies, versions, frames and exports.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuaternion>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "curve.h"
#include "describe.h"
#include "describeremarks.h"
#include "gltfexport.h"
#include "rig.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
QJsonArray apply(Backend &backend, const char *ops, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"'));
    if (!document.isArray())
        qFatal("not JSON: %s", ops);
    // On a copy, taken as one step, as the window does what an agent asks.
    Backend copy;
    copy.startFrom(backend);
    const bool ok = applyOps(copy, document.array(), &results, &why, &failedAt);
    if (ok)
        backend.takeFrom(copy, int(document.array().size()));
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
QVector<SceneObject> reread(const QByteArray &data) {
    QVector<SceneObject> objects;
    SceneError error;
    if (!sceneFromJson(data, &objects, &error))
        qWarning("not read back: %d %s", int(error.kind), qPrintable(error.args.join(", ")));
    return objects;
}


bool near(const QVector3D &a, const QVector3D &b, float off = 1e-3f) { return (a - b).length() < off; }
#define COMPARE_PLACE(actual, wantX, wantY, wantZ) \
    do { const QVector3D at = (actual); \
        QVERIFY2(near(at, QVector3D(wantX, wantY, wantZ)), qPrintable(QString("is at %1 %2 %3").arg(at.x()).arg(at.y()).arg(at.z()))); } while (false)

// A sofa: two arms by its width, and as many cushions wide.
const char *const sofa = "[{'op':'add','kind':'cube','name':'Sofa','position':[1,0.5,0]},"
                         "{'op':'number','object':'Sofa','numbers':{'width':2,'arm':'width / 10'}},"
                         "{'op':'add','kind':'cube','name':'Left','parent':'Sofa','position':[0,0.5,0]},"
                         "{'op':'add','kind':'cube','name':'Right','parent':'Sofa','position':[2,0.5,0]},"
                         "{'op':'drive','object':'Left','drives':{'position.x':'-width / 2 + arm / 2','scale.x':'arm'}},"
                         "{'op':'drive','object':'Right','drives':{'position.x':'width / 2 - arm / 2','scale.x':'arm'}}]";
// A straight track of 20 along X, and three wagons on it.
const char *const train = "[{'op':'curve','name':'Track','points':[[0,0,0],[20,0,0]]},"
                          "{'op':'add','kind':'cube','name':'A'},{'op':'add','kind':'cube','name':'B'},{'op':'add','kind':'cube','name':'C'},"
                          "{'op':'follow','objects':['A','B','C'],'path':'Track','along':9,'gap':2}]";
} // namespace

class RigTests : public QObject {
    Q_OBJECT

private slots:
    void oneNumberMovesWhatItMakes() {
        Backend scene;
        QVERIFY(!apply(scene, sofa).isEmpty());
        COMPARE_PLACE(named(scene, "Left").position, 0.1f, 0.5f, 0);
        COMPARE_PLACE(named(scene, "Right").position, 1.9f, 0.5f, 0);
        QVERIFY(!apply(scene, "[{'op':'number','object':'Sofa','numbers':{'width':3}}]").isEmpty());
        COMPARE_PLACE(named(scene, "Left").position, -0.35f, 0.5f, 0);
        QCOMPARE(named(scene, "Right").scale.x(), 0.3f);
        scene.undo();
        COMPARE_PLACE(named(scene, "Left").position, 0.1f, 0.5f, 0);
        scene.redo();
        COMPARE_PLACE(named(scene, "Left").position, -0.35f, 0.5f, 0);
    }

    void theWholeTurnsAndMoves() {
        Backend scene;
        apply(scene, sofa);
        apply(scene, "[{'op':'set','object':'Sofa','position':[5,0.5,5],'rotation':[0,90,0]}]");
        // Its X is now the scene's -Z.
        COMPARE_PLACE(named(scene, "Left").position, 5, 0.5f, 5.9f);
        apply(scene, "[{'op':'number','object':'Sofa','numbers':{'width':4}}]");
        COMPARE_PLACE(named(scene, "Left").position, 5, 0.5f, 6.8f);
        COMPARE_PLACE(named(scene, "Left").rotation, 0, 90, 0);
    }

    void aNumberOfItsOwnComesFirst() {
        Backend scene;
        apply(scene, sofa);
        QVERIFY(!apply(scene, "[{'op':'number','object':'Left','numbers':{'arm':'arm * 2'}}]").isEmpty());
        QCOMPARE(named(scene, "Left").scale.x(), 0.4f);
        QCOMPARE(named(scene, "Right").scale.x(), 0.2f);
    }

    void aTurnedAxisLeavesTheOthers() {
        Backend scene;
        QVERIFY(!apply(scene, "[{'op':'add','kind':'cube','name':'Post','rotation':[0,30,0]},{'op':'number','object':'Post','numbers':{'open':0}},"
                              "{'op':'add','kind':'cube','name':'Door','parent':'Post','rotation':[0,50,0]},"
                              "{'op':'drive','object':'Door','drives':{'rotation.y':'open * 90'}}]").isEmpty());
        COMPARE_PLACE(named(scene, "Door").rotation, 0, 30, 0);
        apply(scene, "[{'op':'number','object':'Post','numbers':{'open':0.5}}]");
        COMPARE_PLACE(named(scene, "Door").rotation, 0, 75, 0);
    }

    void refusesWhatWouldBeUndone() {
        Backend scene;
        apply(scene, sofa);
        apply(scene, train);
        const QVector<QPair<const char *, const char *>> all{
            {"[{'op':'set','object':'Left','position':[3,0.5,0]}]", "position.x has a formula"},
            {"[{'op':'drive','object':'Left','drives':{'position.x':'widht / 2'}}]", "width"},
            {"[{'op':'drive','object':'Left','drives':{'position':'1'}}]", "say which"},
            {"[{'op':'drive','object':'Left','drives':{'strength':'1'}}]", "no strength"},
            {"[{'op':'drive','object':'Left','drives':{'position.x':'(1 +'}}]", "position.x"},
            {"[{'op':'drive','object':'Left','drives':{'position.y':null}}]", "no formula"},
            {"[{'op':'drive','object':'Left','drives':{'position.x':'along'}}]", "path"},
            {"[{'op':'number','object':'Sofa','numbers':{'frame':1}}]", "can't name one"},
            {"[{'op':'set','object':'A','position':[0,0,0]}]", "follows a path"},
            {"[{'op':'key','object':'A','channel':'position','frame':1,'value':[0,0,0]}]", "key along"},
            {"[{'op':'key','object':'B','channel':'along','frame':1,'value':1}]", "keeps behind"},
            {"[{'op':'key','object':'Left','channel':'along','frame':1,'value':1}]", "no path"},
            {"[{'op':'follow','object':'A','behind':'C'}]", "wait for each other"},
            {"[{'op':'follow','object':'Left','path':'Track'}]", "formulas"},
            {"[{'op':'follow','object':'A','path':'Left'}]", "no curve"},
            {"[{'op':'follow','object':'Sofa','along':3}]", "no path yet"},
            {"[{'op':'follow','object':'A'}]", "changes nothing"},
            {"[{'op':'number','object':'Sofa','numbers':{'a':'b','b':'a'}}]", "leads back"}};
        const QVector<SceneObject> before = scene.storedObjects();
        for (const auto &[ops, says] : all) {
            QString why;
            const QJsonArray done = apply(scene, ops, &why);
            // One that leads back can be put right by what comes next, so it is told, not refused.
            if (QByteArray(says) == "leads back")
                why = QString::fromUtf8(QJsonDocument(done).toJson());
            else
                QVERIFY2(sameScene(scene.storedObjects(), before), ops);
            QVERIFY2(why.contains(says), qPrintable(QString(ops) + " says " + why));
        }
    }

    void aTrainKeepsItsDistance() {
        Backend scene;
        QVERIFY(!apply(scene, train).isEmpty());
        COMPARE_PLACE(named(scene, "A").position, 9, 0, 0);
        COMPARE_PLACE(named(scene, "B").position, 7, 0, 0);
        COMPARE_PLACE(named(scene, "C").position, 5, 0, 0);
        COMPARE_PLACE(named(scene, "A").rotation, 0, 90, 0);
        apply(scene, "[{'op':'key','object':'A','channel':'along','keys':[{'frame':1,'value':4,'ease':'linear'},{'frame':21,'value':24}]}]");
        const QVector<SceneObject> half = shownScene(scene.storedObjects(), 11), end = shownScene(scene.storedObjects(), 21);
        COMPARE_PLACE(named(half, "A").position, 14, 0, 0);
        COMPARE_PLACE(named(half, "C").position, 10, 0, 0);
        // Past the end it goes straight on.
        COMPARE_PLACE(named(end, "A").position, 24, 0, 0);
        COMPARE_PLACE(named(end, "B").position, 22, 0, 0);
    }

    void wheelsRollAndRideAlong() {
        Backend scene;
        apply(scene, train);
        QVERIFY(!apply(scene, "[{'op':'add','kind':'cylinder','name':'Wheel','parent':'A','position':[9,-0.5,0.5],'rotation':[0,90,0]},"
                              "{'op':'drive','object':'Wheel','drives':{'rotation.x':'along / 0.5 * 57.29578'}},"
                              "{'op':'key','object':'A','channel':'along','keys':[{'frame':1,'value':9,'ease':'linear'},{'frame':11,'value':10}]}]").isEmpty());
        const SceneObject wheel = named(shownScene(scene.storedObjects(), 11), "Wheel");
        COMPARE_PLACE(wheel.position, 10, -0.5f, 0.5f);
        // Turned as far as it rolled: 10 / 0.5 radians about the axle.
        const QQuaternion expected = QQuaternion::fromEulerAngles(0, 90, 0) * QQuaternion::fromEulerAngles(10 / 0.5f * 57.29578f, 0, 0);
        QVERIFY(std::abs(QQuaternion::dotProduct(expected, QQuaternion::fromEulerAngles(wheel.rotation))) > 0.99999f);
    }

    void aClosedPathGoesRound() {
        Backend scene;
        QVERIFY(!apply(scene, "[{'op':'curve','name':'Ring','points':[[2,0,0],[0,0,2],[-2,0,0],[0,0,-2]],'closed':true},"
                              "{'op':'add','kind':'camera','name':'Eye'},{'op':'follow','object':'Eye','path':'Ring','along':0}]").isEmpty());
        const QVector3D start = named(scene, "Eye").position;
        const RigPath ring(*named(scene, "Ring").mesh.curve, {1, 1, 1});
        QVector3D place, before;
        double heading = 0, pitch = 0, last = 0;
        // Turning goes on past a half turn and the seam without a jump.
        for (int i = 0; i <= 400; ++i) {
            ring.at(ring.length() * 2 * i / 400, &place, &heading, &pitch);
            if (i > 0) {
                QVERIFY2(std::abs(heading - last) < 8, qPrintable(QString("%1 to %2 at %3").arg(last).arg(heading).arg(i)));
                QVERIFY((place - before).length() < 0.1);
            }
            last = heading, before = place;
        }
        QVERIFY(near(place, start));
        // A camera looks the way it goes.
        const SceneObject eye = named(scene, "Eye");
        QVector3D ahead;
        ring.at(0.05, &ahead, &heading, &pitch);
        const QVector3D looks = QQuaternion::fromEulerAngles(eye.rotation).rotatedVector({0, 0, -1});
        QVERIFY(QVector3D::dotProduct(looks, (ahead - start).normalized()) > 0.98f);
    }

    void thePathCanMoveAndGo() {
        Backend scene;
        apply(scene, train);
        apply(scene, "[{'op':'set','object':'Track','position':[0,3,0],'rotation':[0,90,0],'scale':[0.5,1,1]}]");
        // 9 scene units still, though the path is half as long.
        COMPARE_PLACE(named(scene, "A").position, 0, 3, -9);
        apply(scene, "[{'op':'remove','object':'Track'}]");
        COMPARE_PLACE(named(scene, "A").position, 0, 3, -9);
        QVERIFY(!named(scene, "A").rig.follow.isSet());
        scene.undo();
        QVERIFY(named(scene, "A").rig.follow.isSet());
    }

    void aimingGoesOn_data() {
        QTest::addColumn<QByteArray>("made");
        QTest::addColumn<QByteArray>("more");
        QTest::addColumn<QVector3D>("side");
        QTest::newRow("camera") << QByteArray("'camera'") << QByteArray() << QVector3D(0, 0, -1);
        QTest::newRow("lamp") << QByteArray("'spot'") << QByteArray() << QVector3D(0, 0, -1);
        QTest::newRow("thing") << QByteArray("'cube'") << QByteArray() << QVector3D(0, 0, 1);
        QTest::newRow("by its side") << QByteArray("'cube'") << QByteArray(", 'side': '-x'") << QVector3D(-1, 0, 0);
        QTest::newRow("by its top") << QByteArray("'cone'") << QByteArray(", 'side': 'y'") << QVector3D(0, 1, 0);
        QTest::newRow("not level") << QByteArray("'cube'") << QByteArray(", 'level': false") << QVector3D(0, 0, 1);
    }

    // It faces what it aims at at rest, after that is moved, and at every frame of its way.
    void aimingGoesOn() {
        QFETCH(QByteArray, made);
        QFETCH(QByteArray, more);
        QFETCH(QVector3D, side);
        Backend backend;
        apply(backend, QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'Fly', 'position': [0, 1, 6]}, {'op': 'add', 'kind': " + made + ", 'name': 'Eye', 'position': [1, 2, 3]},"
                       "{'op': 'add', 'kind': 'cube', 'name': 'Lash', 'parent': 'Eye', 'position': [1, 2, 4]},"
                       "{'op': 'aim', 'object': 'Eye', 'target': 'Fly'" + more + "}]").constData());
        const auto faces = [&](const QVector<SceneObject> &shown) {
            const SceneObject &eye = named(shown, "Eye");
            const QVector3D to = QQuaternion::fromEulerAngles(eye.rotation).rotatedVector(side);
            return QVector3D::dotProduct(to, (named(shown, "Fly").position - eye.position).normalized()) > 0.99999f;
        };
        QVERIFY(faces(shownScene(backend.storedObjects(), 1)));
        apply(backend, "[{'op': 'set', 'object': 'Fly', 'position': [-4, 0, -2]}]");
        QVERIFY(faces(shownScene(backend.storedObjects(), 1)));
        const auto lash = [](const QVector<SceneObject> &shown) {
            const SceneObject &eye = named(shown, "Eye");
            return QQuaternion::fromEulerAngles(eye.rotation).conjugated().rotatedVector(named(shown, "Lash").position - eye.position);
        };
        const QVector3D hung = lash(shownScene(backend.storedObjects(), 1));
        apply(backend, "[{'op': 'key', 'object': 'Fly', 'channel': 'position', 'keys': [{'frame': 1, 'value': [-4, 0, -2]}, {'frame': 11, 'value': [5, 7, 3]}, {'frame': 21, 'value': [1, -3, 9]}]}]");
        for (int frame = 1; frame <= 21; ++frame) {
            const QVector<SceneObject> shown = shownScene(backend.storedObjects(), frame);
            QVERIFY2(faces(shown), qPrintable(QString::number(frame)));
            QVERIFY(near(lash(shown), hung));
        }
        // And read back from its file, as saved again.
        const QByteArray file = sceneToJson(backend.storedObjects());
        QVERIFY(faces(shownScene(reread(file), 14)));
        QCOMPARE(sceneToJson(reread(file)), file);
        QVERIFY(named(backend, "Eye").rig.aim == named(reread(file), "Eye").rig.aim);
    }

    void aHeadGlancesAsFarAsItCan() {
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Fly', 'position': [5, 0, 0]}, {'op': 'add', 'kind': 'cube', 'name': 'Head'},"
                       "{'op': 'number', 'object': 'Head', 'numbers': {'look': 0}},"
                       "{'op': 'aim', 'object': 'Head', 'target': 'Fly', 'share': 'look', 'most': 60},"
                       "{'op': 'key', 'object': 'Head', 'channel': 'number.look', 'keys': [{'frame': 1, 'value': 0, 'ease': 'linear'}, {'frame': 11, 'value': 1}]}]");
        const auto turned = [&](int frame) { return named(shownScene(backend.storedObjects(), frame), "Head").rotation.y(); };
        QVERIFY(std::abs(turned(1)) < 1e-3f);
        QVERIFY2(std::abs(turned(6) - 45) < 0.01f, qPrintable(QString::number(turned(6))));
        QVERIFY2(std::abs(turned(11) - 60) < 0.01f, qPrintable(QString::number(turned(11))));
        // What it is at rest isn't touched, however often it is settled.
        apply(backend, "[{'op': 'set', 'object': 'Fly', 'position': [5, 0, 1]}]");
        QCOMPARE(named(backend, "Head").rotation, QVector3D());
    }

    void aBoneAimsAndItsRestStays() {
        Backend backend;
        apply(backend, "[{'op': 'skeleton', 'bones': [{'name': 'Neck', 'head': [0, 1, 0], 'tail': [0, 1.2, 0]}, {'name': 'Head', 'parent': 'Neck', 'tail': [0, 1.5, 0]}]},"
                       "{'op': 'add', 'kind': 'cube', 'name': 'Fly', 'position': [3, 1.2, 0]}]");
        const QVector3D rest = named(backend, "Head").rotation;
        apply(backend, "[{'op': 'aim', 'object': 'Head', 'target': 'Fly'}]");
        QCOMPARE(named(backend, "Head").rotation, rest);
        const QVector3D front = QQuaternion::fromEulerAngles(named(shownScene(backend.storedObjects(), 1), "Head").rotation).rotatedVector({0, 0, 1});
        QVERIFY(near(front, {1, 0, 0}));
        // A reach and an aim can't both say how one bone is turned.
        QString error;
        apply(backend, "[{'op': 'skeleton', 'bones': [{'name': 'Thigh', 'head': [2, 1, 0], 'tail': [2, 0.5, 0.05]}, {'name': 'Shin', 'parent': 'Thigh', 'tail': [2, 0.1, 0]}, {'name': 'Foot', 'parent': 'Shin', 'tail': [2, 0, 0.1]}]},"
                       "{'op': 'aim', 'object': 'Shin', 'target': 'Fly'}, {'op': 'reach', 'object': 'Foot', 'target': 'Fly'}]", &error);
        QVERIFY2(error.contains("aims at another"), qPrintable(error));
        apply(backend, "[{'op': 'skeleton', 'bones': [{'name': 'Thigh', 'head': [2, 1, 0], 'tail': [2, 0.5, 0.05]}, {'name': 'Shin', 'parent': 'Thigh', 'tail': [2, 0.1, 0]}, {'name': 'Foot', 'parent': 'Shin', 'tail': [2, 0, 0.1]}]},"
                       "{'op': 'reach', 'object': 'Foot', 'target': 'Fly'}, {'op': 'aim', 'object': 'Shin', 'target': 'Fly'}]", &error);
        QVERIFY2(error.contains("reach of"), qPrintable(error));
    }

    void refusesWhatCantBeAimed() {
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'B', 'parent': 'A', 'position': [0, 0, 2]}, {'op': 'add', 'kind': 'cube', 'name': 'C', 'position': [3, 0, 0]}]");
        const auto why = [&](const char *ops) {
            QString error;
            apply(backend, ops, &error);
            return error;
        };
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'target': 'B'}]").contains("back to itself"));
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'target': 'A'}]").contains("back to itself"));
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'share': 0.5}]").contains("give target"));
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'target': 'C', 'side': 'front'}]").contains("side"));
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'target': 'C', 'share': 2}]").contains("share"));
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'target': 'C', 'share': 'glance'}]").contains("glance"));
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'target': 'C'}, {'op': 'aim', 'object': 'C', 'target': 'A'}]").contains("back to itself"));
        QVERIFY(why("[{'op': 'aim', 'object': 'A', 'target': 'C'}, {'op': 'set', 'object': 'A', 'rotation': [0, 10, 0]}]").contains("aims at another"));
        // Gone, it is aimed at no more, and nothing turns.
        apply(backend, "[{'op': 'aim', 'object': 'A', 'target': 'C'}]");
        const QVector3D faced = named(backend, "A").rotation;
        QVERIFY(std::abs(faced.y() - 90) < 1e-3f);
        apply(backend, "[{'op': 'remove', 'object': 'C'}]");
        QVERIFY(!named(backend, "A").rig.aim.isSet());
        QCOMPARE(named(backend, "A").rotation, faced);
    }

    void anEndedAimStaysAsItFaced() {
        const char *made = "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'On', 'parent': 'A', 'position': [0, 0, 2]},"
                           "{'op': 'add', 'kind': 'cube', 'name': 'C', 'position': [3, 0, 0]}, {'op': 'aim', 'object': 'A', 'target': 'C', 'share': 0.5}]";
        for (const char *end : {"[{'op': 'aim', 'object': 'A', 'target': null}]", "[{'op': 'remove', 'object': 'C'}]"}) {
            Backend backend;
            apply(backend, made);
            const QVector<SceneObject> seen = shownScene(backend.storedObjects(), 1);
            QVERIFY(std::abs(named(seen, "A").rotation.y() - 45) < 0.01f);
            // What holds no motion shows it as it is seen, too.
            const QVector<SceneObject> still = aimedAtRest(backend.storedObjects(), 1);
            QVERIFY(near(named(still, "A").rotation, named(seen, "A").rotation) && near(named(still, "On").position, named(seen, "On").position));
            GltfCounts counts;
            sceneGlbBytes(backend.storedObjects(), backend.timing(), &counts, 1, nullptr);
            QCOMPARE(counts.animated, 0);
            apply(backend, end);
            QVERIFY(!named(backend, "A").rig.aim.isSet());
            QVERIFY(near(named(backend, "A").rotation, named(seen, "A").rotation, 0.01f));
            QVERIFY(near(named(backend, "On").position, named(seen, "On").position));
            backend.undo();
            QVERIFY(named(backend, "A").rig.aim.isSet());
            QVERIFY(near(named(backend, "A").rotation, {}));
        }
    }

    void whatDefeatsAnAimIsTold() {
        // Turned by keys or a formula before it is to aim.
        for (const char *turned : {"{'op': 'key', 'object': 'A', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 9]}]}",
                                   "{'op': 'drive', 'object': 'A', 'drives': {'rotation.z': 'frame'}}"})
            for (const char *share : {"1", "0.5"}) {
                Backend first;
                const QJsonArray said = apply(first, (QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'C', 'position': [3, 0, 0]}, ") + turned
                                                      + ", {'op': 'aim', 'object': 'A', 'target': 'C', 'share': " + share + "}]").constData());
                QCOMPARE(QJsonDocument(said).toJson().contains("aim says its whole turn"), share[1] == 0);
            }
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'C', 'position': [3, 0, 0]}, {'op': 'aim', 'object': 'A', 'target': 'C'}]");
        for (const char *ops : {"[{'op': 'key', 'object': 'A', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 9]}]}]",
                                "[{'op': 'drive', 'object': 'A', 'drives': {'rotation.z': 'frame'}}]"}) {
            QString error;
            apply(backend, ops, &error);
            QVERIFY2(error.contains("whole turn"), qPrintable(error));
        }
        for (const char *ops : {"[{'op': 'set', 'object': 'C', 'parent': 'A'}]", "[{'op': 'parent', 'object': 'C', 'parent': 'A'}]"}) {
            const QJsonArray said = apply(backend, ops);
            QVERIFY(QJsonDocument(said).toJson().contains("goes where it goes"));
            backend.undo();
        }
        // The aim gives way, and what hangs under it still goes with it, whichever is first in the list.
        for (const char *names : {"AC", "CA"}) {
            Backend looped;
            apply(looped, (QByteArray("[{'op': 'add', 'kind': 'cube', 'name': '") + names[0] + "'}, {'op': 'add', 'kind': 'cube', 'name': '" + names[1]
                           + "'}, {'op': 'set', 'object': 'C', 'position': [3, 0, 0]}, {'op': 'aim', 'object': 'A', 'target': 'C'}, {'op': 'parent', 'object': 'C', 'parent': 'A'},"
                             "{'op': 'key', 'object': 'A', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 9, 'value': [0, 4, 0]}]}]").constData());
            QVERIFY(near(named(shownScene(looped.storedObjects(), 9), "C").position, {3, 4, 0}));
        }
    }

    void formulasKnowTheFrame() {
        Backend scene;
        QVERIFY(!apply(scene, "[{'op':'add','kind':'cube','name':'Fan'},{'op':'drive','object':'Fan','drives':{'rotation.y':'(frame - 1) * 6','roughness':'2'}}]").isEmpty());
        QVERIFY(isAnimated(scene.storedObjects()));
        QVERIFY(scene.animated());
        COMPARE_PLACE(named(scene, "Fan").rotation, 0, 0, 0);
        QCOMPARE(named(scene, "Fan").material.roughness, 1.0f);
        COMPARE_PLACE(named(shownScene(scene.storedObjects(), 11), "Fan").rotation, 0, 60, 0);
        scene.setCurrentFrame(21);
        COMPARE_PLACE(named(scene.objects(), "Fan").rotation, 0, 120, 0);
    }

    void numbersHaveKeys() {
        Backend scene;
        apply(scene, sofa);
        QVERIFY(!apply(scene, "[{'op':'add','kind':'cube','name':'Row','parent':'Sofa','modifiers':[{'type':'recipe','recipe':"
                              "{'name':'Row','inputs':{'count':{'value':3,'least':0,'most':50,'whole':true}},'nodes':{'at':{'node':'places','count':'count','at':['index*2',0,0]},"
                              "'row':{'node':'copy','of':'base','on':'at'}},'result':'row'},'inputs':{'count':'width'}}]},"
                              "{'op':'key','object':'Sofa','channel':'number.width','ease':'linear','keys':[{'frame':1,'value':2},{'frame':21,'value':4}]}]").isEmpty());
        // At rest it is what it was, and at a frame all that is made of it goes along.
        COMPARE_PLACE(named(scene, "Left").position, 0.1f, 0.5f, 0);
        const QVector<SceneObject> half = shownScene(scene.storedObjects(), 11), end = shownScene(scene.storedObjects(), 30);
        COMPARE_PLACE(named(half, "Left").position, -0.35f, 0.5f, 0);
        COMPARE_PLACE(named(end, "Left").position, -0.8f, 0.5f, 0);
        QCOMPARE(named(half, "Sofa").rig.numbers.value("width").value, 3.0);
        QCOMPARE(named(half, "Sofa").rig.numbers.value("arm").value, 0.3);
        QCOMPARE(int(evaluatedMesh(named(half, "Row")).faces.size()), 18);
        QCOMPARE(int(evaluatedMesh(named(end, "Row")).faces.size()), 24);
        const QVector<bool> moves = animatedRows(scene.storedObjects());
        QCOMPARE(moves, QVector<bool>(4, true));

        // Kept in the file, and told of.
        const QByteArray written = sceneToJson(scene.storedObjects());
        QVERIFY(written.contains("\"number.width\""));
        QVERIFY(sameScene(reread(written), scene.storedObjects()));
        // Its value can't be set under the keys, and only a number there is can have them.
        QString why;
        for (const auto &[op, says] : {qMakePair("[{'op':'number','object':'Sofa','numbers':{'width':3}}]", "has keys"),
                                       qMakePair("[{'op':'key','object':'Sofa','channel':'number.arm','frame':1}]", "is a formula"),
                                       qMakePair("[{'op':'key','object':'Sofa','channel':'number.depth','frame':1,'value':1}]", "only arm, width"),
                                       qMakePair("[{'op':'key','object':'Left','channel':'number.width','frame':1,'value':1}]", "of its own"),
                                       qMakePair("[{'op':'key','object':'Sofa','channel':'widht','frame':1,'value':1}]", "number.width")}) {
            QVERIFY2(apply(scene, op, &why).isEmpty(), op);
            QVERIFY2(why.contains(says), qPrintable(why));
        }
        // Retimed, copied and taken away as any other.
        QVERIFY(!apply(scene, "[{'op':'retime','from':1,'to':21,'length':40},{'op':'duplicate','objects':['Sofa']}]").isEmpty());
        QCOMPARE(keyFrames(named(scene, "Sofa").tracks), (QVector<int>{1, 41}));
        QCOMPARE(keyFrames(named(scene, "Sofa 2").tracks), (QVector<int>{1, 41}));
        QVERIFY(!apply(scene, "[{'op':'unkey','object':'Sofa','channel':'number.width','frame':41},{'op':'number','object':'Sofa 2','numbers':{'width':null,'arm':null}}]").isEmpty());
        QCOMPARE(keyFrames(named(scene, "Sofa").tracks), QVector<int>{1});
        QVERIFY(named(scene, "Sofa 2").tracks.isEmpty());
    }

    void theWindowKeysNumbers() {
        Backend scene;
        apply(scene, sofa);
        const int id = named(scene, "Sofa").id;
        scene.select(id);
        QCOMPARE(scene.channelKeys().value("number.width").toString(), QString());
        QVERIFY(scene.channelKeys().contains("number.width"));
        QVERIFY(!scene.channelKeys().contains("number.arm")); // A formula says it.
        QVERIFY(scene.insertKey("number.width"));
        QCOMPARE(scene.channelKeys().value("number.width").toString(), QString("keyed"));
        scene.setCurrentFrame(21);
        QCOMPARE(scene.channelKeys().value("number.width").toString(), QString("animated"));
        QVERIFY(scene.setNumber(id, "width", 4));
        COMPARE_PLACE(named(scene.objects(), "Right").position, 2.8f, 0.5f, 0);
        COMPARE_PLACE(named(scene, "Right").position, 1.9f, 0.5f, 0);
        const auto shown = [&](const QString &name) {
            for (const QVariant &number : scene.get(id).value("numbers").toList())
                if (number.toMap().value("name") == name)
                    return number.toMap().value("value").toDouble();
            return -1.0;
        };
        QCOMPARE(shown("width"), 4.0);
        QCOMPARE(shown("arm"), 0.4);
        scene.setCurrentFrame(1);
        QCOMPARE(shown("width"), 2.0);
        QVERIFY(scene.removeKey("number.width"));
        COMPARE_PLACE(named(scene.objects(), "Right").position, 2.8f, 0.5f, 0);
        scene.undo();
        COMPARE_PLACE(named(scene.objects(), "Right").position, 1.9f, 0.5f, 0);
    }

    void recipesTakeFormulas() {
        Backend scene;
        apply(scene, sofa);
        QVERIFY(!apply(scene, "[{'op':'add','kind':'cube','name':'Row','parent':'Sofa','modifiers':[{'type':'recipe','recipe':"
                              "{'name':'Row','inputs':{'count':{'value':3,'least':0,'most':50,'whole':true}},'nodes':{'at':{'node':'places','count':'count','at':['index*2',0,0]},"
                              "'row':{'node':'copy','of':'base','on':'at'}},'result':'row'},'inputs':{'count':'width * 2'}}]}]").isEmpty());
        QCOMPARE(int(evaluatedMesh(named(scene, "Row")).faces.size()), 24);
        apply(scene, "[{'op':'number','object':'Sofa','numbers':{'width':3}}]");
        QCOMPARE(int(evaluatedMesh(named(scene, "Row")).faces.size()), 36);
        const QVector<SceneObject> back = reread(sceneToJson(scene.storedObjects()));
        QCOMPARE(int(evaluatedMesh(named(back, "Row")).faces.size()), 36);
        apply(scene, "[{'op':'modifier','object':'Row','index':0,'inputs':{'count':1}}]");
        QCOMPARE(int(evaluatedMesh(named(scene, "Row")).faces.size()), 6);
        QVERIFY(named(scene, "Row").modifiers[0].formulas.isEmpty());
    }

    void theFileHoldsIt() {
        Backend scene;
        apply(scene, sofa);
        apply(scene, train);
        const QByteArray written = sceneToJson(scene.storedObjects());
        const QVector<SceneObject> back = reread(written);
        QVERIFY(sameScene(back, scene.storedObjects()));
        QCOMPARE(sceneToJson(back), written);
        // Changed by hand, it is worked out again.
        QByteArray wider = written;
        QVERIFY(wider.contains("\"width\": 2"));
        wider.replace("\"width\": 2", "\"width\": 3");
        COMPARE_PLACE(named(reread(wider), "Left").position, -0.35f, 0.5f, 0);
    }

    void copiesHaveTheirOwn() {
        Backend scene;
        apply(scene, sofa);
        QVERIFY(!apply(scene, "[{'op':'duplicate','objects':['Sofa','Left','Right'],'offset':[0,0,4]},"
                              "{'op':'number','object':'Sofa 2','numbers':{'width':4}}]").isEmpty());
        COMPARE_PLACE(named(scene, "Left 2").position, -0.8f, 0.5f, 4);
        COMPARE_PLACE(named(scene, "Left").position, 0.1f, 0.5f, 0);
    }

    void versionsMerge() {
        Backend scene;
        apply(scene, sofa);
        SceneState base;
        base.objects = scene.storedObjects();
        SceneState mine = base, theirs = base;
        Backend a, b;
        a.startFrom(scene), b.startFrom(scene);
        QJsonArray results;
        QString why;
        int at = 0;
        QVERIFY(applyOps(a, QJsonDocument::fromJson("[{\"op\":\"number\",\"object\":\"Sofa\",\"numbers\":{\"width\":3}}]").array(), &results, &why, &at));
        QVERIFY(applyOps(b, QJsonDocument::fromJson("[{\"op\":\"drive\",\"object\":\"Left\",\"drives\":{\"position.y\":\"arm\"}}]").array(), &results, &why, &at));
        mine.objects = a.storedObjects(), theirs.objects = b.storedObjects();
        const MergeResult merged = mergeScenes(base, mine, theirs);
        QVERIFY(merged.conflicts.isEmpty());
        COMPARE_PLACE(named(merged.scene.objects, "Left").position, -0.35f, 0.8f, 0);
    }

    void eachLaterThanTheLast() {
        Backend scene;
        apply(scene, train);
        apply(scene, "[{'op':'key','objects':['Track'],'channel':'visible','frame':1,'value':true},{'op':'add','kind':'cube','name':'X'},{'op':'add','kind':'cube','name':'Y'},"
                     "{'op':'key','objects':['X','Y'],'channel':'scale','each':5,'keys':[{'frame':1,'value':[0,0,0]},{'frame':10,'value':[1,1,1]}]}]");
        QCOMPARE(named(scene, "X").tracks[0].keys[0].frame, 1);
        QCOMPARE(named(scene, "Y").tracks[0].keys[0].frame, 6);
        QCOMPARE(named(scene, "Y").tracks[0].keys[1].frame, 15);
    }

    void loopsAndLostLinksStandStill() {
        Backend scene;
        apply(scene, train);
        // As only a file made by hand can say it.
        QVector<SceneObject> objects = scene.storedObjects();
        for (SceneObject &object : objects)
            if (object.name == "A")
                object.rig.follow.behind = named(objects, "C").key;
        settleRigs(&objects);
        QVERIFY(std::isfinite(named(objects, "A").position.x()));
        for (int row = 0; row < objects.size(); ++row)
            if (objects[row].name == "B") {
                objects[row].rig.follow.path = "nothing";
                QVERIFY(!rigTroubles(objects, row).isEmpty());
            }
        settleRigs(&objects);
        QVERIFY(near(named(objects, "B").position, named(scene, "B").position, 5));
    }

    // A formula that comes to nothing is said among the likeliest mistakes, and
    // an object's numbers in the short description, as they are what to change.
    void describeTellsOfThem() {
        Backend scene;
        apply(scene, sofa);
        const auto told = [&] { return describeScene(scene.storedObjects(), {}, 1, "sofa.omablend", {}); };
        const auto formulas = [&] {
            int count = 0;
            for (const QJsonValue &one : told().value("warnings").toArray())
                count += one.toObject().value("code") == "formula";
            return count;
        };
        QCOMPARE(formulas(), 0);
        QVERIFY(briefText(told(), readScene(told())).contains("width = "));
        QVERIFY(!apply(scene, "[{'op':'number','object':'Sofa','numbers':{'width':null}}]").isEmpty());
        QVERIFY(formulas() > 0);
    }

    // Found by damaging files at random: such a number was taken, and put the
    // object nowhere.
    void aPlaceTooFarToHoldIsRefused() {
        Backend scene;
        apply(scene, sofa);
        const QByteArray data = sceneToJson(scene.storedObjects());
        for (const char *field : {"position", "rotation", "scale"}) {
            QJsonObject root = QJsonDocument::fromJson(data).object();
            QJsonArray objects = root.value("objects").toArray();
            QJsonObject first = objects[0].toObject();
            first.insert(field, QJsonArray{0, 1e300, 0});
            objects[0] = first;
            root.insert("objects", objects);
            QVector<SceneObject> read;
            SceneError error;
            QVERIFY(!sceneFromJson(QJsonDocument(root).toJson(), &read, &error));
            QCOMPARE(error.args.value(1), QString(field));
        }
    }

    // Settling only what a formula reaches comes to what settling everything does.
    void aPartSettlesAsTheWhole() {
        Backend scene;
        apply(scene, sofa);
        apply(scene, train);
        apply(scene, "[{'op':'add','kind':'cube','name':'Lamp','parent':'B'},{'op':'add','kind':'cube','name':'Shade','parent':'Lamp'},"
                     "{'op':'parent','object':'Track','parent':'Right'},{'op':'number','object':'Sofa','numbers':{'width':5}},"
                     "{'op':'follow','object':'A','along':15}]");
        QVector<SceneObject> whole = scene.storedObjects();
        QVERIFY(settleRigs(&whole).isEmpty());
        // The track went along with the arm, and the train with the track.
        COMPARE_PLACE(named(scene, "Track").position, 1.35f, 0, 0);
        COMPARE_PLACE(named(scene, "A").position, 16.35f, 0, 0);
        // A path with formulas of its own, by the numbers of what is above it,
        // in whichever order they are come to.
        for (int i = 0; i < 12; ++i) {
            QVERIFY(!apply(scene, "[{'op':'drive','object':'Track','drives':{'position.y':'width'}},{'op':'number','object':'Sofa','numbers':{'width':6}}]").isEmpty());
            QCOMPARE(named(scene, "A").position.y(), named(scene, "Track").position.y());
            whole = scene.storedObjects();
            QVERIFY(settleRigs(&whole).isEmpty());
            QVERIFY(!apply(scene, "[{'op':'add','kind':'cube','name':'More','parent':'Track'},{'op':'number','object':'Sofa','numbers':{'width':5}}]").isEmpty());
        }
    }

    void whatIsAnimatedIsWhatMoves() {
        Backend scene;
        apply(scene, sofa);
        apply(scene, train);
        QVERIFY(!isAnimated(scene.storedObjects()));
        apply(scene, "[{'op':'key','object':'A','channel':'along','keys':[{'frame':1,'value':1},{'frame':9,'value':2}]}]");
        const QVector<bool> moves = animatedRows(scene.storedObjects());
        for (int row = 0; row < moves.size(); ++row) {
            const QString name = scene.storedObjects()[row].name;
            QCOMPARE(moves[row], name == "A" || name == "B" || name == "C");
        }
    }

    // Numbers that lead to one another are worked out however many ways there
    // are through them, and only a real loop is called one.
    void longChainsAreNoLoops() {
        QJsonObject numbers{{"n0", 1}, {"n1", 1}};
        for (int i = 2; i < 40; ++i)
            numbers.insert(QString("n%1").arg(i), QString("n%1 + n%2").arg(i - 1).arg(i - 2));
        Backend scene;
        apply(scene, "[{'op':'add','kind':'cube','name':'C'}]");
        QJsonArray results;
        QString error;
        int failedAt = -1;
        const QJsonArray ops{QJsonObject{{"op", "number"}, {"object", "C"}, {"numbers", numbers}},
                             QJsonObject{{"op", "drive"}, {"object", "C"}, {"drives", QJsonObject{{"position.x", "n39 / 1000000"}}}}};
        QVERIFY2(applyOps(scene, ops, &results, &error, &failedAt), qPrintable(error));
        const QString said = QString::fromUtf8(QJsonDocument(results).toJson());
        QVERIFY2(!said.contains("leads"), qPrintable(said));
        QVERIFY(near(named(scene.objects(), "C").position, {102.334155f, 0, 0}, 0.01f));
        // Closed, by the first of them being led by the last, it is one.
        QVERIFY(applyOps(scene, {QJsonObject{{"op", "number"}, {"object", "C"}, {"numbers", QJsonObject{{"n1", "n39"}}}}}, &results, &error, &failedAt));
        QVERIFY(QString::fromUtf8(QJsonDocument(results).toJson()).contains("leads back to itself"));
    }
};

QTEST_MAIN(RigTests)
#include "rig_tests.moc"
