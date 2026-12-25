// What touches, rests on and overlaps what, for shapes that are hollow or
// bent: their hulls are full where they are open, so these are measured on
// their triangles.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "describe.h"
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

QJsonObject named(const QJsonObject &description, const QString &name) {
    for (const QJsonValue &value : description.value("objects").toArray())
        if (value.toObject().value("name").toString() == name)
            return value.toObject();
    return {};
}

QStringList names(const QJsonValue &refs) {
    QStringList list;
    for (const QJsonValue &value : refs.toArray())
        list << value.toObject().value("name").toString();
    return list;
}

QStringList pairs(const QJsonObject &description, const char *kind) {
    QStringList list;
    for (const QJsonValue &value : description.value("relations").toObject().value(QLatin1String(kind)).toArray())
        list << value.toObject().value("a").toObject().value("name").toString() + "+" + value.toObject().value("b").toObject().value("name").toString();
    return list;
}

double depth(const QJsonObject &description) {
    const QJsonArray overlaps = description.value("relations").toObject().value("overlaps").toArray();
    return overlaps.isEmpty() ? 0 : overlaps[0].toObject().value("depth").toDouble();
}

QStringList codes(const QJsonObject &description) {
    QStringList list;
    for (const QJsonValue &value : description.value("warnings").toArray())
        list << value.toObject().value("code").toString();
    return list;
}

// A floor and a back wall in one piece, 4 wide, 0.1 thick: an L from the side.
const char backdrop[] = "{'op': 'extrude', 'name': 'Backdrop', 'outline': [[0, 0], [4, 0], [4, 0.1], [0.1, 0.1], [0.1, 3], [0, 3]], 'depth': 4}";
// A bowl with a wall 0.05 thick, open at the top, its inner floor at 0.05.
const char bowl[] = "{'op': 'lathe', 'name': 'Bowl', 'profile': [[0, 0], [1, 0], [1, 0.8], [0.95, 0.8], [0.95, 0.05], [0, 0.05]]}";
} // namespace

class ContactTests : public QObject {
    Q_OBJECT

private slots:
    void aCubeStandsOnABackdropsFloor() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + backdrop + "]"), QString());
        const QJsonObject bounds = named(described(backend), "Backdrop").value("bounds").toObject();
        const QJsonArray low = bounds.value("min").toArray(), middle = bounds.value("center").toArray();
        const QByteArray at = QByteArray::number(middle[0].toDouble()) + ", " + QByteArray::number(low[1].toDouble() + 0.6) + ", "
            + QByteArray::number(middle[2].toDouble());
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [" + at + "]}]"), QString());
        const QJsonObject d = described(backend);
        QCOMPARE(names(named(d, "Box").value("restsOn")), QStringList{"Backdrop"});
        QCOMPARE(pairs(d, "overlaps"), QStringList());
        QCOMPARE(pairs(d, "touching"), QStringList{"Backdrop+Box"});
        // Sunk into that floor, it is as deep as it is sunk.
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Box', 'move': [0, -0.03, 0]}]"), QString());
        QCOMPARE(pairs(described(backend), "overlaps"), QStringList{"Backdrop+Box"});
        QVERIFY2(std::abs(depth(described(backend)) - 0.03) < 0.002, qPrintable(QString::number(depth(described(backend)))));
        // And above it, it floats by the gap.
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Box', 'move': [0, 0.23, 0]}]"), QString());
        const QJsonObject below = named(described(backend), "Box").value("below").toObject();
        QVERIFY2(std::abs(below.value("gap").toDouble() - 0.2) < 0.002, qPrintable(QString::number(below.value("gap").toDouble())));
    }

    void whatIsInABowlRestsOnItsInnerFloor() {
        Backend backend;
        QCOMPARE(run(backend, QByteArray("[") + bowl + ", {'op': 'set', 'object': 'Bowl', 'onFloor': true},"
                              "{'op': 'add', 'kind': 'cylinder', 'name': 'Vase', 'scale': [0.4, 1.5, 0.4], 'position': [0.2, 0.8, 0]}]"), QString());
        QJsonObject d = described(backend);
        QCOMPARE(names(named(d, "Vase").value("restsOn")), QStringList{"Bowl"});
        QCOMPARE(pairs(d, "overlaps"), QStringList());
        // Through the wall it does overlap, by less than the wall is thick
        // or by what it takes to come clear of it.
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Vase', 'position': [0.97, 0.8, 0]}]"), QString());
        QCOMPARE(pairs(described(backend), "overlaps"), QStringList{"Bowl+Vase"});
        QVERIFY2(depth(described(backend)) < 0.3, qPrintable(QString::number(depth(described(backend)))));
    }

    void aRingRoundAPostDoesNotTouchIt() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'torus', 'name': 'Ring', 'position': [0, 1, 0]},"
                              "{'op': 'add', 'kind': 'cylinder', 'name': 'Post', 'scale': [0.1, 2, 0.1], 'position': [0, 1, 0]}]"), QString());
        const QJsonObject d = described(backend);
        QCOMPARE(pairs(d, "overlaps"), QStringList());
        QCOMPARE(pairs(d, "touching"), QStringList());
    }

    void aBallInsideASolidOneOverlaps() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'torus', 'name': 'Ring', 'scale': [4, 4, 4]},"
                              "{'op': 'add', 'kind': 'sphere', 'name': 'Bead', 'scale': [0.1, 0.1, 0.1]}]"), QString());
        // In the middle of the ring's own tube: no surface meets another.
        const QJsonArray size = named(described(backend), "Ring").value("bounds").toObject().value("size").toArray();
        const double tube = size[1].toDouble() / 2, across = size[0].toDouble() / 2 - tube;
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Bead', 'position': [" + QByteArray::number(across) + ", 0, 0]}]"), QString());
        const QJsonObject d = described(backend);
        QCOMPARE(pairs(d, "overlaps"), QStringList{"Ring+Bead"});
        QVERIFY2(depth(d) >= tube * 0.8, qPrintable(QString::number(depth(d))));
    }

    // A camera in a room it is meant to be in, and one in a wall.
    void theCameraIsInsideOnlyWhatIsSolidRoundIt() {
        Backend backend;
        const QByteArray room = "{'op': 'lathe', 'name': 'Room', 'segments': 4, 'profile': [[0, 0], [3, 0], [3, 3], [0, 3], [0, 2.8], [2.8, 2.8], [2.8, 0.2], [0, 0.2]]}";
        QCOMPARE(run(backend, "[" + room + ", {'op': 'set', 'object': 'Room', 'onFloor': true},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Thing', 'position': [0, 0.7, -1]},"
                              "{'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 1.5, 1.4], 'lookAt': 'Thing'}]"), QString());
        QVERIFY2(!codes(described(backend)).contains("camera-inside"), qPrintable(codes(described(backend)).join(", ")));
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Eye', 'position': [0.1, 0.7, -1]}]"), QString());
        QVERIFY2(codes(described(backend)).contains("camera-inside"), qPrintable(codes(described(backend)).join(", ")));
    }

    // A room closed all round, with a table in the middle of it.
    void whatIsInAHollowIsNotInTheSolid() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'lathe', 'name': 'Room', 'profile': [[0, 0], [3, 0], [3, 3], [0, 3], [0, 2.8], [2.8, 2.8], [2.8, 0.2], [0, 0.2]]},"
                              "{'op': 'set', 'object': 'Room', 'onFloor': true},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.7, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Bird', 'scale': 0.2, 'position': [1, 2, 0]}]"), QString());
        const QJsonObject d = described(backend);
        QCOMPARE(pairs(d, "overlaps"), QStringList());
        QCOMPARE(names(named(d, "Table").value("restsOn")), QStringList{"Room"});
        QCOMPARE(pairs(d, "touching"), QStringList{"Room+Table"});
    }

    // A hollow solid stands where it stands, not on what lies in its hollow,
    // though that touches the hollow's wall.
    void aHollowSolidDoesNotRestOnWhatIsInIt() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'scale': 2, 'position': [0, 1, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Cut', 'position': [0, 1, 0]},"
                              "{'op': 'boolean', 'object': 'A', 'with': ['Cut']},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'S', 'scale': 0.3, 'position': [0, 0.65, 0]}]"), QString());
        QJsonObject d = described(backend);
        QCOMPARE(names(named(d, "S").value("restsOn")), QStringList{"A"});
        QCOMPARE(names(named(d, "A").value("restsOn")), QStringList());
        QCOMPARE(named(d, "A").value("onFloor").toBool(), true);
        // As tall as the hollow, it touches the ceiling too, which still
        // doesn't stand on it.
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'S', 'scale': [0.3, 1, 0.3], 'position': [0, 1, 0]}]"), QString());
        d = described(backend);
        QCOMPARE(names(named(d, "S").value("restsOn")), QStringList{"A"});
        QCOMPARE(names(named(d, "A").value("restsOn")), QStringList());
    }

    // What lies flush on a leaning board is carried by it, though the board's
    // highest point is over the box's lowest.
    void whatLiesOnASlopeRestsOnIt() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Board', 'scale': [2, 0.1, 1], 'position': [0, 1, 0], 'rotation': [0, 0, 10]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 0.4, 'rotation': [0, 0, 10], 'position': [-0.0434, 1.2462, 0]}]"), QString());
        QJsonObject d = described(backend);
        QCOMPARE(pairs(d, "touching"), QStringList{"Board+Box"});
        QCOMPARE(names(named(d, "Box").value("restsOn")), QStringList{"Board"});
        QCOMPARE(names(named(d, "Board").value("restsOn")), QStringList());
        QCOMPARE(named(d, "Box").value("below").toObject().value("gap").toDouble(), 0.0);
        QVERIFY2(!describeText(d).contains("floats 1.015"), qPrintable(describeText(d)));
        // Higher up, it would fall to the board and not to the floor.
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Box', 'move': [0, 0.1, 0]}]"), QString());
        QJsonObject below = named(described(backend), "Box").value("below").toObject();
        QCOMPARE(below.value("object").toObject().value("name").toString(), QString("Board"));
        QVERIFY2(std::abs(below.value("gap").toDouble() - 0.1) < 0.003, qPrintable(QString::number(below.value("gap").toDouble())));
        // And lower, it is sunk into the board by as much.
        QCOMPARE(run(backend, "[{'op': 'set', 'object': 'Box', 'move': [0, -0.13, 0]}]"), QString());
        below = named(described(backend), "Box").value("below").toObject();
        QCOMPARE(below.value("object").toObject().value("name").toString(), QString("Board"));
        QVERIFY2(std::abs(below.value("gap").toDouble() + 0.03) < 0.003, qPrintable(QString::number(below.value("gap").toDouble())));
    }

    // A ball touches a ramp of 45 degrees beside its lowest point.
    void aBallRestsOnARamp() {
        Backend backend;
        const double up = 2 + 0.55 * std::sqrt(0.5), aside = -0.55 * std::sqrt(0.5);
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Ramp', 'scale': [4, 0.1, 2], 'position': [0, 2, 0], 'rotation': [0, 0, 45]},"
                              "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [" + QByteArray::number(aside) + ", " + QByteArray::number(up) + ", 0]}]"), QString());
        QCOMPARE(names(named(described(backend), "Ball").value("restsOn")), QStringList{"Ramp"});
    }

    // What leans on a wall, hangs on it or stands beside another isn't carried.
    void anUprightSideCarriesNothing() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'scale': [4, 4, 0.2], 'position': [0, 2, 0]},"
                              "{'op': 'add', 'kind': 'cube', 'name': 'Picture', 'scale': [1, 1, 0.05], 'position': [0, 2, 0.125]}]"), QString());
        const QJsonObject d = described(backend);
        QCOMPARE(pairs(d, "touching"), QStringList{"Wall+Picture"});
        QCOMPARE(names(named(d, "Picture").value("restsOn")), QStringList());
        const QJsonObject below = named(d, "Picture").value("below").toObject();
        QCOMPARE(below.value("floor").toBool(), true);
        QVERIFY(std::abs(below.value("gap").toDouble() - 1.5) < 0.001);
        // It says what holds it instead.
        const QString text = describeText(d);
        QVERIFY2(text.contains("floats 1.5 above the floor, touching Wall [0]"), qPrintable(text));
    }

    // A plate that a peg goes through isn't over the peg.
    void aPlateDoesNotFloatOverThePegThroughIt() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Plate', 'scale': [2, 0.2, 2], 'position': [0, 1, 0]},"
                              "{'op': 'add', 'kind': 'cylinder', 'name': 'Cut', 'scale': [0.5, 1, 0.5], 'position': [0, 1, 0]},"
                              "{'op': 'boolean', 'object': 'Plate', 'with': ['Cut']},"
                              "{'op': 'add', 'kind': 'cylinder', 'name': 'Peg', 'scale': [0.5, 1, 0.5], 'position': [0, 1, 0]}]"), QString());
        const QJsonObject below = named(described(backend), "Plate").value("below").toObject();
        QCOMPARE(below.value("floor").toBool(), true);
        QVERIFY2(std::abs(below.value("gap").toDouble() - 0.9) < 0.002, qPrintable(QString::number(below.value("gap").toDouble())));
    }

    // One of a million and a half triangles is measured by its hull, and the
    // description says so.
    void theMethodIsSaid() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'B', 'position': [1, 0, 0]}]"), QString());
        const QString method = described(backend).value("relations").toObject().value("method").toString();
        QVERIFY2(method.contains("triangles"), qPrintable(method));
    }
};

QTEST_GUILESS_MAIN(ContactTests)
#include "contact_tests.moc"
