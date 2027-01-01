// The environment that lights a scene all round (environment.h and
// envprobe.h): its field in the file, the probe baked for a sky or an
// image and the cache that keeps it, the sky's numbers, and the field
// through edit, describe and the window's Backend.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuaternion>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "describe.h"
#include "environment.h"
#include "envprobe.h"
#include "scenefile.h"
#include "sceneops.h"
#include "studioprobe.h"

namespace {
QByteArray sceneWith(const QJsonValue &environment) {
    QJsonObject root{{"format", "omablend"},
                     {"version", 2},
                     {"objects", QJsonArray{QJsonObject{{"name", "Cube"},
                                                        {"kind", "cube"},
                                                        {"position", QJsonArray{0, 0.5, 0}},
                                                        {"rotation", QJsonArray{0, 0, 0}},
                                                        {"scale", QJsonArray{1, 1, 1}},
                                                        {"color", "#b8bcc4"}}}}};
    if (!environment.isUndefined())
        root.insert("environment", environment);
    return QJsonDocument(root).toJson();
}

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QByteArray rgbe(const QVector3D &c) {
    const float largest = std::max({c.x(), c.y(), c.z()});
    if (largest < 1e-32f)
        return QByteArray(4, '\0');
    int exponent;
    std::frexp(largest, &exponent);
    const float scale = 256.0f / std::ldexp(1.0f, exponent);
    QByteArray out;
    out.append(char(uchar(std::min(255.0f, c.x() * scale))));
    out.append(char(uchar(std::min(255.0f, c.y() * scale))));
    out.append(char(uchar(std::min(255.0f, c.z() * scale))));
    out.append(char(uchar(exponent + 128)));
    return out;
}

// A Radiance file of width by height, flat or run-length encoded as most
// tools write it, each pixel what colour gives for its column and row.
QByteArray hdrFile(int width, int height, const std::function<QVector3D(int, int)> &colour, bool encoded) {
    QByteArray data = "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " + QByteArray::number(height) + " +X "
                    + QByteArray::number(width) + "\n";
    for (int y = 0; y < height; ++y) {
        QByteArray row;
        for (int x = 0; x < width; ++x)
            row += rgbe(colour(x, y));
        if (!encoded) {
            data += row;
            continue;
        }
        data += char(2), data += char(2), data += char(width >> 8), data += char(width & 0xff);
        for (int channel = 0; channel < 4; ++channel) {
            // Runs of equal bytes as runs, the rest in literal stretches.
            int x = 0;
            while (x < width) {
                int run = 1;
                while (x + run < width && run < 127 && row[(x + run) * 4 + channel] == row[x * 4 + channel])
                    ++run;
                if (run > 2) {
                    data += char(128 + run), data += row[x * 4 + channel];
                    x += run;
                    continue;
                }
                int count = 0;
                while (x + count < width && count < 128) {
                    const int at = x + count;
                    if (at + 2 < width && row[at * 4 + channel] == row[(at + 1) * 4 + channel]
                        && row[at * 4 + channel] == row[(at + 2) * 4 + channel])
                        break;
                    ++count;
                }
                data += char(count);
                for (int i = 0; i < count; ++i)
                    data += row[(x + i) * 4 + channel];
                x += count;
            }
        }
    }
    return data;
}

float luminance(const QVector3D &c) { return 0.2126f * c.x() + 0.7152f * c.y() + 0.0722f * c.z(); }

Backend *opened(const QString &path) {
    auto *backend = new Backend;
    if (!backend->open(path)) {
        qWarning() << backend->error();
        delete backend;
        return nullptr;
    }
    return backend;
}

bool edit(Backend &backend, const QByteArray &json, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, QJsonDocument::fromJson(json).array(), &results, &why, &failedAt);
    if (error)
        *error = why;
    return ok;
}
} // namespace

class EnvironmentTests : public QObject {
    Q_OBJECT

private:
    QTemporaryDir m_cache;

private slots:
    void initTestCase() {
        // Every bake goes to a cache of the test's own.
        QVERIFY(m_cache.isValid());
        qputenv("XDG_CACHE_HOME", m_cache.path().toUtf8());
        QVERIFY(ProbeCache::folder().startsWith(m_cache.path()));
    }

    // A scene without the field reads as the studio and writes as before,
    // byte for byte, and a studio as it always was is never written.
    void defaultsAreUntouched() {
        QVector<SceneObject> objects;
        SceneError error;
        RenderSettings render;
        const QByteArray plain = sceneWith(QJsonValue::Undefined);
        QVERIFY(sceneFromJson(plain, &objects, &error, &render));
        QCOMPARE(render.environment, Environment());
        const QByteArray written = sceneToJson(objects, render);
        QVERIFY(!written.contains("environment"));
        QVERIFY(!written.contains("\"render\""));
        // Named but default: read, and dropped on writing.
        QVERIFY(sceneFromJson(sceneWith(QJsonObject{{"kind", "studio"}}), &objects, &error, &render));
        QCOMPARE(render.environment, Environment());
        QCOMPARE(sceneToJson(objects, render), written);
    }

    void roundTrip() {
        const QJsonObject sky{{"kind", "sky"}, {"sunHeight", 12.5}, {"strength", 1.5}, {"rotation", -40}, {"visible", true}};
        QVector<SceneObject> objects;
        SceneError error;
        RenderSettings render;
        QVERIFY(sceneFromJson(sceneWith(sky), &objects, &error, &render));
        QVERIFY(render.environment.isSky());
        QCOMPARE(render.environment.sunHeight, 12.5);
        QCOMPARE(render.environment.strength, 1.5);
        QCOMPARE(render.environment.rotation, -40.0);
        QVERIFY(render.environment.visible);
        const QJsonObject root = QJsonDocument::fromJson(sceneToJson(objects, render)).object();
        QCOMPARE(root.value("environment").toObject(), sky);
        // Only the environment differs from the default render: "render"
        // stays out of the file.
        QVERIFY(!root.contains("render"));

        // An image with only what differs: kind and image.
        RenderSettings image;
        QVERIFY(sceneFromJson(sceneWith(QJsonObject{{"kind", "image"}, {"image", "maps/room.hdr"}}), &objects, &error,
                              &image));
        QCOMPARE(image.environment.image, QString("maps/room.hdr"));
        QCOMPARE(QJsonDocument::fromJson(sceneToJson(objects, image)).object().value("environment").toObject(),
                 (QJsonObject{{"kind", "image"}, {"image", "maps/room.hdr"}}));
    }

    void validation_data() {
        QTest::addColumn<QJsonValue>("environment");
        QTest::addColumn<QString>("field");
        QTest::newRow("not an object") << QJsonValue("sky") << "environment";
        QTest::newRow("unknown kind") << QJsonValue(QJsonObject{{"kind", "space"}}) << "kind";
        QTest::newRow("unknown field") << QJsonValue(QJsonObject{{"kind", "sky"}, {"sun", 3}}) << "sun";
        QTest::newRow("image needs one") << QJsonValue(QJsonObject{{"kind", "image"}}) << "image";
        QTest::newRow("blank image") << QJsonValue(QJsonObject{{"kind", "image"}, {"image", " "}}) << "image";
        QTest::newRow("strength") << QJsonValue(QJsonObject{{"kind", "sky"}, {"strength", 101}}) << "strength";
        QTest::newRow("negative strength") << QJsonValue(QJsonObject{{"strength", -1}}) << "strength";
        QTest::newRow("rotation") << QJsonValue(QJsonObject{{"rotation", 400}}) << "rotation";
        QTest::newRow("sun below") << QJsonValue(QJsonObject{{"kind", "sky"}, {"sunHeight", -5}}) << "sunHeight";
        QTest::newRow("sun past") << QJsonValue(QJsonObject{{"kind", "sky"}, {"sunHeight", 91}}) << "sunHeight";
        QTest::newRow("sun a string") << QJsonValue(QJsonObject{{"kind", "sky"}, {"sunHeight", "35"}}) << "sunHeight";
        QTest::newRow("visible a number") << QJsonValue(QJsonObject{{"visible", 1}}) << "visible";
        QTest::newRow("https") << QJsonValue(QJsonObject{{"kind", "image"}, {"image", "https://example.com/a.hdr"}})
                               << "image";
        QTest::newRow("file url") << QJsonValue(QJsonObject{{"kind", "image"}, {"image", "file:///tmp/a.hdr"}}) << "image";
        QTest::newRow("qrc") << QJsonValue(QJsonObject{{"kind", "image"}, {"image", ":/studio.ktx"}}) << "image";
        QTest::newRow("qrc url") << QJsonValue(QJsonObject{{"kind", "image"}, {"image", "qrc:/studio.ktx"}}) << "image";
    }
    void validation() {
        QFETCH(QJsonValue, environment);
        QFETCH(QString, field);
        QVector<SceneObject> objects;
        SceneError error;
        RenderSettings render;
        QVERIFY(!sceneFromJson(sceneWith(environment), &objects, &error, &render));
        QCOMPARE(error.kind, SceneError::BadRenderSetting);
        QVERIFY2(error.args.value(0).contains(field), qPrintable(error.args.value(0)));
    }

    void localPaths() {
        QVERIFY(EnvironmentFile::isLocalPath("room.hdr"));
        QVERIFY(EnvironmentFile::isLocalPath("../maps/room.hdr"));
        QVERIFY(EnvironmentFile::isLocalPath("/home/someone/room.hdr"));
        QVERIFY(EnvironmentFile::isLocalPath("C:/maps/room.hdr"));
        QVERIFY(!EnvironmentFile::isLocalPath("http://example.com/room.hdr"));
        QVERIFY(!EnvironmentFile::isLocalPath("ftp:room.hdr"));
        QVERIFY(!EnvironmentFile::isLocalPath(":/room.hdr"));
        QCOMPARE(EnvironmentFile::resolve("room.hdr", "/a/b"), QString("/a/b/room.hdr"));
        QCOMPARE(EnvironmentFile::resolve("../room.hdr", "/a/b"), QString("/a/room.hdr"));
        QCOMPARE(EnvironmentFile::resolve("/c/room.hdr", "/a/b"), QString("/c/room.hdr"));
        QCOMPARE(EnvironmentFile::relative("/a/b/maps/room.hdr", "/a/b"), QString("maps/room.hdr"));
        QCOMPARE(EnvironmentFile::relative("/a/room.hdr", "/a/b"), QString("../room.hdr"));
        QCOMPARE(EnvironmentFile::relative("/x/y/z/w/room.hdr", "/a/b/c/d"), QString("/x/y/z/w/room.hdr"));
    }

    // The image is held absolute once opened, and written relative to
    // wherever the scene is saved, so Save As elsewhere keeps it.
    void saveAsKeepsTheImage() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(QDir(dir.path()).mkpath("scenes/maps"));
        QVERIFY(QDir(dir.path()).mkpath("elsewhere/deep"));
        const QString image = dir.filePath("scenes/maps/room.hdr");
        QVERIFY(write(image, hdrFile(8, 4, [](int, int) { return QVector3D(1, 1, 1); }, false)));
        const QString first = dir.filePath("scenes/a.omablend");
        QVERIFY(write(first, sceneWith(QJsonObject{{"kind", "image"}, {"image", "maps/room.hdr"}})));
        std::unique_ptr<Backend> backend(opened(first));
        QVERIFY(backend);
        QCOMPARE(backend->environment().image, image);
        QVERIFY(EnvironmentFile::imageProblem(backend->environment()).isEmpty());
        const QString second = dir.filePath("elsewhere/deep/b.omablend");
        QVERIFY(backend->saveAs(second));
        const QJsonObject saved = QJsonDocument::fromJson(read(second)).object().value("environment").toObject();
        QCOMPARE(saved.value("image").toString(), QString("../../scenes/maps/room.hdr"));
        std::unique_ptr<Backend> again(opened(second));
        QVERIFY(again);
        QCOMPARE(again->environment().image, image);
        QVERIFY(!again->dirty());
    }

    // A missing, broken or unreadable image never stops the scene opening:
    // it is said, and the studio stands in.
    void missingAndMalformedImages() {
        QTemporaryDir dir;
        const QString scene = dir.filePath("a.omablend");
        QVERIFY(write(scene, sceneWith(QJsonObject{{"kind", "image"}, {"image", "gone.hdr"}})));
        std::unique_ptr<Backend> backend(opened(scene));
        QVERIFY(backend);
        QCOMPARE(EnvironmentFile::imageProblem(backend->environment()), QString("missing"));
        QString error;
        QVERIFY(EnvironmentProbe::bakedFile("image", backend->environment().image, 35, &error).isEmpty());
        QCOMPARE(error, QString("missing"));

        // Not an image at all, told by its first bytes.
        QVERIFY(write(dir.filePath("junk.hdr"), "this is no image"));
        Environment junk;
        junk.kind = "image";
        junk.image = dir.filePath("junk.hdr");
        QVERIFY(!EnvironmentFile::imageProblem(junk).isEmpty());
        // An .hdr cut short: its header is right, so only the bake finds it.
        QByteArray cut = hdrFile(16, 8, [](int x, int) { return QVector3D(x, 1, 1); }, true);
        cut.chop(40);
        QVERIFY(write(dir.filePath("cut.hdr"), cut));
        QVERIFY(EnvironmentProbe::bakedFile("image", dir.filePath("cut.hdr"), 35, &error).isEmpty());
        QVERIFY2(error.contains("cut short"), qPrintable(error));
        // A folder by the name.
        QVERIFY(QDir(dir.path()).mkdir("folder.hdr"));
        junk.image = dir.filePath("folder.hdr");
        QCOMPARE(EnvironmentFile::imageProblem(junk), QString("not a file"));
        // OpenEXR isn't read, and says what to do instead.
        QVERIFY(write(dir.filePath("room.exr"), "v/1"));
        junk.image = dir.filePath("room.exr");
        QVERIFY(EnvironmentFile::imageProblem(junk).contains(".hdr"));

        // The probe for QML says the same and gives no file, so the studio
        // lights the scene.
        EnvironmentProbe probe;
        probe.setImage(dir.filePath("gone.hdr"));
        probe.setKind("image");
        QVERIFY(probe.source().isEmpty());
        QCOMPARE(probe.problem(), QString("missing"));
    }

    void readsRadianceFiles() {
        auto colour = [](int x, int y) { return QVector3D(0.5f + x, 0.25f * (y + 1), x == 3 ? 900.0f : 0.01f); };
        for (bool encoded : {false, true}) {
            QString error;
            const Panorama panorama = PanoramaFile::readHdr(hdrFile(40, 6, colour, encoded), &error);
            QVERIFY2(!panorama.isNull(), qPrintable(error));
            QCOMPARE(panorama.width, 40);
            QCOMPARE(panorama.height, 6);
            for (int y = 0; y < 6; ++y) {
                for (int x = 0; x < 40; ++x) {
                    const QVector3D want = colour(x, y), got = panorama.pixels[y * 40 + x];
                    // RGBE keeps 8 bits of the largest channel.
                    const float largest = std::max({want.x(), want.y(), want.z()});
                    QVERIFY((got - want).length() <= largest / 64);
                }
            }
        }
        QString error;
        QVERIFY(PanoramaFile::readHdr("#?RADIANCE\nFORMAT=32-bit_rle_xyze\n\n-Y 1 +X 1\n\1\1\1\1", &error).isNull());
        QVERIFY(error.contains("XYZE"));
        QVERIFY(PanoramaFile::readHdr("#?RADIANCE\n\n+Y 2 +X 2\n", &error).isNull());
        QVERIFY(error.contains("top-down"));
        // A size its pixels can't be there for, before any row is read.
        QVERIFY(PanoramaFile::readHdr("#?RADIANCE\n\n-Y 60000 +X 60000\n" + QByteArray(1000, 'a'), &error).isNull());
        QCOMPARE(error, QString("its pixels are cut short"));
        QVERIFY(PanoramaFile::readHdr("#?RADIANCE\n\n-Y 0 +X 2\n", &error).isNull());
        QVERIFY(PanoramaFile::readHdr("GIF89a", &error).isNull());
        // Runs one after another each count for more, but the sixth isn't
        // the second again.
        const QByteArray pixel("\x80\x40\x20\x81", 4), none("\1\1\1\0", 4), one("\1\1\1\1", 4);
        QVERIFY(!PanoramaFile::readHdr("#?RADIANCE\n\n-Y 1 +X 300\n" + pixel + none + one + pixel.repeated(43), &error).isNull());
        QVERIFY(PanoramaFile::readHdr("#?RADIANCE\n\n-Y 1 +X 300\n" + pixel + none.repeated(5) + one + pixel.repeated(43), &error).isNull());
        // A high one is halved too, or a few bytes could ask for gigabytes.
        const Panorama high = PanoramaFile::readHdr("#?RADIANCE\n\n-Y 8192 +X 8\n" + pixel.repeated(8 * 8192), &error);
        QCOMPARE(high.height, PanoramaFile::maxWidth);
        QCOMPARE(high.width, 2);
        // A wide file is halved as it is read, keeping its mean.
        const Panorama wide = PanoramaFile::readHdr(
            hdrFile(PanoramaFile::maxWidth * 2, 4, [](int x, int) { return QVector3D(x % 2 ? 2 : 0, 1, 1); }, true),
            &error);
        QCOMPARE(wide.width, PanoramaFile::maxWidth);
        QCOMPARE(wide.height, 2);
        QVERIFY(std::abs(wide.pixels[5].x() - 1) < 0.02f);
    }

    // A PNG is low range: its sRGB values become linear light.
    void readsLowRangeImages() {
        QTemporaryDir dir;
        QImage image(8, 4, QImage::Format_RGB32);
        image.fill(QColor(188, 188, 188));
        QVERIFY(image.save(dir.filePath("room.png")));
        QString error;
        const Panorama panorama = PanoramaFile::read(dir.filePath("room.png"), &error);
        QVERIFY2(!panorama.isNull(), qPrintable(error));
        QCOMPARE(panorama.width, 8);
        QVERIFY(std::abs(panorama.pixels[0].x() - 0.5f) < 0.01f);
        QVERIFY(!EnvironmentProbe::bakedFile("image", dir.filePath("room.png"), 35, &error).isEmpty());
    }

    // The bake matches what Qt's own baker made of the studio image
    // (src/studio.ktx), level by level: that is what Qt Quick 3D reads
    // each level as.
    void bakeMatchesQtsBaker() {
        QFile file(":/studio.ktx");
        QVERIFY(file.open(QIODevice::ReadOnly));
        int qtSize = 0;
        const auto qt = ProbeBake::read(file.readAll(), &qtSize);
        QCOMPARE(qt.size(), ProbeBake::levels);
        // Qt lays the studio's panorama over the cube as Panorama does: its
        // middle column, StudioProbe's -Z, faces +X.
        const Radiance studio = [](const QVector3D &d) { return StudioProbe::radiance({-d.z(), d.y(), -d.x()}); };
        int size = 0;
        const auto ours = ProbeBake::read(ProbeBake::bake(studio, studio, qtSize), &size);
        QCOMPARE(size, qtSize);
        for (int level = 0; level < ProbeBake::levels; ++level) {
            double difference = 0, total = 0;
            for (int face = 0; face < 6; ++face) {
                for (qsizetype i = 0; i < qt[level][face].size(); ++i) {
                    difference += (qt[level][face][i] - ours[level][face][i]).length();
                    total += qt[level][face][i].length();
                }
            }
            // The mean difference against the mean light: 1% on the sharp
            // levels, 2% on the matte one, and up to 8% on the roughest
            // glossy ones, where ours are that much brighter all over.
            const double share = difference / total;
            const double allowed[] = {0.02, 0.03, 0.05, 0.08, 0.12, 0.04};
            QVERIFY2(share < allowed[level],
                     qPrintable(QString("level %1 differs by %2%").arg(level).arg(share * 100, 0, 'f', 1)));
        }
    }

    void aProbeIsDimmedInItsFile() {
        QFile file(":/studio.ktx");
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray whole = file.readAll(), dim = ProbeBake::times(whole, 0.35f);
        QVERIFY(ProbeBake::isBaked(dim));
        const auto was = ProbeBake::read(whole), is = ProbeBake::read(dim);
        for (int level = 0; level < ProbeBake::levels; ++level)
            for (qsizetype i = 0; i < was[level][2].size(); ++i) {
                const QVector3D right = was[level][2][i] * 0.35f, got = is[level][2][i];
                QVERIFY2((got - right).length() <= 0.002f * right.length() + 1e-6f, qPrintable(QString("level %1 texel %2").arg(level).arg(i)));
            }
        QVERIFY(ProbeBake::times(whole.left(1000), 0.5f).isEmpty());
    }

    void bakedFiles() {
        const QByteArray data = ProbeBake::bake([](const QVector3D &d) { return QVector3D(1, d.y() + 1, 0.5); },
                                                [](const QVector3D &d) { return QVector3D(1, d.y() + 1, 0.5); }, 32);
        QVERIFY(ProbeBake::isBaked(data));
        QVERIFY(data.contains("QT_IBL_BAKER_VERSION"));
        QVERIFY(!ProbeBake::isBaked(data.left(data.size() - 1)));
        QByteArray wrong = data;
        wrong[16] = 0;
        QVERIFY(!ProbeBake::isBaked(wrong));
        // A light too bright for a half float is clamped, never infinite.
        const auto bright = ProbeBake::read(ProbeBake::bake([](const QVector3D &) { return QVector3D(1e9f, 0, 0); },
                                                            [](const QVector3D &) { return QVector3D(1e9f, 0, 0); }, 32));
        QVERIFY(std::isfinite(bright[0][0][0].x()) && bright[0][0][0].x() > 60000);
    }

    // The cache: a bake is kept and found again, a broken file is baked
    // again, a cache that can't be written falls back to a temporary
    // folder, and the folder is trimmed to its size.
    void cache() {
        int bakes = 0;
        const auto make = [&bakes] {
            ++bakes;
            return ProbeBake::bake([](const QVector3D &) { return QVector3D(1, 1, 1); },
                                   [](const QVector3D &) { return QVector3D(1, 1, 1); }, 32);
        };
        bool fromCache = true;
        QString error;
        const QString path = ProbeCache::file("test one", make, &fromCache, &error);
        QVERIFY2(!path.isEmpty(), qPrintable(error));
        QVERIFY(path.startsWith(ProbeCache::folder()));
        QVERIFY(!fromCache);
        QCOMPARE(ProbeCache::file("test one", make, &fromCache, &error), path);
        QVERIFY(fromCache);
        QCOMPARE(bakes, 1);
        // Corrupt: baked again in its place.
        QVERIFY(write(path, "broken"));
        QCOMPARE(ProbeCache::file("test one", make, &fromCache, &error), path);
        QVERIFY(!fromCache);
        QCOMPARE(bakes, 2);
        QVERIFY(ProbeBake::isBaked(read(path)));
        // Nothing to bake: an error, no file.
        QVERIFY(ProbeCache::file("test empty", [] { return QByteArray(); }, &fromCache, &error).isEmpty());
        QVERIFY(!error.isEmpty());

        // The cache's place is a file, so no folder can be made there.
        QTemporaryDir blocked;
        QVERIFY(write(blocked.filePath("omablend"), "not a folder"));
        qputenv("XDG_CACHE_HOME", blocked.path().toUtf8());
        error.clear();
        const QString elsewhere = ProbeCache::file("test two", make, &fromCache, &error);
        qputenv("XDG_CACHE_HOME", m_cache.path().toUtf8());
        QVERIFY2(!elsewhere.isEmpty(), qPrintable(error));
        QVERIFY(!elsewhere.startsWith(blocked.path()));
        QVERIFY(ProbeBake::isBaked(read(elsewhere)));

        // Trimmed by age to its size, the newest kept.
        const QByteArray big(ProbeCache::maxBytes / 3, 'x');
        for (int i = 0; i < 4; ++i) {
            const QString name = ProbeCache::folder() + QString("/old%1.ktx").arg(i);
            QVERIFY(write(name, big));
            QFile(name).setFileTime(QDateTime::currentDateTime().addSecs(-1000 + i), QFileDevice::FileModificationTime);
        }
        ProbeCache::trim(path);
        QVERIFY(!QFileInfo::exists(ProbeCache::folder() + "/old0.ktx"));
        QVERIFY(QFileInfo::exists(ProbeCache::folder() + "/old3.ktx"));
        QVERIFY(QFileInfo::exists(path));
        qint64 total = 0;
        for (const QFileInfo &info : QDir(ProbeCache::folder()).entryInfoList({"*.ktx"}, QDir::Files))
            total += info.size();
        QVERIFY(total <= ProbeCache::maxBytes);
    }

    // The sky: warm and dim when the sun is low, neutral and brighter when
    // high, its disc where its light comes from.
    void skyNumbers() {
        const QColor low = SkyModel::sunColor(5), high = SkyModel::sunColor(70);
        QVERIFY(low.blueF() / low.redF() < 0.4);
        QVERIFY(high.blueF() / high.redF() > 0.85);
        QVERIFY(SkyModel::sunBrightness(5) < SkyModel::sunBrightness(35));
        QVERIFY(SkyModel::sunBrightness(35) < SkyModel::sunBrightness(70));
        const QVector3D up(0, 1, 0);
        QVERIFY(luminance(SkyModel::radiance(up, 5, false)) < luminance(SkyModel::radiance(up, 35, false)));
        QVERIFY(luminance(SkyModel::radiance(up, 35, false)) < luminance(SkyModel::radiance(up, 70, false)));
        // Overhead the sky is blue; towards a low sun the horizon is warm.
        const QVector3D overhead = SkyModel::radiance(up, 50, false);
        QVERIFY(overhead.z() > overhead.x() * 2);
        const QVector3D sun5 = SkyModel::sunDirection(5);
        const QVector3D towards = SkyModel::radiance(QVector3D(sun5.x(), 0.02f, sun5.z()), 5, false);
        QVERIFY(towards.x() > towards.z() * 1.5);
        // Below the horizon, ground: darker than the sky above it.
        QVERIFY(luminance(SkyModel::radiance({0, -1, 0}, 35, false)) < luminance(overhead));

        // The sun's way: its height above the horizon, and the same way the
        // environment's sun light (EnvironmentSun.qml's euler angles)
        // shines from.
        for (double height : {5.0, 35.0, 70.0}) {
            const QVector3D sun = SkyModel::sunDirection(height);
            QVERIFY(std::abs(qRadiansToDegrees(std::asin(sun.y())) - height) < 1e-3);
            const QVector3D shines = QQuaternion::fromEulerAngles(float(-height), 20, 0).rotatedVector({0, 0, -1});
            QVERIFY((shines + sun).length() < 1e-4f);
            // The disc is there, and only with the sun.
            QVERIFY(luminance(SkyModel::radiance(sun, height, true)) > 20);
            QVERIFY(luminance(SkyModel::radiance(sun, height, false)) < 3);
        }
        // In the bake: the brightest texel of the first level is the sun's,
        // and the levels for rough surfaces leave it to its own light.
        const auto levels = ProbeBake::read(ProbeBake::bake(
            [](const QVector3D &d) { return SkyModel::radiance(d, 35, true); },
            [](const QVector3D &d) { return SkyModel::radiance(d, 35, false); }, 64));
        float brightest = 0;
        QVector3D at;
        for (int face = 0; face < 6; ++face) {
            for (int i = 0; i < 64 * 64; ++i) {
                if (luminance(levels[0][face][i]) > brightest) {
                    brightest = luminance(levels[0][face][i]);
                    at = ProbeBake::texelDirection(face, 64, i % 64 + 0.5, i / 64 + 0.5);
                }
            }
        }
        QVERIFY(QVector3D::dotProduct(at, SkyModel::sunDirection(35)) > 0.995f);
        for (int face = 0; face < 6; ++face)
            for (const QVector3D &texel : levels[2][face])
                QVERIFY(luminance(texel) < 3);
    }

    // An image is scaled so the way it lights most gives the same light
    // whatever its own scale: an HDR file a hundred times brighter bakes
    // to the same probe.
    void imagesAreNormalised() {
        QTemporaryDir dir;
        auto room = [](float scale) {
            return [scale](int x, int y) {
                return QVector3D(0.5f, 0.5f, 0.6f) * scale * (y < 16 ? 2.0f : 0.5f) * (x < 8 ? 3.0f : 1.0f);
            };
        };
        QVERIFY(write(dir.filePath("dim.hdr"), hdrFile(64, 32, room(1), true)));
        QVERIFY(write(dir.filePath("bright.hdr"), hdrFile(64, 32, room(100), true)));
        QString error;
        const auto dim = ProbeBake::read(read(EnvironmentProbe::bakedFile("image", dir.filePath("dim.hdr"), 0, &error)));
        const auto bright = ProbeBake::read(read(EnvironmentProbe::bakedFile("image", dir.filePath("bright.hdr"), 0, &error)));
        QVERIFY(!dim.isEmpty() && !bright.isEmpty());
        const QVector3D a = dim[5][2][0], b = bright[5][2][0];
        QVERIFY2((a - b).length() < 0.02f * a.length(), qPrintable(QString("%1 vs %2").arg(a.x()).arg(b.x())));
        // The brightest matte way gets about 1.2.
        float most = 0;
        for (int face = 0; face < 6; ++face)
            if (face != 3)
                for (const QVector3D &texel : dim[5][face])
                    most = std::max(most, luminance(texel));
        QVERIFY2(most > 1.0f && most < 1.5f, qPrintable(QString::number(most)));
    }

    // edit's scene operation sets the environment, replaces it whole, and
    // null puts the studio back; a URL or a missing image is refused.
    void editAndDescribe() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("room.hdr"), hdrFile(16, 8, [](int, int) { return QVector3D(1, 1, 1); }, true)));
        const QString scene = dir.filePath("a.omablend");
        QVERIFY(write(scene, sceneWith(QJsonValue::Undefined)));
        std::unique_ptr<Backend> backend(opened(scene));
        QVERIFY(backend);
        QString error;
        QVERIFY2(edit(*backend, "[{\"op\": \"scene\", \"environment\": {\"kind\": \"sky\", \"sunHeight\": 20, \"rotation\": 90}}]",
                      &error),
                 qPrintable(error));
        QVERIFY(backend->environment().isSky());
        QCOMPARE(backend->environment().sunHeight, 20.0);
        QVERIFY(backend->dirty());

        DescribeOptions options;
        options.environment = backend->environment();
        const QJsonObject described = describeScene(backend->storedObjects(), backend->timing(), 1, "a.omablend", options);
        const QJsonObject environment = described.value("environment").toObject();
        QCOMPARE(environment.value("kind").toString(), QString("sky"));
        QCOMPARE(environment.value("sunHeight").toDouble(), 20.0);
        // Turned 90 degrees, the sun that stood a little right of straight
        // ahead now stands to the right... and shines from there.
        const QJsonArray shines = environment.value("sun").toObject().value("direction").toArray();
        QVERIFY(shines[0].toDouble() < -0.8);
        QVERIFY(describeText(described).contains("environment sky"));
        bool noLight = false;
        for (const QJsonValue &warning : described.value("warnings").toArray())
            noLight = noLight || warning.toObject().value("code").toString() == "no-light";
        QVERIFY(!noLight);

        QVERIFY(edit(*backend, "[{\"op\": \"scene\", \"environment\": {\"kind\": \"image\", \"image\": \"room.hdr\", \"visible\": true}}]",
                     &error));
        QCOMPARE(backend->environment().image, dir.filePath("room.hdr"));
        QCOMPARE(backend->environment().sunHeight, Environment::defaultSunHeight);
        QVERIFY(backend->environment().visible);

        QVERIFY(!edit(*backend, "[{\"op\": \"scene\", \"environment\": {\"kind\": \"image\", \"image\": \"http://x/a.hdr\"}}]",
                      &error));
        QVERIFY2(error.contains("image"), qPrintable(error));
        QVERIFY(!edit(*backend, "[{\"op\": \"scene\", \"environment\": {\"kind\": \"image\", \"image\": \"nope.hdr\"}}]",
                      &error));
        QVERIFY2(error.contains("missing"), qPrintable(error));
        QVERIFY(!edit(*backend, "[{\"op\": \"scene\", \"environment\": {\"kind\": \"sky\", \"sunHeight\": 100}}]", &error));
        QVERIFY2(error.contains("sunHeight"), qPrintable(error));
        QVERIFY(!edit(*backend, "[{\"op\": \"scene\", \"environment\": \"sky\"}]", &error));

        QVERIFY(edit(*backend, "[{\"op\": \"scene\", \"environment\": null}]", &error));
        QCOMPARE(backend->environment(), Environment());
        QVERIFY(backend->save());
        QVERIFY(!read(scene).contains("environment"));
        QString none;
        QVERIFY(opsReference({"scene"}, &none).contains("environment"));
    }

    // A scene that isn't saved yet has the folder it will go to.
    void aNewSceneFindsItsImageBesideIt() {
        QTemporaryDir dir;
        QImage(8, 4, QImage::Format_RGB888).save(dir.filePath("sky.png"));
        Backend backend;
        backend.newScene();
        backend.setImageFolder(dir.path());
        QString error;
        QVERIFY2(edit(backend, "[{\"op\": \"scene\", \"environment\": {\"kind\": \"image\", \"image\": \"sky.png\"}}]", &error), qPrintable(error));
        QCOMPARE(backend.environment().image, dir.filePath("sky.png"));
    }

    // The window's way: each change a step, undone and redone.
    void windowSetsAndUndoes() {
        Backend backend;
        QSignalSpy changed(&backend, &Backend::renderSettingsChanged);
        backend.setEnvironment({{"kind", "sky"}, {"sunHeight", 10}});
        QVERIFY(backend.environment().isSky());
        QCOMPARE(backend.environmentMap().value("sunHeight").toDouble(), 10.0);
        backend.setEnvironment({{"strength", 500}});
        QCOMPARE(backend.environment().strength, Environment::maxStrength);
        backend.setEnvironment({{"image", "https://example.com/a.hdr"}});
        QVERIFY(backend.environment().image.isEmpty());
        // An image kind with no image waits for one.
        backend.setEnvironment({{"kind", "image"}});
        QVERIFY(backend.environment().isSky());
        QVERIFY(changed.count() >= 2);
        backend.undo();
        QCOMPARE(backend.environment().strength, 1.0);
        backend.undo();
        QCOMPARE(backend.environment(), Environment());
        backend.redo();
        QVERIFY(backend.environment().isSky());
    }
};

QTEST_MAIN(EnvironmentTests)
#include "environment_tests.moc"
