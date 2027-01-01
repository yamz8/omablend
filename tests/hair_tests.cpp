// Hair, fur and grass: that the same comes out every time, that it stays
// rooted in the skin as that bends, that it is no part of the mesh, its bounds
// and its file, and that both renderers draw it where it is.

#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>
#include <cstring>

#include <sys/resource.h>

#include "backend.h"
#include "gpu.h"
#include "hair.h"
#include "leftout.h"
#include "modifiers.h"
#include "pathtrace.h"
#include "scenediff.h"
#include "sceneops.h"
#include "shownscene.h"
#include "shuttermoments.h"

namespace {
QJsonArray ops(const QString &text) {
    QByteArray json = text.toUtf8();
    json.replace('\'', '"');
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isArray())
        qFatal("Bad test JSON: %s", json.constData());
    return document.array();
}
bool apply(Backend &backend, const QString &text, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, ops(text), &results, &why, &failedAt);
    if (error)
        *error = why;
    else if (!ok)
        qWarning() << why;
    return ok;
}
const SceneObject &named(const Backend &backend, const QString &name) {
    for (const SceneObject &object : backend.objects())
        if (object.name == name)
            return object;
    qFatal("No object %s", qPrintable(name));
}
QVector3D pointOf(const HairStrands &hair, int strand, int k) {
    const float *p = hair.strand(strand) + 4 * k;
    return {p[0], p[1], p[2]};
}
// How far a point is from the nearest of a mesh's faces, by its triangles.
float farFrom(const PolyMesh &mesh, const QVector3D &p) {
    float best = 1e9f;
    for (int f = 0; f < int(mesh.faces.size()); ++f)
        for (const std::array<int, 3> &t : faceTriangles(mesh, f)) {
            const QVector3D a = mesh.vertices[t[0]], ab = mesh.vertices[t[1]] - a, ac = mesh.vertices[t[2]] - a, n = QVector3D::crossProduct(ab, ac);
            const float area = n.lengthSquared();
            if (area <= 0)
                continue;
            const float v = QVector3D::dotProduct(QVector3D::crossProduct(p - a, ac), n) / area, w = QVector3D::dotProduct(QVector3D::crossProduct(ab, p - a), n) / area;
            if (v < -1e-3f || w < -1e-3f || v + w > 1.001f)
                continue;
            best = std::min(best, std::abs(QVector3D::dotProduct(p - a, n)) / std::sqrt(area));
        }
    return best;
}
float linear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
const QString ball = "{'op': 'add', 'kind': 'sphere', 'name': 'Ball'}";
const QString eye = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 30}";
} // namespace

class HairTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;

private slots:
    void theSameComesOutEveryTime() {
        for (const QString &how : {QString(), QString(", 'comb': [0, -1, 0], 'droop': 0.8, 'length': 0.4, 'clump': 0.6, 'curl': 0.5, 'random': 1")}) {
            const QString grow = "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 9000" + how + "}]";
            Backend one, other;
            QVERIFY(apply(one, grow));
            const auto first = hairStrands(named(one, "Ball"), 0);
            QVERIFY(first);
            QCOMPARE(first->count, 9000);
            // Another mesh of the same shape shares nothing, so all is made
            // again; and strand by strand, as one thread would have it.
            QVERIFY(apply(other, "[{'op': 'add', 'kind': 'cube', 'name': 'Before'}, " + grow.mid(1)));
            SceneObject copy = named(other, "Ball");
            copy.mesh.vertices.detach();
            copy.hairs[0].seed = 2;
            QVERIFY(std::memcmp(hairStrands(copy, 0)->points.data(), first->points.data(), first->points.size() * sizeof(float)) != 0);
            copy.hairs[0].seed = 1;
            const auto second = hairStrands(copy, 0);
            QCOMPARE(second->points.size(), first->points.size());
            QCOMPARE(std::memcmp(second->points.data(), first->points.data(), first->points.size() * sizeof(float)), 0);
        }
    }

    // Nor does it matter how many threads there are: so few are all grown in
    // one, and so many in as many as there are, and the first are the same.
    void moreStrandsKeepThoseThereWere() {
        for (const char *how : {"", ", 'comb': [0, -1, 0], 'droop': 0.8, 'curl': 0.5, 'wave': 0.5, 'random': 1"}) {
            Backend backend;
            QVERIFY(apply(backend, "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 400, 'length': 0.3, 'thickness': 0.01" + how + "}]"));
            const auto few = hairStrands(named(backend, "Ball"), 0);
            QVERIFY(apply(backend, "[{'op': 'hair', 'object': 'Ball', 'strands': 40000}]"));
            const auto many = hairStrands(named(backend, "Ball"), 0);
            QCOMPARE(many->count, 40000);
            QCOMPARE(std::memcmp(few->points.data(), many->points.data(), few->points.size() * sizeof(float)), 0);
        }
    }

    // No bald rows between them: a ball cut into cells of some twenty strands
    // each has close to that in every one.
    void theyAreSpreadEvenly() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Bed'}, {'op': 'add', 'kind': 'sphere', 'name': 'Ball'},"
                               "{'op': 'hair', 'objects': ['Bed', 'Ball'], 'strands': 40000, 'length': 0.01}]"));
        for (const QString &name : {QString("Bed"), QString("Ball")}) {
            const auto hair = hairStrands(named(backend, name), 0);
            // By height and by angle, which on a ball gives cells alike in area.
            QVector<int> cells(40 * 50, 0);
            for (int i = 0; i < hair->count; ++i) {
                const QVector3D p = pointOf(*hair, i, 0);
                const float a = name == "Ball" ? p.y() / p.length() * 0.5f + 0.5f : p.x() + 0.5f, b = name == "Ball" ? std::atan2(p.z(), p.x()) / 6.2831855f + 0.5f : p.z() + 0.5f;
                ++cells[std::clamp(int(a * 40), 0, 39) * 50 + std::clamp(int(b * 50), 0, 49)];
            }
            const auto [least, most] = std::minmax_element(cells.cbegin(), cells.cend());
            QVERIFY2(*least >= 6 && *most <= 40, qPrintable(QString("%1: %2 to %3").arg(name).arg(*least).arg(*most)));
        }
    }

    // A tube bent by a bone at its middle: every root is still on the skin,
    // and at the same place of the same face.
    void rootsStayOnTheSkinAsItBends() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cylinder', 'name': 'Limb', 'scale': [0.4, 2, 0.4], 'position': [0, 1, 0]},"
                               "{'op': 'remesh', 'object': 'Limb', 'size': 0.08},"
                               "{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [0, 2, 0]}]},"
                               "{'op': 'skin', 'object': 'Limb', 'root': 'Upper'},"
                               "{'op': 'hair', 'object': 'Limb', 'strands': 400, 'length': 0.1, 'comb': [0, 1, 0]},"
                               "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 21, 'bones': {'Lower': [80, 0, 0]}}]"));
        std::shared_ptr<const HairStrands> before;
        float moved = 0;
        int jumped = 0;
        for (int frame = 1; frame <= 21; ++frame) {
            const QVector<SceneObject> shown = backend.shownAt(frame);
            for (const SceneObject &object : shown) {
                if (object.name != "Limb")
                    continue;
                const auto now = hairStrands(object, 0);
                QVERIFY(now);
                QCOMPARE(now->count, 400);
                PolyMesh mesh = evaluatedMesh(object);
                for (QVector3D &vertex : mesh.vertices)
                    vertex *= object.scale;
                if (frame % 10 == 1)
                    for (int i = 0; i < now->count; i += 7)
                        QVERIFY2(farFrom(mesh, pointOf(*now, i, 0)) < 1e-4f, qPrintable(QString("%1 at %2").arg(farFrom(mesh, pointOf(*now, i, 0))).arg(i)));
                // Nothing jumps: four degrees a frame move no point of any
                // strand farther than the end of the limb goes, and a bit.
                if (before)
                    for (int i = 0; i < now->count; ++i)
                        for (int k = 0; k < now->each; ++k) {
                            const float far = (pointOf(*now, i, k) - pointOf(*before, i, k)).length();
                            moved = std::max(moved, far);
                            jumped += far > 0.12f;
                        }
                before = now;
            }
        }
        QVERIFY(moved > 0.03f);
        QVERIFY2(jumped == 0, qPrintable(QString("%1 points, the farthest %2").arg(jumped).arg(moved)));
    }

    // Cloth moves by shapes, frame after frame, and what grows on it with it.
    void rootsStayOnClothAsItFalls() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Rug', 'position': [0, 2, 0]}, {'op': 'scene', 'first': 1, 'last': 12},"
                               "{'op': 'cloth', 'object': 'Rug', 'detail': 12, 'pins': [[[-0.5, 2, -0.5], [0.5, 2, -0.5]]]},"
                               "{'op': 'hair', 'object': 'Rug', 'strands': 300, 'length': 0.05, 'comb': [0, 0, 1]}]"));
        QVector3D first, last;
        for (const int frame : {1, 4, 8, 12})
            for (const SceneObject &object : backend.shownAt(frame)) {
                if (object.name != "Rug")
                    continue;
                const auto hair = hairStrands(object, 0);
                QVERIFY(hair && hair->count == 300);
                const PolyMesh mesh = evaluatedMesh(object);
                for (int i = 0; i < hair->count; i += 3)
                    QVERIFY2(farFrom(mesh, pointOf(*hair, i, 0)) < 1e-4f, qPrintable(QString("frame %1, strand %2").arg(frame).arg(i)));
                (frame == 1 ? first : last) = (hair->low + hair->high) / 2;
            }
        QVERIFY2((last - first).length() > 0.05f, "The cloth didn't move, so this shows nothing.");
    }

    void aGrowingObjectKeepsItsStrands() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 100, 'length': 0.1},"
                               "{'op': 'key', 'object': 'Ball', 'channel': 'scale', 'keys': [{'frame': 1, 'value': [1, 1, 1]}, {'frame': 11, 'value': [3, 3, 3]}]}]"));
        const auto find = [&](int frame) {
            for (const SceneObject &object : backend.shownAt(frame))
                if (object.name == "Ball")
                    return object;
            return SceneObject();
        };
        const SceneObject small = find(1), large = find(11);
        QCOMPARE(hairStrands(small, 0).get(), hairStrands(large, 0).get());
        QCOMPARE(hairPlace(large).map(QVector3D(1, 0, 0)), QVector3D(3, 0, 0));
    }

    void hangingHairStaysOutOfTheBody() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 3000, 'length': 0.8, 'droop': 1, 'comb': [0, -1, 0]}]"));
        const SceneObject &object = named(backend, "Ball");
        const auto hair = hairStrands(object, 0);
        const float radius = object.mesh.vertices.first().length();
        int within = 0, low = 0;
        for (int i = 0; i < hair->count; ++i) {
            for (int k = 1; k < hair->each; ++k)
                within += pointOf(*hair, i, k).length() < 0.95f * radius;
            low += pointOf(*hair, i, hair->each - 1).y() < pointOf(*hair, i, 0).y();
        }
        QVERIFY2(within < hair->count * hair->each / 100, qPrintable(QString::number(within)));
        QVERIFY(low > hair->count * 95 / 100);
        // Down is the scene's, however the object is turned.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Ball', 'rotation': [180, 0, 0]}]"));
        const auto turned = hairStrands(named(backend, "Ball"), 0);
        int high = 0;
        for (int i = 0; i < turned->count; ++i)
            high += pointOf(*turned, i, turned->each - 1).y() > pointOf(*turned, i, 0).y();
        QVERIFY(high > turned->count * 95 / 100);
    }

    void itGrowsWhereItIsTold() {
        Backend backend;
        QString error;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'paint', 'object': 'Box', 'material': 'Top', 'faces': 'top', 'color': '#00ff00'},"
                               "{'op': 'hair', 'object': 'Box', 'strands': 300, 'part': 'Top'}]"));
        const auto hair = hairStrands(named(backend, "Box"), 0);
        float top = 0;
        for (const QVector3D &vertex : named(backend, "Box").mesh.vertices)
            top = std::max(top, vertex.y());
        for (int i = 0; i < hair->count; ++i)
            QVERIFY(std::abs(pointOf(*hair, i, 0).y() - top) < 1e-5f);
        QVERIFY(!apply(backend, "[{'op': 'hair', 'object': 'Box', 'part': 'Bottom'}]", &error));
        QVERIFY2(error.contains("Bottom"), qPrintable(error));
        QVERIFY(!apply(backend, "[{'op': 'hair', 'object': 'Box', 'where': 'fur'}]", &error));
        QVERIFY2(error.contains("fur"), qPrintable(error));
        // Nothing of what was refused stuck.
        QCOMPARE(named(backend, "Box").hairs.size(), 1);
        QCOMPARE(named(backend, "Box").hairs[0].part, QString("Top"));
    }

    // Hair on a small patch covers what it hangs over, so long hair comes out
    // thicker than short where nothing says how thick.
    void longHairIsThickEnoughToCover() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", {'op': 'paint', 'object': 'Ball', 'material': 'Scalp', 'faces': [0, 1, 2, 3]},"
                               "{'op': 'hair', 'object': 'Ball', 'part': 'Scalp', 'strands': 10000, 'length': 0.9, 'droop': 1}]"));
        const auto hair = hairStrands(named(backend, "Ball"), 0);
        // Side by side, its strands go round the ball more than twice.
        QVERIFY2(hair->thickness * 10000 > 2 * 3.14f, qPrintable(QString::number(hair->thickness)));
    }

    void nonsenseIsRefusedWithASentence() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", " + eye + "]"));
        for (const auto &[fields, says] : QVector<QPair<QString, QString>>{
                 {"'object': 'Ball', 'strands': 0", "strands"}, {"'object': 'Ball', 'strands': 200001", "strands"}, {"'object': 'Ball', 'length': -1", "length"},
                 {"'object': 'Ball', 'strands': 10, 'density': 10", "give one"}, {"'object': 'Ball', 'comb': [0, 0, 0]", "direction"},
                 {"'object': 'Ball', 'droop': 2", "droop"}, {"'object': 'Ball', 'otherShare': 1.5", "otherShare"}, {"'object': 'Ball', 'shades': -1", "shades"}, {"'object': 'Ball', 'otherColor': 'straw-ish'", "otherColor"}, {"'object': 'Camera'", "mesh"}, {"'object': 'Ball', 'remove': true", "no hair"},
                 {"'object': 'Ball', 'fluff': 2", "fluff"}}) {
            QString error;
            QVERIFY(!apply(backend, "[{'op': 'hair', " + fields + "}]", &error));
            QVERIFY2(error.contains(says), qPrintable(fields + ": " + error));
        }
        // More than there can be is thinner, and says so.
        QVERIFY(apply(backend, "[{'op': 'hair', 'object': 'Ball', 'density': 10000000}]"));
        QCOMPARE(hairStrands(named(backend, "Ball"), 0)->count, maxStrands);
        QVERIFY(hairTroubles(named(backend, "Ball")).first().contains("thinner"));
    }

    void itIsKeptUndoneCopiedAndTold() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'name': 'Coat', 'density': 500, 'length': 0.125, 'comb': [0, 0, -1], 'lift': 0, 'droop': 0.25,"
                               "'curl': 0.5, 'wave': 0.25, 'turns': 2, 'clump': 0.5, 'clumpSize': 9, 'random': 0, 'color': '#102030', 'tipColor': '#405060', 'otherColor': '#708090', 'otherTip': '#a0b0c0', 'otherShare': 0.125, 'shades': 2, 'roughness': 0.75, 'seed': 7,"
                               "'thickness': 0.01, 'tipThickness': 0}, {'op': 'hair', 'object': 'Ball', 'name': 'Mane'}]"));
        const QVector<Hair> hairs = named(backend, "Ball").hairs;
        QCOMPARE(hairs.size(), 2);
        const QString path = m_folder.filePath("ball.omablend");
        QVERIFY(backend.saveAs(path));
        Backend read;
        QVERIFY(read.open(path));
        QCOMPARE(named(read, "Ball").hairs, hairs);
        QVERIFY(apply(read, "[{'op': 'duplicate', 'object': 'Ball', 'name': 'Other'}, {'op': 'hair', 'object': 'Ball', 'name': 'Mane', 'remove': true}]"));
        QCOMPARE(named(read, "Other").hairs, hairs);
        QCOMPARE(named(read, "Ball").hairs.size(), 1);
        QVERIFY(apply(read, "[{'op': 'hair', 'object': 'Ball', 'length': 0.5}]"));
        QCOMPARE(named(read, "Ball").hairs[0].length, 0.5f);
        QCOMPARE(named(read, "Ball").hairs[0].curl, 0.5f);
        read.undo();
        QCOMPARE(named(read, "Ball").hairs[0].length, 0.125f);
        QVERIFY(!named(read, "Ball").sameContent(named(backend, "Ball")));
    }

    // What nobody set isn't in the file, and draws as it always has.
    void theColoursAreAsTheyWereUnlessSet() {
        Hair hair;
        const QJsonObject json = hairToJson(hair);
        for (const char *field : {"shades", "otherShare", "otherColor", "otherTip"})
            QVERIFY2(!json.contains(QLatin1String(field)), field);
        QVERIFY(hair.colors() == (HairColors{hair.color, hair.color, hair.color, hair.color, 0, 0.72f, 0.5f}));
        // A share says nothing without a colour, and that colour is its tips' too.
        hair.otherShare = 1;
        QCOMPARE(hair.colors().otherShare, 0.0f);
        hair.otherColor = QColor("#ffffff");
        QCOMPARE(hair.colors().otherShare, 1.0f);
        QCOMPARE(hair.colors().otherTip, QColor("#ffffff"));
        hair.shades = 0;
        QCOMPARE(hair.colors().low, 1.0f);
        QCOMPARE(hair.colors().range, 0.0f);
        // About as many as are asked for have it, light ones and dark.
        int others = 0, dark = 0;
        for (int i = 0; i < 10000; ++i) {
            const float shade = float(quint32(i) * 2654435761u >> 8) / float(1 << 24);
            const bool other = HairColors::isOther(shade, 0.2f);
            others += other, dark += other && shade < 0.5f;
        }
        QVERIFY2(std::abs(others - 2000) < 150 && std::abs(dark - 1000) < 120, qPrintable(QString("%1, %2 dark").arg(others).arg(dark)));
    }

    void theDiffSaysWhichFieldChanged() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'name': 'Coat', 'length': 0.1}]"));
        const SceneState before = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op': 'hair', 'object': 'Ball', 'length': 0.2}, {'op': 'hair', 'object': 'Ball', 'name': 'Mane'}]"));
        const QJsonObject diff = diffScenes(before, SceneState::of(backend), false);
        const QByteArray told = QJsonDocument(diff).toJson(QJsonDocument::Compact);
        QVERIFY2(told.contains("hair Coat length") && told.contains("hair Mane") && !told.contains("Coat strands"), told.constData());
        const QString text = diffText(diff);
        QVERIFY2(text.contains("Changed the hair of 1") && text.contains("hair Coat length 0.1 → 0.2"), qPrintable(text));
    }

    void thePanelAddsChangesAndRemovesIt() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", " + eye + "]"));
        const int ballId = named(backend, "Ball").id;
        QCOMPARE(backend.addHair(named(backend, "Camera").id), -1);
        QCOMPARE(backend.addHair(ballId), 0);
        QCOMPARE(backend.addHair(ballId), 1);
        QVERIFY(named(backend, "Ball").hairs[0].name != named(backend, "Ball").hairs[1].name);
        backend.setHairNumber(ballId, 1, "strands", 1e9);
        backend.setHairNumber(ballId, 1, "length", 0.25);
        QCOMPARE(named(backend, "Ball").hairs[1].strands, maxStrands);
        QCOMPARE(named(backend, "Ball").hairs[1].length, 0.25f);
        backend.select(ballId);
        const QVariantList shown = backend.selected().value("hairs").toList();
        QCOMPARE(shown.size(), 2);
        QCOMPARE(shown[0].toMap().value("strands").toInt(), Hair::defaultStrands);
        QVERIFY(shown[0].toMap().value("length").toDouble() > 0);
        backend.removeHair(ballId, 0);
        QCOMPARE(named(backend, "Ball").hairs.size(), 1);
        backend.undo();
        QCOMPARE(named(backend, "Ball").hairs.size(), 2);
    }

    void theMeshIsNoneOfIt() {
        Backend plain, grown;
        QVERIFY(apply(plain, "[" + ball + "]"));
        QVERIFY(apply(grown, "[" + ball + ", {'op': 'hair', 'object': 'Ball'}]"));
        QCOMPARE(evaluatedMesh(named(grown, "Ball")), evaluatedMesh(named(plain, "Ball")));
        QVERIFY(objLeftOut(plain.objects()).filter("hair").isEmpty());
        QCOMPARE(objLeftOut(grown.objects()).filter("hair").size(), 1);
    }

    // One thick strand up the middle of the view, and nothing at its sides.
    void theTracedRenderDrawsAStrandWhereItIs() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Dot', 'position': [0, -0.8, 0], 'scale': [0.001, 1, 0.001]}, " + eye
                                   + ", {'op': 'hair', 'object': 'Dot', 'strands': 1, 'length': 1.6, 'thickness': 0.2, 'tipThickness': 0.2, 'random': 0, 'color': '#ffffff'}]"));
        PathTrace::Settings settings;
        settings.size = {64, 48};
        settings.samples = 32;
        settings.denoise = false;
        settings.transparent = true;
        const QImage image = PathTrace::render(backend.objects(), named(backend, "Camera"), Environment(), settings).image;
        QVERIFY(!image.isNull());
        QVERIFY(qAlpha(image.pixel(32, 24)) > 250);
        QVERIFY(qGreen(image.pixel(32, 24)) > 60);
        QCOMPARE(qAlpha(image.pixel(24, 24)), 0);
        QCOMPARE(qAlpha(image.pixel(40, 24)), 0);
    }

    void aShareOfTheStrandsHasItsOwnColour() {
        const QString program = qEnvironmentVariable("OMABLEND");
        for (const char *share : {"0", "1"}) {
            Backend backend;
            QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Dot', 'position': [0, -0.8, 0], 'scale': [0.001, 1, 0.001]}, " + eye
                                       + QString(", {'op': 'hair', 'object': 'Dot', 'strands': 1, 'length': 1.6, 'thickness': 0.2, 'tipThickness': 0.2, 'random': 0,"
                                                 "'color': '#ff0000', 'otherColor': '#0000ff', 'otherShare': %1}]").arg(share)));
            const auto right = [&](const QColor &seen) { return *share == '1' ? seen.blue() > 40 && seen.blue() > 2 * seen.red() : seen.red() > 40 && seen.red() > 2 * seen.blue(); };
            if (PathTrace::available()) {
                PathTrace::Settings settings;
                settings.size = {64, 48};
                settings.samples = 32;
                settings.denoise = false;
                const QColor traced = PathTrace::render(backend.objects(), named(backend, "Camera"), Environment(), settings).image.pixelColor(32, 24);
                QVERIFY2(right(traced), qPrintable("traced " + traced.name() + " at " + share));
            }
            if (program.isEmpty())
                continue;
            const QString scene = m_folder.filePath("share.omablend"), picture = m_folder.filePath("share.png");
            QVERIFY(backend.saveAs(scene));
            QProcess process;
            process.start(program, {"render", scene, picture, "--size", "320x240"});
            QVERIFY(process.waitForFinished(120000));
            const QByteArray said = process.readAllStandardError();
            if (process.exitCode() != 0 && said.contains("GPU"))
                SKIP_WITHOUT_GPU("No GPU renderer here, so the strand isn't drawn.");
            QVERIFY2(process.exitCode() == 0, said.constData());
            const QColor drawn = QImage(picture).pixelColor(160, 120);
            QVERIFY2(right(drawn), qPrintable("drawn " + drawn.name() + " at " + share));
        }
    }

    // White hair in light that is the same all round sends on nearly all it
    // gets, and never more.
    void hairMakesNoLight() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QImage image(32, 16, QImage::Format_RGB888);
        image.fill(QColor(124, 124, 124));
        Environment environment;
        environment.kind = "image";
        environment.image = m_folder.filePath("grey.png");
        QVERIFY(image.save(environment.image));
        for (const char *dull : {"0.1", "0.5", "1"}) {
            Backend backend;
            QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Dot', 'position': [0, -0.8, 0], 'scale': [0.001, 1, 0.001]}, " + eye
                                       + QString(", {'op': 'hair', 'object': 'Dot', 'strands': 1, 'length': 1.6, 'thickness': 0.3, 'tipThickness': 0.3, 'random': 0, 'color': '#ffffff', 'roughness': %1}]").arg(dull)));
            PathTrace::Settings settings;
            settings.size = {64, 48};
            settings.samples = 256;
            settings.denoise = false;
            settings.passes = true;
            settings.background = Qt::black;
            const PathTrace::Result result = PathTrace::render(backend.objects(), named(backend, "Camera"), environment, settings);
            double sum = 0;
            for (int y = 20; y < 28; ++y)
                for (int x = 30; x < 34; ++x)
                    sum += double(result.passes.light[(y * 64 + x) * 4 + 1]) / 32;
            QVERIFY2(sum > 0.17 && sum < 0.21, qPrintable(QString("%1 at %2").arg(sum).arg(dull)));
        }
    }

    void thePlainRenderDrawsAStrandWhereItIs() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND names no program to draw with.");
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Dot', 'position': [0, -0.8, 0], 'scale': [0.001, 1, 0.001]}, " + eye
                                   + ", {'op': 'scene', 'transparent': true}, {'op': 'hair', 'object': 'Dot', 'strands': 1, 'length': 1.6, 'thickness': 0.2, 'tipThickness': 0.2, 'random': 0, 'color': '#ff0000'}]"));
        const QString scene = m_folder.filePath("strand.omablend"), picture = m_folder.filePath("strand.png");
        QVERIFY(backend.saveAs(scene));
        QProcess process;
        process.start(program, {"render", scene, picture, "--size", "320x240"});
        QVERIFY(process.waitForFinished(120000));
        const QByteArray said = process.readAllStandardError();
        if (process.exitCode() != 0 && said.contains("GPU"))
            SKIP_WITHOUT_GPU("No GPU renderer here, so the strand isn't drawn.");
        QVERIFY2(process.exitCode() == 0, said.constData());
        const QImage image(picture);
        QCOMPARE(image.size(), QSize(320, 240));
        const QColor middle = image.pixelColor(160, 120);
        QVERIFY2(middle.alpha() > 250 && middle.red() > 60 && middle.red() > 2 * middle.green(), qPrintable(middle.name(QColor::HexArgb)));
        QCOMPARE(image.pixelColor(120, 120).alpha(), 0);
        QCOMPARE(image.pixelColor(200, 120).alpha(), 0);
        // It is as wide as it was made: 0.2 of the 2.14 that the view is high.
        int wide = 0;
        for (int x = 0; x < 320; ++x)
            wide += image.pixelColor(x, 120).alpha() > 127;
        QVERIFY2(wide >= 20 && wide <= 25, qPrintable(QString::number(wide)));
    }

    // Strands thinner than a pixel cover as much from afar as they do near:
    // a red bed under blue hair is as blue either way.
    void thinStrandsCoverAsMuchFromAfar() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND names no program to draw with.");
        double covered[2] = {0, 0};
        for (const int far : {0, 1}) {
            Backend backend;
            // Lying flat, so that how much they cover is the same from any
            // distance, and as wide at the tip.
            QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'plane', 'name': 'Bed', 'scale': [4, 1, 4], 'color': '#ff0000'},"
                                           "{'op': 'hair', 'object': 'Bed', 'strands': 20000, 'length': 0.2, 'thickness': 0.0025, 'tipThickness': 0.0025, 'random': 0, 'comb': [1, 0, 0], 'lift': 1, 'color': '#0000ff', 'roughness': 1},"
                                           "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, %1, 0], 'rotation': [-90, 0, 0], 'fov': 20}, {'op': 'scene', 'view': 'standard'}]").arg(far ? 8 : 1)));
            const QString scene = m_folder.filePath("bed.omablend"), picture = m_folder.filePath("bed.png");
            QVERIFY(backend.saveAs(scene));
            QProcess process;
            process.start(program, {"render", scene, picture, "--size", "320x240"});
            QVERIFY(process.waitForFinished(120000));
            const QByteArray said = process.readAllStandardError();
            if (process.exitCode() != 0 && said.contains("GPU"))
                SKIP_WITHOUT_GPU("No GPU renderer here, so the strands aren't drawn.");
            QVERIFY2(process.exitCode() == 0, said.constData());
            const QImage image(picture);
            double red = 0, blue = 0;
            for (int y = 40; y < 200; ++y)
                for (int x = 60; x < 260; ++x) {
                    red += linear(image.pixelColor(x, y).redF());
                    blue += linear(image.pixelColor(x, y).blueF());
                }
            covered[far] = blue / (red + blue);
        }
        QVERIFY2(covered[0] > 0.2 && covered[0] < 0.8, qPrintable(QString::number(covered[0])));
        QVERIFY2(std::abs(covered[0] - covered[1]) < 0.1, qPrintable(QString("%1 near, %2 from afar").arg(covered[0]).arg(covered[1])));
    }

    // An animal that moves has other strands at every frame. Those shown are
    // had again at once, and those of the frames gone by don't pile up.
    void whatIsNoLongerShownIsLetGo() {
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 60000, 'length': 0.3, 'droop': 0.5}]"));
        SceneObject object = named(backend, "Ball");
        const auto shown = hairStrands(object, 0);
        QVERIFY(shown);
        QVector<std::weak_ptr<const HairStrands>> made;
        for (int frame = 1; frame <= 40; ++frame) {
            object.rotation = {float(frame), 0, 0};
            made << hairStrands(object, 0);
            QVERIFY(!made.last().expired());
        }
        const double each = double(shown->points.size() * sizeof(float)) / (1 << 20);
        const auto kept = std::count_if(made.cbegin(), made.cend(), [](const auto &one) { return !one.expired(); });
        QVERIFY2(each * double(made.size()) > 150, qPrintable(QString::number(each)));
        QVERIFY2(each * double(kept) < 64, qPrintable(QString("%1 of %2 MB").arg(kept).arg(each)));
        object.rotation = {};
        QCOMPARE(hairStrands(object, 0), shown);
    }

    // Nor does a long render take more memory than a short one.
    void aLongRenderHoldsNoMoreThanAShortOne() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND names no program to draw with.");
        Backend backend;
        QVERIFY(apply(backend, "[" + ball + ", " + eye + ", {'op': 'hair', 'object': 'Ball', 'strands': 60000, 'length': 0.3, 'droop': 0.5},"
                               "{'op': 'key', 'object': 'Ball', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 60, 'value': [90, 0, 0]}]}]"));
        const QString scene = m_folder.filePath("long.omablend");
        QVERIFY(backend.saveAs(scene));
        // The most any so far has taken, so the short one goes first.
        long most[2] = {0, 0};
        for (const int which : {0, 1}) {
            QProcess process;
            process.start(program, {"render", scene, m_folder.filePath("long.png"), "--size", "160x120", "--frames", which ? "1-40" : "1-6"});
            QVERIFY(process.waitForFinished(240000));
            const QByteArray said = process.readAllStandardError();
            if (process.exitCode() != 0 && said.contains("GPU"))
                SKIP_WITHOUT_GPU("No GPU renderer here, so nothing is drawn.");
            QVERIFY2(process.exitCode() == 0, said.constData());
            rusage used{};
            QCOMPARE(getrusage(RUSAGE_CHILDREN, &used), 0);
            most[which] = used.ru_maxrss / 1024;
        }
        qInfo("6 frames took %ld MB, 40 took %ld", most[0], most[1]);
        // Drawn without a graphics card the two differ by up to 90 MB from run to
        // run. Frames that aren't let go of take some 13 MB each, 440 in all.
        QVERIFY2(most[1] - most[0] < 160, qPrintable(QString("%1 MB, then %2").arg(most[0]).arg(most[1])));
    }

    // In the wind it bends from the root, by as long as it is, a little further
    // at each frame, the same at a frame whichever were shown before.
    void windHasItSway() {
        const auto lengthOf = [](const HairStrands &hair, int i) {
            float sum = 0;
            for (int k = 1; k < hair.each; ++k)
                sum += (pointOf(hair, i, k) - pointOf(hair, i, k - 1)).length();
            return sum;
        };
        for (const QString &how : {QString(", 'length': 0.1"), QString(", 'length': 0.08, 'comb': [0, -0.3, -1], 'clump': 0.4"), QString(", 'length': 0.5, 'droop': 0.8, 'clump': 0.4"),
                                   QString(", 'length': 0.5, 'droop': 0.8, 'curl': 0.5")}) {
            const QString grow = "[" + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 2000" + how + "%1}]";
            Backend still, windy, later;
            QVERIFY(apply(still, grow.arg("")));
            QVERIFY(apply(windy, grow.arg(", 'wind': [5, 0, 1]")));
            QVERIFY(apply(later, grow.arg(", 'wind': [5, 0, 1]")));
            const auto calm = hairStrands(named(still, "Ball"), 0);
            std::shared_ptr<const HairStrands> before;
            double most = 0, sum = 0, lean = 0, off = 0;
            int count = 0, leaps = 0;
            // And far on, where a time held in too few digits would stutter.
            for (const int from : {1, 90000})
                for (int frame = from; frame < from + 40; ++frame) {
                    windy.setCurrentFrame(frame);
                    const auto now = hairStrands(named(windy, "Ball"), 0);
                    QVERIFY(now);
                    QCOMPARE(now->count, calm->count);
                    for (int i = 0; i < now->count; ++i) {
                        QCOMPARE(pointOf(*now, i, 0), pointOf(*calm, i, 0));
                        off = std::max(off, double(std::abs(lengthOf(*now, i) / lengthOf(*calm, i) - 1)));
                        const QVector3D tip = pointOf(*now, i, now->each - 1);
                        lean += double(QVector3D::dotProduct(tip - pointOf(*calm, i, calm->each - 1), QVector3D(5, 0, 1).normalized()));
                        if (frame > from) {
                            const double way = double((tip - pointOf(*before, i, now->each - 1)).length() / now->length);
                            most = std::max(most, way), sum += way, ++count, leaps += way > 0.2;
                        }
                    }
                    before = now;
                }
            lean /= count * double(calm->length);
            qInfo("%s: leans %.3f, %.4f a frame, %.3f at most, %d of %d over 0.2, lengths off by %.4f", qPrintable(how), lean, sum / count, most, leaps, count, off);
            QVERIFY(lean > 0.1);
            QVERIFY(sum / count > 0.002);
            // Hanging hair goes round the body it is blown against, where one strand of
            // thousands may find another way.
            QVERIFY2(how.contains("droop") ? leaps < count / 2000 : most < 0.2, qPrintable(QString("%1, %2").arg(most).arg(leaps)));
            QVERIFY2(off < 0.01, qPrintable(QString::number(off)));
            later.setCurrentFrame(90039);
            SceneObject alone = named(later, "Ball");
            alone.mesh.vertices.detach();
            const auto straight = hairStrands(alone, 0);
            QCOMPARE(std::memcmp(straight->points.data(), before->points.data(), before->points.size() * sizeof(float)), 0);
        }
    }

    // Those near each other go alike, those far off otherwise; steady air holds
    // it still; a second is a second at any rate; and none of it is worked out
    // for hair that stands in none.
    void windGoesOverAFieldInWaves() {
        const QString field = "[{'op': 'scene', 'fps': %1}, {'op': 'add', 'kind': 'plane', 'name': 'Ball', 'scale': [12, 1, 12]}, {'op': 'hair', 'object': 'Ball', 'strands': 1500, 'length': 0.2%2}]";
        Backend calm, windy, quick, steady;
        QVERIFY(apply(calm, field.arg(24).arg("")));
        QVERIFY(apply(windy, field.arg(24).arg(", 'wind': [3, 0, 0], 'random': 0")));
        QVERIFY(apply(quick, field.arg(24).arg(", 'wind': [3, 0, 0], 'random': 0")));
        QVERIFY(apply(quick, "[{'op': 'scene', 'fps': 48}]"));
        QVERIFY(apply(steady, field.arg(24).arg(", 'wind': [3, 0, 0], 'gust': 0")));
        for (Backend *one : {&calm, &windy, &steady})
            one->setCurrentFrame(36);
        quick.setCurrentFrame(72);
        QCOMPARE(calm.objects().constData(), calm.storedObjects().constData());
        const auto hair = hairStrands(named(windy, "Ball"), 0), twice = hairStrands(named(quick, "Ball"), 0);
        QCOMPARE(std::memcmp(hair->points.data(), twice->points.data(), hair->points.size() * sizeof(float)), 0);
        const auto held = hairStrands(named(steady, "Ball"), 0);
        steady.setCurrentFrame(50);
        QCOMPARE(hairStrands(named(steady, "Ball"), 0), held);

        double near = 0, far = 0;
        int nears = 0, fars = 0;
        for (int i = 0; i < hair->count; ++i)
            for (int k = i + 1; k < hair->count; ++k) {
                const float apart = (pointOf(*hair, i, 0) - pointOf(*hair, k, 0)).length();
                const double other = double((pointOf(*hair, i, hair->each - 1) - pointOf(*hair, i, 0) - pointOf(*hair, k, hair->each - 1) + pointOf(*hair, k, 0)).length());
                if (apart < 0.3f)
                    near += other, ++nears;
                else if (apart > 2 && apart < 6)
                    far += other, ++fars;
            }
        near /= nears, far /= fars;
        qInfo("near %.4f, far %.4f", near, far);
        QVERIFY(near > 0 && near < 0.6 * far);

        Hair read;
        QString why;
        const Hair &told = windy.storedObjects().last().hairs[0];
        QVERIFY(hairFromJson(hairToJson(told), &read, &why));
        QCOMPARE(read, told);
        QVERIFY(!hairFromJson({{"wind", 3}}, &read, &why) && why.startsWith("wind must be"));
        QVERIFY(!hairFromJson({{"wind", QJsonArray{1, 2, 300}}}, &read, &why));
        QVERIFY(hairFromJson({{"wind", QJsonValue()}}, &read, &why) && read.wind.isNull());
    }

    // Nothing but the wind moves here: the views hear of every frame, and an open
    // shutter sees the strands go, on the traced render's side and the other's.
    void swayingAloneIsSeenAndBlurred() {
        for (const bool blows : {false, true}) {
            Backend backend;
            QVERIFY(apply(backend, "[" + ball + "," + eye + ", {'op': 'hair', 'object': 'Ball', 'strands': 500, 'length': 0.5, 'wind': " + (blows ? "[8, 0, 0]" : "[0, 0, 0]") + "}]"));
            QSignalSpy told(&backend, &Backend::dataChanged);
            backend.setCurrentFrame(20);
            QCOMPARE(told.size(), blows ? 1 : 0);
            const QVector<SceneObject> stored = backend.storedObjects();
            ShutterMoments moments(stored, shownScene(stored, 20), 20, 0.5);
            QCOMPARE(moments.mayBend(0), blows);
            const double pixels = moments.farthest(backend.timing(), 1, {800, 800}, {0, 0, 1, 1});
            QVERIFY2(blows ? pixels > 1 && pixels < 100 : pixels == 0, qPrintable(QString::number(pixels)));
        }
    }

    // Not a promise of speed, which depends on what else runs, but told.
    void howLongItTakes() {
        for (const auto &[strands, how] : QVector<QPair<int, QString>>{{20000, ""}, {20000, ", 'comb': [0, -1, 0], 'droop': 0.8, 'length': 0.5, 'clump': 0.5"},
                                                                       {20000, ", 'curl': 0.6, 'turns': 4, 'clump': 0.6, 'droop': 0.7, 'length': 0.5"}, {200000, ", 'comb': [0, -1, 0], 'clump': 0.3"}, {200000, ", 'comb': [0, -1, 0], 'clump': 0.3, 'wind': [4, 0, 0]"},
                                                                       {20000, ", 'comb': [0, -1, 0], 'droop': 0.8, 'length': 0.5, 'clump': 0.5, 'wind': [4, 0, 0]"}}) {
            Backend backend;
            QVERIFY(apply(backend, "[" + ball + "]"));
            SceneObject object = named(backend, "Ball");
            Backend other;
            QVERIFY(apply(other, "[" + ball + QString(", {'op': 'hair', 'object': 'Ball', 'strands': %1%2}]").arg(strands).arg(how)));
            object.hairs = named(other, "Ball").hairs;
            object.hairs[0].seed = 5;
            QElapsedTimer timer;
            timer.start();
            QVERIFY(hairStrands(object, 0));
            const qint64 rooted = timer.restart();
            object.mesh.vertices[0] *= 1.0001f;
            // Turned, so only the strands are made anew where they hang.
            object.rotation = {10, 0, 0};
            QVERIFY(hairStrands(object, 0));
            qInfo("%d strands%s: %lld ms the first time, %lld ms on a changed mesh", strands, qPrintable(how), rooted, timer.elapsed());
        }
    }
};

QTEST_GUILESS_MAIN(HairTests)
#include "hair_tests.moc"
