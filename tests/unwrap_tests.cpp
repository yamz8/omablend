// Unwrapping: that every shape lies flat, unfolded, at one scale, inside the
// image, with nothing over anything else.

#include <QTest>

#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "meshboolean.h"
#include "meshshape.h"
#include "modelling.h"
#include "subdivision.h"
#include "texcoords.h"
#include "unwrap.h"

namespace {
PolyMesh withSeams(PolyMesh mesh, const std::function<bool(const QVector3D &, const QVector3D &)> &isSeam) {
    Attribute seams{seamName, AttributeOn::Edge, AttributeType::Flag, {}};
    for (const MeshEdge &edge : meshEdges(mesh))
        seams.values << (isSeam(mesh.vertices[edge.a], mesh.vertices[edge.b]) ? 1.0f : 0.0f);
    mesh.attributes << seams;
    return mesh;
}

PolyMesh rolled() {
    // Both rims, and one line down the back.
    return withSeams(makePrimitive("cylinder"), [](const QVector3D &a, const QVector3D &b) {
        return a.y() == b.y() || (std::abs(a.x()) < 1e-4f && std::abs(b.x()) < 1e-4f && a.z() < 0 && b.z() < 0);
    });
}

// What is wrong with a mesh's coordinates, or nothing: every face the right
// way up and of its fair size within loose, all inside the square, and no
// spot of it under two faces.
QString wrongWith(const PolyMesh &mesh, double loose) {
    const Attribute *uv = ownTextureCoordinates(mesh);
    if (!uv || !attributesFit(mesh))
        return "no coordinates";
    for (float value : uv->values)
        if (value < 0 || value > 1)
            return "outside the image";
    QVector<double> sizes, flat;
    double all = 0, allFlat = 0;
    constexpr int side = 700;
    QVector<int> under(side * side, 0);
    qsizetype first = 0;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces.at(f);
        QPolygonF outline;
        QVector3D size;
        double area = 0;
        for (qsizetype c = 0; c < face.size(); ++c) {
            const qsizetype d = (c + 1) % face.size();
            const auto at = [&](qsizetype corner, int k) { return double(uv->values[(first + corner) * 2 + k]); };
            outline << QPointF(at(c, 0) * side, at(c, 1) * side);
            area += (at(c, 0) - at(0, 0)) * (at(d, 1) - at(0, 1)) - (at(d, 0) - at(0, 0)) * (at(c, 1) - at(0, 1));
            size += QVector3D::crossProduct(mesh.vertices[face[c]] - mesh.vertices[face[0]], mesh.vertices[face[d]] - mesh.vertices[face[0]]);
        }
        first += face.size();
        sizes << double(size.length()) / 2;
        flat << area / 2;
        all += sizes.last(), allFlat += flat.last();
        const QRectF box = outline.boundingRect();
        for (int y = int(box.top()); y <= std::min(side - 1, int(box.bottom())); ++y)
            for (int x = int(box.left()); x <= std::min(side - 1, int(box.right())); ++x)
                if (outline.containsPoint({x + 0.5, y + 0.5}, Qt::OddEvenFill) && under[y * side + x]++)
                    return QString("face %1 lies over another").arg(f);
    }
    for (int f = 0; f < sizes.size(); ++f) {
        if (sizes[f] < all / double(sizes.size()) * 1e-3)
            continue;
        const double fair = flat[f] / allFlat * all / sizes[f];
        if (fair < 1 / loose || fair > loose)
            return QString("face %1 is %2 of its size").arg(f).arg(fair);
    }
    return {};
}
} // namespace

class UnwrapTests : public QObject {
    Q_OBJECT

private slots:
    void everyShapeLiesFlat_data() {
        QTest::addColumn<PolyMesh>("mesh");
        QTest::addColumn<int>("islands"); // 0 for any number.
        QTest::addColumn<double>("loose");
        QTest::addColumn<double>("covers");
        const PolyMesh cube = makePrimitive("cube");
        QTest::newRow("cube") << cube << 6 << 1.001 << 0.6;
        QTest::newRow("plane") << makePrimitive("plane") << 1 << 1.001 << 0.95;
        QTest::newRow("sphere") << makePrimitive("sphere") << 0 << 1.2 << 0.45;
        QTest::newRow("cylinder") << makePrimitive("cylinder") << 0 << 1.001 << 0.55;
        QTest::newRow("cone") << makePrimitive("cone") << 0 << 1.001 << 0.4;
        QTest::newRow("torus") << makePrimitive("torus") << 0 << 1.2 << 0.4;
        QTest::newRow("smooth") << subdivided(cube, 3) << 6 << 1.25 << 0.5;
        // Faces of three, four and many corners in one mesh.
        QSet<MeshEdge> all;
        for (const MeshEdge &edge : meshEdges(cube))
            all.insert(edge);
        QTest::newRow("bevelled") << bevelEdges(cube, all, 0.1f, 3).mesh << 6 << 1.25 << 0.5;
        PolyMesh drill = makePrimitive("cylinder");
        for (QVector3D &v : drill.vertices)
            v *= QVector3D(0.5f, 2, 0.5f);
        QTest::newRow("drilled") << meshBoolean(cube, drill, BooleanKind::Difference).mesh << 0 << 1.01 << 0.5;
        // A spiral lies over itself seen from above, and is far longer than
        // it is wide.
        QVector<QVector3D> path;
        for (int i = 0; i < 80; ++i)
            path << QVector3D(std::cos(i * 0.3f), i * 0.03f, std::sin(i * 0.3f));
        QTest::newRow("spiral") << sweep({{-0.1, -0.02}, {0.1, -0.02}, {0.1, 0.02}, {-0.1, 0.02}}, path, false, 0).mesh << 0 << 1.2 << 0.15;
        PolyMesh rough = subdivided(cube, 4);
        quint32 seed = 1;
        for (QVector3D &v : rough.vertices) {
            seed = seed * 1664525u + 1013904223u;
            v *= 1 + float((seed >> 8) % 100) * 0.0004f;
        }
        QTest::newRow("rough") << rough << 0 << 1.6 << 0.4;
        QTest::newRow("rolled") << rolled() << 3 << 1.001 << 0.4;
        QTest::newRow("two halves") << withSeams(makePrimitive("sphere"), [](const QVector3D &a, const QVector3D &b) {
            return std::abs(a.y()) < 1e-3f && std::abs(b.y()) < 1e-3f;
        }) << 2 << 1.6 << 0.4;
        // One seam leaves a sphere no way to lie flat whole, so it is parted
        // as if there were none.
        QTest::newRow("a seam too few") << withSeams(makePrimitive("torus"), [](const QVector3D &a, const QVector3D &b) {
            return std::abs(a.z()) < 1e-4f && std::abs(b.z()) < 1e-4f && a.x() > 0 && b.x() > 0;
        }) << 0 << 1.3 << 0.35;
    }
    void everyShapeLiesFlat() {
        QFETCH(PolyMesh, mesh);
        QFETCH(int, islands);
        QFETCH(double, loose);
        QFETCH(double, covers);
        QVERIFY(!mesh.faces.isEmpty());
        const Unwrapped result = unwrapped(mesh);
        QVERIFY2(result.ok(), qPrintable(result.error));
        QCOMPARE(wrongWith(result.mesh, loose), QString());
        if (islands)
            QCOMPARE(result.islands, islands);
        QVERIFY2(result.coverage >= covers && result.coverage <= 1.0001, qPrintable(QString::number(result.coverage)));
        QVERIFY2(result.stretch >= 0.9999 && result.stretch < 1.25, qPrintable(QString::number(result.stretch)));
        // The shape is untouched, and doing it again changes nothing.
        QCOMPARE(result.mesh.vertices, mesh.vertices);
        QVERIFY(result.mesh.faces == mesh.faces);
        QVERIFY(unwrapped(result.mesh).mesh == result.mesh);
    }

    void islandsKeepApart() {
        // Two faces of a cube are never nearer than the margin asked for.
        for (float margin : {0.0f, 0.02f, 0.06f}) {
            const PolyMesh cube = unwrapped(makePrimitive("cube"), {66, margin}).mesh;
            const Attribute *uv = ownTextureCoordinates(cube);
            QRectF boxes[6];
            for (int f = 0; f < 6; ++f) {
                QPolygonF face;
                for (int c = 0; c < 4; ++c)
                    face << QPointF(uv->values[(f * 4 + c) * 2], uv->values[(f * 4 + c) * 2 + 1]);
                boxes[f] = face.boundingRect();
            }
            for (int a = 0; a < 6; ++a)
                for (int b = 0; b < a; ++b) {
                    const double x = std::max(boxes[a].left() - boxes[b].right(), boxes[b].left() - boxes[a].right());
                    const double y = std::max(boxes[a].top() - boxes[b].bottom(), boxes[b].top() - boxes[a].bottom());
                    QVERIFY2(std::max(x, y) >= margin * 0.95 - 1e-6, qPrintable(QString("%1 %2 %3").arg(margin).arg(x).arg(y)));
                }
        }
    }

    void facesWithNoSizeAreNoTrouble() {
        PolyMesh mesh = makePrimitive("cube");
        const int middle = int(mesh.vertices.size());
        const Face face = mesh.faces.at(0);
        const QVector<int> flat{face[0], face[1], middle};
        mesh.vertices << (mesh.vertices[face[0]] + mesh.vertices[face[1]]) / 2;
        mesh.faces << flat;
        const Unwrapped result = unwrapped(mesh);
        QVERIFY(result.ok());
        QCOMPARE(wrongWith(result.mesh, 1.01), QString());
        for (QVector3D &v : mesh.vertices)
            v = {};
        QVERIFY(!unwrapped(mesh).ok());
        QVERIFY(!unwrapped({}).ok());
    }

    void anUnevenScaleStretchesNothing() {
        SceneObject plank;
        plank.kind = "cube";
        plank.mesh = makePrimitive("cube");
        plank.scale = {2, 0.5f, -1};
        const Unwrapped result = unwrappedAtScale(plank);
        QVERIFY(result.ok());
        QCOMPARE(result.mesh.vertices, plank.mesh.vertices);
        PolyMesh shown = result.mesh;
        for (QVector3D &v : shown.vertices)
            v *= QVector3D(2, 0.5f, 1);
        QCOMPARE(wrongWith(shown, 1.01), QString());
        plank.scale = {1, 0, 1};
        QVERIFY(!unwrappedAtScale(plank).ok());
    }

    void theWindowMarksSeamsAndUnwraps() {
        Backend backend;
        backend.add("cylinder");
        const PolyMesh before = backend.objects()[0].mesh;
        QVERIFY(!backend.unwrap()); // Not in edit mode.
        backend.setEditing(true);
        backend.setElementMode("edge");
        QVERIFY(!backend.toggleSeams());
        backend.selectElement(0);
        backend.selectElement(5, true);
        QVERIFY(backend.toggleSeams());
        QCOMPARE(attributeNamed(backend.objects()[0].mesh, "seam")->values.count(1), 2);
        // One of them again unmarks it, both together marks both.
        backend.selectElement(0);
        QVERIFY(backend.toggleSeams());
        QCOMPARE(attributeNamed(backend.objects()[0].mesh, "seam")->values.count(1), 1);
        backend.selectElement(5);
        QVERIFY(backend.toggleSeams());
        QVERIFY(backend.objects()[0].mesh == before);
        QVERIFY(backend.unwrap());
        QCOMPARE(wrongWith(backend.objects()[0].mesh, 1.01), QString());
        backend.undo();
        QVERIFY(backend.objects()[0].mesh == before);
    }
};

QTEST_MAIN(UnwrapTests)
#include "unwrap_tests.moc"
