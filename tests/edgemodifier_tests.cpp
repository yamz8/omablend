// Bevel and Solidify as modifiers: the shapes they make, and how a scene
// keeps, changes, describes and saves them.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "describe.h"
#include "edgemodifiers.h"
#include "meshboolean.h"
#include "meshedit.h"
#include "meshes.h"
#include "meshshape.h"
#include "modifiers.h"
#include "sceneops.h"

namespace {

const double Pi = 3.14159265358979323846;

QString run(Backend &backend, QByteArray ops, QJsonArray *results = nullptr) {
    QJsonArray own;
    QString error;
    int failed = -1;
    const QJsonDocument document = QJsonDocument::fromJson(ops.replace('\'', '"'));
    if (!document.isArray())
        return "not JSON";
    return applyOps(backend, document.array(), results ? results : &own, &error, &failed) ? QString() : error.isEmpty() ? QString("failed") : error;
}

const SceneObject &named(const Backend &backend, const QString &name) {
    for (const SceneObject &object : backend.storedObjects())
        if (object.name == name)
            return object;
    static const SceneObject none;
    return none;
}

// Why a mesh is no good, or nothing: every edge of a closed one is walked
// exactly twice, once each way, and no vertex is left over.
QString problemWith(const PolyMesh &mesh, bool closed = true) {
    if (mesh.faces.isEmpty())
        return "has no faces";
    if (!isValidMesh(mesh))
        return "isn't a valid mesh";
    if (!attributesFit(mesh))
        return "has attributes that don't fit";
    QSet<int> used;
    QHash<QPair<int, int>, int> walked;
    for (const Face face : mesh.faces)
        for (qsizetype i = 0; i < face.size(); ++i) {
            used.insert(face[i]);
            if (++walked[{face[i], face[(i + 1) % face.size()]}] > 1)
                return QString("walks the edge %1 to %2 twice the same way").arg(face[i]).arg(face[(i + 1) % face.size()]);
        }
    if (used.size() != mesh.vertices.size())
        return "has vertices no face uses";
    for (const QVector3D &v : mesh.vertices)
        if (!std::isfinite(v.x()) || !std::isfinite(v.y()) || !std::isfinite(v.z()))
            return "has a vertex that isn't three numbers";
    if (closed)
        for (auto it = walked.cbegin(); it != walked.cend(); ++it)
            if (!walked.contains({it.key().second, it.key().first}))
                return QString("is open at the edge %1 to %2").arg(it.key().first).arg(it.key().second);
    return {};
}

PolyMesh moved(PolyMesh mesh, const QMatrix4x4 &by) {
    for (QVector3D &v : mesh.vertices)
        v = by.map(v);
    return mesh;
}

PolyMesh box(const QVector3D &size, const QVector3D &at = {}) {
    QMatrix4x4 place;
    place.translate(at);
    place.scale(size);
    return moved(makePrimitive("cube"), place);
}

PolyMesh grid(int across) {
    PolyMesh mesh;
    for (int z = 0; z <= across; ++z)
        for (int x = 0; x <= across; ++x)
            mesh.vertices << QVector3D(2.0f * x / across - 1, 0, 2.0f * z / across - 1);
    const auto at = [&](int x, int z) { return z * (across + 1) + x; };
    for (int z = 0; z < across; ++z)
        for (int x = 0; x < across; ++x)
            mesh.faces << QVector<int>{at(x, z), at(x, z + 1), at(x + 1, z + 1), at(x + 1, z)};
    return mesh;
}

PolyMesh cut(const PolyMesh &a, const PolyMesh &b, BooleanKind how = BooleanKind::Difference) {
    const ShapeResult result = meshBoolean(a, b, how);
    return result.ok() ? result.mesh : PolyMesh();
}

// A plate with a round hole, one near its edge, and a slanting slot.
PolyMesh plate() {
    QMatrix4x4 hole, edge, slot;
    hole.translate(-0.5f, 0, 0);
    hole.scale(0.8f, 2, 0.8f);
    edge.translate(0.68f, 0, 0.62f);
    edge.scale(0.5f, 2, 0.5f);
    slot.translate(0.5f, 0, -0.3f);
    slot.rotate(33, 0, 1, 0);
    slot.scale(0.6f, 2, 0.13f);
    PolyMesh mesh = cut(box({2, 0.4f, 2}), moved(makePrimitive("cylinder"), hole));
    mesh = cut(mesh, moved(makePrimitive("cylinder"), edge));
    return cut(mesh, moved(makePrimitive("cube"), slot));
}

PolyMesh vase() {
    return lathe({{0, 0}, {0.4, 0}, {0.6, 0.4}, {0.3, 0.9}, {0.35, 1.2}}, 24, 360, 0.05f).mesh;
}

QVector<QPair<QString, PolyMesh>> solids() {
    QVector<QPair<QString, PolyMesh>> all{{"box", box({2, 0.3f, 1})}, {"cylinder", makePrimitive("cylinder")}, {"cone", makePrimitive("cone")},
                                          {"sphere", makePrimitive("sphere")}, {"torus", makePrimitive("torus")}, {"vase", vase()}, {"plate", plate()}};
    QMatrix4x4 across;
    across.rotate(90, 1, 0, 0);
    across.scale(0.5f, 2, 0.5f);
    all.append({"cross drilled", cut(makePrimitive("cylinder"), moved(makePrimitive("cylinder"), across))});
    all.append({"joined", cut(box({1, 1, 1}), box({0.4f, 1.6f, 0.4f}, {0.5f, 0.1f, 0.5f}), BooleanKind::Union)});
    return all;
}

double unit(QRandomGenerator &random) { return random.generateDouble(); }

} // namespace

class EdgeModifierTests : public QObject {
    Q_OBJECT

private slots:
    // Bevel.

    void aBevelTakesTheSharpEdges() {
        BevelOptions options;
        options.width = 0.1f;
        const EdgeResult cube = bevelled(makePrimitive("cube"), options);
        QCOMPARE(cube.came, EdgeResult::Made);
        QCOMPARE(problemWith(cube.mesh), QString());
        QCOMPARE(cube.mesh.faces.size(), 6 + 12 + 8);
        QVERIFY(std::abs(meshVolume(cube.mesh) - (1 - 6 * 0.01 * 0.8 - 8 * 0.001 * 5 / 6)) < 1e-6);
        // Only the rims of a cylinder, and nothing of a ball.
        const EdgeResult can = bevelled(makePrimitive("cylinder"), options);
        QCOMPARE(problemWith(can.mesh), QString());
        QCOMPARE(can.mesh.faces.size(), makePrimitive("cylinder").faces.size() + 2 * 32);
        const PolyMesh ball = makePrimitive("sphere");
        const EdgeResult round = bevelled(ball, options);
        QCOMPARE(round.came, EdgeResult::NoEdges);
        QVERIFY(round.mesh == ball);
        options.angle = 91;
        QCOMPARE(bevelled(makePrimitive("cube"), options).came, EdgeResult::NoEdges);
    }

    void marksSayWhichEdgesAndHowWide() {
        PolyMesh cube = makePrimitive("cube");
        const QVector<MeshEdge> edges = meshEdges(cube);
        Attribute marks{"soft", AttributeOn::Edge, AttributeType::Number, QVector<float>(edges.size(), 0)};
        marks.values[0] = 1, marks.values[5] = 0.5f;
        cube.attributes << marks;
        BevelOptions options;
        options.width = 0.2f, options.marks = "soft";
        const EdgeResult result = bevelled(cube, options);
        QCOMPARE(result.came, EdgeResult::Made);
        QCOMPARE(problemWith(result.mesh), QString());
        // One wedge of the whole width, and one half as wide.
        QVERIFY2(std::abs(meshVolume(result.mesh) - (1 - 0.02 - 0.005)) < 2e-3, qPrintable(QString::number(meshVolume(result.mesh))));
        options.marks = "hard";
        QCOMPARE(bevelled(cube, options).came, EdgeResult::NoMarks);
        cube.attributes[0].values.fill(0);
        options.marks = "soft";
        QCOMPARE(bevelled(cube, options).came, EdgeResult::NoEdges);
    }

    // The same width everywhere, though a cut has split the plate's flat faces
    // every which way.
    void aBevelSurvivesWhatACutLeaves() {
        const PolyMesh mesh = plate();
        QVERIFY(!mesh.isEmpty());
        BevelOptions options;
        options.width = 0.03f;
        for (int segments : {1, 4}) {
            options.segments = segments;
            const EdgeResult result = bevelled(mesh, options);
            QCOMPARE(result.came, EdgeResult::Made);
            QCOMPARE(problemWith(result.mesh), QString());
            QVERIFY2(result.least > 0.999f, qPrintable(QString::number(result.least)));
            // Nothing is left of the top within the width of its edges.
            const double full = meshVolume(mesh), now = meshVolume(result.mesh);
            QVERIFY(now < full);
        }
    }

    void onlyWhatHasNoRoomGivesWay() {
        // A hole a hundredth from the plate's side, and a bevel far wider.
        QMatrix4x4 near;
        near.translate(0.74f, 0, 0);
        near.scale(0.5f, 2, 0.5f);
        const PolyMesh mesh = cut(box({2, 0.4f, 2}), moved(makePrimitive("cylinder"), near));
        BevelOptions options;
        options.width = 0.08f;
        const EdgeResult result = bevelled(mesh, options);
        QCOMPARE(result.came, EdgeResult::Made);
        QCOMPARE(problemWith(result.mesh), QString());
        QVERIFY(result.least < 0.5f && result.least > 0);
        // The far side has all of it still.
        float top = -1;
        for (const QVector3D &v : result.mesh.vertices)
            if (std::abs(v.y() - 0.2f) < 1e-5f)
                top = std::max(top, -v.x());
        QVERIFY2(std::abs(top - 0.92f) < 1e-4f, qPrintable(QString::number(top)));
        // As one operation all of it would be as narrow as the narrowest.
        QSet<MeshEdge> all;
        for (const MeshEdge &edge : meshEdges(mesh))
            all << edge;
        QVERIFY(bevelEdges(mesh, all, 0.08f).used < 0.04f);
    }

    // A round corner where faces meet at a sharp angle doesn't bulge past them.
    void aSharpCornerStaysWithinItsFaces() {
        for (float shift : {0.5f, 1.0f, 2.0f}) {
            PolyMesh wedge = box({1, 1, 1});
            for (QVector3D &at : wedge.vertices)
                at.setX(at.x() + shift * at.z());
            for (int segments : {2, 4, 7}) {
                BevelOptions options;
                options.width = 0.05f, options.segments = segments;
                const EdgeResult result = bevelled(wedge, options);
                QCOMPARE(problemWith(result.mesh), QString());
                for (const QVector3D &at : result.mesh.vertices) {
                    QVERIFY(std::abs(at.y()) < 0.50002f && std::abs(at.z()) < 0.50002f);
                    QVERIFY(std::abs(at.x() - shift * at.z()) < 0.50002f);
                }
            }
        }
    }

    // What is put out of a bevel's way is never the shape itself.
    void aThinPlateStaysAPlate() {
        for (float thick : {0.02f, 0.002f})
            for (float width : {0.05f, 0.4f}) {
                BevelOptions options;
                options.width = width, options.segments = 2;
                const EdgeResult result = bevelled(box({1, thick, 1}), options);
                QCOMPARE(problemWith(result.mesh), QString());
                QVERIFY(result.least < 0.5f);
                QVERIFY(meshVolume(result.mesh) > 0.9 * double(thick));
            }
    }

    void aFineFlatGridIsKeptWhereItIsNotInTheWay() {
        QSet<int> all{0, 1, 2, 3, 4, 5};
        PolyMesh cube = makePrimitive("cube");
        for (int i = 0; i < 3; ++i) {
            cube = subdivideFaces(cube, all);
            for (int f = 0; f < cube.faces.size(); ++f)
                all << f;
        }
        BevelOptions options;
        options.width = 0.05f; // Cells are 0.125.
        const EdgeResult fine = bevelled(cube, options);
        QCOMPARE(problemWith(fine.mesh), QString());
        QCOMPARE(fine.least, 1.0f);
        QVERIFY(fine.mesh.faces.size() > cube.faces.size());
        // Wider than a cell, those by the edge go and the width is had in full.
        options.width = 0.2f;
        const EdgeResult wide = bevelled(cube, options);
        QCOMPARE(problemWith(wide.mesh), QString());
        QCOMPARE(wide.least, 1.0f);
        const double w = 0.2;
        QVERIFY(std::abs(meshVolume(wide.mesh) - (1 - 6 * w * w * (1 - 2 * w) - 8 * w * w * w * 5 / 6)) < 1e-4);
    }

    void aBevelKeepsEverySolidClosed() {
        QRandomGenerator random(5);
        for (const auto &[name, mesh] : solids()) {
            QVERIFY2(!mesh.isEmpty(), qPrintable(name));
            for (int round = 0; round < 16; ++round) {
                BevelOptions options;
                options.width = float(std::pow(10, -3 + 3 * unit(random)));
                options.segments = 1 + int(random.bounded(5));
                options.angle = float(random.bounded(60));
                const QString where = QString("%1, width %2, %3 segments, angle %4").arg(name).arg(options.width).arg(options.segments).arg(options.angle);
                const EdgeResult result = bevelled(mesh, options);
                QVERIFY2(result.came != EdgeResult::Failed && result.came != EdgeResult::TooMany, qPrintable(where));
                QVERIFY2(problemWith(result.mesh).isEmpty(), qPrintable(where + ": " + problemWith(result.mesh)));
                QVERIFY2(meshVolume(result.mesh) > 0, qPrintable(where));
            }
        }
    }

    void randomCutsAreBevelledAndWalled() {
        QRandomGenerator random(23);
        int made = 0, failed = 0;
        for (int round = 0; round < 60; ++round) {
            PolyMesh mesh = box({1, 1, 1});
            const QStringList kinds{"cube", "cylinder", "cone", "sphere"};
            for (int cuts = 1 + int(random.bounded(3)); cuts > 0; --cuts) {
                QMatrix4x4 place;
                place.translate(float(unit(random) - 0.5), float(unit(random) - 0.5), float(unit(random) - 0.5));
                place.rotate(float(360 * unit(random)), float(unit(random) - 0.5), float(unit(random) - 0.5), float(unit(random)));
                place.scale(float(0.2 + unit(random)));
                const PolyMesh next = cut(mesh, moved(makePrimitive(kinds[random.bounded(4)]), place),
                                          random.bounded(3) ? BooleanKind::Difference : BooleanKind::Union);
                if (!next.isEmpty())
                    mesh = next;
            }
            QCOMPARE(problemWith(mesh), QString());
            BevelOptions options;
            options.width = float(std::pow(10, -2.5 + 2 * unit(random)));
            options.segments = 1 + int(random.bounded(4));
            const EdgeResult result = bevelled(mesh, options);
            const QString where = QString("round %1, width %2, %3 segments").arg(round).arg(options.width).arg(options.segments);
            QVERIFY2(problemWith(result.mesh).isEmpty(), qPrintable(where + ": " + problemWith(result.mesh)));
            ++(result.came == EdgeResult::Made ? made : failed);
            SolidifyOptions wall;
            wall.thickness = float(std::pow(10, -2.5 + 2 * unit(random)));
            wall.side = float(2 * unit(random) - 1);
            const EdgeResult hollow = solidified(mesh, wall);
            QVERIFY2(problemWith(hollow.mesh).isEmpty(), qPrintable(where + ": " + problemWith(hollow.mesh)));
        }
        // Any that can't be is left as it was, which is to be rare.
        QVERIFY2(failed <= 1, qPrintable(QString("%1 of %2 not bevelled").arg(failed).arg(made + failed)));
    }

    void aBevelStaysWithinTheLimits() {
        BevelOptions options;
        options.width = 0.01f, options.segments = 32, options.angle = 1;
        options.mostFaces = 20000;
        const EdgeResult fewer = bevelled(makePrimitive("sphere"), options);
        QCOMPARE(fewer.came, EdgeResult::TooMany);
        QVERIFY(fewer.mesh.faces.size() <= 20000);
        QVERIFY(fewer.mesh.faces.size() > makePrimitive("sphere").faces.size());
        options.mostFaces = 600;
        const EdgeResult none = bevelled(makePrimitive("sphere"), options);
        QCOMPARE(none.came, EdgeResult::TooMany);
        QVERIFY(none.mesh == makePrimitive("sphere"));
    }

    void whatFacesAndPointsCarryComesAlong() {
        PolyMesh mesh = plate();
        Attribute material{"material", AttributeOn::Face, AttributeType::Whole, {}}, weight{"weight:Bone", AttributeOn::Point, AttributeType::Number, {}},
            uv{"uv", AttributeOn::Corner, AttributeType::Vector2, {}};
        for (int f = 0; f < mesh.faces.size(); ++f) {
            material.values << (faceNormal(mesh, f).y() > 0.5f ? 2 : 1);
            for (int corner : mesh.faces[f])
                uv.values << mesh.vertices[corner].x() << mesh.vertices[corner].z();
        }
        for (const QVector3D &v : mesh.vertices)
            weight.values << v.x();
        mesh.attributes = {material, weight, uv};
        BevelOptions options;
        options.width = 0.04f, options.segments = 2;
        SolidifyOptions wall;
        for (const PolyMesh &made : {bevelled(mesh, options).mesh, solidified(mesh, wall).mesh}) {
            QCOMPARE(problemWith(made), QString());
            QCOMPARE(made.attributes.size(), 3);
            const float near = 0.09f;
            int corner = 0;
            for (int f = 0; f < made.faces.size(); ++f) {
                // Faces that look straight up are the top's, or the wall's under the bottom.
                if (faceNormal(made, f).y() > 0.99f && made.vertices[made.faces[f][0]].y() > 0.19f)
                    QCOMPARE(made.attributes[0].values[f], 2.0f);
                for (int v : made.faces[f]) {
                    QVERIFY(std::abs(made.attributes[2].values[2 * corner] - made.vertices[v].x()) < near);
                    QVERIFY(std::abs(made.attributes[1].values[v] - made.vertices[v].x()) < near);
                    ++corner;
                }
            }
        }
    }

    // Solidify.

    void aSheetBecomesASolid() {
        const PolyMesh sheet = grid(4);
        SolidifyOptions options;
        options.thickness = 0.1f;
        for (float side : {-1.0f, 0.0f, 1.0f, 0.4f}) {
            options.side = side;
            const EdgeResult result = solidified(sheet, options);
            QCOMPARE(problemWith(result.mesh), QString());
            QCOMPARE(result.mesh.faces.size(), 2 * 16 + 16);
            QVERIFY(std::abs(meshVolume(result.mesh) - 0.4) < 1e-6);
            // The mesh's own points first, moved to the front of the wall.
            for (int v = 0; v < sheet.vertices.size(); ++v)
                QVERIFY((result.mesh.vertices[v] - sheet.vertices[v] - QVector3D(0, 0.05f * (1 + side), 0)).length() < 1e-6f);
        }
        options.rims = false;
        const EdgeResult open = solidified(sheet, options);
        QCOMPARE(problemWith(open.mesh, false), QString());
        QCOMPARE(open.mesh.faces.size(), 32);
        QVERIFY(!isClosedMesh(open.mesh));
    }

    // A large mesh is worked out in many threads: each of its pieces is to the bit what it
    // is by itself.
    void aLargeSheetIsAsItsPieces() {
        QRandomGenerator random(11);
        QVector<PolyMesh> pieces;
        PolyMesh all;
        constexpr int side = 5, count = 1200;
        for (int k = 0; k < count; ++k) {
            PolyMesh piece;
            for (int j = 0; j < side; ++j)
                for (int i = 0; i < side; ++i)
                    piece.vertices << QVector3D(float(i) * 0.1f, float(random.bounded(0.09)), float(j) * 0.1f);
            for (int j = 0; j + 1 < side; ++j)
                for (int i = 0; i + 1 < side; ++i)
                    piece.faces << QVector<int>{j * side + i, (j + 1) * side + i, (j + 1) * side + i + 1, j * side + i + 1};
            const int from = int(all.vertices.size());
            all.vertices += piece.vertices;
            for (const Face face : std::as_const(piece.faces)) {
                QVector<int> moved;
                for (int corner : face)
                    moved << corner + from;
                all.faces << moved;
            }
            pieces << piece;
        }
        for (const bool even : {true, false}) {
            SolidifyOptions options;
            options.side = 0.3f, options.even = even;
            const EdgeResult whole = solidified(all, options);
            float least = 1;
            for (int k = 0; k < count; ++k) {
                const EdgeResult one = solidified(pieces[k], options);
                least = std::min(least, one.least);
                constexpr int points = side * side;
                for (int v = 0; v < points; ++v)
                    for (int wall : {0, 1}) {
                        const QVector3D a = one.mesh.vertices[wall * points + v], b = whole.mesh.vertices[(wall * count + k) * points + v];
                        QVERIFY(a.x() == b.x() && a.y() == b.y() && a.z() == b.z());
                    }
            }
            QCOMPARE(whole.least, least);
        }
    }

    void aSolidGetsAnInnerWall() {
        SolidifyOptions options;
        options.thickness = 0.1f;
        const EdgeResult hollow = solidified(makePrimitive("cube"), options);
        QCOMPARE(problemWith(hollow.mesh), QString());
        QCOMPARE(hollow.mesh.faces.size(), 12);
        // Even at the corners: the hollow is a cube 0.8 across.
        QVERIFY(std::abs(meshVolume(hollow.mesh) - (1 - 0.512)) < 1e-5);
        options.even = false;
        const double thin = 1 - 0.1 * 2 / std::sqrt(3.0);
        QVERIFY(std::abs(meshVolume(solidified(makePrimitive("cube"), options).mesh) - (1 - thin * thin * thin)) < 1e-5);
        options.even = true;
        options.thickness = 3;
        const EdgeResult thick = solidified(makePrimitive("cube"), options);
        QVERIFY(thick.least < 0.2f);
        QCOMPARE(problemWith(thick.mesh), QString());
        // It doesn't come out on the other side: there is no hollow left.
        QVERIFY(std::abs(meshVolume(thick.mesh) - 1) < 1e-5);
        for (int v = 8; v < 16; ++v)
            QVERIFY(thick.mesh.vertices[v].length() < 1e-5f);
    }

    void wallsAreClosedWhateverTheyAreMadeFrom() {
        QRandomGenerator random(9);
        for (const auto &[name, mesh] : solids())
            for (int round = 0; round < 12; ++round) {
                PolyMesh open = mesh;
                // With faces taken out, leaving holes that may touch.
                FaceList left;
                for (const Face face : std::as_const(mesh.faces))
                    if (round == 0 || unit(random) > 0.1 * (round % 4))
                        left << face;
                open.faces = left;
                open = withoutUnusedVertices(open);
                SolidifyOptions options;
                options.thickness = float(std::pow(10, -3 + 3 * unit(random)));
                options.side = float(2 * unit(random) - 1);
                options.even = round % 2 == 0;
                const EdgeResult result = solidified(open, options);
                QVERIFY2(isValidMesh(result.mesh), qPrintable(name));
                QVERIFY2(isClosedMesh(result.mesh), qPrintable(QString("%1, round %2").arg(name).arg(round)));
            }
    }

    // Three faces on one edge, and one turned the wrong way.
    void anEdgeOfThreeFacesIsStillClosed() {
        PolyMesh fin;
        fin.vertices = {{0, 0, 0}, {0, 1, 0}, {1, 0, 0}, {1, 1, 0}, {-1, 0, 0}, {-1, 1, 0}, {0, 0, 1}, {0, 1, 1}};
        fin.faces << QVector<int>{0, 2, 3, 1} << QVector<int>{4, 0, 1, 5} << QVector<int>{0, 6, 7, 1};
        SolidifyOptions options;
        const EdgeResult result = solidified(fin, options);
        QVERIFY(isValidMesh(result.mesh));
        QVERIFY(isClosedMesh(result.mesh));
    }

    // In a scene.

    void widthsAreInSceneUnits() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op':'add','kind':'cube','name':'Top','scale':[2,0.2,1],'modifiers':[{'type':'bevel','width':0.05}]},"
                              "{'op':'add','kind':'plane','name':'Sheet','scale':[4,3,2],'modifiers':[{'type':'solidify','thickness':0.1}]}]"),
                 QString());
        const PolyMesh top = evaluatedMesh(named(backend, "Top")), sheet = evaluatedMesh(named(backend, "Sheet"));
        QCOMPARE(problemWith(top), QString());
        float x = 0, y = 0;
        for (const QVector3D &v : top.vertices) {
            if (std::abs(v.y() - 0.5f) < 1e-6f)
                x = std::max(x, v.x());
            if (std::abs(v.x() - 0.5f) < 1e-6f)
                y = std::max(y, v.y());
        }
        QVERIFY(std::abs(x * 2 - 0.95f) < 1e-5f);
        QVERIFY(std::abs(y * 0.2f - 0.05f) < 1e-5f);
        QCOMPARE(problemWith(sheet), QString());
        float low = 0;
        for (const QVector3D &v : sheet.vertices)
            low = std::min(low, v.y());
        QVERIFY(std::abs(low * 3 + 0.1f) < 1e-5f);
        // And stay so when it is stretched further.
        QCOMPARE(run(backend, "[{'op':'set','object':'Sheet','scale':[4,1,2]}]"), QString());
        low = 0;
        for (const QVector3D &v : evaluatedMesh(named(backend, "Sheet")).vertices)
            low = std::min(low, v.y());
        QVERIFY(std::abs(low + 0.1f) < 1e-5f);
    }

    void aBevelFollowsALiveCut() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op':'add','kind':'cube','name':'Wall','scale':[3,2,0.3]},"
                              "{'op':'add','kind':'cube','name':'Window','scale':[0.8,0.8,1]},"
                              "{'op':'modifier','object':'Wall','type':'boolean','with':'Window'},"
                              "{'op':'modifier','object':'Wall','type':'bevel','width':0.02,'segments':3}]"),
                 QString());
        const auto shown = [&] { return evaluatedMesh(named(backend, "Wall")); };
        const PolyMesh before = shown();
        QCOMPARE(problemWith(before), QString());
        QVERIFY(before.faces.size() > 50);
        QCOMPARE(run(backend, "[{'op':'set','object':'Window','position':[0.5,0,0]}]"), QString());
        QVERIFY(shown() != before);
        QCOMPARE(problemWith(shown()), QString());
        backend.undo();
        QVERIFY(shown() == before);
    }

    void changedAppliedAndUndone() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op':'add','kind':'cube','name':'Box'},{'op':'modifier','object':'Box','type':'bevel'}]"), QString());
        QCOMPARE(named(backend, "Box").modifiers[0].width, 0.05f);
        QCOMPARE(run(backend, "[{'op':'modifier','object':'Box','index':0,'width':0.1,'segments':4,'marks':'soft'}]"), QString());
        QCOMPARE(named(backend, "Box").modifiers[0].marks, QString("soft"));
        QCOMPARE(run(backend, "[{'op':'modifier','object':'Box','index':0,'angle':45}]"), QString());
        QCOMPARE(named(backend, "Box").modifiers[0].marks, QString());
        backend.undo();
        QCOMPARE(named(backend, "Box").modifiers[0].marks, QString("soft"));
        // With no such marks it does nothing, says so, and has nothing to bake.
        QVERIFY(run(backend, "[{'op':'modifier','object':'Box','index':0,'apply':true}]").contains("soft"));
        QCOMPARE(named(backend, "Box").modifiers.size(), 1);
        QCOMPARE(run(backend, "[{'op':'modifier','object':'Box','index':0,'angle':30},"
                              "{'op':'modifier','object':'Box','type':'solidify','thickness':0.02,'side':0.5,'rims':false,'even':false}]"),
                 QString());
        const Modifier wall = named(backend, "Box").modifiers[1];
        QVERIFY(wall.thickness == 0.02f && wall.side == 0.5f && !wall.rims && !wall.even);
        const PolyMesh shown = evaluatedMesh(named(backend, "Box"));
        QCOMPARE(run(backend, "[{'op':'modifier','object':'Box','index':1,'apply':true}]"), QString());
        QCOMPARE(named(backend, "Box").modifiers.size(), 0);
        QVERIFY(named(backend, "Box").mesh == shown);
    }

    void wrongFieldsAreRefused() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op':'add','kind':'cube','name':'Box'}]"), QString());
        QVERIFY(run(backend, "[{'op':'modifier','object':'Box','type':'bevel','thickness':1}]").contains("a solidify's"));
        QVERIFY(run(backend, "[{'op':'modifier','object':'Box','type':'solidify','width':1}]").contains("a bevel's"));
        QVERIFY(!run(backend, "[{'op':'modifier','object':'Box','type':'bevel','width':-1}]").isEmpty());
        QVERIFY(!run(backend, "[{'op':'modifier','object':'Box','type':'bevel','segments':33}]").isEmpty());
        QVERIFY(!run(backend, "[{'op':'modifier','object':'Box','type':'solidify','side':2}]").isEmpty());
        QVERIFY(run(backend, "[{'op':'modifier','object':'Box','type':'bevel','angle':20,'marks':'a'}]").contains("not both"));
        QCOMPARE(named(backend, "Box").modifiers.size(), 0);
    }

    void whereThereIsNoRoomIsTold() {
        Backend backend;
        QJsonArray results;
        QCOMPARE(run(backend, "[{'op':'add','kind':'cube','name':'Plate','scale':[1,0.02,1]},"
                              "{'op':'modifier','object':'Plate','type':'bevel','width':0.05}]", &results),
                 QString());
        const QString trouble = results[1].toObject().value("trouble").toArray().at(0).toString();
        QVERIFY2(trouble.contains("no room") && trouble.contains("0.05"), qPrintable(trouble));
        QCOMPARE(modifierTroubles(named(backend, "Plate")).value(0), ModifierTrouble::Narrow);
        // The rest of it is there, and can be applied.
        QCOMPARE(problemWith(evaluatedMesh(named(backend, "Plate"))), QString());
        QCOMPARE(run(backend, "[{'op':'modifier','object':'Plate','index':0,'apply':true},"
                              "{'op':'add','kind':'sphere','name':'Ball','modifiers':[{'type':'bevel'}]}]", &results),
                 QString());
        const QJsonObject told = describeScene(backend.storedObjects(), Timing(), 1, "x");
        const QJsonArray objects = told.value("objects").toArray();
        QVERIFY(objects[1].toObject().value("modifiers").toArray()[0].toObject().value("trouble").toString().contains("30 degrees"));
        bool warned = false;
        for (const QJsonValue &one : told.value("warnings").toArray())
            warned |= one.toObject().value("code").toString() == "modifier";
        QVERIFY(warned);
    }

    void aThickSheetCanBeDraped() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op':'add','kind':'cube','name':'Table','position':[0,0.5,0]},"
                              "{'op':'add','kind':'plane','name':'Cloth','position':[0,1.2,0],'scale':[2,1,2],'modifiers':[{'type':'solidify','thickness':0.01}]},"
                              "{'op':'drape','object':'Cloth','detail':16}]"),
                 QString());
        QCOMPARE(named(backend, "Cloth").modifiers.size(), 1);
        QCOMPARE(problemWith(evaluatedMesh(named(backend, "Cloth"))), QString());
    }

    void filesKeepThem() {
        QTemporaryDir folder;
        const QString path = folder.filePath("edges.omablend");
        Backend backend;
        QCOMPARE(run(backend, "[{'op':'add','kind':'cube','name':'Box','modifiers':["
                              "{'type':'bevel','width':0.1,'segments':3,'angle':50},{'type':'bevel','width':0.2,'marks':'soft'},"
                              "{'type':'solidify','thickness':0.3,'side':-0.5,'rims':false,'even':false},{'type':'solidify','enabled':false}]}]"),
                 QString());
        QVERIFY(backend.saveAs(path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray written = file.readAll();
        QVERIFY(written.contains("\"width\": 0.1"));
        Backend again;
        QVERIFY(again.open(path));
        QVERIFY(named(again, "Box").modifiers == named(backend, "Box").modifiers);
        for (const auto &[from, to] : {QPair<QByteArray, QByteArray>{"\"width\": 0.1", "\"width\": -1"}, {"\"segments\": 3", "\"segments\": 2.5"},
                                       {"\"side\": -0.5", "\"side\": 7"}, {"\"marks\": \"soft\"", "\"marks\": 4"}, {"\"thickness\": 0.3", "\"levels\": 1"}}) {
            QVERIFY2(written.contains(from), from.constData());
            QFile bad(folder.filePath("bad.omablend"));
            QVERIFY(bad.open(QIODevice::WriteOnly));
            bad.write(QByteArray(written).replace(from, to));
            bad.close();
            Backend refused;
            QVERIFY2(!refused.open(folder.filePath("bad.omablend")), to.constData());
        }
    }
};

QTEST_MAIN(EdgeModifierTests)
#include "edgemodifier_tests.moc"
