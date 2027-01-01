// The pictures of a texture beside its colours, normals and roughness: what is
// metal, what glows, what lies in shade and where the surface isn't there at
// all. In the file, in the traced render where the answer is known exactly, in
// the quick one, for a click and a match, and out to other formats and back.

#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>

#include "backend.h"
#include "describe.h"
#include "gltfexport.h"
#include "gpu.h"
#include "heldimages.h"
#include "importimages.h"
#include "matchscene.h"
#include "objexport.h"
#include "objimport.h"
#include "pathtrace.h"
#include "picking.h"
#include "scenediff.h"
#include "scenefile.h"
#include "sceneimage.h"
#include "sceneops.h"
#include "surfaceopacity.h"
#include "textureexport.h"
#include "usdexport.h"

namespace {
bool apply(Backend &backend, const QString &text, QString *error = nullptr) {
    QJsonParseError bad;
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8(), &bad);
    if (!document.isArray())
        qFatal("Bad test JSON: %s in %s", qPrintable(bad.errorString()), qPrintable(text));
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, document.array(), &results, &why, &failedAt);
    if (error)
        *error = why;
    return ok;
}
float linear(int byte) {
    const float c = byte / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
// The mean of a part of the picture, whose sides are shares of the whole's.
std::array<float, 3> mean(const QImage &image, double x0, double y0, double x1, double y1) {
    std::array<float, 3> sum{};
    int count = 0;
    for (int y = int(y0 * image.height()); y < int(y1 * image.height()); ++y)
        for (int x = int(x0 * image.width()); x < int(x1 * image.width()); ++x, ++count) {
            const QRgb pixel = image.pixel(x, y);
            sum[0] += linear(qRed(pixel)), sum[1] += linear(qGreen(pixel)), sum[2] += linear(qBlue(pixel));
        }
    for (float &part : sum)
        part /= float(std::max(count, 1));
    return sum;
}
// Left and right halves of two colours, alpha and all.
QImage halves(QColor left, QColor right, int side = 16) {
    QImage image(side, side, QImage::Format_RGBA8888);
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            image.setPixelColor(x, y, x < side / 2 ? left : right);
    return image;
}
// A panel two wide that faces the camera, which sees just it.
const char *const panel = "{'op': 'add', 'kind': 'plane', 'name': 'Panel', 'color': '#ffffff', 'position': [0, 0, 0], 'rotation': [90, 0, 0], 'scale': [2, 1, 2], 'roughness': 1, "
                          "'texture': {%1, 'fit': 'face'}}";
const char *const eye = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 5], 'rotation': [0, 0, 0], 'fov': 22}";
} // namespace

class MapsTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;
    QString path(const QString &name) const { return m_folder.filePath(name); }

    // A scene in the folder with a panel of this texture, and what else there is.
    void make(Backend *backend, const QString &texture, const QString &more = {}, const QString &fields = {}) {
        backend->setImageFolder(m_folder.path());
        QString made = QString(panel).arg(texture);
        made.chop(1);
        QString why;
        QVERIFY2(apply(*backend, '[' + made + (fields.isEmpty() ? QString() : ", " + fields) + "}, " + (more.isEmpty() ? QString() : more + ", ") + eye + ']', &why),
                 qPrintable(why));
    }
    QImage traced(Backend &backend, const Environment &environment, bool transparent = false, int samples = 64, bool denoise = false) {
        PathTrace::Settings settings;
        settings.size = {64, 64};
        settings.samples = samples;
        settings.denoise = denoise;
        settings.transparent = transparent;
        settings.background = Qt::black;
        SceneObject camera;
        for (const SceneObject &object : backend.objects())
            if (object.isCamera())
                camera = object;
        return PathTrace::render(backend.objects(), camera, environment, settings).image;
    }
    Environment grey() const {
        Environment environment;
        environment.kind = "image";
        environment.image = path("grey.png");
        return environment;
    }
    Environment dark() const {
        Environment environment = grey();
        environment.strength = 0;
        return environment;
    }
    // omablend itself, for what only it draws.
    bool run(const QStringList &arguments, QByteArray *out = nullptr) {
        QProcess process;
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        if (!process.waitForFinished(120000))
            return false;
        if (out)
            *out = process.readAllStandardOutput() + process.readAllStandardError();
        return process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0;
    }

private slots:
    void initTestCase() {
        QVERIFY(m_folder.isValid());
        qputenv("XDG_STATE_HOME", path("state").toUtf8());
        QImage even(8, 4, QImage::Format_RGB888);
        even.fill(QColor(124, 124, 124));
        QVERIFY(even.save(path("grey.png")));
        QVERIFY(halves(Qt::black, Qt::white).save(path("right.png")));
        QVERIFY(halves(QColor(0, 0, 0, 0), QColor(255, 255, 255, 255)).save(path("cut.png")));
        QVERIFY(halves(QColor(255, 255, 255, 128), QColor(255, 255, 255, 128)).save(path("soft.png")));
        QVERIFY(halves(Qt::red, Qt::blue).save(path("red.png")));
        QVERIFY(halves(Qt::black, QColor(0, 255, 0)).save(path("glow.png")));
        QVERIFY(halves(Qt::black, QColor(0, 255, 0), 256).save(path("fine.png")));
    }

    // In the file as it was given, and no more than was given.
    void theFileHoldsWhatIsUsed() {
        const QJsonObject full{{"image", "red.png"}, {"metallic", "right.png"}, {"occlusion", "right.png"}, {"emission", "glow.png"},
                               {"opacity", "right.png"}, {"alpha", "cut"}, {"cutoff", 0.3}, {"fit", "keep"}};
        SceneTexture texture;
        QString why;
        QVERIFY2(textureFromJson(full, &texture, nullptr, &why), qPrintable(why));
        QCOMPARE(textureToJson(texture, QString()), full);
        const QJsonObject plain{{"image", "red.png"}, {"normal", "n.png"}};
        QVERIFY(textureFromJson(plain, &texture));
        QCOMPARE(textureToJson(texture, QString()), plain);
        QVERIFY(!texture.isClear());
        // One picture of any kind will do.
        const QJsonObject metal{{"metallic", "right.png"}};
        QVERIFY(textureFromJson(metal, &texture));
        QCOMPARE(textureToJson(texture, QString()), metal);
        QVERIFY(texture.isSet());
    }

    void whatIsWrongIsSaid_data() {
        QTest::addColumn<QByteArray>("text");
        QTest::addColumn<QString>("says");
        QTest::newRow("none") << QByteArray("{'size': 1}") << "needs an image";
        QTest::newRow("alpha") << QByteArray("{'image': 'a.png', 'alpha': 'blend'}") << "must be cut";
        QTest::newRow("alpha of nothing") << QByteArray("{'normal': 'a.png', 'alpha': 'cut'}") << "there is neither";
        QTest::newRow("solid with a picture") << QByteArray("{'opacity': 'a.png', 'alpha': 'solid'}") << "nothing to do";
        QTest::newRow("cutoff") << QByteArray("{'image': 'a.png', 'alpha': 'cut', 'cutoff': 2}") << "0.01 to 1";
        QTest::newRow("cutoff of soft") << QByteArray("{'image': 'a.png', 'alpha': 'soft', 'cutoff': 0.2}") << "only goes with";
        QTest::newRow("a url") << QByteArray("{'image': 'a.png', 'metallic': 'https://a.b/c.png'}") << "metallic";
        QTest::newRow("a number") << QByteArray("{'emission': 1}") << "emission must be a path";
    }
    void whatIsWrongIsSaid() {
        QFETCH(QByteArray, text);
        QFETCH(QString, says);
        SceneTexture texture;
        QString why;
        QVERIFY(!textureFromJson(QJsonDocument::fromJson(text.replace('\'', '"')).object(), &texture, nullptr, &why));
        QVERIFY2(why.contains(says), qPrintable(why));
    }

    // Put on anew, an image does what it looks made for; in a file that says
    // nothing it is drawn solid, as it always was.
    void anImageChoosesWhatItsClearPartsDo() {
        const auto alphaOf = [&](const QString &texture) {
            Backend backend;
            make(&backend, texture);
            return backend.objects().first().material.texture.alpha;
        };
        QCOMPARE(alphaOf("'image': 'cut.png'"), TextureAlpha::Cut);
        QCOMPARE(alphaOf("'image': 'soft.png'"), TextureAlpha::Soft);
        QCOMPARE(alphaOf("'image': 'red.png'"), TextureAlpha::Unsaid);
        QCOMPARE(alphaOf("'image': 'cut.png', 'alpha': 'solid'"), TextureAlpha::Solid);
        QCOMPARE(alphaOf("'image': 'red.png', 'opacity': 'right.png'"), TextureAlpha::Cut);
        QCOMPARE(alphaOf("'image': 'missing.png'"), TextureAlpha::Unsaid);
        SceneTexture old;
        QVERIFY(textureFromJson(QJsonObject{{"image", path("cut.png")}}, &old));
        QVERIFY(!old.isClear() && !SurfaceOpacity(old).isSet());
        // Which describe says, with what to do.
        QVERIFY(textureReport(old, m_folder.path()).toObject().value("clearDrawnSolid").toBool());
    }

    void thePanelChangesEach() {
        Backend backend;
        make(&backend, "'image': 'red.png'");
        const QList<int> ids{backend.objects().first().id};
        const auto texture = [&] { return backend.objects().first().material.texture; };
        QVERIFY(backend.setTextureField(ids, "metallic", path("right.png")));
        QCOMPARE(texture().metallic, path("right.png"));
        // It has no clear parts to cut: a choice is kept, and can be saved.
        QVERIFY(backend.setTextureField(ids, "opacity", path("right.png")));
        QCOMPARE(texture().alpha, TextureAlpha::Cut);
        QVERIFY(backend.setTextureField(ids, "cutoff", 0.25));
        QCOMPARE(texture().cutoff, 0.25f);
        QVERIFY(backend.setTextureField(ids, "alpha", "soft"));
        QCOMPARE(texture().cutoff, SceneTexture::defaultCutoff);
        QVERIFY(backend.setTextureField(ids, "alpha", "solid"));
        QVERIFY(texture().opacity.isEmpty());
        QVERIFY(!backend.setTextureField(ids, "alpha", "other"));
        QVERIFY(backend.setTextureField(ids, "image", ""));
        QVERIFY(!texture().isSet());
        // A picture alone, whose clear parts are asked about for nothing.
        QVERIFY(backend.setTextureField(ids, "occlusion", path("right.png")));
        QVERIFY(backend.setTextureField(ids, "alpha", "cut"));
        QCOMPARE(texture().alpha, TextureAlpha::Unsaid);
        SceneTexture again;
        QVERIFY(textureFromJson(textureToJson(texture(), m_folder.path()), &again));
        QVERIFY(backend.setTextureField(ids, "occlusion", ""));
        QVERIFY(!texture().isSet());
    }

    void aDiffNamesThePicture() {
        Backend backend;
        make(&backend, "'image': 'red.png'");
        const SceneState before = SceneState::of(backend);
        backend.setTextureField({backend.objects().first().id}, "metallic", path("right.png"));
        const QByteArray said = QJsonDocument(diffScenes(before, SceneState::of(backend))).toJson();
        QVERIFY2(said.contains("texture.metallic"), said.constData());
    }

    // Metal that is black sends nothing on, and a matte white all there is: so
    // under an even light each half is known.
    void tracedMetalIsWhereThePictureHasIt() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend matte, metal;
        make(&matte, "'metallic': 'right.png'", {}, "'metallic': 0, 'color': '#404040'");
        make(&metal, "'metallic': 'right.png'", {}, "'metallic': 1, 'color': '#404040'");
        const QImage plain = traced(matte, grey(), false, 256), part = traced(metal, grey(), false, 256);
        // The half without metal is as if there were none.
        QVERIFY(std::abs(mean(plain, 0.1, 0.1, 0.4, 0.9)[1] - mean(part, 0.1, 0.1, 0.4, 0.9)[1]) < 0.003);
        // A metal has no gloss of its own over its colour.
        QVERIFY2(mean(plain, 0.6, 0.1, 0.9, 0.9)[1] - mean(part, 0.6, 0.1, 0.9, 0.9)[1] > 0.004,
                 qPrintable(QString("%1 %2").arg(mean(plain, 0.6, 0.1, 0.9, 0.9)[1]).arg(mean(part, 0.6, 0.1, 0.9, 0.9)[1])));
    }

    void tracedGlowHasItsOwnColours() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        make(&backend, "'image': 'red.png', 'emission': 'glow.png'", {}, "'emission': 0.5, 'color': '#ff00ff'");
        const QImage image = traced(backend, dark());
        const auto left = mean(image, 0.1, 0.1, 0.4, 0.9), right = mean(image, 0.6, 0.1, 0.9, 0.9);
        QVERIFY2(left[0] + left[1] + left[2] < 0.003, qPrintable(QString::number(left[1])));
        QVERIFY2(std::abs(right[1] - 0.5) < 0.02 && right[0] < 0.003 && right[2] < 0.003, qPrintable(QString::number(right[1])));
    }

    // What is cut out is gone for the eye, for light and in the picture's own
    // alpha; what is half there lets half through.
    void tracedLightGoesThroughWhatIsClear() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const auto alpha = [](const QImage &image, double x0, double x1) {
            double sum = 0;
            int count = 0;
            for (int y = 8; y < 56; ++y)
                for (int x = int(64 * x0); x < int(64 * x1); ++x, ++count)
                    sum += qAlpha(image.pixel(x, y));
            return sum / count / 255;
        };
        Backend cut, soft, solid;
        make(&cut, "'image': 'cut.png'");
        make(&soft, "'image': 'soft.png'");
        make(&solid, "'image': 'cut.png', 'alpha': 'solid'");
        const QImage holes = traced(cut, grey(), true);
        QCOMPARE(alpha(holes, 0.1, 0.4), 0.0);
        QCOMPARE(alpha(holes, 0.6, 0.9), 1.0);
        QCOMPARE(alpha(traced(solid, grey(), true), 0.1, 0.4), 1.0);
        const double through = 1 - alpha(traced(soft, grey(), true, 256), 0.1, 0.9);
        QVERIFY2(std::abs(through - 0.498) < 0.02, qPrintable(QString::number(through)));

        // The shadow on a wall behind, of a sun straight ahead.
        const QString wall = "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'color': '#ffffff', 'roughness': 1, 'position': [0, 0, -3], 'scale': [30, 30, 0.1]},"
                             "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'strength': 1, 'position': [0, 0, 9], 'rotation': [0, 20, 0]}";
        Backend shaded;
        make(&shaded, "'image': 'cut.png'", wall, "'position': [0, 0, 0]");
        // Seen from the side, past the panel: the wall is lit through the hole.
        QString why;
        QVERIFY2(apply(shaded, "[{'op': 'set', 'object': 'Camera', 'position': [-1.09, 0, 6], 'fov': 26}]", &why), qPrintable(why));
        QVector<SceneObject> objects = shaded.objects();
        SurfaceOpacity opacity(objects.first().material.texture);
        QVERIFY(opacity.isSet());
        QCOMPARE(opacity.at({0.25f, 0.5f}), 0.0f);
        QCOMPARE(opacity.at({0.75f, 0.5f}), 1.0f);
        const QImage lit = traced(shaded, dark());
        QImage bare;
        {
            Backend without;
            make(&without, "'image': 'cut.png'", wall);
            QVERIFY(apply(without, "[{'op': 'set', 'object': 'Panel', 'visible': false}, {'op': 'set', 'object': 'Camera', 'position': [-1.09, 0, 6], 'fov': 26}]"));
            bare = traced(without, dark());
        }
        // The shadow lies 1.09 to the left: what is under the hole is as lit as
        // with nothing there, and under the rest it is dark.
        int asBare = 0, darker = 0;
        for (int x = 0; x < 64; ++x) {
            const float with = linear(qGreen(lit.pixel(x, 32))), was = linear(qGreen(bare.pixel(x, 32)));
            asBare += std::abs(with - was) < 0.02f;
            darker += with < 0.1f * was;
        }
        QVERIFY2(darker > 10 && asBare > 25, qPrintable(QString("%1 %2").arg(darker).arg(asBare)));
    }

    // Which surface a path meets is chance, but what the denoiser is told of
    // them isn't, or it would keep the grain.
    void softSurfacesAreCleanedOfGrain() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        make(&backend, "'image': 'soft.png'", "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'color': '#102040', 'roughness': 1, 'position': [0, 0, -1], 'scale': [30, 30, 0.1]}");
        const QImage image = traced(backend, grey(), false, 32, true);
        double steps = 0;
        int count = 0;
        for (int y = 12; y < 52; ++y)
            for (int x = 12; x < 52; ++x, ++count)
                steps += std::abs(qGreen(image.pixel(x, y)) - qGreen(image.pixel(x + 1, y)));
        QVERIFY2(steps / count < 1.5, qPrintable(QString::number(steps / count)));
        // Nor has how solid the picture is any, with nothing behind.
        Backend alone;
        make(&alone, "'image': 'soft.png'");
        const QImage clear = traced(alone, grey(), true, 8);
        for (int y = 12; y < 52; ++y)
            for (int x = 12; x < 52; ++x)
                QVERIFY2(std::abs(qAlpha(clear.pixel(x, y)) - 128) <= 1, qPrintable(QString::number(qAlpha(clear.pixel(x, y)))));
    }

    void clicksGoThroughHoles() {
        Backend backend;
        make(&backend, "'image': 'cut.png'", "{'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0, 0, -3], 'scale': [4, 4, 1]}");
        const int leaf = backend.objects()[0].id, behind = backend.objects()[1].id;
        const auto at = [&](float x) { return pickObject(backend.objects(), Ray{{x, 0.2f, 5}, {0, 0, -1}}); };
        QCOMPARE(at(-0.5f), behind);
        QCOMPARE(at(0.5f), leaf);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Panel', 'texture': {'image': 'cut.png', 'alpha': 'solid', 'fit': 'face'}}]"));
        QCOMPARE(at(-0.5f), leaf);
    }

    void aMatchSeesThroughHoles() {
        Backend backend;
        make(&backend, "'image': 'cut.png'", "{'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0, 0, -3], 'scale': [4, 4, 1]}");
        if (!Match::Scene::available())
            QSKIP("Built without Embree.");
        Match::Shapes shapes;
        const Match::Scene scene(PathTrace::SceneCopy::of(backend.objects(), grey()), shapes);
        const auto rowAt = [&](float x) { return scene.meets({x, 0.2f, 5}, {0, 0, -1}, 0, 100).row; };
        QCOMPARE(rowAt(-0.5f), 1);
        QCOMPARE(rowAt(0.5f), 0);
    }

    // Each format out and in again: the pictures are where they were.
    void everyFormatTakesThemAndBringsThemBack_data() {
        QTest::addColumn<QString>("format");
        for (const char *format : {"glb", "usda", "obj"})
            QTest::newRow(format) << format;
    }
    void everyFormatTakesThemAndBringsThemBack() {
        QFETCH(QString, format);
        Backend backend;
        make(&backend, "'image': 'red.png', 'metallic': 'right.png', 'roughness': 'right.png', 'occlusion': 'right.png', 'emission': 'glow.png', "
                       "'opacity': 'right.png', 'alpha': 'cut', 'cutoff': 0.4",
             {}, "'metallic': 1, 'emission': 2.5");
        const QString folder = path("out-" + format);
        QVERIFY(QDir().mkpath(folder));
        const QString scene = folder + "/scene.omablend", file = folder + "/model." + format;
        QVERIFY(backend.saveAs(scene));
        QByteArray said;
        QVERIFY2(run({"export", scene, file}, &said), said.constData());
        QCOMPARE(said.contains("occlusion"), format == "obj");
        QVERIFY2(run({"import", file, folder + "/back.omablend"}, &said), said.constData());
        QVERIFY2(!said.contains("left out"), said.constData());
        Backend back;
        QVERIFY(back.open(folder + "/back.omablend"));
        const SurfaceMaterial &m = back.objects().first().material;
        const SceneTexture &t = m.texture;
        QCOMPARE(m.metallic, 1.0f);
        QVERIFY(std::abs(m.emission - 2.5f) < 1e-3f);
        const auto grey = [](const QString &from, int x) { return qRed(sceneimage::load(from).pixel(x, 8)); };
        QVERIFY(!t.image.isEmpty() && !t.metallic.isEmpty() && !t.roughness.isEmpty() && !t.emission.isEmpty());
        QCOMPARE(grey(t.metallic, 2), 0);
        QCOMPARE(grey(t.metallic, 13), 255);
        QCOMPARE(QColor(sceneimage::load(t.emission).pixel(13, 8)), QColor(0, 255, 0));
        QCOMPARE(QColor(QRgb(sceneimage::load(t.image).pixel(2, 8) | 0xff000000)), QColor(Qt::red));
        QCOMPARE(t.occlusion.isEmpty(), format == "obj");
        if (format != "obj")
            QCOMPARE(grey(t.occlusion, 2), 0);
        QCOMPARE(t.alpha, TextureAlpha::Cut);
        QCOMPARE(t.cutoff, format == "obj" ? 0.5f : 0.4f);
        const SurfaceOpacity opacity(t);
        QCOMPARE(opacity.at({0.2f, 0.5f}), 0.0f);
        QCOMPARE(opacity.at({0.8f, 0.5f}), 1.0f);
    }

    // One picture for the colour and the glow: the glow has the picture's own
    // colours, not those of the colour it is tinted with.
    void aGlowThatIsTheColoursPictureStays_data() { everyFormatTakesThemAndBringsThemBack_data(); }
    void aGlowThatIsTheColoursPictureStays() {
        QFETCH(QString, format);
        for (const char *color : {"#00ff00", "#000000", "#ffffff"}) {
            Backend backend;
            make(&backend, "'image': 'red.png', 'emission': 'red.png'", {}, QString("'emission': 0.5, 'color': '%1'").arg(color));
            const QString folder = path("same-" + format + QString(color).mid(1));
            QVERIFY(QDir().mkpath(folder));
            const QString scene = folder + "/scene.omablend", file = folder + "/model." + format;
            QVERIFY(backend.saveAs(scene));
            QVERIFY(run({"export", scene, file}) && run({"import", file, folder + "/back.omablend"}));
            Backend back;
            QVERIFY(back.open(folder + "/back.omablend"));
            const SceneObject &object = back.objects().first();
            QVERIFY(std::abs(object.material.emission - 0.5f) < 1e-3f);
            // Of white they are the same with it and without.
            QCOMPARE(object.material.texture.emission.isEmpty(), QString(color) == "#ffffff");
            QCOMPARE(object.color.name(), QString(color));
        }
    }

    // glTF's packed picture: occlusion in red, roughness in green, metal in blue,
    // as large as the largest of them.
    void glTFHasThemInOne() {
        QVERIFY(halves(QColor(10, 10, 10), QColor(20, 20, 20), 8).save(path("small.png")));
        SceneTexture texture;
        texture.occlusion = path("small.png"), texture.metallic = path("right.png");
        const QImage joined = QImage::fromData(gltfJoinedImage(texture));
        QCOMPARE(joined.size(), QSize(16, 16));
        QCOMPARE(joined.pixelColor(1, 1), QColor(10, 255, 0));
        QCOMPARE(joined.pixelColor(14, 1), QColor(20, 255, 255));
        // One that can't be read is as if there were none.
        texture.metallic = path("missing.png");
        QCOMPARE(QImage::fromData(gltfJoinedImage(texture)).pixelColor(1, 1), QColor(10, 255, 255));
        texture.occlusion = path("missing.png");
        QVERIFY(gltfJoinedImage(texture).isEmpty());
    }

    // The colour a file has where nothing is to be seen is black here, and a
    // filter that mixes neighbours would show it as a rim.
    void coloursAreCarriedIntoWhatIsClear() {
        QImage leaf(33, 20, QImage::Format_RGBA8888);
        leaf.fill(QColor(0, 0, 0, 0));
        leaf.setPixelColor(30, 10, QColor(40, 200, 10, 255));
        QVERIFY(leaf.save(path("leaf.png")));
        const QImage spread = sceneimage::spread(path("leaf.png"));
        for (const QPoint at : {QPoint(29, 10), QPoint(0, 0), QPoint(32, 19), QPoint(30, 10)}) {
            const QColor color = spread.pixelColor(at);
            QCOMPARE(QColor(color.red(), color.green(), color.blue()), QColor(40, 200, 10));
            QCOMPARE(color.alpha(), at == QPoint(30, 10) ? 255 : 0);
        }
    }

    // Drawn by omablend itself: holes in the picture and in the shadow, metal,
    // glow, and shade that is only where the picture has it.
    void theQuickRenderShowsThem() {
        const auto drawn = [&](const QString &name, const QString &texture, const QString &fields, const QStringList &how = {}) {
            Backend backend;
            [&] { make(&backend, texture, {}, fields); }();
            if (name.endsWith("dark"))
                apply(backend, "[{'op': 'scene', 'halo': true, 'environment': {'kind': 'studio', 'strength': 0}}]");
            const QString scene = path(name + ".omablend"), image = path(name + ".png.png");
            QByteArray said;
            if (!backend.saveAs(scene) || !run(QStringList{"render", scene, image, "--size", "128x128"} + how, &said))
                qWarning() << said;
            return QImage(image);
        };
        const QImage cut = drawn("q-cut", "'image': 'cut.png'", "'color': '#ff0000'");
        if (cut.isNull())
            SKIP_WITHOUT_GPU("No GPU renderer.");
        const auto isRed = [](const std::array<float, 3> &c) { return c[0] > 2 * c[1] && c[0] > 0.05f; };
        QVERIFY(!isRed(mean(cut, 0.1, 0.1, 0.4, 0.9)));
        QVERIFY(isRed(mean(cut, 0.6, 0.1, 0.9, 0.9)));
        const QImage solid = drawn("q-solid", "'image': 'red.png'", "'color': '#ff0000'");
        QVERIFY(isRed(mean(solid, 0.1, 0.1, 0.4, 0.9)));

        const QImage glow = drawn("q-glow", "'emission': 'glow.png'", "'emission': 0.8, 'color': '#000000'");
        QVERIFY(mean(glow, 0.6, 0.1, 0.9, 0.9)[1] > 0.4f);
        QVERIFY(mean(glow, 0.1, 0.1, 0.4, 0.9)[1] < 0.15f);

        // The halo is round what glows alone, by a picture, by the image and by
        // itself.
        for (const QString &texture : {"'emission': 'glow.png'", "'image': 'glow.png'"}) {
            const QImage halo = drawn("q-halo", texture, "'emission': 4, 'color': '#ffffff'"), none = drawn("q-none", texture, "'emission': 0, 'color': '#ffffff'");
            const float beside = mean(halo, 0.45, 0.4, 0.48, 0.6)[1] - mean(none, 0.45, 0.4, 0.48, 0.6)[1], far = mean(halo, 0.03, 0.4, 0.06, 0.6)[1] - mean(none, 0.03, 0.4, 0.06, 0.6)[1];
            QVERIFY2(beside > 0.05 && beside > 5 * std::abs(far), qPrintable(QString("%1 %2 %3").arg(texture).arg(beside).arg(far)));
            // And the same in a traced render that is asked for one: in the dark, as
            // the two light a surface unlike, and with a picture as fine as the
            // render, as they blend the pixels of a coarse one unlike.
            if (!PathTrace::available())
                continue;
            const QString dark = "'emission': 4, 'color': '#ffffff'", fine = QString(texture).replace("glow.png", "fine.png");
            const float quick = mean(drawn("q-dark", fine, dark), 0.45, 0.4, 0.48, 0.6)[1],
                        traced = mean(drawn("t-dark", fine, dark, {"--traced", "--samples", "64"}), 0.45, 0.4, 0.48, 0.6)[1];
            QVERIFY2(quick > 0.05f && std::abs(traced - quick) < 0.3f * quick, qPrintable(QString("%1 traced %2 drawn %3").arg(texture).arg(traced).arg(quick)));
        }
        const QImage lamp = drawn("q-lamp", "'normal': 'missing.png'", "'emission': 4, 'color': '#ffffff', 'scale': [1, 1, 1]");
        QVERIFY(mean(lamp, 0.2, 0.45, 0.23, 0.55)[1] > mean(lamp, 0.01, 0.01, 0.04, 0.04)[1] + 0.05);

        const QImage shade = drawn("q-shade", "'occlusion': 'right.png'", "'metallic': 0");
        QVERIFY2(mean(shade, 0.1, 0.1, 0.4, 0.9)[1] < 0.8f * mean(shade, 0.6, 0.1, 0.9, 0.9)[1],
                 qPrintable(QString("%1 %2").arg(mean(shade, 0.1, 0.1, 0.4, 0.9)[1]).arg(mean(shade, 0.6, 0.1, 0.9, 0.9)[1])));

        const QImage metal = drawn("q-metal", "'metallic': 'right.png'", "'metallic': 1, 'roughness': 0.2, 'color': '#202020'"),
                     matte = drawn("q-matte", "'metallic': 'right.png'", "'metallic': 0, 'roughness': 0.2, 'color': '#202020'");
        const auto off = [&](double x0, double x1) {
            const auto a = mean(metal, x0, 0.1, x1, 0.9), b = mean(matte, x0, 0.1, x1, 0.9);
            return std::abs(a[0] - b[0]) + std::abs(a[1] - b[1]) + std::abs(a[2] - b[2]);
        };
        QVERIFY2(off(0.1, 0.4) < 0.003 && off(0.6, 0.9) > 0.01, qPrintable(QString("%1 %2").arg(off(0.1, 0.4)).arg(off(0.6, 0.9))));
    }

    // What glows behind a surface with holes has its halo round it there, as in
    // a traced render, and none from where the surface hides it.
    void aHaloIsSeenThroughHoles() {
        QImage bars(64, 64, QImage::Format_RGBA8888);
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                bars.setPixelColor(x, y, y < 8 || x < 8 ? QColor(20, 20, 20) : QColor(0, 0, 0, 0));
        QVERIFY(bars.save(path("bars.png")));
        QVERIFY(halves(QColor(20, 20, 20), QColor(20, 20, 20, 0), 64).save(path("half.png")));
        const auto beside = [&](const QString &texture, double x, const QStringList &how = {}) {
            Backend backend;
            [&] {
                make(&backend, texture, "{'op': 'scene', 'halo': true, 'background': '#000000', 'environment': {'kind': 'studio', 'strength': 0}}, "
                                        "{'op': 'add', 'kind': 'sphere', 'name': 'Lamp', 'position': [0, 0, -1], 'scale': 0.8, 'color': '#ffffff', 'emission': 4}");
            }();
            QByteArray said;
            const QString image = path("through.png");
            QFile::remove(image);
            if (!backend.saveAs(path("through.omablend")) || !run(QStringList{"render", path("through.omablend"), image, "--size", "256x256"} + how, &said))
                qWarning() << said;
            const QImage picture(image);
            return picture.isNull() ? -1.0f : mean(picture, x, 0.47, x + 0.03, 0.53)[1];
        };
        const QString fence = "'image': 'bars.png', 'alpha': 'cut'";
        const float quick = beside(fence, 0.72);
        if (quick < 0)
            SKIP_WITHOUT_GPU("No GPU renderer.");
        QVERIFY2(quick > 0.02f, qPrintable(QString::number(quick)));
        if (PathTrace::available()) {
            const float traced = beside(fence, 0.72, {"--traced", "--samples", "64"});
            QVERIFY2(std::abs(traced - quick) < 0.4f * traced, qPrintable(QString("%1 traced %2 drawn").arg(traced).arg(quick)));
        }
        // Half of it behind what is there: no halo on that side.
        const float hidden = beside("'image': 'half.png', 'alpha': 'cut'", 0.25), open = beside("'image': 'half.png', 'alpha': 'cut'", 0.72);
        QVERIFY2(hidden < 0.2f * open, qPrintable(QString("%1 and %2").arg(hidden).arg(open)));
    }
};

QTEST_MAIN(MapsTests)
#include "maps_tests.moc"
