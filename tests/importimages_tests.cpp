// The images an imported glTF brings: found wherever the file keeps them,
// turned into the texture an object has, held until the scene is saved and put
// beside it then; and images that are broken, missing or somewhere they may
// not be, which are left out with nothing else lost. Every file is made here.

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>

#include "attributes.h"
#include "backend.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "heldimages.h"
#include "importimages.h"
#include "recovery.h"
#include "sceneimage.h"
#include "sceneops.h"
#include "texcoords.h"
#include "variants.h"

namespace {
QByteArray encoded(const QImage &image, const char *format = "PNG") {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, format, 100);
    return bytes;
}

// Four squares, red, green, blue and white from the top left, so that one
// turned or mirrored isn't the same.
QImage quarters(int side = 8) {
    QImage image(side, side, QImage::Format_RGB888);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            image.setPixelColor(x, y, y < side / 2 ? (x < side / 2 ? Qt::red : Qt::green) : (x < side / 2 ? Qt::blue : Qt::white));
    return image;
}

QImage filled(const QColor &color, int side = 8) {
    QImage image(side, side, QImage::Format_RGB888);
    image.fill(color);
    return image;
}

// The left half one colour and the right half another.
QImage halves(const QColor &left, const QColor &right) {
    QImage image = filled(left);
    for (int y = 0; y < image.height(); ++y)
        for (int x = image.width() / 2; x < image.width(); ++x)
            image.setPixelColor(x, y, right);
    return image;
}

QByteArray floats(const QVector<float> &numbers) {
    QByteArray out;
    for (float number : numbers) {
        const float little = qToLittleEndian(number);
        out.append(reinterpret_cast<const char *>(&little), 4);
    }
    return out;
}

QByteArray word(quint32 value) {
    const quint32 little = qToLittleEndian(value);
    return QByteArray(reinterpret_cast<const char *>(&little), 4);
}

// One triangle with a material, and whatever images the material names.
struct Model {
    QByteArray bin;
    QJsonArray views, accessors, images, textures, samplers;
    QJsonObject material, attributes;

    Model() {
        attributes.insert("POSITION", numbers({0, 0, 0, 1, 0, 0, 0, 1, 0}, 3));
        attributes.insert("TEXCOORD_0", numbers({0, 0, 1, 0, 0.25f, 0.75f}, 2));
    }
    int view(const QByteArray &bytes) {
        while (bin.size() % 4)
            bin += '\0';
        views << QJsonObject{{"buffer", 0}, {"byteOffset", int(bin.size())}, {"byteLength", int(bytes.size())}};
        bin += bytes;
        return int(views.size() - 1);
    }
    int numbers(const QVector<float> &values, int parts) {
        accessors << QJsonObject{{"bufferView", view(floats(values))}, {"componentType", 5126},
                                 {"count", int(values.size() / parts)}, {"type", parts == 3 ? "VEC3" : "VEC2"}};
        return int(accessors.size() - 1);
    }
    // A texture of an image given as its entry in the file; its number.
    int texture(const QJsonObject &image, int sampler = -1) {
        images << image;
        QJsonObject entry{{"source", int(images.size() - 1)}};
        if (sampler >= 0)
            entry.insert("sampler", sampler);
        textures << entry;
        return int(textures.size() - 1);
    }
    int embedded(const QByteArray &bytes, const QString &name = {}) {
        QJsonObject image{{"bufferView", view(bytes)}, {"mimeType", "image/png"}};
        if (!name.isEmpty())
            image.insert("name", name);
        return texture(image);
    }
    void put(const char *key, int texture, const QJsonObject &more = {}) {
        QJsonObject info = more;
        info.insert("index", texture);
        if (qstrcmp(key, "normalTexture") == 0) {
            material.insert(key, info);
            return;
        }
        set(key, info);
    }
    void set(const char *key, const QJsonValue &value) {
        QJsonObject pbr = material.value("pbrMetallicRoughness").toObject();
        pbr.insert(key, value);
        material.insert("pbrMetallicRoughness", pbr);
    }
    QJsonObject root() const {
        return {{"asset", QJsonObject{{"version", "2.0"}}}, {"accessors", accessors}, {"bufferViews", views},
                {"images", images}, {"textures", textures}, {"samplers", samplers}, {"materials", QJsonArray{material}},
                {"buffers", QJsonArray{QJsonObject{{"byteLength", int(bin.size())}}}},
                {"meshes", QJsonArray{QJsonObject{{"primitives", QJsonArray{QJsonObject{{"attributes", attributes}, {"material", 0}}}}}}},
                {"nodes", QJsonArray{QJsonObject{{"mesh", 0}, {"name", "Tile"}}}},
                {"scenes", QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}}}};
    }
    QByteArray glb() const {
        QByteArray json = QJsonDocument(root()).toJson(QJsonDocument::Compact), data = bin;
        while (json.size() % 4)
            json += ' ';
        while (data.size() % 4)
            data += '\0';
        return "glTF" + word(2) + word(quint32(28 + json.size() + data.size())) + word(quint32(json.size())) + "JSON" + json
            + word(quint32(data.size())) + QByteArray("BIN\0", 4) + data;
    }
};

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool write(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

// The bytes an object's texture names by its mark.
QByteArray marked(const ObjImport &model, const QString &mark) {
    return mark.startsWith(":import/") ? model.images.value(mark.mid(8).toInt()).bytes : QByteArray();
}

QImage pixelsOf(const ObjImport &model, const QString &mark) {
    return QImage::fromData(marked(model, mark)).convertToFormat(QImage::Format_RGB888);
}

QStringList filesUnder(const QString &folder) {
    QStringList files;
    QDirIterator each(folder, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
    while (each.hasNext())
        files << QDir(folder).relativeFilePath(each.next());
    files.sort();
    return files;
}

bool apply(Backend &backend, const QJsonArray &ops, QJsonArray *results = nullptr, QString *error = nullptr) {
    QJsonArray ignored;
    QString why;
    int failedAt = -1;
    return applyOps(backend, ops, results ? results : &ignored, error ? error : &why, &failedAt);
}
} // namespace

class ImportImagesTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    int m_files = 0;

    QString path(const QString &name) const { return m_dir.filePath(name); }
    // A folder of its own for a test.
    QString fresh() {
        const QString folder = path(QString("test-%1").arg(++m_files));
        QDir().mkpath(folder);
        return folder;
    }
    ObjImport import(const Model &model, QStringList *leftOut = nullptr) {
        const QString file = fresh() + "/model.glb";
        write(file, model.glb());
        ObjImport result;
        readGltf(file, &result, nullptr, leftOut);
        return result;
    }
    // A model with one image, in a file of its own.
    QString modelWithImage(const QString &name = "oak", const QImage &image = quarters()) {
        Model model;
        model.put("baseColorTexture", model.embedded(encoded(image), name));
        const QString file = fresh() + "/model.glb";
        write(file, model.glb());
        return file;
    }

private slots:
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        // Nothing here may reach the person's own.
        qputenv("XDG_STATE_HOME", path("state").toUtf8());
    }

    void imagesAreFoundWhereverTheyAre_data() {
        QTest::addColumn<QString>("where");
        QTest::newRow("in the .glb") << "view";
        QTest::newRow("in a data URI") << "data";
        QTest::newRow("in a file beside it") << "file";
        QTest::newRow("in a file with a space, in a folder below") << "below";
    }
    void imagesAreFoundWhereverTheyAre() {
        QFETCH(QString, where);
        const QByteArray png = encoded(quarters());
        const QString folder = fresh();
        Model model;
        int texture = 0;
        if (where == "view") {
            texture = model.embedded(png, "Oak Boards");
        } else if (where == "data") {
            texture = model.texture({{"uri", "data:image/png;base64," + QString::fromLatin1(png.toBase64())}, {"name", "Oak Boards"}});
        } else {
            const QString name = where == "file" ? "Oak-Boards.png" : "maps/Oak Boards.png";
            QVERIFY(write(folder + "/" + name, png));
            texture = model.texture({{"uri", QString(name).replace(' ', "%20")}});
        }
        model.put("baseColorTexture", texture);
        QVERIFY(write(folder + "/model.glb", model.glb()));
        ObjImport result;
        QStringList leftOut;
        QVERIFY(readGltf(folder + "/model.glb", &result, nullptr, &leftOut));
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(result.images.size(), 1);
        QCOMPARE(result.images[0].name, QString("Oak-Boards.png"));
        const SceneObject &object = result.objects[0];
        QCOMPARE(marked(result, object.material.texture.image), png);
        QVERIFY(object.material.texture.normal.isEmpty() && object.material.texture.roughness.isEmpty());
        QCOMPARE(object.color, QColor(Qt::white));
        // The mesh's own coordinates, with V up the image.
        const Attribute *uv = ownTextureCoordinates(object.mesh);
        QVERIFY(uv);
        QCOMPARE(uv->values, (QVector<float>{0, 1, 1, 1, 0.25f, 0.25f}));
    }

    void aMarkIsNoPathASceneTakes() { QVERIFY(!sceneimage::refusal(":import/0").isEmpty()); }

    // One image for both, as glTF has it, parted into what is held here.
    void roughnessComesFromTheGreen() {
        Model model;
        model.put("metallicRoughnessTexture", model.embedded(encoded(halves(QColor(9, 40, 0), QColor(200, 220, 0))), "wear"));
        QStringList leftOut;
        const ObjImport result = import(model, &leftOut);
        QCOMPARE(leftOut, QStringList());
        const SurfaceMaterial &material = result.objects[0].material;
        QCOMPARE(material.metallic, 0.0f);
        QCOMPARE(material.roughness, 1.0f);
        const QImage grey = pixelsOf(result, material.texture.roughness);
        QCOMPARE(grey.pixelColor(0, 0), QColor(40, 40, 40));
        QCOMPARE(grey.pixelColor(7, 7), QColor(220, 220, 220));
        // It has no colour image, and a texture always has one: a white one.
        const QImage white = pixelsOf(result, material.texture.image);
        QCOMPARE(white.pixelColor(0, 0), QColor(Qt::white));
        QCOMPARE(result.images.size(), 2);
    }

    void aMapThatIsTheSameAllOverIsANumber() {
        Model model;
        model.put("metallicRoughnessTexture", model.embedded(encoded(filled(QColor(0, 51, 255)))));
        model.set("roughnessFactor", 0.5);
        QStringList leftOut;
        const ObjImport result = import(model, &leftOut);
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(result.objects[0].material.metallic, 1.0f);
        QCOMPARE(result.objects[0].material.roughness, 0.1f);
        QVERIFY(!result.objects[0].material.texture.isSet());
        QVERIFY(result.images.isEmpty());
    }

    void metalIsWhatMostOfTheImageIs() {
        QImage image = filled(QColor(0, 100, 255));
        for (int x = 0; x < 8; ++x)
            image.setPixelColor(x, 0, QColor(0, 100, 0));
        Model model;
        model.put("metallicRoughnessTexture", model.embedded(encoded(image)));
        QStringList leftOut;
        const ObjImport result = import(model, &leftOut);
        QCOMPARE(result.objects[0].material.metallic, 1.0f);
        QCOMPARE(leftOut.size(), 1);
        QVERIFY(leftOut[0].contains("metal"));
        // With a factor of none it says nothing, and nothing is lost.
        model.set("metallicFactor", 0);
        QCOMPARE(import(model, &leftOut).objects[0].material.metallic, 0.0f);
        QCOMPARE(leftOut, QStringList());
    }

    void normalMapsKeepTheirStrength() {
        const QColor leaning(192, 128, 238);
        Model model;
        const int texture = model.embedded(encoded(filled(leaning)), "bumps");
        model.put("normalTexture", texture);
        ObjImport result = import(model);
        QCOMPARE(pixelsOf(result, result.objects[0].material.texture.normal).pixelColor(3, 3), leaning);
        // Half as strong leans about half as much.
        model.put("normalTexture", texture, {{"scale", 0.5}});
        result = import(model);
        const QColor half = pixelsOf(result, result.objects[0].material.texture.normal).pixelColor(3, 3);
        QVERIFY2(half.red() > 155 && half.red() < 165, qPrintable(half.name()));
        QVERIFY(std::abs(half.green() - 128) <= 1 && half.blue() > leaning.blue());
        model.put("normalTexture", texture, {{"scale", 0}});
        result = import(model);
        QCOMPARE(pixelsOf(result, result.objects[0].material.texture.normal).pixelColor(3, 3), QColor(128, 128, 255));
    }

    void textureTransforms() {
        Model model;
        // The lower left quarter of the image, turned: the extension's own
        // example. V runs down there.
        model.put("baseColorTexture", model.embedded(encoded(quarters())),
                  {{"extensions", QJsonObject{{"KHR_texture_transform", QJsonObject{{"offset", QJsonArray{0, 1}},
                                                                                    {"rotation", M_PI / 2},
                                                                                    {"scale", QJsonArray{0.5, 0.5}}}}}}});
        QStringList leftOut;
        const ObjImport result = import(model, &leftOut);
        QCOMPARE(leftOut, QStringList());
        const Attribute *uv = ownTextureCoordinates(result.objects[0].mesh);
        QVERIFY(uv);
        // (0,0), (1,0) and (0.25,0.75) become (0,1), (0,0.5) and
        // (0.375,0.875), and then V is turned to run up.
        const QVector<float> wanted{0, 0, 0, 0.5f, 0.375f, 0.125f};
        for (int i = 0; i < wanted.size(); ++i)
            QVERIFY2(std::abs(uv->values[i] - wanted[i]) < 1e-6f, qPrintable(QString("%1: %2").arg(i).arg(uv->values[i])));
    }

    void theSecondSetOfCoordinates() {
        Model model;
        model.attributes.insert("TEXCOORD_1", model.numbers({0.5f, 0.5f, 1, 0.5f, 0.5f, 1}, 2));
        const int first = model.embedded(encoded(quarters())), second = model.embedded(encoded(filled(QColor(128, 128, 255))));
        model.put("baseColorTexture", first, {{"texCoord", 1}});
        model.put("normalTexture", second, {{"texCoord", 1}});
        QStringList leftOut;
        ObjImport result = import(model, &leftOut);
        QCOMPARE(leftOut, QStringList());
        QCOMPARE(ownTextureCoordinates(result.objects[0].mesh)->values, (QVector<float>{0.5f, 0.5f, 1, 0.5f, 0.5f, 0}));
        QVERIFY(!result.objects[0].material.texture.normal.isEmpty());
        // One mesh has one set here, and the colour image's goes first.
        model.put("normalTexture", second);
        result = import(model, &leftOut);
        QVERIFY(result.objects[0].material.texture.normal.isEmpty());
        QCOMPARE(leftOut.size(), 1);
        QVERIFY(leftOut[0].contains("laid differently"));
    }

    void aMeshWithoutCoordinatesTakesNoImage() {
        Model model;
        model.attributes.remove("TEXCOORD_0");
        model.put("baseColorTexture", model.embedded(encoded(quarters())));
        QStringList leftOut;
        const ObjImport result = import(model, &leftOut);
        QVERIFY(!result.objects[0].material.texture.isSet());
        QCOMPARE(leftOut.size(), 1);
        QVERIFY(leftOut[0].contains("without texture coordinates"));
    }

    void whatAnImageLosesIsSaid() {
        QImage leaf(8, 8, QImage::Format_ARGB32);
        leaf.fill(Qt::transparent);
        leaf.setPixelColor(4, 4, Qt::green);
        Model model;
        model.samplers = {QJsonObject{{"wrapS", 33071}, {"wrapT", 10497}}};
        model.put("baseColorTexture", model.embedded(encoded(leaf)));
        // A glow by the colour's own image is kept, by another is not.
        model.material.insert("emissiveTexture", QJsonObject{{"index", model.embedded(encoded(quarters()))}});
        model.material.insert("extensions",
                              QJsonObject{{"KHR_materials_clearcoat", QJsonObject{{"clearcoatTexture", QJsonObject{{"index", 0}}}}}});
        QStringList leftOut;
        QVERIFY(import(model, &leftOut).ok());
        QCOMPARE(leftOut.size(), 1);
        QVERIFY2(leftOut[0].contains("emissive, clearcoat"), qPrintable(leftOut[0]));
        // Its clear pixels matter only where the material heeds them.
        model.material.insert("alphaMode", "MASK");
        QVERIFY(import(model, &leftOut).ok());
        QCOMPARE(leftOut.size(), 2);
        QVERIFY(leftOut[1].contains("See-through"));
        // One held at its edge, on a mesh that reaches past it.
        model.material = {};
        model.textures[0] = QJsonObject{{"source", 0}, {"sampler", 0}};
        model.attributes.insert("TEXCOORD_0", model.numbers({0, 0, 2, 0, 0, 1}, 2));
        model.put("baseColorTexture", 0);
        QVERIFY(import(model, &leftOut).ok());
        QCOMPARE(leftOut.size(), 1);
        QVERIFY(leftOut[0].contains("repeat"));
    }

    void brokenImagesAreLeftOutAlone_data() {
        QTest::addColumn<QJsonObject>("image");
        QTest::addColumn<QString>("why");
        const auto data = [](const QByteArray &bytes) {
            return QJsonObject{{"uri", "data:image/png;base64," + QString::fromLatin1(bytes.toBase64())}};
        };
        QTest::newRow("a web address") << QJsonObject{{"uri", "https://example.com/oak.png"}} << "URL";
        QTest::newRow("a file address") << QJsonObject{{"uri", "file:///etc/hostname"}} << "URL";
        QTest::newRow("a web address in disguise") << QJsonObject{{"uri", "https%3A//example.com/oak.png"}} << "URL";
        QTest::newRow("another machine's share") << QJsonObject{{"uri", "//host/oak.png"}} << "URL";
        QTest::newRow("an absolute path") << QJsonObject{{"uri", "/etc/hostname"}} << "folder";
        QTest::newRow("a path out of the folder") << QJsonObject{{"uri", "maps/../../secret.png"}} << "folder";
        QTest::newRow("the same, encoded") << QJsonObject{{"uri", "%2E%2E/secret.png"}} << "folder";
        QTest::newRow("a missing file") << QJsonObject{{"uri", "gone.png"}} << "missing";
        QTest::newRow("a folder") << QJsonObject{{"uri", "maps"}} << "missing";
        QTest::newRow("nothing at all") << QJsonObject() << "isn't in the file";
        QTest::newRow("a view it doesn't have") << QJsonObject{{"bufferView", 99}} << "isn't in the file";
        QTest::newRow("a view that isn't a number") << QJsonObject{{"bufferView", "0"}} << "isn't in the file";
        QTest::newRow("a view past the end") << QJsonObject{{"bufferView", 2}} << "isn't in the file";
        QTest::newRow("bad base64") << QJsonObject{{"uri", "data:image/png;base64,@@@"}} << "can't be read";
        QTest::newRow("a data URI with no data") << QJsonObject{{"uri", "data:image/png"}} << "can't be read";
        QTest::newRow("text") << data("hello, this is no image") << "isn't a PNG";
        QTest::newRow("an SVG, which could name other files") << data("<svg xmlns='http://www.w3.org/2000/svg'/>") << "isn't a PNG";
        QTest::newRow("a PNG with nothing after its name") << data("\x89PNG\r\n\x1a\n") << "can't be read";
        // A header that promises 100,000 by 100,000 pixels.
        QByteArray huge = encoded(quarters());
        huge.replace(16, 8, QByteArray::fromHex("000186a0000186a0"));
        const quint32 crc = [&] {
            quint32 sum = 0xffffffff;
            for (char c : huge.mid(12, 17)) {
                sum ^= quint8(c);
                for (int bit = 0; bit < 8; ++bit)
                    sum = sum & 1 ? sum >> 1 ^ 0xedb88320 : sum >> 1;
            }
            return qToBigEndian(~sum);
        }();
        huge.replace(29, 4, QByteArray(reinterpret_cast<const char *>(&crc), 4));
        QTest::newRow("a PNG that would fill the memory") << data(huge) << "larger than 16384";
    }
    void brokenImagesAreLeftOutAlone() {
        QFETCH(QJsonObject, image);
        QFETCH(QString, why);
        const QString folder = fresh();
        QVERIFY(QDir().mkpath(folder + "/in/maps"));
        QVERIFY(write(folder + "/secret.png", encoded(quarters())));
        Model model;
        model.views << QJsonObject{{"buffer", 0}, {"byteOffset", 8}, {"byteLength", 1000000}};
        const int bad = model.texture(image), good = model.embedded(encoded(filled(QColor(128, 128, 255))), "bumps");
        model.put("baseColorTexture", bad);
        model.put("metallicRoughnessTexture", bad);
        model.put("normalTexture", good);
        QVERIFY(write(folder + "/in/model.glb", model.glb()));
        ObjImport result;
        QStringList leftOut;
        QVERIFY2(readGltf(folder + "/in/model.glb", &result, nullptr, &leftOut), qPrintable(result.error.args.join(": ")));
        QCOMPARE(result.objects.size(), 1);
        // The normal map and the white that stands in for the colour.
        QCOMPARE(result.images.size(), 2);
        QVERIFY(!result.objects[0].material.texture.normal.isEmpty());
        // A roughness nobody could read is the plain one, not chrome.
        QCOMPARE(result.objects[0].material.metallic, 0.0f);
        QCOMPARE(result.objects[0].material.roughness, SurfaceMaterial::defaultRoughness);
        QCOMPARE(leftOut.size(), 1);
        QVERIFY2(leftOut[0].startsWith("Textures") && leftOut[0].contains(why), qPrintable(leftOut[0]));
    }

    void texturesThatNameNothing() {
        for (const QJsonValue &index : {QJsonValue(7), QJsonValue(-1), QJsonValue(0.5), QJsonValue("0"), QJsonValue()}) {
            Model model;
            model.embedded(encoded(quarters()));
            model.set("baseColorTexture", QJsonObject{{"index", index}});
            QStringList leftOut;
            const ObjImport result = import(model, &leftOut);
            QVERIFY(result.ok());
            QVERIFY(result.images.isEmpty());
            QCOMPARE(leftOut.size(), 1);
        }
        // KTX2 has no plain image beside it.
        Model model;
        model.textures << QJsonObject{{"extensions", QJsonObject{{"KHR_texture_basisu", QJsonObject{{"source", 0}}}}}};
        model.put("baseColorTexture", 0);
        QStringList leftOut;
        QVERIFY(import(model, &leftOut).ok());
        QVERIFY2(leftOut.value(0).contains("KTX2"), qPrintable(leftOut.value(0)));
    }

    // A small file can name one piece of itself any number of times.
    void theSameBytesAreOneImage() {
        const QByteArray png = encoded(quarters());
        ImageStore store;
        QString why;
        const QString mark = store.add("a.png", png, &why);
        QCOMPARE(store.add("b.png", png, &why), mark);
        QCOMPARE(store.images.size(), 1);
        QVERIFY(store.add("c.png", encoded(filled(Qt::red)), &why) != mark);
    }

    void webpBecomesPng() {
        const QByteArray webp = encoded(quarters(), "WEBP");
        if (webp.isEmpty())
            QSKIP("This Qt has no WebP.");
        Model model;
        model.images << QJsonObject{{"bufferView", model.view(webp)}, {"mimeType", "image/webp"}, {"name", "oak.webp"}};
        model.textures << QJsonObject{{"extensions", QJsonObject{{"EXT_texture_webp", QJsonObject{{"source", 0}}}}}};
        model.put("baseColorTexture", 0);
        const ObjImport result = import(model);
        QCOMPARE(result.images.size(), 1);
        QCOMPARE(result.images[0].name, QString("oak.png"));
        QCOMPARE(imageSuffix(result.images[0].bytes), QString("png"));
    }

    void namesAreSafeToWrite_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("written");
        QTest::newRow("plain") << "oak.png" << "oak.png";
        QTest::newRow("no ending") << "oak" << "oak.png";
        QTest::newRow("another ending") << "oak.JPEG" << "oak.png";
        QTest::newRow("a path") << "../../.config/autostart/oak.png" << "oak.png";
        QTest::newRow("a Windows path") << "C:\\models\\oak v2.png" << "oak-v2.png";
        QTest::newRow("hidden") << ".bashrc" << "bashrc.png";
        QTest::newRow("only dots") << ".." << "image.png";
        QTest::newRow("nothing") << "" << "image.png";
        QTest::newRow("shell") << "a;rm $(b)\n`c`" << "a-rm-b-c.png";
        QTest::newRow("letters of any language") << "træ.png" << "træ.png";
        QTest::newRow("very long") << QString(500, 'x') << QString(60, 'x') + ".png";
    }
    void namesAreSafeToWrite() {
        QFETCH(QString, name);
        QFETCH(QString, written);
        ImageStore store;
        QString why;
        QVERIFY(!store.add(name, encoded(quarters()), &why).isEmpty());
        QCOMPARE(store.images[0].name, written);
    }

    // Out through this app's own .glb and in again: the same pixels, the same
    // names, laid the same way.
    void thereAndBack() {
        const QString folder = fresh();
        const QByteArray png = encoded(quarters());
        QVERIFY(write(folder + "/oak.png", png));
        QVERIFY(write(folder + "/bumps.png", encoded(filled(QColor(140, 128, 254)))));
        QVERIFY(write(folder + "/wear.png", encoded(halves(QColor(60, 60, 60), QColor(180, 180, 180)))));
        Backend backend;
        backend.setImageFolder(folder);
        QVERIFY(apply(backend, {QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", "Box"}, {"color", "#ff8000"}, {"roughness", 0.5},
                                            {"texture", QJsonObject{{"image", "oak.png"}, {"normal", "bumps.png"},
                                                                    {"roughness", "wear.png"}, {"size", 0.5}, {"rotation", 30}}}}}));
        const QString file = folder + "/out.glb";
        QVERIFY(backend.exportGltf(file));
        ObjImport result;
        QStringList leftOut;
        QVERIFY(readGltf(file, &result, nullptr, &leftOut));
        QCOMPARE(leftOut, QStringList());
        const SceneObject &object = result.objects[0];
        QCOMPARE(object.color, QColor("#ff8000"));
        QCOMPARE(object.material.roughness, 0.5f);
        QCOMPARE(object.material.metallic, 0.0f);
        QCOMPARE(marked(result, object.material.texture.image), png);
        QCOMPARE(pixelsOf(result, object.material.texture.normal).pixelColor(2, 2), QColor(140, 128, 254));
        const QImage wear = pixelsOf(result, object.material.texture.roughness);
        QCOMPARE(wear.pixelColor(0, 0), QColor(60, 60, 60));
        QCOMPARE(wear.pixelColor(7, 0), QColor(180, 180, 180));
        QStringList names;
        for (const ImportedImage &image : result.images)
            names << image.name;
        QCOMPARE(names, (QStringList{"oak.png", "wear-roughness.png", "bumps.png"}));
        // The size and the turning are in the coordinates now. Each corner
        // has the one it was drawn with, whichever order the faces come in.
        QCOMPARE(object.material.texture.tileSize(), 1.0f);
        const SceneObject &before = backend.objects()[0];
        TextureMapping mapping;
        mapping.kind = before.kind, mapping.scale = before.scale, mapping.size = 0.5f, mapping.rotation = 30;
        const auto was = textureCoordinates(before.mesh, mapping);
        const auto is = textureCoordinates(object.mesh, TextureMapping());
        for (int f = 0; f < object.mesh.faces.size(); ++f) {
            const QVector3D normal = faceNormal(object.mesh, f);
            for (int c = 0; c < object.mesh.faces[f].size(); ++c) {
                const QVector3D at = object.mesh.vertices[object.mesh.faces[f][c]];
                bool found = false;
                for (int g = 0; g < before.mesh.faces.size(); ++g)
                    for (int d = 0; d < before.mesh.faces[g].size(); ++d)
                        found = found || ((faceNormal(before.mesh, g) - normal).length() < 1e-3f
                                          && (before.mesh.vertices[before.mesh.faces[g][d]] - at).length() < 1e-5f
                                          && (was[g][d] - is[f][c]).length() < 1e-4f);
                QVERIFY(found);
            }
        }
    }

    // A scene with no file has nowhere to keep them, so they are held, and
    // saving puts them beside it.
    void heldUntilTheSceneIsSaved() {
        const QString folder = fresh(), scene = folder + "/room.omablend";
        QString held;
        {
            Backend backend;
            QVERIFY(backend.importModel(modelWithImage()));
            held = backend.storedObjects()[0].material.texture.image;
            QVERIFY(QFileInfo(held).isAbsolute() && QFileInfo::exists(held));
            QCOMPARE(read(held), encoded(quarters()));
            QCOMPARE(filesUnder(folder), QStringList());
            backend.setTransform(backend.storedObjects()[0].id, {1, 0, 0}, {}, {1, 1, 1});

            QVERIFY2(backend.saveAs(scene), qPrintable(backend.error()));
            QCOMPARE(filesUnder(folder), (QStringList{"room.omablend", "textures/oak.png"}));
            QVERIFY(read(scene).contains("\"image\": \"textures/oak.png\""));
            QCOMPARE(backend.storedObjects()[0].material.texture.image, folder + "/textures/oak.png");
            QVERIFY(!backend.dirty());
            // A step back is to a scene that named the one held, which is
            // still there, and saving that comes to the same file.
            backend.undo();
            QVERIFY(backend.dirty());
            QVERIFY(QFileInfo::exists(backend.storedObjects()[0].material.texture.image));
            QVERIFY(backend.save());
            QVERIFY(!backend.dirty());
            QCOMPARE(filesUnder(folder), (QStringList{"room.omablend", "textures/oak.png"}));
        }
        QVERIFY(!QFileInfo::exists(held));
        Backend again;
        QVERIFY(again.open(scene));
        QCOMPARE(again.storedObjects()[0].material.texture.image, folder + "/textures/oak.png");
        // Further saves have nothing to move, and one elsewhere names them
        // where they are.
        QVERIFY(QDir().mkpath(folder + "/other"));
        QVERIFY(again.saveAs(folder + "/other/room.omablend"));
        QVERIFY(read(folder + "/other/room.omablend").contains("\"image\": \"../textures/oak.png\""));
        QVERIFY(!QFileInfo::exists(folder + "/other/textures"));
    }

    void imagesOfOneNameAreNumbered() {
        const QString folder = fresh(), scene = folder + "/room.omablend";
        // Someone's own file is never written over.
        QVERIFY(write(folder + "/textures/oak.png", encoded(filled(Qt::black))));
        Backend backend;
        QVERIFY(backend.importModel(modelWithImage()));
        QVERIFY(backend.importModel(modelWithImage("oak", filled(Qt::red))));
        QVERIFY(backend.importModel(modelWithImage()));
        QVERIFY(backend.saveAs(scene));
        const QStringList files = filesUnder(folder);
        QCOMPARE(files.size(), 4);
        QVERIFY(files.contains("textures/oak.png") && files.contains("textures/oak-2.png"));
        QCOMPARE(QImage(folder + "/textures/oak.png").pixelColor(0, 0), QColor(Qt::black));
        QCOMPARE(read(backend.storedObjects()[0].material.texture.image), encoded(quarters()));
        QCOMPARE(read(backend.storedObjects()[1].material.texture.image), encoded(filled(Qt::red)));
        QCOMPARE(backend.storedObjects()[2].material.texture.image, backend.storedObjects()[0].material.texture.image);
    }

    // An import undone before the save leaves nothing beside the scene.
    void onlyWhatTheSceneUsesIsKept() {
        const QString folder = fresh();
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.importModel(modelWithImage()));
        backend.undo();
        QVERIFY(backend.saveAs(folder + "/room.omablend"));
        QCOMPARE(filesUnder(folder), QStringList{"room.omablend"});
    }

    void aSaveThatCantWriteThemSaysSo() {
        const QString folder = fresh();
        // A file where the folder should be.
        QVERIFY(write(folder + "/textures", "mine"));
        Backend backend;
        QVERIFY(backend.importModel(modelWithImage()));
        QVERIFY(!backend.saveAs(folder + "/room.omablend"));
        QVERIFY2(backend.error().contains("textures"), qPrintable(backend.error()));
        QCOMPARE(filesUnder(folder), QStringList{"textures"});
        QVERIFY(QFileInfo::exists(backend.storedObjects()[0].material.texture.image));
    }

    // A window's folder outlives a crash, for the recovery copy that names it.
    void workBroughtBackHasItsImages() {
        const QString root = fresh(), recovery = fresh(), folder = fresh();
        QString held;
        {
            HeldImages crashed;
            crashed.keepIn(root);
            QString why;
            held = crashed.folder(&why) + "/oak.png";
            QVERIFY(write(held, encoded(quarters())));
            // As a crash leaves it: a copy, as this one is taken away.
            QVERIFY(QFile::copy(held, root + "/oak.png"));
        }
        QVERIFY(!QFileInfo::exists(held));
        QVERIFY(QDir().mkpath(QFileInfo(held).path()) && QFile::copy(root + "/oak.png", held));
        Backend backend;
        backend.heldImages().keepIn(root);
        const int cube = backend.add("cube");
        QVERIFY(backend.setTextureField({cube}, "image", held));
        QVERIFY(backend.saveAs(folder + "/room.omablend"));
        QCOMPARE(backend.storedObjects()[0].material.texture.image, folder + "/textures/oak.png");

        // Cleared once it is old and nothing names it.
        const QString left = QFileInfo(held).path();
        HeldImages::clearOld(root, recovery);
        QVERIFY(QFileInfo::exists(held));
        QVERIFY(write(recovery + "/copy.json", "{\"scene\": \"" + held.toUtf8() + "\"}"));
        HeldImages::clearOld(root, recovery, -1);
        QVERIFY(QFileInfo::exists(held));
        QVERIFY(QFile::remove(recovery + "/copy.json"));
        QVERIFY(QDir().mkpath(root + "/not-ours"));
        HeldImages::clearOld(root, recovery, -1);
        QVERIFY(!QFileInfo::exists(left));
        QVERIFY(QFileInfo::exists(root + "/not-ours"));
    }

    void anOpenWindowsImagesAreNotCleared() {
        const QString root = fresh();
        HeldImages open;
        open.keepIn(root);
        QString why;
        const QString folder = open.folder(&why);
        HeldImages::clearOld(root, fresh(), -1);
        QVERIFY(QFileInfo::exists(folder));
    }

    // A variant may be thrown away once its changes are taken, so its images
    // are the scene's.
    void aVariantsImagesAreTheScenes() {
        const QString folder = fresh(), scene = folder + "/room.omablend";
        QCOMPARE(texturesFolder(scene), folder + "/textures");
        QCOMPARE(texturesFolder(folder + "/room.variants/warm.omablend"), folder + "/textures");
        QCOMPARE(texturesFolder(folder + "/room.variants/.begun/warm.omablend"), folder + "/textures");
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(scene));
        QVERIFY(backend.importModel(modelWithImage()));
        Variant made;
        QString error;
        QVERIFY2(makeVariant(scene, backend, backend, "warm", {}, &made, &error), qPrintable(error));
        QVERIFY(QFileInfo::exists(folder + "/textures/oak.png"));
        QVERIFY(read(made.path).contains("\"../textures/oak.png\""));
    }

    void anEditIsAllOrNothing() {
        const QString folder = fresh(), scene = folder + "/room.omablend";
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(scene));
        const QJsonObject bring{{"op", "import"}, {"file", modelWithImage()}, {"name", "Oak"}};
        QString error;
        {
            Backend copy;
            copy.startFrom(backend);
            QVERIFY(!apply(copy, {bring, QJsonObject{{"op", "remove"}, {"object", "Nobody"}}}, nullptr, &error));
        }
        QCOMPARE(filesUnder(folder), QStringList{"room.omablend"});
        // As the window takes an agent's edit: on a copy that is gone by the
        // time the scene is saved.
        {
            Backend copy;
            copy.startFrom(backend);
            QVERIFY2(apply(copy, {bring}, nullptr, &error), qPrintable(error));
            backend.takeFrom(copy, 1);
        }
        QVERIFY(QFileInfo::exists(backend.storedObjects()[1].material.texture.image));
        QVERIFY(backend.save());
        QCOMPARE(filesUnder(folder), (QStringList{"room.omablend", "textures/oak.png"}));
    }

    // From the command line, the whole way: in, told of, drawn from and out.
    void theCommandLine() {
        const QString folder = fresh();
        const auto run = [&](const QStringList &arguments, QByteArray *errors = nullptr) {
            QProcess process;
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            environment.insert("HOME", folder + "/home");
            environment.insert("XDG_STATE_HOME", folder + "/home/state");
            process.setProcessEnvironment(environment);
            process.setWorkingDirectory(folder);
            process.start(qEnvironmentVariable("OMABLEND"), arguments);
            process.waitForFinished(30000);
            if (errors)
                *errors = process.readAllStandardError();
            return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        };
        const QJsonObject in = run({"import", modelWithImage(), "scenes/tile.omablend", "--json"});
        QVERIFY(in.value("ok").toBool());
        QCOMPARE(in.value("leftOut").toArray().size(), 0);
        QCOMPARE(in.value("objects").toArray()[0].toObject().value("texture").toObject().value("image").toString(),
                 QString("textures/oak.png"));
        QCOMPARE(filesUnder(folder), (QStringList{"scenes/textures/oak.png", "scenes/tile.omablend"}));
        const QJsonObject described = run({"describe", "scenes/tile.omablend", "--json"});
        for (const QJsonValue &warning : described.value("warnings").toArray())
            QVERIFY(warning.toObject().value("code").toString() != "missing-image");

        const QJsonObject out = run({"export", "scenes/tile.omablend", "out.glb", "--json"});
        QVERIFY(out.value("ok").toBool() && !out.contains("missingImages"));
        ObjImport back;
        QVERIFY(readGltf(folder + "/out.glb", &back));
        QCOMPARE(back.images.size(), 1);
        QCOMPARE(back.images[0].bytes, encoded(quarters()));

        // An image that has gone is said, and the rest goes out.
        QVERIFY(QFile::remove(folder + "/scenes/textures/oak.png"));
        QByteArray errors;
        const QJsonObject without = run({"export", "scenes/tile.omablend", "out.glb", "--json"}, &errors);
        QVERIFY(without.value("ok").toBool());
        QCOMPARE(without.value("missingImages").toArray().size(), 1);
        QVERIFY2(errors.contains("textures/oak.png is missing"), errors.constData());
    }
};

QTEST_MAIN(ImportImagesTests)
#include "importimages_tests.moc"
