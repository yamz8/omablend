#include "sceneops.h"
#include "scenediff.h"
#include "sceneindex.h"

#include <QColor>
#include <QFileInfo>
#include <QHash>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QSet>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <optional>
#include <utility>

#include "agentcommands.h"
#include "attributejson.h"
#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "environment.h"
#include "depthoffield.h"
#include "builtinimages.h"
#include "lightlevel.h"
#include "picking.h"
#include "shownscene.h"
#include "modelling.h"
#include "shapeops.h"

// The operations are described once, in a table of each one's fields with
// their types and ranges: the shape check reads it, and so do the help and
// the reference, so what is accepted and what is said to be never drift
// apart. What depends on the scene (references, which kind of object a
// field fits, keys) is checked as each operation is applied.

namespace {

enum class Type {
    Ref,          // An object: its place in the list or its name.
    Refs,         // A list of those.
    RefOrNull,    // An object, or null for none.
    Group,        // A collection: its name, its path or "#id".
    GroupOrNull,
    Vec3,         // [x, y, z]
    Scale,        // A number for all three axes, or [x, y, z].
    Number,       // A number in [min, max].
    Whole,        // A whole number in [min, max].
    Bool,
    True,         // true, or left out.
    Text,         // A string that isn't blank.
    Color,        // "#rrggbb", or [r, g, b] from 0 to 1.
    Kind,
    Shading,
    Channel,
    Ease,
    Mesh,
    Target,       // [x, y, z] or an object.
    Focus,        // A distance, [x, y, z], a name, or {"object": index or name}.
    Modifiers,    // A list of modifiers to add.
    Keys,         // A list of {"frame", "value", "ease"}.
    Value,        // A key's value: its shape is the channel's.
    Frames,       // A list of frames.
    ModifierType,
    Axes,         // [bool, bool, bool]
    Index,        // A whole number, counting from the end when negative.
    Environment,  // The scene's environment as the file has it, or null.
    Texture,      // A texture field as the file has it, or null for none.
    Points2,      // [[x, y], ...], at least min of them.
    Points3,      // [[x, y, z], ...], at least min of them.
    Outlines,     // A list of those, for holes.
    Sizes,        // [number, ...], none below 0.
    Faces,        // A side's name, or a list of face numbers.
    Edges,        // "sharp", a side's name, or a list of [a, b].
    Share,        // mesh, material or both.
    Combine,      // union, difference or intersection.
    AttributeOn,  // point, edge, face or corner.
    AttributeType,
    Values,       // An attribute's values, checked with its type and mesh.
    Points,       // A list of vertex numbers.
};

struct Field {
    QString name;
    Type type;
    double min = 0, max = 0;
    QString help;
};

struct OpSpec {
    QString name;
    QString summary;
    QVector<Field> fields;
    QString example;
};

const double lastFrame = Timing::maxFrame;
// The most copies one operation makes.
constexpr int maxCopies = 10000;

Field objectField() { return {"object", Type::Ref, 0, 0, "the object, by index or name"}; }
Field objectsField() { return {"objects", Type::Refs, 0, 0, "several objects, instead of object; {\"collection\": name} in the list is all in a collection"}; }

// The fields of an object's look, shared by add and set.
QVector<Field> lookFields() {
    return {
        {"color", Type::Color, 0, 0, "a mesh's or a light's colour"},
        {"metallic", Type::Number, 0, 1, "mesh; default 0"},
        {"roughness", Type::Number, 0, 1, "mesh; default 0.6"},
        {"emission", Type::Number, 0, SurfaceMaterial::maxEmission, "mesh; glow in its own colour, default 0"},
        {"transmission", Type::Number, 0, 1, "mesh; 1 is clear glass tinted by its colour, default 0; use a low roughness"},
        {"ior", Type::Number, SurfaceMaterial::minIor, SurfaceMaterial::maxIor, "mesh; how strongly glass bends light: water 1.33, glass 1.5 (default), diamond 2.4"},
        {"shading", Type::Shading, 0, 0, "mesh; default auto"},
        {"texture", Type::Texture, 0, 0,
         "mesh: an image on it, {\"image\": \"builtin:wood\" or a path, \"normal\", \"roughness\", \"size\", \"rotation\"}; "
         "null removes it"},
        {"visible", Type::Bool, 0, 0, "default true"},
        {"strength", Type::Number, 0, maxStrength, "light; sun default 1, point and spot 4"},
        {"brightness", Type::Number, 0, 20,
         "light, instead of strength: the light it gives where it looks (1 turns a white surface facing it white); "
         "a point or spot needs lookAt in the same operation"},
        {"angle", Type::Number, minSpotAngle, maxSpotAngle, "spot light's cone in degrees, default 45"},
        {"shadows", Type::Bool, 0, 0, "light; default true"},
        {"fov", Type::Number, minFieldOfView, maxFieldOfView, "camera's vertical field of view, default 50"},
        {"active", Type::True, 0, 0, "camera: the one renders come from"},
        {"focus", Type::Focus, minFocus, maxFocus,
         "camera: the distance along its view that is sharp; a point or an object is turned into its distance"},
        {"blur", Type::Number, 0, maxBlur,
         "camera: the lens's width in scene units, 0 off (default); 0.5 blurs a product shot's background at 5 units, 1 strongly"},
        {"lookAt", Type::Target, 0, 0, "turn to face a point or an object's centre (-Z forward, no roll)"},
        {"restOn", Type::Ref, 0, 0, "mesh: move along Y so its bottom touches the top of this object"},
        {"onFloor", Type::True, 0, 0, "mesh: move along Y so its bottom touches y = 0"},
    };
}

const QVector<OpSpec> &specs() {
    static const QVector<OpSpec> list = [] {
        QVector<OpSpec> ops;
        QVector<Field> add{
            {"kind", Type::Kind, 0, 0, "required"},
            {"name", Type::Text, 0, 0, "default: the kind's name, numbered"},
            {"position", Type::Vec3, 0, 0, "default [0, 0, 0]; lights and cameras as the window places them"},
            {"rotation", Type::Vec3, 0, 0, "degrees, Euler X Y Z"},
            {"scale", Type::Scale, 0, 0, "mesh; one number or [x, y, z]"},
        };
        add += lookFields();
        add += {
            {"parent", Type::Ref, 0, 0, "link it to a parent"},
            {"collection", Type::Group, 0, 0, "the collection it goes in"},
            {"mesh", Type::Mesh, 0, 0, "kind mesh: {\"vertices\": [[x,y,z], ...], \"faces\": [[0,1,2,3], ...]}"},
            {"modifiers", Type::Modifiers, 0, 0, "[{\"type\": \"array\", \"count\": 2, \"offset\": [x,y,z]}, ...] as modifier takes them"},
        };
        ops << OpSpec{"add", "Add an object; later operations can name it.", add,
                      "{\"op\": \"add\", \"kind\": \"cube\", \"name\": \"Top\", \"position\": [0, 1, 0], "
                      "\"scale\": [2.4, 0.08, 1.4], \"color\": \"#8b5a2b\"}"};

        // The operations that make a shape take what add does as well.
        const auto making = [&add](QVector<Field> own) {
            for (const Field &field : std::as_const(add))
                if (field.name != "kind" && field.name != "mesh")
                    own << field;
            return own;
        };
        ops << OpSpec{"lathe", "Add a solid made by turning a profile about the Y axis: vases, bottles, bowls, knobs, wheels.",
                      making({{"profile", Type::Points2, 2, 0, "required: [radius, height] from one end to the other; radius 0 is on the axis"},
                              {"segments", Type::Whole, 3, maxLatheSegments, "around; default 32"},
                              {"degrees", Type::Number, 1, 360, "default 360, all the way round"}}),
                      "{\"op\": \"lathe\", \"name\": \"Vase\", \"profile\": [[0, 0], [0.3, 0], [0.45, 0.4], [0.2, 0.9], [0.26, 1]], \"color\": \"#3a6ea5\"}"};
        ops << OpSpec{"extrude", "Add a solid made by giving a flat outline depth: letters, brackets, gears, walls with windows.",
                      making({{"outline", Type::Points2, 3, 0, "required: [x, y] round the shape, seen from the front"},
                              {"holes", Type::Outlines, 0, 0, "outlines cut through it"},
                              {"depth", Type::Number, 0.0001, 10000, "along Z, half to each side; default 1"}}),
                      "{\"op\": \"extrude\", \"name\": \"Wall\", \"outline\": [[-2, 0], [2, 0], [2, 2.5], [-2, 2.5]], "
                      "\"holes\": [[[-0.5, 1], [0.5, 1], [0.5, 2], [-0.5, 2]]], \"depth\": 0.2}"};
        ops << OpSpec{"sweep", "Add a solid made by drawing a section along a path: pipes, cables, rails, frames, handles.",
                      making({{"path", Type::Points3, 2, 0, "required: the points it goes through"},
                              {"radius", Type::Number, 0.0001, 10000, "a round section; or give profile"},
                              {"profile", Type::Points2, 3, 0, "the section's outline, [x, y] across the path"},
                              {"segments", Type::Whole, 3, 128, "round a radius; default 16"},
                              {"closed", Type::Bool, 0, 0, "join the end to the start; default false"},
                              {"twist", Type::Number, -36000, 36000, "degrees over the whole path"},
                              {"scales", Type::Sizes, 0, 0, "the section's size: [throughout], [start, end], or one a point"}}),
                      "{\"op\": \"sweep\", \"name\": \"Pipe\", \"radius\": 0.05, \"path\": [[0, 0, 0], [0, 1, 0], [1, 1, 0]]}"};
        ops << OpSpec{"import", "Add what a glTF (.glb, .gltf) or OBJ file holds.",
                      {{"file", Type::Text, 0, 0, "required: a local path, relative to the scene's folder"},
                       {"name", Type::Text, 0, 0, "the object's; with several, each one's own name follows it"},
                       {"position", Type::Vec3, 0, 0, "where the file's origin goes, default [0, 0, 0]"},
                       {"rotation", Type::Vec3, 0, 0, "degrees, about the file's origin"},
                       {"scale", Type::Number, 0.000001, 1000000, "default 1; a file in millimetres is 0.001"},
                       {"parent", Type::Ref, 0, 0, "link all of them to a parent"},
                       {"collection", Type::Group, 0, 0, "the collection they go in"}},
                      "{\"op\": \"import\", \"file\": \"chair.glb\", \"position\": [1, 0, 0]}"};
        ops << OpSpec{"bevel", "Cut edges back, flat or rounded; a little of it makes hard shapes look real.",
                      {objectField(), objectsField(),
                       {"width", Type::Number, 0.00001, 10000, "in scene units, whatever the object's scale; default 0.05"},
                       {"segments", Type::Whole, 1, maxBevelSegments, "1 is flat (default), 3 or more rounds"},
                       {"edges", Type::Edges, 0, 0, "default sharp: where faces meet at over 30 degrees; a side takes the sharp edges round it"}},
                      "{\"op\": \"bevel\", \"object\": \"Top\", \"width\": 0.02, \"segments\": 3}"};
        ops << OpSpec{"inset", "Draw a border inside faces, to extrude or to frame.",
                      {objectField(), objectsField(),
                       {"faces", Type::Faces, 0, 0, "default top; a side is the scene's, +Z the front"},
                       {"amount", Type::Number, 0.00001, 10000, "required: how far in, in scene units"}},
                      "{\"op\": \"inset\", \"object\": \"Box\", \"faces\": \"top\", \"amount\": 0.1}"};
        ops << OpSpec{"extrudeFaces", "Push faces out along the way they face, or in: after inset, a recess or a raised panel.",
                      {objectField(), objectsField(),
                       {"faces", Type::Faces, 0, 0, "default top; inset and extrudeFaces leave the faces' numbers as they were"},
                       {"amount", Type::Number, -10000, 10000, "required: out, or in when below 0, in scene units"}},
                      "{\"op\": \"extrudeFaces\", \"object\": \"Box\", \"faces\": \"top\", \"amount\": -0.3}"};
        ops << OpSpec{"boolean", "Cut a solid by others, join them into it, or keep what they share.",
                      {objectField(),
                       {"with", Type::Refs, 0, 0, "required: the other objects, as a list; they are removed unless keep is given"},
                       {"how", Type::Combine, 0, 0, "default difference: object with the others cut out of it"},
                       {"keep", Type::Bool, 0, 0, "leave the other objects in the scene; default false"},
                       {"live", Type::Bool, 0, 0,
                        "stay editable: a boolean modifier for each of the others, which stay in the scene undrawn (drawn with keep) and "
                        "linked to object; move or change one and the cut follows; default false"}},
                      "{\"op\": \"boolean\", \"object\": \"Wall\", \"with\": [\"Window\", \"Door\"], \"live\": true}"};

        ops << OpSpec{"attribute",
                      "Keep a named value on a mesh's points, edges, faces or corners; edits and modifiers carry it along. "
                      "\"uv\", a vector2 on corners, is where a texture lies.",
                      {objectField(), objectsField(),
                       {"name", Type::Text, 0, 0, "required"},
                       {"on", Type::AttributeOn, 0, 0, "needed to make one; a corner is one face's hold on a point"},
                       {"type", Type::AttributeType, 0, 0, "needed to make one; a color is [r, g, b, a]"},
                       {"value", Type::Value, 0, 0, "one value for all of faces, edges or points, or for the whole mesh when none is given"},
                       {"values", Type::Values, 0, 0, "instead of value: one for each point or face, or each face's corners in turn; on edges, one for each of edges"},
                       {"faces", Type::Faces, 0, 0, "with value: only these, or their corners, points or edges"},
                       {"edges", Type::Edges, 0, 0, "on edges: which"},
                       {"points", Type::Points, 0, 0, "on points, with value: which"},
                       {"remove", Type::True, 0, 0, "remove it"}},
                      "{\"op\": \"attribute\", \"object\": \"Box\", \"name\": \"paint\", \"on\": \"face\", \"type\": \"color\", "
                      "\"faces\": \"top\", \"value\": [1, 0, 0, 1]}"};

        ops << OpSpec{"unwrap",
                      "Lay a mesh out flat for a texture, as its \"uv\": parted along edges marked in the flag attribute \"seam\", "
                      "and where its faces turn away from one another.",
                      {objectField(), objectsField(),
                       {"angle", Type::Number, 1, 80, "how far faces may lean from their island's direction, default 66; more makes fewer islands, stretched more"},
                       {"margin", Type::Number, 0, 0.2, "the space between islands as a part of the image's side, default 0.01"}},
                      "{\"op\": \"unwrap\", \"object\": \"Vase\"}"};

        QVector<Field> set{
            objectField(), objectsField(),
            {"frame", Type::Whole, Timing::minFrame, lastFrame, "set keys at this frame (only on channels with keys)"},
            {"rest", Type::True, 0, 0, "set the value under the keys instead"},
            {"position", Type::Vec3, 0, 0, ""},
            {"rotation", Type::Vec3, 0, 0, "degrees"},
            {"scale", Type::Scale, 0, 0, "mesh"},
            {"move", Type::Vec3, 0, 0, "add to position"},
            {"rotate", Type::Vec3, 0, 0, "add to rotation, degrees"},
            {"scaleBy", Type::Scale, 0, 0, "multiply scale"},
        };
        set += lookFields();
        set += {
            {"name", Type::Text, 0, 0, "one object only"},
            {"parent", Type::RefOrNull, 0, 0, "link to a parent, or null to unlink"},
            {"collection", Type::GroupOrNull, 0, 0, "put in a collection, or null to take out"},
        };
        ops << OpSpec{"set", "Change objects; move, rotate and scaleBy are relative.", set,
                      "{\"op\": \"set\", \"objects\": [\"Leg\", 3], \"move\": [0, 0.5, 0], \"color\": \"#333333\"}"};

        ops << OpSpec{"remove", "Remove objects; their children go to their parent.", {objectField(), objectsField()},
                      "{\"op\": \"remove\", \"object\": \"Cube\"}"};
        ops << OpSpec{"duplicate", "Copy objects (not their children), keys and modifiers included.",
                      {objectField(), objectsField(),
                       {"name", Type::Text, 0, 0, "the copy's; more copies are numbered after it"},
                       {"offset", Type::Vec3, 0, 0, "copy i is moved i × offset, keys too; default [0, 0, 0]"},
                       {"count", Type::Whole, 1, maxCopies, "how many copies, default 1"},
                       {"linked", Type::Bool, 0, 0, "true: the copies share the object's mesh and material, so changing either on one changes it on all; default false"}},
                      "{\"op\": \"duplicate\", \"object\": \"Chair\", \"offset\": [1.5, 0, 0], \"count\": 3}"};
        ops << OpSpec{"link", "Have objects use another's mesh and material, which they then share: a change to one changes all.",
                      {objectField(), objectsField(), {"to", Type::Ref, 0, 0, "required: the object whose they take"},
                       {"share", Type::Share, 0, 0, "default both"}},
                      "{\"op\": \"link\", \"objects\": [\"Chair 2\", \"Chair 3\"], \"to\": \"Chair\"}"};
        ops << OpSpec{"unlink", "Give objects a mesh and material of their own again, as they are now.",
                      {objectField(), objectsField(), {"share", Type::Share, 0, 0, "which, default both"}},
                      "{\"op\": \"unlink\", \"object\": \"Chair 3\", \"share\": \"material\"}"};
        ops << OpSpec{"parent", "Link objects to a parent; nothing moves, moving the parent carries them.",
                      {objectField(), objectsField(), {"parent", Type::Ref, 0, 0, "required"}},
                      "{\"op\": \"parent\", \"objects\": [\"Leg\", \"Lamp\"], \"parent\": \"Top\"}"};
        ops << OpSpec{"unparent", "Unlink objects from their parents; nothing moves.", {objectField(), objectsField()},
                      "{\"op\": \"unparent\", \"object\": \"Lamp\"}"};
        ops << OpSpec{"collection",
                      "Make a collection, a named group of objects that can hold others, or change the one that has the name.",
                      {{"name", Type::Text, 0, 0, "required: its name, its path as \"House / Kitchen\", or \"#id\"; made if there is none"},
                       {"in", Type::GroupOrNull, 0, 0, "the collection it goes in, or null for none"},
                       {"objects", Type::Refs, 0, 0, "objects to put in it; each is in one collection at most"},
                       {"visible", Type::Bool, 0, 0, "false hides all in it, whatever each object says of itself"},
                       {"rename", Type::Text, 0, 0, "its new name"},
                       {"remove", Type::True, 0, 0, "remove it; what is in it goes to the one it was in"},
                       {"removeObjects", Type::True, 0, 0, "remove it with everything in it"}},
                      "{\"op\": \"collection\", \"name\": \"Kitchen\", \"in\": \"House\", \"objects\": [\"Table\", \"Lamp\"]}"};
        ops << OpSpec{"rule",
                      "Have the scene keep a promise, checked after every change; or remove one.",
                      {{"rule", Type::Text, 0, 0, "restsOn, onFloor, touches, apart, size, top (the height of its highest point), gap, place or inView"},
                       {"object", Type::Ref, 0, 0, "the object it is about"},
                       {"collection", Type::Group, 0, 0, "or a collection: every object in it"},
                       {"with", Type::Ref, 0, 0, "the other object: for restsOn, touches and gap; for apart when it isn't all of them"},
                       {"axis", Type::Text, 0, 0, "x, y or z: for size, and for gap where it matters"},
                       {"is", Type::Number, -1e6, 1e6, "the amount, for size, top and gap"},
                       {"min", Type::Number, -1e6, 1e6, "or the least"},
                       {"max", Type::Number, -1e6, 1e6, "and the most"},
                       {"within", Type::Number, 0, 1e6, "how far off still counts, default 0.005"},
                       {"at", Type::Vec3, 0, 0, "for place: where; default where it is"},
                       {"must", Type::Bool, 0, 0, "true has an edit that breaks it refused"},
                       {"note", Type::Text, 0, 0, "why it is there"},
                       {"remove", Type::Text, 0, 0, "the \"#id\" of the rule to remove, alone"}},
                      "{\"op\": \"rule\", \"rule\": \"restsOn\", \"object\": \"Cup\", \"with\": \"Tray\", \"must\": true}"};
        ops << OpSpec{"modifier",
                      "Add a modifier (give type), or change, remove or apply one (give index).",
                      {objectField(), objectsField(),
                       {"type", Type::ModifierType, 0, 0, "adds one at the end, or checks the one at index"},
                       {"index", Type::Index, 0, 0, "the modifier to change, from 0; -1 is the last"},
                       {"enabled", Type::Bool, 0, 0, "default true"},
                       {"axes", Type::Axes, 0, 0, "mirror: [x, y, z], default [true, false, false]"},
                       {"count", Type::Whole, 1, maxArrayCount, "array: copies, the original included; default 2"},
                       {"offset", Type::Vec3, -maxArrayOffset, maxArrayOffset,
                        "array: step between copies along the object's own axes in scene units; default one object-width along X"},
                       {"levels", Type::Whole, 1, maxSubdivisionLevel, "subdivision: default 1"},
                       {"with", Type::Ref, 0, 0, "boolean: required, the object to cut by or join; it stays, undrawn, and the cut follows it"},
                       {"how", Type::Combine, 0, 0, "boolean: default difference"},
                       {"keep", Type::Bool, 0, 0, "boolean: draw the other object as well; default false"},
                       {"remove", Type::True, 0, 0, "remove the modifier at index"},
                       {"apply", Type::True, 0, 0, "bake the modifiers up to index into the mesh"}},
                      "{\"op\": \"modifier\", \"object\": \"Leg\", \"type\": \"array\", \"count\": 2, \"offset\": [-2.2, 0, 0]}"};
        ops << OpSpec{"key", "Set keys on one channel; this is what starts a channel's animation.",
                      {objectField(), objectsField(),
                       {"channel", Type::Channel, 0, 0, "required"},
                       {"frame", Type::Whole, Timing::minFrame, lastFrame, "one key, or give keys"},
                       {"value", Type::Value, 0, 0, "default: what the object shows there; [x,y,z], a colour, a number or a bool"},
                       {"ease", Type::Ease, 0, 0, "how it goes on to the next key (for every key in keys that gives none); default the key's own or smooth"},
                       {"keys", Type::Keys, 0, 0, "[{\"frame\": 1, \"value\": ..., \"ease\": ...}, ...]"}},
                      "{\"op\": \"key\", \"object\": \"Ball\", \"channel\": \"position\", "
                      "\"keys\": [{\"frame\": 1, \"value\": [0, 0.5, 0]}, {\"frame\": 24, \"value\": [3, 0.5, 0]}]}"};
        ops << OpSpec{"unkey", "Remove keys: at frames, of a channel, or all of them.",
                      {objectField(), objectsField(),
                       {"channel", Type::Channel, 0, 0, "default every channel"},
                       {"frame", Type::Whole, Timing::minFrame, lastFrame, ""},
                       {"frames", Type::Frames, 0, 0, "default every key"}},
                      "{\"op\": \"unkey\", \"object\": \"Ball\", \"channel\": \"position\", \"frame\": 24}"};
        ops << OpSpec{"clearAnimation", "Remove every key, keeping the pose shown at a frame as the rest pose.",
                      {objectField(), objectsField(),
                       {"frame", Type::Whole, Timing::minFrame, lastFrame, "default the first frame"}},
                      "{\"op\": \"clearAnimation\", \"object\": \"Ball\", \"frame\": 24}"};
        ops << OpSpec{"scene", "The render settings, the camera renders come from, and the frame range.",
                      {{"width", Type::Whole, RenderSettings::minSize, RenderSettings::maxSize, "render width, default 1920"},
                       {"height", Type::Whole, RenderSettings::minSize, RenderSettings::maxSize, "default 1080"},
                       {"background", Type::Color, 0, 0, "default #404040"},
                       {"transparent", Type::Bool, 0, 0, "default false"},
                       {"camera", Type::Ref, 0, 0, "the camera renders come from"},
                       {"first", Type::Whole, Timing::minFrame, lastFrame, "default 1"},
                       {"last", Type::Whole, Timing::minFrame, lastFrame, "default 120"},
                       {"fps", Type::Whole, Timing::minFps, Timing::maxFps, "default 24"},
                       {"environment", Type::Environment, 0, 0,
                        "what lights the scene all round, replacing what it had: kind studio (the default), sky "
                        "(sunHeight 0 to 90, default 35) or image (image: an .hdr, .png or .jpg, relative to the "
                        "scene's folder); each with strength 0 to 100 (default 1), rotation -360 to 360 degrees "
                        "about Y and visible (shown behind the scene, default false); null for the studio"}},
                      "{\"op\": \"scene\", \"width\": 1280, \"height\": 720, \"camera\": \"Camera\"}"};
        return ops;
    }();
    return list;
}

const OpSpec *specFor(const QString &name) {
    for (const OpSpec &spec : specs())
        if (spec.name == name)
            return &spec;
    return nullptr;
}

const Field *fieldOf(const OpSpec &spec, const QString &name) {
    for (const Field &field : spec.fields)
        if (field.name == name)
            return &field;
    return nullptr;
}

// The brief's and the window's longer names for three fields the file
// spells short.
const QHash<QString, QString> &aliases() {
    static const QHash<QString, QString> map{{"fieldOfView", "fov"}, {"spotAngle", "angle"}, {"castsShadow", "shadows"}};
    return map;
}

QString quoted(const QString &text) { return "\"" + text + "\""; }

// "a mirror", "an array".
QString withArticle(const QString &word) { return (QString("aeiou").contains(word.left(1)) ? "an " : "a ") + word; }

QStringList kindNames() { return meshKinds() + QStringList{importedKind} + lightAndCameraKinds(); }
QStringList channelNames() {
    return {"position", "rotation", "scale", "color", "metallic", "roughness", "emission", "strength", "fov", "focus", "blur", "visible"};
}
QStringList modifierNames() { return {"mirror", "array", "subdivision", "boolean"}; }

QString number(double value) { return QString::number(value, 'g', 10); }

QString rangeText(const Field &field) { return QString("%1 to %2").arg(number(field.min), number(field.max)); }

// What a type accepts, as the reference and the errors say it.
QString typeText(const Field &field) {
    switch (field.type) {
    case Type::Ref: return "index or name";
    case Type::Refs: return "[index or name or {\"collection\": name}, ...]";
    case Type::RefOrNull: return "index or name, or null";
    case Type::Group: return "a collection's name";
    case Type::GroupOrNull: return "a collection's name, or null";
    case Type::Vec3: return field.max > field.min ? "[x, y, z], each " + rangeText(field) : "[x, y, z]";
    case Type::Scale: return "number or [x, y, z]";
    case Type::Number: return rangeText(field);
    case Type::Whole: return "whole number " + rangeText(field);
    case Type::Bool: return "true or false";
    case Type::True: return "true";
    case Type::Text: return "text";
    case Type::Color: return "\"#rrggbb\" or [r, g, b] 0 to 1";
    case Type::Kind: return kindNames().join("|");
    case Type::Shading: return "auto|flat|smooth";
    case Type::Channel: return channelNames().join("|");
    case Type::Ease: return "constant|linear|smooth";
    case Type::Mesh: return "{\"vertices\", \"faces\"}";
    case Type::Target: return "[x, y, z] or index or name";
    case Type::Focus: return "distance " + rangeText(field) + ", [x, y, z], a name, or {\"object\": index or name}";
    case Type::Modifiers: return "[modifier, ...]";
    case Type::Keys: return "[{\"frame\", \"value\", \"ease\"}, ...]";
    case Type::Value: return "the channel's value";
    case Type::Frames: return "[frame, ...]";
    case Type::ModifierType: return modifierNames().join("|");
    case Type::Axes: return "[x, y, z] of true or false";
    case Type::Index: return "whole number";
    case Type::Environment: return "{\"kind\": \"studio\"|\"sky\"|\"image\", ...} or null";
    case Type::Texture: return "{\"image\", \"normal\", \"roughness\", \"size\", \"rotation\"} or null";
    case Type::Points2: return "[[x, y], ...]";
    case Type::Points3: return "[[x, y, z], ...]";
    case Type::Outlines: return "[[[x, y], ...], ...]";
    case Type::Sizes: return "[number, ...]";
    case Type::Faces: return sideNames().join("|") + " or [face, ...]";
    case Type::Edges: return "sharp|" + sideNames().join("|") + " or [[a, b], ...]";
    case Type::Share: return "both|mesh|material";
    case Type::Combine: return "difference|union|intersection";
    case Type::AttributeOn: return "point|edge|face|corner";
    case Type::AttributeType: return "number|whole|flag|vector2|vector3|color";
    case Type::Values: return "[value, ...]";
    case Type::Points: return "[point, ...]";
    }
    return {};
}

QString shown(const QJsonValue &value) {
    switch (value.type()) {
    case QJsonValue::Null: return "null";
    case QJsonValue::Bool: return value.toBool() ? "true" : "false";
    case QJsonValue::Double: return number(value.toDouble());
    case QJsonValue::String: return quoted(value.toString());
    case QJsonValue::Array: return "a list of " + QString::number(value.toArray().size());
    case QJsonValue::Object: return "an object";
    default: return "nothing";
    }
}

bool isWhole(const QJsonValue &value) {
    return value.isDouble() && std::abs(value.toDouble()) <= 1e9 && value.toDouble() == std::floor(value.toDouble());
}

// Finite as a float too, which is what the scene keeps.
bool isFinite(const QJsonValue &value) {
    return value.isDouble() && std::isfinite(value.toDouble()) && std::abs(value.toDouble()) <= 1e30;
}

bool isRef(const QJsonValue &value) { return value.isString() || (isWhole(value) && value.toDouble() >= 0); }

bool vec3(const QJsonValue &value, QVector3D *out = nullptr) {
    const QJsonArray list = value.toArray();
    if (!value.isArray() || list.size() != 3)
        return false;
    for (const QJsonValue &part : list)
        if (!isFinite(part))
            return false;
    if (out)
        *out = QVector3D(float(list[0].toDouble()), float(list[1].toDouble()), float(list[2].toDouble()));
    return true;
}

bool color(const QJsonValue &value, QColor *out = nullptr) {
    QColor read;
    if (value.isString()) {
        read = QColor::fromString(value.toString());
    } else if (value.isArray()) {
        QVector3D rgb;
        if (!vec3(value, &rgb))
            return false;
        for (int i = 0; i < 3; ++i)
            if (rgb[i] < 0 || rgb[i] > 1)
                return false;
        read = QColor::fromRgbF(rgb.x(), rgb.y(), rgb.z());
    }
    if (!read.isValid())
        return false;
    if (out)
        *out = read.toRgb();
    return true;
}

QVector3D colorValue(const QColor &rgb) { return {float(rgb.redF()), float(rgb.greenF()), float(rgb.blueF())}; }

// A mesh as an operation gives it, with a sentence saying what is wrong.
bool parseMesh(const QJsonValue &value, PolyMesh *out, QString *why) {
    const QJsonObject object = value.toObject();
    if (!value.isObject() || !object.value("vertices").isArray() || !object.value("faces").isArray()) {
        *why = "mesh must be {\"vertices\": [[x, y, z], ...], \"faces\": [[0, 1, 2], ...]}";
        return false;
    }
    for (auto it = object.begin(); it != object.end(); ++it)
        if (it.key() != "vertices" && it.key() != "faces" && it.key() != "attributes") {
            *why = QString("mesh has an unknown field %1: it takes vertices, faces and attributes").arg(quoted(it.key()));
            return false;
        }
    PolyMesh mesh;
    const QJsonArray vertices = object.value("vertices").toArray();
    for (qsizetype v = 0; v < vertices.size(); ++v) {
        QVector3D point;
        if (!vec3(vertices[v], &point)) {
            *why = QString("mesh.vertices[%1] must be three numbers [x, y, z]").arg(v);
            return false;
        }
        mesh.vertices << point;
    }
    const QJsonArray faces = object.value("faces").toArray();
    if (faces.isEmpty()) {
        *why = "mesh.faces is empty: a mesh needs at least one face";
        return false;
    }
    for (qsizetype f = 0; f < faces.size(); ++f) {
        const QJsonArray corners = faces[f].toArray();
        if (!faces[f].isArray() || corners.size() < 3) {
            *why = QString("mesh.faces[%1] must list three or more vertex numbers").arg(f);
            return false;
        }
        QVector<int> face;
        for (qsizetype c = 0; c < corners.size(); ++c) {
            const QJsonValue corner = corners[c];
            if (!isWhole(corner) || corner.toDouble() < 0 || corner.toDouble() >= vertices.size()) {
                *why = QString("mesh.faces[%1][%2] is %3, but a corner is a vertex number from 0 to %4")
                           .arg(f)
                           .arg(c)
                           .arg(shown(corner))
                           .arg(vertices.size() - 1);
                return false;
            }
            if (face.contains(corner.toInt())) {
                *why = QString("mesh.faces[%1] names vertex %2 twice").arg(f).arg(corner.toInt());
                return false;
            }
            face << corner.toInt();
        }
        mesh.faces << face;
    }
    if (object.contains("attributes")) {
        QString wrong;
        if (!attributesFromJson(object.value("attributes"), &mesh, &wrong)) {
            *why = "mesh." + wrong;
            return false;
        }
    }
    if (out)
        *out = mesh;
    return true;
}

// A key's value for a channel, from what an operation gives.
bool keyValue(Channel channel, const QJsonValue &value, QVector3D *out, QString *why) {
    const QString name = channelName(channel);
    switch (channel) {
    case Channel::Position:
    case Channel::Rotation:
    case Channel::Scale:
        if (vec3(value, out))
            return true;
        *why = QString("a key's value on %1 must be three numbers [x, y, z], not %2").arg(name, shown(value));
        return false;
    case Channel::Color: {
        QColor rgb;
        if (color(value, &rgb)) {
            if (out)
                *out = colorValue(rgb);
            return true;
        }
        *why = QString("a color key's value must be \"#rrggbb\" or [r, g, b] from 0 to 1, not %1").arg(shown(value));
        return false;
    }
    case Channel::Visible:
        if (value.isBool() || (value.isDouble() && (value.toDouble() == 0 || value.toDouble() == 1))) {
            if (out)
                *out = {value.isBool() ? (value.toBool() ? 1.0f : 0.0f) : float(value.toDouble()), 0, 0};
            return true;
        }
        *why = QString("a visible key's value must be true or false, not %1").arg(shown(value));
        return false;
    default: {
        double low = 0, high = 1;
        if (channel == Channel::Emission)
            high = SurfaceMaterial::maxEmission;
        else if (channel == Channel::Strength)
            high = maxStrength;
        else if (channel == Channel::FieldOfView)
            low = minFieldOfView, high = maxFieldOfView;
        else if (channel == Channel::Focus)
            low = minFocus, high = maxFocus;
        else if (channel == Channel::Blur)
            high = maxBlur;
        if (isFinite(value) && value.toDouble() >= low && value.toDouble() <= high) {
            if (out)
                *out = {float(value.toDouble()), 0, 0};
            return true;
        }
        *why = QString("a key's value on %1 must be a number from %2 to %3, not %4")
                   .arg(name, number(low), number(high), shown(value));
        return false;
    }
    }
}

bool checkKeys(Channel channel, bool haveChannel, const QJsonValue &value, QString *why);

bool checkModifierFields(const QJsonObject &fields, const QString &where, bool adding, QString *why);

// What a texture takes, after why one was refused.
QString textureHelp() {
    return QString(". A texture is {\"image\": \"builtin:wood\"} or {\"image\": \"photos/oak.png\"} (relative to the scene's "
                   "folder), with \"normal\" and \"roughness\" maps, \"size\" (scene units per tile) and \"rotation\" "
                   "(degrees) optional; the builtins are %1")
        .arg(builtinimages::names().join(", "));
}

// Whether a value has a field's type, and if not why not.
bool checkType(const Field &field, const QJsonValue &value, QString *why) {
    const QString name = field.name;
    auto fail = [&](const QString &wanted) {
        *why = QString("%1 must be %2, not %3").arg(name, wanted, shown(value));
        return false;
    };
    switch (field.type) {
    case Type::Ref:
        return isRef(value) || fail("an object's index (a whole number from 0) or its name (a string)");
    case Type::RefOrNull:
        return value.isNull() || isRef(value) || fail("an object's index or name, or null for none");
    case Type::Group:
        return (value.isString() && !value.toString().trimmed().isEmpty()) || fail("a collection's name");
    case Type::GroupOrNull:
        return value.isNull() || (value.isString() && !value.toString().trimmed().isEmpty()) || fail("a collection's name, or null for none");
    case Type::Refs: {
        const QJsonArray list = value.toArray();
        if (!value.isArray() || list.isEmpty())
            return fail("a list of objects' indexes or names");
        for (const QJsonValue &item : list)
            if (!isRef(item) && !(item.isObject() && item.toObject().size() == 1 && item.toObject().value("collection").isString()))
                return fail("a list of objects' indexes (whole numbers from 0) or names (strings)");
        return true;
    }
    case Type::Vec3: {
        QVector3D v;
        if (!vec3(value, &v))
            return fail("three numbers [x, y, z]");
        if (field.max > field.min)
            for (int i = 0; i < 3; ++i)
                if (v[i] < field.min || v[i] > field.max)
                    return fail("three numbers each from " + rangeText(field));
        return true;
    }
    case Type::Scale:
        return isFinite(value) || vec3(value) || fail("a number, or three numbers [x, y, z]");
    case Type::Number:
        return (isFinite(value) && value.toDouble() >= field.min && value.toDouble() <= field.max)
            || fail("a number from " + rangeText(field));
    case Type::Whole:
        return (isWhole(value) && value.toDouble() >= field.min && value.toDouble() <= field.max)
            || fail("a whole number from " + rangeText(field));
    case Type::Points2:
        return isPoints2(value, int(field.min)) || fail(QString("a list of at least %1 points [x, y]").arg(int(field.min)));
    case Type::Points3:
        return isPoints3(value, int(field.min)) || fail(QString("a list of at least %1 points [x, y, z]").arg(int(field.min)));
    case Type::Outlines: {
        const QJsonArray list = value.toArray();
        return (value.isArray() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isPoints2(one, 3); }))
            || fail("a list of outlines, each a list of at least 3 points [x, y]");
    }
    case Type::Sizes: {
        const QJsonArray list = value.toArray();
        return (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isFinite(one) && one.toDouble() >= 0; }))
            || fail("a list of numbers, none below 0");
    }
    case Type::Faces: {
        const QJsonArray list = value.toArray();
        return sideNames().contains(value.toString())
            || (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isWhole(one) && one.toDouble() >= 0; }))
            || fail("a side (" + sideNames().join(", ") + ") or a list of face numbers");
    }
    case Type::Edges: {
        const QJsonArray list = value.toArray();
        return value.toString() == "sharp" || sideNames().contains(value.toString())
            || (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) {
                    const QJsonArray pair = one.toArray();
                    return pair.size() == 2 && isWhole(pair[0]) && isWhole(pair[1]) && pair[0].toDouble() >= 0 && pair[1].toDouble() >= 0;
                }))
            || fail("sharp, a side (" + sideNames().join(", ") + ") or a list of edges [a, b] by their vertices' numbers");
    }
    case Type::Share:
        return QStringList{"both", "mesh", "material"}.contains(value.toString()) || fail("both, mesh or material");
    case Type::Combine: {
        BooleanKind kind;
        return booleanFromName(value.toString(), &kind) || fail("difference, union or intersection");
    }
    case Type::AttributeOn: {
        ::AttributeOn on;
        return attributeOnFromName(value.toString(), &on) || fail("point, edge, face or corner");
    }
    case Type::AttributeType: {
        ::AttributeType type;
        return attributeTypeFromName(value.toString(), &type) || fail("number, whole, flag, vector2, vector3 or color");
    }
    case Type::Values:
        return value.isArray() || fail("a list of values");
    case Type::Points: {
        const QJsonArray list = value.toArray();
        return (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) { return isWhole(one) && one.toDouble() >= 0; }))
            || fail("a list of points by their numbers");
    }
    case Type::Index:
        return isWhole(value) || fail("a whole number (from 0, or -1 for the last)");
    case Type::Bool:
        return value.isBool() || fail("true or false");
    case Type::True:
        return (value.isBool() && value.toBool()) || fail("true (or left out)");
    case Type::Text:
        return (value.isString() && !value.toString().trimmed().isEmpty()) || fail("a name that isn't blank");
    case Type::Color:
        return color(value) || fail("a colour \"#rrggbb\", or [r, g, b] each from 0 to 1");
    case Type::Kind:
        if (value.isString() && kindNames().contains(value.toString()))
            return true;
        *why = QString("kind must be one of %1, not %2.%3")
                   .arg(kindNames().join(", "), shown(value), didYouMean(value.toString(), kindNames()));
        return false;
    case Type::Shading: {
        Shading shading;
        return (value.isString() && shadingFromName(value.toString(), &shading)) || fail("auto, flat or smooth");
    }
    case Type::Channel: {
        Channel channel;
        if (value.isString() && channelFromName(value.toString(), &channel))
            return true;
        *why = QString("channel must be one of %1, not %2.%3")
                   .arg(channelNames().join(", "), shown(value), didYouMean(value.toString(), channelNames()));
        return false;
    }
    case Type::Ease: {
        Ease ease;
        return (value.isString() && easeFromName(value.toString(), &ease)) || fail("constant, linear or smooth");
    }
    case Type::Mesh:
        return parseMesh(value, nullptr, why);
    case Type::Target:
        return vec3(value) || isRef(value) || fail("a point [x, y, z], or an object's index or name");
    case Type::Focus:
        // A number is a distance here, never an index: an object by its
        // index is given as {"object": 3}.
        if (value.isDouble())
            return (isFinite(value) && value.toDouble() >= field.min && value.toDouble() <= field.max)
                || fail("a distance " + rangeText(field));
        return vec3(value) || value.isString()
            || (value.isObject() && value.toObject().size() == 1 && isRef(value.toObject().value("object")))
            || fail("a distance, a point [x, y, z], an object's name, or {\"object\": index or name}");
    case Type::Modifiers: {
        if (!value.isArray())
            return fail("a list of modifiers, each like {\"type\": \"mirror\"}");
        const QJsonArray list = value.toArray();
        for (qsizetype i = 0; i < list.size(); ++i) {
            const QString where = QString("modifiers[%1]").arg(i);
            if (!list[i].isObject()) {
                *why = where + " must be an object like {\"type\": \"array\", \"count\": 2}";
                return false;
            }
            if (!checkModifierFields(list[i].toObject(), where, true, why))
                return false;
        }
        if (list.size() > maxModifiers) {
            *why = QString("an object takes at most %1 modifiers").arg(maxModifiers);
            return false;
        }
        return true;
    }
    case Type::Keys:
        return checkKeys(Channel::Position, false, value, why);
    case Type::Value:
        return true; // Checked with its channel.
    case Type::Frames: {
        const QJsonArray list = value.toArray();
        if (!value.isArray() || list.isEmpty())
            return fail("a list of frames");
        for (const QJsonValue &item : list)
            if (!isWhole(item) || item.toDouble() < Timing::minFrame || item.toDouble() > Timing::maxFrame)
                return fail(QString("a list of whole frames from %1 to %2").arg(Timing::minFrame).arg(Timing::maxFrame));
        return true;
    }
    case Type::ModifierType:
        if (value.isString() && modifierNames().contains(value.toString()))
            return true;
        *why = QString("type must be mirror, array or subdivision, not %1.%2")
                   .arg(shown(value), didYouMean(value.toString(), modifierNames()));
        return false;
    case Type::Axes: {
        const QJsonArray list = value.toArray();
        if (!value.isArray() || list.size() != 3 || !list[0].isBool() || !list[1].isBool() || !list[2].isBool())
            return fail("[x, y, z], each true or false");
        return true;
    }
    case Type::Environment: {
        if (value.isNull())
            return true;
        ::Environment environment;
        QString wrong;
        if (!value.isObject())
            return fail("an object like {\"kind\": \"sky\", \"sunHeight\": 35}, or null for the studio");
        if (!EnvironmentFile::fromJson(value, &environment, &wrong)) {
            *why = QString("environment has no valid %1: %2").arg(wrong.mid(QString("environment ").size()), shown(value));
            return false;
        }
        return true;
    }
    case Type::Texture: {
        SceneTexture texture;
        if (value.isNull() || textureFromJson(value, &texture, nullptr, why))
            return true;
        *why += textureHelp();
        return false;
    }
    }
    return true;
}

// A key list's entries, each {"frame", "value", "ease"}; the values are
// checked against the channel when it is known.
bool checkKeys(Channel channel, bool haveChannel, const QJsonValue &value, QString *why) {
    const QJsonArray list = value.toArray();
    if (!value.isArray() || list.isEmpty()) {
        *why = "keys must be a list like [{\"frame\": 1, \"value\": [0, 0, 0]}, ...]";
        return false;
    }
    const Field frame{"frame", Type::Whole, Timing::minFrame, lastFrame, {}};
    const Field ease{"ease", Type::Ease, 0, 0, {}};
    for (qsizetype i = 0; i < list.size(); ++i) {
        const QString where = QString("keys[%1]").arg(i);
        const QJsonObject key = list[i].toObject();
        if (!list[i].isObject() || !key.contains("frame")) {
            *why = where + " must be an object with a frame, like {\"frame\": 24, \"value\": [0, 1, 0]}";
            return false;
        }
        for (auto it = key.begin(); it != key.end(); ++it) {
            if (it.key() != "frame" && it.key() != "value" && it.key() != "ease") {
                *why = QString("%1 has an unknown field %2: a key takes frame, value and ease.%3")
                           .arg(where, quoted(it.key()), didYouMean(it.key(), {"frame", "value", "ease"}));
                return false;
            }
        }
        QString inner;
        if (!checkType(frame, key.value("frame"), &inner) || (key.contains("ease") && !checkType(ease, key.value("ease"), &inner))
            || (haveChannel && key.contains("value") && !keyValue(channel, key.value("value"), nullptr, &inner))) {
            *why = where + ": " + inner;
            return false;
        }
    }
    return true;
}

// Which modifier type a modifier field belongs to, or -1 for any.
int modifierFieldType(const QString &field) {
    if (field == "axes")
        return Modifier::Mirror;
    if (field == "count" || field == "offset")
        return Modifier::Array;
    if (field == "levels")
        return Modifier::Subdivision;
    if (field == "with" || field == "how" || field == "keep")
        return Modifier::Boolean;
    return -1;
}

QString modifierFieldOwner(const QString &field) {
    switch (modifierFieldType(field)) {
    case Modifier::Mirror: return "a mirror's";
    case Modifier::Array: return "an array's";
    case Modifier::Subdivision: return "a subdivision's";
    case Modifier::Boolean: return "a boolean's";
    }
    return {};
}

// A modifier as add's "modifiers" lists it, or the fields of a modifier
// operation: each field known, of its type, and belonging to the type.
bool checkModifierFields(const QJsonObject &fields, const QString &where, bool adding, QString *why) {
    const OpSpec *spec = specFor("modifier");
    QStringList names;
    for (const Field &field : spec->fields)
        if (!adding || (field.name != "object" && field.name != "objects" && field.name != "index" && field.name != "remove"
                        && field.name != "apply"))
            names << field.name;
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        if (adding && it.key() == "op")
            continue;
        const Field *field = fieldOf(*spec, it.key());
        if (!field || !names.contains(it.key())) {
            *why = QString("%1 has an unknown field %2: it takes %3.%4")
                       .arg(where, quoted(it.key()), names.join(", "), didYouMean(it.key(), names));
            return false;
        }
        QString inner;
        if (!checkType(*field, it.value(), &inner)) {
            *why = where + ": " + inner;
            return false;
        }
    }
    if (adding && !fields.contains("type")) {
        *why = where + " needs a type: mirror, array, subdivision or boolean";
        return false;
    }
    if (fields.contains("type")) {
        Modifier::Type type;
        modifierTypeFromName(fields.value("type").toString(), &type);
        if (type == Modifier::Boolean && !fields.contains("with") && !fields.contains("index")) {
            *why = where + " needs \"with\": the object to cut by, or to join";
            return false;
        }
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            const int owner = modifierFieldType(it.key());
            if (owner >= 0 && owner != int(type)) {
                *why = QString("%1: %2 is %3 field, and this modifier is %4")
                           .arg(where, it.key(), modifierFieldOwner(it.key()), withArticle(fields.value("type").toString()));
                return false;
            }
        }
    }
    return true;
}

// The fields of set (and add) that change a channel a key can drive, and
// the channel each one drives.
const QHash<QString, Channel> &channelFields() {
    static const QHash<QString, Channel> map{
        {"position", Channel::Position}, {"move", Channel::Position},       {"restOn", Channel::Position},
        {"onFloor", Channel::Position},  {"rotation", Channel::Rotation},   {"rotate", Channel::Rotation},
        {"lookAt", Channel::Rotation},   {"scale", Channel::Scale},         {"scaleBy", Channel::Scale},
        {"color", Channel::Color},       {"metallic", Channel::Metallic},   {"roughness", Channel::Roughness},
        {"emission", Channel::Emission}, {"strength", Channel::Strength},   {"fov", Channel::FieldOfView},
        {"visible", Channel::Visible},   {"brightness", Channel::Strength},
        {"focus", Channel::Focus},       {"blur", Channel::Blur},
    };
    return map;
}

// Pairs of fields that say the same thing two ways.
const QVector<QPair<QString, QString>> &clashes() {
    static const QVector<QPair<QString, QString>> pairs{
        {"object", "objects"}, {"position", "move"}, {"rotation", "rotate"}, {"rotation", "lookAt"},
        {"rotate", "lookAt"},  {"scale", "scaleBy"}, {"restOn", "onFloor"},  {"frame", "rest"},
        {"frame", "keys"},     {"value", "keys"},    {"frame", "frames"},    {"remove", "apply"},
        {"strength", "brightness"}, {"radius", "profile"},
    };
    return pairs;
}

// The op with the long names of fields put as the file spells them.
bool normalise(QJsonObject *op, QString *why) {
    for (auto it = aliases().cbegin(); it != aliases().cend(); ++it) {
        if (!op->contains(it.key()))
            continue;
        if (op->contains(it.value())) {
            *why = QString("give %1 or %2, not both").arg(it.value(), it.key());
            return false;
        }
        op->insert(it.value(), op->value(it.key()));
        op->remove(it.key());
    }
    return true;
}

bool makesShape(const QString &op) { return op == "lathe" || op == "extrude" || op == "sweep"; }
bool needsObjects(const QString &op) { return op != "add" && op != "scene" && op != "import" && op != "collection" && op != "rule" && !makesShape(op); }

// The shape of one operation, with no scene: its name, its fields, their
// types and ranges, and what must or mustn't go together.
bool checkShape(QJsonObject *op, QString *why) {
    if (!op->value("op").isString()) {
        *why = "an operation needs \"op\": one of " + QStringList([] {
                   QStringList names;
                   for (const OpSpec &spec : specs())
                       names << spec.name;
                   return names;
               }()).join(", ");
        return false;
    }
    const QString name = op->value("op").toString();
    const OpSpec *spec = specFor(name);
    if (!spec) {
        QStringList names;
        for (const OpSpec &s : specs())
            names << s.name;
        *why = QString("there is no operation %1.%2 The operations are %3.")
                   .arg(quoted(name), didYouMean(name, names), names.join(", "));
        return false;
    }
    if (!normalise(op, why))
        return false;
    QStringList names;
    for (const Field &field : spec->fields)
        names << field.name;
    for (auto it = op->begin(); it != op->end(); ++it) {
        if (it.key() == "op")
            continue;
        const Field *field = fieldOf(*spec, it.key());
        if (!field) {
            *why = QString("%1 has no field %2.%3 It takes %4.")
                       .arg(name, quoted(it.key()), didYouMean(it.key(), names), names.join(", "));
            return false;
        }
        if (!checkType(*field, it.value(), why))
            return false;
    }
    for (const auto &[a, b] : clashes())
        if (op->contains(a) && op->contains(b)) {
            *why = QString("give %1 or %2, not both").arg(a, b);
            return false;
        }
    if (needsObjects(name) && !op->contains("object") && !op->contains("objects")) {
        *why = name + " needs \"object\" (an index or a name) or \"objects\" (a list of them)";
        return false;
    }
    if (name == "add") {
        if (!op->contains("kind")) {
            *why = "add needs a kind: " + kindNames().join(", ");
            return false;
        }
        const QString kind = op->value("kind").toString();
        if ((kind == importedKind) != op->contains("mesh")) {
            *why = kind == importedKind ? QString("kind mesh needs a mesh: {\"vertices\": [[x, y, z], ...], \"faces\": [[0, 1, 2], ...]}")
                                        : QString("a mesh is given with kind mesh; a %1 is made from its own primitive").arg(kind);
            return false;
        }
    }
    for (const auto &[needing, field] : QVector<QPair<QString, QString>>{
             {"lathe", "profile"}, {"extrude", "outline"}, {"sweep", "path"}, {"import", "file"},
             {"inset", "amount"}, {"extrudeFaces", "amount"}, {"boolean", "with"}, {"attribute", "name"},
             {"link", "to"}, {"collection", "name"}})
        if (name == needing && !op->contains(field)) {
            *why = QString("%1 needs %2: %3").arg(name, quoted(field), typeText(*fieldOf(*spec, field)));
            return false;
        }
    if (name == "sweep" && !op->contains("radius") && !op->contains("profile")) {
        *why = "sweep needs a section: \"radius\" for a round one, or \"profile\", its outline as [[x, y], ...]";
        return false;
    }
    if (name == "set") {
        bool changes = false, channels = false;
        for (auto it = op->begin(); it != op->end(); ++it) {
            changes |= it.key() != "op" && it.key() != "object" && it.key() != "objects" && it.key() != "frame" && it.key() != "rest";
            channels |= channelFields().contains(it.key());
        }
        if (!changes) {
            *why = "set changes nothing: give a field to change, such as position, color or name";
            return false;
        }
        if ((op->contains("frame") || op->contains("rest")) && !channels) {
            *why = QString("%1 is for values keys can hold (%2); the other fields have no keys")
                       .arg(op->contains("frame") ? "frame" : "rest")
                       .arg("position, rotation, scale, color, metallic, roughness, emission, strength, fov, visible");
            return false;
        }
    }
    if (name == "attribute") {
        const bool one = op->contains("value"), all = op->contains("values"), remove = op->contains("remove");
        if (one + all + remove != 1) {
            *why = "attribute needs one of value (the same for all it is set on), values (one for each) or remove";
            return false;
        }
        const int chosen = op->contains("faces") + op->contains("edges") + op->contains("points");
        if (chosen > 1) {
            *why = "give one of faces, edges or points";
            return false;
        }
        if (remove && op->size() != 4) {
            *why = "remove takes the object and the attribute's name, and nothing else";
            return false;
        }
        if (all && (op->contains("faces") || op->contains("points") || op->value("edges").isString())) {
            *why = "values gives one for each of the whole mesh, or for each of edges as a list of [a, b]; for a part of it, use value";
            return false;
        }
    }
    if (name == "modifier") {
        if (!op->contains("type") && !op->contains("index")) {
            *why = "modifier needs \"type\" (mirror, array, subdivision or boolean) to add one, or \"index\" to change one";
            return false;
        }
        if (!op->contains("index") && (op->contains("remove") || op->contains("apply"))) {
            *why = QString("%1 needs the modifier's index").arg(op->contains("remove") ? "remove" : "apply");
            return false;
        }
        if (op->contains("remove") || op->contains("apply")) {
            for (const char *field : {"enabled", "axes", "count", "offset", "levels", "with", "how", "keep"})
                if (op->contains(field)) {
                    *why = QString("%1 can't go with %2: change the modifier in an operation of its own")
                               .arg(op->contains("remove") ? "remove" : "apply", field);
                    return false;
                }
        }
        QJsonObject fields = *op;
        fields.remove("op");
        if (!checkModifierFields(fields, "modifier", false, why))
            return false;
        if (op->contains("index") && !op->contains("type") && !op->contains("remove") && !op->contains("apply")) {
            bool any = false;
            for (const char *field : {"enabled", "axes", "count", "offset", "levels", "with", "how", "keep"})
                any |= op->contains(field);
            if (!any) {
                *why = "modifier with an index changes nothing: give enabled, axes, count, offset, levels, with, how, keep, remove or apply";
                return false;
            }
        }
    }
    if (name == "key") {
        if (!op->contains("channel")) {
            *why = "key needs a channel: " + channelNames().join(", ");
            return false;
        }
        Channel channel;
        channelFromName(op->value("channel").toString(), &channel);
        if (!op->contains("frame") && !op->contains("keys")) {
            *why = "key needs \"frame\" (with \"value\" and \"ease\" if you like), or \"keys\": [{\"frame\": 1, \"value\": ...}, ...]";
            return false;
        }
        if (op->contains("value") && !keyValue(channel, op->value("value"), nullptr, why))
            return false;
        if (op->contains("keys") && !checkKeys(channel, true, op->value("keys"), why))
            return false;
    }
    if (name == "scene") {
        if (op->size() == 1) {
            *why = "scene changes nothing: give width, height, background, transparent, camera, first, last, fps or "
                   "environment";
            return false;
        }
        if (op->contains("first") && op->contains("last") && op->value("last").toInt() < op->value("first").toInt()) {
            *why = QString("last (%1) is before first (%2)").arg(op->value("last").toInt()).arg(op->value("first").toInt());
            return false;
        }
    }
    return true;
}

// What an object is, for errors: a cube, a sun, a camera.
QString kindOf(const SceneObject &object) {
    if (object.kind == "point" || object.kind == "spot")
        return "a " + object.kind + " light";
    if (object.kind == importedKind)
        return "a mesh";
    return withArticle(object.kind);
}

QString nameOf(const SceneObject &object) { return quoted(object.name); }

// Why a field of set or add doesn't fit the object, or empty when it does.
QString misfit(const QString &field, const SceneObject &object) {
    static const QSet<QString> meshOnly{"scale", "scaleBy", "metallic", "roughness", "emission", "transmission", "ior", "shading", "texture", "restOn", "onFloor", "modifiers"};
    static const QSet<QString> lightOnly{"strength", "brightness", "shadows"};
    static const QSet<QString> cameraOnly{"fov", "active", "focus", "blur"};
    QString wants;
    if (meshOnly.contains(field) && !object.hasMesh())
        wants = "objects with a mesh";
    else if (lightOnly.contains(field) && !object.isLight())
        wants = "lights";
    else if (field == "angle" && object.kind != "spot")
        wants = "spot lights";
    else if (cameraOnly.contains(field) && !object.isCamera())
        wants = "cameras";
    else if (field == "color" && object.isCamera())
        wants = "objects with a mesh and lights";
    if (wants.isEmpty())
        return {};
    return QString("%1 is %2, and %3 is for %4").arg(nameOf(object), kindOf(object), field, wants);
}

struct Box {
    QVector3D min, max;
};

// The object's world-space box, of its mesh as drawn (modifiers applied),
// or nothing for a light, a camera or an empty mesh.
std::optional<Box> worldBox(const SceneObject &object) {
    if (!object.hasMesh())
        return std::nullopt;
    const PolyMesh mesh = evaluatedMesh(object);
    if (mesh.vertices.isEmpty())
        return std::nullopt;
    const QMatrix4x4 transform = objectTransform(object);
    Box box{transform.map(mesh.vertices.first()), transform.map(mesh.vertices.first())};
    for (const QVector3D &vertex : mesh.vertices) {
        const QVector3D point = transform.map(vertex);
        for (int i = 0; i < 3; ++i) {
            box.min[i] = std::min(box.min[i], point[i]);
            box.max[i] = std::max(box.max[i], point[i]);
        }
    }
    return box;
}

QVector3D centreOf(const SceneObject &object) {
    if (const auto box = worldBox(object))
        return (box->min + box->max) / 2;
    return object.position;
}

// To a ten-thousandth, which is as fine as anyone types, so a computed
// angle or height reads as a short number in the file.
float tidy(float value) {
    const float rounded = float(std::round(double(value) * 1e4) / 1e4);
    return rounded == 0 ? 0.0f : rounded;
}

QVector3D tidy(const QVector3D &v) { return {tidy(v.x()), tidy(v.y()), tidy(v.z())}; }

// The turn that points -Z from `from` towards `to`, with no roll: a pitch
// about X, then a heading about Y, as QQuaternion::fromEulerAngles() turns.
QVector3D lookRotation(const QVector3D &from, const QVector3D &to) {
    const QVector3D d = (to - from).normalized();
    const double pitch = qRadiansToDegrees(std::atan2(double(d.y()), std::hypot(double(d.x()), double(d.z()))));
    const double yaw = std::hypot(double(d.x()), double(d.z())) < 1e-9 ? 0.0
                                                                       : qRadiansToDegrees(std::atan2(double(-d.x()), double(-d.z())));
    return tidy(QVector3D(float(pitch), float(yaw), 0));
}

QVector3D scaleOf(const QJsonValue &value) {
    if (value.isDouble())
        return QVector3D(1, 1, 1) * float(value.toDouble());
    QVector3D v;
    vec3(value, &v);
    return v;
}

QVector3D vec(const QJsonValue &value) {
    QVector3D v;
    vec3(value, &v);
    return v;
}

// One operation's result as it is being made: the objects it made or
// changed, by id, mapped to places once the whole batch is done.
struct Outcome {
    QVector<int> ids;
    QJsonArray removed;
    QJsonObject extra;
};

struct Run {
    Backend &backend;

    const QVector<SceneObject> &stored() const { return backend.storedObjects(); }
    int rowOf(int id) const { return backend.rowOf(id); }
    const SceneObject &object(int id) const { return stored()[rowOf(id)]; }
    // The object as shown at the current frame.
    const SceneObject &shownObject(int id) const { return backend.objects()[rowOf(id)]; }
    int first() const { return backend.firstFrame(); }

    int resolve(const QJsonValue &reference, const QString &field, QString *error) const {
        // The usual case, found without reading every name.
        if (reference.isString()) {
            const QString text = reference.toString();
            const QList<int> named = backend.named(text);
            if (named.size() == 1)
                return named.first();
            if (const int id = named.isEmpty() && text.startsWith('#') ? backend.withKey(text.mid(1)) : -1; id > 0)
                return id;
        }
        QString why;
        const int row = resolveObject(stored(), reference, &why);
        if (row >= 0)
            return stored()[row].id;
        QString hint;
        if (reference.isString()) {
            QStringList names;
            for (const SceneObject &object : stored())
                names << object.name;
            if (!names.contains(reference.toString()))
                hint = didYouMean(reference.toString(), names);
        }
        *error = QString("%1: %2%3").arg(field, why, hint);
        return -1;
    }

    QString resolveGroup(const QString &reference, const QString &field, QString *error) const {
        QString why;
        const QString key = findCollection(backend.collections(), reference, &why);
        if (!why.isEmpty())
            *error = field + ": " + why;
        return key;
    }
    // The same, where there has to be one.
    QString needGroup(const QString &reference, const QString &field, QString *error) const {
        QString why;
        const QString key = resolveCollection(backend.collections(), reference, &why);
        if (key.isEmpty())
            *error = field + ": " + why;
        return key;
    }

    // The ids that "object" or "objects" name, each once, in the order given.
    bool targets(const QJsonObject &op, QVector<int> *ids, QString *error) const {
        const QString field = op.contains("objects") ? "objects" : "object";
        return resolveAll(op.contains("objects") ? op.value("objects").toArray() : QJsonArray{op.value("object")}, field, ids, error);
    }

    bool resolveAll(const QJsonArray &references, const QString &field, QVector<int> *ids, QString *error) const {
        for (const QJsonValue &reference : references) {
            if (reference.isObject()) {
                const QString key = needGroup(reference.toObject().value("collection").toString(), field, error);
                if (key.isEmpty())
                    return false;
                const QSet<int> had(ids->cbegin(), ids->cend());
                for (int id : backend.collectionObjects(key))
                    if (!had.contains(id))
                        *ids << id;
                continue;
            }
            const int id = resolve(reference, field, error);
            if (id < 0)
                return false;
            if (!ids->contains(id))
                *ids << id;
        }
        return true;
    }
};

// The fields that set (and add) treat, in the order they are applied.
bool applySet(Run &run, const QVector<int> &ids, const QJsonObject &op, QString *error) {
    Backend &backend = run.backend;
    const bool hasFrame = op.contains("frame");
    const int frame = op.value("frame").toInt();
    const bool rest = op.value("rest").toBool();

    QString group;
    if (op.value("collection").isString() && (group = run.needGroup(op.value("collection").toString(), "collection", error)).isEmpty())
        return false;
    int parentId = 0;
    if (op.contains("parent") && !op.value("parent").isNull() && (parentId = run.resolve(op.value("parent"), "parent", error)) < 0)
        return false;
    int lookId = -1;
    QVector3D lookPoint;
    if (op.contains("lookAt")) {
        if (!vec3(op.value("lookAt"), &lookPoint) && (lookId = run.resolve(op.value("lookAt"), "lookAt", error)) < 0)
            return false;
    }
    // What focus names, checked now; its distance is taken once the camera
    // has moved, as the operation may move it.
    int focusId = -1;
    QVector3D focusPoint;
    const QJsonValue focus = op.value("focus");
    if (op.contains("focus") && !focus.isDouble() && !vec3(focus, &focusPoint)) {
        const QJsonValue target = focus.isObject() ? focus.toObject().value("object") : focus;
        if ((focusId = run.resolve(target, "focus", error)) < 0)
            return false;
        if (ids.contains(focusId)) {
            *error = QString("focus: %1 can't focus on itself").arg(nameOf(run.object(focusId)));
            return false;
        }
    }
    int restOnId = -1;
    if (op.contains("restOn")) {
        if ((restOnId = run.resolve(op.value("restOn"), "restOn", error)) < 0)
            return false;
        if (!run.object(restOnId).hasMesh()) {
            *error = QString("restOn: %1 is %2, which has no surface to rest on")
                         .arg(nameOf(run.object(restOnId)), kindOf(run.object(restOnId)));
            return false;
        }
    }
    const bool onFloor = op.value("onFloor").toBool();
    if (ids.size() > 1 && op.contains("name")) {
        *error = "name names one object: give it with \"object\"";
        return false;
    }
    if (ids.size() > 1 && op.contains("active")) {
        *error = "only one camera can be active: give it with \"object\"";
        return false;
    }

    // The strength each light's brightness comes to.
    QHash<int, float> brightnessStrength;
    // Everything is checked before anything is changed.
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        for (auto it = op.begin(); it != op.end(); ++it)
            if (const QString why = misfit(it.key(), object); !why.isEmpty()) {
                *error = why;
                return false;
            }
        if (id == lookId || id == restOnId || id == parentId) {
            *error = QString("%1 can't %2 itself")
                         .arg(nameOf(object), id == lookId ? "look at" : id == restOnId ? "rest on" : "be the parent of");
            return false;
        }
        QSet<int> checked;
        for (auto it = op.begin(); it != op.end(); ++it) {
            if (!channelFields().contains(it.key()))
                continue;
            const Channel channel = channelFields().value(it.key());
            if (checked.contains(int(channel)))
                continue;
            checked.insert(int(channel));
            const bool keyed = trackFor(object.tracks, channel) != nullptr;
            const QString channelText = channelName(channel);
            if (keyed && !hasFrame && !rest) {
                *error = QString("%1 has keys on %2 (at %3), so say which you mean: add \"frame\": n to set a key "
                                 "there, or \"rest\": true to change the value under the keys")
                             .arg(nameOf(object), channelText,
                                  [&] {
                                      QStringList frames;
                                      for (const Key &key : trackFor(object.tracks, channel)->keys)
                                          frames << QString::number(key.frame);
                                      if (frames.size() > 8)
                                          frames = frames.mid(0, 8) << "...";
                                      return "frames " + frames.join(", ");
                                  }());
                return false;
            }
            if (!keyed && hasFrame) {
                *error = QString("%1 has no keys on %2, so \"frame\" has nothing to set a key in: leave \"frame\" "
                                 "out to set the value, or start keys with {\"op\": \"key\", \"object\": %3, "
                                 "\"channel\": \"%2\", \"frame\": %4}")
                             .arg(nameOf(object), channelText, nameOf(object))
                             .arg(frame);
                return false;
            }
        }
        if (op.contains("brightness")) {
            // The strength that gives the brightness asked for at the point
            // the light is turned to, from where it will stand.
            QVector3D from = object.position;
            if (op.contains("position"))
                from = vec(op.value("position"));
            if (op.contains("move"))
                from += vec(op.value("move"));
            double distance = 0;
            if (object.kind != "sun") {
                if (!op.contains("lookAt")) {
                    *error = QString("brightness on %1 needs lookAt in the same operation: the light it gives "
                                     "depends on how far away what it lights is")
                                 .arg(kindOf(object));
                    return false;
                }
                distance = ((lookId >= 0 ? centreOf(run.shownObject(lookId)) : lookPoint) - from).length();
            }
            const double strength =
                LightLevel::strengthFor(object.kind, op.value("brightness").toDouble(), distance);
            if (strength > maxStrength) {
                *error = QString("brightness %1 at %2 units away needs a strength of %3, more than %4: move the "
                                 "light closer, or ask for less")
                             .arg(op.value("brightness").toDouble())
                             .arg(distance, 0, 'f', 1)
                             .arg(strength, 0, 'f', 0)
                             .arg(maxStrength);
                return false;
            }
            brightnessStrength.insert(id, float(tidy(float(strength))));
        }
        if (op.contains("parent") && parentId > 0 && backend.descendantsOf({id}).contains(parentId)) {
            *error = QString("%1 can't be parented to %2, which is one of its own children: that would make a loop")
                         .arg(nameOf(object), nameOf(run.object(parentId)));
            return false;
        }
    }

    backend.setCurrentFrame(hasFrame ? frame : run.first());
    // A value given with no frame is the stored one, exactly; in a scene
    // with keys the window's setters would take it back through any
    // animated parent's carry at the frame shown, so it goes in directly.
    const bool direct = !hasFrame && (rest || backend.animated());

    // Where each object goes, worked out for all of them before any moves,
    // so a parent and its child in one list each end where asked.
    const bool moves = op.contains("position") || op.contains("move") || op.contains("rotation") || op.contains("rotate")
                    || op.contains("scale") || op.contains("scaleBy") || op.contains("lookAt") || op.contains("restOn")
                    || onFloor;
    struct Place {
        int id;
        QVector3D position, rotation, scale;
    };
    QVector<Place> places;
    if (moves) {
        for (int id : ids) {
            const SceneObject &base = hasFrame ? run.shownObject(id) : run.object(id);
            Place place{id, base.position, base.rotation, base.scale};
            if (op.contains("position"))
                place.position = vec(op.value("position"));
            if (op.contains("move"))
                place.position += vec(op.value("move"));
            if (op.contains("rotation"))
                place.rotation = vec(op.value("rotation"));
            if (op.contains("rotate"))
                place.rotation += vec(op.value("rotate"));
            if (op.contains("scale"))
                place.scale = scaleOf(op.value("scale"));
            if (op.contains("scaleBy"))
                place.scale *= scaleOf(op.value("scaleBy"));
            if (op.contains("lookAt")) {
                const QVector3D point = lookId >= 0 ? centreOf(run.shownObject(lookId)) : lookPoint;
                if ((point - place.position).length() < 1e-6f) {
                    *error = QString("%1 is at the point it is to look at, so it has no way to face").arg(nameOf(run.object(id)));
                    return false;
                }
                place.rotation = lookRotation(place.position, point);
            }
            if (op.contains("restOn") || onFloor) {
                SceneObject placed = run.object(id);
                placed.position = place.position;
                placed.rotation = place.rotation;
                placed.scale = place.scale;
                const auto box = worldBox(placed);
                if (!box) {
                    *error = QString("%1 has an empty mesh, so it has no bottom to rest").arg(nameOf(placed));
                    return false;
                }
                const auto under = onFloor ? std::optional<Box>() : worldBox(run.shownObject(restOnId));
                if (!onFloor && !under) {
                    *error = QString("restOn: %1 has an empty mesh, so it has no top to rest on").arg(nameOf(run.object(restOnId)));
                    return false;
                }
                const float top = onFloor ? 0.0f : under->max.y();
                place.position.setY(tidy(place.position.y() + top - box->min.y()));
            }
            places << place;
        }
        // One object at a time, parents before their children: a parent's
        // move carries its children, and each child then goes where it was
        // asked to, worked out before anything moved, so nothing is carried
        // twice. setTransform() keys typed turns as typed, where a drag of
        // several would key each nearest the track's own.
        auto depth = [&](int id) {
            int levels = 0;
            for (int up = backend.parentOf(id); up > 0 && levels <= run.stored().size(); up = backend.parentOf(up))
                ++levels;
            return levels;
        };
        std::stable_sort(places.begin(), places.end(), [&](const Place &a, const Place &b) { return depth(a.id) < depth(b.id); });
        // Only the channels the operation names are written; the others
        // keep what an earlier parent's move carried them to.
        const bool movesPosition = op.contains("position") || op.contains("move") || op.contains("restOn") || onFloor;
        const bool turns = op.contains("rotation") || op.contains("rotate") || op.contains("lookAt");
        const bool scales = op.contains("scale") || op.contains("scaleBy");
        for (const Place &place : std::as_const(places)) {
            if (direct) {
                if (movesPosition)
                    backend.setRestValue(place.id, "position", place.position);
                if (turns)
                    backend.setRestValue(place.id, "rotation", place.rotation);
                if (scales)
                    backend.setRestValue(place.id, "scale", place.scale);
            } else {
                const SceneObject shown = run.shownObject(place.id);
                backend.setTransform(place.id, movesPosition ? place.position : shown.position,
                                     turns ? place.rotation : shown.rotation, scales ? place.scale : shown.scale);
            }
        }
    }

    // The other channels, each object on its own: a key at the frame, the
    // rest value, or the value as the window's setters set it.
    for (int id : ids) {
        auto channel = [&](const QString &field, const QString &name, const QVector3D &restValue,
                           const std::function<void()> &set) {
            if (!op.contains(field))
                return;
            Channel c;
            channelFromName(name, &c);
            if (rest && trackFor(run.object(id).tracks, c))
                backend.setRestValue(id, name, restValue);
            else
                set();
        };
        QColor rgb;
        color(op.value("color"), &rgb);
        channel("color", "color", colorValue(rgb), [&] { backend.setColors({id}, rgb); });
        for (const QString field : {"metallic", "roughness", "emission"}) {
            const double value = op.value(field).toDouble();
            channel(field, field, {float(value), 0, 0}, [&] { backend.setMaterial({id}, field, value); });
        }
        // Glass has no channel to key.
        for (const QString field : {"transmission", "ior"})
            if (op.contains(field))
                backend.setMaterial({id}, field, op.value(field).toDouble());
        const double strength = op.value("strength").toDouble();
        channel("strength", "strength", {float(strength), 0, 0}, [&] { backend.setStrength({id}, strength); });
        const float lit = brightnessStrength.value(id);
        channel("brightness", "strength", {lit, 0, 0}, [&] { backend.setStrength({id}, lit); });
        const double fov = op.value("fov").toDouble();
        channel("fov", "fov", {float(fov), 0, 0}, [&] { backend.setFieldOfView({id}, fov); });
        // Focus before blur, so a blur turned on doesn't pick a focus of
        // its own.
        if (op.contains("focus")) {
            double distance = focus.toDouble();
            if (!focus.isDouble()) {
                const QVector3D point = focusId >= 0 ? centreOfBounds(run.shownObject(focusId)) : focusPoint;
                distance = depthAlong(run.shownObject(id), point);
                if (distance < minFocus || distance > maxFocus) {
                    const QString what = focusId >= 0 ? nameOf(run.object(focusId)) : QString("the point");
                    *error = distance < minFocus
                                 ? QString("focus: %1 is not in front of %2, so it can't be focused on").arg(what, nameOf(run.object(id)))
                                 : QString("focus: %1 is %2 ahead of %3, past the farthest focus, %4")
                                       .arg(what, number(distance), nameOf(run.object(id)), number(maxFocus));
                    return false;
                }
            }
            channel("focus", "focus", {float(distance), 0, 0}, [&] { backend.setFocus({id}, distance); });
        }
        const double blur = op.value("blur").toDouble();
        channel("blur", "blur", {float(blur), 0, 0}, [&] { backend.setBlur({id}, blur); });
        const bool visible = op.value("visible").toBool();
        channel("visible", "visible", {visible ? 1.0f : 0.0f, 0, 0}, [&] { backend.setVisible(id, visible); });
    }

    // A value equal to what is shown at the frame changes nothing in the
    // setters, but "frame" promises a key there.
    if (hasFrame) {
        for (int id : ids) {
            QSet<int> done;
            for (auto it = op.begin(); it != op.end(); ++it) {
                if (!channelFields().contains(it.key()))
                    continue;
                const Channel c = channelFields().value(it.key());
                const SceneObject object = run.object(id);
                if (done.contains(int(c)) || hasKey(object.tracks, c, frame))
                    continue;
                done.insert(int(c));
                backend.setKeyAt(id, channelName(c), frame, channelValue(ownPose(object, frame), c));
            }
        }
    }

    // Settings no key holds.
    QList<int> list(ids.cbegin(), ids.cend());
    if (op.contains("shading"))
        backend.setShading(list, op.value("shading").toString());
    // Paths relative to the scene's folder, as the file has them.
    if (op.contains("texture"))
        backend.setTexture(list, op.value("texture").toVariant());
    if (op.contains("angle"))
        backend.setSpotAngle(list, op.value("angle").toDouble());
    if (op.contains("shadows"))
        backend.setCastsShadow(list, op.value("shadows").toBool());
    if (op.contains("name"))
        backend.rename(ids.first(), op.value("name").toString().trimmed());
    if (op.contains("active"))
        backend.setActiveCamera(ids.first());
    if (op.contains("collection"))
        backend.setCollection(list, group);
    if (op.contains("parent")) {
        if (parentId > 0)
            backend.setParent(list, parentId);
        else
            backend.clearParent(list);
    }
    backend.setCurrentFrame(run.first());
    return true;
}

// Whether an object can be cut by, or joined with, the other as it stands.
bool canCutBy(const Run &run, int id, int with, QString *error) {
    const SceneObject &object = run.object(id), &other = run.object(with);
    if (id == with)
        *error = QString("with: %1 is the object itself").arg(nameOf(other));
    else if (!other.hasMesh())
        *error = QString("with: %1 is %2, which has no shape to cut by").arg(nameOf(other), kindOf(other));
    else if (!run.backend.canCut(id, with))
        *error = QString("with: %1 is itself shaped by %2, so it can't shape it in turn").arg(nameOf(other), nameOf(object));
    else
        return true;
    return false;
}

// What each boolean among these objects' modifiers that does nothing has
// wrong with it, for the result: later operations may yet put it right.
void reportTroubles(const Run &run, const QVector<int> &ids, Outcome *outcome) {
    QJsonArray list;
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (cutBy(object).isEmpty())
            continue;
        const QVector<ModifierTrouble> troubles = modifierTroubles(object);
        for (qsizetype i = 0; i < troubles.size(); ++i) {
            const Modifier &modifier = object.modifiers[i];
            if (modifier.type != Modifier::Boolean || troubles[i] == ModifierTrouble::None)
                continue;
            const int with = run.backend.withKey(modifier.with);
            list << QString("%1's modifier %2 does nothing: %3")
                        .arg(nameOf(object)).arg(i).arg(troubleText(troubles[i], with < 0 ? QString() : run.object(with).name));
        }
    }
    if (!list.isEmpty())
        outcome->extra.insert("trouble", list);
}

// A modifier's fields set on the one at index, which is of type.
bool configureModifier(Run &run, int id, int index, const QJsonObject &fields, QString *error) {
    Backend &backend = run.backend;
    const Modifier modifier = run.object(id).modifiers[index];
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const int owner = modifierFieldType(it.key());
        if (owner >= 0 && owner != int(modifier.type)) {
            *error = QString("%1 is %2 field, and modifier %3 of %4 is %5")
                         .arg(it.key(), modifierFieldOwner(it.key()))
                         .arg(index)
                         .arg(nameOf(run.object(id)), withArticle(modifierTypeName(modifier.type)));
            return false;
        }
    }
    if (fields.contains("axes")) {
        const QJsonArray axes = fields.value("axes").toArray();
        backend.setMirrorAxes(id, index, axes[0].toBool(), axes[1].toBool(), axes[2].toBool());
    }
    if (fields.contains("count"))
        backend.setArrayCount(id, index, fields.value("count").toInt());
    if (fields.contains("offset"))
        backend.setArrayOffset(id, index, vec(fields.value("offset")));
    if (fields.contains("levels"))
        backend.setSubdivisionLevels(id, index, fields.value("levels").toInt());
    if (fields.contains("with")) {
        const int with = run.resolve(fields.value("with"), "with", error);
        if (with < 0 || !canCutBy(run, id, with, error))
            return false;
        backend.setBooleanWith(id, index, with);
    }
    if (fields.contains("how"))
        backend.setBooleanHow(id, index, fields.value("how").toString());
    if (fields.contains("keep"))
        backend.setBooleanKeep(id, index, fields.value("keep").toBool());
    if (fields.contains("enabled"))
        backend.setModifierEnabled(id, index, fields.value("enabled").toBool());
    return true;
}

// Adds a modifier of the fields' type and sets its fields; its place, or -1.
int addModifier(Run &run, int id, const QJsonObject &fields, QString *error) {
    const SceneObject &object = run.object(id);
    if (!object.hasMesh()) {
        *error = QString("%1 is %2, and only objects with a mesh have modifiers").arg(nameOf(object), kindOf(object));
        return -1;
    }
    if (object.modifiers.size() >= maxModifiers) {
        *error = QString("%1 has %2 modifiers already, the most an object can have").arg(nameOf(object)).arg(maxModifiers);
        return -1;
    }
    if (fields.value("type").toString() == "boolean") {
        const int with = run.resolve(fields.value("with"), "with", error);
        if (with < 0 || !canCutBy(run, id, with, error))
            return -1;
        const int index = run.backend.addBoolean(id, with, fields.value("how").toString("difference"));
        QJsonObject rest = fields;
        rest.remove("with");
        return configureModifier(run, id, index, rest, error) ? index : -1;
    }
    const int index = run.backend.addModifier(id, fields.value("type").toString());
    if (index < 0) {
        *error = QString("%1 can't take %2 modifier").arg(nameOf(object), withArticle(fields.value("type").toString()));
        return -1;
    }
    return configureModifier(run, id, index, fields, error) ? index : -1;
}

bool applyAdd(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const QString made = op.value("op").toString();
    const QString kind = makesShape(made) ? importedKind : op.value("kind").toString();
    int id = -1;
    if (makesShape(made)) {
        const std::optional<PolyMesh> mesh = shapeFrom(op, error);
        if (!mesh)
            return false;
        id = backend.addMesh(*mesh);
        // Named after what made it until it is given a name.
        backend.rename(id, made.left(1).toUpper() + made.mid(1));
    } else if (kind == importedKind) {
        PolyMesh mesh;
        parseMesh(op.value("mesh"), &mesh, error);
        id = backend.addMesh(mesh);
    } else {
        id = backend.add(kind);
    }
    if (id < 0) {
        *error = QString("%1 couldn't be added").arg(withArticle(kind));
        return false;
    }
    outcome->ids << id;
    // Its own fields, then the modifiers (an array's default step is the
    // object's width as scaled), then resting it on something, which takes
    // the shape the modifiers make.
    QJsonObject fields = op, resting;
    for (const char *field : {"op", "kind", "mesh", "modifiers"})
        fields.remove(field);
    if (makesShape(made))
        for (const char *field : {"profile", "segments", "degrees", "outline", "holes", "depth", "path", "radius", "closed", "twist", "scales"})
            fields.remove(field);
    for (const char *field : {"restOn", "onFloor"})
        if (fields.contains(field))
            resting.insert(field, fields.take(field));
    if (!fields.isEmpty() && !applySet(run, {id}, fields, error))
        return false;
    const QJsonArray modifiers = op.value("modifiers").toArray();
    if (!modifiers.isEmpty() && !run.object(id).hasMesh()) {
        *error = misfit("modifiers", run.object(id));
        return false;
    }
    for (const QJsonValue &modifier : modifiers)
        if (addModifier(run, id, modifier.toObject(), error) < 0)
            return false;
    reportTroubles(run, {id}, outcome);
    return resting.isEmpty() || applySet(run, {id}, resting, error);
}

bool applyDuplicate(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const int count = op.contains("count") ? op.value("count").toInt() : 1;
    const QVector3D offset = op.contains("offset") ? vec(op.value("offset")) : QVector3D();
    if (ids.size() > 1 && op.contains("name")) {
        *error = "name names one copy: duplicate one object at a time to name its copies";
        return false;
    }
    // Backend::duplicate() nudges a copy aside so it shows in the window;
    // here it goes exactly where the offset says, its keys with it.
    const QVector3D nudge(0.5f, 0, 0.5f);
    QVector<QHash<QString, QString>> copies(count); // Of each round, by their originals.
    for (int id : ids) {
        for (int i = 1; i <= count; ++i) {
            const int copy = op.value("linked").toBool() ? backend.duplicateLinked(id) : backend.duplicate(id);
            if (copy < 0) {
                *error = QString("%1 couldn't be copied").arg(nameOf(run.object(id)));
                return false;
            }
            const QVector3D shift = offset * float(i) - nudge;
            const SceneObject object = run.object(copy);
            backend.setRestValue(copy, "position", object.position + shift);
            if (const Track *track = trackFor(object.tracks, Channel::Position))
                for (const Key &key : track->keys)
                    backend.setKeyAt(copy, "position", key.frame, key.value + shift, easeName(key.ease));
            if (op.contains("name")) {
                const QString name = op.value("name").toString().trimmed();
                backend.rename(copy, i == 1 ? name : QString("%1 %2").arg(name).arg(i));
            }
            outcome->ids << copy;
            copies[i - 1].insert(run.object(id).key, run.object(copy).key);
        }
    }
    // A copy is cut by the copy of what cuts its original, where that was
    // copied too.
    for (int copy : std::as_const(outcome->ids)) {
        const QVector<Modifier> modifiers = run.object(copy).modifiers;
        for (const QHash<QString, QString> &made : std::as_const(copies)) {
            if (std::find(made.cbegin(), made.cend(), run.object(copy).key) == made.cend())
                continue;
            for (int i = 0; i < modifiers.size(); ++i)
                if (const QString key = made.value(modifiers[i].with); modifiers[i].type == Modifier::Boolean && !key.isEmpty())
                    backend.setBooleanWith(copy, i, backend.withKey(key));
        }
    }
    return true;
}

bool applyModifierOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    QJsonObject fields = op;
    for (const QString field : {"op", "object", "objects", "index", "remove", "apply"})
        fields.remove(field);
    QJsonArray places;
    QStringList baked;
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (!op.contains("index")) {
            const int index = addModifier(run, id, fields, error);
            if (index < 0)
                return false;
            places << index;
            continue;
        }
        if (!object.hasMesh()) {
            *error = QString("%1 is %2, and only objects with a mesh have modifiers").arg(nameOf(object), kindOf(object));
            return false;
        }
        const int size = int(object.modifiers.size());
        int index = op.value("index").toInt();
        if (index < 0)
            index += size;
        if (index < 0 || index >= size) {
            *error = size == 0 ? QString("%1 has no modifiers; add one with \"type\"").arg(nameOf(object))
                               : QString("%1 has %2 modifier%3, 0 to %4 (or -1 for the last), and %5 isn't one of them")
                                     .arg(nameOf(object))
                                     .arg(size)
                                     .arg(size == 1 ? "" : "s")
                                     .arg(size - 1)
                                     .arg(op.value("index").toInt());
            return false;
        }
        const Modifier modifier = object.modifiers[index];
        if (op.contains("type") && op.value("type").toString() != modifierTypeName(modifier.type)) {
            *error = QString("modifier %1 of %2 is %3, not %4")
                         .arg(index)
                         .arg(nameOf(object), withArticle(modifierTypeName(modifier.type)), withArticle(op.value("type").toString()));
            return false;
        }
        if (op.contains("remove")) {
            backend.removeModifier(id, index);
        } else if (op.contains("apply")) {
            if (!modifier.enabled) {
                *error = QString("modifier %1 of %2 is disabled, so applying it would bake nothing: enable it first, or remove it")
                             .arg(index)
                             .arg(nameOf(object));
                return false;
            }
            const SceneObject before = object;
            QHash<QString, QString> namesOf;
            for (const QString &key : cutBy(before))
                if (const int with = backend.withKey(key); with >= 0)
                    namesOf.insert(key, run.object(with).name);
            if (!backend.applyModifier(id, index)) {
                *error = QString("modifier %1 of %2 can't be applied").arg(index).arg(nameOf(before));
                const QVector<ModifierTrouble> troubles = modifierTroubles(before);
                for (int i = 0; i <= index; ++i)
                    if (before.modifiers[i].type == Modifier::Boolean && troubles.value(i) != ModifierTrouble::None) {
                        const int with = backend.withKey(before.modifiers[i].with);
                        *error += QString(": %1 does nothing, as %2")
                                      .arg(i == index ? QString("it") : QString("modifier %1").arg(i),
                                           troubleText(troubles[i], with < 0 ? QString() : run.object(with).name));
                        break;
                    }
                return false;
            }
            // What was there only to make the cut has gone with it.
            for (const QString &key : cutBy(before))
                if (backend.withKey(key) < 0)
                    baked << namesOf.value(key);
        } else if (!configureModifier(run, id, index, fields, error)) {
            return false;
        }
        places << index;
    }
    outcome->ids = ids;
    outcome->ids.removeIf([&](int id) { return run.rowOf(id) < 0; });
    outcome->extra.insert("modifiers", places);
    if (!baked.isEmpty())
        outcome->extra.insert("removedWithIt", QJsonArray::fromStringList(baked));
    reportTroubles(run, outcome->ids, outcome);
    return true;
}

QString framesText(const Track &track) {
    QStringList frames;
    for (const Key &key : track.keys)
        frames << QString::number(key.frame);
    if (frames.size() > 8)
        frames = frames.mid(0, 8) << "...";
    return frames.join(", ");
}

bool applyKey(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const QString name = op.value("channel").toString();
    Channel channel;
    channelFromName(name, &channel);
    QJsonArray entries;
    for (const QJsonValue &entry : op.value("keys").toArray()) {
        QJsonObject key = entry.toObject();
        if (!key.contains("ease") && op.contains("ease"))
            key.insert("ease", op.value("ease"));
        entries << key;
    }
    if (!op.contains("keys")) {
        QJsonObject single{{"frame", op.value("frame")}};
        if (op.contains("value"))
            single.insert("value", op.value("value"));
        if (op.contains("ease"))
            single.insert("ease", op.value("ease"));
        entries << single;
    }
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (!channelFits(channel, object.hasMesh(), object.isLight(), object.isCamera())
            || (channel == Channel::Scale && !object.hasMesh())) {
            *error = QString("%1 is %2, which has no %3 channel").arg(nameOf(object), kindOf(object), name);
            return false;
        }
        for (const QJsonValue &entryValue : entries) {
            const QJsonObject entry = entryValue.toObject();
            const int frame = entry.value("frame").toInt();
            const SceneObject now = run.object(id);
            QVector3D value;
            if (entry.contains("value"))
                keyValue(channel, entry.value("value"), &value, error);
            else
                value = channelValue(ownPose(now, frame), channel);
            QString ease = entry.value("ease").toString();
            const Track *track = trackFor(now.tracks, channel);
            if (ease.isEmpty() && track)
                for (const Key &key : track->keys)
                    if (key.frame == frame)
                        ease = easeName(key.ease);
            if (!backend.setKeyAt(id, name, frame, value, ease) && track && track->keys.size() >= maxKeysPerTrack
                && !hasKey(now.tracks, channel, frame)) {
                *error = QString("%1's %2 track has %3 keys, the most a track can hold")
                             .arg(nameOf(now), name)
                             .arg(maxKeysPerTrack);
                return false;
            }
        }
    }
    outcome->ids = ids;
    return true;
}

bool applyUnkey(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    QVector<int> frames;
    if (op.contains("frame"))
        frames << op.value("frame").toInt();
    for (const QJsonValue &frame : op.value("frames").toArray())
        frames << frame.toInt();
    Channel named = Channel::Position;
    const bool oneChannel = op.contains("channel");
    if (oneChannel)
        channelFromName(op.value("channel").toString(), &named);
    for (int id : ids) {
        const SceneObject object = run.object(id);
        if (object.tracks.isEmpty()) {
            *error = QString("%1 has no keys").arg(nameOf(object));
            return false;
        }
        const Track *only = oneChannel ? trackFor(object.tracks, named) : nullptr;
        if (oneChannel && !only) {
            QStringList channels;
            for (const Track &track : object.tracks)
                channels << channelName(track.channel);
            *error = QString("%1 has no keys on %2; it has keys on %3")
                         .arg(nameOf(object), channelName(named), channels.join(", "));
            return false;
        }
        bool removedAny = false;
        for (const Track &track : object.tracks) {
            if (oneChannel && track.channel != named)
                continue;
            QVector<int> wanted = frames;
            if (wanted.isEmpty())
                for (const Key &key : track.keys)
                    wanted << key.frame;
            for (int frame : std::as_const(wanted)) {
                if (hasKey(object.tracks, track.channel, frame)) {
                    backend.removeKeyAt(id, channelName(track.channel), frame);
                    removedAny = true;
                } else if (oneChannel) {
                    *error = QString("%1 has no %2 key at frame %3; its %2 keys are at %4")
                                 .arg(nameOf(object), channelName(track.channel))
                                 .arg(frame)
                                 .arg(framesText(track));
                    return false;
                }
            }
        }
        if (!removedAny) {
            QStringList all;
            for (int frame : keyFrames(object.tracks))
                all << QString::number(frame);
            *error = QString("%1 has no key at frame %2; its keys are at %3")
                         .arg(nameOf(object))
                         .arg(frames.value(0))
                         .arg(all.join(", "));
            return false;
        }
    }
    outcome->ids = ids;
    return true;
}

bool applyClear(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    for (int id : ids)
        if (run.object(id).tracks.isEmpty()) {
            *error = QString("%1 has no keys to clear").arg(nameOf(run.object(id)));
            return false;
        }
    backend.selectObjects(QList<int>(ids.cbegin(), ids.cend()));
    backend.setCurrentFrame(op.contains("frame") ? op.value("frame").toInt() : run.first());
    backend.clearAnimation();
    backend.select(-1);
    backend.setCurrentFrame(run.first());
    outcome->ids = ids;
    return true;
}

bool applyScene(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    if (op.contains("camera")) {
        const int id = run.resolve(op.value("camera"), "camera", error);
        if (id < 0)
            return false;
        if (!run.object(id).isCamera()) {
            *error = QString("camera: %1 is %2, not a camera").arg(nameOf(run.object(id)), kindOf(run.object(id)));
            return false;
        }
        backend.setActiveCamera(id);
        outcome->ids << id;
    }
    Timing timing = backend.timing();
    if (op.contains("first"))
        timing.first = op.value("first").toInt();
    if (op.contains("last"))
        timing.last = op.value("last").toInt();
    if (op.contains("fps"))
        timing.fps = op.value("fps").toInt();
    if (timing.last < timing.first) {
        *error = QString("the last frame (%1) would be before the first (%2)").arg(timing.last).arg(timing.first);
        return false;
    }
    backend.setTiming(timing);
    RenderSettings render = backend.renderSettings();
    if (op.contains("width"))
        render.width = op.value("width").toInt();
    if (op.contains("height"))
        render.height = op.value("height").toInt();
    if (op.contains("background"))
        color(op.value("background"), &render.background);
    if (op.contains("transparent"))
        render.transparent = op.value("transparent").toBool();
    if (op.contains("environment")) {
        // The whole environment, as the file has it; its image read from
        // the scene's folder, and there now.
        ::Environment environment;
        QString field;
        if (!op.value("environment").isNull())
            EnvironmentFile::fromJson(op.value("environment"), &environment, &field);
        const QString folder = backend.filePath().isEmpty() ? QString() : QFileInfo(backend.filePath()).absolutePath();
        const QString given = environment.image;
        environment.image = EnvironmentFile::resolve(environment.image, folder);
        if (const QString problem = EnvironmentFile::imageProblem(environment); !problem.isEmpty()) {
            *error = QString("environment: the image %1 is %2 (looked for %3; a relative path is from the scene's "
                             "folder)").arg(given, problem, environment.image);
            return false;
        }
        render.environment = environment;
    }
    backend.setRenderSettings(render);
    backend.setCurrentFrame(backend.firstFrame());
    return true;
}

bool applyCollection(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    QString name = op.value("name").toString().trimmed();
    const bool everything = op.contains("removeObjects"), removing = op.contains("remove") || everything;
    if (removing)
        for (const char *field : {"in", "objects", "visible", "rename"})
            if (op.contains(field)) {
                *error = QString("%1 can't go with removing it").arg(field);
                return false;
            }
    QString up;
    if (op.value("in").isString() && (up = run.needGroup(op.value("in").toString(), "in", error)).isEmpty())
        return false;
    QVector<int> ids;
    if (op.contains("objects") && !run.resolveAll(op.value("objects").toArray(), "objects", &ids, error))
        return false;
    // One of the name in the collection given comes before one elsewhere,
    // which would be moved there.
    QString key;
    if (!up.isEmpty() && !name.startsWith('#') && !name.contains('/'))
        key = run.resolveGroup(collectionPath(backend.collections(), up) + " / " + name, "name", error);
    if (key.isEmpty() && error->isEmpty())
        key = run.resolveGroup(name, "name", error);
    if (!error->isEmpty())
        return false;
    const bool make = key.isEmpty();
    // A path makes its last part, in the one the rest of it names.
    if (const qsizetype slash = name.lastIndexOf('/'); make && slash > 0 && !op.contains("in")) {
        if ((up = run.needGroup(name.left(slash), "name", error)).isEmpty())
            return false;
        name = name.mid(slash + 1).trimmed();
    }
    if (make) {
        if (removing || op.contains("rename") || name.isEmpty() || name.startsWith('#') || name.contains('/')) {
            run.needGroup(name, "name", error);
            return false;
        }
        key = backend.addCollection(name, up);
    } else if (op.contains("in") && !backend.moveCollection(key, up)) {
        *error = QString("in: %1 can't go in %2, which is in it").arg(quoted(name), quoted(op.value("in").toString()));
        return false;
    }
    if (removing) {
        outcome->extra.insert("collection", QJsonObject{{"id", key}, {"name", collectionPath(backend.collections(), key)}, {"removed", true}});
        if (everything)
            for (int id : backend.collectionObjects(key))
                outcome->removed << QJsonObject{{"index", run.rowOf(id)}, {"name", run.object(id).name}};
        backend.removeCollection(key, everything);
        return true;
    }
    if (op.contains("rename"))
        backend.renameCollection(key, op.value("rename").toString());
    if (op.contains("visible"))
        backend.setCollectionVisible(key, op.value("visible").toBool());
    if (!ids.isEmpty())
        backend.setCollection(QList<int>(ids.cbegin(), ids.cend()), key);
    outcome->ids = ids;
    outcome->extra.insert("collection", QJsonObject{{"id", key}, {"name", collectionPath(backend.collections(), key)}, {"made", make}});
    return true;
}

bool applyRule(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    Rules rules = backend.rules();
    if (op.contains("remove")) {
        if (op.size() > 2) {
            *error = "remove takes the rule away and goes with no other field";
            return false;
        }
        const QString key = op.value("remove").toString().trimmed().remove('#');
        for (int i = 0; i < rules.size(); ++i)
            if (rules[i].key == key) {
                outcome->extra.insert("rule", QJsonObject{{"id", key}, {"says", ruleText(rules[i], SceneState::of(backend))}, {"removed", true}});
                rules.remove(i);
                backend.setRules(rules);
                return true;
            }
        *error = QString("remove: there is no rule #%1; describe lists them").arg(key);
        return false;
    }
    Rule rule;
    rule.key = freshId();
    rule.kind = op.value("rule").toString();
    if (!ruleKinds().contains(rule.kind)) {
        *error = QString("rule is one of %1.%2").arg(ruleKinds().join(", "), didYouMean(rule.kind, ruleKinds()));
        return false;
    }
    for (const auto &[field, key] : {std::pair("object", &rule.object), std::pair("with", &rule.with)})
        if (op.contains(field)) {
            const int id = run.resolve(op.value(field), field, error);
            if (id < 0)
                return false;
            *key = run.object(id).key;
        }
    if (op.contains("collection") && (rule.collection = run.needGroup(op.value("collection").toString(), "collection", error)).isEmpty())
        return false;
    rule.axis = op.value("axis").toString().toLower();
    for (const auto &[field, amount] : {std::pair("is", &rule.is), std::pair("min", &rule.min), std::pair("max", &rule.max)})
        if (op.contains(field))
            *amount = op.value(field).toDouble();
    rule.within = op.value("within").toDouble(Rule::defaultWithin);
    rule.must = op.value("must").toBool();
    rule.note = op.value("note").toString().trimmed();
    if (rule.kind == "place") {
        if (rule.object.isEmpty()) {
            *error = "place is about one object";
            return false;
        }
        rule.at = op.contains("at") ? vec(op.value("at"))
                                    : rulePlace(SceneState::of(backend), backend.rowOf(run.resolve(op.value("object"), "object", error)));
    } else if (op.contains("at")) {
        *error = "at is for a rule of kind place";
        return false;
    }
    if (*error = ruleProblem(rule); !error->isEmpty())
        return false;
    rules << rule;
    backend.setRules(rules);
    outcome->extra.insert("rule", QJsonObject{{"id", rule.key}, {"says", ruleText(rule, SceneState::of(backend))}});
    return true;
}

bool applyOne(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const QString name = op.value("op").toString();
    if (name == "add" || makesShape(name))
        return applyAdd(run, op, outcome, error);
    if (name == "import") {
        const int parent = op.contains("parent") ? run.resolve(op.value("parent"), "parent", error) : -1;
        if (op.contains("parent") && parent < 0)
            return false;
        QString group;
        if (op.contains("collection") && (group = run.needGroup(op.value("collection").toString(), "collection", error)).isEmpty())
            return false;
        QStringList leftOut;
        if (!importInto(backend, op, &outcome->ids, &leftOut, error))
            return false;
        if (parent >= 0)
            backend.setParent(QList<int>(outcome->ids.cbegin(), outcome->ids.cend()), parent);
        if (!group.isEmpty())
            backend.setCollection(QList<int>(outcome->ids.cbegin(), outcome->ids.cend()), group);
        if (!leftOut.isEmpty())
            outcome->extra.insert("leftOut", QJsonArray::fromStringList(leftOut));
        return true;
    }
    if (name == "scene")
        return applyScene(run, op, outcome, error);
    if (name == "rule")
        return applyRule(run, op, outcome, error);
    if (name == "collection")
        return applyCollection(run, op, outcome, error);
    QVector<int> ids;
    if (!run.targets(op, &ids, error))
        return false;
    if (name == "set") {
        outcome->ids = ids;
        return applySet(run, ids, op, error);
    }
    if (name == "bevel" || name == "inset" || name == "extrudeFaces" || name == "boolean" || name == "attribute" || name == "unwrap") {
        for (int id : std::as_const(ids))
            if (!run.object(id).hasMesh()) {
                *error = QString("%1 is %2, which has no shape to change").arg(nameOf(run.object(id)), kindOf(run.object(id)));
                return false;
            }
        outcome->ids = ids;
        // Objects that share a mesh are changed together by the first of them.
        QHash<QString, QJsonObject> done;
        if (name == "unwrap") {
            QJsonArray reports;
            for (int id : std::as_const(ids)) {
                const SceneObject object = run.object(id);
                if (!done.contains(object.meshId)) {
                    QJsonObject report;
                    if (!unwrapObject(backend, object, op, &report, error))
                        return false;
                    done.insert(object.meshId, report);
                }
                reports << done.value(object.meshId);
            }
            outcome->extra.insert("unwrapped", reports);
            return true;
        }
        if (name != "boolean") {
            for (int id : std::as_const(ids)) {
                const SceneObject object = run.object(id);
                if (std::exchange(done[object.meshId], QJsonObject{{"done", true}}).isEmpty()
                    && !(name == "attribute" ? changeAttribute : changeShape)(backend, object, op, error))
                    return false;
            }
            return true;
        }
        QVector<int> others;
        if (!run.resolveAll(op.value("with").toArray(), "with", &others, error))
            return false;
        QVector<SceneObject> solids;
        for (int other : std::as_const(others)) {
            if (ids.contains(other) || !run.object(other).hasMesh()) {
                *error = QString("with: %1 is %2").arg(nameOf(run.object(other)), ids.contains(other) ? QString("the object itself") : kindOf(run.object(other)) + ", which has no shape");
                return false;
            }
            solids << run.object(other);
        }
        const int object = ids.first();
        if (op.value("live").toBool()) {
            for (int other : std::as_const(others)) {
                if (!canCutBy(run, object, other, error))
                    return false;
                const QJsonObject fields{{"type", "boolean"}, {"with", '#' + run.object(other).key},
                                         {"how", op.value("how").toString("difference")}, {"keep", op.value("keep").toBool()}};
                if (addModifier(run, object, fields, error) < 0)
                    return false;
                backend.hangOn(other, object);
            }
            reportTroubles(run, ids, outcome);
            return true;
        }
        if (!combineObjects(backend, SceneObject(run.object(object)), solids, op.value("how").toString("difference"), error))
            return false;
        if (!op.value("keep").toBool())
            for (int other : std::as_const(others))
                backend.remove(other);
        return true;
    }
    if (name == "remove") {
        for (int id : ids)
            outcome->removed << QJsonObject{{"index", run.rowOf(id)}, {"name", run.object(id).name}};
        for (int id : ids)
            backend.remove(id);
        return true;
    }
    if (name == "link" || name == "unlink") {
        const QString share = op.value("share").toString("both");
        const int to = name == "link" ? run.resolve(op.value("to"), "to", error) : -1;
        if (name == "link" && to < 0)
            return false;
        for (int id : QVector<int>(ids) + (to > 0 ? QVector<int>{to} : QVector<int>()))
            if (!run.object(id).hasMesh()) {
                *error = QString("%1 is %2, which has no mesh or material to share").arg(nameOf(run.object(id)), kindOf(run.object(id)));
                return false;
            }
        const QList<int> list(ids.cbegin(), ids.cend());
        if (to > 0)
            backend.link(list, to, share != "material", share != "mesh");
        else
            backend.unlink(list, share != "material", share != "mesh");
        outcome->ids = ids;
        return true;
    }
    if (name == "duplicate")
        return applyDuplicate(run, ids, op, outcome, error);
    if (name == "parent") {
        const int parent = run.resolve(op.value("parent"), "parent", error);
        if (parent < 0)
            return false;
        for (int id : ids) {
            if (id == parent || backend.descendantsOf({id}).contains(parent)) {
                *error = id == parent ? QString("%1 can't be its own parent").arg(nameOf(run.object(id)))
                                      : QString("%1 can't be parented to %2, which is one of its own children: that would make a loop")
                                            .arg(nameOf(run.object(id)), nameOf(run.object(parent)));
                return false;
            }
        }
        backend.setParent(QList<int>(ids.cbegin(), ids.cend()), parent);
        outcome->ids = ids;
        return true;
    }
    if (name == "unparent") {
        backend.clearParent(QList<int>(ids.cbegin(), ids.cend()));
        outcome->ids = ids;
        return true;
    }
    if (name == "modifier")
        return applyModifierOp(run, ids, op, outcome, error);
    if (name == "key")
        return applyKey(run, ids, op, outcome, error);
    if (name == "unkey")
        return applyUnkey(run, ids, op, outcome, error);
    if (name == "clearAnimation")
        return applyClear(run, ids, op, outcome, error);
    *error = "there is no operation " + quoted(name);
    return false;
}

// How many objects the operation changed beyond those it names, for sharing
// their mesh or their material.
int alsoChanged(const Run &run, const QJsonObject &op, const QVector<int> &ids) {
    static const QStringList shapes{"bevel", "inset", "extrudeFaces", "boolean", "attribute", "unwrap"};
    static const QStringList looks{"color", "metallic", "roughness", "emission", "transmission", "ior", "shading", "texture"};
    const QString name = op.value("op").toString();
    const bool mesh = shapes.contains(name);
    // A key is the object's own, whatever material it has.
    const bool material = name == "set" && !op.contains("frame")
                       && std::any_of(looks.begin(), looks.end(), [&](const QString &field) { return op.contains(field); });
    if (!mesh && !material)
        return 0;
    QSet<QString> seen;
    int users = 0, named = 0;
    for (int id : ids) {
        if (run.rowOf(id) < 0 || !run.object(id).hasMesh())
            continue;
        const QString &shared = mesh ? run.object(id).meshId : run.object(id).materialId;
        ++named;
        if (seen.contains(shared))
            continue;
        seen.insert(shared);
        users += mesh ? run.backend.meshUsers(id) : run.backend.materialUsers(id);
    }
    return users - named;
}

QString opLabel(int index, const QJsonValue &op) {
    const QString name = op.toObject().value("op").toString();
    return name.isEmpty() || !specFor(name) ? QString("Operation %1").arg(index) : QString("Operation %1 (%2)").arg(index).arg(name);
}

QString sentence(const QString &text) {
    if (text.isEmpty())
        return text;
    // Not capitalised: it follows "Operation n (op): ", and it often
    // begins with a field's name, which is spelled as it is typed.
    QString result = text;
    if (!result.endsWith('.') && !result.endsWith('?'))
        result += '.';
    return result;
}
} // namespace

QStringList cutShort(const QVector<SceneObject> &objects) {
    QStringList sentences;
    for (const SceneObject &object : objects) {
        bool cut = false;
        if (!object.modifiers.isEmpty())
            evaluatedMesh(object, &cut);
        if (cut)
            sentences << QString("%1's modifiers stop short: they would make more than %2 faces. Use fewer levels or copies, or a lighter mesh.")
                             .arg(object.name)
                             .arg(maxEvaluatedFaces);
    }
    return sentences;
}

bool applyOps(Backend &backend, const QJsonArray &ops, QJsonArray *results, QString *error, int *failedAt) {
    *failedAt = -1;
    // The whole batch's shape first, so a typo in the last operation is
    // found before the first is applied.
    QVector<QJsonObject> checked;
    for (qsizetype i = 0; i < ops.size(); ++i) {
        if (!ops[i].isObject()) {
            *failedAt = int(i);
            *error = QString("Operation %1 is %2, but an operation is an object like {\"op\": \"add\", \"kind\": \"cube\"}.")
                         .arg(i)
                         .arg(shown(ops[i]));
            return false;
        }
        QJsonObject op = ops[i].toObject();
        QString why;
        if (!checkShape(&op, &why)) {
            *failedAt = int(i);
            *error = opLabel(int(i), ops[i]) + ": " + sentence(why);
            return false;
        }
        checked << op;
    }

    Run run{backend};
    backend.setCurrentFrame(backend.firstFrame());
    backend.beginBatch();
    const auto done = qScopeGuard([&] { backend.endBatch(); });
    QVector<Outcome> outcomes;
    QHash<int, QString> lastName;
    for (qsizetype i = 0; i < checked.size(); ++i) {
        Outcome outcome;
        QString why;
        if (!applyOne(run, checked[i], &outcome, &why)) {
            *failedAt = int(i);
            *error = opLabel(int(i), ops[i]) + ": " + sentence(why);
            return false;
        }
        if (const int others = alsoChanged(run, checked[i], outcome.ids); others > 0)
            outcome.extra.insert("alsoChanged", others);
        for (int id : std::as_const(outcome.ids))
            if (run.rowOf(id) >= 0)
                lastName.insert(id, run.object(id).name);
        outcomes << outcome;
    }

    // The objects by their places once the whole batch is done.
    *results = {};
    for (qsizetype i = 0; i < outcomes.size(); ++i) {
        const Outcome &outcome = outcomes[i];
        QJsonArray objects = outcome.removed;
        for (int id : outcome.ids) {
            const int row = run.rowOf(id);
            objects << QJsonObject{{"index", row >= 0 ? QJsonValue(row) : QJsonValue()},
                                   {"name", row >= 0 ? run.object(id).name : lastName.value(id)},
                                   {"id", row >= 0 ? QJsonValue(run.object(id).key) : QJsonValue()}};
        }
        QJsonObject result{{"op", checked[i].value("op")}, {"objects", objects}};
        if (!outcome.removed.isEmpty())
            result.insert("removed", true);
        for (auto it = outcome.extra.begin(); it != outcome.extra.end(); ++it)
            result.insert(it.key(), it.value());
        *results << result;
    }
    return true;
}

QString opsSummary() {
    QStringList lines;
    for (const OpSpec &spec : specs()) {
        QStringList names;
        for (const Field &field : spec.fields)
            names << field.name;
        lines << QString("  %1  %2").arg(spec.name, -14).arg(names.join(" "));
    }
    return lines.join("\n");
}

QString opsReference() {
    QStringList lines{
        "omablend edit: operations, a JSON array applied in order, all or none.",
        "An object is named by its index in the list (as it stands at that point in the batch) or by its",
        "name; \"objects\" takes a list of them. Numbers are scene units (Y up), angles degrees.",
        "Values go in as given (the rest pose the file stores); with \"frame\" they are keys, as shown there.",
        "A channel with keys needs \"frame\" (sets a key there) or \"rest\": true (the value under the keys);",
        "only \"key\" starts keys.",
        "fieldOfView, spotAngle and castsShadow are read as fov, angle and shadows.",
        ""};
    for (const OpSpec &spec : specs()) {
        lines << QString("%1: %2").arg(spec.name, spec.summary);
        for (const Field &field : spec.fields) {
            QString line = QString("  %1  %2").arg(field.name, -10).arg(typeText(field));
            if (!field.help.isEmpty())
                line += "; " + field.help;
            lines << line;
        }
        lines << "  e.g. " + spec.example << "";
    }
    lines << "Key values: position, rotation, scale [x, y, z]; color \"#rrggbb\" or [r, g, b]; metallic, roughness 0 to 1;"
          << "emission, strength 0 to 1000; fov 5 to 150; visible true or false. Channels by kind: position, rotation,"
          << "visible on all; scale, color, metallic, roughness, emission on meshes; color, strength on lights; fov on cameras."
          << "Results name every object made or changed as {\"index\", \"name\"}, by its place after the whole batch."
          << ""
          << "Textures: \"texture\": {\"image\": ..., \"normal\": ..., \"roughness\": ..., \"size\": 1, \"rotation\": 0} on add or set,"
          << "null removes it. The image multiplies the colour (set the colour \"#ffffff\" to see it as it is); size is the"
          << "scene units one tile covers, whatever the object's scale. A path is a local file, relative to the scene's"
          << "folder; or a builtin pattern, which needs no file and brings its own normal and roughness maps:";
    for (const QString &name : builtinimages::names())
        lines << QString("  builtin:%1  %2; tile %3").arg(name, -9).arg(builtinimages::summary(name)).arg(builtinimages::naturalSize(name));
    lines << "  e.g. {\"op\": \"set\", \"object\": \"Floor\", \"color\": \"#ffffff\", \"texture\": {\"image\": \"builtin:planks\"}}";
    return lines.join("\n");
}
