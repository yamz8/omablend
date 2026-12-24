// The traced picture that clears up in the window's view: what it shows, that
// it is never of a scene or view from before, and that starting, holding and
// stopping it at any moment is safe. With no window.

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTest>

#include "backend.h"
#include "livetrace.h"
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
        QCOMPARE(sizes.last(), QSize(50, 37));
        QVERIFY(sizes.size() > 3);
        QCOMPARE(live.picture().format(), QImage::Format_RGBA8888_Premultiplied);

        PathTrace::Settings settings;
        settings.size = {50, 37}, settings.samples = live.wanted(), settings.background = front().background;
        const LiveView view = front();
        const QImage render = PathTrace::render(PathTrace::SceneCopy::of(backend.objects(), backend.environment()),
                                                {view.position, view.rotation, view.fieldOfView, 0, 0}, settings).image;
        QCOMPARE(live.picture(), render.convertToFormat(QImage::Format_RGBA8888_Premultiplied));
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
};

QTEST_MAIN(LiveTraceTests)
#include "livetrace_tests.moc"
