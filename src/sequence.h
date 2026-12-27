#pragma once

#include <QColor>
#include <QImage>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QSize>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>

class QEventLoopLocker;

// An animation rendered to disk: a numbered PNG per frame, and those PNGs
// encoded into one MP4 by the ffmpeg command-line tool.
//
// A sequence is named by the path a single render would have, its
// "pattern": /x/shot.png holds the frames /x/shot-0001.png, /x/shot-0002.png
// and on. The number is padded to four digits and grows past them when it
// needs more (/x/shot-100000.png), as ffmpeg's %04d reads it. Frames run
// from 0 (Timing::minFrame) up; a negative frame has no name.

// The file for one frame: the pattern's name with "-" and the number before
// its extension (the part after the last dot of the file name, not of a
// folder), or at the end when it has none. Empty for a negative frame.
QString framePath(const QString &pattern, int frame);

// Would any of these numbered outputs replace the scene, even through a link?
bool framesOverwriteScene(const QString &pattern, const QList<int> &frames, const QString &scenePath);

// The same name as ffmpeg's image2 input reads it: the number as %04d, and
// any % already in the path doubled so ffmpeg takes it literally.
QString ffmpegSequencePattern(const QString &pattern);

// Every frame's file from first to last, both included; empty when the
// range is backwards or negative.
QStringList framePaths(const QString &pattern, int first, int last);

// Saves a sequence frame by frame as the caller renders it, each PNG
// written beside its name and renamed over it, so a frame on disk is never
// half written. The caller drives it: begin(), then addFrame() for each
// frame in the range in any order, then finish(), or cancel() at any point.
//
// A run overwrites frames of the same names, as rendering again does, and
// never touches any other file: cancel() removes exactly the files this run
// wrote (an overwritten older frame included, as its old content is already
// gone), and leaves the folder and everything else in it.
//
// Encoding a PNG happens on the caller's thread: the caller has just
// rendered the frame there, and a frame's PNG is small next to its render.
//
// errorString(), like VideoEncoder's detail(), is English detail with the
// path and the system's reason, for a translated message to carry as an
// argument (as SceneError::RenderSaveFailed carries its detail).
class SequenceWriter : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)
    Q_PROPERTY(int written READ written NOTIFY progress)
    Q_PROPERTY(int total READ total NOTIFY progress)
    Q_PROPERTY(QString errorString READ errorString NOTIFY failed)
public:
    explicit SequenceWriter(QObject *parent = nullptr);

    // Starts a run, making the pattern's folder if it is missing. Returns
    // false, with errorString() set and failed() emitted, when the range is
    // backwards or negative or the folder can't be made or written to.
    Q_INVOKABLE bool begin(const QString &pattern, int first, int last);
    // The same for some frames only, each once and in order.
    bool begin(const QString &pattern, const QList<int> &frames);
    // Saves the frame. Returns false, with errorString() set and failed()
    // emitted, when no run is active, the frame is outside the range, the
    // image is null, or the file can't be written; the run then ends, and
    // what it wrote stays until cancel(). The same frame added twice is
    // written twice and counted once.
    Q_INVOKABLE bool addFrame(int frame, const QImage &image);
    // Ends the run. Returns true and emits finished() when every frame of
    // the range was written; otherwise false with failed(), naming the
    // first missing frame.
    Q_INVOKABLE bool finish();
    // Ends the run, if any, and removes the files it wrote. Also after a
    // failure or a finish, until the next begin().
    Q_INVOKABLE void cancel();

    bool active() const { return m_active; }
    int written() const { return int(m_written.size()); }
    int total() const { return m_active || !m_pattern.isEmpty() ? int(m_frames.size()) : 0; }
    QString errorString() const { return m_error; }
    QString pattern() const { return m_pattern; }
    int first() const { return m_frames.value(0); }
    int last() const { return m_frames.isEmpty() ? -1 : m_frames.last(); }
    // The files this run has written, in the order it wrote them.
    QStringList writtenPaths() const { return m_order; }

signals:
    void activeChanged();
    void progress(int written, int total);
    void finished();
    void failed(const QString &reason);

private:
    bool fail(const QString &reason);
    void forget(const QString &pattern, const QList<int> &frames);
    void setActive(bool active);

    QString m_pattern;
    QList<int> m_frames;
    bool m_active = false;
    QString m_error;
    QSet<int> m_written;
    QStringList m_order;
};

// What an encode is asked to do.
struct EncodeSettings {
    QString pattern;          // The sequence, named as framePath() reads it.
    int first = 0;            // The first frame, as numbered on disk.
    int last = -1;            // The last frame, included.
    int fps = 24;
    QString output;           // The .mp4 to write.
    // MP4 carries no alpha, so transparent pixels are laid over this.
    QColor background = Qt::black;
};

// The ffmpeg arguments that encode the settings' frames, of frameSize, into
// writeTo (the temporary file the encoder renames over the output). Pure:
// for tests and for showing the user what will run.
//
// H.264 in yuv420p, which every player takes, with the index at the front
// (+faststart) so it plays while it downloads. The frames are laid over a
// plain picture of the background colour, which flattens any alpha; when
// the frame is an odd number of pixels wide or high (yuv420p needs even
// ones) that picture is a pixel bigger, so the frame is padded with the
// background on the right or bottom rather than scaled: no pixel of the
// render is resampled. A frame ffmpeg can't decode ends the encode
// (-xerror) rather than being skipped, and progress goes to stdout as
// key=value lines (-progress pipe:1).
QStringList ffmpegArguments(const EncodeSettings &settings, const QSize &frameSize, const QString &writeTo);

// Encodes a PNG sequence to MP4 with ffmpeg, running as a separate process
// so the window carries on, and holding the application up (a
// QEventLoopLocker) until it is done, as the app's other background jobs
// do. ffmpeg writes to a hidden temporary file beside the output, renamed
// over it only once the encode has succeeded, so a failed or canceled
// encode never leaves a broken .mp4 nor replaces a good one.
class VideoEncoder : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString program READ program WRITE setProgram NOTIFY programChanged)
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    Q_PROPERTY(int framesDone READ framesDone NOTIFY progress)
    Q_PROPERTY(int framesTotal READ framesTotal NOTIFY progress)
public:
    enum Problem {
        None,
        ToolMissing,    // detail: the program asked for.
        MissingFrame,   // detail: the first frame file that isn't there.
        BadFrame,       // detail: the first frame, when it can't be read for its size.
        BadSettings,    // detail: what is wrong (range, fps, output).
        WriteFailed,    // detail: the system's reason (temporary file or rename).
        EncodeFailed,   // detail: the last lines ffmpeg wrote to stderr.
        Canceled,
    };
    Q_ENUM(Problem)

    explicit VideoEncoder(QObject *parent = nullptr);
    // Stops a running encode and removes its temporary file.
    ~VideoEncoder() override;

    // "ffmpeg" by default, found on PATH; a path is taken as it is.
    QString program() const { return m_program; }
    void setProgram(const QString &program);

    // Starts the encode, or returns false at once with problem() set and
    // failed() emitted (ToolMissing, MissingFrame, BadFrame, BadSettings,
    // WriteFailed). Once started, it ends with exactly one of finished()
    // and failed().
    bool start(const EncodeSettings &settings);
    // Stops ffmpeg; failed(Canceled) follows once it has exited and its
    // temporary file is gone. Does nothing when nothing runs.
    Q_INVOKABLE void cancel();

    bool running() const { return m_process != nullptr; }
    int framesDone() const { return m_framesDone; }
    int framesTotal() const { return m_framesTotal; }
    Problem problem() const { return m_problem; }
    QString detail() const { return m_detail; }

signals:
    void programChanged();
    void runningChanged();
    void progress(int framesDone, int framesTotal);
    void finished(const QString &output);
    void failed(VideoEncoder::Problem problem, const QString &detail);

private:
    bool refuse(Problem problem, const QString &detail);
    void processFinished(int exitCode, QProcess::ExitStatus status);
    void readProgress();
    void end(Problem problem, const QString &detail);

    QString m_program = QStringLiteral("ffmpeg");
    EncodeSettings m_settings;
    QProcess *m_process = nullptr;
    QString m_temporary;
    QByteArray m_stdout;
    QByteArray m_stderr;
    bool m_canceled = false;
    int m_framesDone = 0;
    int m_framesTotal = 0;
    Problem m_problem = None;
    QString m_detail;
    std::unique_ptr<QEventLoopLocker> m_locker;
};

// The same encode for the command line, which has no window to keep alive:
// runs a VideoEncoder with a local event loop until it ends. Returns true
// on success, or false with problem and detail set. progress, if given, is
// called with the frames done and the total as ffmpeg reports them.
bool encodeImagesBlocking(const EncodeSettings &settings, VideoEncoder::Problem *problem, QString *detail,
                          const std::function<void(int done, int total)> &progress = {},
                          const QString &program = QStringLiteral("ffmpeg"));
