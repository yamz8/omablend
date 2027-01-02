#include "cli.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <cmath>
#include <functional>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QEventLoop>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <cstdio>

#include "animationrender.h"
#include "backend.h"
#include "environment.h"
#include "envprobe.h"
#include "describe.h"
#include "jsonlines.h"
#include "gltfexport.h"
#include "objexport.h"
#include "objimport.h"
#include "agentcommands.h"
#include "livesession.h"
#include "scenediff.h"
#include "scenefile.h"
#include "scenelock.h"
#include "sceneroom.h"
#include "shownscene.h"
#include "shuttermoments.h"
#include "exposure.h"
#include "framelist.h"
#include "particlescene.h"
#include "shownparticles.h"
#include "pathmotion.h"
#include "offscreenrender.h"
#include "pathtrace.h"
#include "pictureregion.h"
#include "tracetime.h"

// The command line speaks English, as the tools agents drive do: what it
// prints is read by scripts, not shown in the window.

namespace {
QString objectCount(int count) { return QString(count == 1 ? "%1 object" : "%1 objects").arg(count); }

const QStringList commands{"bake", "check", "describe", "diff", "edit", "export", "guide", "import", "look", "match", "pixel", "recipe", "render", "session", "skill", "variant", "help"};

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
           "  describe <scene>             Say what is in a scene in numbers: sizes, bounds, what touches what\n"
           "  diff <before> [<after>]      Say what is different between two versions of a scene\n"
           "  edit <scene>                 Change a scene by a list of operations, all or none\n"
           "  look <scene> <out.png>       Draw the scene from several sides in one image (needs a GPU)\n"
           "  bake <scene> --object <obj>  Put an object's look in pictures, its own or a more detailed one's\n"
           "  match <scene> <picture>      Say how far a scene is from a picture of what it should be\n"
           "  export <scene> <out>         Export as .obj (with its .mtl beside it), .glb, .usda, .usdc, .usdz or .stl\n"
           "  import <in> <out.omablend>   Turn a glTF (.glb, .gltf), FBX, USD or OBJ file into a scene\n"
           "  pixel <shot.exr> <X,Y>...    Say what is at a pixel of a traced render made with --passes\n"
           "  recipe [<name>|<file>]       Shapes made from numbers: the ones there are, the nodes, or one of them whole\n"
           "  render <scene> <out.png>     Render the scene from its camera (needs a GPU)\n"
           "  render <scene> <out.mp4>     Render its animation to a video; --frames for a PNG each\n"
           "  session [scene]              Say what the person has open, selected and in view\n"
           "  variant <what> <scene>       Try something on copies of a scene, compare them, and take what is good\n"
           "  skill [install]              Print the skill for coding agents, or install it\n"
           "  guide [<topic>...]           Print more of it: animation, lights, modifiers ...\n\n"
           "Options:\n"
           "  -h, --help                   Show this help\n"
           "  -v, --version                Show the version";
}

QJsonArray toJson(const QVector3D &vector) { return {vector.x(), vector.y(), vector.z()}; }

// A material value as the short number it was set to: 0.6, not the
// 0.6000000238 a float widens to.
double toJson(float value) { return QString::number(value).toDouble(); }

// The modifiers as the file writes them, and the mesh they make.
QJsonArray modifiersJson(const QVector<Modifier> &modifiers) {
    QJsonArray list;
    for (const Modifier &modifier : modifiers) {
        QJsonObject entry{{"type", modifierTypeName(modifier.type)}, {"enabled", modifier.enabled}};
        switch (modifier.type) {
        case Modifier::Mirror:
            entry.insert("axes", QJsonArray{modifier.axes[0], modifier.axes[1], modifier.axes[2]});
            break;
        case Modifier::Array:
            entry.insert("count", modifier.count);
            entry.insert("offset", QJsonArray{toJson(modifier.offset.x()), toJson(modifier.offset.y()), toJson(modifier.offset.z())});
            break;
        case Modifier::Subdivision:
            entry.insert("levels", modifier.levels);
            break;
        case Modifier::Boolean:
            entry.insert("how", booleanName(modifier.how));
            entry.insert("with", modifier.with);
            entry.insert("keep", modifier.keep);
            entry.insert("wears", modifier.bringsLooks() ? "other" : "own");
            break;
        case Modifier::Recipe: {
            entry.insert("recipe", modifier.recipe->name);
            QJsonObject inputs;
            for (auto it = modifier.numbers.cbegin(); it != modifier.numbers.cend(); ++it)
                inputs.insert(it.key(), it.value());
            for (auto it = modifier.objects.cbegin(); it != modifier.objects.cend(); ++it)
                inputs.insert(it.key(), it.value());
            entry.insert("inputs", inputs);
            entry.insert("shows", modifier.shows.isEmpty() ? modifier.recipe->result : modifier.shows);
            break;
        }
        case Modifier::Bevel:
            entry.insert("width", toJson(modifier.width));
            entry.insert("segments", modifier.segments);
            if (modifier.marks.isEmpty())
                entry.insert("angle", toJson(modifier.angle));
            else
                entry.insert("marks", modifier.marks);
            break;
        case Modifier::Solidify:
            entry.insert("thickness", toJson(modifier.thickness));
            entry.insert("side", toJson(modifier.side));
            entry.insert("rims", modifier.rims);
            entry.insert("even", modifier.even);
            break;
        case Modifier::Skin: {
            entry.insert("method", skinMethodName(modifier.method));
            QJsonArray bones;
            for (const SkinBone &one : modifier.bones)
                bones << QJsonObject{{"bone", one.bone}, {"weights", one.weights}};
            entry.insert("bones", bones);
            break;
        }
        }
        list << entry;
    }
    return list;
}

// "mirror X Z", "array 4 × (2.2 0 0)", "subdivision 2", with "(off)"
// after a disabled one.
QString modifiersText(const QVector<Modifier> &modifiers) {
    QStringList parts;
    for (const Modifier &modifier : modifiers) {
        QString part;
        switch (modifier.type) {
        case Modifier::Mirror:
            part = "mirror";
            for (int a = 0; a < 3; ++a)
                if (modifier.axes[a])
                    part += QString(" ") + "XYZ"[a];
            break;
        case Modifier::Array:
            part = QString("array %1 × (%2 %3 %4)")
                       .arg(modifier.count)
                       .arg(modifier.offset.x())
                       .arg(modifier.offset.y())
                       .arg(modifier.offset.z());
            break;
        case Modifier::Subdivision:
            part = QString("subdivision %1").arg(modifier.levels);
            break;
        case Modifier::Boolean:
            part = QString("%1 with #%2").arg(booleanName(modifier.how), modifier.with);
            break;
        case Modifier::Recipe:
            part = QString("recipe \"%1\"").arg(modifier.recipe->name);
            break;
        case Modifier::Bevel:
            part = QString("bevel %1").arg(modifier.width);
            break;
        case Modifier::Solidify:
            part = QString("solidify %1").arg(modifier.thickness);
            break;
        case Modifier::Skin:
            part = QString("skin on %1 %2").arg(modifier.bones.size()).arg(modifier.bones.size() == 1 ? "bone" : "bones");
            break;
        }
        if (!modifier.enabled)
            part += " (off)";
        parts << part;
    }
    return parts.join(", ");
}

// The other shapes a mesh can take, each with how much of it shows at rest: the
// first dozen, as a face can have hundreds.
QString shapesText(const SceneObject &object) {
    QStringList parts;
    for (const ShapeKey &shape : object.mesh.shapes.first(std::min<qsizetype>(12, object.mesh.shapes.size()))) {
        const RigShape weight = object.rig.shapes.value(shape.name);
        parts << shape.name + ' ' + (weight.text.isEmpty() ? QString::number(weight.value) : "= " + weight.text);
    }
    if (const qsizetype more = object.mesh.shapes.size() - parts.size(); more > 0)
        parts << QString("and %1 more").arg(more);
    return parts.join(", ");
}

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
            const QString message = QStringLiteral("Name an .omablend scene.");
            if (parser.isSet("json"))
                print({{"ok", false}, {"error", message}});
            print(stderr, message);
            return false;
        }
        if (openAsShown(&backend, path))
            return true;
        if (parser.isSet("json"))
            print({{"ok", false}, {"file", QFileInfo(path).absoluteFilePath()}, {"error", backend.error()}});
        print(stderr, backend.error());
        return false;
    }
};

// An object's tracks for check: each channel with its keys' count and the
// frames they span.
QJsonArray tracksJson(const QVector<Track> &tracks) {
    QJsonArray list;
    for (const Track &track : tracks)
        list << QJsonObject{{"channel", keyedName(track.of())},
                            {"keys", int(track.keys.size())},
                            {"first", track.keys.first().frame},
                            {"last", track.keys.last().frame}};
    return list;
}

QString tracksText(const QVector<Track> &tracks) {
    QStringList parts;
    for (const Track &track : tracks)
        parts << QString("%1 %2 (%3-%4)")
                     .arg(keyedName(track.of()))
                     .arg(track.keys.size())
                     .arg(track.keys.first().frame)
                     .arg(track.keys.last().frame);
    return parts.join(", ");
}

int check(const QStringList &arguments) {
    Command command("check", "Check a scene: report what is wrong with it, or list its objects.");
    command.scene();
    command.json();
    int failed = 0;
    if (!takeCommandArguments(command.parser, arguments, &failed))
        return failed;
    Backend backend;
    if (!command.load(backend))
        return 1;
    // The objects as the file has them, at rest, with their keys counted.
    // A parent by its place in the list, from 0, as the file names it.
    const QVector<int> parents = parentRows(backend.storedObjects());
    int animatedObjects = 0, keys = 0;
    for (const SceneObject &object : backend.storedObjects()) {
        animatedObjects += !object.tracks.isEmpty();
        for (const Track &track : object.tracks)
            keys += int(track.keys.size());
    }
    const Timing timing = backend.timing();
    if (command.parser.isSet("json")) {
        QJsonArray objects;
        for (qsizetype row = 0; row < backend.storedObjects().size(); ++row) {
            const SceneObject &object = backend.storedObjects()[row];
            QJsonObject entry{{"name", object.name},
                              {"kind", object.kind},
                              {"position", toJson(object.position)},
                              {"rotation", toJson(object.rotation)},
                              {"scale", toJson(object.scale)},
                              {"color", object.color.name(object.color.alpha() == 255 ? QColor::HexRgb
                                                                                      : QColor::HexArgb)},
                              {"vertices", int(object.mesh.vertices.size())},
                              {"faces", int(object.mesh.faces.size())}};
            if (object.hasMesh()) {
                entry.insert("metallic", toJson(object.material.metallic));
                entry.insert("roughness", toJson(object.material.roughness));
                entry.insert("emission", toJson(object.material.emission));
                if (object.material.transmission > 0) {
                    entry.insert("transmission", toJson(object.material.transmission));
                    entry.insert("ior", toJson(object.material.ior));
                }
                const QJsonObject layers = layersToJson(object.material.layers);
                for (auto it = layers.begin(); it != layers.end(); ++it)
                    entry.insert(it.key(), it.value());
                entry.insert("shading", shadingName(object.material.shading));
                if (object.material.texture.isSet())
                    entry.insert("texture", textureReport(object.material.texture, QFileInfo(backend.filePath()).absolutePath()));
                if (object.material.vary.isSet())
                    entry.insert("vary", object.material.vary.json());
            } else if (object.isLight()) {
                QJsonObject light{{"strength", object.strength}, {"shadows", object.castsShadow}};
                if (object.kind == "spot")
                    light.insert("angle", object.spotAngle);
                if (object.kind == "area") {
                    light.insert("shape", panelShapeName(object.panel.disc));
                    light.insert("width", object.panel.width);
                    light.insert("height", object.panel.tall());
                }
                entry.insert("light", light);
            } else if (object.isCamera()) {
                QJsonObject camera{{"fov", object.fieldOfView},
                                   {"focus", toJson(object.focus)},
                                   {"blur", toJson(object.blur)},
                                   {"active", object.id == backend.activeCameraId()}};
                if (object.parallelHeight > 0)
                    camera.insert("height", toJson(object.parallelHeight));
                entry.insert("camera", camera);
            } else if (object.isBone()) {
                entry.insert("length", toJson(object.length));
            }
            if (!object.mesh.shapes.isEmpty()) {
                QJsonObject shapes;
                for (const ShapeKey &shape : object.mesh.shapes) {
                    const RigShape weight = object.rig.shapes.value(shape.name);
                    QJsonObject one{{"weight", weight.value}};
                    if (!weight.text.isEmpty())
                        one.insert("formula", weight.text);
                    shapes.insert(shape.name, one);
                }
                entry.insert("shapes", shapes);
            }
            // The base mesh's counts above; with modifiers, what they make
            // of it too, as drawn and exported.
            if (!object.modifiers.isEmpty()) {
                bool cut = false;
                const PolyMesh evaluated = evaluatedMesh(object, &cut);
                entry.insert("modifiers", modifiersJson(object.modifiers));
                entry.insert("evaluated", QJsonObject{{"vertices", int(evaluated.vertices.size())},
                                                      {"faces", int(evaluated.faces.size())},
                                                      {"cut", cut}});
            }
            if (!object.hairs.isEmpty()) {
                QJsonArray hairs;
                for (const Hair &hair : object.hairs)
                    hairs << hairToJson(hair);
                entry.insert("hair", hairs);
            }
            if (!object.particles.isEmpty()) {
                QJsonArray sets;
                for (const Particles &set : object.particles)
                    sets << particlesToJson(set);
                entry.insert("particles", sets);
            }
            if (parents[row] >= 0)
                entry.insert("parent", parents[row]);
            if (!object.collection.isEmpty())
                entry.insert("collection", object.collection);
            if (!object.tracks.isEmpty())
                entry.insert("tracks", tracksJson(object.tracks));
            objects << entry;
        }
        // Whether it is well comes first, for who reads no further.
        const QStringList verdict{"ok", "warnings", "missingImages", "file", "version"};
        fputs(jsonLines({{"ok", true},
               {"file", backend.filePath()},
               {"version", sceneVersion},
               {"objects", objects},
               {"collections", collectionsToJson(backend.collections())},
               {"rules", rulesReport(SceneState::of(backend))},
               {"warnings", QJsonArray::fromStringList(leftOutForRoom(backend.storedObjects()) + unknownFields(backend.storedObjects(), backend.extraFields()) + insideOutMeshes(backend.storedObjects()))},
               {"missingImages", QJsonArray::fromStringList(missingImages(backend.storedObjects(), QFileInfo(backend.filePath()).absolutePath()))},
               {"render", QJsonObject{{"width", backend.renderWidth()},
                                      {"height", backend.renderHeight()},
                                      {"background", backend.renderBackground().name()},
                                      {"transparent", backend.renderTransparent()},
                                      {"exposure", backend.renderSettings().view.exposure},
                                      {"view", viewName(backend.renderSettings().view.filmic)},
                                      {"whiteBalance", backend.renderSettings().view.whiteBalance},
                                      {"shutter", backend.shutter()}}},
               {"animation", QJsonObject{{"first", timing.first},
                                         {"last", timing.last},
                                         {"fps", timing.fps},
                                         {"animatedObjects", animatedObjects},
                                         {"keys", keys}}},
               {"environment", EnvironmentFile::describe(backend.environment())}}, verdict).constData(), stdout);
        return 0;
    }
    print(stdout, command.argument(1) + ": " + objectCount(backend.count()));
    // Only a scene with an environment of its own says so, and an image that
    // can't be read is said whatever: the scene opens, lit by the studio.
    if (const Environment environment = backend.environment(); environment != Environment()) {
        QString line = "  environment: " + environment.kind;
        if (environment.isImage())
            line += " " + environment.image;
        if (environment.isSky())
            line += QString(", sun %1 degrees up").arg(environment.sunHeight);
        line += QString(", strength %1, rotation %2%3")
                    .arg(environment.strength)
                    .arg(environment.rotation)
                    .arg(environment.visible ? ", visible" : "");
        print(stdout, line);
        if (const QString problem = EnvironmentFile::imageProblem(environment); !problem.isEmpty())
            print(stdout, QString("  warning: the environment's image %1 is %2; renders are lit by the studio "
                                  "instead.").arg(environment.image, problem));
    }
    if (backend.shutter() > 0)
        print(stdout, QString("  shutter: open for %1 of a frame: traced renders blur what moves").arg(backend.shutter()));
    // Only a scene with animation, or a range of its own, says so.
    if (animatedObjects > 0 || timing != Timing())
        print(stdout, QString("  animation: frames %1-%2 at %3 fps, %4 animated, %5")
                          .arg(timing.first)
                          .arg(timing.last)
                          .arg(timing.fps)
                          .arg(objectCount(animatedObjects))
                          .arg(QString(keys == 1 ? "%1 key" : "%1 keys").arg(keys)));
    for (qsizetype row = 0; row < backend.storedObjects().size(); ++row) {
        const SceneObject &object = backend.storedObjects()[row];
        QString line = QString("  %1 (%2)  position %3  rotation %4").arg(object.name, object.kind, toText(object.position),
                                                                       toText(object.rotation));
        if (object.isLight()) {
            // A light: its colour is the light's, then how it shines.
            line += QString("  %1  strength %2").arg(object.color.name()).arg(object.strength);
            if (object.kind == "spot")
                line += QString("  cone %1").arg(object.spotAngle);
            if (object.kind == "area")
                line += QString("  %1 %2 by %3").arg(panelShapeName(object.panel.disc)).arg(object.panel.width).arg(object.panel.tall());
            line += object.castsShadow ? "  shadows" : "  no shadows";
        } else if (object.isCamera()) {
            line += object.parallelHeight > 0 ? QString("  no perspective, height %1").arg(object.parallelHeight)
                                              : QString("  field of view %1").arg(object.fieldOfView);
            if (object.blur > 0)
                line += QString("  blur %1  focus %2").arg(object.blur).arg(object.focus > 0 ? QString::number(object.focus) : "not set");
            if (object.id == backend.activeCameraId())
                line += "  renders";
        } else if (object.isBone()) {
            line += QString("  length %1").arg(object.length);
        } else {
            line += QString("  scale %1  %2  %3 vertices, %4 faces")
                        .arg(toText(object.scale), object.color.name())
                        .arg(object.mesh.vertices.size())
                        .arg(object.mesh.faces.size());
            if (!object.mesh.shapes.isEmpty())
                line += "  shapes " + shapesText(object);
            if (!object.modifiers.isEmpty()) {
                bool cut = false;
                const PolyMesh evaluated = evaluatedMesh(object, &cut);
                line += QString("  modifiers %1 make %2 vertices, %3 faces%4")
                            .arg(modifiersText(object.modifiers))
                            .arg(evaluated.vertices.size())
                            .arg(evaluated.faces.size())
                            .arg(object.overRoom ? " (left out, see below)" : cut ? " (cut short at the limit)" : "");
            }
            for (const Hair &hair : object.hairs)
                line += QString("  hair \"%1\"").arg(hair.name);
            for (const Particles &set : object.particles)
                line += QString("  particles \"%1\"").arg(set.name);
            // The material only when it isn't the plain default, as the file does.
            const SurfaceMaterial &material = object.material;
            if (!material.isDefault())
                line += QString("  metallic %1  roughness %2  emission %3  %4 shading")
                            .arg(material.metallic)
                            .arg(material.roughness)
                            .arg(material.emission)
                            .arg(shadingName(material.shading));
            if (material.transmission > 0)
                line += QString("  transmission %1  ior %2").arg(material.transmission).arg(material.ior);
            if (const QString layers = layersText(material.layers); !layers.isEmpty())
                line += "  " + layers;
            if (material.texture.isSet())
                line += "  " + textureText(textureReport(material.texture, QFileInfo(backend.filePath()).absolutePath()));
            if (material.vary.isSet())
                line += "  " + varyText(material.vary);
        }
        if (!object.visible)
            line += "  hidden";
        else if (object.withheld)
            line += "  hidden by its collection";
        else if (object.tool)
            line += "  only shapes others";
        else if (onlyEmits(object))
            line += "  only gives off particles";
        if (!object.collection.isEmpty())
            line += "  in " + collectionPath(backend.collections(), object.collection);
        if (!object.tracks.isEmpty())
            line += "  keys " + tracksText(object.tracks);
        if (parents[row] >= 0)
            line += QString("  parent %1 (objects[%2])").arg(backend.storedObjects()[parents[row]].name).arg(parents[row]);
        print(stdout, line);
    }
    for (const QString &line : rulesText(rulesReport(SceneState::of(backend)), true))
        print(stdout, "  " + line.trimmed());
    // An image that can't be read doesn't stop the scene opening, but it
    // is drawn without it.
    for (const QString &missing : missingImages(backend.storedObjects(), QFileInfo(backend.filePath()).absolutePath()))
        print(stdout, "  warning: " + missing + "; it is drawn without it.");
    for (const QString &unknown : leftOutForRoom(backend.storedObjects()) + unknownFields(backend.storedObjects(), backend.extraFields()) + insideOutMeshes(backend.storedObjects()))
        print(stdout, "  warning: " + unknown);
    return 0;
}

int exportScene(const QStringList &arguments) {
    Command command("export",
                    "Export a scene in the format its output file's extension names: Wavefront OBJ (.obj), with its "
                    "materials in an .mtl file beside it; binary glTF (.glb), each object a node under its parent's; "
                    "USD as text (.usda) or a crate (.usdc), each object under its parent, with its polygons, attributes and material, "
                    "its images in a textures folder beside it or, as .usdz, all in one file; "
                    "or binary STL (.stl), the whole scene as one solid, turned Z up for printing, --scale times as large. glTF and USD have the lights and "
                    "cameras, and none the environment; what a file lacks is said on stderr and as leftOut in the JSON. A .glb of an animated scene carries what moves, baked a key per frame over "
                    "the scene's range, and USD all its animation; the other formats hold the scene at rest.");
    command.scene();
    command.parser.addPositionalArgument("output", "File ending in .obj, .glb, .usda, .usdc, .usdz or .stl", "<out>");
    command.parser.addOption({"collection", "Export only what is in this collection, by name (repeatable)", "name"});
    command.parser.addOption({"scale", "Make an .stl this many times as large: 1000 for millimetres from a scene in metres (slicers read one unit as a millimetre)", "N"});
    command.json();
    int failed = 0;
    if (!takeCommandArguments(command.parser, arguments, &failed))
        return failed;
    const QString output = command.argument(2);
    const QString format = QFileInfo(output).suffix().toLower();
    float scale = 1;
    if (command.parser.isSet("scale")) {
        bool number = false;
        scale = command.parser.value("scale").toFloat(&number);
        if (!number || !(scale >= 1e-6f && scale <= 1e6f))
            return commandFailed(arguments, "--scale takes a number from 0.000001 to 1000000, like 1000.");
        if (format != "stl")
            return commandFailed(arguments, "--scale is for .stl, which has no units; the other formats say theirs.");
    }
    if (format != "obj" && format != "glb" && format != "usda" && format != "usdc" && format != "usdz" && format != "stl")
        return commandFailed(arguments, "Name an output file ending in .obj, .glb, .usda, .usdc, .usdz or .stl.");
    Backend backend;
    if (!command.load(backend))
        return 1;
    QDir().mkpath(QFileInfo(output).absolutePath());
    if (command.parser.isSet("collection")) {
        QSet<int> ids;
        for (const QString &reference : command.parser.values("collection")) {
            QString error;
            const QString key = resolveCollection(backend.collections(), reference, &error);
            if (key.isEmpty()) {
                error = "--collection: " + error + ".";
                if (command.parser.isSet("json"))
                    print({{"ok", false}, {"file", backend.filePath()}, {"error", error}});
                return fail(error);
            }
            for (int id : backend.collectionObjects(key))
                ids << id;
        }
        backend.exportOnly(ids);
    }
    // Lights and cameras are in USD and glTF, and counted apart.
    const QVector<SceneObject> exported = meshObjects(backend.objects());
    // The environment has no place in these formats; one that isn't the
    // default studio is named, so nobody expects it in the file.
    const QString environment = backend.environment().kind == "studio" ? QString() : backend.environment().kind;
    // An image that can't be read is drawn without here, and exported without.
    // USD says so itself, among what else it lacks.
    const bool usd = format == "usda" || format == "usdc" || format == "usdz";
    const QStringList missing = format == "stl" ? QStringList() : missingImages(exported, QFileInfo(backend.filePath()).absolutePath());
    for (const QString &image : usd ? QStringList() : missing)
        print(stderr, image + ", so it is left out.");
    const auto noteEnvironment = [&](QJsonObject result) {
        if (!environment.isEmpty())
            result.insert("environmentLeftOut", environment);
        if (!missing.isEmpty())
            result.insert("missingImages", QJsonArray::fromStringList(missing));
        return result;
    };
    const auto sayEnvironment = [&] {
        if (!environment.isEmpty())
            print(stdout, QString("The scene's %1 environment is left out: the file carries none.")
                              .arg(environment));
    };
    int lights = 0, cameras = 0;
    for (const SceneObject &object : backend.storedObjects()) {
        // glTF has no area lights (see gltfexport.cpp).
        lights += object.wanted && object.isLight() && !(format == "glb" && object.kind == "area");
        cameras += object.wanted && object.isCamera();
    }
    const auto counted = [&] {
        QStringList what{objectCount(int(exported.size()))};
        for (const auto &[count, one] : {qMakePair(lights, QString("light")), qMakePair(cameras, QString("camera"))})
            if (count > 0)
                what << QString("%1 %2%3").arg(count).arg(one, count == 1 ? "" : "s");
        return what.join(", ");
    };
    if (usd) {
        if (!backend.exportUsd(output)) {
            if (command.parser.isSet("json"))
                print({{"ok", false}, {"file", backend.filePath()}, {"error", backend.error()}});
            return fail(backend.error());
        }
        for (const QString &leftOut : backend.leftOut())
            print(stderr, leftOut);
        if (command.parser.isSet("json")) {
            const ObjCounts counts = countObj(exported);
            print(noteEnvironment({{"ok", true},
                                   {"format", format},
                                   {format, QFileInfo(output).absoluteFilePath()},
                                   {"objects", int(exported.size())},
                                   {"vertices", counts.vertices},
                                   {"faces", counts.faces},
                                   {"triangles", counts.triangles},
                                   {"lights", lights},
                                   {"cameras", cameras},
                                   {"leftOut", QJsonArray::fromStringList(backend.leftOut())}}));
        } else {
            print(stdout, QString("Exported %1 to %2").arg(counted(), output));
            sayEnvironment();
        }
        return 0;
    }
    if (format != "obj") {
        const bool glb = format == "glb";
        GltfCounts counts;
        int triangles = 0;
        QVector3D size;
        if (!(glb ? backend.exportGltf(output, &counts) : backend.exportStl(output, scale, &triangles, &size))) {
            if (command.parser.isSet("json"))
                print({{"ok", false}, {"file", backend.filePath()}, {"error", backend.error()}});
            return fail(backend.error());
        }
        for (const QString &one : backend.leftOut())
            print(stderr, one);
        if (command.parser.isSet("json")) {
            QJsonObject result{{"ok", true},
                               {"format", format},
                               {format, QFileInfo(output).absoluteFilePath()},
                               {"objects", int(exported.size())},
                               {"triangles", glb ? counts.triangles : triangles}};
            if (glb) {
                result.insert("vertices", counts.vertices);
                result.insert("materials", counts.materials);
                result.insert("lights", counts.lights);
                result.insert("cameras", counts.cameras);
                // What moves, baked a key per frame; absent when nothing does.
                if (counts.animated > 0)
                    result.insert("animation", QJsonObject{{"animatedObjects", counts.animated},
                                                           {"frames", counts.frames},
                                                           {"fps", backend.timing().fps}});
            }
            result.insert("leftOut", QJsonArray::fromStringList(backend.leftOut()));
            if (!glb) {
                result.insert("scale", double(scale));
                result.insert("size", QJsonArray{size.x(), size.y(), size.z()});
            }
            print(noteEnvironment(result));
        } else if (!glb) {
            print(stdout, QString("Exported %1 to %2, %3 x %4 x %5 as slicers read it, in millimetres%6")
                              .arg(objectCount(int(exported.size())), output)
                              .arg(size.x(), 0, 'g', 4).arg(size.y(), 0, 'g', 4).arg(size.z(), 0, 'g', 4)
                              .arg(scale == 1 ? " (--scale 1000 for a scene in metres)" : ""));
        } else if (glb && counts.animated > 0) {
            print(stdout, QString("Exported %1 to %2, %3 animated over %4 frames")
                              .arg(counted(), output)
                              .arg(counts.animated)
                              .arg(counts.frames));
        } else {
            print(stdout, QString("Exported %1 to %2").arg(glb ? counted() : objectCount(int(exported.size())), output));
        }
        if (!command.parser.isSet("json"))
            sayEnvironment();
        return 0;
    }
    if (!backend.exportObj(output)) {
        if (command.parser.isSet("json"))
            print({{"ok", false}, {"file", backend.filePath()}, {"error", backend.error()}});
        return fail(backend.error());
    }
    for (const QString &leftOut : backend.leftOut())
        print(stderr, leftOut);
    const ObjCounts counts = countObj(exported);
    if (command.parser.isSet("json")) {
        print(noteEnvironment({{"ok", true},
                               {"format", "obj"},
                               {"leftOut", QJsonArray::fromStringList(backend.leftOut())},
                               {"obj", QFileInfo(output).absoluteFilePath()},
                               {"mtl", QFileInfo(mtlPathFor(output)).absoluteFilePath()},
                               {"objects", int(exported.size())},
                               {"vertices", counts.vertices},
                               {"faces", counts.faces},
                               {"triangles", counts.triangles}}));
    } else {
        print(stdout, QString("Exported %1 to %2 and %3").arg(objectCount(int(exported.size())), output, mtlPathFor(output)));
        sayEnvironment();
    }
    return 0;
}

int importModel(const QStringList &arguments) {
    Command command("import",
                    "Turn a glTF (.glb, .gltf), an FBX, a USD (.usda, .usdc, .usdz) or a Wavefront OBJ into a new scene. From the first three come each node's mesh, "
                    "its materials with their colour, normal and roughness images, and its lights and perspective cameras; "
                    "a glTF or an FBX also brings bones, skins and shapes (morph targets), which are left out of a USD, and it says so. An FBX or a USD also brings which object each is parented to, "
                    "and is turned to Y up and measured in metres. A USD brings its files beside it. What moves comes as keys, of a file with several animations "
                    "one. The images are written into a folder \"textures\" "
                    "beside the scene. From an OBJ, each o or g group becomes an object, with its "
                    "materials and their images when the .mtl is beside it, and its texture coordinates. Normals, lines and "
                    "curves are left out.");
    command.parser.addPositionalArgument("input", "A .glb, .gltf, .fbx, .usd, .usda, .usdc, .usdz or .obj file", "<in>");
    command.parser.addPositionalArgument("output", "The scene to write, ending in .omablend", "<out.omablend>");
    command.json();
    command.parser.addOption({"force", "Replace the output file if it exists"});
    int failed = 0;
    if (!takeCommandArguments(command.parser, arguments, &failed))
        return failed;
    const QString input = command.argument(1), output = command.argument(2);
    const bool json = command.parser.isSet("json");
    auto refuse = [&](const QString &message) {
        if (json)
            print({{"ok", false}, {"file", QFileInfo(input).absoluteFilePath()}, {"error", message}});
        return fail(message);
    };
    if (input.isEmpty())
        return commandFailed(arguments, "Name a .glb, .gltf, .fbx, .usda, .usdc, .usdz or .obj file to import.");
    if (QFileInfo(output).suffix() != "omablend")
        return commandFailed(arguments, "Name an output scene ending in .omablend.");
    // A scene is someone's work: replaced only when asked to.
    if (QFileInfo::exists(output) && !command.parser.isSet("force"))
        return refuse(output + " exists; pass --force to replace it.");
    Backend backend;
    backend.newScene();
    if (!backend.importModel(input))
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
    for (const QString &leftOut : backend.leftOut())
        print(stderr, leftOut);
    if (json) {
        QJsonArray objects;
        for (const SceneObject &object : backend.objects()) {
            objects << QJsonObject{{"name", object.name},
                                   {"texture", textureReport(object.material.texture, QFileInfo(backend.filePath()).absolutePath())},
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
               {"droppedFaces", dropped},
               {"leftOut", QJsonArray::fromStringList(backend.leftOut())}});
    } else {
        print(stdout, QString("Imported %1 from %2 into %3").arg(objectCount(backend.count()), input, output));
    }
    return 0;
}

QString objectName(const Backend &backend, int id) {
    for (const SceneObject &object : backend.objects())
        if (object.id == id)
            return object.name;
    return {};
}

int render(const QStringList &arguments) {
    Command command("render",
                    "Render the scene from its active camera to a PNG, at the scene's render size and background, as "
                    "the window's material preview shows it: each object's material, metal reflecting a studio image "
                    "and emission glowing, lit by the scene's lights (or the studio's key light when it has none), "
                    "with shadows, ambient occlusion and antialiasing. Hidden objects aren't drawn. Needs a GPU: Qt Quick 3D draws nothing "
                    "on the software renderer, and the command says so rather than writing a blank image.\n\n"
                    "A PNG's exposure follows: the share blown out to white and the share black, and the mean "
                    "brightness, leaving out the background and what glows, with a sentence on what to do when "
                    "more than 2% is blown out (or a quarter is black). --json has them under \"exposure\".\n\n"
                    "--exposure auto finds the stops that suit the picture and draws it with them, saying which; "
                    "--exposure 1.5 draws it so. Neither changes the scene: keep one with "
                    "{\"op\": \"scene\", \"exposure\": 1.5}.\n\n"
                    "An animated scene renders the frame it opens on, or another with --frame N. --frames renders "
                    "the scene's whole frame range, or the frames given (--frames 1-48, --frames 1,40,90, or every "
                    "24th with --frames 1-216/24), a PNG per frame named after "
                    "the output: shot.png writes shot-0001.png, shot-0002.png and on. An output ending in .mp4, or "
                    "--video, renders the range to an H.264 MP4 at the scene's frame rate through ffmpeg, a "
                    "transparent background laid over the render's colour; its frames are removed after, or kept "
                    "beside it with --keep-frames (shot.mp4 keeps shot-0001.png ...). Progress goes to stderr.\n\n"
                    "What moves is blurred where the scene has a shutter ({\"op\": \"scene\", \"shutter\": 0.5}). Without "
                    "--traced that is drawn at up to 128 moments and added up, more the farther things go, so such a frame "
                    "takes that much longer: --shutter 0 leaves it out for a quick look.\n\n"
                    "--traced follows light through the scene instead: it bounces between surfaces, glowing objects "
                    "light what is near them, shadows soften and metal reflects the scene. It needs no GPU and no "
                    "display, only time: --samples says how many paths each pixel takes (128 unless given; four "
                    "times as many halve the grain) and --seconds stops a picture there with what it has. The "
                    "grain left is cleaned away unless --no-denoise. --passes writes what each pixel shows as well, to "
                    "an OpenEXR file beside the picture (shot.exr for shot.png, shot-0001.exr for each frame): the light "
                    "before it is fitted to a picture (R G B A), albedo, normal, position, depth, and the objectId "
                    "and materialId, which --json lists by name with where each is in the picture. "
                    "omablend pixel shot.exr 320,180 says what is at a pixel.\n\n"
                    "--camera NAME renders from that camera, whichever the scene renders from or cuts to, and leaves "
                    "the scene as it was. --region 0.5,0.25,0.2,0.2 renders that part of the picture alone (its left, top, width and "
                    "height as shares of the picture), as large as --size or the scene's size has room for: a fifth of "
                    "the width and height is drawn five times as finely, not enlarged. Both go with everything else here.");
    command.scene();
    command.parser.addPositionalArgument("output", "The image to write, ending in .png, or the video, ending in .mp4",
                                         "<out.png|out.mp4>");
    command.json();
    command.parser.addOption({"size", "Render at this size rather than the scene's, like 640x360", "WxH"});
    command.parser.addOption({"camera", "Render from this camera (its index or name) rather than the scene's", "ref"});
    command.parser.addOption({"region", "Render this part of the picture alone, from 0 to 1, closely", "x,y,w,h"});
    command.parser.addOption({"frame", "Render this frame of the animation to the one PNG", "N"});
    command.parser.addOption({"frames", "Render a PNG per frame of the scene's range, or of these: 1-48, 1,40,90 or 1-216/24", "FRAMES"});
    command.parser.addOption({"video", "Render the range to an MP4 (the output's .mp4 says so too)"});
    command.parser.addOption({"keep-frames", "Keep a video's PNG frames beside it"});
    command.parser.addOption({"exposure", "Expose by N stops rather than the scene's own, or find what suits it: auto", "N|auto"});
    command.parser.addOption({"shutter", "Open the shutter for this share of a frame rather than the scene's: 0 for no motion blur", "0..1"});
    command.parser.addOption({"traced", "Follow light through the scene, on the processor: slower, and true to life"});
    command.parser.addOption({"samples", "Paths per pixel of a traced render (128 unless given)", "N"});
    command.parser.addOption({"seconds", "Stop each traced picture after about this long", "S"});
    command.parser.addOption({"estimate", "Write nothing, and say about how long the traced render would take"});
    command.parser.addOption({"no-denoise", "Leave a traced render's grain as it is"});
    command.parser.addOption({"passes", "Write a traced render's depth, normals, colours and ids beside it, as .exr"});
    int failed = 0;
    if (!takeCommandArguments(command.parser, withFramesValue(arguments), &failed))
        return failed;
    const QString output = command.argument(2);
    const bool json = command.parser.isSet("json");
    const QString suffix = QFileInfo(output).suffix().toLower();
    const bool video = command.parser.isSet("video") || suffix == "mp4";
    const bool frames = command.parser.isSet("frames");
    const bool one = command.parser.isSet("frame");
    if (video && suffix != "mp4")
        return commandFailed(arguments, "Name an output video ending in .mp4.");
    if (!video && suffix != "png")
        return commandFailed(arguments, "Name an output image ending in .png, or a video ending in .mp4.");
    if (one && (frames || video))
        return commandFailed(arguments, "--frame renders one image; leave out --frames and --video, or --frame.");
    if (command.parser.isSet("keep-frames") && !video)
        return commandFailed(arguments, "--keep-frames is for a video; a sequence keeps its frames anyway.");
    int frame = 0;
    if (one) {
        bool number = false;
        frame = command.parser.value("frame").toInt(&number);
        if (!number || frame < Timing::minFrame || frame > Timing::maxFrame)
            return commandFailed(arguments, QString("--frame takes a frame from %1 to %2.").arg(Timing::minFrame).arg(Timing::maxFrame));
    }
    bool shutterGiven = false;
    const double shutter = command.parser.value("shutter").toDouble(&shutterGiven);
    if (command.parser.isSet("shutter") && (!shutterGiven || !(shutter >= 0 && shutter <= RenderSettings::maxShutter)))
        return commandFailed(arguments, QString("--shutter takes a share of a frame from 0 to %1.").arg(RenderSettings::maxShutter));
    const QString exposureText = command.parser.value("exposure");
    const bool autoExposure = exposureText == "auto";
    double stops = 0;
    if (command.parser.isSet("exposure") && !autoExposure) {
        bool number = false;
        stops = exposureText.toDouble(&number);
        if (!number || !(std::abs(stops) <= PictureView::maxExposure))
            return commandFailed(arguments, QString("--exposure takes stops from -%1 to %1, or auto.").arg(PictureView::maxExposure));
    }
    QRectF region = wholePicture;
    if (command.parser.isSet("region") && !parseRegion(command.parser.value("region"), &region))
        return commandFailed(arguments, regionAdvice());
    const bool traced = command.parser.isSet("traced");
    PathTrace::Settings trace;
    for (const char *option : {"samples", "seconds", "no-denoise", "passes", "estimate"})
        if (!traced && command.parser.isSet(option))
            return commandFailed(arguments, QString("--%1 is for a traced render; add --traced.").arg(option));
    if (command.parser.isSet("samples")) {
        bool number = false;
        trace.samples = command.parser.value("samples").toInt(&number);
        if (!number || trace.samples < 1 || trace.samples > PathTrace::maxSamples)
            return commandFailed(arguments, QString("--samples takes a number from 1 to %1.").arg(PathTrace::maxSamples));
    }
    if (command.parser.isSet("seconds")) {
        bool number = false;
        trace.seconds = command.parser.value("seconds").toDouble(&number);
        if (!number || !(trace.seconds > 0 && trace.seconds <= 86400))
            return commandFailed(arguments, "--seconds takes a number of seconds above 0, up to 86400.");
        // The time is the limit then, unless both are given.
        if (!command.parser.isSet("samples"))
            trace.samples = PathTrace::maxSamples;
    }
    trace.denoise = !command.parser.isSet("no-denoise");
    trace.passes = command.parser.isSet("passes");
    const QString passesPath = RenderPasses::pathBeside(output);
    const QString rangeText = command.parser.value("frames");
    const QString rangeAdvice = QString("--frames takes a range like 1-48, frames like 1,40,90, or every 24th as 1-216/24: frames %1 to %2, "
                                        "the first of a range not after its last.")
                                    .arg(Timing::minFrame)
                                    .arg(Timing::maxFrame);
    QList<int> wanted = rangeText.isEmpty() ? QList<int>() : parseFrames(rangeText);
    if (!rangeText.isEmpty() && wanted.isEmpty())
        return commandFailed(arguments, rangeAdvice);
    if (video && !wanted.isEmpty() && wanted.last() - wanted.first() + 1 != wanted.size())
        return commandFailed(arguments, "A video needs every frame of a range, like --frames 1-48; name a .png to have the frames given, one each.");
    Backend backend;
    if (!command.load(backend))
        return 1;
    // An image that can't be read is drawn without, and said so.
    for (const QString &missing : missingImages(backend.storedObjects(), QFileInfo(backend.filePath()).absolutePath()))
        print(stderr, "Warning: " + missing + "; it is drawn without it.");
    auto refuse = [&](const QString &message) {
        if (json)
            print({{"ok", false}, {"file", backend.filePath()}, {"error", message}});
        return fail(message);
    };
    if (wanted.isEmpty())
        for (int at = backend.timing().first; at <= backend.timing().last; ++at)
            wanted << at;
    const int first = wanted.first(), last = wanted.last();
    if (command.parser.isSet("size")) {
        const QStringList parts = command.parser.value("size").split('x');
        bool w = false, h = false;
        const int width = parts.value(0).toInt(&w), height = parts.value(1).toInt(&h);
        if (parts.size() != 2 || !w || !h || width < RenderSettings::minSize || height < RenderSettings::minSize
            || width > RenderSettings::maxSize || height > RenderSettings::maxSize)
            return refuse(QString("--size takes a width and height from %1 to %2, like 640x360.")
                              .arg(RenderSettings::minSize)
                              .arg(RenderSettings::maxSize));
        backend.setRenderSize(width, height);
    }
    // For this run: the file keeps its own.
    if (shutterGiven)
        backend.setShutter(shutter);
    if (command.parser.isSet("exposure") && !autoExposure)
        backend.setPictureView({{"exposure", stops}});
    if (command.parser.isSet("camera")) {
        QString error;
        const int row = resolveObject(backend.storedObjects(), command.parser.value("camera"), &error);
        if (row < 0)
            return refuse("--camera: " + error);
        const SceneObject &object = backend.storedObjects()[row];
        if (!object.isCamera())
            return refuse(QString("--camera: \"%1\" is a %2, not a camera.").arg(object.name, object.kind));
        backend.lookFrom(object.id);
    }
    // Everything that can be known without drawing is said before the
    // first frame is drawn, the GPU last: it is the one only drawing tells.
    // The window's own advice is about keys; here it is about the file.
    if (backend.activeCameraId() < 0)
        return refuse("The scene has no camera to render from: add an object of kind \"camera\".");
    if (video && QStandardPaths::findExecutable("ffmpeg").isEmpty())
        return refuse("Rendering a video needs ffmpeg, and there is none on PATH. Install ffmpeg, or render the "
                      "frames with --frames.");
    const QString folder = QFileInfo(output).absolutePath();
    const bool estimate = command.parser.isSet("estimate");
    if (!estimate && trace.passes && !frames && !video && sameSceneFile(output, passesPath))
        return refuse("The picture and its passes need different files.");
    if (!estimate && trace.passes && (frames || video ? framesOverwriteScene(passesPath, wanted, backend.filePath())
                                                     : sameSceneFile(passesPath, backend.filePath())))
        return refuse(QString("Save the passes to a file other than the scene %1.").arg(backend.fileName()));
    if (!estimate && (!QDir().mkpath(folder) || !QFileInfo(folder).isWritable()))
        return refuse("Can't write to " + folder + ".");
    const auto gpuMessage = [](const QString &detail) {
        return "Rendering needs a GPU, and Qt found no GPU renderer here"
               + (detail.isEmpty() ? QString(".") : " (" + detail.trimmed().chopped(detail.trimmed().endsWith('.') ? 1 : 0) + ").")
               + " Offscreen, Qt reaches the GPU through an X display (XWayland on a Wayland desktop), so "
                 "DISPLAY must be set, and QT_QUICK_BACKEND must not be software.";
    };
    const QString camera = objectName(backend, backend.activeCameraId());
    // Those the frames are seen through, in turn, when it cuts between them.
    const QVector<SceneObject> &stored = backend.storedObjects();
    // A camera asked for by name is the one, whatever the scene cuts to.
    const qsizetype cuts = cameraCuts(stored).size();
    const bool named = command.parser.isSet("camera"), cutting = cuts > 0 && !named;
    const QString cutsNote = !named || !cuts ? QString()
                                             : QString("Every frame is seen from %1, as --camera says; the scene's %2 between cameras %3 passed over.")
                                                   .arg(camera, cuts == 1 ? QString("cut") : QString("%1 cuts").arg(cuts), cuts == 1 ? "is" : "are");
    QStringList cameras = cutting ? QStringList() : QStringList{camera};
    for (int at : cutting ? wanted : QList<int>()) {
        const int row = cameraAt(stored, at);
        const QString name = row >= 0 ? objectName(backend, stored[row].id) : camera;
        if (!cameras.contains(name))
            cameras << name;
    }
    if (traced && !PathTrace::available())
        return refuse("This Omablend was built without Embree, which traced renders need; leave out --traced.");
    const bool inPart = region != wholePicture;
    const QSize pictureSize = regionSize(region, QSize(backend.renderWidth(), backend.renderHeight()));
    const double times = std::round(regionDetail(region) * 100) / 100;
    const QString partNote = !inPart ? QString() : QString(", the part %1 of the picture, %2 times as finely").arg(command.parser.value("region")).arg(times);
    // What the raster render's view is given (see RenderScene.qml). It keeps
    // what it was given last, so all of it is said each time.
    int mostDrawn = 0;
    bool coarseBends = false; // Of a traced one.
    double farthest = 0;
    const auto drawRaster = [&](OffscreenRenderer &renderer, SceneError::Kind *problem, QString *detail) {
        const QImage image = renderer.render(pictureSize, {{"region", region}, {"glowOff", false}, {"backdropOff", false}, {"exposureOffset", 0.0}}, problem, detail);
        mostDrawn = std::max(mostDrawn, renderer.moments()), farthest = std::max(farthest, renderer.farthest());
        return image;
    };
    trace.size = pictureSize;
    trace.background = backend.renderBackground();
    trace.transparent = backend.renderTransparent();
    trace.view = backend.renderSettings().view;
    trace.halo = backend.renderSettings().tracedHalo();
    trace.haloTimes = inPart ? regionDetail(region) : 1;
    trace.autoExposure = autoExposure;
    const QString layersNote = traced ? QString() : PathTrace::leftOutUntraced(backend.objects());
    // Of all that was drawn: a smear too long for the moments it is made of.
    const auto shutterNote = [&] {
        return !momentsLimited(farthest) ? QString()
                                         : QString("Motion blur: something goes %1 pixels while the shutter is open, too far for the %2 moments drawn at most, so a "
                                                   "small or sharp thing may show as several. --traced, a shorter shutter or a smaller picture has it even.")
                                               .arg(std::round(farthest))
                                               .arg(mostMoments);
    };
    // Why it took so long, and the way out. The JSON has it in numbers.
    const auto momentsLine = [&](bool several) {
        return mostDrawn == 0 ? QString()
                              : QString("Motion blur: %1 moments %2, as the scene's shutter is open for %3 of a frame. --shutter 0 leaves it out and is faster.")
                                    .arg(several ? QString("up to %1").arg(mostDrawn) : QString::number(mostDrawn), several ? "drawn for each frame" : "drawn and added up")
                                    .arg(backend.shutter());
    };
    const auto bendsNote = [&] {
        return coarseBends ? QString("What bends or grows here goes in fewer straight ways while the shutter is open than it should, as more would fill the memory: fewer strands, or a coarser mesh, would blur more smoothly.") : QString();
    };
    // A file from before the setting has a halo drawn and none traced, which
    // would else be found by laying the two beside each other.
    const auto haloNote = [&] {
        if (!traced || backend.renderSettings().halo)
            return QString();
        const QVector<SceneObject> objects = backend.objects();
        const bool glows = std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) {
            if (!object.visible || !object.hasMesh())
                return false;
            const WornMaterials worn = wornMaterials(object);
            return std::any_of(worn.list.cbegin(), worn.list.cend(), [](const WornMaterial &one) { return one.material.emission > 0; });
        });
        return glows ? QString("What glows has no halo here, as it has in a plain render: {\"op\": \"scene\", \"halo\": true} gives both one, and false neither.")
                     : QString();
    };
    const auto blurJson = [&] { return QJsonObject{{"shutter", backend.shutter()}, {"moments", mostDrawn}, {"pixels", std::round(farthest * 10) / 10}}; };
    // What the scene has no room for is missing from every picture.
    const QStringList roomless = leftOutForRoom(backend.storedObjects());
    // Of the frame that leaves out the most particles, of those drawn.
    QString fewerDrawn;
    qint64 mostLeftOut = 0;
    const auto countDrawn = [&] {
        qint64 left = 0;
        const QString note = traced ? QString() : ShownParticles::notAllDrawn(backend, &left);
        if (left > mostLeftOut)
            mostLeftOut = left, fewerDrawn = note + (frames || video ? QString(" That is at frame %1, which leaves out the most.").arg(backend.currentFrame()) : QString());
    };
    // How long it takes and what is left are for whoever waits, so on stderr.
    QElapsedTimer clock;
    clock.start();
    const auto now = [&] { return double(clock.nsecsElapsed()) / 1e9; };
    TraceTelling telling(frames || video ? int(wanted.size()) : 1, trace.samples, trace.seconds, trace.denoise && PathTrace::canDenoise());
    // The scene as it shows now, traced. sampled is told how many samples are done.
    const auto drawTraced = [&](const std::function<void(int)> &sampled) {
        const QVector<SceneObject> objects = backend.objects();
        SceneObject eye;
        int eyeRow = -1;
        for (int row = 0; row < objects.size(); ++row)
            if (objects[row].id == backend.activeCameraId())
                eye = objects[row], eyeRow = row;
        PathTrace::Eye from = PathTrace::Eye::of(eye, objects);
        PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(objects, backend.environment());
        PathTrace::addMotion(&copy, &from, stored, eyeRow, backend.currentFrame(), backend.shutter());
        coarseBends = coarseBends || copy.coarseBends;
        PathTrace::addParticles(&copy, stored, objects, backend.timing(), backend.currentFrame(), backend.shutter());
        if (trace.autoExposure && inPart) {
            // What suits the whole picture, or its parts would not go
            // together: a small one of it, quickly made, tells.
            PathTrace::Settings small = trace;
            small.size = QSize(backend.renderWidth(), backend.renderHeight()).scaled(320, 320, Qt::KeepAspectRatio).expandedTo({1, 1});
            small.samples = 16, small.seconds = 0, small.passes = false;
            trace.view.exposure = PathTrace::render(copy, from, small, {}).exposure;
            trace.autoExposure = false;
        }
        from.region = region;
        return PathTrace::render(copy, from, trace, [&](int done, int) {
            sampled(done);
            return true;
        });
    };
    const auto drawTold = [&] {
        telling.begins(now());
        const PathTrace::Result result = drawTraced([&](int done) {
            if (const QString line = telling.sampled(done, now()); !line.isEmpty())
                print(stderr, line);
        });
        telling.ends(now());
        return result;
    };

    if (estimate) {
        // A few samples of a few pictures, each all the way to the end, so that
        // making the scene ready and denoising are timed and not guessed.
        const PathTrace::Settings asked = trace;
        QList<int> tried;
        if (frames || video)
            for (int at : {first, wanted[wanted.size() / 2], last})
                tried << (tried.contains(at) ? QList<int>() : QList<int>{at});
        else
            tried << (one ? frame : backend.currentFrame());
        TraceCost cost;
        for (int at : std::as_const(tried)) {
            if (frames || video || one)
                backend.setCurrentFrame(at);
            trace = asked;
            trace.samples = PathTrace::maxSamples, trace.seconds = asked.seconds > 0 ? std::min(3.0, asked.seconds) : 3;
            const double begun = now();
            double from = -1, until = 0;
            int done = 0;
            const PathTrace::Result result = drawTraced([&](int samples) {
                until = now(), done = samples;
                from = from < 0 ? until : from;
            });
            if (result.image.isNull())
                return refuse(result.problem.isEmpty() ? QString("The render failed.") : result.problem);
            // Of one stopped by its time the last samples are always told.
            const double sample = done > 0 ? (until - from) / done : (now() - begun) / std::max(1, result.samples);
            cost.sample += sample / tried.size();
            cost.besides += std::max(0.0, now() - begun - sample * result.samples) / tried.size();
        }
        const int pictures = frames || video ? int(wanted.size()) : 1;
        const double each = cost.picture(asked.samples, asked.seconds), all = each * pictures;
        // What a limit in seconds leaves time for.
        const int samples = asked.seconds > 0 && cost.sample > 0 ? int(std::clamp(asked.seconds / cost.sample, 1.0, double(asked.samples))) : asked.samples;
        const auto rounded = [](double seconds) { return std::round(seconds * 100) / 100; };
        if (json) {
            QJsonArray from;
            for (int at : std::as_const(tried))
                from << at;
            print(QJsonObject{{"ok", true},
                              {"file", backend.filePath()},
                              {"estimate", QJsonObject{{"seconds", rounded(all)}, {"pictures", pictures}, {"eachPicture", rounded(each)}, {"samples", samples},
                                                       {"eachSample", cost.sample}, {"besides", rounded(cost.besides)}, {"fromFrames", from}}},
                              {"width", pictureSize.width()},
                              {"height", pictureSize.height()},
                              {"written", QJsonArray()}});
        } else {
            print(stdout, QString("About %1%2 at %3x%4 with %5 samples: an estimate from a few samples%6, with %7 a picture for all but the samples. Nothing is written.")
                              .arg(durationText(all), pictures > 1 ? QString(" for %1 pictures, %2 each,").arg(pictures).arg(durationText(each)) : QString())
                              .arg(pictureSize.width())
                              .arg(pictureSize.height())
                              .arg(samples)
                              .arg(tried.size() > 1 ? " of frames " + framesText(tried) : QString(), durationText(cost.besides)));
        }
        return 0;
    }

    // The exposure that suits the scene as it shows now, by the plain render:
    // a frame of drawing, several stops darker so that what is too bright in
    // the picture is still told apart, and with nothing that glows in it. The
    // number an option asks for is the whole picture's, so that its parts go
    // together; the one that is advised is for what was drawn.
    const auto exposureThatSuits = [&](OffscreenRenderer &renderer, const QRectF &part) {
        PictureView darker = backend.renderSettings().view;
        const double measured = -4;
        // Of the frame as it stands: what is blurred is as bright.
        const double open = backend.shutter();
        backend.setShutter(0);
        SceneError::Kind problem = SceneError::None;
        QString detail;
        const QImage image = renderer.render(regionSize(part, QSize(backend.renderWidth(), backend.renderHeight())),
                                             {{"region", part}, {"glowOff", true}, {"backdropOff", true}, {"exposureOffset", measured - darker.exposure}},
                                             &problem, &detail);
        backend.setShutter(open);
        darker.exposure = measured;
        return bestExposure(lightIn(image, backend.renderBackground(), backend.renderTransparent(), darker), darker);
    };
    // What lights the picture besides the dim image all round.
    const auto lightsNow = [&] {
        const Environment environment = backend.environment();
        const bool studio = environment.isStudio() || !EnvironmentFile::imageProblem(environment).isEmpty();
        QStringList lights;
        if (backend.sceneLit() || (studio && !backend.studioKey()))
            lights << "scene";
        if (!studio)
            lights << environment.kind;
        else if (backend.studioKey())
            lights << "studio";
        return lights;
    };

    if (frames || video) {
        // The frames one by one through one offscreen window, written as
        // AnimationRender writes the window's.
        OffscreenRenderer renderer(&backend);
        AnimationRender animation(&backend);
        animation.setKeepFrames(command.parser.isSet("keep-frames"));
        animation.setPictureSize(pictureSize);
        const int total = int(wanted.size());
        QStringList passesWritten;
        QObject::connect(&animation, &AnimationRender::frameRequested, &animation, [&](int at) {
            SceneError::Kind problem = SceneError::None;
            QString detail;
            QImage image;
            if (traced) {
                const PathTrace::Result result = drawTold();
                // The first frame's serves for all, or the picture would
                // pulse as things move.
                trace.view.exposure = result.exposure;
                trace.autoExposure = false;
                image = result.image;
                detail = result.problem;
                const QString beside = framePath(passesPath, at);
                if (trace.passes && !image.isNull()) {
                    if (ExrFile::write(beside, result.passes.toImage(), &detail)) {
                        passesWritten << QFileInfo(beside).absoluteFilePath();
                    } else {
                        detail = "Could not write " + beside + ": " + detail;
                        image = QImage();
                    }
                }
            } else {
                if (autoExposure && at == first)
                    backend.setPictureView({{"exposure", exposureThatSuits(renderer, wholePicture)}});
                image = drawRaster(renderer, &problem, &detail);
                countDrawn();
            }
            if (image.isNull()) {
                animation.failFrame(at, problem == SceneError::RenderNeedsGpu ? AnimationRender::NeedsGpu
                                                                              : AnimationRender::RenderFailed,
                                    detail);
                return;
            }
            animation.submitFrame(at, QVariant::fromValue(image));
            const int done = int(wanted.indexOf(at)) + 1;
            print(stderr, QString("Rendered frame %1 (%2 of %3)").arg(at).arg(done).arg(total)
                              + (traced && done < total ? QString(", about %1 left").arg(durationText(telling.left(now()))) : QString()));
        });
        QObject::connect(&animation, &AnimationRender::encodingChanged, &animation, [&] {
            if (animation.encoding())
                print(stderr, QString("Encoding %1 frames at %2 fps").arg(total).arg(backend.timing().fps));
        });
        QEventLoop loop;
        bool ok = false;
        QObject::connect(&animation, &AnimationRender::finished, &loop, [&](bool done) {
            ok = done;
            loop.quit();
        });
        if (!(video ? animation.start(AnimationRender::Video, output, first, last) : animation.startFrames(output, wanted))) {
            if (animation.problem() == AnimationRender::SaveFailed)
                return refuse("Could not save the frames: " + animation.problemDetail());
            return refuse(animation.error());
        }
        loop.exec();
        if (!ok) {
            // The run's own pictures are gone by now, and these go with them.
            for (const QString &path : std::as_const(passesWritten))
                QFile::remove(path);
            switch (animation.problem()) {
            case AnimationRender::NeedsGpu: return refuse(gpuMessage(animation.problemDetail()));
            case AnimationRender::RenderFailed:
                return refuse(animation.error() + (animation.problemDetail().isEmpty() ? QString() : " " + animation.problemDetail().trimmed()));
            default: return refuse(animation.error());
            }
        }
        const QStringList written = animation.writtenFiles() + passesWritten;
        const QSize size = pictureSize;
        if (json) {
            QJsonObject result{{"ok", true},
                               {"file", backend.filePath()},
                               {"first", first},
                               {"last", last},
                               {"frames", total},
                               {"fps", backend.timing().fps},
                               {"width", size.width()},
                               {"height", size.height()},
                               {"camera", camera},
                               {"lights", lightsNow().join(" and ")},
                               {"exposure", QJsonObject{{"stops", traced ? trace.view.exposure : backend.renderSettings().view.exposure}}},
                               {"written", QJsonArray::fromStringList(written)}};
            // Those of a list or a step, which the ends don't tell.
            if (last - first + 1 != total) {
                QJsonArray list;
                for (int at : std::as_const(wanted))
                    list << at;
                result.insert("rendered", list);
            }
            if (!cutsNote.isEmpty())
                result.insert("cutsPassedOver", int(cuts));
            if (cameras.size() > 1)
                result.insert("cameras", QJsonArray::fromStringList(cameras));
            if (video)
                result.insert("mp4", QFileInfo(output).absoluteFilePath());
            else
                result.insert("pattern", QFileInfo(output).absoluteFilePath());
            if (trace.passes)
                result.insert("passes", QJsonArray::fromStringList(passesWritten));
            if (mostDrawn > 0)
                result.insert("motionBlur", blurJson());
            QJsonArray warnings;
            for (const QString &note : QStringList{layersNote, shutterNote(), bendsNote(), haloNote(), fewerDrawn} + roomless)
                if (!note.isEmpty())
                    warnings << note;
            if (!warnings.isEmpty())
                result.insert("warnings", warnings);
            if (inPart) {
                result.insert("region", regionJson(region));
                result.insert("detail", times);
            }
            print(result);
        } else if (video) {
            print(stdout, QString("Rendered frames %1-%2 from %3 at %4x%5 to %6 at %7 fps%8")
                              .arg(first)
                              .arg(last)
                              .arg(cameras.join(", then "))
                              .arg(size.width())
                              .arg(size.height())
                              .arg(output)
                              .arg(backend.timing().fps)
                              .arg(animation.keepFrames() ? QString(", keeping its frames as %1 to %2")
                                                                .arg(framePath(QFileInfo(output).dir().filePath(QFileInfo(output).completeBaseName() + ".png"), first),
                                                                     framePath(QFileInfo(output).dir().filePath(QFileInfo(output).completeBaseName() + ".png"), last))
                                                          : QString()));
        } else {
            print(stdout, QString("Rendered frame%1 %2 from %3 at %4x%5 to %6%7")
                              .arg(total == 1 ? "" : "s", framesText(wanted), cameras.join(", then "))
                              .arg(size.width())
                              .arg(size.height())
                              .arg(framePath(output, first), total == 1 ? QString() : " to " + framePath(output, last)));
        }
        if (!json && trace.passes)
            print(stdout, QString("Passes: %1 to %2").arg(framePath(passesPath, first), framePath(passesPath, last)));
        for (const QString &note : QStringList{partNote.isEmpty() ? QString() : partNote.mid(2, 1).toUpper() + partNote.mid(3) + ".", cutsNote, layersNote, momentsLine(true), shutterNote(), bendsNote(), haloNote(), fewerDrawn} + roomless)
            if (!json && !note.isEmpty())
                print(stdout, note);
        return 0;
    }

    if (one)
        backend.setCurrentFrame(frame);
    // Which may lie past a cut.
    const QString seenFrom = objectName(backend, backend.activeCameraId());
    SceneError::Kind problem = SceneError::None;
    QString detail;
    // The environment's light is baked first (or found in the cache), so a
    // file that can't be read is known before the render falls back to the
    // studio for it.
    const Environment environment = backend.environment();
    QString imageProblem;
    if (!environment.isStudio())
        EnvironmentProbe::bakedFile(environment.kind, environment.image, environment.sunHeight, &imageProblem);
    OffscreenRenderer renderer(&backend);
    PathTrace::Result tracedResult;
    QImage image;
    if (traced) {
        tracedResult = drawTold();
        image = tracedResult.image;
        detail = tracedResult.problem;
        trace.view.exposure = tracedResult.exposure;
    } else {
        if (autoExposure)
            backend.setPictureView({{"exposure", exposureThatSuits(renderer, wholePicture)}});
        image = drawRaster(renderer, &problem, &detail);
        countDrawn();
        trace.view = backend.renderSettings().view;
    }
    if (problem == SceneError::RenderNeedsGpu)
        return refuse(gpuMessage(detail));
    if (image.isNull()) {
        backend.setRenderError(problem == SceneError::None ? SceneError::RenderFailed : problem);
        return refuse(detail.isEmpty() ? backend.error() : backend.error() + " " + detail.trimmed());
    }
    if (!backend.saveRender(image, output))
        return refuse(backend.error());
    if (trace.passes && !ExrFile::write(passesPath, tracedResult.passes.toImage(), &detail))
        return refuse("Could not write " + passesPath + ": " + detail);
    // What glows is meant to be bright: where the scene has any, the frame
    // is drawn once more with no emission (a frame of drawing, the window
    // kept), so the exposure can leave it out.
    QImage withoutGlow;
    bool glows = false;
    for (const SceneObject &object : backend.objects())
        glows = glows || (object.hasMesh() && object.visible && object.material.emission > 0);
    // An environment shown behind the scene is background too: that second
    // frame is drawn with the plain background instead, which tells it from
    // the scene, so a bright sky is never counted as blown out.
    const bool backdrop = environment.visible && !backend.renderTransparent();
    if (traced)
        withoutGlow = tracedResult.withoutGlow;
    else if (glows || backdrop)
        withoutGlow = renderer.render(image.size(), {{"glowOff", glows}, {"backdropOff", backdrop}}, &problem, &detail);
    Exposure exposure = measureExposure(image, backend.renderBackground(), backend.renderTransparent(), withoutGlow);
    exposure.glowLeftOut = glows;
    exposure.stops = trace.view.exposure;
    // What would suit it, when it isn't right: a picture that is too bright
    // doesn't say by how much, so it is measured once more.
    if (exposure.verdict() != "ok" && exposure.counted > 0)
        exposure.better = traced                                  ? tracedResult.bestExposure
                          : exposure.verdict() == "too bright"    ? exposureThatSuits(renderer, region)
                                                                  : bestExposure(lightIn(image, backend.renderBackground(), backend.renderTransparent(), trace.view, withoutGlow), trace.view);
    const QString environmentNote = imageProblem.isEmpty()
                                      ? QString()
                                      : QString("Environment: the image %1 is %2, so the studio lit the scene in its place.")
                                            .arg(environment.image, imageProblem);
    // A plain render can only guess at the light in a room.
    const double reaches = traced ? 1 : backend.roomLight().value("reaches").toDouble();
    const QString roomNote = reaches >= RoomLight::open
                                 ? QString()
                                 : QString("Indoors: %1% of the light from all around reaches what the camera sees, so it is dimmed to about "
                                           "that and evenly. For how the light really falls, preview with --traced --seconds 5 --size 640x360.")
                                       .arg(std::round(reaches * 100));
    if (json) {
        QJsonObject result{{"ok", true},
                           {"file", backend.filePath()},
                           {"png", QFileInfo(output).absoluteFilePath()},
                           {"width", image.width()},
                           {"height", image.height()},
                           {"camera", seenFrom},
                           {"lights", lightsNow().join(" and ")},
                           {"written", QJsonArray{QFileInfo(output).absoluteFilePath()}},
                           {"exposure", exposure.toJson()}};
        if (traced) {
            QJsonObject how{{"samples", tracedResult.samples},
                            {"seconds", std::round(tracedResult.seconds * 10) / 10},
                            {"noise", std::round(tracedResult.noise * 10000) / 10000},
                            {"denoised", tracedResult.denoised}};
            if (backend.shutter() > 0)
                how.insert("shutter", backend.shutter());
            result.insert("traced", how);
        }
        if (mostDrawn > 0)
            result.insert("motionBlur", blurJson());
        if (trace.passes) {
            const QString exr = QFileInfo(passesPath).absoluteFilePath();
            QJsonObject passes = tracedResult.passes.toJson();
            passes.insert("exr", exr);
            result.insert("passes", passes);
            result.insert("written", QJsonArray{QFileInfo(output).absoluteFilePath(), exr});
        }
        if (!roomNote.isEmpty())
            result.insert("indoors", QJsonObject{{"reaches", std::round(reaches * 1000) / 1000}});
        if (one)
            result.insert("frame", frame);
        if (!cutsNote.isEmpty())
            result.insert("cutsPassedOver", int(cuts));
        if (inPart) {
            result.insert("region", regionJson(region));
            result.insert("detail", times);
        }
        if (environment != Environment())
            result.insert("environment", EnvironmentFile::describe(environment));
        QJsonArray warnings;
        for (const QString &note : QStringList{environmentNote, roomNote, layersNote, shutterNote(), bendsNote(), haloNote(), fewerDrawn} + roomless)
            if (!note.isEmpty())
                warnings << note;
        if (!warnings.isEmpty())
            result.insert("warnings", warnings);
        print(result);
    } else {
        print(stdout, QString("Rendered %1 from %2 at %3x%4%5")
                          .arg(output, seenFrom)
                          .arg(image.width())
                          .arg(image.height())
                          .arg((one ? QString(", frame %1").arg(frame) : QString()) + partNote));
        if (traced)
            print(stdout, QString("Traced: %1 samples in %2 s, grain %3%%4")
                              .arg(tracedResult.samples)
                              .arg(tracedResult.seconds, 0, 'f', 1)
                              .arg(tracedResult.noise * 100, 0, 'f', 2)
                              .arg(tracedResult.denoised ? " before it was cleaned" : ""));
        if (trace.passes)
            print(stdout, QString("Passes: %1, with %2 in view; omablend pixel %1 X,Y says what is at a pixel")
                              .arg(passesPath, objectCount(int(tracedResult.passes.objects.size()))));
        print(stdout, exposure.line());
        if (const QString advice = exposure.advice(); !advice.isEmpty())
            print(stdout, advice);
        if (!environmentNote.isEmpty())
            print(stdout, environmentNote);
        if (!roomNote.isEmpty())
            print(stdout, roomNote);
        if (!cutsNote.isEmpty())
            print(stdout, cutsNote);
        if (!layersNote.isEmpty())
            print(stdout, layersNote);
        for (const QString &note : {momentsLine(false), shutterNote()})
            if (!note.isEmpty())
                print(stdout, note);
        if (const QString note = haloNote(); !note.isEmpty())
            print(stdout, note);
        if (!fewerDrawn.isEmpty())
            print(stdout, fewerDrawn);
        for (const QString &one : roomless)
            print(stdout, one);
    }
    return 0;
}

// The skill is read whole at the start of every task, so it is kept short, and
// what only some tasks need is printed from here.
int guide(const QStringList &arguments) {
    Command command("guide", "Print topics of the guide that the skill leaves out, or with none say what topics there are.");
    command.parser.addPositionalArgument("topic", "One or more topics, or all", "[<topic>...]");
    int failed = 0;
    if (!takeCommandArguments(command.parser, arguments, &failed))
        return failed;
    QStringList topics;
    for (const QString &name : QDir(":/guide").entryList(QDir::Files, QDir::Name))
        topics << name.chopped(3);
    QStringList wanted = command.parser.positionalArguments().mid(1);
    if (wanted.isEmpty()) {
        for (const QString &topic : std::as_const(topics)) {
            QFile file(":/guide/" + topic + ".md");
            if (file.open(QIODevice::ReadOnly))
                print(stdout, topic.leftJustified(12) + QString::fromUtf8(file.readLine()).mid(2).trimmed());
        }
        return 0;
    }
    if (wanted == QStringList{"all"})
        wanted = topics;
    // A word for what a topic is about finds it, and one that finds none doesn't keep
    // back the others, which would have to be asked for again.
    static const QHash<QString, QString> about{
        {"cloth", "physics"}, {"drape", "physics"}, {"simulate", "physics"}, {"simulation", "physics"}, {"fabric", "physics"}, {"fur", "hair"}, {"grass", "hair"},
        {"camera", "lights"}, {"cameras", "lights"}, {"light", "lights"}, {"lighting", "lights"}, {"texture", "materials"}, {"textures", "materials"}, {"material", "materials"},
        {"uv", "modifiers"}, {"modifier", "modifiers"}, {"boolean", "operations"}, {"edit", "operations"}, {"collections", "operations"}, {"mesh", "file"}, {"format", "file"}, {"check", "file"}, {"json", "file"},
        {"bones", "characters"}, {"skin", "characters"}, {"rig", "characters"}, {"rigging", "characters"}, {"walk", "characters"}, {"pose", "characters"}, {"keys", "animation"}, {"key", "animation"}, {"motion", "animation"},
        {"formula", "formulas"}, {"drive", "formulas"}, {"recipe", "recipes"}, {"environment", "picture"}, {"sky", "picture"}, {"exposure", "picture"}, {"video", "render"}, {"traced", "render"}, {"variant", "variants"}};
    QStringList unknown;
    for (QString &topic : wanted) {
        if (topics.contains(topic))
            continue;
        if (const QString meant = about.value(topic.toLower()); !meant.isEmpty())
            topic = meant;
        else
            unknown << QString("There is no topic \"%1\".").arg(topic);
    }
    wanted.removeDuplicates();
    wanted.removeIf([&](const QString &topic) { return !topics.contains(topic); });
    for (qsizetype i = 0; i < wanted.size(); ++i) {
        QFile file(":/guide/" + wanted[i] + ".md");
        if (!file.open(QIODevice::ReadOnly))
            return fail("This build of omablend has no guide bundled.");
        fputs((i ? "\n" : "") + file.readAll(), stdout);
    }
    fflush(stdout);
    return unknown.isEmpty() ? 0 : fail(QString("%1 There are: %2.").arg(unknown.join(" "), topics.join(", ")));
}

// As Hype does: one shared copy, linked into Claude Code, found directly by Codex.
int skill(const QStringList &arguments) {
    Command command("skill", "Print the agent skill, or install it for your coding agents with: skill install.");
    command.parser.addPositionalArgument("install", "Copy to ~/.agents/skills/omablend and link into ~/.claude/skills",
                                         "[install]");
    int failed = 0;
    if (!takeCommandArguments(command.parser, arguments, &failed))
        return failed;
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

// A bare word that names no file is a command mistyped, not a scene: a scene
// that isn't there yet has an ending or a folder.
bool isMistyped(const QString &word) {
    return !word.isEmpty() && !word.startsWith('-') && word != "open" && !commands.contains(word) && !word.contains('.') && !word.contains('/')
        && !QFileInfo::exists(word);
}
} // namespace

int commandFailed(const QStringList &arguments, const QString &message) {
    // The same words as stderr, so a script that asked for JSON and one that
    // didn't are told the same thing. process() used to exit before this could.
    if (arguments.contains(QStringLiteral("--json")))
        fprintf(stdout, "%s",
                QJsonDocument(QJsonObject{{QStringLiteral("ok"), false}, {QStringLiteral("error"), message}}).toJson().constData());
    fprintf(stderr, "%s\n", qPrintable(message));
    return 1;
}

bool takeCommandArguments(QCommandLineParser &parser, const QStringList &arguments, int *failed) {
    if (!parser.parse(arguments)) {
        *failed = commandFailed(arguments, parser.errorText());
        return false;
    }
    // Parse already succeeded, so this only honours --help and --version, which exit.
    parser.process(arguments);
    return true;
}

bool wantsWindow(const QStringList &arguments) {
    if (!arguments.isEmpty() && (commands.contains(arguments.first()) || isMistyped(arguments.first())))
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
    if (command == "bake")
        return bakeCommand(arguments);
    if (command == "check")
        return check(arguments);
    if (command == "describe")
        return describeCommand(arguments);
    if (command == "diff")
        return diffCommand(arguments);
    if (command == "edit")
        return editCommand(arguments);
    if (command == "look")
        return lookCommand(arguments);
    if (command == "match")
        return matchCommand(arguments);
    if (command == "export")
        return exportScene(arguments);
    if (command == "import")
        return importModel(arguments);
    if (command == "pixel")
        return pixelCommand(arguments);
    if (command == "render")
        return render(arguments);
    if (command == "session")
        return sessionCommand(arguments);
    if (command == "guide")
        return guide(arguments);
    if (command == "skill")
        return skill(arguments);
    if (command == "recipe")
        return recipeCommand(arguments);
    if (command == "variant")
        return variantCommand(arguments);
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
            return commandFailed(arguments, "Unknown option " + argument + ".\n\n" + usage());
    }
    if (isMistyped(command))
        return commandFailed(arguments, QString("There is no command \"%1\", and no file of that name.\n\n").arg(command) + usage());
    return commandFailed(arguments, "Open one scene at a time.\n\n" + usage());
}
