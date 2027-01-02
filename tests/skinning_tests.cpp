// Weights found from where bones lie in a mesh, the ways to change them, and
// points moved by them: shapes whose answer is known, and the meshes that bone
// heat is known to fail on. Nothing here needs a window or a scene.

#include <QElapsedTimer>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <functional>

#include "boneweights.h"
#include "meshes.h"
#include "skinning.h"
#include "subdivision.h"

namespace {
constexpr float pi = 3.14159265358979f;

// A tube along y from y0 to y1, closed by a fan at each end unless open.
PolyMesh tube(float radius, float y0, float y1, int around, int rings, bool open = false, const QVector3D &at = {}) {
    PolyMesh mesh;
    for (int r = 0; r <= rings; ++r)
        for (int a = 0; a < around; ++a) {
            const float angle = 2 * pi * a / around;
            mesh.vertices << at + QVector3D(radius * std::cos(angle), y0 + (y1 - y0) * r / rings, radius * std::sin(angle));
        }
    for (int r = 0; r < rings; ++r)
        for (int a = 0; a < around; ++a) {
            const int b = (a + 1) % around, low = r * around, high = low + around;
            mesh.faces << QVector<int>{low + a, high + a, high + b, low + b};
        }
    if (!open) {
        const int bottom = int(mesh.vertices.size()), top = bottom + 1, last = rings * around;
        mesh.vertices << at + QVector3D(0, y0, 0) << at + QVector3D(0, y1, 0);
        for (int a = 0; a < around; ++a) {
            const int b = (a + 1) % around;
            mesh.faces << QVector<int>{bottom, a, b} << QVector<int>{top, last + b, last + a};
        }
    }
    return mesh;
}

PolyMesh joined(PolyMesh a, const PolyMesh &b) {
    const int by = int(a.vertices.size());
    a.vertices += b.vertices;
    for (QVector<int> face : b.faces) {
        for (int &corner : face)
            corner += by;
        a.faces << face;
    }
    return a;
}

// Every face with corners of its own, as a file without an index has them.
PolyMesh takenApart(const PolyMesh &mesh) {
    PolyMesh apart;
    for (const Face face : mesh.faces) {
        QVector<int> own;
        for (int corner : face) {
            own << int(apart.vertices.size());
            apart.vertices << mesh.vertices.at(corner);
        }
        apart.faces << own;
    }
    return apart;
}

float weightOf(const SkinWeights &weights, qsizetype point, int bone) {
    float sum = 0;
    for (size_t k = 0; k < mostInfluences; ++k)
        if (weights.bones.at(point)[k] == bone)
            sum += weights.weights.at(point)[k];
    return sum;
}

// What is wrong with weights as such, or nothing: each point's in order, 1 in
// all, of bones there are, none twice.
QString wrongWith(const SkinWeights &weights, qsizetype points, qsizetype bones) {
    if (weights.bones.size() != points || weights.weights.size() != points)
        return QString("%1 and %2 for %3 points").arg(weights.bones.size()).arg(weights.weights.size()).arg(points);
    for (qsizetype i = 0; i < points; ++i) {
        float sum = 0, before = 2;
        for (size_t k = 0; k < mostInfluences; ++k) {
            const float w = weights.weights.at(i)[k];
            const int bone = weights.bones.at(i)[k];
            if (!(w >= 0) || w > before || bone >= bones || (w == 0 && bone != 0))
                return QString("point %1 has bone %2 with %3 after %4").arg(i).arg(bone).arg(w).arg(before);
            for (size_t other = 0; other < k && w > 0; ++other)
                if (weights.bones.at(i)[other] == bone)
                    return QString("point %1 has bone %2 twice").arg(i).arg(bone);
            before = w;
            sum += w;
        }
        if (std::abs(sum - 1) > 1e-5f)
            return QString("point %1 has %2 in all").arg(i).arg(sum);
    }
    return {};
}
#define VERIFY_SOUND(result, mesh, bones)                                                                              \
    do {                                                                                                               \
        QVERIFY2((result).ok(), qPrintable((result).error));                                                           \
        const QString wrong = wrongWith((result).weights, (mesh).vertices.size(), (bones).size());                      \
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));                                                                  \
    } while (false)

// The largest difference between any bone's weights at any point.
float farthest(const SkinWeights &a, const SkinWeights &b, int bones) {
    float most = 0;
    for (qsizetype i = 0; i < a.size(); ++i)
        for (int bone = 0; bone < bones; ++bone)
            most = std::max(most, std::abs(weightOf(a, i, bone) - weightOf(b, i, bone)));
    return most;
}

float farthest(const QVector<QVector3D> &a, const QVector<QVector3D> &b) {
    float most = 0;
    for (qsizetype i = 0; i < a.size(); ++i)
        most = std::max(most, (a.at(i) - b.at(i)).length());
    return most;
}

float volumeOf(const PolyMesh &mesh, const QVector<QVector3D> &points) {
    double six = 0;
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (const auto &t : faceTriangles(mesh, f))
            six += double(QVector3D::dotProduct(points.at(t[0]), QVector3D::crossProduct(points.at(t[1]), points.at(t[2]))));
    return float(six / 6);
}

PolyMesh scaled(PolyMesh mesh, float by, const QVector3D &move) {
    for (QVector3D &p : mesh.vertices)
        p = p * by + move;
    return mesh;
}

const QVector<BoneSegment> twoBones{{{0, -1, 0}, {0, 0, 0}}, {{0, 0, 0}, {0, 1, 0}}};
} // namespace

class SkinningTests : public QObject {
    Q_OBJECT

private slots:
    void aTubeOfTwoBonesIsSharedEvenly() {
        const int around = 16, rings = 40;
        const PolyMesh mesh = tube(0.2f, -1, 1, around, rings);
        const WeightResult result = automaticWeights(mesh, twoBones);
        VERIFY_SOUND(result, mesh, twoBones);
        QVERIFY(result.unreached.isEmpty());
        for (int r = 0; r <= rings; ++r)
            for (int a = 0; a < around; ++a) {
                const int point = r * around + a;
                const float upper = weightOf(result.weights, point, 1);
                // The same all round, and turned over on the other half.
                QVERIFY(std::abs(upper - weightOf(result.weights, r * around, 1)) < 1e-3f);
                QVERIFY(std::abs(upper - weightOf(result.weights, (rings - r) * around + a, 0)) < 1e-3f);
                if (r > 0)
                    QVERIFY(upper >= weightOf(result.weights, point - around, 1) - 1e-5f);
            }
        QVERIFY(std::abs(weightOf(result.weights, rings / 2 * around, 1) - 0.5f) < 1e-3f);
        QCOMPARE(weightOf(result.weights, 0, 0), 1.0f);
        QCOMPARE(weightOf(result.weights, rings * around, 1), 1.0f);
    }

    // A heel is as near to where the shin ends as to where the foot begins. It is the foot's.
    void aHeelGoesWithTheFoot() {
        const int around = 16, rings = 26;
        const PolyMesh mesh = tube(0.1f, -0.1f, 1, around, rings);
        const WeightResult result = automaticWeights(mesh, {{{0, 1, 0}, {0, 0, 0}}, {{0, 0, 0}, {0, -0.02f, 0.09f}}});
        for (qsizetype p = 0; p < mesh.vertices.size(); ++p)
            if (mesh.vertices[p].y() < -0.05f)
                QVERIFY2(weightOf(result.weights, int(p), 1) > 0.7f, qPrintable(QString("%1 %2: %3").arg(mesh.vertices[p].y()).arg(mesh.vertices[p].z()).arg(weightOf(result.weights, int(p), 1))));
    }

    // On an endless tube the warmth is w'' = 4 (w - p) / r^2, whose answer is
    // 1 - exp(-2 y / r) / 2 above the joint.
    void theWarmthIsWhatTheEquationSays() {
        const int around = 48, rings = 400;
        const float radius = 0.1f;
        const PolyMesh mesh = tube(radius, -1, 1, around, rings, true);
        WeightOptions options;
        options.least = 0;
        const WeightResult result = automaticWeights(mesh, twoBones, options);
        VERIFY_SOUND(result, mesh, twoBones);
        for (int r = rings / 2; r <= rings * 3 / 4; ++r) {
            const float y = -1 + 2.0f * r / rings;
            QVERIFY2(std::abs(weightOf(result.weights, r * around, 1) - (1 - std::exp(-2 * y / radius) / 2)) < 0.004f, qPrintable(QString::number(y)));
        }
        // Four times the heat is a joint half as wide.
        options.heat = 4;
        const WeightResult tight = automaticWeights(mesh, twoBones, options);
        const int ring = rings / 2 + 10;
        QVERIFY(std::abs(weightOf(tight.weights, ring * around, 1) - (1 - std::exp(-4 * 0.05f / radius) / 2)) < 0.006f);
    }

    void oneLegDoesNotPullTheOther() {
        // Two legs a hair apart, and a hip across both. The bones of the left lie
        // far from the middle of it, so that much of it is nearer to the right's.
        PolyMesh mesh = joined(tube(0.2f, -2, 0, 24, 40, false, {-0.205f, 0, 0}), tube(0.2f, -2, 0, 24, 40, false, {0.205f, 0, 0}));
        const QVector<BoneSegment> bones{{{-0.36f, 0, 0}, {-0.36f, -2, 0}}, {{0.02f, 0, 0}, {0.02f, -2, 0}}};
        const WeightResult result = automaticWeights(mesh, bones);
        VERIFY_SOUND(result, mesh, bones);
        const int half = int(mesh.vertices.size()) / 2;
        int nearer = 0;
        for (int i = 0; i < half; ++i) {
            const float x = mesh.vertices.at(i).x();
            nearer += std::abs(x + 0.36f) > std::abs(x - 0.02f);
            QVERIFY2(weightOf(result.weights, i, 1) == 0, qPrintable(QString("%1 at x %2").arg(weightOf(result.weights, i, 1)).arg(x)));
            QCOMPARE(weightOf(result.weights, half + i, 0), 0.0f);
        }
        QVERIFY(nearer > 100);
    }

    void looseParts() {
        // A small ball sunk in the tube, a button outside it, and one far away.
        const PolyMesh body = tube(0.2f, -1, 1, 24, 40);
        PolyMesh ball = makePrimitive("sphere");
        const PolyMesh button = scaled(ball, 0.03f, {0.22f, 0.5f, 0});
        const PolyMesh mesh = joined(joined(body, button), scaled(ball, 0.05f, {5, 1, 0}));
        const WeightResult result = automaticWeights(mesh, twoBones);
        VERIFY_SOUND(result, mesh, twoBones);
        // Nothing of the button is without weight, and it goes with what is under it.
        for (qsizetype i = body.vertices.size(); i < mesh.vertices.size(); ++i)
            QVERIFY2(weightOf(result.weights, i, 1) > 0.9f, qPrintable(QString::number(i)));
        // The body itself doesn't know of them.
        const WeightResult alone = automaticWeights(body, twoBones);
        for (qsizetype i = 0; i < body.vertices.size(); ++i)
            QVERIFY(std::abs(weightOf(alone.weights, i, 1) - weightOf(result.weights, i, 1)) < 1e-3f);
    }

    void aShellNoBoneSeesTakesAfterWhatIsUnderIt() {
        // A thick sleeve all round the joint: two walls and rims, none of it with
        // a clear way to the bones through the arm's own skin.
        const PolyMesh arm = tube(0.2f, -1, 1, 32, 60);
        PolyMesh sleeve = joined(tube(0.25f, -0.5f, 0.5f, 32, 30, true), tube(0.22f, -0.5f, 0.5f, 32, 30, true));
        const int inner = 32 * 31;
        for (int f = 32 * 30; f < sleeve.faces.size(); ++f) {
            QVector<int> face = sleeve.faces.at(f);
            std::reverse(face.begin(), face.end());
            sleeve.faces[f] = face;
        }
        for (int a = 0; a < 32; ++a) {
            const int b = (a + 1) % 32, top = 32 * 30;
            sleeve.faces << QVector<int>{a, b, inner + b, inner + a} << QVector<int>{top + b, top + a, inner + top + a, inner + top + b};
        }
        const PolyMesh mesh = joined(arm, sleeve);
        const WeightResult result = automaticWeights(mesh, twoBones);
        VERIFY_SOUND(result, mesh, twoBones);
        QCOMPARE(result.unreached.size(), sleeve.vertices.size());
        QCOMPARE(result.unreached.first(), int(arm.vertices.size()));
        for (int r = 0; r <= 30; ++r) {
            const float on = weightOf(result.weights, arm.vertices.size() + r * 32, 1);
            const float under = weightOf(result.weights, (15 + r) * 32, 1);
            QVERIFY2(std::abs(on - under) < 0.02f, qPrintable(QString("%1 over %2").arg(on).arg(under)));
        }
    }

    void nothingSeesAnyBone() {
        // Bones in the middle of a ball in a ball in a ball: only the outermost is given.
        PolyMesh ball = makePrimitive("sphere");
        const PolyMesh mesh = joined(joined(scaled(ball, 1, {}), scaled(ball, 0.8f, {})), scaled(ball, 0.6f, {}));
        const QVector<BoneSegment> bones{{{-2, 0, 0}, {-3, 0, 0}}, {{2, 0, 0}, {3, 0, 0}}};
        VERIFY_SOUND(automaticWeights(mesh, bones), mesh, bones);
        VERIFY_SOUND(automaticWeights(mesh, twoBones), mesh, twoBones);
    }

    void anOpenMesh() {
        const PolyMesh closed = tube(0.2f, -1, 1, 24, 40), open = tube(0.2f, -1, 1, 24, 40, true);
        const WeightResult result = automaticWeights(open, twoBones), whole = automaticWeights(closed, twoBones);
        VERIFY_SOUND(result, open, twoBones);
        for (qsizetype i = 0; i < open.vertices.size(); ++i)
            QVERIFY(std::abs(weightOf(result.weights, i, 1) - weightOf(whole.weights, i, 1)) < 0.01f);
        // A single sheet, with the bones over it.
        PolyMesh sheet;
        for (int y = 0; y <= 20; ++y)
            for (int x = 0; x <= 20; ++x)
                sheet.vertices << QVector3D(x / 10.0f - 1, y / 10.0f - 1, -0.1f);
        for (int y = 0; y < 20; ++y)
            for (int x = 0; x < 20; ++x)
                sheet.faces << QVector<int>{y * 21 + x, y * 21 + x + 1, y * 21 + x + 22, y * 21 + x + 21};
        const WeightResult flat = automaticWeights(sheet, twoBones);
        VERIFY_SOUND(flat, sheet, twoBones);
        QVERIFY(flat.unreached.isEmpty());
        QVERIFY(std::abs(weightOf(flat.weights, 10 * 21 + 10, 0) - 0.5f) < 1e-3f);
        QVERIFY(weightOf(flat.weights, 10, 0) > 0.99f);
    }

    void aMeshTakenApartHasTheSameWeights() {
        const PolyMesh mesh = tube(0.2f, -1, 1, 24, 40), apart = takenApart(mesh);
        const WeightResult whole = automaticWeights(mesh, twoBones), pieces = automaticWeights(apart, twoBones);
        VERIFY_SOUND(pieces, apart, twoBones);
        int at = 0;
        for (const Face face : mesh.faces)
            for (int corner : face)
                QVERIFY(std::abs(weightOf(whole.weights, corner, 1) - weightOf(pieces.weights, at++, 1)) < 1e-3f);
    }

    void badlyMadeMeshes_data() {
        QTest::addColumn<PolyMesh>("mesh");
        const PolyMesh body = tube(0.2f, -1, 1, 16, 20);
        PolyMesh fin = body;
        // A wall standing on the body along an edge of each ring: edges of three faces.
        const int from = int(fin.vertices.size());
        for (int r = 0; r <= 20; ++r)
            fin.vertices << QVector3D(0.5f, -1 + r / 10.0f, 0);
        for (int r = 0; r < 20; ++r)
            fin.faces << QVector<int>{r * 16, (r + 1) * 16, from + r + 1, from + r};
        QTest::newRow("edges of three faces") << fin;
        QTest::newRow("crossing itself") << joined(body, scaled(body, 1, {0.1f, 0.3f, 0}));
        PolyMesh twice = joined(body, body);
        QTest::newRow("twice in one place") << twice;
        PolyMesh turned = body;
        for (int f = 0; f < turned.faces.size(); f += 3) {
            QVector<int> face = turned.faces.at(f);
            std::reverse(face.begin(), face.end());
            turned.faces[f] = face;
        }
        QTest::newRow("faces every way") << turned;
        PolyMesh flat = body;
        for (QVector3D &p : flat.vertices)
            p.setX(0), p.setZ(0);
        QTest::newRow("no area at all") << flat;
        PolyMesh needles = body;
        for (int i = 16; i < 16 * 20; ++i)
            needles.vertices[i].setY(std::round(needles.vertices.at(i).y() * 3) / 3 + i % 2 * 1e-7f);
        QTest::newRow("needles and points in one place") << needles;
        PolyMesh loose = body;
        loose.vertices << QVector3D(0.1f, 0.4f, 0) << QVector3D(7, 0, 0);
        loose.faces << QVector<int>{3, 3, 4};
        QTest::newRow("points without faces") << loose;
        PolyMesh fan;
        fan.vertices << QVector3D(0, 1, 0);
        for (int i = 0; i < 3000; ++i)
            fan.vertices << QVector3D(std::cos(2 * pi * i / 3000), 0, std::sin(2 * pi * i / 3000));
        for (int i = 0; i < 3000; ++i)
            fan.faces << QVector<int>{0, 1 + (i + 1) % 3000, 1 + i};
        QTest::newRow("a point of 3000 faces") << fan;
        PolyMesh strips;
        for (int i = 0; i < 400; ++i) {
            const float x = std::sin(i * 12.9898f), y = std::sin(i * 78.233f), z = std::sin(i * 37.719f);
            strips.vertices << QVector3D(x, y, z);
        }
        for (int i = 0; i < 1500; ++i)
            strips.faces << QVector<int>{i * 7 % 400, (i * 13 + 1) % 400, (i * 31 + 2) % 400};
        QTest::newRow("a tangle") << strips;
    }
    void badlyMadeMeshes() {
        QFETCH(PolyMesh, mesh);
        const WeightResult result = automaticWeights(mesh, twoBones);
        VERIFY_SOUND(result, mesh, twoBones);
        QCOMPARE(automaticWeights(mesh, twoBones).weights, result.weights);
        VERIFY_SOUND(automaticWeights(mesh, {{{0.3f, 0.2f, 0}, {0.3f, 0.2f, 0}}, {{9, 9, 9}, {9, 8, 9}}}), mesh, twoBones);
    }

    void aSinglePoint() {
        PolyMesh mesh;
        mesh.vertices << QVector3D(0.3f, 0.7f, 0);
        const WeightResult result = automaticWeights(mesh, twoBones);
        VERIFY_SOUND(result, mesh, twoBones);
        QCOMPARE(weightOf(result.weights, 0, 1), 1.0f);
        const WeightResult none = automaticWeights(PolyMesh(), twoBones);
        QVERIFY(none.ok() && none.weights.isEmpty());
    }

    void bonesInOnePlaceShareEvenly() {
        const PolyMesh mesh = tube(0.2f, -1, 1, 16, 20);
        QVector<BoneSegment> bones{twoBones.at(0), twoBones.at(1), twoBones.at(1)};
        const WeightResult result = automaticWeights(mesh, bones), plain = automaticWeights(mesh, twoBones);
        VERIFY_SOUND(result, mesh, bones);
        for (qsizetype i = 0; i < mesh.vertices.size(); ++i)
            QVERIFY(std::abs(weightOf(result.weights, i, 1) - weightOf(result.weights, i, 2)) < 1e-5f);
        QVERIFY(std::abs(weightOf(result.weights, 20 * 16, 1) - 0.5f) < 1e-4f);
        QVERIFY(weightOf(plain.weights, 20 * 16, 1) == 1);
        // More of them than can hold a point.
        const QVector<BoneSegment> many(9, twoBones.at(0));
        const WeightResult crowd = automaticWeights(mesh, many);
        VERIFY_SOUND(crowd, mesh, many);
        QCOMPARE(crowd.weights.weights.at(5)[3], 0.25f);
    }

    void bonesOfNoLengthAndThickOnes() {
        const PolyMesh mesh = tube(0.2f, -1, 1, 16, 40);
        QVector<BoneSegment> dots{{{0, -0.5f, 0}, {0, -0.5f, 0}}, {{0, 0.5f, 0}, {0, 0.5f, 0}}};
        const WeightResult result = automaticWeights(mesh, dots);
        VERIFY_SOUND(result, mesh, dots);
        QVERIFY(std::abs(weightOf(result.weights, 20 * 16, 1) - 0.5f) < 1e-3f);
        QVERIFY(weightOf(result.weights, 30 * 16, 1) > 0.85f);
        // A thick bone reaches past the middle, and holds whole what is in it.
        dots[0].radius = 0.6f;
        const WeightResult thick = automaticWeights(mesh, dots);
        VERIFY_SOUND(thick, mesh, dots);
        QVERIFY(weightOf(thick.weights, 20 * 16, 0) > 0.9f);
        QCOMPARE(weightOf(thick.weights, 10 * 16, 0), 1.0f);
    }

    void bonesOutsideTheMesh() {
        const PolyMesh mesh = tube(0.2f, -1, 1, 16, 40);
        const QVector<BoneSegment> bones{{{3, -1, 0}, {3, 0, 0}}, {{3, 0, 0}, {3, 1, 0}}};
        const WeightResult result = automaticWeights(mesh, bones);
        VERIFY_SOUND(result, mesh, bones);
        QVERIFY(weightOf(result.weights, 0, 0) > weightOf(result.weights, 40 * 16, 0));
        QVERIFY(std::abs(weightOf(result.weights, 20 * 16, 0) - 0.5f) < 1e-2f);
    }

    void sizeAndPlaceMakeNoDifference() {
        const PolyMesh mesh = joined(tube(0.2f, -1, 1, 24, 30), scaled(makePrimitive("sphere"), 0.04f, {0.23f, 0, 0}));
        const WeightResult plain = automaticWeights(mesh, twoBones);
        for (float by : {0.001f, 0.37f, 1000.0f}) {
            const QVector3D move = QVector3D(3, -2, 1) * by;
            QVector<BoneSegment> bones;
            for (const BoneSegment &bone : twoBones)
                bones << BoneSegment{bone.head * by + move, bone.tail * by + move};
            const PolyMesh other = scaled(mesh, by, move);
            const WeightResult result = automaticWeights(other, bones);
            VERIFY_SOUND(result, other, bones);
            const float off = farthest(result.weights, plain.weights, 2);
            QVERIFY2(off < 2e-3f, qPrintable(QString("%1 at %2").arg(off).arg(by)));
        }
    }

    void howItIsCutMakesNoDifference() {
        // The same tube in triangles, by either diagonal.
        const PolyMesh quads = tube(0.2f, -1, 1, 12, 60);
        PolyMesh one = quads, other = quads;
        one.faces.clear();
        other.faces.clear();
        for (const Face f : quads.faces) {
            if (f.size() == 3) {
                one.faces << f;
                other.faces << f;
                continue;
            }
            one.faces << QVector<int>{f[0], f[1], f[2]} << QVector<int>{f[0], f[2], f[3]};
            other.faces << QVector<int>{f[1], f[2], f[3]} << QVector<int>{f[1], f[3], f[0]};
        }
        const SkinWeights a = automaticWeights(one, twoBones).weights, b = automaticWeights(other, twoBones).weights;
        QVERIFY2(farthest(a, b, 2) < 1e-3f, qPrintable(QString::number(farthest(a, b, 2))));
    }

    void whatCannotBeWeightedIsSaid() {
        const PolyMesh mesh = makePrimitive("cube");
        QVERIFY(!automaticWeights(mesh, {}).ok());
        QVERIFY(!automaticWeights(mesh, {{{NAN, 0, 0}, {0, 1, 0}}}).ok());
        PolyMesh broken = mesh;
        broken.vertices[2].setX(INFINITY);
        QVERIFY(automaticWeights(broken, twoBones).error.contains("point 2"));
        broken = mesh;
        broken.faces << QVector<int>{0, 1, 99};
        QVERIFY(!automaticWeights(broken, twoBones).ok());
    }

    void limitingAndNormalising() {
        const SkinWeights weights = limited({{{7, 0.1f}, {3, 0.4f}, {9, 0.2f}, {3, 0.4f}, {1, 0.3f}, {2, 0.05f}},
                                             {},
                                             {{4, -1}, {5, NAN}, {-1, 1}, {70000, 1}, {6, 0.25f}}});
        QCOMPARE(weights.bones.at(0), (std::array<quint16, 4>{3, 1, 9, 7}));
        QVERIFY(std::abs(weights.weights.at(0)[0] - 0.8f / 1.4f) < 1e-6f);
        QCOMPARE(weights.weights.at(1), (std::array<float, 4>{}));
        QCOMPARE(weights.bones.at(2)[0], quint16(6));
        QCOMPARE(weights.weights.at(2), (std::array<float, 4>{1, 0, 0, 0}));
        SkinWeights rough;
        rough.bones << std::array<quint16, 4>{1, 2, 1, 8} << std::array<quint16, 4>{};
        rough.weights << std::array<float, 4>{1, 5, 2, 0} << std::array<float, 4>{};
        const SkinWeights even = normalised(rough);
        QCOMPARE(even.bones.at(0), (std::array<quint16, 4>{2, 1, 0, 0}));
        QCOMPARE(even.weights.at(0), (std::array<float, 4>{0.625f, 0.375f, 0, 0}));
        QCOMPARE(even.weights.at(1), (std::array<float, 4>{}));
    }

    void smoothing() {
        const PolyMesh mesh = tube(0.2f, -1, 1, 8, 10);
        QVector<QVector<Influence>> sharp;
        for (const QVector3D &p : mesh.vertices)
            sharp << QVector<Influence>{{p.y() > 0.01f ? 1 : 0, 1}};
        const SkinWeights before = limited(sharp), once = smoothed(mesh, before, 1);
        // Two beside it in its ring, one ring above and one below.
        QCOMPARE(weightOf(once, 5 * 8, 1), 0.25f);
        QCOMPARE(weightOf(once, 6 * 8, 0), 0.25f);
        QCOMPARE(weightOf(once, 8 * 8, 1), 1.0f);
        const SkinWeights one = smoothed(mesh, before, 0.5f, 3, {5 * 8});
        QVERIFY(weightOf(one, 5 * 8, 1) > 0);
        QCOMPARE(weightOf(one, 5 * 8 + 1, 1), 0.0f);
        const SkinWeights many = smoothed(mesh, before, 0.5f, 50);
        const QString wrong = wrongWith(many, mesh.vertices.size(), 2);
        QVERIFY2(wrong.isEmpty(), qPrintable(wrong));
        QVERIFY(weightOf(many, 0, 1) > 0.01f);
        QCOMPARE(smoothed(mesh, before, 0), before);
    }

    void mirroring() {
        PolyMesh mesh = joined(tube(0.2f, -1, 1, 16, 20, false, {-1, 0, 0}), tube(0.2f, -1, 1, 16, 20, false, {1, 0, 0}));
        mesh.vertices << QVector3D(0, 0, 0);
        const int half = int(mesh.vertices.size()) / 2;
        const QVector<BoneSegment> bones{{{1, -1, 0}, {1, 0, 0}}, {{1, 0, 0}, {1, 1, 0}}, {{-1, -1, 0}, {-1, 0, 0}}, {{-1, 0, 0}, {-1, 1, 0}}};
        const SkinWeights whole = automaticWeights(mesh, bones).weights;
        SkinWeights oneSided = whole;
        for (int i = 0; i < half; ++i) {
            oneSided.bones[i] = {1};
            oneSided.weights[i] = {1};
        }
        oneSided.bones[half * 2] = {0};
        oneSided.weights[half * 2] = {1};
        const SkinWeights result = mirrored(mesh, oneSided, 0, {2, 3, 0, 1});
        for (int i = 0; i < half; ++i)
            for (int bone = 0; bone < 4; ++bone)
                QVERIFY(std::abs(weightOf(result, i, bone) - weightOf(whole, i, bone)) < 2e-3f);
        for (int i = half; i < 2 * half; ++i)
            QCOMPARE(result.weights.at(i), oneSided.weights.at(i));
        // The one on the plane is as much the one's as the other's.
        QCOMPARE(weightOf(result, 2 * half, 0), 0.5f);
        QCOMPARE(weightOf(result, 2 * half, 2), 0.5f);
        // The other way, what was made of the one side goes over the other.
        const SkinWeights back = mirrored(mesh, oneSided, 0, {2, 3, 0, 1}, false);
        QCOMPARE(weightOf(back, half + 3, 3), 1.0f);
        // Across its own middle, a body finer on one side than on the other.
        const PolyMesh ball = makePrimitive("sphere");
        QVector<QVector<Influence>> by;
        for (const QVector3D &p : ball.vertices)
            by << QVector<Influence>{{p.x() > 0 ? 0 : 2, 0.5f + p.y()}, {1, 0.5f - p.y()}};
        const SkinWeights even = mirrored(ball, limited(by), 0, {2, 1, 0});
        for (qsizetype i = 0; i < ball.vertices.size(); ++i)
            if (ball.vertices.at(i).x() < -1e-3f)
                QVERIFY(std::abs(weightOf(even, i, 2) - (0.5f + ball.vertices.at(i).y())) < 1e-3f && weightOf(even, i, 0) == 0);
    }

    void bonesMovedTogetherMoveTheMeshWhole() {
        const PolyMesh mesh = tube(0.2f, -1, 1, 16, 20);
        const SkinWeights weights = automaticWeights(mesh, twoBones).weights;
        QMatrix4x4 all;
        all.translate(3, -1, 2);
        all.rotate(200, {1, 2, -0.5f});
        QVector<QVector3D> wanted;
        for (const QVector3D &p : mesh.vertices)
            wanted << all.map(p);
        for (SkinMethod method : {SkinMethod::Linear, SkinMethod::DualQuaternion}) {
            QVERIFY(farthest(skinned(mesh.vertices, weights, {all, all}, method), wanted) < 3e-6f);
            QVERIFY(farthest(skinned(mesh.vertices, weights, {{}, {}}, method), mesh.vertices) < 1e-6f);
        }
    }

    void eachBoneMovesItsOwnAsItsMatrixSays() {
        // Whatever the matrix: scaled, sheared, mirrored or flat, both ways agree
        // where a point has one bone.
        QVector<QMatrix4x4> bones(5);
        bones[0].rotate(180, {0, 1, 0});
        bones[1].translate(1, 2, 3);
        bones[1].rotate(70, {1, 1, 0});
        bones[1].scale(2, 0.5f, 1);
        bones[2].scale(-1, 1, 1);
        bones[2].rotate(30, {0, 0, 1});
        bones[3].rotate(45, {0, 1, 0});
        bones[3].scale(1, 0, 1);
        bones[4](0, 1) = 0.7f;
        QVector<QVector3D> points, wanted;
        QVector<QVector<Influence>> by;
        for (int i = 0; i < 100; ++i) {
            points << QVector3D(std::sin(i * 1.3f), std::sin(i * 2.7f), std::sin(i * 3.9f));
            by << QVector<Influence>{{i % 5, 1}};
            wanted << bones.at(i % 5).map(points.last());
        }
        QVERIFY(farthest(skinned(points, limited(by), bones, SkinMethod::Linear), wanted) < 2e-6f);
        QVERIFY(farthest(skinned(points, limited(by), bones, SkinMethod::DualQuaternion), wanted) < 4e-6f);
    }

    void whatNothingHoldsStays() {
        const QVector<QVector3D> points{{1, 2, 3}, {4, 5, 6}, {7, 8, 9}};
        QMatrix4x4 move;
        move.translate(10, 0, 0);
        const SkinWeights weights = limited({{}, {{5, 1}}});
        for (SkinMethod method : {SkinMethod::Linear, SkinMethod::DualQuaternion}) {
            QCOMPARE(skinned(points, weights, {move}, method), points);
            QCOMPARE(skinned(points, limited({{{0, 1}}}), {move}, method).at(0), QVector3D(11, 2, 3));
            QCOMPARE(skinned(points, {}, {move}, method), points);
            QVERIFY(skinned({}, weights, {move}, method).isEmpty());
        }
    }

    void aTwistKeepsItsVolumeByDualQuaternions() {
        const PolyMesh mesh = tube(0.2f, -1, 1, 32, 80);
        const SkinWeights weights = automaticWeights(mesh, twoBones).weights;
        QMatrix4x4 twist;
        twist.rotate(170, {0, 1, 0});
        const float before = volumeOf(mesh, mesh.vertices);
        const float linear = volumeOf(mesh, skinned(mesh.vertices, weights, {{}, twist}, SkinMethod::Linear)) / before;
        const QVector<QVector3D> turned = skinned(mesh.vertices, weights, {{}, twist}, SkinMethod::DualQuaternion);
        const float dual = volumeOf(mesh, turned) / before;
        qInfo("volume kept: linear %.3f, dual quaternion %.3f", double(linear), double(dual));
        QVERIFY(linear < 0.9f);
        QVERIFY(dual > 0.97f && dual < 1.001f);
        // Every point is as far from the axis as it was; linear pinches the joint.
        for (int i = 0; i < 81 * 32; ++i)
            QVERIFY(std::abs(std::hypot(turned.at(i).x(), turned.at(i).z()) - 0.2f) < 1e-5f);
    }

    // Not held to a time, as the machine may be busy with other things, but
    // to a wide bound that only something gone very wrong would pass.
    void howLongItTakes() {
        for (const auto &[around, rings, count] : {std::array<int, 3>{50, 200, 20}, std::array<int, 3>{250, 400, 60}}) {
            PolyMesh mesh = tube(0.2f, -1, 1, around, rings);
            for (QVector3D &p : mesh.vertices) {
                const float wide = 1 + 0.3f * std::sin(9 * p.y()) + 0.1f * std::sin(40 * p.x());
                p = {p.x() * wide, p.y(), p.z() * wide};
            }
            QVector<BoneSegment> bones;
            for (int b = 0; b < count; ++b)
                bones << BoneSegment{{0, -1 + 2.0f * b / count, 0}, {0, -1 + 2.0f * (b + 1) / count, 0}};
            QElapsedTimer timer;
            timer.start();
            const WeightResult result = automaticWeights(mesh, bones);
            const qint64 took = timer.elapsed();
            VERIFY_SOUND(result, mesh, bones);
            qInfo("%lld points and %d bones: %lld ms", qlonglong(mesh.vertices.size()), count, qlonglong(took));
            QVERIFY(took < 30000);
        }
        const int count = 1000000;
        QVector<QVector3D> points(count);
        SkinWeights weights;
        weights.bones.resize(count);
        weights.weights.resize(count);
        for (int i = 0; i < count; ++i) {
            points[i] = {std::sin(float(i)), i * 1e-6f, std::cos(float(i))};
            const quint16 bone = quint16(i / 17000);
            weights.bones[i] = {bone, quint16(bone + 1), quint16(bone + 2), quint16(bone + 3)};
            weights.weights[i] = {0.4f, 0.3f, 0.2f, 0.1f};
        }
        QVector<QMatrix4x4> bones(64);
        for (int b = 0; b < 64; ++b)
            bones[b].rotate(b, {0, 1, 0});
        for (SkinMethod method : {SkinMethod::Linear, SkinMethod::DualQuaternion}) {
            qint64 best = std::numeric_limits<qint64>::max();
            for (int i = 0; i < 10; ++i) {
                QElapsedTimer timer;
                timer.start();
                const QVector<QVector3D> moved = skinned(points, weights, bones, method);
                best = std::min(best, timer.nsecsElapsed());
                QCOMPARE(moved.size(), points.size());
            }
            qInfo("%d points moved, %s: %.1f ms", count, method == SkinMethod::Linear ? "linear" : "dual quaternion", double(best) / 1e6);
            QVERIFY(best < 5e9);
        }
    }
};

QTEST_APPLESS_MAIN(SkinningTests)
#include "skinning_tests.moc"
