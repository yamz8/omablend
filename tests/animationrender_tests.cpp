// Rendering an animation to disk, with no GPU: AnimationRender's frame loop
// answered with fake pictures, as the window's grab and the command line's
// offscreen renderer answer it; the files it writes and removes, the frame
// it shows and gives back, that it never dirties the scene nor makes an
// undo step; a real encode by ffmpeg checked with ffprobe; the file dialog
// through a fake picker; and the dialog component on its own.
//
// What a GPU draws is checked by cli_tests (and by hand); here the pictures
// are coloured by their frame, so a frame written under the wrong name shows.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include "animationrender.h"
#include "backend.h"
#include "filepicker.h"
#include "qmltypes.h"
#include "sequence.h"
#include "theme.h"
#include "translator.h"

namespace {
bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QStringList entries(const QString &folder) {
    return QDir(folder).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
}

// A cube moving along X over frames 1 to `last`, a camera and a light, at a
// small render size (odd on purpose for the encode).
QByteArray animatedScene(bool camera = true, int last = 6, int fps = 12) {
    auto object = [](QJsonObject fields) {
        fields.insert("rotation", QJsonArray{0, 0, 0});
        fields.insert("scale", QJsonArray{1, 1, 1});
        fields.insert("color", "#ff8000");
        return fields;
    };
    QJsonArray objects{
        object({{"name", "Cube"}, {"kind", "cube"}, {"position", QJsonArray{0, 0, 0}},
                {"tracks", QJsonArray{QJsonObject{{"channel", "position"},
                                                  {"keys", QJsonArray{QJsonObject{{"frame", 1}, {"value", QJsonArray{0, 0, 0}}},
                                                                      QJsonObject{{"frame", last}, {"value", QJsonArray{3, 0, 0}}}}}}}}}),
        object({{"name", "Sun"}, {"kind", "sun"}, {"position", QJsonArray{0, 3, 0}}})};
    if (camera)
        objects << object({{"name", "Eye"}, {"kind", "camera"}, {"position", QJsonArray{0, 1, 6}},
                           {"tracks", QJsonArray{QJsonObject{{"channel", "position"},
                                                             {"keys", QJsonArray{QJsonObject{{"frame", 1}, {"value", QJsonArray{0, 1, 6}}},
                                                                                 QJsonObject{{"frame", last}, {"value", QJsonArray{2, 1, 6}}}}}}}}});
    return QJsonDocument(QJsonObject{{"format", "omablend"},
                                     {"version", 2},
                                     {"animation", QJsonObject{{"first", 1}, {"last", last}, {"fps", fps}}},
                                     {"render", QJsonObject{{"width", 33}, {"height", 24}, {"background", "#204060"}}},
                                     {"objects", objects}})
        .toJson();
}

// A picture coloured by its frame.
QColor colourOf(int frame) { return QColor::fromHsv((frame * 40) % 360, 255, 255); }
QImage picture(int frame, QSize size = {33, 24}) {
    QImage image(size, QImage::Format_ARGB32);
    image.fill(colourOf(frame));
    return image;
}

// Answers every frame the render asks for, from the event loop as a grab
// does, or at once, as the command line does; and keeps what was asked.
struct FakeDrawer {
    QList<int> asked;
    QList<int> shown; // The scene's frame when each was asked for.
    bool atOnce = false;
    int failAt = -1;
    std::function<void(int)> onAsk;

    void attach(AnimationRender &render, Backend &scene) {
        QObject::connect(&render, &AnimationRender::frameRequested, &render, [this, &render, &scene](int frame) {
            asked << frame;
            shown << scene.currentFrame();
            if (onAsk)
                onAsk(frame);
            auto answer = [this, &render, frame] {
                render.submitFrame(frame, frame == failAt ? QVariant() : QVariant::fromValue(picture(frame)));
            };
            if (atOnce)
                answer();
            else
                QTimer::singleShot(0, &render, answer);
        });
    }
};

// Answers in place of the desktop's dialog.
class FakePicker : public FilePicker {
public:
    using FilePicker::FilePicker;
    void openScene(const QString &) override {}
    void saveScene(const QString &) override {}
    void exportObj(const QString &) override {}
    void importModel(const QString &) override {}
    void exportGltf(const QString &) override {}
    void exportStl(const QString &) override {}
    void saveRender(const QString &path) override { asked << "png", suggested << path; }
    void saveVideo(const QString &path) override { asked << "mp4", suggested << path; }
    void choose(const QString &path) { emit chosen(QUrl::fromLocalFile(path)); }
    void dismiss() { emit canceled(); }
    QStringList asked, suggested;
};

QJsonObject probe(const QString &video) {
    QProcess ffprobe;
    ffprobe.start("ffprobe", {"-v", "error", "-select_streams", "v:0", "-count_frames", "-show_entries",
                              "stream=codec_name,width,height,pix_fmt,r_frame_rate,nb_read_frames,duration", "-of",
                              "json", video});
    if (!ffprobe.waitForFinished(30000) || ffprobe.exitCode() != 0)
        return {};
    return QJsonDocument::fromJson(ffprobe.readAllStandardOutput())["streams"][0].toObject();
}

bool runToEnd(QSignalSpy &finished, int milliseconds = 60000) {
    return QTest::qWaitFor([&] { return finished.size() > 0; }, milliseconds);
}
} // namespace

class AnimationRenderTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    QString path(const QString &name) const { return m_dir.filePath(name); }

    // A scene opened from its file, so it is saved and has no undo step.
    bool open(Backend &scene, bool camera = true, int last = 6, int fps = 12) {
        const QString file = path(QString("scene-%1-%2-%3.omablend").arg(camera).arg(last).arg(fps));
        return write(file, animatedScene(camera, last, fps)) && scene.open(file);
    }

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        QGuiApplication::setQuitOnLastWindowClosed(false);
        QVERIFY2(!QStandardPaths::findExecutable("ffmpeg").isEmpty(), "ffmpeg must be installed to test encoding");
        QVERIFY2(!QStandardPaths::findExecutable("ffprobe").isEmpty(), "ffprobe must be installed to test encoding");
    }

    void theCameraFollowsTheFrame() {
        // What a render draws from: the active camera as shown at the frame,
        // told of as the frame changes, so RenderScene follows it.
        Backend scene;
        QVERIFY(open(scene));
        QSignalSpy stage(&scene, &Backend::stageChanged);
        scene.setCurrentFrame(6);
        QVERIFY(stage.size() > 0);
        QCOMPARE(scene.activeCamera().value("position").value<QVector3D>(), QVector3D(2, 1, 6));
        scene.setCurrentFrame(1);
        QCOMPARE(scene.activeCamera().value("position").value<QVector3D>(), QVector3D(0, 1, 6));
    }

    void writesEveryFrameUnderItsName_data() {
        QTest::addColumn<bool>("atOnce");
        QTest::newRow("answered later, as a grab") << false;
        QTest::newRow("answered at once, as the command line") << true;
    }
    void writesEveryFrameUnderItsName() {
        QFETCH(bool, atOnce);
        Backend scene;
        QVERIFY(open(scene));
        scene.setCurrentFrame(4);
        scene.setPlaying(true);
        AnimationRender render(&scene);
        FakeDrawer drawer;
        drawer.atOnce = atOnce;
        drawer.attach(render, scene);
        QSignalSpy finished(&render, &AnimationRender::finished);
        QSignalSpy running(&render, &AnimationRender::runningChanged);
        const QString folder = path(atOnce ? "now" : "later");
        QVERIFY2(render.startSequence(folder + "/shot.png"), qPrintable(render.error()));
        // Playback stops first; the first frame is asked for from the loop.
        QVERIFY(!scene.playing());
        QVERIFY(render.running());
        QVERIFY(drawer.asked.isEmpty());
        QVERIFY(runToEnd(finished));
        QCOMPARE(finished.first().first().toBool(), true);
        QCOMPARE(running.size(), 2);

        // Each frame asked for once, in order, with the scene showing it.
        QCOMPARE(drawer.asked, (QList<int>{1, 2, 3, 4, 5, 6}));
        QCOMPARE(drawer.shown, drawer.asked);
        QCOMPARE(entries(folder), (QStringList{"shot-0001.png", "shot-0002.png", "shot-0003.png", "shot-0004.png",
                                               "shot-0005.png", "shot-0006.png"}));
        for (int frame = 1; frame <= 6; ++frame) {
            const QImage image(framePath(folder + "/shot.png", frame));
            QCOMPARE(image.size(), QSize(33, 24));
            QCOMPARE(image.pixelColor(5, 5).rgb(), colourOf(frame).rgb());
        }
        QCOMPARE(render.writtenFiles(), framePaths(folder + "/shot.png", 1, 6));
        QCOMPARE(render.lastOutput(), folder + "/shot.png");
        QCOMPARE(render.progress(), 1.0);
        QCOMPARE(render.error(), QString());
        // The user's frame back, the scene neither dirtied nor with a step.
        QCOMPARE(scene.currentFrame(), 4);
        QVERIFY(!scene.dirty());
        QVERIFY(!scene.canUndo());
        QCOMPARE(render.frame(), -1);
    }

    void aPictureOfAnotherSizeIsFitted() {
        // A grab on a scaled display comes back larger; every frame is the
        // render's size all the same.
        Backend scene;
        QVERIFY(open(scene));
        AnimationRender render(&scene);
        connect(&render, &AnimationRender::frameRequested, &render, [&](int frame) {
            render.submitFrame(frame, QVariant::fromValue(picture(frame, {66, 48})));
        });
        QSignalSpy finished(&render, &AnimationRender::finished);
        QVERIFY(render.startSequence(path("fit/f.png")));
        QVERIFY(runToEnd(finished));
        QCOMPARE(QImage(path("fit/f-0003.png")).size(), QSize(33, 24));
    }

    void cancelRemovesWhatItWroteAndGivesTheFrameBack() {
        Backend scene;
        QVERIFY(open(scene));
        scene.setCurrentFrame(2);
        const QString folder = path("canceled");
        QDir().mkpath(folder);
        QVERIFY(write(folder + "/keep.txt", "mine"));
        AnimationRender render(&scene);
        FakeDrawer drawer;
        drawer.onAsk = [&](int frame) {
            if (frame == 4)
                render.cancel();
        };
        drawer.attach(render, scene);
        QSignalSpy finished(&render, &AnimationRender::finished);
        QVERIFY(render.startSequence(folder + "/shot.png"));
        QVERIFY(runToEnd(finished));
        QCOMPARE(finished.first().first().toBool(), false);
        // Canceled is no error; the late answer to frame 4 is ignored.
        QCOMPARE(render.error(), QString());
        QTest::qWait(20);
        QCOMPARE(entries(folder), QStringList{"keep.txt"});
        QCOMPARE(scene.currentFrame(), 2);
        QVERIFY(!scene.dirty());
        QVERIFY(!scene.canUndo());
        QVERIFY(!render.running());
        QVERIFY(render.writtenFiles().isEmpty());
        QCOMPARE(render.lastOutput(), QString());
    }

    void anEmptyPictureFailsTheRun() {
        Backend scene;
        QVERIFY(open(scene));
        AnimationRender render(&scene);
        FakeDrawer drawer;
        drawer.failAt = 3;
        drawer.attach(render, scene);
        QSignalSpy finished(&render, &AnimationRender::finished);
        QVERIFY(render.startSequence(path("failed/shot.png")));
        QVERIFY(runToEnd(finished));
        QCOMPARE(finished.first().first().toBool(), false);
        QCOMPARE(render.problem(), AnimationRender::RenderFailed);
        QCOMPARE(render.error(), QString("Frame 3 came back empty."));
        QVERIFY(entries(path("failed")).isEmpty());
        QCOMPARE(scene.currentFrame(), 1);

        // The drawer can say why, as the command line's does.
        AnimationRender gpu(&scene);
        connect(&gpu, &AnimationRender::frameRequested, &gpu,
                [&](int frame) { gpu.failFrame(frame, AnimationRender::NeedsGpu, "no GL"); });
        QSignalSpy gpuFinished(&gpu, &AnimationRender::finished);
        QVERIFY(gpu.startSequence(path("nogpu/shot.png")));
        QVERIFY(runToEnd(gpuFinished));
        QCOMPARE(gpu.problem(), AnimationRender::NeedsGpu);
        QCOMPARE(gpu.problemDetail(), QString("no GL"));
    }

    void refusesWhatItCantRender() {
        Backend scene;
        QVERIFY(open(scene));
        AnimationRender render(&scene);
        QSignalSpy finished(&render, &AnimationRender::finished);

        QVERIFY(!render.start(AnimationRender::Sequence, path("r/x.png"), 5, 2));
        QCOMPARE(render.problem(), AnimationRender::BadRange);
        QVERIFY(!render.start(AnimationRender::Sequence, path("r/x.png"), -1, 2));
        QCOMPARE(render.problem(), AnimationRender::BadRange);
        QVERIFY(!render.start(AnimationRender::Sequence, path("r/x.png"), 0, Timing::maxFrame + 1));

        render.setGpu(false);
        QVERIFY(!render.startSequence(path("r/x.png")));
        QCOMPARE(render.problem(), AnimationRender::NeedsGpu);
        render.setGpu(true);

        render.setBlocked(true);
        QVERIFY(!render.startSequence(path("r/x.png")));
        QCOMPARE(render.problem(), AnimationRender::Busy);
        render.setBlocked(false);

        render.setEncoderProgram(path("no-such-ffmpeg"));
        QVERIFY(!render.startVideo(path("r/x.mp4")));
        QCOMPARE(render.problem(), AnimationRender::ToolMissing);
        QCOMPARE(render.error(), QString("Making a video needs ffmpeg, which isn't installed."));
        render.setEncoderProgram("ffmpeg");

        // A folder that can't be written, for a sequence and for a video.
        QDir().mkpath(path("locked"));
        QFile::setPermissions(path("locked"), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        QVERIFY(!render.startSequence(path("locked/x.png")));
        QCOMPARE(render.problem(), AnimationRender::SaveFailed);
        QVERIFY(!render.startVideo(path("locked/x.mp4")));
        QCOMPARE(render.problem(), AnimationRender::SaveFailed);
        QVERIFY(render.error().startsWith("Could not save the frames: "));
        QFile::setPermissions(path("locked"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

        Backend blind;
        QVERIFY(open(blind, false));
        AnimationRender noCamera(&blind);
        QVERIFY(!noCamera.startSequence(path("r/x.png")));
        QCOMPARE(noCamera.problem(), AnimationRender::NoCamera);

        // Never over the scene: a video named as it, or a sequence one of
        // whose frames would be.
        QVERIFY(write(path("shot-0002.png"), animatedScene()));
        Backend framed;
        QVERIFY(framed.open(path("shot-0002.png")));
        AnimationRender over(&framed);
        QVERIFY(!over.startSequence(path("shot.png")));
        QCOMPARE(over.problem(), AnimationRender::OverScene);
        QCOMPARE(over.error(), QString("Save the render to a file other than the scene shot-0002.png."));
        QVERIFY(!over.startVideo(path("shot-0002.png")));
        QCOMPARE(over.problem(), AnimationRender::OverScene);
        QVERIFY(over.start(AnimationRender::Sequence, path("shot.png"), 3, 4));
        over.cancel();
        QCOMPARE(QFile(path("shot-0002.png")).size(), qint64(animatedScene().size()));

        // None of it started anything, nor left a file.
        QVERIFY(finished.isEmpty());
        QVERIFY(!render.running());
        QVERIFY(!QFileInfo::exists(path("r")) || entries(path("r")).isEmpty());

        // One run at a time.
        FakeDrawer drawer;
        drawer.attach(render, scene);
        QVERIFY(render.startSequence(path("one/x.png")));
        QVERIFY(!render.startSequence(path("two/x.png")));
        QCOMPARE(render.problem(), AnimationRender::Busy);
        QVERIFY(runToEnd(finished));
        QCOMPARE(finished.first().first().toBool(), true);
        QVERIFY(!QFileInfo::exists(path("two/x-0001.png")));
    }

    void encodesAVideoAtTheScenesSpeed() {
        // Six frames at 12 fps, 33 × 24 (padded to even for yuv420p): half
        // a second of H.264, its frames gone after.
        Backend scene;
        QVERIFY(open(scene));
        scene.setCurrentFrame(3);
        AnimationRender render(&scene);
        FakeDrawer drawer;
        drawer.attach(render, scene);
        QSignalSpy finished(&render, &AnimationRender::finished);
        QSignalSpy encoding(&render, &AnimationRender::encodingChanged);
        QList<double> progress;
        connect(&render, &AnimationRender::progressChanged, &render, [&] { progress << render.progress(); });
        const QString video = path("video/clip.mp4");
        QVERIFY2(render.startVideo(video), qPrintable(render.error()));
        QVERIFY(runToEnd(finished));
        QVERIFY2(finished.first().first().toBool(), qPrintable(render.error()));
        QVERIFY(encoding.size() >= 2);
        QCOMPARE(render.writtenFiles(), QStringList{video});
        QCOMPARE(entries(path("video")), QStringList{"clip.mp4"});
        QCOMPARE(render.lastOutput(), video);
        QVERIFY(std::is_sorted(progress.cbegin(), progress.cend() - 1));
        QCOMPARE(scene.currentFrame(), 3);
        QVERIFY(!scene.dirty());
        QVERIFY(!scene.canUndo());

        const QJsonObject stream = probe(video);
        QCOMPARE(stream.value("codec_name").toString(), QString("h264"));
        QCOMPARE(stream.value("pix_fmt").toString(), QString("yuv420p"));
        QCOMPARE(stream.value("r_frame_rate").toString(), QString("12/1"));
        QCOMPARE(stream.value("nb_read_frames").toString(), QString("6"));
        QCOMPARE(stream.value("width").toInt(), 34);
        QCOMPARE(stream.value("height").toInt(), 24);
        QVERIFY(std::abs(stream.value("duration").toString().toDouble() - 0.5) < 0.01);
    }

    void keepsAVideosFramesWhenAsked() {
        Backend scene;
        QVERIFY(open(scene, true, 3, 24));
        AnimationRender render(&scene);
        render.setKeepFrames(true);
        FakeDrawer drawer;
        drawer.attach(render, scene);
        QSignalSpy finished(&render, &AnimationRender::finished);
        const QString video = path("kept/clip.mp4");
        QVERIFY(render.startVideo(video));
        QVERIFY(runToEnd(finished));
        QVERIFY2(finished.first().first().toBool(), qPrintable(render.error()));
        QCOMPARE(entries(path("kept")), (QStringList{"clip-0001.png", "clip-0002.png", "clip-0003.png", "clip.mp4"}));
        QCOMPARE(render.writtenFiles(), QStringList{video} + framePaths(path("kept/clip.png"), 1, 3));
    }

    void cancelingTheEncodeLeavesNoVideo() {
        Backend scene;
        QVERIFY(open(scene, true, 48, 24));
        AnimationRender render(&scene);
        render.setKeepFrames(true);
        FakeDrawer drawer;
        drawer.attach(render, scene);
        connect(&render, &AnimationRender::encodingChanged, &render, [&] {
            if (render.encoding())
                render.cancel();
        });
        QSignalSpy finished(&render, &AnimationRender::finished);
        QVERIFY(render.startVideo(path("stopped/clip.mp4")));
        QVERIFY(runToEnd(finished));
        QCOMPARE(finished.first().first().toBool(), false);
        QCOMPARE(render.error(), QString());
        // Neither the video nor the frames it would have kept.
        QTRY_VERIFY(entries(path("stopped")).isEmpty());
        QCOMPARE(scene.currentFrame(), 1);
    }

    void aFailedEncodeSaysWhy() {
        // A program that runs but isn't ffmpeg fails the encode, with no
        // video and no frames left.
        Backend scene;
        QVERIFY(open(scene, true, 3, 24));
        AnimationRender render(&scene);
        render.setEncoderProgram(QStandardPaths::findExecutable("false"));
        FakeDrawer drawer;
        drawer.attach(render, scene);
        QSignalSpy finished(&render, &AnimationRender::finished);
        QVERIFY(render.startVideo(path("bad/clip.mp4")));
        QVERIFY(runToEnd(finished));
        QCOMPARE(finished.first().first().toBool(), false);
        QCOMPARE(render.problem(), AnimationRender::EncodeFailed);
        QVERIFY(render.error().startsWith("ffmpeg could not encode the video"));
        QVERIFY(entries(path("bad")).isEmpty());
    }

    void theDialogAsksThenRenders() {
        Backend scene;
        QVERIFY(open(scene, true, 2, 24));
        FakePicker picker;
        AnimationRender render(&scene, &picker);
        FakeDrawer drawer;
        drawer.attach(render, scene);
        QSignalSpy finished(&render, &AnimationRender::finished);

        // Beside the scene, named after it; a name typed bare gets .png.
        render.chooseSequence();
        QCOMPARE(picker.asked, QStringList{"png"});
        QCOMPARE(QFileInfo(picker.suggested.last()).fileName(), QString("scene-1-2-24.png"));
        QCOMPARE(QFileInfo(picker.suggested.last()).absolutePath(), QFileInfo(scene.filePath()).absolutePath());
        picker.choose(path("asked/still"));
        QVERIFY(render.running());
        QVERIFY(runToEnd(finished));
        QCOMPARE(finished.first().first().toBool(), true);
        QCOMPARE(entries(path("asked")), (QStringList{"still-0001.png", "still-0002.png"}));
        QCOMPARE(render.lastOutput(), path("asked/still.png"));

        // A new run forgets what the last one wrote until it finishes.
        QVERIFY(render.startSequence(path("again/still.png")));
        QCOMPARE(render.lastOutput(), QString());
        render.cancel();

        // A dismissed dialog finishes as not ok, with nothing to say.
        finished.clear();
        render.chooseVideo();
        QCOMPARE(picker.asked.last(), QString("mp4"));
        QVERIFY(picker.suggested.last().endsWith(".mp4"));
        picker.dismiss();
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.first().first().toBool(), false);
        QCOMPARE(render.error(), QString());
        QVERIFY(!render.running());

        // An answer the render didn't ask for is not taken.
        picker.choose(path("unasked/x.png"));
        QVERIFY(!render.running());

        // What would refuse the run is said before the dialog.
        finished.clear();
        render.setGpu(false);
        render.chooseVideo();
        QCOMPARE(picker.asked.size(), 2);
        QCOMPARE(render.problem(), AnimationRender::NeedsGpu);
        QCOMPARE(finished.size(), 1);

        // With no dialog at all, it says so.
        AnimationRender alone(&scene);
        QSignalSpy aloneFinished(&alone, &AnimationRender::finished);
        alone.chooseSequence();
        QCOMPARE(alone.problem(), AnimationRender::NoDialog);
        QCOMPARE(aloneFinished.size(), 1);
    }

    void theErrorFollowsTheLanguage() {
        QTemporaryDir dir;
        const QString language = dir.filePath("language");
        QVERIFY(write(language, "da\n"));
        Translator translator(language);
        QCoreApplication::installTranslator(&translator);
        Backend scene;
        QVERIFY(open(scene));
        AnimationRender render(&scene);
        connect(&translator, &Translator::changed, &render, &AnimationRender::errorChanged);
        render.setEncoderProgram(path("no-such-ffmpeg"));
        QVERIFY(!render.startVideo(path("lang/x.mp4")));
        QCOMPARE(render.error(), QString("En video kræver ffmpeg, som ikke er installeret."));
        QSignalSpy errorChanged(&render, &AnimationRender::errorChanged);
        QVERIFY(write(language, "en\n"));
        QTRY_VERIFY_WITH_TIMEOUT(errorChanged.size() > 0, 5000);
        QCOMPARE(render.error(), QString("Making a video needs ffmpeg, which isn't installed."));
        QCoreApplication::removeTranslator(&translator);
    }

    void theComponentShowsTheRunAndCancels() {
        // RenderAnimation.qml on its own, with a scene and a render given as
        // properties: it reads the range, starts through the dialog, shows
        // the progress, and its Cancel stops the run. On the software
        // renderer it draws nothing, so the frames here come from a fake.
        Backend scene;
        QVERIFY(open(scene, true, 6, 12));
        FakePicker picker;
        AnimationRender render(&scene, &picker);
        Theme theme(m_dir.path());
        registerQmlTypes();
        QQmlEngine engine;
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, &engine, [&](const QList<QQmlError> &errors) {
            for (const QQmlError &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("theme", &theme);
        QQmlComponent component(&engine);
        component.setData("import QtQuick\nimport QtQuick.Controls\n"
                          "ApplicationWindow {\n"
                          "    width: 640; height: 480; visible: true\n"
                          "    property alias job: job\n"
                          "    RenderAnimation { id: job; objectName: \"job\"; anchors.fill: parent }\n"
                          "}\n",
                          QUrl("qrc:/RenderAnimationHost.qml"));
        std::unique_ptr<QObject> root(component.create());
        QVERIFY2(root, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(root.get());
        QVERIFY(QTest::qWaitForWindowExposed(window));
        QObject *job = root->property("job").value<QObject *>();
        job->setProperty("scene", QVariant::fromValue(&scene));
        job->setProperty("render", QVariant::fromValue(&render));
        job->setProperty("canRender", true);
        job->setProperty("drawsFrames", false);
        QMetaObject::invokeMethod(job, "open");
        QTRY_VERIFY(job->property("active").toBool());
        // The dialog lives in the window's overlay, beside its content.
        std::function<QQuickItem *(QQuickItem *, const QString &)> search = [&](QQuickItem *in, const QString &name) -> QQuickItem * {
            if (in->objectName() == name)
                return in;
            for (QQuickItem *child : in->childItems())
                if (QQuickItem *found = search(child, name))
                    return found;
            return nullptr;
        };
        auto find = [&](const char *name) { return search(window->contentItem(), name); };
        QQuickItem *summary = nullptr;
        QTRY_VERIFY((summary = find("renderAnimationSummary")));
        QCOMPARE(summary->property("text").toString(), QString("Frames 1 to 6 at 12 fps, 33 × 24"));

        // The fake draws: frames are answered until the third, then held.
        connect(&render, &AnimationRender::frameRequested, &render, [&](int frame) {
            if (frame < 3)
                QTimer::singleShot(0, &render, [&render, frame] { render.submitFrame(frame, QVariant::fromValue(picture(frame))); });
        });
        job->setProperty("kind", "sequence");
        QMetaObject::invokeMethod(job, "start");
        QCOMPARE(picker.asked, QStringList{"png"});
        picker.choose(path("component/shot.png"));
        QVERIFY(job->property("busy").toBool());
        QTRY_COMPARE(render.frame(), 3);
        QQuickItem *bar = find("renderAnimationProgress");
        QVERIFY(bar && bar->isVisible());
        QTRY_VERIFY(bar->property("value").toDouble() > 0.3);
        QCOMPARE(find("renderAnimationStatus")->property("text").toString(), QString("Rendering frame 3"));
        // Clicking beside it doesn't close it mid-run; Cancel stops it.
        QMetaObject::invokeMethod(job, "close");
        QVERIFY(job->property("active").toBool());
        QQuickItem *cancel = find("renderAnimationCancel");
        QCOMPARE(cancel->property("text").toString(), QString("Cancel"));
        QMetaObject::invokeMethod(cancel, "clicked");
        QTRY_VERIFY(!render.running());
        QCOMPARE(scene.currentFrame(), 1);
        QVERIFY(entries(path("component")).isEmpty());
        QCOMPARE(cancel->property("text").toString(), QString("Close"));
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }
};

QTEST_MAIN(AnimationRenderTests)
#include "animationrender_tests.moc"
