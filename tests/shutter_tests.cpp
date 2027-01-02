// Motion blur in the plain render (shuttermoments.h, lensrender.h), and the
// halo round what glows in the traced one (halo.h). A blurred picture is held
// against what it stands for, the mean of the light of its moments, each drawn
// as a still, and against the traced one of the same frame.

#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QOpenGLContext>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "course.h"
#include "describe.h"
#include "gpu.h"
#include "halo.h"
#include "modifiers.h"
#include "offscreenrender.h"
#include "pathmotion.h"
#include "pathtrace.h"
#include "scenediff.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownscene.h"
#include "shuttermoments.h"

namespace {
bool s_draws = false;

bool apply(Backend &backend, const QString &text, QString *error = nullptr) {
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8());
    if (!document.isArray())
        qFatal("Bad test JSON: %s", qPrintable(text));
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, document.array(), &results, &why, &failedAt);
    if (error)
        *error = why;
    else if (!ok)
        qWarning().noquote() << why;
    return ok;
}

const QSize small(192, 108);

// A dim, even light, so that nothing in a still is too bright for a picture.
const QString room = "[{'op':'scene','first':1,'last':48,'width':192,'height':108,'shutter':0.5,'view':'standard','environment':{'kind':'studio','strength':0.5,'key':'on'}},"
                     " {'op':'add','kind':'camera','name':'Eye','position':[0,0,6],'rotation':[0,0,0],'fov':40},"
                     " {'op':'add','kind':'cube','name':'Wall','position':[0,0,-2],'scale':[16,9,0.1],'color':'#506080'}";
// From one value to another over the frames 23 to 25, evenly.
QString moves(const char *object, const char *channel, const char *from, const char *to) {
    return QString(", {'op':'key','object':'%1','channel':'%2','keys':[{'frame':23,'value':%3,'ease':'linear'},{'frame':25,'value':%4}]}")
        .arg(object, channel, from, to);
}
const QString ball = ", {'op':'add','kind':'sphere','name':'Ball','color':'#c03020'}";
const QString row = ", {'op':'add','kind':'cube','name':'Row','color':'#c0a030','modifiers':[{'type':'recipe','inputs':{'now':'%1'},'recipe':{'name':'Row','inputs':{'now':1},"
                    "'nodes':{'b':{'node':'cube','size':0.5},'g':{'node':'grid','count':['%2',1,1],'step':[1,0,0]},"
                    "'all':{'node':'copy','of':'b','on':'g','move':[0,'%3',0]}},'result':'all'}}]}";
const QString arm = ", {'op':'lathe','name':'Arm','profile':[[0,-1.5],[0.25,-1.5],[0.25,-1],[0.25,-0.5],[0.25,-0.1],[0.25,0.1],[0.25,0.5],[0.25,1],[0.25,1.5],[0,1.5]],'segments':16,'color':'#d08a50'}"
                    ", {'op':'skeleton','bones':[{'name':'Upper','head':[0,-1.5,0],'tail':[0,0,0]},{'name':'Fore','parent':'Upper','head':[0,0,0],'tail':[0,1.5,0]}]}"
                    ", {'op':'skin','object':'Arm','root':'Upper'}, {'op':'key','object':'Fore','channel':'rotation','keys':[{'frame':23,'value':[90,0,60],'ease':'linear'},{'frame':25,'value':[90,0,-60]}]}";

// Over ten frames on an ease of four numbers, which goes fast by frame 21 and is
// slowing down at 24.
const QString onACurve = ", {'op':'key','object':'Ball','channel':'position','keys':[{'frame':18,'value':[-3,0,0],'ease':[0.7,0,0.1,1]},{'frame':28,'value':[3,0,0]}]}";

const SceneObject &named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return object;
    qFatal("There is no %s", qPrintable(name));
}
int rowOf(const QVector<SceneObject> &objects, const QString &name) { return int(&named(objects, name) - objects.constData()); }

float lightOf(int byte) {
    const float c = float(byte) / 255;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

// The mean of the light of pictures.
struct Mean {
    std::vector<double> sum;
    int count = 0;
    void add(const QImage &image) {
        const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
        sum.resize(size_t(rgb.width()) * size_t(rgb.height()) * 3);
        for (int y = 0; y < rgb.height(); ++y)
            for (int x = 0; x < 3 * rgb.width(); ++x)
                sum[size_t(y) * size_t(rgb.width()) * 3 + size_t(x)] += double(lightOf(rgb.constScanLine(y)[x]));
        ++count;
    }
    // How far a picture is from it, in light: on average and at most, over
    // blocks so that it isn't the pictures' own steps.
    std::pair<double, double> apart(const QImage &image) const {
        const QImage rgb = image.convertToFormat(QImage::Format_RGB888);
        double all = 0, most = 0;
        int blocks = 0;
        for (int y = 0; y + 3 <= rgb.height(); y += 3)
            for (int x = 0; x + 3 <= rgb.width(); x += 3)
                for (int c = 0; c < 3; ++c, ++blocks) {
                    double off = 0;
                    for (int j = 0; j < 3; ++j)
                        for (int i = 0; i < 3; ++i) {
                            const size_t at = size_t(3 * (x + i) + c);
                            off += double(lightOf(rgb.constScanLine(y + j)[at])) - sum[size_t(y + j) * size_t(rgb.width()) * 3 + at] / count;
                        }
                    all += std::abs(off / 9), most = std::max(most, std::abs(off / 9));
                }
        return {all / blocks, most};
    }
};
} // namespace

class ShutterTests : public QObject {
    Q_OBJECT

    QImage drawn(OffscreenRenderer &renderer) {
        SceneError::Kind problem = SceneError::None;
        QString detail;
        const QImage image = renderer.render(&problem, &detail);
        if (image.isNull())
            qWarning().noquote() << "Not drawn:" << detail;
        return image;
    }

private slots:
    void asManyAsItTakes() {
        QCOMPARE(momentsFor(0), 0);
        QCOMPARE(momentsFor(0.2), 0);
        QCOMPARE(momentsFor(2), fewestMoments);
        QCOMPARE(momentsFor(60), 40);
        QCOMPARE(momentsFor(1e9), mostMoments);
        QVERIFY(!momentsLimited(180));
        QVERIFY(momentsLimited(200));
    }

    // How far things go, in pixels of the whole picture.
    void asFarAsItIsSeenToGo_data() {
        QTest::addColumn<QString>("scene");
        QTest::addColumn<double>("least");
        QTest::addColumn<double>("most");
        const auto add = [](const char *name, const QString &scene, double least, double most) { QTest::newRow(name) << scene + "]" << least << most; };
        // 24.7 pixels a unit where the ball's middle is, and more at its near side.
        add("ball", room + ball + moves("Ball", "position", "[-2,0,0]", "[2,0,0]"), 24.7, 28.5);
        add("ball that is hidden", room + ball + moves("Ball", "position", "[-2,0,0]", "[2,0,0]") + ", {'op':'set','object':'Ball','visible':false}", 0, 0);
        add("ball far out of the picture", room + ball + moves("Ball", "position", "[48,0,0]", "[52,0,0]"), 0, 0);
        add("post higher than the picture", room + ", {'op':'add','kind':'cube','name':'Post','scale':[0.6,9,0.1]}" + moves("Post", "position", "[-2,0,0]", "[2,0,0]"), 24.7, 26);
        add("floor beyond it all round", room + ", {'op':'add','kind':'cube','name':'Sheet','scale':[30,30,0.1]}" + moves("Sheet", "position", "[-2,0,0]", "[2,0,0]"), 24.7, 26);
        // Of four hundred small cubes one goes, or lies far out as all turn.
        const QString many = ", {'op':'add','kind':'cube','name':'Many','modifiers':[{'type':'recipe','inputs':{'now':'%1'},'recipe':{'name':'Many','inputs':{'now':1},"
                             "'nodes':{'b':{'node':'cube','size':0.04},'g':{'node':'grid','count':[20,1,20],'step':[0.05,0,0.05]},"
                             "'all':{'node':'copy','of':'b','on':'g','move':[0,'if(abs(index - 138) < 0.5, %2, 0)',0]}},'result':'all'}}]}";
        add("one of many", room + many.arg("frame", "now * 2 - 48"), 23.5, 28);
        add("one far out", room + many.arg("1", "2") + moves("Many", "rotation", "[0,0,0]", "[0,0,90]"), 17, 24);
        // A quarter of a turn of what reaches 1.4 out.
        add("wheel", room + ", {'op':'add','kind':'cube','name':'Spoke','scale':[2.8,0.2,0.2]}" + moves("Spoke", "rotation", "[0,0,0]", "[0,0,360]"), 53, 58);
        // Five degrees: 13 pixels in the middle of the picture, and more at its sides.
        add("camera", room + moves("Eye", "rotation", "[0,-10,0]", "[0,10,0]"), 13, 19);
        add("recipe", room + row.arg("frame", "3", "now * 2 - 48"), 24, 29);
        add("skin", room + arm, 15, 40);
        add("only a colour", room + ball + moves("Ball", "color", "'#ff0000'", "'#0000ff'"), 0, 0);
        add("nothing", room + ball, 0, 0);
    }
    void asFarAsItIsSeenToGo() {
        QFETCH(QString, scene);
        QFETCH(double, least);
        QFETCH(double, most);
        Backend backend;
        QVERIFY(apply(backend, scene));
        backend.setCurrentFrame(24);
        ShutterMoments moments(backend.storedObjects(), backend.objects(), 24, 0.5);
        const double pixels = moments.farthest(backend.timing(), rowOf(backend.objects(), "Eye"), small, QRectF(0, 0, 1, 1));
        QVERIFY2(pixels >= least && pixels <= most, qPrintable(QString::number(pixels)));
    }

    // Everything is where the traced render has it at the same time, and what
    // jumps is held where that holds it.
    void momentsAreTheTracedOnes() {
        Backend backend;
        QVERIFY(apply(backend, room + ball + ", {'op':'add','kind':'cube','name':'Hub'}, {'op':'add','kind':'cube','name':'Seat','parent':'Hub','position':[1.8,0,0]}"
                                   + moves("Ball", "position", "[-2,0,0]", "[2,1,0]") + moves("Hub", "rotation", "[0,0,0]", "[0,0,300]")
                                   + ", {'op':'add','kind':'cube','name':'Leaper'}, {'op':'key','object':'Leaper','channel':'position','keys':[{'frame':1,'value':[-3,0,0],'ease':'constant'},"
                                     "{'frame':24,'value':[1,1,0],'ease':'linear'},{'frame':25,'value':[2,1,0]}]}"
                                     ", {'op':'key','object':'Ball','channel':'color','keys':[{'frame':23,'value':'#ff0000','ease':'linear'},{'frame':25,'value':'#0000ff'}]}"
                                     ", {'op':'add','kind':'cube','name':'Blink'}, {'op':'key','object':'Blink','channel':'visible','keys':[{'frame':1,'value':false},{'frame':24,'value':true}]}]"));
        backend.setCurrentFrame(24);
        const QVector<SceneObject> shown = backend.objects();
        ShutterMoments moments(backend.storedObjects(), shown, 24, 0.5);
        PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
        PathTrace::Eye eye;
        PathTrace::addMotion(&copy, &eye, backend.storedObjects(), rowOf(shown, "Eye"), 24, 0.5);
        for (const char *name : {"Ball", "Seat", "Leaper"}) {
            const int row = rowOf(shown, name);
            const auto body = std::find_if(copy.bodies.cbegin(), copy.bodies.cend(), [&](const PathTrace::SceneCopy::Body &one) { return one.row == row; });
            QVERIFY(body->during.size() > 1);
            for (int i = 0; i < body->during.size(); ++i) {
                const QVector3D place = moments.at(double(i) / double(body->during.size() - 1))[row].position;
                QVERIFY2((place - body->during[i].column(3).toVector3D()).length() < 1e-5f, name);
            }
        }
        // Held at the leap, seen as at the frame, and of the frame's colour.
        const QVector<SceneObject> opening = moments.at(0);
        QCOMPARE(named(opening, "Leaper").position, QVector3D(1, 1, 0));
        QVERIFY(named(opening, "Blink").visible);
        QCOMPARE(named(opening, "Ball").color, named(shown, "Ball").color);
        QCOMPARE(moments.at(0.5)[rowOf(shown, "Ball")].position, named(shown, "Ball").position);
    }

    // Between two frames an ease of four numbers is where its curve is then,
    // solved here by halving alone, and not on the line from frame to frame.
    void aCurveIsFollowedBetweenTheFrames() {
        Backend backend;
        QVERIFY(apply(backend, room + ball + onACurve + "]"));
        backend.setCurrentFrame(24);
        const QVector<SceneObject> shown = backend.objects();
        const int row = rowOf(shown, "Ball");
        ShutterMoments moments(backend.storedObjects(), shown, 24, 1);
        PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
        PathTrace::Eye eye;
        PathTrace::addMotion(&copy, &eye, backend.storedObjects(), rowOf(shown, "Eye"), 24, 1);
        const auto body = std::find_if(copy.bodies.cbegin(), copy.bodies.cend(), [&](const PathTrace::SceneCopy::Body &one) { return one.row == row; });
        QVERIFY(body->during.size() > 2);
        const auto along = [](double p, double a, double b) { return 3 * (1 - p) * (1 - p) * p * a + 3 * (1 - p) * p * p * b + p * p * p; };
        double bend = 0;
        QVector<double> places;
        for (int i = 0; i < body->during.size(); ++i) {
            const double time = double(i) / double(body->during.size() - 1), way = (24 + time - 0.5 - 18) / 10;
            double low = 0, high = 1;
            for (int step = 0; step < 50; ++step)
                (along((low + high) / 2, 0.7, 0.1) < way ? low : high) = (low + high) / 2;
            const double place = -3 + 6 * along(low, 0, 1);
            QVERIFY2(std::abs(double(moments.at(time)[row].position.x()) - place) < 1e-5, qPrintable(QString::number(time)));
            QVERIFY2(std::abs(double(body->during[i].column(3).x()) - place) < 1e-5, qPrintable(QString::number(time)));
            places << place;
        }
        for (int i = 0; i < places.size(); ++i)
            bend = std::max(bend, std::abs(places[i] - places.first() - (places.last() - places.first()) * i / double(places.size() - 1)));
        QVERIFY2(bend > 0.02, qPrintable(QString::number(bend)));
    }

    // A recipe goes on between the frames, and where it leaps, into other
    // points or as far at once as that, it is held at the frame's side.
    void recipesGoOnAndLeapsAreHeld() {
        const auto lowest = [](const SceneObject &object) {
            float y = 1e9f;
            for (const QVector3D &point : drawnMesh(object).vertices)
                y = std::min(y, point.y());
            return y;
        };
        const auto at = [&](const QString &scene, double time, int *corners) {
            Backend backend;
            if (!apply(backend, room + scene + "]"))
                return 0.0f;
            backend.setCurrentFrame(24);
            ShutterMoments moments(backend.storedObjects(), backend.objects(), 24, 1);
            const QVector<SceneObject> then = moments.at(time);
            *corners = int(drawnMesh(named(then, "Row")).vertices.size());
            return lowest(named(then, "Row"));
        };
        int corners = 0;
        const QString goes = row.arg("frame", "3", "now * 2");
        QCOMPARE(at(goes, 0, &corners), 46.75f);
        QCOMPARE(at(goes, 1, &corners), 48.75f);
        // From one step to the next at the frame, and still in between.
        const QString leaps = row.arg("floor(frame)", "3", "now * 2");
        QCOMPARE(at(leaps, 0, &corners), 47.75f);
        QCOMPARE(at(leaps, 1, &corners), 47.75f);
        const QString grows = row.arg("frame", "if(now > 24.2, 5, 3)", "now * 2");
        QCOMPARE(at(grows, 0, &corners), 46.75f);
        QCOMPARE(corners, 24);
        const float held = at(grows, 1, &corners);
        QCOMPARE(corners, 24);
        QVERIFY2(held > 48 && held <= 48.15f + 0.01f, qPrintable(QString::number(held)));
    }

    // While moments are shown nothing stored changes, nor the frame, and then
    // all is as it was. The window's render goes through them on a copy.
    void theSceneIsLeftAsItWas() {
        Backend backend;
        QVERIFY(apply(backend, room + ball + moves("Ball", "position", "[-2,0,0]", "[2,0,0]") + "]"));
        backend.setCurrentFrame(24);
        const QByteArray stored = sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing());
        const int ballRow = rowOf(backend.objects(), "Ball");
        const QVector3D place = backend.objects()[ballRow].position;
        ShutterMoments moments(backend.storedObjects(), backend.objects(), 24, 0.5);
        backend.showMoment(moments.at(1), 0.25 / 24);
        QVERIFY(backend.objects()[ballRow].position != place);
        QCOMPARE(backend.data(backend.index(ballRow), Backend::PositionRole).value<QVector3D>(), backend.objects()[ballRow].position);
        QCOMPARE(backend.currentFrame(), 24);
        backend.endMoments();
        QCOMPARE(backend.objects()[ballRow].position, place);
        QCOMPARE(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()), stored);
        auto *copy = qobject_cast<Backend *>(backend.renderScene());
        QVERIFY(copy && copy != &backend);
        QCOMPARE(copy->currentFrame(), 24);
        QCOMPARE(copy->objects()[ballRow].position, place);
        QCOMPARE(copy->activeCameraId(), backend.activeCameraId());
        backend.endRenderScene(copy);
        backend.setShutter(0);
        QCOMPARE(backend.renderScene(), &backend);
    }

    void aBlurIsTheMeanOfItsMoments_data() {
        QTest::addColumn<QString>("scene");
        const auto add = [](const char *name, const QString &scene) { QTest::newRow(name) << scene + "]"; };
        add("ball that passes behind a post", room + ball + ", {'op':'add','kind':'cube','name':'Post','position':[0,0,1],'scale':[0.3,3,0.3],'color':'#a0a090'}" + moves("Ball", "position", "[-3,0,0]", "[3,0.5,0]"));
        // Half of its moments are the very same, and each of them counts.
        add("ball that comes to rest", room + ball + ", {'op':'key','object':'Ball','channel':'position','keys':[{'frame':22,'value':[-4,0,0],'ease':'linear'},{'frame':24,'value':[0,0,0]}]}");
        add("ball on a curve", room + ball + onACurve);
        add("wheel", room + ", {'op':'add','kind':'cube','name':'Spoke','scale':[2.8,0.35,0.2],'color':'#c09020'}" + moves("Spoke", "rotation", "[0,0,0]", "[0,0,360]"));
        add("camera", room + ball + moves("Eye", "rotation", "[0,-10,0]", "[0,10,0]"));
        add("bent skin", room + arm);
        add("recipe", room + row.arg("frame", "3", "now * 2 - 48"));
        add("particles", room + ", {'op':'add','kind':'sphere','name':'Mouth','position':[-2,0,0],'scale':0.1}"
                                ", {'op':'particles','object':'Mouth','emitFrom':'point','showEmitter':false,'rate':300,'life':1,'direction':[1,0,0],'cone':20,'speed':5,'look':'ball','size':0.12,'color':'#c0c0b0'}");
    }
    void aBlurIsTheMeanOfItsMoments() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("no GPU to draw with");
        QFETCH(QString, scene);
        Backend backend;
        QVERIFY(apply(backend, scene));
        backend.setCurrentFrame(24);
        OffscreenRenderer renderer(&backend);
        const QImage blurred = drawn(renderer);
        QVERIFY(!blurred.isNull());
        const int count = renderer.moments();
        QVERIFY(count >= fewestMoments);
        // The same moments, each a picture of its own.
        ShutterMoments moments(backend.storedObjects(), backend.objects(), 24, 0.5);
        backend.setShutter(0);
        const QImage still = drawn(renderer);
        QCOMPARE(renderer.moments(), 0);
        Mean mean;
        for (int i = 0; i < count; ++i) {
            const double time = (i + 0.5) / count;
            backend.showMoment(moments.at(time), (time - 0.5) * 0.5 / 24);
            mean.add(drawn(renderer));
        }
        backend.endMoments();
        const auto [typical, most] = mean.apart(blurred);
        const auto [sharp, sharpest] = mean.apart(still);
        qInfo("%d moments: %.5f off their mean and %.5f at most; the still %.5f and %.5f", count, typical, most, sharp, sharpest);
        QVERIFY2(typical < 0.0015, qPrintable(QString::number(typical)));
        QVERIFY2(most < 0.01, qPrintable(QString::number(most)));
        QVERIFY(sharpest > 8 * most);
    }

    // With the shutter open and nothing that goes anywhere, the picture is the
    // one there was, drawn once.
    void nothingMovesNothingChanges() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("no GPU to draw with");
        Backend backend;
        QVERIFY(apply(backend, room + ball + moves("Ball", "position", "[-3,0,0]", "[1,0,0]") + "]"));
        OffscreenRenderer renderer(&backend);
        backend.setCurrentFrame(40);
        const QImage open = drawn(renderer);
        QCOMPARE(renderer.moments(), 0);
        backend.setShutter(0);
        QCOMPARE(drawn(renderer), open);
        // And after one that is blurred a still is what it was as well.
        backend.setShutter(0.5);
        backend.setCurrentFrame(24);
        const QImage blurred = drawn(renderer);
        QVERIFY(renderer.moments() > 0);
        QVERIFY(blurred != open);
        QCOMPARE(drawn(renderer), blurred);
        backend.setCurrentFrame(40);
        QCOMPARE(drawn(renderer), open);
    }

    // A video holds no more after forty frames than after ten. Quick 3D and the
    // driver kept some 5 MB with each while the effect came and went.
    void aVideoStaysLevel() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("no GPU to draw with");
        const auto held = [] {
            QFile status("/proc/self/status");
            if (!status.open(QIODevice::ReadOnly))
                return 0;
            const QByteArray all = status.readAll();
            return all.mid(all.indexOf("RssAnon:") + 8, 20).trimmed().split(' ').first().toInt() / 1000;
        };
        Backend backend;
        QVERIFY(apply(backend, room + ", {'op':'add','kind':'cube','name':'Spoke','scale':[2.8,0.2,0.2]}, {'op':'key','object':'Spoke','channel':'rotation','keys':"
                                      "[{'frame':1,'value':[0,0,0],'ease':'linear'},{'frame':48,'value':[0,0,1410]}]}]"));
        OffscreenRenderer renderer(&backend);
        int early = 0;
        for (int frame = 2; frame <= 40; ++frame) {
            backend.setCurrentFrame(frame);
            QVERIFY(!drawn(renderer).isNull());
            QVERIFY(renderer.moments() > 0);
            if (frame == 10)
                early = held();
        }
        const int late = held();
        qInfo("%d MB after 9 frames, %d after 39", early, late);
        QVERIFY2(late - early < 60, qPrintable(QString::number(late - early)));
    }

    // What is brighter than white is added up as it shines, not as it is
    // drawn, so its smear is as bright as so much light for so short a while.
    void lightIsAddedAndNotThePicture() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("no GPU to draw with");
        Backend backend;
        QVERIFY(apply(backend, "[{'op':'scene','width':192,'height':108,'shutter':0.5,'halo':false,'background':'#000000','view':'standard','environment':{'kind':'studio','strength':0}},"
                               "{'op':'add','kind':'camera','name':'Eye','position':[0,0,6],'rotation':[0,0,0],'fov':40},"
                               "{'op':'add','kind':'cube','name':'Bulb','scale':[0.5,2,0.1],'color':'#ffffff','emission':3}" + moves("Bulb", "position", "[-4,0,0]", "[4,0,0]") + "]"));
        backend.setCurrentFrame(24);
        OffscreenRenderer renderer(&backend);
        const QImage image = drawn(renderer);
        // It is 0.5 wide and goes 2 meanwhile: a quarter of the time at the
        // middle, so 0.75 of white. Its picture is white, which would be 0.25.
        const float middle = lightOf(qGreen(image.pixel(96, 54)));
        QVERIFY2(std::abs(middle - 0.75f) < 0.06f, qPrintable(QString::number(middle)));
        // And with a lens as well.
        QVERIFY(apply(backend, "[{'op':'set','object':'Eye','focus':6,'blur':0.3}]"));
        backend.setCurrentFrame(24);
        const float through = lightOf(qGreen(drawn(renderer).pixel(96, 54)));
        QVERIFY2(std::abs(through - 0.75f) < 0.06f, qPrintable(QString::number(through)));
    }

    // And traced: a bulb six times white is seen an eighth of the time.
    void aTracedStreakIsAsBright() {
        if (!PathTrace::available())
            QSKIP("built without Embree");
        Backend backend;
        QVERIFY(apply(backend, "[{'op':'scene','width':192,'height':108,'shutter':0.5,'background':'#000000','view':'standard','environment':{'kind':'studio','strength':0}},"
                               "{'op':'add','kind':'camera','name':'Eye','position':[0,0,6],'rotation':[0,0,0],'fov':40},"
                               "{'op':'add','kind':'cube','name':'Bulb','scale':[0.5,2,0.1],'color':'#ffffff','emission':6}" + moves("Bulb", "position", "[-8,0,0]", "[8,0,0]") + "]"));
        backend.setCurrentFrame(24);
        const QVector<SceneObject> shown = backend.objects();
        PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
        PathTrace::Eye eye = PathTrace::Eye::of(shown[0], shown);
        PathTrace::addMotion(&copy, &eye, backend.storedObjects(), 0, 24, 0.5);
        PathTrace::Settings settings;
        settings.size = small, settings.samples = 1024, settings.denoise = false, settings.background = "#000000", settings.view = backend.renderSettings().view;
        const QImage image = PathTrace::render(copy, eye, settings).image;
        double middle = 0;
        for (int x = 90; x < 102; ++x)
            for (int y = 48; y < 60; ++y)
                middle += double(lightOf(qGreen(image.pixel(x, y)))) / 144;
        QVERIFY2(std::abs(middle - 0.75) < 0.05, qPrintable(QString::number(middle)));
    }

    // Quick and traced smear the same way over the same place: the share of
    // each column that a dark thing takes from a bright wall.
    void asTheTracedOne() {
        if (!s_draws || !PathTrace::available())
            SKIP_WITHOUT_GPU("no GPU, or built without Embree");
        const QString bright = "[{'op':'scene','width':192,'height':108,'shutter':1,'view':'standard','background':'#ffffff','environment':{'kind':'studio','strength':0}},"
                               "{'op':'add','kind':'camera','name':'Eye','position':[0,0,6],'rotation':[0,0,0],'fov':40},"
                               "{'op':'add','kind':'cube','name':'Post','scale':[0.6,6,0.1],'color':'#000000'}";
        for (const QString &moving : {moves("Post", "position", "[-3,0,0]", "[1,0,0]"), moves("Eye", "rotation", "[0,-14,0]", "[0,10,0]"), moves("Post", "rotation", "[0,0,-20]", "[0,0,60]")}) {
            Backend backend;
            QVERIFY(apply(backend, bright + moving + "]"));
            backend.setCurrentFrame(24);
            OffscreenRenderer renderer(&backend);
            const QImage quick = drawn(renderer);
            const QVector<SceneObject> shown = backend.objects();
            PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
            PathTrace::Eye eye = PathTrace::Eye::of(shown[0], shown);
            PathTrace::addMotion(&copy, &eye, backend.storedObjects(), 0, 24, 1);
            PathTrace::Settings settings;
            settings.size = small, settings.samples = 256, settings.denoise = false, settings.background = "#ffffff";
            const QImage traced = PathTrace::render(copy, eye, settings).image;
            double most = 0, dark = 0;
            for (int block = 0; block < 192 / 4; ++block) {
                double ours = 0, theirs = 0;
                for (int x = 4 * block; x < 4 * block + 4; ++x)
                    for (int y = 20; y < 40; ++y)
                        ours += double(1 - lightOf(qGreen(quick.pixel(x, y)))) / 80, theirs += double(1 - lightOf(qGreen(traced.pixel(x, y)))) / 80;
                most = std::max(most, std::abs(ours - theirs)), dark = std::max(dark, theirs);
            }
            qInfo("at most %.3f apart, where the darkest is %.3f", most, dark);
            QVERIFY(dark > 0.1);
            QVERIFY2(most < 0.03, qPrintable(QString::number(most)));
        }
    }

    // What bends is where a plain render has it, at as many times as it takes.
    void whatBendsGoesOn_data() {
        QTest::addColumn<QString>("scene");
        QTest::addColumn<QString>("name");
        QTest::addColumn<bool>("bends");
        const auto add = [](const char *title, const QString &scene, const char *name, bool bends) { QTest::newRow(title) << scene + "]" << name << bends; };
        add("skin", room + arm, "Arm", true);
        add("shape key", room + ", {'op':'add','kind':'mesh','name':'Flat','mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,-1],[0,0,-1]],'faces':[[0,1,2,3]]}}"
                                 ", {'op':'add','kind':'mesh','name':'Bent','mesh':{'vertices':[[0,0,0],[1,0,0],[1,0,-1],[0,1,-1]],'faces':[[0,1,2,3]]}}"
                                 ", {'op':'shape','object':'Flat','name':'up','from':'Bent'}, {'op':'remove','object':'Bent'}" + moves("Flat", "shape.up", "0", "1"), "Flat", true);
        add("recipe", room + row.arg("frame", "3", "now * now * 0.2"), "Row", true);
        add("recipe that has more all at once", room + row.arg("frame", "if(now > 24.1, 5, 3)", "now * 2"), "Row", true);
        add("recipe that leaps from frame to frame", room + row.arg("floor(frame)", "3", "now * 2"), "Row", false);
        add("ball that only goes", room + ball + moves("Ball", "position", "[-2,0,0]", "[2,0,0]"), "Ball", false);
    }
    void whatBendsGoesOn() {
        QFETCH(QString, scene);
        QFETCH(QString, name);
        QFETCH(bool, bends);
        Backend backend;
        QString why;
        QVERIFY2(apply(backend, scene, &why), qPrintable(why));
        backend.setCurrentFrame(24);
        const QVector<SceneObject> shown = backend.objects();
        PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
        PathTrace::Eye eye;
        PathTrace::addMotion(&copy, &eye, backend.storedObjects(), rowOf(shown, "Eye"), 24, 0.5);
        const int row = rowOf(shown, name);
        const auto body = std::find_if(copy.bodies.cbegin(), copy.bodies.cend(), [&](const PathTrace::SceneCopy::Body &one) { return one.row == row; });
        QVERIFY(body != copy.bodies.cend());
        QCOMPARE(!body->bends.isEmpty(), bends);
        QVERIFY(!copy.coarseBends);
        if (!bends)
            return;
        const qsizetype ways = body->bends.size() - 1;
        QVERIFY(ways >= 1 && ways <= 32);
        ShutterMoments moments(backend.storedObjects(), shown, 24, 0.5);
        // Halfway between two times as well as at them. One that is held has a
        // corner in its way, which the times needn't fall on.
        double far = 0;
        for (int half = 0; half <= 2 * ways; ++half) {
            const QVector<QVector3D> then = drawnMesh(moments.at(double(half) / double(2 * ways))[row]).vertices;
            const QVector<QVector3D> &a = body->bends[half / 2], &b = body->bends[(half + 1) / 2];
            QCOMPARE(then.size(), a.size());
            for (qsizetype i = 0; i < then.size(); ++i)
                far = std::max(far, double((then[i] - (a[i] + b[i]) / 2).length()));
        }
        QVERIFY2(far < 0.004, qPrintable(QString("%1 off over %2 stretches").arg(far).arg(ways)));
        // With little room there are fewer, and it is said.
        if (ways > 2) {
            PathTrace::SceneCopy little = PathTrace::SceneCopy::of(shown, backend.environment());
            PathTrace::addMotion(&little, &eye, backend.storedObjects(), rowOf(shown, "Eye"), 24, 0.5, 1);
            QVERIFY(little.coarseBends);
            for (const PathTrace::SceneCopy::Body &one : std::as_const(little.bodies))
                QVERIFY(one.bends.size() <= 3);
        }
    }

    // What bends as it did in the scene before is told so without working out its
    // shape again, and nothing else is.
    void whatBendsTheSameIsKnown_data() {
        QTest::addColumn<QString>("scene");
        QTest::addColumn<QString>("edit");
        QTest::addColumn<bool>("known");
        const QString fur = ", {'op':'hair','object':'Arm','name':'Fur','strands':200,'length':0.4,'wind':[1,0,0]}";
        const QString furry = room + arm + fur + ball + "]", recipe = room + row.arg("frame", "if(now > 24.1, 5, 3)", "now * 2") + ball + "]";
        const auto add = [](const char *name, const QString &scene, const QString &edit, bool known) { QTest::newRow(name) << scene << "[" + edit + "]" << known; };
        add("another's colour", furry, "{'op':'set','object':'Ball','color':'#00ff00'}", true);
        add("another's place", furry, "{'op':'set','object':'Ball','position':[1,1,0]}", true);
        add("its own colour", furry, "{'op':'set','object':'Arm','color':'#00ff00'}", true);
        add("its hair's colour", furry, "{'op':'hair','object':'Arm','name':'Fur','color':'#00ff00'}", true);
        add("another beside a recipe", recipe, "{'op':'set','object':'Ball','color':'#00ff00'}", true);
        // It is bent the same at the frame, and otherwise before and after.
        add("its bone's way", furry, moves("Fore", "rotation", "[90,0,50]", "[90,0,-50]").mid(2), false);
        add("its hair's length", furry, "{'op':'hair','object':'Arm','name':'Fur','length':0.3}", false);
        add("its hair's wind", furry, "{'op':'hair','object':'Arm','name':'Fur','wind':[2,0,0]}", false);
        add("its own place", furry, "{'op':'set','object':'Arm','position':[0.5,0,0]}", false);
        add("one more that bends", furry, row.arg("frame", "3", "now * 2").mid(2), false);
        add("its recipe", recipe, "{'op':'remove','object':'Row'}, " + row.arg("frame", "if(now > 24.1, 5, 3)", "now * 3").mid(2), false);
    }
    void whatBendsTheSameIsKnown() {
        QFETCH(QString, scene);
        QFETCH(QString, edit);
        QFETCH(bool, known);
        Backend backend;
        QString why;
        QVERIFY2(apply(backend, scene, &why), qPrintable(why));
        const auto follow = [&](PathTrace::BendMemory *memory) {
            backend.setCurrentFrame(24);
            PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(backend.objects(), backend.environment());
            PathTrace::Eye eye;
            PathTrace::addMotion(&copy, &eye, backend.storedObjects(), rowOf(backend.objects(), "Eye"), 24, 0.5, PathTrace::mostBent, {}, memory);
            return copy;
        };
        PathTrace::BendMemory memory;
        const PathTrace::SceneCopy before = follow(&memory);
        QVERIFY(memory.known && !memory.same);
        QVERIFY(std::any_of(before.bodies.cbegin(), before.bodies.cend(), [](const auto &one) { return one.bend && !one.isSpent(); }));
        QVERIFY2(apply(backend, edit, &why), qPrintable(why));
        PathTrace::BendMemory asked{memory.known, true, false};
        const PathTrace::SceneCopy after = follow(&asked), anew = follow(nullptr);
        QCOMPARE(asked.same, known);
        if (!known) {
            // It is worked out where it may be, and is then another.
            asked = {memory.known, false, false};
            const PathTrace::SceneCopy made = follow(&asked);
            QVERIFY(!asked.same && asked.known && asked.known != memory.known);
            for (qsizetype i = 0; i < made.bodies.size(); ++i) {
                QCOMPARE(made.bodies[i].bends, anew.bodies[i].bends);
                QVERIFY(!made.bodies[i].isSpent());
            }
            return;
        }
        // And it is true: worked out again it is the same.
        QCOMPARE(after.bodies.size(), before.bodies.size());
        for (qsizetype i = 0; i < after.bodies.size(); ++i) {
            QCOMPARE(after.bodies[i].bend, before.bodies[i].bend);
            QVERIFY(!after.bodies[i].bend || after.bodies[i].isSpent());
            QCOMPARE(after.bodies[i].during, anew.bodies[i].during);
            QCOMPARE(anew.bodies[i].bends, before.bodies[i].bends);
            QCOMPARE(anew.bodies[i].sways.size(), before.bodies[i].sways.size());
            for (qsizetype k = 0; k < anew.bodies[i].sways.size(); ++k)
                QVERIFY(anew.bodies[i].sways[k]->points == before.bodies[i].sways[k]->points);
        }
    }

    // A skin is made at many times to find whether it leaps, and not once more for
    // what is asked of it then.
    void aShapeIsMadeOnceForATime() {
        Backend backend;
        QVERIFY(apply(backend, room + arm + "]"));
        backend.setCurrentFrame(24);
        ShutterMoments moments(backend.storedObjects(), backend.objects(), 24, 0.5);
        const QVector<SceneObject> then = moments.at(0.25);
        const SceneObject &bent = then[rowOf(then, "Arm")];
        QVERIFY(!bent.posed.isEmpty());
        QVERIFY(bent.evaluated && bent.evaluated->holdsFor(bent));
    }

    // The traced picture of what bends is the mean of traced stills of it, also of
    // its own light, its hair and where it moves meanwhile. Nothing is brighter
    // than a picture shows, or the stills would say less than the light is.
    void aTracedBendIsTheMeanOfItsMoments_data() {
        QTest::addColumn<QString>("scene");
        const auto add = [](const char *name, const QString &scene) { QTest::newRow(name) << room + scene + "]"; };
        const QString floor = ", {'op':'add','kind':'cube','name':'Floor','position':[0,-1.8,0],'scale':[8,0.1,8],'color':'#a0a0a0'}";
        add("skin", arm + floor);
        add("skin that glows", arm + floor + ", {'op':'set','object':'Arm','emission':1}, {'op':'scene','environment':{'kind':'studio','strength':0}}");
        add("recipe that glows and moves", row.arg("frame", "3", "(now * 2 - 48) * (index - 1)") + floor + moves("Row", "rotation", "[0,0,0]", "[0,0,60]")
                                              + ", {'op':'set','object':'Row','emission':1,'scale':[1,1.5,1]}, {'op':'scene','environment':{'kind':'studio','strength':0}}");
        add("fur on a skin", arm + ", {'op':'hair','object':'Arm','name':'Fur','strands':3000,'length':0.4,'thickness':0.03,'color':'#403020'}");
    }
    void aTracedBendIsTheMeanOfItsMoments() {
        if (!PathTrace::available())
            QSKIP("built without Embree");
        QFETCH(QString, scene);
        Backend backend;
        QVERIFY(apply(backend, scene));
        backend.setCurrentFrame(24);
        const QVector<SceneObject> shown = backend.objects();
        PathTrace::Settings settings;
        settings.size = {64, 36}, settings.denoise = false;
        const auto traced = [&](const QVector<SceneObject> &objects, bool blurred, int samples) {
            PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(objects, backend.environment());
            PathTrace::Eye eye = PathTrace::Eye::of(named(objects, "Eye"), objects);
            if (blurred)
                PathTrace::addMotion(&copy, &eye, backend.storedObjects(), rowOf(shown, "Eye"), 24, 0.5);
            settings.samples = samples;
            return PathTrace::render(copy, eye, settings).image;
        };
        const QImage blurred = traced(shown, true, 1024), still = traced(shown, false, 256);
        ShutterMoments moments(backend.storedObjects(), shown, 24, 0.5);
        Mean mean;
        constexpr int count = 32;
        for (int i = 0; i < count; ++i)
            mean.add(traced(moments.at((i + 0.5) / count), false, 64));
        const auto [typical, most] = mean.apart(blurred);
        const auto [sharp, sharpest] = mean.apart(still);
        qInfo("%.5f off the mean and %.5f at most; the still %.5f and %.5f", typical, most, sharp, sharpest);
        QVERIFY2(typical < 0.0025, qPrintable(QString::number(typical)));
        QVERIFY2(most < 0.02, qPrintable(QString::number(most)));
        QVERIFY(sharpest > 2 * most);
    }

    // The halo: what an old scene has of it is what it always had.
    void theHaloIsAsked() {
        Backend backend;
        // A new scene has it written, and one from before says nothing.
        backend.newScene();
        QCOMPARE(backend.renderSettings().halo, std::optional<bool>(true));
        QVERIFY(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()).contains("\"halo\": true"));
        Backend old;
        QVERIFY(apply(old, room + "]"));
        QVERIFY(!old.renderSettings().halo.has_value());
        QVERIFY(old.renderSettings().drawnHalo() && !old.renderSettings().tracedHalo());
        const QByteArray without = sceneToJson(old.storedObjects(), old.renderSettings(), old.timing());
        QVERIFY(!without.contains("halo"));
        const SceneState before = SceneState::of(old);
        QVERIFY(apply(old, "[{'op':'scene','halo':false}]"));
        QVERIFY(!old.renderSettings().drawnHalo() && !old.renderSettings().tracedHalo());
        const SceneState after = SceneState::of(old);
        QCOMPARE(diffScenes(before, after).value("scene").toObject().value("halo").toObject(), (QJsonObject{{"from", QJsonValue()}, {"to", false}}));
        QCOMPARE(mergeScenes(before, before, after).scene.render.halo, std::optional<bool>(false));
        old.undo();
        QCOMPARE(sceneToJson(old.storedObjects(), old.renderSettings(), old.timing()), without);
        old.setHalo(true);
        QVERIFY(old.renderSettings().tracedHalo());
        QString why;
        QVERIFY(!apply(old, "[{'op':'scene','halo':'yes'}]", &why));
        QVERIFY2(why.contains("halo"), qPrintable(why));
    }

    void aTracedHaloIsTheDrawnOne() {
        if (!PathTrace::available())
            QSKIP("built without Embree");
        Backend backend;
        QVERIFY(apply(backend, "[{'op':'scene','width':192,'height':108,'halo':true,'background':'#101010','view':'standard','environment':{'kind':'studio','strength':0}},"
                               "{'op':'add','kind':'camera','name':'Eye','position':[0,0,6],'rotation':[0,0,0],'fov':40},"
                               "{'op':'add','kind':'sphere','name':'Bulb','scale':0.8,'color':'#ff8040','emission':2}]"));
        const QVector<SceneObject> shown = backend.objects();
        PathTrace::Settings settings;
        settings.size = small, settings.samples = 32, settings.denoise = false, settings.background = "#101010", settings.passes = true;
        const PathTrace::Result plain = PathTrace::render(shown, shown[0], backend.environment(), settings);
        settings.halo = true;
        const PathTrace::Result shining = PathTrace::render(shown, shown[0], backend.environment(), settings);
        // The light and the exposure are as they were, and far off nothing is
        // there to be seen.
        QCOMPARE(shining.passes.light, plain.passes.light);
        QCOMPARE(shining.bestExposure, plain.bestExposure);
        QCOMPARE(plain.image.pixel(120, 54), shining.withoutGlow.pixel(4, 4));
        QCOMPARE(shining.image.pixel(4, 4), plain.image.pixel(4, 4));
        const int beside = 96 + 13;
        QCOMPARE(qRed(plain.image.pixel(beside, 54)), 0x10);
        QVERIFY(qRed(shining.image.pixel(beside, 54)) > 0x10 + 40);
        // A clear picture has it too, with a cover of its own.
        settings.transparent = true;
        const QRgb clear = PathTrace::render(shown, shown[0], backend.environment(), settings).image.pixel(beside, 54);
        QVERIFY2(qAlpha(clear) > 20 && qAlpha(clear) < 255, qPrintable(QString::number(qAlpha(clear))));
        // Where nothing glows it is the same picture, bit for bit.
        settings.transparent = false;
        QVERIFY(apply(backend, "[{'op':'set','object':'Bulb','emission':0},{'op':'add','kind':'point','name':'Lamp','position':[2,2,3]}]"));
        const QVector<SceneObject> dull = backend.objects();
        const QImage with = PathTrace::render(dull, dull[0], backend.environment(), settings).image;
        settings.halo = false;
        QCOMPARE(PathTrace::render(dull, dull[0], backend.environment(), settings).image, with);

        if (!s_draws)
            SKIP_WITHOUT_GPU("no GPU to draw with");
        QVERIFY(apply(backend, "[{'op':'set','object':'Bulb','emission':2},{'op':'remove','object':'Lamp'}]"));
        // At a size renders have, as the drawn one is spread in coarse steps.
        QVERIFY(apply(backend, "[{'op':'scene','width':960,'height':540}]"));
        OffscreenRenderer renderer(&backend);
        const QImage theirs = drawn(renderer);
        settings.size = QSize(960, 540), settings.halo = true, settings.passes = false;
        const QImage ours = PathTrace::render(shown, shown[0], backend.environment(), settings).image;
        double most = 0;
        for (int x = 480 + 60; x < 940; x += 4)
            most = std::max(most, std::abs(double(lightOf(qRed(ours.pixel(x, 270))) - lightOf(qRed(theirs.pixel(x, 270))))));
        qInfo("the halos are at most %.4f of white apart", most);
        QVERIFY(qRed(theirs.pixel(540, 270)) > 60);
        QVERIFY2(most < 0.02, qPrintable(QString::number(most)));
        // Smaller, as the window's first ones are, and closer, it is as wide.
        const auto wide = [&](const PathTrace::Eye &eye, const QSize &size, double times) {
            settings.size = size, settings.haloTimes = times;
            return PathTrace::render(PathTrace::SceneCopy::of(shown, backend.environment()), eye, settings).image;
        };
        PathTrace::Eye eye = PathTrace::Eye::of(shown[0], shown);
        const QImage first = wide(eye, QSize(240, 135), 0.25);
        eye.region = QRectF(0.375, 0.375, 0.25, 0.25);
        const QImage close = wide(eye, QSize(960, 540), 4);
        SceneError::Kind problem = SceneError::None;
        QString detail;
        const QImage drawnClose = renderer.render(QSize(960, 540), {{"region", eye.region}}, &problem, &detail);
        renderer.render(QSize(960, 540), {{"region", QRectF(0, 0, 1, 1)}}, &problem, &detail);
        QVERIFY2(!drawnClose.isNull(), qPrintable(detail));
        double small = 0, near = 0, nearDrawn = 0;
        for (int x = 480 + 62; x < 596; x += 4) {
            const double whole = double(lightOf(qRed(ours.pixel(x, 270))));
            small = std::max(small, std::abs(double(lightOf(qRed(first.pixel(x / 4, 67)))) - whole));
            near = std::max(near, std::abs(double(lightOf(qRed(close.pixel(4 * (x - 360) + 2, 272)))) - whole));
            nearDrawn = std::max(nearDrawn, std::abs(double(lightOf(qRed(drawnClose.pixel(4 * (x - 360) + 2, 272)))) - whole));
        }
        qInfo("small %.4f, close %.4f and drawn close %.4f from the whole", small, near, nearDrawn);
        QVERIFY(small < 0.05);
        QVERIFY(near < 0.05);
        QVERIFY(nearDrawn < 0.05);
        backend.setHalo(false);
        QVERIFY(qRed(drawn(renderer).pixel(540, 270)) <= 0x10);
    }
};

// Its own, as Qt Quick has to be told what to draw with before the first window.
int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QOpenGLContext context;
    s_draws = context.create();
    qputenv("QT_QUICK_BACKEND", s_draws ? "rhi" : "software");
    ShutterTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "shutter_tests.moc"
