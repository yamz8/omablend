// The traced render: light neither made nor lost where the answer is known
// exactly, the same light laws as the window's, glass, and the command with
// no display. Compared with Blender's Cycles by hand; see pathtrace.h.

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
#include "pictureregion.h"
#include "scenefile.h"
#include "sceneops.h"
#include "tracetime.h"

namespace {
QJsonArray ops(const char *text) {
    QByteArray json(text);
    json.replace('\'', '"');
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isArray())
        qFatal("Bad test JSON: %s", json.constData());
    return document.array();
}
bool apply(Backend &backend, const char *text, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, ops(text), &results, &why, &failedAt);
    if (error)
        *error = why;
    return ok;
}
float linear(int byte) {
    const float c = byte / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
// The mean light of the middle of a picture, green.
float middle(const QImage &image, int half = 4) {
    float sum = 0;
    int count = 0;
    for (int y = image.height() / 2 - half; y < image.height() / 2 + half; ++y)
        for (int x = image.width() / 2 - half; x < image.width() / 2 + half; ++x, ++count)
            sum += linear(qGreen(image.pixel(x, y)));
    return sum / count;
}
// Light 0.2 of full white from everywhere: whatever sends on all it gets,
// and makes none, can't be told from it.
constexpr int greyByte = 124;
const char *const eye = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 30}";
} // namespace

class PathTraceTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;
    QString m_grey;

    PathTrace::Result draw(Backend &backend, const Environment &environment, int samples = 64, bool transparent = false) {
        PathTrace::Settings settings;
        settings.size = {64, 48};
        settings.samples = samples;
        settings.denoise = false;
        settings.transparent = transparent;
        settings.background = QColor(10, 200, 30);
        SceneObject camera;
        for (const SceneObject &object : backend.objects())
            if (object.isCamera())
                camera = object;
        return PathTrace::render(backend.objects(), camera, environment, settings);
    }
    Environment grey(double strength = 1) const {
        Environment environment;
        environment.kind = "image";
        environment.image = m_grey;
        environment.strength = strength;
        return environment;
    }

private slots:
    // A part of the picture is that part of it, only finer: shrunk to the size
    // it has in the whole one, it is the same.
    void aRegionIsThatPartOfThePicture() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'Red', 'color': '#ff0000', 'position': [0.45, 0.3, 0], 'rotation': [0, 30, 0], 'scale': [0.6, 0.6, 0.6]},"
                                          "{'op': 'add', 'kind': 'sphere', 'name': 'Green', 'color': '#00ff00', 'position': [-0.5, -0.3, 0]}, ") + eye + "]"));
        PathTrace::Settings settings;
        settings.size = {160, 120};
        settings.samples = 64;
        settings.denoise = false;
        const SceneObject camera = backend.objects().last();
        const QImage whole = PathTrace::render(backend.objects(), camera, grey(), settings).image;
        const QRectF region(0.5, 0.25, 0.4, 0.3);
        PathTrace::Eye from = PathTrace::Eye::of(camera, backend.objects());
        from.region = region;
        settings.size = regionSize(region, {160, 120});
        QCOMPARE(settings.size, QSize(160, 90));
        const QImage part = PathTrace::render(PathTrace::SceneCopy::of(backend.objects(), grey()), from, settings).image;
        QCOMPARE(part.size(), settings.size);
        const QImage small = part.scaled(64, 36, Qt::IgnoreAspectRatio, Qt::SmoothTransformation), cut = whole.copy(80, 30, 64, 36);
        double off = 0;
        for (int y = 0; y < 36; ++y)
            for (int x = 0; x < 64; ++x)
                off += std::abs(qRed(small.pixel(x, y)) - qRed(cut.pixel(x, y))) + std::abs(qGreen(small.pixel(x, y)) - qGreen(cut.pixel(x, y)));
        off /= 64 * 36 * 2;
        QVERIFY2(off < 4, qPrintable(QString::number(off)));
    }

    void aRegionIsReadAndRefused() {
        QRectF region;
        QVERIFY(parseRegion("0.5, 0.25,0.2,0.2", &region));
        QCOMPARE(region, QRectF(0.5, 0.25, 0.2, 0.2));
        QVERIFY(parseRegion("0.6667,0,0.3334,1", &region) && region.right() <= 1);
        for (const char *wrong : {"", "0,0,1", "0,0,1,1,1", "0.5,0,0.6,1", "-0.1,0,0.5,0.5", "0,0,0,1", "a,0,1,1", "nan,0,1,1"})
            QVERIFY2(!parseRegion(wrong, &region), wrong);
    }

    void initTestCase() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QVERIFY(m_folder.isValid());
        m_grey = m_folder.filePath("grey.png");
        QImage image(32, 16, QImage::Format_RGB888);
        image.fill(QColor(greyByte, greyByte, greyByte));
        QVERIFY(image.save(m_grey));
    }

    void evenLightIsNeitherMadeNorLost_data() {
        QTest::addColumn<QByteArray>("look");
        QTest::newRow("matte") << QByteArray("'roughness': 1");
        QTest::newRow("plastic") << QByteArray("'roughness': 0.3");
        QTest::newRow("mirror") << QByteArray("'metallic': 1, 'roughness': 0");
        QTest::newRow("rough metal") << QByteArray("'metallic': 1, 'roughness': 1");
        QTest::newRow("glass") << QByteArray("'transmission': 1, 'roughness': 0");
        QTest::newRow("half glass") << QByteArray("'transmission': 0.5, 'roughness': 0.1");
    }
    void evenLightIsNeitherMadeNorLost() {
        QFETCH(QByteArray, look);
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'color': '#ffffff', 'shading': 'smooth', "
                                   + look + "}, " + eye + "]"));
        const float light = middle(draw(backend, grey(), 256).image, 6);
        const float expected = linear(greyByte);
        QVERIFY2(std::abs(light - expected) < 0.03f * expected, qPrintable(QString("%1, not %2").arg(light).arg(expected)));
    }

    // As lightlevel.h has it for the window's render: the surface's own colour
    // times the light, a sun's its strength and a lamp's over 1 + d² / 10.
    void lampsGiveTheLightTheWindowShows_data() {
        QTest::addColumn<QByteArray>("lamp");
        QTest::addColumn<float>("light");
        QTest::newRow("sun") << QByteArray("'kind': 'sun', 'position': [0, 0, 3], 'strength': 0.5") << 0.5f;
        QTest::newRow("point") << QByteArray("'kind': 'point', 'position': [0, 0, 3], 'strength': 0.8") << 0.8f / 1.9f;
        QTest::newRow("spot") << QByteArray("'kind': 'spot', 'position': [0, 0, 3], 'strength': 0.8") << 0.8f / 1.9f;
    }
    void lampsGiveTheLightTheWindowShows() {
        QFETCH(QByteArray, lamp);
        QFETCH(float, light);
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Card', 'scale': [4, 4, 0.1], 'position': [0, 0, -0.05], "
                               "'color': '#ffffff', 'roughness': 1}, {'op': 'add', 'name': 'Lamp', 'rotation': [0, 0, 0], "
                                   + lamp + "}, " + eye + "]"));
        const float seen = middle(draw(backend, grey(0)).image);
        QVERIFY2(std::abs(seen - light) < 0.04f * light, qPrintable(QString("%1, not %2").arg(seen).arg(light)));
    }

    void whatGlowsLightsWhatIsNear() {
        const char *const scene = "[{'op': 'add', 'kind': 'cube', 'name': 'Card', 'scale': [4, 4, 0.1], 'position': [0, 0, -0.05]},"
                                  "{'op': 'add', 'kind': 'cube', 'name': 'Tube', 'scale': [2, 0.2, 0.2], 'position': [0, 0.9, 0.3], 'emission': %1},"
                                  "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 20}]";
        Backend off, on;
        QVERIFY(apply(off, QString(scene).arg(0).toUtf8()));
        QVERIFY(apply(on, QString(scene).arg(3).toUtf8()));
        QCOMPARE(middle(draw(off, grey(0)).image), 0.0f);
        QVERIFY(middle(draw(on, grey(0)).image) > 0.02f);
    }

    // A wood ball's shadow is black with no other light; a glass one's isn't.
    void glassLetsLightThrough() {
        const char *const scene = "[{'op': 'add', 'kind': 'cube', 'name': 'Card', 'scale': [6, 6, 0.1], 'position': [0, 0, -0.05], 'color': '#ffffff', 'roughness': 1},"
                                  "{'op': 'add', 'kind': 'cube', 'name': 'Pane', 'scale': [1, 1, 0.1], 'position': [1.5, 0, 1.5], 'color': '#ffffff', 'transmission': %1, 'roughness': 0},"
                                  "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, 45, 0], 'strength': 0.5},"
                                  "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 15}]";
        Backend wood, glass;
        QVERIFY(apply(wood, QString(scene).arg(0).toUtf8()));
        QVERIFY(apply(glass, QString(scene).arg(1).toUtf8()));
        const float straight = 0.5f * std::sqrt(0.5f);
        QVERIFY(middle(draw(wood, grey(0)).image) < 0.02f);
        const float light = middle(draw(glass, grey(0)).image);
        QVERIFY2(light > 0.8f * straight && light < straight, qPrintable(QString::number(light)));
    }

    // A drinking glass in even light can't be told from it, shaded smooth over
    // its rim and its foot as well: no light is lost in its wall.
    void aThinGlassShadedSmoothIsClear() {
        for (const char *shading : {"auto", "smooth"}) {
            Backend backend;
            QVERIFY(apply(backend, QString("[{'op': 'lathe', 'name': 'Glass', 'profile': [[0, 0], [0.32, 0], [0.36, 1.1]], 'thickness': 0.025, 'segments': 40, 'position': [0, -0.55, 0],"
                                           "'color': '#ffffff', 'transmission': 1, 'roughness': 0, 'shading': '%1'}, %2]").arg(shading, eye).toUtf8()));
            const float light = middle(draw(backend, grey(), 256).image), all = linear(greyByte);
            QVERIFY2(std::abs(light - all) < 0.05f * all, qPrintable(QString("%1: %2 of %3").arg(shading).arg(light).arg(all)));
        }
    }

    // A ball of eight sides and five rings, shaded smooth unless told not to.
    static QByteArray coarseBall(const QByteArray &rest = "'shading': 'smooth'") {
        return "{'op': 'lathe', 'name': 'Ball', 'segments': 8, 'color': '#ffffff', 'roughness': 1, "
               "'profile': [[0, -1], [0.588, -0.809], [0.951, -0.309], [0.951, 0.309], [0.588, 0.809], [0, 1]], " + rest + "}";
    }

    // Lit from the side, a coarse ball's shade falls as a round one's does,
    // with no step where one triangle ends and the next begins.
    void shadeFallsSmoothlyOverACoarseBall_data() {
        QTest::addColumn<int>("row");
        for (const int row : {14, 20, 24, 30, 35})
            QTest::newRow(qPrintable(QString::number(row))) << row;
    }
    void shadeFallsSmoothlyOverACoarseBall() {
        QFETCH(int, row);
        Backend backend;
        QVERIFY(apply(backend, "[" + coarseBall() + ", {'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, -70, 0], 'strength': 0.6}, " + eye + "]"));
        const QImage image = draw(backend, grey(0), 256).image;
        // From the lit side to the dark one, over the ball and not its rim.
        const auto at = [&](int x) { return linear(qGreen(image.pixel(x, row))); };
        const int half = int(std::sqrt(20.0 * 20 - (row - 24) * (row - 24))) - 3;
        for (int x = 32 - half + 6; x < 32 + half; ++x)
            QVERIFY2(at(x + 1) < at(x) + 0.015f && at(x + 1) > at(x) - 0.06f,
                     qPrintable(QString("%1 to %2 at %3").arg(at(x)).arg(at(x + 1)).arg(x)));
        QVERIFY(at(32 - half + 6) > 0.3f);
        QCOMPARE(at(32 + half), 0.0f);
    }

    // Shaded flat, every side is one tone, and one turned away gets nothing.
    void aFlatFaceKeepsItsOneTone() {
        Backend backend;
        QVERIFY(apply(backend, "[" + coarseBall("'shading': 'flat', 'rotation': [0, 22.5, 0]")
                                   + ", {'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, -91, 0], 'strength': 0.6}, " + eye + "]"));
        const QImage image = draw(backend, grey(0)).image;
        for (int x = 28; x < 36; ++x)
            QCOMPARE(qGreen(image.pixel(x, 24)), 0);
    }

    // The round surface a coarse ball stands for reaches through a wall that
    // is this close to it, and the light beyond the wall mustn't come in.
    void noLightLeaksThroughAWallTheBallTouches() {
        Backend backend;
        QVERIFY(apply(backend, "[" + coarseBall("'shading': 'smooth', 'rotation': [0, 22.5, 0]")
                                   + ", {'op': 'add', 'kind': 'cube', 'name': 'Room', 'position': [-1.091, 0, 0], 'scale': [4, 4, 4], 'color': '#ffffff'},"
                                     "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, 90, 0], 'strength': 5},"
                                     "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0.9, 0, 1.6], 'rotation': [0, 3, 0], 'fov': 50}]"));
        const QImage image = draw(backend, grey(4), 256).image;
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x)
                QCOMPARE(image.pixel(x, y) & 0xffffff, 0u);
    }

    // A sheet has nothing between its lit side and its dark one.
    void noLightLeaksThroughARoundedSheet() {
        Backend backend;
        QVERIFY(apply(backend, QByteArray("[{'op': 'lathe', 'name': 'Tube', 'segments': 8, 'shading': 'smooth', 'color': '#ffffff',"
                                          "'profile': [[1, -3], [1, 3]]},"
                                          "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, 180, 0], 'strength': 5}, ") + eye + "]"));
        const QImage image = draw(backend, grey(0), 256).image;
        for (int x = 20; x < 44; ++x)
            QCOMPARE(image.pixel(x, 24) & 0xffffff, 0u);
    }

    void theBackgroundStaysExact() {
        Backend backend;
        QVERIFY(apply(backend, QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, ") + eye + "]"));
        const PathTrace::Result plain = draw(backend, grey(), 8);
        QCOMPARE(plain.image.size(), QSize(64, 48));
        QCOMPARE(plain.image.pixelColor(0, 0), QColor(10, 200, 30));
        QCOMPARE(plain.samples, 8);
        QCOMPARE(qAlpha(draw(backend, grey(), 8, true).image.pixel(0, 0)), 0);
        QCOMPARE(qAlpha(draw(backend, grey(), 8, true).image.pixel(32, 24)), 255);
    }

    void theSamePictureTwice() {
        Backend backend;
        QVERIFY(apply(backend, QByteArray("[{'op': 'add', 'kind': 'torus', 'name': 'Ring'}, ") + eye + "]"));
        QCOMPARE(draw(backend, grey(), 8).image, draw(backend, grey(), 8).image);
    }

    void aNegativeAnswerStopsIt() {
        Backend backend;
        QVERIFY(apply(backend, QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, ") + eye + "]"));
        PathTrace::Settings settings;
        settings.size = {32, 32};
        QVERIFY(PathTrace::render(backend.objects(), backend.objects().last(), grey(), settings,
                                  [](int done, int) { return done < 4; }).image.isNull());
    }

    void glassIsKeptInTheFile() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Block', 'transmission': 0.75, 'ior': 1.33}, {'op': 'add', 'kind': 'sun', 'name': 'Sun'}]"));
        const QString path = m_folder.filePath("glass.omablend");
        QVERIFY(backend.saveAs(path));
        Backend again;
        QVERIFY(again.open(path));
        QCOMPARE(again.objects().first().material.transmission, 0.75f);
        QCOMPARE(again.objects().first().material.ior, 1.33f);
        QString error;
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Block', 'ior': 9}]", &error));
        QVERIFY2(error.contains("ior"), qPrintable(error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Sun', 'transmission': 1}]", &error));
        QVERIFY2(error.contains("transmission"), qPrintable(error));
    }

    // The command, with no display to draw on.
    void whatIsLeftIsToldNowAndAgain() {
        // 100 samples of half a second, after two to make it ready.
        TraceTelling one(1, 100, 0, true);
        one.begins(0);
        QVERIFY(one.sampled(0, 2).isEmpty());
        QVERIFY(one.left(2) < 0);
        QVERIFY(one.sampled(1, 2.5).isEmpty());
        QCOMPARE(one.sampled(2, 3), QString("Traced 2 of 100 samples, about 49 s left: an estimate, without the denoising"));
        QVERIFY(one.sampled(4, 4).isEmpty());
        QCOMPARE(one.sampled(14, 9), QString("Traced 14 of 100 samples, about 43 s left"));
        // One that is soon done is made in silence.
        TraceTelling quick(1, 10, 0, true);
        quick.begins(0);
        quick.sampled(0, 0);
        QVERIFY(quick.sampled(2, 1).isEmpty());

        // Ten pictures of 2 + 50 s and 3 s of denoising, which the first one shows.
        TraceTelling many(10, 100, 0, true);
        many.begins(0);
        many.sampled(0, 2);
        QVERIFY(many.sampled(2, 3).startsWith("Traced 2 of 100 samples of picture 1 of 10, about 8 min 37 s left for them all: an estimate"));
        many.sampled(96, 50);
        many.ends(55);
        QCOMPARE(many.left(55), 9 * 55.0);
        many.begins(55);
        many.sampled(0, 57);
        many.sampled(10, 62);
        QCOMPARE(many.left(62), 45 + 3 + 8 * 55.0);
        for (int i = 1; i < 10; ++i)
            many.ends(55 * i + 55), many.begins(55 * i + 55);
        // A limit in seconds is as long as a picture takes at most.
        TraceTelling limited(3, 65536, 20, false);
        limited.begins(0);
        limited.sampled(0, 0);
        QCOMPARE(limited.sampled(4, 2), QString("Traced 4 samples of picture 1 of 3, about 58 s left for them all: an estimate"));
        QCOMPARE((TraceCost{0.5, 3}.picture(100, 0)), 53.0);
        QCOMPARE((TraceCost{0.5, 3}.picture(100, 10)), 13.0);
    }

    void theEstimateWritesNothing() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty() || !PathTrace::available())
            QSKIP("There is no program that traces.");
        Backend backend;
        QVERIFY(apply(backend, QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, ") + eye + ", {'op': 'scene', 'first': 1, 'last': 9}]"));
        const QString scene = m_folder.filePath("long.omablend"), folder = m_folder.filePath("none");
        QVERIFY(backend.saveAs(scene));
        const auto run = [&](const QStringList &arguments, QByteArray *out) {
            QProcess process;
            process.start(program, QStringList{"render", scene, folder + "/out.png", "--size", "64x48"} + arguments);
            process.waitForFinished();
            *out = process.exitCode() ? process.readAllStandardError() : process.readAllStandardOutput();
            return process.exitCode();
        };
        QByteArray out;
        QCOMPARE(run({"--traced", "--estimate", "--frames", "--samples", "500", "--json"}, &out), 0);
        const QJsonObject said = QJsonDocument::fromJson(out).object().value("estimate").toObject();
        QCOMPARE(said.value("pictures").toInt(), 9);
        QCOMPARE(said.value("samples").toInt(), 500);
        QCOMPARE(said.value("fromFrames").toArray(), (QJsonArray{1, 5, 9}));
        QVERIFY(said.value("seconds").toDouble() > 0 && said.value("seconds").toDouble() < 3600);
        QVERIFY(!QFileInfo::exists(folder));
        QCOMPARE(run({"--traced", "--estimate", "--seconds", "1"}, &out), 0);
        QVERIFY2(out.startsWith("About ") && out.contains("an estimate"), out.constData());
        QCOMPARE(run({"--estimate"}, &out), 1);
        QVERIFY2(out.contains("--traced"), out.constData());
    }

    void theCommandNeedsNoDisplay() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND doesn't say where the built program is.");
        Backend backend;
        QVERIFY(apply(backend, QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, ") + eye + "]"));
        const QString scene = m_folder.filePath("cube.omablend"), png = m_folder.filePath("cube.png");
        QVERIFY(backend.saveAs(scene));
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.remove("DISPLAY");
        environment.remove("WAYLAND_DISPLAY");
        const auto run = [&](const QStringList &arguments, QByteArray *out) {
            QProcess process;
            process.setProcessEnvironment(environment);
            process.start(program, QStringList{"render", scene, png, "--size", "64x48", "--json"} + arguments);
            process.waitForFinished();
            *out = process.readAllStandardOutput() + process.readAllStandardError();
            return process.exitCode();
        };
        QByteArray out;
        QCOMPARE(run({"--traced", "--samples", "4"}, &out), 0);
        const QJsonObject traced = QJsonDocument::fromJson(out).object().value("traced").toObject();
        QCOMPARE(traced.value("samples").toInt(), 4);
        QCOMPARE(QImage(png).size(), QSize(64, 48));
        QCOMPARE(run({"--samples", "4"}, &out), 1);
        QVERIFY2(out.contains("--traced"), out.constData());
        QCOMPARE(run({"--traced", "--samples", "0"}, &out), 1);
        // A part of the picture, from a camera that isn't the active one.
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'camera', 'name': 'Side', 'position': [4, 0, 0], 'lookAt': [0, 0, 0]}]"));
        QVERIFY(backend.save());
        QCOMPARE(run({"--traced", "--samples", "4", "--camera", "Side", "--region", "0.25,0,0.25,0.5"}, &out), 0);
        const QJsonObject part = QJsonDocument::fromJson(out).object();
        QCOMPARE(part.value("camera").toString(), QString("Side"));
        QCOMPARE(part.value("detail").toDouble(), 2.0);
        QCOMPARE(QImage(png).size(), QSize(32, 48));
        QCOMPARE(run({"--traced", "--region", "0.5,0,0.6,1"}, &out), 1);
        QVERIFY2(out.contains("--region"), out.constData());
        QCOMPARE(run({"--traced", "--camera", "Cube"}, &out), 1);
        QCOMPARE(run({"--traced", "--camera", "Nobody"}, &out), 1);
        // The camera named is the one, whatever the scene cuts to, for the
        // frames of a list as well; without it the cuts are followed.
        QVERIFY(apply(backend, "[{'op': 'scene', 'first': 1, 'last': 20}, {'op': 'add', 'kind': 'camera', 'name': 'Top', 'position': [0, 4, 0.1], 'lookAt': [0, 0, 0]},"
                               " {'op': 'key', 'object': 'Side', 'channel': 'active', 'frame': 1}, {'op': 'key', 'object': 'Top', 'channel': 'active', 'frame': 10}]"));
        QVERIFY(backend.save());
        const QString second = m_folder.filePath("cube-0012.png");
        QCOMPARE(run({"--traced", "--samples", "4", "--frames", "2,12", "--region", "0.25,0,0.25,0.5"}, &out), 0);
        QJsonObject cut = QJsonDocument::fromJson(out.left(out.lastIndexOf('}') + 1)).object();
        QCOMPARE(cut.value("cameras").toArray(), (QJsonArray{"Side", "Top"}));
        QVERIFY(!cut.contains("cutsPassedOver"));
        QCOMPARE(cut.value("rendered").toArray(), (QJsonArray{2, 12}));
        QCOMPARE(cut.value("detail").toDouble(), 2.0);
        QCOMPARE(QImage(second).size(), QSize(32, 48));
        const QImage fromTop(second);
        QCOMPARE(run({"--traced", "--samples", "4", "--frames", "2,12", "--region", "0.25,0,0.25,0.5", "--camera", "Side"}, &out), 0);
        cut = QJsonDocument::fromJson(out.left(out.lastIndexOf('}') + 1)).object();
        QCOMPARE(cut.value("camera").toString(), QString("Side"));
        QVERIFY(!cut.contains("cameras"));
        QCOMPARE(cut.value("cutsPassedOver").toInt(), 2);
        QCOMPARE(QImage(second), QImage(m_folder.filePath("cube-0002.png")));
        QVERIFY(QImage(second) != fromTop);
        QCOMPARE(run({"--traced", "--samples", "4", "--frame", "12"}, &out), 0);
        QCOMPARE(QJsonDocument::fromJson(out.left(out.lastIndexOf('}') + 1)).object().value("camera").toString(), QString("Top"));
    }
};

QTEST_GUILESS_MAIN(PathTraceTests)
#include "pathtrace_tests.moc"
