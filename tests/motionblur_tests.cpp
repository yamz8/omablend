// Motion blur in traced renders (pathmotion.h). A blurred picture is held
// against what it stands for: the mean of many stills at evenly spread times
// while the shutter is open, each drawn as a still always was.
//
// OMABLEND_BLUR_PICTURES names a folder to keep the pictures in, larger and
// with less grain, for a person to look at. That takes some minutes each, for
// which QTEST_FUNCTION_TIMEOUT must leave room.

#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "describe.h"
#include "gpu.h"
#include "pathmotion.h"
#include "pathtrace.h"
#include "scenediff.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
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

// Light as it is, three numbers a pixel, before it is made into a picture.
struct Light {
    QSize size;
    QVector<float> rgb;
    QImage image;
    float at(int x, int y, int c = 1) const { return rgb[(y * size.width() + x) * 3 + c]; }
};

int cameraRow(const QVector<SceneObject> &shown) {
    int first = -1;
    for (int row = 0; row < shown.size(); ++row) {
        if (shown[row].isCamera() && shown[row].activeCamera)
            return row;
        if (shown[row].isCamera() && first < 0)
            first = row;
    }
    return first;
}

struct Look {
    QSize size{48, 36};
    int samples = 128;
    bool denoise = false, passes = true;
    int bounces = 8;
};

// The scene at any frame, whole or not: a still with no shutter.
PathTrace::Result draw(const Backend &backend, double frame, double shutter, const Look &look) {
    const QVector<SceneObject> shown = shownScene(backend.storedObjects(), frame);
    const int camera = cameraRow(shown);
    PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
    PathTrace::Eye eye = PathTrace::Eye::of(shown[camera], shown);
    PathTrace::addMotion(&copy, &eye, backend.storedObjects(), camera, frame, shutter);
    PathTrace::Settings settings;
    settings.size = look.size, settings.samples = look.samples;
    settings.denoise = look.denoise, settings.passes = look.passes, settings.bounces = look.bounces;
    settings.background = "#000000";
    return PathTrace::render(copy, eye, settings);
}
Light lightOf(const PathTrace::Result &result) {
    Light light{result.passes.size, {}, result.image};
    for (qsizetype i = 0; i < result.passes.light.size(); i += 4)
        light.rgb << result.passes.light[i] << result.passes.light[i + 1] << result.passes.light[i + 2];
    return light;
}
Light blurred(const Backend &backend, double frame, double shutter, const Look &look = {}) { return lightOf(draw(backend, frame, shutter, look)); }
Light meanOfStills(const Backend &backend, double frame, double shutter, int stills, Look look = {}) {
    // Many add up, so each may have more grain.
    look.samples = std::max(1, look.samples / 4);
    Light sum;
    for (int i = 0; i < stills; ++i) {
        const Light one = blurred(backend, frame + ((i + 0.5) / stills - 0.5) * shutter, 0, look);
        if (sum.rgb.isEmpty())
            sum.size = one.size, sum.rgb.fill(0, one.rgb.size());
        for (qsizetype k = 0; k < one.rgb.size(); ++k)
            sum.rgb[k] += one.rgb[k] / stills;
    }
    return sum;
}

// How far two are apart, in blocks of pixels so that it isn't their grain, as
// a share of the brightest block; and the difference of all their light.
struct Apart {
    double typical = 0, most = 0, whole = 0;
};
Apart apart(const Light &a, const Light &b, int block = 4) {
    double squares = 0, most = 0, brightest = 1e-9, allA = 0, allB = 0;
    int count = 0;
    for (int y = 0; y + block <= a.size.height(); y += block)
        for (int x = 0; x + block <= a.size.width(); x += block)
            for (int c = 0; c < 3; ++c, ++count) {
                double one = 0, other = 0;
                for (int j = 0; j < block; ++j)
                    for (int i = 0; i < block; ++i)
                        one += a.at(x + i, y + j, c), other += b.at(x + i, y + j, c);
                one /= block * block, other /= block * block;
                squares += (one - other) * (one - other), most = std::max(most, std::abs(one - other));
                brightest = std::max(brightest, other), allA += one, allB += other;
            }
    return {std::sqrt(squares / count) / brightest, most / brightest, allB > 0 ? allA / allB - 1 : 0};
}

QImage pictured(const Light &light) {
    QImage image(light.size, QImage::Format_RGB888);
    const auto byte = [](float c) {
        c = std::clamp(c, 0.0f, 1.0f);
        return int(std::lround(255 * (c <= 0.0031308f ? 12.92f * c : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f)));
    };
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x)
            image.setPixel(x, y, qRgb(byte(light.at(x, y, 0)), byte(light.at(x, y, 1)), byte(light.at(x, y, 2))));
    return image;
}

const QString room = "[{'op':'scene','first':1,'last':48,'environment':{'kind':'studio','strength':0.6,'key':'on'}},"
                     " {'op':'add','kind':'camera','name':'Eye','position':[0,0,6],'rotation':[0,0,0],'fov':40},"
                     " {'op':'add','kind':'cube','name':'Wall','position':[0,0,-2],'scale':[12,9,0.1],'color':'#7080a0'}";
const QString dark = "[{'op':'scene','first':1,'last':48,'environment':{'kind':'studio','strength':0}},"
                     " {'op':'add','kind':'camera','name':'Eye','position':[0,0,6],'rotation':[0,0,0],'fov':40},"
                     " {'op':'add','kind':'cube','name':'Wall','position':[0,0,-1.2],'scale':[12,9,0.1],'color':'#a0a0a0'}";
// From one value to another over the frames 23 to 25, evenly.
QString moves(const char *object, const char *channel, const char *from, const char *to) {
    return QString(", {'op':'key','object':'%1','channel':'%2','keys':[{'frame':23,'value':%3,'ease':'linear'},{'frame':25,'value':%4}]}")
        .arg(object, channel, from, to);
}
} // namespace

class MotionBlurTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!PathTrace::available())
            QSKIP("built without Embree");
    }

    void aBlurIsTheMeanOfItsStills_data() {
        QTest::addColumn<QString>("scene");
        QTest::addColumn<double>("shutter");
        const auto add = [](const char *name, const QString &scene, double shutter = 0.5) { QTest::newRow(name) << scene + "]" << shutter; };
        // 90 degrees while the shutter is open.
        add("spinning wheel", room + ", {'op':'add','kind':'cylinder','name':'Wheel','rotation':[90,0,0],'scale':[3,0.3,3],'color':'#303030'}"
                                     ", {'op':'add','kind':'cube','name':'Spoke','position':[0,0,0.2],'scale':[2.8,0.35,0.2],'color':'#e0a020'}"
                                + moves("Spoke", "rotation", "[0,0,0]", "[0,0,360]"));
        add("fast ball", room + ", {'op':'add','kind':'sphere','name':'Ball','color':'#d03020'}" + moves("Ball", "position", "[-5,-1,0]", "[5,1,0]"));
        add("panning camera", room + ", {'op':'add','kind':'cube','name':'Post','scale':[0.4,2,0.4],'color':'#e0d020'}"
                                + moves("Eye", "rotation", "[0,-25,0]", "[0,25,0]"));
        add("panning camera with a lens", room + ", {'op':'add','kind':'cube','name':'Post','scale':[0.4,2,0.4],'color':'#e0d020'}"
                                                 ", {'op':'add','kind':'cube','name':'Near','position':[1,-0.6,3],'scale':[0.3,0.3,0.3],'color':'#20c040'}"
                                                 ", {'op':'set','object':'Eye','focus':6,'blur':0.6}"
                                + moves("Eye", "position", "[-2,0,6]", "[2,0,6]") + moves("Eye", "rotation", "[0,-10,0]", "[0,10,0]"));
        add("moving camera without perspective that shows more and more", room + ", {'op':'add','kind':'cube','name':'Post','scale':[0.4,2,0.4],'color':'#e0d020'}"
                                + moves("Eye", "height", "2", "9") + moves("Eye", "position", "[-8,0,6]", "[8,0,6]"));
        add("child on a parent", room + ", {'op':'add','kind':'cube','name':'Hub','scale':[0.5,0.5,0.5],'color':'#404040'}"
                                        ", {'op':'add','kind':'cube','name':'Seat','parent':'Hub','position':[1.8,0,0],'scale':[0.6,0.6,0.6],'color':'#30c0c0'}"
                                + moves("Hub", "rotation", "[0,0,0]", "[0,0,300]"));
        add("on a path", room + ", {'op':'curve','name':'Track','points':[[-2.4,-1.4,0],[-1,1,0],[1,-1,0],[2.4,1.4,0]]},{'op':'set','object':'Track','visible':false}"
                                ", {'op':'add','kind':'cube','name':'Cart','scale':[0.4,0.4,0.9],'color':'#e06020'}, {'op':'follow','object':'Cart','path':'Track'}"
                                + moves("Cart", "along", "0", "9"));
        add("by a formula", room + ", {'op':'add','kind':'cube','name':'Swing','scale':[0.7,0.7,0.7],'color':'#a040e0'}"
                                   ", {'op':'drive','object':'Swing','drives':{'position.x':'2 * sin(frame * 90)','position.y':'2 * cos(frame * 90)'}}");
        add("growing", room + ", {'op':'add','kind':'cube','name':'Box','scale':[1,1,1],'color':'#e0e0e0'}" + moves("Box", "scale", "[0,0,1]", "[5,4,1]"));
        // What gives light, and nothing else does.
        add("glowing ball", dark + ", {'op':'add','kind':'sphere','name':'Bulb','scale':[0.5,0.5,0.5],'color':'#ffc080','emission':3}"
                                + moves("Bulb", "position", "[-5,0,0]", "[5,0,0]"));
        add("glowing thing that turns and grows", dark + ", {'op':'add','kind':'cube','name':'Tube','position':[0,0,-0.6],'scale':[2,0.2,0.2],'color':'#80c0ff','emission':3}"
                                + moves("Tube", "rotation", "[0,0,0]", "[0,0,360]") + moves("Tube", "scale", "[0.2,0.2,0.2]", "[5,0.2,0.2]"));
        add("glowing picture", dark + ", {'op':'add','kind':'cube','name':'Screen','position':[0,0,-0.6],'scale':[1.6,1,0.1],'color':'#ffffff','emission':2,'texture':{'image':'builtin:checker','fit':'front'}}"
                                + moves("Screen", "position", "[-4,-1,-0.4]", "[4,1,-0.4]") + moves("Screen", "scale", "[0.6,1,0.1]", "[3,1,0.1]"));
        add("lamps", dark + ", {'op':'add','kind':'point','name':'Lamp','strength':0.6,'color':'#ffa060'}, {'op':'add','kind':'sphere','name':'Ball','position':[0,0,-0.4]}"
                            ", {'op':'add','kind':'area','name':'Panel','width':1,'height':0.5,'strength':1.5,'color':'#60a0ff'}"
                                + moves("Lamp", "position", "[-5,1,1]", "[5,1,1]") + moves("Panel", "position", "[0,-6,1]", "[0,4,1]")
                                + moves("Panel", "rotation", "[60,0,0]", "[-60,0,0]"));
        add("a sun that turns", dark + ", {'op':'add','kind':'sun','name':'Sun','strength':0.8}, {'op':'add','kind':'cube','name':'Post','scale':[0.4,2,1]}"
                                + moves("Sun", "rotation", "[-20,-70,0]", "[-20,70,0]"));
    }
    void aBlurIsTheMeanOfItsStills() {
        QFETCH(QString, scene);
        QFETCH(double, shutter);
        Backend backend;
        QVERIFY(apply(backend, scene));
        const QString folder = qEnvironmentVariable("OMABLEND_BLUR_PICTURES");
        Look look;
        look.bounces = 3;
        int stills = 16;
        if (!folder.isEmpty())
            look = Look(), look.size = {160, 120}, look.samples = 512, stills = 48;
        const Light blur = blurred(backend, 24, shutter, look), mean = meanOfStills(backend, 24, shutter, stills, look), still = blurred(backend, 24, 0, look);
        const Apart ours = apart(blur, mean), sharp = apart(still, mean);
        qInfo("blur against the mean of %d stills: typically %.2f%% of the brightest, at most %.2f%%, all the light %+.2f%%; one still: %.2f%%, %.2f%%",
              stills, ours.typical * 100, ours.most * 100, ours.whole * 100, sharp.typical * 100, sharp.most * 100);
        if (!folder.isEmpty()) {
            const QString name = QDir(folder).filePath(QString(QTest::currentDataTag()).replace(' ', '-'));
            QImage beside(look.size.width() * 3, look.size.height(), QImage::Format_RGB888);
            const QImage parts[] = {pictured(still), pictured(mean), pictured(blur)};
            for (int part = 0; part < 3; ++part)
                for (int y = 0; y < look.size.height(); ++y)
                    for (int x = 0; x < look.size.width(); ++x)
                        beside.setPixel(part * look.size.width() + x, y, parts[part].pixel(x, y));
            QVERIFY(beside.save(name + ".png"));
        }
        QVERIFY2(ours.typical < 0.012, qPrintable(QString::number(ours.typical)));
        QVERIFY2(ours.most < 0.06, qPrintable(QString::number(ours.most)));
        QVERIFY2(std::abs(ours.whole) < 0.015, qPrintable(QString::number(ours.whole)));
        // And it isn't the still, or none of this would say anything.
        QVERIFY2(sharp.typical > 3 * ours.typical, qPrintable(QString::number(sharp.typical)));
    }

    // With the shutter shut, or with nothing to see move, a picture is what it
    // always was, to the last bit.
    void nothingMovesNothingChanges() {
        Backend backend;
        QVERIFY(apply(backend, room + ", {'op':'add','kind':'sphere','name':'Ball'}, {'op':'add','kind':'cube','name':'Far','position':[0,0,-8]}"
                                   + moves("Ball", "position", "[-5,0,0]", "[5,0,0]") + "]"));
        const Look look{{64, 48}, 16};
        const QImage still = draw(backend, 40, 0, look).image;
        QCOMPARE(draw(backend, 40, 1, look).image, still); // Past its last key.
        QVERIFY(draw(backend, 24, 0.5, look).image != draw(backend, 24, 0, look).image);
        // Neither the copy nor the eye has anything in it then.
        const QVector<SceneObject> shown = shownScene(backend.storedObjects(), 24);
        PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
        PathTrace::Eye eye = PathTrace::Eye::of(shown[cameraRow(shown)], shown);
        PathTrace::addMotion(&copy, &eye, backend.storedObjects(), cameraRow(shown), 24, 0);
        QVERIFY(copy.looksLike(PathTrace::SceneCopy::of(shown, backend.environment())));
        PathTrace::addMotion(&copy, &eye, backend.storedObjects(), cameraRow(shown), 24, 0.5);
        QVERIFY(eye.during.isEmpty());
        for (const PathTrace::SceneCopy::Body &body : std::as_const(copy.bodies))
            QCOMPARE(body.during.isEmpty(), body.name != "Ball");
        QVERIFY(!copy.looksLike(PathTrace::SceneCopy::of(shown, backend.environment())));
    }

    // As many steps as it takes and no more, along the arc.
    void stepsFollowTheArc() {
        const auto during = [](const QString &keys, double shutter = 0.5) {
            Backend backend;
            const bool ok = apply(backend, room + ", {'op':'add','kind':'cube','name':'Box','position':[0,0,0]}" + keys + "]");
            const QVector<SceneObject> shown = shownScene(backend.storedObjects(), 24);
            PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
            PathTrace::Eye eye;
            PathTrace::addMotion(&copy, &eye, backend.storedObjects(), 0, 24, shutter);
            return ok ? copy.bodies.last().during : QVector<QMatrix4x4>();
        };
        QCOMPARE(during(moves("Box", "position", "[-5,0,0]", "[5,0,0]")).size(), 2);
        const QVector<QMatrix4x4> places = during(moves("Box", "rotation", "[0,0,0]", "[0,0,360]"));
        QVERIFY2(places.size() >= 26 && places.size() <= 65, qPrintable(QString::number(places.size())));
        // Every place is on the circle, and so is what is halfway to the next.
        const QVector3D corner(0.5, 0.5, 0);
        for (qsizetype i = 0; i + 1 < places.size(); ++i) {
            QVERIFY(std::abs(places[i].map(corner).length() - corner.length()) < 1e-5);
            QVERIFY(((places[i].map(corner) + places[i + 1].map(corner)) / 2).length() > 0.999 * corner.length());
        }
        QVERIFY((places[places.size() / 2].map(corner) + corner).length() < 1e-5);
        // Whole turns between one look and the next aren't standing still.
        QCOMPARE(during(moves("Box", "rotation", "[0,0,0]", "[0,0,11520]")).size(), 129);
        // An easing is taken where it is between the frames, not at them.
        const QVector<QMatrix4x4> eased = during(", {'op':'key','object':'Box','channel':'position','keys':[{'frame':24,'value':[0,0,0],'ease':'easeIn'},{'frame':25,'value':[8,0,0]}]}", 1);
        QCOMPARE(eased.last().column(3).x(), 2.0f);
        QCOMPARE(eased.first().column(3).x(), 0.0f);
    }

    // What jumps is on the frame's side of the jump and nowhere between.
    void jumpsArentSmeared() {
        const auto same = [](const QString &scene, const QString &asIf) {
            Backend jumping, plain;
            const Look look{{64, 48}, 64};
            if (!apply(jumping, scene + "]") || !apply(plain, asIf + "]"))
                return false;
            const Apart found = apart(blurred(jumping, 24, 1, look), blurred(plain, 24, 0, look));
            if (found.most > 0)
                qWarning("apart by %g", found.most);
            return found.most == 0;
        };
        const QString ball = room + ", {'op':'add','kind':'sphere','name':'Ball'}";
        const auto steps = [](const char *object, const char *channel, const char *from, const char *to) {
            return QString(", {'op':'key','object':'%1','channel':'%2','keys':[{'frame':1,'value':%3,'ease':'constant'},{'frame':24,'value':%4,'ease':'constant'}]}")
                .arg(object, channel, from, to);
        };
        QVERIFY(same(ball + steps("Ball", "position", "[-2,0,0]", "[1,1,0]"), ball + ", {'op':'set','object':'Ball','position':[1,1,0]}"));
        QVERIFY(same(ball + steps("Ball", "visible", "false", "true"), ball));
        QVERIFY(same(ball + steps("Ball", "visible", "true", "false"), ball + ", {'op':'set','object':'Ball','visible':false}"));
        QVERIFY(same(ball + steps("Eye", "position", "[-3,0,6]", "[0.5,0,5]"), ball + ", {'op':'set','object':'Eye','position':[0.5,0,5]}"));
        QVERIFY(same(ball + steps("Eye", "fov", "20", "50"), ball + ", {'op':'set','object':'Eye','fov':50}"));
        QVERIFY(same(ball + steps("Eye", "height", "2", "4"), ball + ", {'op':'set','object':'Eye','height':4}"));
        // A formula may jump between frames.
        QVERIFY(same(ball + ", {'op':'drive','object':'Ball','drives':{'position.x':'floor((frame - 0.3) / 12)'}}", ball + ", {'op':'set','object':'Ball','position':[1,0,0]}"));
        // A cut is to the other camera, for all of the frame.
        const QString two = ball + ", {'op':'add','kind':'camera','name':'Other','position':[2,1,5],'rotation':[0,20,0]}";
        QVERIFY(same(two + ", {'op':'key','object':'Eye','channel':'active','frame':1}, {'op':'key','object':'Other','channel':'active','frame':24}",
                     two + ", {'op':'scene','camera':'Other'}"));
        // One that jumps and then goes on is blurred from there on.
        Backend backend;
        QVERIFY(apply(backend, ball + ", {'op':'key','object':'Ball','channel':'position','keys':[{'frame':1,'value':[-9,0,0],'ease':'constant'},"
                                      "{'frame':24,'value':[0,0,0],'ease':'linear'},{'frame':25,'value':[4,0,0]}]}]"));
        const QVector<SceneObject> shown = shownScene(backend.storedObjects(), 24);
        PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, backend.environment());
        PathTrace::Eye eye;
        PathTrace::addMotion(&copy, &eye, backend.storedObjects(), 0, 24, 1);
        const QVector<QMatrix4x4> during = copy.bodies.last().during;
        QVERIFY(during.size() >= 3);
        QCOMPARE(during.first().column(3).x(), 0.0f);
        QCOMPARE(during[during.size() / 2].column(3).x(), 0.0f);
        QCOMPARE(during.last().column(3).x(), 2.0f);
    }

    // The guides are blurred as the light is, so cleaning finds no edge where
    // there is none; and the passes say what they hold.
    void cleaningAndPasses() {
        Backend backend;
        QVERIFY(apply(backend, room + ", {'op':'add','kind':'cube','name':'Box','scale':[1,2,1],'color':'#e0a020'}" + moves("Box", "position", "[-4,0,0]", "[4,0,0]") + "]"));
        const Look look{{96, 72}, 32};
        const PathTrace::Result result = draw(backend, 24, 1, look);
        const RenderPasses &passes = result.passes;
        const int middle = 36 * 96 + 48, side = 36 * 96 + 26;
        // What can't be blended is as it is at the frame itself.
        QVERIFY(passes.object[middle] != passes.object[side]);
        QCOMPARE(passes.depth[middle], draw(backend, 24, 0, look).passes.depth[middle]);
        QCOMPARE(passes.object, draw(backend, 24, 0, look).passes.object);
        // The colour is part box and part wall where the box was for a while.
        const float box = 0.74540f, wall = 0.16203f; // Red, as light.
        const float red = passes.albedo[side * 3];
        QVERIFY2(red > wall + 0.03f && red < box - 0.03f, qPrintable(QString::number(red)));
        if (!PathTrace::canDenoise())
            return;
        // Cleaned, a short render is nearer to a long one, and its steepest
        // step from pixel to pixel along the smear is no steeper.
        Look cleaned = look, longer = look;
        cleaned.denoise = true, longer.samples = 1024;
        const QImage clean = draw(backend, 24, 1, cleaned).image, grain = result.image, right = draw(backend, 24, 1, longer).image;
        const auto off = [&](const QImage &image) {
            double sum = 0;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x)
                    sum += std::pow(qRed(image.pixel(x, y)) - qRed(right.pixel(x, y)), 2);
            return std::sqrt(sum / (image.width() * image.height()));
        };
        const auto steepest = [](const QImage &image) {
            int most = 0;
            for (int x = 20; x < 75; ++x) {
                int step = 0;
                for (int y = 32; y < 40; ++y)
                    step += qRed(image.pixel(x + 1, y)) - qRed(image.pixel(x, y));
                most = std::max(most, std::abs(step));
            }
            return most / 8.0;
        };
        qInfo("off by %.2f of 255 cleaned and %.2f not; steepest %.2f cleaned, %.2f in a long render", off(clean), off(grain), steepest(clean), steepest(right));
        QVERIFY(off(clean) < off(grain));
        QVERIFY(steepest(clean) < steepest(right) + 3);
    }

    void theSettingIsKept() {
        Backend backend;
        QString why;
        QVERIFY(apply(backend, room + "]"));
        const QByteArray without = sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing());
        QVERIFY(!without.contains("shutter"));
        const SceneState before = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op':'scene','shutter':0.5}]"));
        QCOMPARE(backend.shutter(), 0.5);
        const SceneState after = SceneState::of(backend);
        QCOMPARE(diffScenes(before, after).value("scene").toObject().value("shutter").toObject(), (QJsonObject{{"from", 0}, {"to", 0.5}}));
        // Into the file and back.
        QTemporaryDir folder;
        const QString path = folder.filePath("a.omablend");
        QVERIFY(backend.saveAs(path));
        Backend again;
        QVERIFY(again.open(path));
        QCOMPARE(again.shutter(), 0.5);
        const QJsonObject described = describeScene(again.storedObjects(), again.timing(), 1, path, describeOptions(again));
        QCOMPARE(described.value("picture").toObject().value("shutter").toDouble(), 0.5);
        QVERIFY(describeText(described).contains("shutter open for 0.5 of a frame"));
        // Undone, done again, and clamped where a person types it.
        backend.undo();
        QCOMPARE(backend.shutter(), 0.0);
        QCOMPARE(sceneToJson(backend.storedObjects(), backend.renderSettings(), backend.timing()), without);
        backend.redo();
        QCOMPARE(backend.shutter(), 0.5);
        backend.setShutter(3);
        QCOMPARE(backend.shutter(), 1.0);
        // Theirs is taken where only they changed it, and told where both did.
        SceneState mine = before, theirs = after;
        QCOMPARE(mergeScenes(before, mine, theirs).scene.render.shutter, 0.5);
        mine.render.shutter = 0.25;
        const MergeResult both = mergeScenes(before, mine, theirs);
        QCOMPARE(both.scene.render.shutter, 0.25);
        QCOMPARE(both.conflicts.value(0).field, QString("shutter"));
        for (const char *wrong : {"1.5", "-0.1", "'half'"})
            QVERIFY(!apply(backend, QString("[{'op':'scene','shutter':%1}]").arg(wrong), &why));
        QVERIFY2(why.contains("shutter"), qPrintable(why));
        QVERIFY(!apply(backend, "[{'op':'key','object':'Wall','channel':'shutter','frame':1}]", &why));
        QVERIFY2(why.contains("can't be keyed"), qPrintable(why));
    }

    // The command, whole: a scene in, a picture out.
    void theCommandBlurs() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND doesn't name the program");
        QTemporaryDir folder;
        Backend backend;
        QVERIFY(apply(backend, room + ", {'op':'add','kind':'sphere','name':'Ball'}" + moves("Ball", "position", "[-5,0,0]", "[5,0,0]") + "]"));
        const auto render = [&](const char *file) {
            QProcess process;
            process.start(program, {"render", folder.filePath("a.omablend"), folder.filePath(file), "--traced", "--samples", "8", "--size", "64x48", "--frame", "24", "--json"});
            process.waitForFinished(60000);
            return QJsonDocument::fromJson(process.readAllStandardOutput()).object();
        };
        QVERIFY(backend.saveAs(folder.filePath("a.omablend")));
        QVERIFY(!render("still.png").value("traced").toObject().contains("shutter"));
        QVERIFY(apply(backend, "[{'op':'scene','shutter':0.5}]"));
        QVERIFY(backend.save());
        const QJsonObject said = render("blur.png");
        QCOMPARE(said.value("traced").toObject().value("shutter").toDouble(), 0.5);
        QVERIFY(!said.contains("warnings"));
        QVERIFY(QImage(folder.filePath("still.png")) != QImage(folder.filePath("blur.png")));
        // A plain render blurs too, and says how; where there is no GPU it says that.
        QProcess plain;
        plain.start(program, {"render", folder.filePath("a.omablend"), folder.filePath("plain.png"), "--size", "64x48", "--frame", "24", "--json"});
        QVERIFY(plain.waitForFinished(60000));
        if (plain.readAllStandardError().contains("needs a GPU"))
            SKIP_WITHOUT_GPU("no GPU for the plain render");
        const QJsonObject drawn = QJsonDocument::fromJson(plain.readAllStandardOutput()).object();
        const QJsonObject blur = drawn.value("motionBlur").toObject();
        QCOMPARE(blur.value("shutter").toDouble(), 0.5);
        QVERIFY2(blur.value("moments").toInt() >= 8, QJsonDocument(drawn).toJson());
        QVERIFY(!drawn.contains("warnings"));
        // In words as well, once for a run of frames.
        const auto inWords = [&](const QString &how) {
            QProcess words;
            words.start(program, QStringList{"render", folder.filePath("a.omablend"), folder.filePath("words.png"), "--size", "64x48"} + how.split(' '));
            return words.waitForFinished(60000) ? words.readAllStandardOutput() : QByteArray();
        };
        QCOMPARE(inWords("--frame 24").count("--shutter 0 leaves it out"), 1);
        QCOMPARE(inWords("--frames 23-25").count("--shutter 0 leaves it out"), 1);
        QCOMPARE(inWords("--frame 24 --shutter 0").count("Motion blur"), 0);
        // The command can leave it out.
        QProcess sharp;
        sharp.start(program, {"render", folder.filePath("a.omablend"), folder.filePath("sharp.png"), "--size", "64x48", "--frame", "24", "--shutter", "0", "--json"});
        QVERIFY(sharp.waitForFinished(60000));
        QVERIFY(!QJsonDocument::fromJson(sharp.readAllStandardOutput()).object().contains("motionBlur"));
        QVERIFY(QImage(folder.filePath("sharp.png")) != QImage(folder.filePath("plain.png")));
    }
};

QTEST_MAIN(MotionBlurTests)
#include "motionblur_tests.moc"
