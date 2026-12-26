// The timeline strip on its own: Timeline.qml in a small window of its own
// with the real Theme and Translator and no backend, so it must load
// standalone. A host around it writes down every signal it sends, and with
// `echo` set feeds each back into the strip the way the window will. Every
// test fails on any QML warning. Nothing here looks at pixels: the ruler's
// geometry is read from its items.

#include <QFile>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include "theme.h"
#include "translator.h"

namespace {

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

void items(QQuickItem *from, const QString &name, QList<QQuickItem *> *found) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name && child->isVisible())
            *found << child;
        items(child, name, found);
    }
}

// The host: mirrored the way Main.qml's content is, logging each signal as
// one line of text.
const char *host =
    "import QtQuick\n"
    "Window {\n"
    "    id: host\n"
    "    width: 1000\n"
    "    height: 72\n"
    "    visible: true\n"
    "    color: theme.background\n"
    "    property bool echo: false\n"
    "    property var log: []\n"
    "    function record(line) { log = log.concat([line]) }\n"
    "    Item {\n"
    "        anchors.fill: parent\n"
    "        LayoutMirroring.enabled: Qt.application.layoutDirection === Qt.RightToLeft\n"
    "        LayoutMirroring.childrenInherit: true\n"
    "        Timeline {\n"
    "            id: strip\n"
    "            objectName: \"timeline\"\n"
    "            anchors.fill: parent\n"
    "            onFrameRequested: f => { host.record(\"frame \" + f); if (host.echo) frame = f }\n"
    "            onPlayToggled: { host.record(\"play\"); if (host.echo) playing = !playing }\n"
    "            onLoopToggled: { host.record(\"loop\"); if (host.echo) loop = !loop }\n"
    "            onRangeEdited: (a, b) => { host.record(\"range \" + a + \" \" + b); if (host.echo) { first = a; last = b } }\n"
    "            onFpsEdited: f => { host.record(\"fps \" + f); if (host.echo) fps = f }\n"
    "            onKeySelectionRequested: frames => { host.record(\"select \" + frames.join(\",\")); if (host.echo) selectedKeys = frames }\n"
    "            onKeysMoveRequested: (d, copy) => host.record(\"move \" + d + \" \" + copy)\n"
    "            onKeysDeleteRequested: host.record(\"delete\")\n"
    "            onEaseRequested: e => host.record(\"ease \" + e)\n"
    "            onCurveRequested: b => host.record(\"curve \" + b.objectName)\n"
    "        }\n"
    "    }\n"
    "}\n";

struct Strip {
    QTemporaryDir dir;
    Translator translator;
    Theme theme;
    QQmlEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;
    QQuickItem *timeline = nullptr;

    explicit Strip(const QByteArray &language = "en")
        : translator((write(dir.filePath("language"), language + "\n"), dir.filePath("language"))),
          theme(dir.path()) {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
    }
    ~Strip() {
        delete window;
        QCoreApplication::removeTranslator(&translator);
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QGuiApplication::setLayoutDirection(Qt::LeftToRight);
    }

    bool load(int width = 1000) {
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        QQmlComponent component(&engine);
        // Beside Main.qml in the resources, so Timeline resolves as it does there.
        component.setData(host, QUrl("qrc:/TimelineHost.qml"));
        window = qobject_cast<QQuickWindow *>(component.create());
        if (!window) {
            qWarning().noquote() << component.errorString();
            return false;
        }
        window->resize(width, 72);
        timeline = ::item(window->contentItem(), "timeline");
        if (!timeline || !QTest::qWaitForWindowExposed(window))
            return false;
        window->requestActivate();
        return QTest::qWaitForWindowActive(window);
    }

    void set(const char *name, const QVariant &value) const { timeline->setProperty(name, value); }
    QQuickItem *item(const QString &name) const { return ::item(window->contentItem(), name); }
    QQuickItem *ruler() const { return item("timelineRuler"); }

    QStringList log() const { return window->property("log").toStringList(); }
    void clearLog() const { window->setProperty("log", QVariantList()); }

    // Settles layouts and bindings after a property change.
    void settle() const { QTest::qWait(30); }

    double xOf(int frame) const {
        QVariant x;
        QMetaObject::invokeMethod(timeline, "xOf", Q_RETURN_ARG(QVariant, x), Q_ARG(QVariant, frame));
        return x.toDouble();
    }
    int frameAt(double x) const {
        QVariant frame;
        QMetaObject::invokeMethod(timeline, "frameAt", Q_RETURN_ARG(QVariant, frame), Q_ARG(QVariant, x));
        return frame.toInt();
    }

    // Where frame sits in the ruler's numbers band, and in its keys' lane.
    QPoint scrub(int frame) const { return at(xOf(frame), 10); }
    QPoint lane(int frame) const { return at(xOf(frame), ruler()->height() - 14); }
    QPoint at(double x, double rulerY) const {
        const double y = ruler()->mapToItem(timeline, QPointF(0, rulerY)).y();
        return timeline->mapToScene(QPointF(x, y)).toPoint();
    }

    void click(QPoint point, Qt::KeyboardModifiers modifiers = {}) const {
        QTest::mouseClick(window, Qt::LeftButton, modifiers, point);
    }
    void click(const QString &name) const {
        QQuickItem *target = item(name);
        QVERIFY2(target, qPrintable(name));
        QTest::mouseClick(window, Qt::LeftButton, {},
                          target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint());
    }
    void type(const QString &field, const QByteArray &text, Qt::Key end = Qt::Key_Return) const {
        click(field);
        QVERIFY(item(field)->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier);
        for (char c : text)
            QTest::keyClick(window, c);
        QTest::keyClick(window, end);
    }
    QString text(const QString &name) const { return item(name)->property("text").toString(); }

    QList<QQuickItem *> all(const QString &name) const {
        QList<QQuickItem *> found;
        items(window->contentItem(), name, &found);
        return found;
    }

    bool clean() const {
        if (!warnings.isEmpty())
            qWarning().noquote() << warnings.join('\n');
        return warnings.isEmpty();
    }
};

} // namespace

class TimelineTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }

    void loadsWithoutABackend() {
        Strip s;
        QVERIFY(s.load());
        QVERIFY(s.timeline->implicitHeight() >= 64 && s.timeline->implicitHeight() <= 84);
        for (const char *name : {"timelinePlay", "timelineLoop", "timelineFrame", "timelineFirst", "timelineLast",
                                 "timelineFps", "timelineDeleteKeys", "timelineEase-constant", "timelineEase-linear",
                                 "timelineEase-smooth", "timelineRuler", "playhead"})
            QVERIFY2(s.item(name), name);
        QVERIFY(s.clean());
    }

    void mappingIsExact() {
        Strip s;
        QVERIFY(s.load());
        for (int width : {600, 1000, 1600}) {
            s.window->resize(width, 72);
            for (auto range : {QPair<int, int>{1, 24}, {1, 250}, {0, 100000}, {7, 7}}) {
                s.set("first", range.first);
                s.set("last", range.second);
                s.settle();
                const int step = qMax(1, (range.second - range.first) / 300);
                for (int f = range.first; f <= range.second; f += step)
                    QCOMPARE(s.frameAt(s.xOf(f)), f);
                // Time runs left to right, and the ends stay inside the ruler.
                const double left = s.ruler()->mapToItem(s.timeline, QPointF(0, 0)).x();
                QVERIFY(s.xOf(range.first) >= left);
                QVERIFY(s.xOf(range.second) <= left + s.ruler()->width());
                if (range.first != range.second)
                    QVERIFY(s.xOf(range.first) < s.xOf(range.second));
                // Past either end is the end.
                QCOMPARE(s.frameAt(left - 100), range.first);
                QCOMPARE(s.frameAt(left + s.ruler()->width() + 100), range.second);
            }
        }
        QVERIFY(s.clean());
    }

    void clickingTheRulerRequestsThatFrame() {
        Strip s;
        QVERIFY(s.load());
        s.set("first", 1);
        s.set("last", 100);
        s.settle();
        for (int f : {1, 2, 37, 99, 100})
            s.click(s.scrub(f));
        QCOMPARE(s.log(), (QStringList{"frame 1", "frame 2", "frame 37", "frame 99", "frame 100"}));
        QVERIFY(s.clean());
    }

    void draggingScrubsThroughEveryFrame() {
        Strip s;
        QVERIFY(s.load());
        s.set("first", 1);
        s.set("last", 60);
        s.window->setProperty("echo", true);
        s.settle();
        QTest::mousePress(s.window, Qt::LeftButton, {}, s.scrub(10));
        QStringList expected{"frame 10"};
        for (int f = 11; f <= 20; ++f) {
            QTest::mouseMove(s.window, s.scrub(f));
            expected << QString("frame %1").arg(f);
        }
        // Back, and past both ends: it stops at the range's ends.
        QTest::mouseMove(s.window, s.scrub(18));
        expected << "frame 18";
        QTest::mouseMove(s.window, QPoint(40, s.scrub(1).y()));
        expected << "frame 1";
        QTest::mouseMove(s.window, QPoint(2, s.scrub(1).y()));
        QTest::mouseMove(s.window, QPoint(s.window->width() - 2, s.scrub(1).y()));
        expected << "frame 60";
        QTest::mouseRelease(s.window, Qt::LeftButton, {}, QPoint(s.window->width() - 2, s.scrub(1).y()));
        QCOMPARE(s.log(), expected);
        QCOMPARE(s.timeline->property("frame").toInt(), 60);
        QVERIFY(s.clean());
    }

    void playAndLoopButtonsAsk() {
        Strip s;
        QVERIFY(s.load());
        s.window->setProperty("echo", true);
        s.set("loop", false);
        s.click("timelinePlay");
        QVERIFY(s.timeline->property("playing").toBool());
        s.click("timelinePlay");
        s.click("timelineLoop");
        QCOMPARE(s.log(), (QStringList{"play", "play", "loop"}));
        QVERIFY(s.timeline->property("loop").toBool());
        // The buttons never take the keyboard from a click.
        QVERIFY(!s.item("timelinePlay")->hasActiveFocus());
        QVERIFY(s.clean());
    }

    void typingAFrameRequestsIt() {
        Strip s;
        QVERIFY(s.load());
        s.set("first", 1);
        s.set("last", 250);
        s.set("frame", 5);
        s.type("timelineFrame", "120");
        QCOMPARE(s.log(), QStringList{"frame 120"});
        QVERIFY(!s.item("timelineFrame")->hasActiveFocus());
        // Out of the range, it is clamped to it; nudged, it moves by one.
        s.clearLog();
        s.type("timelineFrame", "900");
        s.type("timelineFrame", "0");
        QCOMPARE(s.log(), (QStringList{"frame 250", "frame 1"}));
        s.clearLog();
        s.click("timelineFrame");
        QTest::keyClick(s.window, Qt::Key_Up);
        QTest::keyClick(s.window, Qt::Key_Up);
        QCOMPARE(s.text("timelineFrame"), QString("7"));
        QTest::keyClick(s.window, Qt::Key_Down);
        QTest::keyClick(s.window, Qt::Key_Return);
        QCOMPARE(s.log(), QStringList{"frame 6"});
        // Escape puts the shown frame back and sends nothing.
        s.clearLog();
        s.type("timelineFrame", "42", Qt::Key_Escape);
        QVERIFY(s.log().isEmpty());
        QVERIFY(!s.item("timelineFrame")->hasActiveFocus());
        QCOMPARE(s.text("timelineFrame"), QString("5"));
        // Nor does leaving it untouched.
        s.click("timelineFrame");
        QTest::keyClick(s.window, Qt::Key_Return);
        QVERIFY(s.log().isEmpty());
        QVERIFY(s.clean());
    }

    void rangeAndRateAreClamped() {
        Strip s;
        QVERIFY(s.load());
        s.window->setProperty("echo", true);
        s.set("first", 1);
        s.set("last", 250);
        s.set("fps", 24);
        s.type("timelineLast", "100");
        s.type("timelineFirst", "-5");
        s.type("timelineLast", "-3");
        // A start past the end takes the end along.
        s.type("timelineFirst", "40");
        s.type("timelineFirst", "60");
        s.type("timelineFps", "500");
        s.type("timelineFps", "0");
        s.type("timelineFps", "30");
        QCOMPARE(s.log(), (QStringList{"range 1 100", "range 0 100", "range 0 0", "range 40 40", "range 60 60",
                                       "fps 120", "fps 1", "fps 30"}));
        QCOMPARE(s.text("timelineFirst"), QString("60"));
        QCOMPARE(s.text("timelineFps"), QString("30"));
        // Up and Down nudge within the same limits.
        s.clearLog();
        s.click("timelineFps");
        QTest::keyClick(s.window, Qt::Key_Down);
        QTest::keyClick(s.window, Qt::Key_Return);
        QCOMPARE(s.log(), QStringList{"fps 29"});
        QVERIFY(s.clean());
    }

    void keyMarkersSitOnTheirFrames() {
        Strip s;
        QVERIFY(s.load());
        s.set("first", 1);
        s.set("last", 100);
        s.set("keys", QVariantList{1, 10, 50, 100, 150});
        s.set("otherKeys", QVariantList{10, 20, 0});
        s.set("selectedKeys", QVariantList{50});
        s.settle();
        // Frames outside the range are not drawn.
        const auto markers = s.all("keyMarker");
        QCOMPARE(markers.size(), 4);
        for (QQuickItem *marker : markers) {
            const int frame = marker->property("frame").toInt();
            const double center = marker->mapToItem(s.timeline, QPointF(marker->width() / 2, 0)).x();
            QVERIFY(qAbs(center - s.xOf(frame)) < 0.01);
        }
        // Another object's key under one of the selection's is drawn once.
        const auto others = s.all("otherKeyMarker");
        QCOMPARE(others.size(), 1);
        QCOMPARE(others.first()->property("frame").toInt(), 20);
        QVERIFY(s.clean());
    }

    void clickingKeysSelectsThem() {
        Strip s;
        QVERIFY(s.load());
        s.set("first", 1);
        s.set("last", 100);
        s.set("keys", QVariantList{10, 20, 30});
        s.set("otherKeys", QVariantList{60});
        s.window->setProperty("echo", true);
        s.settle();
        s.click(s.lane(20));
        s.click(s.lane(30), Qt::ShiftModifier);
        // Shift on a selected key takes it out; a plain click on one of
        // several makes it the only one.
        s.click(s.lane(10), Qt::ShiftModifier);
        s.click(s.lane(20), Qt::ShiftModifier);
        s.click(s.lane(30));
        // Another object's key is not selectable: a click there clears, as
        // a click on empty lane does.
        s.click(s.lane(60));
        s.click(s.lane(30));
        s.click(s.lane(45));
        QCOMPARE(s.log(), (QStringList{"select 20", "select 20,30", "select 20,30,10", "select 30,10", "select 30",
                                       "select ", "select 30", "select "}));
        // A click in the numbers above a key scrubs instead.
        s.clearLog();
        s.click(s.scrub(20));
        QCOMPARE(s.log(), QStringList{"frame 20"});
        QVERIFY(s.clean());
    }

    void draggingKeysMovesThem() {
        Strip s;
        QVERIFY(s.load());
        s.set("first", 1);
        s.set("last", 100);
        s.set("keys", QVariantList{10, 20, 30});
        s.set("selectedKeys", QVariantList{10, 20});
        s.settle();

        // Both selected keys travel, drawn where they would land.
        QTest::mousePress(s.window, Qt::LeftButton, {}, s.lane(20));
        QTest::mouseMove(s.window, s.lane(22));
        QTest::mouseMove(s.window, s.lane(25));
        for (QQuickItem *marker : s.all("keyMarker")) {
            const int frame = marker->property("frame").toInt();
            const double center = marker->mapToItem(s.timeline, QPointF(marker->width() / 2, 0)).x();
            QVERIFY(qAbs(center - s.xOf(frame == 30 ? 30 : frame + 5)) < 0.01);
        }
        QVERIFY(s.log().isEmpty());
        QTest::mouseRelease(s.window, Qt::LeftButton, {}, s.lane(25));
        QCOMPARE(s.log(), QStringList{"move 5 false"});
        // Released, the markers are back where the properties say.
        for (QQuickItem *marker : s.all("keyMarker")) {
            const double center = marker->mapToItem(s.timeline, QPointF(marker->width() / 2, 0)).x();
            QVERIFY(qAbs(center - s.xOf(marker->property("frame").toInt())) < 0.01);
        }

        // Ctrl held at release copies; leftwards is negative.
        s.clearLog();
        QTest::mousePress(s.window, Qt::LeftButton, {}, s.lane(10));
        QTest::mouseMove(s.window, s.lane(7));
        QTest::mouseMove(s.window, s.lane(6));
        QTest::mouseRelease(s.window, Qt::LeftButton, Qt::ControlModifier, s.lane(6));
        QCOMPARE(s.log(), QStringList{"move -4 true"});

        // An unselected key is selected by the press and dragged alone.
        s.clearLog();
        QTest::mousePress(s.window, Qt::LeftButton, {}, s.lane(30));
        QTest::mouseMove(s.window, s.lane(33));
        QTest::mouseMove(s.window, s.lane(40));
        QTest::mouseRelease(s.window, Qt::LeftButton, {}, s.lane(40));
        QCOMPARE(s.log(), (QStringList{"select 30", "move 10 false"}));

        // A drag back to where it started moves nothing.
        s.clearLog();
        QTest::mousePress(s.window, Qt::LeftButton, {}, s.lane(20));
        QTest::mouseMove(s.window, s.lane(26));
        QTest::mouseMove(s.window, s.lane(20));
        QTest::mouseRelease(s.window, Qt::LeftButton, {}, s.lane(20));
        QVERIFY(s.log().isEmpty());
        QVERIFY(s.clean());
    }

    void easeAndDeleteActOnSelectedKeys() {
        Strip s;
        QVERIFY(s.load());
        s.set("keys", QVariantList{10, 20});
        // With no key selected they are off.
        s.click("timelineEase-smooth");
        s.click("timelineDeleteKeys");
        QVERIFY(s.log().isEmpty());
        s.set("selectedKeys", QVariantList{10});
        s.set("ease", "linear");
        s.settle();
        QVERIFY(s.item("timelineEase-linear")->property("on").toBool());
        QVERIFY(!s.item("timelineEase-smooth")->property("on").toBool());
        s.click("timelineEase-constant");
        s.click("timelineEase-linear");
        s.click("timelineEase-smooth");
        for (const char *ease : {"through", "easeIn", "easeOut", "overshoot", "bounce"})
            s.click(QString("timelineEase-%1").arg(ease));
        s.click("timelineDeleteKeys");
        QCOMPARE(s.log(), (QStringList{"ease constant", "ease linear", "ease smooth", "ease through", "ease easeIn", "ease easeOut",
                                       "ease overshoot", "ease bounce", "delete"}));
        QVERIFY(s.clean());
    }

    // An ease no button gives is shown on one more, and the ruler stays put.
    void anEaseOfItsOwnIsShown() {
        Strip s;
        QVERIFY(s.load());
        s.set("keys", QVariantList{10, 20});
        s.settle();
        const double before = s.xOf(10);
        QQuickItem *own = s.item("timelineEase-own");
        QVERIFY(own && own->isVisible() && !own->isEnabled());
        s.set("selectedKeys", QVariantList{10});
        s.set("ease", "linear");
        s.settle();
        QVERIFY(own->isEnabled());
        QVERIFY(!own->property("on").toBool());
        QCOMPARE(own->property("tip").toString(), QString("Shape the curve"));
        QStringList said;
        for (const char *ease : {"[0.68, -0.6, 0.32, 1.6]", "[0, 0, 0, 0]", "anticipate", "anticipateOvershoot", "elastic"}) {
            s.set("ease", ease);
            s.settle();
            QVERIFY(own->isVisible());
            QVERIFY(own->property("on").toBool());
            for (const char *other : {"linear", "smooth", "overshoot"})
                QVERIFY(!s.item(QString("timelineEase-%1").arg(other))->property("on").toBool());
            QCOMPARE(s.xOf(10), before);
            said << s.timeline->property("easeHint").toString();
            QCOMPARE(own->property("tip").toString().isEmpty(), false);
        }
        QVERIFY2(said[0].contains("0.68, -0.6, 0.32, 1.6"), qPrintable(said[0]));
        QCOMPARE(QSet<QString>(said.cbegin(), said.cend()).size(), 5);
        s.click("timelineEase-own");
        QCOMPARE(s.log(), QStringList{"curve timelineEase-own"});
        s.set("selectedKeys", QVariantList());
        s.settle();
        QVERIFY(!own->isEnabled());
        QVERIFY(!own->property("on").toBool());
        QVERIFY(s.clean());
    }

    void disabledDoesNothing() {
        Strip s;
        QVERIFY(s.load());
        s.set("first", 1);
        s.set("last", 100);
        s.set("keys", QVariantList{10, 20});
        s.set("selectedKeys", QVariantList{10});
        s.set("enabled", false);
        s.settle();
        QVERIFY(s.timeline->opacity() < 1);
        for (const char *name : {"timelinePlay", "timelineLoop", "timelineEase-smooth", "timelineDeleteKeys"})
            s.click(name);
        s.click(s.scrub(40));
        s.click(s.lane(20));
        QTest::mousePress(s.window, Qt::LeftButton, {}, s.lane(10));
        QTest::mouseMove(s.window, s.lane(14));
        QTest::mouseMove(s.window, s.lane(18));
        QTest::mouseRelease(s.window, Qt::LeftButton, {}, s.lane(18));
        for (const char *field : {"timelineFrame", "timelineFirst", "timelineLast", "timelineFps"}) {
            s.click(field);
            QVERIFY(!s.item(field)->hasActiveFocus());
            for (char c : QByteArray("7"))
                QTest::keyClick(s.window, c);
            QTest::keyClick(s.window, Qt::Key_Return);
        }
        QVERIFY(s.log().isEmpty());
        QVERIFY(s.clean());
    }

    void labelsNeverOverlap() {
        Strip s;
        QVERIFY(s.load());
        // Off the range, so the playhead hides none of the numbers.
        s.set("frame", -1);
        for (int width : {600, 1600}) {
            s.window->resize(width, 72);
            for (auto range : {QPair<int, int>{1, 24}, {1, 250}, {0, 100000}}) {
                s.set("first", range.first);
                s.set("last", range.second);
                s.settle();
                auto labels = s.all("rulerLabel");
                QVERIFY2(labels.size() >= 2, qPrintable(QString("%1 at %2").arg(range.second).arg(width)));
                std::sort(labels.begin(), labels.end(), [](QQuickItem *a, QQuickItem *b) { return a->x() < b->x(); });
                for (int i = 0; i < labels.size(); ++i) {
                    QVERIFY(labels[i]->width() > 0);
                    // Inside the ruler, and clear of the next number.
                    QVERIFY(labels[i]->x() >= 0);
                    QVERIFY(labels[i]->x() + labels[i]->width() <= s.ruler()->width());
                    if (i + 1 < labels.size())
                        QVERIFY2(labels[i]->x() + labels[i]->width() + 4 <= labels[i + 1]->x(),
                                 qPrintable(QString("%1–%2 at %3: %4 and %5 touch").arg(range.first).arg(range.second)
                                                .arg(width).arg(labels[i]->property("text").toString(),
                                                                labels[i + 1]->property("text").toString())));
                }
                // And not so sparse that the ruler says little: at least its ends and
                // a middle, even 100000 frames in the narrowest window.
                QVERIFY2(labels.size() >= 3, qPrintable(QString("%1–%2 at %3: %4 numbers in %5 px")
                                                            .arg(range.first).arg(range.second).arg(width)
                                                            .arg(labels.size()).arg(s.ruler()->width())));
            }
        }
        QVERIFY(s.clean());
    }

    void loadsInDanishAndArabic() {
        {
            Strip s("da");
            QVERIFY(s.load());
            QCOMPARE(s.timeline->property("frame").toInt(), 1);
            s.set("last", 100000);
            s.settle();
            // No group separator in a frame number.
            QCOMPARE(s.text("timelineLast"), QString("100000"));
            QVERIFY(s.clean());
        }
        {
            Strip s("ar");
            QVERIFY(s.load());
            QCOMPARE(QGuiApplication::layoutDirection(), Qt::RightToLeft);
            s.set("first", 1);
            s.set("last", 100);
            s.settle();
            // The blocks mirror, the ruler doesn't: play on the right, start
            // and end on the left, time still left to right.
            const double ruler = s.ruler()->mapToScene(QPointF(0, 0)).x();
            QVERIFY(s.item("timelinePlay")->mapToScene(QPointF(0, 0)).x() > ruler + s.ruler()->width());
            QVERIFY(s.item("timelineFps")->mapToScene(QPointF(0, 0)).x() < ruler);
            QVERIFY(s.xOf(1) < s.xOf(100));
            s.click(s.scrub(30));
            QCOMPARE(s.log(), QStringList{"frame 30"});
            QVERIFY(s.clean());
        }
    }
};

QTEST_MAIN(TimelineTests)
#include "timeline_tests.moc"
