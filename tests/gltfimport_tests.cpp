// glTF import: a round trip through this app's own export, every way an
// accessor can hold a shape, the node tree and what it does to an object's
// place, materials, cameras and lights, what is said to be left out, and
// files that must be refused. Every file is made here, byte by byte, so what
// is read is checked against the format and never against another tool.

#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <cmath>

#include "backend.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "lights.h"
#include "meshedit.h"
#include "meshes.h"
#include "scenefile.h"
#include "shownscene.h"

namespace {
enum { I8 = 5120, U8 = 5121, I16 = 5122, U16 = 5123, U32 = 5125, F32 = 5126 };

QByteArray packed(const QVector<double> &numbers, int component) {
    QByteArray out;
    auto add = [&](auto value) {
        const auto little = qToLittleEndian(value);
        out.append(reinterpret_cast<const char *>(&little), sizeof little);
    };
    for (double n : numbers) {
        switch (component) {
        case I8: add(qint8(n)); break;
        case U8: add(quint8(n)); break;
        case I16: add(qint16(n)); break;
        case U16: add(quint16(n)); break;
        case U32: add(quint32(n)); break;
        default: add(float(n));
        }
    }
    return out;
}

QByteArray glbOf(const QJsonObject &root, QByteArray bin) {
    QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    while (json.size() % 4)
        json += ' ';
    while (bin.size() % 4)
        bin += '\0';
    auto word = [](quint32 value) { return packed({double(value)}, U32); };
    QByteArray out = "glTF" + word(2) + word(quint32(12 + 8 + json.size() + (bin.isEmpty() ? 0 : 8 + bin.size())));
    out += word(quint32(json.size())) + "JSON" + json;
    if (!bin.isEmpty())
        out += word(quint32(bin.size())) + QByteArray("BIN\0", 4) + bin;
    return out;
}

// A glTF file being put together.
struct Maker {
    QByteArray bin;
    QJsonArray views, accessors, meshes, materials, nodes;
    QJsonObject more; // Anything else at the root, laid over the rest.

    int view(const QByteArray &bytes, int stride = 0) {
        while (bin.size() % 4)
            bin += '\0';
        QJsonObject entry{{"buffer", 0}, {"byteOffset", int(bin.size())}, {"byteLength", int(bytes.size())}};
        if (stride)
            entry.insert("byteStride", stride);
        bin += bytes;
        views << entry;
        return int(views.size() - 1);
    }
    int accessor(const QJsonObject &entry) {
        accessors << entry;
        return int(accessors.size() - 1);
    }
    int positions(const QVector<double> &numbers, int component = F32, bool normalized = false) {
        QJsonObject entry{{"bufferView", view(packed(numbers, component))}, {"componentType", component},
                          {"count", int(numbers.size() / 3)}, {"type", "VEC3"}};
        if (normalized)
            entry.insert("normalized", true);
        return accessor(entry);
    }
    int indices(const QVector<double> &numbers, int component = U16) {
        return accessor({{"bufferView", view(packed(numbers, component))}, {"componentType", component},
                         {"count", int(numbers.size())}, {"type", "SCALAR"}});
    }
    static QJsonObject primitive(int positions, int indices = -1, int material = -1, int mode = 4) {
        QJsonObject out{{"attributes", QJsonObject{{"POSITION", positions}}}, {"mode", mode}};
        if (indices >= 0)
            out.insert("indices", indices);
        if (material >= 0)
            out.insert("material", material);
        return out;
    }
    int mesh(const QJsonArray &primitives, const QString &name = {}) {
        QJsonObject entry{{"primitives", primitives}};
        if (!name.isEmpty())
            entry.insert("name", name);
        meshes << entry;
        return int(meshes.size() - 1);
    }
    // One triangle, (0,0,0) (1,0,0) (0,1,0), as a mesh.
    int triangle() { return mesh({primitive(positions({0, 0, 0, 1, 0, 0, 0, 1, 0}))}); }
    int node(const QJsonObject &entry) {
        nodes << entry;
        return int(nodes.size() - 1);
    }
    QJsonObject root() const {
        QJsonObject out{{"asset", QJsonObject{{"version", "2.0"}}}, {"accessors", accessors}, {"bufferViews", views},
                        {"meshes", meshes}, {"materials", materials}, {"nodes", nodes}, {"scene", 0},
                        {"buffers", QJsonArray{QJsonObject{{"byteLength", int(bin.size())}}}}};
        QJsonArray all;
        for (int i = 0; i < nodes.size(); ++i)
            all << i;
        out.insert("scenes", QJsonArray{QJsonObject{{"nodes", all}}});
        for (auto it = more.begin(); it != more.end(); ++it)
            out.insert(it.key(), it.value());
        return out;
    }
    QByteArray glb() const { return glbOf(root(), bin); }
};

bool near(const QVector3D &a, const QVector3D &b, float within = 1e-4f) { return (a - b).length() <= within; }

// Scale, then rotate, then translate, as Qt Quick 3D's Node does.
QMatrix4x4 modelOf(const SceneObject &object) {
    QMatrix4x4 model;
    model.translate(object.position);
    model.rotate(QQuaternion::fromEulerAngles(object.rotation));
    model.scale(object.scale);
    return model;
}

QVector<QVector3D> inWorld(const SceneObject &object, const PolyMesh &mesh) {
    QVector<QVector3D> out;
    for (const QVector3D &v : mesh.vertices)
        out << modelOf(object).map(v);
    return out;
}

// Every point of each list is a point of the other.
bool samePoints(const QVector<QVector3D> &a, const QVector<QVector3D> &b, float within = 1e-4f) {
    auto covers = [&](const QVector<QVector3D> &from, const QVector<QVector3D> &to) {
        return std::all_of(from.cbegin(), from.cend(), [&](const QVector3D &p) {
            return std::any_of(to.cbegin(), to.cend(), [&](const QVector3D &q) { return near(p, q, within); });
        });
    };
    return a.size() == b.size() && covers(a, b) && covers(b, a);
}

// Every edge belongs to exactly two faces, which go along it opposite ways.
bool isClosed(const PolyMesh &mesh) {
    QHash<QPair<int, int>, int> ways;
    for (const QVector<int> &face : mesh.faces)
        for (int i = 0; i < face.size(); ++i)
            ++ways[{face[i], face[(i + 1) % face.size()]}];
    for (auto it = ways.cbegin(); it != ways.cend(); ++it)
        if (it.value() != 1 || ways.value({it.key().second, it.key().first}) != 1)
            return false;
    return !mesh.isEmpty();
}

// Whether a scene file can hold these and give them back.
bool survivesAScene(const QVector<SceneObject> &objects) {
    QVector<SceneObject> read;
    SceneError error;
    return sceneFromJson(sceneToJson(objects), &read, &error) && read.size() == objects.size();
}

const QVector<double> square{0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0};
const QVector<QVector3D> squareCorners{{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
} // namespace

class GltfImportTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    int m_files = 0;

    QString write(const QByteArray &data, const QString &name = {}) {
        const QString path = m_dir.filePath(name.isEmpty() ? QString("file-%1.glb").arg(++m_files) : name);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() ? path : QString();
    }
    ObjImport import(const QByteArray &data, QStringList *leftOut = nullptr) {
        ObjImport result;
        readGltf(write(data), &result, nullptr, leftOut);
        return result;
    }
    static QString why(const ObjImport &result) { return result.error.args.join(": "); }

private slots:
    void namesOfGltfFiles() {
        QVERIFY(isGltfPath("a.glb"));
        QVERIFY(isGltfPath("/x/A.GLTF"));
        QVERIFY(!isGltfPath("a.obj"));
        QVERIFY(!isGltfPath("glb"));
    }

    // What Omablend writes comes back in the same place, of the same shape
    // and look, each mesh in one closed piece again.
    void roundTripThroughOurOwnExport() {
        Backend backend;
        const int cube = backend.add("cube");
        backend.setTransform(cube, {1, 2, 3}, {10, 20, 30}, {1, 2, 0.5f});
        backend.setColor(cube, QColor("#ff8000"));
        backend.setMaterial({cube}, "metallic", 0.25);
        backend.setMaterial({cube}, "roughness", 0.1);
        const int sphere = backend.add("sphere");
        backend.setTransform(sphere, {-2, 0, 1}, {0, 45, 0}, {-1, 1, 1});
        backend.setColor(sphere, QColor("#3366cc"));
        backend.setMaterial({sphere}, "emission", 0.5);
        const int cylinder = backend.add("cylinder");
        backend.setTransform(cylinder, {0, 1, -3}, {90, 0, 0}, {0.5f, 3, 0.5f});
        backend.setMaterial({cylinder}, "emission", 5);
        const int torus = backend.add("torus");
        backend.setTransform(torus, {4, 0, 0}, {-90, 0, 180}, {1, 1, 1});
        backend.addModifier(torus, "array");

        ObjImport result;
        SceneError error;
        QStringList leftOut;
        const QString path = write(glbBytes(backend.objects()));
        QVERIFY2(readGltf(path, &result, &error, &leftOut), qPrintable(why(result)));
        QVERIFY(result.ok());
        QCOMPARE(error.kind, SceneError::None);
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(result.file, QFileInfo(path).fileName());
        QCOMPARE(result.objects.size(), backend.objects().size());
        for (int i = 0; i < result.objects.size(); ++i) {
            const SceneObject &was = backend.objects()[i], &is = result.objects[i];
            QCOMPARE(is.kind, importedKind);
            QCOMPARE(is.id, 0);
            QCOMPARE(is.name, was.name);
            QCOMPARE(is.position, was.position);
            QCOMPARE(is.scale, was.scale);
            QCOMPARE(is.color, was.color);
            QCOMPARE(is.material.metallic, was.material.metallic);
            QCOMPARE(is.material.roughness, was.material.roughness);
            QCOMPARE(is.material.emission, was.material.emission);
            const PolyMesh mesh = evaluatedMesh(was);
            QVERIFY(isValidMesh(is.mesh));
            QCOMPARE(is.mesh.vertices.size(), mesh.vertices.size());
            QVERIFY(samePoints(inWorld(is, is.mesh), inWorld(was, mesh)));
            QCOMPARE(isClosed(is.mesh), isClosed(mesh));
        }
        QCOMPARE(result.objects[0].rotation, QVector3D(10, 20, 30));
        QCOMPARE(result.objects[2].rotation, QVector3D(90, 0, 0));
        QVERIFY(isClosed(result.objects[0].mesh));
        QVERIFY(survivesAScene(result.objects));
        // Written again, it is the same file but for the triangles' order.
        ObjImport again = import(glbBytes(result.objects));
        QCOMPARE(again.objects.size(), result.objects.size());
        QCOMPARE(again.objects[0].mesh.faces.size(), result.objects[0].mesh.faces.size());
    }

    void anglesHoldEveryTurning() {
        QRandomGenerator random(7);
        for (int i = 0; i < 300; ++i) {
            const QVector3D angles = i < 27 ? QVector3D(i % 3 - 1, i / 3 % 3 - 1, i / 9 - 1) * 90
                                            : QVector3D(random.bounded(360.0) - 180, random.bounded(360.0) - 180,
                                                        random.bounded(360.0) - 180);
            const QQuaternion q = QQuaternion::fromEulerAngles(angles);
            Maker maker;
            maker.node({{"mesh", maker.triangle()}, {"rotation", QJsonArray{q.x(), q.y(), q.z(), q.scalar()}}});
            const ObjImport result = import(maker.glb());
            QVERIFY(result.ok());
            const QQuaternion back = QQuaternion::fromEulerAngles(result.objects[0].rotation);
            for (const QVector3D &axis : {QVector3D(1, 0, 0), QVector3D(0, 1, 0), QVector3D(0, 0, 1)})
                QVERIFY2(near(back.rotatedVector(axis), q.rotatedVector(axis), 2e-5f),
                         qPrintable(QString("%1 %2 %3").arg(angles.x()).arg(angles.y()).arg(angles.z())));
        }
    }

    void everyIndexType_data() {
        QTest::addColumn<int>("component");
        QTest::newRow("unsigned byte") << int(U8);
        QTest::newRow("unsigned short") << int(U16);
        QTest::newRow("unsigned int") << int(U32);
    }
    void everyIndexType() {
        QFETCH(int, component);
        Maker maker;
        const int positions = maker.positions(square);
        maker.node({{"mesh", maker.mesh({Maker::primitive(positions, maker.indices({0, 1, 2, 0, 2, 3}, component))})}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].mesh.vertices, squareCorners);
        QCOMPARE(result.objects[0].mesh.faces, (QVector<QVector<int>>{{0, 1, 2}, {0, 2, 3}}));
    }

    // KHR_mesh_quantization's types too, each as the format turns it into
    // a number.
    void everyPositionType_data() {
        QTest::addColumn<int>("component");
        QTest::addColumn<bool>("normalized");
        QTest::addColumn<double>("written");
        QTest::addColumn<double>("meant");
        QTest::newRow("float") << int(F32) << false << 2.5 << 2.5;
        QTest::newRow("byte") << int(I8) << false << -5.0 << -5.0;
        QTest::newRow("byte, normalized") << int(I8) << true << -128.0 << -1.0;
        QTest::newRow("unsigned byte") << int(U8) << false << 200.0 << 200.0;
        QTest::newRow("unsigned byte, normalized") << int(U8) << true << 51.0 << 0.2;
        QTest::newRow("short") << int(I16) << false << -300.0 << -300.0;
        QTest::newRow("short, normalized") << int(I16) << true << 32767.0 << 1.0;
        QTest::newRow("unsigned short") << int(U16) << false << 40000.0 << 40000.0;
        QTest::newRow("unsigned short, normalized") << int(U16) << true << 13107.0 << 0.2;
    }
    void everyPositionType() {
        QFETCH(int, component);
        QFETCH(bool, normalized);
        QFETCH(double, written);
        QFETCH(double, meant);
        Maker maker;
        maker.node({{"mesh", maker.mesh({Maker::primitive(
                                 maker.positions({0, 0, 0, written, 0, 0, 0, written, 0}, component, normalized))})}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].mesh.vertices,
                 (QVector<QVector3D>{{0, 0, 0}, {float(meant), 0, 0}, {0, float(meant), 0}}));
    }

    void stridesAndOffsets() {
        // Position, then three floats of something else, with a header of
        // eight bytes before the first.
        QVector<double> numbers{9, 9};
        for (int i = 0; i < 4; ++i)
            numbers << square[3 * i] << square[3 * i + 1] << square[3 * i + 2] << 7 << 7 << 7;
        Maker maker;
        const int view = maker.view(packed(numbers, F32), 24);
        const int positions = maker.accessor({{"bufferView", view}, {"byteOffset", 8}, {"componentType", F32}, {"count", 4}, {"type", "VEC3"}});
        maker.node({{"mesh", maker.mesh({Maker::primitive(positions, maker.indices({0, 1, 2, 0, 2, 3}))})}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].mesh.vertices, squareCorners);
    }

    void sparseAccessors_data() {
        QTest::addColumn<bool>("overData");
        QTest::newRow("over a buffer view") << true;
        QTest::newRow("over zeros") << false;
    }
    void sparseAccessors() {
        QFETCH(bool, overData);
        Maker maker;
        QJsonObject entry{{"componentType", F32}, {"count", 4}, {"type", "VEC3"}};
        if (overData)
            entry.insert("bufferView", maker.view(packed({0, 0, 0, 1, 0, 0, 5, 5, 5, 0, 1, 0}, F32)));
        const QVector<double> places = overData ? QVector<double>{2} : QVector<double>{1, 2, 3};
        const QVector<double> values = overData ? QVector<double>{1, 1, 0} : QVector<double>{1, 0, 0, 1, 1, 0, 0, 1, 0};
        entry.insert("sparse", QJsonObject{{"count", int(places.size())},
                                           {"indices", QJsonObject{{"bufferView", maker.view(packed(places, U8))}, {"componentType", U8}}},
                                           {"values", QJsonObject{{"bufferView", maker.view(packed(values, F32))}}}});
        const int positions = maker.accessor(entry);
        maker.node({{"mesh", maker.mesh({Maker::primitive(positions, maker.indices({0, 1, 2, 0, 2, 3}))})}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].mesh.vertices, squareCorners);
    }

    void stripsFansAndLooseTriangles() {
        const QVector<double> zigzag{0, 0, 0, 1, 0, 0, 0, 1, 0, 1, 1, 0, 0, 2, 0};
        auto normals = [](const PolyMesh &mesh) {
            QVector<QVector3D> out;
            for (int f = 0; f < mesh.faces.size(); ++f)
                out << faceNormal(mesh, f);
            return out;
        };
        {
            Maker maker;
            maker.node({{"mesh", maker.mesh({Maker::primitive(maker.positions(zigzag), -1, -1, 5)})}});
            const ObjImport result = import(maker.glb());
            QVERIFY2(result.ok(), qPrintable(why(result)));
            QCOMPARE(result.objects[0].mesh.faces.size(), 3);
            for (const QVector3D &normal : normals(result.objects[0].mesh))
                QVERIFY(near(normal.normalized(), {0, 0, 1}));
        }
        {
            // Two strips in one, joined by repeated corners, which are no
            // faces and nothing lost either.
            Maker maker;
            const int positions = maker.positions(zigzag);
            maker.node({{"mesh", maker.mesh({Maker::primitive(positions, maker.indices({0, 1, 2, 2, 2, 3, 4}), -1, 5)})}});
            const ObjImport result = import(maker.glb());
            QVERIFY2(result.ok(), qPrintable(why(result)));
            QCOMPARE(result.objects[0].mesh.faces.size(), 2);
            QCOMPARE(result.droppedFaces, 0);
            for (const QVector3D &normal : normals(result.objects[0].mesh))
                QVERIFY(near(normal.normalized(), {0, 0, 1}));
        }
        {
            Maker maker;
            maker.node({{"mesh", maker.mesh({Maker::primitive(maker.positions(square), -1, -1, 6)})}});
            const ObjImport result = import(maker.glb());
            QVERIFY2(result.ok(), qPrintable(why(result)));
            QCOMPARE(result.objects[0].mesh.faces.size(), 2);
            for (const QVector3D &normal : normals(result.objects[0].mesh))
                QVERIFY(near(normal.normalized(), {0, 0, 1}));
        }
        {
            // No indices: every three positions a triangle, a seventh left.
            Maker maker;
            maker.node({{"mesh", maker.mesh({Maker::primitive(maker.positions(
                                     {0, 0, 0, 1, 0, 0, 1, 1, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0, 9, 9, 9}))})}});
            const ObjImport result = import(maker.glb());
            QVERIFY2(result.ok(), qPrintable(why(result)));
            QCOMPARE(result.objects[0].mesh.vertices, squareCorners);
            QCOMPARE(result.objects[0].mesh.faces.size(), 2);
        }
    }

    // A cube as exporters write one, four vertices a side for its normals.
    void verticesSplitForNormalsAreOneAgain() {
        const PolyMesh cube = makePrimitive("cube");
        QVector<double> numbers, corners;
        for (const QVector<int> &face : cube.faces) {
            const int first = int(numbers.size() / 3);
            for (int corner : face)
                numbers << cube.vertices[corner].x() << cube.vertices[corner].y() << cube.vertices[corner].z();
            corners << first << first + 1 << first + 2 << first << first + 2 << first + 3;
        }
        Maker maker;
        const int positions = maker.positions(numbers);
        maker.node({{"mesh", maker.mesh({Maker::primitive(positions, maker.indices(corners))})}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].mesh.vertices.size(), 8);
        QCOMPARE(result.objects[0].mesh.faces.size(), 12);
        QVERIFY(isClosed(result.objects[0].mesh));

        // 0 and -0 are one place; a triangle folded flat by it is counted.
        Maker folded;
        folded.node({{"mesh", folded.mesh({Maker::primitive(folded.positions(
                                  {0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 0, -0.0, 0, -0.0, 7, 7, 7}))})}});
        const ObjImport rest = import(folded.glb());
        QVERIFY(rest.ok());
        QCOMPARE(rest.droppedFaces, 1);
        QCOMPARE(rest.objects[0].mesh.faces.size(), 1);
        QCOMPARE(rest.objects[0].mesh.vertices.size(), 3);
    }

    void eachMaterialIsAPart() {
        Maker maker;
        maker.materials = {QJsonObject{{"name", "Wood"}, {"pbrMetallicRoughness", QJsonObject{{"baseColorFactor", QJsonArray{1, 0, 0, 0.5}}, {"metallicFactor", 0}, {"roughnessFactor", 0.3}}}},
                           QJsonObject{{"alphaMode", "BLEND"}, {"pbrMetallicRoughness", QJsonObject{{"baseColorFactor", QJsonArray{0, 0, 1, 0.5}}}}}};
        const int a = maker.positions({0, 0, 0, 1, 0, 0, 0, 1, 0}), b = maker.positions({1, 0, 0, 1, 1, 0, 0, 1, 0});
        maker.node({{"name", " Chair "}, {"mesh", maker.mesh({Maker::primitive(a, -1, 0), Maker::primitive(b, -1, 1), Maker::primitive(b)})}});
        // Pieces of one material are one connected shape.
        maker.node({{"mesh", maker.mesh({Maker::primitive(a, -1, 0), Maker::primitive(b, -1, 0)}, "Seat")}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects.size(), 2);
        QCOMPARE(result.objects[0].name, "Chair");
        QCOMPARE(result.objects[1].name, "Seat");
        // The first is the object's own, and the others are named as they are
        // or by their place.
        const QVector<MaterialPart> &parts = result.objects[0].parts;
        QCOMPARE(parts.size(), 2);
        QCOMPARE(parts[0].name, "Material 2");
        QCOMPARE(parts[1].name, "Material 3");
        QCOMPARE(partOfFaces(result.objects[0].mesh, 2), (QVector<int>{0, 1, 2}));
        QCOMPARE(result.objects[0].mesh.vertices.size(), 4);
        QVERIFY(result.objects[1].parts.isEmpty());
        // An opaque material's alpha means nothing.
        QCOMPARE(result.objects[0].color, QColor(255, 0, 0));
        QCOMPARE(result.objects[0].material.metallic, 0.0f);
        QCOMPARE(result.objects[0].material.roughness, 0.3f);
        QCOMPARE(parts[0].color, QColor(0, 0, 255, 128));
        QCOMPARE(parts[0].material.metallic, 1.0f);
        QCOMPARE(parts[0].material.roughness, 1.0f);
        // None given: as a new object is.
        QCOMPARE(parts[1].color, SceneObject().color);
        QVERIFY(parts[1].material.isDefault());
        QCOMPARE(result.objects[1].mesh.vertices.size(), 4);
        QCOMPARE(result.objects[1].mesh.faces.size(), 2);
    }

    void looks_data() {
        QTest::addColumn<QString>("material");
        QTest::addColumn<QColor>("color");
        QTest::addColumn<float>("emission");
        QTest::addColumn<float>("metallic");
        QTest::addColumn<float>("roughness");
        const QString plain = R"("pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1],"metallicFactor":0,"roughnessFactor":0.5})";
        QTest::newRow("glows in its own colour") << QString(R"({"emissiveFactor":[0.5,0,0],%1})").arg(plain) << QColor(255, 0, 0) << 0.5f << 0.0f << 0.5f;
        QTest::newRow("stronger than one") << QString(R"({"emissiveFactor":[1,0,0],"extensions":{"KHR_materials_emissive_strength":{"emissiveStrength":7}},%1})").arg(plain)
                                           << QColor(255, 0, 0) << 7.0f << 0.0f << 0.5f;
        QTest::newRow("a black lamp takes its glow's colour") << R"({"emissiveFactor":[0,1,0],"pbrMetallicRoughness":{"baseColorFactor":[0,0,0,1],"metallicFactor":0,"roughnessFactor":0.5}})"
                                                              << QColor(0, 255, 0) << 1.0f << 0.0f << 0.5f;
        QTest::newRow("a glow in an image isn't the whole model's") << QString(R"({"emissiveFactor":[1,1,1],"emissiveTexture":{"index":0},%1})").arg(plain)
                                                                    << QColor(255, 0, 0) << 0.0f << 0.0f << 0.5f;
        QTest::newRow("nor is metal in an image") << R"({"pbrMetallicRoughness":{"metallicRoughnessTexture":{"index":0}}})" << QColor(255, 255, 255) << 0.0f << 0.0f << 0.6f;
        QTest::newRow("but a factor with an image is kept") << R"({"pbrMetallicRoughness":{"metallicRoughnessTexture":{"index":0},"metallicFactor":0.2,"roughnessFactor":0.4}})"
                                                            << QColor(255, 255, 255) << 0.0f << 0.2f << 0.4f;
        QTest::newRow("numbers out of range are held to it") << R"({"pbrMetallicRoughness":{"baseColorFactor":[9,-1,0,1],"metallicFactor":4,"roughnessFactor":-2}})"
                                                             << QColor(255, 0, 0) << 0.0f << 1.0f << 0.0f;
    }
    void looks() {
        QFETCH(QString, material);
        QFETCH(QColor, color);
        const QJsonObject entry = QJsonDocument::fromJson(material.toUtf8()).object();
        QVERIFY(!entry.isEmpty());
        Maker maker;
        maker.materials = {entry};
        maker.node({{"mesh", maker.mesh({Maker::primitive(maker.positions(square), maker.indices({0, 1, 2}), 0)})}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].color, color);
        QTEST(result.objects[0].material.emission, "emission");
        QTEST(result.objects[0].material.metallic, "metallic");
        QTEST(result.objects[0].material.roughness, "roughness");
        QVERIFY(survivesAScene(result.objects));
    }

    void parentsCarryTheirChildren() {
        const float half = std::sqrt(0.5f);
        Maker maker;
        const int mesh = maker.triangle();
        maker.node({{"translation", QJsonArray{10, 0, 0}}, {"rotation", QJsonArray{0, half, 0, half}}, {"scale", QJsonArray{2, 2, 2}}, {"children", QJsonArray{1, 2}}});
        maker.node({{"name", "Child"}, {"mesh", mesh}, {"translation", QJsonArray{1, 0, 0}}, {"scale", QJsonArray{1, -3, 1}}});
        // The same place given as a matrix, by columns.
        maker.node({{"name", "Matrix"}, {"mesh", mesh}, {"matrix", QJsonArray{1, 0, 0, 0, 0, 3, 0, 0, 0, 0, 1, 0, 1, 0, 0, 1}}});
        maker.more = {{"scenes", QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}}}};
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects.size(), 2);
        // A quarter turn about Y takes +X to -Z.
        QCOMPARE(result.objects[0].name, "Child");
        QCOMPARE(result.objects[0].position, QVector3D(10, 0, -2));
        QCOMPARE(result.objects[0].rotation, QVector3D(0, 90, 0));
        QCOMPARE(result.objects[0].scale, QVector3D(2, -6, 2));
        QCOMPARE(result.objects[1].position, QVector3D(10, 0, -2));
        QCOMPARE(result.objects[1].scale, QVector3D(2, 6, 2));
    }

    // A stretched parent over a turned child shears it: the shape itself is
    // stretched, and faces still face out where it is mirrored too.
    void shearIsBakedIntoTheShape_data() {
        QTest::addColumn<double>("stretch");
        QTest::newRow("stretched") << 3.0;
        QTest::newRow("stretched and mirrored") << -3.0;
    }
    void shearIsBakedIntoTheShape() {
        QFETCH(double, stretch);
        const PolyMesh cube = makePrimitive("cube");
        QVector<double> numbers, corners;
        for (const QVector3D &v : cube.vertices)
            numbers << v.x() << v.y() << v.z();
        for (const QVector<int> &face : cube.faces)
            corners << face[0] << face[1] << face[2] << face[0] << face[2] << face[3];
        const QQuaternion turn = QQuaternion::fromEulerAngles(0, 0, 45);
        Maker maker;
        const int positions = maker.positions(numbers);
        maker.node({{"scale", QJsonArray{stretch, 1, 1}}, {"children", QJsonArray{1}}});
        maker.node({{"mesh", maker.mesh({Maker::primitive(positions, maker.indices(corners))})}, {"translation", QJsonArray{1, 2, 3}},
                    {"rotation", QJsonArray{turn.x(), turn.y(), turn.z(), turn.scalar()}}});
        maker.more = {{"scenes", QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}}}};
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        const SceneObject &object = result.objects[0];
        QCOMPARE(object.position, QVector3D(float(stretch), 2, 3));
        QCOMPARE(object.rotation, QVector3D());
        QCOMPARE(object.scale, QVector3D(1, 1, 1));
        QVector<QVector3D> expected;
        for (const QVector3D &v : cube.vertices) {
            const QVector3D turned = turn.rotatedVector(v) + QVector3D(1, 2, 3);
            expected << QVector3D(turned.x() * float(stretch), turned.y(), turned.z());
        }
        QVERIFY(samePoints(inWorld(object, object.mesh), expected));
        QVERIFY(isClosed(object.mesh));
        for (int f = 0; f < object.mesh.faces.size(); ++f)
            QVERIFY(QVector3D::dotProduct(faceNormal(object.mesh, f), faceCenter(object.mesh, f)) > 0);
    }

    void scaledAwayAxes() {
        Maker maker;
        const int mesh = maker.triangle();
        maker.node({{"mesh", mesh}, {"scale", QJsonArray{2, 0, 3}}, {"rotation", QJsonArray{0, std::sqrt(0.5), 0, std::sqrt(0.5)}}});
        maker.node({{"mesh", mesh}, {"scale", QJsonArray{0, 0, 3}}});
        maker.node({{"mesh", mesh}, {"scale", QJsonArray{0, 0, 0}}});
        const ObjImport result = import(maker.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].scale, QVector3D(2, 0, 3));
        QCOMPARE(result.objects[0].rotation, QVector3D(0, 90, 0));
        QCOMPARE(result.objects[1].scale, QVector3D(0, 0, 3));
        QCOMPARE(result.objects[2].scale, QVector3D(0, 0, 0));
        QVERIFY(survivesAScene(result.objects));
    }

    void theDefaultSceneIsTheOneRead() {
        Maker maker;
        const int mesh = maker.triangle();
        maker.node({{"name", "First"}, {"mesh", mesh}});
        maker.node({{"name", "Second"}, {"mesh", mesh}, {"children", QJsonArray{2}}});
        maker.node({{"name", "Third"}, {"mesh", mesh}});
        const QJsonArray scenes{QJsonObject{{"nodes", QJsonArray{0}}}, QJsonObject{{"nodes", QJsonArray{1}}}};
        auto names = [&](const QJsonObject &root) {
            QStringList out;
            for (const SceneObject &object : import(glbOf(root, maker.bin)).objects)
                out << object.name;
            return out.join(' ');
        };
        maker.more = {{"scenes", scenes}, {"scene", 1}};
        QCOMPARE(names(maker.root()), "Second Third");
        QJsonObject root = maker.root();
        root.remove("scene");
        QCOMPARE(names(root), "First");
        root.remove("scenes");
        QCOMPARE(names(root), "First Second Third");
    }

    void camerasAndLights() {
        const float half = std::sqrt(0.5f);
        Maker maker;
        maker.more = {{"cameras", QJsonArray{QJsonObject{{"type", "perspective"}, {"perspective", QJsonObject{{"yfov", M_PI / 4}, {"znear", 0.1}}}},
                                             QJsonObject{{"type", "orthographic"}, {"orthographic", QJsonObject()}},
                                             QJsonObject{{"type", "orthographic"}, {"orthographic", QJsonObject{{"xmag", 3}, {"ymag", 1.5}, {"znear", 0.1}, {"zfar", 10}}}}}},
                      {"extensions", QJsonObject{{"KHR_lights_punctual", QJsonObject{{"lights", QJsonArray{
                          QJsonObject{{"type", "directional"}, {"name", "Sky"}, {"intensity", 683}},
                          QJsonObject{{"type", "spot"}, {"intensity", 1000}, {"color", QJsonArray{1, 0, 0}}, {"spot", QJsonObject{{"outerConeAngle", M_PI / 6}}}},
                          QJsonObject{{"type", "spot"}, {"intensity", 250}},
                          QJsonObject{{"type", "point"}, {"intensity", 0}}}}}}}}};
        auto lit = [](int light) { return QJsonObject{{"KHR_lights_punctual", QJsonObject{{"light", light}}}}; };
        maker.node({{"mesh", maker.triangle()}});
        // Down, and stretched by its scale, which turns nothing.
        maker.node({{"name", "Eye"}, {"camera", 0}, {"translation", QJsonArray{0, 5, 0}}, {"rotation", QJsonArray{-half, 0, 0, half}}, {"scale", QJsonArray{1, 4, 2}}});
        maker.node({{"camera", 1}});
        maker.node({{"name", "Plan"}, {"camera", 2}});
        for (int light = 0; light < 4; ++light)
            maker.node({{"extensions", lit(light)}, {"rotation", QJsonArray{-half, 0, 0, half}}});
        QStringList leftOut;
        ObjImport result = import(maker.glb(), &leftOut);
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects.size(), 7);
        // Its numbers are half of what it shows.
        const SceneObject plan = result.objects.takeAt(2);
        QCOMPARE(plan.name, "Plan");
        QCOMPARE(plan.parallelHeight, 3.0f);
        const SceneObject &eye = result.objects[1];
        QCOMPARE(eye.kind, cameraKind);
        QCOMPARE(eye.name, "Eye");
        QCOMPARE(eye.position, QVector3D(0, 5, 0));
        QCOMPARE(eye.rotation, QVector3D(-90, 0, 0));
        QCOMPARE(eye.scale, QVector3D(1, 1, 1));
        QCOMPARE(eye.fieldOfView, 45.0f);
        QVERIFY(!eye.activeCamera);
        QCOMPARE(result.objects[2].kind, "sun");
        QCOMPARE(result.objects[2].name, "Sky");
        QCOMPARE(result.objects[2].rotation, QVector3D(-90, 0, 0));
        QCOMPARE(result.objects[2].strength, initialStrength("sun"));
        QCOMPARE(result.objects[3].kind, "spot");
        QCOMPARE(result.objects[3].name, "Spot");
        QCOMPARE(result.objects[3].color, QColor(255, 0, 0));
        QCOMPARE(result.objects[3].spotAngle, 60.0f);
        QCOMPARE(result.objects[3].strength, initialStrength("spot"));
        QCOMPARE(result.objects[4].strength, initialStrength("spot") / 4);
        QCOMPARE(result.objects[4].spotAngle, 90.0f);
        QCOMPARE(result.objects[5].kind, "point");
        QCOMPARE(result.objects[5].strength, 0.0f);
        QCOMPARE(leftOut.size(), 2);
        QVERIFY(leftOut[0].startsWith("Cameras of a kind"));
        QVERIFY(leftOut[1].startsWith("Lights"));
        QVERIFY(survivesAScene(result.objects));
    }

    // A figure a hundred times too large, held by a skeleton a hundredth
    // the size, stands where its joints have it, not where its node is.
    void skinnedMeshesStandWhereTheirJointsHoldThem() {
        Maker maker;
        const int matrices = maker.accessor({{"bufferView", maker.view(packed({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, F32))},
                                             {"componentType", F32}, {"count", 1}, {"type", "MAT4"}});
        maker.node({{"mesh", maker.triangle()}, {"skin", 0}, {"translation", QJsonArray{99, 0, 0}}});
        maker.node({{"scale", QJsonArray{0.01, 0.01, 0.01}}, {"translation", QJsonArray{0, 1, 0}}});
        maker.more = {{"skins", QJsonArray{QJsonObject{{"joints", QJsonArray{1}}, {"inverseBindMatrices", matrices}}}},
                      {"animations", QJsonArray{QJsonObject()}}};
        QStringList leftOut;
        const ObjImport result = import(maker.glb(), &leftOut);
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].position, QVector3D(0, 1, 0));
        QCOMPARE(result.objects[0].scale, QVector3D(0.01f, 0.01f, 0.01f));
        QCOMPARE(leftOut.size(), 1); // An animation of nothing is no loss.
        QVERIFY(leftOut[0].startsWith("Skins"));
    }

    // Every way between keys, a speed told by the times alone, shapes without
    // names, and of two animations of one node the first.
    void motionBecomesKeys() {
        Maker maker;
        const auto floats = [&](const QVector<double> &numbers, const char *type, int count) {
            return maker.accessor({{"bufferView", maker.view(packed(numbers, F32))}, {"componentType", F32}, {"count", count}, {"type", type}});
        };
        const int positions = maker.positions({0, 0, 0, 1, 0, 0, 0, 1, 0});
        QJsonObject primitive = Maker::primitive(positions);
        primitive.insert("targets", QJsonArray{QJsonObject{{"POSITION", maker.positions({0, 0, 1, 0, 0, 0, 0, 0, 0})}},
                                               QJsonObject{{"POSITION", maker.positions({0, 0, 0, 0, 0, 2, 0, 0, 0})}}});
        maker.node({{"name", "Slider"}, {"mesh", maker.mesh({primitive})}, {"weights", QJsonArray{0, 0.25}}});
        maker.node({{"name", "Hopper"}, {"mesh", maker.triangle()}});
        const double half = std::sqrt(0.5);
        const int whole = floats({0, 1}, "SCALAR", 2), uneven = floats({0, 0.3, 1}, "SCALAR", 3);
        const auto sampler = [](int input, int output, const char *how) { return QJsonObject{{"input", input}, {"output", output}, {"interpolation", how}}; };
        const auto channel = [](int sampler, int node, const char *path) {
            return QJsonObject{{"sampler", sampler}, {"target", QJsonObject{{"node", node}, {"path", path}}}};
        };
        const int there = floats({0, 0, 0, 9, 0, 0}, "VEC3", 2);
        maker.more = {{"animations", QJsonArray{
            QJsonObject{{"name", "Go"},
                        {"samplers", QJsonArray{sampler(whole, floats({0, 0, 0, 0, 0, 0, 8, 0, 0, 0, 0, 0, 4, 0, 0, 0, 0, 0}, "VEC3", 6), "CUBICSPLINE"),
                                                sampler(whole, floats({0, 0, 0, 1, 0, half, 0, half}, "VEC4", 2), "LINEAR"),
                                                sampler(whole, floats({0, 0, 1, 0.5}, "SCALAR", 4), "LINEAR"),
                                                sampler(uneven, floats({0, 0, 0, 0, 1, 0, 0, 2, 0}, "VEC3", 3), "STEP")}},
                        {"channels", QJsonArray{channel(0, 0, "translation"), channel(1, 0, "rotation"), channel(2, 0, "weights"), channel(3, 1, "translation")}}},
            QJsonObject{{"name", "Rest"}, {"samplers", QJsonArray{sampler(whole, there, "LINEAR")}}, {"channels", QJsonArray{channel(0, 1, "translation")}}},
            QJsonObject{{"name", "Broken"}, {"samplers", QJsonArray{sampler(there, whole, "LINEAR")}}, {"channels", QJsonArray{channel(0, 1, "scale")}}}}}};
        QStringList leftOut;
        const ObjImport result = import(maker.glb(), &leftOut);
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QVERIFY(result.keyed);
        QCOMPARE(result.timing.fps, 30);
        QCOMPARE(result.timing.last, 31);
        QCOMPARE(leftOut.size(), 2);
        QVERIFY2(leftOut[0].contains("\"Go\"") && leftOut[0].contains("Rest"), qPrintable(leftOut[0]));
        QCOMPARE(result.objects[0].mesh.shapes.size(), 2);
        QCOMPARE(result.objects[0].mesh.shapes[1].name, QString("Shape 2"));
        const auto at = [&](int row, double frame) { return shownScene(result.objects, frame)[row]; };
        // Leaving at 8 a second and coming in at 0: 4 (3t² - 2t³) + 8 (t³ - 2t² + t).
        QVERIFY(std::abs(modelOf(at(0, 16)).map(at(0, 16).mesh.vertices[0]).x() - 3) < 0.01f);
        QCOMPARE(at(0, 16).rig.shapes["Shape 1"].value, 0.5);
        QCOMPARE(at(0, 1).rig.shapes["Shape 2"].value, 0.0);
        QCOMPARE(at(0, 31).rig.shapes["Shape 2"].value, 0.5);
        QVERIFY(near(at(0, 31).rotation, {0, 90, 0}, 0.05f));
        QVERIFY(near(at(1, 9).position - at(1, 1).position, {0, 0, 0}));
        QVERIFY(near(at(1, 10).position - at(1, 1).position, {0, 1, 0}));
        QVERIFY(near(at(1, 31).position - at(1, 1).position, {0, 2, 0}));
    }

    // A small file can ask for a weight for each of thousands of shapes on many
    // objects at every frame, which would fill the memory.
    void weightsAreHeldToALimit() {
        Maker maker;
        QJsonObject primitive = Maker::primitive(maker.positions({0, 0, 0, 1, 0, 0, 0, 1, 0}));
        const QJsonObject target{{"POSITION", maker.positions({0, 0, 1, 0, 0, 0, 0, 0, 0})}};
        QJsonArray targets;
        for (int i = 0; i < maxShapeKeys; ++i)
            targets << target;
        primitive.insert("targets", targets);
        const int mesh = maker.mesh({primitive});
        const auto floats = [&](const QVector<double> &numbers) {
            return maker.accessor({{"bufferView", maker.view(packed(numbers, F32))}, {"componentType", F32}, {"count", int(numbers.size())}, {"type", "SCALAR"}});
        };
        const QJsonObject sampler{{"input", floats({0, 200})}, {"output", floats(QVector<double>(2 * maxShapeKeys, 1))}};
        QJsonArray channels;
        for (int i = 0; i < 50; ++i)
            channels << QJsonObject{{"sampler", 0}, {"target", QJsonObject{{"node", maker.node({{"mesh", mesh}})}, {"path", "weights"}}}};
        maker.more = {{"animations", QJsonArray{QJsonObject{{"samplers", QJsonArray{sampler}}, {"channels", channels}}}}};
        QStringList leftOut;
        const ObjImport result = import(maker.glb(), &leftOut);
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects.size(), 50);
        QVERIFY2(leftOut.join(' ').contains("longer than Omablend takes"), qPrintable(leftOut.join(' ')));
        QVERIFY(result.timing.last < 200);
    }

    // As Blender writes what an empty holds many of.
    void instancesAreObjects() {
        Maker maker;
        const auto vectors = [&](const QVector<double> &numbers, const char *type, int count) {
            return maker.accessor({{"bufferView", maker.view(packed(numbers, F32))}, {"componentType", F32}, {"count", count}, {"type", type}});
        };
        const double half = std::sqrt(0.5);
        const QJsonObject places{{"TRANSLATION", vectors({1, 0, 0, 0, 0, 3}, "VEC3", 2)},
                                 {"ROTATION", vectors({0, 0, 0, 1, 0, half, 0, half}, "VEC4", 2)},
                                 {"SCALE", vectors({1, 1, 1, 1, 2, 1}, "VEC3", 2)}};
        maker.node({{"name", "Row"}, {"mesh", maker.triangle()}, {"translation", QJsonArray{0, 5, 0}},
                    {"extensions", QJsonObject{{"EXT_mesh_gpu_instancing", QJsonObject{{"attributes", places}}}}}});
        maker.more = {{"extensionsRequired", QJsonArray{"EXT_mesh_gpu_instancing"}}};
        QStringList leftOut;
        const ObjImport result = import(maker.glb(), &leftOut);
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(result.objects.size(), 2);
        QCOMPARE(result.objects[0].name, QString("Row 1"));
        QCOMPARE(result.objects[1].name, QString("Row 2"));
        // The corner at 1, 0, 0 of each.
        const auto holds = [](const SceneObject &object, const QVector3D &point) {
            QMatrix4x4 model;
            model.translate(object.position);
            model.rotate(QQuaternion::fromEulerAngles(object.rotation));
            model.scale(object.scale);
            return std::any_of(object.mesh.vertices.cbegin(), object.mesh.vertices.cend(),
                               [&](const QVector3D &v) { return (model.map(v) - point).length() < 1e-4f; });
        };
        QVERIFY(holds(result.objects[0], {2, 5, 0}));
        QVERIFY(holds(result.objects[1], {0, 5, 2}));
        QVERIFY(holds(result.objects[1], {0, 7, 3}));
    }

    void whatIsLeftOutIsSaid() {
        Maker maker;
        maker.materials = {QJsonObject{{"normalTexture", QJsonObject{{"index", 0}}}}};
        const int positions = maker.positions(square);
        QJsonObject primitive = Maker::primitive(positions, maker.indices({0, 1, 2}), 0);
        primitive.insert("attributes", QJsonObject{{"POSITION", positions}, {"COLOR_0", positions}});
        primitive.insert("targets", QJsonArray{QJsonObject{{"POSITION", positions}}});
        maker.node({{"mesh", maker.mesh({primitive, Maker::primitive(positions, -1, 0, 1)})}});
        maker.more = {{"extensionsRequired", QJsonArray{"KHR_materials_unlit", "EXT_mesh_wobble"}}};
        QStringList leftOut;
        const ObjImport result = import(maker.glb(), &leftOut);
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(leftOut.size(), 4);
        QVERIFY(leftOut[0].startsWith("Points and lines"));
        QVERIFY(leftOut[1].startsWith("Textures"));
        QVERIFY(leftOut[2].startsWith("Vertex colours"));
        QVERIFY(leftOut[3].contains("EXT_mesh_wobble"));
        QVERIFY(!leftOut[3].contains("unlit"));
    }

    void compressedMeshes() {
        // Draco: the accessors say what the shape would be, and hold none.
        Maker maker;
        const int hollow = maker.accessor({{"componentType", F32}, {"count", 3}, {"type", "VEC3"}});
        QJsonObject draco = Maker::primitive(hollow);
        draco.insert("extensions", QJsonObject{{"KHR_draco_mesh_compression", QJsonObject{{"bufferView", 0}}}});
        maker.node({{"mesh", maker.mesh({draco})}});
        ObjImport result = import(maker.glb());
        QCOMPARE(result.error.kind, SceneError::ReadFailed);
        QVERIFY2(why(result).contains("Draco"), qPrintable(why(result)));
        // Beside a plain mesh it is left out, and said to be.
        maker.node({{"name", "Plain"}, {"mesh", maker.triangle()}});
        QStringList leftOut;
        result = import(maker.glb(), &leftOut);
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects.size(), 1);
        QVERIFY(leftOut.value(0).contains("Draco"));
        // With the plain shape in the file as well, that is read.
        Maker both;
        QJsonObject primitive = Maker::primitive(both.positions({0, 0, 0, 1, 0, 0, 0, 1, 0}));
        primitive.insert("extensions", draco.value("extensions"));
        both.node({{"mesh", both.mesh({primitive})}});
        QVERIFY(import(both.glb(), &leftOut).ok());
        QCOMPARE(leftOut, QStringList());

        // meshopt: a buffer view's bytes are elsewhere, in a stand-in here.
        Maker packedDown;
        packedDown.node({{"mesh", packedDown.triangle()}});
        QJsonObject view = packedDown.views[0].toObject();
        view.insert("extensions", QJsonObject{{"EXT_meshopt_compression", QJsonObject{{"buffer", 0}}}});
        packedDown.views[0] = view;
        QVERIFY(import(packedDown.glb()).ok()); // The plain bytes are there.
        view.insert("buffer", 1);
        packedDown.views[0] = view;
        packedDown.more = {{"buffers", QJsonArray{QJsonObject{{"byteLength", int(packedDown.bin.size())}},
                                                  QJsonObject{{"byteLength", 36}, {"extensions", QJsonObject{{"EXT_meshopt_compression", QJsonObject{{"fallback", true}}}}}}}}};
        result = import(packedDown.glb());
        QCOMPARE(result.error.kind, SceneError::ReadFailed);
        QVERIFY2(why(result).contains("meshopt"), qPrintable(why(result)));
    }

    // A .gltf, its buffer in the text or in a file beside it.
    void buffersOutsideTheFile_data() {
        QTest::addColumn<QString>("uri");
        QTest::addColumn<QString>("problem"); // Empty for one that is read.
        QTest::newRow("data, base64") << "data:application/octet-stream;base64,@base64" << "";
        QTest::newRow("data, percent-encoded") << "data:,@percent" << "";
        QTest::newRow("a file beside it") << "shape.bin" << "";
        QTest::newRow("a file with a space") << "my%20shape.bin" << "";
        QTest::newRow("a file in a folder") << "./parts/../parts/shape.bin" << "";
        QTest::newRow("bad base64") << "data:;base64,***" << "can't be read";
        QTest::newRow("data with no comma") << "data:nothing" << "can't be read";
        QTest::newRow("data too short") << "data:;base64,AAAA" << "shorter than it says";
        QTest::newRow("missing") << "none.bin" << "missing";
        QTest::newRow("too short") << "short.bin" << "shorter than it says";
        QTest::newRow("a folder") << "parts" << "missing";
        QTest::newRow("a URL") << "https://example.com/shape.bin" << "is a URL";
        QTest::newRow("a file URL") << "file:///etc/hostname" << "is a URL";
        QTest::newRow("a file URL, encoded") << "file%3A///etc/hostname" << "is a URL";
        QTest::newRow("a host") << "//example.com/shape.bin" << "is a URL";
        QTest::newRow("an absolute path") << "/etc/hostname" << "isn't in this file's folder";
        QTest::newRow("a folder above") << "../shape.bin" << "isn't in this file's folder";
        QTest::newRow("a folder above, encoded") << "parts/..%2F..%2Fshape.bin" << "isn't in this file's folder";
        QTest::newRow("no name") << "" << "isn't in this file's folder";
        QTest::newRow("a null in the name") << "shape.bin%00.png" << "isn't in this file's folder";
    }
    void buffersOutsideTheFile() {
        QFETCH(QString, uri);
        QFETCH(QString, problem);
        Maker maker;
        maker.node({{"mesh", maker.triangle()}});
        QVERIFY(!write(maker.bin, "outside/shape.bin").isEmpty());
        for (const char *name : {"in/shape.bin", "in/my shape.bin", "in/parts/shape.bin"})
            QVERIFY(!write(maker.bin, "outside/" + QString(name)).isEmpty());
        QVERIFY(!write("abc", "outside/in/short.bin").isEmpty());
        uri.replace("@base64", maker.bin.toBase64()).replace("@percent", maker.bin.toPercentEncoding());
        maker.more = {{"buffers", QJsonArray{QJsonObject{{"byteLength", int(maker.bin.size())}, {"uri", uri}}}}};
        // With a byte order mark, as some tools write.
        const QString path = write("\xEF\xBB\xBF" + QJsonDocument(maker.root()).toJson(), "outside/in/scene.gltf");
        ObjImport result;
        SceneError error;
        const bool ok = readGltf(path, &result, &error);
        QCOMPARE(ok, problem.isEmpty());
        QCOMPARE(result.ok(), ok);
        QCOMPARE(error.kind, result.error.kind);
        QCOMPARE(error.args, result.error.args);
        if (ok) {
            QCOMPARE(result.objects.size(), 1);
            QCOMPARE(result.objects[0].name, "scene");
            QCOMPARE(result.objects[0].mesh.vertices.size(), 3);
        } else {
            QCOMPARE(error.kind, SceneError::ReadFailed);
            QVERIFY2(why(result).contains(problem), qPrintable(why(result)));
        }
    }

    // Each a good file with one thing in it wrong: refused with nothing
    // read, and with a reason that says where.
    void malformedFilesAreRefused_data() {
        QTest::addColumn<QString>("path"); // What to change, as "views 0 byteLength".
        QTest::addColumn<QString>("value"); // To what, as JSON; empty to take it out.
        QTest::addColumn<QString>("problem");
        auto row = [](const char *name, const char *path, const char *value, const char *problem) {
            QTest::newRow(name) << path << value << problem;
        };
        row("no asset", "asset", "", "isn't a glTF file");
        row("glTF 1", "asset version", "\"1.0\"", "isn't glTF 2.0");
        row("a later glTF", "asset minVersion", "\"2.1\"", "newer glTF");
        row("a scene that isn't there", "scene", "4", "default scene");
        row("a negative scene", "scene", "-1", "default scene");
        row("a scene's node that isn't there", "scenes 0 nodes 0", "9", "node it doesn't have");
        row("a scene's node that isn't a number", "scenes 0 nodes 0", "\"0\"", "node it doesn't have");
        row("a node's own child", "nodes 0 children", "[0]", "reached twice");
        row("a loop further down", "nodes 1 children", "[0]", "reached twice");
        row("two parents", "scenes 0 nodes", "[0, 1]", "reached twice");
        row("a child that isn't there", "nodes 0 children 0", "7", "child it doesn't have");
        row("a child between two", "nodes 0 children 0", "0.5", "child it doesn't have");
        row("a mesh that isn't there", "nodes 1 mesh", "1", "names a mesh it doesn't have");
        row("a mesh of a huge number", "nodes 1 mesh", "1e300", "names a mesh it doesn't have");
        row("a camera that isn't there", "nodes 1 camera", "0", "names a camera it doesn't have");
        row("a skin that isn't there", "nodes 1 skin", "0", "names a skin it doesn't have");
        row("a light that isn't there", "nodes 1 extensions", R"({"KHR_lights_punctual":{"light":0}})", "names a light it doesn't have");
        row("a matrix too short", "nodes 1 matrix", "[1, 0, 0]", "valid matrix");
        row("a translation of words", "nodes 1 translation", R"(["a", "b", "c"])", "valid translation");
        row("a rotation too short", "nodes 1 rotation", "[0, 0, 0]", "valid rotation");
        row("a scale without end", "nodes 1 scale", "[1e200, 1, 1]", "valid scale");
        row("a place too far", "nodes", R"([{"children":[1],"scale":[1e20,1,1]},{"mesh":0,"scale":[1e20,1,1]}])", "too far away");
        row("a material that isn't there", "meshes 0 primitives 0 material", "3", "names a material it doesn't have");
        row("a mode that isn't one", "meshes 0 primitives 0 mode", "7", "valid mode");
        row("positions that aren't there", "meshes 0 primitives 0 attributes POSITION", "5", "names a POSITION it doesn't have");
        row("indices that aren't there", "meshes 0 primitives 0 indices", "-1", "names a indices it doesn't have");
        row("indices for positions", "meshes 0 primitives 0 attributes POSITION", "1", "isn't a VEC3");
        row("positions for indices", "meshes 0 primitives 0 indices", "0", "isn't a SCALAR");
        row("indices of floats", "accessors 1 componentType", "5126", "too short");
        row("a type that isn't one", "accessors 0 componentType", "5124", "valid componentType");
        row("no type", "accessors 0 componentType", "", "valid componentType");
        row("no count", "accessors 0 count", "", "valid count");
        row("a count of nothing", "accessors 0 count", "0", "valid count");
        row("a count too high", "accessors 0 count", "5", "too short");
        row("a count far too high", "accessors 0 count", "4294967295", "too short");
        row("a count beyond counting", "accessors 0 count", "1e18", "valid count");
        row("a count below nothing", "accessors 0 count", "-4", "valid count");
        row("fewer positions than named", "accessors 0 count", "2", "names a vertex it doesn't have");
        row("an offset past the view", "accessors 0 byteOffset", "4", "too short");
        row("an offset far past it", "accessors 0 byteOffset", "268435456", "too short");
        row("a negative offset", "accessors 0 byteOffset", "-4", "valid byteOffset");
        row("a view that isn't there", "accessors 0 bufferView", "8", "names a bufferView it doesn't have");
        row("a view past its buffer", "bufferViews 0 byteOffset", "100000", "past the end of its buffer");
        row("a view longer than its buffer", "bufferViews 0 byteLength", "268435456", "past the end of its buffer");
        row("a view of nothing", "bufferViews 0 byteLength", "0", "too short");
        row("a view with no length", "bufferViews 0 byteLength", "", "valid byteLength");
        row("a view of no buffer", "bufferViews 0 buffer", "", "valid buffer");
        row("a view of another buffer", "bufferViews 0 buffer", "2", "names a buffer it doesn't have");
        row("a stride past the end", "bufferViews 0 byteStride", "252", "too short");
        row("a stride too small", "bufferViews 0 byteStride", "4", "valid byteStride");
        row("a stride too large", "bufferViews 0 byteStride", "4000", "valid byteStride");
        row("a buffer longer than the file", "buffers 0 byteLength", "100000", "shorter than it says");
        row("a buffer longer than anything", "buffers 0 byteLength", "1e15", "valid byteLength");
        row("a sparse part that is nothing", "accessors 0 sparse", "{}", "sparse part");
        row("a sparse part too long", "accessors 0 sparse", R"({"count":9,"indices":{"bufferView":1,"componentType":5123},"values":{"bufferView":0}})", "sparse part");
        row("a sparse part past its accessor", "accessors 0 sparse", R"({"count":1,"indices":{"bufferView":0,"byteOffset":12,"componentType":5125},"values":{"bufferView":0}})", "names an element");
        row("a sparse part of floats", "accessors 0 sparse", R"({"count":1,"indices":{"bufferView":1,"componentType":5126},"values":{"bufferView":0}})", "sparse part");
        row("a list where an object goes", "bufferViews 0", "[]", "valid byteLength");
        row("a word where a list goes", "accessors", "\"none\"", "names a POSITION it doesn't have");
        row("no meshes", "nodes 1 mesh", "", "");
    }
    static QJsonValue changed(const QJsonValue &from, QStringList path, const QJsonValue &to) {
        if (path.isEmpty())
            return to;
        const QString key = path.takeFirst();
        if (from.isArray()) {
            QJsonArray list = from.toArray();
            list[key.toInt()] = changed(list[key.toInt()], path, to);
            return list;
        }
        QJsonObject object = from.toObject();
        const QJsonValue value = changed(object.value(key), path, to);
        if (value.isUndefined())
            object.remove(key);
        else
            object.insert(key, value);
        return object;
    }
    static Maker good() {
        Maker maker;
        const int positions = maker.positions(square);
        maker.node({{"children", QJsonArray{1}}});
        maker.node({{"mesh", maker.mesh({Maker::primitive(positions, maker.indices({0, 1, 2, 0, 2, 3}))})}});
        maker.more = {{"scenes", QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}}}};
        return maker;
    }
    void malformedFilesAreRefused() {
        QFETCH(QString, path);
        QFETCH(QString, value);
        QFETCH(QString, problem);
        const Maker maker = good();
        QVERIFY(import(maker.glb()).ok());
        const QJsonValue to = value.isEmpty() ? QJsonValue(QJsonValue::Undefined)
                                              : QJsonDocument::fromJson("[" + value.toUtf8() + "]").array().at(0);
        const QJsonObject root = changed(maker.root(), path.split(' '), to).toObject();
        QVERIFY(root != maker.root());
        const ObjImport result = import(glbOf(root, maker.bin));
        QVERIFY(!result.ok());
        QVERIFY(result.objects.isEmpty());
        QCOMPARE(result.error.kind, problem.isEmpty() ? SceneError::ImportNoFaces : SceneError::ReadFailed);
        QVERIFY2(why(result).contains(problem), qPrintable(why(result)));
    }

    void brokenContainersAreRefused() {
        const QByteArray whole = good().glb();
        auto problem = [&](const QByteArray &bytes) {
            const ObjImport result = import(bytes);
            return result.ok() ? QString("read") : why(result);
        };
        auto with = [&](int at, quint32 value) {
            QByteArray out = whole;
            return out.replace(at, 4, packed({double(value)}, U32));
        };
        QVERIFY(problem({}).contains("isn't a glTF file"));
        QVERIFY(problem("glTF").contains("cut short"));
        QVERIFY(problem("solid cube").contains("isn't a glTF file"));
        QVERIFY(problem("{\"a\": 1}").contains("isn't a glTF file"));
        QVERIFY(problem("[]").contains("isn't a glTF file"));
        QVERIFY(problem(with(4, 1)).contains("isn't glTF 2.0"));
        QVERIFY(problem(with(8, 0xffffffff)).contains("cut short"));
        QVERIFY(problem(with(8, 4)).contains("cut short"));
        QVERIFY(problem(with(12, 0xffffffff)).contains("cut short"));
        QVERIFY(problem(with(20, 0x78787878)).contains("isn't JSON"));
        QVERIFY(problem(with(16, 0x004E4942)).contains("doesn't begin with its description"));
        for (qsizetype size = 0; size < whole.size(); ++size)
            QVERIFY(problem(whole.first(size)) != "read");
        // The binary chunk gone, though the description names it.
        QVERIFY(problem(glbOf(good().root(), {})).contains("isn't in the file"));

        ObjImport result;
        SceneError error;
        QVERIFY(!readGltf(m_dir.filePath("nowhere.glb"), &result, &error));
        QCOMPARE(error.kind, SceneError::ReadFailed);
        QCOMPARE(error.args.value(0), "nowhere.glb");
        QVERIFY(!readGltf(m_dir.path(), &result));
    }

    // Small files that would grow without end.
    void sizesAreHeldDown() {
        ObjImport result;
        SceneError error;
        QByteArray padded = good().glb();
        padded += QByteArray(2 * 1024 * 1024, '\0');
        QVERIFY(readGltf(write(padded), &result, &error));
        QVERIFY(!readGltf(write(padded), &result, &error, nullptr, 1024 * 1024));
        QCOMPARE(error.kind, SceneError::ImportTooLarge);
        QCOMPARE(error.args.value(1), "1");
        // Buffers beside the file count with it.
        Maker beside = good();
        QVERIFY(!write(QByteArray(1024 * 1024, '\0'), "beside.bin").isEmpty());
        beside.more.insert("buffers", QJsonArray{QJsonObject{{"byteLength", 1024 * 1024}, {"uri", "beside.bin"}}});
        QVERIFY(!readGltf(write(QJsonDocument(beside.root()).toJson(), "beside.gltf"), &result, &error, nullptr, 1024 * 1024));
        QCOMPARE(error.kind, SceneError::ImportTooLarge);

        // Four billion vertices, none of them in the file.
        Maker zeros;
        zeros.node({{"mesh", zeros.mesh({Maker::primitive(zeros.accessor({{"componentType", F32}, {"count", 4294967295.0}, {"type", "VEC3"}}))})}});
        result = import(zeros.glb());
        QVERIFY2(why(result).contains("more than 1000000 faces"), qPrintable(why(result)));

        // One mesh of 1200 faces a thousand times, and one accessor in a
        // thousand primitives.
        QVector<double> many;
        for (int i = 0; i < 1200; ++i)
            many << 0 << 1 << 2;
        Maker placed;
        const int positions = placed.positions(square), corners = placed.indices(many);
        const int mesh = placed.mesh({Maker::primitive(positions, corners)});
        for (int i = 0; i < 1000; ++i)
            placed.node({{"mesh", mesh}});
        result = import(placed.glb());
        QVERIFY2(why(result).contains("more than 1000000 faces"), qPrintable(why(result)));
        Maker repeated;
        const int spots = repeated.positions(square), names = repeated.indices(many);
        QJsonArray primitives;
        for (int i = 0; i < 1000; ++i)
            primitives << Maker::primitive(spots, names);
        repeated.node({{"mesh", repeated.mesh(primitives)}});
        result = import(repeated.glb());
        QVERIFY2(why(result).contains("more than 1000000 faces"), qPrintable(why(result)));

        // More objects than the window could list.
        Maker crowd;
        const int triangle = crowd.triangle();
        for (int i = 0; i <= maxGltfObjects; ++i)
            crowd.node({{"mesh", triangle}});
        result = import(crowd.glb());
        QVERIFY2(why(result).contains("objects, more than"), qPrintable(why(result)));

        // Nor more parts, however empty.
        Maker hollow;
        QJsonArray empty;
        for (int i = 0; i <= 200000; ++i)
            empty << QJsonObject();
        hollow.node({{"mesh", hollow.mesh(empty)}});
        result = import(hollow.glb());
        QVERIFY2(why(result).contains("parts, more than"), qPrintable(why(result)));

        // A chain as deep as the nodes go is no trouble.
        Maker deep;
        deep.triangle();
        for (int i = 0; i < 50000; ++i)
            deep.node(i == 49999 ? QJsonObject{{"mesh", 0}} : QJsonObject{{"translation", QJsonArray{0, 0, 1}}, {"children", QJsonArray{i + 1}}});
        deep.more = {{"scenes", QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}}}};
        result = import(deep.glb());
        QVERIFY2(result.ok(), qPrintable(why(result)));
        QCOMPARE(result.objects[0].position, QVector3D(0, 0, 49999));
    }

    // Bytes changed at random: whatever comes of it is refused, or is a
    // scene that can be drawn and saved.
    void damagedFilesNeverCrash() {
        Maker maker = good();
        maker.accessors[0] = [&] {
            QJsonObject entry = maker.accessors[0].toObject();
            entry.insert("sparse", QJsonObject{{"count", 1}, {"indices", QJsonObject{{"bufferView", maker.view(packed({2}, U16))}, {"componentType", U16}}},
                                               {"values", QJsonObject{{"bufferView", maker.view(packed({1, 1, 1}, F32))}}}});
            return entry;
        }();
        const int matrices = maker.accessor({{"bufferView", maker.view(packed({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}, F32))},
                                             {"componentType", F32}, {"count", 1}, {"type", "MAT4"}});
        maker.nodes[1] = changed(maker.nodes[1], {"skin"}, 0);
        maker.more.insert("skins", QJsonArray{QJsonObject{{"joints", QJsonArray{0}}, {"inverseBindMatrices", matrices}}});
        const QByteArray whole = maker.glb();
        QVERIFY(import(whole).ok());
        const QString path = m_dir.filePath("damaged.glb");
        QRandomGenerator random(2026);
        int read = 0;
        for (int round = 0; round < 6000; ++round) {
            QByteArray bytes = whole;
            for (int i = random.bounded(1, 5); i > 0; --i) {
                const qsizetype at = random.bounded(12, int(bytes.size()));
                // Digits become digits, so that the numbers go wrong and
                // not only the JSON.
                bytes[at] = char(bytes[at] >= '0' && bytes[at] <= '9' ? '0' + random.bounded(10) : random.bounded(256));
            }
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size());
            file.close();
            ObjImport result;
            if (!readGltf(path, &result)) {
                QVERIFY(result.objects.isEmpty());
                QVERIFY(result.error.kind != SceneError::None);
                continue;
            }
            ++read;
            for (const SceneObject &object : std::as_const(result.objects))
                QVERIFY(isValidMesh(object.mesh));
            QVERIFY(survivesAScene(result.objects));
        }
        QVERIFY(read > 100);
    }
};

QTEST_GUILESS_MAIN(GltfImportTests)
#include "gltfimport_tests.moc"
