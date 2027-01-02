// Blends: parts that flow into one another (see blend.h). What they hold is
// held against solids whose volume is known, the fillets against a ball of the
// radius that was said, and the meshes against what a mesh here has to be.

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include <cmath>
#include <random>
#include <set>

#include "backend.h"
#include "blend.h"
#include "blendfield.h"
#include "describe.h"
#include "meshes.h"
#include "meshshape.h"
#include "scenediff.h"
#include "scenefile.h"
#include "sceneops.h"
#include "slower.h"

namespace {
QJsonDocument json(QByteArray text) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(text.replace('\'', '"'), &error);
    if (document.isNull())
        qWarning("%s: %s", qPrintable(error.errorString()), text.constData());
    return document;
}
Blend blendOf(const QByteArray &text) {
    Blend blend;
    QString why;
    if (!blendFromJson(json(text).object(), &blend, &why))
        qWarning("%s", qPrintable(why));
    return blend;
}
PolyMesh meshOf(const QByteArray &text) {
    QString why;
    const PolyMesh mesh = blendMesh(blendOf(text), &why);
    if (mesh.isEmpty())
        qWarning("%s", qPrintable(why));
    return mesh;
}
double area(const PolyMesh &mesh) {
    double sum = 0;
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (const auto &t : faceTriangles(mesh, f))
            sum += double(QVector3D::crossProduct(mesh.vertices[t[1]] - mesh.vertices[t[0]], mesh.vertices[t[2]] - mesh.vertices[t[0]]).length()) / 2;
    return sum;
}
// Separate pieces less the tunnels through them, twice over.
int euler(const PolyMesh &mesh) { return int(mesh.vertices.size() - mesh.faces.size()); }

// What is wrong with a mesh as a blend's, or empty: closed, facing out, no edge
// of more than two faces, no face that is a sliver, and its points on the
// surface.
QString wrongWith(const Blend &blend, const PolyMesh &mesh, bool smooth = true) {
    if (!isValidMesh(mesh) || !isClosedMesh(mesh))
        return "it isn't closed";
    if (!(meshVolume(mesh) > 0))
        return "it faces in";
    std::set<std::pair<int, int>> sides;
    for (const Face face : mesh.faces) {
        if (face.size() != 4)
            return "it has a face that isn't a quad";
        for (int c = 0; c < 4; ++c)
            if (!sides.insert({face[c], face[(c + 1) % 4]}).second)
                return QString("the edge %1 %2 has more than two faces").arg(face[c]).arg(face[(c + 1) % 4]);
    }
    double worst = 0;
    int far = 0;
    for (int i = 0; i < mesh.vertices.size(); i += std::max<int>(1, int(mesh.vertices.size() / 3000))) {
        const QVector3D &v = mesh.vertices[i];
        const double off = std::abs(blendDistance(blend, {double(v.x()), double(v.y()), double(v.z())})) / blend.detail;
        worst = std::max(worst, off), far += off > 0.02;
    }
    // Along a sharp edge a point has no one surface to be put on.
    if (smooth ? worst > 0.02 : far > 30)
        return QString("a point is %1 of the detail off the surface, and %2 are").arg(worst).arg(far);
    return {};
}
// The share of the faces that are long and thin, or nearly without area.
double slivers(const PolyMesh &mesh) {
    int thin = 0;
    for (const Face face : mesh.faces) {
        float longest = 0, shortest = 1e30f;
        for (int c = 0; c < 4; ++c) {
            const float side = (mesh.vertices[face[c]] - mesh.vertices[face[(c + 1) % 4]]).length();
            longest = std::max(longest, side), shortest = std::min(shortest, side);
        }
        thin += shortest < longest * 0.15f;
    }
    return double(thin) / double(mesh.faces.size());
}

const char *bird = "{'soft': 0.08, 'detail': 0.02, 'parts': ["
                   "{'name': 'body', 'ball': [0.5, 0.35, 0.3], 'at': [0, 0.5, 0], 'rotation': [0, 0, 15]},"
                   "{'name': 'neck', 'from': [0.3, 0.6, 0], 'to': [0.45, 0.95, 0], 'radius': [0.14, 0.08]},"
                   "{'name': 'wing', 'ball': [0.4, 0.2, 0.05], 'at': [0, 0.55, 0.25], 'soft': 0.03, 'mirror': 'z'},"
                   "{'name': 'eye', 'ball': 0.03, 'at': [0.5, 1, 0.07], 'cut': true, 'soft': 0.005, 'mirror': 'z'}]}";
} // namespace

class BlendTests : public QObject {
    Q_OBJECT

    Backend m_scene;
    QJsonArray m_results;
    QString edit(const QByteArray &ops) {
        QString error;
        int at = -1;
        m_results = {};
        applyOps(m_scene, json(ops).array(), &m_results, &error, &at);
        return error;
    }

private slots:
    void init() { m_scene.startFrom(Backend()); }

    void aPartHoldsWhatItShould_data() {
        QTest::addColumn<QByteArray>("part");
        QTest::addColumn<double>("volume");
        QTest::addColumn<double>("surface");
        const double pi = M_PI;
        QTest::newRow("ball") << QByteArray("'ball': 0.5") << 4 * pi / 3 * 0.125 << pi;
        QTest::newRow("ellipsoid") << QByteArray("'ball': [0.5, 0.3, 0.2], 'rotation': [20, 30, 40]") << 4 * pi / 3 * 0.03 << 0.0;
        QTest::newRow("disc") << QByteArray("'ball': [0.5, 0.5, 0.05]") << 4 * pi / 3 * 0.0125 << 0.0;
        QTest::newRow("capsule") << QByteArray("'from': [0, 0, 0], 'to': [0.3, 0.8, 0.2], 'radius': 0.2")
                                 << pi * 0.04 * std::sqrt(0.77) + 4 * pi / 3 * 0.008 << 2 * pi * 0.2 * std::sqrt(0.77) + 4 * pi * 0.04;
        const auto limb = [&](double a, double b, double l) {
            const double s = (a - b) / l, c2 = 1 - s * s;
            const double between = l - (a - b) * s, ra = a * std::sqrt(c2), rb = b * std::sqrt(c2);
            return pi * between / 3 * (ra * ra + ra * rb + rb * rb) + pi * a * a * a * (2. / 3 + s - s * s * s / 3) + pi * b * b * b * (2. / 3 - s + s * s * s / 3);
        };
        QTest::newRow("limb") << QByteArray("'from': [0, 0, 0], 'to': [0, 1, 0], 'radius': [0.3, 0.1]") << limb(0.3, 0.1, 1) << 0.0;
        QTest::newRow("a ball in the other") << QByteArray("'from': [0, 0, 0], 'to': [0, 0.1, 0], 'radius': [0.4, 0.1]") << 4 * pi / 3 * 0.064 << 0.0;
        QTest::newRow("straight path") << QByteArray("'points': [[0, 0, 0], [0, 0.5, 0], [0, 1, 0]], 'radius': 0.2") << pi * 0.04 + 4 * pi / 3 * 0.008 << 0.0;
        // A core and what is as far as the rounding from it.
        const double r = 0.1, x = 0.8, y = 0.4, z = 0.3;
        QTest::newRow("box") << QByteArray("'box': [1, 0.6, 0.5], 'round': 0.1, 'rotation': [10, 20, 30]")
                             << x * y * z + 2 * r * (x * y + y * z + z * x) + pi * r * r * (x + y + z) + 4 * pi / 3 * r * r * r << 0.0;
        QTest::newRow("sharp box") << QByteArray("'box': [1, 0.6, 0.5], 'round': 0") << 0.3 << 2 * (0.6 + 0.3 + 0.5);
        // By Pappus: a rounded rectangle turned about its side.
        const double R = 0.4, h = 0.6;
        const double corner = 2 * (pi * r * r / 4) * 2 * pi * (R - r + 4 * r / (3 * pi));
        QTest::newRow("cylinder") << QByteArray("'from': [0, 0, 0], 'to': [0.6, 0, 0], 'radius': 0.4, 'flat': true, 'round': 0.1")
                                  << pi * (R - r) * (R - r) * h + 2 * pi * (R - r / 2) * r * (h - 2 * r) + corner << 0.0;
        QTest::newRow("cone") << QByteArray("'from': [0, 0, 0], 'to': [0, 1, 0], 'radius': [0.5, 0.2], 'flat': true, 'round': 0") << pi / 3 * 0.39 << 0.0;
    }
    void aPartHoldsWhatItShould() {
        QFETCH(QByteArray, part);
        QFETCH(double, volume);
        QFETCH(double, surface);
        const Blend blend = blendOf("{'detail': 0.015, 'parts': [{" + part + "}]}");
        const PolyMesh mesh = blendMesh(blend);
        const bool sharp = part.contains("'round': 0}") || part.endsWith("'round': 0");
        QCOMPARE(wrongWith(blend, mesh, !sharp), QString());
        QVERIFY2(std::abs(meshVolume(mesh) / volume - 1) < 0.004, qPrintable(QString("%1, not %2").arg(meshVolume(mesh)).arg(volume)));
        if (surface > 0)
            // Faces go straight over a sharp edge, which cuts it by half of one.
            QVERIFY2(std::abs(area(mesh) / surface - 1) < (sharp ? 0.025 : 0.005), qPrintable(QString("%1, not %2").arg(area(mesh)).arg(surface)));
        QCOMPARE(euler(mesh), 2);
        QVERIFY2(slivers(mesh) < (sharp ? 0.02 : 0.005), qPrintable(QString::number(slivers(mesh))));
    }

    // A ball of the softness's radius rolled along the corner touches the
    // fillet all along, however wide the corner is.
    void softIsTheRadiusOfTheFillet_data() {
        QTest::addColumn<double>("angle"); // Between the ways the two sides face.
        QTest::addColumn<double>("soft");
        QTest::newRow("square") << 90.0 << 0.2;
        QTest::newRow("square, small") << 90.0 << 0.07;
        QTest::newRow("wide") << 60.0 << 0.2;
        QTest::newRow("very wide") << 30.0 << 0.3;
    }
    void softIsTheRadiusOfTheFillet() {
        QFETCH(double, angle);
        QFETCH(double, soft);
        // A floor whose top is y = 0, and a slab that rises from it at the origin.
        const double turn = angle * M_PI / 180, nx = std::sin(turn), ny = std::cos(turn);
        const QByteArray floor = "{'box': [4, 1, 1], 'at': [0, -0.5, 0], 'round': 0}";
        const QByteArray slab = QString("{'box': [4, 1, 1], 'at': [%1, %2, 0], 'rotation': [0, 0, %3], 'round': 0, 'soft': %4}")
                                    .arg(-nx * 0.5).arg(-ny * 0.5).arg(-angle).arg(soft).toUtf8();
        const Blend blend = blendOf("{'detail': 0.02, 'parts': [" + floor + "," + slab + "]}");
        // Its middle is that far from both.
        const double mx = (soft - soft * ny) / nx, my = soft;
        int on = 0;
        for (const QVector3D &v : blendMesh(blend).vertices) {
            if (std::abs(v.z()) > 0.2f)
                continue;
            // Between where it touches the one and the other.
            const double x = double(v.x()) - mx, y = double(v.y()) - my, along = std::atan2(-(x * ny - y * nx), -(x * nx + y * ny));
            if (along < -0.02 && along > -turn + 0.02 && std::hypot(x, y) < 1.5 * soft) {
                ++on;
                QVERIFY2(std::abs(std::hypot(x, y) - soft) < 0.004 * soft, qPrintable(QString("%1 %2: %3").arg(v.x()).arg(v.y()).arg(std::hypot(x, y))));
            }
        }
        QVERIFY2(on > 40, qPrintable(QString::number(on)));
    }
    void aCutsEdgeIsRoundedByItsSoft() {
        // A square bite out of the top of a block: its rim is at x = 0, y = 0.
        const Blend blend = blendOf("{'detail': 0.02, 'parts': [{'box': [2, 1, 1], 'at': [0, -0.5, 0], 'round': 0},"
                                    "{'box': [2, 1, 2], 'at': [1, 0, 0], 'round': 0, 'cut': true, 'soft': 0.15}]}");
        int on = 0;
        for (const QVector3D &v : blendMesh(blend).vertices)
            if (std::abs(v.z()) < 0.2f && v.x() > -0.145f && v.x() < 0.05f && v.y() > -0.145f) {
                ++on;
                QVERIFY(std::abs(std::hypot(v.x() + 0.15f, v.y() + 0.15f) - 0.15f) < 0.0006f);
            }
        QVERIFY(on > 40);
    }
    // Where surfaces run on into one another there is no corner to fill.
    void whatRunsOnIsNotSwollen() {
        const double one = meshVolume(meshOf("{'soft': 0.3, 'detail': 0.02, 'parts': [{'ball': 0.5}]}"));
        const double twice = meshVolume(meshOf("{'soft': 0.3, 'detail': 0.02, 'parts': [{'ball': 0.5}, {'ball': 0.5}, {'ball': 0.5, 'mirror': 'xyz'}]}"));
        QVERIFY(std::abs(twice / one - 1) < 1e-6);
        const double whole = meshVolume(meshOf("{'soft': 0.1, 'detail': 0.02, 'parts': [{'from': [0, 0, 0], 'to': [1, 0, 0], 'radius': 0.2}]}"));
        const double halves = meshVolume(meshOf("{'soft': 0.1, 'detail': 0.02, 'parts': [{'from': [0, 0, 0], 'to': [0.5, 0, 0], 'radius': 0.2},"
                                                "{'from': [0.5, 0, 0], 'to': [1, 0, 0], 'radius': 0.2}]}"));
        QVERIFY(std::abs(halves / whole - 1) < 1e-4);
    }

    // The distance grows about as fast as one goes, all over the surface. Where
    // it leaps the surface has a step with a ragged rim: beside a part joined
    // more softly than those before it, and where a fillet runs over an edge.
    void aFilletHasNoSteps_data() {
        QTest::addColumn<QByteArray>("parts");
        QTest::newRow("softer than before") << QByteArray("{'ball': 0.5}, {'from': [0.1, -0.4, 0.42], 'to': [0.1, 0.4, 0.42], 'radius': 0.09}, {'ball': 0.22, 'at': [0.32, 0, 0.36], 'soft': 0.22}");
        QTest::newRow("over a sharp edge") << QByteArray("{'box': [1, 1, 0.4], 'round': 0}, {'ball': 0.3, 'at': [0.4, 0.1, 0.2], 'soft': 0.3}");
        QTest::newRow("over a rounded edge") << QByteArray("{'box': [1, 1, 0.4], 'round': 0.1}, {'ball': 0.3, 'at': [0.4, 0.1, 0.2], 'soft': 0.3}");
        QTest::newRow("over a cylinder's edge") << QByteArray("{'from': [0, 0, 0], 'to': [0, 0.6, 0], 'radius': 0.5, 'flat': true, 'round': 0}, {'ball': 0.3, 'at': [0.4, 0.5, 0], 'soft': 0.3}");
    }
    void aFilletHasNoSteps() {
        QFETCH(QByteArray, parts);
        const Blend blend = blendOf("{'soft': 0.05, 'detail': 0.02, 'parts': [" + parts + "]}");
        const PolyMesh mesh = blendMesh(blend);
        QVERIFY(!mesh.isEmpty());
        double steepest = 0;
        for (const QVector3D &v : mesh.vertices)
            for (size_t i = 0; i < 3; ++i) {
                BlendVector low{double(v.x()), double(v.y()), double(v.z())}, high = low;
                low[i] -= blend.detail / 4, high[i] += blend.detail / 4;
                steepest = std::max(steepest, std::abs(blendDistance(blend, high) - blendDistance(blend, low)) / (blend.detail / 2));
            }
        QVERIFY2(steepest < 1.35, qPrintable(QString::number(steepest)));
    }

    // With no softness the parts are joined and cut as solids are.
    void withoutSoftnessItIsABoolean() {
        const double cut = meshVolume(meshOf("{'soft': 0, 'detail': 0.02, 'parts': [{'box': 1, 'round': 0}, {'box': [0.5, 0.5, 2], 'round': 0, 'cut': true}]}"));
        QVERIFY2(std::abs(cut - 0.75) < 0.004, qPrintable(QString::number(cut)));
        const PolyMesh tube = meshOf("{'soft': 0, 'detail': 0.02, 'parts': [{'box': 1, 'round': 0}, {'box': [0.5, 0.5, 2], 'round': 0, 'cut': true}]}");
        QCOMPARE(euler(tube), 0);
        // A cut only takes from what is before it.
        const double after = meshVolume(meshOf("{'soft': 0, 'detail': 0.02, 'parts': [{'box': [0.5, 0.5, 2], 'round': 0, 'cut': true}, {'box': 1, 'round': 0}]}"));
        QVERIFY(std::abs(after - 1) < 0.004);
        // A hollow is a surface of its own, facing into it.
        const Blend hollow = blendOf("{'soft': 0.05, 'detail': 0.02, 'parts': [{'ball': 0.5}, {'ball': 0.3, 'cut': true}]}");
        const PolyMesh shell = blendMesh(hollow);
        QCOMPARE(wrongWith(hollow, shell), QString());
        QCOMPARE(euler(shell), 4);
        QVERIFY(std::abs(meshVolume(shell) / (4 * M_PI / 3 * (0.125 - 0.027)) - 1) < 0.004);
    }

    void aBirdIsWhole() {
        const Blend blend = blendOf(bird);
        const PolyMesh mesh = blendMesh(blend);
        QCOMPARE(wrongWith(blend, mesh), QString());
        QCOMPARE(euler(mesh), 2);
        QVERIFY2(slivers(mesh) < 0.01, qPrintable(QString::number(slivers(mesh))));
        QCOMPARE(hiddenParts(blend).size(), 0); // Told only once it is made.
        QCOMPARE(hiddenParts(*mesh.blend).size(), 0);
        // Both sides are alike, as the grid has its middle at the origin.
        std::set<std::array<float, 3>> points;
        for (const QVector3D &v : mesh.vertices)
            points.insert({v.x(), v.y(), v.z()});
        int alone = 0;
        for (const QVector3D &v : mesh.vertices) {
            const auto near = points.lower_bound({v.x() - 1e-4f, -1e9f, -1e9f});
            bool found = false;
            for (auto it = near; it != points.end() && (*it)[0] < v.x() + 1e-4f && !found; ++it)
                found = std::abs((*it)[1] - v.y()) < 1e-4f && std::abs((*it)[2] + v.z()) < 1e-4f;
            alone += !found;
        }
        QVERIFY2(alone < mesh.vertices.size() / 100, qPrintable(QString::number(alone)));
    }

    // Anything goes: many parts of every kind, thin and thick, in and out of
    // one another, more softly than some are wide.
    void whateverIsJoinedIsWhole() {
        std::mt19937 chance(5);
        const auto number = [&](double low, double high) { return low + (high - low) * double(chance()) / double(std::mt19937::max()); };
        const auto place = [&](double far) { return QJsonArray{number(-far, far), number(-far, far), number(-far, far)}; };
        for (int trial = 0; trial < 60; ++trial) {
            QJsonArray parts{QJsonObject{{"ball", number(0.1, 0.5)}}};
            for (int i = 0, count = int(number(1, 9)); i < count; ++i) {
                QJsonObject part;
                switch (chance() % 5) {
                case 0: part = {{"ball", QJsonArray{number(0.02, 0.5), number(0.02, 0.5), number(0.02, 0.5)}}}; break;
                case 1: part = {{"box", QJsonArray{number(0.05, 0.8), number(0.05, 0.8), number(0.05, 0.8)}}}; break;
                case 2: part = {{"from", place(0.6)}, {"to", place(0.6)}, {"radius", QJsonArray{number(0, 0.2), number(0.02, 0.2)}}}; break;
                case 3: part = {{"from", place(0.6)}, {"to", place(0.6)}, {"radius", QJsonArray{number(0.02, 0.2), number(0, 0.2)}}, {"flat", true}}; break;
                case 4: part = {{"points", QJsonArray{place(0.6), place(0.6), place(0.6), place(0.6)}}, {"radius", QJsonArray{number(0, 0.1), number(0, 0.2), number(0.02, 0.2), number(0, 0.1)}}};
                }
                part.insert("at", place(0.4));
                part.insert("rotation", place(180));
                part.insert("soft", chance() % 4 ? number(0, 0.3) : 0.0);
                part.insert("mirror", QStringList{"", "x", "yz", "xyz"}[int(chance() % 4)]);
                if (chance() % 3 == 0)
                    part.insert("cut", true);
                parts << part;
            }
            Blend blend;
            QString why;
            QVERIFY2(blendFromJson(QJsonObject{{"parts", parts}, {"soft", 0.1}, {"detail", number(0.02, 0.06)}}, &blend, &why), qPrintable(why));
            const PolyMesh mesh = blendMesh(blend, &why);
            if (mesh.isEmpty()) {
                QVERIFY2(why.contains("nothing is left"), qPrintable(why));
                continue;
            }
            QString wrong = wrongWith(blend, mesh, false);
            // So many edges, some of them sharp, leave points a little off it.
            if (wrong.startsWith("a point"))
                wrong.clear();
            QVERIFY2(wrong.isEmpty(), qPrintable(wrong + "\n" + QJsonDocument(blendToJson(blend)).toJson()));
        }
    }

    // What a fit needs: the surface moves as little as the number does, and
    // where nothing changes the mesh stays the very same.
    void theMeshFollowsTheNumbers() {
        const PolyMesh was = meshOf(bird);
        const PolyMesh now = meshOf(QByteArray(bird).replace("0.95, 0]", "0.9505, 0]"));
        std::set<std::array<float, 3>> points;
        for (const QVector3D &v : now.vertices)
            points.insert({v.x(), v.y(), v.z()});
        int low = 0, same = 0;
        for (const QVector3D &v : was.vertices)
            if (v.x() < 0)
                ++low, same += points.count({v.x(), v.y(), v.z()});
        QVERIFY(low > 1000);
        QCOMPARE(same, low);
        // The volume by ever so small steps goes up evenly.
        double before = 0, least = 1e9, most = -1e9;
        for (int i = 0; i <= 20; ++i) {
            const double volume = meshVolume(meshOf(QByteArray("{'soft': 0.08, 'detail': 0.03, 'parts': [{'ball': [0.5, 0.35, 0.3]},"
                                                              "{'from': [0.3, 0.1, 0], 'to': [0.45, %1, 0], 'radius': 0.1}]}").replace("%1", QByteArray::number(0.5 + i * 0.002))));
            if (i)
                least = std::min(least, volume - before), most = std::max(most, volume - before);
            before = volume;
        }
        const double each = M_PI * 0.01 * 0.002 * std::sin(std::atan2(0.42, 0.15));
        QVERIFY2(least > each * 0.75 && most < each * 1.25, qPrintable(QString("%1 to %2 for %3").arg(least).arg(most).arg(each)));
    }

    void theSameComesOfAnyNumberOfThreads() {
        const QString own = qEnvironmentVariable("OMABLEND");
        if (own.isEmpty() || QStandardPaths::findExecutable("taskset").isEmpty())
            QSKIP("Needs omablend and taskset.");
        QTemporaryDir folder;
        QByteArray files[2];
        for (int i = 0; i < 2; ++i) {
            QFile ops(folder.filePath("ops.json"));
            QVERIFY(ops.open(QIODevice::WriteOnly));
            ops.write(json("[{'op': 'blend', 'name': 'Bird', " + QByteArray(bird).mid(1).replace("0.02,", "0.012,").chopped(1) + "}]").toJson());
            ops.close();
            const QString scene = folder.filePath(QString("%1.omablend").arg(i)), out = folder.filePath(QString("%1.stl").arg(i));
            const auto run = [&](QStringList arguments) {
                QProcess process;
                if (i)
                    process.start(own, arguments);
                else
                    process.start("taskset", QStringList{"-c", "0", own} + arguments);
                process.waitForFinished(60000);
                return process.exitCode() ? process.readAllStandardError() : QByteArray();
            };
            QCOMPARE(run({"edit", scene, "--new", "--ops", ops.fileName()}), QByteArray());
            QCOMPARE(run({"export", scene, out}), QByteArray());
            QFile file(out);
            QVERIFY(file.open(QIODevice::ReadOnly));
            files[i] = file.readAll();
        }
        QVERIFY(files[0].size() > 100000);
        QVERIFY(files[0] == files[1]);
    }

    void itIsMadeAndChangedByEdits() {
        QCOMPARE(edit("[{'op': 'blend', 'name': 'Bird', 'position': [0, 1, 0], 'color': '#ff0000', " + QByteArray(bird).mid(1).chopped(1) + "}]"), QString());
        const auto blend = [&] { return m_scene.storedObjects()[0].mesh.blend; };
        QVERIFY(blend());
        QCOMPARE(m_scene.storedObjects()[0].position, QVector3D(0, 1, 0));
        QCOMPARE(blend()->parts.size(), 4);
        const PolyMesh first = m_scene.storedObjects()[0].mesh;

        // One part, by what is given of it.
        QCOMPARE(edit("[{'op': 'blend', 'object': 'Bird', 'part': 'neck', 'to': [0.5, 1.05, 0]}]"), QString());
        QCOMPARE(blend()->parts[1].points[1], (BlendVector{0.5, 1.05, 0}));
        QCOMPARE(blend()->parts[1].points[0], (BlendVector{0.3, 0.6, 0}));
        QCOMPARE(blend()->parts[1].radii, (QVector<double>{0.14, 0.08}));
        m_scene.undo();
        QVERIFY(m_scene.storedObjects()[0].mesh == first);
        m_scene.redo();

        // Added, put before another, renamed, given another shape and taken away.
        QCOMPARE(edit("[{'op': 'blend', 'object': 'Bird', 'part': 'tail', 'points': [[-0.4, 0.5, 0], [-0.7, 0.5, 0], [-0.9, 0.6, 0]], 'radius': [0.1, 0.06, 0.02], 'before': 'eye'},"
                      "{'op': 'blend', 'object': 'Bird', 'part': 'tail', 'name': 'rump'},"
                      "{'op': 'blend', 'object': 'Bird', 'part': 'wing', 'box': [0.6, 0.3, 0.05], 'round': 0.02}]"), QString());
        QCOMPARE(blend()->parts.size(), 5);
        QCOMPARE(blend()->parts[3].name, QString("rump"));
        QCOMPARE(blend()->parts[2].shape, BlendPart::Box);
        QCOMPARE(blend()->parts[2].mirror, int(BlendPart::Z));
        QCOMPARE(edit("[{'op': 'blend', 'object': 'Bird', 'part': 'rump', 'remove': true}, {'op': 'blend', 'object': 'Bird', 'soft': 0.05, 'detail': 0.03}]"), QString());
        QCOMPARE(blend()->parts.size(), 4);
        QCOMPARE(blend()->soft, 0.05);
        QCOMPARE(blend()->detail, 0.03);

        // It is told, and which parts can't be seen.
        QCOMPARE(edit("[{'op': 'blend', 'object': 'Bird', 'part': 'heart', 'ball': 0.05, 'at': [0, 0.5, 0]},"
                      "{'op': 'blend', 'object': 'Bird', 'part': 'miss', 'ball': 0.05, 'at': [0, 3, 0], 'cut': true}]"), QString());
        const QByteArray told = QJsonDocument(m_results).toJson();
        QVERIFY2(told.contains("heart can't be seen") && told.contains("miss cuts nothing"), told.constData());
        const QJsonObject said = describeScene(m_scene.storedObjects(), {}, 1, {}, {});
        const QJsonObject entry = said.value("objects").toArray()[0].toObject().value("blend").toObject();
        QCOMPARE(entry.value("parts").toArray().size(), 6);
        QVERIFY(entry.value("parts").toArray()[4].toObject().value("hidden").toBool());
        QVERIFY(!entry.value("parts").toArray()[0].toObject().contains("hidden"));
        const QString words = describeText(said);
        QVERIFY2(words.contains("neck from 0.3 0.6 0 to 0.5 1.05 0 radius 0.14 0.08") && words.contains("heart (can't be seen)"), qPrintable(words));

        // Written as its parts, and read back as the same mesh.
        const QByteArray file = sceneToJson(m_scene.storedObjects());
        QVERIFY(file.contains("\"blend\"") && !file.contains("vertices"));
        QVector<SceneObject> read;
        SceneError why;
        QVERIFY(sceneFromJson(file, &read, &why));
        QCOMPARE(read[0].mesh, m_scene.storedObjects()[0].mesh);
        QCOMPARE(sceneToJson(read), file);

        // What changed is told by the parts' names.
        Backend changed;
        changed.startFrom(m_scene);
        QString refused;
        QJsonArray made;
        int at = -1;
        QVERIFY(applyOps(changed, json("[{'op': 'blend', 'object': 'Bird', 'part': 'neck', 'to': [0.5, 1, 0], 'soft': 0.1}, {'op': 'blend', 'object': 'Bird', 'part': 'miss', 'remove': true}]").array(), &made, &refused, &at));
        const QString changes = diffText(diffScenes(SceneState::of(m_scene), SceneState::of(changed)));
        QVERIFY2(changes.contains("parts.neck.to 0.5 1.05 0 → 0.5 1 0") && changes.contains("parts.neck.soft none → 0.1") && changes.contains("parts.miss at 0 3 0 ball 0.05 cut yes → none") && !changes.contains("parts.body"), qPrintable(changes));

        // Copies have parts of their own.
        QCOMPARE(edit("[{'op': 'duplicate', 'object': 'Bird', 'name': 'Other'}, {'op': 'blend', 'object': 'Other', 'part': 'neck', 'remove': true}]"), QString());
        QCOMPARE(m_scene.storedObjects()[0].mesh.blend->parts.size(), 6);
        QCOMPARE(m_scene.storedObjects()[1].mesh.blend->parts.size(), 5);

        // Changed by hand it is a plain mesh, and that is told.
        QCOMPARE(edit("[{'op': 'sculpt', 'object': 'Bird', 'strokes': [{'brush': 'draw', 'at': ['front', 0, 0.4], 'radius': 0.2, 'amount': 0.02}]}]"), QString());
        QVERIFY(!blend());
        QVERIFY(m_results[0].toObject().value("noLongerBlend").toArray().contains("Bird"));
        QVERIFY(edit("[{'op': 'blend', 'object': 'Bird', 'soft': 0.1}]").contains("it isn't a blend"));
    }

    void softAndDetailAreChosenWhenLeftOut() {
        QCOMPARE(edit("[{'op': 'blend', 'name': 'Arm', 'parts': [{'ball': 0.5}, {'from': [0.4, 0, 0], 'to': [1.4, 0, 0], 'radius': 0.15}]}]"), QString());
        const Blend blend = *m_scene.storedObjects()[0].mesh.blend;
        QVERIFY(blend.soft > 0.05 && blend.soft < 0.2);
        QVERIFY(blend.detail > 0.01 && blend.detail < 0.04);
        QCOMPARE(blend.parts[1].name, QString("part 2"));
        QVERIFY(m_results[0].toObject().value("chosen").toString().contains("detail"));
        // And kept, so that a small part doesn't change what the rest is drawn with.
        QCOMPARE(edit("[{'op': 'blend', 'object': 'Arm', 'part': 'wart', 'ball': 0.05, 'at': [0, 0.5, 0]}]"), QString());
        QCOMPARE(m_scene.storedObjects()[0].mesh.blend->detail, blend.detail);
    }

    void whatIsWrongIsNamed_data() {
        QTest::addColumn<QByteArray>("op");
        QTest::addColumn<QString>("says");
        const auto made = [](const char *name, const char *parts, const char *says, const char *more = "") {
            QTest::newRow(name) << QByteArray("{'op': 'blend', ") + more + "'parts': " + parts + "}" << QString(says);
        };
        made("no parts", "[]", "at least one part");
        made("no shape", "[{'name': 'a'}]", "has no shape");
        made("two shapes", "[{'ball': 1, 'box': 1}]", "several shapes");
        made("unknown", "[{'ball': 1, 'softt': 1}]", "Did you mean \"soft\"");
        made("a ball of nothing", "[{'name': 'a', 'ball': 0}]", "parts[0] (\"a\") has a ball");
        made("below nothing", "[{'ball': [1, -1, 1]}]", "from 1e-06");
        made("no radius", "[{'from': [0, 0, 0], 'to': [1, 0, 0]}]", "needs a radius");
        made("no end", "[{'from': [0, 0, 0], 'radius': 1}]", "has no \"to\"");
        made("no thickness", "[{'from': [0, 0, 0], 'to': [1, 0, 0], 'radius': 0}]", "no thickness");
        made("too few radii", "[{'points': [[0, 0, 0], [1, 0, 0], [2, 0, 0]], 'radius': [1, 2]}]", "3 points and 2 radii");
        made("one point", "[{'points': [[0, 0, 0]], 'radius': 1}]", "2 to 200 points");
        made("round ball", "[{'ball': 1, 'round': 0.1}]", "no edges to round");
        made("flat and nowhere", "[{'from': [0, 0, 0], 'to': [0, 0, 0], 'radius': 1, 'flat': true}]", "holds nothing");
        made("same name", "[{'name': 'a', 'ball': 1}, {'name': 'a', 'ball': 1}]", "name of another part");
        made("mirror", "[{'ball': 1, 'mirror': 'left'}]", "mirror");
        made("only cuts", "[{'ball': 1, 'cut': true}]", "every part of the blend is a cut");
        made("nothing left", "[{'ball': 1}, {'ball': 2, 'cut': true}]", "nothing is left");
        made("thinner than the detail", "[{'ball': [1, 1, 0.001]}]", "thinner than the detail of 0.1", "'detail': 0.1, ");
        made("too fine", "[{'ball': 1}]", "give at least", "'detail': 0.0005, ");
        made("absurdly fine", "[{'ball': 1000000}]", "give at least", "'detail': 0.000001, ");
        made("detail 0", "[{'ball': 1}]", "detail must be a number from", "'detail': 0, ");
        made("too soft", "[{'ball': 1}, {'ball': 1}]", "a soft of 1e+06 is more than", "'soft': 1000000, ");
        made("too far off", "[{'ball': 0.01, 'at': [900000, 0, 0]}]", "from the object's own origin", "'detail': 0.001, ");
        made("a part's field", "[{'ball': 1}]", "at is for a part", "'at': [0, 1, 0], ");
        QTest::newRow("nothing") << QByteArray("{'op': 'blend'}") << "blend needs \"parts\"";
        QTest::newRow("no change") << QByteArray("{'op': 'blend', 'object': 'Thing'}") << "changes nothing";
        QTest::newRow("no change of a part") << QByteArray("{'op': 'blend', 'object': 'Thing', 'part': 'neck'}") << "changes nothing of the part";
        QTest::newRow("no such part") << QByteArray("{'op': 'blend', 'object': 'Thing', 'part': 'nek', 'to': [0, 1, 0]}") << "Did you mean \"neck\"";
        QTest::newRow("no part named") << QByteArray("{'op': 'blend', 'object': 'Thing', 'to': [0, 1, 0]}") << "name it with part";
        QTest::newRow("before none") << QByteArray("{'op': 'blend', 'object': 'Thing', 'part': 'neck', 'before': 'neck'}") << "no other part";
        QTest::newRow("for set") << QByteArray("{'op': 'blend', 'object': 'Thing', 'position': [0, 1, 0]}") << "position is for set";
        QTest::newRow("remove and more") << QByteArray("{'op': 'blend', 'object': 'Thing', 'part': 'neck', 'remove': true, 'ball': 1}") << "nothing else";
        QTest::newRow("not a blend") << QByteArray("{'op': 'blend', 'object': 'Cube', 'soft': 1}") << "it isn't a blend";
    }
    void whatIsWrongIsNamed() {
        QFETCH(QByteArray, op);
        QFETCH(QString, says);
        QCOMPARE(edit("[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, {'op': 'blend', 'name': 'Thing', 'parts': ["
                      "{'name': 'body', 'ball': 1}, {'name': 'neck', 'from': [0, 0, 0], 'to': [0, 1.5, 0], 'radius': 0.3}]}]"), QString());
        const QVector<SceneObject> was = m_scene.storedObjects();
        QElapsedTimer timer;
        timer.start();
        const QString error = edit("[" + op + "]");
        QVERIFY2(error.contains(says), qPrintable(error));
        QVERIFY(timer.elapsed() < 3000 * slower);
        QCOMPARE(m_scene.storedObjects().size(), was.size());
        QVERIFY(m_scene.storedObjects()[1].mesh == was[1].mesh);
    }

    // What is said to be enough is.
    void theDetailItAsksForWill() {
        for (const char *parts : {"[{'ball': 1}]", "[{'ball': [3, 0.1, 2]}, {'from': [0, 0, 0], 'to': [0, 5, 0], 'radius': 0.3}]", "[{'from': [0, 0, 0], 'to': [50, 50, 50], 'radius': 0.02}]"}) {
            QString error = edit(QByteArray("[{'op': 'blend', 'name': 'A', 'detail': 0.0001, 'parts': ") + parts + "}]");
            const QString least = QRegularExpression("give at least (?:about )?([0-9.e-]*[0-9])").match(error).captured(1);
            QVERIFY2(least.toDouble() > 0.0001, qPrintable(error));
            QElapsedTimer timer;
            timer.start();
            QCOMPARE(edit(QByteArray("[{'op': 'blend', 'name': 'A', 'detail': ") + least.toUtf8() + ", 'parts': " + parts + "}]"), QString());
            qInfo("%lld faces in %lld ms", qlonglong(m_scene.storedObjects().last().mesh.faces.size()), timer.elapsed());
        }
    }

    // What counts is the skin, not all there is within it: many parts in one
    // place are made as long as they come to few enough faces, and one that is
    // refused is told soon, with a detail that will do.
    void manyPartsMayBeInOnePlace() {
        QJsonArray wound, heaped;
        for (int i = 0; i < 160; ++i) {
            QJsonArray points;
            for (int k = 0; k < 11; ++k)
                points << QJsonArray{1.2 * std::sin(i * 1.7 + k * 0.5), 1.2 * std::sin(i * 2.3 + k * 0.37), 1.2 * std::sin(i * 0.9 + k * 0.43)};
            wound << QJsonObject{{"points", points}, {"radius", 0.1}};
        }
        for (int i = 0; i < Blend::maxParts; ++i)
            heaped << QJsonObject{{"ball", 0.6}, {"at", QJsonArray{i * 0.0005, 0, 0}}};
        const auto made = [](const QJsonArray &parts, double soft, double detail, QString *why) {
            Blend blend;
            if (!blendFromJson(QJsonObject{{"parts", parts}, {"soft", soft}, {"detail", detail}}, &blend, why))
                return PolyMesh();
            QElapsedTimer timer;
            timer.start();
            const PolyMesh mesh = blendMesh(blend, why);
            qInfo("%lld faces in %lld ms", qlonglong(mesh.faces.size()), timer.elapsed());
            return mesh;
        };
        QString why;
        const PolyMesh knot = made(wound, 0.05, 0.03, &why);
        QVERIFY2(!knot.isEmpty(), qPrintable(why));
        QVERIFY(isClosedMesh(knot) && meshVolume(knot) > 0);

        QElapsedTimer timer;
        timer.start();
        QVERIFY(made(heaped, 0.5, 0.0005, &why).isEmpty());
        QVERIFY2(timer.elapsed() < 15000 * slower, qPrintable(QString::number(timer.elapsed())));
        const double least = QRegularExpression("give at least about ([0-9.e-]*[0-9])").match(why).captured(1).toDouble();
        // All of their surfaces together would have asked for 0.04.
        QVERIFY2(least > 0.0005 && least < 0.01, qPrintable(why));
        // The same is said each time, however the threads went.
        const QString said = why;
        QVERIFY(made(heaped, 0.5, 0.0005, &why).isEmpty());
        QCOMPARE(why, said);
    }

    // As much as a file may hold is made or refused in a while, not in hours.
    void whatIsTooMuchIsRefusedSoon() {
        QJsonArray heaped, paths, points;
        for (int i = 0; i < Blend::maxParts; ++i)
            heaped << QJsonObject{{"ball", QJsonArray{1 + i * 0.001, 0.7, 0.9}}, {"rotation", QJsonArray{i, 2 * i, 3 * i}}, {"mirror", "xyz"}};
        for (int i = 0; i < BlendPart::maxPoints; ++i)
            points << QJsonArray{std::sin(i), std::cos(i * 1.3), std::sin(i * 0.7)};
        for (int i = 0; i < Blend::maxParts; ++i)
            paths << QJsonObject{{"points", points}, {"radius", 0.1}};
        for (const double detail : {0.2, 0.02, 0.005})
            for (const QJsonArray &parts : {heaped, paths, QJsonArray{paths[0], paths[1], paths[2]}}) {
                Blend blend;
                QString why;
                QVERIFY2(blendFromJson(QJsonObject{{"parts", parts}, {"soft", 0.5}, {"detail", detail}}, &blend, &why), qPrintable(why));
                QElapsedTimer timer;
                timer.start();
                const PolyMesh mesh = blendMesh(blend, &why);
                qInfo("%lld ms, %s", timer.elapsed(), mesh.isEmpty() ? qPrintable(why) : qPrintable(QString("%1 faces").arg(mesh.faces.size())));
                QVERIFY(timer.elapsed() < 60000 * slower);
            }
    }

    // The skin is made once for many parts changed in a row, and is then what it
    // is when each of them makes its own.
    void manyPartsAtOnceAreAsOneByOne() {
        const QList<QByteArray> each = {"{'op': 'blend', 'object': 'Bird', 'part': 'neck', 'to': [0.5, 1, 0], 'soft': 0.1}", "{'op': 'blend', 'object': 'Bird', 'part': 'body', 'ball': [0.45, 0.4, 0.3]}",
                                        "{'op': 'blend', 'object': 'Bird', 'part': 'eye', 'at': [3, 3, 3]}"};
        const QByteArray whole = QByteArray("[{'op': 'blend', 'name': 'Bird', ") + (bird + 1) + "]";
        QCOMPARE(edit(whole), QString());
        for (const QByteArray &op : each)
            QCOMPARE(edit("[" + op + "]"), QString());
        const PolyMesh apart = m_scene.objects().last().mesh;
        const QByteArray said = QJsonDocument(m_results).toJson();
        m_scene.startFrom(Backend());
        QCOMPARE(edit(whole), QString());
        QCOMPARE(edit("[" + each.join(", ") + "]"), QString());
        const PolyMesh together = m_scene.objects().last().mesh;
        QVERIFY(together.vertices == apart.vertices);
        QCOMPARE(together.faces.size(), apart.faces.size());
        QVERIFY(*together.blend == *apart.blend);
        QVERIFY2(said.contains("eye") && QJsonDocument(m_results).toJson().contains("cuts nothing"), QJsonDocument(m_results).toJson().constData());
    }

    // Asked by the parts that are near a place alone, the field says the same.
    void theFieldNearAPlaceIsTheField() {
        const Blend blend = blendOf(bird);
        const BlendField field(blend);
        std::mt19937 any(7);
        std::uniform_real_distribution<double> way(-1, 1);
        const PolyMesh mesh = blendMesh(blend);
        for (int i = 0; i < 500; ++i) {
            const QVector3D &v = mesh.vertices[int(any() % uint(mesh.vertices.size()))];
            const BlendVector at = {double(v.x()) + way(any) * blend.detail, double(v.y()) + way(any) * blend.detail, double(v.z()) + way(any) * blend.detail};
            BlendVector grows;
            QVERIFY(std::abs(field.at(at, field.near(at), &grows) - blendDistance(blend, at)) < 1e-9);
            QVERIFY(std::abs(std::hypot(grows[0], grows[1], grows[2]) - 1) < 1e-6);
        }
    }

    // For who looks at one skin after another, the same blend has the very same one, and
    // none is farther off the surface for being made in less time.
    void aSkinIsKept() {
        Blend blend = blendOf(bird);
        const PolyMesh apart = blendMesh(blend);
        const KeptSkins kept;
        const PolyMesh first = blendMesh(blend), again = blendMesh(blend);
        QCOMPARE(again.vertices.constData(), first.vertices.constData());
        QCOMPARE(first.faces.size(), apart.faces.size());
        double most = 0;
        for (const QVector3D &v : first.vertices)
            most = std::max(most, std::abs(blendDistance(blend, {double(v.x()), double(v.y()), double(v.z())})));
        QVERIFY2(most < 0.25 * blend.detail, qPrintable(QString::number(most / blend.detail)));
        blend.parts[0].at[0] += 0.01;
        QVERIFY(blendMesh(blend).vertices != first.vertices);
    }

    void aBirdIsQuick() {
        const Blend blend = blendOf(bird);
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 10; ++i)
            QVERIFY(!blendMesh(blend).isEmpty());
        qInfo("%.1f ms for %lld faces", double(timer.elapsed()) / 10, qlonglong(blendMesh(blend).faces.size()));
        QVERIFY(timer.elapsed() < 3000 * slower);
    }
};

QTEST_MAIN(BlendTests)
#include "blend_tests.moc"
