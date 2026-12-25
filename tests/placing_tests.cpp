// Placing and naming with operations: standing what carries others, a parent
// without its children, collections in place of an object, numbered copies,
// the lathe's open shells, and the reference an agent reads.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "meshes.h"
#include "sceneops.h"

namespace {
QString run(Backend &backend, QByteArray ops, QJsonArray *results = nullptr) {
    QJsonArray own;
    QString error;
    int failed = -1;
    const QJsonDocument document = QJsonDocument::fromJson(ops.replace('\'', '"'));
    if (!document.isArray())
        return "not JSON";
    return applyOps(backend, document.array(), results ? results : &own, &error, &failed) ? QString() : error.isEmpty() ? QString("failed") : error;
}

SceneObject named(const Backend &backend, const QString &name) {
    for (const SceneObject &object : backend.storedObjects())
        if (object.name == name)
            return object;
    qWarning() << "No object" << name;
    return {};
}

bool near(const QVector3D &a, const QVector3D &b) { return (a - b).length() < 1e-3f; }

QStringList names(const Backend &backend) {
    QStringList list;
    for (const SceneObject &object : backend.storedObjects())
        list << object.name;
    return list;
}

// A top at 1 with a leg under it that reaches down to 0.2.
const char table[] = "{'op': 'add', 'kind': 'cube', 'name': 'Top', 'scale': [2, 0.1, 1], 'position': [0, 1.25, 0]},"
                     "{'op': 'add', 'kind': 'cube', 'name': 'Leg', 'scale': [0.1, 1, 0.1], 'position': [0, 0.7, 0], 'parent': 'Top'}";
} // namespace

class PlacingTests : public QObject {
    Q_OBJECT

private slots:
    // The lowest point is the leg's, not the top's own.
    void whatStandsStandsOnItsChildren() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + table + ", {'op': 'set', 'object': 'Top', 'onFloor': true}]"), QString());
        QVERIFY(near(named(backend, "Leg").position, {0, 0.5f, 0}));
        QVERIFY(near(named(backend, "Top").position, {0, 1.05f, 0}));
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Podium', 'position': [0, 0.5, 0], 'scale': [4, 1, 4]},"
                              "{'op': 'set', 'object': 'Top', 'restOn': 'Podium'}]"), QString());
        QVERIFY(near(named(backend, "Leg").position, {0, 1.5f, 0}));
        // Nothing can stand on what it carries.
        QVERIFY(run(backend, "[{'op': 'set', 'object': 'Top', 'restOn': 'Leg'}]").contains("carried by"));
    }

    void aHiddenChildDoesNotHoldItsParentUp() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + table + ", {'op': 'set', 'object': 'Leg', 'visible': false}, {'op': 'set', 'object': 'Top', 'onFloor': true}]"), QString());
        QVERIFY(near(named(backend, "Top").position, {0, 0.05f, 0}));
    }

    void aParentIsScaledAlone() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + table + "]"), QString());
        const SceneObject leg = named(backend, "Leg");
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Top', 'scale': [3, 0.1, 2], 'move': [1, 0, 0], 'alone': true}]"), QString());
        QVERIFY(near(named(backend, "Top").scale, {3, 0.1f, 2}));
        QCOMPARE(named(backend, "Leg").position, leg.position);
        QCOMPARE(named(backend, "Leg").scale, leg.scale);
        QCOMPARE(named(backend, "Leg").parent, named(backend, "Top").id);
        // Without it, they are carried.
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Top', 'scaleBy': 2}]"), QString());
        QVERIFY(near(named(backend, "Leg").scale, leg.scale * 2));
        QVERIFY(run(backend, "[{'op': 'set', 'object': 'Top', 'move': [1, 0, 0], 'alone': true, 'frame': 5}]").contains("alone"));
    }

    void aCollectionStandsForItsObjects() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'collection', 'name': 'Blocks'}, {'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [2, 0.5, 0], 'collection': 'Blocks'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'B', 'position': [4, 1.5, 0], 'collection': 'Blocks'},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Lid', 'position': [3, 0, 0]},"
                              "{'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [3, 1, 10]},"
                              "{'op': 'set', 'object': 'Lid', 'restOn': {'collection': 'Blocks'}},"
                              "{'op': 'set', 'object': 'Eye', 'lookAt': {'collection': 'Blocks'}, 'focus': {'collection': 'Blocks'}},"
                              "{'op': 'set', 'object': {'collection': 'Blocks'}, 'color': '#ff0000'}]"), QString());
        QVERIFY(near(named(backend, "Lid").position, {3, 2.5f, 0}));
        QVERIFY(near(named(backend, "Eye").rotation, {0, 0, 0}));
        QCOMPARE(named(backend, "A").color, QColor("#ff0000"));
        QCOMPARE(named(backend, "B").color, QColor("#ff0000"));
        // One that can only be a single object says so.
        const QString refused = run(backend, "[{'op': 'set', 'object': 'A', 'parent': {'collection': 'Blocks'}}]");
        QVERIFY2(refused.contains("collection"), qPrintable(refused));
        QVERIFY(!run(backend, "[{'op': 'set', 'object': {'collection': 'Nowhere'}, 'color': '#ff0000'}]").isEmpty());
    }

    void copiesGoOnCounting() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Leaf 1'},"
                              "{'op': 'duplicate', 'object': 'Leaf 1', 'name': 'Leaf 2', 'count': 4, 'offset': [1, 0, 0]}]"), QString());
        QCOMPARE(names(backend), (QStringList{"Leaf 1", "Leaf 2", "Leaf 3", "Leaf 4", "Leaf 5"}));
        QCOMPARE(run(backend, "[{'op': 'duplicate', 'object': 'Leaf 1', 'name': 'Post_009', 'count': 2, 'offset': [0, 1, 0]},"
                              "{'op': 'duplicate', 'object': 'Leaf 1', 'name': 'Stem', 'count': 2, 'offset': [0, 2, 0]}]"), QString());
        QCOMPARE(names(backend).mid(5), (QStringList{"Post_009", "Post_010", "Stem", "Stem 2"}));
        // With no name they go on from the object's own, past those taken.
        QCOMPARE(run(backend, "[{'op': 'duplicate', 'object': 'Leaf 3', 'count': 2, 'offset': [0, 3, 0]}]"), QString());
        QCOMPARE(names(backend).mid(9), (QStringList{"Leaf 6", "Leaf 7"}));
    }

    // An open profile makes the solid it always did, and says what was closed;
    // with a thickness it is a shell, open at both ends.
    void aShadeIsClosedAloudOrOpen() {
        Backend backend;
        QJsonArray results;
        QCOMPARE(run(backend, "[{'op': 'lathe', 'name': 'Solid', 'profile': [[0.3, 0], [0.2, 0.4]]},"
                              "{'op': 'lathe', 'name': 'Shade', 'profile': [[0.3, 0], [0.2, 0.4]], 'thickness': 0.01},"
                              "{'op': 'lathe', 'name': 'Cone', 'profile': [[0.3, 0], [0, 0.4]]}]", &results), QString());
        const QString closed = results[0].toObject().value("closed").toString();
        QVERIFY2(closed.contains("height 0 (radius 0.3)") && closed.contains("height 0.4 (radius 0.2)") && closed.contains("thickness"), qPrintable(closed));
        QVERIFY(!results[1].toObject().contains("closed"));
        QVERIFY(results[2].toObject().value("closed").toString().contains("radius 0.3"));
        const Backend &made = backend;
        // Nothing of the shade is nearer the axis than its wall reaches.
        float nearest = 1;
        const PolyMesh shade = evaluatedMesh(named(made, "Shade"));
        for (const QVector3D &point : shade.vertices)
            nearest = std::min(nearest, std::hypot(point.x(), point.z()));
        QVERIFY2(nearest > 0.185f && nearest < 0.2f, qPrintable(QString::number(nearest)));
        const QString thick = run(backend, "[{'op': 'lathe', 'profile': [[0.3, 0], [0.2, 0.4]], 'thickness': 0.5}]");
        QVERIFY2(thick.contains("thick"), qPrintable(thick));
    }

    // The whole reference says a common field once; a part has all of its own.
    void theReferenceComesInParts() {
        const QString whole = opsReference();
        // What an agent reads first says what there is, and no more.
        QVERIFY2(whole.size() < 10000, qPrintable(QString::number(whole.size())));
        QVERIFY(!whole.contains("e.g."));
        QString error;
        const QString all = opsReference({"all"}, &error);
        QCOMPARE(error, QString());
        for (const char *name : {"lathe", "sculpt", "recipe", "modifier", "key"}) {
            QVERIFY2(whole.contains(QString("\n  %1 ").arg(name)), name);
            const QString one = opsReference({name}, &error);
            QVERIFY2(all.contains(one) && one.size() < 30000, name);
        }
        const QString lathe = opsReference({"lathe"}, &error);
        QCOMPARE(error, QString());
        QVERIFY(lathe.contains("e.g.") && lathe.contains("profile") && lathe.contains("thickness") && lathe.contains("color"));
        QVERIFY(!lathe.contains("restitution") && lathe.size() < all.size() / 3);
        opsReference({"lathee"}, &error);
        QVERIFY2(error.contains("lathee"), qPrintable(error));
    }
};

QTEST_GUILESS_MAIN(PlacingTests)
#include "placing_tests.moc"
