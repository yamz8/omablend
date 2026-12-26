#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQuaternion>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "fbximport.h"
#include "importimages.h"
#include "importmotion.h"
#include "modifiers.h"
#include "picking.h"
#include "sceneops.h"
#include "smoothing.h"
#include "shapekeys.h"
#include "shownscene.h"
#include "texcoords.h"

// FBX import. The files are written here, as text, the way the exporters of
// other tools lay theirs out: objects with ids, and connections between them.

namespace {
// A file being put together.
struct Fbx {
    QByteArray creator = "a test";
    double unit = 100; // Centimetres to one of the file's units: metres.
    int up = 1, upSign = 1, front = 2, frontSign = 1, side = 0, sideSign = 1;
    QByteArray objects, connections;

    static QByteArray prop(const char *name, const char *type, const QByteArray &value) {
        return QByteArray("P: \"") + name + "\", \"" + type + "\", \"\", \"A\"," + value + "\n";
    }
    static QByteArray list(const char *name, const QByteArray &numbers) {
        const qsizetype count = numbers.isEmpty() ? 0 : numbers.count(',') + 1;
        return QByteArray(name) + ": *" + QByteArray::number(count) + " {\na: " + numbers + "\n}\n";
    }
    void node(int id, const QByteArray &name, const QByteArray &type, int parent, const QByteArray &props = {}) {
        objects += "Model: " + QByteArray::number(id) + ", \"Model::" + name + "\", \"" + type
            + "\" {\nVersion: 232\nProperties70: {\n" + props + "}\n}\n";
        connect(id, parent);
    }
    void connect(int from, int to, const char *what = nullptr) {
        connections += QByteArray("C: \"") + (what ? "OP" : "OO") + "\"," + QByteArray::number(from) + "," + QByteArray::number(to)
            + (what ? QByteArray(", \"") + what + "\"" : QByteArray()) + "\n";
    }
    void mesh(int id, const QByteArray &vertices, const QByteArray &corners, const QByteArray &rest = {}) {
        objects += "Geometry: " + QByteArray::number(id) + ", \"Geometry::Shape\", \"Mesh\" {\n" + list("Vertices", vertices)
            + list("PolygonVertexIndex", corners) + "GeometryVersion: 124\n" + rest + "}\n";
    }
    // A square of side 2 lying flat, facing up, whose image is upright seen
    // from above with +X to its right.
    void square(int id, int node, bool withUv = true, const QByteArray &rest = {}) {
        mesh(id, "-1,0,1, 1,0,1, 1,0,-1, -1,0,-1", "0,1,2,-4", (withUv ? uv("0,0, 1,0, 1,1, 0,1") : QByteArray()) + rest);
        connect(id, node);
    }
    static QByteArray uv(const QByteArray &values, const QByteArray &name = "map1", int index = 0) {
        return "LayerElementUV: " + QByteArray::number(index) + " {\nVersion: 101\nName: \"" + name
            + "\"\nMappingInformationType: \"ByPolygonVertex\"\nReferenceInformationType: \"Direct\"\n" + list("UV", values) + "}\n"
            + "Layer: " + QByteArray::number(index) + " {\nVersion: 100\nLayerElement: {\nType: \"LayerElementUV\"\nTypedIndex: "
            + QByteArray::number(index) + "\n}\n}\n";
    }
    void material(int id, const QByteArray &name, int node, const QByteArray &props, const QByteArray &model = "phong") {
        objects += "Material: " + QByteArray::number(id) + ", \"Material::" + name + "\", \"\" {\nVersion: 102\nShadingModel: \""
            + model + "\"\nMultiLayer: 0\nProperties70: {\n" + props + "}\n}\n";
        connect(id, node);
    }
    void texture(int id, int material, const char *slot, const QByteArray &relative, const QByteArray &absolute = "C:\\\\work\\\\a.png",
                 const QByteArray &rest = {}) {
        objects += "Texture: " + QByteArray::number(id) + ", \"Texture::picture\", \"\" {\nType: \"TextureVideoClip\"\nVersion: 202\n"
            + "FileName: \"" + absolute + "\"\nRelativeFilename: \"" + relative + "\"\nProperties70: {\n" + rest + "}\n}\n";
        connect(id, material, slot);
    }
    // An image kept in the file, for a texture.
    void video(int id, int texture, const QByteArray &relative, const QByteArray &bytes) {
        objects += "Video: " + QByteArray::number(id) + ", \"Video::clip\", \"Clip\" {\nType: \"Clip\"\nUseMipMap: 0\nFilename: \"\"\n"
            + "RelativeFilename: \"" + relative + "\"\nContent: ,\n\"" + bytes.toBase64() + "\"\n}\n";
        connect(id, texture);
    }
    void attribute(int id, const QByteArray &type, int node, const QByteArray &props) {
        objects += "NodeAttribute: " + QByteArray::number(id) + ", \"NodeAttribute::\", \"" + type + "\" {\nProperties70: {\n" + props
            + "}\nTypeFlags: \"" + type + "\"\n}\n";
        connect(id, node);
    }
    QByteArray bytes() const {
        auto number = [](const char *name, const char *type, double value) { return prop(name, type, QByteArray::number(value, 'g', 17)); };
        return "; FBX 7.4.0 project file\nFBXHeaderExtension: {\nFBXHeaderVersion: 1003\nFBXVersion: 7400\nCreator: \"" + creator + "\"\n}\n"
               "GlobalSettings: {\nVersion: 1000\nProperties70: {\n"
            + number("UpAxis", "int", up) + number("UpAxisSign", "int", upSign) + number("FrontAxis", "int", front)
            + number("FrontAxisSign", "int", frontSign) + number("CoordAxis", "int", side) + number("CoordAxisSign", "int", sideSign)
            + number("UnitScaleFactor", "double", unit) + "}\n}\nObjects: {\n" + objects + "}\nConnections: {\n" + connections + "}\n";
    }
};

QByteArray vec(const char *name, const char *type, double x, double y, double z) {
    return Fbx::prop(name, type, QByteArray::number(x) + "," + QByteArray::number(y) + "," + QByteArray::number(z));
}
QByteArray move(double x, double y, double z) { return vec("Lcl Translation", "Lcl Translation", x, y, z); }
QByteArray turn(double x, double y, double z) { return vec("Lcl Rotation", "Lcl Rotation", x, y, z); }
QByteArray size(double x, double y, double z) { return vec("Lcl Scaling", "Lcl Scaling", x, y, z); }
QByteArray number(const char *name, double value) { return Fbx::prop(name, "Number", QByteArray::number(value)); }
QByteArray color(const char *name, double r, double g, double b) { return vec(name, "Color", r, g, b); }

// Where an object's vertices are in the scene.
QVector<QVector3D> placed(const SceneObject &object) {
    QVector<QVector3D> out;
    const QQuaternion turned = QQuaternion::fromEulerAngles(object.rotation);
    for (const QVector3D &v : object.mesh.vertices)
        out << object.position + turned.rotatedVector(v * object.scale);
    return out;
}

bool near(const QVector3D &a, const QVector3D &b, float by = 1e-4f) { return (a - b).length() <= by; }

bool near_(float a, float b) { return std::abs(a - b) <= 1e-4f; }

// Something said of each corner, edge or face of a mesh.
QByteArray layer(const QByteArray &kind, const char *each, const char *name, const QByteArray &values) {
    return "LayerElement" + kind + ": 0 {\nVersion: 102\nName: \"\"\nMappingInformationType: \"" + each + "\"\nReferenceInformationType: \"Direct\"\n"
        + Fbx::list(name, values) + "}\nLayer: 0 {\nVersion: 100\nLayerElement: {\nType: \"LayerElement" + kind + "\"\nTypedIndex: 0\n}\n}\n";
}

// Which way a face points, in the scene.
QVector3D normalOf(const SceneObject &object, int face = 0) {
    const QVector<QVector3D> at = placed(object);
    const QVector<int> corners = object.mesh.faces[face];
    // A scale that mirrors turns what is drawn the right way out again.
    const float side = object.scale.x() * object.scale.y() * object.scale.z() < 0 ? -1 : 1;
    return QVector3D::normal(at[corners[0]], at[corners[1]], at[corners[2]]) * side;
}

bool says(const ObjImport &model, const char *words) {
    return std::any_of(model.leftOut.cbegin(), model.leftOut.cend(), [&](const QString &line) { return line.contains(words); });
}

QImage picture(const QColor &a, const QColor &b) {
    QImage image(16, 16, QImage::Format_RGB888);
    image.fill(a);
    for (int y = 0; y < 16; ++y)
        for (int x = 8; x < 16; ++x)
            image.setPixelColor(x, y, b);
    return image;
}
QByteArray png(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}
} // namespace

class FbxImportTests : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_folder;
    int m_written = 0;

    QString write(const QByteArray &bytes, const QString &name = {}) {
        const QString path = m_folder.filePath(name.isEmpty() ? QString("model%1.fbx").arg(++m_written) : name);
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() ? path : QString();
    }
    ObjImport import(const Fbx &fbx) { return readModel(write(fbx.bytes())); }
    // A square with one material and what else is put in it.
    static Fbx surfaced(const QByteArray &props, const QByteArray &model = "phong") {
        Fbx fbx;
        fbx.node(10, "Tile", "Mesh", 0);
        fbx.square(20, 10);
        fbx.material(30, "Paint", 10, props, model);
        return fbx;
    }
    static QImage imageOf(const ObjImport &model, const QString &mark) {
        return QImage::fromData(model.images.value(mark.section('/', -1).toInt()).bytes);
    }

    // A square whose right side a second bone holds and turns, while it smiles.
    static Fbx figure() {
        Fbx fbx;
        fbx.node(10, "Body", "Mesh", 0, move(0, 7, 0)); // Where the node is says nothing of where it was bound.
        fbx.square(20, 10);
        fbx.node(11, "Hip", "LimbNode", 0);
        fbx.attribute(21, "LimbNode", 11, {});
        fbx.node(12, "Knee", "LimbNode", 11, move(1, 0, 0));
        fbx.attribute(22, "LimbNode", 12, {});
        fbx.node(13, "Toe", "LimbNode", 12, move(0, 0.5, 0)); // Holds nothing.
        fbx.attribute(23, "LimbNode", 13, {});
        const auto cluster = [&](int id, int bone, const QByteArray &points, const QByteArray &weights, int x) {
            fbx.objects += "Deformer: " + QByteArray::number(id) + ", \"SubDeformer::\", \"Cluster\" {\nVersion: 100\n" + Fbx::list("Indexes", points)
                + Fbx::list("Weights", weights) + Fbx::list("Transform", "1,0,0,0,0,1,0,0,0,0,1,0," + QByteArray::number(-x) + ",0,0,1")
                + Fbx::list("TransformLink", "1,0,0,0,0,1,0,0,0,0,1,0," + QByteArray::number(x) + ",0,0,1") + "}\n";
            fbx.connect(id, 40);
            fbx.connect(bone, id);
        };
        fbx.objects += "Deformer: 40, \"Deformer::\", \"Skin\" {\nVersion: 101\n}\n";
        fbx.connect(40, 20);
        cluster(41, 11, "0,3", "1,1", 0);
        cluster(42, 12, "1,2", "1,1", 1);
        fbx.objects += "Geometry: 43, \"Geometry::Smile\", \"Shape\" {\nVersion: 100\n" + Fbx::list("Indexes", "0") + Fbx::list("Vertices", "0,2,0") + "}\n"
                       "Deformer: 44, \"SubDeformer::Smile\", \"BlendShapeChannel\" {\nVersion: 100\nDeformPercent: 0\n" + Fbx::list("FullWeights", "100") + "}\n"
                       "Deformer: 45, \"Deformer::Shapes\", \"BlendShape\" {\nVersion: 100\n}\n";
        fbx.connect(43, 44);
        fbx.connect(44, 45);
        fbx.connect(45, 20);
        const auto stack = [&](int id, const QByteArray &name) {
            fbx.objects += "AnimationStack: " + QByteArray::number(id) + ", \"AnimStack::" + name + "\", \"\" {\nProperties70: {\n"
                "P: \"LocalStop\", \"KTime\", \"Time\", \"\",46186158000\n}\n}\nAnimationLayer: " + QByteArray::number(id + 1) + ", \"AnimLayer::Base\", \"\" {\n}\n";
            fbx.connect(id + 1, id);
        };
        const auto curve = [&](int id, int layer, int of, const char *what, const char *channel, const QByteArray &values) {
            fbx.objects += "AnimationCurveNode: " + QByteArray::number(id) + ", \"AnimCurveNode::T\", \"\" {\nProperties70: {\n" + number(channel, 0) + "}\n}\n"
                "AnimationCurve: " + QByteArray::number(id + 1) + ", \"AnimCurve::\", \"\" {\nDefault: 0\nKeyVer: 4008\n" + Fbx::list("KeyTime", "0,46186158000")
                + Fbx::list("KeyValueFloat", values) + Fbx::list("KeyAttrFlags", "4") + Fbx::list("KeyAttrDataFloat", "0,0,0,0")
                + Fbx::list("KeyAttrRefCount", "2") + "}\n";
            fbx.connect(id, layer);
            fbx.connect(id, of, what);
            fbx.connect(id + 1, id, channel);
        };
        // The one that moves the most isn't the first, and one is of another thing.
        stack(52, "Other");
        curve(64, 53, 12, "Lcl Rotation", "d|X", "0,10");
        stack(50, "Bend");
        curve(60, 51, 12, "Lcl Rotation", "d|X", "0,90");
        curve(62, 51, 44, "DeformPercent", "d|DeformPercent", "0,50");
        fbx.node(14, "Crate", "Mesh", 0);
        fbx.square(24, 14);
        stack(54, "Slide");
        curve(66, 55, 14, "Lcl Translation", "d|X", "0,3");
        return fbx;
    }

private slots:
    void initTestCase() { QVERIFY(m_folder.isValid()); }

    void aMeshKeepsItsPolygonsAndCoordinates() {
        Fbx fbx;
        fbx.node(10, "Tile", "Mesh", 0, move(1, 2, 3) + turn(0, 90, 0));
        // A square and, on two of its corners, a triangle.
        fbx.mesh(20, "-1,0,1, 1,0,1, 1,0,-1, -1,0,-1, 0,0,-2", "0,1,2,-4, 3,2,-5", Fbx::uv("0,0, 1,0, 1,1, 0,1, 0,0, .5,0, .25,.75"));
        fbx.connect(20, 10);
        const ObjImport model = import(fbx);
        QVERIFY2(model.ok(), qPrintable(model.error.args.join(' ')));
        QCOMPARE(model.objects.size(), 1);
        const SceneObject &tile = model.objects.first();
        QCOMPARE(tile.name, "Tile");
        QCOMPARE(tile.kind, importedKind);
        QCOMPARE(tile.position, QVector3D(1, 2, 3));
        QCOMPARE(tile.rotation, QVector3D(0, 90, 0));
        QCOMPARE(tile.scale, QVector3D(1, 1, 1));
        QCOMPARE(tile.mesh.vertices.size(), 5);
        QCOMPARE(tile.mesh.faces, (QVector<QVector<int>>{{0, 1, 2, 3}, {3, 2, 4}}));
        QCOMPARE(ownTextureCoordinates(tile.mesh)->values, (QVector<float>{0, 0, 1, 0, 1, 1, 0, 1, 0, 0, .5f, 0, .25f, .75f}));
        QVERIFY(near(normalOf(tile), {0, 1, 0}));
        QVERIFY(model.leftOut.isEmpty());
        QCOMPARE(model.droppedFaces, 0);
    }

    // The unit goes into the shapes or the scales, by what leaves scales of 1.
    // A tent of 60 degrees whose ridge runs along the node's Z, with what a file
    // says of its shading by normals, by edges and by groups of faces.
    void normalsAndSmoothing_data() {
        QTest::addColumn<QByteArray>("layers");
        QTest::addColumn<Shading>("shading");
        QTest::addColumn<int>("marks");
        QTest::addColumn<bool>("near");
        const auto normals = [](const QByteArray &values) { return layer("Normal", "ByPolygonVertex", "Normals", values); };
        const auto edges = [](const QByteArray &values) { return Fbx::list("Edges", "0,1,2,3,4,5,6,8,9,10") + layer("Smoothing", "ByEdge", "Smoothing", values); };
        const auto faces = [](const QByteArray &values) { return layer("Smoothing", "ByPolygon", "Smoothing", values); };
        // The left, the ridge between it and the middle, the middle, the ridge
        // between that and the right, and the right.
        const QByteArray l = "-0.5,0.8660254,0,", a = "-0.258819,0.9659258,0,", m = "0,1,0,", r = "0.5,0.8660254,0,", b = "0.258819,0.9659258,0,";
        const auto cut = [](QByteArray list) { return list.chopped(1); };
        QTest::newRow("nothing said") << QByteArray() << Shading::Auto << 0 << true;
        QTest::newRow("normals, smooth") << normals(cut(l + a + a + l + a + b + b + a + b + r + r + b)) << Shading::Auto << 0 << true;
        QTest::newRow("normals, flat") << normals(cut(l + l + l + l + m + m + m + m + r + r + r + r)) << Shading::Flat << 0 << true;
        QTest::newRow("normals, one ridge") << normals(cut(l + a + a + l + a + m + m + a + r + r + r + r)) << Shading::Smooth << 1 << true;
        QTest::newRow("normals, wild") << normals(cut(QByteArray("1,0,0,").repeated(12))) << Shading::Auto << 0 << false;
        QTest::newRow("normals, no numbers") << normals(cut(QByteArray("0,0,0,").repeated(12))) << Shading::Auto << 0 << true;
        // The reader has the last go on for those that are missing.
        QTest::newRow("too few normals") << normals("0,1,0") << Shading::Auto << 0 << false;
        QTest::newRow("edges, all smooth") << edges("1,1,1,1,1,1,1,1,1,1") << Shading::Smooth << 0 << true;
        QTest::newRow("edges, none smooth") << edges("0,0,0,0,0,0,0,0,0,0") << Shading::Flat << 0 << true;
        // The second is that from the ridge's one end to its other.
        QTest::newRow("edges, one ridge") << edges("0,1,0,0,0,0,0,0,0,0") << Shading::Smooth << 1 << true;
        QTest::newRow("too few edges") << edges("1") << Shading::Smooth << 0 << true;
        QTest::newRow("groups, all of one") << faces("1,1,1") << Shading::Smooth << 0 << true;
        QTest::newRow("groups, none") << faces("0,0,0") << Shading::Flat << 0 << true;
        QTest::newRow("groups that share") << faces("1,3,4") << Shading::Smooth << 1 << true;
        QTest::newRow("too few groups") << faces("1") << Shading::Smooth << 0 << true;
    }
    void normalsAndSmoothing() {
        QFETCH(QByteArray, layers);
        QFETCH(Shading, shading);
        QFETCH(int, marks);
        QFETCH(bool, near);
        // Also with a stretch that goes into the shape, and mirrored.
        for (const char *side : {"1", "-1"}) {
            Fbx fbx;
            fbx.node(10, "Tent", "Mesh", 0, size(QByteArray(side).toDouble(), 1, 1));
            fbx.mesh(20, "-1.3660254,0,1, -0.5,0.5,1, 0.5,0.5,1, 1.3660254,0,1, -1.3660254,0,-1, -0.5,0.5,-1, 0.5,0.5,-1, 1.3660254,0,-1",
                     "0,1,5,-5,1,2,6,-6,2,3,7,-7", layers);
            fbx.connect(20, 10);
            const ObjImport model = import(fbx);
            QVERIFY(model.ok());
            const SceneObject &tent = model.objects.first();
            QCOMPARE(tent.mesh.faces.size(), 3);
            QCOMPARE(tent.material.shading, shading);
            const QVector<float> *sharp = sharpMarks(tent.mesh);
            QCOMPARE(sharp ? int(sharp->count(1)) : 0, marks);
            if (sharp) {
                // Of the two ridges the one on the file's right.
                const MeshEdge edge = meshEdges(tent.mesh)[sharp->indexOf(1)];
                QVERIFY(near_(placed(tent)[edge.a].x(), 0.5f * QByteArray(side).toFloat()) && near_(placed(tent)[edge.b].x(), 0.5f * QByteArray(side).toFloat()));
            }
            QCOMPARE(!says(model, "normals of their own"), near);
        }
    }

    void unitsBecomeMetres_data() {
        QTest::addColumn<double>("unit");
        QTest::addColumn<double>("side");
        QTest::addColumn<double>("scale");
        QTest::newRow("metres") << 100. << 1. << 1.;
        QTest::newRow("shapes in centimetres") << 1. << 100. << 1.;
        QTest::newRow("shapes in metres, as Blender has it") << 1. << 1. << 100.;
        QTest::newRow("inches") << 2.54 << 1 / .0254 << 1.;
    }
    void unitsBecomeMetres() {
        QFETCH(double, unit);
        QFETCH(double, side);
        QFETCH(double, scale);
        Fbx fbx;
        fbx.unit = unit;
        const double metre = 100 / unit;
        fbx.node(10, "Tile", "Mesh", 0, move(3 * metre, 0, 0) + size(scale, scale, scale));
        const QByteArray s = QByteArray::number(side, 'g', 17);
        fbx.mesh(20, "0,0," + s + ", " + s + ",0," + s + ", " + s + ",0,0", "0,1,-3");
        fbx.connect(20, 10);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        const SceneObject &tile = model.objects.first();
        QVERIFY(near(tile.position, {3, 0, 0}));
        QCOMPARE(tile.scale, QVector3D(1, 1, 1));
        QVERIFY(near(placed(tile)[1], {4, 0, 1}));
        QVERIFY(near(tile.mesh.vertices[1], {1, 0, 1}));
    }

    void anAxisIsTurnedUp() {
        // Z up and -Y to the front, as 3ds Max and Blender have it: 1 along
        // each comes to X, then towards the back, then up.
        Fbx fbx;
        fbx.up = 2, fbx.front = 1, fbx.frontSign = -1;
        fbx.node(10, "Tile", "Mesh", 0, move(5, 0, 7));
        fbx.mesh(20, "0,0,0, 1,0,0, 0,1,0", "0,1,-3");
        fbx.connect(20, 10);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        const QVector<QVector3D> at = placed(model.objects.first());
        QVERIFY(near(at[0], {5, 7, 0}));
        QVERIFY(near(at[1], {6, 7, 0}));
        QVERIFY(near(at[2], {5, 7, -1}));
        QVERIFY(near(normalOf(model.objects.first()), {0, 1, 0}));
    }

    void aLeftHandedFileIsNotMirrored() {
        // Y up and Z to the front, with X to the left of what a right-handed
        // file has. Up stays up, front stays front, and faces face as they did.
        Fbx fbx;
        fbx.sideSign = -1;
        fbx.node(10, "Tile", "Mesh", 0, move(5, 2, 7));
        fbx.mesh(20, "0,0,0, 1,0,0, 0,0,-1", "0,1,-3");
        fbx.connect(20, 10);
        // A camera that looks along the file's +X, which is -X here.
        fbx.node(11, "View", "Camera", 0);
        fbx.attribute(21, "Camera", 11, {});
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QVERIFY(near(QQuaternion::fromEulerAngles(model.objects[1].rotation).rotatedVector({0, 0, -1}), {-1, 0, 0}));
        const QVector<QVector3D> at = placed(model.objects.first());
        QVERIFY(near(at[0], {-5, 2, 7}));
        // Wound the other way round, as the mirroring turned it over.
        QVERIFY(near(at[1], {-5, 2, 6}));
        QVERIFY(near(at[2], {-6, 2, 7}));
        QVERIFY(near(normalOf(model.objects.first()), {0, 1, 0}));
    }

    void childrenKeepTheirParents() {
        Fbx fbx;
        fbx.node(10, "Table", "Mesh", 0, move(10, 0, 0) + turn(0, 90, 0));
        fbx.square(20, 10);
        fbx.node(11, "Tray", "Null", 10, move(0, 1, 0));
        fbx.node(12, "Cup", "Mesh", 11, move(1, 0, 0));
        fbx.square(21, 12);
        fbx.node(13, "Chair", "Mesh", 0);
        fbx.square(22, 13);
        const QString path = write(fbx.bytes());
        const ObjImport model = readModel(path);
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), 3);
        QCOMPARE(model.objects[1].name, "Cup");
        QVERIFY(near(model.objects[1].position, {10, 1, -1}));
        QCOMPARE(model.objects[0].parent, 0);
        QCOMPARE(model.objects[1].parent, 1);
        QCOMPARE(model.objects[2].parent, 0);
        QVERIFY(says(model, "Empty nodes"));

        // In a scene that has objects already, the links are to the new ones.
        Backend backend;
        backend.add("cube");
        const int cube = backend.storedObjects().last().id, before = backend.count();
        QVERIFY(backend.importModel(path));
        const int table = backend.storedObjects()[before].id;
        QCOMPARE(backend.parentOf(backend.storedObjects()[before + 1].id), table);
        QCOMPARE(backend.parentOf(table), -1);
        QCOMPARE(backend.parentOf(backend.storedObjects()[before + 2].id), -1);
        backend.undo();
        QCOMPARE(backend.count(), before);
        QCOMPARE(backend.storedObjects().last().id, cube);
    }

    void anEditKeepsTheFilesOwnParents() {
        Fbx fbx;
        fbx.node(10, "Table", "Mesh", 0);
        fbx.square(20, 10);
        fbx.node(12, "Cup", "Mesh", 10, move(1, 0, 0));
        fbx.square(21, 12);
        const QString path = write(fbx.bytes());
        QFile ops(m_folder.filePath("ops.json"));
        QVERIFY(ops.open(QIODevice::WriteOnly));
        ops.write(QJsonDocument(QJsonArray{QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", "Room"}},
                                           QJsonObject{{"op", "import"}, {"file", path}, {"parent", "Room"}, {"position", QJsonArray{0, 5, 0}}}})
                      .toJson());
        ops.close();
        const QString scene = m_folder.filePath("edited.omablend");
        QProcess run;
        run.start(qEnvironmentVariable("OMABLEND"), {"edit", scene, "--new", "--ops", ops.fileName()});
        QVERIFY(run.waitForFinished());
        QVERIFY2(run.exitCode() == 0, run.readAllStandardError().constData());
        Backend backend;
        QVERIFY(backend.open(scene));
        QCOMPARE(backend.count(), 3);
        const auto &objects = backend.storedObjects();
        QCOMPARE(objects[1].parent, objects[0].id);
        QCOMPARE(objects[2].parent, objects[1].id);
        QVERIFY(near(objects[2].position, {1, 5, 0}));
    }

    void pivotsAndTurningOrders() {
        Fbx fbx;
        // Turned a quarter about Y around a point at x = 1.
        fbx.node(10, "Door", "Mesh", 0, turn(0, 90, 0) + vec("RotationPivot", "Vector3D", 1, 0, 0));
        fbx.square(20, 10);
        // ZYX, the other way round from the usual.
        fbx.node(11, "Arm", "Mesh", 0, Fbx::prop("RotationOrder", "enum", "5") + turn(90, 0, 90) + Fbx::prop("RotationActive", "bool", "1"));
        fbx.square(21, 11);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QVERIFY(near(model.objects[0].position, {1, 0, 1}));
        // ZYX turns about Z first, then X: +X goes to +Y and on to +Z.
        const QQuaternion arm = QQuaternion::fromEulerAngles(model.objects[1].rotation);
        QVERIFY(near(arm.rotatedVector({1, 0, 0}), {0, 0, 1}));
        QVERIFY(near(arm.rotatedVector({0, 0, 1}), {0, -1, 0}));
    }

    // Moved, turned and mirrored for the shape alone, which children don't
    // take part in.
    void whatMovesOnlyTheShapeIsPutIntoIt() {
        Fbx fbx;
        const QByteArray offset = vec("GeometricTranslation", "Vector3D", 0, 3, 0) + vec("GeometricScaling", "Vector3D", 1, 1, -2);
        fbx.node(10, "Post", "Mesh", 0, move(1, 0, 0) + offset);
        fbx.square(20, 10);
        // The same mesh again, without the offset.
        fbx.node(11, "Bare", "Mesh", 10, move(0, 0, 5));
        fbx.connect(20, 11);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), 2);
        QCOMPARE(model.objects[0].position, QVector3D(1, 0, 0));
        QCOMPARE(model.objects[0].scale, QVector3D(1, 1, 1));
        QVERIFY(near(model.objects[0].mesh.vertices[0], {-1, 3, -2}));
        QVERIFY(near(normalOf(model.objects[0]), {0, 1, 0}));
        QCOMPARE(model.objects[1].position, QVector3D(1, 0, 5));
        QVERIFY(near(model.objects[1].mesh.vertices[0], {-1, 0, 1}));
    }

    void aShearGoesIntoTheShape() {
        Fbx fbx;
        fbx.node(10, "Wide", "Null", 0, size(3, 1, 1));
        fbx.node(11, "Tile", "Mesh", 10, move(1, 0, 0) + turn(0, 45, 0));
        fbx.square(20, 11);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        const SceneObject &tile = model.objects.first();
        QCOMPARE(tile.position, QVector3D(3, 0, 0));
        QCOMPARE(tile.scale, QVector3D(1, 1, 1));
        const float r = std::sqrt(2.f);
        QVERIFY(near(placed(tile)[1], {3 + 3 * r, 0, 0}));
        QVERIFY(near(normalOf(tile), {0, 1, 0}));
    }

    void aMirroredNodeFacesOut() {
        Fbx fbx;
        fbx.node(10, "Tile", "Mesh", 0, size(-1, 1, 1));
        fbx.square(20, 10);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QCOMPARE(model.objects[0].scale, QVector3D(-1, 1, 1));
        QVERIFY(near(normalOf(model.objects[0]), {0, 1, 0}));
    }

    void segmentScaleCompensation() {
        // A child that doesn't take its parent's scale, as Maya's joints don't.
        Fbx fbx;
        fbx.node(10, "Upper", "Null", 0, size(2, 2, 2));
        fbx.node(11, "Lower", "Mesh", 10, move(1, 0, 0) + Fbx::prop("InheritType", "enum", "2"));
        fbx.square(20, 11);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QCOMPARE(model.objects[0].position, QVector3D(2, 0, 0));
        QCOMPARE(model.objects[0].scale, QVector3D(1, 1, 1));
    }

    void aHiddenNodeStaysHidden() {
        Fbx fbx;
        fbx.node(10, "Tile", "Mesh", 0, Fbx::prop("Visibility", "Visibility", "0"));
        fbx.square(20, 10);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QVERIFY(!model.objects[0].visible);
    }

    void materialsAreParts() {
        Fbx fbx;
        fbx.node(10, "Box", "Mesh", 0);
        fbx.mesh(20, "0,0,0, 1,0,0, 1,0,-1, 0,0,-1, 2,0,0, 2,0,-1", "0,1,2,-4, 1,4,5,-3, 0,1,-3",
                 "LayerElementMaterial: 0 {\nVersion: 101\nMappingInformationType: \"ByPolygon\"\nReferenceInformationType: "
                 "\"IndexToDirect\"\n" + Fbx::list("Materials", "1,0,1") + "}\nLayer: 0 {\nVersion: 100\nLayerElement: {\nType: "
                 "\"LayerElementMaterial\"\nTypedIndex: 0\n}\n}\n");
        fbx.connect(20, 10);
        fbx.material(30, "Red", 10, color("DiffuseColor", 1, 0, 0));
        fbx.material(31, "Green", 10, color("DiffuseColor", 0, 1, 0));
        fbx.node(11, "Lid", "Mesh", 10);
        fbx.square(21, 11);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), 2);
        // The first the file lists is the box's own, whichever face comes first.
        QCOMPARE(model.objects[0].name, "Box");
        QCOMPARE(model.objects[0].color, QColor(255, 0, 0));
        QCOMPARE(model.objects[0].mesh.faces.size(), 3);
        QCOMPARE(model.objects[0].mesh.vertices.size(), 6);
        QCOMPARE(model.objects[0].parts.size(), 1);
        QCOMPARE(model.objects[0].parts[0].name, "Green");
        QCOMPARE(model.objects[0].parts[0].color, QColor(0, 255, 0));
        QCOMPARE(partOfFaces(model.objects[0].mesh, 1), (QVector<int>{1, 0, 1}));
        QCOMPARE(model.objects[1].parent, 1);
    }

    void surfaces() {
        // Colours are linear in the file.
        ObjImport model = import(surfaced(color("DiffuseColor", .5, .25, 0) + number("DiffuseFactor", 1)));
        QVERIFY(model.ok());
        QCOMPARE(model.objects[0].color, QColor(188, 137, 0));
        QCOMPARE(model.objects[0].material.metallic, 0.f);

        model = import(surfaced(color("DiffuseColor", 1, 1, 1) + color("TransparentColor", 1, 1, 1) + number("TransparencyFactor", .75)));
        QCOMPARE(model.objects[0].color.alpha(), 64);
        model = import(surfaced(color("DiffuseColor", 1, 1, 1) + color("TransparentColor", 1, 1, 1) + number("TransparencyFactor", 1)));
        QCOMPARE(model.objects[0].color.alpha(), 255);
        model = import(surfaced(color("DiffuseColor", 1, 1, 1) + color("TransparentColor", 1, 1, 1) + number("TransparencyFactor", 1)
                                + number("Opacity", .5)));
        QCOMPARE(model.objects[0].color.alpha(), 128);

        model = import(surfaced(color("DiffuseColor", 0, 0, 0) + color("EmissiveColor", 1, .5, 0) + number("EmissiveFactor", 4)));
        QCOMPARE(model.objects[0].material.emission, 4.f);
        QCOMPARE(model.objects[0].color, QColor(255, 188, 0));
    }

    void imagesInAndBesideTheFile_data() {
        QTest::addColumn<QByteArray>("relative");
        QTest::addColumn<QString>("file");
        QTest::addColumn<QByteArray>("absolute");
        const QByteArray far = "C:\\\\work\\\\oak.png";
        QTest::newRow("beside") << QByteArray("oak.png") << "oak.png" << far;
        QTest::newRow("in a folder") << QByteArray("maps\\\\oak.png") << "maps/oak.png" << far;
        QTest::newRow("somewhere else, but here too") << QByteArray("..\\\\maps\\\\oak.png") << "oak.png" << far;
        QTest::newRow("in textures") << QByteArray("..\\\\..\\\\oak.png") << "textures/oak.png" << far;
        QTest::newRow("unpacked") << QByteArray("D:\\\\oak.png") << "model.fbm/oak.png" << far;
        QTest::newRow("only a full path") << QByteArray() << "oak.png" << far;
    }
    void imagesInAndBesideTheFile() {
        QFETCH(QByteArray, relative);
        QFETCH(QString, file);
        QFETCH(QByteArray, absolute);
        Fbx fbx = surfaced(color("DiffuseColor", .5, .5, .5));
        fbx.texture(40, 30, "DiffuseColor", relative, absolute);
        const QString folder = QString("beside%1/").arg(++m_written);
        const QByteArray bytes = png(picture(Qt::red, Qt::blue));
        QVERIFY(!write(bytes, folder + file).isEmpty());
        const ObjImport model = readModel(write(fbx.bytes(), folder + "model.fbx"));
        QVERIFY(model.ok());
        QVERIFY2(model.leftOut.isEmpty(), qPrintable(model.leftOut.join('\n')));
        QCOMPARE(model.images.size(), 1);
        QCOMPARE(model.images[0].name, "oak.png");
        QCOMPARE(model.images[0].bytes, bytes);
        QVERIFY(model.objects[0].material.texture.isSet());
        // An image takes the place of the colour rather than being tinted.
        QCOMPARE(model.objects[0].color, QColor(Qt::white));
    }

    void imagesThatCantBeHad() {
        // One outside the folder isn't opened, though it is there.
        QVERIFY(!write(png(picture(Qt::red, Qt::blue)), "secret.png").isEmpty());
        Fbx fbx = surfaced(color("DiffuseColor", 1, 0, 0));
        const QByteArray outside = m_folder.filePath("secret.png").toUtf8();
        fbx.texture(40, 30, "DiffuseColor", "..\\\\secret.png", outside);
        ObjImport model = readModel(write(fbx.bytes(), "inner/model.fbx"));
        QVERIFY(model.ok());
        QVERIFY(model.images.isEmpty());
        QVERIFY(says(model, "secret.png (it isn't in this file's folder)"));
        QCOMPARE(model.objects[0].color, QColor(255, 0, 0));

        fbx = surfaced({});
        fbx.texture(40, 30, "DiffuseColor", "nowhere.png");
        QVERIFY(says(import(fbx), "nowhere.png (it is missing)"));

        QVERIFY(!write("not an image", "words.png").isEmpty());
        fbx = surfaced({});
        fbx.texture(40, 30, "DiffuseColor", "words.png");
        model = import(fbx);
        QVERIFY(model.ok());
        QVERIFY(says(model, "words.png (it isn't a PNG"));
        QVERIFY(!model.objects[0].material.texture.isSet());
    }

    void anImageInTheFile() {
        const QByteArray bytes = png(picture(Qt::green, Qt::black));
        Fbx fbx = surfaced({});
        fbx.texture(40, 30, "DiffuseColor", "gone\\\\leaf.png");
        fbx.video(50, 40, "gone\\\\leaf.png", bytes);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QVERIFY2(model.leftOut.isEmpty(), qPrintable(model.leftOut.join('\n')));
        QCOMPARE(model.images.size(), 1);
        QCOMPARE(model.images[0].bytes, bytes);
        QCOMPARE(model.images[0].name, "leaf.png");
    }

    void normalMapsAndHeightMaps() {
        // Both are found where a tool puts a bump map; only one of them is
        // something Omablend has.
        QVERIFY(!write(png(picture(QColor(128, 128, 255), QColor(160, 128, 250))), "normals.png").isEmpty());
        QVERIFY(!write(png(picture(Qt::black, Qt::white)), "heights.png").isEmpty());
        for (const char *slot : {"NormalMap", "Bump"}) {
            Fbx fbx = surfaced({});
            fbx.texture(40, 30, slot, "normals.png");
            const ObjImport model = import(fbx);
            QVERIFY(model.ok());
            QVERIFY2(!model.objects[0].material.texture.normal.isEmpty(), slot);
            // A texture always has a colour image, so there is a white one.
            QCOMPARE(imageOf(model, model.objects[0].material.texture.image).pixelColor(1, 1), QColor(Qt::white));
        }
        Fbx fbx = surfaced({});
        fbx.texture(40, 30, "Bump", "heights.png");
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QVERIFY(!model.objects[0].material.texture.isSet());
        QVERIFY(says(model, "no map of were left out: Bump"));
    }

    void anImageIsMovedByItsMaterial() {
        QVERIFY(!write(png(picture(Qt::red, Qt::blue)), "oak.png").isEmpty());
        // Made twice as wide, so half of it is on the tile, and laid by the
        // second set of coordinates.
        Fbx fbx;
        fbx.node(10, "Tile", "Mesh", 0);
        fbx.square(20, 10, true, Fbx::uv("0,0, 1,0, 1,.5, 0,.5", "second", 1));
        fbx.material(30, "Paint", 10, {});
        fbx.texture(40, 30, "DiffuseColor", "oak.png", "C:\\\\oak.png", Fbx::prop("UVSet", "KString", "\"second\"") + vec("Scaling", "Vector", 2, 1, 1));
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        const QVector<float> uv = ownTextureCoordinates(model.objects[0].mesh)->values;
        QCOMPARE(uv[3], 0.f);
        QCOMPARE(uv[5], .5f);
        QCOMPARE(std::abs(uv[2] - uv[0]), .5f);
    }

    // Blender writes a turn in radians, and what its Mapping node does the other
    // way about from FBX; told by the file's maker.
    void blendersImagesLieAsInBlender() {
        QVERIFY(!write(png(picture(Qt::red, Qt::blue)), "oak.png").isEmpty());
        const auto laid = [&](const char *creator) {
            Fbx fbx;
            fbx.creator = creator;
            fbx.node(10, "Tile", "Mesh", 0);
            fbx.square(20, 10);
            fbx.material(30, "Paint", 10, {});
            // A quarter turn, twice as often across, moved by .25 and .5.
            fbx.texture(40, 30, "DiffuseColor", "oak.png", "C:\\\\oak.png",
                        Fbx::prop("Translation", "Vector", "0.25,0.5,0") + Fbx::prop("Rotation", "Vector", "0,0,-1.5707963267948966")
                            + vec("Scaling", "Vector", .5, 1, 1));
            const ObjImport model = import(fbx);
            return model.ok() ? ownTextureCoordinates(model.objects[0].mesh)->values : QVector<float>();
        };
        const QVector<float> uv = laid("Blender (stable FBX IO) - 5.3.1 - 5.13.4"), wanted{.25f, .5f, .25f, 2.5f, -.75f, 2.5f, -.75f, .5f};
        QCOMPARE(uv.size(), wanted.size());
        for (int i = 0; i < uv.size(); ++i)
            QVERIFY2(std::abs(uv[i] - wanted[i]) < 1e-5f, qPrintable(QString("%1: %2").arg(i).arg(uv[i])));
        // Anyone else's 1.57 is degrees.
        const QVector<float> others = laid("Some Tool");
        QVERIFY(std::abs(others[2] - others[0]) > 1.9f);
    }

    void blendersCamerasInATallPicture() {
        const auto angle = [&](const char *creator, double width, double height, bool *said) {
            Fbx fbx;
            fbx.creator = creator;
            fbx.node(10, "Tile", "Mesh", 0);
            fbx.square(20, 10);
            fbx.node(11, "View", "Camera", 0);
            fbx.attribute(21, "Camera", 11, Fbx::prop("ApertureMode", "enum", "3") + Fbx::prop("GateFit", "enum", "2") + number("FocalLength", 50)
                          + Fbx::prop("FilmWidth", "double", "1.4173228346456692") + Fbx::prop("FilmHeight", "double", "0.9448818897637795")
                          + Fbx::prop("AspectRatioMode", "enum", "2") + number("AspectWidth", width) + number("AspectHeight", height));
            const ObjImport model = import(fbx);
            *said = says(model, "fitted to") && says(model, "hidden with H");
            return model.ok() ? model.objects.last().fieldOfView : 0;
        };
        const char *blender = "Blender (stable FBX IO) - 5.3.1 - 5.13.4";
        bool said = false;
        // 36 mm of film before a lens of 50, along the longer side.
        QVERIFY(std::abs(angle(blender, 1080, 1920, &said) - 39.5978f) < 1e-3f);
        QVERIFY(said);
        QVERIFY(std::abs(angle(blender, 1920, 1080, &said) - 22.8952f) < 1e-3f);
        QVERIFY(std::abs(angle("Some Tool", 1080, 1920, &said) - 65.2385f) < 1e-3f);
        QVERIFY(!said);
    }

    // One without perspective: Blender's scale is the picture's longer side, and
    // others' the side the film is fitted to.
    void camerasWithoutPerspective() {
        const auto height = [&](const QByteArray &creator, int wide, int high) {
            Fbx fbx;
            fbx.creator = creator;
            fbx.node(10, "Tile", "Mesh", 0);
            fbx.square(20, 10);
            fbx.node(11, "View", "Camera", 0);
            fbx.attribute(21, "Camera", 11, Fbx::prop("CameraProjectionType", "enum", "1") + Fbx::prop("GateFit", "enum", "2") + number("OrthoZoom", 6)
                          + Fbx::prop("AspectRatioMode", "enum", "2") + number("AspectWidth", wide) + number("AspectHeight", high));
            const ObjImport model = import(fbx);
            return model.ok() ? model.objects.last().parallelHeight : -1;
        };
        const float wide = height("Blender (stable FBX IO) - 5.3.1 - 5.13.4", 1920, 1080), tall = height("Blender (stable FBX IO) - 5.3.1 - 5.13.4", 1080, 1920);
        QVERIFY2(std::abs(tall / wide - 16 / 9.0) < 1e-3, qPrintable(QString("%1 %2").arg(wide).arg(tall)));
        QVERIFY(wide > 0);
        QVERIFY(height("Some Tool", 1920, 1080) > 0);
    }

    void lightsAndCameras() {
        Fbx fbx;
        fbx.node(10, "Tile", "Mesh", 0);
        fbx.square(20, 10);
        // Turned half about Y, a camera's +X becomes -X.
        fbx.node(11, "View", "Camera", 0, move(4, 1, 0) + turn(0, 180, 0));
        fbx.attribute(21, "Camera", 11, Fbx::prop("ApertureMode", "enum", "2") + number("FieldOfView", 40)
                      + Fbx::prop("AspectRatioMode", "enum", "2") + number("AspectWidth", 1920) + number("AspectHeight", 1080));
        fbx.node(12, "Lamp", "Light", 0, move(0, 3, 0));
        fbx.attribute(22, "Light", 12, Fbx::prop("LightType", "enum", "2") + number("Intensity", 100) + number("OuterAngle", 50)
                      + color("Color", 1, .25, 0));
        fbx.node(13, "Bulb", "Light", 0);
        fbx.attribute(23, "Light", 13, Fbx::prop("LightType", "enum", "0") + number("Intensity", 100));
        fbx.node(14, "Dim", "Light", 0);
        fbx.attribute(24, "Light", 14, Fbx::prop("LightType", "enum", "0") + number("Intensity", 25));
        fbx.node(15, "Panel", "Light", 0);
        fbx.attribute(25, "Light", 15, Fbx::prop("LightType", "enum", "3"));
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), 5);
        const auto looks = [](const SceneObject &object) {
            return QQuaternion::fromEulerAngles(object.rotation).rotatedVector({0, 0, -1});
        };
        const SceneObject &view = model.objects[1], &lamp = model.objects[2];
        QCOMPARE(view.kind, cameraKind);
        QVERIFY(near(looks(view), {-1, 0, 0}));
        QVERIFY(near(QQuaternion::fromEulerAngles(view.rotation).rotatedVector({0, 1, 0}), {0, 1, 0}));
        QCOMPARE(view.fieldOfView, 40.f);
        QCOMPARE(lamp.kind, "spot");
        QVERIFY(near(looks(lamp), {0, -1, 0}));
        QCOMPARE(lamp.spotAngle, 50.f);
        QCOMPARE(lamp.color, QColor(255, 137, 0));
        QCOMPARE(model.objects[3].strength, initialStrength("point"));
        QCOMPARE(model.objects[4].strength, initialStrength("point") / 4);
        QVERIFY(says(model, "Area and volume lights"));
        QVERIFY(says(model, "own strengths"));
    }

    void bonesShapesAndMotion() {
        const ObjImport model = import(figure());
        QVERIFY2(model.ok(), qPrintable(model.error.args.join(' ')));
        QCOMPARE(model.objects.size(), 5);
        const auto row = [&](const QString &name) {
            for (int i = 0; i < model.objects.size(); ++i)
                if (model.objects[i].name == name)
                    return i;
            return -1;
        };
        const SceneObject &body = model.objects[row("Body")], &knee = model.objects[row("Knee")];
        QVERIFY(knee.isBone());
        QCOMPARE(knee.position, QVector3D(1, 0, 0));
        QCOMPARE(knee.parent, row("Hip") + 1);
        QCOMPARE(knee.length, 0.5f); // To the toe.
        QCOMPARE(model.objects[row("Toe")].position, QVector3D(1, 0.5f, 0));
        QVERIFY(body.hasSkin());
        QCOMPARE(body.modifiers.last().bones.size(), 2);
        QCOMPARE(body.position, QVector3D(0, 0, 0));
        QCOMPARE(body.mesh.shapes.size(), 1);
        QCOMPARE(body.mesh.shapes[0].name, QString("Smile"));
        QVERIFY(model.keyed);
        QCOMPARE(model.timing.last, model.timing.fps + 1);
        QVERIFY(says(model, "Other") && says(model, "\"Bend\" came in") && !says(model, "Slide"));
        QVERIFY(near(shownScene(model.objects, model.timing.last)[row("Crate")].position, {3, 0, 0}, 1e-3f));
        const auto points = [&](double frame) {
            const SceneObject shown = shownScene(model.objects, frame)[row("Body")];
            QVector<QVector3D> out;
            for (const QVector3D &v : evaluatedMesh(shown).vertices)
                out << objectTransform(shown).map(v);
            return out;
        };
        const QVector<QVector3D> start = points(1), end = points(model.timing.last);
        QVERIFY(near(start[1], {1, 0, 1}));
        // Turned a quarter about X at the knee, and half a smile.
        QVERIFY2(near(end[1], {1, -1, 0}, 1e-3f), qPrintable(QString("%1 %2 %3").arg(end[1].x()).arg(end[1].y()).arg(end[1].z())));
        QVERIFY(near(end[2], {1, 1, 0}, 1e-3f));
        QVERIFY(near(end[3], {-1, 0, -1}, 1e-3f));
        QVERIFY(near(end[0], {-1, 1, 1}, 1e-3f));
    }

    // A small file can ask for a weight for each of thousands of shapes on many
    // objects at every frame, which would fill the memory.
    void weightsAreHeldToALimit() {
        const int objects = 50;
        Fbx fbx;
        fbx.mesh(20, "0,0,0, 1,0,0, 0,1,0", "0,1,-3");
        for (int i = 0; i < objects; ++i) {
            fbx.node(100 + i, "Face", "Mesh", 0);
            fbx.connect(20, 100 + i);
        }
        fbx.objects += "Deformer: 45, \"Deformer::Shapes\", \"BlendShape\" {\nVersion: 100\n}\n"
                       "Geometry: 43, \"Geometry::Smile\", \"Shape\" {\nVersion: 100\n" + Fbx::list("Indexes", "0") + Fbx::list("Vertices", "0,0,1") + "}\n"
                       "AnimationStack: 50, \"AnimStack::Long\", \"\" {\nProperties70: {\nP: \"LocalStop\", \"KTime\", \"Time\", \"\",9237231600000\n}\n}\n"
                       "AnimationLayer: 51, \"AnimLayer::Base\", \"\" {\n}\n"
                       "AnimationCurveNode: 60, \"AnimCurveNode::T\", \"\" {\nProperties70: {\n" + number("d|DeformPercent", 0) + "}\n}\n"
                       "AnimationCurve: 61, \"AnimCurve::\", \"\" {\nDefault: 0\nKeyVer: 4008\n" + Fbx::list("KeyTime", "0,9237231600000")
            + Fbx::list("KeyValueFloat", "0,100") + Fbx::list("KeyAttrFlags", "4") + Fbx::list("KeyAttrDataFloat", "0,0,0,0") + Fbx::list("KeyAttrRefCount", "2") + "}\n";
        fbx.connect(45, 20);
        fbx.connect(51, 50);
        fbx.connect(60, 51);
        fbx.connect(61, 60, "d|DeformPercent");
        // All of one name, and moved by one curve.
        for (int i = 0; i < maxShapeKeys; ++i) {
            fbx.objects += "Deformer: " + QByteArray::number(1000 + i) + ", \"SubDeformer::Smile\", \"BlendShapeChannel\" {\nVersion: 100\nDeformPercent: 0\n"
                + Fbx::list("FullWeights", "100") + "}\n";
            fbx.connect(43, 1000 + i);
            fbx.connect(1000 + i, 45);
            fbx.connect(60, 1000 + i, "DeformPercent");
        }
        const ObjImport model = import(fbx);
        QVERIFY2(model.ok(), qPrintable(model.error.args.join(' ')));
        QCOMPARE(model.objects.size(), objects);
        const SceneObject &last = model.objects.last();
        QCOMPARE(last.mesh.shapes.size(), maxShapeKeys);
        QCOMPARE(last.mesh.shapes[2].name, "Smile 3");
        QCOMPARE(last.tracks.size(), maxShapeKeys);
        QVERIFY2(says(model, "longer than Omablend takes"), qPrintable(model.leftOut.join(' ')));
        QCOMPARE(qint64(model.timing.last), maxWeighings / (objects * maxShapeKeys));
    }

    // The same with its numbers changed at random: read or refused, whatever they say.
    void brokenFiguresAreReadOrRefused() {
        const QByteArray whole = figure().bytes();
        const qsizetype from = whole.indexOf("Objects: {");
        QVector<qsizetype> digits;
        for (qsizetype i = from; i < whole.size(); ++i)
            if (whole[i] >= '0' && whole[i] <= '9')
                digits << i;
        quint32 seed = 3;
        const auto next = [&seed](qsizetype below) { return qsizetype((seed = seed * 1664525u + 1013904223u) >> 8) % below; };
        int read = 0;
        for (int i = 0; i < 1000; ++i) {
            QByteArray broken = whole;
            for (int k = 0; k <= i % 3; ++k)
                broken[digits[next(digits.size())]] = i % 11 == 0 ? '-' : char('0' + next(10));
            const ObjImport model = readModel(write(broken, "broken.fbx"));
            if (!model.ok())
                continue;
            ++read;
            for (const SceneObject &object : model.objects) {
                QVERIFY(shapesFit(object.mesh));
                QVERIFY(std::isfinite(object.position.x()) && std::isfinite(object.length));
            }
            shownScene(model.objects, 5);
        }
        QVERIFY(read > 100);
    }

    void whatDoesntComeInIsSaid() {
        Fbx fbx;
        fbx.node(10, "Body", "Mesh", 0);
        fbx.square(20, 10);
        fbx.node(11, "Bone", "LimbNode", 0);
        fbx.attribute(21, "LimbNode", 11, {});
        fbx.objects += "Deformer: 40, \"Deformer::\", \"Skin\" {\nVersion: 101\n}\n"
                       "Deformer: 41, \"SubDeformer::\", \"Cluster\" {\nVersion: 100\n" + Fbx::list("Indexes", "0,1")
            + Fbx::list("Weights", "1,1") + "}\n"
            "AnimationStack: 50, \"AnimStack::Take\", \"\" {\n}\nAnimationLayer: 51, \"AnimLayer::Base\", \"\" {\n}\n"
            "AnimationCurveNode: 52, \"AnimCurveNode::T\", \"\" {\nProperties70: {\n" + number("d|X", 0) + "}\n}\n"
            "AnimationCurve: 53, \"AnimCurve::\", \"\" {\nDefault: 0\nKeyVer: 4008\n" + Fbx::list("KeyTime", "0,46186158000")
            + Fbx::list("KeyValueFloat", "0,5") + "}\n";
        fbx.connect(40, 20);
        fbx.connect(41, 40);
        fbx.connect(11, 41);
        fbx.connect(51, 50);
        fbx.connect(52, 51);
        fbx.connect(52, 10, "Lcl Translation");
        fbx.connect(53, 52, "d|X");
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        // Its curve lacks what every key must say, which is no reason to refuse the rest.
        QVERIFY(says(model, "Animation was left out"));
        QCOMPARE(model.objects.size(), 2);
        QCOMPARE(model.objects[0].position, QVector3D());
    }

    void onlyTheFinestLevelOfDetail() {
        Fbx fbx;
        fbx.node(10, "Tree", "LodGroup", 0);
        fbx.attribute(20, "LodGroup", 10, {});
        for (int i = 0; i < 3; ++i) {
            fbx.node(11 + i, "Tree_LOD" + QByteArray::number(i), "Mesh", 10);
            fbx.square(21 + i, 11 + i);
        }
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), 1);
        QCOMPARE(model.objects[0].name, "Tree_LOD0");
        QVERIFY(says(model, "level of detail"));
    }

    void facesThatFoldBackAreDropped() {
        Fbx fbx;
        fbx.node(10, "Tile", "Mesh", 0);
        fbx.mesh(20, "0,0,0, 1,0,0, 0,0,1", "0,1,-3, 0,1,-1, 0,-2");
        fbx.connect(20, 10);
        const ObjImport model = import(fbx);
        QVERIFY(model.ok());
        QCOMPARE(model.objects[0].mesh.faces.size(), 1);
        QCOMPARE(model.droppedFaces, 1);
        QVERIFY(says(model, "Points and lines"));
    }

    void brokenFilesAreRefused_data() {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("words");
        const int failed = SceneError::ReadFailed, noFaces = SceneError::ImportNoFaces;
        QTest::newRow("empty") << QByteArray() << failed << "isn't an FBX file";
        QTest::newRow("words") << QByteArray("Dear all,\nplease find attached.\n") << failed << "isn't an FBX file";
        QTest::newRow("an OBJ") << QByteArray("v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n") << failed << "isn't an FBX file";
        QTest::newRow("only its beginning") << QByteArray("Kaydara FBX Binary  \0\x1a\0\xe8\x1c\0\0", 27) << failed << "";
        Fbx fbx;
        fbx.node(10, "Tile", "Null", 0);
        QTest::newRow("no faces") << fbx.bytes() << noFaces << "";
        fbx.mesh(20, "0,0,0, 1,0,0, 0,0,1", "0,1,-8");
        fbx.connect(20, 10);
        QTest::newRow("a vertex it doesn't have") << fbx.bytes() << failed << "is a broken one";
        fbx = Fbx();
        fbx.node(10, "Tile", "Mesh", 0, move(1e40, 0, 0));
        fbx.square(20, 10);
        QTest::newRow("too far") << fbx.bytes() << failed << "too far away";
        fbx = Fbx();
        fbx.node(10, "Tile", "Mesh", 0);
        fbx.mesh(20, "0,0,0, 1e39,0,0, 0,0,1", "0,1,-3");
        fbx.connect(20, 10);
        QTest::newRow("too large") << fbx.bytes() << failed << "too far away";
    }
    void brokenFilesAreRefused() {
        QFETCH(QByteArray, bytes);
        QFETCH(int, kind);
        QFETCH(QString, words);
        const ObjImport model = readModel(write(bytes));
        QVERIFY(!model.ok());
        QVERIFY(model.objects.isEmpty());
        QVERIFY(model.images.isEmpty());
        QCOMPARE(int(model.error.kind), kind);
        QVERIFY2(model.error.args.join(' ').contains(words), qPrintable(model.error.args.join(' ')));
    }

    void limitsAreKept() {
        // One mesh placed over and over comes to more than a small file is.
        Fbx fbx;
        QByteArray corners;
        for (int i = 0; i < 1000; ++i)
            corners += "0,1,-3,";
        corners.chop(1);
        fbx.mesh(20, "0,0,0, 1,0,0, 0,0,1", corners);
        for (int i = 0; i < 1100; ++i) {
            fbx.node(100 + i, "Copy", "Mesh", 0);
            fbx.connect(20, 100 + i);
        }
        ObjImport model = import(fbx);
        QVERIFY(!model.ok());
        QVERIFY(model.error.args.last().contains("more than 1000000 faces"));

        Fbx deep;
        for (int i = 0; i < 6000; ++i)
            deep.node(100 + i, "Step", "Null", i ? 99 + i : 0);
        model = import(deep);
        QVERIFY(!model.ok());
        QVERIFY2(model.error.args.last().contains("deep"), qPrintable(model.error.args.last()));

        Fbx one;
        one.node(10, "Tile", "Mesh", 0);
        one.square(20, 10);
        const QString path = write(one.bytes());
        QCOMPARE(readFbx(path, 100).error.kind, SceneError::ImportTooLarge);
        QCOMPARE(readFbx(m_folder.filePath("absent.fbx")).error.kind, SceneError::ReadFailed);
    }

    void fromTheCommandLine() {
        Fbx fbx = surfaced({});
        fbx.texture(40, 30, "DiffuseColor", "gone\\\\leaf.png");
        fbx.video(50, 40, "gone\\\\leaf.png", png(picture(Qt::green, Qt::black)));
        const QString path = write(fbx.bytes(), "cli/Leaf.FBX"), scene = m_folder.filePath("cli/leaf.omablend");
        QProcess run;
        run.start(qEnvironmentVariable("OMABLEND"), {"import", path, scene, "--json"});
        QVERIFY(run.waitForFinished());
        QVERIFY2(run.exitCode() == 0, run.readAllStandardError().constData());
        const QJsonObject said = QJsonDocument::fromJson(run.readAllStandardOutput()).object();
        QVERIFY(said.value("ok").toBool());
        QCOMPARE(said.value("leftOut").toArray().size(), 0);
        QVERIFY(QFileInfo::exists(m_folder.filePath("cli/textures/leaf.png")));
        Backend backend;
        QVERIFY(backend.open(scene));
        QCOMPARE(backend.storedObjects()[0].material.texture.image, m_folder.filePath("cli/textures/leaf.png"));

        run.start(qEnvironmentVariable("OMABLEND"), {"import", write("nonsense", "cli/bad.fbx"), m_folder.filePath("cli/bad.omablend")});
        QVERIFY(run.waitForFinished());
        QCOMPARE(run.exitCode(), 1);
        QVERIFY(run.readAllStandardError().contains("isn't an FBX file"));
        QVERIFY(!QFileInfo::exists(m_folder.filePath("cli/bad.omablend")));
    }
};

QTEST_MAIN(FbxImportTests)
#include "fbximport_tests.moc"
