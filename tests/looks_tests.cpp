// How a picture looks: glowing images, how an image lies on a surface, the
// exposure and the view it is shown by, area lights, and rooms. Traced
// pictures are read in linear light, from the passes; the plain render's by
// running the built binary, where a graphics card is to be had.

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "gltfexport.h"
#include "pathtrace.h"
#include "sceneops.h"

namespace {
QJsonArray ops(const QString &text) {
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8());
    if (!document.isArray())
        qFatal("Bad test JSON: %s", qPrintable(text));
    return document.array();
}
bool apply(Backend &backend, const QString &text, QString *error = nullptr, QJsonArray *results = nullptr) {
    QJsonArray own;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, ops(text), results ? results : &own, &why, &failedAt);
    if (error)
        *error = why;
    else if (!ok)
        qWarning("%s", qPrintable(why));
    return ok;
}
float linear(int byte) {
    const float c = byte / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
const QString eye = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 30}";
} // namespace

class LooksTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;

    // The light at a place in a traced picture 64 by 48, in linear light and
    // with nothing around but what the scene has.
    struct Traced {
        PathTrace::Result result;
        QVector3D at(double x, double y) const {
            const qsizetype pixel = (qsizetype(y * 48) * 64 + qsizetype(x * 64)) * 4;
            const QVector<float> &light = result.passes.light;
            return {light[pixel], light[pixel + 1], light[pixel + 2]};
        }
    };
    static Environment dark() {
        Environment environment;
        environment.strength = 0;
        return environment;
    }
    Traced trace(Backend &backend, int samples = 256, const Environment &environment = dark()) {
        PathTrace::Settings settings;
        settings.size = {64, 48};
        settings.samples = samples;
        settings.passes = true;
        settings.background = Qt::black;
        SceneObject camera;
        for (const SceneObject &object : backend.objects())
            if (object.isCamera())
                camera = object;
        return {PathTrace::render(backend.objects(), camera, environment, settings)};
    }

    // An image whose left half is one colour and whose right half another.
    QString halves(const QString &name, const QColor &left, const QColor &right, const QSize &size = {64, 64}) {
        QImage image(size, QImage::Format_RGB888);
        for (int y = 0; y < size.height(); ++y)
            for (int x = 0; x < size.width(); ++x)
                image.setPixelColor(x, y, x < size.width() / 2 ? left : right);
        const QString path = m_folder.filePath(name);
        return image.save(path) ? path : QString();
    }

    // Runs the program where it can reach a graphics card.
    QJsonObject run(const QStringList &arguments, QByteArray *err = nullptr) {
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("QT_QUICK_BACKEND", "rhi");
        process.setProcessEnvironment(environment);
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        process.waitForFinished(120000);
        const QByteArray said = process.readAllStandardError();
        if (err)
            *err = said;
        return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
    }
    // The plain render, or null with no graphics card.
    QImage plain(Backend &backend, const QStringList &more = {}, QJsonObject *result = nullptr) {
        const QString scene = m_folder.filePath("plain.omablend"), png = m_folder.filePath("plain.png");
        if (!backend.saveAs(scene))
            return {};
        QFile::remove(png);
        const QJsonObject json = run(QStringList{"render", scene, png, "--size", "160x120", "--json"} + more);
        if (result)
            *result = json;
        return QImage(png);
    }

private slots:
    void initTestCase() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QVERIFY(m_folder.isValid());
    }

    // A screen, red on the left and blue on the right, before a white wall.
    void anImageThatGlowsLightsByItsColours() {
        const QString image = halves("halves.png", Qt::red, Qt::blue);
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'plane', 'name': 'Screen', 'position': [0, 0, 0], 'rotation': [90, 0, 0], 'scale': [2, 1, 2],"
                                       "  'color': '#ffffff', 'emission': 1, 'texture': {'image': '%1', 'size': 2}},"
                                       " {'op': 'add', 'kind': 'cube', 'name': 'Left', 'position': [-1.3, 0, 0.3], 'scale': [0.1, 2, 0.6], 'color': '#ffffff', 'roughness': 1},"
                                       " {'op': 'add', 'kind': 'cube', 'name': 'Right', 'position': [1.3, 0, 0.3], 'scale': [0.1, 2, 0.6], 'color': '#ffffff', 'roughness': 1},"
                                       " {'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 50}]").arg(image)));
        const Traced picture = trace(backend);
        const QVector3D left = picture.at(0.3, 0.5), right = picture.at(0.7, 0.5);
        QVERIFY2(left.x() > 0.9f && left.z() < 0.1f, qPrintable(QString("%1 %2").arg(left.x()).arg(left.z())));
        QVERIFY2(right.z() > 0.9f && right.x() < 0.1f, qPrintable(QString("%1 %2").arg(right.x()).arg(right.z())));
        const QVector3D onLeft = picture.at(0.18, 0.5), onRight = picture.at(0.82, 0.5);
        QVERIFY2(onLeft.x() > 2 * onLeft.z() && onLeft.x() > 0.03f, qPrintable(QString("%1 %2").arg(onLeft.x()).arg(onLeft.z())));
        QVERIFY2(onRight.z() > 2 * onRight.x() && onRight.z() > 0.03f, qPrintable(QString("%1 %2").arg(onRight.x()).arg(onRight.z())));

        const QImage drawn = plain(backend);
        if (drawn.isNull())
            QSKIP("No graphics card here, so the plain render isn't checked.");
        QVERIFY2(drawn.pixelColor(48, 60).red() > 240 && drawn.pixelColor(48, 60).blue() < 90, qPrintable(drawn.pixelColor(48, 60).name()));
        QVERIFY2(drawn.pixelColor(112, 60).blue() > 240 && drawn.pixelColor(112, 60).red() < 90, qPrintable(drawn.pixelColor(112, 60).name()));
    }

    // Light picked cell by cell from an image is as much as light found by
    // chance alone: an evenly grey image is as a plain object as bright.
    void anImageGivesAsMuchLightAsItHas() {
        const QString image = halves("grey.png", QColor(188, 188, 188), QColor(188, 188, 188));
        const QString lamp = "[{'op': 'add', 'kind': 'sphere', 'name': 'Lamp', 'position': [0, 1.2, 0.8], 'scale': 0.5, 'emission': 8, %1},"
                             " {'op': 'add', 'kind': 'cube', 'name': 'Card', 'scale': [4, 4, 0.1], 'color': '#ffffff', 'roughness': 1}, " + eye + "]";
        Backend pictured, even;
        QVERIFY(apply(pictured, QString(lamp).arg(QString("'color': '#ffffff', 'texture': {'image': '%1'}").arg(image))));
        QVERIFY(apply(even, QString(lamp).arg("'color': '#bcbcbc'")));
        const float a = trace(pictured, 1024).at(0.5, 0.5).y(), b = trace(even, 1024).at(0.5, 0.5).y();
        QVERIFY2(std::abs(a - b) < 0.03f * b, qPrintable(QString("%1, not %2").arg(a).arg(b)));
    }

    void anExportGlowsWithTheImage() {
        const QString image = halves("glow.png", Qt::red, Qt::blue);
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Screen', 'color': '#ffffff', 'emission': 3, 'texture': {'image': '%1'}}]").arg(image)));
        const QString glb = m_folder.filePath("glow.glb"), usd = m_folder.filePath("glow.usda"), obj = m_folder.filePath("glow.obj");
        for (const QString &out : {glb, usd, obj})
            QVERIFY(run({"export", backend.saveAs(m_folder.filePath("glow.omablend")) ? backend.filePath() : QString(), out, "--json"}).value("ok").toBool());
        const auto read = [](const QString &path) {
            QFile file(path);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
        };
        QByteArray bytes = read(glb);
        const quint32 length = quint32(uchar(bytes[12])) | quint32(uchar(bytes[13])) << 8 | quint32(uchar(bytes[14])) << 16;
        const QJsonObject material = QJsonDocument::fromJson(bytes.mid(20, length)).object().value("materials").toArray()[0].toObject();
        QCOMPARE(material.value("emissiveTexture"), material.value("pbrMetallicRoughness").toObject().value("baseColorTexture"));
        QVERIFY(material.contains("emissiveTexture"));
        QVERIFY(read(usd).contains("/Glow.outputs:rgb>") && read(usd).contains("float4 inputs:scale = (3, 3, 3, 1)"));
        QVERIFY(read(m_folder.filePath("glow.mtl")).contains("map_Ke "));

        // And back: the glow is the picture's, not the whole model's.
        const QString again = m_folder.filePath("again.omablend");
        QVERIFY(run({"import", glb, again, "--json"}).value("ok").toBool());
        Backend read_;
        QVERIFY(read_.open(again));
        QCOMPARE(read_.objects().first().material.emission, 3.0f);
        QVERIFY(read_.objects().first().material.texture.isSet());
    }
};

QTEST_GUILESS_MAIN(LooksTests)
#include "looks_tests.moc"
