#pragma once

#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <memory>

#include "sequence.h"

class Backend;
class FilePicker;
class QEventLoopLocker;
class QTemporaryDir;

// Renders the scene's animation, a frame at a time, to a numbered PNG
// sequence or through those PNGs to an MP4 (see sequence.h for the names
// and the encode). The window and the command line both drive it.
//
// It doesn't draw: for each frame it shows the frame on the Backend
// (currentFrame, which never dirties the scene nor makes an undo step) and
// asks for the picture with frameRequested(); whoever draws answers with
// submitFrame(), or failFrame(). In the window that is
// RenderAnimation.qml, which grabs RenderScene on the GPU as F12's render
// does; on the command line an OffscreenRenderer; in tests, fake pictures.
// The next frame is asked for from the event loop, never from inside
// submitFrame(), so an answer given straight away doesn't nest.
//
// Once a run has begun it ends with exactly one finished(), after which the
// scene shows the frame it showed before, playback stopped. While it runs
// it holds the application up (a QEventLoopLocker), as the app's other
// background jobs do. A canceled or failed run leaves no file of its own
// behind: the frames it wrote are removed, and a video is only renamed over
// its name once encoded.
//
// A video's frames go to a temporary folder, removed after the encode,
// unless keepFrames is set: they are then written beside the video, as the
// sequence of the same name with .png (shot.mp4 keeps shot-0001.png ...),
// and kept. A transparent render is laid over the render's background.
class AnimationRender : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    // From 0 to 1 over the whole run: the frames, then a video's encode.
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    // The frame being drawn, or -1.
    Q_PROPERTY(int frame READ frame NOTIFY frameChanged)
    // Whether the frames are done and ffmpeg is encoding them.
    Q_PROPERTY(bool encoding READ encoding NOTIFY encodingChanged)
    // Why the last run didn't start or didn't finish, in the user's
    // language, or empty (also after a cancel). Kept as a kind and its
    // arguments, so it reads in the language of the moment.
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    // What the last finished run wrote: the video, or the sequence's
    // pattern (shot.png for shot-0001.png ...). Empty until one finishes.
    Q_PROPERTY(QString lastOutput READ lastOutput NOTIFY lastOutputChanged)
    // Whether the window can draw on the GPU; a run is refused without.
    Q_PROPERTY(bool gpu READ gpu WRITE setGpu NOTIFY gpuChanged)
    Q_PROPERTY(bool keepFrames READ keepFrames WRITE setKeepFrames NOTIFY keepFramesChanged)
    // Whether F12's render (or anything else drawing the scene) is out: a
    // run is refused meanwhile. The window binds it.
    Q_PROPERTY(bool blocked READ blocked WRITE setBlocked NOTIFY blockedChanged)

public:
    enum Mode { Sequence, Video };
    Q_ENUM(Mode)

    enum Problem {
        None,
        Busy,          // A run, or F12's render, is still under way.
        NoCamera,
        NeedsGpu,
        BadRange,      // first, last
        RenderFailed,  // the frame, and the drawer's words or empty
        SaveFailed,    // the writer's English detail
        ToolMissing,   // the program
        EncodeFailed,  // ffmpeg's last words
        VideoFailed,   // the encoder's English detail
        NoDialog,
        DialogFailed,  // the system's reason
        OverScene,     // the scene's file name: a frame or the video would replace it.
    };
    Q_ENUM(Problem)

    // The picker answers chooseSequence() and chooseVideo(); without one
    // they fail with NoDialog, so a test never opens a real dialog. Neither
    // is taken over. The app gives this its own picker, apart from the
    // Backend's, so an answer meant for one is never taken by the other.
    explicit AnimationRender(Backend *scene, FilePicker *picker = nullptr, QObject *parent = nullptr);
    ~AnimationRender() override;

    bool running() const { return m_running; }
    double progress() const;
    int frame() const { return m_running ? m_frame : -1; }
    bool encoding() const { return m_encoder != nullptr; }
    QString error() const;
    Problem problem() const { return m_problem; }
    // The problem's untranslated detail (a path and a reason, ffmpeg's
    // words), for the command line.
    QString problemDetail() const;
    QString lastOutput() const { return m_lastOutput; }
    bool gpu() const { return m_gpu; }
    void setGpu(bool gpu);
    bool keepFrames() const { return m_keepFrames; }
    void setKeepFrames(bool keep);
    // The size of the pictures that will be submitted, when it isn't the
    // scene's: a part of its picture has another shape.
    void setPictureSize(const QSize &size) { m_wantedSize = size; }
    // ffmpeg by default, found on PATH; a path is taken as it is.
    QString encoderProgram() const { return m_program; }
    void setEncoderProgram(const QString &program) { m_program = program; }
    bool blocked() const { return m_blocked; }
    void setBlocked(bool blocked);

    // The run's mode, range and output, as last started.
    Mode mode() const { return m_mode; }
    int first() const { return m_first; }
    int last() const { return m_last; }
    int frameTotal() const { return int(m_frames.size()); }
    // Every file the last finished run left: a sequence's frames, or a
    // video and, with keepFrames, its frames.
    QStringList writtenFiles() const { return m_written; }

    // Asks where to save, then starts: a PNG name for a sequence, an MP4
    // for a video. finished() follows in any case (false for a dismissed
    // dialog, with no error).
    Q_INVOKABLE void chooseSequence();
    Q_INVOKABLE void chooseVideo();
    // Starts rendering the scene's whole range. False, with the error set
    // and nothing changed, when it can't: a run already under way, no
    // camera, no GPU, ffmpeg missing for a video, or a folder that can't
    // be written. The first frameRequested() comes from the event loop.
    Q_INVOKABLE bool startSequence(const QString &pattern);
    Q_INVOKABLE bool startVideo(const QString &path);
    // The same for any range within Timing::minFrame..maxFrame.
    bool start(Mode mode, const QString &path, int first, int last);
    // The same for some of its frames, in order and each once: a sequence only,
    // as a video of frames far apart would run too fast to be the animation.
    bool startFrames(const QString &path, const QList<int> &frames);
    // Stops at once, removes what the run wrote, and finishes as not ok.
    // A video's encode stops once ffmpeg has (finished() follows then).
    Q_INVOKABLE void cancel();

    // The answer to frameRequested(): the picture, as a QImage or as QML's
    // grab hands it over, fitted to the render's size. A null one fails
    // the run (RenderFailed). An answer for any other frame than the one
    // asked for, or with no run, is ignored.
    Q_INVOKABLE void submitFrame(int frame, const QVariant &image);
    void failFrame(int frame, Problem problem, const QString &detail = {});

signals:
    void runningChanged();
    void progressChanged();
    void frameChanged();
    void encodingChanged();
    void errorChanged();
    void lastOutputChanged();
    void gpuChanged();
    void keepFramesChanged();
    void blockedChanged();
    // Draw the scene as it shows now, at this frame, and submitFrame().
    void frameRequested(int frame);
    void finished(bool ok);

private:
    bool startRun(Mode mode, const QString &path, const QList<int> &frames);
    void choose(Mode mode);
    void chosen(const QUrl &url);
    bool refuse(Problem problem, const QStringList &args = {});
    void setProblem(Problem problem, const QStringList &args = {});
    void step();
    void encode();
    void end(bool ok);
    void setFrame(int frame);

    QPointer<Backend> m_scene;
    QPointer<FilePicker> m_picker;
    bool m_choosing = false;
    Mode m_chooseMode = Sequence;

    bool m_running = false;
    bool m_gpu = true;
    bool m_keepFrames = false;
    bool m_blocked = false;
    QString m_program = QStringLiteral("ffmpeg");
    Mode m_mode = Sequence;
    QString m_output;
    QString m_pattern;
    int m_first = 0;
    int m_last = -1;
    QList<int> m_frames;
    int m_frame = -1;
    // The frame asked for and not yet answered, or -1.
    int m_waiting = -1;
    int m_restoreFrame = 0;
    QSize m_size;
    QSize m_wantedSize; // See setPictureSize().
    QColor m_background;
    int m_fps = 24;
    double m_encodeProgress = 0;

    SequenceWriter m_writer;
    std::unique_ptr<QTemporaryDir> m_temporary;
    VideoEncoder *m_encoder = nullptr;
    std::unique_ptr<QEventLoopLocker> m_locker;

    Problem m_problem = None;
    QStringList m_args;
    QString m_lastOutput;
    QStringList m_written;
};
