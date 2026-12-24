// The layers of a surface: a clear coat, a sheen and light under the skin.
// Light is neither made nor lost by any of them, each does what it is for,
// and each is kept by the file, undo, the operations, diff, merge and glTF.

#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "describe.h"
#include "gltfexport.h"
#include "gltfimport.h"
#include "gltflayers.h"
#include "objectgroups.h"
#include "pathtrace.h"
#include "scenediff.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"

namespace {
QByteArray json(QByteArray text) { return text.replace('\'', '"'); }
bool apply(Backend &backend, const QByteArray &text, QString *error = nullptr) {
    const QJsonDocument document = QJsonDocument::fromJson(json(text));
    if (!document.isArray())
        qFatal("Bad test JSON: %s", text.constData());
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, document.array(), &results, &why, &failedAt);
    if (error)
        *error = why;
    return ok;
}
float linear(int byte) {
    const float c = byte / 255.0f;
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}
struct Light {
    float r = 0, g = 0, b = 0;
};
// The mean light of a square of a picture round a place.
Light around(const QImage &image, int x0, int y0, int half) {
    Light sum;
    int count = 0;
    for (int y = y0 - half; y < y0 + half; ++y)
        for (int x = x0 - half; x < x0 + half; ++x, ++count) {
            const QRgb pixel = image.pixel(x, y);
            sum.r += linear(qRed(pixel)), sum.g += linear(qGreen(pixel)), sum.b += linear(qBlue(pixel));
        }
    return {sum.r / count, sum.g / count, sum.b / count};
}
float middle(const QImage &image, int half = 4) { return around(image, image.width() / 2, image.height() / 2, half).g; }

// Light 0.2 of full white from everywhere: whatever sends on all it gets,
// and makes none, can't be told from it.
constexpr int greyByte = 124;
const QByteArray eye = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 30}";
const QByteArray all = "'clearcoat': 0.8, 'clearcoatRoughness': 0.15, 'sheen': 0.4, 'sheenRoughness': 0.3, 'sheenColor': '#ff8040', "
                       "'subsurface': 0.7, 'subsurfaceRadius': 0.25, 'subsurfaceColor': '#ff5938'";
MaterialLayers allLayers() {
    MaterialLayers layers;
    layers.clearcoat = 0.8f, layers.clearcoatRoughness = 0.15f;
    layers.sheen = 0.4f, layers.sheenRoughness = 0.3f, layers.sheenColor = QColor("#ff8040");
    layers.subsurface = 0.7f, layers.subsurfaceRadius = 0.25f, layers.subsurfaceColor = QColor("#ff5938");
    return layers;
}
} // namespace

class LayersTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;
    QString m_grey;

    QImage draw(Backend &backend, const Environment &environment, int samples = 128) {
        PathTrace::Settings settings;
        settings.size = {64, 48};
        settings.samples = samples;
        settings.denoise = false;
        settings.background = QColor(10, 200, 30);
        SceneObject camera;
        for (const SceneObject &object : backend.objects())
            if (object.isCamera())
                camera = object;
        return PathTrace::render(backend.objects(), camera, environment, settings).image;
    }
    Environment grey(double strength = 1) const {
        Environment environment;
        environment.kind = "image";
        environment.image = m_grey;
        environment.strength = strength;
        return environment;
    }
    // A ball in light that comes evenly from everywhere, 17 pixels in radius.
    QImage ball(const QByteArray &look, int samples = 256) {
        Backend backend;
        if (!apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'shading': 'smooth', " + look
                                + "}, {'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 20}]"))
            qFatal("Bad look: %s", look.constData());
        return draw(backend, grey(), samples);
    }

private slots:
    void initTestCase() {
        QVERIFY(m_folder.isValid());
        m_grey = m_folder.filePath("grey.png");
        QImage image(32, 16, QImage::Format_RGB888);
        image.fill(QColor(greyByte, greyByte, greyByte));
        QVERIFY(image.save(m_grey));
    }

    void evenLightIsNeitherMadeNorLost_data() {
        QTest::addColumn<QByteArray>("look");
        QTest::newRow("coat on matte") << QByteArray("'roughness': 1, 'clearcoat': 1");
        QTest::newRow("rough coat on plastic") << QByteArray("'roughness': 0.3, 'clearcoat': 1, 'clearcoatRoughness': 1");
        QTest::newRow("half a coat on metal") << QByteArray("'metallic': 1, 'roughness': 0.4, 'clearcoat': 0.5, 'clearcoatRoughness': 0.3");
        QTest::newRow("satin") << QByteArray("'roughness': 1, 'sheen': 1, 'sheenRoughness': 0.2");
        QTest::newRow("velvet") << QByteArray("'roughness': 1, 'sheen': 1, 'sheenRoughness': 0.5");
        QTest::newRow("felt") << QByteArray("'roughness': 1, 'sheen': 1, 'sheenRoughness': 1");
        QTest::newRow("sheen on metal") << QByteArray("'metallic': 1, 'roughness': 0.5, 'sheen': 0.6");
        QTest::newRow("shallow wax") << QByteArray("'roughness': 1, 'subsurface': 1, 'subsurfaceRadius': 0.01");
        QTest::newRow("wax") << QByteArray("'roughness': 1, 'subsurface': 1, 'subsurfaceRadius': 0.1");
        QTest::newRow("deep wax") << QByteArray("'roughness': 0.4, 'subsurface': 0.5, 'subsurfaceRadius': 2");
        QTest::newRow("skin") << QByteArray("'roughness': 1, 'subsurface': 1, 'subsurfaceRadius': 0.2, 'subsurfaceColor': '#ff5938'");
        QTest::newRow("all") << QByteArray("'roughness': 0.5, 'clearcoat': 1, 'clearcoatRoughness': 0.1, 'sheen': 0.5, 'subsurface': 0.5");
        // Half glass keeps 0.974 without any layers too, some of its light
        // bouncing about inside past the last bounce that is followed.
        QTest::newRow("all, half glass") << QByteArray("'roughness': 0.1, 'transmission': 0.5, 'clearcoat': 1, 'sheen': 0.5, 'subsurface': 0.5");
    }
    void evenLightIsNeitherMadeNorLost() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QFETCH(QByteArray, look);
        const QImage image = ball("'color': '#ffffff', " + look);
        const float expected = linear(greyByte), within = look.contains("transmission") ? 0.05f : 0.03f;
        // Its middle, and close to its edge, where the layers send on most.
        // The edge on four sides, as a few pixels alone are grainy.
        Light edge;
        for (const auto &[x, y] : {std::pair(18, 24), std::pair(46, 24), std::pair(32, 10), std::pair(32, 38)}) {
            const Light side = around(image, x, y, 1);
            edge.r += side.r / 4, edge.g += side.g / 4, edge.b += side.b / 4;
        }
        for (const Light light : {around(image, 32, 24, 6), edge})
            for (const float part : {light.r, light.g, light.b})
                QVERIFY2(std::abs(part - expected) < within * expected, qPrintable(QString("%1, not %2").arg(part).arg(expected)));
    }

    // Whatever it is over, a layer never makes light.
    void noLayerMakesLight_data() {
        QTest::addColumn<QByteArray>("look");
        for (const char *color : {"#000000", "#c04020", "#808080"})
            for (const char *layers : {"'clearcoat': 1", "'sheen': 1, 'sheenRoughness': 0.2", "'sheen': 1, 'sheenRoughness': 1",
                                       "'subsurface': 1, 'subsurfaceColor': '#ff2010'", "'clearcoat': 1, 'clearcoatRoughness': 1, 'sheen': 1, 'subsurface': 1"})
                QTest::addRow("%s %s", color, layers) << QByteArray("'color': '") + color + "', " + layers;
    }
    void noLayerMakesLight() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QFETCH(QByteArray, look);
        const QImage image = ball(look, 64);
        const float expected = linear(greyByte);
        for (const Light light : {around(image, 32, 24, 6), around(image, 18, 24, 1)})
            for (const float part : {light.r, light.g, light.b})
                QVERIFY2(part < 1.04f * expected, qPrintable(QString("%1 of %2").arg(part).arg(expected)));
    }

    // Light that wanders comes out as bright as the matte colour asks, each
    // colour its own.
    void subsurfaceKeepsTheColour() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const QByteArray look = "'color': '#d09060', 'roughness': 1";
        const Light matte = around(ball(look), 32, 24, 6), wax = around(ball(look + ", 'subsurface': 1, 'subsurfaceRadius': 0.02"), 32, 24, 6);
        for (const auto &[a, b] : {std::pair(matte.r, wax.r), std::pair(matte.g, wax.g), std::pair(matte.b, wax.b)})
            QVERIFY2(std::abs(a - b) < 0.08f * a, qPrintable(QString("%1 as wax, %2 as paint").arg(b).arg(a)));
    }

    // A strip of light on a card: under the skin it spreads into the dark
    // beside it, red farther than blue where the colour says so.
    void lightSpreadsUnderTheSkin() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const auto card = [&](const QByteArray &look) {
            Backend backend;
            if (!apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Card', 'scale': [4, 4, 1], 'position': [0, 0, -0.5], 'color': '#ffffff', 'roughness': 1" + look
                                    + "}, {'op': 'add', 'kind': 'cube', 'name': 'Shade', 'scale': [4, 6, 0.1], 'position': [2.1, 0, 6]},"
                                      " {'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, 0, 0], 'strength': 0.6}, " + eye + "]"))
                qFatal("Bad card");
            return draw(backend, grey(0), 256);
        };
        // The shadow's edge is at 0.1: 34 of 64 across. Eight pixels, a third
        // of a unit, into it.
        const auto dark = [](const QImage &image) { return around(image, 43, 24, 2); };
        const Light paint = dark(card("")), wax = dark(card(", 'subsurface': 1, 'subsurfaceRadius': 0.2")),
                    skin = dark(card(", 'subsurface': 1, 'subsurfaceRadius': 0.2, 'subsurfaceColor': '#ff5938'"));
        QVERIFY2(paint.g < 0.004f, qPrintable(QString::number(paint.g)));
        QVERIFY2(wax.g > 0.02f, qPrintable(QString::number(wax.g)));
        QVERIFY2(skin.r > 1.5f * skin.b, qPrintable(QString("%1 red, %2 blue").arg(skin.r).arg(skin.b)));
    }

    // An open sheet has no inside for light to wander in, so it is plain.
    void anOpenSheetHasNoInside() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const auto sheet = [&](const QByteArray &look) {
            Backend backend;
            if (!apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Sheet', 'rotation': [90, 0, 0], 'scale': 3" + look + "}, " + eye + "]"))
                qFatal("Bad sheet");
            return draw(backend, grey(), 16);
        };
        QCOMPARE(sheet(", 'subsurface': 1"), sheet(""));
    }

    // A black matte ball facing the light is black but for the coat's glint.
    void aCoatHasAGlintOfItsOwn() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const auto lit = [&](const QByteArray &look) {
            Backend backend;
            if (!apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'shading': 'smooth', 'color': '#000000', 'roughness': 1, " + look
                                    + "}, {'op': 'add', 'kind': 'sun', 'name': 'Sun', 'rotation': [0, 0, 0], 'strength': 0.5}, " + eye + "]"))
                qFatal("Bad ball");
            return draw(backend, grey(0), 64);
        };
        const float bare = middle(lit("'clearcoat': 0"), 1), coated = middle(lit("'clearcoat': 1, 'clearcoatRoughness': 0.2"), 1);
        QVERIFY2(coated > 5 * bare && coated > 0.3f, qPrintable(QString("%1 bare, %2 coated").arg(bare).arg(coated)));
    }

    void sheenIsOnTheEdges() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const QImage image = ball("'color': '#000000', 'roughness': 1, 'sheen': 1, 'sheenRoughness': 0.3, 'sheenColor': '#4080ff'");
        const Light centre = around(image, 32, 24, 2), edge = around(image, 18, 24, 1);
        QVERIFY2(edge.b > 2 * centre.b, qPrintable(QString("%1 at the edge, %2 in the middle").arg(edge.b).arg(centre.b)));
        QVERIFY(edge.b > 2 * edge.r);
    }

    void theSamePictureTwice() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        QCOMPARE(ball(all, 8), ball(all, 8));
    }

    void theFileHoldsWhatDiffers() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Plain'}, {'op': 'add', 'kind': 'cube', 'name': 'Block', " + all + "}]"));
        const QJsonArray objects = QJsonDocument::fromJson(sceneToJson(backend.storedObjects())).object().value("objects").toArray();
        for (const QString &field : layerFields()) {
            QVERIFY2(!objects[0].toObject().contains(field), qPrintable(field));
            QVERIFY2(objects[1].toObject().contains(field), qPrintable(field));
        }
        QCOMPARE(objects[1].toObject().value("clearcoat").toDouble(), 0.8);
        QCOMPARE(objects[1].toObject().value("sheenColor").toString(), "#ff8040");
        const QString path = m_folder.filePath("layers.omablend");
        QVERIFY(backend.saveAs(path));
        Backend again;
        QVERIFY(again.open(path));
        QCOMPARE(again.objects()[0].material.layers, MaterialLayers());
        QCOMPARE(again.objects()[1].material.layers, allLayers());
        // Shared by two, it is written once with them.
        QVERIFY(apply(again, "[{'op': 'duplicate', 'object': 'Block', 'linked': true}]"));
        QVERIFY(again.saveAs(path));
        QVERIFY(backend.open(path));
        QCOMPARE(backend.objects().last().material.layers, allLayers());
        QVERIFY(backend.extraFields().isEmpty());
    }

    void badFieldsAreRefused_data() {
        QTest::addColumn<QByteArray>("field");
        QTest::addColumn<QString>("name");
        QTest::newRow("too much coat") << QByteArray("'clearcoat': 1.5") << "clearcoat";
        QTest::newRow("less than none") << QByteArray("'subsurfaceRadius': -1") << "subsurfaceRadius";
        QTest::newRow("a word") << QByteArray("'sheen': 'lots'") << "sheen";
        QTest::newRow("a colour's name") << QByteArray("'sheenColor': 'red'") << "sheenColor";
        QTest::newRow("a number for a colour") << QByteArray("'subsurfaceColor': 3") << "subsurfaceColor";
        QTest::newRow("a see-through colour") << QByteArray("'sheenColor': '#80ffffff'") << "sheenColor";
    }
    void badFieldsAreRefused() {
        QFETCH(QByteArray, field);
        QFETCH(QString, name);
        const auto opens = [](const QByteArray &kind, const QByteArray &fields, SceneError *error) {
            QVector<SceneObject> objects;
            return sceneFromJson(json("{'format': 'omablend', 'version': 3, 'objects': [{'name': 'A', 'position': [0, 0, 0], 'rotation': [0, 0, 0], "
                                      "'scale': [1, 1, 1], 'color': '#ffffff', 'kind': '" + kind + "', " + fields + "}]}"), &objects, error);
        };
        SceneError error;
        QVERIFY(!opens("cube", field, &error));
        QVERIFY2(error.args.contains(name), qPrintable(error.args.join(' ')));
        QVERIFY(opens("cube", all, &error));
        QVERIFY(!opens("sun", "'clearcoat': 0.5", &error));
        QVERIFY2(error.args.contains("clearcoat"), qPrintable(error.args.join(' ')));
    }

    void operationsAndUndo() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Block'}, {'op': 'add', 'kind': 'sun', 'name': 'Sun'}]"));
        const SceneState before = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Block', " + all + "}]"));
        QCOMPARE(backend.objects()[0].material.layers, allLayers());
        const QJsonObject changed = diffScenes(before, SceneState::of(backend)).value("changed").toArray()[0].toObject();
        QCOMPARE(changed.value("how").toArray(), QJsonArray{"changed the material of"});
        for (const QString &field : layerFields())
            QVERIFY2(changed.value("fields").toObject().contains(field), qPrintable(field));
        QCOMPARE(changed.value("fields").toObject().value("sheenColor").toObject().value("to").toString(), "#ff8040");

        const QJsonArray described = describeScene(backend.storedObjects(), backend.timing(), 1, {}).value("objects").toArray();
        QCOMPARE(described[0].toObject().value("material").toObject().value("subsurfaceRadius").toDouble(), 0.25);

        // Each field is a step of its own here; the window makes one of them all.
        for (int step = 0; step < layerFields().size(); ++step)
            backend.undo();
        QCOMPARE(backend.objects()[0].material.layers, MaterialLayers());
        const QJsonObject plain = describeScene(backend.storedObjects(), backend.timing(), 1, {}).value("objects").toArray()[0].toObject();
        QVERIFY(!plain.value("material").toObject().contains("clearcoat"));
        for (int step = 0; step < layerFields().size(); ++step)
            backend.redo();
        QCOMPARE(backend.objects()[0].material.layers, allLayers());

        QString error;
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Block', 'sheen': 2}]", &error));
        QVERIFY2(error.contains("sheen"), qPrintable(error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Block', 'sheenColor': 'mauvish'}]", &error));
        QVERIFY2(error.contains("sheenColor"), qPrintable(error));
        QVERIFY(!apply(backend, "[{'op': 'set', 'object': 'Sun', 'clearcoat': 1}]", &error));
        QVERIFY2(error.contains("clearcoat"), qPrintable(error));
    }

    void sharedMaterialsChangeTogether() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'duplicate', 'object': 'A', 'linked': true, 'name': 'B'}]"));
        backend.setMaterial({backend.objects()[0].id}, "clearcoat", 0.5);
        QCOMPARE(backend.objects()[1].material.layers.clearcoat, 0.5f);
        backend.setMaterialColor({backend.objects()[1].id}, "sheenColor", "#112233");
        QCOMPARE(backend.objects()[0].material.layers.sheenColor, QColor("#112233"));
    }

    void theWindowsSlidersAndColours() {
        Backend backend;
        const int id = backend.add("cube");
        backend.select(id);
        backend.previewMaterial({id}, "clearcoat", 0.3);
        backend.previewMaterial({id}, "clearcoat", 0.6);
        backend.commitMaterial();
        QCOMPARE(backend.selectedMaterial().value("clearcoat").toFloat(), 0.6f);
        backend.undo();
        QCOMPARE(backend.selectedMaterial().value("clearcoat").toFloat(), 0.0f);
        backend.previewMaterial({id}, "sheen", 0.6);
        backend.cancelMaterial();
        QCOMPARE(backend.objects()[0].material.layers.sheen, 0.0f);
        // Held to its range, and nothing that isn't one.
        backend.setMaterial({id}, "subsurfaceRadius", 1e9);
        QCOMPARE(backend.objects()[0].material.layers.subsurfaceRadius, MaterialLayers::maxSubsurfaceRadius);
        const MaterialLayers was = backend.objects()[0].material.layers;
        backend.setMaterialColor({id}, "sheenColor", QColor());
        backend.setMaterial({id}, "subsurface", std::nan(""));
        backend.setMaterial({id}, "sheenColor", 0.5);
        QCOMPARE(backend.objects()[0].material.layers, was);
    }

    // What the window draws in one go must have the same coat.
    void coatsAreNotDrawnAsOne() {
        ObjectLook a, b;
        QVERIFY(a == b);
        b.clearcoat = 1;
        QVERIFY(!(a == b));
        a.clearcoat = 1, b.clearcoatRoughness = 0.2f;
        QVERIFY(!(a == b));
    }

    void aPlainRenderSaysWhatItLeavesOut() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Block', 'clearcoat': 1}]"));
        QCOMPARE(PathTrace::leftOutUntraced(backend.objects()), QString());
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Wax', 'subsurface': 1}, {'op': 'add', 'kind': 'cube', 'name': 'Seat', 'sheen': 1},"
                               " {'op': 'add', 'kind': 'cube', 'name': 'Unseen', 'sheen': 1, 'visible': false}]"));
        const QString note = PathTrace::leftOutUntraced(backend.objects());
        QVERIFY2(note.contains("Wax, Seat shows"), qPrintable(note));
        QVERIFY(apply(backend, "[{'op': 'duplicate', 'object': 'Wax', 'count': 5}]"));
        QVERIFY(PathTrace::leftOutUntraced(backend.objects()).contains("and 4 more"));
    }

    void mergesWithOtherChanges() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Block'}]"));
        const SceneState base = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Block', 'position': [1, 2, 3]}]"));
        const SceneState mine = SceneState::of(backend);
        backend.undo();
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Block', " + all + "}]"));
        const MergeResult merged = mergeScenes(base, mine, SceneState::of(backend));
        QCOMPARE(merged.conflicts.size(), 0);
        QCOMPARE(merged.scene.objects[0].material.layers, allLayers());
        QCOMPARE(merged.scene.objects[0].position, QVector3D(1, 2, 3));
    }

    void throughGltfAndBack() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Block', " + all + "}, {'op': 'add', 'kind': 'cube', 'name': 'Plain'}]"));
        const QString path = m_folder.filePath("layers.glb");
        QString detail;
        QVERIFY(writeGlb(backend.storedObjects(), path, &detail));
        ObjImport read;
        QStringList leftOut;
        QVERIFY(readGltf(path, &read, nullptr, &leftOut));
        QVERIFY2(leftOut.isEmpty(), qPrintable(leftOut.join(' ')));
        QCOMPARE(read.objects.size(), 2);
        QCOMPARE(read.objects[1].material.layers, MaterialLayers());
        const MaterialLayers layers = read.objects[0].material.layers, wanted = allLayers();
        for (const LayerNumber &number : layerNumbers())
            QVERIFY2(std::abs(layers.*number.value - wanted.*number.value) < 1e-5f, qPrintable(number.name));
        for (const LayerColor &color : layerColors())
            QCOMPARE(layers.*color.value, wanted.*color.value);

        QJsonObject material;
        QJsonArray used;
        addGltfLayers(&material, wanted, &used);
        addGltfLayers(&material, wanted, &used);
        QCOMPARE(used, (QJsonArray{"KHR_materials_clearcoat", "KHR_materials_sheen"}));
        QJsonObject bare;
        QJsonArray none;
        addGltfLayers(&bare, {}, &none);
        QVERIFY(bare.isEmpty() && none.isEmpty());
        // What isn't as it should be is passed over.
        const QJsonObject odd = QJsonDocument::fromJson(json("{'extensions': {'KHR_materials_clearcoat': {'clearcoatFactor': 1, 'clearcoatTexture': {'index': 0}},"
                                                             " 'KHR_materials_sheen': {'sheenColorFactor': [1]}}, 'extras': {'omablend': {'subsurface': 7}}}")).object();
        QCOMPARE(gltfLayers(odd), MaterialLayers());
    }
};

QTEST_MAIN(LayersTests)
#include "layers_tests.moc"
