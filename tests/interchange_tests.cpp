// Interchange with other tools: Wavefront OBJ import, glTF and STL export,
// each through the Backend, the file dialog and the window. The readers and
// writers are checked against what their formats require, by reading what
// they wrote back byte by byte, never against another tool.
//
// Tests run on Qt Quick's software renderer, where Qt Quick 3D draws nothing,
// so the window tests only press keys and read the scene. Every window test
// fails on any QML warning.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuaternion>
#include <QVector4D>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <clocale>
#include <cmath>
#include <cstring>

#include "animationrender.h"
#include "backend.h"
#include "filepicker.h"
#include "gltfexport.h"
#include "meshedit.h"
#include "meshes.h"
#include "objexport.h"
#include "objimport.h"
#include "qmltypes.h"
#include "scenefile.h"
#include "shownscene.h"
#include "stlexport.h"
#include "theme.h"
#include "translator.h"

namespace {
bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// Answers in place of the desktop's dialog: it keeps every request, named
// for the format asked about, and the test answers the last one.
class FakePicker : public FilePicker {
public:
    using FilePicker::FilePicker;
    void openScene(const QString &folder) override { asked << "open", suggested << folder; }
    void saveScene(const QString &path) override { asked << "save", suggested << path; }
    void exportObj(const QString &path) override { asked << "obj", suggested << path; }
    void importModel(const QString &folder) override { asked << "import", suggested << folder; }
    void exportGltf(const QString &path) override { asked << "glb", suggested << path; }
    void exportStl(const QString &path) override { asked << "stl", suggested << path; }
    void exportUsd(const QString &path) override { asked << QFileInfo(path).suffix(), suggested << path; }

    void choose(const QString &path) { emit chosen(QUrl::fromLocalFile(path)); }
    void dismiss() { emit canceled(); }

    QStringList asked, suggested;
};

bool near(const QVector3D &a, const QVector3D &b, float within = 1e-4f) { return (a - b).length() < within; }

// Scale, then rotate, then translate, as Qt Quick 3D's Node does.
QMatrix4x4 modelOf(const SceneObject &object) {
    QMatrix4x4 model;
    model.translate(object.position);
    model.rotate(QQuaternion::fromEulerAngles(object.rotation));
    model.scale(object.scale);
    return model;
}

// How many steps undo holds, counted by taking them all back and redoing
// them, which leaves the scene as it was.
int undoSteps(Backend &backend) {
    const int selected = backend.selectedId();
    int steps = 0;
    for (; backend.canUndo(); ++steps)
        backend.undo();
    for (int i = 0; i < steps; ++i)
        backend.redo();
    backend.select(selected);
    return steps;
}

// The scene as the user sees it, to tell that a refusal changed nothing.
struct State {
    QVector<SceneObject> objects;
    int selected = -1;
    int steps = 0;
    bool dirty = false;
    explicit State(Backend &backend)
        : objects(backend.objects()), selected(backend.selectedId()), steps(undoSteps(backend)), dirty(backend.dirty()) {}
    bool operator==(const State &other) const {
        return objects == other.objects && selected == other.selected && steps == other.steps && dirty == other.dirty;
    }
};

// A scene with something of everything a writer must get right: a turned,
// stretched cube, a mirrored sphere, and a mesh edited down to polygons of
// several sizes.
QVector<SceneObject> sampleScene() {
    Backend backend;
    const int cube = backend.add("cube");
    backend.setTransform(cube, {1, 2, 3}, {10, 20, 30}, {1, 2, 0.5f});
    backend.setColor(cube, QColor("#ff8000"));
    const int sphere = backend.add("sphere");
    backend.setTransform(sphere, {-2, 0, 1}, {0, 45, 0}, {-1, 1, 1});
    backend.setColor(sphere, QColor("#0000ff"));
    const int cylinder = backend.add("cylinder");
    backend.setTransform(cylinder, {0, 1, -3}, {90, 0, 0}, {0.5f, 3, 0.5f});
    backend.setColor(cylinder, QColor("#ff8000"));
    return backend.objects();
}

// ---- glTF: the container as the specification lays it out.

struct Glb {
    QString problem; // Empty when the container is sound.
    QJsonObject json;
    QByteArray bin;
    bool hasBin = false;
};

quint32 word(const QByteArray &bytes, qsizetype at) {
    quint32 value = 0;
    if (at >= 0 && at + 4 <= bytes.size())
        memcpy(&value, bytes.constData() + at, 4);
    return qFromLittleEndian(value);
}

float floatAt(const QByteArray &bytes, qsizetype at) {
    const quint32 bits = word(bytes, at);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

Glb parseGlb(const QByteArray &bytes) {
    Glb glb;
    auto fail = [&](const QString &why) {
        glb.problem = why;
        return glb;
    };
    if (bytes.size() < 20)
        return fail("shorter than a header");
    if (word(bytes, 0) != 0x46546C67)
        return fail("no glTF magic");
    if (word(bytes, 4) != 2)
        return fail("not version 2");
    if (word(bytes, 8) != quint32(bytes.size()))
        return fail("header length is not the file's");
    const quint32 jsonLength = word(bytes, 12);
    if (word(bytes, 16) != 0x4E4F534A)
        return fail("the first chunk is not JSON");
    if (jsonLength % 4 || 20 + qsizetype(jsonLength) > bytes.size())
        return fail("JSON chunk length unaligned or past the end");
    const QByteArray json = bytes.mid(20, jsonLength);
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return fail("JSON chunk doesn't parse: " + error.errorString());
    // Padding is spaces, which the parser skips; anything else would be data.
    for (qsizetype i = json.lastIndexOf('}') + 1; i < json.size(); ++i) {
        if (json[i] != ' ')
            return fail("JSON chunk padded with something other than spaces");
    }
    glb.json = document.object();
    const qsizetype next = 20 + jsonLength;
    if (next == bytes.size())
        return glb;
    if (next + 8 > bytes.size())
        return fail("a partial chunk header after the JSON");
    const quint32 binLength = word(bytes, next);
    if (word(bytes, next + 4) != 0x004E4942)
        return fail("the second chunk is not BIN");
    if (binLength % 4 || next + 8 + qsizetype(binLength) != bytes.size())
        return fail("BIN chunk length unaligned or not to the end");
    glb.bin = bytes.mid(next + 8, binLength);
    glb.hasBin = true;
    return glb;
}

// Everything the specification asks of what this writer writes; empty when
// it all holds.
QString checkGltf(const Glb &glb) {
    const QJsonObject &root = glb.json;
    if (root.value("asset").toObject().value("version").toString() != "2.0")
        return "asset.version is not 2.0";
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (it.value().isArray() && it.value().toArray().isEmpty())
            return "empty top-level array " + it.key();
    }
    const QJsonArray buffers = root.value("buffers").toArray();
    if (buffers.size() > 1)
        return "more than one buffer";
    if (buffers.isEmpty() != !glb.hasBin)
        return "a buffer without a BIN chunk, or the other way";
    const qint64 bufferLength = buffers.isEmpty() ? 0 : buffers[0].toObject().value("byteLength").toInteger();
    if (glb.hasBin && (bufferLength > glb.bin.size() || glb.bin.size() - bufferLength >= 4))
        return "buffer length doesn't match the BIN chunk";
    const QJsonArray views = root.value("bufferViews").toArray();
    for (const QJsonValue &v : views) {
        const QJsonObject view = v.toObject();
        const qint64 offset = view.value("byteOffset").toInteger(), length = view.value("byteLength").toInteger();
        if (view.value("buffer").toInt(-1) != 0 || offset % 4 || length < 1 || offset + length > bufferLength)
            return "a buffer view out of its buffer";
    }
    const QJsonArray accessors = root.value("accessors").toArray();
    const QHash<QString, int> components{{"SCALAR", 1}, {"VEC3", 3}, {"VEC4", 4}};
    for (const QJsonValue &a : accessors) {
        const QJsonObject accessor = a.toObject();
        const int viewIndex = accessor.value("bufferView").toInt(-1);
        const int type = accessor.value("componentType").toInt();
        const int count = accessor.value("count").toInt();
        if (viewIndex < 0 || viewIndex >= views.size() || (type != 5126 && type != 5125) || count < 1
            || !components.contains(accessor.value("type").toString()))
            return "an accessor that isn't whole";
        // Each accessor has its view to itself, packed tight.
        if (qint64(count) * components.value(accessor.value("type").toString()) * 4
            != views[viewIndex].toObject().value("byteLength").toInteger())
            return "an accessor's count doesn't fill its view";
    }
    auto data = [&](int accessor, int element, int component) {
        const QJsonObject a = accessors[accessor].toObject();
        const qint64 offset = views[a.value("bufferView").toInt()].toObject().value("byteOffset").toInteger();
        return offset + (qint64(element) * components.value(a.value("type").toString()) + component) * 4;
    };
    const QJsonArray materials = root.value("materials").toArray();
    const QJsonArray meshes = root.value("meshes").toArray();
    for (const QJsonValue &m : meshes) {
        const QJsonArray primitives = m.toObject().value("primitives").toArray();
        if (primitives.isEmpty())
            return "a mesh with no primitives";
        for (const QJsonValue &p : primitives) {
            const QJsonObject primitive = p.toObject();
            const QJsonObject attributes = primitive.value("attributes").toObject();
            const int position = attributes.value("POSITION").toInt(-1);
            const int normal = attributes.value("NORMAL").toInt(-1);
            const int indices = primitive.value("indices").toInt(-1);
            if (position < 0 || normal < 0 || indices < 0 || position >= accessors.size() || normal >= accessors.size()
                || indices >= accessors.size())
                return "a primitive without its accessors";
            if (primitive.value("mode").toInt(4) != 4)
                return "a primitive that isn't triangles";
            const int material = primitive.value("material").toInt(-1);
            if (material < 0 || material >= materials.size())
                return "a primitive without a material";
            const QJsonObject positions = accessors[position].toObject();
            const int vertices = positions.value("count").toInt();
            if (accessors[normal].toObject().value("count").toInt() != vertices)
                return "normals and positions differ in count";
            if (positions.value("componentType").toInt() != 5126 || positions.value("type").toString() != "VEC3")
                return "positions aren't float triples";
            // min and max are required on positions, and must be exact.
            const QJsonArray low = positions.value("min").toArray(), high = positions.value("max").toArray();
            if (low.size() != 3 || high.size() != 3)
                return "positions without min and max";
            for (int c = 0; c < 3; ++c) {
                float lo = INFINITY, hi = -INFINITY;
                for (int v = 0; v < vertices; ++v) {
                    const float x = floatAt(glb.bin, data(position, v, c));
                    lo = std::min(lo, x);
                    hi = std::max(hi, x);
                }
                if (float(low[c].toDouble()) != lo || float(high[c].toDouble()) != hi)
                    return "positions' min or max isn't the data's";
            }
            for (int v = 0; v < vertices; ++v) {
                const QVector3D n(floatAt(glb.bin, data(normal, v, 0)), floatAt(glb.bin, data(normal, v, 1)),
                                  floatAt(glb.bin, data(normal, v, 2)));
                if (std::abs(n.length() - 1) > 1e-4f)
                    return "a normal that isn't unit length";
            }
            const QJsonObject index = accessors[indices].toObject();
            if (index.value("componentType").toInt() != 5125 || index.value("type").toString() != "SCALAR"
                || index.value("count").toInt() % 3)
                return "indices that aren't whole triangles";
            for (int i = 0; i < index.value("count").toInt(); ++i) {
                if (word(glb.bin, data(indices, i, 0)) >= quint32(vertices))
                    return "an index past the vertices";
            }
        }
    }
    // Factors are 0 to 1, and an extension a material uses is declared.
    const QJsonArray used = root.value("extensionsUsed").toArray();
    auto unit = [](const QJsonValue &value) { return value.isDouble() && value.toDouble() >= 0 && value.toDouble() <= 1; };
    for (const QJsonValue &m : materials) {
        const QJsonObject material = m.toObject();
        const QJsonObject pbr = material.value("pbrMetallicRoughness").toObject();
        if (!unit(pbr.value("metallicFactor")) || !unit(pbr.value("roughnessFactor")))
            return "a metallic or roughness factor outside 0 to 1";
        if (material.contains("emissiveFactor")) {
            const QJsonArray emissive = material.value("emissiveFactor").toArray();
            if (emissive.size() != 3 || !unit(emissive[0]) || !unit(emissive[1]) || !unit(emissive[2]))
                return "an emissive factor that isn't three numbers from 0 to 1";
        }
        const QJsonObject extensions = material.value("extensions").toObject();
        for (auto it = extensions.begin(); it != extensions.end(); ++it) {
            if (!used.contains(QJsonValue(it.key())))
                return "an extension used but not declared: " + it.key();
        }
    }
    const QJsonArray nodes = root.value("nodes").toArray();
    for (const QJsonValue &n : nodes) {
        const QJsonObject node = n.toObject();
        if (node.contains("mesh") && (node.value("mesh").toInt(-1) < 0 || node.value("mesh").toInt() >= meshes.size()))
            return "a node with a mesh that isn't there";
        const QJsonArray r = node.value("rotation").toArray();
        if (r.size() != 4 || std::abs(QVector4D(r[0].toDouble(), r[1].toDouble(), r[2].toDouble(), r[3].toDouble()).length() - 1) > 1e-5f)
            return "a rotation that isn't a unit quaternion";
    }
    // An animation: channels and samplers that are there, each sampler's
    // input float seconds that rise, with min and max as written, and an
    // output of as many values of the type its path takes; rotations unit
    // quaternions.
    const QHash<QString, QString> pathType{{"translation", "VEC3"}, {"rotation", "VEC4"}, {"scale", "VEC3"}};
    for (const QJsonValue &a : root.value("animations").toArray()) {
        const QJsonArray channels = a.toObject().value("channels").toArray();
        const QJsonArray samplers = a.toObject().value("samplers").toArray();
        if (channels.isEmpty() || samplers.isEmpty())
            return "an animation without channels or samplers";
        for (const QJsonValue &c : channels) {
            const QJsonObject channel = c.toObject();
            const int sampler = channel.value("sampler").toInt(-1);
            const QJsonObject target = channel.value("target").toObject();
            const int node = target.value("node").toInt(-1);
            const QString path = target.value("path").toString();
            if (sampler < 0 || sampler >= samplers.size() || node < 0 || node >= nodes.size() || !pathType.contains(path))
                return "a channel without its sampler, node or path";
            const QJsonObject s = samplers[sampler].toObject();
            const int input = s.value("input").toInt(-1), output = s.value("output").toInt(-1);
            if (input < 0 || input >= accessors.size() || output < 0 || output >= accessors.size())
                return "a sampler without its accessors";
            const QJsonObject in = accessors[input].toObject(), out = accessors[output].toObject();
            if (in.value("type").toString() != "SCALAR" || in.value("componentType").toInt() != 5126)
                return "a sampler input that isn't float seconds";
            const int count = in.value("count").toInt();
            float previous = -INFINITY;
            for (int k = 0; k < count; ++k) {
                const float t = floatAt(glb.bin, data(input, k, 0));
                if (t <= previous || t < 0)
                    return "sampler times that don't rise from 0";
                previous = t;
            }
            const QJsonArray low = in.value("min").toArray(), high = in.value("max").toArray();
            if (low.size() != 1 || high.size() != 1 || float(low[0].toDouble()) != floatAt(glb.bin, data(input, 0, 0))
                || float(high[0].toDouble()) != previous)
                return "a sampler input's min or max isn't the data's";
            if (out.value("type").toString() != pathType.value(path) || out.value("componentType").toInt() != 5126
                || out.value("count").toInt() != count)
                return "a sampler output that doesn't fit its path or its input";
            if (path == "rotation") {
                for (int k = 0; k < count; ++k) {
                    const QVector4D q(floatAt(glb.bin, data(output, k, 0)), floatAt(glb.bin, data(output, k, 1)),
                                      floatAt(glb.bin, data(output, k, 2)), floatAt(glb.bin, data(output, k, 3)));
                    if (std::abs(q.length() - 1) > 1e-4f)
                        return "a rotation key that isn't a unit quaternion";
                }
            }
        }
    }
    const QJsonArray scenes = root.value("scenes").toArray();
    if (root.value("scene").toInt(-1) < 0 || root.value("scene").toInt() >= scenes.size())
        return "no default scene";
    for (const QJsonValue &s : scenes) {
        for (const QJsonValue &n : s.toObject().value("nodes").toArray()) {
            if (n.toInt(-1) < 0 || n.toInt() >= nodes.size())
                return "a scene naming a node that isn't there";
        }
    }
    return {};
}

double linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

// ---- STL.

struct Stl {
    QByteArray header;
    quint32 count = 0;
    QVector<QVector3D> normals;
    QVector<std::array<QVector3D, 3>> triangles;
};

Stl parseStl(const QByteArray &bytes) {
    Stl stl;
    if (bytes.size() < 84)
        return stl;
    stl.header = bytes.left(80);
    stl.count = word(bytes, 80);
    for (qsizetype at = 84; at + 50 <= bytes.size(); at += 50) {
        auto vector = [&](qsizetype from) {
            return QVector3D(floatAt(bytes, from), floatAt(bytes, from + 4), floatAt(bytes, from + 8));
        };
        stl.normals << vector(at);
        stl.triangles << std::array<QVector3D, 3>{vector(at + 12), vector(at + 24), vector(at + 36)};
    }
    return stl;
}

// The volume the triangles enclose, positive when they all face outward.
double signedVolume(const Stl &stl) {
    double volume = 0;
    for (const auto &t : stl.triangles)
        volume += QVector3D::dotProduct(t[0], QVector3D::crossProduct(t[1], t[2])) / 6.0;
    return volume;
}

// ---- The window.

QQuickItem *findItem(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = findItem(child, name))
            return found;
    }
    return nullptr;
}

// The real window with a fake file dialog, as main.cpp wires it.
struct Window {
    QTemporaryDir dir;
    Translator translator;
    Theme theme;
    FakePicker picker;
    Backend backend{&picker};
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;

    Window()
        : translator((write(dir.filePath("language"), "en\n"), dir.filePath("language"))),
          theme(dir.filePath("omarchy")) {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        QObject::connect(&translator, &Translator::changed, &backend, &Backend::errorChanged);
        QObject::connect(&translator, &Translator::changed, &backend, &Backend::noticeChanged);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
    }
    ~Window() {
        QCoreApplication::removeTranslator(&translator);
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QGuiApplication::setLayoutDirection(Qt::LeftToRight);
    }

    bool load() {
        registerQmlTypes();
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("animationRender", new AnimationRender(&backend, nullptr, &engine));
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return false;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window || !QTest::qWaitForWindowExposed(window))
            return false;
        window->requestActivate();
        return QTest::qWaitForWindowActive(window);
    }

    QString path(const QString &name) const { return dir.filePath(name); }
    QQuickItem *item(const QString &name) const {
        if (auto *found = findItem(window->contentItem(), name))
            return found;
        auto *overlay = window->contentItem()->parentItem();
        return overlay ? findItem(overlay, name) : nullptr;
    }
    QObject *menu() const { return window->findChild<QObject *>("exportMenu"); }
    bool idle() const { return window->property("idle").toBool(); }
    void key(Qt::Key key, Qt::KeyboardModifiers modifiers = {}) const { QTest::keyClick(window, key, modifiers); }
    bool menuGone() const { return QTest::qWaitFor([this] { return !menu()->property("visible").toBool(); }); }
    bool clean() const {
        if (!warnings.isEmpty())
            qWarning().noquote() << warnings.join('\n');
        return warnings.isEmpty();
    }
};

const QByteArray twoBoxes = "# Two boxes\n"
                            "mtllib boxes.mtl\n"
                            "o Left\n"
                            "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
                            "usemtl red\n"
                            "f 1 2 3 4\n"
                            "o Right\n"
                            "v 2 0 0\nv 4 0 0\nv 4 2 0\n"
                            "usemtl blue\n"
                            "f -3 -2 -1\n";
const QByteArray boxesMtl = "newmtl red\nKd 1 0 0\nnewmtl blue\nKd 0 0 1\nd 0.5\n";
} // namespace

class InterchangeTests : public QObject {
    Q_OBJECT

private slots:
    void everyExportWritesTheModifiersCopies() {
        // A cube mirrored and arrayed is drawn as four cubes, so every
        // format writes four: 32 vertices and 24 faces in OBJ, 48 triangles
        // in glTF and STL. The scene itself keeps its one cube.
        Backend backend;
        const int cube = backend.add("cube", {0, 0.5f, 0});
        backend.addModifier(cube, "mirror");
        backend.addModifier(cube, "array");
        backend.setArrayOffset(cube, 1, {0, 0, 3});
        const QVector<SceneObject> objects = meshObjects(backend.objects());
        const ObjCounts obj = countObj(objects);
        QCOMPARE(obj.vertices, 32);
        QCOMPARE(obj.faces, 24);
        QCOMPARE(obj.triangles, 48);
        GltfCounts glb;
        glbBytes(objects, &glb);
        QCOMPARE(glb.triangles, 48);
        int stl = 0;
        stlBytes(objects, &stl);
        QCOMPARE(stl, 48);
        QCOMPARE(backend.objects()[0].mesh.faces.size(), qsizetype(6));
        // The OBJ written holds what countObj() says.
        QTemporaryDir dir;
        QVERIFY(backend.exportObj(dir.filePath("four.obj")));
        QFile file(dir.filePath("four.obj"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray text = file.readAll();
        QCOMPARE(text.count("\nv "), qsizetype(32));
        QCOMPARE(text.count("\nf "), qsizetype(24));
    }

    void everyExportWritesTheSubdividedFaces() {
        // Two levels make a cube 96 quads, 192 triangles, in every format,
        // with one normal a vertex in OBJ: Auto draws a subdivided mesh
        // smooth, and the export writes what is drawn.
        Backend backend;
        const int cube = backend.add("cube", {0, 0.5f, 0});
        backend.addModifier(cube, "subdivision");
        backend.setSubdivisionLevels(cube, 0, 2);
        const QVector<SceneObject> objects = meshObjects(backend.objects());
        const ObjCounts obj = countObj(objects);
        QCOMPARE(obj.vertices, 98);
        QCOMPARE(obj.faces, 96);
        QCOMPARE(obj.triangles, 192);
        GltfCounts glb;
        glbBytes(objects, &glb);
        QCOMPARE(glb.triangles, 192);
        int stl = 0;
        stlBytes(objects, &stl);
        QCOMPARE(stl, 192);
        QTemporaryDir dir;
        backend.setSubdivisionLevels(cube, 0, 1);
        QVERIFY(backend.exportObj(dir.filePath("round.obj")));
        QFile file(dir.filePath("round.obj"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray text = file.readAll();
        QCOMPARE(text.count("\nv "), qsizetype(26));
        QCOMPARE(text.count("\nf "), qsizetype(24));
        QCOMPARE(text.count("\nvn "), qsizetype(26));
    }

    void initTestCase() {
        QQuickStyle::setStyle("Material");
        QGuiApplication::setQuitOnLastWindowClosed(false);
    }

    // ---- OBJ import.

    void importReadsEveryIndexForm() {
        QTemporaryDir dir;
        const QString path = dir.filePath("forms.obj");
        QVERIFY(write(path, "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nv 0.5 1.5 0\n"
                            "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\n"
                            "f 1 2 3\n"
                            "f 1/1 2/2 3/3\n"
                            "f 1/1/1 2/2/1 3/3/1\n"
                            "f 1//1 2//1 3//1\n"
                            "f -5 -4 -3\n"
                            "f 1 2 3 5 4\n"
                            "f +1 +2 +3\n"));
        const ObjImport result = readObj(path);
        QVERIFY(result.ok());
        QCOMPARE(result.objects.size(), 1);
        const PolyMesh &mesh = result.objects[0].mesh;
        QCOMPARE(mesh.vertices.size(), 5);
        QCOMPARE(mesh.faces.size(), 7);
        for (int f = 0; f < 5; ++f)
            QCOMPARE(mesh.faces[f], (QVector<int>{0, 1, 2}));
        QCOMPARE(mesh.faces[5], (QVector<int>{0, 1, 2, 4, 3}));
        QCOMPARE(mesh.faces[6], (QVector<int>{0, 1, 2}));
        QVERIFY(isValidMesh(mesh));
        QCOMPARE(result.objects[0].kind, importedKind);
    }

    void importMakesAnObjectPerGroup() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("boxes.obj"), twoBoxes));
        QVERIFY(write(dir.filePath("boxes.mtl"), boxesMtl));
        ObjImport result = readObj(dir.filePath("boxes.obj"));
        QVERIFY(result.ok());
        QCOMPARE(result.objects.size(), 2);
        QCOMPARE(result.objects[0].name, QString("Left"));
        QCOMPARE(result.objects[1].name, QString("Right"));
        // Each takes only its own vertices, numbered from 0.
        QCOMPARE(result.objects[0].mesh.vertices.size(), 4);
        QCOMPARE(result.objects[1].mesh.vertices.size(), 3);
        QCOMPARE(result.objects[1].mesh.faces, (QVector<QVector<int>>{{0, 1, 2}}));
        QCOMPARE(result.objects[0].color, QColor(255, 0, 0));
        QCOMPARE(result.objects[1].color, QColor(0, 0, 255, 128));

        // `o` then `g` with no faces between names one object, after the
        // `o`; a `g` after faces starts another.
        QVERIFY(write(dir.filePath("named.obj"), "o Chair\ng Chair_wood\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"
                                                 "g Seat\nf 3 2 1\n"));
        result = readObj(dir.filePath("named.obj"));
        QCOMPARE(result.objects.size(), 2);
        QCOMPARE(result.objects[0].name, QString("Chair"));
        QCOMPARE(result.objects[1].name, QString("Seat"));

        // Neither: one object, named after the file. No .mtl: the default
        // colour.
        QVERIFY(write(dir.filePath("plain shape.obj"), "v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl gone\nf 1 2 3\n"));
        result = readObj(dir.filePath("plain shape.obj"));
        QCOMPARE(result.objects.size(), 1);
        QCOMPARE(result.objects[0].name, QString("plain shape"));
        QCOMPARE(result.objects[0].color, SceneObject().color);
    }

    void importFindsTheMtlBesideTheFile() {
        // No mtllib line: the .mtl of the same name beside it.
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("tri.obj"), "v 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl green\nf 1 2 3\n"));
        QVERIFY(write(dir.filePath("tri.mtl"), "newmtl green\r\nKa 0 0 0\r\nKd 0 0.5 0\r\n"));
        const ObjImport result = readObj(dir.filePath("tri.obj"));
        QCOMPARE(result.objects[0].color, QColor(0, 128, 0));
    }

    void importCentresEachObject() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("boxes.obj"), twoBoxes));
        const ObjImport result = readObj(dir.filePath("boxes.obj"));
        QCOMPARE(result.objects[0].position, QVector3D(0.5f, 0.5f, 0));
        QCOMPARE(result.objects[0].mesh.vertices[0], QVector3D(-0.5f, -0.5f, 0));
        QCOMPARE(result.objects[1].position, QVector3D(3, 1, 0));
        QCOMPARE(result.objects[1].mesh.vertices[2], QVector3D(1, 1, 0));
        for (const SceneObject &object : result.objects) {
            QCOMPARE(object.rotation, QVector3D());
            QCOMPARE(object.scale, QVector3D(1, 1, 1));
        }
    }

    void importIgnoresWhatItCantHold() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("extras.obj"), "v 0 0 0 1\nv 1 0 0 0.5 0.5 0.5\nv 0 1 0\nv 1 1 0\n"
                                                  "vt 0 0\nvn 0 0 1\nvp 0.5\n"
                                                  "s 1\ns off\n"
                                                  "p 1\nl 1 2 3\n"
                                                  "cstype bspline\ndeg 3\ncurv 0 1 1 2 3 4\nparm u 0 1\nend\n"
                                                  "surf 0 1 0 1 1 2 3 4\n"
                                                  "mg 1\nlod 1\nbevel off\nshadow_obj s.obj\n"
                                                  "f 1 2 4 3\n"));
        const ObjImport result = readObj(dir.filePath("extras.obj"));
        QVERIFY(result.ok());
        QCOMPARE(result.objects.size(), 1);
        QCOMPARE(result.objects[0].mesh.faces.size(), 1);
        QCOMPARE(result.objects[0].mesh.vertices.size(), 4);
    }

    // As Blender 5.3 writes them: linear colours, a coat that goes to 4, and a
    // library whose name has a space.
    void importReadsBlendersMaterials() {
        QTemporaryDir dir;
        QImage picture(4, 4, QImage::Format_RGB32);
        picture.fill(QColor(128, 128, 255));
        QVERIFY(picture.save(dir.filePath("a picture.png")));
        QVERIFY(write(dir.filePath("my scene.obj"), "# Blender 5.3.1\nmtllib my scene.mtl\no A\nv 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\n"
                                                    "usemtl Paint\nf 1 2 3\no B\nusemtl Lamp\nf 1 2 3\no C\nusemtl Glass\nf 1 2 3\n"
                                                    "o D\nusemtl Tiled\nf 1/1 2/2 3/3\no E\nusemtl Old\nf 1 2 3\n"));
        QVERIFY(write(dir.filePath("my scene.mtl"), "# Blender 5.3.1 MTL File: 'my scene.blend'\n"
                                                    "newmtl Paint\nKd 0.1 0.1 0.8\nKe 0 0 0\nNi 1.5\nd 0.5\nillum 3\nPr 0.5\nPm 0.2\nPs 0.4\nPc 2.8\nPcr 0.1\n"
                                                    "newmtl Lamp\nKd 0 0 0\nKe 5 2.5 0.5\nPr 0.5\n"
                                                    "newmtl Glass\nKd 0.9 1 1\nNi 1.33\nPr 0.05\nTf 1 1 1\n"
                                                    "newmtl Tiled\nKd 0.8 0.8 0.8\nPr 0.5\nmap_Kd -o 0.1 0.2 0 -s 3 2 1 a picture.png\n"
                                                    "map_Pr -o 0.1 0.2 0 -s 3 2 1 a picture.png\nmap_Bump -o 0.1 0.2 0 -s 3 2 1 -bm 1.000000 a picture.png\n"
                                                    "newmtl Old\nNs 250\nKa 0.7 0.7 0.7\nKd 0.8 0.05 0.05\nillum 3\n"));
        const ObjImport result = readObj(dir.filePath("my scene.obj"));
        QVERIFY(result.ok());
        QCOMPARE(result.leftOut, QStringList());
        QCOMPARE(result.objects.size(), 5);
        const auto close = [](float a, float b) { return std::abs(a - b) < 1e-4f; };
        const SceneObject &paint = result.objects[0], &lamp = result.objects[1], &glass = result.objects[2], &tiled = result.objects[3], &old = result.objects[4];
        QCOMPARE(paint.color, QColor(89, 89, 231, 128));
        QVERIFY(close(paint.material.metallic, 0.2f) && close(paint.material.roughness, 0.5f));
        QVERIFY(close(paint.material.layers.clearcoat, 0.7f) && close(paint.material.layers.clearcoatRoughness, 0.1f));
        QVERIFY(close(paint.material.layers.sheen, 0.4f));
        QCOMPARE(lamp.color, QColor(255, 188, 89));
        QVERIFY(close(lamp.material.emission, 5));
        QVERIFY(close(glass.material.transmission, 1) && close(glass.material.ior, 1.33f));
        QCOMPARE(tiled.color, QColor(Qt::white));
        QVERIFY(!tiled.material.texture.image.isEmpty() && !tiled.material.texture.normal.isEmpty() && !tiled.material.texture.roughness.isEmpty());
        QCOMPARE(tiled.material.roughness, 1.0f);
        QCOMPARE(result.images.size(), 1);
        // Moved and repeated as the image is.
        const Attribute &uv = tiled.mesh.attributes[0];
        const QVector<float> laid{0.1f, 0.2f, 3.1f, 0.2f, 0.1f, 2.2f};
        for (int i = 0; i < 6; ++i)
            QVERIFY2(close(uv.values[i], laid[i]), qPrintable(QString::number(uv.values[i])));
        QVERIFY(close(old.material.roughness, 0.5f) && close(old.material.metallic, 0.7f));
    }

    void importSaysWhatAnObjLoses() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkdir("in"));
        QImage picture(4, 4, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(dir.filePath("secret.png")) && picture.save(dir.filePath("in/here.png")));
        QVERIFY(write(dir.filePath("in/a.obj"), "mtllib a.mtl lost.mtl\nv 0 0 0 1 0 0\nv 1 0 0\nv 0 1 0\nl 1 2\ncurv 0 1 1 2\nusemtl M\nf 1 2 3\nusemtl N\nf 1 3 2\n"));
        // Tf says nothing of glass from most programs, nor an Ni of 1.
        QVERIFY(write(dir.filePath("in/a.mtl"), "newmtl M\nKd 1 1 1\nNi 1\nTf 1 1 1\nTr 0.25\nmap_Kd ../secret.png\nmap_Ks here.png\n"
                                                "newmtl N\nKd 1 1 1\nmap_Kd here.png\nmap_Tr here.png\n"));
        const ObjImport result = readObj(dir.filePath("in/a.obj"));
        QVERIFY(result.ok());
        const SceneObject &object = result.objects[0];
        QCOMPARE(object.material.transmission, 0.0f);
        QCOMPARE(object.material.ior, SurfaceMaterial::defaultIor);
        QCOMPARE(object.color.alpha(), 191);
        QVERIFY(!object.material.texture.isSet());
        QCOMPARE(result.images.size(), 1);
        const QString said = result.leftOut.join('\n');
        for (const char *what : {"Points and lines", "Curves and surfaces", "lost.mtl", "secret.png (it isn't in this file's folder)", "map_Ks", "map_Tr",
                                 "no texture coordinates", "Vertex colours"})
            QVERIFY2(said.contains(what), qPrintable(QString(what) + "\n" + said));
        QVERIFY(!said.contains("a.mtl"));
    }

    // The file that says the materials is beside the .obj or below it, too:
    // what it names is copied to the scene.
    void importReadsNoMaterialsFromElsewhere() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("in/below") && QDir(dir.path()).mkpath("out"));
        const auto obj = [&](const QString &library) {
            return write(dir.filePath("in/a.obj"), "mtllib " + library.toUtf8() + "\nv 0 0 0\nv 1 0 0\nv 0 1 0\nusemtl M\nf 1 2 3\n");
        };
        QVERIFY(write(dir.filePath("out/far.mtl"), "newmtl M\nKd 1 0 0\n") && write(dir.filePath("in/below/near.mtl"), "newmtl M\nKd 0 1 0\n"));
        for (const QString &library : {QString("../out/far.mtl"), dir.filePath("out/far.mtl"), QString("below/../../out/far.mtl")}) {
            QVERIFY(obj(library));
            const ObjImport result = readObj(dir.filePath("in/a.obj"));
            QVERIFY(result.ok() && result.objects[0].color != QColor(Qt::red));
            QVERIFY(!result.leftOut.isEmpty());
        }
        QVERIFY(obj("below/near.mtl"));
        QCOMPARE(readObj(dir.filePath("in/a.obj")).objects[0].color, QColor("#00ff00"));
        // One that names where it was on another computer is found by its name.
        QVERIFY(write(dir.filePath("in/far.mtl"), "newmtl M\nKd 0 0 1\n") && obj("C:\\models\\far.mtl"));
        QCOMPARE(readObj(dir.filePath("in/a.obj")).objects[0].color, QColor(Qt::blue));
    }

    void importReadsLinesAsWritten() {
        // Windows line endings, comments at the start and the end of lines,
        // tabs, and a statement continued over lines with a backslash.
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("lines.obj"), "# made elsewhere\r\n"
                                                 "o Joined#1 # the name ends at the comment\r\n"
                                                 "v\t0 0 0\r\n"
                                                 "v 1 \\\r\n  0 0\r\n"
                                                 "v 1 1 0   # corner\r\n"
                                                 "v 0 1 0\r\n"
                                                 "\r\n"
                                                 "f 1 2 \\\n3 4\r\n"));
        const ObjImport result = readObj(dir.filePath("lines.obj"));
        QVERIFY(result.ok());
        QCOMPARE(result.objects[0].name, QString("Joined#1"));
        QCOMPARE(result.objects[0].mesh.faces, (QVector<QVector<int>>{{0, 1, 2, 3}}));
        QCOMPARE(result.objects[0].position + result.objects[0].mesh.vertices[1], QVector3D(1, 0, 0));
    }

    void importSkipsAByteOrderMark() {
        // Left in, it would hide the first vertex and shift every face.
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("bom.obj"), "\xEF\xBB\xBFv 0 0 0\nv 1 0 0\nv 0 1 0\nv 5 5 5\nf 1 2 3\n"));
        const ObjImport result = readObj(dir.filePath("bom.obj"));
        QVERIFY(result.ok());
        QCOMPARE(result.objects[0].position, QVector3D(0.5f, 0.5f, 0));
    }

    void importReadsPointsWhateverTheLocale() {
        // A Danish desktop writes 0,5; the file says 0.5 either way.
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("p.obj"), "v 0.5 -1.25e1 3\nv 1.5 0 0\nv 0 1.5 0\nf 1 2 3\n"));
        const QLocale before;
        QLocale::setDefault(QLocale(QLocale::Danish, QLocale::Denmark));
        const QByteArray cLocale = std::setlocale(LC_NUMERIC, nullptr);
        std::setlocale(LC_NUMERIC, "da_DK.UTF-8");
        const ObjImport result = readObj(dir.filePath("p.obj"));
        std::setlocale(LC_NUMERIC, cLocale.constData());
        QLocale::setDefault(before);
        QVERIFY(result.ok());
        const SceneObject &object = result.objects[0];
        QCOMPARE(object.position + object.mesh.vertices[0], QVector3D(0.5f, -12.5f, 3));
    }

    void importDropsFacesThatFoldBack() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("folds.obj"), "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
                                                 "f 1 2 2\n"        // Two corners: dropped.
                                                 "f 1 1 2 3\n"      // A repeat in a row: kept as a triangle.
                                                 "f 1 2 3 1\n"      // Closed on its start: the same.
                                                 "f 1 2 1 3\n"));   // Folds back: dropped.
        const ObjImport result = readObj(dir.filePath("folds.obj"));
        QVERIFY(result.ok());
        QCOMPARE(result.droppedFaces, 2);
        QCOMPARE(result.objects[0].mesh.faces, (QVector<QVector<int>>{{0, 1, 2}, {0, 1, 2}}));
        // What's left is a mesh the scene file takes back.
        QVERIFY(isValidMesh(result.objects[0].mesh));
    }

    void importRefuses_data() {
        QTest::addColumn<QByteArray>("contents");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("line");
        const QByteArray v = "v 0 0 0\nv 1 0 0\nv 0 1 0\n";
        QTest::newRow("no faces") << QByteArray(v + "l 1 2\n") << int(SceneError::ImportNoFaces) << QString();
        QTest::newRow("empty") << QByteArray() << int(SceneError::ImportNoFaces) << QString();
        QTest::newRow("only folded faces") << QByteArray(v + "f 1 2 2\n") << int(SceneError::ImportNoFaces) << QString();
        QTest::newRow("index past the end") << QByteArray(v + "f 1 2 3\nf 1 2 9\n") << int(SceneError::ImportBadIndex) << "5";
        QTest::newRow("index zero") << QByteArray(v + "f 0 1 2\n") << int(SceneError::ImportBadIndex) << "4";
        QTest::newRow("negative past the start") << QByteArray(v + "f -1 -2 -4\n") << int(SceneError::ImportBadIndex) << "4";
        QTest::newRow("not a number") << QByteArray(v + "f 1 two 3\n") << int(SceneError::ImportBadIndex) << "4";
        QTest::newRow("short vertex") << QByteArray("v 1 2\n" + v + "f 2 3 4\n") << int(SceneError::ImportBadVertex) << "1";
        QTest::newRow("comma vertex") << QByteArray(v + "v 0,5 1 2\nf 1 2 3\n") << int(SceneError::ImportBadVertex) << "4";
        QTest::newRow("nan vertex") << QByteArray(v + "v nan 0 0\nf 1 2 3\n") << int(SceneError::ImportBadVertex) << "4";
        QTest::newRow("infinite vertex") << QByteArray(v + "v 0 inf 0\nf 1 2 3\n") << int(SceneError::ImportBadVertex) << "4";
    }

    void importRefuses() {
        // A file Omablend can't take changes nothing: not the objects, the
        // selection, undo, or whether there is unsaved work.
        QFETCH(QByteArray, contents);
        QFETCH(int, kind);
        QFETCH(QString, line);
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("bad.obj"), contents));
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("scene.omablend")));
        const State before(backend);
        QVERIFY(!backend.importModel(dir.filePath("bad.obj")));
        QVERIFY(State(backend) == before);
        QCOMPARE(int(backend.errorKind().kind), kind);
        QCOMPARE(backend.errorKind().args.first(), QString("bad.obj"));
        if (!line.isEmpty())
            QCOMPARE(backend.errorKind().args.value(1), line);
        QVERIFY(backend.error().startsWith("bad.obj"));
    }

    void importRefusesWhatItCantRead() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        const State before(backend);
        QVERIFY(!backend.importModel(dir.filePath("missing.obj")));
        QVERIFY(State(backend) == before);
        QCOMPARE(backend.errorKind().kind, SceneError::ReadFailed);
        QVERIFY(backend.error().startsWith("Could not open missing.obj"));
    }

    void importRefusesAFileTooLarge() {
        // Measured before it is read: a sparse file a byte over the limit
        // takes no time to make, and none to refuse.
        QTemporaryDir dir;
        QFile huge(dir.filePath("huge.obj"));
        QVERIFY(huge.open(QIODevice::WriteOnly));
        QVERIFY(huge.resize(maxObjBytes + 1));
        huge.close();
        Backend backend;
        backend.add("cube");
        const State before(backend);
        QVERIFY(!backend.importModel(huge.fileName()));
        QVERIFY(State(backend) == before);
        QCOMPARE(backend.errorKind().kind, SceneError::ImportTooLarge);
        QCOMPARE(backend.error(), QString("huge.obj is larger than 64 MB, more than Omablend imports."));

        // The limit holds whatever the file is.
        QVERIFY(write(dir.filePath("boxes.obj"), twoBoxes));
        QCOMPARE(readObj(dir.filePath("boxes.obj"), 64).error.kind, SceneError::ImportTooLarge);
        QVERIFY(readObj(dir.filePath("boxes.obj"), twoBoxes.size()).ok());
    }

    // A name of megabytes is cut, two that differ at their ends still do, and
    // none is cut in the midst of a letter.
    void importCutsLongNames() {
        const QByteArray face = "\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf -3 -2 -1\n", much(2000000, 'n');
        // A family of four, which is one letter of eleven, and an e with an accent beside it.
        const QByteArray family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D\xF0\x9F\x91\xA7\xE2\x80\x8D\xF0\x9F\x91\xA6";
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("names.obj"), "o " + much + "1" + face + "o " + much + "2" + face + "o " + QByteArray(115, 'a') + family + " end" + face
                                                     + "o " + QByteArray(119, 'b') + "e\xCC\x81 end" + face + "o Short" + face));
        const ObjImport model = readModel(dir.filePath("names.obj"));
        QVERIFY(model.ok());
        QCOMPARE(model.objects.size(), qsizetype(5));
        QCOMPARE(model.objects[0].name, QString(120, 'n'));
        QCOMPARE(model.objects[1].name, QString(110, 'n') + " 2");
        QCOMPARE(model.objects[2].name, QString(115, 'a'));
        QCOMPARE(model.objects[3].name, QString(119, 'b'));
        QCOMPARE(model.objects[4].name, QString("Short"));
    }

    void importIsOneStepAndSelectsTheLast() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("boxes.obj"), twoBoxes));
        Backend backend;
        const int cube = backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("scene.omablend")));
        QSignalSpy counted(&backend, &Backend::countChanged);
        QVERIFY(backend.importModel(dir.filePath("boxes.obj")));
        QCOMPARE(counted.count(), 1);
        QCOMPARE(backend.count(), 3);
        QCOMPARE(backend.objects()[0].id, cube);
        QCOMPARE(backend.selected().value("name").toString(), QString("Right"));
        QVERIFY(backend.dirty());
        // The scene keeps its file: an import adds to it, it doesn't open.
        QCOMPARE(backend.fileName(), QString("scene.omablend"));
        QCOMPARE(undoSteps(backend), 2);
        backend.undo();
        QCOMPARE(backend.count(), 1);
        QVERIFY(!backend.dirty());
        backend.redo();
        QCOMPARE(backend.count(), 3);
        // Ids are new, never those of objects the scene had.
        QVERIFY(backend.objects()[1].id != cube && backend.objects()[2].id != cube);
    }

    void importLeavesEditModeAndADrag() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("boxes.obj"), twoBoxes));
        Backend backend;
        const int cube = backend.add("cube");
        backend.previewTransform(cube, {1, 0, 0}, {}, {1, 1, 1});
        QVERIFY(backend.importModel(dir.filePath("boxes.obj")));
        // The drag became its own step before the import's.
        QCOMPARE(undoSteps(backend), 3);
        backend.undo();
        QCOMPARE(backend.count(), 1);
        QCOMPARE(backend.get(cube).value("position").value<QVector3D>(), QVector3D(1, 0, 0));

        backend.select(cube);
        backend.setEditing(true);
        QVERIFY(backend.importModel(dir.filePath("boxes.obj")));
        QVERIFY(!backend.editing());
    }

    void aRoundTripThroughObjKeepsTheGeometry() {
        // Export bakes each transform in; import gives it back as a mesh
        // about its middle. In the world, every corner is where it was, the
        // faces are the same polygons, and a mirrored object's faces still
        // face out.
        QTemporaryDir dir;
        Backend scene;
        const QVector<SceneObject> sample = sampleScene();
        for (const SceneObject &object : sample) {
            const int id = scene.add(object.kind);
            scene.setTransform(id, object.position, object.rotation, object.scale);
            scene.setColor(id, object.color);
        }
        QVERIFY(scene.exportObj(dir.filePath("round.obj")));
        Backend back;
        QVERIFY(back.importModel(dir.filePath("round.obj")));
        QCOMPARE(back.count(), scene.count());
        for (int o = 0; o < scene.count(); ++o) {
            const SceneObject &before = scene.objects()[o];
            const SceneObject &after = back.objects()[o];
            QCOMPARE(after.name, before.name);
            QCOMPARE(after.color, before.color);
            QCOMPARE(after.mesh.vertices.size(), before.mesh.vertices.size());
            QCOMPARE(after.mesh.faces.size(), before.mesh.faces.size());
            const QMatrix4x4 model = modelOf(before);
            const bool mirrored = before.scale.x() * before.scale.y() * before.scale.z() < 0;
            for (int f = 0; f < before.mesh.faces.size(); ++f) {
                const QVector<int> &was = before.mesh.faces[f], &is = after.mesh.faces[f];
                QCOMPARE(is.size(), was.size());
                for (qsizetype i = 0; i < was.size(); ++i) {
                    const qsizetype c = mirrored ? (was.size() - i) % was.size() : i;
                    const QVector3D expected = model.map(before.mesh.vertices[was[c]]);
                    const QVector3D got = after.position + after.mesh.vertices[is[i]];
                    QVERIFY2(near(expected, got), qPrintable(QString("object %1 face %2").arg(o).arg(f)));
                }
            }
        }

        // What was imported saves and opens as it was.
        QVERIFY(back.saveAs(dir.filePath("imported.omablend")));
        Backend reopened;
        QVERIFY(reopened.open(dir.filePath("imported.omablend")));
        QCOMPARE(reopened.count(), back.count());
        for (int o = 0; o < back.count(); ++o)
            QVERIFY(reopened.objects()[o].sameContent(back.objects()[o]));
    }

    void anImportedMeshNeedsItsMeshInTheFile() {
        QTemporaryDir dir;
        const QByteArray scene = R"({"format": "omablend", "version": 2, "objects": [{"name": "A", "kind": "mesh",
            "position": [0, 0, 0], "rotation": [0, 0, 0], "scale": [1, 1, 1], "color": "#ffffff"}]})";
        QVERIFY(write(dir.filePath("bare.omablend"), scene));
        Backend backend;
        QVERIFY(!backend.open(dir.filePath("bare.omablend")));
        QCOMPARE(backend.errorKind().kind, SceneError::BadField);
        QCOMPARE(backend.errorKind().args.last(), QString("mesh"));
    }

    // ---- glTF export.

    void glbIsWellFormed() {
        const QVector<SceneObject> objects = sampleScene();
        GltfCounts counts;
        const Glb glb = parseGlb(glbBytes(objects, &counts));
        QVERIFY2(glb.problem.isEmpty(), qPrintable(glb.problem));
        const QString problem = checkGltf(glb);
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        QVERIFY(glb.hasBin);

        // One node and one mesh per object, the transform on the node.
        const QJsonArray nodes = glb.json.value("nodes").toArray();
        QCOMPARE(nodes.size(), objects.size());
        QCOMPARE(glb.json.value("meshes").toArray().size(), objects.size());
        QCOMPARE(glb.json.value("scenes").toArray()[0].toObject().value("nodes").toArray().size(), objects.size());
        int triangles = 0;
        for (int o = 0; o < objects.size(); ++o) {
            const SceneObject &object = objects[o];
            const QJsonObject node = nodes[o].toObject();
            QCOMPARE(node.value("name").toString(), object.name);
            const QJsonArray t = node.value("translation").toArray(), s = node.value("scale").toArray(),
                             r = node.value("rotation").toArray();
            QCOMPARE(QVector3D(t[0].toDouble(), t[1].toDouble(), t[2].toDouble()), object.position);
            QCOMPARE(QVector3D(s[0].toDouble(), s[1].toDouble(), s[2].toDouble()), object.scale);
            // [x, y, z, w], the same turn as the scene's Euler angles.
            const QQuaternion q(r[3].toDouble(), r[0].toDouble(), r[1].toDouble(), r[2].toDouble());
            const QQuaternion expected = QQuaternion::fromEulerAngles(object.rotation);
            QVERIFY(near(q.rotatedVector({1, 2, 3}), expected.rotatedVector({1, 2, 3})));
            for (const QVector<int> &face : object.mesh.faces)
                triangles += int(face.size()) - 2;
        }
        QCOMPARE(counts.triangles, triangles);
        QCOMPARE(counts.objects, objects.size());

        // A material per distinct colour, linear, not metal.
        const QJsonArray materials = glb.json.value("materials").toArray();
        QCOMPARE(materials.size(), 2);
        QCOMPARE(counts.materials, 2);
        const QJsonObject orange = materials[0].toObject().value("pbrMetallicRoughness").toObject();
        const QJsonArray factor = orange.value("baseColorFactor").toArray();
        QCOMPARE(factor.size(), 4);
        QCOMPARE(factor[0].toDouble(), 1.0);
        QVERIFY(std::abs(factor[1].toDouble() - linear(128 / 255.0)) < 1e-6);
        QCOMPARE(factor[2].toDouble(), 0.0);
        QCOMPARE(factor[3].toDouble(), 1.0);
        QCOMPARE(orange.value("metallicFactor").toDouble(), 0.0);
        const QJsonArray meshes = glb.json.value("meshes").toArray();
        QCOMPARE(meshes[0].toObject().value("primitives").toArray()[0].toObject().value("material").toInt(), 0);
        QCOMPARE(meshes[2].toObject().value("primitives").toArray()[0].toObject().value("material").toInt(), 0);
        QCOMPARE(meshes[1].toObject().value("primitives").toArray()[0].toObject().value("material").toInt(), 1);
    }

    void glbCarriesEachMaterial() {
        // A material for each distinct colour and material together: two
        // red objects alike share one, a red metal one has its own.
        Backend backend;
        const int a = backend.add("cube"), b = backend.add("sphere"), c = backend.add("cone"), d = backend.add("torus");
        backend.setColors({a, b, c, d}, QColor("#ff0000"));
        backend.setMaterial({c}, "metallic", 1);
        backend.setMaterial({c}, "roughness", 0.2);
        backend.setMaterial({d}, "emission", 0.5);
        const int e = backend.add("plane");
        backend.setColors({e}, QColor("#ff0000"));
        backend.setMaterial({e}, "emission", 4);
        GltfCounts counts;
        const Glb glb = parseGlb(glbBytes(backend.objects(), &counts));
        QVERIFY2(checkGltf(glb).isEmpty(), qPrintable(checkGltf(glb)));
        const QJsonArray materials = glb.json.value("materials").toArray();
        QCOMPARE(materials.size(), 4);
        QCOMPARE(counts.materials, 4);
        auto materialOf = [&](int object) {
            const QJsonObject mesh = glb.json.value("meshes").toArray()[object].toObject();
            return materials[mesh.value("primitives").toArray()[0].toObject().value("material").toInt()].toObject();
        };
        QCOMPARE(materialOf(0), materialOf(1));

        // Plain, as the viewport draws it: not metal, fairly rough, no glow,
        // the roughness written as 0.6 and not a float's long tail.
        const QJsonObject plain = materialOf(0).value("pbrMetallicRoughness").toObject();
        QCOMPARE(plain.value("metallicFactor").toDouble(), 0.0);
        QCOMPARE(plain.value("roughnessFactor").toDouble(), 0.6);
        QVERIFY(!materialOf(0).contains("emissiveFactor"));
        const QJsonObject metal = materialOf(2).value("pbrMetallicRoughness").toObject();
        QCOMPARE(metal.value("metallicFactor").toDouble(), 1.0);
        QCOMPARE(metal.value("roughnessFactor").toDouble(), 0.2);

        // A glow of the object's own colour, linear; up to 1 in the factor.
        QCOMPARE(materialOf(3).value("emissiveFactor").toArray(), (QJsonArray{0.5, 0.0, 0.0}));
        QVERIFY(!materialOf(3).contains("extensions"));
        // Stronger, the factor keeps the colour and the extension the rest.
        QCOMPARE(materialOf(4).value("emissiveFactor").toArray(), (QJsonArray{1.0, 0.0, 0.0}));
        QCOMPARE(materialOf(4).value("extensions").toObject().value("KHR_materials_emissive_strength").toObject()
                     .value("emissiveStrength").toDouble(), 4.0);
        QCOMPARE(glb.json.value("extensionsUsed").toArray(), (QJsonArray{"KHR_materials_emissive_strength"}));

        // A scene with no strong glow declares no extension.
        QVERIFY(!parseGlb(glbBytes(sampleScene())).json.contains("extensionsUsed"));
    }

    void exportedNormalsFollowTheShading() {
        // glTF splits a vertex where its normals differ: a cube has 24 as
        // drawn by default, 8 smooth; a sphere many more flat.
        Backend backend;
        const int cube = backend.add("cube"), sphere = backend.add("sphere");
        auto vertices = [&] {
            GltfCounts counts;
            glbBytes(backend.objects(), &counts);
            return counts.vertices;
        };
        const int sphereVertices = int(makePrimitive("sphere").vertices.size());
        QCOMPARE(vertices(), 24 + sphereVertices);
        backend.setShading({cube}, "smooth");
        backend.setShading({sphere}, "flat");
        int sphereCorners = 0;
        for (const QVector<int> &face : makePrimitive("sphere").faces)
            sphereCorners += int(face.size());
        QCOMPARE(vertices(), 8 + sphereCorners);
        const Glb glb = parseGlb(glbBytes(backend.objects()));
        QVERIFY2(checkGltf(glb).isEmpty(), qPrintable(checkGltf(glb)));

        // OBJ writes each distinct normal once: a smooth cube has eight,
        // one per corner, where by default it has six.
        QTemporaryDir dir;
        auto normals = [&](const QString &name) {
            int count = 0;
            for (const QByteArray &line : read(dir.filePath(name)).split('\n'))
                count += line.startsWith("vn ");
            return count;
        };
        backend.remove(sphere);
        QVERIFY(backend.exportObj(dir.filePath("smooth.obj")));
        QCOMPARE(normals("smooth.obj"), 8);
        backend.setShading({cube}, "auto");
        QVERIFY(backend.exportObj(dir.filePath("auto.obj")));
        QCOMPARE(normals("auto.obj"), 6);
    }

    void mtlCarriesWhatItCan() {
        QTemporaryDir dir;
        Backend backend;
        const int plain = backend.add("cube"), glow = backend.add("sphere");
        backend.rename(plain, "Plain");
        backend.rename(glow, "Glow");
        backend.setColors({glow}, QColor("#ff8000"));
        backend.setMaterial({glow}, "metallic", 0.25);
        backend.setMaterial({glow}, "roughness", 0.5);
        backend.setMaterial({glow}, "emission", 2);
        QVERIFY(backend.exportObj(dir.filePath("out.obj")));
        const QString mtl = QString::fromUtf8(read(dir.filePath("out.mtl")));
        const QString plainPart = mtl.section("newmtl Glow", 0, 0), glowPart = mtl.section("newmtl Glow", 1);
        QVERIFY(plainPart.contains("\nPr 0.600000\nPm 0.000000\n"));
        QVERIFY(!plainPart.contains("Ke "));
        QVERIFY(glowPart.contains("\nPr 0.500000\nPm 0.250000\n"));
        QVERIFY(glowPart.contains(QString("\nKe 2.000000 %1 0.000000\n").arg(QString::number(2 * (128 / 255.0), 'f', 6))));
    }

    void glbOfNothingIsStillWellFormed() {
        // An empty scene, and an object whose faces were all deleted: glTF
        // forbids empty lists, so there are none, and no buffer at all.
        const Glb empty = parseGlb(glbBytes({}));
        QVERIFY2(empty.problem.isEmpty(), qPrintable(empty.problem));
        QVERIFY2(checkGltf(empty).isEmpty(), qPrintable(checkGltf(empty)));
        QVERIFY(!empty.hasBin);

        SceneObject bare;
        bare.name = "Bare";
        const Glb glb = parseGlb(glbBytes({bare}));
        QVERIFY2(glb.problem.isEmpty(), qPrintable(glb.problem));
        QVERIFY2(checkGltf(glb).isEmpty(), qPrintable(checkGltf(glb)));
        QCOMPARE(glb.json.value("nodes").toArray().size(), 1);
        QVERIFY(!glb.json.value("nodes").toArray()[0].toObject().contains("mesh"));
        QVERIFY(!glb.json.contains("meshes"));
    }

    void glbKeepsTheMeshInItsOwnSpace() {
        // Not baked: the positions are the mesh's own, before the transform.
        QVector<SceneObject> objects = sampleScene().mid(0, 1);
        const Glb glb = parseGlb(glbBytes(objects));
        const QJsonObject positions = glb.json.value("accessors").toArray()[0].toObject();
        QCOMPARE(positions.value("min").toArray(), (QJsonArray{-0.5, -0.5, -0.5}));
        QCOMPARE(positions.value("max").toArray(), (QJsonArray{0.5, 0.5, 0.5}));
    }

    // ---- STL export.

    void stlCountsItsTriangles() {
        const QVector<SceneObject> objects = sampleScene();
        int triangles = 0;
        for (const SceneObject &object : objects)
            for (const QVector<int> &face : object.mesh.faces)
                triangles += int(face.size()) - 2;
        int counted = 0;
        const QByteArray bytes = stlBytes(objects, &counted);
        QCOMPARE(counted, triangles);
        QCOMPARE(bytes.size(), 84 + 50 * triangles);
        const Stl stl = parseStl(bytes);
        QCOMPARE(stl.count, quint32(triangles));
        QVERIFY(!stl.header.startsWith("solid"));
        QCOMPARE(stlBytes({}).size(), 84);
    }

    void stlFacetsFaceOutward() {
        // Each closed object alone encloses a positive volume, so every
        // facet faces out, mirrored or not; and each facet's normal is the
        // one its corners make.
        for (const SceneObject &object : sampleScene()) {
            for (const QVector3D scale : {object.scale, object.scale * QVector3D(1, -1, 1), QVector3D(-1, -1, -1)}) {
                SceneObject turned = object;
                turned.scale = scale;
                const Stl stl = parseStl(stlBytes({turned}));
                QVERIFY2(signedVolume(stl) > 0, qPrintable(object.name));
                for (int t = 0; t < stl.triangles.size(); ++t) {
                    const auto &c = stl.triangles[t];
                    const QVector3D cross = QVector3D::crossProduct(c[1] - c[0], c[2] - c[0]);
                    if (cross.length() < 1e-6f)
                        continue;
                    QVERIFY(QVector3D::dotProduct(cross.normalized(), stl.normals[t]) > 0.999f);
                }
            }
        }
    }

    void stlStandsZUp() {
        // Up in the scene is up on the printer's bed, and the scene's front
        // (+Z) faces the file's front (−Y). A turn, not a mirror.
        SceneObject tall;
        tall.mesh = makePrimitive("cube");
        tall.position = {0, 5, 1};
        const Stl stl = parseStl(stlBytes({tall}));
        float low = INFINITY, high = -INFINITY, front = INFINITY;
        for (const auto &t : stl.triangles) {
            for (const QVector3D &c : t) {
                low = std::min(low, c.z());
                high = std::max(high, c.z());
                front = std::min(front, c.y());
            }
        }
        QCOMPARE(low, 4.5f);
        QCOMPARE(high, 5.5f);
        QCOMPARE(front, -1.5f);
        QVERIFY(signedVolume(stl) > 0);
    }

    // ---- Through the Backend and its dialog.

    void exportsNeverOverwriteTheScene() {
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        const QString scene = dir.filePath("scene.omablend");
        QVERIFY(backend.saveAs(scene));
        const QByteArray saved = read(scene);
        QVERIFY(!backend.exportGltf(scene));
        QCOMPARE(backend.errorKind().kind, SceneError::ExportOverScene);
        QVERIFY(!backend.exportStl(scene));
        QCOMPARE(backend.errorKind().kind, SceneError::ExportOverScene);
        QCOMPARE(read(scene), saved);
        QVERIFY(backend.exportGltf(dir.filePath("scene.glb")));
        QVERIFY(backend.error().isEmpty());
        QVERIFY(backend.exportStl(dir.filePath("scene.stl")));
        QVERIFY(!backend.exportStl(dir.filePath("missing/scene.stl")));
        QCOMPARE(backend.errorKind().kind, SceneError::ExportFailed);
        // Nothing is left behind but the files asked for.
        QCOMPARE(QDir(dir.path()).entryList(QDir::Files).size(), 3);
        QVERIFY(!backend.dirty());
    }

    void theDialogExportsEachFormat() {
        QTemporaryDir dir;
        FakePicker picker;
        Backend backend(&picker);
        backend.add("cube");
        QVERIFY(backend.saveAs(dir.filePath("room.omablend")));
        QSignalSpy finished(&backend, &Backend::finished);

        backend.chooseExportGltf();
        QCOMPARE(picker.asked.last(), QString("glb"));
        QCOMPARE(picker.suggested.last(), dir.filePath("room.glb"));
        // A name typed without an extension gets the format's.
        picker.choose(dir.filePath("typed"));
        QCOMPARE(finished.last(), (QVariantList{"export", true}));
        QVERIFY(parseGlb(read(dir.filePath("typed.glb"))).problem.isEmpty());

        backend.chooseExportStl();
        QCOMPARE(picker.asked.last(), QString("stl"));
        QCOMPARE(picker.suggested.last(), dir.filePath("room.stl"));
        picker.choose(dir.filePath("typed"));
        QCOMPARE(finished.last(), (QVariantList{"export", true}));
        QCOMPARE(parseStl(read(dir.filePath("typed.stl"))).count, quint32(12));

        // OBJ is still OBJ after the others.
        backend.chooseExportObj();
        QCOMPARE(picker.asked.last(), QString("obj"));
        picker.choose(dir.filePath("typed"));
        QVERIFY(QFile::exists(dir.filePath("typed.obj")));

        backend.chooseExportStl();
        picker.dismiss();
        QCOMPARE(finished.last(), (QVariantList{"export", false}));
        QVERIFY(backend.error().isEmpty());
    }

    void theDialogImportsOffTheWindowsThread() {
        QTemporaryDir dir;
        QVERIFY(write(dir.filePath("boxes.obj"), twoBoxes));
        FakePicker picker;
        Backend backend(&picker);
        backend.add("cube");
        QSignalSpy finished(&backend, &Backend::finished);
        QSignalSpy importing(&backend, &Backend::importingChanged);

        backend.chooseImportObj();
        QCOMPARE(picker.asked.last(), QString("import"));
        picker.choose(dir.filePath("boxes.obj"));
        // Read elsewhere, and only added once the event loop hears back.
        QVERIFY(backend.importing());
        QCOMPARE(backend.count(), 1);
        QVERIFY(finished.isEmpty());
        // A second asks nothing and says why; the first finishes for both.
        backend.chooseImportObj();
        QCOMPARE(picker.asked.size(), 1);
        QCOMPARE(backend.errorKind().kind, SceneError::ImportBusy);
        QVERIFY(finished.isEmpty());
        QTRY_COMPARE(finished.count(), 1);
        QVERIFY(backend.error().isEmpty());
        QCOMPARE(finished.last(), (QVariantList{"import", true}));
        QVERIFY(!backend.importing());
        QCOMPARE(importing.count(), 2);
        QCOMPARE(backend.count(), 3);
        QCOMPARE(undoSteps(backend), 2);

        // A refusal finishes too, saying why, with the scene as it was.
        QVERIFY(write(dir.filePath("empty.obj"), "v 0 0 0\n"));
        const State before(backend);
        backend.chooseImportObj();
        picker.choose(dir.filePath("empty.obj"));
        QTRY_COMPARE(finished.count(), 2);
        QCOMPARE(finished.last(), (QVariantList{"import", false}));
        QVERIFY(State(backend) == before);
        QCOMPARE(backend.error(), QString("empty.obj has no faces to import."));

        // Dismissed: nothing, and no error.
        backend.chooseImportObj();
        picker.dismiss();
        QCOMPARE(finished.last(), (QVariantList{"import", false}));
        QVERIFY(backend.error().isEmpty());
    }

    // The images a model brings are written on that thread as well, and are
    // beside the scene once it is saved.
    void theDialogBringsImages() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("scene"));
        Backend made;
        const int cube = made.add("cube");
        QVERIFY(made.setTextureField({cube}, "image", "builtin:checker"));
        QVERIFY(made.exportGltf(dir.filePath("box.glb")));

        FakePicker picker;
        Backend backend(&picker);
        QSignalSpy finished(&backend, &Backend::finished);
        backend.chooseImportObj();
        picker.choose(dir.filePath("box.glb"));
        QTRY_COMPARE(finished.count(), 1);
        QCOMPARE(finished.last(), (QVariantList{"import", true}));
        const QString held = backend.storedObjects()[0].material.texture.image;
        QVERIFY2(QFileInfo::exists(held), qPrintable(held));
        QVERIFY(backend.saveAs(dir.filePath("scene/box.omablend")));
        QCOMPARE(backend.storedObjects()[0].material.texture.image, dir.filePath("scene/textures/builtin-checker.png"));
        QVERIFY(QFileInfo::exists(dir.filePath("scene/textures/builtin-checker.png")));
        QVERIFY(!backend.dirty());
    }

    void theImportErrorFollowsTheLanguage() {
        QTemporaryDir dir;
        const QString language = dir.filePath("language");
        QVERIFY(write(language, "da\n"));
        Translator translator(language);
        QCoreApplication::installTranslator(&translator);
        QVERIFY(write(dir.filePath("bad.obj"), "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 7\n"));
        Backend backend;
        connect(&translator, &Translator::changed, &backend, &Backend::errorChanged);
        QVERIFY(!backend.importModel(dir.filePath("bad.obj")));
        QCOMPARE(backend.error(), QString("bad.obj: linje 4 nævner et punkt, som filen ikke har."));
        QSignalSpy errorChanged(&backend, &Backend::errorChanged);
        QVERIFY(write(language, "en\n"));
        QTRY_VERIFY_WITH_TIMEOUT(errorChanged.count() > 0, 5000);
        QCOMPARE(backend.error(), QString("bad.obj: line 4 names a vertex the file doesn't have."));
        QCoreApplication::removeTranslator(&translator);
    }

    // ---- The window.

    void ctrlEOffersTheFormats() {
        Window w;
        QVERIFY(w.load());
        w.backend.add("cube");
        QVERIFY(w.backend.saveAs(w.path("room.omablend")));

        // Escape closes it, asking nothing.
        w.key(Qt::Key_E, Qt::ControlModifier);
        QVERIFY(w.menu()->property("active").toBool());
        QVERIFY(!w.idle());
        w.key(Qt::Key_Escape);
        QVERIFY(w.menuGone());
        QVERIFY(w.picker.asked.isEmpty());
        QCOMPARE(w.backend.selectedId() >= 0, true);

        // Down and Return: glTF, the second.
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_Down);
        w.key(Qt::Key_Return);
        QCOMPARE(w.picker.asked, QStringList{"glb"});
        QCOMPARE(w.picker.suggested.last(), w.path("room.glb"));
        w.picker.choose(w.path("room.glb"));
        QVERIFY(parseGlb(read(w.path("room.glb"))).problem.isEmpty());
        QVERIFY(w.menuGone());

        // A digit: STL, the third. Up from the first wraps to the last, USDC.
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_3);
        QCOMPARE(w.picker.asked.last(), QString("stl"));
        w.picker.choose(w.path("room.stl"));
        QCOMPARE(parseStl(read(w.path("room.stl"))).count, quint32(12));
        QVERIFY(w.menuGone());
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Return);
        QCOMPARE(w.picker.asked.last(), QString("usdc"));
        QCOMPARE(w.picker.suggested.last(), w.path("room.usdc"));
        w.picker.choose(w.path("room.usdc"));
        QVERIFY(read(w.path("room.usdc")).startsWith("PXR-USDC"));
        QVERIFY(w.menuGone());
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_5);
        QCOMPARE(w.picker.asked.last(), QString("usdz"));
        QCOMPARE(w.picker.suggested.last(), w.path("room.usdz"));
        w.picker.choose(w.path("room.usdz"));
        QVERIFY(read(w.path("room.usdz")).startsWith("PK"));
        QVERIFY(w.menuGone());

        // A click picks one as well.
        w.key(Qt::Key_E, Qt::ControlModifier);
        QTRY_VERIFY(w.menu()->property("opened").toBool());
        auto *obj = w.item("export_obj");
        QVERIFY(obj);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, obj->mapToScene({obj->width() / 2, obj->height() / 2}).toPoint());
        QCOMPARE(w.picker.asked.last(), QString("obj"));
        w.picker.dismiss();
        QVERIFY(w.menuGone());
        QVERIFY(w.idle());
        // Exporting is not saving.
        QVERIFY(!w.backend.dirty());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.clean());
    }

    void anExportToUsdSaysThatItLacksSomething() {
        Window w;
        QVERIFY(w.load());
        w.backend.add("cube");
        const auto exportTo = [&](const QString &name) {
            w.key(Qt::Key_E, Qt::ControlModifier);
            w.key(Qt::Key_4);
            QCOMPARE(w.picker.asked.last(), QString("usda"));
            QVERIFY(w.picker.suggested.last().endsWith(".usda"));
            // A name with no extension gets the format's.
            w.picker.choose(w.path(name));
            QVERIFY(read(w.path(name + ".usda")).startsWith("#usda 1.0\n"));
            QVERIFY(w.menuGone());
            QVERIFY(w.idle());
        };
        exportTo("all");
        QCOMPARE(w.backend.notice(), QString());
        w.backend.add("point");
        exportTo("less");
        QVERIFY(w.backend.notice().startsWith("less.usda doesn't hold all"));
        QCOMPARE(w.backend.leftOut().size(), 1);
        QVERIFY(w.clean());
    }

    void anImportSaysWhatItLeftOut() {
        // Faces that fold back on themselves are left out of an import;
        // the status line says how many, until the next change.
        Window w;
        QVERIFY(w.load());
        QVERIFY(write(w.path("folds.obj"), "v 0 0 0\nv 1 0 0\nv 1 1 0\nf 1 2 3\nf 1 2 2\nf 1 3 1\n"));
        // After a failed one, too.
        QVERIFY(write(w.path("bad.obj"), "v 0 0 0\nf 1 2 3\n"));
        w.key(Qt::Key_I, Qt::ControlModifier);
        w.picker.choose(w.path("bad.obj"));
        QTRY_VERIFY(w.idle());
        QVERIFY(w.item("statusError")->isVisible());
        w.key(Qt::Key_I, Qt::ControlModifier);
        w.picker.choose(w.path("folds.obj"));
        QTRY_VERIFY(w.idle());
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(w.backend.droppedFaces(), 2);
        QVERIFY(w.item("statusNotice")->isVisible());
        QVERIFY(!w.item("statusError")->isVisible());
        QCOMPARE(w.item("statusNotice")->property("text").toString(),
                 QString("2 faces of folds.obj fold back on themselves and were left out."));
        w.key(Qt::Key_D, Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 2);
        QVERIFY(!w.item("statusNotice")->isVisible());
        QVERIFY(w.backend.notice().isEmpty());

        // One, in Danish.
        QVERIFY(write(w.path("fold.obj"), "v 0 0 0\nv 1 0 0\nv 1 1 0\nf 1 2 3\nf 1 2 2\n"));
        QVERIFY(w.backend.importModel(w.path("fold.obj")));
        QCOMPARE(w.backend.notice(), QString("1 face of fold.obj folds back on itself and was left out."));
        QVERIFY(write(w.path("language"), "da\n"));
        QTRY_COMPARE(w.item("statusNotice")->property("text").toString(),
                     QString("1 flade i fold.obj folder sig om sig selv og blev udeladt."));
        // Taken back, the import's notice goes with it, and an error
        // afterwards doesn't bring it back when it clears.
        w.backend.undo();
        QVERIFY(w.backend.notice().isEmpty());
        QVERIFY(w.backend.importModel(w.path("fold.obj")));
        QVERIFY(!w.backend.notice().isEmpty());
        QVERIFY(!w.backend.open(w.path("missing.omablend")));
        QVERIFY(w.backend.notice().isEmpty());
        QVERIFY(w.clean());
    }

    void ctrlIImportsAndWaits() {
        Window w;
        QVERIFY(w.load());
        QVERIFY(write(w.path("boxes.obj"), twoBoxes));
        QVERIFY(write(w.path("boxes.mtl"), boxesMtl));
        w.backend.add("cube");
        QVERIFY(w.backend.saveAs(w.path("room.omablend")));

        // While the dialog is out, the window's keys wait, as for an open:
        // what was made meanwhile would land between the scene and the
        // import.
        w.key(Qt::Key_I, Qt::ControlModifier);
        QCOMPARE(w.picker.asked, QStringList{"import"});
        QVERIFY(!w.idle());
        w.key(Qt::Key_D, Qt::ShiftModifier);
        w.key(Qt::Key_Delete);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        w.key(Qt::Key_E, Qt::ControlModifier);
        QVERIFY(!w.menu()->property("visible").toBool());
        QCOMPARE(w.backend.count(), 1);
        w.picker.choose(w.path("boxes.obj"));
        // And on while the file is read, which the status line says, so the
        // keys aren't dead for no reason anyone can see.
        QVERIFY(w.backend.importing());
        QVERIFY(!w.idle());
        QVERIFY(w.item("statusNotice")->isVisible());
        QCOMPARE(w.item("statusNotice")->property("text").toString(), QString("Reading the file…"));
        QTRY_VERIFY(w.idle());
        QVERIFY(!w.item("statusNotice")->isVisible());
        QCOMPARE(w.backend.count(), 3);
        QCOMPARE(w.backend.selected().value("name").toString(), QString("Right"));
        QTRY_VERIFY(w.item("row2"));
        QCOMPARE(w.backend.fileName(), QString("room.omablend"));
        QVERIFY(w.backend.dirty());

        // One Ctrl+Z takes the whole import back.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(!w.backend.dirty());

        // Dismissed, the keys come back; a file it can't take says why.
        w.key(Qt::Key_I, Qt::ControlModifier);
        w.picker.dismiss();
        QVERIFY(w.idle());
        QVERIFY(write(w.path("bad.obj"), "v 0 0 0\nf 1 2 3\n"));
        w.key(Qt::Key_I, Qt::ControlModifier);
        w.picker.choose(w.path("bad.obj"));
        QTRY_VERIFY(w.idle());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.item("statusError")->isVisible());
        QCOMPARE(w.item("statusError")->property("text").toString(),
                 QString("bad.obj: line 2 names a vertex the file doesn't have."));
        // The next import says it is reading over that error, which only
        // goes once the import is done.
        w.key(Qt::Key_I, Qt::ControlModifier);
        w.picker.choose(w.path("boxes.obj"));
        QVERIFY(w.item("statusNotice")->isVisible());
        QVERIFY(!w.item("statusError")->isVisible());
        QTRY_VERIFY(w.idle());
        QVERIFY(!w.item("statusNotice")->isVisible());
        QVERIFY(!w.item("statusError")->isVisible());
        QCOMPARE(w.backend.count(), 3);
        QVERIFY(w.clean());
    }

    // ---- Lights and cameras.

    // ---- glTF animation, through the window's export.

    void glbCarriesTheAnimation() {
        // A cube keyed along X, a sphere at rest, and a cone parented to a
        // sun keyed upwards: the cube and the sun move, so each has its
        // translation, rotation and scale baked a key per frame. The cone hangs
        // from the sun's node, which carries it, so it needs no keys, and the
        // sphere and the camera have none.
        QTemporaryDir dir;
        const QString scene = dir.filePath("moving.omablend");
        // The fields every object must have, around those given.
        auto object = [](QJsonObject fields) {
            fields.insert("rotation", QJsonArray{0, 0, 0});
            fields.insert("scale", QJsonArray{1, 1, 1});
            fields.insert("color", "#808080");
            return fields;
        };
        QVERIFY(write(scene, QJsonDocument(QJsonObject{
            {"format", "omablend"}, {"version", 2},
            {"animation", QJsonObject{{"first", 1}, {"last", 24}, {"fps", 12}}},
            {"objects", QJsonArray{
                object(QJsonObject{{"name", "Cube"}, {"kind", "cube"}, {"position", QJsonArray{0, 0, 0}},
                            {"tracks", QJsonArray{QJsonObject{{"channel", "position"}, {"keys", QJsonArray{
                                QJsonObject{{"frame", 1}, {"value", QJsonArray{0, 0, 0}}, {"ease", "linear"}},
                                QJsonObject{{"frame", 24}, {"value", QJsonArray{4, 0, 0}}}}}}}}}),
                object(QJsonObject{{"name", "Ball"}, {"kind", "sphere"}, {"position", QJsonArray{0, 0, 3}}}),
                object(QJsonObject{{"name", "Sun"}, {"kind", "sun"}, {"position", QJsonArray{0, 2, 0}},
                            {"tracks", QJsonArray{QJsonObject{{"channel", "position"}, {"keys", QJsonArray{
                                QJsonObject{{"frame", 1}, {"value", QJsonArray{0, 2, 0}}, {"ease", "linear"}},
                                QJsonObject{{"frame", 24}, {"value", QJsonArray{0, 5, 0}}}}}}}}}),
                object(QJsonObject{{"name", "Cone"}, {"kind", "cone"}, {"position", QJsonArray{1, 0, 0}}, {"parent", 2}}),
                object(QJsonObject{{"name", "Eye"}, {"kind", "camera"}, {"position", QJsonArray{0, 1, 6}}})}}}).toJson()));
        Backend backend;
        QVERIFY2(backend.open(scene), qPrintable(backend.error()));
        QVERIFY(backend.exportGltf(dir.filePath("moving.glb")));
        const Glb glb = parseGlb(read(dir.filePath("moving.glb")));
        QVERIFY2(glb.problem.isEmpty(), qPrintable(glb.problem));
        QVERIFY2(checkGltf(glb).isEmpty(), qPrintable(checkGltf(glb)));

        // The nodes are the objects at rest, as an unanimated export has them,
        // the cone's place told from the sun's.
        const QJsonArray nodes = glb.json.value("nodes").toArray();
        QCOMPARE(nodes.size(), 5);
        QCOMPARE(nodes[3].toObject().value("name").toString(), QString("Cone"));
        const QJsonArray coneRest = nodes[3].toObject().value("translation").toArray();
        QCOMPARE(coneRest, (QJsonArray{1, -2, 0}));
        QCOMPARE(nodes[2].toObject().value("children").toArray(), QJsonArray{3});

        const QJsonArray animations = glb.json.value("animations").toArray();
        QCOMPARE(animations.size(), 1);
        const QJsonObject animation = animations[0].toObject();
        const QJsonArray channels = animation.value("channels").toArray();
        QCOMPARE(channels.size(), 3 + 2);
        QSet<int> targets;
        for (const QJsonValue &c : channels)
            targets << c.toObject().value("target").toObject().value("node").toInt();
        QCOMPARE(targets, (QSet<int>{0, 2}));

        // 24 frames at 12 a second: keys from 0 to 23/12 seconds.
        const QJsonArray accessors = glb.json.value("accessors").toArray();
        const QJsonArray views = glb.json.value("bufferViews").toArray();
        const QJsonArray samplers = animation.value("samplers").toArray();
        auto outputOf = [&](int node, const QString &path) {
            for (const QJsonValue &c : channels) {
                const QJsonObject target = c.toObject().value("target").toObject();
                if (target.value("node").toInt() == node && target.value("path").toString() == path)
                    return samplers[c.toObject().value("sampler").toInt()].toObject();
            }
            return QJsonObject();
        };
        const QJsonObject sunMove = outputOf(2, "translation");
        const QJsonObject input = accessors[sunMove.value("input").toInt()].toObject();
        QCOMPARE(input.value("count").toInt(), 24);
        QCOMPARE(float(input.value("max").toArray()[0].toDouble()), float(23 / 12.0));
        // The sun's last key is up by 3, and the cone with it.
        const QJsonObject output = accessors[sunMove.value("output").toInt()].toObject();
        const qint64 at = views[output.value("bufferView").toInt()].toObject().value("byteOffset").toInteger();
        const QVector3D last(floatAt(glb.bin, at + 23 * 12), floatAt(glb.bin, at + 23 * 12 + 4),
                             floatAt(glb.bin, at + 23 * 12 + 8));
        QVERIFY2((last + QVector3D(1, -2, 0) - QVector3D(1, 3, 0)).length() < 1e-5f, qPrintable(QString("%1 %2 %3").arg(last.x()).arg(last.y()).arg(last.z())));

        GltfCounts counts;
        sceneGlbBytes(backend.storedObjects(), backend.timing(), &counts);
        QCOMPARE(counts.animated, 3);
        QCOMPARE(counts.frames, 24);
        // Showing another frame changes nothing about the file.
        backend.setCurrentFrame(12);
        QVERIFY(backend.exportGltf(dir.filePath("again.glb")));
        QCOMPARE(read(dir.filePath("again.glb")), read(dir.filePath("moving.glb")));
    }

    void glbOfAStillSceneIsAsBefore() {
        // With no track the file is the scene at rest and nothing more. A
        // camera flying on its own is in the file too, and flies.
        QTemporaryDir dir;
        Backend backend;
        const int cube = backend.add("cube");
        backend.setTransform(cube, {1, 2, 3}, {10, 20, 30}, {1, 2, 1});
        backend.add("sun");
        const int camera = backend.add("camera");
        backend.add("torus");
        QVERIFY(backend.exportGltf(dir.filePath("still.glb")));
        QCOMPARE(read(dir.filePath("still.glb")), glbBytes(gltfObjects(backend.storedObjects())));
        QVERIFY(!parseGlb(read(dir.filePath("still.glb"))).json.contains("animations"));

        backend.select(camera);
        backend.setCurrentFrame(1);
        QVERIFY(backend.insertKey());
        backend.setCurrentFrame(20);
        backend.setTransform(camera, {0, 5, 9}, {0, 0, 0}, {1, 1, 1});
        QVERIFY(backend.animated());
        QVERIFY(backend.exportGltf(dir.filePath("camera.glb")));
        const Glb flying = parseGlb(read(dir.filePath("camera.glb")));
        QVERIFY2(checkGltf(flying).isEmpty(), qPrintable(checkGltf(flying)));
        const QJsonArray channels = flying.json.value("animations").toArray()[0].toObject().value("channels").toArray();
        QVERIFY(!channels.isEmpty());
        for (const QJsonValue &channel : channels)
            QCOMPARE(channel.toObject().value("target").toObject().value("node").toInt(), 2);
    }

    void whatHoldsLightsAndCameras() {
        // OBJ and STL get the meshes only, as if the lights and cameras weren't
        // there; a glTF has a node for each, in the scene's order.
        QTemporaryDir dir;
        Backend backend;
        backend.add("cube");
        backend.add("sun");
        backend.add("spot");
        backend.add("camera");
        backend.add("sphere");
        QVERIFY(backend.exportObj(dir.filePath("lit.obj")));
        const QString obj = QString::fromUtf8(read(dir.filePath("lit.obj")));
        QCOMPARE(obj.count("\no "), 2);
        QVERIFY(!obj.contains("Sun") && !obj.contains("Camera") && !obj.contains("Spot"));

        QVERIFY(backend.exportGltf(dir.filePath("lit.glb")));
        const Glb glb = parseGlb(read(dir.filePath("lit.glb")));
        QVERIFY2(glb.problem.isEmpty(), qPrintable(glb.problem));
        QVERIFY2(checkGltf(glb).isEmpty(), qPrintable(checkGltf(glb)));
        const QJsonArray nodes = glb.json.value("nodes").toArray();
        QCOMPARE(nodes.size(), 5);
        QCOMPARE(nodes[0].toObject().value("name").toString(), QString("Cube"));
        QCOMPARE(nodes[4].toObject().value("name").toString(), QString("Sphere"));
        QCOMPARE(nodes[2].toObject().value("extensions").toObject().value("KHR_lights_punctual").toObject().value("light").toInt(-1), 1);
        QCOMPARE(nodes[3].toObject().value("camera").toInt(-1), 0);
        QCOMPARE(glb.json.value("extensionsUsed").toArray(), (QJsonArray{"KHR_lights_punctual"}));

        QVERIFY(backend.exportStl(dir.filePath("lit.stl")));
        int triangles = 0;
        stlBytes(meshObjects(backend.objects()), &triangles);
        QCOMPARE(parseStl(read(dir.filePath("lit.stl"))).count, quint32(triangles));

        Backend lightsOnly;
        lightsOnly.add("point");
        lightsOnly.add("camera");
        QVERIFY(lightsOnly.exportStl(dir.filePath("none.stl")));
        QCOMPARE(parseStl(read(dir.filePath("none.stl"))).count, quint32(0));
        QVERIFY(lightsOnly.exportGltf(dir.filePath("none.glb")));
        QCOMPARE(parseGlb(read(dir.filePath("none.glb"))).json.value("nodes").toArray().size(), 2);
    }
};

QTEST_MAIN(InterchangeTests)
#include "interchange_tests.moc"
