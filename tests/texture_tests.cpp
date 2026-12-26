// Image textures: the "texture" field in the file, its image paths
// (relative, Save As, missing, malformed, URLs refused), the texture
// coordinates every mesh gets (their real size, their grain, never
// mirrored), the builtin patterns, `edit`, `describe` and `check`, and the
// glTF and OBJ exports. Tests never look at pixels of 3D: what the textures
// look like was judged by eye on renders.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <cmath>

#include "backend.h"
#include "builtinimages.h"
#include "describe.h"
#include "filepicker.h"
#include "gltfexport.h"
#include "meshes.h"
#include "meshgeometry.h"
#include "modifiers.h"
#include "objexport.h"
#include "pathscene.h"
#include "sceneimage.h"
#include "sceneimagetexture.h"
#include "sceneops.h"
#include "scenefile.h"
#include "stlexport.h"
#include "texcoords.h"
#include "textureexport.h"

namespace {
QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// A small image file whose four quarters differ, so which way up it is shows.
void writeImage(const QString &path, QColor color = Qt::red) {
    QImage image(8, 8, QImage::Format_RGBA8888);
    image.fill(Qt::white);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            image.setPixelColor(x, y, color);
    QVERIFY(image.save(path));
}

QJsonArray ops(const QByteArray &text) {
    QByteArray json = text;
    json.replace('\'', '"');
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("Bad test JSON: %s in %s", qPrintable(error.errorString()), json.constData());
    return document.array();
}

bool apply(Backend &backend, const QByteArray &text, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, ops(text), &results, &why, &failedAt);
    if (error)
        *error = why;
    return ok;
}

QByteArray sceneWith(const QJsonObject &object) {
    QJsonObject entry{{"name", "Box"}, {"kind", "cube"}, {"position", QJsonArray{0, 0, 0}},
                      {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{1, 1, 1}}, {"color", "#ffffff"}};
    for (auto it = object.begin(); it != object.end(); ++it)
        entry.insert(it.key(), it.value());
    return QJsonDocument(QJsonObject{{"format", "omablend"}, {"version", 2}, {"objects", QJsonArray{entry}}}).toJson();
}

SceneObject meshObject(const QString &kind, const QVector3D &scale = {1, 1, 1}) {
    SceneObject object;
    object.id = 1;
    object.name = kind;
    object.kind = kind;
    object.scale = scale;
    object.mesh = makePrimitive(kind);
    return object;
}

// A cube with its twelve edges chamfered 0.08 wide: what a bevel makes.
PolyMesh bevelledCube() {
    const float h = 0.5f, b = 0.08f;
    PolyMesh mesh;
    // Vertex of face (axis, sign) at the other two axes' signs i, j.
    auto at = [&](int axis, int sign, int i, int j) {
        QVector3D p;
        p[axis] = sign * h;
        p[(axis + 1) % 3] = i * (h - b);
        p[(axis + 2) % 3] = j * (h - b);
        const qsizetype found = mesh.vertices.indexOf(p);
        if (found >= 0)
            return int(found);
        mesh.vertices << p;
        return int(mesh.vertices.size() - 1);
    };
    QVector<QVector<int>> faces;
    for (int axis = 0; axis < 3; ++axis)
        for (int sign : {-1, 1})
            faces << QVector<int>{at(axis, sign, -1, -1), at(axis, sign, 1, -1), at(axis, sign, 1, 1), at(axis, sign, -1, 1)};
    // Between faces of two axes: their corners along the third axis.
    for (int a = 0; a < 3; ++a) {
        const int c = (a + 1) % 3; // a's own i axis
        for (int sa : {-1, 1})
            for (int sc : {-1, 1}) {
                // Face a (sign sa) and face c (sign sc) share the edge along d.
                auto onA = [&](int sd) { return at(a, sa, sc, sd); };
                auto onC = [&](int sd) { return at(c, sc, sd, sa); };
                faces << QVector<int>{onA(-1), onA(1), onC(1), onC(-1)};
            }
    }
    for (int sx : {-1, 1})
        for (int sy : {-1, 1})
            for (int sz : {-1, 1})
                faces << QVector<int>{at(0, sx, sy, sz), at(1, sy, sz, sx), at(2, sz, sx, sy)};
    // Each face turned to face out.
    for (QVector<int> &face : faces) {
        QVector3D centre, normal;
        for (int v : face)
            centre += mesh.vertices[v];
        centre /= float(face.size());
        for (qsizetype i = 0; i < face.size(); ++i)
            normal += QVector3D::crossProduct(mesh.vertices[face[i]] - centre, mesh.vertices[face[(i + 1) % face.size()]] - centre);
        if (QVector3D::dotProduct(normal, centre) < 0)
            std::reverse(face.begin(), face.end());
    }
    mesh.faces = faces;
    return mesh;
}

// How many texture tiles a scene unit of the surface holds, on average
// over the triangles' edges, times the tile size: 1 when the texture is at
// its real size.
double realSize(const Mesh &mesh, const QVector3D &scale, float size) {
    double ratio = 0, weight = 0;
    for (qsizetype t = 0; t + 2 < mesh.indices.size(); t += 3) {
        for (int e = 0; e < 3; ++e) {
            const quint32 a = mesh.indices[t + e], b = mesh.indices[t + (e + 1) % 3];
            const double world = ((mesh.positions[b] - mesh.positions[a]) * scale).length();
            const double tiles = (mesh.texcoords[b] - mesh.texcoords[a]).length();
            if (world < 1e-6)
                continue;
            ratio += tiles * size;
            weight += world;
        }
    }
    return weight > 0 ? ratio / weight : 0;
}

// The direction of U across a face of the mesh, in the scene, at its
// scale: where the texture's horizontal runs.
QVector3D uDirection(const Mesh &mesh, int vertex, const QVector3D &scale) {
    return (mesh.tangents[vertex] * scale).normalized();
}

// Answers in place of the desktop's dialog.
class FakePicker : public FilePicker {
public:
    using FilePicker::FilePicker;
    void openScene(const QString &) override {}
    void saveScene(const QString &) override {}
    void exportObj(const QString &) override {}
    void importModel(const QString &) override {}
    void exportGltf(const QString &) override {}
    void exportStl(const QString &) override {}
    void openImage(const QString &folder) override { asked << "image", suggested << folder; }
    void choose(const QString &path) { emit chosen(QUrl::fromLocalFile(path)); }
    QStringList asked, suggested;
};

// The JSON chunk of a .glb, and its binary one.
QJsonObject glbJson(const QByteArray &glb, QByteArray *bin = nullptr) {
    const quint32 jsonLength = qFromLittleEndian<quint32>(glb.constData() + 12);
    const QJsonObject json = QJsonDocument::fromJson(glb.mid(20, jsonLength)).object();
    if (bin && glb.size() > 20 + qsizetype(jsonLength) + 8)
        *bin = glb.mid(20 + jsonLength + 8);
    return json;
}
} // namespace

class TextureTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase();
    void fileRoundTrip();
    void untexturedScenesAreWrittenAsBefore();
    void refusesMalformedTextures_data();
    void refusesMalformedTextures();
    void lightsTakeNoTexture();
    void pathsAreRelativeAndSurviveSaveAs();
    void missingAndMalformedImagesDontStopTheScene();
    void oversizedImagesAreRefused();
    void urlsAreRefused();
    void everyPrimitiveGetsRealSizeCoordinates_data();
    void everyPrimitiveGetsRealSizeCoordinates();
    void scaleKeepsTheTileSize();
    void grainRunsAlongTheLongestSide();
    void imagesAreNeverMirrored();
    void wrapsMeetAtTheirSeam();
    void texturesStayWhereTheyAreOnWhatBends();
    void theWindowFollowsATexturedBend();
    void untexturedGeometryIsUnchanged();
    void coordinatesFarApartGiveNumbers();
    void builtinsTileAndHaveTheirMaps();
    void builtinsAreCachedOnDisk();
    void sceneImageTextureLoads();
    void editSetsAndRemovesTextures();
    void describeAndCheckSayWhatEachHas();
    void windowSetsTexturesUndoably();
    void gltfCarriesCoordinatesAndImages();
    void objCopiesImagesBesideIt();
    void stlIsUnchanged();

private:
    // The builtins' disk cache, so the tests neither read a stale one from
    // the user's cache folder nor leave one there.
    QTemporaryDir cache;
};

void TextureTests::initTestCase() {
    QVERIFY(cache.isValid());
    builtinimages::setCacheFolder(cache.path());
}

void TextureTests::fileRoundTrip() {
    SceneObject cube = meshObject("cube");
    cube.material.texture.image = "wood.png";
    cube.material.texture.normal = "maps/wood-normal.png";
    cube.material.texture.roughness = "builtin:wood/roughness";
    cube.material.texture.size = 0.5f;
    cube.material.texture.rotation = 90;
    const QByteArray json = sceneToJson({cube});
    const QJsonObject entry = QJsonDocument::fromJson(json).object().value("objects").toArray()[0].toObject();
    QCOMPARE(entry.value("texture").toObject(),
             (QJsonObject{{"image", "wood.png"}, {"normal", "maps/wood-normal.png"},
                          {"roughness", "builtin:wood/roughness"}, {"size", 0.5}, {"rotation", 90}}));
    QVector<SceneObject> read;
    SceneError error;
    QVERIFY(sceneFromJson(json, &read, &error));
    QCOMPARE(read[0].material.texture, cube.material.texture);
    QCOMPARE(sceneToJson(read), json);

    // Only what is given is written.
    cube.material.texture = {};
    cube.material.texture.image = "builtin:brick";
    const QJsonObject plain =
        QJsonDocument::fromJson(sceneToJson({cube})).object().value("objects").toArray()[0].toObject();
    QCOMPARE(plain.value("texture").toObject(), (QJsonObject{{"image", "builtin:brick"}}));
    // A builtin's size is its own.
    QCOMPARE(cube.material.texture.tileSize(), builtinimages::naturalSize("brick"));
    QCOMPARE(cube.material.texture.normalMap(), QString("builtin:brick/normal"));
}

void TextureTests::untexturedScenesAreWrittenAsBefore() {
    for (const char *name : {"../docs/showcase.omablend", "../docs/table-legs.omablend"}) {
        if (!QFileInfo::exists(name))
            QSKIP("The docs' scenes aren't beside the build");
        const QByteArray original = read(name);
        Backend backend;
        QVERIFY(backend.open(name));
        QTemporaryDir dir;
        const QString copy = dir.filePath("copy.omablend");
        QVERIFY(backend.saveAs(copy));
        // Written as the scene writer always wrote it, with no texture.
        QCOMPARE(read(copy), sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()));
        QVERIFY(!read(copy).contains("texture"));
    }
}

void TextureTests::refusesMalformedTextures_data() {
    QTest::addColumn<QJsonValue>("texture");
    QTest::addColumn<QString>("field");
    QTest::newRow("not an object") << QJsonValue("wood.png") << "texture";
    QTest::newRow("no image") << QJsonValue(QJsonObject{{"size", 1}}) << "texture.image";
    QTest::newRow("blank image") << QJsonValue(QJsonObject{{"image", " "}}) << "texture.image";
    QTest::newRow("image not a string") << QJsonValue(QJsonObject{{"image", 3}}) << "texture.image";
    QTest::newRow("unknown key") << QJsonValue(QJsonObject{{"image", "a.png"}, {"scale", 2}}) << "texture.scale";
    QTest::newRow("https") << QJsonValue(QJsonObject{{"image", "https://example.com/a.png"}}) << "texture.image";
    QTest::newRow("file url") << QJsonValue(QJsonObject{{"image", "file:///tmp/a.png"}}) << "texture.image";
    QTest::newRow("qrc") << QJsonValue(QJsonObject{{"image", "qrc:/studio.ktx"}}) << "texture.image";
    QTest::newRow("resource") << QJsonValue(QJsonObject{{"image", ":/studio.ktx"}}) << "texture.image";
    QTest::newRow("unknown builtin") << QJsonValue(QJsonObject{{"image", "builtin:marble"}}) << "texture.image";
    QTest::newRow("builtin without that map") << QJsonValue(QJsonObject{{"image", "a.png"}, {"normal", "builtin:checker/normal"}})
                                              << "texture.normal";
    QTest::newRow("size zero") << QJsonValue(QJsonObject{{"image", "a.png"}, {"size", 0}}) << "texture.size";
    QTest::newRow("size text") << QJsonValue(QJsonObject{{"image", "a.png"}, {"size", "1"}}) << "texture.size";
    QTest::newRow("rotation") << QJsonValue(QJsonObject{{"image", "a.png"}, {"rotation", 400}}) << "texture.rotation";
}

void TextureTests::refusesMalformedTextures() {
    QFETCH(QJsonValue, texture);
    QFETCH(QString, field);
    QVector<SceneObject> read;
    SceneError error;
    QVERIFY(!sceneFromJson(sceneWith({{"texture", texture}}), &read, &error));
    QCOMPARE(error.kind, SceneError::BadField);
    QCOMPARE(error.args.value(1), field);
}

void TextureTests::lightsTakeNoTexture() {
    const QByteArray scene = QJsonDocument(QJsonObject{
        {"format", "omablend"}, {"version", 2},
        {"objects", QJsonArray{QJsonObject{{"name", "Sun"}, {"kind", "sun"}, {"position", QJsonArray{0, 0, 0}},
                                           {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{1, 1, 1}},
                                           {"color", "#ffffff"}, {"texture", QJsonObject{{"image", "a.png"}}}}}}}).toJson();
    QVector<SceneObject> read;
    SceneError error;
    QVERIFY(!sceneFromJson(scene, &read, &error));
    QCOMPARE(error.args.value(1), QString("texture"));
}

void TextureTests::pathsAreRelativeAndSurviveSaveAs() {
    QTemporaryDir dir;
    QVERIFY(QDir(dir.path()).mkpath("a/images"));
    QVERIFY(QDir(dir.path()).mkpath("b/c"));
    writeImage(dir.filePath("a/images/oak.png"));
    const QString first = dir.filePath("a/scene.omablend");
    QVERIFY(write(first, sceneWith({{"texture", QJsonObject{{"image", "images/oak.png"}}}})));

    Backend backend;
    QVERIFY(backend.open(first));
    // Held absolute while open.
    QCOMPARE(backend.storedObjects()[0].material.texture.image, dir.filePath("a/images/oak.png"));
    QCOMPARE(backend.get(backend.storedObjects()[0].id).value("texture").toMap().value("imageStatus").toString(), QString("ok"));

    // Saved elsewhere, the path is written from there, and still finds it.
    const QString second = dir.filePath("b/c/moved.omablend");
    QVERIFY(backend.saveAs(second));
    const QJsonObject entry =
        QJsonDocument::fromJson(read(second)).object().value("objects").toArray()[0].toObject();
    QCOMPARE(entry.value("texture").toObject().value("image").toString(), QString("../../a/images/oak.png"));
    Backend reopened;
    QVERIFY(reopened.open(second));
    QCOMPARE(reopened.storedObjects()[0].material.texture.image, dir.filePath("a/images/oak.png"));
    QVERIFY(!reopened.dirty());

    // Saving back where it was makes it short again.
    QVERIFY(reopened.saveAs(first));
    QCOMPARE(QJsonDocument::fromJson(read(first)).object().value("objects").toArray()[0].toObject()
                 .value("texture").toObject().value("image").toString(),
             QString("images/oak.png"));

    // Far away it stays absolute; a builtin is kept as it is.
    QCOMPARE(sceneimage::relative("/usr/share/x/y/z.png", dir.filePath("a/b/c")), QString("/usr/share/x/y/z.png"));
    QCOMPARE(sceneimage::relative("builtin:wood", dir.path()), QString("builtin:wood"));
    QCOMPARE(sceneimage::absolute("builtin:wood", dir.path()), QString("builtin:wood"));
}

void TextureTests::missingAndMalformedImagesDontStopTheScene() {
    QTemporaryDir dir;
    QVERIFY(write(dir.filePath("broken.png"), "this is not a PNG at all"));
    const QString path = dir.filePath("scene.omablend");
    QVERIFY(write(path, sceneWith({{"texture", QJsonObject{{"image", "gone.png"}, {"normal", "broken.png"}}}})));
    Backend backend;
    QVERIFY(backend.open(path));
    const QVariantMap texture = backend.get(backend.storedObjects()[0].id).value("texture").toMap();
    QCOMPARE(texture.value("imageStatus").toString(), QString("missing"));
    QCOMPARE(texture.value("normalStatus").toString(), QString("unreadable"));
    QCOMPARE(texture.value("missing").toString(), QString("image"));
    const QStringList missing = missingImages(backend.storedObjects(), dir.path());
    QCOMPARE(missing.size(), 2);
    QCOMPARE(missing[0], QString("Box's texture image gone.png is missing"));
    QCOMPARE(missing[1], QString("Box's texture normal broken.png is unreadable"));

    sceneimage::Status status;
    QVERIFY(sceneimage::load(dir.filePath("broken.png"), &status).isNull());
    QCOMPARE(status, sceneimage::Status::Unreadable);
    QVERIFY(sceneimage::load(dir.filePath("gone.png"), &status).isNull());
    QCOMPARE(status, sceneimage::Status::Missing);
    // Saved again, the names are kept, so the scene heals when the files come.
    QVERIFY(backend.save());
    QVERIFY(read(path).contains("gone.png"));
    // An edit that has one wear such a picture says so.
    QJsonArray results;
    QString error;
    int failedAt = -1;
    QVERIFY(applyOps(backend, {QJsonObject{{"op", "set"}, {"object", "Box"}, {"texture", QJsonObject{{"image", "lost.png"}}}}}, &results, &error, &failedAt));
    QCOMPARE(results[0].toObject().value("trouble").toArray().size(), 1);
    QVERIFY(results[0].toObject().value("trouble").toArray()[0].toString().contains("lost.png is missing"));
}

void TextureTests::oversizedImagesAreRefused() {
    // A PNG whose header says 20000 by 20000: refused from the header,
    // before any of it is decoded.
    QByteArray png("\x89PNG\r\n\x1a\n", 8);
    QByteArray header;
    header += "IHDR";
    auto be = [](quint32 v) {
        QByteArray b(4, 0);
        qToBigEndian(v, b.data());
        return b;
    };
    header += be(20000) + be(20000) + QByteArray("\x08\x02\x00\x00\x00", 5);
    // Each chunk with its CRC-32, as PNG readers check it; the pixels are a
    // few bytes that stop short, which the header is read without.
    auto chunk = [&](const QByteArray &typeAndData) {
        quint32 crc = 0xffffffffu;
        for (char byte : typeAndData) {
            crc ^= uchar(byte);
            for (int k = 0; k < 8; ++k)
                crc = crc & 1 ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
        }
        return be(quint32(typeAndData.size() - 4)) + typeAndData + be(crc ^ 0xffffffffu);
    };
    png += chunk(header) + chunk(QByteArray("IDAT\x78\x9c\x03\x00\x00\x00\x00\x01", 12)) + chunk("IEND");
    QTemporaryDir dir;
    QVERIFY(write(dir.filePath("huge.png"), png));
    QCOMPARE(sceneimage::probe(dir.filePath("huge.png")), sceneimage::Status::TooLarge);
    sceneimage::Status status;
    QVERIFY(sceneimage::load(dir.filePath("huge.png"), &status).isNull());
    QCOMPARE(status, sceneimage::Status::TooLarge);

    // One merely larger than a texture needs is scaled down to it.
    QImage big(sceneimage::maxUploadSide + 100, 10, QImage::Format_RGB32);
    big.fill(Qt::blue);
    QVERIFY(big.save(dir.filePath("wide.png")));
    QCOMPARE(sceneimage::load(dir.filePath("wide.png")).width(), sceneimage::maxUploadSide);
}

void TextureTests::urlsAreRefused() {
    Backend backend;
    backend.add("cube");
    QString error;
    QVERIFY(!apply(backend, "[{'op': 'set', 'object': 0, 'texture': {'image': 'https://example.com/oak.png'}}]", &error));
    QVERIFY2(error.contains("only a local file"), qPrintable(error));
    QVERIFY(!apply(backend, "[{'op': 'set', 'object': 0, 'texture': {'image': 'builtin:marble'}}]", &error));
    QVERIFY2(error.contains("builtin:wood") && error.contains("wood, planks"), qPrintable(error));
    QVERIFY(!backend.storedObjects()[0].material.texture.isSet());
    // Nor through the window.
    QVERIFY(!backend.setTextureField({backend.storedObjects()[0].id}, "image", "qrc:/studio.ktx"));
    QVERIFY(!backend.storedObjects()[0].material.texture.isSet());
}

void TextureTests::everyPrimitiveGetsRealSizeCoordinates_data() {
    QTest::addColumn<QString>("kind");
    QTest::addColumn<int>("modifier"); // -1 none
    QTest::addColumn<bool>("bevelled");
    for (const QString &kind : meshKinds())
        QTest::newRow(qPrintable(kind)) << kind << -1 << false;
    QTest::newRow("subdivided cube") << "cube" << int(Modifier::Subdivision) << false;
    QTest::newRow("arrayed sphere") << "sphere" << int(Modifier::Array) << false;
    QTest::newRow("mirrored cylinder") << "cylinder" << int(Modifier::Mirror) << false;
    QTest::newRow("bevelled cube") << "mesh" << -1 << true;
}

void TextureTests::everyPrimitiveGetsRealSizeCoordinates() {
    QFETCH(QString, kind);
    QFETCH(int, modifier);
    QFETCH(bool, bevelled);
    SceneObject object = meshObject(kind == "mesh" ? "cube" : kind, {1.5f, 0.8f, 1.2f});
    object.kind = kind;
    if (bevelled)
        object.mesh = bevelledCube();
    if (modifier >= 0) {
        Modifier m;
        m.type = Modifier::Type(modifier);
        if (m.type == Modifier::Array)
            m.offset = {1.6f, 0, 0}, m.count = 3;
        if (m.type == Modifier::Mirror) {
            object.mesh = makePrimitive(kind);
            for (QVector3D &v : object.mesh.vertices)
                v += QVector3D(0.8f, 0, 0);
        }
        object.modifiers << m;
    }
    const PolyMesh mesh = evaluatedMesh(object);
    const float size = 0.25f;
    TextureMapping mapping{object.kind, object.scale, size, 0, false};
    const Mesh drawn = triangulateTextured(mesh, Shading::Auto, mapping);
    QCOMPARE(drawn.texcoords.size(), drawn.positions.size());
    QCOMPARE(drawn.tangents.size(), drawn.positions.size());
    // A tile is `size` across on the surface: on flat faces exactly, on a
    // wrap within a few percent, and the sphere's poles pinch.
    const double ratio = realSize(drawn, object.scale, size);
    const double within = kind == "sphere" || kind == "torus" ? 0.3 : 0.12;
    QVERIFY2(std::abs(ratio - 1) < within, qPrintable(QString("%1 tiles per tile of surface").arg(ratio)));
    for (const QVector2D &uv : drawn.texcoords)
        QVERIFY(std::isfinite(uv.x()) && std::isfinite(uv.y()));
}

void TextureTests::scaleKeepsTheTileSize() {
    // A plank 2 long, 0.1 thick, 0.3 deep: its top holds 2 / 0.5 = 4 tiles
    // along and 0.3 / 0.5 = 0.6 across, whatever the unit cube's own size.
    const QVector3D scale(2, 0.1f, 0.3f);
    const Mesh drawn = triangulateTextured(makePrimitive("cube"), Shading::Auto, {"cube", scale, 0.5f, 0, false});
    float lowU = 1e9, highU = -1e9, lowV = 1e9, highV = -1e9;
    for (qsizetype i = 0; i < drawn.positions.size(); ++i) {
        if (drawn.normals[i].y() < 0.9f)
            continue;
        lowU = std::min(lowU, drawn.texcoords[i].x()), highU = std::max(highU, drawn.texcoords[i].x());
        lowV = std::min(lowV, drawn.texcoords[i].y()), highV = std::max(highV, drawn.texcoords[i].y());
    }
    QCOMPARE(qRound((highU - lowU) * 100), 400);
    QCOMPARE(qRound((highV - lowV) * 100), 60);
}

void TextureTests::grainRunsAlongTheLongestSide() {
    struct Case {
        const char *kind;
        QVector3D scale;
        bool upright;
        QVector3D normal;  // The faces looked at.
        QVector3D grain;   // Where U should run on them.
    };
    const Case cases[] = {
        // A plank along X: along it on top and front.
        {"cube", {3, 0.1f, 0.4f}, false, {0, 1, 0}, {1, 0, 0}},
        {"cube", {3, 0.1f, 0.4f}, false, {0, 0, 1}, {1, 0, 0}},
        // A plank along Z: along it on top.
        {"cube", {0.4f, 0.1f, 3}, false, {0, 1, 0}, {0, 0, 1}},
        // A table leg: up it.
        {"cube", {0.08f, 0.8f, 0.08f}, false, {0, 0, 1}, {0, 1, 0}},
        {"cube", {0.08f, 0.8f, 0.08f}, false, {1, 0, 0}, {0, 1, 0}},
        {"cylinder", {0.08f, 0.8f, 0.08f}, false, {0, 0, 1}, {0, 1, 0}},
        // A squat box: level on its sides.
        {"cube", {1, 1, 1}, false, {0, 0, 1}, {1, 0, 0}},
        {"cube", {1, 1, 1}, false, {1, 0, 0}, {0, 0, -1}},
        // A tall brick pillar keeps its courses level.
        {"cube", {0.5f, 3, 0.5f}, true, {0, 0, 1}, {1, 0, 0}},
        // A drum: around it.
        {"cylinder", {1, 0.3f, 1}, false, {0, 0, 1}, {1, 0, 0}},
    };
    for (const Case &c : cases) {
        const Mesh drawn = triangulateTextured(makePrimitive(c.kind), Shading::Auto, {c.kind, c.scale, 1, 0, c.upright});
        int seen = 0;
        for (qsizetype i = 0; i < drawn.positions.size(); ++i) {
            const QVector3D normal = (drawn.normals[i] / c.scale).normalized();
            if (QVector3D::dotProduct(normal, c.normal) < 0.99f)
                continue;
            ++seen;
            const QVector3D u = uDirection(drawn, int(i), c.scale);
            QVERIFY2(QVector3D::dotProduct(u, c.grain) > 0.95f,
                     qPrintable(QString("%1 at %2 %3 %4: U runs %5 %6 %7").arg(c.kind).arg(c.scale.x()).arg(c.scale.y())
                                    .arg(c.scale.z()).arg(u.x()).arg(u.y()).arg(u.z())));
        }
        QVERIFY(seen > 0);
    }
}

void TextureTests::imagesAreNeverMirrored() {
    // U, V and the normal turn the right way round everywhere, on every
    // primitive, at any scale and turn, so an image reads as it is.
    QVector<PolyMesh> meshes;
    QStringList kinds = meshKinds();
    for (const QString &kind : kinds)
        meshes << makePrimitive(kind);
    meshes << bevelledCube();
    kinds << "mesh";
    for (qsizetype m = 0; m < meshes.size(); ++m) {
        for (const QVector3D &scale : {QVector3D(1, 1, 1), QVector3D(3, 0.2f, 0.5f), QVector3D(0.1f, 2, 0.1f)}) {
            for (float rotation : {0.0f, 30.0f, 90.0f}) {
                const Mesh drawn = triangulateTextured(meshes[m], Shading::Auto, {kinds[m], scale, 0.3f, rotation, false});
                for (qsizetype t = 0; t + 2 < drawn.indices.size(); t += 3) {
                    const quint32 a = drawn.indices[t], b = drawn.indices[t + 1], c = drawn.indices[t + 2];
                    const QVector3D e1 = (drawn.positions[b] - drawn.positions[a]) * scale;
                    const QVector3D e2 = (drawn.positions[c] - drawn.positions[a]) * scale;
                    const QVector2D s1 = drawn.texcoords[b] - drawn.texcoords[a], s2 = drawn.texcoords[c] - drawn.texcoords[a];
                    const float uvArea = s1.x() * s2.y() - s2.x() * s1.y();
                    const float area = QVector3D::crossProduct(e1, e2).length();
                    if (area < 1e-6f || std::abs(uvArea) < 1e-7f)
                        continue;
                    // The triangle winds counter-clockwise from outside; so
                    // must its coordinates.
                    QVERIFY2(uvArea > 0, qPrintable(QString("%1 mirrored at triangle %2").arg(kinds[m]).arg(t / 3)));
                }
            }
        }
    }
}

void TextureTests::wrapsMeetAtTheirSeam() {
    // Around a sphere and a cylinder a whole number of tiles fit, so the
    // two sides of the seam differ by whole tiles.
    for (const char *kind : {"sphere", "cylinder"}) {
        const PolyMesh mesh = makePrimitive(kind);
        const QVector<QVector<QVector2D>> uvs = textureCoordinates(mesh, {kind, {1.3f, 1, 1.3f}, 0.37f, 0, true});
        // Every vertex's coordinates at its corners differ by whole tiles in U.
        QHash<int, QVector<float>> us;
        for (qsizetype f = 0; f < mesh.faces.size(); ++f)
            for (qsizetype c = 0; c < mesh.faces[f].size(); ++c)
                // A cylinder's caps are projected from above, and a
                // sphere's poles have no longitude.
                if (std::hypot(mesh.vertices[mesh.faces[f][c]].x(), mesh.vertices[mesh.faces[f][c]].z()) > 0.01f
                    && std::abs(faceNormal(mesh, int(f)).y()) < 0.7f)
                    us[mesh.faces[f][c]] << uvs[f][c].x();
        bool split = false;
        for (const QVector<float> &list : std::as_const(us)) {
            for (float u : list) {
                const float apart = u - list.first();
                QVERIFY(std::abs(apart - std::round(apart)) < 1e-3f);
                split = split || std::abs(apart) > 0.5f;
            }
        }
        QVERIFY(split);
    }
}

// A limb that its bones bend and a sheet whose shape swells, both smoothed after.
const char bending[] = R"([{"op": "add", "kind": "cylinder", "name": "Limb", "scale": [0.4, 2, 0.4], "position": [0, 1, 0],
        "texture": {"image": "builtin:brick", "size": 0.3}},
    {"op": "remesh", "object": "Limb", "size": 0.12},
    {"op": "skeleton", "bones": [{"name": "Upper", "head": [0, 0, 0], "tail": [0, 1, 0]}, {"name": "Lower", "parent": "Upper", "tail": [0, 2, 0]}]},
    {"op": "skin", "object": "Limb", "root": "Upper"},
    {"op": "modifier", "object": "Limb", "type": "subdivision", "levels": 2},
    {"op": "pose", "frame": 1, "bones": {"Lower": [0, 0, 0]}}, {"op": "pose", "frame": 11, "bones": {"Lower": [80, 0, 0]}},
    {"op": "add", "kind": "plane", "name": "Sheet", "position": [3, 1, 0], "rotation": [90, 0, 0], "texture": {"image": "builtin:brick", "size": 0.2}},
    {"op": "cloth", "object": "Sheet", "from": 1, "to": 11, "detail": 12, "pins": [[[2.5, 1.5, 0], [3.5, 1.5, 0]]], "wind": [0, 0, 6]}])";

void TextureTests::texturesStayWhereTheyAreOnWhatBends() {
    Backend backend;
    QJsonArray results;
    QString error;
    int failedAt = -1;
    QVERIFY2(applyOps(backend, QJsonDocument::fromJson(bending).array(), &results, &error, &failedAt), qPrintable(error));
    for (const char *name : {"Limb", "Sheet"}) {
        for (const bool fitted : {false, true}) {
            QVector<QVector<QVector2D>> before;
            QVector<QVector3D> points;
            int bent = 0;
            for (int frame = 1; frame <= 11; ++frame) {
                const QVector<SceneObject> shown = backend.shownAt(frame);
                const auto object = std::find_if(shown.cbegin(), shown.cend(), [&](const SceneObject &one) { return one.name == name; });
                QVERIFY(object != shown.cend());
                TextureMapping mapping = textureMapping(object->kind, object->scale, object->material.texture);
                if (fitted)
                    mapping.fit = TextureFit::Front;
                // What the window is given and what is traced alike.
                const PolyMesh mesh = drawnMesh(*object);
                QCOMPARE(mesh.vertices, evaluatedMesh(*object).vertices);
                const auto bodies = PathTrace::SceneCopy::of(shown, {}).bodies;
                QVERIFY(std::any_of(bodies.cbegin(), bodies.cend(), [&](const auto &body) { return body.mesh == mesh; }));
                const auto laid = textureCoordinates(mesh, mapping);
                if (frame > 1)
                    QCOMPARE(laid, before);
                bent += frame > 1 && mesh.vertices != points;
                before = laid, points = mesh.vertices;
            }
            QCOMPARE(bent, 10);
        }
    }
}

// A large mesh is followed and not made anew: it must come out just the same.
void TextureTests::theWindowFollowsATexturedBend() {
    Backend backend;
    QJsonArray results;
    QString error;
    int failedAt = -1;
    QVERIFY2(applyOps(backend, QJsonDocument::fromJson(bending).array(), &results, &error, &failedAt), qPrintable(error));
    MeshGeometry followed;
    const QVariantMap brick{{"size", 0.3}, {"rotation", 0}, {"upright", true}, {"proportion", 1}};
    const auto dress = [&](MeshGeometry &geometry, const PolyMesh &mesh) {
        geometry.setTexture(brick);
        geometry.setMesh(QVariant::fromValue(mesh));
    };
    for (int frame = 1; frame <= 11; frame += 2) {
        for (const SceneObject &object : backend.shownAt(frame)) {
            if (object.name != "Limb")
                continue;
            const PolyMesh mesh = drawnMesh(object);
            QVERIFY(mesh.faces.size() >= 1000);
            dress(followed, mesh);
            MeshGeometry whole;
            dress(whole, mesh);
            // Each triangle's corners: the place and the texture coordinate.
            const auto corners = [](const MeshGeometry &geometry) {
                QVector<float> all;
                const QByteArray vertices = geometry.vertexData(), indices = geometry.indexData();
                const auto *at = reinterpret_cast<const quint32 *>(indices.constData());
                for (qsizetype i = 0; i < indices.size() / 4; ++i) {
                    const auto *v = reinterpret_cast<const float *>(vertices.constData() + qsizetype(at[i]) * geometry.stride());
                    all << v[0] << v[1] << v[2] << v[6] << v[7];
                }
                return all;
            };
            const QVector<float> a = corners(followed), b = corners(whole);
            QVERIFY(!a.isEmpty());
            QCOMPARE(a.size(), b.size());
            float off = 0;
            for (qsizetype i = 0; i < a.size(); ++i)
                off = std::max(off, std::abs(a[i] - b[i]));
            QVERIFY2(off < 1e-5f, qPrintable(QString("%1 at %2").arg(off).arg(frame)));
        }
    }
}

void TextureTests::untexturedGeometryIsUnchanged() {
    // Without coordinates nothing is split and nothing is added.
    for (const QString &kind : meshKinds()) {
        const Mesh plain = triangulate(makePrimitive(kind));
        QVERIFY(plain.texcoords.isEmpty() && plain.tangents.isEmpty());
        QCOMPARE(plain.positions.size(), makeMesh(kind).positions.size());
    }
}

void TextureTests::coordinatesFarApartGiveNumbers() {
    // As files from elsewhere may have them: their area is too large to count.
    const PolyMesh mesh = makePrimitive("plane");
    const QVector<QVector2D> corners{{2e30f, 1e30f}, {1e30f, 2e30f}, {3e30f, 3e30f}, {0, 0}};
    QVector<QVector<QVector2D>> uvs;
    for (const auto &face : mesh.faces)
        uvs << corners.first(face.size());
    const Mesh drawn = triangulate(mesh, Shading::Auto, uvs);
    QVERIFY(!drawn.tangents.isEmpty());
    for (const QVector3D &v : drawn.tangents + drawn.binormals)
        QVERIFY(std::abs(v.length() - 1) < 1e-3f);
}

void TextureTests::builtinsTileAndHaveTheirMaps() {
    const QStringList names = builtinimages::names();
    QCOMPARE(names, (QStringList{"wood", "planks", "brick", "tile", "concrete", "fabric", "checker"}));
    for (const QString &name : names) {
        const QImage color = sceneimage::load("builtin:" + name);
        QVERIFY2(!color.isNull() && color.width() == color.height() && color.width() >= 256, qPrintable(name));
        QVERIFY(!builtinimages::summary(name).isEmpty());
        QVERIFY(builtinimages::naturalSize(name) > 0);
        // Seamless: the jump from the last column back to the first is no
        // bigger than between neighbours inside it.
        auto columnStep = [&](const QImage &image, int a, int b) {
            double sum = 0;
            for (int y = 0; y < image.height(); ++y) {
                const QColor p = image.pixelColor(a, y), q = image.pixelColor(b, y);
                sum += std::abs(p.redF() - q.redF()) + std::abs(p.greenF() - q.greenF()) + std::abs(p.blueF() - q.blueF());
            }
            return sum / image.height();
        };
        // Seamless: the step from the last column back to the first, and
        // from the last row to the first, is no bigger than the biggest
        // between neighbours inside it.
        double inside = 0;
        for (int x = 0; x + 1 < color.width(); ++x)
            inside = std::max(inside, columnStep(color, x, x + 1));
        const QImage turned = color.transformed(QTransform().rotate(90));
        double insideRows = 0;
        for (int x = 0; x + 1 < turned.width(); ++x)
            insideRows = std::max(insideRows, columnStep(turned, x, x + 1));
        QVERIFY2(columnStep(turned, turned.width() - 1, 0) <= insideRows * 1.05 + 0.01, qPrintable(name + " rows"));
        QVERIFY2(columnStep(color, color.width() - 1, 0) <= inside * 1.05 + 0.01,
                 qPrintable(QString("%1 has a seam: %2 against %3").arg(name).arg(columnStep(color, color.width() - 1, 0)).arg(inside)));
        if (builtinimages::hasNormal(name)) {
            const QImage normal = sceneimage::load("builtin:" + name + "/normal");
            QCOMPARE(normal.size(), color.size());
            // Mostly facing out.
            double blue = 0;
            for (int y = 0; y < normal.height(); y += 7)
                for (int x = 0; x < normal.width(); x += 7)
                    blue += normal.pixelColor(x, y).blueF();
            QVERIFY(blue / ((normal.height() / 7 + 1) * (normal.width() / 7 + 1)) > 0.85);
        }
        if (builtinimages::hasRoughness(name))
            QCOMPARE(sceneimage::load("builtin:" + name + "/roughness").size(), color.size());
    }
    QVERIFY(!builtinimages::hasNormal("checker"));
    QVERIFY(builtinimages::upright("brick") && !builtinimages::upright("wood"));
}

void TextureTests::builtinsAreCachedOnDisk() {
    QTemporaryDir folder;
    QVERIFY(folder.isValid());
    builtinimages::setCacheFolder(folder.path());
    const QImage drawn = builtinimages::make("fabric");
    const QImage drawnNormal = builtinimages::make("fabric", "normal");
    const QString file = folder.filePath("builtins-1/fabric.png");
    QVERIFY(QFileInfo::exists(file));
    QVERIFY(QFileInfo::exists(folder.filePath("builtins-1/fabric-normal.png")));
    QVERIFY(QFileInfo::exists(folder.filePath("builtins-1/fabric-roughness.png")));

    // Read back, the same pixels as drawn.
    builtinimages::setCacheFolder(folder.path());
    QCOMPARE(builtinimages::make("fabric").convertToFormat(QImage::Format_RGBA8888),
             drawn.convertToFormat(QImage::Format_RGBA8888));
    QCOMPARE(builtinimages::make("fabric", "normal").convertToFormat(QImage::Format_RGBA8888),
             drawnNormal.convertToFormat(QImage::Format_RGBA8888));

    // A cache file cut short is drawn again, and written whole.
    QFile cut(file);
    QVERIFY(cut.open(QIODevice::ReadWrite));
    QVERIFY(cut.resize(cut.size() / 3));
    cut.close();
    builtinimages::setCacheFolder(folder.path());
    QCOMPARE(builtinimages::make("fabric").convertToFormat(QImage::Format_RGBA8888),
             drawn.convertToFormat(QImage::Format_RGBA8888));
    QVERIFY(!QImage(file).isNull());

    builtinimages::setCacheFolder(cache.path());
}

void TextureTests::sceneImageTextureLoads() {
    QTemporaryDir dir;
    writeImage(dir.filePath("quarter.png"));
    SceneImageTexture texture;
    QSignalSpy status(&texture, &SceneImageTexture::statusChanged);
    texture.setSource(dir.filePath("quarter.png"));
    QVERIFY(texture.ok());
    QCOMPARE(texture.size(), QSize(8, 8));
    // Bottom row first: the red quarter at the image's top left is at the
    // data's end.
    const QByteArray data = texture.textureData();
    QCOMPARE(uchar(data[0]), uchar(255));
    QCOMPARE(uchar(data[1]), uchar(255));
    const qsizetype topLeft = (7 * 8) * 4;
    QCOMPARE(uchar(data[topLeft]), uchar(255));
    QCOMPARE(uchar(data[topLeft + 1]), uchar(0));
    // One that is read for its red alone is held as that alone.
    SceneImageTexture grey;
    PictureForm form;
    form.source = dir.filePath("quarter.png"), form.grey = true;
    grey.setForm(form);
    const QByteArray reds = grey.textureData();
    QCOMPARE(reds.size(), 64);
    for (int i = 0; i < 64; ++i)
        QCOMPARE(reds[i], data[4 * i]);
    texture.setSource(dir.filePath("nothing.png"));
    QVERIFY(!texture.ok());
    QCOMPARE(texture.status(), QString("missing"));
    QCOMPARE(status.size(), 2);
}

void TextureTests::editSetsAndRemovesTextures() {
    QTemporaryDir dir;
    writeImage(dir.filePath("oak.png"));
    const QString path = dir.filePath("table.omablend");
    {
        Backend backend;
        backend.setImageFolder(dir.path());
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Top', 'texture': {'image': 'oak.png', 'size': 0.5}},"
                               " {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'texture': {'image': 'builtin:planks'}},"
                               " {'op': 'add', 'kind': 'sun', 'name': 'Sun'}]"));
        QCOMPARE(backend.storedObjects()[0].material.texture.image, dir.filePath("oak.png"));
        QCOMPARE(backend.storedObjects()[0].material.texture.size, 0.5f);
        QCOMPARE(backend.storedObjects()[1].material.texture.image, QString("builtin:planks"));
        QVERIFY(backend.saveAs(path));
    }
    const QByteArray saved = read(path);
    QVERIFY(saved.contains("\"image\": \"oak.png\""));

    Backend backend;
    QVERIFY(backend.open(path));
    QString error;
    // A light has no surface.
    QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Sun', 'texture': {'image': 'builtin:wood'}}]", &error));
    QVERIFY2(error.contains("objects with a mesh"), qPrintable(error));
    QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Top', 'texture': null}]"));
    QVERIFY(!backend.storedObjects()[0].material.texture.isSet());
    QVERIFY(apply(backend, "[{'op': 'set', 'objects': ['Top', 'Floor'], 'texture': {'image': 'builtin:wood', 'rotation': 90}}]"));
    QCOMPARE(backend.storedObjects()[0].material.texture.rotation, 90.0f);
    QCOMPARE(backend.storedObjects()[1].material.texture.image, QString("builtin:wood"));
    // The reference lists the field and the builtins.
    QString none;
    const QString all = opsReference({"all"}, &none);
    QVERIFY(all.contains("texture"));
    for (const QString &name : builtinimages::names())
        QVERIFY(all.contains("builtin:" + name));
}

void TextureTests::describeAndCheckSayWhatEachHas() {
    QTemporaryDir dir;
    writeImage(dir.filePath("oak.png"));
    const QString path = dir.filePath("scene.omablend");
    QVERIFY(write(path, sceneWith({{"texture", QJsonObject{{"image", "oak.png"}, {"roughness", "gone.png"}, {"size", 0.4}}}})));
    Backend backend;
    QVERIFY(backend.open(path));
    const QJsonObject described = describeScene(backend.storedObjects(), backend.timing(), 1, path);
    const QJsonObject texture =
        described.value("objects").toArray()[0].toObject().value("material").toObject().value("texture").toObject();
    QCOMPARE(texture.value("image").toString(), QString("oak.png"));
    QCOMPARE(texture.value("roughness").toString(), QString("gone.png"));
    QVERIFY(texture.value("normal").isNull());
    QCOMPARE(texture.value("size").toDouble(), 0.4);
    QCOMPARE(texture.value("missing").toArray().size(), 1);
    bool warned = false;
    for (const QJsonValue &w : described.value("warnings").toArray())
        warned = warned || w.toObject().value("code").toString() == "missing-image";
    QVERIFY(warned);
    const QString text = describeText(described);
    QVERIFY2(text.contains("texture oak.png, tile 0.4 (roughness map); roughness missing: gone.png"), qPrintable(text));

    // An untextured object says null.
    SceneObject plain = meshObject("cube");
    QVERIFY(describeScene({plain}, Timing(), 1, "x").value("objects").toArray()[0].toObject()
                .value("material").toObject().value("texture").isNull());
}

void TextureTests::windowSetsTexturesUndoably() {
    QTemporaryDir dir;
    writeImage(dir.filePath("oak.png"));
    FakePicker picker;
    Backend backend(&picker);
    const int cube = backend.add("cube");
    const int sun = backend.add("sun");
    backend.select(cube);
    QVERIFY(backend.setTextureField({cube, sun}, "image", "builtin:brick"));
    QCOMPARE(backend.get(cube).value("texture").toMap().value("builtin").toString(), QString("brick"));
    QVERIFY(backend.get(sun).value("texture").isNull());
    QVERIFY(backend.setTextureField({cube}, "size", 0.3));
    QVERIFY(backend.setTextureField({cube}, "rotation", 45));
    QCOMPARE(backend.storedObjects()[0].material.texture.size, 0.3f);
    // The model role carries what is drawn: the builtin's own maps.
    const QVariantMap drawn = backend.data(backend.index(0), Backend::TextureRole).toMap();
    QCOMPARE(drawn.value("normal").toString(), QString("builtin:brick/normal"));
    QCOMPARE(drawn.value("upright").toBool(), true);

    // Through the dialog, for the selected meshes.
    QSignalSpy finished(&backend, &Backend::finished);
    backend.chooseTextureImage("image");
    QCOMPARE(picker.asked, QStringList{"image"});
    picker.choose(dir.filePath("oak.png"));
    QCOMPARE(finished.size(), 1);
    QCOMPARE(finished[0][0].toString(), QString("texture"));
    QVERIFY(finished[0][1].toBool());
    QCOMPARE(backend.storedObjects()[0].material.texture.image, dir.filePath("oak.png"));
    // The size and turn chosen before stay.
    QCOMPARE(backend.storedObjects()[0].material.texture.rotation, 45.0f);

    // Each change one step; removing it, one more.
    QVERIFY(backend.setTextureField({cube}, "image", ""));
    QVERIFY(!backend.storedObjects()[0].material.texture.isSet());
    backend.undo();
    QCOMPARE(backend.storedObjects()[0].material.texture.image, dir.filePath("oak.png"));
    backend.undo();
    QCOMPARE(backend.storedObjects()[0].material.texture.image, QString("builtin:brick"));
    backend.undo();
    backend.undo();
    backend.undo();
    QVERIFY(!backend.storedObjects()[0].material.texture.isSet());
}

void TextureTests::gltfCarriesCoordinatesAndImages() {
    QTemporaryDir dir;
    writeImage(dir.filePath("oak.png"));
    SceneObject top = meshObject("cube", {2, 0.1f, 1});
    top.color = Qt::white;
    top.material.texture.image = dir.filePath("oak.png");
    top.material.texture.size = 0.5f;
    SceneObject floor = meshObject("plane", {6, 1, 6});
    floor.id = 2;
    floor.material.texture.image = "builtin:tile";
    SceneObject plain = meshObject("sphere");
    plain.id = 3;
    QByteArray bin;
    const QJsonObject json = glbJson(glbBytes({top, floor, plain}), &bin);

    // Two images of the file and the tile, the tile's normal and repacked
    // roughness: four, each embedded, each a PNG.
    const QJsonArray images = json.value("images").toArray();
    QCOMPARE(images.size(), 4);
    const QJsonArray views = json.value("bufferViews").toArray();
    for (const QJsonValue &image : images) {
        const QJsonObject view = views[image.toObject().value("bufferView").toInt()].toObject();
        QVERIFY(!view.contains("target"));
        QVERIFY(bin.mid(view.value("byteOffset").toInt(), 4) == QByteArray("\x89PNG", 4));
    }
    QCOMPARE(json.value("textures").toArray().size(), 4);
    QCOMPARE(json.value("samplers").toArray().size(), 1);
    // Every accessor's data starts on four bytes, as glTF asks.
    for (const QJsonValue &accessor : json.value("accessors").toArray())
        QCOMPARE(views[accessor.toObject().value("bufferView").toInt()].toObject().value("byteOffset").toInt() % 4, 0);

    const QJsonArray meshes = json.value("meshes").toArray();
    const QJsonArray materials = json.value("materials").toArray();
    const QJsonArray accessors = json.value("accessors").toArray();
    auto primitive = [&](int mesh) { return meshes[mesh].toObject().value("primitives").toArray()[0].toObject(); };
    QVERIFY(!primitive(2).value("attributes").toObject().contains("TEXCOORD_0"));
    const QJsonObject floorMaterial = materials[primitive(1).value("material").toInt()].toObject();
    QVERIFY(floorMaterial.value("pbrMetallicRoughness").toObject().contains("baseColorTexture"));
    QVERIFY(floorMaterial.value("pbrMetallicRoughness").toObject().contains("metallicRoughnessTexture"));
    QVERIFY(floorMaterial.contains("normalTexture"));
    QVERIFY(!materials[primitive(2).value("material").toInt()].toObject().value("pbrMetallicRoughness").toObject()
                 .contains("baseColorTexture"));

    // The coordinates are the window's, V turned to run down the image.
    const Mesh drawn = triangulateTextured(top.mesh, Shading::Auto, textureMapping("cube", top.scale, top.material.texture));
    const QJsonObject uvAccessor = accessors[primitive(0).value("attributes").toObject().value("TEXCOORD_0").toInt()].toObject();
    QCOMPARE(uvAccessor.value("type").toString(), QString("VEC2"));
    QCOMPARE(uvAccessor.value("count").toInt(), int(drawn.positions.size()));
    const int offset = views[uvAccessor.value("bufferView").toInt()].toObject().value("byteOffset").toInt();
    QVERIFY(bin.size() >= offset + drawn.texcoords.size() * 8);
    const char *uv = bin.constData() + offset;
    for (qsizetype i = 0; i < drawn.texcoords.size(); ++i) {
        float u, v;
        memcpy(&u, uv + i * 8, 4);
        memcpy(&v, uv + i * 8 + 4, 4);
        QCOMPARE(u, drawn.texcoords[i].x());
        QCOMPARE(v, 1 - drawn.texcoords[i].y());
    }

    // A roughness map is repacked: roughness in green, metalness in blue
    // at full.
    const QImage rough = QImage::fromData(gltfRoughnessImage("builtin:tile/roughness"));
    const QImage grey = sceneimage::load("builtin:tile/roughness");
    QCOMPARE(qGreen(rough.pixel(5, 5)), qRed(grey.pixel(5, 5)));
    QCOMPARE(qBlue(rough.pixel(5, 5)), 255);

    // A missing image is left out, as the window draws without it.
    top.material.texture.image = dir.filePath("gone.png");
    const QJsonObject without = glbJson(glbBytes({top}));
    QVERIFY(!without.contains("images"));
    QVERIFY(!without.value("meshes").toArray()[0].toObject().value("primitives").toArray()[0].toObject()
                 .value("attributes").toObject().contains("TEXCOORD_0"));
}

void TextureTests::objCopiesImagesBesideIt() {
    QTemporaryDir dir;
    QVERIFY(QDir(dir.path()).mkpath("photos"));
    QVERIFY(QDir(dir.path()).mkpath("out"));
    writeImage(dir.filePath("photos/oak.png"), Qt::red);
    // Something else already named oak.png where the export goes.
    writeImage(dir.filePath("out/oak.png"), Qt::blue);
    const QByteArray unrelated = read(dir.filePath("out/oak.png"));
    SceneObject top = meshObject("cube", {2, 0.1f, 1});
    top.material.texture.image = dir.filePath("photos/oak.png");
    SceneObject floor = meshObject("plane", {4, 1, 4});
    floor.id = 2;
    floor.name = "Floor";
    floor.material.texture.image = "builtin:planks";
    SceneObject plain = meshObject("sphere");
    plain.id = 3;
    plain.name = "Ball";
    QString detail;
    QVERIFY2(writeObj({top, floor, plain}, dir.filePath("out/scene.obj"), &detail), qPrintable(detail));
    QCOMPARE(read(dir.filePath("out/oak.png")), unrelated);
    QCOMPARE(read(dir.filePath("out/oak-2.png")), read(dir.filePath("photos/oak.png")));
    QVERIFY(QFileInfo::exists(dir.filePath("out/builtin-planks.png")));
    QVERIFY(QFileInfo::exists(dir.filePath("out/builtin-planks-normal.png")));
    const QString mtl = read(dir.filePath("out/scene.mtl"));
    QVERIFY(mtl.contains("map_Kd oak-2.png"));
    QVERIFY(mtl.contains("map_Kd builtin-planks.png"));
    QVERIFY(mtl.contains("map_Bump builtin-planks-normal.png"));
    QVERIFY(mtl.contains("map_Pr builtin-planks-roughness.png"));
    const QString obj = read(dir.filePath("out/scene.obj"));
    QVERIFY(obj.contains("\nvt "));
    // The textured faces name their coordinates, the plain ones don't.
    const QStringList groups = obj.split("\no ");
    QVERIFY(QRegularExpression("\nf \\d+/\\d+/\\d+ ").match(groups[1]).hasMatch());
    QVERIFY(QRegularExpression("\nf \\d+//\\d+ ").match(groups[3]).hasMatch());
    // Every vt index named exists.
    const int vts = int(obj.count("\nvt "));
    const QRegularExpression corner("(\\d+)/(\\d+)/(\\d+)");
    for (auto it = corner.globalMatch(obj); it.hasNext();)
        QVERIFY(it.next().captured(2).toInt() <= vts);

    // Exported again, the same files are used, not copied a third time.
    QVERIFY(writeObj({top, floor, plain}, dir.filePath("out/scene.obj"), &detail));
    QVERIFY(!QFileInfo::exists(dir.filePath("out/oak-3.png")));
    // An image already where the export goes is named as it is.
    top.material.texture.image = dir.filePath("out/oak.png");
    QVERIFY(writeObj({top}, dir.filePath("out/again.obj"), &detail));
    QVERIFY(read(dir.filePath("out/again.mtl")).contains("map_Kd oak.png"));
}

void TextureTests::stlIsUnchanged() {
    SceneObject cube = meshObject("cube", {2, 1, 1});
    const QByteArray plain = stlBytes({cube});
    cube.material.texture.image = "builtin:wood";
    QCOMPARE(stlBytes({cube}), plain);
}

QTEST_MAIN(TextureTests)
#include "texture_tests.moc"
