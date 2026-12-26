// Faces chosen by where they are, cut into rows and columns, and inset each by
// itself: the functions, the edit operations and the recipes' nodes.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "builtinrecipes.h"
#include "faceplace.h"
#include "facesteps.h"
#include "materialparts.h"
#include "meshshape.h"
#include "modifiers.h"
#include "recipe.h"
#include "sceneops.h"
#include "shapekeys.h"

namespace {
QJsonDocument read(const char *text) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(text).replace('\'', '"'), &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("%s in %s", qPrintable(error.errorString()), text);
    return document;
}

struct Applied {
    bool ok = false;
    QJsonArray results;
    QString error;
    QString notes(int of) const {
        QStringList said;
        for (const QJsonValue &note : results[of]["notes"].toArray())
            said << note.toString();
        return said.join("; ");
    }
};
Applied apply(Backend &scene, const char *text) {
    Applied applied;
    int failedAt = -1;
    applied.ok = applyOps(scene, read(text).array(), &applied.results, &applied.error, &failedAt);
    return applied;
}

const PolyMesh &meshOf(const Backend &scene, int row = 0) { return scene.storedObjects()[row].mesh; }

// The faces that wear the object's material of this name.
QSet<int> wearing(const Backend &scene, const QString &name, int row = 0) {
    const SceneObject &object = scene.storedObjects()[row];
    const int part = partNamed(object.parts, name) + 1;
    QSet<int> faces;
    if (const Attribute *worn = attributeNamed(object.mesh, "material"))
        for (int f = 0; f < object.mesh.faces.size(); ++f)
            if (int(worn->values[f]) == part)
                faces.insert(f);
    return faces;
}

QSet<int> all(const PolyMesh &mesh) {
    QSet<int> faces;
    for (int f = 0; f < mesh.faces.size(); ++f)
        faces.insert(f);
    return faces;
}

double areaOf(const PolyMesh &mesh) {
    double area = 0;
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (const auto &t : faceTriangles(mesh, f))
            area += double(QVector3D::crossProduct(mesh.vertices[t[1]] - mesh.vertices[t[0]], mesh.vertices[t[2]] - mesh.vertices[t[0]]).length()) / 2;
    return area;
}
} // namespace

class FacePlaceTests : public QObject {
    Q_OBJECT

private slots:
    // One side cut, the others only get the points on their edges: nothing opens.
    void aSideIsCutAndItsNeighboursStayShut() {
        const PolyMesh cube = makePrimitive("cube");
        const QVector<FaceSpot> spots = faceSpots(cube);
        const auto front = std::find_if(spots.cbegin(), spots.cend(), [](const FaceSpot &spot) { return spot.normal.z() > 0.9f; });
        const int face = int(front - spots.cbegin());
        int left = -1;
        const ShapeResult cut = divideFaces(cube, {face}, {3, 5}, {}, 1000, &left);
        QVERIFY2(cut.ok(), qPrintable(cut.error));
        QCOMPARE(left, 0);
        QCOMPARE(cut.faces.size(), 15);
        QVERIFY(cut.faces.contains(face));
        QCOMPARE(cut.mesh.faces.size(), 5 + 15);
        QVERIFY(isValidMesh(cut.mesh) && isClosedMesh(cut.mesh));
        QVERIFY(std::abs(meshVolume(cut.mesh) - 1) < 1e-5);
        // Three across is along X, five up is along Y.
        for (int f : cut.faces) {
            QCOMPARE(cut.mesh.faces.at(f).size(), 4);
            float low[3] = {9, 9, 9}, high[3] = {-9, -9, -9};
            for (int v : cut.mesh.faces.at(f))
                for (int a = 0; a < 3; ++a)
                    low[a] = std::min(low[a], cut.mesh.vertices[v][a]), high[a] = std::max(high[a], cut.mesh.vertices[v][a]);
            QVERIFY(std::abs(high[0] - low[0] - 1 / 3.f) < 1e-5f && std::abs(high[1] - low[1] - 0.2f) < 1e-5f);
        }
    }

    // Neighbours cut into other numbers, and a second cut of what has points on
    // its edges from the first.
    void neighboursCutDifferentlyFit() {
        const PolyMesh cube = makePrimitive("cube");
        int left = 0;
        PolyMesh mesh = cube;
        int across = 2;
        for (int f = 0; f < 6; ++f, ++across) {
            const ShapeResult cut = divideFaces(mesh, {f}, {across, 9 - across}, {}, 100000, &left);
            QVERIFY2(cut.ok(), qPrintable(cut.error));
            QCOMPARE(left, 0);
            QCOMPARE(cut.faces.size(), across * (9 - across));
            mesh = cut.mesh;
            QVERIFY(isValidMesh(mesh) && isClosedMesh(mesh));
            QVERIFY(std::abs(meshVolume(mesh) - 1) < 1e-4);
            QVERIFY(std::abs(areaOf(mesh) - 6) < 1e-4);
        }
        // By size: a wall twice as wide gets twice as many.
        PolyMesh wide = cube;
        for (QVector3D &v : wide.vertices)
            v *= QVector3D(2, 1, 1);
        const ShapeResult sized = divideFaces(wide, all(wide), {1, 1, 0.25f}, {}, 100000, &left);
        QCOMPARE(sized.mesh.faces.size(), 4 * 8 * 4 + 2 * 4 * 4);
        QVERIFY(isClosedMesh(sized.mesh));
    }

    void whatAMeshHasComesAlong() {
        PolyMesh cube = makePrimitive("cube");
        Attribute height{"tall", AttributeOn::Point, AttributeType::Number, {}};
        for (const QVector3D &v : std::as_const(cube.vertices))
            height.values << v.y();
        Attribute flat{"flat", AttributeOn::Corner, AttributeType::Vector2, {}};
        Attribute worn{"material", AttributeOn::Face, AttributeType::Whole, {}};
        for (int f = 0; f < 6; ++f) {
            worn.values << float(f);
            for (int v : cube.faces.at(f))
                flat.values << cube.vertices[v].x() + cube.vertices[v].z() << cube.vertices[v].y();
        }
        Attribute sharp{"sharp", AttributeOn::Edge, AttributeType::Flag, QVector<float>(meshEdges(cube).size(), 1)};
        cube.attributes = {height, flat, worn, sharp};
        QVector<QVector3D> moves;
        for (const QVector3D &v : std::as_const(cube.vertices))
            moves << v * 2;
        putShape(&cube, shapeKeyOf("Big", moves));

        int left = 0;
        const PolyMesh cut = divideFaces(cube, all(cube), {4, 3}, {}, 100000, &left).mesh;
        QVERIFY(attributesFit(cut) && shapesFit(cut));
        const Attribute *tall = attributeNamed(cut, "tall"), *uv = attributeNamed(cut, "flat"), *wears = attributeNamed(cut, "material"),
                        *marked = attributeNamed(cut, "sharp");
        QVERIFY(tall && uv && wears && marked && shapeNamed(cut, "Big"));
        const QVector<QVector3D> moved = movesOf(*shapeNamed(cut, "Big"), cut.vertices.size());
        for (int v = 0; v < cut.vertices.size(); ++v) {
            QVERIFY(std::abs(tall->values[v] - cut.vertices[v].y()) < 1e-5f);
            QVERIFY((moved[v] - cut.vertices[v] * 2).length() < 1e-4f);
        }
        int corner = 0;
        for (int f = 0; f < cut.faces.size(); ++f) {
            // Each piece is made of what the side it lies on is made of.
            const QVector3D normal = faceNormal(cut, f);
            const int from = int(wears->values[f]);
            QVERIFY(QVector3D::dotProduct(normal, faceNormal(cube, from)) > 0.99f);
            for (int v : cut.faces.at(f)) {
                QVERIFY(std::abs(uv->values[corner * 2] - cut.vertices[v].x() - cut.vertices[v].z()) < 1e-5f);
                QVERIFY(std::abs(uv->values[corner * 2 + 1] - cut.vertices[v].y()) < 1e-5f);
                ++corner;
            }
        }
        // The cube's own edges are marked along all their length, and no others.
        const QVector<MeshEdge> edges = meshEdges(cut);
        for (int e = 0; e < edges.size(); ++e) {
            const QVector3D middle = (cut.vertices[edges[e].a] + cut.vertices[edges[e].b]) / 2;
            const int out = (std::abs(middle.x()) > 0.4999f) + (std::abs(middle.y()) > 0.4999f) + (std::abs(middle.z()) > 0.4999f);
            QCOMPARE(marked->values[e], out == 2 ? 1.f : 0.f);
        }
    }

    void whatCantBeCutIsSaid() {
        int left = 0;
        const PolyMesh cylinder = makePrimitive("cylinder");
        const ShapeResult cut = divideFaces(cylinder, all(cylinder), {1, 4}, {}, 100000, &left);
        QVERIFY(cut.ok() && left > 0 && isClosedMesh(cut.mesh));
        QVERIFY(divideFaces(makePrimitive("cube"), {0, 1, 2, 3, 4, 5}, {1000, 1000}, {}, 250000, &left).error.contains("250000"));
        QVERIFY(divideFaces(makePrimitive("cube"), {0}, {1, 1, 1e-9f}, {}, 250000, &left).error.contains("most either way"));

        const ShapeResult raised = raiseEach(makePrimitive("cube"), {0}, 0.6f, 0);
        QVERIFY2(raised.error.contains("has room for: just under 0.5 is the most"), qPrintable(raised.error));
    }

    void eachFaceIsInsetByItself() {
        Backend scene;
        const Applied made = apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Tower', 'scale': [2, 4, 2], 'position': [0, 2, 0]},"
                                          "{'op': 'divide', 'object': 'Tower', 'faces': {'where': 'abs(up) < 0.5'}, 'across': 4, 'up': 8},"
                                          "{'op': 'inset', 'object': 'Tower', 'faces': {'where': 'abs(up) < 0.5'}, 'each': true, 'amount': 0.05,"
                                          " 'depth': -0.1, 'material': 'Glass'}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        QVERIFY2(made.notes(1).contains("chose 4 of 6 faces") && made.notes(1).contains("cut 4 faces into 128"), qPrintable(made.notes(1)));
        QVERIFY2(made.notes(2).contains("chose 128 of 130 faces") && made.notes(2).contains("\"Glass\" is a new material"), qPrintable(made.notes(2)));
        const PolyMesh &mesh = meshOf(scene);
        QVERIFY(isValidMesh(mesh) && isClosedMesh(mesh));
        QCOMPARE(mesh.faces.size(), 130 + 128 * 8);
        QCOMPARE(wearing(scene, "Glass").size(), 128);
        // 0.4 x 0.4 x 0.1 out of the tower for each, but the mesh is a unit cube.
        QVERIFY2(std::abs(meshVolume(mesh) * 16 - (16 - 128 * 0.4 * 0.4 * 0.1)) < 1e-3, qPrintable(QString::number(meshVolume(mesh) * 16)));

        // Without each, a wall is one panel.
        Backend one;
        QVERIFY(apply(one, "[{'op': 'add', 'kind': 'cube', 'scale': 2}, {'op': 'divide', 'object': 0, 'faces': 'front', 'across': 2},"
                           "{'op': 'inset', 'object': 0, 'faces': 'front', 'amount': 0.1, 'depth': 0.5}]").ok);
        QVERIFY(std::abs(meshVolume(meshOf(one)) * 8 - (8 + 1.8 * 1.8 * 0.5)) < 1e-3);
    }

    void facesAreExtrudedEachItsOwnWay() {
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}]").ok);
        QVERIFY(apply(scene, "[{'op': 'extrudeFaces', 'object': 'Box', 'faces': 'all', 'amount': 1}]").error.contains("\"each\": true"));
        const Applied made = apply(scene, "[{'op': 'extrudeFaces', 'object': 'Box', 'faces': 'all', 'amount': 1, 'each': true, 'material': 'Ends'}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        QVERIFY(std::abs(meshVolume(meshOf(scene)) - 7) < 1e-4);
        QCOMPARE(wearing(scene, "Ends").size(), 6);
    }

    void aPlaceChoosesFaces_data() {
        QTest::addColumn<QByteArray>("place");
        QTest::addColumn<int>("count");
        // A wall of 10 x 10 squares, a unit each, from 0 to 10 in x and y and
        // facing +Z at z = 0; Ball is round (2, 2, 0), 1.2 across the radius.
        QTest::newRow("above") << QByteArray("{'where': 'y > 7'}") << 30;
        QTest::newRow("height") << QByteArray("{'where': 'height > 0.7'}") << 30;
        QTest::newRow("way it faces") << QByteArray("{'where': 'nz > 0.9 and up == 0'}") << 100;
        QTest::newRow("numbers") << QByteArray("{'where': 'index < total / 2'}") << 48;
        QTest::newRow("inside") << QByteArray("{'inside': 'Ball'}") << 4;
        QTest::newRow("near a point") << QByteArray("{'near': [2, 2, 0], 'within': 0.75}") << 4;
        QTest::newRow("near and where") << QByteArray("{'near': [2, 2, 0], 'within': 0.75, 'where': 'x > 2'}") << 2;
        QTest::newRow("near an object") << QByteArray("{'near': 'Ball', 'within': 0.6}") << 12;
        QTest::newRow("near a light") << QByteArray("{'near': 'Lamp', 'within': 0.8}") << 4;
        QTest::newRow("its own axes") << QByteArray("{'where': 'y > 2 and x < 0', 'space': 'object'}") << 15;
        QTest::newRow("painted") << QByteArray("{'where': 'damp > 0.5'}") << 10;
    }
    void aPlaceChoosesFaces() {
        QFETCH(QByteArray, place);
        QFETCH(int, count);
        Backend scene;
        const Applied made = apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'scale': [10, 10, 2], 'position': [5, 5, -1]},"
                                          "{'op': 'divide', 'object': 'Wall', 'faces': 'front', 'across': 10, 'up': 10},"
                                          "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'scale': 2.4, 'position': [2, 2, 0]},"
                                          "{'op': 'add', 'kind': 'point', 'name': 'Lamp', 'position': [8, 8, 0]},"
                                          "{'op': 'attribute', 'object': 'Wall', 'name': 'damp', 'on': 'face', 'type': 'number', 'value': 1,"
                                          " 'faces': {'where': 'y < 1 and nz > 0.9'}}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        const QByteArray front = place.contains("where") ? QByteArray(place).replace("'where': '", "'where': 'nz > 0.9 and ") : place;
        const Applied painted = apply(scene, "[{'op': 'paint', 'object': 'Wall', 'material': 'New', 'faces': " + front + "}]");
        QVERIFY2(painted.ok, qPrintable(painted.error));
        const QSet<int> worn = wearing(scene, "New");
        QVERIFY2(std::abs(int(worn.size()) - count) == 0, qPrintable(painted.notes(0)));
        QVERIFY(painted.notes(0).contains(QString("chose %1 of 105 faces").arg(count)));
    }

    // Snow lies on what looks up in the scene, however the thing is turned.
    void upIsTheScenes() {
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'rotation': [90, 0, 0], 'scale': [1, -1, 1]},"
                             "{'op': 'paint', 'object': 'Box', 'material': 'Snow', 'faces': {'where': 'up > 0.9'}},"
                             "{'op': 'paint', 'object': 'Box', 'material': 'Own', 'faces': {'where': 'up > 0.9', 'space': 'object'}}]").ok);
        // up is by how it stands in both; ny is of the space.
        QCOMPARE(wearing(scene, "Snow").size(), 0);
        QCOMPARE(wearing(scene, "Own").size(), 1);
        const int face = *wearing(scene, "Own").cbegin();
        QVERIFY(apply(scene, "[{'op': 'paint', 'object': 'Box', 'material': 'Top', 'faces': 'top'}]").ok);
        QCOMPARE(wearing(scene, "Top"), QSet<int>{face});
    }

    void edgesAreChosenRoundThem() {
        Backend scene;
        const Applied made = apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'},"
                                          "{'op': 'bevel', 'object': 'Box', 'edges': {'where': 'y > 0.4'}, 'width': 0.1}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        QVERIFY2(made.notes(1).contains("chose 1 of 6 faces, with 4 sharp edges"), qPrintable(made.notes(1)));
        QCOMPARE(meshOf(scene).faces.size(), 10);
        QVERIFY(isClosedMesh(meshOf(scene)));
    }

    // Of several objects those with nothing there are left as they were.
    void severalObjectsAreEachLookedAt() {
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Low'}, {'op': 'add', 'kind': 'cube', 'name': 'High', 'position': [0, 5, 0]}]").ok);
        const Applied made = apply(scene, "[{'op': 'paint', 'objects': ['Low', 'High'], 'material': 'Red', 'faces': {'where': 'y > 3'}}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        QCOMPARE(made.results[0]["objects"].toArray().size(), 1);
        QVERIFY(made.notes(0).contains("\"Low\": none of its faces is there"));
        QCOMPARE(wearing(scene, "Red", 1).size(), 6);
        QVERIFY(scene.storedObjects()[0].parts.isEmpty());
    }

    void refusalsSayWhatWouldDo_data() {
        QTest::addColumn<QByteArray>("faces");
        QTest::addColumn<QString>("part");
        for (const auto &[faces, part] : QVector<QPair<const char *, const char *>>{
                 {"{'where': 'y > 90'}", "y -0.5 to 0.5"},
                 {"{'where': 'hight > 1'}", "x, y, z, height, up"},
                 {"{'where': 'y >'}", "where"},
                 {"{'where': '1 / 0'}", "no number for face 0"},
                 {"{'where': 3}", "must be a formula"},
                 {"{}", "needs where"},
                 {"{'above': 3}", "no \"above\""},
                 {"{'inside': 'Sheet'}", "is open"},
                 {"{'inside': 'Lamp'}", "has no inside"},
                 {"{'inside': 'Box'}", "itself"},
                 {"{'inside': 'Nobody'}", "Nobody"},
                 {"{'near': 'Sheet'}", "needs within"},
                 {"{'within': 1, 'where': 'y > 0'}", "give near"},
                 {"{'near': [1, 2], 'within': 1}", "near must be"},
                 {"{'near': 'Sheet', 'within': -1}", "within must be"},
                 {"{'where': 'y > 0', 'space': 'world'}", "scene or object"},
                 {"'above'", "a place"},
                 {"[]", "a place"}})
            QTest::newRow(faces) << QByteArray(faces) << QString(part);
    }
    void refusalsSayWhatWouldDo() {
        QFETCH(QByteArray, faces);
        QFETCH(QString, part);
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'add', 'kind': 'plane', 'name': 'Sheet', 'position': [0, 9, 0]},"
                             "{'op': 'add', 'kind': 'point', 'name': 'Lamp'}]").ok);
        const PolyMesh before = meshOf(scene);
        const Applied refused = apply(scene, "[{'op': 'paint', 'object': 'Box', 'material': 'Red', 'faces': " + faces + "}]");
        QVERIFY(!refused.ok);
        QVERIFY2(refused.error.contains(part), qPrintable(refused.error));
        QVERIFY(meshOf(scene) == before);
    }

    void divideAsksForHowMany() {
        Backend scene;
        QVERIFY(apply(scene, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'add', 'kind': 'cone', 'name': 'Cone'}]").ok);
        QVERIFY(apply(scene, "[{'op': 'divide', 'object': 'Box'}]").error.contains("across, up or both, or size"));
        QVERIFY(apply(scene, "[{'op': 'divide', 'object': 'Box', 'size': 1, 'up': 2}]").error.contains("not both"));
        QVERIFY(apply(scene, "[{'op': 'divide', 'object': 'Cone', 'up': 2}]").error.contains("four corners"));
        QVERIFY(apply(scene, "[{'op': 'divide', 'object': 'Box', 'across': 1000, 'up': 1000}]").error.contains("250000"));
        // Up is upright, whichever way the object lies.
        QVERIFY(apply(scene, "[{'op': 'set', 'object': 'Box', 'rotation': [0, 0, 90]}, {'op': 'divide', 'object': 'Box', 'faces': 'front', 'up': 2}]").ok);
        const Applied upper = apply(scene, "[{'op': 'paint', 'object': 'Box', 'material': 'Upper', 'faces': {'where': 'y > 0.1 and nz > 0.9'}}]");
        QVERIFY2(upper.ok, qPrintable(upper.error));
        QCOMPARE(wearing(scene, "Upper").size(), 1);
    }

    void recipesChooseTheSameWay() {
        const auto made = [](const char *nodes, const char *inputs = "{}") {
            QString why;
            const auto recipe = Recipe::read(QJsonObject{{"name", "Test"}, {"materials", read("{'Red': {'color': '#ff0000'}}").object()},
                                                         {"inputs", read(inputs).object()}, {"nodes", read(nodes).object()}, {"result", "out"}}, &why);
            RecipeMade result;
            if (!recipe) {
                result.trouble = why;
                return result;
            }
            return makeRecipe(*recipe, {});
        };
        // Four by four on each side of a cube, those in a ball at a corner lifted.
        const char *grid = "{'a': {'node': 'cube'}, 'g': {'node': 'divide', 'of': 'a', 'across': 4, 'up': 4}, 'b': {'node': 'sphere', 'size': 0.8, 'at': [0.5, 0.5, 0.5]},"
                           "'out': {'node': 'raise', 'of': 'g', 'amount': 0.1, 'material': 'Red', 'inside': 'b', 'where': 'up > 0.5 and height > 0.9'}}";
        const RecipeMade lifted = made(grid);
        QVERIFY2(lifted.ok(), qPrintable(lifted.trouble));
        QVERIFY(isClosedMesh(lifted.mesh));
        const Attribute *worn = attributeNamed(lifted.mesh, "material");
        QVERIFY(worn);
        const int count = int(worn->values.count(1.f));
        QVERIFY(count > 0 && count < 16);
        QVERIFY(std::abs(meshVolume(lifted.mesh) - (1 + count * 0.1 / 16)) < 1e-4);

        QVERIFY(made(QByteArray(grid).replace("'inside': 'b'", "'near': 'b'").constData()).trouble.contains("needs within"));
        QVERIFY(made("{'a': {'node': 'cube'}, 'p': {'node': 'plane'}, 'out': {'node': 'keep', 'of': 'a', 'where': 1, 'inside': 'p'}}").trouble.contains("open"));
        // A number of the recipe's own called height is still that number.
        const RecipeMade own = made("{'a': {'node': 'cube'}, 'out': {'node': 'keep', 'of': 'a', 'where': 'height > 5'}}", "{'height': 9}");
        QVERIFY2(own.ok(), qPrintable(own.trouble));
        QCOMPARE(own.mesh.faces.size(), 6);
    }

    void panelsAreABuiltinRecipe() {
        const auto recipe = builtinrecipes::named("builtin:panels");
        QVERIFY(recipe);
        RecipeGiven given;
        given.base = makePrimitive("cube");
        given.numbers = {{"across", 3}, {"up", 2}, {"out", -0.1}};
        RecipeMade made = makeRecipe(*recipe, given);
        QVERIFY2(made.ok(), qPrintable(made.trouble));
        QCOMPARE(int(attributeNamed(made.mesh, "material")->values.count(1.f)), 24);
        QVERIFY(isClosedMesh(made.mesh));
        // A keyboard: a box of its own with keys on top.
        given.numbers = {{"across", 12}, {"up", 4}, {"out", 0.01}, {"inset", 0.002}, {"sides", 1}, {"width", 0.36}, {"height", 0.02}, {"length", 0.12}};
        made = makeRecipe(*recipe, given);
        QVERIFY2(made.ok(), qPrintable(made.trouble));
        QCOMPARE(int(attributeNamed(made.mesh, "material")->values.count(1.f)), 48);
        QVERIFY(std::abs(meshVolume(made.mesh) - (0.36 * 0.02 * 0.12 + 48 * 0.026 * 0.026 * 0.01)) < 1e-6);
    }

    void theHelpLeadsThere() {
        QString error;
        for (const auto &[word, op] : {std::pair{"panels", "inset"}, {"tiles", "inset"}, {"windows", "inset"}, {"grid", "divide"}}) {
            const QString said = opsReference({word}, &error);
            QVERIFY2(error.isEmpty() && said.contains(QString("this is for %1").arg(op)), word);
        }
        QVERIFY(opsReference({"paint"}, &error).contains("A place is {\"where\""));
    }
};

QTEST_GUILESS_MAIN(FacePlaceTests)
#include "faceplace_tests.moc"
