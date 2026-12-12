#include "cli.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <cstdio>

#include "backend.h"
#include "objexport.h"
#include "scenefile.h"

// The command line speaks English, as the tools agents drive do: what it
// prints is read by scripts, not shown in the window.

namespace {
QString objectCount(int count) { return QString(count == 1 ? "%1 object" : "%1 objects").arg(count); }

const QStringList commands{"check", "export", "skill", "help"};

void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }
int fail(const QString &message) {
    print(stderr, message);
    return 1;
}

QString usage() {
    return "Usage: omablend [open] [scene.omablend]\n"
           "       omablend <command> [options]\n\n"
           "Window:\n"
           "  [open] [scene]               Open the window, on the scene if one is named\n\n"
           "Commands that need no display (omablend help <command> for options):\n"
           "  check <scene>                Check a scene and list its objects\n"
           "  export <scene> <out.obj>     Export Wavefront OBJ, with its .mtl beside it\n"
           "  skill [install]              Print the skill for coding agents, or install it\n\n"
           "Options:\n"
           "  -h, --help                   Show this help\n"
           "  -v, --version                Show the version";
}

QJsonArray toJson(const QVector3D &vector) { return {vector.x(), vector.y(), vector.z()}; }

QString toText(const QVector3D &vector) {
    return QString("%1 %2 %3").arg(vector.x()).arg(vector.y()).arg(vector.z());
}

struct Command {
    QCommandLineParser parser;
    Command(const QString &name, const QString &description) {
        parser.setApplicationDescription(description);
        parser.addHelpOption();
        parser.addPositionalArgument(name, description, name);
    }
    void scene() { parser.addPositionalArgument("scene", "An .omablend scene", "<scene>"); }
    void json() { parser.addOption({"json", "Print the result as JSON"}); }
    QString argument(int index) const { return parser.positionalArguments().value(index); }
    // Opens the scene named first, saying why it can't on stderr, and as
    // JSON on stdout too when that was asked for.
    bool load(Backend &backend) const {
        const QString path = argument(1);
        if (path.isEmpty()) {
            print(stderr, "Name an .omablend scene.");
            return false;
        }
        if (backend.open(path))
            return true;
        if (parser.isSet("json"))
            print({{"ok", false}, {"file", QFileInfo(path).absoluteFilePath()}, {"error", backend.error()}});
        print(stderr, backend.error());
        return false;
    }
};

int check(const QStringList &arguments) {
    Command command("check", "Check a scene: report what is wrong with it, or list its objects.");
    command.scene();
    command.json();
    command.parser.process(arguments);
    Backend backend;
    if (!command.load(backend))
        return 1;
    if (command.parser.isSet("json")) {
        QJsonArray objects;
        for (const SceneObject &object : backend.objects()) {
            objects << QJsonObject{{"name", object.name},
                                   {"kind", object.kind},
                                   {"position", toJson(object.position)},
                                   {"rotation", toJson(object.rotation)},
                                   {"scale", toJson(object.scale)},
                                   {"color", object.color.name(object.color.alpha() == 255 ? QColor::HexRgb
                                                                                           : QColor::HexArgb)},
                                   {"vertices", int(object.mesh.vertices.size())},
                                   {"faces", int(object.mesh.faces.size())}};
        }
        print({{"ok", true}, {"file", backend.filePath()}, {"version", sceneVersion}, {"objects", objects}});
        return 0;
    }
    print(stdout, command.argument(1) + ": " + objectCount(backend.count()));
    for (const SceneObject &object : backend.objects()) {
        print(stdout, QString("  %1 (%2)  position %3  rotation %4  scale %5  %6  %7 vertices, %8 faces")
                          .arg(object.name, object.kind, toText(object.position), toText(object.rotation),
                               toText(object.scale), object.color.name())
                          .arg(object.mesh.vertices.size())
                          .arg(object.mesh.faces.size()));
    }
    return 0;
}

int exportScene(const QStringList &arguments) {
    Command command("export", "Export a scene as Wavefront OBJ, with its materials in an .mtl file beside it.");
    command.scene();
    command.parser.addPositionalArgument("output", "File ending in .obj", "<out.obj>");
    command.json();
    command.parser.process(arguments);
    const QString output = command.argument(2);
    if (QFileInfo(output).suffix().compare("obj", Qt::CaseInsensitive) != 0)
        return fail("Name an output file ending in .obj.");
    Backend backend;
    if (!command.load(backend))
        return 1;
    QDir().mkpath(QFileInfo(output).absolutePath());
    if (!backend.exportObj(output)) {
        if (command.parser.isSet("json"))
            print({{"ok", false}, {"file", backend.filePath()}, {"error", backend.error()}});
        return fail(backend.error());
    }
    const ObjCounts counts = countObj(backend.objects());
    if (command.parser.isSet("json")) {
        print({{"ok", true},
               {"obj", QFileInfo(output).absoluteFilePath()},
               {"mtl", QFileInfo(mtlPathFor(output)).absoluteFilePath()},
               {"objects", backend.count()},
               {"vertices", counts.vertices},
               {"faces", counts.faces},
               {"triangles", counts.triangles}});
    } else {
        print(stdout, QString("Exported %1 to %2 and %3").arg(objectCount(backend.count()), output, mtlPathFor(output)));
    }
    return 0;
}

// As Hype does: one shared copy, linked into Claude Code, found directly by Codex.
int skill(const QStringList &arguments) {
    Command command("skill", "Print the agent skill, or install it for your coding agents with: skill install.");
    command.parser.addPositionalArgument("install", "Copy to ~/.agents/skills/omablend and link into ~/.claude/skills",
                                         "[install]");
    command.parser.process(arguments);
    QFile bundled(":/skill.md");
    if (!bundled.open(QIODevice::ReadOnly))
        return fail("This build of omablend has no skill bundled.");
    const QByteArray text = bundled.readAll();
    if (command.argument(1).isEmpty()) {
        fputs(text.constData(), stdout);
        return 0;
    }
    if (command.argument(1) != "install")
        return fail("Use omablend skill to print the skill, or omablend skill install.");
    const QDir home = QDir::home();
    const QString directory = home.filePath(".agents/skills/omablend");
    QSaveFile file(directory + "/SKILL.md");
    file.setDirectWriteFallback(false);
    if (!QDir().mkpath(directory) || !file.open(QIODevice::WriteOnly) || file.write(text) < 0 || !file.commit())
        return fail("Could not write " + file.fileName());
    print(stdout, "Installed " + file.fileName());
    if (!home.exists(".claude"))
        return 0;
    const QString link = home.filePath(".claude/skills/omablend");
    const QFileInfo existing(link);
    if (existing.isSymLink())
        QFile::remove(link);
    else if (existing.exists())
        return fail(link + " exists and is not a link; leaving it alone.");
    if (!home.mkpath(".claude/skills") || !QFile::link("../../.agents/skills/omablend", link))
        return fail("Could not link " + link);
    print(stdout, "Linked " + link);
    return 0;
}

int help(const QStringList &arguments) {
    const QString topic = arguments.value(2);
    if (commands.contains(topic) && topic != "help")
        return runCli({arguments[0], topic, "--help"});
    print(stdout, usage());
    return 0;
}
} // namespace

bool wantsWindow(const QStringList &arguments) {
    if (!arguments.isEmpty() && commands.contains(arguments.first()))
        return false;
    QStringList rest = arguments;
    if (!rest.isEmpty() && rest.first() == "open")
        rest.removeFirst();
    return rest.size() <= 1 && (rest.isEmpty() || !rest.first().startsWith('-'));
}

QString sceneArgument(const QStringList &arguments) {
    QStringList rest = arguments;
    if (!rest.isEmpty() && rest.first() == "open")
        rest.removeFirst();
    return rest.value(0);
}

int runCli(const QStringList &arguments) {
    const QString command = arguments.value(1);
    if (command == "check")
        return check(arguments);
    if (command == "export")
        return exportScene(arguments);
    if (command == "skill")
        return skill(arguments);
    if (command == "help")
        return help(arguments);
    const QStringList rest = arguments.mid(1);
    if (rest.contains("--version") || rest.contains("-v")) {
        print(stdout, "omablend " + QCoreApplication::applicationVersion());
        return 0;
    }
    if (rest.contains("--help") || rest.contains("-h")) {
        print(stdout, usage());
        return 0;
    }
    for (const QString &argument : rest) {
        if (argument.startsWith('-'))
            return fail("Unknown option " + argument + ".\n\n" + usage());
    }
    return fail("Open one scene at a time.\n\n" + usage());
}
