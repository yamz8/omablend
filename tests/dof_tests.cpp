// Depth of field: the camera's focus and blur in the file, in edit, in the
// Backend and in describe; the circle of confusion; and the lens's points
// and the averaging of the frames drawn through them, on made-up images.
// Nothing here draws: the renders are looked at by eye (see skill.md).

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QTest>
#include <QVector2D>
#include <QVector3D>
#include <memory>
#include <cmath>
#include <limits>

#include "backend.h"
#include "depthoffield.h"
#include "describe.h"
#include "qmltypes.h"
#include "sceneops.h"
#include "scenefile.h"

namespace {
QJsonArray ops(const char *text) {
    QByteArray json(text);
    json.replace('\'', '"');
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("Bad test JSON: %s in %s", qPrintable(error.errorString()), json.constData());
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

const SceneObject *named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return &object;
    return nullptr;
}

// A camera at the origin looking down -Z, a ball 4 ahead and one 10 ahead.
const char *const stage = "["
    "{'op': 'add', 'kind': 'sphere', 'name': 'Near', 'position': [0, 0, -4]},"
    "{'op': 'add', 'kind': 'sphere', 'name': 'Far', 'position': [1, 0, -10]},"
    "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 0], 'rotation': [0, 0, 0]}]";

QByteArray fileWith(const char *camera) {
    QByteArray json = QByteArray("{'format': 'omablend', 'version': 2, 'objects': [{'name': 'Camera', 'kind': 'camera', "
                                 "'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', "
                                 "'camera': ") + camera + "}]}";
    json.replace('\'', '"');
    return json;
}

QImage filled(QRgb colour, QImage::Format format = QImage::Format_ARGB32_Premultiplied) {
    QImage image(4, 2, format);
    image.fill(QColor::fromRgba(colour));
    return image;
}
} // namespace

class DepthOfFieldTests : public QObject {
    Q_OBJECT

private slots:
    void fileRoundTrip() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 4.25, 'blur': 0.5}]"));
        const QByteArray json = sceneToJson(backend.storedObjects());
        QVERIFY(json.contains("\"focus\": 4.25"));
        QVERIFY(json.contains("\"blur\": 0.5"));
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(json, &read, &error));
        QCOMPARE(read[2].focus, 4.25f);
        QCOMPARE(read[2].blur, 0.5f);
        QCOMPARE(sceneToJson(read), json);
    }

    void defaultsWriteNothing() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        const QByteArray json = sceneToJson(backend.storedObjects());
        QVERIFY(!json.contains("focus"));
        QVERIFY(!json.contains("blur"));
        // A camera opened from a file without them has neither.
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(fileWith("{'fov': 40}"), &read, &error));
        QCOMPARE(read[0].focus, 0.0f);
        QCOMPARE(read[0].blur, 0.0f);
        // Blur turned off again writes nothing, the focus it had stays.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 3, 'blur': 1}, "
                               "{'op': 'set', 'object': 'Camera', 'blur': 0}]"));
        const QByteArray off = sceneToJson(backend.storedObjects());
        QVERIFY(!off.contains("blur"));
        QVERIFY(off.contains("\"focus\": 3"));
    }

    void fileValidation() {
        QVector<SceneObject> read;
        SceneError error;
        for (const char *bad : {"{'focus': 0}", "{'focus': -1}", "{'focus': 20000}", "{'focus': 'far'}", "{'blur': -0.1}",
                                "{'blur': 11}", "{'blur': true}"})
            QVERIFY2(!sceneFromJson(fileWith(bad), &read, &error), bad);
        QVERIFY(sceneFromJson(fileWith("{'focus': 0.05, 'blur': 10}"), &read, &error));
        // A light has no lens.
        QByteArray light("{'format': 'omablend', 'version': 2, 'objects': [{'name': 'Sun', 'kind': 'sun', "
                         "'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', "
                         "'camera': {'blur': 1}}]}");
        light.replace('\'', '"');
        QVERIFY(!sceneFromJson(light, &read, &error));
    }

    void editFocusEveryWay() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        const auto focus = [&] { return named(backend.storedObjects(), "Camera")->focus; };
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 2.5}]"));
        QCOMPARE(focus(), 2.5f);
        // A name, an index and a point: each turned into its depth along
        // the view, the middle of an object's bounds for an object.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 'Far'}]"));
        QCOMPARE(focus(), 10.0f);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': {'object': 0}}]"));
        QCOMPARE(focus(), 4.0f);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': [3, 2, -6]}]"));
        QCOMPARE(focus(), 6.0f);
        // add takes them too, after the camera is placed and turned.
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'camera', 'name': 'Second', 'position': [0, 0, 6], "
                               "'lookAt': 'Near', 'focus': 'Near', 'blur': 0.3}]"));
        QVERIFY(std::abs(named(backend.storedObjects(), "Second")->focus - 10.0f) < 1e-4f);
        QCOMPARE(named(backend.storedObjects(), "Second")->blur, 0.3f);
    }

    void editValidation() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        QString error;
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 0}]", &error));
        QVERIFY2(error.contains("focus"), qPrintable(error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'blur': 12}]", &error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Near', 'blur': 1}]", &error));
        QVERIFY2(error.contains("for cameras"), qPrintable(error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 'Nowhere'}]", &error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': [0, 0, 5]}]", &error));
        QVERIFY2(error.contains("not in front"), qPrintable(error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 'Camera'}]", &error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': {'object': 0, 'extra': 1}}]", &error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': true}]", &error));
    }

    void blurWithoutFocusFocusesOnTheMiddle() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        const int camera = named(backend.storedObjects(), "Camera")->id;
        backend.setBlur({camera}, 0.5);
        // The ray through the middle meets Near's front, half a unit short
        // of its middle.
        QVERIFY(std::abs(named(backend.storedObjects(), "Camera")->focus - 3.5f) < 1e-3f);
        QCOMPARE(named(backend.storedObjects(), "Camera")->blur, 0.5f);
        // One step: undo takes both back.
        backend.undo();
        QCOMPARE(named(backend.storedObjects(), "Camera")->focus, 0.0f);
        QCOMPARE(named(backend.storedObjects(), "Camera")->blur, 0.0f);
        // Clamped to the range.
        backend.setBlur({camera}, 99);
        QCOMPARE(named(backend.storedObjects(), "Camera")->blur, float(maxBlur));
        backend.setFocus({camera}, -3);
        QCOMPARE(named(backend.storedObjects(), "Camera")->focus, float(minFocus));
    }

    void focusOnObject() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        const int camera = named(backend.storedObjects(), "Camera")->id;
        const int far = named(backend.storedObjects(), "Far")->id;
        QVERIFY(backend.focusOn(camera, far));
        QCOMPARE(named(backend.storedObjects(), "Camera")->focus, 10.0f);
        // Not on itself, nor on what is behind.
        QVERIFY(!backend.focusOn(camera, camera));
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0, 0, 3]}]"));
        QVERIFY(!backend.focusOn(camera, named(backend.storedObjects(), "Behind")->id));
        QCOMPARE(named(backend.storedObjects(), "Camera")->focus, 10.0f);
    }

    void autoFocusFallsBack() {
        QVector<SceneObject> objects;
        SceneObject camera;
        camera.kind = cameraKind;
        // Nothing at all: five ahead.
        QCOMPARE(autoFocus(objects, camera), 5.0);
        // Nothing in the middle: the middle of what is in front.
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'position': [3, 0, -8]}, "
                               "{'op': 'add', 'kind': 'camera', 'position': [0, 0, 0], 'rotation': [0, 0, 0]}]"));
        QCOMPARE(autoFocus(backend.storedObjects(), backend.storedObjects()[1]), 8.0);
    }

    void circleOfConfusion_data() {
        QTest::addColumn<double>("blur");
        QTest::addColumn<double>("focus");
        QTest::addColumn<double>("fov");
        QTest::addColumn<double>("depth");
        QTest::addColumn<double>("expected");
        const double t50 = std::tan(25 * M_PI / 180);
        QTest::newRow("at focus") << 0.5 << 5.0 << 50.0 << 5.0 << 0.0;
        QTest::newRow("twice as far") << 0.5 << 5.0 << 50.0 << 10.0 << 0.5 * 5 / (2 * 10 * 5 * t50);
        QTest::newRow("half as far") << 0.5 << 5.0 << 50.0 << 2.5 << 0.5 * 2.5 / (2 * 2.5 * 5 * t50);
        QTest::newRow("narrower lens") << 1.0 << 5.0 << 25.0 << 10.0 << 1.0 * 5 / (2 * 10 * 5 * std::tan(12.5 * M_PI / 180));
        QTest::newRow("off") << 0.0 << 5.0 << 50.0 << 10.0 << 0.0;
    }
    void circleOfConfusion() {
        QFETCH(double, blur);
        QFETCH(double, focus);
        QFETCH(double, fov);
        QFETCH(double, depth);
        QFETCH(double, expected);
        QVERIFY(std::abs(::circleOfConfusion(blur, focus, fov, depth) - expected) < 1e-12);
    }

    void namedValuesHold() {
        // What the docs promise: blur 0.5 at 5 units and 50 degrees blurs
        // what is twice as far over 5.4% of the height, and 1 doubles it.
        QVERIFY(std::abs(::circleOfConfusion(0.5, 5, 50, 10) - 0.0536) < 0.0005);
        QVERIFY(std::abs(::circleOfConfusion(1, 5, 50, 10) - 2 * ::circleOfConfusion(0.5, 5, 50, 10)) < 1e-12);
        // The horizon is blurred by blur / (2 focus tan(fov / 2)).
        QVERIFY(std::abs(::circleOfConfusion(0.5, 5, 50, 1e12) - 0.5 / (10 * std::tan(25 * M_PI / 180))) < 1e-9);
    }

    void sharpRangeMeetsTheCircle() {
        const SharpRange range = sharpRange(0.5, 5, 50);
        QVERIFY(range.near < 5 && range.far > 5);
        QVERIFY(std::abs(::circleOfConfusion(0.5, 5, 50, range.near) - sharpCircle) < 1e-12);
        QVERIFY(std::abs(::circleOfConfusion(0.5, 5, 50, range.far) - sharpCircle) < 1e-12);
        // A tiny lens is sharp to the horizon.
        QVERIFY(std::isinf(sharpRange(0.001, 5, 50).far));
    }

    void lensSamplesCoverTheDisc() {
        for (int count : {minSamples, 42, 128, maxSamples}) {
            const QVector<QPointF> points = lensSamples(count);
            QCOMPARE(points.size(), count);
            QPointF mean;
            int inner = 0;
            double closest = std::numeric_limits<double>::max();
            for (int i = 0; i < count; ++i) {
                const double radius = std::hypot(points[i].x(), points[i].y());
                QVERIFY(radius <= 1.05);
                mean += points[i];
                inner += radius <= std::sqrt(0.5);
                for (int j = 0; j < i; ++j)
                    closest = std::min(closest, std::hypot(points[i].x() - points[j].x(), points[i].y() - points[j].y()));
            }
            // Centred, half of them in the inner half of the area, and no
            // two much closer than an even spread would put them (an
            // even spread of N over the disc is about sqrt(π / N) apart).
            QVERIFY(std::hypot(mean.x(), mean.y()) / count < 1e-9);
            QVERIFY(std::abs(inner - count / 2) <= 1);
            QVERIFY2(closest > 0.5 * std::sqrt(M_PI / count), qPrintable(QString::number(closest)));
        }
        QCOMPARE(lensSamples(64), lensSamples(64));
    }

    void sampleCount() {
        QCOMPARE(samplesFor(0), minSamples);
        QCOMPARE(samplesFor(5), minSamples);
        // About three pixels between copies: N = π D² / 36.
        QCOMPARE(samplesFor(30), int(std::ceil(M_PI * 900 / 36)));
        QCOMPARE(samplesFor(1000), maxSamples);
    }

    void averagingKeepsWhatNeverChanges() {
        LensAccumulator accumulator;
        QCOMPARE(accumulator.result(), QImage());
        QImage frame = filled(qRgba(64, 64, 64, 255));
        frame.setPixel(1, 0, qRgba(10, 20, 30, 255));
        // A half-clear pixel, premultiplied.
        frame.setPixel(2, 0, qPremultiply(qRgba(200, 100, 50, 128)));
        frame.setPixel(3, 0, 0);
        for (int i = 0; i < 7; ++i)
            accumulator.add(frame);
        const QImage result = accumulator.result().convertToFormat(QImage::Format_ARGB32_Premultiplied);
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 4; ++x)
                QCOMPARE(result.pixel(x, y), frame.pixel(x, y));
    }

    void averagingIsInLinearLight() {
        LensAccumulator accumulator;
        accumulator.add(filled(qRgba(0, 0, 0, 255)));
        accumulator.add(filled(qRgba(255, 255, 255, 255), QImage::Format_RGBA8888_Premultiplied));
        // Half the light of white is 188 in sRGB, not 128.
        const QRgb pixel = accumulator.result().pixel(0, 0);
        QCOMPARE(qRed(pixel), 188);
        QCOMPARE(qGreen(pixel), 188);
        QCOMPARE(qAlpha(pixel), 255);
    }

    void averagingWeighsByAlpha() {
        // Red over clear, half the frames each: half covered, and still
        // fully red, no dark fringe from the clear frames' black.
        LensAccumulator accumulator;
        accumulator.add(filled(qRgba(255, 0, 0, 255)));
        accumulator.add(filled(0));
        const QImage result = accumulator.result();
        QCOMPARE(result.format(), QImage::Format_RGBA8888);
        const QRgb pixel = result.pixel(0, 0);
        QCOMPARE(qAlpha(pixel), 128);
        QCOMPARE(qRed(pixel), 255);
        QCOMPARE(qGreen(pixel), 0);
        // A frame of another size is fitted to the first's.
        accumulator.add(QImage(8, 4, QImage::Format_ARGB32_Premultiplied));
        QCOMPARE(accumulator.result().size(), QSize(4, 2));
    }

    void lensPlanFollowsTheBlur() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'scale': [20, 1, 20], 'position': [0, -1, -6]}]"));
        QVERIFY(apply(backend, stage));
        const SceneObject camera = *named(backend.storedObjects(), "Camera");
        QVERIFY(!lensPlan(backend.storedObjects(), camera, 720).active());
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 'Near', 'blur': 0.2}]"));
        const SceneObject gentle = *named(backend.storedObjects(), "Camera");
        const LensPlan plan = lensPlan(backend.storedObjects(), gentle, 360);
        QVERIFY(plan.active());
        QCOMPARE(plan.focus, 4.0);
        QVERIFY(std::abs(plan.radius - 0.1) < 1e-6);
        // More blur, or more pixels, more frames.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'blur': 1}]"));
        const SceneObject strong = *named(backend.storedObjects(), "Camera");
        QVERIFY(lensPlan(backend.storedObjects(), strong, 360).samples.size() > plan.samples.size());
        QVERIFY(lensPlan(backend.storedObjects(), gentle, 1080).samples.size() > plan.samples.size());
        // The widest blur in view: Far at 10 is the farthest thing seen,
        // the plane's near edge in view the nearest.
        const double widest = widestBlur(backend.storedObjects(), strong, 4, 1000);
        QVERIFY(widest >= ::circleOfConfusion(1, 4, 50, 10.5) * 1000);
    }

    void describeSaysWhatIsSharp() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 'Near', 'blur': 0.5}]"));
        const QJsonObject description = describeScene(backend.storedObjects(), backend.timing(), 1, "scene.omablend");
        const QJsonObject depth = description.value("camera").toObject().value("depthOfField").toObject();
        QCOMPARE(depth.value("focus").toDouble(), 4.0);
        QCOMPARE(depth.value("focusSet").toBool(), true);
        QCOMPARE(depth.value("atFocus").toArray().size(), 1);
        QCOMPARE(depth.value("atFocus").toArray()[0].toObject().value("name").toString(), QString("Near"));
        const QJsonArray sharp = depth.value("sharp").toArray();
        QVERIFY(sharp[0].toDouble() < 4 && sharp[1].toDouble() > 4);
        QVERIFY(std::abs(sharp[0].toDouble() - sharpRange(0.5, 4, 50).near) < 0.01);
        for (const QJsonValue &warning : description.value("warnings").toArray())
            QVERIFY(warning.toObject().value("code").toString() != "nothing-in-focus");
        // Each camera's own entry has them too.
        const QJsonObject entry = description.value("objects").toArray()[2].toObject().value("camera").toObject();
        QCOMPARE(entry.value("focus").toDouble(), 4.0);
        QCOMPARE(entry.value("blur").toDouble(), 0.5);
        const QString text = describeText(description);
        QVERIFY2(text.contains("depth of field: blur 0.5, focus 4 (on Near [0])"), qPrintable(text));

        // Focused where nothing is: warned.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 0.5, 'blur': 2}]"));
        const QJsonObject lost = describeScene(backend.storedObjects(), backend.timing(), 1, "scene.omablend");
        bool warned = false;
        for (const QJsonValue &warning : lost.value("warnings").toArray())
            warned |= warning.toObject().value("code").toString() == "nothing-in-focus";
        QVERIFY(warned);
        // No blur, no depth of field said.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'blur': 0}]"));
        QVERIFY(!describeScene(backend.storedObjects(), backend.timing(), 1, "s").value("camera").toObject().contains("depthOfField"));
    }

    void focusPullIsKeyed() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        QString error;
        QVERIFY2(apply(backend, "[{'op': 'key', 'object': 'Camera', 'channel': 'focus', 'keys': "
                                "[{'frame': 1, 'value': 4, 'ease': 'linear'}, {'frame': 21, 'value': 10}]}, "
                                "{'op': 'key', 'object': 'Camera', 'channel': 'blur', 'frame': 1, 'value': 0.5}]", &error),
                 qPrintable(error));
        backend.setCurrentFrame(11);
        QCOMPARE(named(backend.objects(), "Camera")->focus, 7.0f);
        QCOMPARE(named(backend.objects(), "Camera")->blur, 0.5f);
        // In the file, and back.
        const QByteArray json = sceneToJson(backend.storedObjects(), {}, backend.timing());
        QVERIFY(json.contains("\"channel\": \"focus\""));
        QVector<SceneObject> read;
        SceneError fileError;
        QVERIFY(sceneFromJson(json, &read, &fileError));
        QCOMPARE(sceneToJson(read, {}, backend.timing()), json);
        // A key out of range is refused, in edit and in the file.
        QVERIFY(!apply(backend, "[{'op': 'key', 'object': 'Camera', 'channel': 'focus', 'frame': 30, 'value': 0}]", &error));
        QVERIFY(!apply(backend, "[{'op': 'key', 'object': 'Near', 'channel': 'focus', 'frame': 30, 'value': 3}]", &error));
        QByteArray bad = json;
        bad.replace("\"value\": 10", "\"value\": 0");
        QVERIFY(!sceneFromJson(bad, &read, &fileError));
        // With keys, set takes a frame, as fov does.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 'Far', 'frame': 21}]"));
        backend.setCurrentFrame(21);
        QCOMPARE(named(backend.objects(), "Camera")->focus, 10.0f);
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 3}]", &error));
    }

    void theRenderSceneShearsTheLens() {
        registerQmlTypes();
        Backend backend;
        QVERIFY(apply(backend, stage));
        QQmlEngine engine;
        QQmlComponent component(&engine, QUrl("qrc:/RenderScene.qml"));
        std::unique_ptr<QObject> view(component.createWithInitialProperties(
            {{"objects", QVariant::fromValue(&backend)}, {"width", 640}, {"height", 360}}));
        QVERIFY2(view, qPrintable(component.errorString()));
        // Off, the plain camera, as before.
        QObject *plain = view->property("camera").value<QObject *>();
        QVERIFY(plain && QString(plain->metaObject()->className()).contains("PerspectiveCamera"));
        view->setProperty("lensOn", true);
        view->setProperty("lensFocus", 4.0);
        view->setProperty("lensShift", QVector2D(0.1f, -0.05f));
        QObject *lens = view->property("camera").value<QObject *>();
        QVERIFY(lens && QString(lens->metaObject()->className()).contains("FrustumCamera"));
        // The eye moved across the view, and the window at the near plane
        // (0.05 ahead) slid back by as much as the move is there at the
        // focus: shift × near / focus.
        QCOMPARE(lens->property("position").value<QVector3D>(), QVector3D(0.1f, -0.05f, 0));
        const double half = 0.05 * std::tan(25 * M_PI / 180), wide = half * 640 / 360;
        const auto near = [&](const char *name, double expected) {
            return std::abs(lens->property(name).toDouble() - expected) < 1e-6;
        };
        QVERIFY(near("left", -wide - 0.1 * 0.05 / 4));
        QVERIFY(near("right", wide - 0.1 * 0.05 / 4));
        QVERIFY(near("bottom", -half + 0.05 * 0.05 / 4));
        QVERIFY(near("top", half + 0.05 * 0.05 / 4));
        view->setProperty("lensOn", false);
        QCOMPARE(view->property("camera").value<QObject *>(), plain);
    }

    void keyingAnUnsetFocusKeysTheOneRendered() {
        Backend backend;
        QVERIFY(apply(backend, stage));
        backend.select(named(backend.storedObjects(), "Camera")->id);
        QVERIFY(backend.insertKey("focus"));
        const Track *track = trackFor(named(backend.storedObjects(), "Camera")->tracks, Channel::Focus);
        QVERIFY(track);
        QVERIFY(std::abs(track->keys[0].value.x() - 3.5f) < 1e-3f);
    }
};

QTEST_MAIN(DepthOfFieldTests)
#include "dof_tests.moc"
