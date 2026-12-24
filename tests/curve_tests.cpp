#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "cuts.h"
#include "curve.h"
#include "describe.h"
#include "meshes.h"
#include "meshshape.h"
#include "scenefile.h"
#include "sceneops.h"

namespace {
Curve through(const QVector<QVector3D> &places, bool closed = false, float radius = 0.1f) {
    Curve curve;
    for (const QVector3D &at : places) {
        CurvePoint point;
        point.at = at;
        curve.points << point;
    }
    curve.closed = closed;
    curve.radius = radius;
    return curve;
}
QJsonValue json(QString text) { return QJsonDocument::fromJson(text.replace('\'', '"').toUtf8()).object(); }
// How far a place is from the path.
float away(const QVector3D &from, const Curve &curve) {
    const QVector<QVector3D> places = curvePath(curve).places;
    float least = 1e9f;
    for (qsizetype i = 0; i + (curve.closed ? 0 : 1) < places.size(); ++i) {
        const QVector3D a = places[i], line = places[(i + 1) % places.size()] - a;
        const float t = std::clamp(QVector3D::dotProduct(from - a, line) / std::max(1e-12f, line.lengthSquared()), 0.0f, 1.0f);
        least = std::min(least, (a + line * t - from).length());
    }
    return least;
}
} // namespace

class CurveTests : public QObject {
    Q_OBJECT
private slots:
    void aStraightPipeIsACylinder() {
        const Curve curve = through({{0, 0, 0}, {0, 2, 0}}, false, 0.5f);
        const PolyMesh mesh = curveMesh(curve);
        QVERIFY(isValidMesh(mesh) && isClosedMesh(mesh));
        QCOMPARE(mesh.vertices.size(), 32);
        QCOMPARE(mesh.faces.size(), 18);
        // A sixteen-sided one, so a little less than a round one holds.
        QVERIFY(std::abs(meshVolume(mesh) - 8 * std::sin(M_PI / 8) * 0.25 * 2) < 1e-4);
        QVERIFY(std::abs(curveLength(curve) - 2) < 1e-6);
        QVERIFY(mesh.curve && *mesh.curve == curve);
    }

    void aSmoothPathGoesThroughItsPoints() {
        const Curve curve = through({{0, 0, 0}, {1, 1, 0}, {2, 0, 0}, {3, 1, 1}});
        const CurvePath path = curvePath(curve);
        QCOMPARE(path.places.size(), 3 * 12 + 1);
        for (int i = 0; i < 4; ++i)
            QCOMPARE(path.places[i * 12], curve.points[i].at);
        // No sharper at a point than anywhere: it goes smoothly on.
        for (qsizetype i = 1; i + 1 < path.places.size(); ++i) {
            const QVector3D a = (path.places[i] - path.places[i - 1]).normalized(), b = (path.places[i + 1] - path.places[i]).normalized();
            QVERIFY2(QVector3D::dotProduct(a, b) > 0.9f, qPrintable(QString::number(i)));
        }
        QVERIFY(curveFolds(curve).isEmpty());
    }

    // Four points on a circle give very nearly a circle, and so a torus.
    void fourPointsMakeARing() {
        const Curve ring = through({{1, 0, 0}, {0, 0, 1}, {-1, 0, 0}, {0, 0, -1}}, true);
        for (const QVector3D &place : curvePath(ring).places)
            QVERIFY(std::abs(place.length() - 1) < 0.002f);
        const PolyMesh mesh = curveMesh(ring);
        QVERIFY(isValidMesh(mesh) && isClosedMesh(mesh));
        QVERIFY(std::abs(meshVolume(mesh) - 2 * M_PI * M_PI * 0.01) < 0.01);
        QVERIFY(std::abs(curveLength(ring) - 2 * M_PI) < 0.02);
    }

    void cornersAreSharpAndStraight() {
        Curve frame = through({{0, 0, 0}, {2, 0, 0}, {2, 1, 0}, {0, 1, 0}}, true, 0.05f);
        for (CurvePoint &point : frame.points)
            point.handles = CurvePoint::Corner;
        QCOMPARE(curvePath(frame).places.size(), 4);
        QCOMPARE(curveLength(frame), 6.0);
        QVERIFY(isClosedMesh(curveMesh(frame)));
    }

    void sizeAndTiltFollowThePath() {
        Curve horn = through({{0, 0, 0}, {0, 1, 0}, {0, 2, 0}}, false, 0.5f);
        horn.points[0].size = 0;
        horn.points[2].size = 2;
        PolyMesh mesh = curveMesh(horn);
        QVERIFY(isValidMesh(mesh) && isClosedMesh(mesh));
        float wide = 0;
        for (const QVector3D &v : mesh.vertices)
            wide = std::max(wide, std::hypot(v.x(), v.z()));
        QVERIFY(std::abs(wide - 1) < 1e-4f);
        // A square bar turned by a quarter from end to end.
        Curve bar = through({{0, 0, 0}, {0, 3, 0}});
        bar.profile = {{-0.5, -0.1}, {0.5, -0.1}, {0.5, 0.1}, {-0.5, 0.1}};
        bar.points[1].tilt = 90;
        mesh = curveMesh(bar);
        QVERIFY(isClosedMesh(mesh));
        QVector3D low(9, 9, 9), high(-9, -9, -9);
        for (const QVector3D &v : mesh.vertices)
            if (v.y() > 2.99f)
                for (int i = 0; i < 3; ++i)
                    low[i] = std::min(low[i], v[i]), high[i] = std::max(high[i], v[i]);
        const QVector3D top = high - low;
        for (const QVector3D &v : mesh.vertices)
            if (v.y() < 0.01f)
                QVERIFY((std::abs(v.x()) > 0.4f) == (top.z() > 0.9f));
    }

    // A point more changes nothing of the path, whatever its ends are.
    void aPointMoreLeavesThePathAlone() {
        QRandomGenerator random(5);
        const auto number = [&] { return float(random.bounded(4.0) - 2); };
        for (int round = 0; round < 60; ++round) {
            Curve curve = through({}, random.bounded(2), 0.05f);
            for (int i = 0; i < 4; ++i) {
                CurvePoint point;
                point.at = {number(), number(), number()};
                point.handles = CurvePoint::Handles(random.bounded(3));
                if (point.handles == CurvePoint::Free)
                    point.in = {number(), number(), number()}, point.out = {number(), number(), number()};
                curve.points << point;
            }
            const int after = random.bounded(curve.closed ? 4 : 3);
            Curve more = withPointAfter(curve, after);
            QCOMPARE(more.points.size(), 5);
            Curve fine = curve;
            fine.steps = more.steps = 64;
            for (const QVector3D &place : curvePath(more).places)
                QVERIFY2(away(place, fine) < 0.02f, qPrintable(QString("round %1, %2 off").arg(round).arg(away(place, fine))));
        }
        const Curve one = through({{0, 0, 0}, {1, 0, 0}});
        QCOMPARE(withPointAfter(one, 1), one);
        QCOMPARE(withPointAfter(one, -1), one);
    }

    // However it is bent, what is drawn is a whole mesh, as it is shaped by
    // hand and has to be seen throughout.
    void anyShapeDraws() {
        QRandomGenerator random(9);
        const auto number = [&] { return float(random.bounded(2.0) - 1); };
        int folded = 0;
        for (int round = 0; round < 400; ++round) {
            Curve curve = through({}, random.bounded(2), float(0.01 + random.bounded(0.6)));
            const int count = 3 + random.bounded(5);
            for (int i = 0; i < count; ++i) {
                CurvePoint point;
                // Now and then on a line, or in the same place as another.
                point.at = random.bounded(4) ? QVector3D(number(), number(), number()) : QVector3D(float(random.bounded(3)), 0, 0);
                point.handles = CurvePoint::Handles(random.bounded(3));
                if (point.handles == CurvePoint::Free)
                    point.in = {number(), number(), 0}, point.out = {number(), 0, number()};
                point.size = random.bounded(5) ? 1 : float(random.bounded(3));
                point.tilt = random.bounded(3) ? 0 : number() * 720;
                curve.points << point;
            }
            curve.sides = 3 + random.bounded(8);
            curve.steps = 1 + random.bounded(10);
            const PolyMesh mesh = curveMesh(curve);
            if (mesh.isEmpty()) {
                QVERIFY(!curveProblem(curve).isEmpty());
                continue;
            }
            QVERIFY2(isValidMesh(mesh), qPrintable(QString::number(round)));
            QVERIFY(isClosedMesh(mesh));
            for (const QVector3D &v : mesh.vertices)
                QVERIFY2(std::isfinite(v.length()) && v.length() < 100, qPrintable(QString("round %1: %2").arg(round).arg(v.length())));
            folded += !curveFolds(curve).isEmpty();
        }
        QVERIFY(folded > 50);
    }

    void tooTightIsSaid() {
        QVERIFY(curveFolds(through({{0, 0, 0}, {1, 0, 0}, {1, 0, 0.2f}, {0, 0, 0.2f}}, false, 0.3f)).contains("tightly"));
        Curve back = through({{0, 0, 0}, {1, 0, 0}, {0.2f, 0, 0}});
        for (CurvePoint &point : back.points)
            point.handles = CurvePoint::Corner;
        QVERIFY(curveFolds(back).contains("doubles back"));
        QVERIFY(!curveProblem(through({{0, 0, 0}})).isEmpty());
        QVERIFY(!curveProblem(through({{0, 0, 0}, {0, 0, 0}})).isEmpty());
        QVERIFY(!curveProblem(through({{0, 0, 0}, {1, 0, 0}}, true)).isEmpty());
    }

    void theFileKeepsTheCurve() {
        Curve curve = through({{0, 0, 0}, {1, 1, 0}, {2, 0, 0.1f}});
        curve.points[1].handles = CurvePoint::Free;
        curve.points[1].in = {-0.3f, 0, 0};
        curve.points[1].out = {0.4f, 0.1f, 0};
        curve.points[2].handles = CurvePoint::Corner;
        curve.points[2].size = 0.5f;
        curve.points[0].tilt = 30;
        Curve again;
        QString why;
        QVERIFY2(curveFromJson(curveToJson(curve), &again, &why), qPrintable(why));
        QCOMPARE(again, curve);
        curve.profile = {{0, 0}, {0.1, 0}, {0, 0.1}};
        curve.closed = true;
        QVERIFY2(curveFromJson(curveToJson(curve), &again, &why), qPrintable(why));
        QCOMPARE(again.profile, curve.profile);

        Backend scene;
        const int id = scene.addMesh(curveMesh(curve));
        QVERIFY(id > 0);
        const QByteArray data = scene.sceneData({});
        QVERIFY(data.contains("\"curve\"") && !data.contains("\"vertices\""));
        QVector<SceneObject> objects;
        SceneError error;
        QVERIFY(sceneFromJson(data, &objects, &error));
        QCOMPARE(objects[0].mesh, scene.storedObjects()[0].mesh);
        QVERIFY(objects[0].mesh.curve);
    }

    void whatTheFileSaysIsChecked_data() {
        QTest::addColumn<QString>("text");
        QTest::addColumn<QString>("part");
        QTest::newRow("nothing") << "{}" << "needs points";
        QTest::newRow("one point") << "{'points':[[0,0,0]]}" << "two points";
        QTest::newRow("bad point") << "{'points':[[0,0,0],[1,0]]}" << "points[1]";
        QTest::newRow("huge") << "{'points':[[0,0,0],[1e30,0,0]]}" << "points[1]";
        QTest::newRow("unknown") << "{'points':[[0,0,0],[1,0,0]],'width':1}" << "no \"width\"";
        QTest::newRow("point's unknown") << "{'points':[[0,0,0],{'at':[1,0,0],'bend':1}]}" << "no \"bend\"";
        QTest::newRow("both") << "{'points':[[0,0,0],[1,0,0]],'radius':1,'profile':[[0,0],[1,0],[0,1]]}" << "not both";
        QTest::newRow("corner with handles") << "{'points':[[0,0,0],{'at':[1,0,0],'corner':true,'in':[1,0,0]}]}" << "corner";
        QTest::newRow("sides") << "{'points':[[0,0,0],[1,0,0]],'sides':2}" << "sides";
        QTest::newRow("steps") << "{'points':[[0,0,0],[1,0,0]],'steps':1.5}" << "steps";
        QTest::newRow("radius") << "{'points':[[0,0,0],[1,0,0]],'radius':0}" << "radius";
        QTest::newRow("crossing") << "{'points':[[0,0,0],[1,0,0]],'profile':[[0,0],[1,1],[1,0],[0,1]]}" << "crosses";
    }
    void whatTheFileSaysIsChecked() {
        QFETCH(QString, text);
        QFETCH(QString, part);
        Curve curve;
        QString why;
        QVERIFY(!curveFromJson(json(text), &curve, &why));
        QVERIFY2(why.contains(part), qPrintable(why));
    }

    // It is a curve until its mesh is changed some other way.
    void editingTheMeshMakesItPlain() {
        Backend scene;
        const int id = scene.addMesh(curveMesh(through({{0, 0, 0}, {0, 1, 0}, {1, 1, 0}})));
        const auto isCurve = [&] { return bool(scene.storedObjects()[0].mesh.curve); };
        QVERIFY(isCurve());
        Curve bent = *scene.storedObjects()[0].mesh.curve;
        bent.points[2].at = {1, 2, 0};
        QVERIFY(scene.setCurve(id, bent));
        QCOMPARE(scene.storedObjects()[0].mesh.curve->points[2].at, QVector3D(1, 2, 0));
        QVERIFY(!scene.setCurve(id, through({{0, 0, 0}})));
        PolyMesh moved = scene.storedObjects()[0].mesh;
        moved.vertices[0] += QVector3D(0.1f, 0, 0);
        QVERIFY(scene.setMesh(id, moved));
        QVERIFY(!isCurve());
        scene.undo();
        QVERIFY(isCurve());
        scene.previewMesh(id, moved);
        QVERIFY(!isCurve());
        scene.cancelTransforms();
        QVERIFY(isCurve());
        scene.addModifier(id, "mirror");
        QVERIFY(isCurve());
        scene.applyModifier(id, 0);
        QVERIFY(!isCurve());
    }

    // Splitting it anywhere along a piece draws the same path.
    void aPointAnywhereLeavesThePathAlone() {
        Curve curve = through({{0, 0, 0}, {1, 1, 0}, {2, 0, 1}, {3, 0, 0}});
        curve.points[2].handles = CurvePoint::Corner;
        for (int piece = 0; piece < 3; ++piece)
            for (float along : {0.1f, 0.5f, 0.85f}) {
                const Curve more = withPointAfter(curve, piece, along);
                QCOMPARE(more.points.size(), 5);
                for (const QVector3D &at : curvePath(more).places)
                    QVERIFY2(away(at, curve) < 0.01f, qPrintable(QString("piece %1 at %2: %3").arg(piece).arg(along).arg(away(at, curve))));
            }
    }

    void controlsAreMoved() {
        const Curve curve = through({{0, 0, 0}, {1, 1, 0}, {2, 0, 0}});
        const auto up = [](const QVector3D &from) { return from + QVector3D(0, 0, 1); };
        // An end has no handle on its far side.
        QVERIFY(!hasCurveControl(curve, InPart) && hasCurveControl(curve, OutPart));
        QVERIFY(hasCurveControl(curve, 6 + InPart) && !hasCurveControl(curve, 6 + OutPart) && !hasCurveControl(curve, 9));
        QCOMPARE(shownCurveControls(curve, {}), (QVector<int>{0, 3, 6}));
        QCOMPARE(shownCurveControls(curve, {3 + InPart}), (QVector<int>{0, 3, 4, 5, 6}));

        // A point moved is as smooth as it was.
        Curve moved = withControlsMoved(curve, {3}, up);
        QCOMPARE(moved.points[1].at, QVector3D(1, 1, 1));
        QCOMPARE(moved.points[1].handles, CurvePoint::Smooth);
        QCOMPARE(moved.points[0], curve.points[0]);

        // A handle moved keeps the other in line with it, and as long.
        const CurveHandles before = curveHandles(curve)[1];
        moved = withControlsMoved(curve, {3 + OutPart}, up);
        const CurvePoint &point = moved.points[1];
        QCOMPARE(point.handles, CurvePoint::Free);
        QCOMPARE(point.at, curve.points[1].at);
        QVERIFY((point.out - before.out - QVector3D(0, 0, 1)).length() < 1e-5f);
        QVERIFY(QVector3D::crossProduct(point.in, point.out).length() < 1e-5f && QVector3D::dotProduct(point.in, point.out) < 0);
        QVERIFY(std::abs(point.in.length() - before.in.length()) < 1e-5f);

        // One of a corner moves alone.
        Curve sharp = curve;
        sharp.points[1].handles = CurvePoint::Corner;
        moved = withControlsMoved(sharp, {3 + OutPart}, up);
        QCOMPARE(moved.points[1].in, curveHandles(sharp)[1].in);

        // Turning one smooth point alone turns the path there.
        moved = withControlsMoved(curve, {3}, [](const QVector3D &p) { return QVector3D(1, 1, 0) + QVector3D(-(p.y() - 1), p.x() - 1, p.z()); }, true);
        QCOMPARE(moved.points[1].at, curve.points[1].at);
        QVERIFY(QVector3D::crossProduct(moved.points[1].out, QVector3D(0, 1, 0)).length() < 1e-5f);

        // However far, a file can still say where.
        moved = withControlsMoved(curve, {3}, [](const QVector3D &) { return QVector3D(1e20f, 0, 0); });
        Curve read;
        QString why;
        QVERIFY2(curveFromJson(curveToJson(moved), &read, &why), qPrintable(why));
    }

    void editModeWorksOnThePoints() {
        Backend scene;
        const int id = scene.add("curve", {0, 0.5f, 0});
        const auto curve = [&]() -> const Curve & { return *scene.storedObjects()[0].mesh.curve; };
        const auto chosen = [&] { return scene.elements().vertices; };
        QCOMPARE(scene.storedObjects()[0].name, QString("Curve"));
        QCOMPARE(scene.curve().value("points").toInt(), 4);
        // In face mode, which a curve has none of.
        scene.setElementMode("face");
        scene.setEditing(true);
        QCOMPARE(scene.elementMode(), QString("vertex"));
        QVERIFY(scene.coveredFaces().isEmpty() && scene.coveredEdges().isEmpty() && scene.editCounts().isEmpty());
        for (const char *none : {"unwrap", "toggleSeams", "deleteElements", "subdivideElements", "toggleCurveCorners"}) {
            bool done = true;
            QVERIFY(QMetaObject::invokeMethod(&scene, none, Q_RETURN_ARG(bool, done)));
            QVERIFY2(!done, none);
        }
        scene.selectAllElements();
        QCOMPARE(chosen(), (QSet<int>{0, 3, 6, 9}));
        scene.selectElement(1); // The first point's handle to nowhere.
        QCOMPARE(chosen(), (QSet<int>{0, 3, 6, 9}));

        // Between each two, then between the middle two of those.
        QVERIFY(scene.subdivideElements());
        QCOMPARE(curve().points.size(), 7);
        QCOMPARE(chosen(), (QSet<int>{3, 9, 15}));
        scene.undo();
        QCOMPARE(curve().points.size(), 4);
        scene.selectElement(9);
        QVERIFY(scene.subdivideElements()); // The last: before it.
        QCOMPARE(chosen(), (QSet<int>{9}));
        QCOMPARE(curve().points.size(), 5);
        scene.undo();

        scene.selectElement(3);
        QVERIFY(scene.toggleCurveCorners());
        QCOMPARE(curve().points[1].handles, CurvePoint::Corner);
        QVERIFY(scene.curve().value("corner").toBool());
        QVERIFY(scene.toggleCurveCorners());
        QCOMPARE(curve().points[1].handles, CurvePoint::Smooth);

        QVERIFY(scene.setCurveValue(id, "size", 2.5));
        QVERIFY(scene.setCurveValue(id, "tilt", -30));
        QCOMPARE(curve().points[1].size, 2.5f);
        QCOMPARE(curve().points[1].tilt, -30.0f);
        QCOMPARE(curve().points[0].size, 1.0f);
        QVERIFY(scene.setCurveValue(id, "sides", 1)); // At least three.
        QCOMPARE(curve().sides, 3);
        QVERIFY(!scene.setCurveValue(id, "radius", qQNaN()) && !scene.setCurveValue(id, "colour", 1));

        QVERIFY(scene.deleteElements());
        QCOMPARE(curve().points.size(), 3);
        QVERIFY(scene.toggleCurveClosed() && curve().closed);
        QVERIFY(!scene.extendCurve({0, 0, 0})); // It has no end.
        scene.selectElement(0);
        QVERIFY(!scene.deleteElements()); // Two points close nothing.
        QCOMPARE(curve().points.size(), 3);
        QVERIFY(scene.toggleCurveClosed());
        QVERIFY(scene.extendCurve({-3, 0, 0})); // Before the first, which is chosen.
        QCOMPARE(curve().points[0].at, QVector3D(-3, 0, 0));
        QCOMPARE(chosen(), QSet<int>{0});

        // Another shape for the same object: what is chosen of one is
        // nothing of the other.
        QVERIFY(scene.curveToMesh(id));
        QVERIFY(scene.curve().isEmpty() && !scene.hasElements());
        QCOMPARE(scene.elementMode(), QString("face"));
        QVERIFY(scene.editCounts().value("faces").toInt() > 10);
        scene.selectAllElements();
        scene.undo();
        QCOMPARE(scene.curve().value("points").toInt(), 4);
        QCOMPARE(chosen(), QSet<int>{0});
        scene.redo();
        QVERIFY(scene.curve().isEmpty() && chosen().isEmpty() && scene.elements().edges.isEmpty());
        // Every step can be taken back.
        while (scene.canUndo())
            scene.undo();
        QCOMPARE(scene.count(), 0);
    }

    void agentsMakeAndBendOne() {
        Backend scene;
        const auto edit = [&](const QString &text, QJsonArray *results = nullptr) {
            QString error;
            QJsonArray made;
            int at = -1;
            applyOps(scene, QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8()).array(), results ? results : &made, &error, &at);
            return error;
        };
        const auto curve = [&] { return scene.storedObjects()[0].mesh.curve ? *scene.storedObjects()[0].mesh.curve : Curve(); };
        QCOMPARE(edit("[{'op':'curve','name':'Cable','radius':0.02,'color':'#ff0000','points':[[0,0,0],[0.5,0.3,0],[1,0,0]]}]"), QString());
        QCOMPARE(scene.storedObjects()[0].name, QString("Cable"));
        QCOMPARE(curve().points.size(), 3);
        QCOMPARE(edit("[{'op':'editCurve','object':'Cable','point':1,'at':[0.5,0.6,0]}]"), QString());
        QCOMPARE(curve().points[1].at, QVector3D(0.5f, 0.6f, 0));
        QCOMPARE(curve().radius, 0.02f);
        QCOMPARE(edit("[{'op':'editCurve','object':'Cable','insertAfter':0},{'op':'editCurve','object':'Cable','point':-1,'corner':true,'size':2}]"), QString());
        QCOMPARE(curve().points.size(), 4);
        QCOMPARE(curve().points[3].handles, CurvePoint::Corner);
        QCOMPARE(edit("[{'op':'editCurve','object':'Cable','insertAfter':-1,'at':[2,0,0]},{'op':'editCurve','object':'Cable','point':1,'remove':true}]"), QString());
        QCOMPARE(curve().points.size(), 4);
        QCOMPARE(curve().points[3].at, QVector3D(2, 0, 0));
        QCOMPARE(edit("[{'op':'editCurve','object':'Cable','point':0,'out':[0.1,0.1,0]},{'op':'editCurve','object':'Cable','point':0,'smooth':true}]"), QString());
        QCOMPARE(curve().points[0].handles, CurvePoint::Smooth);
        QCOMPARE(edit("[{'op':'editCurve','object':'Cable','profile':[[0,0],[0.1,0],[0,0.1]],'closed':true}]"), QString());
        QCOMPARE(curve().profile.size(), 3);
        QCOMPARE(edit("[{'op':'editCurve','object':'Cable','radius':0.05,'closed':false}]"), QString());
        QVERIFY(curve().profile.isEmpty());

        const Curve before = curve();
        QVERIFY(edit("[{'op':'editCurve','object':'Cable','point':9,'at':[0,0,0]}]").contains("4 points, 0 to 3"));
        QVERIFY(edit("[{'op':'editCurve','object':'Cable','at':[0,0,0]}]").contains("name it with point"));
        QVERIFY(edit("[{'op':'editCurve','object':'Cable'}]").contains("changes nothing"));
        QVERIFY(edit("[{'op':'editCurve','object':'Cable','insertAfter':-1}]").contains("needs at"));
        QVERIFY(edit("[{'op':'curve','points':[[0,0,0]]}]").contains("two points"));
        QCOMPARE(curve(), before);
        QCOMPARE(scene.count(), 1);

        // What makes a plain mesh of it says so.
        QJsonArray results;
        QCOMPARE(edit("[{'op':'bevel','object':'Cable','edges':'all','width':0.001}]", &results), QString());
        QCOMPARE(results[0].toObject().value("noLongerCurve").toArray(), QJsonArray{"Cable"});
        QVERIFY(edit("[{'op':'editCurve','object':'Cable','radius':1}]").contains("isn't a curve"));
    }

    void describeSaysWhatItIs() {
        Backend scene;
        scene.addMesh(curveMesh(through({{0, 0, 0}, {1, 0, 0}, {1, 0, 0.2f}, {0, 0, 0.2f}}, false, 0.3f)));
        const QJsonObject said = describeScene(scene.storedObjects(), Timing(), 1, "x");
        const QString text = describeText(said);
        QVERIFY2(text.contains("curve through 4 points"), qPrintable(text));
        QVERIFY2(text.contains("folds into itself"), qPrintable(text));
    }

    // A curve cuts as anything else does, and goes on being one.
    void aCurveCutsAndIsBent() {
        Backend scene;
        const int block = scene.add("cube");
        const int pipe = scene.addMesh(curveMesh(through({{-1, 0, 0}, {0, 0.1f, 0}, {1, 0, 0}})));
        scene.setTransform(pipe, scene.storedObjects()[0].position, {}, {1, 1, 1});
        QVERIFY(scene.addBoolean(block, pipe, "difference") >= 0);
        const auto left = [&] { return std::abs(meshVolume(evaluatedMesh(scene.storedObjects()[0]))); };
        const double before = left();
        QVERIFY2(before > 0.96 && before < 0.975, qPrintable(QString::number(before)));
        Curve wider = *scene.storedObjects()[1].mesh.curve;
        wider.radius = 0.2f;
        QVERIFY(scene.setCurve(pipe, wider));
        QVERIFY(left() < before - 0.08);
    }
};

QTEST_GUILESS_MAIN(CurveTests)
#include "curve_tests.moc"
