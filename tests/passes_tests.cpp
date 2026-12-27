// What a traced render says of each pixel beside its colour: the OpenEXR file
// it goes in, the numbers against scenes whose answers are known, and the
// two commands. Read by other tools by hand; see exrfile.h.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>

#include "backend.h"
#include "exrfile.h"
#include "pathtrace.h"
#include "renderpasses.h"
#include "sceneops.h"

namespace {
bool apply(Backend &backend, QByteArray json) {
    json.replace('\'', '"');
    const QJsonDocument document = QJsonDocument::fromJson(json);
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = document.isArray() && applyOps(backend, document.array(), &results, &why, &failedAt);
    if (!ok)
        qWarning("%s %s", qPrintable(why), json.constData());
    return ok;
}
// Looking down -z from z = 4 at a wall at z = 0, 45 degrees off its middle
// at the top and the bottom edge, with a block in front of its middle.
const QByteArray room = "[{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -0.5], 'scale': [20, 20, 1], 'color': '#ff0000', 'roughness': 1},"
                        "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, 0, 0]},"
                        "{'op': 'add', 'kind': 'cube', 'name': 'Block', 'position': [0, 0, 0.5], 'color': '#0000ff', 'roughness': 1},"
                        "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 90}]";
const QSize small(64, 48);

RenderPasses passesOf(Backend &backend, const std::function<void(PathTrace::Settings *)> &change = {}) {
    PathTrace::Settings settings;
    settings.size = small;
    settings.samples = 8;
    settings.passes = true;
    if (change)
        change(&settings);
    SceneObject camera;
    for (const SceneObject &object : backend.objects())
        if (object.isCamera())
            camera = object;
    return PathTrace::render(backend.objects(), camera, backend.environment(), settings).passes;
}
ExrFile::Image numbered(const QSize &size) {
    ExrFile::Image image;
    image.size = size;
    const qsizetype count = qsizetype(size.width()) * size.height();
    ExrFile::Channel depth{"depth.Z", false, {}}, red{"R", true, {}}, noise{"noise.X", false, {}};
    quint32 chance = 1;
    for (qsizetype i = 0; i < count; ++i) {
        chance = chance * 1664525 + 1013904223;
        depth.values << float(i) * 1.1f - 3;
        red.values << float(i % 7) * 0.25f;
        noise.values << float(chance);
    }
    image.channels = {depth, red, noise};
    image.texts.insert("omablend", "{\"name\":\"Bl\xc3\xa5\"}");
    return image;
}
void same(const ExrFile::Image &a, const ExrFile::Image &b) {
    QCOMPARE(a.size, b.size);
    QCOMPARE(a.texts, b.texts);
    QCOMPARE(a.channels.size(), b.channels.size());
    for (const ExrFile::Channel &channel : a.channels) {
        const QVector<float> *other = b.channel(channel.name);
        QVERIFY(other);
        QCOMPARE(*other, channel.values);
    }
}
} // namespace

class PassesTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;

private slots:
    void initTestCase() { QVERIFY(m_folder.isValid()); }

    // One row, a strip short of full, just full, and one row over.
    void aFileComesBackAsItWas_data() {
        QTest::addColumn<QSize>("size");
        for (const QSize size : {QSize(1, 1), QSize(5, 1), QSize(33, 15), QSize(16, 16), QSize(7, 17), QSize(200, 100)})
            QTest::newRow(qPrintable(QString("%1x%2").arg(size.width()).arg(size.height()))) << size;
    }
    void aFileComesBackAsItWas() {
        QFETCH(QSize, size);
        const ExrFile::Image image = numbered(size);
        const QString path = m_folder.filePath("numbers.exr");
        QString error;
        QVERIFY2(ExrFile::write(path, image, &error), qPrintable(error));
        ExrFile::Image again;
        QVERIFY2(ExrFile::read(path, &again, &error), qPrintable(error));
        same(image, again);
    }

    // A header is no reason to set memory aside: this one says 8192 x 8192 with
    // eight channels, two gigabytes, and has strips of nothing.
    void aHeaderAloneTakesNoMemory() {
        ExrFile::Image small = numbered({8, 8});
        const auto claiming = [&](int side, qsizetype channels, bool strips) {
            ExrFile::Image image;
            image.size = {1, 1};
            for (qsizetype c = 0; c < channels; ++c)
                image.channels << ExrFile::Channel{"c" + QByteArray::number(c), false, {0.0f}};
            QByteArray bytes = ExrFile::toBytes(image);
            // Up to the end of the header, whose last is one number.
            bytes.truncate(bytes.indexOf("screenWindowWidth") + 18 + 6 + 4 + 4 + 1);
            // The data window and the display window, both 0 0 0 0.
            for (const char *name : {"dataWindow", "displayWindow"}) {
                const qsizetype at = bytes.indexOf(name) + qstrlen(name) + 1 + 6 + 4;
                for (int i = 0; i < 2; ++i)
                    qToLittleEndian(qint32(side - 1), bytes.data() + at + 8 + 4 * i);
            }
            const int count = (side + 15) / 16;
            bytes += QByteArray(8 * count, '\0');
            if (!strips)
                return bytes + QByteArray(2000000, '\0');
            for (int i = 0; i < count; ++i) {
                char head[8];
                qToLittleEndian(qint32(i * 16), head);
                qToLittleEndian(qint32(100), head + 4);
                bytes += QByteArray(head, 8) + QByteArray(100, '\0');
            }
            return bytes + QByteArray(2000000, '\0');
        };
        const auto peak = [] {
            QFile status("/proc/self/status");
            if (!status.open(QIODevice::ReadOnly))
                return qint64(0);
            const QByteArray all = status.readAll();
            return all.mid(all.indexOf("VmHWM:") + 6, 20).trimmed().split(' ').first().toLongLong() / 1024;
        };
        const qint64 before = peak();
        for (const bool strips : {false, true}) {
            QString error;
            QVERIFY(!ExrFile::fromBytes(claiming(8192, 4, strips), &small, &error));
            QCOMPARE(error, QString("The file is cut short or damaged."));
        }
        QString error;
        QVERIFY(!ExrFile::fromBytes(claiming(8192, 8, true), &small, &error));
        QVERIFY2(error.startsWith("It is 8192 x 8192 pixels with 8 channels"), qPrintable(error));
        QVERIFY2(peak() - before < 300, qPrintable(QString::number(peak() - before)));
    }

    // Cut anywhere, or with any one byte wrong, it is refused or read, and
    // never read past its end.
    void aBrokenFileIsRefused() {
        const QByteArray whole = ExrFile::toBytes(numbered({9, 20}));
        ExrFile::Image image;
        QString error;
        QVERIFY(ExrFile::fromBytes(whole, &image, &error));
        for (qsizetype size = 0; size < whole.size(); ++size) {
            error.clear();
            QVERIFY2(!ExrFile::fromBytes(whole.first(size), &image, &error), qPrintable(QString::number(size)));
            QVERIFY(!error.isEmpty());
        }
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression("qUncompress.*"));
        for (qsizetype at = 0; at < whole.size(); ++at)
            for (const int flip : {0x01, 0x80, 0xff}) {
                QByteArray wrong = whole;
                wrong[at] = char(wrong[at] ^ flip);
                error.clear();
                if (!ExrFile::fromBytes(wrong, &image, &error))
                    QVERIFY(!error.isEmpty());
            }
        QVERIFY(!ExrFile::fromBytes("PNG, say, and long enough to look at", &image, &error));
        QVERIFY2(error.contains("isn't an OpenEXR"), qPrintable(error));
    }

    void eachPixelSaysWhatItShows() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, room));
        const RenderPasses passes = passesOf(backend);
        QCOMPARE(passes.size, small);
        const auto at = [&](int x, int y) { return qsizetype(y) * small.width() + x; };
        const qsizetype block = at(32, 24), wall = at(5, 4);
        // Numbered by place in the list, the light between them counted.
        QCOMPARE(passes.object[block], 3);
        QCOMPARE(passes.object[wall], 1);
        QVERIFY(passes.material[block] != passes.material[wall]);
        // The block's face is 3 ahead, and the wall 4 ahead all over, though
        // the ray to its corner is longer.
        QVERIFY(std::abs(passes.depth[block] - 3) < 1e-4f);
        QVERIFY(std::abs(passes.depth[wall] - 4) < 1e-4f);
        QVERIFY(std::abs(passes.depth[at(63, 47)] - 4) < 1e-4f);
        // The middle of the pixel, 45 degrees at the edge of the picture.
        const float px = (2 * 5.5f / 64 - 1) * 64 / 48 * 4, py = (1 - 2 * 4.5f / 48) * 4;
        QVERIFY(std::abs(passes.position[3 * wall] - px) < 1e-3f);
        QVERIFY(std::abs(passes.position[3 * wall + 1] - py) < 1e-3f);
        QVERIFY(std::abs(passes.position[3 * wall + 2]) < 1e-3f);
        for (const qsizetype i : {block, wall}) {
            QVERIFY(std::abs(passes.normal[3 * i + 2] - 1) < 1e-4f);
            QVERIFY(std::abs(passes.normal[3 * i]) < 1e-4f);
            QCOMPARE(passes.light[4 * i + 3], 1.0f);
        }
        QVERIFY(std::abs(passes.albedo[3 * wall] - 1) < 1e-4f);
        QCOMPARE(passes.albedo[3 * wall + 2], 0.0f);
        QVERIFY(std::abs(passes.albedo[3 * block + 2] - 1) < 1e-4f);

        QCOMPARE(passes.objects.size(), 2);
        QCOMPARE(passes.objects[1].name, QString("Block"));
        QCOMPARE(passes.objects[1].key, backend.objects()[2].key);
        QCOMPARE(passes.objects[0].pixels + passes.objects[1].pixels, qint64(64 * 48));
        // One across at 3 ahead, where the picture is 6 high: 8 pixels.
        QCOMPARE(passes.objects[1].box, QRect(28, 20, 8, 8));
        QCOMPARE(passes.objects[1].pixels, qint64(64));
        QCOMPARE(passes.objects[0].box, QRect(0, 0, 64, 48));
    }

    void whereNothingIsSaysSo() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball'}, {'op': 'add', 'kind': 'cube', 'name': 'Unseen', 'position': [0, 0, 9]},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'Hidden', 'position': [0, 0, 1], 'visible': false},"
                               "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 40}]"));
        const RenderPasses passes = passesOf(backend);
        QCOMPARE(passes.object[0], 0);
        QCOMPARE(passes.material[0], 0);
        QCOMPARE(passes.depth[0], RenderPasses::nothing);
        QCOMPARE(passes.light[3], 0.0f);
        QCOMPARE(passes.objects.size(), 1);
        QCOMPARE(passes.materials.size(), 1);
        QCOMPARE(passes.objects[0].name, QString("Ball"));
        // Numbers are never blended, even where the ball's edge is.
        for (const int number : passes.object)
            QVERIFY(number == 0 || number == 1);
    }

    void sharedMaterialsHaveOneNumber() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [-1.2, 0, 0], 'color': '#20c040'},"
                               "{'op': 'duplicate', 'object': 'A', 'name': 'B', 'offset': [1.2, 0, 0], 'linked': true},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'C', 'position': [1.2, 0, 0], 'color': '#20c040'},"
                               "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 5], 'rotation': [0, 0, 0], 'fov': 50}]"));
        QCOMPARE(backend.objects()[0].materialId, backend.objects()[1].materialId);
        const RenderPasses passes = passesOf(backend);
        QCOMPARE(passes.objects.size(), 3);
        QCOMPARE(passes.objects[0].material, passes.objects[1].material);
        QVERIFY(passes.objects[0].material != passes.objects[2].material);
        QCOMPARE(passes.materials.size(), 2);
        QCOMPARE(passes.materials[0].objects, (QVector<int>{1, 2}));
        QCOMPARE(passes.materials[0].key, backend.objects()[0].materialId);
        QCOMPARE(passes.materials[0].color, QColor("#20c040"));
    }

    // A camera with a wide lens blurs the picture, and not who is where.
    void theLensDoesNotBlurTheNumbers() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend sharp, blurred;
        QVERIFY(apply(sharp, room));
        QVERIFY(apply(blurred, room));
        QVERIFY(apply(blurred, "[{'op': 'set', 'object': 'Camera', 'blur': 0.5, 'focus': 1}]"));
        const RenderPasses a = passesOf(sharp), b = passesOf(blurred);
        QCOMPARE(a.object, b.object);
        QCOMPARE(a.depth, b.depth);
        QVERIFY(a.light != b.light);
    }

    void askingForThemChangesNoPicture() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, room));
        PathTrace::Settings settings;
        settings.size = small, settings.samples = 4;
        const PathTrace::Result without = PathTrace::render(backend.objects(), backend.objects().last(), backend.environment(), settings);
        settings.passes = true;
        const PathTrace::Result with = PathTrace::render(backend.objects(), backend.objects().last(), backend.environment(), settings);
        QVERIFY(without.passes.isEmpty());
        QCOMPARE(with.image, without.image);
    }

    void thePassesComeBackFromTheirFile() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, room));
        const RenderPasses passes = passesOf(backend);
        ExrFile::Image image;
        RenderPasses again;
        QString error;
        QVERIFY2(ExrFile::fromBytes(ExrFile::toBytes(passes.toImage()), &image, &error), qPrintable(error));
        QVERIFY2(RenderPasses::fromImage(image, &again, &error), qPrintable(error));
        QCOMPARE(again.object, passes.object);
        QCOMPARE(again.material, passes.material);
        QCOMPARE(again.depth, passes.depth);
        QCOMPARE(again.position, passes.position);
        QCOMPARE(again.toJson(), passes.toJson());
        // Another tool's file is told apart.
        QVERIFY(!RenderPasses::fromImage(numbered({4, 4}), &again, &error));
        QVERIFY2(error.contains("--passes"), qPrintable(error));
    }

    void theCommands() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND doesn't say where the built program is.");
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, room));
        const QString scene = m_folder.filePath("room.omablend"), png = m_folder.filePath("shot.png"), exr = m_folder.filePath("shot.exr");
        QVERIFY(backend.saveAs(scene));
        const auto run = [&](const QStringList &arguments, QByteArray *out) {
            QProcess process;
            process.start(program, arguments);
            process.waitForFinished();
            // How far a sequence has come goes to stderr, beside the JSON.
            *out = process.readAllStandardOutput() + (process.exitCode() ? process.readAllStandardError() : QByteArray());
            return process.exitCode();
        };
        const QStringList render{"render", scene, png, "--size", "64x48", "--samples", "2", "--json"};
        QByteArray out;
        QCOMPARE(run({"render", scene, png, "--passes"}, &out), 1);
        QVERIFY2(out.contains("--traced"), out.constData());
        QCOMPARE(run(render + QStringList{"--traced"}, &out), 0);
        QVERIFY(!QFile::exists(exr));
        QCOMPARE(run(render + QStringList{"--traced", "--passes"}, &out), 0);
        const QJsonObject result = QJsonDocument::fromJson(out).object(), passes = result.value("passes").toObject();
        QCOMPARE(passes.value("exr").toString(), exr);
        QCOMPARE(passes.value("objects").toArray().size(), 2);
        QCOMPARE(result.value("written").toArray().size(), 2);

        QCOMPARE(run({"pixel", exr, "32,24", "0,0", "--json"}, &out), 0);
        const QJsonArray pixels = QJsonDocument::fromJson(out).object().value("pixels").toArray();
        QCOMPARE(pixels.size(), 2);
        QCOMPARE(pixels[0]["object"]["name"].toString(), QString("Block"));
        QCOMPARE(pixels[0]["object"]["index"].toInt(), 2);
        QCOMPARE(pixels[0]["object"]["id"].toString(), backend.objects()[2].key);
        QCOMPARE(pixels[0]["material"]["color"].toString(), QString("#0000ff"));
        QCOMPARE(pixels[0]["depth"].toDouble(), 3.0);
        QCOMPARE(pixels[1]["object"]["name"].toString(), QString("Wall"));
        QCOMPARE(run({"pixel", exr, "32,24"}, &out), 0);
        QVERIFY2(out.contains("\"Block\""), out.constData());
        QCOMPARE(run({"pixel", exr, "64,0"}, &out), 1);
        QVERIFY2(out.contains("63,47"), out.constData());
        QCOMPARE(run({"pixel", png, "1,1"}, &out), 1);
        QVERIFY2(out.contains("isn't an OpenEXR"), out.constData());
        QCOMPARE(run({"pixel", exr}, &out), 1);

        QCOMPARE(run(render + QStringList{"--traced", "--passes", "--frames", "3-4"}, &out), 0);
        QCOMPARE(QJsonDocument::fromJson(out).object().value("passes").toArray().size(), 2);
        QCOMPARE(QJsonDocument::fromJson(out).object().value("written").toArray().size(), 4);
        QCOMPARE(run({"pixel", m_folder.filePath("shot-0004.exr"), "32,24"}, &out), 0);
        // One that fails part of the way leaves nothing behind.
        QVERIFY(QDir(m_folder.path()).mkpath("bad/s-0002.exr/in"));
        QCOMPARE(run({"render", scene, m_folder.filePath("bad/s.png"), "--traced", "--passes", "--samples", "1", "--size", "64x48", "--frames", "1-3"}, &out), 1);
        QVERIFY2(out.contains("s-0002.exr"), out.constData());
        QCOMPARE(QDir(m_folder.filePath("bad")).entryList(QDir::Files), QStringList());

        // A collision on a later pass is caught before the first picture.
        const QStringList protectedRun{"render", scene, m_folder.filePath("keep.png"), "--traced", "--passes", "--samples", "1", "--size", "64x48"};
        QVERIFY(QFile::link(scene, m_folder.filePath("keep-0002.exr")));
        QCOMPARE(run(protectedRun + QStringList{"--frames", "1-3"}, &out), 1);
        QVERIFY2(out.contains("other than the scene"), out.constData());
        QVERIFY(!QFile::exists(m_folder.filePath("keep-0001.png")));
        QVERIFY(QFile::link(scene, m_folder.filePath("keep.exr")));
        QCOMPARE(run(protectedRun, &out), 1);
        QVERIFY2(out.contains("other than the scene"), out.constData());
        QVERIFY(!QFile::exists(m_folder.filePath("keep.png")));
        QVERIFY(backend.open(scene));
        const QString linked = m_folder.filePath("linked.png");
        QVERIFY(QFile::link(linked, m_folder.filePath("linked.exr")));
        QCOMPARE(run({"render", scene, linked, "--traced", "--passes", "--samples", "1", "--size", "64x48"}, &out), 1);
        QVERIFY2(out.contains("different files"), out.constData());
        QVERIFY(!QFile::exists(linked));
    }
};

QTEST_GUILESS_MAIN(PassesTests)
#include "passes_tests.moc"
