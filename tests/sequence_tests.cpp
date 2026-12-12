// Frame sequences and video: how a frame's file is named, the writer that
// saves a sequence as the caller renders it (exactly its range, and on
// cancel exactly its own files), and the encoder that turns a sequence into
// an MP4 with ffmpeg: its arguments, a real encode checked with ffprobe,
// odd sizes, alpha laid over the background, cancel, failures, and a
// missing tool.
//
// Nothing here needs a window: the frames are drawn in code. The encodes
// run the real ffmpeg, so these tests fail, rather than skip, without it.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>

#include "sequence.h"

namespace {

// A frame of a small animation: a square moving right over a dark ground,
// or over nothing when transparent.
QImage movingSquare(int frame, QSize size = {64, 36}, bool transparent = false) {
    QImage image(size, QImage::Format_ARGB32);
    image.fill(transparent ? QColor(Qt::transparent) : QColor(30, 30, 30));
    QPainter painter(&image);
    painter.fillRect(QRect(2 * frame % size.width(), 8, 12, 12), QColor(240, 200, 40));
    return image;
}

// Writes frames first to last of a sequence through the writer, as the app
// will.
void writeSequence(const QString &pattern, int first, int last, QSize size = {64, 36}, bool transparent = false) {
    SequenceWriter writer;
    QVERIFY2(writer.begin(pattern, first, last), qPrintable(writer.errorString()));
    for (int frame = first; frame <= last; ++frame)
        QVERIFY2(writer.addFrame(frame, movingSquare(frame, size, transparent)), qPrintable(writer.errorString()));
    QVERIFY2(writer.finish(), qPrintable(writer.errorString()));
}

QStringList entries(const QString &folder) {
    return QDir(folder).entryList(QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot, QDir::Name);
}

// What ffprobe says of the video stream, counting its frames by decoding.
QJsonObject probe(const QString &video) {
    QProcess ffprobe;
    ffprobe.start("ffprobe", {"-v", "error", "-select_streams", "v:0", "-count_frames", "-show_entries",
                              "stream=codec_name,width,height,pix_fmt,r_frame_rate,nb_read_frames", "-of", "json",
                              video});
    if (!ffprobe.waitForFinished(30000) || ffprobe.exitCode() != 0)
        return {};
    return QJsonDocument::fromJson(ffprobe.readAllStandardOutput())["streams"][0].toObject();
}

// One frame of the video decoded back to an image.
QImage decodedFrame(const QString &video, int frame, const QString &folder) {
    const QString png = folder + "/decoded.png";
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-v", "error", "-y", "-i", video, "-vf", QString("select=eq(n\\,%1)").arg(frame),
                            "-frames:v", "1", png});
    if (!ffmpeg.waitForFinished(30000) || ffmpeg.exitCode() != 0)
        return {};
    return QImage(png);
}

bool nearColour(QColor actual, QColor expected, int tolerance = 8) {
    return qAbs(actual.red() - expected.red()) <= tolerance && qAbs(actual.green() - expected.green()) <= tolerance
           && qAbs(actual.blue() - expected.blue()) <= tolerance;
}

QByteArray readAll(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void writeBytes(const QString &path, const QByteArray &data) {
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(data);
}

// Runs an encoder until it ends.
bool waitForEnd(VideoEncoder &encoder, QSignalSpy &finished, QSignalSpy &failed, int milliseconds = 60000) {
    return QTest::qWaitFor([&] { return !encoder.running() && finished.size() + failed.size() > 0; }, milliseconds);
}

} // namespace

class SequenceTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        // The encodes are the point of half these tests: without the tools
        // they fail here rather than pass by skipping.
        QVERIFY2(!QStandardPaths::findExecutable("ffmpeg").isEmpty(), "ffmpeg must be installed to test encoding");
        QVERIFY2(!QStandardPaths::findExecutable("ffprobe").isEmpty(), "ffprobe must be installed to test encoding");
    }

    void framePathNamesEachFrame_data() {
        QTest::addColumn<QString>("pattern");
        QTest::addColumn<int>("frame");
        QTest::addColumn<QString>("expected");
        QTest::newRow("png") << "/x/shot.png" << 1 << "/x/shot-0001.png";
        QTest::newRow("frame 0") << "/x/shot.png" << 0 << "/x/shot-0000.png";
        QTest::newRow("four digits") << "/x/shot.png" << 1234 << "/x/shot-1234.png";
        QTest::newRow("five digits") << "/x/shot.png" << 12345 << "/x/shot-12345.png";
        QTest::newRow("frame 100000") << "/x/shot.png" << 100000 << "/x/shot-100000.png";
        QTest::newRow("no extension") << "/x/shot" << 7 << "/x/shot-0007";
        QTest::newRow("dotted folder") << "/x.y/v1.2/shot" << 3 << "/x.y/v1.2/shot-0003";
        QTest::newRow("dotted folder and extension") << "/x.y/shot.png" << 3 << "/x.y/shot-0003.png";
        QTest::newRow("dotted name") << "/x/shot.v2.png" << 3 << "/x/shot.v2-0003.png";
        QTest::newRow("hidden name") << "/x/.shot" << 3 << "/x/.shot-0003";
        QTest::newRow("relative") << "shot.png" << 3 << "shot-0003.png";
        QTest::newRow("negative") << "/x/shot.png" << -1 << "";
    }
    void framePathNamesEachFrame() {
        QFETCH(QString, pattern);
        QFETCH(int, frame);
        QFETCH(QString, expected);
        QCOMPARE(framePath(pattern, frame), expected);
    }

    void ffmpegPatternMatchesTheNames() {
        QCOMPARE(ffmpegSequencePattern("/x/shot.png"), QString("/x/shot-%04d.png"));
        QCOMPARE(ffmpegSequencePattern("/x.y/shot"), QString("/x.y/shot-%04d"));
        // A % of the user's own is doubled, so ffmpeg reads it as itself.
        QCOMPARE(ffmpegSequencePattern("/x/100%/shot%.png"), QString("/x/100%%/shot%%-%04d.png"));
        // %04d pads to four and grows past, as framePath() does.
        QCOMPARE(QString::asprintf("/x/shot-%04d.png", 100000), framePath("/x/shot.png", 100000));
        QCOMPARE(QString::asprintf("/x/shot-%04d.png", 0), framePath("/x/shot.png", 0));
    }

    void framePathsListTheRange() {
        QCOMPARE(framePaths("/x/a.png", 9, 11), QStringList({"/x/a-0009.png", "/x/a-0010.png", "/x/a-0011.png"}));
        QCOMPARE(framePaths("/x/a.png", 5, 5), QStringList({"/x/a-0005.png"}));
        QVERIFY(framePaths("/x/a.png", 5, 4).isEmpty());
        QVERIFY(framePaths("/x/a.png", -1, 4).isEmpty());
    }

    void writerWritesExactlyTheRange() {
        QTemporaryDir dir;
        // The folder is made when it isn't there yet.
        const QString pattern = dir.path() + "/renders/shot.png";
        SequenceWriter writer;
        QSignalSpy progress(&writer, &SequenceWriter::progress);
        QSignalSpy finished(&writer, &SequenceWriter::finished);
        QVERIFY(writer.begin(pattern, 3, 6));
        QVERIFY(writer.active());
        QCOMPARE(writer.total(), 4);
        // Any order; a frame added again is written again, counted once.
        for (int frame : {5, 3, 4, 4, 6})
            QVERIFY2(writer.addFrame(frame, movingSquare(frame)), qPrintable(writer.errorString()));
        QCOMPARE(writer.written(), 4);
        QCOMPARE(progress.last(), QVariantList({4, 4}));
        QVERIFY(writer.finish());
        QCOMPARE(finished.size(), 1);
        QVERIFY(!writer.active());
        QCOMPARE(entries(dir.path() + "/renders"),
                 QStringList({"shot-0003.png", "shot-0004.png", "shot-0005.png", "shot-0006.png"}));
        const QImage back(dir.path() + "/renders/shot-0005.png");
        QCOMPARE(back.size(), QSize(64, 36));
        QCOMPARE(back.pixelColor(2 * 5 + 1, 9), QColor(240, 200, 40));
    }

    void writerRefusesFramesOutsideTheRange() {
        QTemporaryDir dir;
        SequenceWriter writer;
        QSignalSpy failed(&writer, &SequenceWriter::failed);
        QVERIFY(!writer.begin(dir.path() + "/a.png", 4, 3));
        QVERIFY(!writer.begin(dir.path() + "/a.png", -1, 3));
        QVERIFY(writer.begin(dir.path() + "/a.png", 1, 3));
        QVERIFY(!writer.addFrame(4, movingSquare(4)));
        QVERIFY(writer.errorString().contains("4"));
        QVERIFY(!writer.active());
        QVERIFY(writer.begin(dir.path() + "/a.png", 1, 3));
        QVERIFY(!writer.addFrame(1, QImage()));
        QVERIFY(writer.begin(dir.path() + "/a.png", 1, 3));
        QVERIFY(writer.addFrame(1, movingSquare(1)));
        QVERIFY(writer.addFrame(3, movingSquare(3)));
        // A gap is a failure, naming the frame that was never written.
        QVERIFY(!writer.finish());
        QVERIFY2(writer.errorString().contains("Frame 2"), qPrintable(writer.errorString()));
        QCOMPARE(failed.size(), 5);
        QVERIFY(entries(dir.path()).size() == 2);
    }

    void writerCancelRemovesOnlyItsOwnFiles() {
        QTemporaryDir dir;
        // Someone else's files beside it, one a frame outside the range and
        // one a frame inside it that the run overwrites.
        writeBytes(dir.path() + "/notes.txt", "keep");
        writeBytes(dir.path() + "/shot-0009.png", "older frame, not this run's");
        writeBytes(dir.path() + "/other-0002.png", "another sequence");
        writeBytes(dir.path() + "/shot-0002.png", "old take");
        SequenceWriter writer;
        QVERIFY(writer.begin(dir.path() + "/shot.png", 1, 4));
        QVERIFY(writer.addFrame(1, movingSquare(1)));
        QVERIFY(writer.addFrame(2, movingSquare(2)));
        QCOMPARE(writer.writtenPaths(), QStringList({dir.path() + "/shot-0001.png", dir.path() + "/shot-0002.png"}));
        writer.cancel();
        QVERIFY(!writer.active());
        QCOMPARE(writer.written(), 0);
        QCOMPARE(entries(dir.path()), QStringList({"notes.txt", "other-0002.png", "shot-0009.png"}));
        QCOMPARE(readAll(dir.path() + "/shot-0009.png"), QByteArray("older frame, not this run's"));
        // Canceling again, or with nothing begun, does nothing.
        writer.cancel();
        SequenceWriter idle;
        idle.cancel();
        QCOMPARE(entries(dir.path()).size(), 3);
    }

    void writerReportsAnUnwritableFolder() {
        QTemporaryDir dir;
        const QString locked = dir.path() + "/locked";
        QVERIFY(QDir().mkpath(locked));
        QVERIFY(QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        SequenceWriter writer;
        QSignalSpy failed(&writer, &SequenceWriter::failed);
        QVERIFY(!writer.begin(locked + "/shot.png", 1, 3));
        QCOMPARE(failed.size(), 1);
        QVERIFY2(writer.errorString().contains(locked), qPrintable(writer.errorString()));
        // A folder that becomes unwritable midway fails the frame, naming it.
        const QString later = dir.path() + "/later";
        QVERIFY(writer.begin(later + "/shot.png", 1, 3));
        QVERIFY(writer.addFrame(1, movingSquare(1)));
        QVERIFY(QFile::setPermissions(later, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        QVERIFY(!writer.addFrame(2, movingSquare(2)));
        QVERIFY2(writer.errorString().contains("shot-0002.png"), qPrintable(writer.errorString()));
        QVERIFY(!writer.active());
        QFile::setPermissions(locked, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QFile::setPermissions(later, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QCOMPARE(entries(later), QStringList({"shot-0001.png"}));
    }

    void encoderArgumentsAreExact() {
        EncodeSettings settings;
        settings.pattern = "/x/shot.png";
        settings.first = 5;
        settings.last = 28;
        settings.fps = 30;
        settings.output = "/x/shot.mp4";
        settings.background = QColor("#3366cc");
        const QStringList expected{
            "-hide_banner", "-nostdin", "-loglevel", "error", "-nostats", "-progress", "pipe:1", "-xerror", "-y",
            "-framerate", "30", "-start_number", "5", "-f", "image2", "-i", "/x/shot-%04d.png", "-filter_complex",
            "color=c=0x3366cc:s=64x36:r=30[background];"
            "[background][0:v]overlay=x=0:y=0:shortest=1:format=rgb,"
            "scale=out_color_matrix=bt709:out_range=tv,format=yuv420p",
            "-frames:v", "24", "-c:v", "libx264", "-pix_fmt", "yuv420p", "-colorspace", "bt709",
            "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv", "-movflags", "+faststart", "-f", "mp4",
            "/x/.shot.mp4-part"};
        QCOMPARE(ffmpegArguments(settings, {64, 36}, "/x/.shot.mp4-part"), expected);
        // An odd size gets a background a pixel bigger, never a scaled frame.
        const QStringList odd = ffmpegArguments(settings, {65, 37}, "/x/t");
        QVERIFY(odd.join(' ').contains("s=66x38"));
        // Its one scale filter converts the colours and sets no size.
        QCOMPARE(odd.join(' ').count("scale="), 1);
        QVERIFY(odd.join(' ').contains("scale=out_color_matrix=bt709:out_range=tv,format"));
    }

    void encodesASequence() {
        QTemporaryDir dir;
        const QString pattern = dir.path() + "/shot.png";
        writeSequence(pattern, 1, 24);
        VideoEncoder encoder;
        QSignalSpy finished(&encoder, &VideoEncoder::finished);
        QSignalSpy failed(&encoder, &VideoEncoder::failed);
        QSignalSpy progress(&encoder, &VideoEncoder::progress);
        EncodeSettings settings{pattern, 1, 24, 24, dir.path() + "/shot.mp4", Qt::black};
        QVERIFY(encoder.start(settings));
        QVERIFY(encoder.running());
        QVERIFY(waitForEnd(encoder, finished, failed));
        QVERIFY2(failed.isEmpty(), qPrintable(encoder.detail()));
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.first().first().toString(), settings.output);
        QCOMPARE(encoder.problem(), VideoEncoder::None);
        QCOMPARE(progress.last(), QVariantList({24, 24}));
        const QJsonObject stream = probe(settings.output);
        QCOMPARE(stream["codec_name"].toString(), QString("h264"));
        QCOMPARE(stream["nb_read_frames"].toString(), QString("24"));
        QCOMPARE(stream["r_frame_rate"].toString(), QString("24/1"));
        QCOMPARE(stream["width"].toInt(), 64);
        QCOMPARE(stream["height"].toInt(), 36);
        QCOMPARE(stream["pix_fmt"].toString(), QString("yuv420p"));
        // Nothing but the frames and the video is left beside them.
        QStringList expected;
        for (int frame = 1; frame <= 24; ++frame)
            expected << QFileInfo(framePath(pattern, frame)).fileName();
        expected << "shot.mp4";
        expected.sort();
        QCOMPARE(entries(dir.path()), expected);
        // The video can be read as any new file here can, though ffmpeg
        // wrote it under a private temporary name.
        QFile plain(dir.path() + "/plain");
        QVERIFY(plain.open(QIODevice::WriteOnly));
        plain.close();
        QCOMPARE(QFile::permissions(settings.output), QFile::permissions(plain.fileName()));
        QFile::remove(plain.fileName());
        // The square moved: frame 20 has it where frame 1 doesn't.
        QTemporaryDir decoded;
        const QImage last = decodedFrame(settings.output, 19, decoded.path());
        QVERIFY(nearColour(last.pixelColor(2 * 20 + 6, 14), QColor(240, 200, 40), 24));
    }

    void encodesAnOddSizeByPadding() {
        QTemporaryDir dir;
        const QString pattern = dir.path() + "/odd.png";
        writeSequence(pattern, 0, 5, {65, 37});
        EncodeSettings settings{pattern, 0, 5, 12, dir.path() + "/odd.mp4", QColor("#ff0000")};
        VideoEncoder::Problem problem = VideoEncoder::Canceled;
        QString detail;
        QVERIFY2(encodeImagesBlocking(settings, &problem, &detail), qPrintable(detail));
        QCOMPARE(problem, VideoEncoder::None);
        const QJsonObject stream = probe(settings.output);
        QCOMPARE(stream["width"].toInt(), 66);
        QCOMPARE(stream["height"].toInt(), 38);
        QCOMPARE(stream["nb_read_frames"].toString(), QString("6"));
        QCOMPARE(stream["r_frame_rate"].toString(), QString("12/1"));
        // The frame is at the top left as it was; the added column and row
        // are the background. Colour is sampled away from the edge between
        // them, which the chroma subsampling blurs.
        QTemporaryDir decoded;
        const QImage image = decodedFrame(settings.output, 0, decoded.path());
        QCOMPARE(image.size(), QSize(66, 38));
        QVERIFY(nearColour(image.pixelColor(40, 30), QColor(30, 30, 30)));
    }

    void transparentFramesLieOnTheBackground() {
        QTemporaryDir dir;
        const QString pattern = dir.path() + "/alpha.png";
        writeSequence(pattern, 1, 4, {64, 36}, true);
        const QColor background("#3366cc");
        EncodeSettings settings{pattern, 1, 4, 24, dir.path() + "/alpha.mp4", background};
        VideoEncoder::Problem problem = VideoEncoder::Canceled;
        QString detail;
        QVERIFY2(encodeImagesBlocking(settings, &problem, &detail), qPrintable(detail));
        const QImage image = decodedFrame(settings.output, 0, dir.path());
        QVERIFY(!image.isNull());
        const QColor clear = image.pixelColor(40, 28);
        QVERIFY2(nearColour(clear, background), qPrintable(clear.name()));
        // The opaque square keeps its own colour.
        const QColor square = image.pixelColor(2 * 1 + 6, 14);
        QVERIFY2(nearColour(square, QColor(240, 200, 40), 16), qPrintable(square.name()));
    }

    void cancelLeavesNoFile() {
        QTemporaryDir dir;
        // Noise is slow to encode, so there is time to cancel midway; one
        // frame linked many times is quick to make and takes no room.
        QImage noise(640, 360, QImage::Format_RGB32);
        quint32 seed = 1;
        for (int y = 0; y < noise.height(); ++y) {
            auto *line = reinterpret_cast<quint32 *>(noise.scanLine(y));
            for (int x = 0; x < noise.width(); ++x)
                line[x] = (seed = seed * 1664525u + 1013904223u) | 0xff000000u;
        }
        const QString pattern = dir.path() + "/noise.png";
        QVERIFY(noise.save(framePath(pattern, 1)));
        for (int frame = 2; frame <= 2000; ++frame)
            QVERIFY(QFile::link(framePath(pattern, 1), framePath(pattern, frame)));
        const QString output = dir.path() + "/out/noise.mp4";
        VideoEncoder encoder;
        QSignalSpy finished(&encoder, &VideoEncoder::finished);
        QSignalSpy failed(&encoder, &VideoEncoder::failed);
        QVERIFY(encoder.start({pattern, 1, 2000, 24, output, Qt::black}));
        // The temporary file is there while ffmpeg writes.
        QCOMPARE(entries(dir.path() + "/out").size(), 1);
        // Canceled once ffmpeg says it has encoded some, and before all.
        QVERIFY(QTest::qWaitFor([&] { return encoder.framesDone() > 0 || !encoder.running(); }, 30000));
        QVERIFY2(encoder.running(), "the encode ended before it could be canceled");
        QVERIFY(encoder.framesDone() < 2000);
        encoder.cancel();
        QVERIFY(waitForEnd(encoder, finished, failed));
        QCOMPARE(finished.size(), 0);
        QCOMPARE(failed.size(), 1);
        QCOMPARE(failed.first().first().value<VideoEncoder::Problem>(), VideoEncoder::Canceled);
        QCOMPARE(encoder.problem(), VideoEncoder::Canceled);
        QVERIFY(entries(dir.path() + "/out").isEmpty());
        // An encoder destroyed while it runs leaves nothing behind either.
        {
            VideoEncoder doomed;
            QVERIFY(doomed.start({pattern, 1, 2000, 24, output, Qt::black}));
            QCOMPARE(entries(dir.path() + "/out").size(), 1);
        }
        QVERIFY(entries(dir.path() + "/out").isEmpty());
    }

    void aCorruptFrameFailsWithFfmpegsWords() {
        QTemporaryDir dir;
        const QString pattern = dir.path() + "/shot.png";
        writeSequence(pattern, 1, 8);
        // The middle of a PNG cut off: its header still reads, its data not.
        writeBytes(framePath(pattern, 5), readAll(framePath(pattern, 5)).left(60));
        const QString output = dir.path() + "/shot.mp4";
        writeBytes(output, "a good video from before");
        EncodeSettings settings{pattern, 1, 8, 24, output, Qt::black};
        VideoEncoder::Problem problem = VideoEncoder::None;
        QString detail;
        QVERIFY(!encodeImagesBlocking(settings, &problem, &detail));
        QCOMPARE(problem, VideoEncoder::EncodeFailed);
        QVERIFY2(!detail.isEmpty() && detail.size() < 4000, qPrintable(detail));
        QVERIFY2(detail.contains("Invalid data") || detail.contains("rror"), qPrintable(detail));
        QCOMPARE(readAll(output), QByteArray("a good video from before"));
        QCOMPARE(entries(dir.path()).filter(".part").size(), 0);
    }

    void aMissingFrameIsNamed() {
        QTemporaryDir dir;
        const QString pattern = dir.path() + "/shot.png";
        writeSequence(pattern, 1, 8);
        QVERIFY(QFile::remove(framePath(pattern, 6)));
        const QString output = dir.path() + "/shot.mp4";
        writeBytes(output, "a good video from before");
        VideoEncoder encoder;
        QSignalSpy failed(&encoder, &VideoEncoder::failed);
        QVERIFY(!encoder.start({pattern, 1, 8, 24, output, Qt::black}));
        QCOMPARE(failed.size(), 1);
        QCOMPARE(encoder.problem(), VideoEncoder::MissingFrame);
        QCOMPARE(encoder.detail(), framePath(pattern, 6));
        QVERIFY(!encoder.running());
        QCOMPARE(readAll(output), QByteArray("a good video from before"));
        QCOMPARE(entries(dir.path()).filter(".part").size(), 0);
    }

    void aMissingToolIsReported() {
        QTemporaryDir dir;
        const QString pattern = dir.path() + "/shot.png";
        writeSequence(pattern, 1, 2);
        const QString output = dir.path() + "/shot.mp4";
        VideoEncoder encoder;
        QCOMPARE(encoder.program(), QString("ffmpeg"));
        encoder.setProgram(dir.path() + "/no-such-ffmpeg");
        QSignalSpy failed(&encoder, &VideoEncoder::failed);
        QVERIFY(!encoder.start({pattern, 1, 2, 24, output, Qt::black}));
        QCOMPARE(failed.size(), 1);
        QCOMPARE(encoder.problem(), VideoEncoder::ToolMissing);
        QCOMPARE(encoder.detail(), dir.path() + "/no-such-ffmpeg");
        // Not on PATH either, by name.
        VideoEncoder::Problem problem = VideoEncoder::None;
        QString detail;
        QVERIFY(!encodeImagesBlocking({pattern, 1, 2, 24, output, Qt::black}, &problem, &detail, {},
                                      "omablend-no-such-ffmpeg"));
        QCOMPARE(problem, VideoEncoder::ToolMissing);
        QCOMPARE(detail, QString("omablend-no-such-ffmpeg"));
        QVERIFY(!QFile::exists(output));
    }

    void aFailedEncodeKeepsTheOldVideo() {
        // A video encoded well, then one that fails over it: the first stays.
        QTemporaryDir dir;
        const QString pattern = dir.path() + "/shot.png";
        writeSequence(pattern, 1, 4);
        const QString output = dir.path() + "/shot.mp4";
        QString detail;
        VideoEncoder::Problem problem = VideoEncoder::None;
        int lastDone = 0;
        QVERIFY2(encodeImagesBlocking({pattern, 1, 4, 24, output, Qt::black}, &problem, &detail,
                                      [&](int done, int total) {
                                          QCOMPARE(total, 4);
                                          lastDone = done;
                                      }),
                 qPrintable(detail));
        QCOMPARE(lastDone, 4);
        const QByteArray good = readAll(output);
        QVERIFY(!good.isEmpty());
        writeBytes(framePath(pattern, 3), "not a png at all, though its name says so");
        QVERIFY(!encodeImagesBlocking({pattern, 1, 4, 24, output, Qt::black}, &problem, &detail));
        QCOMPARE(problem, VideoEncoder::EncodeFailed);
        QCOMPARE(readAll(output), good);
        // And a re-encode replaces it whole.
        writeSequence(pattern, 1, 4, {32, 18});
        QVERIFY2(encodeImagesBlocking({pattern, 1, 4, 24, output, Qt::black}, &problem, &detail), qPrintable(detail));
        QCOMPARE(probe(output)["width"].toInt(), 32);
    }

    void badSettingsAreRefused() {
        QTemporaryDir dir;
        VideoEncoder encoder;
        QVERIFY(!encoder.start({dir.path() + "/a.png", 3, 2, 24, dir.path() + "/a.mp4", Qt::black}));
        QCOMPARE(encoder.problem(), VideoEncoder::BadSettings);
        QVERIFY(!encoder.start({dir.path() + "/a.png", 1, 2, 0, dir.path() + "/a.mp4", Qt::black}));
        QCOMPARE(encoder.problem(), VideoEncoder::BadSettings);
        QVERIFY(!encoder.start({dir.path() + "/a.png", 1, 2, 24, QString(), Qt::black}));
        QCOMPARE(encoder.problem(), VideoEncoder::BadSettings);
        // A first frame that isn't an image can't give the video its size.
        writeBytes(dir.path() + "/a-0001.png", "nonsense");
        writeBytes(dir.path() + "/a-0002.png", "nonsense");
        QVERIFY(!encoder.start({dir.path() + "/a.png", 1, 2, 24, dir.path() + "/a.mp4", Qt::black}));
        QCOMPARE(encoder.problem(), VideoEncoder::BadFrame);
        QCOMPARE(encoder.detail(), dir.path() + "/a-0001.png");
    }
};

QTEST_MAIN(SequenceTests)
#include "sequence_tests.moc"
