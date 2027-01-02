// The traced picture that clears up in the window's view: what it shows, that
// it is never of a scene or view from before, and that starting, holding and
// stopping it at any moment is safe. With no window.

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "backend.h"
#include "livetrace.h"
#include "particlescene.h"
#include "pathmotion.h"
#include "pathsession.h"
#include "pathtrace.h"
#include "sceneops.h"

namespace {
bool apply(Backend &backend, QByteArray json) {
    json.replace('\'', '"');
    const QJsonDocument document = QJsonDocument::fromJson(json);
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = document.isArray() && applyOps(backend, document.array(), &results, &why, &failedAt);
    if (!ok)
        qWarning("%s %s", qPrintable(why), json.constData());
    return ok;
}
const QByteArray sun = "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [-40, 20, 0], 'strength': 0.6}";
LiveView front(const QSize &size = {50, 37}) {
    LiveView view;
    view.position = {0, 0, 4};
    view.size = size;
    view.background = QColor(10, 200, 30);
    return view;
}
// How much of the picture isn't background.
int covered(const QImage &picture) {
    int count = 0;
    for (int y = 0; y < picture.height(); ++y)
        for (int x = 0; x < picture.width(); ++x)
            count += picture.pixelColor(x, y) != QColor(10, 200, 30);
    return count;
}
// How far apart two pictures are, of 255: at most, and on average.
std::pair<int, double> difference(const QImage &a, const QImage &b) {
    int most = 0;
    double sum = 0;
    for (int y = 0; y < a.height(); ++y)
        for (int x = 0; x < a.width(); ++x) {
            const QColor p = a.pixelColor(x, y), q = b.pixelColor(x, y);
            for (const int d : {p.red() - q.red(), p.green() - q.green(), p.blue() - q.blue()})
                most = std::max(most, std::abs(d)), sum += std::abs(d);
        }
    return {most, sum / (3.0 * a.width() * a.height())};
}
PathTrace::SceneCopy copyOf(const Backend &backend) { return PathTrace::SceneCopy::of(backend.objects(), backend.environment()); }
const PathTrace::Eye ahead{{0, 0, 4}, {}, 50, 0, 0};
const QByteArray stillLife = "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [-0.6, 0, 0], 'subsurface': 0.5, 'clearcoat': 1},"
                             "{'op': 'add', 'kind': 'cube', 'name': 'Block', 'position': [0.7, 0, 0], 'rotation': [0, 30, 0], 'color': '#4060c0'},"
                             "{'op': 'add', 'kind': 'cube', 'name': 'Twin', 'position': [0.7, 1.1, 0], 'transmission': 0.8, 'color': '#c0ffc0'}, " + sun + "]";
// Everything here goes from one side to the other over the frames 23 to 25.
const QByteArray room = "[{'op': 'scene', 'first': 1, 'last': 48, 'environment': {'kind': 'studio', 'strength': 0.6, 'key': 'on'}},"
                        " {'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'fov': 40, 'active': true},"
                        " {'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -2], 'scale': [12, 9, 0.1], 'color': '#7080a0'}";
const QByteArray ball = ", {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'color': '#d03020'}";
QByteArray moves(const char *object, const char *channel, const char *from, const char *to) {
    return QString(", {'op': 'key', 'object': '%1', 'channel': '%2', 'keys': [{'frame': 23, 'value': %3, 'ease': 'linear'}, {'frame': 25, 'value': %4}]}")
        .arg(object, channel, from, to).toUtf8();
}
const QByteArray arm = ", {'op': 'lathe', 'name': 'Arm', 'profile': [[0, -1.5], [0.25, -1.5], [0.25, -1], [0.25, -0.5], [0.25, -0.1], [0.25, 0.1], [0.25, 0.5], [0.25, 1], [0.25, 1.5], [0, 1.5]], 'color': '#d08a50'}"
                       ", {'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, -1.5, 0], 'tail': [0, 0, 0]}, {'name': 'Fore', 'parent': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1.5, 0]}]}"
                       ", {'op': 'skin', 'object': 'Arm', 'root': 'Upper'}" + moves("Fore", "rotation", "[90, 0, 60]", "[90, 0, -60]");
LiveMotion motionOf(const Backend &backend, double shutter) {
    int camera = 0;
    while (!backend.objects()[camera].isCamera())
        ++camera;
    return {backend.storedObjects(), camera, double(backend.currentFrame()), shutter};
}
void tell(LiveTrace &live, const Backend &backend, double shutter) {
    live.setScene(backend.objects(), backend.environment(), [&](PathTrace::SceneCopy *copy) {
        PathTrace::addParticles(copy, backend.storedObjects(), backend.objects(), backend.timing(), backend.currentFrame(), shutter);
    }, motionOf(backend, shutter));
}
// The scene's own camera, as the window looks through it, with a margin round
// its picture that makes the whole so many times as high.
LiveView through(const Backend &backend, const QSize &size, float around = 1) {
    const SceneObject &camera = backend.objects()[motionOf(backend, 0).camera];
    LiveView view;
    view.position = camera.position, view.rotation = QQuaternion::fromEulerAngles(camera.rotation);
    view.fieldOfView = float(qRadiansToDegrees(2 * std::atan(around * std::tan(qDegreesToRadians(camera.fieldOfView / 2)))));
    view.parallelHeight = float(camera.parallelHeight) * around;
    view.blur = float(camera.blur), view.focus = float(camera.focus), view.around = around;
    view.size = size, view.background = QColor(10, 200, 30);
    return view;
}
// What `omablend render --traced` makes of it.
QImage rendered(const Backend &backend, const QSize &size, double shutter) {
    const LiveMotion motion = motionOf(backend, shutter);
    PathTrace::SceneCopy copy = copyOf(backend);
    PathTrace::Eye eye = PathTrace::Eye::of(backend.objects()[motion.camera], backend.objects());
    PathTrace::addMotion(&copy, &eye, motion.stored, motion.camera, motion.frame, shutter);
    PathTrace::addParticles(&copy, motion.stored, backend.objects(), backend.timing(), motion.frame, shutter);
    PathTrace::Settings settings;
    settings.size = size, settings.samples = 256, settings.background = QColor(10, 200, 30);
    return PathTrace::render(copy, eye, settings).image;
}
#define FINISHED(live) QTRY_COMPARE_WITH_TIMEOUT((live).state(), LiveTrace::Done, 60000)
} // namespace

class LiveTraceTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!LiveTrace::available())
            QSKIP("Built without Embree.");
    }

    void itIsThePictureARenderMakes() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Cube', 'rotation': [20, 30, 0]}, " + sun + "]"));
        LiveTrace live;
        QCOMPARE(live.state(), LiveTrace::Off);
        QVector<QSize> sizes;
        connect(&live, &LiveTrace::pictureChanged, this, [&] { sizes << live.picture().size(); });
        live.setView(front());
        QCOMPARE(live.state(), LiveTrace::Off);
        live.setScene(backend.objects(), backend.environment());
        QCOMPARE(live.state(), LiveTrace::Preparing);
        QVERIFY(live.picture().isNull());
        FINISHED(live);
        QCOMPARE(live.samples(), live.wanted());
        QCOMPARE(sizes.first(), QSize(13, 10));
        for (const QSize &size : sizes.mid(1))
            QCOMPARE(size, QSize(50, 37));
        QVERIFY(sizes.size() > 3);
        QCOMPARE(live.picture().format(), QImage::Format_RGBA8888_Premultiplied);

        PathTrace::Settings settings;
        settings.size = {50, 37}, settings.samples = live.wanted(), settings.background = front().background;
        const LiveView view = front();
        const QImage render = PathTrace::render(PathTrace::SceneCopy::of(backend.objects(), backend.environment()),
                                                {view.position, view.rotation, view.fieldOfView, 0, 0}, settings).image;
        QCOMPARE(live.picture(), render.convertToFormat(QImage::Format_RGBA8888_Premultiplied));
    }

    void whatMovesIsBlurredAsInARender_data() {
        QTest::addColumn<QByteArray>("scene");
        QTest::addColumn<bool>("follows"); // Or is blurred from the start, as particles are.
        QTest::newRow("object") << room + ball + moves("Ball", "position", "[-4, -1, 0]", "[4, 1, 0]") << true;
        QTest::newRow("camera") << room + ball + moves("Eye", "rotation", "[0, -15, 0]", "[0, 15, 0]") << true;
        QTest::newRow("camera that zooms, with a lens") << room + ball + ", {'op': 'set', 'object': 'Eye', 'focus': 3, 'blur': 0.4}" + moves("Eye", "fov", "15", "65") << true;
        QTest::newRow("camera without perspective") << room + ball + moves("Eye", "height", "1", "9") + moves("Eye", "position", "[-2, 0, 6]", "[2, 0, 6]") << true;
        QTest::newRow("lamp") << room + ball + ", {'op': 'scene', 'environment': {'kind': 'studio', 'strength': 0}}, {'op': 'add', 'kind': 'point', 'name': 'Lamp', 'strength': 2}"
                                     + moves("Lamp", "position", "[-9, 1, 1]", "[9, 1, 1]") << true;
        QTest::newRow("bending") << room + arm << true;
        QTest::newRow("hair") << room + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 600, 'length': 0.5, 'thickness': 0.03, 'color': '#f0c060'}"
                                     + moves("Ball", "rotation", "[0, 0, -90]", "[0, 0, 90]") << true;
        QTest::newRow("particles") << room + ", {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, -1.5, 0], 'scale': [0.3, 0.3, 0.3]},"
                                             "{'op': 'particles', 'object': 'Box', 'rate': 60, 'life': 2, 'speed': 30, 'cone': 20, 'size': 0.25, 'color': '#ffd040'}" << false;
    }
    void whatMovesIsBlurredAsInARender() {
        QFETCH(QByteArray, scene);
        QFETCH(bool, follows);
        Backend backend;
        QVERIFY(apply(backend, scene + "]"));
        backend.setCurrentFrame(24);
        LiveTrace live;
        QVector<bool> blurs;
        connect(&live, &LiveTrace::pictureChanged, this, [&] { blurs << live.blurred(); });
        live.setView(through(backend, {48, 36}));
        tell(live, backend, 1);
        FINISHED(live);
        QCOMPARE(live.samples(), live.wanted());
        QCOMPARE(live.blurred(), follows);
        // Once blurred it stays that.
        QVERIFY(std::is_sorted(blurs.cbegin(), blurs.cend()));
        const double off = difference(live.picture(), rendered(backend, {48, 36}, 1)).second, still = difference(live.picture(), rendered(backend, {48, 36}, 0)).second;
        qInfo("%.2f from the render, %.2f from one with no blur", off, still);
        QVERIFY2(off < 0.3 && still > 0.5 && still > 5 * off, qPrintable(QString("%1 and %2").arg(off).arg(still)));

        // From another place, the first picture is blurred already.
        blurs.clear();
        LiveView aside = through(backend, {48, 36});
        aside.position += QVector3D(0.1f, 0, 0);
        live.setView(aside);
        QVERIFY(live.picture().isNull());
        QTRY_VERIFY_WITH_TIMEOUT(!live.picture().isNull(), 60000);
        QCOMPARE(live.blurred(), follows);
    }

    // The window shows more than the camera's picture, and a camera that zooms is
    // as much wider at every time.
    void theMarginZoomsWithTheCamera() {
        Backend backend;
        QVERIFY(apply(backend, room + ball + moves("Eye", "fov", "10", "70") + "]"));
        backend.setCurrentFrame(24);
        LiveTrace live;
        live.setView(through(backend, {120, 90}, 1.25f));
        tell(live, backend, 1);
        FINISHED(live);
        QVERIFY(live.blurred());
        // The grain of the two differs, so it is taken together in blocks.
        const auto blocks = [](const QImage &picture) { return picture.scaled(12, 9, Qt::IgnoreAspectRatio, Qt::SmoothTransformation); };
        const QImage seen = blocks(live.picture().copy(12, 9, 96, 72));
        const double off = difference(seen, blocks(rendered(backend, {96, 72}, 1))).second, still = difference(seen, blocks(rendered(backend, {96, 72}, 0))).second;
        qInfo("%.2f from the render, %.2f from one with no blur", off, still);
        QVERIFY2(off < 1 && still > 3 * off, qPrintable(QString("%1 and %2").arg(off).arg(still)));
    }

    void aMotionOfNothingIsNoBlur() {
        Backend backend;
        // It has keys, and stands still between them.
        QVERIFY(apply(backend, room + ball + moves("Ball", "position", "[1, 0, 0]", "[1, 0, 0]") + "]"));
        backend.setCurrentFrame(24);
        LiveTrace live;
        live.setView(through(backend, {48, 36}));
        tell(live, backend, 1);
        FINISHED(live);
        QVERIFY(!live.blurred());
        QVERIFY(difference(live.picture(), rendered(backend, {48, 36}, 0)).second < 0.5);
        // The same again changes nothing, and another shutter does.
        tell(live, backend, 1);
        QCOMPARE(live.state(), LiveTrace::Done);
        tell(live, backend, 0.5);
        QCOMPARE(live.state(), LiveTrace::Preparing);
    }

    // At any moment while it is found out how things go, and after.
    void changesAndHoldsWhileItIsFollowedAreSafe() {
        Backend backend;
        QVERIFY(apply(backend, room + arm + ball + ", {'op': 'hair', 'object': 'Ball', 'strands': 3000}" + moves("Ball", "rotation", "[0, 0, -90]", "[0, 0, 90]") + "]"));
        LiveTrace live;
        live.setView(through(backend, {48, 36}));
        for (int i = 0; i < 40; ++i) {
            backend.setCurrentFrame(23 + i % 3);
            tell(live, backend, 0.5);
            QTest::qWait(i * 11 % 190);
            if (i % 3 == 0)
                live.hold();
            if (i % 5 == 0)
                live.setView(through(backend, {48 + i % 2, 36}));
            QTest::qWait(i * 7 % 40);
            live.resume();
            if (i % 11 == 10)
                live.stop();
        }
        backend.setCurrentFrame(24);
        live.setView(through(backend, {48, 36}));
        tell(live, backend, 1);
        FINISHED(live);
        QVERIFY(live.blurred());
        QVERIFY(difference(live.picture(), rendered(backend, {48, 36}, 1)).second < 1.5);
        for (int i = 0; i < 12; ++i) {
            LiveTrace other;
            other.setView(through(backend, {48, 36}));
            tell(other, backend, 1);
            QTest::qWait(50 + i * 9);
        }
    }

    // An edit to something else than what bends keeps the trees of that: the picture
    // is blurred from the first, and as good as one begun anew.
    void anEditElsewhereIsBlurredFromTheFirst() {
        Backend backend;
        QVERIFY(apply(backend, room + arm + ", {'op': 'hair', 'object': 'Arm', 'strands': 500, 'length': 0.3}]"));
        backend.setCurrentFrame(24);
        LiveTrace live;
        live.setView(through(backend, {48, 36}));
        tell(live, backend, 0.5);
        FINISHED(live);
        QVERIFY(live.blurred());
        QVector<bool> blurs;
        connect(&live, &LiveTrace::pictureChanged, this, [&] {
            if (!live.picture().isNull())
                blurs << live.blurred();
        });
        const auto asNew = [&] {
            LiveTrace fresh;
            fresh.setView(through(backend, {48, 36}));
            tell(fresh, backend, 0.5);
            [&] { FINISHED(fresh); }();
            return fresh.picture() == live.picture();
        };
        for (const char *edit : {"{'op': 'set', 'object': 'Wall', 'color': '#208040'}", "{'op': 'set', 'object': 'Arm', 'color': '#3060d0'}", "{'op': 'set', 'object': 'Wall', 'position': [0.5, 0, -2]}"}) {
            blurs.clear();
            QVERIFY(apply(backend, QByteArray("[") + edit + "]"));
            backend.setCurrentFrame(24);
            tell(live, backend, 0.5);
            FINISHED(live);
            QVERIFY(!blurs.isEmpty());
            QVERIFY2(!blurs.contains(false), edit);
            QVERIFY2(asNew(), edit);
        }
        // What bends otherwise does so in the picture, also where it is the same at
        // the frame.
        QVERIFY(apply(backend, "[" + moves("Fore", "rotation", "[90, 0, 20]", "[90, 0, -20]").mid(2) + "]"));
        backend.setCurrentFrame(24);
        tell(live, backend, 0.5);
        FINISHED(live);
        QVERIFY(live.blurred());
        QVERIFY(asNew());
    }

    // The points at every time are let go of as their trees are made, and the
    // trees are found by a number alone for as long as they are there.
    void whatBendsIsHeldOnce() {
        Backend backend;
        QVERIFY(apply(backend, room + arm + "]"));
        backend.setCurrentFrame(24);
        const LiveMotion motion = motionOf(backend, 0.5);
        const PathTrace::SceneCopy still = copyOf(backend);
        PathTrace::SceneCopy moving = still;
        PathTrace::Eye eye;
        PathTrace::addMotion(&moving, &eye, motion.stored, motion.camera, motion.frame, motion.shutter);
        const auto spent = [](const PathTrace::SceneCopy &scene) { return std::any_of(scene.bodies.cbegin(), scene.bodies.cend(), [](const auto &body) { return body.isSpent(); }); };
        QVERIFY(!spent(moving));
        PathTrace::SceneCopy given = moving;
        PathTrace::Session session(4);
        QVERIFY(session.takeScene(&given, {}));
        QVERIFY(spent(given));
        QVERIFY(session.holdsBends(given));
        const auto picture = [&] {
            session.look(ahead, {40, 30}, QColor(10, 200, 30));
            return session.add(8, {}) ? session.picture(false, {}) : QImage();
        };
        const QImage first = picture();
        QVERIFY(session.setScene(given, {}));
        QCOMPARE(picture(), first);
        QVERIFY(session.setScene(moving, {}));
        QCOMPARE(picture(), first);
        // Standing still takes their place. What is left of them is never drawn wrong.
        QVERIFY(session.setScene(still, {}));
        QVERIFY(!session.holdsBends(given));
        QVERIFY(picture() != first);
        QVERIFY(!session.setScene(given, {}));
        QVERIFY(!session.problem().isEmpty());
        QVERIFY(session.setScene(moving, {}));
        QCOMPARE(picture(), first);
    }

    // The most that is held while what bends is made and made again.
    void aDenseBendIsHeldInLittleMemory() {
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
        QSKIP("A sanitizer holds more than what is measured.");
#endif
        Backend backend;
        QByteArray profile = "[0, -1.5]";
        for (int i = 0; i < 240; ++i)
            profile += QString(", [0.3, %1]").arg(-1.499 + 2.998 * i / 239).toUtf8();
        QVERIFY(apply(backend, room + ", {'op': 'lathe', 'name': 'Arm', 'segments': 512, 'profile': [" + profile + ", [0, 1.5]]}" + arm.mid(arm.indexOf(", {'op': 'skeleton'")) + "]"));
        backend.setCurrentFrame(24);
        const auto megabytes = [](const char *which) {
            QFile file("/proc/self/status");
            if (!file.open(QIODevice::ReadOnly))
                return -1;
            for (const QByteArray &line : file.readAll().split('\n'))
                if (line.startsWith(which))
                    return line.mid(int(std::strlen(which))).simplified().split(' ').first().toInt() / 1024;
            return -1;
        };
        LiveTrace live;
        live.setView(through(backend, {480, 360}));
        const auto blurred = [&] { tell(live, backend, 0.5); [&] { QTRY_VERIFY_WITH_TIMEOUT(live.blurred(), 120000); }(); };
        QFile peak("/proc/self/clear_refs");
        if (!peak.open(QIODevice::WriteOnly) || peak.write("5") != 1 || !peak.flush())
            QSKIP("The most memory held can't be counted afresh here.");
        const int before = megabytes("VmRSS:");
        blurred();
        for (const char *color : {"#208040", "#804020"}) {
            QVERIFY(apply(backend, QString("[{'op': 'set', 'object': 'Wall', 'color': '%1'}]").arg(color).toUtf8()));
            backend.setCurrentFrame(24);
            blurred();
        }
        const int most = megabytes("VmHWM:") - before;
        qInfo("%d MB at most", most);
        QVERIFY2(most < 400, qPrintable(QString("%1 MB").arg(most)));
    }

    // Shapes that aren't a primitive's own mesh.
    void everyShapeIsShown_data() {
        QTest::addColumn<QByteArray>("shape");
        QTest::newRow("curve") << QByteArray("{'op': 'curve', 'name': 'Cable', 'radius': 0.2, 'points': [[-1, 0, 0], [0, 0.4, 0], [1, 0, 0]]}");
        QTest::newRow("text") << QByteArray("{'op': 'text', 'name': 'Sign', 'string': 'Hello'}");
        QTest::newRow("cut") << QByteArray("{'op': 'add', 'kind': 'cube', 'name': 'Wall'}, {'op': 'add', 'kind': 'cube', 'name': 'Hole', 'scale': [0.5, 0.5, 3]},"
                                           "{'op': 'boolean', 'object': 'Wall', 'with': ['Hole'], 'live': true}");
    }
    void everyShapeIsShown() {
        QFETCH(QByteArray, shape);
        Backend backend;
        QVERIFY(apply(backend, "[" + shape + ", " + sun + "]"));
        LiveTrace live;
        live.setView(front());
        live.setScene(backend.objects(), backend.environment());
        FINISHED(live);
        QVERIFY2(covered(live.picture()) > 60, qPrintable(QString::number(covered(live.picture()))));
        if (QTest::currentDataTag() == QByteArray("cut"))
            QCOMPARE(live.picture().pixelColor(25, 18), QColor(10, 200, 30)); // Seen through the hole.
    }

    void aChangeLeavesNoOldPicture() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, " + sun + "]"));
        LiveTrace live;
        live.setView(front());
        live.setScene(backend.objects(), backend.environment());
        FINISHED(live);
        QVERIFY(covered(live.picture()) > 60);
        // The cube goes out of sight: from now on it is in no picture.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Cube', 'position': [50, 0, 0]}]"));
        connect(&live, &LiveTrace::pictureChanged, this, [&] {
            if (!live.picture().isNull())
                QCOMPARE(covered(live.picture()), 0);
        });
        live.setScene(backend.objects(), backend.environment());
        QVERIFY(live.picture().isNull());
        QCOMPARE(live.samples(), 0);
        FINISHED(live);
        // The same view is no change, and another is.
        live.setView(front());
        QCOMPARE(live.state(), LiveTrace::Done);
        live.setView(front({20, 20}));
        QVERIFY(live.picture().isNull());
        FINISHED(live);
        QCOMPARE(live.picture().size(), QSize(20, 20));
    }

    void aHoldKeepsWhatThereIs() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, " + sun + "]"));
        LiveTrace live;
        live.setView(front({300, 200}));
        live.setScene(backend.objects(), backend.environment());
        QTRY_VERIFY(!live.picture().isNull());
        live.hold();
        QCOMPARE(live.state(), LiveTrace::Held);
        const QImage kept = live.picture();
        QTest::qWait(400);
        QCOMPARE(live.picture(), kept);
        live.resume();
        QCOMPARE(live.state(), LiveTrace::Refining);
        const int before = live.samples();
        QTRY_VERIFY(live.samples() > before || live.picture().width() > kept.width());
        // A change while held waits.
        live.hold();
        live.setView(front());
        QVERIFY(live.picture().isNull());
        QTest::qWait(300);
        QVERIFY(live.picture().isNull());
        live.resume();
        FINISHED(live);
        live.stop();
        QCOMPARE(live.state(), LiveTrace::Off);
        QVERIFY(live.picture().isNull());
        live.setScene(backend.objects(), backend.environment());
        FINISHED(live);
    }

    // Stopped over and over, wherever it was, it goes on to the picture it
    // would have made at once.
    void aStoppedPictureGoesOn() {
        Backend backend;
        QVERIFY(apply(backend, stillLife));
        PathTrace::Session once(4), often(4);
        QVERIFY(once.setScene(copyOf(backend), {}));
        QVERIFY(often.setScene(copyOf(backend), {}));
        for (PathTrace::Session *session : {&once, &often})
            session->look(ahead, {60, 45}, Qt::black);
        for (const int paths : {1, 1, 2, 4, 8})
            QVERIFY(once.add(paths, {}));
        int stops = 0;
        for (const int paths : {1, 1, 2, 4, 8}) {
            std::atomic<int> asked{0};
            // Twice as many each time, so that it gets there in the end.
            for (int most = 1; !often.add(paths, [&] { return ++asked > most; }); most += 1, asked = 0)
                ++stops;
        }
        QVERIFY2(stops > 20, qPrintable(QString::number(stops)));
        QCOMPARE(often.samples(), 16);
        QCOMPARE(often.picture(false, {}), once.picture(false, {}));
        QVERIFY(often.picture(false, [] { return true; }).isNull());
        QCOMPARE(often.picture(true, {}).size(), QSize(60, 45));
        often.rest();
        QCOMPARE(often.picture(false, {}), once.picture(false, {}));
    }

    // A shape is held in its own space here and in the scene's in a render, so
    // where a ray meets a turned one can differ in the last digits.
    void turnedShapesLookAsInARender() {
        Backend backend;
        QVERIFY(apply(backend, stillLife));
        PathTrace::Session session(4);
        QVERIFY(session.setScene(copyOf(backend), {}));
        session.look(ahead, {120, 90}, Qt::black);
        while (session.samples() < 64)
            QVERIFY(session.add(16, {}));
        PathTrace::Settings settings;
        settings.size = {120, 90}, settings.samples = 64, settings.background = Qt::black;
        const auto [most, mean] = difference(session.picture(false, {}), PathTrace::render(copyOf(backend), ahead, settings).image);
        qInfo("of 255: %d at most, %.4f on average", most, mean);
        QVERIFY2(most <= 2, qPrintable(QString::number(most)));
    }

    // What is kept from one scene to the next changes nothing in the picture.
    void aChangedSceneIsAsGoodAsNew_data() {
        QTest::addColumn<QByteArray>("change");
        QTest::newRow("moved") << QByteArray("{'op': 'set', 'object': 'Block', 'position': [0.2, 0.3, 0.4], 'rotation': [30, 0, 10], 'scale': [1, 2, 0.5]}");
        QTest::newRow("recoloured") << QByteArray("{'op': 'set', 'object': 'Ball', 'color': '#ff0000', 'metallic': 1}");
        QTest::newRow("removed") << QByteArray("{'op': 'remove', 'object': 'Ball'}");
        QTest::newRow("added") << QByteArray("{'op': 'add', 'kind': 'torus', 'name': 'Ring'}");
        QTest::newRow("reshaped") << QByteArray("{'op': 'modifier', 'object': 'Block', 'type': 'array', 'count': 3, 'offset': [0, 0.5, 0]}");
        QTest::newRow("flattened") << QByteArray("{'op': 'set', 'object': 'Block', 'shading': 'smooth'}");
        QTest::newRow("sky") << QByteArray("{'op': 'scene', 'environment': {'kind': 'sky', 'visible': true}}");
        QTest::newRow("dark") << QByteArray("{'op': 'remove', 'object': 'Sun'}");
    }
    void aChangedSceneIsAsGoodAsNew() {
        QFETCH(QByteArray, change);
        Backend backend;
        QVERIFY(apply(backend, stillLife));
        PathTrace::Session kept(4), fresh(4);
        QVERIFY(kept.setScene(copyOf(backend), {}));
        kept.look(ahead, {40, 30}, Qt::black);
        QVERIFY(kept.add(4, {}));
        const QImage before = kept.picture(false, {});
        QVERIFY(apply(backend, "[" + change + "]"));
        // One given up on the way does no harm.
        std::atomic<int> asked{0};
        kept.setScene(copyOf(backend), [&] { return ++asked > 2; });
        QVERIFY(kept.setScene(copyOf(backend), {}));
        QVERIFY(fresh.setScene(copyOf(backend), {}));
        for (PathTrace::Session *session : {&kept, &fresh}) {
            session->look(ahead, {40, 30}, Qt::black);
            QVERIFY(session->add(4, {}));
        }
        QCOMPARE(kept.picture(false, {}), fresh.picture(false, {}));
        QVERIFY(kept.picture(false, {}) != before);
    }

    // A picture that is on its way when a hold comes isn't lost, not even
    // the last, after which there is nothing left to trace.
    void aPictureOnItsWayIsNotLost() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, " + sun + "]"));
        LiveTrace live;
        live.setView(front());
        live.setScene(backend.objects(), backend.environment());
        // Nothing is delivered while this thread sleeps, and all is traced.
        QThread::sleep(5);
        QVERIFY(live.picture().isNull());
        live.hold();
        QCoreApplication::processEvents();
        QVERIFY(live.picture().isNull());
        live.resume();
        FINISHED(live);
        // The same when the view is changed and changed back.
        LiveView other = front();
        other.position.setX(1);
        live.setView(other);
        live.setView(front());
        QVERIFY(live.picture().isNull());
        FINISHED(live);
    }

    // Told of the same scene again, it stays as it is.
    void aSceneThatLooksTheSameIsNoChange() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Cube'}, " + sun + "]"));
        LiveTrace live;
        live.setView(front());
        live.setScene(backend.objects(), backend.environment());
        FINISHED(live);
        QSignalSpy pictures(&live, &LiveTrace::pictureChanged);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Cube', 'name': 'Box'}]"));
        live.setScene(backend.objects(), backend.environment());
        QCOMPARE(live.state(), LiveTrace::Done);
        QVERIFY(!live.picture().isNull());
        QCOMPARE(pictures.size(), 0);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Box', 'color': '#ff0000'}]"));
        live.setScene(backend.objects(), backend.environment());
        QVERIFY(live.picture().isNull());
    }

    void manyChangesAreSafe() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'subsurface': 1}, " + sun + "]"));
        for (int i = 0; i < 40; ++i) {
            LiveTrace live;
            live.setView(front({400, 300}));
            for (int n = 0; n < 5; ++n) {
                live.setScene(backend.objects(), backend.environment());
                QTest::qWait(n == 4 ? 150 + i * 2 : 1);
                live.hold();
                live.resume();
            }
            if (i % 3 == 0)
                live.stop();
        }
    }

    // Numbers for a person to read, on a machine with nothing else to do:
    //   OMABLEND_MEASURE=1 QTEST_FUNCTION_TIMEOUT=3600000 ./livetrace_tests measures
    void measures_data() {
        QTest::addColumn<int>("objects");
        for (const int count : {5, 500, 10000})
            QTest::newRow(qPrintable(QString::number(count))) << count;
    }
    void measures() {
        if (qEnvironmentVariableIsEmpty("OMABLEND_MEASURE"))
            QSKIP("OMABLEND_MEASURE isn't set.");
        QFETCH(int, objects);
        Backend backend;
        // An undo step for each of ten thousand objects, each with a list of
        // them all, is more than the memory there is.
        backend.keepNoHistory();
        QByteArray batch = "[{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'position': [0, -0.5, 0], 'scale': [60, 1, 60], 'color': '#808080'}, " + sun;
        const int across = int(std::ceil(std::sqrt(objects)));
        const char *const kinds[] = {"cube", "sphere", "cylinder", "torus", "cone"};
        for (int i = 0; i < objects; ++i)
            batch += QString(", {'op': 'add', 'kind': '%1', 'name': 'O%2', 'position': [%3, 0, %4], 'color': '#%5'}")
                         .arg(kinds[i % 5]).arg(i).arg((i % across - across / 2) * 1.3).arg(-(i / across) * 1.3).arg(0x406080 + i * 7919 % 0x7fffff, 6, 16, QChar('0')).toUtf8();
        QVERIFY(apply(backend, batch + "]"));
        const auto load = [] {
            QFile file("/proc/loadavg");
            return file.open(QIODevice::ReadOnly) ? file.readAll().trimmed() : QByteArray("?");
        };
        const auto memory = [] {
            QFile file("/proc/self/status");
            if (file.open(QIODevice::ReadOnly))
                for (const QByteArray &line : file.readAll().split('\n'))
                    if (line.startsWith("VmRSS"))
                        return line.mid(6).trimmed().chopped(3).toInt() / 1024;
            return 0;
        };
        const auto cpu = [] { return std::clock() * 1000 / CLOCKS_PER_SEC; };
        qInfo("load %s, %d MB before", load().constData(), memory());
        LiveView view = front({1200, 800});
        view.position = {0, 2, 6}, view.rotation = QQuaternion::fromEulerAngles(-15, 0, 0);
        QElapsedTimer since;
        // What a path at each pixel costs, and cleaning the picture after.
        {
            PathTrace::Session session(4);
            since.start();
            QVERIFY(session.setScene(copyOf(backend), {}));
            qInfo("trees          %lld ms", since.restart());
            QVERIFY(session.setScene(copyOf(backend), {}));
            qInfo("trees, kept    %lld ms", since.elapsed());
            for (const int smaller : {4, 2, 1}) {
                session.look({view.position, view.rotation, view.fieldOfView, 0, 0}, view.size / smaller, view.background);
                QString line = QString("1/%1 size      ").arg(smaller);
                for (const int paths : {1, 1, 2}) {
                    since.start();
                    QVERIFY(session.add(paths, {}));
                    line += QString("%1 paths %2 ms, ").arg(paths).arg(since.elapsed());
                }
                for (const bool quick : {true, true, false, false}) {
                    since.start();
                    QVERIFY(!session.picture(quick, {}).isNull());
                    line += QString("%1 %2 ms, ").arg(quick ? "quick" : "best").arg(since.elapsed());
                }
                qInfo("%s", qPrintable(line));
            }
        }
        LiveTrace live;
        // How long a call keeps this thread, in thousandths of a millisecond.
        const auto kept = [&](const auto &call) {
            QElapsedTimer timer;
            timer.start();
            call();
            return timer.nsecsElapsed() / 1000;
        };
        QString times;
        int saved = 0;
        connect(&live, &LiveTrace::pictureChanged, this, [&] {
            if (!live.picture().isNull())
                times += QString(" %1x%2:%3ms").arg(live.picture().width()).arg(live.samples()).arg(since.elapsed());
            if (const QString folder = qEnvironmentVariable("OMABLEND_PICTURES"); !folder.isEmpty())
                live.picture().save(QString("%1/%2-%3-%4.png").arg(folder).arg(objects).arg(live.picture().width()).arg(++saved));
        });
        const auto until = [&](const char *what, int samples, qint64 took) {
            times.clear();
            since.start();
            const qint64 before = cpu();
            [&] { QTRY_VERIFY_WITH_TIMEOUT(live.samples() >= samples && live.picture().width() == 1200, 1200000); }();
            qInfo("%-14s call %6lld us; width x paths:%s; %lld ms of processor", what, took, qPrintable(times), cpu() - before);
        };
        live.setView(view);
        until("first", 16, kept([&] { live.setScene(backend.objects(), backend.environment()); }));
        view.position.setX(0.5);
        until("view", 16, kept([&] { live.setView(view); }));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'O2', 'position': [0, 1, 1]}]"));
        until("moved", 16, kept([&] { live.setScene(backend.objects(), backend.environment()); }));
        qInfo("same scene     call %6lld us", kept([&] { live.setScene(backend.objects(), backend.environment()); }));
        // Holding at many moments, and how soon the threads are at rest.
        qint64 longest = 0, all = 0;
        for (int i = 0; i < 60; ++i) {
            view.position.setX(0.5 + i * 0.001);
            live.setView(view);
            QTest::qWait(155 + i * 13 % 200);
            const qint64 took = kept([&] { live.hold(); });
            longest = std::max(longest, took), all += took;
            live.resume();
        }
        qInfo("hold           call %6.1f us, %lld at most of 60", all / 60.0, longest);
        qint64 slowest = 0;
        QVector<qint64> ends;
        for (int i = 0; i < 40; ++i) {
            auto other = std::make_unique<LiveTrace>();
            other->setView(view);
            other->setScene(backend.objects(), backend.environment());
            QTest::qWait(150 + i * 37 % 1400);
            ends << kept([&] { other.reset(); });
            slowest = std::max(slowest, ends.last());
        }
        std::sort(ends.begin(), ends.end());
        qInfo("closing        waits %.1f ms by the middle of 40, %.1f at most", ends[20] / 1000.0, slowest / 1000.0);
        // Every path takes minutes at this size, whatever the scene.
        if (objects < 100)
            until("to the end", 256, 0);
        else
            live.hold();
        QTest::qWait(500);
        const qint64 before = cpu();
        QTest::qWait(3000);
        qInfo("at rest        %lld ms of processor in 3000, %d MB, load %s", cpu() - before, memory(), load().constData());
        live.stop();
        QTest::qWait(1000);
        qInfo("stopped        %d MB", memory());
    }
};

QTEST_MAIN(LiveTraceTests)
#include "livetrace_tests.moc"
