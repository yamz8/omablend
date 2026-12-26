// Objects drawn together: that each is drawn once, where and how the scene
// has it, whatever is done to it, and that what is simplified stays near.

#include <QMatrix4x4>
#include <QQuickWindow>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "coarsemesh.h"
#include "objectgroups.h"
#include "orbitcamera.h"
#include "picking.h"
#include "shadowfit.h"
#include "slower.h"

namespace {
// The scene read plainly, against what would be drawn. No camera, so all of
// it is, in full.
QString wrong(const Backend &backend, const ObjectGroups &groups, int apart = -1) {
    QAbstractItemModel *singles = groups.singles();
    const int idRole = singles->roleNames().key("itemId");
    QHash<int, int> times;
    for (int row = 0; row < singles->rowCount(); ++row)
        ++times[singles->index(row, 0).data(idRole).toInt()];
    int grouped = 0, visible = 0, drawn = 0, boxes = 0;
    for (const SceneObject &object : backend.objects()) {
        const bool together = groups.grouped(object.id);
        if (times.value(object.id) + together != 1)
            return QString("object %1 is drawn %2 times").arg(object.id).arg(times.value(object.id) + together);
        if (!together)
            continue;
        if (!object.hasMesh() || object.id == apart || object.material.transmission > 0
            || object.scale.x() * object.scale.y() * object.scale.z() <= 0)
            return "one that should be on its own isn't";
        ++grouped;
        visible += object.visible;
        boxes += object.visible && backend.selectedIds().contains(object.id);
    }
    if (times.size() + grouped != backend.count())
        return "something is drawn that isn't there";
    if (groups.boxes()->count() != boxes)
        return QString("%1 boxes for %2 selected").arg(groups.boxes()->count()).arg(boxes);
    // Each visible one's place and colour is in the list of a group with its look.
    for (QObject *one : groups.groups()) {
        const auto *group = qobject_cast<ObjectGroup *>(one);
        drawn += group->near()->count();
        if (group->middle()->count() || group->far()->count() || group->tiny()->count())
            return "simplified with no camera";
    }
    if (drawn != visible)
        return QString("%1 drawn of %2").arg(drawn).arg(visible);
    for (int row = 0; row < backend.count(); ++row) {
        const SceneObject &object = backend.objects()[row];
        if (!object.visible || !groups.grouped(object.id))
            continue;
        const PolyMesh mesh = backend.index(row).data(Backend::MeshRole).value<PolyMesh>();
        const QMatrix4x4 place = objectTransform(object);
        bool found = false;
        for (QObject *one : groups.groups()) {
            const auto *group = qobject_cast<ObjectGroup *>(one);
            if (float(group->roughness()) != object.material.roughness || float(group->emission()) != object.material.emission)
                continue;
            const QColor color = object.material.emission > 0 ? QColor(Qt::white) : object.color;
            const QVector4D wanted = InstanceTable::entry({}, {}, {1, 1, 1}, color).color;
            if (object.material.emission > 0 && group->color() != object.color)
                continue;
            for (int i = 0; i < group->near()->count() && !found; ++i) {
                const InstanceTable::Entry &entry = group->near()->at(i);
                found = (entry.row0 - place.row(0)).length() < 1e-3f && (entry.row1 - place.row(1)).length() < 1e-3f
                    && (entry.row2 - place.row(2)).length() < 1e-3f && (entry.color - wanted).length() < 1e-4f && group->mesh().value<PolyMesh>() == mesh;
            }
        }
        if (!found)
            return QString("object %1 is drawn elsewhere, or otherwise").arg(object.id);
    }
    return {};
}

float toSegment(const QVector3D &p, const QVector3D &a, const QVector3D &b) {
    const QVector3D ab = b - a;
    const float t = ab.lengthSquared() > 0 ? std::clamp(QVector3D::dotProduct(p - a, ab) / ab.lengthSquared(), 0.0f, 1.0f) : 0;
    return (p - a - ab * t).length();
}
float toTriangle(const QVector3D &p, const QVector3D &a, const QVector3D &b, const QVector3D &c) {
    const QVector3D u = b - a, v = c - a, w = p - a;
    const double uu = u.lengthSquared(), vv = v.lengthSquared(), uv = QVector3D::dotProduct(u, v), wu = QVector3D::dotProduct(w, u),
                 wv = QVector3D::dotProduct(w, v), whole = uu * vv - uv * uv;
    if (whole > 1e-14) {
        const double s = (vv * wu - uv * wv) / whole, t = (uu * wv - uv * wu) / whole;
        if (s >= 0 && t >= 0 && s + t <= 1)
            return (w - u * float(s) - v * float(t)).length();
    }
    return std::min({toSegment(p, a, b), toSegment(p, b, c), toSegment(p, a, c)});
}
// How far the farthest of from's positions is off the other surface.
float farthest(const Mesh &from, const Mesh &to) {
    float worst = 0;
    for (const QVector3D &p : from.positions) {
        float best = 1e9f;
        for (qsizetype i = 0; i < to.indices.size(); i += 3)
            best = std::min(best, toTriangle(p, to.positions[to.indices[i]], to.positions[to.indices[i + 1]], to.positions[to.indices[i + 2]]));
        worst = std::max(worst, best);
    }
    return worst;
}
} // namespace

class GroupsTests : public QObject {
    Q_OBJECT

private slots:
    void aFewAreDrawnAsEver() {
        Backend backend;
        ObjectGroups groups;
        groups.setScene(&backend);
        const int cube = backend.add("cube");
        for (int i = 2; i < ObjectGroups::fewest; ++i)
            backend.duplicate(cube);
        groups.bringUpToDate();
        QCOMPARE(groups.groups().size(), 0);
        QCOMPARE(groups.singles()->rowCount(), ObjectGroups::fewest - 1);
        backend.duplicate(cube);
        groups.bringUpToDate();
        QCOMPARE(groups.groups().size(), 1);
        QCOMPARE(groups.singles()->rowCount(), 0);
        QCOMPARE(wrong(backend, groups), QString());
        // One less doesn't part them again.
        backend.remove(cube);
        groups.bringUpToDate();
        QCOMPARE(groups.groups().size(), 1);
        while (backend.count() > 3)
            backend.remove(backend.objects().last().id);
        groups.bringUpToDate();
        QCOMPARE(groups.groups().size(), 0);
        QCOMPARE(wrong(backend, groups), QString());
    }

    void aSharedShapeIsDraggedInItsGroup() {
        Backend backend;
        ObjectGroups groups;
        groups.setScene(&backend);
        const int first = backend.add("sphere");
        for (int i = 0; i < 30; ++i)
            backend.duplicateLinked(first);
        groups.bringUpToDate();
        QCOMPARE(groups.groups().size(), 1);
        QObject *group = groups.groups().first();
        QSignalSpy remade(&groups, &ObjectGroups::groupsChanged);
        PolyMesh mesh = backend.objects().first().mesh;
        for (int step = 1; step < 5; ++step) {
            mesh.vertices[0].setY(1 + float(step));
            backend.previewMesh(first, mesh);
            groups.bringUpToDate();
            QCOMPARE(wrong(backend, groups), QString());
        }
        // The same Models all along: only what they draw is another.
        QCOMPARE(groups.groups(), QList<QObject *>{group});
        QCOMPARE(remade.count(), 0);
        // The one that is edited is apart from the rest.
        groups.setApart(first);
        QCOMPARE(groups.singles()->rowCount(), 1);
        groups.bringUpToDate();
        QCOMPARE(wrong(backend, groups, first), QString());
        groups.setApart(-1);
        groups.bringUpToDate();
        QCOMPARE(groups.singles()->rowCount(), 0);
    }

    // Thousands of changes at random, each looked over.
    void whatIsDrawnIsTheScene() {
        // A change told of before its row is, among others.
        QTest::failOnWarning();
        QRandomGenerator random(11);
        MeshBoxes boxes;
        Backend backend;
        ObjectGroups groups;
        groups.setScene(&backend);
        for (int step = 0; step < 1200; ++step) {
            const auto any = [&] { return backend.count() ? backend.objects()[random.bounded(backend.count())].id : -1; };
            const auto some = [&] {
                QList<int> ids;
                for (int i = random.bounded(1, 25); i > 0; --i)
                    ids << any();
                return ids;
            };
            const auto place = [&](float least, float most) {
                const auto one = [&] { return least + float(random.generateDouble()) * (most - least); };
                return QVector3D(one(), one(), one());
            };
            switch (random.bounded(17)) {
            case 0: case 1: backend.add(QStringList{"cube", "sphere", "cone", "point", "camera"}[random.bounded(5)]); break;
            case 2: case 3: backend.selectObjects(some(), false); backend.duplicateSelected(random.bounded(2)); break;
            case 4: backend.selectObjects(some(), false); backend.removeSelected(); break;
            case 5: backend.setColors(some(), QColor::fromRgb(random.generate() | 0xff000000)); break;
            case 6: backend.setMaterial(some(), QStringList{"roughness", "emission", "transmission"}[random.bounded(3)], random.bounded(2) * 0.5); break;
            case 7: backend.setTransform(any(), place(-5, 5), place(-180, 180), place(-0.2f, 2)); break;
            case 8: backend.previewTransforms({{any(), place(-5, 5), place(-90, 90), place(0.5f, 2)}, {any(), place(-5, 5), {}, {1, 1, 1}}}); break;
            case 9: random.bounded(2) ? backend.commitTransforms() : backend.cancelTransforms(); break;
            case 10: backend.setVisible(any(), random.bounded(2)); break;
            case 11: backend.selectAll(); break;
            case 12: backend.select(any()); break;
            case 13: backend.setMesh(any(), makePrimitive(random.bounded(2) ? "torus" : "cube")); break;
            case 14: case 15: backend.undo(); break;
            case 16: backend.redo(); break;
            }
            // Several changes between two frames, as often as one.
            if (random.bounded(3) == 0)
                continue;
            groups.bringUpToDate();
            const QString what = wrong(backend, groups);
            QVERIFY2(what.isEmpty(), qPrintable(QString("step %1: %2").arg(step).arg(what)));
            // What is kept for the shadows gives what is worked out afresh.
            MeshBoxes none;
            QVERIFY(fitShadows(backend.objects(), &boxes) == fitShadows(backend.objects(), &none));
            if (backend.count() > 250) {
                backend.selectAll();
                backend.toggleSelected(any());
                backend.removeSelected();
            }
        }
    }

    void theStageIsOnlyLightsAndCameras() {
        QTest::failOnWarning();
        Backend backend;
        StagedObjects staged;
        staged.setScene(&backend);
        backend.add("cube");
        QCOMPARE(staged.rowCount(), 0);
        const int first = backend.add("camera");
        backend.add("point");
        const int second = backend.add("camera");
        QCOMPARE(staged.rowCount(), 3);
        QCOMPARE(backend.activeCameraId(), first);
        // The active one goes, and the other is told of as the active one.
        backend.remove(first);
        QCOMPARE(staged.rowCount(), 2);
        QCOMPARE(backend.activeCameraId(), second);
        backend.undo();
        QCOMPARE(staged.rowCount(), 3);
        QCOMPARE(backend.activeCameraId(), first);
    }

    void aCameraLeavesOutWhatItCannotSee() {
        Backend backend;
        ObjectGroups groups;
        OrbitCamera camera;
        camera.setViewWidth(800);
        camera.setViewHeight(600);
        const int first = backend.add("sphere");
        QList<int> all{first};
        for (int i = 0; i < 400; ++i)
            all << backend.duplicateLinked(first);
        QVector<ObjectPlacement> places;
        for (int i = 0; i < all.size(); ++i)
            places << ObjectPlacement{all[i], QVector3D(float(i % 20) * 6 - 60, 0, float(i / 20) * 6 - 60), {}, {1, 1, 1}};
        backend.previewTransforms(places);
        backend.commitTransforms();
        groups.setCull(true);
        groups.setCamera(&camera);
        groups.setScene(&backend);
        groups.bringUpToDate();
        QCOMPARE(groups.groups().size(), 1);
        const auto *group = qobject_cast<ObjectGroup *>(groups.groups().first());
        const auto drawn = [&] { return group->near()->count() + group->middle()->count() + group->far()->count() + group->tiny()->count(); };
        // Any whose middle is in the picture is drawn, by the camera's own matrix.
        const auto inView = [&] {
            QMatrix4x4 view;
            view.perspective(float(camera.fieldOfView()), 800.0f / 600, 0.05f, 2000);
            view.rotate(camera.rotation().conjugated());
            view.translate(-camera.position());
            int count = 0;
            for (const ObjectPlacement &place : places) {
                const QVector4D p = view * QVector4D(place.position, 1);
                count += p.w() > 0 && std::abs(p.x()) <= p.w() && std::abs(p.y()) <= p.w();
            }
            return count;
        };
        for (int turn = 0; turn < 12; ++turn) {
            camera.setYaw(turn * 30);
            groups.bringUpToDate();
            QVERIFY2(drawn() >= inView() && drawn() < inView() + 60, qPrintable(QString("%1 of %2").arg(drawn()).arg(inView())));
        }
        QVERIFY(drawn() < 401);
        // Without perspective the picture is as wide everywhere.
        camera.lookThrough({0, 1, 30}, {-5, 0, 0}, 50, 4.0 / 3, 6);
        groups.bringUpToDate();
        {
            int count = 0;
            for (const ObjectPlacement &place : places) {
                const QPointF p = camera.project(place.position);
                count += camera.distanceTo(place.position) > 0 && p.x() >= 0 && p.x() <= 800 && p.y() >= 0 && p.y() <= 600;
            }
            QVERIFY2(count > 0 && drawn() >= count && drawn() < count + 120 && drawn() < 401, qPrintable(QString("%1 of %2").arg(drawn()).arg(count)));
        }
        camera.leave();
        groups.setCull(false);
        groups.bringUpToDate();
        QCOMPARE(drawn(), 401);
        // From far off they are simpler, and near by never.
        QVERIFY(group->far()->count() + group->middle()->count() > 0);
        QVERIFY(group->near()->count() > 0);
        groups.setWires(true);
        groups.bringUpToDate();
        QCOMPARE(group->near()->count(), 401);
    }

    void simplerShapesStayNear_data() {
        QTest::addColumn<QString>("kind");
        QTest::addColumn<QVector3D>("scale");
        for (const char *kind : {"sphere", "torus", "cylinder", "cone", "cube", "plane"}) {
            QTest::addRow("%s", kind) << kind << QVector3D(1, 1, 1);
            QTest::addRow("flat %s", kind) << kind << QVector3D(1, 0.05f, 1);
        }
    }

    void simplerShapesStayNear() {
        QFETCH(QString, kind);
        QFETCH(QVector3D, scale);
        const Mesh full = scaledMesh(triangulate(makePrimitive(kind)), scale);
        for (const float within : {0.004f, 0.0125f, 0.036f}) {
            const Mesh coarse = coarseMesh(full, within);
            QCOMPARE(coarse.normals.size(), coarse.positions.size());
            QVERIFY(coarse.indices.size() <= full.indices.size());
            for (quint32 index : coarse.indices)
                QVERIFY(index < quint32(coarse.positions.size()));
            for (const QVector3D &normal : coarse.normals)
                QVERIFY(std::abs(normal.length() - 1) < 1e-3f);
            // Its longest side is one at most two units: the torus.
            QVERIFY(farthest(full, coarse) <= within * 2);
        }
        if (kind == "sphere" || kind == "torus")
            QVERIFY(coarseMesh(full, 0.036f).indices.size() * 4 < full.indices.size());
    }

    void aThinLegStays() {
        // A wide top on a leg a hundredth as thick, of many faces.
        PolyMesh table = makePrimitive("cylinder"), leg = table;
        for (QVector3D &p : table.vertices)
            p = p * QVector3D(1, 0.05f, 1) + QVector3D(0, 1, 0);
        const int count = int(table.vertices.size());
        for (const QVector3D &p : std::as_const(leg.vertices))
            table.vertices << p * QVector3D(0.03f, 1, 0.03f) + QVector3D(0, 0.5f, 0);
        for (qsizetype f = 0; f < leg.faces.size(); ++f) {
            QVector<int> face;
            for (int v : leg.faces[f])
                face << v + count;
            table.faces << face;
        }
        const Mesh full = triangulate(table), coarse = coarseMesh(full, 0.0125f);
        QVERIFY(coarse.indices.size() < full.indices.size());
        QVERIFY(farthest(full, coarse) <= 0.0125f * 1.01f);
    }

    void thousandsAreQuick() {
        QElapsedTimer timer;
        timer.start();
        Backend backend;
        const int first = backend.add("cube");
        backend.select(first);
        // To 8,192, each time as many again.
        for (int i = 0; i < 13; ++i) {
            backend.selectAll();
            backend.duplicateSelected(true);
        }
        QCOMPARE(backend.count(), 8192);
        ObjectGroups groups;
        groups.setScene(&backend);
        backend.selectAll();
        QVector<ObjectPlacement> places;
        for (const SceneObject &object : backend.objects())
            places << ObjectPlacement{object.id, object.position + QVector3D(1, 0, 0), {}, {1, 1, 1}};
        for (int i = 0; i < 5; ++i) {
            for (ObjectPlacement &place : places)
                place.position += QVector3D(0, 1, 0);
            backend.previewTransforms(places);
            groups.bringUpToDate();
        }
        backend.commitTransforms();
        backend.select(first);
        backend.selectAll();
        backend.toggleSelected(first);
        backend.removeSelected();
        QCOMPARE(backend.count(), 1);
        backend.undo();
        QCOMPARE(backend.count(), 8192);
        groups.bringUpToDate();
        QCOMPARE(groups.singles()->rowCount(), 0);
        // Every other one goes, which is in many runs.
        QList<int> odd;
        for (int row = 1; row < backend.count(); row += 2)
            odd << backend.objects()[row].id;
        backend.selectObjects(odd, false);
        backend.removeSelected();
        QCOMPARE(backend.count(), 4096);
        backend.undo();
        QCOMPARE(backend.count(), 8192);
        groups.bringUpToDate();
        int drawn = 0;
        for (QObject *group : groups.groups())
            drawn += qobject_cast<ObjectGroup *>(group)->near()->count();
        QCOMPARE(drawn, 8192);
        // Well under a second here; ten times that says a cost is the number
        // of objects squared again.
        QVERIFY2(timer.elapsed() < 10000 * slower, qPrintable(QString::number(timer.elapsed())));
        qInfo("%lld ms", timer.elapsed());
    }
};

QTEST_MAIN(GroupsTests)
#include "groups_tests.moc"
