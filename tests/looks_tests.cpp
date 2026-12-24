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
// The JSON a .glb's first chunk holds.
QJsonObject glbJson(const QByteArray &glb) {
    const quint32 length = quint32(uchar(glb[12])) | quint32(uchar(glb[13])) << 8 | quint32(uchar(glb[14])) << 16;
    return QJsonDocument::fromJson(glb.mid(20, length)).object();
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
    QImage plain(Backend &backend) { return shot(backend); }
    // What render draws, with whatever else it is told.
    QImage shot(Backend &backend, const QStringList &more = {}, QJsonObject *result = nullptr) {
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
            float low = 1e9f, high = -1e9f, left = 1e9f, right = -1e9f;
            const int thin = scale.x() < 0.1f ? 0 : scale.y() < 0.1f ? 1 : 2;
            for (int f = 0; f < cube.faces.size(); ++f) {
                if (std::abs(faceNormal(cube, f)[thin]) < 0.5f)
                    continue;
                for (const QVector2D &uv : uvs[f])
                    low = std::min(low, uv.y()), high = std::max(high, uv.y()), left = std::min(left, uv.x()), right = std::max(right, uv.x());
            }
            QCOMPARE(right - left, 1.0f);
            QCOMPARE(high - low, whole ? 1.0f : 0.5f);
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
            QVERIFY(apply(backend, QString("[{'op': 'set', 'object': 'Camera', 'position': [%1, 0, 0], 'rotation': [0, %2, 0]}]").arg(4 * side).arg(90 * side)));
            const Traced picture = trace(backend, 16);
            QVERIFY(picture.at(0.35, 0.5).x() > 0.9f && picture.at(0.35, 0.5).z() < 0.1f);
            QVERIFY(picture.at(0.65, 0.5).z() > 0.9f && picture.at(0.65, 0.5).x() < 0.1f);
            const QImage drawn = plain(backend);
            if (!drawn.isNull()) {
                QVERIFY(drawn.pixelColor(56, 60).red() > 200 && drawn.pixelColor(56, 60).blue() < 90);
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
        const QVector3D lamp(1.677f, 0.873f, 0.267f);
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
                                       " {'op': 'scene', 'background': '#c03050', 'exposure': %1, 'view': '%2', 'whiteBalance': %3}, %4]")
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
        if (drawn.isNull())
            QSKIP("No graphics card here, so the plain render isn't checked.");
        QCOMPARE(drawn.pixelColor(3, 3).name(), QString("#c03050"));
        // Its glow lies over the card too, so it is a little lighter.
        QVERIFY2(near(drawn.pixelColor(80, 60), 0.2f), qPrintable(drawn.pixelColor(80, 60).name() + " " + traced.pixelColor(80, 60).name()));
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
        if (shot(backend, {}, &bright).isNull())
            QSKIP("No graphics card here, so the plain render isn't checked.");
        QCOMPARE(bright.value("exposure").toObject().value("verdict").toString(), QString("too bright"));
        const double down = bright.value("exposure").toObject().value("recommendedStops").toDouble();
        QVERIFY2(down < -3 && down > -6, qPrintable(QString::number(down)));
    }
};

QTEST_GUILESS_MAIN(LooksTests)
#include "looks_tests.moc"
