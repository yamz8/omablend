// Attributes, and that every way of changing a mesh brings them along.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include <cmath>

#include "attributejson.h"
#include "attributes.h"
#include "backend.h"
#include "meshboolean.h"
#include "meshedit.h"
#include "meshshape.h"
#include "modifiers.h"
#include "objimport.h"
#include "scenefile.h"
#include "subdivision.h"
#include "texcoords.h"

namespace {
QVector<int> cornersOf(const PolyMesh &mesh) {
    QVector<int> corners;
    for (const Face face : mesh.faces)
        for (int vertex : face)
            corners << vertex;
    return corners;
}

Attribute placeOn(const PolyMesh &mesh, AttributeOn on, const QString &name) {
    Attribute place{name, on, AttributeType::Vector3, {}};
    const auto add = [&](const QVector3D &p) { place.values << p.x() << p.y() << p.z(); };
    if (on == AttributeOn::Corner)
        for (int vertex : cornersOf(mesh))
            add(mesh.vertices[vertex]);
    else
        for (const QVector3D &p : mesh.vertices)
            add(p);
    return place;
}

// A mesh that says of every point and corner where it is, of every face
// which it is, and of every edge whether it is one of the first few.
PolyMesh marked(PolyMesh mesh) {
    mesh.attributes = {placeOn(mesh, AttributeOn::Point, "place"), placeOn(mesh, AttributeOn::Corner, "corner place")};
    Attribute number{"number", AttributeOn::Face, AttributeType::Whole, {}};
    for (int f = 0; f < mesh.faces.size(); ++f)
        number.values << float(f + 1);
    Attribute seam{"seam", AttributeOn::Edge, AttributeType::Flag, {}};
    for (qsizetype e = 0; e < meshEdges(mesh).size(); ++e)
        seam.values << (e < 3 ? 1.0f : 0.0f);
    mesh.attributes << number << seam;
    return mesh;
}

// How far the values are from where their points and corners now are.
float astray(const PolyMesh &mesh, AttributeOn on) {
    const Attribute *has = attributeNamed(mesh, on == AttributeOn::Point ? "place" : "corner place");
    const Attribute wants = placeOn(mesh, on, {});
    if (!has || has->values.size() != wants.values.size())
        return INFINITY;
    float most = 0;
    for (qsizetype i = 0; i < wants.values.size(); ++i)
        most = std::max(most, std::abs(has->values[i] - wants.values[i]));
    return most;
}

float seamLength(const PolyMesh &mesh) {
    const QVector<MeshEdge> edges = meshEdges(mesh);
    float length = 0;
    for (qsizetype e = 0; e < edges.size(); ++e)
        if (attributeNamed(mesh, "seam")->values[e] != 0)
            length += (mesh.vertices[edges[e].a] - mesh.vertices[edges[e].b]).length();
    return length;
}

QVector<float> numbers(const PolyMesh &mesh) { return attributeNamed(mesh, "number")->values; }

// Coordinates no two corners share.
PolyMesh withUvs(PolyMesh mesh) {
    Attribute uv{uvName, AttributeOn::Corner, AttributeType::Vector2, {}};
    for (int c = 0; c < mesh.faces.cornerCount(); ++c)
        uv.values << 0.03f * float(c) << 1 - 0.02f * float(c);
    mesh.attributes << uv;
    return mesh;
}
QVector2D uvAt(const PolyMesh &mesh, int corner) {
    const Attribute *uv = ownTextureCoordinates(mesh);
    return {uv->values[corner * 2], uv->values[corner * 2 + 1]};
}
} // namespace

#define PLACED(mesh, within) \
    do { \
        QVERIFY(attributesFit(mesh)); \
        QCOMPARE((mesh).attributes.size(), 4); \
        QVERIFY2(astray(mesh, AttributeOn::Point) <= (within), qPrintable(QString::number(astray(mesh, AttributeOn::Point)))); \
        QVERIFY2(astray(mesh, AttributeOn::Corner) <= (within), qPrintable(QString::number(astray(mesh, AttributeOn::Corner)))); \
    } while (false)

class AttributeTests : public QObject {
    Q_OBJECT

private slots:
    void extrudingKeepsThem() {
        const PolyMesh cube = marked(makePrimitive("cube"));
        const Extrusion lifted = extrudeFaces(cube, {0, 2});
        PLACED(lifted.mesh, 0);
        // The faces keep their numbers, and each wall has that of the face
        // it was pulled up with.
        QCOMPARE(numbers(lifted.mesh).mid(0, 6), numbers(cube));
        for (qsizetype f = 6; f < lifted.mesh.faces.size(); ++f)
            QVERIFY(numbers(lifted.mesh)[f] == 1 || numbers(lifted.mesh)[f] == 3);

        PolyMesh plane = marked(makePrimitive("plane"));
        const Extrusion edge = extrudeEdges(plane, {meshEdges(plane).first()});
        PLACED(edge.mesh, 0);
        QCOMPARE(numbers(edge.mesh), (QVector<float>{1, 1}));
    }

    void deletingKeepsTheRest() {
        const PolyMesh ball = marked(makePrimitive("sphere"));
        const PolyMesh left = deleteFaces(ball, {0, 5, 40});
        PLACED(left, 0);
        QVector<float> wants = numbers(ball);
        for (int f : {40, 5, 0})
            wants.remove(f);
        QCOMPARE(numbers(left), wants);
        PLACED(deleteVertices(ball, {3, 17}), 0);
        PLACED(deleteEdges(ball, {meshEdges(ball)[50]}), 0);
    }

    void subdividingBlendsThem() {
        const PolyMesh cube = marked(makePrimitive("cube"));
        const PolyMesh some = subdivideFaces(cube, {0, 3});
        PLACED(some, 1e-6f);
        // Half a seam is a seam, and the seam is as long as it was.
        QVERIFY(std::abs(seamLength(some) - seamLength(cube)) < 1e-5f);

        // Subdivision moves what it cuts, so the places are those of a cube
        // cut without being smoothed; every value is still a blend.
        const PolyMesh smooth = subdivided(cube, 2);
        QVERIFY(attributesFit(smooth));
        QCOMPARE(smooth.faces.size(), 96);
        PolyMesh flat = smooth;
        for (qsizetype v = 0; v < flat.vertices.size(); ++v) {
            const float *p = attributeNamed(smooth, "place")->values.constData() + v * 3;
            flat.vertices[v] = {p[0], p[1], p[2]};
            QCOMPARE(std::max({std::abs(p[0]), std::abs(p[1]), std::abs(p[2])}), 0.5f);
        }
        QVERIFY(astray(flat, AttributeOn::Corner) < 1e-6f);
        QCOMPARE(seamLength(flat), seamLength(cube));
        for (int f = 0; f < 96; ++f)
            QCOMPARE(numbers(smooth)[f], float(f / 16 + 1));
        // The shape is what it is without them.
        QVERIFY(withoutAttributes(smooth) == subdivided(makePrimitive("cube"), 2));
    }

    void insetsBevelsAndCutsKeepThem() {
        const PolyMesh cube = marked(makePrimitive("cube"));
        const ShapeResult inset = insetFaces(cube, {1}, 0.1f);
        QVERIFY(inset.ok());
        PLACED(inset.mesh, 1e-5f);
        QCOMPARE(seamLength(inset.mesh), seamLength(cube));

        const ShapeResult cut = loopCut(cube, meshEdges(cube).first(), 3);
        QVERIFY(cut.ok());
        PLACED(cut.mesh, 1e-5f);
        QVERIFY(std::abs(seamLength(cut.mesh) - seamLength(cube)) < 1e-5f);

        // A bevel rounds off its edge, by less than its width.
        const ShapeResult bevel = bevelEdges(cube, {meshEdges(cube).first()}, 0.1f, 3);
        QVERIFY(bevel.ok());
        PLACED(bevel.mesh, 0.1f);
        for (int f = 0; f < 6; ++f)
            QCOMPARE(numbers(bevel.mesh)[f], float(f + 1));
        QVERIFY(!numbers(bevel.mesh).contains(0));

        // What an edit doesn't touch comes through to the last digit.
        const PolyMesh ball = marked(makePrimitive("sphere"));
        const ShapeResult small = insetFaces(ball, {100}, 0.01f);
        QVERIFY(small.ok());
        const Attribute *before = attributeNamed(ball, "corner place"), *after = attributeNamed(small.mesh, "corner place");
        const QVector<int> corners = cornersOf(ball);
        qsizetype start = 0;
        for (int f = 0; f < 100; ++f)
            start += ball.faces.at(f).size();
        QCOMPARE(after->values.mid(0, start * 3), before->values.mid(0, start * 3));
    }

    void solidsKeepBoth() {
        const PolyMesh a = marked(makePrimitive("cube"));
        PolyMesh b = makePrimitive("cylinder");
        for (QVector3D &v : b.vertices)
            v = v * 0.6f + QVector3D(0.3f, 0.35f, 0.1f);
        b = marked(b);
        for (BooleanKind kind : {BooleanKind::Union, BooleanKind::Difference, BooleanKind::Intersection}) {
            const ShapeResult result = meshBoolean(a, b, kind);
            QVERIFY(result.ok());
            PLACED(result.mesh, 1e-4f);
            QVERIFY(!numbers(result.mesh).contains(0));
        }
        // Only one of them has a colour: the other's faces have none.
        PolyMesh red = makePrimitive("cube");
        Attribute paint{"paint", AttributeOn::Face, AttributeType::Color, {}};
        for (int f = 0; f < 6; ++f)
            paint.values << 1 << 0 << 0 << 1;
        red.attributes << paint;
        const ShapeResult mixed = meshBoolean(red, withoutAttributes(b), BooleanKind::Difference);
        QVERIFY(mixed.ok());
        const QVector<float> colors = attributeNamed(mixed.mesh, "paint")->values;
        for (int f = 0; f < mixed.mesh.faces.size(); ++f)
            QCOMPARE(colors[f * 4], mixed.faces.contains(f) ? 0.0f : 1.0f);
        // And the shape is what it is without any.
        QVERIFY(withoutAttributes(meshBoolean(a, b, BooleanKind::Union).mesh)
                == meshBoolean(withoutAttributes(a), withoutAttributes(b), BooleanKind::Union).mesh);
    }

    void modifiersKeepThem() {
        const PolyMesh cube = marked(makePrimitive("cube"));
        Modifier copies;
        copies.type = Modifier::Array;
        copies.count = 3;
        copies.offset = {2, 0, 0};
        PolyMesh row = applyModifiers(cube, {copies}, {1, 1, 1});
        QVERIFY(attributesFit(row));
        QCOMPARE(row.faces.size(), 18);
        QCOMPARE(numbers(row).mid(12, 6), numbers(cube));
        QVERIFY(std::abs(seamLength(row) - 3 * seamLength(cube)) < 1e-5f);

        // The reflection of a corner has what the corner had, though its
        // face runs the other way round.
        PolyMesh aside = makePrimitive("cube");
        for (QVector3D &v : aside.vertices)
            v += QVector3D(1, 0, 0);
        Modifier mirror;
        mirror.type = Modifier::Mirror;
        mirror.axes[0] = true;
        PolyMesh pair = applyModifiers(marked(aside), {mirror}, {1, 1, 1});
        QCOMPARE(pair.faces.size(), 12);
        for (QVector3D &v : pair.vertices)
            v.setX(std::abs(v.x()));
        PLACED(pair, 0);
        QCOMPARE(numbers(pair).mid(6), numbers(pair).mid(0, 6));

        PLACED(turnedOver(cube), 0);
    }

    void aFileKeepsThem() {
        PolyMesh mesh = marked(makePrimitive("cone"));
        mesh.attributes << Attribute{"uv", AttributeOn::Corner, AttributeType::Vector2, {}};
        for (int i = 0; i < mesh.faces.cornerCount(); ++i)
            mesh.attributes.last().values << 0.1f * float(i) << 1.0f / float(i + 3);
        QVERIFY(attributesFit(mesh));
        Backend backend;
        const int id = backend.addMesh(mesh);
        QVERIFY(id >= 0);
        const QByteArray saved = sceneToJson(backend.objects());
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(saved, &read, &error));
        QCOMPARE(read.size(), 1);
        QVERIFY(read[0].mesh == mesh);
        QCOMPARE(sceneToJson(read), saved);
        // Nothing is said of a mesh that has none.
        Backend plain;
        plain.addMesh(withoutAttributes(mesh));
        QVERIFY(!sceneToJson(plain.objects()).contains("attributes"));
    }

    void aFileSaysWhatIsWrongWithAMesh() {
        const auto why = [](const char *mesh) {
            const QByteArray file = QByteArray("{'format': 'omablend', 'version': 2, 'objects': [{'name': 'A', 'kind': 'cube', 'position': [0, 0, 0], "
                                                "'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'mesh': ") + mesh + "}]}";
            QVector<SceneObject> objects;
            SceneError error;
            const bool read = sceneFromJson(QByteArray(file).replace('\'', '"'), &objects, &error);
            return read ? QString() : error.kind == SceneError::BadMesh ? error.args.value(1) : QString("another error");
        };
        QCOMPARE(why("{'vertices': [[0,0,0],[1,0,0],[0,1,0]], 'faces': [[0,1,2]]}"), QString());
        QCOMPARE(why("5"), QString("it needs vertices and faces, each a list"));
        QCOMPARE(why("{'vertices': [[0,0,0],[1,0],[0,1,0]], 'faces': [[0,1,2]]}"), QString("vertices[1] must be three numbers"));
        QCOMPARE(why("{'vertices': [[0,0,0],[1,0,0],[0,1,0]], 'faces': [[0,1,3]]}"), QString("faces[0][2] must be a vertex's number, from 0 to 2"));
        QCOMPARE(why("{'vertices': [[0,0,0],[1,0,0],[0,1,0]], 'faces': [[0,1,1]]}"), QString("faces[0] names vertex 1 twice"));
        QCOMPARE(why("{'vertices': [[0,0,0],[1,0,0],[0,1,0]], 'faces': [[0,1]]}"), QString("faces[0] must list three or more vertices"));
        QCOMPARE(why("{'vertices': [[0,0,0],[1,0,0],[0,1,0]], 'faces': [[0,1,2]], 'attributes': [{'name': 'w', 'on': 'point', 'type': 'number', 'values': [1]}]}"),
                 QString("attributes[0] has 1 values, but the mesh has 3 points"));
    }

    void whatDoesNotFitIsRefused() {
        const PolyMesh cube = makePrimitive("cube");
        const auto refusal = [&](const char *json) {
            PolyMesh mesh = cube;
            QString why;
            const bool ok = attributesFromJson(QJsonDocument::fromJson(QByteArray(json).replace('\'', '"')).array(), &mesh, &why);
            return ok ? QString() : why;
        };
        QCOMPARE(refusal("[{'name':'a','on':'edge','type':'number','edges':[[0,1]],'values':[2]}]"), QString());
        QCOMPARE(refusal("[{'on':'point'}]"), QString("attributes[0] needs a name"));
        QCOMPARE(refusal("[{'name':'a','on':'side','type':'number','values':[]}]"),
                 QString("attributes[0] needs on: point, edge, face or corner"));
        QCOMPARE(refusal("[{'name':'a','on':'face','type':'number','values':[1,2]}]"),
                 QString("attributes[0] has 2 values, but the mesh has 6 faces"));
        QCOMPARE(refusal("[{'name':'a','on':'face','type':'whole','values':[1,2,3,4,5,6.5]}]"),
                 QString("attributes[0] has values[5], which must be a whole number from -16777216 to 16777216"));
        QCOMPARE(refusal("[{'name':'a','on':'edge','type':'flag','edges':[[0,7]],'values':[true]}]"),
                 QString("attributes[0] has edges[0], which must be two vertex numbers [a, b] with an edge between them"));
        QVERIFY(refusal("[{'name':'a','on':'edge','type':'flag','edges':[],'values':[]},{'name':'a','on':'edge','type':'flag','edges':[],'values':[]}]").contains("attributes[1] has the name"));
    }

    // A mesh's own coordinates are what a texture is laid by, and go out to
    // glTF and OBJ and come back the same.
    void texturesUseThem() {
        const PolyMesh cube = withUvs(makePrimitive("cube"));
        TextureMapping mapping;
        const QVector<QVector<QVector2D>> laid = textureCoordinates(cube, mapping);
        QCOMPARE(laid[2][3], uvAt(cube, 2 * 4 + 3));
        mapping.size = 2;
        QCOMPARE(textureCoordinates(cube, mapping)[2][3], uvAt(cube, 2 * 4 + 3) / 2);
        // With a name that isn't uv, the shape's are used.
        PolyMesh other = cube;
        other.attributes[0].name = "second";
        QCOMPARE(textureCoordinates(other, mapping), textureCoordinates(makePrimitive("cube"), mapping));
    }

    void filesCarryUvs_data() {
        QTest::addColumn<QString>("name");
        QTest::newRow("glTF") << "model.glb";
        QTest::newRow("OBJ") << "model.obj";
    }
    void filesCarryUvs() {
        QFETCH(QString, name);
        const PolyMesh cube = withUvs(makePrimitive("cube"));
        for (const QVector3D &scale : {QVector3D(1, 1, 1), QVector3D(-1, 1, 1)}) {
            QTemporaryDir folder;
            const QString path = folder.filePath(name);
            Backend backend;
            const int id = backend.addMesh(cube);
            backend.setTransform(id, {}, {}, scale);
            QVERIFY2(name.endsWith(".glb") ? backend.exportGltf(path) : backend.exportObj(path), qPrintable(backend.error()));
            const ObjImport back = readModel(path);
            QVERIFY(back.ok());
            QCOMPARE(back.objects.size(), 1);
            const PolyMesh &mesh = back.objects[0].mesh;
            QVERIFY(attributesFit(mesh));
            QVERIFY(ownTextureCoordinates(mesh));
            // Each corner is still where its coordinates say.
            const QVector<int> corners = cornersOf(mesh);
            const SceneObject &object = back.objects[0];
            for (int c = 0; c < corners.size(); ++c) {
                const QVector3D at = object.position + mesh.vertices[corners[c]] * object.scale;
                bool found = false;
                for (int o = 0; o < 24 && !found; ++o)
                    found = (cube.vertices[cornersOf(cube)[o]] * scale - at).length() < 1e-5f
                        && (uvAt(cube, o) - uvAt(mesh, c)).length() < 1e-5f;
                QVERIFY2(found, qPrintable(QString("corner %1 at %2 %3").arg(c).arg(uvAt(mesh, c).x()).arg(uvAt(mesh, c).y())));
            }
        }
        // And a mesh with none comes back with none.
        QTemporaryDir folder;
        Backend plain;
        plain.addMesh(makePrimitive("cube"));
        QVERIFY(name.endsWith(".glb") ? plain.exportGltf(folder.filePath(name)) : plain.exportObj(folder.filePath(name)));
        QVERIFY(readModel(folder.filePath(name)).objects[0].mesh.attributes.isEmpty());
    }

    void undoBringsThemBack() {
        Backend backend;
        const int id = backend.addMesh(marked(makePrimitive("cube")));
        const PolyMesh before = backend.objects().first().mesh;
        backend.setEditing(true);
        backend.setElementMode("face");
        backend.selectElement(2);
        QVERIFY(backend.subdivideElements());
        const PolyMesh after = backend.objects().first().mesh;
        PLACED(after, 1e-6f);
        QVERIFY(after != before);
        backend.undo();
        QVERIFY(backend.objects().first().mesh == before);
        backend.redo();
        QVERIFY(backend.objects().first().mesh == after);
        Q_UNUSED(id)
    }
};

QTEST_MAIN(AttributeTests)
#include "attribute_tests.moc"
