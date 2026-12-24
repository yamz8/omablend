#include "animationrender.h"

#include <QDir>
#include <QEventLoopLocker>
#include <QFileInfo>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <algorithm>
#include <numeric>

#include "backend.h"
#include "filepicker.h"

AnimationRender::AnimationRender(Backend *scene, FilePicker *picker, QObject *parent)
    : QObject(parent), m_scene(scene), m_picker(picker) {
    if (m_picker) {
        connect(m_picker, &FilePicker::chosen, this, &AnimationRender::chosen);
        connect(m_picker, &FilePicker::canceled, this, [this] {
            if (!std::exchange(m_choosing, false))
                return;
            setProblem(None);
            emit finished(false);
        });
        connect(m_picker, &FilePicker::failed, this, [this](const QString &detail) {
            if (!std::exchange(m_choosing, false))
                return;
            setProblem(detail.isEmpty() ? NoDialog : DialogFailed, {detail});
            emit finished(false);
        });
    }
}

AnimationRender::~AnimationRender() {
    if (!m_running)
        return;
    // The app is going away mid-run: what the run wrote goes with it, and
    // the encoder's own destructor stops ffmpeg and removes its file.
    delete m_encoder;
    m_encoder = nullptr;
    m_writer.cancel();
    if (m_scene)
        m_scene->setCurrentFrame(m_restoreFrame);
}

double AnimationRender::progress() const {
    const int total = frameTotal();
    if (total <= 0)
        return 0;
    const double frames = double(m_writer.written()) / total;
    if (m_mode == Sequence)
        return frames;
    // A video's encode is quick next to drawing its frames.
    return 0.8 * frames + 0.2 * m_encodeProgress;
}

QString AnimationRender::error() const {
    const auto arg = [&](int i) { return m_args.value(i); };
    switch (m_problem) {
    case None: return {};
    case Busy: return tr("A render is still under way.");
    case NoCamera: return tr("No camera: Ctrl+Alt+0 adds one at this view.");
    case NeedsGpu: return tr("Rendering needs a GPU renderer, and this display draws with Qt's software one.");
    case BadRange: return tr("Frames %1 to %2 are not a range that can be rendered.").arg(arg(0), arg(1));
    case RenderFailed: return tr("Frame %1 came back empty.").arg(arg(0));
    case SaveFailed: return tr("Could not save the frames: %1").arg(arg(0));
    case ToolMissing: return tr("Making a video needs ffmpeg, which isn't installed.");
    case EncodeFailed: return tr("ffmpeg could not encode the video: %1").arg(arg(0));
    case VideoFailed: return tr("Could not make the video: %1").arg(arg(0));
    case NoDialog: return tr("The desktop's file dialog is not available.");
    case DialogFailed: return tr("The desktop's file dialog failed: %1").arg(arg(0));
    case OverScene: return tr("Save the render to a file other than the scene %1.").arg(arg(0));
    }
    return {};
}

QString AnimationRender::problemDetail() const {
    switch (m_problem) {
    case RenderFailed: return m_args.value(1);
    case BadRange: return m_args.join('-');
    default: return m_args.value(0);
    }
}

void AnimationRender::setGpu(bool gpu) {
    if (gpu == m_gpu)
        return;
    m_gpu = gpu;
    emit gpuChanged();
}

void AnimationRender::setKeepFrames(bool keep) {
    if (keep == m_keepFrames)
        return;
    m_keepFrames = keep;
    emit keepFramesChanged();
}

void AnimationRender::setBlocked(bool blocked) {
    if (blocked == m_blocked)
        return;
    m_blocked = blocked;
    emit blockedChanged();
}

void AnimationRender::setProblem(Problem problem, const QStringList &args) {
    if (problem == m_problem && args == m_args)
        return;
    m_problem = problem;
    m_args = args;
    emit errorChanged();
}

bool AnimationRender::refuse(Problem problem, const QStringList &args) {
    setProblem(problem, args);
    return false;
}

void AnimationRender::chooseSequence() { choose(Sequence); }
void AnimationRender::chooseVideo() { choose(Video); }

void AnimationRender::choose(Mode mode) {
    // What would refuse the run is said before the dialog, not after it.
    const bool busy = m_running || m_blocked || m_choosing || (m_scene && m_scene->savingRender());
    if (!m_scene || busy || m_scene->activeCameraId() < 0 || !m_gpu) {
        setProblem(busy || !m_scene ? Busy : m_scene->activeCameraId() < 0 ? NoCamera : NeedsGpu);
        if (!m_choosing)
            emit finished(false);
        return;
    }
    if (!m_picker) {
        setProblem(NoDialog);
        emit finished(false);
        return;
    }
    setProblem(None);
    // Beside the scene, named after it, or in Documents for a new one.
    QString folder = QFileInfo(m_scene->filePath()).absolutePath();
    if (m_scene->filePath().isEmpty()) {
        const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
        folder = QDir(documents).exists() ? documents : QDir::homePath();
    }
    const QString base = m_scene->filePath().isEmpty() ? tr("Untitled") : QFileInfo(m_scene->filePath()).completeBaseName();
    // Set before asking: a picker that can't ask answers at once.
    m_choosing = true;
    m_chooseMode = mode;
    if (mode == Sequence)
        m_picker->saveRender(QDir(folder).filePath(base + ".png"));
    else
        m_picker->saveVideo(QDir(folder).filePath(base + ".mp4"));
}

void AnimationRender::chosen(const QUrl &url) {
    if (!std::exchange(m_choosing, false))
        return;
    QString path = url.toLocalFile();
    if (path.isEmpty()) {
        setProblem(DialogFailed, {url.toString()});
        emit finished(false);
        return;
    }
    // A name typed without an extension gets the one the dialog was for,
    // unless that would land on a file the dialog never asked about.
    const QString extension = m_chooseMode == Sequence ? QStringLiteral(".png") : QStringLiteral(".mp4");
    if (QFileInfo(path).suffix().isEmpty() && !QFileInfo::exists(path + extension))
        path += extension;
    if (!(m_chooseMode == Sequence ? startSequence(path) : startVideo(path)))
        emit finished(false);
}

bool AnimationRender::startSequence(const QString &pattern) {
    const Timing timing = m_scene ? m_scene->timing() : Timing();
    return start(Sequence, pattern, timing.first, timing.last);
}

bool AnimationRender::startVideo(const QString &path) {
    const Timing timing = m_scene ? m_scene->timing() : Timing();
    return start(Video, path, timing.first, timing.last);
}

bool AnimationRender::start(Mode mode, const QString &path, int first, int last) {
    // Whatever stands in the way is said first by startRun(), a range that is
    // none after it.
    QList<int> frames;
    if (first >= Timing::minFrame && last <= Timing::maxFrame && last >= first) {
        frames.resize(last - first + 1);
        std::iota(frames.begin(), frames.end(), first);
    } else {
        frames = {first, last};
    }
    return startRun(mode, path, frames);
}

bool AnimationRender::startFrames(const QString &path, const QList<int> &frames) { return startRun(Sequence, path, frames); }

bool AnimationRender::startRun(Mode mode, const QString &path, const QList<int> &frames) {
    const int first = frames.value(0), last = frames.isEmpty() ? -1 : frames.last();
    if (!m_scene || m_running || m_blocked || m_scene->savingRender())
        return refuse(Busy);
    if (m_scene->activeCameraId() < 0)
        return refuse(NoCamera);
    if (!m_gpu)
        return refuse(NeedsGpu);
    if (first < Timing::minFrame || last > Timing::maxFrame || last < first)
        return refuse(BadRange, {QString::number(first), QString::number(last)});
    if (path.isEmpty())
        return refuse(SaveFailed, {QStringLiteral("no file named")});
    const QString output = QFileInfo(path).absoluteFilePath();

    QString pattern = output;
    std::unique_ptr<QTemporaryDir> temporary;
    if (mode == Video) {
        // Said before a single frame is drawn rather than after them all.
        const bool found = m_program.contains('/') ? QFileInfo(m_program).isExecutable()
                                                   : !QStandardPaths::findExecutable(m_program).isEmpty();
        if (!found)
            return refuse(ToolMissing, {m_program});
        const QString folder = QFileInfo(output).absolutePath();
        if (!QDir().mkpath(folder) || !QFileInfo(folder).isWritable())
            return refuse(SaveFailed, {QStringLiteral("%1 can't be written to").arg(folder)});
        if (m_keepFrames) {
            const QFileInfo video(output);
            pattern = video.dir().filePath(video.completeBaseName() + ".png");
        } else {
            temporary = std::make_unique<QTemporaryDir>();
            if (!temporary->isValid())
                return refuse(SaveFailed, {temporary->errorString()});
            pattern = temporary->filePath(QStringLiteral("frame.png"));
        }
    }
    // Never over the scene's own file, whatever it is called: not the
    // video, nor any frame (a scene named shot-0002.png is frame 2 of
    // shot.png). Only names that could be it are looked at on disk.
    if (const QFileInfo sceneFile(m_scene->filePath()); !m_scene->filePath().isEmpty() && sceneFile.exists()) {
        const QString scene = sceneFile.canonicalFilePath();
        auto isScene = [&](const QString &candidate) {
            return QFileInfo(candidate).fileName() == sceneFile.fileName()
                && QFileInfo(candidate).canonicalFilePath() == scene;
        };
        bool over = mode == Video && isScene(output);
        for (int frame : frames)
            over = over || isScene(framePath(pattern, frame));
        if (over)
            return refuse(OverScene, {sceneFile.fileName()});
    }
    if (!m_writer.begin(pattern, frames))
        return refuse(SaveFailed, {m_writer.errorString()});

    // The run is on. Playback stops first, so the frame stays where the
    // run puts it, and the frame the user was at is shown again after.
    m_scene->setPlaying(false);
    m_restoreFrame = m_scene->currentFrame();
    m_mode = mode;
    m_output = output;
    m_pattern = pattern;
    m_first = first;
    m_last = last;
    m_frames = frames;
    m_waiting = -1;
    m_encodeProgress = 0;
    m_size = m_wantedSize.isEmpty() ? QSize(m_scene->renderWidth(), m_scene->renderHeight()) : m_wantedSize;
    m_background = m_scene->renderBackground();
    m_fps = m_scene->timing().fps;
    m_temporary = std::move(temporary);
    m_written.clear();
    if (!m_lastOutput.isEmpty()) {
        m_lastOutput.clear();
        emit lastOutputChanged();
    }
    m_locker = std::make_unique<QEventLoopLocker>();
    m_running = true;
    setProblem(None);
    emit runningChanged();
    emit progressChanged();
    QMetaObject::invokeMethod(this, &AnimationRender::step, Qt::QueuedConnection);
    return true;
}

void AnimationRender::setFrame(int frame) {
    m_frame = frame;
    emit frameChanged();
}

// Asks for the next frame not yet written, or ends the frames once all are.
void AnimationRender::step() {
    if (!m_running || m_waiting >= 0 || m_encoder)
        return;
    const int next = m_frames.value(m_writer.written(), -1);
    if (next < 0) {
        if (!m_writer.finish()) {
            setProblem(SaveFailed, {m_writer.errorString()});
            return end(false);
        }
        if (m_mode == Video)
            return encode();
        m_written = m_writer.writtenPaths();
        return end(true);
    }
    m_waiting = next;
    if (m_scene)
        m_scene->setCurrentFrame(next);
    setFrame(next);
    emit frameRequested(next);
}

void AnimationRender::submitFrame(int frame, const QVariant &rendered) {
    if (!m_running || frame != m_waiting)
        return;
    QImage image = rendered.value<QImage>();
    if (image.isNull())
        return failFrame(frame, RenderFailed);
    // Every frame the size the scene asks for, as F12's render is: a grab
    // on a scaled display can come back a pixel or a factor off, and a
    // video's frames must all be one size.
    if (image.size() != m_size)
        image = image.scaled(m_size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    image.setDevicePixelRatio(1);
    m_waiting = -1;
    if (!m_writer.addFrame(frame, image)) {
        setProblem(SaveFailed, {m_writer.errorString()});
        return end(false);
    }
    emit progressChanged();
    QMetaObject::invokeMethod(this, &AnimationRender::step, Qt::QueuedConnection);
}

void AnimationRender::failFrame(int frame, Problem problem, const QString &detail) {
    if (!m_running || frame != m_waiting)
        return;
    setProblem(problem, problem == RenderFailed ? QStringList{QString::number(frame), detail} : QStringList{detail});
    end(false);
}

void AnimationRender::encode() {
    m_encoder = new VideoEncoder(this);
    m_encoder->setProgram(m_program);
    // Connected before start(), which may fail at once.
    connect(m_encoder, &VideoEncoder::failed, this, [this](VideoEncoder::Problem problem, const QString &detail) {
        switch (problem) {
        case VideoEncoder::Canceled: setProblem(None); break;
        case VideoEncoder::ToolMissing: setProblem(ToolMissing, {detail}); break;
        case VideoEncoder::EncodeFailed: setProblem(EncodeFailed, {detail}); break;
        default: setProblem(VideoFailed, {detail}); break;
        }
        end(false);
    });
    connect(m_encoder, &VideoEncoder::finished, this, [this](const QString &output) {
        m_written = {output};
        if (m_keepFrames)
            m_written += m_writer.writtenPaths();
        end(true);
    });
    connect(m_encoder, &VideoEncoder::progress, this, [this](int done, int total) {
        m_encodeProgress = total > 0 ? std::clamp(double(done) / total, 0.0, 1.0) : 0;
        emit progressChanged();
    });
    EncodeSettings settings;
    settings.pattern = m_pattern;
    settings.first = m_first;
    settings.last = m_last;
    settings.fps = m_fps;
    settings.output = m_output;
    settings.background = m_background;
    // A refusal has ended the run already, the encoder gone with it.
    if (m_encoder->start(settings))
        emit encodingChanged();
}

void AnimationRender::cancel() {
    if (!m_running)
        return;
    // ffmpeg is stopped and waited for; its failed(Canceled) ends the run.
    if (m_encoder)
        return m_encoder->cancel();
    setProblem(None);
    end(false);
}

void AnimationRender::end(bool ok) {
    if (!m_running)
        return;
    // What a run that didn't finish wrote goes, a video's frames too.
    if (!ok)
        m_writer.cancel();
    if (m_encoder) {
        m_encoder->disconnect(this);
        m_encoder->deleteLater();
        m_encoder = nullptr;
        emit encodingChanged();
    }
    m_temporary.reset();
    m_waiting = -1;
    if (m_scene)
        m_scene->setCurrentFrame(m_restoreFrame);
    m_running = false;
    if (ok) {
        m_lastOutput = m_output;
        emit lastOutputChanged();
    } else {
        m_written.clear();
    }
    emit runningChanged();
    emit frameChanged();
    emit progressChanged();
    m_locker.reset();
    emit finished(ok);
}
