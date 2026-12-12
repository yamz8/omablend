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
#include "gltfexport.h"
#include "objexport.h"
#include "objimport.h"
#include "scenefile.h"
#include "stlexport.h"

// The command line speaks English, as the tools agents drive do: what it
// prints is read by scripts, not shown in the window.

namespace {
QString objectCount(int count) { return QString(count == 1 ? "%1 object" : "%1 objects").arg(count); }

const QStringList commands{"check", "export", "import", "skill", "help"};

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
           "  export <scene> <out>         Export as .obj (with its .mtl beside it), .glb or .stl\n"
           "  import <in.obj> <out.omablend>  Turn a Wavefront OBJ into a scene\n"
           "  skill [install]              Print the skill for coding agents, or install it\n\n"
           "Options:\n"
           "  -h, --help                   Show this help\n"
           "  -v, --version                Show the version";
}

QJsonArray toJson(const QVector3D &vector) { return {vector.x(), vector.y(), vector.z()}; }

// A material value as the short number it was set to: 0.6, not the
// 0.6000000238 a float widens to.
double toJson(float value) { return QString::number(value).toDouble(); }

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
                                   {"faces", int(object.mesh.faces.size())},
                                   {"metallic", toJson(object.material.metallic)},
                                   {"roughness", toJson(object.material.roughness)},
                                   {"emission", toJson(object.material.emission)},
                                   {"shading", shadingName(object.material.shading)}};
        }
        print({{"ok", true}, {"file", backend.filePath()}, {"version", sceneVersion}, {"objects", objects}});
        return 0;
    }
    print(stdout, command.argument(1) + ": " + objectCount(backend.count()));
    for (const SceneObject &object : backend.objects()) {
        QString line = QString("  %1 (%2)  position %3  rotation %4  scale %5  %6  %7 vertices, %8 faces")
                           .arg(object.name, object.kind, toText(object.position), toText(object.rotation),
                                toText(object.scale), object.color.name())
                           .arg(object.mesh.vertices.size())
                           .arg(object.mesh.faces.size());
        // The material only when it isn't the plain default, as the file does.
        const SurfaceMaterial &material = object.material;
        if (!material.isDefault())
            line += QString("  metallic %1  roughness %2  emission %3  %4 shading")
                        .arg(material.metallic)
                        .arg(material.roughness)
                        .arg(material.emission)
                        .arg(shadingName(material.shading));
        print(stdout, line);
    }
    return 0;
}

int exportScene(const QStringList &arguments) {
    Command command("export",
                    "Export a scene in the format its output file's extension names: Wavefront OBJ (.obj), with its "
                    "materials in an .mtl file beside it; binary glTF (.glb), each object a node with its transform; "
                    "or binary STL (.stl), the whole scene as one solid, turned Z up for printing.");
    command.scene();
    command.parser.addPositionalArgument("output", "File ending in .obj, .glb or .stl", "<out>");
    command.json();
    command.parser.process(arguments);
    const QString output = command.argument(2);
    const QString format = QFileInfo(output).suffix().toLower();
    if (format != "obj" && format != "glb" && format != "stl")
        return fail("Name an output file ending in .obj, .glb or .stl.");
    Backend backend;
    if (!command.load(backend))
        return 1;
    QDir().mkpath(QFileInfo(output).absolutePath());
    if (format != "obj") {
        const bool glb = format == "glb";
        if (!(glb ? backend.exportGltf(output) : backend.exportStl(output))) {
            if (command.parser.isSet("json"))
                print({{"ok", false}, {"file", backend.filePath()}, {"error", backend.error()}});
            return fail(backend.error());
        }
        GltfCounts counts;
        int triangles = 0;
        if (glb) {
            glbBytes(backend.objects(), &counts);
            triangles = counts.triangles;
        } else {
            stlBytes(backend.objects(), &triangles);
        }
        if (command.parser.isSet("json")) {
            QJsonObject result{{"ok", true},
                               {"format", format},
                               {format, QFileInfo(output).absoluteFilePath()},
                               {"objects", backend.count()},
                               {"triangles", triangles}};
            if (glb) {
                result.insert("vertices", counts.vertices);
                result.insert("materials", counts.materials);
            }
            print(result);
        } else {
            print(stdout, QString("Exported %1 to %2").arg(objectCount(backend.count()), output));
        }
        return 0;
    }
    if (!backend.exportObj(output)) {
        if (command.parser.isSet("json"))
            print({{"ok", false}, {"file", backend.filePath()}, {"error", backend.error()}});
        return fail(backend.error());
    }
    const ObjCounts counts = countObj(backend.objects());
    if (command.parser.isSet("json")) {
        print({{"ok", true},
               {"format", "obj"},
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

int importObj(const QStringList &arguments) {
    Command command("import",
                    "Turn a Wavefront OBJ into a new scene: each o or g group becomes an object, coloured by its "
                    "material's Kd when the .mtl is beside it. Texture coordinates, normals, lines and curves are "
                    "left out.");
    command.parser.addPositionalArgument("input", "A Wavefront OBJ file", "<in.obj>");
    command.parser.addPositionalArgument("output", "The scene to write, ending in .omablend", "<out.omablend>");
    command.json();
    command.parser.addOption({"force", "Replace the output file if it exists"});
    command.parser.process(arguments);
    const QString input = command.argument(1), output = command.argument(2);
    const bool json = command.parser.isSet("json");
    auto refuse = [&](const QString &message) {
        if (json)
            print({{"ok", false}, {"file", QFileInfo(input).absoluteFilePath()}, {"error", message}});
        return fail(message);
    };
    if (input.isEmpty())
        return fail("Name a Wavefront OBJ file to import.");
    if (QFileInfo(output).suffix() != "omablend")
        return fail("Name an output scene ending in .omablend.");
    // A scene is someone's work: replaced only when asked to.
    if (QFileInfo::exists(output) && !command.parser.isSet("force"))
        return refuse(output + " exists; pass --force to replace it.");
    Backend backend;
    if (!backend.importObj(input))
        return refuse(backend.error());
    QDir().mkpath(QFileInfo(output).absolutePath());
    const int dropped = backend.droppedFaces();
    if (!backend.saveAs(output))
        return refuse(backend.error());
    // Faces left out aren't a failure, but whoever runs it should hear of it.
    if (dropped > 0)
        print(stderr, QString(dropped == 1 ? "Left out %1 face of %2 that folds back on itself."
                                           : "Left out %1 faces of %2 that fold back on themselves.")
                          .arg(dropped)
                          .arg(QFileInfo(input).fileName()));
    if (json) {
        QJsonArray objects;
        for (const SceneObject &object : backend.objects()) {
            objects << QJsonObject{{"name", object.name},
                                   {"position", toJson(object.position)},
                                   {"color", object.color.name(object.color.alpha() == 255 ? QColor::HexRgb
                                                                                           : QColor::HexArgb)},
                                   {"vertices", int(object.mesh.vertices.size())},
                                   {"faces", int(object.mesh.faces.size())}};
        }
        print({{"ok", true},
               {"input", QFileInfo(input).absoluteFilePath()},
               {"file", backend.filePath()},
               {"objects", objects},
               {"droppedFaces", dropped}});
    } else {
        print(stdout, QString("Imported %1 from %2 into %3").arg(objectCount(backend.count()), input, output));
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
    if (command == "import")
        return importObj(arguments);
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
