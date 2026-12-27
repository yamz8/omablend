#include "sequence.h"

#include <QDir>
#include <QEventLoop>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <functional>
#include <numeric>
#include <sys/stat.h>

namespace {
// The pattern cut where the number goes: everything before the extension's
// dot, and the dot and extension (or nothing). Only the file name's own
// dot counts, so a dotted folder keeps its name, and a leading dot is a
// hidden file's name rather than an extension.
std::pair<QString, QString> splitPattern(const QString &pattern) {
    const qsizetype slash = pattern.lastIndexOf('/');
    const qsizetype dot = pattern.lastIndexOf('.');
    if (dot <= slash + 1)
        return {pattern, QString()};
    return {pattern.left(dot), pattern.mid(dot)};
}

// The frame number as ffmpeg's %04d writes it.
QString frameNumber(int frame) {
    return QString::number(frame).rightJustified(4, '0');
}

// The last lines a tool wrote, for a failure that has nothing better to say.
QString tail(const QByteArray &output, int lines = 12) {
    QStringList all = QString::fromUtf8(output).trimmed().split('\n', Qt::SkipEmptyParts);
    if (all.size() > lines)
        all = all.mid(all.size() - lines);
    for (QString &line : all)
        line = line.trimmed();
    return all.join('\n');
}

// What a file made here gets: read and write for all, less the umask.
QFileDevice::Permissions newFilePermissions() {
    const mode_t mask = ::umask(0);
    ::umask(mask);
    const mode_t mode = 0666 & ~mask;
    QFileDevice::Permissions permissions;
    const std::pair<mode_t, QFileDevice::Permissions> bits[] = {
        {S_IRUSR, QFileDevice::ReadOwner | QFileDevice::ReadUser},
        {S_IWUSR, QFileDevice::WriteOwner | QFileDevice::WriteUser},
        {S_IRGRP, QFileDevice::ReadGroup}, {S_IWGRP, QFileDevice::WriteGroup},
        {S_IROTH, QFileDevice::ReadOther}, {S_IWOTH, QFileDevice::WriteOther}};
    for (const auto &[bit, permission] : bits)
        if (mode & bit)
            permissions |= permission;
    return permissions;
}

// "ffmpeg" is looked for on PATH; a path is taken as it is, if it runs.
QString findProgram(const QString &program) {
    if (program.contains('/')) {
        const QFileInfo info(program);
        return info.isFile() && info.isExecutable() ? info.absoluteFilePath() : QString();
    }
    return QStandardPaths::findExecutable(program);
}
} // namespace

QString framePath(const QString &pattern, int frame) {
    if (frame < 0 || pattern.isEmpty())
        return {};
    const auto [stem, extension] = splitPattern(pattern);
    return stem + '-' + frameNumber(frame) + extension;
}

bool framesOverwriteScene(const QString &pattern, const QList<int> &frames, const QString &scenePath) {
    const QString scene = QFileInfo(scenePath).canonicalFilePath();
    if (scene.isEmpty())
        return false;
    // A link can have any name. Check the whole run before writing frame one.
    return std::any_of(frames.cbegin(), frames.cend(), [&](int frame) {
        return QFileInfo(framePath(pattern, frame)).canonicalFilePath() == scene;
    });
}

QString ffmpegSequencePattern(const QString &pattern) {
    if (pattern.isEmpty())
        return {};
    auto [stem, extension] = splitPattern(pattern);
    return stem.replace('%', "%%") + "-%04d" + extension.replace('%', "%%");
}

QStringList framePaths(const QString &pattern, int first, int last) {
    QStringList paths;
    if (first < 0 || last < first || pattern.isEmpty())
        return paths;
    paths.reserve(last - first + 1);
    for (int frame = first; frame <= last; ++frame)
        paths << framePath(pattern, frame);
    return paths;
}

// --- SequenceWriter ---

SequenceWriter::SequenceWriter(QObject *parent) : QObject(parent) {}

bool SequenceWriter::fail(const QString &reason) {
    m_error = reason;
    setActive(false);
    emit failed(reason);
    return false;
}

void SequenceWriter::setActive(bool active) {
    if (m_active == active)
        return;
    m_active = active;
    emit activeChanged();
}

bool SequenceWriter::begin(const QString &pattern, int first, int last) {
    QList<int> frames;
    if (first >= 0 && last >= first) {
        frames.resize(last - first + 1);
        std::iota(frames.begin(), frames.end(), first);
    } else if (!pattern.isEmpty()) {
        forget(pattern, {});
        return fail(QString("Frames %1 to %2 are not a range.").arg(first).arg(last));
    }
    return begin(pattern, frames);
}

// A new run forgets the last one's files: they are its result now.
void SequenceWriter::forget(const QString &pattern, const QList<int> &frames) {
    m_written.clear();
    m_order.clear();
    m_error.clear();
    m_pattern = pattern;
    m_frames = frames;
}

bool SequenceWriter::begin(const QString &pattern, const QList<int> &frames) {
    forget(pattern, frames);
    if (pattern.isEmpty())
        return fail(QString("No file name for the frames."));
    if (frames.isEmpty() || frames.first() < 0 || std::adjacent_find(frames.begin(), frames.end(), std::greater_equal<int>()) != frames.end())
        return fail(QString("The frames to write are not in order."));
    const QString folder = QFileInfo(pattern).absolutePath();
    if (!QDir().mkpath(folder))
        return fail(QString("Couldn't make the folder %1.").arg(folder));
    const QFileInfo info(folder);
    if (!info.isDir() || !info.isWritable())
        return fail(QString("The folder %1 can't be written to.").arg(folder));
    setActive(true);
    emit progress(0, total());
    return true;
}

bool SequenceWriter::addFrame(int frame, const QImage &image) {
    if (!m_active)
        return fail(QString("No sequence is being written."));
    if (!std::binary_search(m_frames.cbegin(), m_frames.cend(), frame))
        return fail(QString("Frame %1 is outside %2 to %3.").arg(frame).arg(first()).arg(last()));
    if (image.isNull())
        return fail(QString("Frame %1 has no image.").arg(frame));
    const QString path = framePath(m_pattern, frame);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly))
        return fail(QString("Couldn't write %1: %2").arg(path, file.errorString()));
    QImageWriter writer(&file, "png");
    if (!writer.write(image)) {
        file.cancelWriting();
        return fail(QString("Couldn't write %1: %2").arg(path, writer.errorString()));
    }
    if (!file.commit())
        return fail(QString("Couldn't write %1: %2").arg(path, file.errorString()));
    if (!m_written.contains(frame)) {
        m_written.insert(frame);
        m_order << path;
    }
    emit progress(written(), total());
    return true;
}

bool SequenceWriter::finish() {
    if (!m_active)
        return fail(QString("No sequence is being written."));
    for (int frame : std::as_const(m_frames))
        if (!m_written.contains(frame))
            return fail(QString("Frame %1 was never written.").arg(frame));
    setActive(false);
    emit finished();
    return true;
}

void SequenceWriter::cancel() {
    for (const QString &path : std::as_const(m_order))
        QFile::remove(path);
    m_written.clear();
    m_order.clear();
    setActive(false);
    emit progress(0, total());
}

// --- ffmpeg ---

QStringList ffmpegArguments(const EncodeSettings &settings, const QSize &frameSize, const QString &writeTo) {
    // yuv420p halves the colour resolution both ways, so the picture must
    // be even; the background picture rounds up and the frame sits at its
    // top left.
    const int width = frameSize.width() + frameSize.width() % 2;
    const int height = frameSize.height() + frameSize.height() % 2;
    const QColor background = settings.background.isValid() ? settings.background : QColor(Qt::black);
    const QString colour = "0x" + background.name(QColor::HexRgb).mid(1);
    const QString filter = QString("color=c=%1:s=%2x%3:r=%4[background];"
                                   "[background][0:v]overlay=x=0:y=0:shortest=1:format=rgb,"
                                   "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p")
                               .arg(colour)
                               .arg(width)
                               .arg(height)
                               .arg(settings.fps);
    const int frames = settings.last - settings.first + 1;
    return {"-hide_banner",
            "-nostdin",
            "-loglevel", "error",
            "-nostats",
            "-progress", "pipe:1",
            "-xerror",
            "-y",
            "-framerate", QString::number(settings.fps),
            "-start_number", QString::number(settings.first),
            "-f", "image2",
            "-i", ffmpegSequencePattern(QFileInfo(settings.pattern).absoluteFilePath()),
            "-filter_complex", filter,
            "-frames:v", QString::number(frames),
            "-c:v", "libx264",
            "-pix_fmt", "yuv420p",
            "-colorspace", "bt709",
            "-color_primaries", "bt709",
            "-color_trc", "bt709",
            "-color_range", "tv",
            "-movflags", "+faststart",
            "-f", "mp4",
            writeTo};
}

// --- VideoEncoder ---

VideoEncoder::VideoEncoder(QObject *parent) : QObject(parent) {}

VideoEncoder::~VideoEncoder() {
    // Nobody is left to hear how it ended, so it just stops. The process
    // is killed and left to delete itself once it has exited, rather than
    // waited for here, which could hold up the window.
    if (m_process) {
        m_process->disconnect(this);
        m_process->setParent(nullptr);
        connect(m_process, &QProcess::finished, m_process, &QObject::deleteLater);
        m_process->kill();
        m_process = nullptr;
    }
    // A killed ffmpeg never writes again, so its file can go now.
    if (!m_temporary.isEmpty())
        QFile::remove(m_temporary);
}

void VideoEncoder::setProgram(const QString &program) {
    if (m_program == program)
        return;
    m_program = program;
    emit programChanged();
}

bool VideoEncoder::refuse(Problem problem, const QString &detail) {
    m_problem = problem;
    m_detail = detail;
    emit failed(problem, detail);
    return false;
}

bool VideoEncoder::start(const EncodeSettings &settings) {
    if (m_process)
        return refuse(BadSettings, QStringLiteral("An encode is already running."));
    m_problem = None;
    m_detail.clear();
    m_settings = settings;
    m_framesDone = 0;
    m_framesTotal = 0;
    m_canceled = false;
    m_stdout.clear();
    m_stderr.clear();
    if (settings.pattern.isEmpty() || settings.output.isEmpty())
        return refuse(BadSettings, QStringLiteral("No frames or no output named."));
    if (settings.first < 0 || settings.last < settings.first)
        return refuse(BadSettings, QString("Frames %1 to %2 are not a range.").arg(settings.first).arg(settings.last));
    if (settings.fps < 1)
        return refuse(BadSettings, QString("%1 frames a second is too few.").arg(settings.fps));
    // A missing tool is said as such, before anything else is looked at.
    const QString program = findProgram(m_program);
    if (program.isEmpty())
        return refuse(ToolMissing, m_program);
    // ffmpeg would stop quietly at a gap and make a shorter video, so every
    // frame is looked for first.
    for (const QString &path : framePaths(settings.pattern, settings.first, settings.last))
        if (!QFileInfo(path).isFile())
            return refuse(MissingFrame, path);
    const QString firstFrame = framePath(settings.pattern, settings.first);
    const QSize size = QImageReader(firstFrame).size();
    if (!size.isValid() || size.isEmpty())
        return refuse(BadFrame, firstFrame);

    const QFileInfo output(settings.output);
    if (!QDir().mkpath(output.absolutePath()))
        return refuse(WriteFailed, QString("Couldn't make the folder %1.").arg(output.absolutePath()));
    // Hidden and beside the output, so the rename is on one file system
    // and a file manager doesn't show a half-written video.
    QTemporaryFile temporary(output.absolutePath() + "/." + output.fileName() + "-XXXXXX.part");
    temporary.setAutoRemove(false);
    if (!temporary.open())
        return refuse(WriteFailed, temporary.errorString());
    m_temporary = temporary.fileName();
    temporary.close();

    m_framesTotal = settings.last - settings.first + 1;
    m_process = new QProcess(this);
    m_process->setProgram(program);
    m_process->setArguments(ffmpegArguments(settings, size, m_temporary));
    connect(m_process, &QProcess::readyReadStandardOutput, this, &VideoEncoder::readProgress);
    connect(m_process, &QProcess::readyReadStandardError, this,
            [this] { m_stderr += m_process->readAllStandardError(); });
    connect(m_process, &QProcess::finished, this, &VideoEncoder::processFinished);
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        // Only a failure to start never reaches finished.
        if (error == QProcess::FailedToStart)
            end(m_canceled ? Canceled : ToolMissing, m_program);
    });
    m_locker = std::make_unique<QEventLoopLocker>();
    emit runningChanged();
    emit progress(0, m_framesTotal);
    m_process->start();
    return true;
}

void VideoEncoder::cancel() {
    if (!m_process || m_canceled)
        return;
    m_canceled = true;
    m_process->kill();
}

void VideoEncoder::readProgress() {
    m_stdout += m_process->readAllStandardOutput();
    // -progress writes blocks of key=value lines; only whole lines count.
    const qsizetype end = m_stdout.lastIndexOf('\n');
    if (end < 0)
        return;
    const QList<QByteArray> lines = m_stdout.left(end).split('\n');
    m_stdout.remove(0, end + 1);
    int done = m_framesDone;
    for (const QByteArray &line : lines)
        if (line.startsWith("frame="))
            done = line.mid(6).trimmed().toInt();
    if (done != m_framesDone) {
        m_framesDone = done;
        emit progress(m_framesDone, m_framesTotal);
    }
}

void VideoEncoder::processFinished(int exitCode, QProcess::ExitStatus status) {
    m_stderr += m_process->readAllStandardError();
    if (m_process->bytesAvailable() || !m_stdout.isEmpty()) {
        readProgress();
        if (!m_stdout.isEmpty()) {
            m_stdout += '\n';
            readProgress();
        }
    }
    if (m_canceled)
        return end(Canceled, {});
    if (status != QProcess::NormalExit || exitCode != 0) {
        const QString said = tail(m_stderr);
        return end(EncodeFailed, said.isEmpty() ? QString("%1 exited with code %2.").arg(m_program).arg(exitCode) : said);
    }
    // ffmpeg can end well having encoded fewer frames than asked, if the
    // input ran short; that video isn't the sequence.
    if (m_framesDone != m_framesTotal) {
        const QString said = tail(m_stderr);
        return end(EncodeFailed, QString("ffmpeg encoded %1 of %2 frames.").arg(m_framesDone).arg(m_framesTotal)
                                     + (said.isEmpty() ? QString() : '\n' + said));
    }
    // The temporary file was made private; the video gets the permissions
    // of the one it replaces, or those of any new file here.
    QFile::setPermissions(m_temporary, QFileInfo::exists(m_settings.output)
                                           ? QFile::permissions(m_settings.output)
                                           : newFilePermissions());
    // rename(2) replaces the output in one step, so there is never a moment
    // without a whole file under its name.
    if (std::rename(QFile::encodeName(m_temporary).constData(), QFile::encodeName(m_settings.output).constData()) != 0)
        return end(WriteFailed, QString::fromLocal8Bit(std::strerror(errno)));
    m_temporary.clear();
    end(None, {});
}

void VideoEncoder::end(Problem problem, const QString &detail) {
    if (m_process) {
        m_process->disconnect(this);
        m_process->deleteLater();
        m_process = nullptr;
    }
    if (!m_temporary.isEmpty()) {
        QFile::remove(m_temporary);
        m_temporary.clear();
    }
    m_problem = problem;
    m_detail = detail;
    m_canceled = false;
    // Let go of the application only after the last signal, so a listener
    // still runs before a closed window's app can quit.
    std::unique_ptr<QEventLoopLocker> locker = std::move(m_locker);
    emit runningChanged();
    if (problem == None)
        emit finished(m_settings.output);
    else
        emit failed(problem, detail);
}

bool encodeImagesBlocking(const EncodeSettings &settings, VideoEncoder::Problem *problem, QString *detail,
                          const std::function<void(int, int)> &progress, const QString &program) {
    VideoEncoder encoder;
    encoder.setProgram(program);
    QEventLoop loop;
    bool done = false;
    QObject::connect(&encoder, &VideoEncoder::finished, &loop, [&] {
        done = true;
        loop.quit();
    });
    QObject::connect(&encoder, &VideoEncoder::failed, &loop, [&] {
        done = true;
        loop.quit();
    });
    if (progress)
        QObject::connect(&encoder, &VideoEncoder::progress, &loop, progress);
    if (encoder.start(settings) && !done)
        loop.exec();
    if (problem)
        *problem = encoder.problem();
    if (detail)
        *detail = encoder.detail();
    return encoder.problem() == VideoEncoder::None;
}
