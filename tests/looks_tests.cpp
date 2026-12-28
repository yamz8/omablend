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
#include "gpu.h"
#include "lightlevel.h"
#include "pathtrace.h"
#include "pictureview.h"
#include "sceneops.h"
#include "textureexport.h"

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
float linearOf(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
double brightnessOf(const QImage &image) {
    double sum = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            sum += image.pixelColor(x, y).lightnessF();
    return sum / (image.width() * image.height());
}
// The JSON a .glb's first chunk holds.
QJsonObject glbJson(const QByteArray &glb) {
    const quint32 length = quint32(uchar(glb[12])) | quint32(uchar(glb[13])) << 8 | quint32(uchar(glb[14])) << 16;
    return QJsonDocument::fromJson(glb.mid(20, length)).object();
}
const QString eye = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 30}";
} // namespace

// What the program says of having no graphics card, and nothing else, lets a
// test off.
#define NEEDS_A_PICTURE(image) \
    if (m_blind) \
        SKIP_WITHOUT_GPU("No graphics card here, so the plain render isn't checked."); \
    QVERIFY2(!image.isNull(), m_said.constData())

class LooksTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;
    // The last picture couldn't be drawn for want of a graphics card, and what
    // the program said.
    bool m_blind = false;
    QByteArray m_said;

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
    QImage plain(Backend &backend) { return shot(backend); }
    // What render draws, with whatever else it is told.
    QImage shot(Backend &backend, const QStringList &more = {}, QJsonObject *result = nullptr) {
        const QString scene = m_folder.filePath("plain.omablend"), png = m_folder.filePath("plain.png");
        if (!backend.saveAs(scene))
            return {};
        QFile::remove(png);
        const QJsonObject json = run(QStringList{"render", scene, png, "--size", "160x120", "--json"} + more, &m_said);
        m_blind = m_said.contains("needs a GPU");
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
        const QVector3D left = picture.at(0.35, 0.5), right = picture.at(0.65, 0.5);
        QVERIFY2(left.x() > 0.9f && left.z() < 0.1f, qPrintable(QString("%1 %2").arg(left.x()).arg(left.z())));
        QVERIFY2(right.z() > 0.9f && right.x() < 0.1f, qPrintable(QString("%1 %2").arg(right.x()).arg(right.z())));
        const QVector3D onLeft = picture.at(0.227, 0.5), onRight = picture.at(0.773, 0.5);
        QVERIFY2(onLeft.x() > 2 * onLeft.z() && onLeft.x() > 0.03f, qPrintable(QString("%1 %2").arg(onLeft.x()).arg(onLeft.z())));
        QVERIFY2(onRight.z() > 2 * onRight.x() && onRight.z() > 0.03f, qPrintable(QString("%1 %2").arg(onRight.x()).arg(onRight.z())));

        const QImage drawn = plain(backend);
        NEEDS_A_PICTURE(drawn);
        QVERIFY2(drawn.pixelColor(56, 60).red() > 240 && drawn.pixelColor(56, 60).blue() < 90, qPrintable(drawn.pixelColor(56, 60).name()));
        QVERIFY2(drawn.pixelColor(104, 60).blue() > 240 && drawn.pixelColor(104, 60).red() < 90, qPrintable(drawn.pixelColor(104, 60).name()));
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
        const QJsonObject material = glbJson(read(glb)).value("materials").toArray()[0].toObject();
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

    // A picture twice as wide as it is high, red on the left and blue on the
    // right, on a panel of the same proportions.
    void aWidePictureIsNotSqueezed_data() {
        QTest::addColumn<QString>("fit");
        QTest::addColumn<bool>("whole"); // Whether both halves are seen.
        QTest::newRow("a file that says nothing") << "" << false;
        QTest::newRow("stretch") << ", 'size': 2, 'fit': 'stretch'" << false;
        QTest::newRow("keep") << ", 'size': 2, 'fit': 'keep'" << true;
        QTest::newRow("face") << ", 'fit': 'face'" << true;
        QTest::newRow("front") << ", 'fit': 'front'" << true;
    }
    void aWidePictureIsNotSqueezed() {
        QFETCH(QString, fit);
        QFETCH(bool, whole);
        // Green above and red and blue below: squeezed to a square, a panel
        // half as high as it is wide has only the lower half.
        QImage image(400, 200, QImage::Format_RGB888);
        for (int y = 0; y < 200; ++y)
            for (int x = 0; x < 400; ++x)
                image.setPixelColor(x, y, y < 100 ? Qt::green : x < 200 ? Qt::red : Qt::blue);
        const QString path = m_folder.filePath("wide.png");
        QVERIFY(image.save(path));
        SceneTexture texture;
        const QJsonObject json = QJsonDocument::fromJson(QString("{'image': '%1'%2}").arg(path, fit).replace('\'', '"').toUtf8()).object();
        QVERIFY(textureFromJson(json, &texture));
        if (fit.isEmpty())
            texture.size = 2;
        // Whichever way the panel faces.
        for (const QVector3D &scale : {QVector3D(2, 1, 0.02f), QVector3D(0.02f, 1, 2), QVector3D(2, 0.02f, 1)}) {
            if (fit.contains("front") && scale.z() > 0.02f)
                continue;
            const PolyMesh cube = makePrimitive("cube");
            const auto uvs = textureCoordinates(cube, textureMapping("cube", scale, texture));
            const int thin = scale.x() < 0.1f ? 0 : scale.y() < 0.1f ? 1 : 2;
            for (int f = 0; f < cube.faces.size(); ++f) {
                if (std::abs(faceNormal(cube, f)[thin]) < 0.5f)
                    continue;
                float low = 1e9f, high = -1e9f, left = 1e9f, right = -1e9f;
                for (const QVector2D &uv : uvs[f])
                    low = std::min(low, uv.y()), high = std::max(high, uv.y()), left = std::min(left, uv.x()), right = std::max(right, uv.x());
                QCOMPARE(right - left, 1.0f);
                QCOMPARE(high - low, whole ? 1.0f : 0.5f);
            }
        }
    }

    // Fitted once, the picture is the right way round from both sides, and
    // stays on its panel in a trace, the plain render and an export.
    void aPictureFitsAFace() {
        const QString image = halves("poster.png", Qt::red, Qt::blue, {400, 200});
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Poster', 'scale': [0.02, 1, 2], 'color': '#ffffff', 'emission': 1,"
                                       "  'texture': {'image': '%1', 'fit': 'face'}},"
                                       " {'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [4, 0, 0], 'rotation': [0, 90, 0], 'fov': 30}]").arg(image)));
        for (const float side : {1.0f, -1.0f}) {
            QVERIFY(apply(backend, QString("[{'op': 'scene', 'environment': {'kind': 'studio', 'strength': 0}}, {'op': 'set', 'object': 'Camera', 'position': [%1, 0, 0], 'rotation': [0, %2, 0]}]").arg(4 * side).arg(90 * side)));
            const Traced picture = trace(backend, 16);
            QVERIFY(picture.at(0.35, 0.5).x() > 0.9f && picture.at(0.35, 0.5).z() < 0.1f);
            QVERIFY(picture.at(0.65, 0.5).z() > 0.9f && picture.at(0.65, 0.5).x() < 0.1f);
            const QImage drawn = plain(backend);
            if (!m_blind) {
                QVERIFY2(!drawn.isNull(), m_said.constData());
                QVERIFY2(drawn.pixelColor(56, 60).red() > 200 && drawn.pixelColor(56, 60).blue() < 90, qPrintable(drawn.pixelColor(56, 60).name()));
                QVERIFY(drawn.pixelColor(104, 60).blue() > 200 && drawn.pixelColor(104, 60).red() < 90);
            }
        }
        const QString usd = m_folder.filePath("poster.usda");
        QVERIFY(run({"export", backend.filePath().isEmpty() && !backend.saveAs(m_folder.filePath("p.omablend")) ? QString() : backend.filePath(),
                     usd, "--json"}).value("ok").toBool());
        QFile file(usd);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray text = file.readAll();
        QVERIFY(text.contains("inputs:wrapS = \"clamp\"") && !text.contains("\"repeat\""));
        const QByteArray glb = glbBytes(backend.objects());
        const QJsonArray samplers = glbJson(glb).value("samplers").toArray();
        QCOMPARE(samplers.size(), 2);
        QCOMPARE(samplers[1].toObject().value("wrapS").toInt(), 33071);
    }

    // A picture newly put on something keeps its proportions; a file that
    // says nothing means what it always did.
    void aNewTextureKeepsItsPicturesProportions() {
        const QString image = halves("new.png", Qt::red, Qt::blue, {40, 20});
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'A', 'texture': {'image': '%1'}},"
                                       " {'op': 'add', 'kind': 'cube', 'name': 'B', 'texture': {'image': 'builtin:wood'}},"
                                       " {'op': 'add', 'kind': 'cube', 'name': 'C', 'texture': {'image': '%1', 'fit': 'stretch'}}]").arg(image)));
        QCOMPARE(backend.objects()[0].material.texture.fit, TextureFit::Keep);
        QCOMPARE(backend.objects()[1].material.texture.fit, TextureFit::Stretch);
        QCOMPARE(backend.objects()[2].material.texture.fit, TextureFit::Stretch);
        QVERIFY(!textureToJson(backend.objects()[2].material.texture).contains("fit"));
        QCOMPARE(textureToJson(backend.objects()[0].material.texture).value("fit").toString(), QString("keep"));
        const QString said = textureText(textureReport(backend.objects()[2].material.texture, m_folder.path()));
        QVERIFY2(said.contains("40 x 20 pixels stretched to a square"), qPrintable(said));
        QString why;
        QVERIFY(!apply(backend, QString("[{'op': 'set', 'object': 'A', 'texture': {'image': '%1', 'fit': 'face', 'size': 2}}]").arg(image), &why));
        QVERIFY2(why.contains("leave one of them out"), qPrintable(why));
        // In the window, choosing a side takes the size away.
        const int id = backend.objects()[0].id;
        QVERIFY(backend.setTextureField({id}, "size", 2));
        QVERIFY(backend.setTextureField({id}, "fit", "face"));
        QCOMPARE(backend.objects()[0].material.texture.size, 0.0f);
    }

    void theFilmicCurveEasesOnlyWhatIsBright() {
        QCOMPARE(PictureView::eased(0.2f), 0.2f);
        QCOMPARE(PictureView::eased(PictureView::white), 1.0f);
        QVERIFY(std::abs(PictureView::eased(1) - 0.7f) < 0.002f);
        float before = 0;
        for (float light = 0; light < 17; light += 0.05f) {
            const float now = PictureView::eased(light);
            QVERIFY(now >= before);
            before = now;
            if (light < PictureView::white)
                QVERIFY(std::abs(PictureView::unease(now) - light) < 0.01f + 0.01f * light);
        }
        // There and back for a colour, by every setting at once.
        const PictureView view{1.3, true, 3500};
        const QColor grey("#404040"), blue("#3050c0");
        for (const QColor &colour : {grey, blue}) {
            const QColor given = view.before(colour);
            const QVector3D light(linearOf(given.redF()), linearOf(given.greenF()), linearOf(given.blueF()));
            const QVector3D shown = view.shown(light);
            QVERIFY(std::abs(shown.x() - linearOf(colour.redF())) < 0.004f && std::abs(shown.y() - linearOf(colour.greenF())) < 0.004f
                    && std::abs(shown.z() - linearOf(colour.blueF())) < 0.004f);
        }
        QVERIFY(PictureView().isPlain());
        QCOMPARE(PictureView().before(blue), blue);
    }

    void whiteBalanceMakesItsLightWhite() {
        // Lamplight of 3200 K, in linear Rec. 709 (from its chromaticity).
        const QVector3D lamp(1.679f, 0.866f, 0.325f);
        const QVector3D seen = PictureView{0, false, 3200}.shown(lamp * 0.4f);
        QVERIFY2(std::abs(seen.x() - seen.y()) < 0.03f && std::abs(seen.z() - seen.y()) < 0.03f,
                 qPrintable(QString("%1 %2 %3").arg(seen.x()).arg(seen.y()).arg(seen.z())));
        const QVector3D day = PictureView{0, false, 3200}.shown({0.5f, 0.5f, 0.5f});
        QVERIFY(day.z() > 1.5f * day.x());
    }

    // The traced and the plain render make the picture by the same curve, and
    // both leave the background as it was chosen.
    void bothRendersHaveTheSamePicture_data() {
        QTest::addColumn<double>("exposure");
        QTest::addColumn<bool>("filmic");
        QTest::addColumn<double>("whiteBalance");
        QTest::newRow("a stop up") << 1.0 << false << 6500.0;
        QTest::newRow("filmic") << 0.0 << true << 6500.0;
        QTest::newRow("filmic, two stops up, warm") << 2.0 << true << 4000.0;
        QTest::newRow("two stops down") << -2.0 << false << 6500.0;
    }
    void bothRendersHaveTheSamePicture() {
        QFETCH(double, exposure);
        QFETCH(bool, filmic);
        QFETCH(double, whiteBalance);
        Backend backend;
        // A card that glows evenly is the same light either way.
        QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Card', 'scale': [1, 1, 0.1], 'color': '#805a30', 'emission': 1.5},"
                                       " {'op': 'scene', 'background': '#c03050', 'exposure': %1, 'view': '%2', 'whiteBalance': %3, 'environment': {'kind': 'studio', 'strength': 0}}, %4]")
                                   .arg(exposure).arg(filmic ? "filmic" : "standard").arg(whiteBalance).arg(eye)));
        const PictureView view = backend.renderSettings().view;
        QCOMPARE(view, (PictureView{exposure, filmic, whiteBalance}));
        const QColor card("#805a30");
        const QVector3D want = view.shown(QVector3D(linearOf(card.redF()), linearOf(card.greenF()), linearOf(card.blueF())) * 1.5f);
        const QImage traced = shot(backend, {"--traced", "--samples", "8"}), drawn = shot(backend);
        QCOMPARE(traced.pixelColor(3, 3).name(), QString("#c03050"));
        const auto near = [&](const QColor &colour, float slack) {
            return std::abs(linearOf(colour.redF()) - want.x()) < slack && std::abs(linearOf(colour.greenF()) - want.y()) < slack
                && std::abs(linearOf(colour.blueF()) - want.z()) < slack;
        };
        // The trace eases a little above 0.6 in the standard view.
        QVERIFY2(near(traced.pixelColor(80, 60), filmic ? 0.02f : 0.2f), qPrintable(traced.pixelColor(80, 60).name()));
        NEEDS_A_PICTURE(drawn);
        QCOMPARE(drawn.pixelColor(3, 3).name(), QString("#c03050"));
        // Its glow lies over the card too there, so what it should be is found
        // from the same picture left as it is.
        QVERIFY(apply(backend, "[{'op': 'scene', 'exposure': 0, 'view': 'standard', 'whiteBalance': 6500}]"));
        const QColor plainly = shot(backend).pixelColor(80, 60), got = drawn.pixelColor(80, 60);
        const QVector3D should = view.shown(QVector3D(linearOf(plainly.redF()), linearOf(plainly.greenF()), linearOf(plainly.blueF())));
        for (const auto &[is, ought] : {std::pair(got.redF(), should.x()), {got.greenF(), should.y()}, {got.blueF(), should.z()}})
            QVERIFY2(std::abs(linearOf(is) - std::min(ought, 1.0f)) < 0.025f, qPrintable(got.name() + " from " + plainly.name()));
    }

    // What was changed since a file was read is what is written, not what the
    // file said before.
    void whatIsSetBackStaysSo() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'scene', 'view': 'filmic', 'exposure': 2, 'whiteBalance': 3200},"
                               " {'op': 'add', 'kind': 'area', 'name': 'Box', 'width': 3, 'height': 0.5}]"));
        const QString path = m_folder.filePath("back.omablend");
        QVERIFY(backend.saveAs(path));
        Backend again, last;
        QVERIFY(again.open(path));
        QVERIFY(apply(again, "[{'op': 'scene', 'view': 'standard', 'exposure': 0, 'whiteBalance': 6500}, {'op': 'set', 'object': 'Box', 'width': 1, 'height': 1}]"));
        QVERIFY(again.saveAs(path));
        QVERIFY(last.open(path));
        QCOMPARE(last.renderSettings().view, PictureView());
        QCOMPARE(last.objects()[0].panel, LightPanel());
    }

    // An image seen behind a plain render is as sharp as it is, and an edge
    // before it is as soft as any other.
    void aBackdropIsSharp() {
        const QString image = halves("backdrop.png", Qt::red, Qt::blue, QSize(2048, 1024));
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'scene', 'view': 'standard', 'environment': {'kind': 'image', 'image': '%1', 'visible': true}},"
                                       " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 0], 'rotation': [0, -90, 0], 'fov': 50}]").arg(image)));
        const QImage drawn = shot(backend, {"--size", "640x480"});
        NEEDS_A_PICTURE(drawn);
        QCOMPARE(drawn.size(), QSize(640, 480));
        int between = 0;
        for (int x = 0; x < drawn.width(); ++x) {
            const QColor colour = drawn.pixelColor(x, 200);
            between += std::min(colour.red(), colour.blue()) > 10;
        }
        QVERIFY2(between <= 2, qPrintable(QString::number(between)));
        QVERIFY(drawn.pixelColor(100, 200).red() > 150 && drawn.pixelColor(540, 200).blue() > 150);
    }

    // A bare bulb lights a floor evenly less the farther out, with no bright
    // disc where the floor begins to shadow itself.
    void aBulbDrawsNoDisc() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [8, 0.1, 8], 'color': '#c0c0c0', 'roughness': 1},"
                               " {'op': 'add', 'kind': 'point', 'name': 'Bulb', 'position': [0, 1.5, 0], 'strength': 1},"
                               " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 7, 0], 'rotation': [-90, 0, 0], 'fov': 45}]"));
        const QImage drawn = shot(backend, {"--size", "320x240"});
        NEEDS_A_PICTURE(drawn);
        int rise = 0, step = 0;
        for (int x = 170; x < 270; ++x) {
            const int here = drawn.pixelColor(x, 120).green(), next = drawn.pixelColor(x + 1, 120).green();
            rise = std::max(rise, next - here), step = std::max(step, here - next);
        }
        QVERIFY2(rise <= 1 && step <= 4, qPrintable(QString("%1 %2").arg(rise).arg(step)));
    }

    // A scene that says nothing is drawn as it was, one begun anew is filmic.
    void onlyNewScenesAreFilmic() {
        QVERIFY(RenderSettings().view.isPlain());
        Backend backend;
        QVERIFY(!backend.renderSettings().view.filmic);
        backend.newScene();
        QVERIFY(backend.renderSettings().view.filmic);
        QVERIFY(!backend.dirty());
        const QString path = m_folder.filePath("new.omablend");
        QVERIFY(backend.saveAs(path));
        Backend again;
        QVERIFY(again.open(path));
        QVERIFY(again.renderSettings().view.filmic);
        const QString made = m_folder.filePath("made.omablend");
        QFile operations(m_folder.filePath("ops.json"));
        QVERIFY(operations.open(QIODevice::WriteOnly) && operations.write("[{\"op\": \"add\", \"kind\": \"cube\"}]") > 0);
        operations.close();
        QVERIFY(run({"edit", made, "--new", "--ops", operations.fileName(), "--json"}).value("ok").toBool());
        QVERIFY(again.open(made));
        QVERIFY(again.renderSettings().view.filmic);
    }

    // A picture far too dark says by how much, and that is right.
    void theExposureThatSuitsIsFound() {
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Card', 'scale': [4, 4, 0.1], 'color': '#c8c8c8'},"
                                       " {'op': 'add', 'kind': 'sun', 'name': 'Sun', 'position': [0, 0, 3], 'rotation': [0, 0, 0], 'strength': 0.02},"
                                       " {'op': 'scene', 'environment': {'kind': 'studio', 'strength': 0}}, %1]").arg(eye)));
        QJsonObject dark, found;
        shot(backend, {"--traced", "--samples", "16"}, &dark);
        QCOMPARE(dark.value("exposure").toObject().value("verdict").toString(), QString("too dark"));
        const double stops = dark.value("exposure").toObject().value("recommendedStops").toDouble();
        QVERIFY2(stops > 3 && stops < 7, qPrintable(QString::number(stops)));
        shot(backend, {"--traced", "--samples", "16", "--exposure", "auto"}, &found);
        QCOMPARE(found.value("exposure").toObject().value("verdict").toString(), QString("ok"));
        QCOMPARE(found.value("exposure").toObject().value("stops").toDouble(), stops);
        // Far too bright, the plain render has to look again to say so.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Sun', 'strength': 12}]"));
        QJsonObject bright;
        const QImage burnt = shot(backend, {}, &bright);
        NEEDS_A_PICTURE(burnt);
        QCOMPARE(bright.value("exposure").toObject().value("verdict").toString(), QString("too bright"));
        const double down = bright.value("exposure").toObject().value("recommendedStops").toDouble();
        QVERIFY2(down < -3 && down > -6, qPrintable(QString::number(down)));
    }

    // An area light gives what a flat surface that bright gives: what the
    // strength is worked out from, what the trace draws and, near enough, what
    // the plain render does, near and far, square and round.
    void anAreaLightGivesWhatItsSizeSays_data() {
        QTest::addColumn<QString>("shape");
        QTest::addColumn<double>("width");
        QTest::addColumn<double>("distance");
        QTest::newRow("small and far") << "rectangle" << 0.3 << 3.0;
        QTest::newRow("as wide as it is near") << "rectangle" << 1.5 << 1.5;
        QTest::newRow("a wide disc") << "disc" << 2.0 << 1.5;
    }
    void anAreaLightGivesWhatItsSizeSays() {
        QFETCH(QString, shape);
        QFETCH(double, width);
        QFETCH(double, distance);
        Backend backend;
        // Looked at from the side, as the light is before the card.
        QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Card', 'position': [0, 0, -0.05], 'scale': [0.4, 0.4, 0.1], 'color': '#ffffff', 'roughness': 1},"
                                       " {'op': 'add', 'kind': 'area', 'name': 'Panel', 'position': [0, 0, %1], 'lookAt': [0, 0, 0], 'shape': '%2', 'width': %3, 'height': %3,"
                                       "  'brightness': 0.4},"
                                       " {'op': 'scene', 'width': 160, 'height': 120, 'background': '#000000', 'environment': {'kind': 'studio', 'strength': 0}},"
                                       " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 2], 'rotation': [0, 0, 0], 'fov': 20}]")
                                   .arg(distance).arg(shape).arg(width)));
        const SceneObject &panel = backend.objects()[1];
        QCOMPARE(panel.panel.disc, shape == "disc");
        QVERIFY(std::abs(LightLevel::brightness("area", panel.strength, distance, panel.panel) - 0.4) < 0.001);
        const float traced = linearOf(shot(backend, {"--traced", "--samples", "64"}).pixelColor(80, 60).redF());
        QVERIFY2(std::abs(traced - 0.4f) < 0.03f, qPrintable(QString::number(traced)));
        const QImage plain = shot(backend);
        NEEDS_A_PICTURE(plain);
        const float drawn = linearOf(plain.pixelColor(80, 60).redF());
        QVERIFY2(std::abs(drawn - 0.4f) < 0.08f, qPrintable(QString::number(drawn)));
    }

    // A shape that is its own mirror image looks the same with a scale that
    // mirrors it, plain, smooth or textured.
    void aMirroredObjectIsLitFromTheSameSide_data() {
        QTest::addColumn<QString>("object");
        QTest::newRow("plain") << "'kind': 'cube'";
        QTest::newRow("smooth") << "'kind': 'sphere'";
        QTest::newRow("textured") << "'kind': 'cube', 'texture': {'image': 'PICTURE', 'size': 1}";
    }
    void aMirroredObjectIsLitFromTheSameSide() {
        QFETCH(QString, object);
        // Of one colour, as a pattern would be mirrored too.
        object.replace("PICTURE", halves("one-colour.png", Qt::white, Qt::white));
        const auto drawn = [&](const QString &scale) {
            Backend backend;
            if (!apply(backend, QString("[{'op': 'add', %1, 'name': 'Thing', 'rotation': [0, 0, 0], 'scale': %2, 'color': '#e08040', 'roughness': 1},"
                                        " {'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-40, 0, 0]},"
                                        " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 30}]").arg(object, scale)))
                return QImage();
            return shot(backend);
        };
        const QImage straight = drawn("[1, 1, 1]");
        NEEDS_A_PICTURE(straight);
        const QColor before = straight.pixelColor(75, 55);
        QVERIFY2(before.red() > 60, qPrintable(before.name()));
        for (const char *scale : {"[-1, 1, 1]", "[-1, -1, -1]"}) {
            const QColor after = drawn(scale).pixelColor(75, 55);
            QVERIFY2(std::abs(after.red() - before.red()) < 6 && std::abs(after.green() - before.green()) < 6 && std::abs(after.blue() - before.blue()) < 6,
                     qPrintable(QString("%1: %2, not %3").arg(scale, after.name(), before.name())));
        }
    }

    // It shines one way, shows in a mirror as bright as it is, and the camera
    // doesn't see it.
    void anAreaLightShowsOnlyInWhatShines() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Mirror', 'scale': [4, 4, 0.1], 'color': '#ffffff', 'metallic': 1, 'roughness': 0},"
                               " {'op': 'add', 'kind': 'area', 'name': 'Panel', 'position': [0, 0, 5], 'rotation': [0, 0, 0], 'width': 1, 'height': 1, 'strength': 0.03},"
                               " {'op': 'scene', 'width': 160, 'height': 120, 'background': '#000000', 'environment': {'kind': 'studio', 'strength': 0}},"
                               " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 7], 'rotation': [0, 0, 0], 'fov': 40}]"));
        const QImage seen = shot(backend, {"--traced", "--samples", "32"});
        const float bright = 0.03f * 5 * 3.14159f;
        QVERIFY2(std::abs(linearOf(seen.pixelColor(80, 60).redF()) - bright) < 0.03f, qPrintable(seen.pixelColor(80, 60).name()));
        QVERIFY(seen.pixelColor(130, 60).red() < 12);
        // From behind it gives nothing.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Panel', 'rotation': [0, 180, 0]}]"));
        QVERIFY(shot(backend, {"--traced", "--samples", "8"}).pixelColor(80, 60).red() < 5);
    }

    void anAreaLightIsKeptAndExported() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'area', 'name': 'Box', 'width': 2, 'height': 0.5, 'strength': 3}, {'op': 'add', 'kind': 'area', 'name': 'Dish', 'shape': 'disc', 'width': 1.2}]"));
        const QString path = m_folder.filePath("panels.omablend");
        QVERIFY(backend.saveAs(path));
        Backend again;
        QVERIFY(again.open(path));
        QCOMPARE(again.objects()[0].panel, (LightPanel{2, 0.5f, false}));
        QVERIFY(again.objects()[1].panel.disc && again.objects()[1].panel.width == 1.2f);
        QVERIFY(again.objects()[0].sameContent(backend.objects()[0]));
        const QString out = m_folder.filePath("panels.usda");
        QVERIFY(run({"export", path, out, "--json"}).value("ok").toBool());
        QFile file(out);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray usd = file.readAll();
        QVERIFY(usd.contains("def RectLight \"Box") && usd.contains("inputs:width = 2") && usd.contains("inputs:height = 0.5"));
        QVERIFY(usd.contains("def DiskLight \"Dish") && usd.contains("inputs:radius = 0.6"));
        QVERIFY(usd.contains("inputs:intensity = 47.12"));
        const QJsonObject told = run({"describe", path, "--json"});
        QCOMPARE(told.value("lights").toArray()[0].toObject().value("width").toDouble(), 2.0);
        QCOMPARE(told.value("lights").toArray()[1].toObject().value("shape").toString(), QString("disc"));
        // Sizes are an area light's alone, in the operations and in the file.
        QString why;
        QVERIFY(!apply(backend, "[{'op': 'add', 'kind': 'spot', 'width': 2}]", &why));
        QVERIFY2(why.contains("area lights"), qPrintable(why));
    }

    // In a room with its door shut the plain render is as dark as the traced
    // one, or as bright by the lamp's light alone; out in the open nothing is
    // different.
    void aRoomIsNotLitByTheSky() {
        const auto room = [&](const QString &more) {
            return QString("[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'scale': [6, 0.1, 6], 'color': '#c0c0c0'},"
                           " {'op': 'add', 'kind': 'cube', 'name': 'Back', 'position': [0, 1.5, -3], 'scale': [6, 3, 0.1], 'color': '#c0c0c0'},"
                           " {'op': 'add', 'kind': 'cube', 'name': 'Front', 'position': [0, 1.5, 3], 'scale': [6, 3, 0.1], 'color': '#c0c0c0'},"
                           " {'op': 'add', 'kind': 'cube', 'name': 'Left', 'position': [-3, 1.5, 0], 'scale': [0.1, 3, 6], 'color': '#c0c0c0'},"
                           " {'op': 'add', 'kind': 'cube', 'name': 'Right', 'position': [3, 1.5, 0], 'scale': [0.1, 3, 6], 'color': '#c0c0c0'},"
                           " {'op': 'scene', 'width': 160, 'height': 120, 'environment': {'kind': 'sky', 'sunHeight': 40}}, %1"
                           " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 1.5, 2.5], 'rotation': [0, 0, 0]}]").arg(more);
        };
        const QString roof = "{'op': 'add', 'kind': 'cube', 'name': 'Roof', 'position': [0, 3, 0], 'scale': [6.2, 0.1, 6.2], 'color': '#c0c0c0'},";
        Backend sealed, open;
        QVERIFY(apply(sealed, room(roof)));
        QVERIFY(apply(open, room({})));
        QVERIFY(sealed.roomLight().value("reaches").toDouble() < 0.02);
        QVERIFY(sealed.roomLight().value("share").toDouble() < 0.02);
        QCOMPARE(open.roomLight().value("share").toDouble(), 1.0);
        QJsonObject told;
        const QImage dark = shot(sealed, {}, &told);
        NEEDS_A_PICTURE(dark);
        QVERIFY2(brightnessOf(dark) < 0.06, qPrintable(QString::number(brightnessOf(dark))));
        QVERIFY(told.contains("indoors"));
        // A lamp's light goes from wall to wall.
        QVERIFY(apply(sealed, "[{'op': 'add', 'kind': 'point', 'name': 'Lamp', 'position': [0, 2.4, 0], 'strength': 0.5}]"));
        const double drawn = brightnessOf(shot(sealed)), traced = brightnessOf(shot(sealed, {"--traced", "--samples", "32"}));
        QVERIFY2(std::abs(drawn - traced) < 0.12, qPrintable(QString("%1 %2").arg(drawn).arg(traced)));
        // An image so dim that the plain render makes it brighter doesn't have
        // the lamp's light made brighter with it.
        const QString dusk = halves("dusk.png", QColor(30, 30, 40), QColor(30, 30, 40));
        QVERIFY(apply(sealed, QString("[{'op': 'scene', 'environment': {'kind': 'image', 'image': '%1'}}]").arg(dusk)));
        const double dim = brightnessOf(shot(sealed));
        QVERIFY2(std::abs(dim - traced) < 0.12, qPrintable(QString("%1 %2").arg(dim).arg(traced)));
    }

    // A part of the picture is cut out of the whole one: what is behind it, the
    // light a room lets in, the exposure that is found and the camera that is
    // asked for are all the whole picture's.
    void aPartIsAsInTheWhole_data() {
        QTest::addColumn<bool>("room");
        QTest::addColumn<bool>("traced");
        QTest::newRow("a backdrop") << false << false;
        QTest::newRow("a room") << true << false;
        QTest::newRow("a room, traced") << true << true;
    }
    void aPartIsAsInTheWhole() {
        QFETCH(bool, room);
        QFETCH(bool, traced);
        const QString image = halves("behind.png", QColor(120, 40, 30), QColor(30, 40, 120), QSize(1024, 512));
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'scene', 'view': 'filmic', 'environment': {'kind': 'image', 'image': '%1', 'visible': true}},"
                                       " {'op': 'add', 'kind': 'cube', 'name': 'Card', 'position': [2, 0, 0], 'scale': [0.1, 0.6, 0.6], 'color': '#808080', 'roughness': 1},"
                                       " {'op': 'add', 'kind': 'camera', 'name': 'Other', 'position': [0, 5, 0], 'rotation': [-90, 0, 0]},"
                                       " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 0], 'rotation': [0, -90, 0], 'fov': 50}]").arg(image)));
        if (room)
            for (const char *wall : {"'position': [0, -1.5, 0], 'scale': [6, 0.1, 6]", "'position': [0, 1.5, 0], 'scale': [6, 0.1, 6]",
                                     "'position': [0, 0, -3], 'scale': [6, 3, 0.1]", "'position': [0, 0, 3], 'scale': [6, 3, 0.1]",
                                     "'position': [-3, 0, 0], 'scale': [0.1, 3, 6]"})
                QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'color': '#c0c0c0', %1}]").arg(wall)));
        QVERIFY(apply(backend, "[{'op': 'scene', 'camera': 'Other'}]"));
        QStringList how{"--size", "320x240", "--camera", "Eye", "--exposure", "auto"};
        if (traced)
            how << "--traced" << "--samples" << "64";
        QJsonObject wholeSays, partSays;
        const QImage whole = shot(backend, how, &wholeSays);
        NEEDS_A_PICTURE(whole);
        const QImage part = shot(backend, how + QStringList{"--region", "0.25,0.25,0.5,0.5"}, &partSays);
        QVERIFY2(!part.isNull(), m_said.constData());
        const auto stops = [](const QJsonObject &says) { return says.value("exposure").toObject().value("stops").toDouble(); };
        // The trace measures the whole picture by a small one of it.
        QVERIFY2(std::abs(stops(wholeSays) - stops(partSays)) <= (traced ? 0.15 : 0), qPrintable(QString("%1 %2").arg(stops(wholeSays)).arg(stops(partSays))));
        QCOMPARE(wholeSays.contains("indoors"), room && !traced);
        QCOMPARE(partSays.value("indoors"), wholeSays.value("indoors"));
        const QImage cut = whole.copy(80, 60, 160, 120), small = part.scaled(160, 120, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        for (const QPoint &at : {QPoint(10, 10), QPoint(150, 10), QPoint(80, 60), QPoint(10, 110), QPoint(150, 110), QPoint(60, 45)}) {
            const QColor a = cut.pixelColor(at), b = small.pixelColor(at);
            const int apart = std::max({std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue())});
            QVERIFY2(apart <= (traced ? 30 : 6), qPrintable(QString("%1,%2: %3 %4").arg(at.x()).arg(at.y()).arg(a.name(), b.name())));
        }
    }

    // glTF has no area light: it is left out and said to be, and the others go
    // out as ever.
    void anAreaLightIsLeftOutOfGltf() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'add', 'kind': 'area', 'name': 'Softbox'}, {'op': 'add', 'kind': 'point', 'name': 'Bulb'},"
                               " {'op': 'add', 'kind': 'spot', 'name': 'Spot'}, {'op': 'add', 'kind': 'sun', 'name': 'Sun'},"
                               " {'op': 'add', 'kind': 'cube', 'name': 'Clip', 'position': [3, 0, 0]}, {'op': 'parent', 'object': 'Clip', 'parent': 'Softbox'}]"));
        GltfCounts counts;
        QStringList leftOut;
        const QJsonObject json = glbJson(sceneGlbBytes(backend.storedObjects(), backend.timing(), &counts, 1, &leftOut));
        QCOMPARE(counts.lights, 3);
        QStringList kinds, nodes;
        for (const QJsonValue &light : json.value("extensions").toObject().value("KHR_lights_punctual").toObject().value("lights").toArray())
            kinds << light.toObject().value("type").toString();
        for (const QJsonValue &node : json.value("nodes").toArray())
            nodes << node.toObject().value("name").toString();
        QCOMPARE(kinds, QStringList({"point", "spot", "directional"}));
        QVERIFY(nodes.contains("Clip") && !nodes.contains("Softbox"));
        QVERIFY2(leftOut.join(' ').contains("no area lights, so these are left out: \"Softbox\""), qPrintable(leftOut.join('\n')));
        const QString scene = m_folder.filePath("lights.omablend");
        QVERIFY(backend.saveAs(scene));
        QCOMPARE(run({"export", scene, m_folder.filePath("lights.glb"), "--json"}).value("lights").toInt(), 3);
        QCOMPARE(run({"export", scene, m_folder.filePath("lights.usda"), "--json"}).value("lights").toInt(), 4);
    }

    // What holds for every frame says so when a key is asked of it.
    void theExposureCantBeKeyed() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'area', 'name': 'Panel'}]"));
        for (const char *channel : {"exposure", "whiteBalance", "view", "width", "height", "shape"}) {
            QString why;
            QVERIFY(!apply(backend, QString("[{'op': 'key', 'object': 'Panel', 'channel': '%1', 'frame': 1, 'value': 1}]").arg(channel), &why));
            QVERIFY2(why.contains("can't be keyed: it is the same in every frame"), qPrintable(why));
        }
        QString why;
        QVERIFY(!apply(backend, "[{'op': 'scene', 'exposure': 1, 'frame': 12}]", &why));
        QVERIFY2(why.contains("can't be keyed"), qPrintable(why));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Panel', 'width': 2, 'frame': 12}]", &why));
        QVERIFY2(why.contains("the other fields have no keys"), qPrintable(why));
    }

    // The short description tells what of a scene's look is likely a mistake,
    // and how its light becomes a picture.
    void theShortTextTellsOfTheLook() {
        const QString image = halves("wide.png", Qt::red, Qt::blue, QSize(96, 32));
        Backend backend;
        QVERIFY(apply(backend, QString("[{'op': 'scene', 'exposure': 1.5}, {'op': 'add', 'kind': 'cube', 'name': 'Screen', 'scale': [3, 1, 0.1], 'color': '#ffffff', 'emission': 5,"
                                       "  'texture': {'image': '%1', 'fit': 'stretch'}}, %2]").arg(image, eye)));
        const QString scene = m_folder.filePath("short.omablend");
        QVERIFY(backend.saveAs(scene));
        QProcess process;
        process.start(qEnvironmentVariable("OMABLEND"), {"describe", scene, "--brief"});
        QVERIFY(process.waitForFinished(60000));
        const QString text = process.readAllStandardOutput();
        QVERIFY2(text.contains("Look at these first"), qPrintable(text));
        QVERIFY2(text.contains("drawn in square tiles") && text.contains("built-in studio light"), qPrintable(text));
        QVERIFY2(text.contains("exposure 1.5 stops"), qPrintable(text));
    }

    // What glows brightly puts the studio's light out in a new scene, a spark
    // doesn't, and an old scene is as it was.
    void whatGlowsCountsAsALight() {
        Backend backend;
        const QString glowing = "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'scale': [6, 0.1, 6]},"
                                " {'op': 'add', 'kind': 'cube', 'name': 'Screen', 'position': [0, 1, 0], 'scale': [1.6, 0.9, 0.05], 'color': '#ffffff', 'emission': 3}]";
        QVERIFY(apply(backend, glowing));
        QVERIFY(backend.studioKey());
        backend.newScene();
        QVERIFY(backend.studioKey());
        QVERIFY(apply(backend, glowing));
        QVERIFY(!backend.studioKey() && !backend.sceneLit());
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Screen', 'scale': [0.02, 0.02, 0.02]}]"));
        QVERIFY(backend.studioKey());
        QVERIFY(apply(backend, "[{'op': 'scene', 'environment': {'kind': 'studio', 'key': 'off'}}]"));
        QVERIFY(!backend.studioKey());
        // Kept when another setting of the environment is given.
        QVERIFY(apply(backend, "[{'op': 'scene', 'environment': {'kind': 'studio', 'strength': 0.5}}]"));
        QCOMPARE(backend.environment().key, QString("off"));
        QVERIFY(apply(backend, "[{'op': 'scene', 'environment': {'key': 'auto'}}, {'op': 'add', 'kind': 'area', 'name': 'Panel'}]"));
        QVERIFY(!backend.studioKey());
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Panel', 'visible': false}]"));
        QVERIFY(backend.studioKey());
    }
};

QTEST_GUILESS_MAIN(LooksTests)
#include "looks_tests.moc"
