// Cameras without perspective: the file, edit, animation, the window's view
// through one, the renders and what is told of them, and other programs' files.

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QtMath>
#include <cmath>

#include "backend.h"
#include "depthoffield.h"
#include "gpu.h"
#include "lights.h"
#include "look.h"
#include "match.h"
#include "matchview.h"
#include "orbitcamera.h"
#include "pathtrace.h"
#include "picking.h"
#include "scenefile.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
QJsonArray list(QString json) {
    json.replace('\'', '"');
    const QJsonDocument document = QJsonDocument::fromJson(json.toUtf8());
    if (!document.isArray())
        qFatal("Bad test JSON: %s", qPrintable(json));
    return document.array();
}
bool apply(Backend &backend, const QString &json, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, list(json), &results, &why, &failedAt);
    if (error)
        *error = why;
    else if (!ok)
        qWarning("%s", qPrintable(why));
    return ok;
}
SceneObject named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return object;
    return {};
}

// Two cubes of one size, one far behind the other, before a camera that shows
// 4 units from top to bottom.
const QString twoCubes = "[{'op': 'add', 'kind': 'cube', 'name': 'Near', 'position': [-1, 0.5, 3], 'color': '#ff0000'},"
                         "{'op': 'add', 'kind': 'cube', 'name': 'Far', 'position': [1, 0.5, -20], 'color': '#00ff00'},"
                         "{'op': 'add', 'kind': 'cube', 'name': 'Behind', 'position': [0, -1, 9], 'color': '#0000ff'},"
                         "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 8], 'rotation': [0, 0, 0], 'height': 4}]";

// The box of the pixels of which red, green or blue is by far the most.
QRect boxOf(const QImage &image, int channel) {
    QRect box;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const QRgb rgb = image.pixel(x, y);
            const int c[3] = {qRed(rgb), qGreen(rgb), qBlue(rgb)};
            if (c[channel] > 60 && c[channel] > 2 * std::max(c[(channel + 1) % 3], c[(channel + 2) % 3]))
                box |= QRect(x, y, 1, 1);
        }
    return box;
}
bool nearly(const QRect &a, const QRect &b, int by = 1) {
    return std::abs(a.left() - b.left()) <= by && std::abs(a.right() - b.right()) <= by && std::abs(a.top() - b.top()) <= by && std::abs(a.bottom() - b.bottom()) <= by;
}
QByteArray told(const QRect &r) { return QStringLiteral("%1 %2 %3 %4").arg(r.left()).arg(r.top()).arg(r.right()).arg(r.bottom()).toUtf8(); }

QImage traced(const Backend &backend, const QSize &size, const QRectF &region = {0, 0, 1, 1}) {
    PathTrace::Settings settings;
    settings.size = size, settings.samples = 16, settings.denoise = false;
    const QVector<SceneObject> objects = backend.objects();
    PathTrace::Eye eye = PathTrace::Eye::of(named(objects, "Camera"), objects);
    eye.region = region;
    return PathTrace::render(PathTrace::SceneCopy::of(objects, backend.environment()), eye, settings).image;
}
} // namespace

class ParallelTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    QString at(const QString &name) const { return m_dir.filePath(name); }
    int run(const QStringList &arguments, QByteArray *out = nullptr, QByteArray *errors = nullptr) {
        QProcess process;
        process.setWorkingDirectory(m_dir.path());
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        if (!process.waitForFinished(120000)) {
            process.kill();
            process.waitForFinished();
            return -1;
        }
        if (out)
            *out = process.readAllStandardOutput();
        if (errors)
            *errors = process.readAllStandardError();
        return process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
    }
    bool save(Backend &backend, const QString &name) {
        QFile file(at(name));
        return file.open(QIODevice::WriteOnly) && file.write(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing())) > 0;
    }

private slots:
    void initTestCase() { QVERIFY(m_dir.isValid()); }

    void theFileHasAHeightOnlyWhenThereIsOne() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'fov': 35}]"));
        const QByteArray before = sceneToJson(backend.storedObjects());
        QVERIFY(!before.contains("height"));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'height': 2.4}]"));
        const QByteArray json = sceneToJson(backend.storedObjects());
        QVERIFY(json.contains("\"height\": 2.4"));
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(json, &read, &error));
        QCOMPARE(read[0].parallelHeight, 2.4f);
        QCOMPARE(read[0].fieldOfView, 35.0f);
        QCOMPARE(sceneToJson(read), json);
        // And back to just what it was.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'height': 0}]"));
        QCOMPARE(sceneToJson(backend.storedObjects()), before);

        for (const char *wrong : {"-1", "1e-9", "1e9", "\"tall\"", "null", "[2]"}) {
            QByteArray bad = json;
            bad.replace("\"height\": 2.4", QByteArray("\"height\": ") + wrong);
            QVERIFY2(!sceneFromJson(bad, &read, &error), wrong);
        }
    }

    void editRefuses_data() {
        QTest::addColumn<QString>("op");
        QTest::addColumn<QString>("why");
        const auto set = [](const char *fields) { return QString("{'op': 'set', 'object': 'Camera', %1}").arg(fields); };
        QTest::newRow("both") << set("'height': 2, 'fov': 40") << "not both";
        QTest::newRow("fov of one without") << set("'fov': 40") << "no perspective";
        QTest::newRow("less than nothing") << set("'height': -1") << "height";
        QTest::newRow("tiny") << set("'height': 0.0001") << "0.001";
        QTest::newRow("huge") << set("'height': 1e9") << "height";
        QTest::newRow("a word") << set("'height': 'tall'") << "height";
        QTest::newRow("on a cube") << "{'op': 'set', 'object': 'Near', 'height': 2}" << "cameras and area lights";
        QTest::newRow("a light's too large") << "{'op': 'add', 'kind': 'area', 'height': 5000}" << "1000";
        QTest::newRow("a light's of nothing") << "{'op': 'add', 'kind': 'area', 'height': 0}" << "0.001";
        QTest::newRow("key a view angle") << "{'op': 'key', 'object': 'Camera', 'channel': 'fov', 'frame': 1, 'value': 40}" << "no perspective";
        QTest::newRow("key nothing") << "{'op': 'key', 'object': 'Camera', 'channel': 'height', 'frame': 1, 'value': 0}" << "0.001";
        QTest::newRow("key on a light") << "{'op': 'add', 'kind': 'area', 'name': 'Panel'}, {'op': 'key', 'object': 'Panel', 'channel': 'height', 'frame': 1, 'value': 2}" << "height can't be keyed";
        QTest::newRow("under keys") << "{'op': 'key', 'object': 'Camera', 'channel': 'height', 'frame': 1, 'value': 2}, {'op': 'set', 'object': 'Camera', 'height': 0}" << "unkey";
        QTest::newRow("no value to key") << "{'op': 'add', 'kind': 'camera', 'name': 'Wide'}, {'op': 'key', 'object': 'Wide', 'channel': 'height', 'frame': 1}" << "give a value";
    }
    void editRefuses() {
        QFETCH(QString, op);
        QFETCH(QString, why);
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        QString error;
        QVERIFY(!apply(backend, "[" + op + "]", &error));
        QVERIFY2(error.contains(why), qPrintable(error));
    }
    void editSwitchesInOneGo() {
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'fov': 30, 'height': 0}]"));
        const SceneObject camera = named(backend.objects(), "Camera");
        QCOMPARE(camera.parallelHeight, 0.0f);
        QCOMPARE(camera.fieldOfView, 30.0f);
        // An area light's height is still its own.
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'area', 'name': 'Panel', 'height': 3}]"));
        QCOMPARE(named(backend.objects(), "Panel").panel.height, 3.0f);
        QCOMPARE(named(backend.objects(), "Panel").parallelHeight, 0.0f);
    }

    void aHeightIsKeyedAndDriven() {
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        QVERIFY(apply(backend, "[{'op': 'key', 'object': 'Camera', 'channel': 'height', 'keys': [{'frame': 1, 'value': 2, 'ease': 'linear'}, {'frame': 11, 'value': 4}]}]"));
        QCOMPARE(named(backend.shownAt(6), "Camera").parallelHeight, 3.0f);
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(sceneToJson(backend.storedObjects()), &read, &error));
        QCOMPARE(named(shownScene(read, 6), "Camera").parallelHeight, 3.0f);
        // A formula can't take it to nothing.
        QVERIFY(apply(backend, "[{'op': 'unkey', 'object': 'Camera'}, {'op': 'drive', 'object': 'Camera', 'drives': {'height': 'frame - 6'}}]"));
        QCOMPARE(named(backend.shownAt(10), "Camera").parallelHeight, 4.0f);
        QCOMPARE(named(backend.shownAt(2), "Camera").parallelHeight, float(minParallelHeight));
    }

    void theWindowSwitches() {
        Backend backend;
        const int camera = backend.add("camera");
        const SceneObject before = named(backend.objects(), "Camera");
        backend.setParallel({camera}, true);
        const SceneObject now = named(backend.objects(), "Camera");
        // It shows as much as it did where it focuses.
        QVERIFY(std::abs(now.parallelHeight - 2 * autoFocus({before}, before) * std::tan(qDegreesToRadians(before.fieldOfView) / 2)) < 1e-3);
        backend.setParallelHeight({camera}, 3);
        QCOMPARE(backend.get(camera).value("parallelHeight").toFloat(), 3.0f);
        backend.undo();
        QCOMPARE(named(backend.objects(), "Camera").parallelHeight, now.parallelHeight);
        backend.insertKey("height");
        backend.setParallel({camera}, false);
        const SceneObject after = named(backend.objects(), "Camera");
        QCOMPARE(after.parallelHeight, 0.0f);
        QVERIFY(!trackFor(after.tracks, Channel::Height));
        // And has none to key then.
        QVERIFY(!backend.insertKey("height"));
    }

    void aDiffTellsIt() {
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        const QVector<SceneObject> before = backend.storedObjects();
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'height': 5}]"));
        QVERIFY(before != backend.storedObjects());
        QVERIFY(save(backend, "after.omablend"));
        Backend old;
        old.startFrom(backend);
        QVERIFY(apply(old, "[{'op': 'set', 'object': 'Camera', 'height': 4}]"));
        QVERIFY(save(old, "before.omablend"));
        QByteArray out;
        run({"diff", "before.omablend", "after.omablend"}, &out);
        QVERIFY2(out.contains("height"), out.constData());
    }

    // ---- The window's view

    void pointsAndRaysAgree() {
        OrbitCamera camera;
        camera.setViewWidth(800);
        camera.setViewHeight(600);
        camera.lookThrough({3, 2, 8}, {-10, 25, 5}, 50, 16.0 / 9, 4);
        QVERIFY(camera.parallelHeight() > 4);
        // The frame shows just its height.
        const QRectF frame = camera.frameRect();
        const QVector3D up = camera.rotation().rotatedVector({0, 1, 0}), ahead = camera.rotation().rotatedVector({0, 0, -1});
        for (const float depth : {0.5f, 5.0f, 90.0f}) {
            const QVector3D middle = camera.position() + ahead * depth;
            QVERIFY(std::abs(camera.project(middle + up * 2).y() - frame.top()) < 0.05);
            QVERIFY(std::abs(camera.project(middle - up * 2).y() - frame.bottom()) < 0.05);
            QVERIFY(std::abs(camera.unitsPerPixel(middle) - camera.parallelHeight() / 600) < 1e-9);
        }
        for (const QPointF pixel : {QPointF(10, 20), QPointF(400, 300), QPointF(777, 580)}) {
            const Ray ray = camera.ray(pixel);
            for (const float along : {1.0f, 40.0f}) {
                const QPointF back = camera.project(ray.origin + ray.direction * along);
                QVERIFY(std::hypot(back.x() - pixel.x(), back.y() - pixel.y()) < 0.05);
            }
        }
    }
    void pickingGoesStraightAhead() {
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        const SceneObject eye = named(backend.objects(), "Camera");
        OrbitCamera camera;
        camera.setViewWidth(800);
        camera.setViewHeight(600);
        camera.lookThrough(eye.position, eye.rotation, eye.fieldOfView, 4.0 / 3, eye.parallelHeight);
        const auto at = [&](const char *name, const QVector3D &off) {
            return pickObject(backend.objects(), camera, camera.project(named(backend.objects(), name).position + off), 4.0f / 3) == named(backend.objects(), name).id;
        };
        // Right to their corners, near and far.
        for (const char *name : {"Near", "Far"}) {
            QVERIFY(at(name, {0.49f, 0.49f, 0}));
            QVERIFY(at(name, {-0.49f, -0.49f, 0}));
            QVERIFY(!at(name, {0.52f, 0.2f, 0}));
        }
    }
    void leavingShowsAsMuch() {
        OrbitCamera camera;
        camera.setViewWidth(800);
        camera.setViewHeight(600);
        camera.lookThrough({0, 0, 60}, {0, 0, 0}, 50, 16.0 / 9, 4);
        const double shown = camera.parallelHeight();
        camera.leave();
        QCOMPARE(camera.parallelHeight(), 0.0);
        QVERIFY(std::abs(camera.unitsPerPixel(camera.target()) * 600 - shown) < 1e-3);
        // The wheel steps out of the camera and then nearer.
        camera.lookThrough({0, 0, 60}, {0, 0, 0}, 50, 16.0 / 9, 4);
        camera.zoom(1);
        QCOMPARE(camera.parallelHeight(), 0.0);
        QVERIFY(camera.unitsPerPixel(camera.target()) * 600 < shown);
        // No number is no height.
        camera.lookThrough({0, 0, 60}, {0, 0, 0}, 50, 16.0 / 9, qQNaN());
        QCOMPARE(camera.parallelHeight(), 0.0);
    }

    // ---- The pictures

    void thingsAreAsLargeHoweverFarOff() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        const QImage image = traced(backend, {320, 240});
        // 60 pixels a unit.
        const QRect red = boxOf(image, 0), green = boxOf(image, 1);
        QVERIFY2(nearly(red, QRect(70, 60, 60, 60)), told(red));
        QVERIFY2(nearly(green, QRect(190, 60, 60, 60)), told(green));
        // What is behind the camera isn't seen.
        QVERIFY(boxOf(image, 2).isNull());
        // A part of it is that part.
        const QRect part = boxOf(traced(backend, {320, 240}, {0.5, 0, 0.5, 0.5}), 1);
        QVERIFY2(nearly(part, QRect(60, 120, 120, 120)), told(part));
    }
    // Without perspective it doesn't matter how far off the camera stands, not
    // even to what a ray knows of where it ends.
    void farOffIsTheSame() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'color': '#ff0000'}, {'op': 'add', 'kind': 'sun', 'rotation': [-40, 60, 0]},"
                               "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [3, 3, 3], 'lookAt': [0, 0, 0], 'height': 1.4}]"));
        const QImage near = traced(backend, {160, 120});
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'position': [3000, 3000, 3000]}]"));
        const QImage far = traced(backend, {160, 120});
        double off = 0;
        for (int y = 0; y < 120; ++y)
            for (int x = 0; x < 160; ++x)
                off += std::abs(qRed(near.pixel(x, y)) - qRed(far.pixel(x, y))) / (160.0 * 120);
        QVERIFY2(off < 1, QByteArray::number(off));
    }
    void aChildOfAScaledParentShowsItsOwnHeight() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, twoCubes + ""));
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Cart', 'position': [0, 0, 30], 'scale': 3}, {'op': 'set', 'object': 'Camera', 'parent': 'Cart'},"
                               "{'op': 'set', 'object': 'Cart', 'move': [1, 0, 0]}]"));
        const QRect red = boxOf(traced(backend, {320, 240}), 0);
        QVERIFY2(nearly(red, QRect(10, 60, 60, 60)), told(red));
    }

    // The quick render, the traced one and match's own view are the same to a
    // pixel, and so is a part of the quick one.
    void allViewsAgree() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'scene', 'width': 640, 'height': 480}]"));
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Near', 'position': [-1, 0.5, 3], 'rotation': [0, 30, 0], 'color': '#ff0000'},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'Far', 'position': [-3.3, -5.2, -14.5], 'rotation': [0, 20, 0], 'color': '#00ff00'},"
                               "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [3, 4, 8], 'lookAt': [0, 0, 0], 'height': 9}]"));
        QVERIFY(save(backend, "agree.omablend"));
        const QImage slow = traced(backend, {640, 480});

        const SceneObject camera = named(backend.objects(), "Camera");
        const Match::View view = Match::View::through(PathTrace::Eye::of(camera, backend.objects()), {640, 480});
        Match::Shapes shapes;
        const Match::Scene scene(PathTrace::SceneCopy::of(backend.objects(), backend.environment()), shapes);
        QRect seen[2];
        for (int y = 0; y < 480; ++y)
            for (int x = 0; x < 640; ++x)
                if (const int row = scene.hit(view, x + 0.5, y + 0.5).row; row == 0 || row == 1)
                    seen[row] |= QRect(x, y, 1, 1);
        for (int c : {0, 1})
            QVERIFY2(seen[c].width() > 40 && seen[c].right() < 600, told(seen[c]));
        for (int c : {0, 1})
            QVERIFY2(nearly(boxOf(slow, c), seen[c]), told(boxOf(slow, c)) + " and " + told(seen[c]));

        QByteArray errors;
        if (run({"render", "agree.omablend", "quick.png"}, nullptr, &errors) != 0) {
            QVERIFY2(errors.contains("GPU"), errors.constData());
            SKIP_WITHOUT_GPU("No GPU renderer here, so quick renders aren't checked.");
        }
        const QImage quick(at("quick.png"));
        for (int c : {0, 1})
            QVERIFY2(nearly(boxOf(quick, c), seen[c]), told(boxOf(quick, c)) + " and " + told(seen[c]));
        // Through a lens so narrow that nothing blurs all stays where it is.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 9, 'blur': 0.001}]"));
        QVERIFY(save(backend, "lens.omablend"));
        QCOMPARE(run({"render", "lens.omablend", "lens.png"}), 0);
        const QImage lens(at("lens.png"));
        for (int c : {0, 1})
            QVERIFY2(nearly(boxOf(lens, c), seen[c]), told(boxOf(lens, c)) + " and " + told(seen[c]));
        // A blur is as wide in both.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'focus': 9, 'blur': 0.4}]"));
        QVERIFY(save(backend, "blur.omablend"));
        QCOMPARE(run({"render", "blur.omablend", "blur.png"}), 0);
        const QImage blurred(at("blur.png")), slower = traced(backend, {640, 480});
        for (int c : {0, 1})
            QVERIFY2(nearly(boxOf(blurred, c), boxOf(slower, c), 5), told(boxOf(blurred, c)) + " and " + told(boxOf(slower, c)));
        // Where the far cube ends the one goes over into the other as slowly.
        const int edge = seen[1].center().y();
        const auto greener = [&](const QImage &image, int x) { return qGreen(image.pixel(x, edge)) - qRed(image.pixel(x, edge)); };
        for (const int off : {-5, 0, 5}) {
            const int x = seen[1].right() + off;
            QVERIFY2(std::abs(greener(blurred, x) - greener(slower, x)) < 45, QByteArray::number(greener(blurred, x)) + " and " + QByteArray::number(greener(slower, x)));
        }
        // And that is a blur, which the sharp picture hasn't got.
        const int outside = seen[1].right() + 5;
        QVERIFY2(greener(blurred, outside) > greener(quick, outside) + 15, QByteArray::number(greener(blurred, outside)) + " and " + QByteArray::number(greener(quick, outside)));
        // A part is that part.
        QCOMPARE(run({"render", "agree.omablend", "part.png", "--region", "0.5,0,0.5,0.5", "--size", "640x480"}), 0);
        const QRect part = boxOf(QImage(at("part.png")), 1);
        const QImage tracedPart = traced(backend, QImage(at("part.png")).size(), {0.5, 0, 0.5, 0.5});
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'blur': 0}]"));
        const QRect expected = boxOf(traced(backend, tracedPart.size(), {0.5, 0, 0.5, 0.5}), 1);
        QVERIFY(expected.width() > 40);
        QVERIFY2(nearly(part, expected), told(part) + " and " + told(expected));
    }

    // ---- What is told

    void theLensIsOnePartOfTheHeight() {
        SceneObject camera;
        camera.kind = cameraKind, camera.parallelHeight = 4, camera.blur = 0.5f;
        QCOMPARE(circleOfConfusion(camera, 5, 5), 0.0);
        QVERIFY(std::abs(circleOfConfusion(camera, 5, 15) - 0.5 * 10 / (5 * 4)) < 1e-9);
        const SharpRange range = sharpRange(camera, 5, 0.01);
        QVERIFY(std::abs(circleOfConfusion(camera, 5, range.far) - 0.01) < 1e-9);
        QVERIFY(std::abs(circleOfConfusion(camera, 5, range.near) - 0.01) < 1e-9);
        // With perspective it is what it was.
        camera.parallelHeight = 0;
        QCOMPARE(circleOfConfusion(camera, 5, 15), circleOfConfusion(0.5, 5, camera.fieldOfView, 15));
    }
    void describeSaysWhatItSees() {
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        QVERIFY(save(backend, "told.omablend"));
        QByteArray out;
        QCOMPARE(run({"describe", "told.omablend", "--json"}, &out), 0);
        const QJsonObject camera = QJsonDocument::fromJson(out).object().value("camera").toObject();
        QCOMPARE(camera.value("height").toDouble(), 4.0);
        QVERIFY(!camera.contains("fieldOfView"));
        QStringList sees;
        for (const QJsonValue &one : camera.value("sees").toArray())
            sees << one.toObject().value("name").toString();
        QCOMPARE(sees.join(' '), "Near Far");
        QCOMPARE(run({"describe", "told.omablend"}, &out), 0);
        QVERIFY2(out.contains("no perspective, height 4"), out.constData());
        QCOMPARE(run({"check", "told.omablend"}, &out), 0);
        QVERIFY2(out.contains("no perspective, height 4"), out.constData());
    }
    void lookLooksThroughIt() {
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        const SceneObject eye = named(backend.objects(), "Camera");
        const LookView view = cameraView(eye, 4.0 / 3, {400, 300}, {});
        QCOMPARE(view.pixelsPerUnit, 75.0);
        for (const float z : {3.0f, -20.0f}) {
            bool front = false;
            const QPointF at = projectToTile(view, {1, 1, z}, &front);
            QVERIFY(front && std::hypot(at.x() - 275, at.y() - 75) < 0.6);
        }
        bool front = true;
        projectToTile(view, {0, 0, 9}, &front);
        QVERIFY(!front);
        QVERIFY(lookCaption(view, 1).contains("no perspective, height 4"));
        // Half of it to the right.
        const LookView part = cameraView(eye, 4.0 / 3, {400, 300}, {}, {0.5, 0, 0.5, 0.5});
        const QPointF at = projectToTile(part, {1, 1, 0});
        QVERIFY(std::hypot(at.x() - 150, at.y() - 150) < 0.6);
    }

    void matchLooksThroughIt() {
        if (!Match::Scene::available() || !PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        const QImage picture = traced(backend, {640, 480});
        QVERIFY(picture.save(at("picture.png")));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Near', 'move': [0.1, 0, 0]}]"));
        QVERIFY(save(backend, "moved.omablend"));
        QByteArray out;
        QCOMPARE(run({"match", "moved.omablend", "picture.png", "--json"}, &out), 0);
        const QJsonArray objects = QJsonDocument::fromJson(out).object().value("views").toArray().at(0).toObject().value("objects").toArray();
        QVERIFY2(!objects.isEmpty(), out.constData());
        for (const QJsonValue &value : objects) {
            const QJsonObject object = value.toObject();
            if (object.value("name") == "Near")
                QVERIFY2(std::abs(object.value("unitsPerPixel").toDouble() - 4.0 / 480) < 1e-6, out.constData());
        }
        // The height itself is found, as any number is.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Near', 'move': [-0.1, 0, 0]}, {'op': 'set', 'object': 'Camera', 'height': 4.3}]"));
        QVERIFY(save(backend, "larger.omablend"));
        QFile ops(at("ops.json"));
        QVERIFY(ops.open(QIODevice::WriteOnly) && ops.write("[{\"op\": \"set\", \"object\": \"Camera\", \"height\": {\"fit\": [3, 6]}}]") > 0);
        ops.close();
        QCOMPARE(run({"match", "larger.omablend", "picture.png", "--fit", "ops.json"}, &out), 0);
        Backend fitted;
        QVERIFY(fitted.open(at("larger.omablend")));
        const float height = named(fitted.objects(), "Camera").parallelHeight;
        QVERIFY2(std::abs(height - 4) < 0.02, QByteArray::number(height));
    }

    // ---- Other programs' files

    void exportsBringItBack_data() {
        QTest::addColumn<QString>("file");
        QTest::newRow("glTF") << "there.glb";
        QTest::newRow("USD") << "there.usda";
    }
    void exportsBringItBack() {
        QFETCH(QString, file);
        Backend backend;
        QVERIFY(apply(backend, twoCubes));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Camera', 'height': 0, 'fov': 35}, {'op': 'set', 'object': 'Camera', 'height': 2.4, 'focus': 5, 'blur': 0.25}]"));
        QVERIFY(save(backend, "here.omablend"));
        QByteArray errors;
        QVERIFY2(run({"export", "here.omablend", file}, nullptr, &errors) == 0, errors.constData());
        QVERIFY2(run({"import", file, "back-" + file + ".omablend"}, nullptr, &errors) == 0, errors.constData());
        Backend back;
        QVERIFY(back.open(at("back-" + file + ".omablend")));
        const SceneObject camera = named(back.objects(), "Camera");
        QCOMPARE(camera.parallelHeight, 2.4f);
        QCOMPARE(camera.fieldOfView, 35.0f);
        QVERIFY(std::abs(camera.focus - 5) < 1e-3 && std::abs(camera.blur - 0.25) < 1e-3);
    }
};

QTEST_MAIN(ParallelTests)
#include "parallel_tests.moc"
