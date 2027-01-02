// The command line as an agent drives it: the built binary, no display, only
// files, exit codes, and JSON. Never runs a command that opens the window.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

#include "shadercache.h"
#include "exposure.h"
#include "gpu.h"

namespace {
const QByteArray scene = R"({
  "format": "omablend",
  "version": 1,
  "objects": [
    {"name": "Cube", "kind": "cube", "position": [0, 0.5, 0], "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#ff0000"},
    {"name": "Ball", "kind": "sphere", "position": [2, 0.5, 0], "rotation": [0, 0, 0], "scale": [1, 2, 1], "color": "#0000ff"}
  ]
})";

struct Result {
    int code = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};

// Paths compared as the file system resolves them, since the binary sees
// the temporary folder through its working directory.
QString canonical(const QString &path) { return QFileInfo(path).canonicalFilePath(); }

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
} // namespace

class CliTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;

    QString path(const QString &name) const { return m_dir.filePath(name); }

    // extra is set in its environment after the rest: how a render is told
    // which renderer to draw with, and given a display to reach the GPU by.
    Result run(const QStringList &arguments, const QHash<QString, QString> &extra = {}) {
        QProcess process;
        // No display, on a desktop that asks Qt for Wayland: the commands
        // must choose offscreen themselves.
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.remove("DISPLAY");
        environment.remove("WAYLAND_DISPLAY");
        environment.insert("QT_QPA_PLATFORM", "wayland");
        environment.insert("HOME", path("home"));
        environment.insert("XDG_CONFIG_HOME", path("home/.config"));
        for (auto it = extra.cbegin(); it != extra.cend(); ++it)
            environment.insert(it.key(), it.value());
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(m_dir.path());
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        Result result;
        if (!process.waitForFinished(30000)) {
            process.kill();
            process.waitForFinished();
            return result;
        }
        result.code = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
        result.out = process.readAllStandardOutput();
        result.err = process.readAllStandardError();
        return result;
    }

    // A scene with a light and a camera looking at a red cube in front of a
    // hidden green ball, on a transparent background.
    static QByteArray litScene(bool withCamera) {
        QJsonArray objects{
            QJsonObject{{"name", "Cube"}, {"kind", "cube"}, {"position", QJsonArray{0, 0, 0}},
                        {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{1, 1, 1}}, {"color", "#ff0000"}},
            QJsonObject{{"name", "Ball"}, {"kind", "sphere"}, {"position", QJsonArray{0, 0, -0.5}},
                        {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{3, 3, 1}}, {"color", "#00ff00"},
                        {"visible", false}},
            QJsonObject{{"name", "Sun"}, {"kind", "sun"}, {"position", QJsonArray{0, 3, 3}},
                        {"rotation", QJsonArray{-30, 0, 0}}, {"scale", QJsonArray{1, 1, 1}}, {"color", "#ffffff"},
                        {"light", QJsonObject{{"strength", 2}}}}};
        if (withCamera)
            objects << QJsonObject{{"name", "Eye"}, {"kind", "camera"}, {"position", QJsonArray{0, 0, 4}},
                                   {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{1, 1, 1}},
                                   {"color", "#ffffff"}, {"camera", QJsonObject{{"fov", 40}}}};
        return QJsonDocument(QJsonObject{{"format", "omablend"},
                                         {"version", 2},
                                         {"objects", objects},
                                         {"render", QJsonObject{{"width", 320}, {"height", 240}, {"transparent", true}}}})
            .toJson();
    }

    // The lit scene animated over frames 1 to 4 at 8 fps: the cube moves
    // right and turns.
    static QByteArray animatedScene(bool withCamera = true) {
        QJsonObject root = QJsonDocument::fromJson(litScene(withCamera)).object();
        QJsonArray objects = root.value("objects").toArray();
        QJsonObject cube = objects[0].toObject();
        cube.insert("tracks", QJsonArray{
            QJsonObject{{"channel", "position"},
                        {"keys", QJsonArray{QJsonObject{{"frame", 1}, {"value", QJsonArray{-1, 0, 0}}, {"ease", "linear"}},
                                            QJsonObject{{"frame", 4}, {"value", QJsonArray{1, 0, 0}}}}}},
            QJsonObject{{"channel", "rotation"},
                        {"keys", QJsonArray{QJsonObject{{"frame", 1}, {"value", QJsonArray{0, 0, 0}}, {"ease", "linear"}},
                                            QJsonObject{{"frame", 4}, {"value", QJsonArray{0, 90, 0}}}}}}});
        objects[0] = cube;
        root.insert("objects", objects);
        root.insert("animation", QJsonObject{{"first", 1}, {"last", 4}, {"fps", 8}});
        return QJsonDocument(root).toJson();
    }

private slots:
    void initTestCase() {
        QVERIFY2(QFileInfo(qEnvironmentVariable("OMABLEND")).isExecutable(), "Set OMABLEND to the built binary.");
        QVERIFY(m_dir.isValid());
        QVERIFY(QDir().mkpath(path("home")));
        QVERIFY(write(path("scene.omablend"), scene));
    }

    void versionComesFromTheApp() {
        const Result result = run({"--version"});
        QCOMPARE(result.code, 0);
        QVERIFY(QRegularExpression("^omablend [0-9][^\\s]*\\n$").match(QString::fromUtf8(result.out)).hasMatch());
    }

    void helpListsTheCommands() {
        for (const QStringList &arguments : {QStringList{"--help"}, QStringList{"-h"}, QStringList{"help"}}) {
            const Result result = run(arguments);
            QCOMPARE(result.code, 0);
            QVERIFY(result.out.contains("check <scene>"));
            QVERIFY(result.out.contains("export <scene> <out>"));
            QVERIFY(result.out.contains("import <in> <out.omablend>"));
        }
        const Result command = run({"help", "export"});
        QCOMPARE(command.code, 0);
        QVERIFY(command.out.contains("--json"));
    }

    void whatIsntACommandFails() {
        const Result option = run({"--frobnicate"});
        QCOMPARE(option.code, 1);
        QVERIFY(option.err.contains("--frobnicate"));
        QVERIFY(option.out.isEmpty());
        const Result typo = run({"staus"});
        QCOMPARE(typo.code, 1);
        QVERIFY(typo.err.contains("no command \"staus\""));
        QVERIFY(run({"chek", "a.omablend"}).err.contains("no command \"chek\""));
        const Result two = run({"a.omablend", "b.omablend"});
        QCOMPARE(two.code, 1);
        QVERIFY(!two.err.isEmpty());
    }

    void checkListsTheObjects() {
        const Result result = run({"check", "scene.omablend", "--json"});
        QCOMPARE(result.code, 0);
        const QJsonObject json = result.json();
        QVERIFY(json.value("ok").toBool());
        QCOMPARE(canonical(json.value("file").toString()), canonical(path("scene.omablend")));
        // The scene is version 1, with no meshes: each object gets its
        // primitive's.
        QCOMPARE(json.value("version").toInt(), 3);
        const QJsonArray objects = json.value("objects").toArray();
        QCOMPARE(objects.size(), 2);
        QCOMPARE(objects[1].toObject().value("kind").toString(), QString("sphere"));
        QCOMPARE(objects[1].toObject().value("scale").toArray(), QJsonArray({1, 2, 1}));
        QCOMPARE(objects[0].toObject().value("color").toString(), QString("#ff0000"));
        QCOMPARE(objects[0].toObject().value("vertices").toInt(), 8);
        QCOMPARE(objects[0].toObject().value("faces").toInt(), 6);

        // A plain material is listed as the defaults it has.
        QCOMPARE(objects[0].toObject().value("metallic").toDouble(), 0.0);
        QCOMPARE(objects[0].toObject().value("roughness").toDouble(), 0.6);
        QCOMPARE(objects[0].toObject().value("emission").toDouble(), 0.0);
        QCOMPARE(objects[0].toObject().value("shading").toString(), QString("auto"));

        const Result text = run({"check", "scene.omablend"});
        QCOMPARE(text.code, 0);
        QVERIFY(text.out.contains("2 objects"));
        QVERIFY(text.out.contains("Ball (sphere)"));
        QVERIFY(text.out.contains("8 vertices, 6 faces"));
        QVERIFY(!text.out.contains("metallic"));
    }

    void checkListsTheMaterial() {
        QVERIFY(write(path("shiny.omablend"),
                      QByteArray(scene).replace(R"("color": "#0000ff")",
                                                R"("color": "#0000ff", "metallic": 1, "roughness": 0.2, "emission": 1.5, "shading": "flat")")));
        const Result result = run({"check", "shiny.omablend", "--json"});
        QCOMPARE(result.code, 0);
        const QJsonObject ball = result.json().value("objects").toArray()[1].toObject();
        QCOMPARE(ball.value("metallic").toDouble(), 1.0);
        QCOMPARE(ball.value("roughness").toDouble(), 0.2);
        QCOMPARE(ball.value("emission").toDouble(), 1.5);
        QCOMPARE(ball.value("shading").toString(), QString("flat"));
        const Result text = run({"check", "shiny.omablend"});
        QVERIFY(text.out.contains("metallic 1  roughness 0.2  emission 1.5  flat shading"));

        // Out of range, it is refused, naming the field.
        QVERIFY(write(path("wrong.omablend"), QByteArray(scene).replace(R"("color": "#0000ff")", R"("color": "#0000ff", "roughness": 2)")));
        const Result wrong = run({"check", "wrong.omablend"});
        QCOMPARE(wrong.code, 1);
        QVERIFY(wrong.err.contains("roughness"));
    }

    void checkSaysWhatIsWrong() {
        QVERIFY(write(path("bad.omablend"), QByteArray(scene).replace("\"sphere\"", "\"teapot\"")));
        const Result result = run({"check", "bad.omablend", "--json"});
        QCOMPARE(result.code, 1);
        QVERIFY(result.err.contains("object 2"));
        QVERIFY(result.err.contains("teapot"));
        QCOMPARE(result.json().value("ok").toBool(true), false);
        QVERIFY(result.json().value("error").toString().contains("teapot"));

        const Result missing = run({"check", "gone.omablend"});
        QCOMPARE(missing.code, 1);
        QVERIFY(missing.err.contains("gone.omablend"));
        QVERIFY(missing.out.isEmpty());

        QCOMPARE(run({"check"}).code, 1);
    }

    void checkListsTheParents() {
        // The ball is the cube's child; the parent is its place in the list.
        QVERIFY(write(path("linked.omablend"),
                      QByteArray(scene).replace("\"color\": \"#0000ff\"", "\"color\": \"#0000ff\", \"parent\": 0")));
        const Result result = run({"check", "linked.omablend", "--json"});
        QCOMPARE(result.code, 0);
        const QJsonArray objects = result.json().value("objects").toArray();
        QVERIFY(!objects[0].toObject().contains("parent"));
        QCOMPARE(objects[1].toObject().value("parent"), QJsonValue(0));
        const Result text = run({"check", "linked.omablend"});
        QVERIFY2(text.out.contains("parent Cube (objects[0])"), qPrintable(text.out));

        // A link that loops back is refused, naming the object.
        QVERIFY(write(path("loop.omablend"),
                      QByteArray(scene).replace("\"color\": \"#ff0000\"", "\"color\": \"#ff0000\", \"parent\": 0")));
        const Result loop = run({"check", "loop.omablend"});
        QCOMPARE(loop.code, 1);
        QVERIFY2(loop.err.contains("object 1 is its own parent"), qPrintable(loop.err));
        QVERIFY(write(path("far.omablend"),
                      QByteArray(scene).replace("\"color\": \"#ff0000\"", "\"color\": \"#ff0000\", \"parent\": 7")));
        const Result far = run({"check", "far.omablend"});
        QCOMPARE(far.code, 1);
        QVERIFY2(far.err.contains("object 1 has no valid parent"), qPrintable(far.err));
    }

    void checkListsTheAnimation() {
        // The cube slides along X over two keys and the scene runs 1 to 48
        // at 30 fps; check lists the objects at rest and counts the keys.
        QVERIFY(write(path("slide.omablend"),
                      QByteArray(scene)
                          .replace("\"color\": \"#ff0000\"",
                                   "\"color\": \"#ff0000\", \"tracks\": [{\"channel\": \"position\", \"keys\": ["
                                   "{\"frame\": 1, \"value\": [0, 0.5, 0]}, {\"frame\": 48, \"value\": [4, 0.5, 0]}]}]")
                          .replace("\"version\": 1,", "\"version\": 1, \"animation\": {\"last\": 48, \"fps\": 30},")));
        const Result result = run({"check", "slide.omablend", "--json"});
        QCOMPARE(result.code, 0);
        QCOMPARE(result.json().value("animation").toObject(),
                 (QJsonObject{{"first", 1}, {"last", 48}, {"fps", 30}, {"animatedObjects", 1}, {"keys", 2}}));
        const QJsonObject cube = result.json().value("objects").toArray()[0].toObject();
        QCOMPARE(cube.value("tracks").toArray()[0].toObject(),
                 (QJsonObject{{"channel", "position"}, {"keys", 2}, {"first", 1}, {"last", 48}}));
        QVERIFY(!result.json().value("objects").toArray()[1].toObject().contains("tracks"));
        const Result text = run({"check", "slide.omablend"});
        QVERIFY2(text.out.contains("animation: frames 1-48 at 30 fps, 1 object animated, 2 keys"), qPrintable(text.out));
        QVERIFY2(text.out.contains("keys position 2 (1-48)"), qPrintable(text.out));
        // A scene without animation says nothing of it in text.
        QVERIFY(!run({"check", "scene.omablend"}).out.contains("animation"));

        // A key out of order is refused, naming the object, track and key.
        QVERIFY(write(path("bad-slide.omablend"), QByteArray(read(path("slide.omablend"))).replace("\"frame\": 48", "\"frame\": 1")));
        const Result bad = run({"check", "bad-slide.omablend"});
        QCOMPARE(bad.code, 1);
        QVERIFY2(bad.err.contains("key 2 of object 1's track 1 is not after the key before it"), qPrintable(bad.err));
    }

    void checkListsTheModifiers() {
        // The cube gets two arrays of two: four cubes, as the base's 8
        // vertices and 6 faces become 32 and 24. Both counts are listed,
        // the base's as the file holds it and what the modifiers make.
        const QByteArray stack = "\"modifiers\": [{\"type\": \"array\", \"count\": 2, \"offset\": [-2.2, 0, 0]}, "
                                 "{\"type\": \"array\", \"count\": 2, \"offset\": [0, 0, -1.2]}, "
                                 "{\"type\": \"mirror\", \"axes\": [false, true, false], \"enabled\": false}]";
        QVERIFY(write(path("legs.omablend"),
                      QByteArray(scene).replace("\"color\": \"#ff0000\"", "\"color\": \"#ff0000\", " + stack)));
        const Result result = run({"check", "legs.omablend", "--json"});
        QCOMPARE(result.code, 0);
        const QJsonObject cube = result.json().value("objects").toArray()[0].toObject();
        QCOMPARE(cube.value("vertices").toInt(), 8);
        QCOMPARE(cube.value("faces").toInt(), 6);
        QCOMPARE(cube.value("evaluated").toObject().value("vertices").toInt(), 32);
        QCOMPARE(cube.value("evaluated").toObject().value("faces").toInt(), 24);
        QVERIFY(!cube.value("evaluated").toObject().value("cut").toBool());
        const QJsonArray modifiers = cube.value("modifiers").toArray();
        QCOMPARE(modifiers.size(), 3);
        QCOMPARE(modifiers[0].toObject().value("offset").toArray(), QJsonArray({-2.2, 0, 0}));
        QCOMPARE(modifiers[2].toObject().value("axes").toArray(), QJsonArray({false, true, false}));
        QVERIFY(!modifiers[2].toObject().value("enabled").toBool());
        // An object without modifiers lists none.
        QVERIFY(!result.json().value("objects").toArray()[1].toObject().contains("modifiers"));
        const Result text = run({"check", "legs.omablend"});
        QVERIFY2(text.out.contains("8 vertices, 6 faces  modifiers array 2 × (-2.2 0 0), array 2 × (0 0 -1.2), mirror Y (off) "
                                   "make 32 vertices, 24 faces"),
                 qPrintable(text.out));

        // Every export writes the copies: three more cubes than the same
        // scene without the modifiers, 18 faces and 36 triangles.
        for (const char *format : {"obj", "stl", "glb"}) {
            const Result plain = run({"export", "scene.omablend", QString("plain/scene.") + format, "--json"});
            const Result legs = run({"export", "legs.omablend", QString("legs/legs.") + format, "--json"});
            QCOMPARE(legs.code, 0);
            QCOMPARE(legs.json().value("triangles").toInt() - plain.json().value("triangles").toInt(), 36);
            if (QByteArray(format) == "obj")
                QCOMPARE(legs.json().value("faces").toInt() - plain.json().value("faces").toInt(), 18);
        }

        // A bad modifier is refused, naming the object and the modifier.
        QVERIFY(write(path("bad-legs.omablend"),
                      QByteArray(scene).replace("\"color\": \"#ff0000\"", "\"color\": \"#ff0000\", \"modifiers\": [{\"type\": \"array\", \"count\": 0, \"offset\": [1, 0, 0]}]")));
        const Result bad = run({"check", "bad-legs.omablend"});
        QCOMPARE(bad.code, 1);
        QVERIFY2(bad.err.contains("object 1's modifier 1 has no valid count"), qPrintable(bad.err));

        // A subdivision lists its levels, and what two levels make of the
        // cube: 98 vertices, 96 faces. Every export writes those faces,
        // 192 triangles where the plain cube has 12.
        QVERIFY(write(path("round.omablend"),
                      QByteArray(scene).replace("\"color\": \"#ff0000\"",
                                                "\"color\": \"#ff0000\", \"modifiers\": [{\"type\": \"subdivision\", \"levels\": 2}]")));
        const Result round = run({"check", "round.omablend", "--json"});
        QCOMPARE(round.code, 0);
        const QJsonObject smooth = round.json().value("objects").toArray()[0].toObject();
        QCOMPARE(smooth.value("modifiers").toArray()[0].toObject().value("type").toString(), QString("subdivision"));
        QCOMPARE(smooth.value("modifiers").toArray()[0].toObject().value("levels").toInt(), 2);
        QVERIFY(smooth.value("modifiers").toArray()[0].toObject().value("enabled").toBool());
        QCOMPARE(smooth.value("evaluated").toObject().value("vertices").toInt(), 98);
        QCOMPARE(smooth.value("evaluated").toObject().value("faces").toInt(), 96);
        QVERIFY(!smooth.value("evaluated").toObject().value("cut").toBool());
        // The shading is the setting the file holds, Auto, not how it is drawn.
        QCOMPARE(smooth.value("shading").toString(), QString("auto"));
        const Result roundText = run({"check", "round.omablend"});
        QVERIFY2(roundText.out.contains("8 vertices, 6 faces  modifiers subdivision 2 make 98 vertices, 96 faces"),
                 qPrintable(roundText.out));
        for (const char *format : {"obj", "stl", "glb"}) {
            const Result plain = run({"export", "scene.omablend", QString("plain/scene.") + format, "--json"});
            const Result rounded = run({"export", "round.omablend", QString("round/round.") + format, "--json"});
            QCOMPARE(rounded.code, 0);
            QCOMPARE(rounded.json().value("triangles").toInt() - plain.json().value("triangles").toInt(), 192 - 12);
            if (QByteArray(format) == "obj")
                QCOMPARE(rounded.json().value("faces").toInt() - plain.json().value("faces").toInt(), 96 - 6);
        }
        // Levels out of range are refused.
        QVERIFY(write(path("bad-round.omablend"),
                      QByteArray(scene).replace("\"color\": \"#ff0000\"",
                                                "\"color\": \"#ff0000\", \"modifiers\": [{\"type\": \"subdivision\", \"levels\": 7}]")));
        const Result badRound = run({"check", "bad-round.omablend"});
        QCOMPARE(badRound.code, 1);
        QVERIFY2(badRound.err.contains("object 1's modifier 1 has no valid levels"), qPrintable(badRound.err));
    }

    void exportWritesObjAndMtl() {
        const Result result = run({"export", "scene.omablend", "out/scene.obj", "--json"});
        QCOMPARE(result.code, 0);
        const QJsonObject json = result.json();
        QVERIFY(json.value("ok").toBool());
        QCOMPARE(canonical(json.value("obj").toString()), canonical(path("out/scene.obj")));
        QCOMPARE(canonical(json.value("mtl").toString()), canonical(path("out/scene.mtl")));
        QCOMPARE(json.value("objects").toInt(), 2);
        QVERIFY(json.value("vertices").toInt() > 8);
        const QByteArray obj = read(path("out/scene.obj"));
        QVERIFY(obj.contains("mtllib scene.mtl\n"));
        QVERIFY(obj.contains("\no Cube\n"));
        QVERIFY(obj.contains("\no Ball\n"));
        QCOMPARE(obj.count("\nv "), json.value("vertices").toInt());
        QCOMPARE(obj.count("\nf "), json.value("faces").toInt());
        // The cube's quads stay quads.
        QVERIFY(obj.contains("\nf 5//"));
        QVERIFY(json.value("triangles").toInt() > json.value("faces").toInt());
        QVERIFY(read(path("out/scene.mtl")).contains("Kd 1.000000 0.000000 0.000000"));

        const Result text = run({"export", "scene.omablend", "text.obj"});
        QCOMPARE(text.code, 0);
        QVERIFY(text.out.contains("Exported 2 objects"));
    }

    void exportRefusesWhatWouldLoseTheScene() {
        QCOMPARE(run({"export", "scene.omablend", "scene.png"}).code, 1);
        QVERIFY(write(path("model.obj"), scene));
        const Result over = run({"export", "model.obj", "model.obj"});
        QCOMPARE(over.code, 1);
        QVERIFY(!over.err.isEmpty());
        QCOMPARE(read(path("model.obj")), scene);
        QVERIFY(!QFileInfo::exists(path("model.mtl")));

        // Supplying print units must leave the same protection in place.
        QVERIFY(write(path("print.omablend"), scene));
        QVERIFY(QFile::link(path("print.omablend"), path("print.stl")));
        const Result scaled = run({"export", "print.omablend", "print.stl", "--scale", "1000", "--json"});
        QCOMPARE(scaled.code, 1);
        QVERIFY(scaled.json().value("error").toString().contains("other than the scene"));
        QCOMPARE(read(path("print.omablend")), scene);
        QVERIFY(QFileInfo(path("print.stl")).isSymLink());
    }

    void exportPicksTheFormatFromTheExtension() {
        const Result glb = run({"export", "scene.omablend", "out/scene.glb", "--json"});
        QCOMPARE(glb.code, 0);
        QJsonObject json = glb.json();
        QVERIFY(json.value("ok").toBool());
        QCOMPARE(json.value("format").toString(), QString("glb"));
        QCOMPARE(canonical(json.value("glb").toString()), canonical(path("out/scene.glb")));
        QCOMPARE(json.value("objects").toInt(), 2);
        QCOMPARE(json.value("materials").toInt(), 2);
        const QByteArray bytes = read(path("out/scene.glb"));
        QVERIFY(bytes.startsWith("glTF"));
        QCOMPARE(json.value("triangles").toInt() > 12, true);

        const Result stl = run({"export", "scene.omablend", "scene.STL", "--json"});
        QCOMPARE(stl.code, 0);
        json = stl.json();
        QCOMPARE(json.value("format").toString(), QString("stl"));
        // 84 bytes of header and count, then 50 a triangle.
        QCOMPARE(read(path("scene.STL")).size(), 84 + 50 * json.value("triangles").toInt());
        const Result scaled = run({"export", "scene.omablend", "print-mm.stl", "--scale", "1000", "--json"});
        QCOMPARE(scaled.code, 0);
        QCOMPARE(scaled.json().value("triangles"), json.value("triangles"));
        const QJsonArray size = scaled.json().value("size").toArray();
        QCOMPARE(size.size(), 3);
        for (int axis = 0; axis < 3; ++axis)
            QCOMPARE(float(size[axis].toDouble()), 1000 * float(json.value("size").toArray()[axis].toDouble()));

        QVERIFY(write(path("lamp.omablend"), QByteArray(scene).replace("\"objects\": [", "\"objects\": [{\"name\": \"Lamp\", \"kind\": \"point\", \"position\": [0, 3, 0], \"rotation\": [0, 0, 0], \"scale\": [1, 1, 1], \"color\": \"#ffffff\"},")));
        const Result text = run({"export", "scene.omablend", "scene.glb"});
        QCOMPARE(text.code, 0);
        QVERIFY(text.out.contains("Exported 2 objects to scene.glb"));
        QCOMPARE(run({"help", "export"}).out.contains(".stl"), true);

        // USD says what it doesn't hold, once, on stderr and in the JSON.
        const Result usd = run({"export", "lamp.omablend", "out/lamp.usda", "--json"});
        QCOMPARE(usd.code, 0);
        json = usd.json();
        QCOMPARE(json.value("format").toString(), QString("usda"));
        QCOMPARE(canonical(json.value("usda").toString()), canonical(path("out/lamp.usda")));
        QCOMPARE(json.value("objects").toInt(), 2);
        QCOMPARE(json.value("lights").toInt(), 1);
        QCOMPARE(json.value("cameras").toInt(), 0);
        QCOMPARE(json.value("leftOut").toArray().size(), 1);
        QVERIFY(json.value("leftOut")[0].toString().startsWith("Lamps fade faster in USD"));
        QCOMPARE(usd.err.trimmed(), json.value("leftOut")[0].toString());
        QVERIFY(run({"export", "lamp.omablend", "out/lamp.usda"}).out.contains("Exported 2 objects, 1 light to out/lamp.usda"));
        QVERIFY(read(path("out/lamp.usda")).startsWith("#usda 1.0\n"));
        const Result whole = run({"export", "scene.omablend", "out/scene.usda"});
        QCOMPARE(whole.code, 0);
        QVERIFY(whole.err.isEmpty());
        QVERIFY(whole.out.contains("Exported 2 objects to out/scene.usda"));

        // Its images go along, beside it or in it, and one that is missing is
        // said once.
        QVERIFY(write(path("wood.omablend"), QByteArray(scene).replace("\"kind\": \"cube\"", "\"kind\": \"cube\", \"texture\": {\"image\": \"builtin:checker\", \"normal\": \"gone.png\"}")));
        for (const QString &format : {QString("usda"), QString("usdz")}) {
            const Result wood = run({"export", "wood.omablend", "wooden/wood." + format, "--json"});
            QCOMPARE(wood.code, 0);
            QCOMPARE(canonical(wood.json().value(format).toString()), canonical(path("wooden/wood." + format)));
            QCOMPARE(wood.json().value("missingImages").toArray().size(), 1);
            QCOMPARE(wood.err.trimmed(), QString("Images that can't be read are left out: \"gone.png\"."));
            QCOMPARE(QFileInfo::exists(path("wooden/textures/builtin-checker.png")), format == "usda");
            QVERIFY(read(path("wooden/wood." + format)).contains("textures/builtin-checker.png"));
            QDir(path("wooden")).removeRecursively();
        }

        // Over the scene itself, never, whatever it is called.
        for (const QString &name : {QString("model.glb"), QString("model.stl"), QString("model.usda"), QString("model.usdz")}) {
            QVERIFY(write(path(name), scene));
            const Result over = run({"export", name, name, "--json"});
            QCOMPARE(over.code, 1);
            QVERIFY(over.err.contains("other than the scene"));
            QCOMPARE(read(path(name)), scene);
        }
    }

    void importTurnsAnObjIntoAScene() {
        QVERIFY(write(path("boxes.obj"), "mtllib boxes.mtl\no Left\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\n"
                                         "usemtl red\nf 1 2 3 4\no Right\nv 2 0 0\nv 4 0 0\nv 4 2 0\nf -3 -2 -1\n"));
        QVERIFY(write(path("boxes.mtl"), "newmtl red\nKd 1 0 0\n"));
        const Result result = run({"import", "boxes.obj", "boxes.omablend", "--json"});
        QCOMPARE(result.code, 0);
        QVERIFY(result.err.isEmpty());
        QJsonObject json = result.json();
        QVERIFY(json.value("ok").toBool());
        QCOMPARE(canonical(json.value("file").toString()), canonical(path("boxes.omablend")));
        const QJsonArray objects = json.value("objects").toArray();
        QCOMPARE(objects.size(), 2);
        QCOMPARE(objects[0].toObject().value("name").toString(), QString("Left"));
        QCOMPARE(objects[0].toObject().value("color").toString(), QString("#ff0000"));
        QCOMPARE(objects[0].toObject().value("position").toArray(), QJsonArray({0.5, 0.5, 0}));
        QCOMPARE(objects[1].toObject().value("faces").toInt(), 1);

        // The scene it wrote checks, with the meshes as imported.
        const Result checked = run({"check", "boxes.omablend", "--json"});
        QCOMPARE(checked.code, 0);
        QCOMPARE(checked.json().value("objects").toArray()[0].toObject().value("kind").toString(), QString("mesh"));
        QCOMPARE(checked.json().value("objects").toArray()[1].toObject().value("vertices").toInt(), 3);

        // A scene already there is someone's work: kept unless --force.
        const QByteArray scene = read(path("boxes.omablend"));
        const Result again = run({"import", "boxes.obj", "boxes.omablend", "--json"});
        QCOMPARE(again.code, 1);
        QVERIFY(again.err.contains("--force"));
        QVERIFY(!again.json().value("ok").toBool(true));
        QCOMPARE(read(path("boxes.omablend")), scene);
        QCOMPARE(run({"import", "boxes.obj", "boxes.omablend", "--force"}).code, 0);
        QCOMPARE(run({"import", "boxes.obj", "boxes.txt"}).code, 1);

        const Result text = run({"import", "boxes.obj", "text.omablend"});
        QCOMPARE(text.code, 0);
        QVERIFY(text.out.contains("Imported 2 objects"));
        QCOMPARE(json.value("droppedFaces").toInt(-1), 0);
        QVERIFY(text.err.isEmpty());
    }

    void importSaysWhichFacesItLeftOut() {
        // Faces that fold back on themselves can't be kept; the import goes
        // ahead without them and says how many, on stderr and in the JSON.
        QVERIFY(write(path("folds.obj"), "v 0 0 0\nv 1 0 0\nv 1 1 0\nf 1 2 3\nf 1 2 2\nf 1 3 1\n"));
        const Result result = run({"import", "folds.obj", "folds.omablend", "--json"});
        QCOMPARE(result.code, 0);
        QVERIFY(result.json().value("ok").toBool());
        QCOMPARE(result.json().value("droppedFaces").toInt(), 2);
        QCOMPARE(result.err, QByteArray("Left out 2 faces of folds.obj that fold back on themselves.\n"));
        QVERIFY(write(path("fold.obj"), "v 0 0 0\nv 1 0 0\nv 1 1 0\nf 1 2 3\nf 1 2 2\n"));
        const Result one = run({"import", "fold.obj", "fold.omablend"});
        QCOMPARE(one.code, 0);
        QCOMPARE(one.err, QByteArray("Left out 1 face of fold.obj that folds back on itself.\n"));
    }

    void importSaysWhatIsWrong() {
        QVERIFY(write(path("broken.obj"), "v 0 0 0\nv 1 0 0\nf 1 2 3\n"));
        const Result result = run({"import", "broken.obj", "broken.omablend", "--json"});
        QCOMPARE(result.code, 1);
        QVERIFY(result.err.contains("broken.obj: line 3"));
        QVERIFY(!result.json().value("ok").toBool(true));
        QVERIFY(result.json().value("error").toString().contains("line 3"));
        QVERIFY(!QFileInfo::exists(path("broken.omablend")));
        const Result missing = run({"import", "nothing.obj", "nothing.omablend"});
        QCOMPARE(missing.code, 1);
        QVERIFY(missing.err.contains("nothing.obj"));
        QVERIFY(missing.out.isEmpty());
        // With no arguments it says so, and never opens the window.
        const Result bare = run({"import"});
        QCOMPARE(bare.code, 1);
        QVERIFY(!bare.err.isEmpty());
    }

    void skillPrintsAndInstalls() {
        const Result printed = run({"skill"});
        QCOMPARE(printed.code, 0);
        QVERIFY(printed.out.startsWith("---\nname: omablend\n"));

        QVERIFY(QDir().mkpath(path("home/.claude")));
        for (int time = 0; time < 2; ++time) {
            const Result installed = run({"skill", "install"});
            QCOMPARE(installed.code, 0);
            QCOMPARE(read(path("home/.agents/skills/omablend/SKILL.md")), printed.out);
            const QFileInfo link(path("home/.claude/skills/omablend"));
            QVERIFY(link.isSymLink());
            QCOMPARE(QFileInfo(link.filePath() + "/SKILL.md").canonicalFilePath(),
                     QFileInfo(path("home/.agents/skills/omablend/SKILL.md")).canonicalFilePath());
        }
        QCOMPARE(run({"skill", "remove"}).code, 1);
    }

    // An agent reads the skill whole for every task, and its shell shows it some
    // 30,000 characters of a command at most.
    void theGuideComesInPieces() {
        const QString skill = run({"skill"}).out;
        QVERIFY2(skill.size() < 12000, qPrintable(QString::number(skill.size())));
        const Result list = run({"guide"});
        QCOMPARE(list.code, 0);
        QStringList topics;
        for (const QString &line : QString::fromUtf8(list.out).split('\n', Qt::SkipEmptyParts))
            topics << line.section(' ', 0, 0);
        QVERIFY(topics.size() > 20);
        QString all = skill;
        for (const QString &topic : std::as_const(topics)) {
            QVERIFY2(skill.contains("- `" + topic + "`: "), qPrintable(topic));
            const Result printed = run({"guide", topic});
            QCOMPARE(printed.code, 0);
            QVERIFY2(printed.out.startsWith("# ") && printed.out.size() < 20000, qPrintable(topic));
            all += printed.out;
        }
        // What the texts send the reader to is there.
        const QRegularExpression sent("omablend\\s+guide\\s+([a-z ]+)`");
        for (auto it = sent.globalMatch(all); it.hasNext();)
            for (const QString &topic : it.next().captured(1).split(' ', Qt::SkipEmptyParts))
                QVERIFY2(topics.contains(topic), qPrintable(topic));

        const Result two = run({"guide", "lights", "look"});
        QVERIFY(two.out.contains("# Lights") && two.out.contains("# omablend look"));
        const Result wrong = run({"guide", "lights", "lightning"});
        QCOMPARE(wrong.code, 1);
        QVERIFY(wrong.out.contains("# Lights") && wrong.err.contains("lightning") && wrong.err.contains("materials"));
        // A word for what one is about finds it, and each is printed once.
        const Result cloth = run({"guide", "cloth", "physics", "fur"});
        QCOMPARE(cloth.code, 0);
        QCOMPARE(cloth.out, run({"guide", "physics", "hair"}).out);
    }

    // Lights, cameras and rendering.

    void checkListsLightsCamerasAndTheRender() {
        QVERIFY(write(path("lit.omablend"), litScene(true)));
        const Result result = run({"check", "lit.omablend", "--json"});
        QCOMPARE(result.code, 0);
        const QJsonObject json = result.json();
        const QJsonArray objects = json.value("objects").toArray();
        QCOMPARE(objects.size(), 4);
        QCOMPARE(objects[2].toObject().value("light").toObject().value("strength").toDouble(), 2.0);
        QCOMPARE(objects[3].toObject().value("camera").toObject(), (QJsonObject{{"fov", 40}, {"focus", 0}, {"blur", 0}, {"active", true}}));
        QCOMPARE(json.value("render").toObject().value("width").toInt(), 320);
        QVERIFY(json.value("render").toObject().value("transparent").toBool());
        // A mesh has a material; a light and a camera have none.
        QCOMPARE(objects[0].toObject().value("roughness").toDouble(), 0.6);
        for (int i : {2, 3}) {
            for (const char *field : {"metallic", "roughness", "emission", "shading"})
                QVERIFY2(!objects[i].toObject().contains(field), field);
        }
        // The list without --json says what each is.
        const Result text = run({"check", "lit.omablend"});
        QCOMPARE(text.code, 0);
        QVERIFY2(text.out.contains("Sun (sun)  position 0 3 3  rotation -30 0 0  #ffffff  strength 2  shadows"),
                 qPrintable(text.out));
        QVERIFY(text.out.contains("Eye (camera)  position 0 0 4  rotation 0 0 0  field of view 40  renders"));
        QVERIFY(text.out.contains("Ball (sphere)") && text.out.contains("hidden"));

        // A file that gives a light a material is refused, naming the field.
        QByteArray shiny = litScene(true);
        shiny.replace("\"light\":", "\"metallic\": 1, \"light\":");
        QVERIFY(write(path("shiny-sun.omablend"), shiny));
        const Result refused = run({"check", "shiny-sun.omablend"});
        QCOMPARE(refused.code, 1);
        QVERIFY2(refused.err.contains("metallic"), qPrintable(refused.err));

        // Exports count only what they write.
        const Result exported = run({"export", "lit.omablend", "lit.stl", "--json"});
        QCOMPARE(exported.code, 0);
        QCOMPARE(exported.json().value("objects").toInt(), 2);
        // And say what they don't.
        for (const char *name : {"lit.stl", "lit.obj"}) {
            const Result lacking = run({"export", "lit.omablend", name, "--json"});
            const QString said = lacking.json().value("leftOut")[0].toString();
            QVERIFY2(said.contains("no lights or cameras"), qPrintable(said));
            QVERIFY(lacking.err.contains(said.toUtf8()));
        }
        const Result plain = run({"export", "scene.omablend", "plain.stl", "--json"});
        QCOMPARE(exported.json().value("triangles").toInt(), plain.json().value("triangles").toInt());
    }

    void renderSaysWhatItNeeds() {
        QVERIFY(write(path("blind.omablend"), litScene(false)));
        QVERIFY(write(path("lit.omablend"), litScene(true)));
        const Result help = run({"help"});
        QVERIFY(help.out.contains("render <scene> <out.png>"));

        // No camera, whatever draws.
        const Result blind = run({"render", "blind.omablend", "blind.png", "--json"});
        QCOMPARE(blind.code, 1);
        QVERIFY(blind.err.contains("no camera"));
        QVERIFY(!blind.json().value("ok").toBool());
        QVERIFY(!QFile::exists(path("blind.png")));

        // Qt's software renderer draws no 3D: said, not a blank picture.
        const Result software = run({"render", "lit.omablend", "soft.png"}, {{"QT_QUICK_BACKEND", "software"}});
        QCOMPARE(software.code, 1);
        QVERIFY2(software.err.contains("GPU"), software.err.constData());
        QVERIFY(!QFile::exists(path("soft.png")));

        // Only a PNG, and a size that makes sense.
        QCOMPARE(run({"render", "lit.omablend", "lit.jpg"}).code, 1);
        const Result size = run({"render", "lit.omablend", "x.png", "--size", "10x10"});
        QCOMPARE(size.code, 1);
        QVERIFY(size.err.contains("--size"));
        QCOMPARE(run({"render", "lit.omablend", "x.png", "--size", "wide"}).code, 1);
        QVERIFY(!QFile::exists(path("x.png")));
    }

    // render's exposure, on pictures made here: the GPU that draws a real
    // one isn't there when tests run.
    void exposureCountsWhatIsLitNotTheBackground() {
        const QColor background("#404040");
        // A quarter white, a quarter black, half background.
        QImage image(100, 100, QImage::Format_ARGB32);
        image.fill(background);
        for (int y = 0; y < 50; ++y)
            for (int x = 0; x < 100; ++x)
                image.setPixel(x, y, x < 50 ? qRgb(255, 255, 255) : qRgb(0, 0, 0));
        Exposure exposure = measureExposure(image, background, false);
        QCOMPARE(exposure.counted, 0.5);
        QCOMPARE(exposure.blownOut, 0.5);
        QCOMPARE(exposure.black, 0.5);
        QCOMPARE(exposure.brightness, 0.5);
        QCOMPARE(exposure.verdict(), QString("too bright"));
        QVERIFY(exposure.advice().startsWith("Too bright: 50.0% of the picture"));

        // Near white with a little shading left is not blown out; a red at
        // full strength is a colour, not white.
        image.fill(qRgb(245, 252, 252));
        for (int x = 0; x < 100; ++x)
            image.setPixel(x, 0, qRgb(255, 0, 0));
        exposure = measureExposure(image, background, false);
        QCOMPARE(exposure.counted, 1.0);
        QCOMPARE(exposure.blownOut, 0.0);
        QCOMPARE(exposure.verdict(), QString("ok"));
        QVERIFY(exposure.advice().isEmpty());

        // Mostly black is too dark; a white background is still background.
        image.fill(Qt::white);
        for (int y = 0; y < 30; ++y)
            for (int x = 0; x < 100; ++x)
                image.setPixel(x, y, qRgb(2, 3, 4));
        exposure = measureExposure(image, Qt::white, false);
        QCOMPARE(exposure.counted, 0.3);
        QCOMPARE(exposure.blownOut, 0.0);
        QCOMPARE(exposure.black, 1.0);
        QCOMPARE(exposure.verdict(), QString("too dark"));
        QVERIFY(exposure.advice().startsWith("Too dark"));

        // So is a picture where nothing is lit, though none of it is black,
        // and it says by how much; a bright thing in the dark isn't.
        image.fill(qRgb(26, 26, 26));
        exposure = measureExposure(image, background, false);
        QCOMPARE(exposure.black, 0.0);
        QCOMPARE(exposure.verdict(), QString("too dark"));
        QVERIFY(exposure.advice().contains("Exposure alone won't help"));
        exposure.better = 2.5;
        QVERIFY2(exposure.advice().contains("{\"op\": \"scene\", \"exposure\": 2.5}"), qPrintable(exposure.advice()));
        for (int y = 0; y < 10; ++y)
            for (int x = 0; x < 100; ++x)
                image.setPixel(x, y, qRgb(200, 190, 180));
        exposure = measureExposure(image, background, false);
        QVERIFY(exposure.highlight > 0.7 && exposure.brightness < Exposure::dim);
        QCOMPARE(exposure.verdict(), QString("ok"));

        // A clear background is what has no alpha.
        image.fill(Qt::transparent);
        image.setPixel(0, 0, qRgb(255, 255, 255));
        exposure = measureExposure(image, background, true);
        QCOMPARE(exposure.counted, 0.0001);
        QCOMPARE(exposure.blownOut, 1.0);
        image.fill(Qt::transparent);
        QCOMPARE(measureExposure(image, background, true).counted, 0.0);
        QVERIFY(measureExposure(image, background, true).line().contains("nothing but background"));
        QCOMPARE(measureExposure(QImage(), background, false).counted, 0.0);
    }

    // What glows is meant to be bright: a pixel white only because it glows
    // is not blown out, and its halo over the background is background.
    void exposureLeavesOutWhatGlows() {
        const QColor background("#202020");
        QImage lit(10, 10, QImage::Format_ARGB32), plain(10, 10, QImage::Format_ARGB32);
        lit.fill(Qt::white);
        plain.fill(qRgb(128, 128, 128));
        for (int x = 0; x < 10; ++x) {
            plain.setPixel(x, 0, background.rgb()); // the halo, over the background
            plain.setPixel(x, 1, qRgb(255, 255, 255)); // white with the glow off too
        }
        const Exposure exposure = measureExposure(lit, background, false, plain);
        QVERIFY(exposure.glowLeftOut);
        QCOMPARE(exposure.counted, 0.9);
        QCOMPARE(exposure.blownOut, 0.1111);
        QVERIFY(exposure.line().contains("what glows is not counted"));
        // A picture of another size is no help, and is ignored.
        QVERIFY(!measureExposure(lit, background, false, QImage(5, 5, QImage::Format_ARGB32)).glowLeftOut);
    }

    void exposureJsonKeys() {
        QImage image(4, 4, QImage::Format_ARGB32);
        image.fill(Qt::white);
        const QJsonObject json = measureExposure(image, QColor("#404040"), false).toJson();
        QStringList keys = json.keys();
        keys.sort();
        QCOMPARE(keys, QStringList({"advice", "black", "blownOut", "brightness", "counted", "glowLeftOut", "highlight", "recommendedStops", "stops",
                                    "verdict"}));
        QCOMPARE(json.value("blownOut").toDouble(), 1.0);
        QCOMPARE(json.value("verdict").toString(), QString("too bright"));
        QVERIFY(json.value("advice").toString().contains("omablend guide lights"));
        image.fill(qRgb(120, 120, 120));
        QVERIFY(measureExposure(image, QColor("#404040"), false).toJson().value("advice").isNull());
        // render's help says what it reports.
        QVERIFY(run({"help", "render"}).out.contains("\"exposure\""));
    }

    void exportCarriesTheAnimationToGlb() {
        QVERIFY(write(path("moving.omablend"), animatedScene()));
        const Result glb = run({"export", "moving.omablend", "moving.glb", "--json"});
        QVERIFY2(glb.code == 0, glb.err.constData());
        const QJsonObject animation = glb.json().value("animation").toObject();
        QCOMPARE(animation.value("animatedObjects").toInt(), 1);
        QCOMPARE(animation.value("frames").toInt(), 4);
        QCOMPARE(animation.value("fps").toInt(), 8);
        QVERIFY(read(path("moving.glb")).contains("\"animations\""));
        QVERIFY(run({"export", "moving.omablend", "moving.glb"}).out.contains("1 animated over 4 frames"));
        // A still scene says nothing of animation.
        QVERIFY(write(path("lit.omablend"), litScene(true)));
        QVERIFY(!run({"export", "lit.omablend", "lit.glb", "--json"}).json().contains("animation"));
    }

    void renderingAnAnimationSaysWhatItNeeds() {
        // Every refusal of --frame, --frames and a video comes before a
        // frame is drawn, so none needs a GPU and each is checked here.
        QVERIFY(write(path("moving.omablend"), animatedScene()));
        QVERIFY(write(path("blindmoving.omablend"), animatedScene(false)));
        const Result help = run({"help", "render"});
        for (const char *option : {"--frame <N>", "--frames <FRAMES>", "--video", "--keep-frames", "shot-0001.png"})
            QVERIFY2(help.out.contains(option), option);
        QVERIFY(run({"help"}).out.contains("render <scene> <out.mp4>"));

        auto refused = [&](const QStringList &arguments, const char *says, const QHash<QString, QString> &extra = {}) {
            const Result result = run(arguments, extra);
            if (result.code != 1 || !result.err.contains(says))
                return QString("%1: exit %2, %3").arg(arguments.join(' ')).arg(result.code).arg(QString::fromUtf8(result.err));
            return QString();
        };
        const QHash<QString, QString> software{{"QT_QUICK_BACKEND", "software"}};
        for (const QString &problem : {
                 refused({"render", "moving.omablend", "r/shot.png", "--frames", "5-2"}, "--frames takes a range"),
                 refused({"render", "moving.omablend", "r/shot.png", "--frames=0-100001"}, "--frames takes a range"),
                 refused({"render", "moving.omablend", "r/shot.png", "--frames=1to4"}, "--frames takes a range"),
                 refused({"render", "moving.omablend", "r/shot.png", "--frame", "x"}, "--frame takes a frame"),
                 refused({"render", "moving.omablend", "r/shot.png", "--frame", "2", "--frames"}, "--frame renders one"),
                 refused({"render", "moving.omablend", "r/shot.mp4", "--frame", "2"}, "--frame renders one"),
                 refused({"render", "moving.omablend", "r/shot.png", "--video"}, "ending in .mp4"),
                 refused({"render", "moving.omablend", "r/shot.gif", "--frames"}, "ending in .png"),
                 refused({"render", "moving.omablend", "r/shot.png", "--frames", "--keep-frames"}, "--keep-frames"),
                 refused({"render", "blindmoving.omablend", "r/shot.png", "--frames"}, "no camera"),
                 refused({"render", "blindmoving.omablend", "r/shot.mp4"}, "no camera"),
                 // With no ffmpeg on PATH, a video is refused before drawing.
                 refused({"render", "moving.omablend", "r/shot.mp4"}, "ffmpeg", {{"PATH", path("empty")}}),
                 // Qt's software renderer: the range parsed (either way
                 // round), and only drawing found no GPU.
                 refused({"render", "moving.omablend", "r/shot.png", "--frames"}, "GPU", software),
                 refused({"render", "--frames", "moving.omablend", "r/shot.png"}, "GPU", software),
                 refused({"render", "moving.omablend", "r/shot.png", "--frames", "2-3"}, "GPU", software),
                 refused({"render", "moving.omablend", "r/shot.png", "--frame", "3"}, "GPU", software),
                 refused({"render", "moving.omablend", "r/shot.mp4", "--keep-frames"}, "GPU", software)})
            QVERIFY2(problem.isEmpty(), qPrintable(problem));
        // Nothing was written by any of them.
        QVERIFY(!QFileInfo::exists(path("r")) || QDir(path("r")).isEmpty());

        // A folder that can't be written is said too, as JSON when asked.
        QVERIFY(QDir().mkpath(path("locked")));
        QFile::setPermissions(path("locked"), QFileDevice::ReadOwner | QFileDevice::ExeOwner);
        const Result locked = run({"render", "moving.omablend", "locked/shot.png", "--frames", "--json"}, software);
        QFile::setPermissions(path("locked"), QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        QCOMPARE(locked.code, 1);
        QVERIFY2(locked.err.contains("Can't write to"), locked.err.constData());
        QVERIFY(!locked.json().value("ok").toBool());
    }

    void renderingAnAnimationWritesEachFrame() {
        // A GPU renderer draws the frames; where Qt has none it skips, as
        // renderDrawsTheCamerasView does. Every refusal is checked above.
        QVERIFY(write(path("moving.omablend"), animatedScene()));
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        const Result frames = run({"render", "moving.omablend", "seq/shot.png", "--frames", "--json", "--size", "64x48"}, gpu);
        if (frames.code == 1 && frames.err.contains("GPU"))
            SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so the frames aren't drawn: " + frames.err.trimmed()));
        QVERIFY2(frames.code == 0, frames.err.constData());
        QVERIFY(frames.err.contains("Rendered frame 4 (4 of 4)"));
        const QJsonObject json = frames.json();
        QCOMPARE(json.value("first").toInt(), 1);
        QCOMPARE(json.value("last").toInt(), 4);
        QCOMPARE(json.value("fps").toInt(), 8);
        QCOMPARE(canonical(json.value("pattern").toString()), canonical(path("seq/shot.png")));
        const QJsonArray written = json.value("written").toArray();
        QCOMPARE(written.size(), 4);
        QCOMPARE(QDir(path("seq")).entryList(QDir::Files),
                 (QStringList{"shot-0001.png", "shot-0002.png", "shot-0003.png", "shot-0004.png"}));
        QCOMPARE(canonical(written[3].toString()), canonical(path("seq/shot-0004.png")));
        // The cube moved between the first frame and the last, and frame 3
        // of the sequence is the picture --frame 3 draws on its own.
        QVERIFY(QImage(path("seq/shot-0001.png")) != QImage(path("seq/shot-0004.png")));
        const Result one = run({"render", "moving.omablend", "three.png", "--frame", "3", "--json", "--size", "64x48"}, gpu);
        QVERIFY2(one.code == 0, one.err.constData());
        QCOMPARE(one.json().value("frame").toInt(), 3);
        QCOMPARE(QImage(path("three.png")), QImage(path("seq/shot-0003.png")));
        // A range of its own, given after the scene.
        const Result part = run({"render", "moving.omablend", "part/p.png", "--frames", "2-3", "--size", "64x48"}, gpu);
        QVERIFY2(part.code == 0, part.err.constData());
        QCOMPARE(QDir(path("part")).entryList(QDir::Files), (QStringList{"p-0002.png", "p-0003.png"}));

        // A video, at the scene's speed, its frames gone after or kept.
        const Result video = run({"render", "moving.omablend", "clip/clip.mp4", "--json", "--size", "64x48"}, gpu);
        QVERIFY2(video.code == 0, video.err.constData());
        QCOMPARE(canonical(video.json().value("mp4").toString()), canonical(path("clip/clip.mp4")));
        QCOMPARE(QDir(path("clip")).entryList(QDir::Files), QStringList{"clip.mp4"});
        QProcess ffprobe;
        ffprobe.start("ffprobe", {"-v", "error", "-select_streams", "v:0", "-count_frames", "-show_entries",
                                  "stream=width,height,pix_fmt,r_frame_rate,nb_read_frames", "-of", "json",
                                  path("clip/clip.mp4")});
        QVERIFY(ffprobe.waitForFinished(30000));
        const QJsonObject stream = QJsonDocument::fromJson(ffprobe.readAllStandardOutput())["streams"][0].toObject();
        QCOMPARE(stream.value("nb_read_frames").toString(), QString("4"));
        QCOMPARE(stream.value("r_frame_rate").toString(), QString("8/1"));
        QCOMPARE(stream.value("pix_fmt").toString(), QString("yuv420p"));
        QCOMPARE(stream.value("width").toInt(), 64);
        const Result kept = run({"render", "moving.omablend", "kept/clip.mp4", "--video", "--keep-frames", "--json", "--size", "64x48"}, gpu);
        QVERIFY2(kept.code == 0, kept.err.constData());
        QCOMPARE(kept.json().value("written").toArray().size(), 5);
        QCOMPARE(QDir(path("kept")).entryList(QDir::Files),
                 (QStringList{"clip-0001.png", "clip-0002.png", "clip-0003.png", "clip-0004.png", "clip.mp4"}));
    }

    void renderDrawsTheCamerasView() {
        // The one test that looks at pixels, so it needs a GPU renderer (or
        // Mesa's software OpenGL, which is one too). Where Qt has none it
        // skips, saying so, and only then.
        QVERIFY(write(path("lit.omablend"), litScene(true)));
        // Offscreen, Qt reaches the GPU through an X display, so the one
        // this runs under, if any, is passed on.
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        const Result result = run({"render", "lit.omablend", "shots/lit.png", "--json", "--size", "160x120"}, gpu);
        if (result.code == 1 && result.err.contains("GPU"))
            SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so the render's pixels aren't checked: " + result.err.trimmed()));
        QVERIFY2(result.code == 0, result.err.constData());
        const QJsonObject json = result.json();
        QCOMPARE(json.value("width").toInt(), 160);
        QCOMPARE(json.value("height").toInt(), 120);
        QCOMPARE(json.value("camera").toString(), QString("Eye"));
        QCOMPARE(json.value("lights").toString(), QString("scene"));
        QCOMPARE(canonical(json.value("png").toString()), canonical(path("shots/lit.png")));

        const QImage image(path("shots/lit.png"));
        QCOMPARE(image.size(), QSize(160, 120));
        QVERIFY(image.hasAlphaChannel());
        // The background is see-through; the cube in the middle is red and
        // lit; the hidden green ball behind it is nowhere.
        QCOMPARE(image.pixelColor(2, 2).alpha(), 0);
        const QColor middle = image.pixelColor(80, 60);
        QCOMPARE(middle.alpha(), 255);
        QVERIFY2(middle.red() > 60 && middle.red() > 2 * middle.green() && middle.red() > 2 * middle.blue(),
                 qPrintable(middle.name()));
        for (int y = 0; y < image.height(); y += 2)
            for (int x = 0; x < image.width(); x += 2) {
                const QColor c = image.pixelColor(x, y);
                QVERIFY2(!(c.alpha() > 0 && c.green() > 2 * c.red() && c.green() > 40), "the hidden ball was drawn");
            }
        // Never over the scene, whatever it is called.
        QVERIFY(write(path("odd.png"), litScene(true)));
        const Result over = run({"render", "odd.png", "odd.png"}, gpu);
        QCOMPARE(over.code, 1);
        QCOMPARE(read(path("odd.png")), litScene(true));
    }

    // Another process that has Qt's file of shaders, for however long, holds no
    // render up (see shadercache.h).
    void rendersDontWaitForEachOther() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}, {"XDG_CACHE_HOME", path("cache")}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        QVERIFY(write(path("wait.omablend"), litScene(true)));
        const QStringList render{"render", "wait.omablend", "wait.png", "--size", "80x60"};
        if (run(render, gpu).code != 0)
            SKIP_WITHOUT_GPU("No GPU renderer here, so renders at once aren't checked.");
        const QString folder = path("cache/omablend");
        const QStringList shaders = QDir(folder).entryList({"q3dshadercache-*"}, QDir::Dirs);
        QCOMPARE(shaders.size(), 1);
        QLockFile claimed(folder + "/shaders.lock"), qts(folder + '/' + shaders[0] + "/q3dshadercache.qsbc.lck");
        QVERIFY(claimed.tryLock(0));
        QVERIFY(qts.tryLock(0));
        QFile::remove(path("wait.png"));
        const Result held = run(render, gpu);
        QVERIFY2(held.code == 0, held.err.constData());
        QCOMPARE(QImage(path("wait.png")).size(), QSize(80, 60));
    }

    // Qt reads and writes all the shaders it ever made at every render. They are
    // begun again when they are of other shaders than the app's, or have piled up;
    // never those a scene needs by itself, nor anything else in the folder.
    void shadersDoNotPileUp() {
        const QString folder = path("piled");
        const QString shaders = folder + "/q3dshadercache-x/q3dshadercache.qsbc", made = folder + "/qtpipelinecache-x/qqpc_opengl", other = folder + "/builtins-1/brick.png";
        const auto fill = [](const QString &file, int size) {
            QDir().mkpath(QFileInfo(file).path());
            QFile to(file);
            return to.open(QIODevice::WriteOnly) && to.write(QByteArray(size, 'x')) == size;
        };
        QVERIFY(fill(shaders, 100) && fill(made, 100) && fill(other, 5000));
        // Left by a version that kept no note.
        QVERIFY(freshenShaders(folder, "one", 1000));
        QVERIFY(!QFile::exists(shaders) && !QFile::exists(made) && QFile::exists(other));
        QVERIFY(fill(shaders, 900) && fill(made, 5000));
        for (int run = 0; run < 6; ++run)
            QVERIFY(!freshenShaders(folder, "one", 1000));
        QVERIFY(fill(shaders, 1100));
        QVERIFY(freshenShaders(folder, "one", 1000));
        QVERIFY(!QFile::exists(shaders) && !QFile::exists(made));
        // One scene that needs more than that keeps it.
        QVERIFY(fill(shaders, 1500));
        for (int run = 0; run < 20; ++run)
            QVERIFY(!freshenShaders(folder, "one", 1000));
        QVERIFY(QFile::exists(shaders));
        // Other shaders: these are of no use.
        QVERIFY(freshenShaders(folder, "two", 1000));
        QVERIFY(!QFile::exists(shaders) && QFile::exists(other));
    }

    // A box a tenth across casts the shadow one a unit across does, whatever
    // the light: Qt's own lengths would lose it (see shadowfit.h).
    void smallThingsCastShadows() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        // How bright the floor just beside the box is, on its far side from
        // the light, with the box a size across; -1 with no GPU to draw it.
        const auto beside = [&](const char *kind, double size, bool shadows) {
            const auto at = [size](double x, double y, double z) { return QJsonArray{x * size, y * size, z * size}; };
            const auto thing = [](const char *kind, const QJsonArray &position, const QJsonArray &rotation, const QJsonArray &scale,
                                  const QJsonObject &more = {}) {
                QJsonObject object{{"kind", kind}, {"name", kind}, {"position", position}, {"rotation", rotation},
                                   {"scale", scale}, {"color", "#808080"}, {"visible", true}};
                for (auto it = more.begin(); it != more.end(); ++it)
                    object.insert(it.key(), it.value());
                return object;
            };
            QJsonObject light{{"strength", 0.6}, {"shadows", shadows}};
            if (!strcmp(kind, "spot"))
                light.insert("angle", 100);
            const QJsonArray objects{thing("plane", at(0, 0, 0), {0, 0, 0}, at(12, 1, 12)),
                                     thing("cube", at(0, 0.5, 0), {0, 0, 0}, at(1, 1, 1)),
                                     thing(kind, at(-1.5, 2, 0), {-53.13, -90, 0}, {1, 1, 1}, {{"color", "#ffffff"}, {"light", light}}),
                                     thing("camera", at(0.8, 4, 0), {-90, 0, 0}, {1, 1, 1}, {{"camera", QJsonObject{{"fov", 40}}}})};
            write(path("shadow.omablend"),
                  QJsonDocument(QJsonObject{{"format", "omablend"}, {"version", 2}, {"objects", objects}}).toJson());
            const Result result = run({"render", "shadow.omablend", "shadow.png", "--size", "120x120"}, gpu);
            if (result.code != 0)
                qWarning().noquote() << "render came to" << result.code << result.err;
            return result.code == 0 ? QImage(path("shadow.png")).pixelColor(60, 60).lightnessF() : -1.0;
        };
        if (beside("sun", 1, true) < 0)
            SKIP_WITHOUT_GPU("No GPU renderer here, so shadows aren't checked.");
        for (const char *kind : {"spot", "point", "sun"}) {
            for (const double size : {1.0, 0.1}) {
                const double dark = beside(kind, size, true), light = beside(kind, size, false);
                QVERIFY2(dark > 0 && dark < 0.85 * light, qPrintable(QString("%1 at %2: %3 of %4").arg(kind).arg(size).arg(dark).arg(light)));
            }
        }
    }

    // A large thing far off doesn't spoil the shadows near by: one shadow
    // picture for it all is so coarse that a floor would be striped by its own.
    void aFarBackdropLeavesTheFloorEven() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        write(path("far.omablend"), QByteArray(
                  "{'format': 'omablend', 'version': 3, 'objects': [ "
                  "{'kind': 'plane', 'name': 'Floor', 'color': '#8fc46a', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [14, 1, 10]}, "
                  "{'kind': 'cube', 'name': 'Box', 'color': '#808080', 'position': [0, 0.25, 0], 'rotation': [0, 0, 0], 'scale': [0.5, 0.5, 0.5]}, "
                  "{'kind': 'camera', 'name': 'Camera', 'position': [0, 1.2, 4.5], 'rotation': [-10, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'camera': {'fov': 33}}, "
                  "{'kind': 'sun', 'name': 'Sun', 'position': [6, 8, 3], 'rotation': [-48, 62, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'light': {'strength': 0.72}}, "
                  "{'kind': 'plane', 'name': 'Backdrop', 'position': [0, 2, -30], 'color': '#a9d3f2', 'rotation': [90, 0, 0], 'scale': [60, 1, 30]}]}").replace('\'', '"'));
        const Result checked = run({"check", "far.omablend"}, gpu);
        QVERIFY2(checked.code == 0, checked.err.constData());
        if (run({"render", "far.omablend", "far.png", "--size", "640x360"}, gpu).code != 0)
            SKIP_WITHOUT_GPU("No GPU renderer here, so shadows aren't checked.");
        const QImage picture(path("far.png"));
        // Across the floor in front of the box, one step to the next.
        int most = 0;
        for (int y : {270, 310, 350})
            for (int x = 21; x < 620; ++x)
                most = std::max(most, std::abs(picture.pixelColor(x, y).green() - picture.pixelColor(x - 1, y).green()));
        QVERIFY2(most <= 3, qPrintable(QString::number(most)));
        // The box still has its own.
        QVERIFY(picture.pixelColor(265, 228).green() < 0.9 * picture.pixelColor(150, 228).green());
    }

    // A dark background is the very colour it was given, with and without the
    // filmic view, and with glass before it.
    void aDarkBackgroundIsAsChosen() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        for (const QString view : {"standard", "filmic"})
            for (const QString look : {"", ", 'transmission': 1"})
                for (const QString color : {"#101010", "#050a20", "#401004", "#404040", "#a0a0a0"}) {
                    write(path("dark.omablend"), QString("{'format': 'omablend', 'version': 3, 'objects': [ "
                        "{'kind': 'cube', 'name': 'Box', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff'%1}, "
                        "{'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff'}], 'render': {'background': '%2', 'view': '%3'}}").arg(look, color, view).replace('\'', '"').toUtf8());
                    const auto result = run({"render", "dark.omablend", "dark.png", "--size", "64x64"}, gpu);
                    if (result.code != 0 && result.err.contains("GPU"))
                        SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so backgrounds aren't checked: " + result.err.trimmed()));
                    QVERIFY2(result.code == 0, qPrintable(result.err));
                    const QColor got = QImage(path("dark.png")).pixelColor(3, 3), wanted(color);
                    QVERIFY2(std::abs(got.red() - wanted.red()) <= 1 && std::abs(got.green() - wanted.green()) <= 1 && std::abs(got.blue() - wanted.blue()) <= 1,
                             qPrintable(QString("%1 for %2 %3%4").arg(got.name(), color, view, look)));
                }
    }

    // Glass is seen through other glass, as it is beside it, and through two
    // panes as well; and the shadow of what is before it stays where it was.
    void glassIsSeenThroughGlass() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        // A pane clear as air, of 1 by 1, this far before the red one behind it.
        const auto pane = [](double x, double z) {
            return QString("{'kind': 'cube', 'name': 'Pane %1 %2', 'position': [%1, 0, %2], 'rotation': [0, 0, 0], 'scale': [1, 1, 0.02], 'color': '#ffffff', 'roughness': 0, 'transmission': 1, 'ior': 1}, ").arg(x).arg(z);
        };
        const auto drawn = [&](const QString &before, QImage *picture) {
            write(path("glass.omablend"), QString("{'format': 'omablend', 'version': 3, 'objects': [ %1"
                "{'kind': 'cube', 'name': 'Red', 'position': [0, 0, -1], 'rotation': [0, 0, 0], 'scale': [3, 0.5, 0.02], 'color': '#e02020', 'roughness': 0.1, 'transmission': 1, 'ior': 1}, "
                "{'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -3], 'rotation': [0, 0, 0], 'scale': [12, 12, 0.1], 'color': '#ffffff'}, "
                "{'kind': 'sun', 'name': 'Sun', 'position': [0, 4, 0], 'rotation': [0, -20, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'light': {'strength': 1}}, "
                "{'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'camera': {'fov': 40}}]}").arg(before).replace('\'', '"').toUtf8());
            const auto result = run({"render", "glass.omablend", "glass.png", "--size", "480x240"}, gpu);
            *picture = QImage(path("glass.png"));
            return result;
        };
        QImage bare, one, two;
        const auto first = drawn("", &bare);
        if (first.code != 0 && first.err.contains("GPU"))
            SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so glass isn't checked: " + first.err.trimmed()));
        QVERIFY2(first.code == 0, qPrintable(first.err));
        QVERIFY(drawn(pane(0, 1), &one).code == 0 && drawn(pane(0, 1) + pane(0, 2), &two).code == 0);
        const auto redness = [](const QColor &c) { return c.red() - (c.green() + c.blue()) / 2; };
        const QPoint middle(240, 120), beside(330, 120);
        const int red = redness(bare.pixelColor(middle));
        QVERIFY2(red > 60, qPrintable(bare.pixelColor(middle).name()));
        QVERIFY2(redness(one.pixelColor(middle)) > 0.75 * red, qPrintable(one.pixelColor(middle).name()));
        QVERIFY2(redness(two.pixelColor(middle)) > 0.6 * red, qPrintable(two.pixelColor(middle).name()));
        // Where nothing is before it, it is what it was without.
        for (const QImage &picture : {one, two}) {
            const QColor was = bare.pixelColor(beside), is = picture.pixelColor(beside);
            QVERIFY2(std::abs(was.red() - is.red()) <= 3 && std::abs(was.green() - is.green()) <= 3 && std::abs(was.blue() - is.blue()) <= 3,
                     qPrintable(was.name() + " " + is.name()));
        }
    }

    // A wall seen through a clear pane is as light as beside it: what Quick 3D has
    // glass show is lit by as much of the surroundings' light as all the rest.
    // And a leaf with soft edges is there behind it, with nothing round it.
    void behindGlassItIsAsLightAsBeside() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        QImage leaf(64, 64, QImage::Format_ARGB32);
        leaf.fill(Qt::transparent);
        for (int y = 24; y < 40; ++y)
            for (int x = 24; x < 40; ++x)
                leaf.setPixelColor(x, y, QColor(20, 200, 20));
        QVERIFY(leaf.save(path("leaf.png")));
        write(path("beside.omablend"), QString("{'format': 'omablend', 'version': 3, 'objects': [ "
            "{'kind': 'cube', 'name': 'Pane', 'position': [0, 0, 1], 'rotation': [0, 0, 0], 'scale': [2, 2, 0.02], 'color': '#ffffff', 'roughness': 0, 'transmission': 1, 'ior': 1}, "
            "{'kind': 'plane', 'name': 'Leaf', 'position': [0, 0, -1], 'rotation': [90, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'texture': {'image': 'leaf.png', 'alpha': 'soft'}}, "
            "{'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -3], 'rotation': [0, 0, 0], 'scale': [12, 12, 0.1], 'color': '#8090a0'}, "
            "{'kind': 'sun', 'name': 'Sun', 'position': [0, 4, 0], 'rotation': [0, -20, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'light': {'strength': 0.1}}, "
            "{'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'camera': {'fov': 40}}]}").replace('\'', '"').toUtf8());
        const auto result = run({"render", "beside.omablend", "beside.png", "--size", "480x240"}, gpu);
        if (result.code != 0 && result.err.contains("GPU"))
            SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so glass isn't checked: " + result.err.trimmed()));
        QVERIFY2(result.code == 0, qPrintable(result.err));
        const QImage picture(path("beside.png"));
        const QColor beside = picture.pixelColor(370, 120), through = picture.pixelColor(200, 70), round = picture.pixelColor(227, 108), leafy = picture.pixelColor(240, 120);
        const auto apart = [](const QColor &a, const QColor &b) { return std::max({std::abs(a.red() - b.red()), std::abs(a.green() - b.green()), std::abs(a.blue() - b.blue())}); };
        QVERIFY2(apart(beside, through) <= 8, qPrintable(beside.name() + " beside, through the pane " + through.name()));
        QVERIFY2(apart(through, round) <= 4, qPrintable(through.name() + " through the pane, round the leaf " + round.name()));
        QVERIFY2(leafy.green() > leafy.red() + 40, qPrintable(leafy.name()));
    }

    // Copies vary as their object does where that is hidden, as it mostly is.
    void copiesOfWhatIsHiddenVary() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        for (const char *visible : {"true", "false"}) {
            write(path("given.json"), QString("[{'op': 'add', 'kind': 'sphere', 'name': 'Bead', 'position': [0, 0, 40], 'scale': [1, 1, 1], 'color': '#e02020', 'visible': %1, 'vary': [{'where': 'z > -9', 'color': '#20e020'}]},"
                "{'op': 'add', 'kind': 'cube', 'name': 'At', 'position': [0, 0, 0], 'scale': 0.1}, {'op': 'particles', 'object': 'At', 'emitFrom': 'point', 'showEmitter': false, 'copies': 'Bead', 'count': 1, 'gravity': 0, 'speed': 0, 'size': 1, 'sizeSpread': 0, 'life': 9},"
                "{'op': 'add', 'kind': 'sun', 'position': [0, 4, 0], 'rotation': [0, -30, 0], 'strength': 1}, {'op': 'add', 'kind': 'camera', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'fov': 40}]").arg(visible).replace('\'', '"').toUtf8());
            QFile::remove(path("given.omablend"));
            const auto made = run({"edit", "given.omablend", "--new", "--ops", "given.json"});
            QVERIFY2(made.code == 0, qPrintable(made.err));
            const auto result = run({"render", "given.omablend", "given.png", "--size", "320x200", "--frame", "10"}, gpu);
            if (result.code && result.err.contains("GPU"))
                SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so copies aren't checked: " + result.err.trimmed()));
            QVERIFY2(result.code == 0, qPrintable(result.err));
            const QColor middle = QImage(path("given.png")).pixelColor(160, 100);
            QVERIFY2(middle.green() > middle.red() + 50, qPrintable(QString("%1, visible %2").arg(middle.name(), visible)));
        }
    }

    // Copies of something of glass, or with soft edges, that are given off as
    // particles are there behind a pane as they are without it, and glass is there
    // behind them; and clear ones cast no shadow there either.
    void copiesGivenOffAreSeenThroughGlass() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        QImage leaf(64, 64, QImage::Format_ARGB32);
        leaf.fill(QColor(20, 200, 20, 200));
        QVERIFY(leaf.save(path("leaf.png")));
        // Round, as it is turned any way.
        const QString red = "{'op': 'add', 'kind': 'sphere', 'name': 'Bead', 'position': [0, 0, 40], 'scale': [1, 1, 1], 'color': '#e02020', 'roughness': 0.1, 'transmission': 1, 'visible': false},",
                      air = QString(red).replace("#e02020", "#ffffff"),
                      soft = "{'op': 'add', 'kind': 'sphere', 'name': 'Bead', 'position': [0, 0, 40], 'scale': [1, 1, 1], 'color': '#ffffff', 'texture': {'image': 'leaf.png', 'alpha': 'soft'}, 'visible': false},",
                      given = "{'op': 'add', 'kind': 'cube', 'name': 'At', 'position': [0, 0, %1], 'scale': 0.1}, {'op': 'particles', 'object': 'At', 'emitFrom': 'point', 'showEmitter': false, 'copies': 'Bead', 'count': 1, 'gravity': 0, 'speed': 0, 'size': 1, 'sizeSpread': 0, 'life': 9},",
                      pane = "{'op': 'add', 'kind': 'cube', 'name': 'Pane', 'position': [0, 0, %1], 'scale': [3, 3, 0.02], 'color': '%2', 'roughness': 0, 'transmission': 1},";
        QString problem;
        QImage picture;
        const auto middle = [&](const QString &things) {
            write(path("given.json"), QString("[" + things + "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -3], 'scale': [14, 14, 0.1], 'color': '#ffffff'},"
                "{'op': 'add', 'kind': 'sun', 'position': [0, 4, 0], 'rotation': [0, -30, 0], 'strength': 1}, {'op': 'add', 'kind': 'camera', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'fov': 40}]").replace('\'', '"').toUtf8());
            QFile::remove(path("given.omablend"));
            const auto made = run({"edit", "given.omablend", "--new", "--ops", "given.json"});
            const auto result = run({"render", "given.omablend", "given.png", "--size", "320x200", "--frame", "10"}, gpu);
            problem = made.code ? made.err : result.code ? result.err : QString();
            picture = problem.isEmpty() ? QImage(path("given.png")) : QImage();
            return picture.isNull() ? QColor() : picture.pixelColor(160, 100);
        };
        // How much darker the wall is where the sun has the shadow of what is at
        // -1 fall than as far to the other side.
        const auto shadow = [&] { return picture.pixelColor(123, 100).green() - picture.pixelColor(197, 100).green(); };
        const QColor bare = middle(red + given.arg(-1));
        if (problem.contains("GPU"))
            SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so glass isn't checked: " + problem.trimmed()));
        QVERIFY2(problem.isEmpty(), qPrintable(problem));
        const auto more = [](int a, int b) { return a - b; };
        QVERIFY2(more(bare.red(), bare.green()) > 60, qPrintable(bare.name()));
        const int shade = shadow();
        QVERIFY2(shade > 20, qPrintable(QString::number(shade)));
        const QColor behind = middle(red + given.arg(-1) + pane.arg(1).arg("#ffffff"));
        QVERIFY2(more(behind.red(), behind.green()) > 0.75 * more(bare.red(), bare.green()), qPrintable(problem + behind.name() + ", without the pane " + bare.name()));
        QVERIFY2(shadow() > shade / 2, qPrintable(QString("%1 of %2").arg(shadow()).arg(shade)));
        middle(air + given.arg(-1) + pane.arg(1).arg("#ffffff"));
        QVERIFY2(problem.isEmpty() && std::abs(shadow()) < 8, qPrintable(problem + QString::number(shadow())));
        const QColor leafy = middle(soft + given.arg(-1) + pane.arg(1).arg("#ffffff"));
        QVERIFY2(more(leafy.green(), leafy.red()) > 60, qPrintable(problem + leafy.name()));
        const QColor through = middle(air + given.arg(1) + pane.arg(-1).arg("#e02020"));
        QVERIFY2(more(through.red(), through.green()) > 60, qPrintable(problem + through.name()));
    }

    // What is behind what goes by the frame, in a row of them as in one alone.
    void glassComesBehindGlassAsItMoves() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        write(path("moves.json"), QByteArray("[{'op': 'add', 'kind': 'cube', 'name': 'Clear', 'position': [0, 0, 1], 'scale': [2, 2, 0.02], 'color': '#ffffff', 'roughness': 0, 'transmission': 1},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Red', 'position': [6, 0, -1], 'scale': [1.4, 0.5, 0.02], 'color': '#e02020', 'roughness': 0.1, 'transmission': 1},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -3], 'scale': [14, 14, 0.1], 'color': '#ffffff'}, {'op': 'add', 'kind': 'sun', 'position': [0, 4, 0], 'rotation': [0, -20, 0], 'strength': 1},"
            "{'op': 'add', 'kind': 'camera', 'name': 'Cam', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'fov': 40},"
            "{'op': 'key', 'object': 'Red', 'channel': 'position', 'ease': 'constant', 'keys': [{'frame': 1, 'value': [6, 0, -1]}, {'frame': 3, 'value': [0, 0, -1]}]}, {'op': 'scene', 'first': 1, 'last': 4, 'fps': 24}]").replace('\'', '"'));
        const auto made = run({"edit", "moves.omablend", "--new", "--ops", "moves.json"});
        QVERIFY2(made.code == 0, qPrintable(made.err));
        for (const bool blurred : {false, true}) {
            if (blurred) {
                write(path("blur.json"), "[{\"op\": \"scene\", \"shutter\": 0.5}]");
                QVERIFY(run({"edit", "moves.omablend", "--ops", "blur.json"}).code == 0);
            }
            const auto result = run({"render", "moves.omablend", "moves.png", "--size", "320x200", "--frames", "1-4"}, gpu);
            if (result.code != 0 && result.err.contains("GPU"))
                SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so glass isn't checked: " + result.err.trimmed()));
            QVERIFY2(result.code == 0, qPrintable(result.err));
            const QColor before = QImage(path("moves-0001.png")).pixelColor(160, 100), behind = QImage(path("moves-0004.png")).pixelColor(160, 100);
            QVERIFY2(std::abs(before.red() - before.green()) < 20, qPrintable(before.name()));
            QVERIFY2(behind.red() > behind.green() + 60, qPrintable(behind.name()));
        }
    }

    // Smoke is blended over the rest, which isn't in the picture that glass bends.
    void smokeIsSeenThroughGlass() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        QImage pictures[2];
        for (const bool smoke : {false, true}) {
            write(path("smoke.omablend"), QString("{'format': 'omablend', 'version': 3, 'objects': [ "
                "{'kind': 'cube', 'name': 'Pane', 'position': [0, 0, 2], 'rotation': [0, 0, 0], 'scale': [3, 3, 0.02], 'color': '#ffffff', 'roughness': 0, 'transmission': 1, 'ior': 1}, "
                "{'kind': 'cube', 'name': 'Source', 'position': [0, -0.5, -1], 'rotation': [0, 0, 0], 'scale': [0.2, 0.1, 0.2], 'color': '#e0e0e0'%1}, "
                "{'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -4], 'rotation': [0, 0, 0], 'scale': [14, 14, 0.1], 'color': '#203040'}, "
                "{'kind': 'sun', 'name': 'Sun', 'position': [0, 4, 0], 'rotation': [0, -20, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'light': {'strength': 1}}, "
                "{'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 7], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'camera': {'fov': 40}}]}")
                .arg(smoke ? ", 'particles': [{'name': 'Smoke', 'look': 'puff', 'rate': 60, 'life': 2, 'speed': 0.4, 'size': 0.5, 'gravity': -0.05}]" : "").replace('\'', '"').toUtf8());
            const auto result = run({"render", "smoke.omablend", "smoke.png", "--size", "480x240", "--frame", "48"}, gpu);
            if (result.code != 0 && result.err.contains("GPU"))
                SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so smoke isn't checked: " + result.err.trimmed()));
            QVERIFY2(result.code == 0, qPrintable(result.err));
            pictures[smoke] = QImage(path("smoke.png"));
        }
        int lighter = 0;
        for (int y = 0; y < 240; ++y)
            for (int x = 0; x < 480; ++x)
                lighter += qGray(pictures[1].pixel(x, y)) > qGray(pictures[0].pixel(x, y)) + 15;
        QVERIFY2(lighter > 400, qPrintable(QString("%1 pixels lighter for the smoke").arg(lighter)));
    }

    // Clear glass takes next to no light from what is behind it, and dark glass does.
    void clearGlassCastsNoShadow() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        QImage dark(8, 8, QImage::Format_RGB32);
        dark.fill(QColor(32, 64, 160));
        QVERIFY(dark.save(path("dark.png")));
        // The sun stands straight above, and the eye looks at the floor beside them.
        write(path("shades.omablend"), QString("{'format': 'omablend', 'version': 3, 'objects': [ "
            "{'kind': 'cube', 'name': 'Clear', 'position': [-1, 2, 0], 'rotation': [0, 0, 0], 'scale': [1, 0.05, 1], 'color': '#ffffff', 'transmission': 1}, "
            "{'kind': 'cube', 'name': 'Blue', 'position': [1, 2, 0], 'rotation': [0, 0, 0], 'scale': [1, 0.05, 1], 'color': '#2040a0', 'transmission': 1}, "
            "{'kind': 'cube', 'name': 'Pictured', 'position': [0, 2, -2], 'rotation': [0, 0, 0], 'scale': [1, 0.05, 1], 'color': '#ffffff', 'transmission': 1, 'texture': {'image': 'dark.png'}}, "
            "{'kind': 'cube', 'name': 'Floor', 'position': [0, -0.05, 0], 'rotation': [0, 0, 0], 'scale': [12, 0.1, 12], 'color': '#c0c0c0'}, "
            "{'kind': 'sun', 'name': 'Sun', 'position': [0, 4, 0], 'rotation': [-90, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'light': {'strength': 1}}, "
            "{'kind': 'camera', 'name': 'Camera', 'position': [0, 1, 5], 'rotation': [-11, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'camera': {'fov': 40}}]}").replace('\'', '"').toUtf8());
        const auto result = run({"render", "shades.omablend", "shades.png", "--size", "480x240"}, gpu);
        if (result.code != 0 && result.err.contains("GPU"))
            SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so shadows aren't checked: " + result.err.trimmed()));
        QVERIFY2(result.code == 0, qPrintable(result.err));
        const QImage picture(path("shades.png"));
        // A unit is some 66 pixels there, and the floor's middle a little below the picture's.
        const int open = picture.pixelColor(240, 122).green(), clear = picture.pixelColor(174, 122).green(), blue = picture.pixelColor(306, 122).green();
        QVERIFY2(std::abs(open - clear) <= 6 && open - blue >= 25, qPrintable(QString("open %1, under clear glass %2, under blue %3").arg(open).arg(clear).arg(blue)));
        // So does white glass with a dark picture on it, which stands farther back.
        const int there = picture.pixelColor(290, 103).green(), pictured = picture.pixelColor(240, 103).green();
        QVERIFY2(there - pictured >= 25, qPrintable(QString("open %1, under the pictured glass %2").arg(there).arg(pictured)));
    }

    // A wall that the sun falls on aslant isn't partly in its own shadow: it is
    // as light as with no shadows at all, and even.
    void aWallAslantToTheSunIsInNoShadow() {
        QHash<QString, QString> gpu{{"QT_QUICK_BACKEND", "rhi"}};
        if (qEnvironmentVariableIsSet("DISPLAY"))
            gpu.insert("DISPLAY", qEnvironmentVariable("DISPLAY"));
        double light[2] = {0, 0};
        int spread[2] = {0, 0};
        for (const int shadows : {0, 1}) {
            write(path("aslant.omablend"), QString("{'format': 'omablend', 'version': 3, 'objects': [ "
                        "{'kind': 'cube', 'name': 'Wall', 'position': [0, 1, 0], 'rotation': [0, 0, 0], 'scale': [4, 2, 0.2], 'color': '#8899bb'}, "
                        "{'kind': 'camera', 'name': 'Camera', 'position': [0, 1, 3], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'camera': {'fov': 30}}, "
                        "{'kind': 'sun', 'name': 'Sun', 'position': [0, 4, 0], 'rotation': [-52, 20, 0], 'scale': [1, 1, 1], 'color': '#ffffff', 'light': {'strength': 1, 'shadows': %1}}]}").arg(shadows ? "true" : "false").replace('\'', '"').toUtf8());
            const auto result = run({"render", "aslant.omablend", "aslant.png", "--size", "320x180"}, gpu);
            if (result.code != 0 && result.err.contains("GPU"))
                SKIP_WITHOUT_GPU(qPrintable("No GPU renderer here, so shadows aren't checked: " + result.err.trimmed()));
            QVERIFY2(result.code == 0, qPrintable(result.err));
            const QImage picture(path("aslant.png"));
            int least = 255, most = 0;
            for (int y = 40; y < 140; ++y)
                for (int x = 60; x < 260; ++x) {
                    const int green = picture.pixelColor(x, y).green();
                    light[shadows] += green / 20000.0, least = std::min(least, green), most = std::max(most, green);
                }
            spread[shadows] = most - least;
        }
        QVERIFY2(std::abs(light[1] - light[0]) < 1 && spread[1] <= spread[0] + 2,
                 qPrintable(QString("%1 and %2 wide, without shadows %3 and %4").arg(light[1]).arg(spread[1]).arg(light[0]).arg(spread[0])));
    }

    void anAnimationIsNeverRenderedOverTheScene() {
        // Not as a video named as the scene, nor as a sequence one of whose
        // frames is: refused before anything is drawn, so with no GPU.
        const QHash<QString, QString> software{{"QT_QUICK_BACKEND", "software"}};
        QVERIFY(write(path("odd.mp4"), animatedScene()));
        const Result video = run({"render", "odd.mp4", "odd.mp4"}, software);
        QCOMPARE(video.code, 1);
        QVERIFY2(video.err.contains("other than the scene odd.mp4"), video.err.constData());
        QCOMPARE(read(path("odd.mp4")), animatedScene());
        QVERIFY(write(path("take-0002.png"), animatedScene()));
        const Result frames = run({"render", "take-0002.png", "take.png", "--frames"}, software);
        QCOMPARE(frames.code, 1);
        QVERIFY2(frames.err.contains("other than the scene take-0002.png"), frames.err.constData());
        QCOMPARE(read(path("take-0002.png")), animatedScene());
        QVERIFY(!QFile::exists(path("take-0001.png")));

        // The frame's own name can differ from the scene's through a link.
        QVERIFY(write(path("original.omablend"), animatedScene()));
        QVERIFY(QFile::link(path("original.omablend"), path("linked-0002.png")));
        const Result linked = run({"render", "original.omablend", "linked.png", "--frames"}, software);
        QCOMPARE(linked.code, 1);
        QVERIFY2(linked.err.contains("other than the scene original.omablend"), linked.err.constData());
        QCOMPARE(read(path("original.omablend")), animatedScene());
        QVERIFY(!QFile::exists(path("linked-0001.png")));
    }

    // Every early failure, with --json, is {"ok":false,"error":...} on stdout.
    // stderr and the exit code stay as they were. A wrong extension used to
    // print nothing at all.
    void jsonErrors_data() {
        QTest::addColumn<QStringList>("args");
        QTest::addColumn<QString>("needle");
        const QString scene = "scene.omablend";
        QTest::newRow("render wrong extension") << QStringList{"render", scene, "still.jpg", "--json"} << "png";
        QTest::newRow("render bad option") << QStringList{"render", "--bogus", "--json"} << "bogus";
        QTest::newRow("render missing file") << QStringList{"render", "missing.omablend", "out.png", "--json"} << "missing.omablend";
        QTest::newRow("render bad size") << QStringList{"render", scene, "out.png", "--size", "huge", "--json"} << "size";
        QTest::newRow("render bad frame") << QStringList{"render", scene, "out.png", "--frame", "soon", "--json"} << "frame";
        QTest::newRow("render no scene") << QStringList{"render", "--json"} << "Name";
        QTest::newRow("export wrong extension") << QStringList{"export", scene, "out.png", "--json"} << "obj";
        QTest::newRow("export bad option") << QStringList{"export", "--bogus", "--json"} << "bogus";
        QTest::newRow("export missing file") << QStringList{"export", "missing.omablend", "out.obj", "--json"} << "missing.omablend";
        QTest::newRow("export bad scale") << QStringList{"export", scene, "out.stl", "--scale", "no", "--json"} << "scale";
        QTest::newRow("export no scene") << QStringList{"export", "--json"} << "Name";
        QTest::newRow("import wrong extension") << QStringList{"import", "boxes.obj", "out.txt", "--json"} << "omablend";
        QTest::newRow("import no file") << QStringList{"import", "--json"} << "import";
        QTest::newRow("import missing file") << QStringList{"import", "missing.glb", "out.omablend", "--json"} << "missing.glb";
        QTest::newRow("check missing file") << QStringList{"check", "missing.omablend", "--json"} << "missing.omablend";
        QTest::newRow("check no scene") << QStringList{"check", "--json"} << "Name";
        QTest::newRow("check bad option") << QStringList{"check", "--bogus", "--json"} << "bogus";
        QTest::newRow("describe missing file") << QStringList{"describe", "missing.omablend", "--json"} << "missing.omablend";
        QTest::newRow("describe bad frame") << QStringList{"describe", scene, "--frame", "soon", "--json"} << "frame";
        QTest::newRow("describe no scene") << QStringList{"describe", "--json"} << "Name";
        QTest::newRow("describe bad option") << QStringList{"describe", "--bogus", "--json"} << "bogus";
        QTest::newRow("edit missing file") << QStringList{"edit", "missing.omablend", "--json"} << "missing.omablend";
        QTest::newRow("edit bad option") << QStringList{"edit", scene, "--bogus", "--json"} << "bogus";
        QTest::newRow("edit no scene") << QStringList{"edit", "--json"} << "Name";
        QTest::newRow("look wrong extension") << QStringList{"look", scene, "out.jpg", "--json"} << "png";
        QTest::newRow("look no scene") << QStringList{"look", "--json"} << "Name";
        QTest::newRow("look bad option") << QStringList{"look", "--bogus", "--json"} << "bogus";
        QTest::newRow("bake no scene") << QStringList{"bake", "--json"} << "Name";
        QTest::newRow("bake bad option") << QStringList{"bake", "--bogus", "--json"} << "bogus";
        QTest::newRow("match no scene") << QStringList{"match", "--json"} << "Name";
        QTest::newRow("match bad option") << QStringList{"match", "--bogus", "--json"} << "bogus";
        QTest::newRow("diff no scene") << QStringList{"diff", "--json"} << "Name";
        QTest::newRow("diff missing file") << QStringList{"diff", "missing.omablend", "other.omablend", "--json"} << "missing.omablend";
        QTest::newRow("diff bad option") << QStringList{"diff", "--bogus", "--json"} << "bogus";
        QTest::newRow("pixel no args") << QStringList{"pixel", "--json"} << "pixel";
        QTest::newRow("pixel bad option") << QStringList{"pixel", "--bogus", "--json"} << "bogus";
        QTest::newRow("recipe missing file") << QStringList{"recipe", "missing.json", "--json"} << "missing.json";
        QTest::newRow("recipe bad option") << QStringList{"recipe", "--bogus", "--json"} << "bogus";
        QTest::newRow("session no scene for select") << QStringList{"session", "--select", "Cube", "--json"} << "Name";
        QTest::newRow("session bad option") << QStringList{"session", "--bogus", "--json"} << "bogus";
        QTest::newRow("variant unknown") << QStringList{"variant", "nosuch", scene, "--json"} << "nosuch";
        QTest::newRow("variant bad option") << QStringList{"variant", "list", scene, "--bogus", "--json"} << "bogus";
        QTest::newRow("guide bad option") << QStringList{"guide", "--bogus", "--json"} << "bogus";
        QTest::newRow("skill bad option") << QStringList{"skill", "--bogus", "--json"} << "bogus";
        QTest::newRow("top-level bad option") << QStringList{"--frobnicate", "--json"} << "frobnicate";
        // At the top level --json is not an option, so this is reported as that,
        // the same words stderr had before, not as a missing command.
        QTest::newRow("unknown command") << QStringList{"nosuch", "--json"} << "Unknown option";
    }
    void jsonErrors() {
        QFETCH(QStringList, args);
        QFETCH(QString, needle);
        QVERIFY(write(path("scene.omablend"), scene));
        const Result result = run(args);
        QCOMPARE(result.code, 1);
        QVERIFY2(!result.err.isEmpty(), "stderr was empty");
        const QJsonObject json = result.json();
        QVERIFY2(!json.isEmpty(), qPrintable("stdout was not JSON: " + result.out));
        QCOMPARE(json.value("ok").toBool(true), false);
        const QString error = json.value("error").toString();
        QVERIFY2(!error.isEmpty(), qPrintable(result.out));
        QVERIFY2(error.contains(needle), qPrintable(error));
        QVERIFY2(result.err.contains(error.toUtf8()), qPrintable(result.err + "\n---\n" + error));
    }
};

QTEST_GUILESS_MAIN(CliTests)
#include "cli_tests.moc"
