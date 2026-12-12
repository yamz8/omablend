// The command line as an agent drives it: the built binary, no display, only
// files, exit codes, and JSON. Never runs a command that opens the window.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>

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

    Result run(const QStringList &arguments) {
        QProcess process;
        // No display, on a desktop that asks Qt for Wayland: the commands
        // must choose offscreen themselves.
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.remove("DISPLAY");
        environment.remove("WAYLAND_DISPLAY");
        environment.insert("QT_QPA_PLATFORM", "wayland");
        environment.insert("HOME", path("home"));
        environment.insert("XDG_CONFIG_HOME", path("home/.config"));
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
            QVERIFY(result.out.contains("export <scene> <out.obj>"));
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
        QCOMPARE(json.value("version").toInt(), 2);
        const QJsonArray objects = json.value("objects").toArray();
        QCOMPARE(objects.size(), 2);
        QCOMPARE(objects[1].toObject().value("kind").toString(), QString("sphere"));
        QCOMPARE(objects[1].toObject().value("scale").toArray(), QJsonArray({1, 2, 1}));
        QCOMPARE(objects[0].toObject().value("color").toString(), QString("#ff0000"));
        QCOMPARE(objects[0].toObject().value("vertices").toInt(), 8);
        QCOMPARE(objects[0].toObject().value("faces").toInt(), 6);

        const Result text = run({"check", "scene.omablend"});
        QCOMPARE(text.code, 0);
        QVERIFY(text.out.contains("2 objects"));
        QVERIFY(text.out.contains("Ball (sphere)"));
        QVERIFY(text.out.contains("8 vertices, 6 faces"));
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
};

QTEST_GUILESS_MAIN(CliTests)
#include "cli_tests.moc"
