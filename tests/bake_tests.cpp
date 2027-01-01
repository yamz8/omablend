// Baking (bake.h): pictures of what a surface is, from the object itself and
// from more detailed ones, where the answer is known beforehand; how it is laid
// out; and the command, which changes all or nothing.

#include <QDir>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>
#include <QtEndian>
#include <cmath>

#include "backend.h"
#include "bake.h"
#include "gltfexport.h"
#include "livesession.h"
#include "materialparts.h"
#include "pathtrace.h"
#include "picking.h"
#include "sceneops.h"
#include "studiokey.h"
#include "texcoords.h"

namespace {
using Bake::Map;

bool apply(Backend &backend, const QString &text) {
    QJsonParseError bad;
    const QJsonDocument document = QJsonDocument::fromJson(QString(text).replace('\'', '"').toUtf8(), &bad);
    if (!document.isArray())
        qFatal("Bad test JSON: %s in %s", qPrintable(bad.errorString()), qPrintable(text));
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, document.array(), &results, &why, &failedAt);
    if (!ok)
        qWarning("%s", qPrintable(why));
    return ok;
}
float linear(int byte) {
    const float c = byte / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
QVector3D direction(QRgb pixel) { return QVector3D(qRed(pixel) / 127.5f - 1, qGreen(pixel) / 127.5f - 1, qBlue(pixel) / 127.5f - 1).normalized(); }
// A square whose one face covers the whole picture, U along X and V along -Z,
// as the plane lies.
QString covering(const QString &name) {
    return QString("{'op': 'attribute', 'object': '%1', 'name': 'uv', 'on': 'corner', 'type': 'vector2', 'values': [[0, 0], [1, 0], [1, 1], [0, 1]]}").arg(name);
}
// Where a place of that square, from -0.5 to 0.5, is in the picture.
struct Spots {
    QVector<QVector3D> corners;
    explicit Spots(const SceneObject &plane) {
        for (int corner : plane.mesh.faces[0])
            corners << plane.mesh.vertices[corner];
    }
    QPoint operator()(float x, float z, int size) const {
        const QVector3D along = corners[1] - corners[0], up = corners[3] - corners[0], to = QVector3D(x, 0, z) - corners[0];
        const float u = QVector3D::dotProduct(to, along) / along.lengthSquared(), v = QVector3D::dotProduct(to, up) / up.lengthSquared();
        return {std::clamp(int(u * size), 0, size - 1), std::clamp(int((1 - v) * size), 0, size - 1)};
    }
};
Bake::Job jobOf(const Backend &backend, const QVector<int> &onto, const QVector<int> &from, const QVector<Map> &maps, int size = 64, int samples = 16) {
    Bake::Job job;
    job.scene = backend.objects();
    job.environment = backend.environment();
    for (int row : onto)
        job.onto << job.scene[row];
    job.fromOthers = !from.isEmpty();
    job.rows = job.fromOthers ? from : onto;
    for (int row : std::as_const(job.rows))
        job.of << job.scene[row];
    if (job.fromOthers)
        job.leftOut = onto;
    job.maps = maps, job.size = size, job.samples = samples;
    return job;
}
const Bake::Picture &pictureOf(const Bake::Baked &baked, Map map) {
    for (const Bake::Picture &picture : baked.pictures)
        if (picture.map == map)
            return picture;
    qFatal("There is no such picture");
}

struct Ran {
    int code = -1;
    QString out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out.toUtf8()).object(); }
};
Ran run(const QStringList &arguments, const QString &folder, const QByteArray &input = {}) {
    QProcess process;
    process.setWorkingDirectory(folder);
    process.start(qEnvironmentVariable("OMABLEND"), arguments);
    process.write(QByteArray(input).replace('\'', '"'));
    process.closeWriteChannel();
    if (!process.waitForFinished(120000))
        return {};
    return {process.exitCode(), QString::fromUtf8(process.readAllStandardOutput()), QString::fromUtf8(process.readAllStandardError())};
}
QByteArray bytesOf(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
} // namespace

class BakeTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        if (!PathTrace::available())
            QSKIP("Built without Embree");
        QVERIFY(m_folder.isValid());
    }

    // Four squares of different materials over one: each quarter of the
    // pictures says what its own is.
    void takesWhatOthersAreMadeOf() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Low'}, " + covering("Low") + ", "
                               "{'op': 'add', 'kind': 'plane', 'name': 'A', 'position': [-0.25, 0.02, -0.25], 'scale': 0.5, 'color': '#ff0000', 'roughness': 0.2, 'metallic': 1},"
                               "{'op': 'add', 'kind': 'plane', 'name': 'B', 'position': [0.25, 0.02, -0.25], 'scale': 0.5, 'color': '#00ff00', 'roughness': 0.9},"
                               "{'op': 'add', 'kind': 'plane', 'name': 'C', 'position': [-0.25, -0.02, 0.25], 'scale': 0.5, 'color': '#808080', 'roughness': 0.5, 'emission': 3},"
                               "{'op': 'add', 'kind': 'plane', 'name': 'D', 'position': [0.25, 0.02, 0.25], 'scale': [0.5, 1, 0.25], 'color': '#0000ff', 'roughness': 0.4}]"));
        const Bake::Baked baked = Bake::bake(jobOf(backend, {0}, {1, 2, 3, 4}, {Map::Color, Map::Normal, Map::Roughness, Map::Metallic, Map::Emission, Map::Opacity}), {});
        QVERIFY2(baked.problem.isEmpty(), qPrintable(baked.problem));
        QCOMPARE(baked.pictures.size(), 6);
        const Spots at(backend.objects()[0]);
        const QPoint a = at(-0.25f, -0.25f, 64), b = at(0.25f, -0.25f, 64), c = at(-0.25f, 0.25f, 64), d = at(0.25f, 0.25f, 64), none = at(0.25f, 0.45f, 64);
        const QImage color = pictureOf(baked, Map::Color).image, rough = pictureOf(baked, Map::Roughness).image, metal = pictureOf(baked, Map::Metallic).image;
        QCOMPARE(color.pixel(a), qRgb(255, 0, 0));
        QCOMPARE(color.pixel(b), qRgb(0, 255, 0));
        QCOMPARE(color.pixel(c), qRgb(128, 128, 128));
        QCOMPARE(color.pixel(d), qRgb(0, 0, 255));
        QVERIFY(std::abs(qRed(rough.pixel(a)) - 51) <= 1);
        QVERIFY(std::abs(qRed(rough.pixel(b)) - 230) <= 1);
        QCOMPARE(qRed(metal.pixel(a)), 255);
        QCOMPARE(qRed(metal.pixel(b)), 0);
        // What glows, by its colour, times what it was divided by.
        const Bake::Picture &glow = pictureOf(baked, Map::Emission);
        QCOMPARE(glow.image.pixel(a), qRgb(0, 0, 0));
        QVERIFY(std::abs(linear(qRed(glow.image.pixel(c))) * glow.strength - 3 * linear(128)) < 0.02);
        // They all face up, as the square does, which needs no picture.
        QVERIFY(pictureOf(baked, Map::Normal).image.isNull());
        // An eighth of it lies under nothing.
        QVERIFY2(std::abs(baked.missed - 0.125) < 0.02, qPrintable(QString::number(baked.missed)));
        const QImage solid = pictureOf(baked, Map::Opacity).image;
        QCOMPARE(qRed(solid.pixel(d)), 255);
        QCOMPARE(qRed(solid.pixel(none)), 0);
        // And has the colour of what is beside it, not black.
        QVERIFY(qBlue(color.pixel(none)) > 100);
    }

    // A slope over a flat square: the normal is known, and so are its signs.
    void normalsAreTangentSpace() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Low'}, " + covering("Low") + ", "
                               "{'op': 'add', 'kind': 'plane', 'name': 'Slope', 'rotation': [15, 0, 20], 'scale': 1.2}]"));
        Bake::Job job = jobOf(backend, {0}, {1}, {Map::Normal});
        job.reach = 0.5;
        const Bake::Baked baked = Bake::bake(job, {});
        const Bake::Picture &normal = pictureOf(baked, Map::Normal);
        // The same all over, and still not flat.
        QVERIFY(!normal.image.isNull());
        // It leans both ways, so that neither red nor green can be the wrong way round.
        const QVector3D up = objectTransform(backend.objects()[1]).mapVector(QVector3D(0, 1, 0)).normalized();
        QVERIFY(std::abs(up.x()) > 0.2f && std::abs(up.z()) > 0.2f);
        const Spots at(backend.objects()[0]);
        const QVector3D u = (at.corners[1] - at.corners[0]).normalized(), v = (at.corners[3] - at.corners[0]).normalized();
        const QVector3D want(QVector3D::dotProduct(up, u), QVector3D::dotProduct(up, v), up.y());
        QVERIFY((direction(normal.image.pixel(32, 32)) - want).length() < 0.015f);
        QVERIFY((direction(normal.image.pixel(5, 50)) - want).length() < 0.015f);
    }

    // A turned object of uneven scale, baked from itself with a normal map on
    // it, looks from every place as it did: the pictures say what was there.
    void bakesItselfWithItsOwnNormals() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': [2, 1, 0.5], 'rotation': [20, 30, 10], 'texture': {'image': 'builtin:brick'}}, {'op': 'duplicate', 'object': 'Box', 'name': 'Other'}]"));
        const SceneObject before = backend.objects()[0];
        QVector<QVector<QVector2D>> uvs;
        int islands = 0;
        QString error;
        QVERIFY(Bake::layOut({before}, 512, 4, &uvs, &islands, &error));
        QCOMPARE(uvs.size(), 1);
        QCOMPARE(uvs[0].size(), 24);
        QVERIFY(islands >= 1);
        SceneObject after = before;
        QVector<float> values;
        for (const QVector2D &at : std::as_const(uvs[0]))
            values << at.x() << at.y();
        after.mesh.attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, values};
        QVERIFY(Bake::layoutOf({after}).good());
        Bake::Job job = jobOf(backend, {0}, {}, {Map::Color, Map::Normal, Map::Roughness}, 512);
        job.onto = {after};
        const Bake::Baked baked = Bake::bake(job, {});
        QCOMPARE(baked.missed, 0.0);
        QVERIFY(baked.covered > 0.3);
        const QImage normal = pictureOf(baked, Map::Normal).image, color = pictureOf(baked, Map::Color).image;
        QVERIFY(!normal.isNull() && !color.isNull() && !pictureOf(baked, Map::Roughness).image.isNull());
        // Most of a brick wall is flat, and its joints lean; none of it is inside out.
        int flat = 0, leaning = 0;
        for (int y = 0; y < 512; ++y)
            for (int x = 0; x < 512; ++x) {
                const float z = direction(normal.pixel(x, y)).z();
                flat += z > 0.97f, leaning += z < 0.93f;
                QVERIFY(z > 0);
            }
        QVERIFY(flat > 512 * 512 / 2);
        QVERIFY2(leaning > 512 * 512 / 200, qPrintable(QString::number(leaning)));
    }

    // At a hard edge the rays of both faces are the same, so a rounded edge in
    // the detailed one is taken whole, and nothing is missed at the corners.
    void hardEdgesDontSplit() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Low', 'shading': 'flat'}, {'op': 'unwrap', 'object': 'Low', 'margin': 0.05},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'Round'}, {'op': 'modifier', 'object': 'Round', 'type': 'bevel', 'width': 0.1, 'segments': 6}]"));
        const Bake::Baked baked = Bake::bake(jobOf(backend, {0}, {1}, {Map::Normal}, 256), {});
        QVERIFY2(baked.missed == 0, qPrintable(QString::number(baked.missed)));
        const QImage normal = pictureOf(baked, Map::Normal).image;
        QVERIFY(!normal.isNull());
        // Along an edge of a face the normal leans half way over to the next,
        // which it can only where both faces' rays go the same way there.
        float most = 0;
        for (int y = 0; y < 256; ++y)
            for (int x = 0; x < 256; ++x)
                most = std::max(most, float(std::acos(std::clamp(direction(normal.pixel(x, y)).z(), -1.0f, 1.0f)) * 180 / M_PI));
        QVERIFY2(most > 43 && most < 58, qPrintable(QString::number(most)));
    }

    // The reach is found from the shapes: far enough for what stands out, and
    // not so far that the other side of a gap is taken.
    void findsTheReach() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Low', 'scale': 2}, {'op': 'add', 'kind': 'plane', 'name': 'High', 'scale': 2},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'Stud', 'scale': [0.3, 0.2, 0.3]}, {'op': 'add', 'kind': 'cube', 'name': 'Lamp', 'position': [0, 5, 0]}]"));
        double out = 0, in = 0;
        Bake::findReach({backend.objects()[0]}, {backend.objects()[1], backend.objects()[2]}, &out, &in);
        QVERIFY2(out > 0.1 && out < 0.13, qPrintable(QString::number(out)));
        QVERIFY2(in > 0.1 && in < 0.8, qPrintable(QString::number(in)));
        Bake::findReach({backend.objects()[0]}, {backend.objects()[1], backend.objects()[3]}, &out, &in);
        QVERIFY2(out < 0.02, qPrintable(QString::number(out)));
    }

    // A square in the open has all the light there is; one beside a wall that
    // is endless next to it has half of it at its foot.
    void saysHowOpenItIs() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Low'}, " + covering("Low") + ", {'op': 'add', 'kind': 'plane', 'name': 'Same'},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0.55, 5, 0], 'scale': [0.1, 10, 10]}]"));
        Bake::Job job = jobOf(backend, {0}, {1}, {Map::Occlusion}, 32, 64);
        {
            const Bake::Baked baked = Bake::bake(job, {});
            QVERIFY(pictureOf(baked, Map::Occlusion).image.isNull());
        }
        job = jobOf(backend, {0}, {1, 2}, {Map::Occlusion}, 32, 256);
        job.reach = 0.02;
        const Bake::Baked baked = Bake::bake(job, {});
        const QImage open = pictureOf(baked, Map::Occlusion).image;
        QVERIFY(!open.isNull());
        const Spots at(backend.objects()[0]);
        const int foot = qRed(open.pixel(at(0.48f, 0, 32))), far = qRed(open.pixel(at(-0.48f, 0, 32)));
        QVERIFY2(foot > 110 && foot < 165, qPrintable(QString::number(foot)));
        QVERIFY2(far > 235, qPrintable(QString::number(far)));
    }

    // Light by itself is what a white surface would send on; the whole look has
    // the colour in it, and the object's own simple stand-in casts no shadow.
    void lightIsWhatFallsThere() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'scene', 'environment': {'kind': 'studio', 'strength': 0}}, {'op': 'add', 'kind': 'cube', 'name': 'Low', 'scale': [1, 0.2, 1]}, "
                               "{'op': 'unwrap', 'object': 'Low'}, {'op': 'add', 'kind': 'plane', 'name': 'High', 'position': [0, 0.09, 0], 'color': '#808080', 'roughness': 1},"
                               "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'strength': 2, 'rotation': [-90, 0, 0]}]"));
        Bake::Job job = jobOf(backend, {0}, {1}, {Map::Light, Map::Look}, 64, 32);
        job.reach = 0.05;
        const Bake::Baked baked = Bake::bake(job, {});
        const Bake::Picture &light = pictureOf(baked, Map::Light), &look = pictureOf(baked, Map::Look);
        QVERIFY(!light.image.isNull() && !look.image.isNull());
        double lit = 0, looked = 0;
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x) {
                lit = std::max(lit, linear(qRed(light.image.pixel(x, y))) * light.strength);
                looked = std::max(looked, linear(qRed(look.image.pixel(x, y))) * look.strength);
            }
        QVERIFY2(std::abs(lit - 2) < 0.1, qPrintable(QString::number(lit)));
        QVERIFY2(looked > 0.8 * 2 * linear(128) && looked < 1.35 * 2 * linear(128), qPrintable(QString::number(looked)));
    }

    // Some programs read a normal map before an object's scale and some after,
    // so one that is wider than high goes out with its size in its mesh.
    void unevenOnesAreExportedEven() {
        const QString normal = m_folder.filePath("n.png");
        QImage flat(4, 4, QImage::Format_RGB888);
        flat.fill(QColor(128, 128, 255));
        QVERIFY(flat.save(normal));
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Bumpy', 'scale': [2, 1, 1]}, {'op': 'unwrap', 'object': 'Bumpy'}, {'op': 'duplicate', 'object': 'Bumpy', 'name': 'Plain'},"
                               "{'op': 'set', 'object': 'Bumpy', 'texture': {'normal': '" + normal + "'}}]"));
        const QByteArray glb = glbBytes(backend.objects(), nullptr);
        const QJsonObject json = QJsonDocument::fromJson(glb.mid(20, qFromLittleEndian<quint32>(glb.constData() + 12))).object();
        const auto node = [&](int i) { return json.value("nodes").toArray()[i].toObject(); };
        const auto width = [&](int i) {
            const int at = json.value("meshes").toArray()[node(i).value("mesh").toInt()].toObject().value("primitives").toArray()[0].toObject().value("attributes").toObject().value("POSITION").toInt();
            return json.value("accessors").toArray()[at].toObject().value("max").toArray()[0].toDouble();
        };
        QCOMPARE(node(0).value("scale").toArray(), QJsonArray({1.0, 1.0, 1.0}));
        QCOMPARE(width(0), 1.0);
        QCOMPARE(node(1).value("scale").toArray(), QJsonArray({2.0, 1.0, 1.0}));
        QCOMPARE(width(1), 0.5);
    }

    // A picture of what glows, black but for a little of it, lights the scene by
    // that little: the studio's light isn't put out by all the rest.
    void whatGlowsInAPictureLightsByIt() {
        const QString some = m_folder.filePath("some.png");
        QImage glow(64, 64, QImage::Format_RGB888);
        glow.fill(Qt::black);
        for (int y = 0; y < 16; ++y)
            for (int x = 0; x < 16; ++x)
                glow.setPixel(x, y, qRgb(255, 255, 255));
        QVERIFY(glow.save(some));
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'All', 'color': '#ffffff', 'emission': 2}, " + covering("All") + "]"));
        const double all = glowingLight(backend.objects());
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'All', 'color': '#ff0000', 'texture': {'emission': '" + some + "'}}]"));
        QVERIFY2(std::abs(glowingLight(backend.objects()) / all - 1 / 16.0) < 0.002, qPrintable(QString::number(glowingLight(backend.objects()) / all)));
    }

    void overlapsAreSeen() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Good'}, {'op': 'unwrap', 'object': 'Good'}, {'op': 'add', 'kind': 'cube', 'name': 'None'},"
                               "{'op': 'duplicate', 'object': 'Good', 'name': 'Twice'}, {'op': 'modifier', 'object': 'Twice', 'type': 'mirror'}]"));
        const QVector<SceneObject> &all = backend.objects();
        const Bake::Layout good = Bake::layoutOf({all[0]});
        QVERIFY(good.good());
        QVERIFY(good.coverage > 0.3);
        QCOMPARE(Bake::layoutOf({all[1]}).without, 0);
        QVERIFY(Bake::layoutOf({all[2]}).over[0] > 0.9);
        QVERIFY(!Bake::layoutOf({all[0], all[0]}).good());
        // Laid out together, neither is over the other, and each as large as it is.
        SceneObject small = all[0];
        small.scale = {0.5f, 0.5f, 0.5f};
        QVector<QVector<QVector2D>> uvs;
        int islands = 0;
        QString error;
        QVERIFY(Bake::layOut({all[0], small}, 512, 4, &uvs, &islands, &error));
        QVector<SceneObject> both{all[0], small};
        QVector<double> side;
        for (int i = 0; i < 2; ++i) {
            QVector<float> values;
            for (const QVector2D &at : std::as_const(uvs[i]))
                values << at.x() << at.y();
            both[i].mesh.attributes = {Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, values}};
            side << (uvs[i][1] - uvs[i][0]).length();
        }
        QVERIFY(Bake::layoutOf(both).good());
        QVERIFY2(std::abs(side[0] / side[1] - 2) < 0.02, qPrintable(QString::number(side[0] / side[1])));
    }

    // Half the size again and again, no copy takes in what no island has.
    void marginsLastToTheSmallCopies() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'color': '#ff0000'}, {'op': 'paint', 'object': 'Box', 'material': 'Top', 'faces': 'top', 'color': '#ff8000'}, {'op': 'unwrap', 'object': 'Box'}]"));
        const Bake::Baked baked = Bake::bake(jobOf(backend, {0}, {}, {Map::Color}, 128), {});
        QImage color = pictureOf(baked, Map::Color).image;
        while (color.width() >= 4) {
            for (int y = 0; y < color.height(); ++y)
                for (int x = 0; x < color.width(); ++x)
                    QVERIFY2(qRed(color.pixel(x, y)) >= 253, qPrintable(QString("%1 at %2").arg(qRed(color.pixel(x, y))).arg(color.width())));
            color = color.scaled(color.width() / 2, color.height() / 2, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        }
    }

    // A large picture is gone over more than once, so that not all that is
    // gathered is there at the same time, and comes out the same to the byte.
    void largePicturesTakeLessAtOnce() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Low'}, " + covering("Low") + ", "
                               "{'op': 'add', 'kind': 'sphere', 'name': 'A', 'position': [-0.25, 0, -0.25], 'scale': [0.5, 0.1, 0.5], 'color': '#ff4020', 'roughness': 0.2, 'metallic': 1},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'B', 'position': [0.25, 0, -0.25], 'scale': [0.45, 0.1, 0.45], 'color': '#20ff40', 'roughness': 0.9},"
                               "{'op': 'add', 'kind': 'torus', 'name': 'C', 'position': [0.2, 0.02, 0.2], 'scale': [0.5, 0.3, 0.5], 'color': '#808080', 'emission': 3},"
                               "{'op': 'add', 'kind': 'point', 'name': 'Lamp', 'position': [1, 2, 1]}]"));
        constexpr int size = 256;
        Bake::Job job = jobOf(backend, {0}, {1, 2, 3}, {Map::Color, Map::Normal, Map::Roughness, Map::Metallic, Map::Emission, Map::Occlusion, Map::Opacity, Map::Light, Map::Look},
                              size, 4);
        const Bake::Baked together = Bake::bake(job, {});
        // As it is for one of 4096, whose texels are so many times as many.
        constexpr int larger = (Bake::maxSize / size) * (Bake::maxSize / size);
        job.room /= larger;
        double last = 0;
        bool forward = true;
        const Bake::Baked apart = Bake::bake(job, [&](double share) {
            forward = forward && share >= last && share <= 1 + 1e-9;
            last = share;
            return true;
        });
        QVERIFY(forward && last > 1 - 1e-9);
        QCOMPARE(apart.pictures.size(), 9);
        for (int i = 0; i < apart.pictures.size(); ++i) {
            const Bake::Picture &a = apart.pictures[i], &b = together.pictures[i];
            QCOMPARE(a.map, job.maps[i]);
            QVERIFY2(!a.image.isNull() && a.image == b.image && a.strength == b.strength, qPrintable(Bake::mapName(a.map)));
        }
        QCOMPARE(apart.missed, together.missed);
        // The cleaner takes 400 MB beside it, and the program its own.
        const double megabytes = double(apart.held) * larger / 1e6;
        QVERIFY2(megabytes < 1000, qPrintable(QString("%1 MB, and %2 MB in one go").arg(megabytes).arg(double(together.held) * larger / 1e6)));
    }

    void stopsWhenTold() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'unwrap', 'object': 'Box'}]"));
        int asked = 0;
        const Bake::Baked baked = Bake::bake(jobOf(backend, {0}, {}, {Map::Occlusion}, 256, 64), [&](double) { return ++asked < 4; });
        QVERIFY(baked.stopped);
        QVERIFY(baked.pictures.isEmpty());
    }

    // The command from end to end: from others onto one with no coordinates.
    void commandBakesFromOthers() {
        const QString folder = fresh("others");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'Low'}, {'op': 'add', 'kind': 'cube', 'name': 'Fine A', 'color': '#ff0000', 'roughness': 0.3, 'clearcoat': 1},"
                     "{'op': 'modifier', 'object': 'Fine A', 'type': 'bevel', 'width': 0.08, 'segments': 4},"
                     "{'op': 'add', 'kind': 'sphere', 'name': 'Fine B', 'position': [0, 0.5, 0], 'scale': 0.2, 'color': '#0000ff', 'roughness': 0.3, 'clearcoat': 1},"
                     "{'op': 'collection', 'name': 'Fine', 'objects': ['Fine A', 'Fine B']}]").code, 0);
        const Ran dry = run({"bake", "s.omablend", "--object", "Low", "--from", "Fine", "--size", "128", "--dry-run", "--json"}, folder);
        QCOMPARE(dry.code, 0);
        QVERIFY(!QDir(folder + "/textures").exists());
        const Ran ran = run({"bake", "s.omablend", "--object", "Low", "--from", "Fine", "--size", "128", "--samples", "16", "--hide", "--json"}, folder);
        QVERIFY2(ran.code == 0, qPrintable(ran.err));
        const QJsonObject json = ran.json();
        QVERIFY(json.value("ok").toBool() && json.value("written").toBool());
        QVERIFY(json.value("missed").toDouble() < 0.001);
        QCOMPARE(json.value("maps").toArray().size(), 6);
        Backend after;
        QVERIFY(after.open(folder + "/s.omablend"));
        const SceneObject &low = after.objects()[0];
        const SceneTexture &texture = low.material.texture;
        QVERIFY(ownTextureCoordinates(low.mesh));
        QCOMPARE(texture.image, folder + "/textures/Low-color.png");
        QCOMPARE(texture.normal, folder + "/textures/Low-normal.png");
        QVERIFY(!texture.occlusion.isEmpty() && QFileInfo::exists(texture.occlusion));
        // The same all over is a number, and what all of them have is carried.
        QVERIFY(texture.roughness.isEmpty() && texture.metallic.isEmpty() && texture.emission.isEmpty() && texture.opacity.isEmpty());
        QVERIFY(std::abs(low.material.roughness - 0.3f) < 0.003f);
        QCOMPARE(low.material.metallic, 0.0f);
        QCOMPARE(low.material.layers.clearcoat, 1.0f);
        QCOMPARE(low.color, QColor(Qt::white));
        QVERIFY(!after.objects()[1].visible && !after.objects()[2].visible);
        QCOMPARE(QDir(folder + "/textures").entryList(QDir::Files | QDir::Hidden).size(), 3);

        // Again: the pictures there stay, as undo needs them, and the new are numbered.
        const QByteArray first = bytesOf(texture.image);
        QCOMPARE(run({"bake", "s.omablend", "--object", "Low", "--from", "Fine", "--size", "64", "--samples", "4", "--maps", "color"}, folder).code, 0);
        QCOMPARE(bytesOf(texture.image), first);
        QVERIFY(QFileInfo::exists(folder + "/textures/Low-2-color.png"));
        Backend again;
        QVERIFY(again.open(folder + "/s.omablend"));
        QCOMPARE(again.objects()[0].material.texture.image, folder + "/textures/Low-2-color.png");
        // Those that weren't asked for are worn still, as the coordinates are the same.
        QCOMPARE(again.objects()[0].material.texture.normal, texture.normal);
        // Unless told to write over them.
        QCOMPARE(run({"bake", "s.omablend", "--object", "Low", "--from", "Fine", "--size", "64", "--samples", "4", "--maps", "color", "--replace"}, folder).code, 0);
        QVERIFY(bytesOf(texture.image) != first);
        QCOMPARE(QDir(folder + "/textures").entryList(QDir::Files | QDir::Hidden).size(), 4);
    }

    // Several materials and a recipe's modifiers become one set of pictures.
    void commandBakesAnObjectItself() {
        const QString folder = fresh("itself");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'color': '#ff0000'}, {'op': 'paint', 'object': 'Box', 'material': 'Top', 'faces': 'top', 'color': '#00ff00', 'metallic': 1},"
                     "{'op': 'modifier', 'object': 'Box', 'type': 'array', 'count': 2, 'offset': [2, 0, 0]}]").code, 0);
        const Ran few = run({"bake", "s.omablend", "--object", "Box", "--maps", "occlusion", "--json"}, folder);
        QCOMPARE(few.code, 1);
        QVERIFY2(few.err.contains("several materials"), qPrintable(few.err));
        const Ran ran = run({"bake", "s.omablend", "--object", "Box", "--size", "128", "--samples", "8", "--json"}, folder);
        QVERIFY2(ran.code == 0, qPrintable(ran.err));
        QVERIFY(ran.out.contains("modifiers of"));
        Backend after;
        QVERIFY(after.open(folder + "/s.omablend"));
        const SceneObject &box = after.objects()[0];
        QVERIFY(box.parts.isEmpty() && box.modifiers.isEmpty());
        QCOMPARE(box.mesh.faces.size(), 12);
        QVERIFY(Bake::layoutOf({box}).good());
        const QImage color(box.material.texture.image);
        QVERIFY(!color.isNull());
        int red = 0, green = 0;
        for (int y = 0; y < 128; ++y)
            for (int x = 0; x < 128; ++x)
                red += color.pixel(x, y) == qRgb(255, 0, 0), green += color.pixel(x, y) == qRgb(0, 255, 0);
        QVERIFY(green > 1000 && red > 3 * green);
        QCOMPARE(box.material.metallic, 1.0f);
        QVERIFY(!box.material.texture.metallic.isEmpty());
    }

    void commandSharesPicturesAmongSeveral() {
        const QString folder = fresh("atlas");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'color': '#ff0000'}, {'op': 'add', 'kind': 'sphere', 'name': 'B', 'position': [2, 0, 0], 'color': '#0000ff'}]").code, 0);
        const Ran ran = run({"bake", "s.omablend", "--object", "A", "--object", "B", "--maps", "color", "--size", "128", "--samples", "4"}, folder);
        QVERIFY2(ran.code == 0, qPrintable(ran.err));
        Backend after;
        QVERIFY(after.open(folder + "/s.omablend"));
        QCOMPARE(after.objects()[0].material.texture.image, after.objects()[1].material.texture.image);
        QVERIFY(Bake::layoutOf({after.objects()[0], after.objects()[1]}).good());
        // Each finds its own colour where it lies.
        const QImage color(after.objects()[0].material.texture.image);
        for (int i = 0; i < 2; ++i) {
            const float *uv = ownTextureCoordinates(after.objects()[i].mesh)->values.constData();
            float u = 0, v = 0;
            const qsizetype corners = after.objects()[i].mesh.faces[0].size();
            for (qsizetype c = 0; c < corners; ++c)
                u += uv[2 * c] / corners, v += uv[2 * c + 1] / corners;
            QCOMPARE(color.pixel(int(u * 128), int((1 - v) * 128)), i ? qRgb(0, 0, 255) : qRgb(255, 0, 0));
        }
    }

    // Coordinates somebody made aren't thrown away, and nothing that fails
    // leaves anything.
    void commandRefusesAndLeavesNothing() {
        const QString folder = fresh("refuses");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'attribute', 'object': 'Box', 'name': 'uv', 'on': 'corner', 'type': 'vector2', 'value': [0.5, 0.5]},"
                     "{'op': 'add', 'kind': 'plane', 'name': 'Twice'}, " + QByteArray(covering("Twice").toUtf8()) + ", {'op': 'modifier', 'object': 'Twice', 'type': 'array', 'count': 2, 'offset': [2, 0, 0]},"
                     "{'op': 'add', 'kind': 'cube', 'name': 'Far', 'position': [50, 0, 0]}, {'op': 'add', 'kind': 'sun', 'name': 'Sun'}]").code, 0);
        const QByteArray scene = bytesOf(folder + "/s.omablend");
        const auto refused = [&](const QStringList &options, const QString &with) {
            const Ran ran = run(QStringList{"bake", "s.omablend", "--size", "32", "--samples", "1"} + options, folder);
            if (ran.code != 1 || !ran.err.contains(with) || bytesOf(folder + "/s.omablend") != scene || QDir(folder + "/textures").exists()) {
                qWarning("%d: %s", ran.code, qPrintable(ran.err));
                return false;
            }
            return true;
        };
        QVERIFY(refused({"--object", "Twice"}, "overlap"));
        QVERIFY(refused({"--object", "Twice"}, "--unwrap"));
        QVERIFY(refused({"--object", "Twice", "--unwrap", "--from", "Far"}, "lies within"));
        QVERIFY(refused({"--object", "Sun"}, "no surface"));
        QVERIFY(refused({"--object", "Far", "--from", "Far"}, "leave --from out"));
        QVERIFY(refused({"--object", "Far", "--maps", "colour"}, "The maps are"));
        QVERIFY(refused({"--object", "Far", "--maps", "look,color"}, "look has the light"));
        QVERIFY(refused({"--object", "Far", "--reach", "1"}, "goes with --from"));
        QVERIFY(refused({"--object", "Far", "--out", ""}, "--out"));
        // Laid out anew it can be done.
        QCOMPARE(run({"bake", "s.omablend", "--size", "32", "--samples", "1", "--object", "Twice", "--unwrap", "--out", "t.omablend"}, folder).code, 0);
        QCOMPARE(bytesOf(folder + "/s.omablend"), scene);
        // A folder that can't be written to.
        if (QFile file(folder + "/taken"); file.open(QIODevice::WriteOnly))
            file.write("x");
        const Ran ran = run({"bake", "s.omablend", "--size", "32", "--samples", "16", "--object", "Far", "--maps", "occlusion,color", "--pictures", "taken/in"}, folder);
        QVERIFY(ran.code == 1 || !ran.out.contains(".png"));
        QCOMPARE(bytesOf(folder + "/taken"), QByteArray("x"));
    }

    // The window has it as one step, which undo takes back.
    void oneStepInTheWindow() {
        const QString folder = fresh("window");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'color': '#ff0000'}, {'op': 'paint', 'object': 'Box', 'material': 'Top', 'faces': 'top', 'color': '#00ff00'}]").code, 0);
        Backend window;
        QVERIFY(window.open(folder + "/s.omablend"));
        LiveSession session(&window);
        const SceneObject before = window.objects()[0];
        QProcess process;
        process.setWorkingDirectory(folder);
        process.start(qEnvironmentVariable("OMABLEND"), {"bake", "s.omablend", "--object", "Box", "--size", "64", "--samples", "4"});
        QTRY_COMPARE_WITH_TIMEOUT(process.state(), QProcess::NotRunning, 60000);
        const QString err = QString::fromUtf8(process.readAllStandardError());
        QVERIFY2(process.exitCode() == 0, qPrintable(err));
        QVERIFY(process.readAllStandardOutput().contains("open window"));
        QVERIFY(!window.objects()[0].material.texture.image.isEmpty() && window.objects()[0].parts.isEmpty());
        window.undo();
        QVERIFY(window.objects()[0].material.texture.image.isEmpty());
        QCOMPARE(window.objects()[0].parts, before.parts);
        QCOMPARE(window.objects()[0].mesh, before.mesh);
    }

    // A mesh or a material alone may be shared with one that wears something
    // else: that one looks as it did.
    void onlyWhatWearsTheSameIsDressed() {
        const QString folder = fresh("sharing");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'A', 'texture': {'image': 'builtin:wood'}}, {'op': 'duplicate', 'object': 'A', 'name': 'Mesh', 'linked': true},"
                     "{'op': 'duplicate', 'object': 'A', 'name': 'Both', 'linked': true}, {'op': 'unlink', 'object': 'Mesh', 'share': 'material'},"
                     "{'op': 'set', 'object': 'Mesh', 'texture': {'image': 'builtin:brick'}}, {'op': 'add', 'kind': 'sphere', 'name': 'Material'},"
                     "{'op': 'link', 'object': 'Material', 'to': 'A', 'share': 'material'}]").code, 0);
        Backend before;
        QVERIFY(before.open(folder + "/s.omablend"));
        QCOMPARE(before.objects()[1].meshId, before.objects()[0].meshId);
        const Ran baked = run({"bake", "s.omablend", "--object", "A", "--size", "64", "--samples", "4", "--maps", "color", "--json"}, folder);
        QVERIFY2(baked.code == 0, qPrintable(baked.err));
        QVERIFY2(baked.out.contains("no longer shares"), qPrintable(baked.out));
        Backend after;
        QVERIFY(after.open(folder + "/s.omablend"));
        QVERIFY(after.objects()[0].material.texture.image.endsWith("A-color.png"));
        for (int row : {1, 2, 3}) {
            QCOMPARE(after.objects()[row].mesh, before.objects()[row].mesh);
            QCOMPARE(after.objects()[row].material, before.objects()[row].material);
        }
        // With none but those that wear the same, they go along.
        QCOMPARE(run({"edit", "t.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'B', 'texture': {'image': 'builtin:wood'}}, {'op': 'duplicate', 'object': 'B', 'name': 'Twin', 'linked': true}]").code, 0);
        const Ran twins = run({"bake", "t.omablend", "--object", "B", "--size", "64", "--samples", "4", "--maps", "color", "--json"}, folder);
        QVERIFY(twins.code == 0 && twins.out.contains("worn there too"));
        Backend both;
        QVERIFY(both.open(folder + "/t.omablend"));
        QCOMPARE(both.objects()[0].meshId, both.objects()[1].meshId);
        QCOMPARE(both.objects()[1].material, both.objects()[0].material);
    }

    void replaceLeavesWhatOthersWear() {
        const QString folder = fresh("replace");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'texture': {'image': 'builtin:brick'}}]").code, 0);
        const QStringList bake{"--object", "Box", "--size", "64", "--samples", "4", "--maps", "color", "--replace"};
        QCOMPARE(run(QStringList{"bake", "s.omablend"} + bake, folder).code, 0);
        QCOMPARE(run({"variant", "new", "s.omablend", "green"}, folder).code, 0);
        QCOMPARE(run({"edit", "s.variants/green.omablend", "--ops", "-"}, folder, "[{'op': 'set', 'object': 'Box', 'color': '#00ff00'}]").code, 0);
        const QByteArray worn = bytesOf(folder + "/textures/Box-color.png");
        QVERIFY(!worn.isEmpty());
        const Ran baked = run(QStringList{"bake", "s.variants/green.omablend"} + bake, folder);
        QVERIFY2(baked.code == 0 && baked.out.contains("worn by something else"), qPrintable(baked.out + baked.err));
        QCOMPARE(bytesOf(folder + "/textures/Box-color.png"), worn);
        QVERIFY(QFileInfo::exists(folder + "/textures/Box-2-color.png"));
        // Its own it writes over.
        QCOMPARE(run({"edit", "o.omablend", "--new", "--ops", "-"}, folder, "[{'op': 'add', 'kind': 'cube', 'name': 'Own', 'texture': {'image': 'builtin:brick'}}]").code, 0);
        QStringList own = bake;
        own[1] = "Own";
        QCOMPARE(run(QStringList{"bake", "o.omablend"} + own, folder).code, 0);
        const QString image = folder + "/textures/Own-color.png";
        const QByteArray first = bytesOf(image);
        QVERIFY(!first.isEmpty());
        QVERIFY(QFile::copy(image, image + ".before-bake"));
        QCOMPARE(run(QStringList{"bake", "o.omablend"} + own, folder).code, 0);
        QVERIFY(QFileInfo::exists(image) && !QFileInfo::exists(folder + "/textures/Own-2-color.png"));
        QCOMPARE(bytesOf(image + ".before-bake"), first);

        // Baking to a copy leaves both the original file and its images alone.
        const QByteArray scene = bytesOf(folder + "/o.omablend"), original = bytesOf(image);
        own[3] = "32";
        const Ran copy = run(QStringList{"bake", "o.omablend"} + own + QStringList{"--out", "copy.omablend"}, folder);
        QVERIFY2(copy.code == 0, qPrintable(copy.err));
        QCOMPARE(bytesOf(folder + "/o.omablend"), scene);
        QCOMPARE(bytesOf(image), original);
        Backend other;
        QVERIFY(other.open(folder + "/copy.omablend"));
        QCOMPARE(other.objects()[0].material.texture.image, folder + "/textures/Own-2-color.png");
        QCOMPARE(QImage(folder + "/textures/Own-2-color.png").width(), 32);

        // The scene itself needs a different name from either picture.
        const QStringList command = QStringList{"bake", "o.omablend"} + own;
        QCOMPARE(run(command + QStringList{"--out", image}, folder).code, 1);
        QCOMPARE(bytesOf(image), original);
        QCOMPARE(run(command + QStringList{"--out", "New-color.png", "--name", "New", "--pictures", "."}, folder).code, 1);
        QVERIFY(!QFileInfo::exists(folder + "/New-color.png"));
    }

    void replaceLeavesLinksAlone() {
        const QString folder = fresh("links"), scene = folder + "/s.omablend", pictures = folder + "/textures";
        QCOMPARE(run({"edit", "s.omablend", "--new"}, folder, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'texture': {'image': 'builtin:brick'}}]").code, 0);
        QVERIFY(QDir().mkpath(pictures));
        QVERIFY(QFile::copy(scene, folder + "/other"));
        const QByteArray before = bytesOf(folder + "/other");
        QVERIFY(QFile::link(folder + "/other", pictures + "/Box-color.png"));
        QVERIFY(QFile::link(folder + "/missing", pictures + "/Box-2-color.png"));
        const Ran baked = run({"bake", "s.omablend", "--object", "Box", "--size", "64", "--samples", "4", "--maps", "color", "--replace"}, folder);
        QVERIFY2(baked.code == 0, qPrintable(baked.err));
        QCOMPARE(bytesOf(folder + "/other"), before);
        QVERIFY(!QFileInfo::exists(folder + "/missing"));
        QVERIFY(QFileInfo(pictures + "/Box-color.png").isSymLink());
        QVERIFY(QFileInfo(pictures + "/Box-2-color.png").isSymLink());
        QVERIFY(QFileInfo::exists(pictures + "/Box-3-color.png"));
    }

    void keysAndEmptyFolders() {
        const QString folder = fresh("small");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder,
                     "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'key', 'object': 'Box', 'channel': 'roughness', 'keys': [{'frame': 1, 'value': 0}, {'frame': 9, 'value': 1}]},"
                     "{'op': 'add', 'kind': 'cube', 'name': 'Plain'}]").code, 0);
        const Ran keyed = run({"bake", "s.omablend", "--object", "Box", "--size", "64", "--samples", "4"}, folder);
        QVERIFY2(keyed.code == 1 && keyed.err.contains("keys on roughness") && keyed.err.contains("unkey"), qPrintable(keyed.err));
        QCOMPARE(run({"bake", "s.omablend", "--object", "Box", "--size", "64", "--samples", "4", "--maps", "occlusion"}, folder).code, 0);
        // Every map a number: no picture, and no folder for it.
        QCOMPARE(run({"bake", "s.omablend", "--object", "Plain", "--size", "64", "--samples", "4", "--maps", "color", "--pictures", "else/where"}, folder).code, 0);
        QVERIFY(!QFileInfo::exists(folder + "/else"));
    }

    // The window is in the middle of a drag when it is done: it waits, and
    // told to stop there it leaves all as it was.
    void stopsWhileTheWindowIsBusy() {
#ifdef Q_OS_UNIX
        const QString folder = fresh("busy");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'texture': {'image': 'builtin:brick'}}]").code, 0);
        Backend window;
        QVERIFY(window.open(folder + "/s.omablend"));
        LiveSession session(&window);
        const int box = window.objects()[0].id;
        window.previewTransform(box, {5, 0, 0}, {}, {1, 1, 1});
        QProcess process;
        process.setWorkingDirectory(folder);
        process.start(qEnvironmentVariable("OMABLEND"), {"bake", "s.omablend", "--object", "Box", "--size", "64", "--samples", "4", "--maps", "color"});
        QByteArray said;
        QTRY_VERIFY_WITH_TIMEOUT((said += process.readAllStandardError()).contains("Waiting up to 600 seconds"), 60000);
        process.terminate();
        QTRY_COMPARE_WITH_TIMEOUT(process.state(), QProcess::NotRunning, 20000);
        QCOMPARE(process.exitCode(), 1);
        window.commitTransform(box);
        QTest::qWait(300);
        QCOMPARE(window.objects()[0].material.texture.image, QString("builtin:brick"));
        QVERIFY(!QDir(folder + "/textures").exists());
#endif
    }

    void stoppedCommandLeavesNothing() {
#ifdef Q_OS_UNIX
        const QString folder = fresh("stopped");
        QCOMPARE(run({"edit", "s.omablend", "--new", "--ops", "-"}, folder, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'color': '#ff0000'}]").code, 0);
        const QByteArray scene = bytesOf(folder + "/s.omablend");
        QProcess process;
        process.setWorkingDirectory(folder);
        process.start(qEnvironmentVariable("OMABLEND"), {"bake", "s.omablend", "--object", "Box", "--maps", "light", "--size", "2048", "--samples", "4096"});
        QByteArray told;
        while (!told.contains("Baking") && process.waitForReadyRead(30000))
            told += process.readAllStandardError(), process.setReadChannel(QProcess::StandardError);
        process.terminate();
        QVERIFY(process.waitForFinished(30000));
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 1);
        QCOMPARE(bytesOf(folder + "/s.omablend"), scene);
        QVERIFY(!QDir(folder + "/textures").exists());
#endif
    }

private:
    QString fresh(const QString &name) {
        QDir(m_folder.path()).mkpath(name);
        return m_folder.filePath(name);
    }
    QTemporaryDir m_folder;
};

QTEST_MAIN(BakeTests)
#include "bake_tests.moc"
