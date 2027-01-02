#include "sceneopsparts.h"

#include <QHash>
#include <QJsonObject>
#include <algorithm>
#include <utility>

#include "curve.h"
#include "text.h"
#include "blend.h"
#include "attributes.h"
#include "backend.h"
#include "builtinimages.h"
#include "depthoffield.h"
#include "environment.h"
#include "facesteps.h"
#include "lightlevel.h"
#include "modelling.h"
#include "sceneops.h"
#include "sculpt.h"

using namespace sceneops;

// The operations are described once, in a table of each one's fields with
// their types and ranges: the shape check reads it, and so do the help and
// the reference, so what is accepted and what is said to be never drift
// apart. What depends on the scene (references, which kind of object a
// field fits, keys) is checked as each operation is applied.

namespace {

Field objectField() { return {"object", Type::Ref, 0, 0, "the object, by index or name"}; }

Field objectsField() { return {"objects", Type::Refs, 0, 0, "several objects, instead of object; {\"collection\": name} in the list is all in a collection"}; }

// The fields of an object's look, shared by add and set.
QVector<Field> lookFields() {
    QVector<Field> fields{
        {"color", Type::Color, 0, 0, "a mesh's or a light's colour"},
        {"metallic", Type::Number, 0, 1, "mesh; default 0"},
        {"roughness", Type::Number, 0, 1, "mesh; default 0.6"},
        {"emission", Type::Number, 0, SurfaceMaterial::maxEmission, "mesh; glow in its own colour, default 0"},
        {"transmission", Type::Number, 0, 1, "mesh; 1 is clear glass tinted by its colour, default 0; use a low roughness"},
        {"ior", Type::Number, SurfaceMaterial::minIor, SurfaceMaterial::maxIor, "mesh; how strongly glass bends light: water 1.33, glass 1.5 (default), diamond 2.4"},
        {"shading", Type::Shading, 0, 0, "mesh; default auto"},
        {"texture", Type::Texture, 0, 0,
         "mesh: an image on it, {\"image\": \"builtin:wood\" or a path, \"normal\", \"roughness\", \"metallic\", \"occlusion\", "
         "\"emission\", \"opacity\", \"alpha\", \"cutoff\", \"size\", \"rotation\", \"fit\"}; "
         "null removes it"},
        {"vary", Type::Vary, 0, 0,
         "mesh: what changes over its surface by formulas, a list of layers, each {\"where\": formula from 0 to 1, and \"color\", or "
         "\"ramp\" and \"along\", \"roughness\", \"metallic\", \"emission\", \"bump\"}, see omablend guide vary; null removes it"},
        {"visible", Type::Bool, 0, 0, "default true"},
        {"strength", Type::Number, 0, maxStrength, "light; sun default 1, the others 4"},
        {"brightness", Type::Number, 0, 20,
         "light, instead of strength: the light it gives where it looks (1 turns a white surface facing it white); "
         "any but a sun needs lookAt in the same operation"},
        {"angle", Type::Number, minSpotAngle, maxSpotAngle, "spot light's cone in degrees, default 45"},
        {"shape", Type::LightShape, 0, 0, "area light: what it shines from, default rectangle"},
        {"width", Type::Number, LightPanel::minSize, LightPanel::maxSize, "area light, in scene units (a disc's from edge to edge), default 1; larger is softer, not brighter"},
        {"height", Type::Number, 0, maxParallelHeight,
         "camera: no perspective, as in a drawing, and so many scene units from the picture's top to its bottom; 0, the default, has perspective. "
         "Area light that is a rectangle: 0.001 to 1000, default 1"},
        {"shadows", Type::Bool, 0, 0, "light; default true"},
        {"length", Type::Number, minBoneLength, maxBoneLength, "bone: how far it goes along its own Y axis, default 1"},
        {"fov", Type::Number, minFieldOfView, maxFieldOfView, "camera's vertical field of view, default 50; not with a height"},
        {"active", Type::True, 0, 0, "camera: the one renders come from"},
        {"focus", Type::Focus, minFocus, maxFocus,
         "camera: the distance along its view that is sharp; a point or an object is turned into its distance"},
        {"blur", Type::Number, 0, maxBlur,
         "camera: the lens's width in scene units, 0 off (default); 0.5 blurs a product shot's background at 5 units, 1 strongly"},
        {"lookAt", Type::Target, 0, 0, "turn to face a point or an object's centre (-Z forward, no roll)"},
        {"restOn", Type::Ref, 0, 0, "mesh: move along Y so its bottom, its children's too, touches the top of this object"},
        {"onFloor", Type::True, 0, 0, "mesh: move along Y so its bottom, its children's too, touches y = 0"},
        {"onSurface", Type::Ref, 0, 0, "mesh: move along Y so it stands on the ground under it, as a tree on a hillside: on the surface of this object at that place, where restOn goes by its highest point. On a slope it is set in so far that no gap shows under its bottom"},
        {"lean", Type::Number, 0, 90, "with onSurface: turn it square to the slope, by so many degrees at most; default 0, upright"},
    };
    // The layers sit with the rest of the material, after what glass has.
    qsizetype at = 1 + std::distance(fields.cbegin(), std::find_if(fields.cbegin(), fields.cend(), [](const Field &f) { return f.name == "ior"; }));
    for (const LayerNumber &number : layerNumbers())
        fields.insert(at++, {number.name, Type::Number, number.low, number.high, number.help});
    for (const LayerColor &color : layerColors())
        fields.insert(at++, {color.name, Type::Color, 0, 0, color.help});
    return fields;
}

} // namespace

namespace sceneops {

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
        const QVector<Field> ends{
            {"head", Type::Vec3, 0, 0, "bone: where it starts; or give position"},
            {"tail", Type::Vec3, 0, 0, "bone: where it ends, instead of rotation and length; its front is then as near +Z as it can be"},
            {"roll", Type::Number, -360, 360, "bone given by its tail: degrees turned about its own length"},
        };
        add += ends;
        add += {
            {"parent", Type::Ref, 0, 0, "link it to a parent"},
            {"collection", Type::Group, 0, 0, "the collection it goes in, made if there is none"},
            {"mesh", Type::Mesh, 0, 0, "kind mesh: {\"vertices\": [[x,y,z], ...], \"faces\": [[0,1,2,3], ...]}"},
            {"modifiers", Type::Modifiers, 0, 0, "[{\"type\": \"array\", \"count\": 2, \"offset\": [x,y,z]}, ...] as modifier takes them"},
        };
        ops << OpSpec{"add", "Add an object; later operations can name it.", add,
                      "{\"op\": \"add\", \"kind\": \"cube\", \"name\": \"Top\", \"position\": [0, 1, 0], "
                      "\"scale\": [2.4, 0.08, 1.4], \"color\": \"#8b5a2b\"}"};

        // The operations that make a shape take what add does as well.
        const auto making = [&add](QVector<Field> own) {
            for (const Field &field : std::as_const(add))
                if (field.name != "kind" && field.name != "mesh" && field.name != "head" && field.name != "tail" && field.name != "roll")
                    own << field;
            return own;
        };
        ops << OpSpec{"lathe", "Add a solid, or with thickness an open shell, made by turning a profile about the Y axis: vases, bowls, shades, knobs.",
                      making({{"profile", Type::Points2, 2, 0, "required: [radius, height] from one end to the other; radius 0 is on the axis; an end off the axis is closed with a flat disc, unless thickness is given"},
                              {"thickness", Type::Number, 0.00001, 10000, "leave the ends open and make a wall this thick, inward from the profile"},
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
        ops << OpSpec{"curve", "Add a curve with a thickness that stays a curve: pipes, cables, rails, handles to bend again later.",
                      making({{"points", Type::CurvePoints, 0, 0,
                               "required: what it goes through, smoothly; {\"at\": [x, y, z], \"corner\": true} bends sharply, "
                               "\"in\" and \"out\" are handles from the point, \"size\" and \"tilt\" change the section there"},
                              {"radius", Type::Number, Curve::minRadius, Curve::maxRadius, "a round section; default 0.1"},
                              {"profile", Type::Points2, 3, 0, "instead: the section's outline, [x, y] across the path"},
                              {"closed", Type::Bool, 0, 0, "join the end to the start; default false"},
                              {"sides", Type::Whole, Curve::minSides, Curve::maxSides, "round a radius; default 16"},
                              {"steps", Type::Whole, 1, Curve::maxSteps, "pieces each bend is drawn with; default 12"}}),
                      "{\"op\": \"curve\", \"name\": \"Cable\", \"radius\": 0.02, \"points\": [[0, 0, 0], [0.5, 0.3, 0], [1, 0, 0.2]]}"};
        ops << OpSpec{"editCurve", "Reshape a curve: all its points, its section, or one point.",
                      {objectField(), objectsField(),
                       {"point", Type::Index, 0, 0, "the point to change, counting from 0; -1 is the last"},
                       {"insertAfter", Type::Index, 0, 0, "add a point halfway to the next, the path unchanged; or, with at, there"},
                       {"remove", Type::True, 0, 0, "take the point away"},
                       {"at", Type::Vec3, 0, 0, "where the point goes, in the object's own space"},
                       {"corner", Type::Bool, 0, 0, "bend sharply there"},
                       {"smooth", Type::True, 0, 0, "go smoothly through it, in place of a corner or handles"},
                       {"in", Type::Vec3, 0, 0, "the handle before the point, measured from it"},
                       {"out", Type::Vec3, 0, 0, "the handle after it"},
                       {"size", Type::Number, 0, CurvePoint::maxSize, "how large the section is there; default 1"},
                       {"tilt", Type::Number, -36000, 36000, "how far it is turned there, in degrees"},
                       {"points", Type::CurvePoints, 0, 0, "all the points instead, as curve takes them"},
                       {"radius", Type::Number, Curve::minRadius, Curve::maxRadius, "a round section"},
                       {"profile", Type::Points2, 3, 0, "a section of its own"},
                       {"closed", Type::Bool, 0, 0, "join the end to the start, or not"},
                       {"sides", Type::Whole, Curve::minSides, Curve::maxSides, "round a radius"},
                       {"steps", Type::Whole, 1, Curve::maxSteps, "pieces each bend is drawn with"}},
                      "{\"op\": \"editCurve\", \"object\": \"Cable\", \"point\": 1, \"at\": [0.5, 0.6, 0]}"};
        ops << OpSpec{"text", "Add words made solid, which stay text: signs, titles, labels, numbers.",
                      making({{"string", Type::Text, 0, 0, "required: the words; \\n starts a line"},
                       {"font", Type::FontName, 0, 0, "a family installed here (`fc-list : family`), or \"\" for Omablend's own, the same everywhere; default that"},
                       {"bold", Type::Bool, 0, 0, "default false"},
                       {"italic", Type::Bool, 0, 0, "default false"},
                       {"size", Type::Number, Text::minSize, Text::maxSize, "in scene units; a capital is about 0.7 of it; default 1"},
                       {"depth", Type::Number, Text::minDepth, Text::maxSize, "how thick, half to each side along Z; default 0.2"},
                       {"align", Type::TextAlign, 0, 0, "which side of it is at x = 0; default center"},
                       {"width", Type::Number, 0, 1000000, "breaks longer lines between words; default 0, never"},
                       {"lineSpacing", Type::Number, 0, 10, "beside the font's own; default 1"},
                       {"letterSpacing", Type::Number, -1, 10, "more between letters, as a share of the size; default 0"},
                       {"steps", Type::Whole, 1, Text::maxSteps, "pieces each bend is drawn with; default 6"}}),
                      "{\"op\": \"text\", \"name\": \"Sign\", \"string\": \"OPEN\", \"size\": 0.4, \"depth\": 0.05, \"bold\": true, \"color\": \"#e8b04a\"}"};
        ops << OpSpec{"editText", "Change a text's words or how they look; what isn't given stays.",
                      {objectField(), objectsField(),
                       {"string", Type::Text, 0, 0, "the words"},
                       {"font", Type::FontName, 0, 0, "a family installed here (`fc-list : family`), or \"\" for Omablend's own, the same everywhere; default that"},
                       {"bold", Type::Bool, 0, 0, "default false"},
                       {"italic", Type::Bool, 0, 0, "default false"},
                       {"size", Type::Number, Text::minSize, Text::maxSize, "in scene units; a capital is about 0.7 of it; default 1"},
                       {"depth", Type::Number, Text::minDepth, Text::maxSize, "how thick, half to each side along Z; default 0.2"},
                       {"align", Type::TextAlign, 0, 0, "which side of it is at x = 0; default center"},
                       {"width", Type::Number, 0, 1000000, "breaks longer lines between words; default 0, never"},
                       {"lineSpacing", Type::Number, 0, 10, "beside the font's own; default 1"},
                       {"letterSpacing", Type::Number, -1, 10, "more between letters, as a share of the size; default 0"},
                       {"steps", Type::Whole, 1, Text::maxSteps, "pieces each bend is drawn with; default 6"}},
                      "{\"op\": \"editText\", \"object\": \"Sign\", \"string\": \"CLOSED\"}"};
        ops << OpSpec{"blend", "Add a solid of balls, limbs and boxes that flow softly into one another, which keeps its parts, or change a part of one: animals, handles, roots, hands.",
                      QVector<Field>{{"object", Type::Ref, 0, 0, "the blend to change; left out, one is made"}} + making({
                       {"parts", Type::BlendParts, 0, 0, "required to make one: its parts, joined in this order, each with a name and the fields below that are a part's"},
                       {"soft", Type::Number, 0, Blend::most, "the radius of the fillet where a part meets those before it, in the object's own units; the whole's, or a part's own; "
                        "chosen when left out"},
                       {"detail", Type::Number, Blend::least, Blend::most, "about how wide its faces are; thinner than that is lost; chosen when left out"},
                       {"part", Type::Text, 0, 0, "with object: the part to change by the fields below, or, if it has none of that name, to add"},
                       {"remove", Type::True, 0, 0, "take the part away"},
                       {"before", Type::Text, 0, 0, "put the part before this one, as a cut only cuts those before it"},
                       {"ball", Type::Scale, 0, 0, "a part's: a ball's radius, or one along each axis"},
                       {"box", Type::Scale, 0, 0, "a part's: a box's size edge to edge, or one along each axis"},
                       {"from", Type::Vec3, 0, 0, "a part's: where a limb begins, its end round"},
                       {"to", Type::Vec3, 0, 0, "and where it ends"},
                       {"points", Type::Points3, 2, 0, "a part's: a limb that goes smoothly through these instead"},
                       {"radius", Type::Radii, 0, 0, "a limb's: one, or one for each end or point"},
                       {"flat", Type::Bool, 0, 0, "a limb's: its ends cut straight, as a cylinder's; not with points"},
                       {"round", Type::Number, 0, Blend::most, "how far a box's or a flat limb's edges are rounded; default a tenth of its shortest side"},
                       {"at", Type::Vec3, 0, 0, "a part's: how far it is moved, so a ball's or a box's middle"},
                       {"cut", Type::Bool, 0, 0, "a part's: carve it out of the parts before it"},
                       {"mirror", Type::Sides, 0, 0, "a part's: have it on both sides of the object's own middle across these axes"}}),
                      "{\"op\": \"blend\", \"name\": \"Bird\", \"soft\": 0.08, \"detail\": 0.02, \"parts\": [{\"name\": \"body\", \"ball\": [0.5, 0.35, 0.3]}, "
                      "{\"name\": \"neck\", \"from\": [0.3, 0.1, 0], \"to\": [0.45, 0.45, 0], \"radius\": [0.14, 0.08]}]}"};
        ops << OpSpec{"import", "Add what a glTF (.glb, .gltf), FBX, USD or OBJ file holds.",
                      {{"file", Type::Text, 0, 0, "required: a local path, relative to the scene's folder"},
                       {"name", Type::Text, 0, 0, "the object's; with several, each one's own name follows it"},
                       {"position", Type::Vec3, 0, 0, "where the file's origin goes, default [0, 0, 0]"},
                       {"rotation", Type::Vec3, 0, 0, "degrees, about the file's origin"},
                       {"scale", Type::Number, 0.000001, 1000000, "default 1; a file in millimetres is 0.001"},
                       {"parent", Type::Ref, 0, 0, "link all of them to a parent; those the file has under one of its own stay there"},
                       {"collection", Type::Group, 0, 0, "the collection they go in, made if there is none"}},
                      "{\"op\": \"import\", \"file\": \"chair.glb\", \"position\": [1, 0, 0]}"};
        ops << OpSpec{"bevel", "Cut edges back, flat or rounded; a little of it makes hard shapes look real.",
                      {objectField(), objectsField(),
                       {"width", Type::Number, 0.00001, 10000, "in scene units, whatever the object's scale; default 0.05"},
                       {"segments", Type::Whole, 1, maxBevelSegments, "1 is flat (default), 3 or more rounds"},
                       {"edges", Type::Edges, 0, 0, "default sharp: where faces meet at over 30 degrees; a side takes the sharp edges round it"}},
                      "{\"op\": \"bevel\", \"object\": \"Top\", \"width\": 0.02, \"segments\": 3}"};
        const char *const place = "A place is {\"where\": \"y > 2 and up > 0.7\", \"inside\": object, \"near\": object or [x, y, z], \"within\": 0.3}, all given holding, "
                                  "and takes the faces whose middle is there, as things are at rest. where is a formula of x y z (in the scene; with "
                                  "\"space\": \"object\" along the object's own axes from its middle), height (0 its lowest point to 1 its highest), up (1 "
                                  "faces up, 0 a wall, -1 down), nx ny nz (the way it faces), index, total and numbers painted with attribute. inside "
                                  "needs a closed object. The result says how many faces of how many.";
        ops << OpSpec{"divide",
                      "Cut four-cornered faces into rows and columns: a grid of panels, tiles, keys or windows for inset to work on.",
                      {objectField(), objectsField(),
                       {"faces", Type::Faces, 0, 0, "default all"},
                       {"across", Type::Whole, 1, FaceGrid::most, "how many side by side"},
                       {"up", Type::Whole, 1, FaceGrid::most, "how many above one another, or along Z on what lies flat"},
                       {"size", Type::Number, 0.00001, 10000, "instead of both: about how large each is, in scene units"}},
                      "{\"op\": \"divide\", \"object\": \"Tower\", \"faces\": {\"where\": \"up < 0.5\"}, \"across\": 6, \"up\": 20}"};
        ops << OpSpec{"inset", "Draw a border inside faces, each by itself or as one, and push the middles in or out: panels, tiles, keys, windows.",
                      {objectField(), objectsField(),
                       {"faces", Type::Faces, 0, 0, "default top; a side is the scene's, +Z the front", place},
                       {"amount", Type::Number, 0.00001, 10000, "required: how far in, in scene units"},
                       {"each", Type::Bool, 0, 0, "each face by itself; without it faces side by side are one"},
                       {"depth", Type::Number, -10000, 10000, "then push the middles out, or in when below 0"},
                       {"material", Type::PartOrNull, 0, 0, "what the middles are then made of, by its name (see paint)"}},
                      "{\"op\": \"inset\", \"object\": \"Tower\", \"faces\": {\"where\": \"up < 0.5\"}, \"each\": true, \"amount\": 0.05, \"depth\": -0.04, "
                      "\"material\": \"Glass\"}"};
        ops << OpSpec{"extrudeFaces", "Push faces out along the way they face, or in: after inset, a recess or a raised panel.",
                      {objectField(), objectsField(),
                       {"faces", Type::Faces, 0, 0, "default top; inset and extrudeFaces leave the faces' numbers as they were", place},
                       {"amount", Type::Number, -10000, 10000, "required: out, or in when below 0, in scene units"},
                       {"each", Type::Bool, 0, 0, "each face by itself, the way it faces; without it all go one way, as one"},
                       {"material", Type::PartOrNull, 0, 0, "what the faces are then made of, by its name (see paint)"}},
                      "{\"op\": \"extrudeFaces\", \"object\": \"Box\", \"faces\": \"top\", \"amount\": -0.3}"};
        ops << OpSpec{"boolean", "Cut a solid by others, join them into it, or keep what they share.",
                      {objectField(),
                       {"with", Type::Refs, 0, 0, "required: the other objects, as a list; they are removed unless keep is given"},
                       {"how", Type::Combine, 0, 0, "default difference: object with the others cut out of it"},
                       {"keep", Type::Bool, 0, 0, "leave the other objects in the scene; default false"},
                       {"wears", Type::Wears, 0, 0,
                        "whose materials the faces that come from the others have: their own (other), the default for union, or object's (own), the "
                        "default for the rest"},
                       {"live", Type::Bool, 0, 0,
                        "stay editable: a boolean modifier for each of the others, which stay in the scene undrawn (drawn with keep) and "
                        "linked to object; move or change one and the cut follows; default false"}},
                      "{\"op\": \"boolean\", \"object\": \"Wall\", \"with\": [\"Window\", \"Door\"], \"live\": true}"};

        ops << OpSpec{"sculpt", "Push, smooth or roughen a surface by strokes. It moves points and makes none: remesh first.",
                      {objectField(), objectsField(),
                       {"strokes", Type::Strokes, 0, 0,
                        "required, large shapes first",
                        "brush: " + brushNames().join(", ") + ". at: a place, or several for a line through them, each [x, y, z] in the scene, "
                        "[\"front\", right, up] as a look from that side shows it, from the object's position, or [\"toward\", x, y, z], the way out from its "
                        "middle; \"all\" for inflate, smooth, rough, mask. radius: in scene units. amount: how far out, or in below 0, for draw, inflate, "
                        "crease, rough; a share, 0 to 1, for smooth, flatten, pinch, mask (below 0 undoes the last two). move: [x, y, z], for grab. falloff: " + falloffNames().join(", ")
                        + ". pressure: how much of the amount at each place, 0 to 1"},
                       {"mirror", Type::MirrorAxes, 0, 0, "do each stroke on both sides, across the object's own axis"},
                       {"shape", Type::Text, 0, 0, "into this shape", "The strokes go on the mesh with all of that shape, and what they move is the shape's alone; made if "
                        "it has none of that name"}},
                      "{\"op\": \"sculpt\", \"object\": \"Head\", \"mirror\": \"x\", \"strokes\": [{\"brush\": \"draw\", \"at\": [[\"front\", 0, 0.1], "
                      "[\"front\", 0, -0.1]], \"radius\": 0.1, \"amount\": 0.08}, {\"brush\": \"smooth\", \"at\": \"all\", \"radius\": 0.05}]}"};
        ops << OpSpec{"shape", "Keep another shape a mesh can take, as a smile, and set how much of it shows; key it as \"shape.smile\".",
                      {objectField(), objectsField(),
                       {"name", Type::Text, 0, 0, "required: what it is called, as smile or blink.L; one that is there already is changed"},
                       {"from", Type::Ref, 0, 0, "take its form from this one", "An object with the same points, as a duplicate that was edited: what counts is where "
                        "each point is in its own space, with the shapes it shows and before its modifiers. The object itself keeps what its shapes add up to now. "
                        "Left out, a new shape moves nothing yet, for sculpt with shape to work on"},
                       {"weight", Type::Weight, 0, 0, "0 to 1, or a formula", "0 is none of it and 1 all, and it can go past both. A formula knows what those of drive do, "
                        "and with bone also bend, how many degrees that bone is bent from rest, and bendX, bendY and bendZ, how far about each of its own axes: "
                        "\"min(bend / 90, 1)\" fills an elbow out as it bends"},
                       {"bone", Type::RefOrNull, 0, 0, "whose bend the formula goes by"},
                       {"rename", Type::Text, 0, 0, "a new name"},
                       {"remove", Type::True, 0, 0, "remove it, with its keys"}},
                      "{\"op\": \"shape\", \"object\": \"Head\", \"name\": \"smile\", \"from\": \"Head smiling\", \"weight\": 0.5}"};
        ops << OpSpec{"remesh", "Make a solid's faces anew as even quads, to sculpt; parts that overlap become one skin.",
                      {objectField(), objectsField(),
                       {"size", Type::Number, 0.00001, 10000, "a face's side in scene units, a fifth of the smallest brush; default its longest side / 80"}},
                      "{\"op\": \"remesh\", \"object\": \"Head\", \"size\": 0.02}"};
        ops << OpSpec{"simplify", "Make do with fewer faces, as triangles.",
                      {objectField(), objectsField(), {"faces", Type::Whole, 4, 10000000, "required: how many"}},
                      "{\"op\": \"simplify\", \"object\": \"Rock\", \"faces\": 2000}"};

        ops << OpSpec{"attribute",
                      "Keep a named value on a mesh's points, edges, faces or corners; edits and modifiers carry it along. "
                      "\"uv\", a vector2 on corners, is where a texture lies.",
                      {objectField(), objectsField(),
                       {"name", Type::Text, 0, 0, "required"},
                       {"on", Type::AttributeOn, 0, 0, "needed to make one; a corner is one face's hold on a point"},
                       {"type", Type::AttributeType, 0, 0, "needed to make one; a color is [r, g, b, a]"},
                       {"value", Type::Value, 0, 0, "one value for all of faces, edges or points, or for the whole mesh when none is given"},
                       {"values", Type::Values, 0, 0, "instead of value: one for each point or face, or each face's corners in turn; on edges, one for each of edges"},
                       {"faces", Type::Faces, 0, 0, "with value: only these, or their corners, points or edges", place},
                       {"edges", Type::Edges, 0, 0, "on edges: which"},
                       {"points", Type::Points, 0, 0, "on points, with value: which"},
                       {"remove", Type::True, 0, 0, "remove it"}},
                      "{\"op\": \"attribute\", \"object\": \"Box\", \"name\": \"paint\", \"on\": \"face\", \"type\": \"color\", "
                      "\"faces\": \"top\", \"value\": [1, 0, 0, 1]}"};

        ops << OpSpec{"sharpen",
                      "Mark edges as sharp on a mesh shaded smooth or auto, or unmark them: the light breaks there, and the form stays as it is.",
                      {objectField(), objectsField(),
                       {"edges", Type::Edges, 0, 0, "which; sharp is where faces meet at over 30 degrees, a side takes those of them round it"},
                       {"angle", Type::Number, 0, 180, "instead: those where two faces turn by more than this many degrees"},
                       {"faces", Type::Faces, 0, 0, "instead: the outline of these faces", place},
                       {"clear", Type::True, 0, 0, "unmark them; by itself, unmark all"}},
                      "{\"op\": \"sharpen\", \"object\": \"Can\", \"faces\": \"top\"}"};

        QVector<Field> paint{
            objectField(), objectsField(),
            {"material", Type::PartOrNull, 0, 0, "required: its name on the object, made if there is none and starting plain; one a recipe brings is taken over"},
            {"faces", Type::Faces, 0, 0, "which wear it, taken from what they wore; without it only the material changes", place},
        };
        for (const Field &field : lookFields())
            if (paintLooks().contains(field.name))
                paint << field;
        paint += {{"rename", Type::Text, 0, 0, "its new name"},
                  {"remove", Type::True, 0, 0, "remove it: its faces go back to the object's own"}};
        ops << OpSpec{"paint",
                      "Give some of an object's faces a material of their own: a chair's legs, a window's pane. The object's own colour and "
                      "material, which set changes, are on the rest. How it is shaded stays the whole object's, and these have no keys.",
                      paint,
                      "{\"op\": \"paint\", \"object\": \"Table\", \"material\": \"Top\", \"faces\": \"top\", \"texture\": {\"image\": \"builtin:wood\"}}"};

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
            {"ease", Type::Ease, 0, 0, "frame: how those keys go on to the next"},
            {"rest", Type::True, 0, 0, "set the value under the keys instead"},
            {"position", Type::Vec3, 0, 0, ""},
            {"rotation", Type::Vec3, 0, 0, "degrees"},
            {"scale", Type::Scale, 0, 0, "mesh"},
            {"move", Type::Vec3, 0, 0, "add to position"},
            {"rotate", Type::Vec3, 0, 0, "add to rotation, degrees"},
            {"scaleBy", Type::Scale, 0, 0, "multiply scale"},
            {"alone", Type::True, 0, 0, "leave its children where and as large as they are; without it they are carried, and scaled about its position"},
        };
        set += lookFields();
        set += {
            {"name", Type::Text, 0, 0, "one object only"},
            {"parent", Type::RefOrNull, 0, 0, "link to a parent, or null to unlink"},
            {"collection", Type::GroupOrNull, 0, 0, "put in a collection, made if there is none, or null to take out"},
        };
        ops << OpSpec{"set", "Change objects; move, rotate and scaleBy are relative.", set,
                      "{\"op\": \"set\", \"objects\": [\"Leg\", 3], \"move\": [0, 0.5, 0], \"color\": \"#333333\"}"};

        ops << OpSpec{"remove", "Remove objects; their children go to their parent.", {objectField(), objectsField()},
                      "{\"op\": \"remove\", \"object\": \"Cube\"}"};
        ops << OpSpec{"duplicate", "Copy objects (not their children), keys and modifiers included.",
                      {objectField(), objectsField(),
                       {"name", Type::Text, 0, 0, "the first copy's; the rest are numbered on: \"Leaf\" goes on with \"Leaf 2\", \"Leaf 5\" with \"Leaf 6\"; without it they go on from the object's own"},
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
                      {{"rule", Type::Text, 0, 0, "restsOn, onFloor, touches, apart, size, top (the height of its highest point), gap, place or inView; or accept: what describe says now is meant, so it is quiet until it changes"},
                       {"object", Type::Ref, 0, 0, "the object it is about; for accept with its children, and no object or collection is the whole scene"},
                       {"collection", Type::Group, 0, 0, "or a collection: every object in it"},
                       {"with", Type::Ref, 0, 0, "the other object: for restsOn, touches and gap; for apart and accept when it isn't all of them"},
                       {"axis", Type::Text, 0, 0, "x, y or z: for size, and for gap where it matters"},
                       {"is", Type::Number, -1e6, 1e6, "the amount, for size, top and gap"},
                       {"min", Type::Number, -1e6, 1e6, "or the least"},
                       {"max", Type::Number, -1e6, 1e6, "and the most"},
                       {"within", Type::Number, 0, 1e6, "how far off still counts, default 0.005"},
                       {"at", Type::Vec3, 0, 0, "for place: where; default where it is"},
                       {"what", Type::Text, 0, 0, "for accept: floats, sunk, short, pokes, overlaps, warnings or all (default); of describe --motion slides, jumps, jerks, into, hovers, bends, loops, or motion for all of those"},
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
                       {"width", Type::Number, 0, maxModifierWidth, "bevel: from each edge, in scene units; default 0.05; less where there is no room, told in trouble"},
                       {"segments", Type::Whole, 1, maxBevelSegments, "bevel: 1 (default) is flat, 3 or more is round"},
                       {"angle", Type::Number, 0, 180, "bevel: takes the edges whose faces turn by more degrees than this; default 30"},
                       {"marks", Type::Text, 0, 0, "bevel: instead of angle, the name of an attribute on the edges: takes those above 0, which scale the width; giving angle goes back to that"},
                       {"thickness", Type::Number, 0, maxModifierWidth, "solidify: of the wall, in scene units; default 0.05"},
                       {"side", Type::Number, -1, 1, "solidify: where the wall is, -1 behind the surface (default, so the outside stays), 1 in front, 0 half each"},
                       {"rims", Type::Bool, 0, 0, "solidify: close the open edges, making a solid; default true"},
                       {"even", Type::Bool, 0, 0, "solidify: as thick at corners as between them; default true"},
                       {"with", Type::Ref, 0, 0, "boolean: required, the object to cut by or join; it stays, undrawn, and the cut follows it"},
                       {"how", Type::Combine, 0, 0, "boolean: default difference"},
                       {"keep", Type::Bool, 0, 0, "boolean: draw the other object as well; default false"},
                       {"wears", Type::Wears, 0, 0, "boolean: whose materials the faces from the other object have; default other for union, own for the rest"},
                       {"method", Type::Text, 0, 0, "skin: linear or volume; a skin is added by the skin operation"},
                       {"recipe", Type::Recipe, 0, 0,
                        "recipe: required, what makes the shape: \"builtin:stairs\", the name of one the scene has, or a whole one (omablend recipe)"},
                       {"inputs", Type::Inputs, 0, 0, "recipe: its numbers and objects, {\"steps\": 12, \"curve\": \"Path\"}; a number can be a formula, as drive takes; null puts one back"},
                       {"shows", Type::Text, 0, 0, "recipe: the node to show instead of its result, so two objects can share one and differ in material"},
                       {"remove", Type::True, 0, 0, "remove the modifier at index"},
                       {"apply", Type::True, 0, 0, "bake the modifiers up to index into the mesh"}},
                      "{\"op\": \"modifier\", \"object\": \"Leg\", \"type\": \"array\", \"count\": 2, \"offset\": [-2.2, 0, 0]}"};
        ops << OpSpec{"recipe",
                      "Change a recipe for every object that wears it, by its name.",
                      {{"recipe", Type::Recipe, 0, 0, "required: the whole of it, with the name of the one it replaces"}},
                      "{\"op\": \"recipe\", \"recipe\": {\"name\": \"Posts\", \"inputs\": {\"count\": 5}, \"nodes\": {"
                      "\"post\": {\"node\": \"cylinder\", \"size\": [0.1, 1, 0.1]}, "
                      "\"row\": {\"node\": \"places\", \"count\": \"count\", \"at\": [\"index * 0.5\", 0.5, 0]}, "
                      "\"posts\": {\"node\": \"copy\", \"of\": \"post\", \"on\": \"row\"}}, \"result\": \"posts\"}}"};
        const Field reads{"reads", Type::Reads, 0, 0,
                          "numbers of it read off other objects, as shown at the frame: {\"near\": {\"distance\": [\"Door\", \"Visitor\"]}, \"turn\": {\"object\": \"Crank\", "
                          "\"channel\": \"rotation.x\"}, \"load\": {\"object\": \"Sofa\", \"number\": \"width\"}}, null removes one",
                          "A distance is between the two origins in the scene, and takes nothing beside it. A position, rotation or scale is measured from the parent of "
                          "what is read, as drive measures it; \"space\": \"world\" has it in the scene, and \"from\": \"Engine\" a position or rotation along the axes of another object. "
                          "Read rotations that go round from the parent: in the world they are folded. See omablend guide formulas"};
        ops << OpSpec{"number", "Give an object numbers by name, which its own formulas and those of everything under it can use.",
                      {objectField(), objectsField(),
                       {"numbers", Type::Inputs, 0, 0, "required unless reads is given: {\"width\": 2.1, \"seat\": \"width / 3\"}; a text is a formula, null removes one"}, reads},
                      "{\"op\": \"number\", \"object\": \"Sofa\", \"numbers\": {\"width\": 2.1, \"seat\": \"width / 3\"}}"};
        ops << OpSpec{"drive", "Have formulas set an object's channels, so they follow numbers, the frame, or how far it has come along a path.",
                      {objectField(), objectsField(),
                       {"drives", Type::Inputs, 0, 0,
                        "required: {\"position.x\": \"width / 2\", \"rotation.x\": \"along / 0.45 * 57.2958\"}, null for none; a child's position and "
                        "rotation are from its parent; it knows the numbers of the object and those above it, value (what keys or rest say), along and frame"}, reads},
                      "{\"op\": \"drive\", \"object\": \"Left arm\", \"drives\": {\"position.x\": \"-width / 2 + 0.1\", \"scale.z\": \"depth\"}}"};
        ops << OpSpec{"follow", "Have objects follow a curve; how far along it, in scene units, is the channel along, to key or drive.",
                      {objectField(), objectsField(),
                       {"path", Type::RefOrNull, 0, 0, "the curve; required the first time, null to stop"},
                       {"along", Type::Number, -maxAlong, maxAlong, "how far from its start; past an end it goes straight on, round a closed one"},
                       {"behind", Type::RefOrNull, 0, 0, "keep behind this one, which follows a path too; each of objects then keeps behind the one before"},
                       {"gap", Type::Number, -maxAlong, maxAlong, "how far behind; with several objects also between them"},
                       {"offset", Type::Vec3, 0, 0, "to the left, up and ahead of the path, default [0, 0, 0]"},
                       {"face", Type::Bool, 0, 0, "turn with the path, +Z ahead (a camera or a light looks ahead); default true"},
                       {"turn", Type::Vec3, 0, 0, "turned this much more, for one built facing another way: [0, 90, 0] has its -X ahead"}},
                      "{\"op\": \"follow\", \"objects\": [\"Loco\", \"Wagon 1\", \"Wagon 2\"], \"path\": \"Track\", \"along\": 6, \"gap\": 2.4}"};
        ops << OpSpec{"aim", "Have objects go on facing another, wherever either goes: a camera, a lamp, a head, an eye. See omablend guide follow.",
                      {objectField(), objectsField(),
                       {"target", Type::RefOrNull, 0, 0, "what it faces; required the first time, null to stop"},
                       {"offset", Type::Vec3, 0, 0, "where on it, from its place along its axes, in scene units; default its middle"},
                       {"side", Type::Text, 0, 0, "x|-x|y|-y|z|-z, the side that faces it; default -z for a camera or a light, else z"},
                       {"level", Type::Bool, 0, 0, "kept upright; false turns it the shortest way from how it is, the default for a bone"},
                       {"share", Type::Weight, 0, 0, "0 to 1, how much of the turn, or a formula", "With a number of its own to key, \"share\": \"look\" "
                        "and keys on number.look have a head turn to something and away again. Default 1"},
                       {"most", Type::Number, 0, 180, "the furthest it turns from how it would be, in degrees, as 70 for a head; default 180"}},
                      "{\"op\": \"aim\", \"object\": \"Camera\", \"target\": \"Runner\"}"};
        ops << OpSpec{"reach", "Have a foot or hand bone go with an object, its limb bending to bring it there.",
                      {objectField(), objectsField(),
                       {"target", Type::RefOrNull, 0, 0,
                        "what it goes with; null to stop"},
                       {"bones", Type::Whole, 1, maxReachBones, "how many above it bend; default 2"},
                       {"pole", Type::RefOrNull, 0, 0, "to bend towards"},
                       {"stretch", Type::Bool, 0, 0, "to what is too far off"},
                       {"turn", Type::Bool, 0, 0, "with the target, as a planted foot"}},
                      "{\"op\": \"reach\", \"object\": \"Foot.L\", \"target\": \"Foot target.L\", \"turn\": true}"};
        ops << OpSpec{"skeleton", "Add a whole tree of bones at once, to shape a mesh with: see omablend guide characters.",
                      {{"bones", Type::Bones, 0, 0,
                        "required: name and tail of each, head unless it goes on from its parent's tail, parent by name, and roll about its length"},
                       {"mirror", Type::True, 0, 0, "a .R across x = 0 for every .L that has none, and the other way"},
                       {"parent", Type::Ref, 0, 0, "what those without a parent of their own hang from"},
                       {"collection", Type::Group, 0, 0, "the collection they go in, made if there is none"}},
                      "{\"op\": \"skeleton\", \"mirror\": true, \"bones\": [{\"name\": \"Hips\", \"head\": [0, 1, 0], \"tail\": [0, 1.15, 0]}, "
                      "{\"name\": \"Thigh.L\", \"parent\": \"Hips\", \"head\": [0.1, 1, 0], \"tail\": [0.1, 0.52, 0.02]}, "
                      "{\"name\": \"Shin.L\", \"parent\": \"Thigh.L\", \"tail\": [0.1, 0.08, 0]}]}"};
        ops << OpSpec{"hair", "Grow hair, fur or grass on a surface, which it then moves and bends with. Again changes only what is given: see omablend guide hair.",
                      {objectField(), objectsField(),
                       {"name", Type::Text, 0, 0, "which hair, as one object may have a coat and a mane; default its only one, or \"Hair\""},
                       {"strands", Type::Whole, 1, maxStrands, "how many; default 20000"},
                       {"density", Type::Number, 0, 1e9, "or how many to a square unit"},
                       {"length", Type::Number, 0, maxHairLength, "in scene units; default (and 0) what suits: 1/12 of the longest side"},
                       {"thickness", Type::Number, 0, maxHairLength, "at the root, from side to side; default (and 0) what covers the surface at that many"},
                       {"tipThickness", Type::Number, 0, maxHairLength, "default a quarter of the root's"},
                       {"comb", Type::Comb, 0, 0, "the way it lies, [x, y, z] in the object's own axes, or a Vector3 attribute's name; null for none"},
                       {"lift", Type::Number, 0, 90, "degrees it stands off the surface; default 90, combed 35"},
                       {"droop", Type::Number, 0, 1, "how far it hangs down, 1 for long hair; it is kept out of the object itself; default 0"},
                       {"curl", Type::Number, 0, 1, "default 0"},
                       {"wave", Type::Number, 0, 1, "curl, but from side to side; default 0"},
                       {"turns", Type::Number, 0.25, 12, "how many curls or waves along a strand; default 3"},
                       {"clump", Type::Number, 0, 1, "how much it gathers in tufts; default 0"},
                       {"clumpSize", Type::Whole, 2, maxStrands, "about how many strands to a tuft; default 40"},
                       {"random", Type::Number, 0, 1, "how uneven; default 0.3"},
                       {"color", Type::Color, 0, 0, "at the root; default a brown, #6b4a30"},
                       {"tipColor", Type::ColorOrNull, 0, 0, "default the root's"},
                       {"roughness", Type::Number, 0, 1, "how dull; default 0.3"},
                       {"wind", Type::Vec3, 0, 0, "which way the air goes and how fast, units a second, and it sways at every frame: 1 stirs it, 4 bends it half over, 12 lays it flat; default [0, 0, 0], still air"},
                       {"gust", Type::Number, 0, 1, "how much the wind comes and goes; default 0.5, and 0 bends it and holds it still"},
                       {"shades", Type::Number, 0, 3, "how much lighter and darker strands are than one another, 0 for all alike; default 1"},
                       {"otherColor", Type::ColorOrNull, 0, 0, "some of the strands in another colour, at their roots: grey in brown, straw in grass"},
                       {"otherTip", Type::ColorOrNull, 0, 0, "those at their tips; default otherColor"},
                       {"otherShare", Type::Number, 0, 1, "how many of the strands they are; default 0.3"},
                       {"where", Type::NameOrNull, 0, 0, "a Number attribute, 0 to 1: how thickly it grows at each place"},
                       {"lengthBy", Type::NameOrNull, 0, 0, "another: how much of its length it has there"},
                       {"part", Type::NameOrNull, 0, 0, "only on the faces that wear this material of the object's"},
                       {"seed", Type::Whole, 0, 1000000000, "another number, another arrangement; default 1"},
                       {"rename", Type::Text, 0, 0, "a new name"},
                       {"remove", Type::True, 0, 0, "take it off; without a name, all of it"}},
                      "{\"op\": \"hair\", \"object\": \"Fox\", \"strands\": 40000, \"length\": 0.06, \"comb\": [0, -0.3, -1], \"clump\": 0.3, \"color\": \"#8a4a1c\", \"tipColor\": \"#d9a066\"}"};
        ops << OpSpec{"particles", "Have an object give off many small things: sparks, rain, snow, dust, embers, confetti, leaves, smoke. Again changes only what is given: see omablend guide particles.",
                      {objectField(), objectsField(),
                       {"name", Type::Text, 0, 0, "which particles, as one object may give off several; default its only ones, or \"Particles\""},
                       {"rate", Type::Number, 0, 1e8, "how many a second; default 200"},
                       {"count", Type::Whole, 1, maxParticles, "or how many in all: at once, or spread evenly until `to`"},
                       {"from", Type::Whole, -100000, 100000, "the frame they begin at; default the scene's first. Earlier has the air full already"},
                       {"to", Type::Whole, -100000, 100000, "the last frame any are born; default never"},
                       {"life", Type::Number, 0.01, 1000, "seconds each lasts; default 2"},
                       {"lifeSpread", Type::Number, 0, 1, "how much that differs, as a share; default 0.2"},
                       {"emitFrom", Type::Text, 0, 0, "surface|volume|point: where on the object they leave; default surface"},
                       {"where", Type::NameOrNull, 0, 0, "a Number attribute, 0 to 1: how thickly they leave each place of the surface"},
                       {"part", Type::NameOrNull, 0, 0, "only from the faces that wear this material of the object's"},
                       {"showEmitter", Type::Bool, 0, 0, "false: the object is there only to give them off, and isn't seen"},
                       {"speed", Type::Number, 0, 1000, "units a second they leave with; default 1"},
                       {"speedSpread", Type::Number, 0, 1, "how much that differs; default 0.3"},
                       {"direction", Type::Vec3, 0, 0, "the way they leave, in the object's own axes; default out of the surface, or every way from a point or volume"},
                       {"cone", Type::Number, 0, 180, "degrees off that they may go; default 0"},
                       {"inherit", Type::Number, -2, 2, "how much of the object's own speed they take along; default 0"},
                       {"gravity", Type::Number, -10, 10, "as a share of the real one; below 0 rises; default 1"},
                       {"wind", Type::Vec3, 0, 0, "the air's speed, units a second"},
                       {"turbulence", Type::Number, 0, 100, "how fast the air swirls, units a second"},
                       {"turbulenceSize", Type::Number, 0.001, 1000, "how large the swirls are; default 1"},
                       {"drag", Type::Number, 0, 1000, "how strongly air takes them along: they fall no faster than 9.81 * gravity / drag; default 0, or 1 with wind or turbulence"},
                       {"over", Type::Refs, 0, 0, "what they hit, moving and bending or not"},
                       {"onHit", Type::Text, 0, 0, "bounce|stick|die; default bounce"},
                       {"bounce", Type::Number, 0, 1, "how much of its speed it comes back with; default 0.4"},
                       {"friction", Type::Number, 0, 10, "default 0.3"},
                       {"look", Type::Text, 0, 0, "ball|streak|flake|square|puff; default ball. streak is a line along its way, flake and square are flat, puff is soft smoke"},
                       {"copies", Type::RefOrNull, 0, 0, "instead of a look: an object, of which each is a copy in its own materials"},
                       {"size", Type::Number, 0, 1000, "from side to side; default 0.02, a puff 0.3; of copies how many times as large as the object, default 1"},
                       {"sizeSpread", Type::Number, 0, 1, "default 0.3"},
                       {"sizeOverLife", Type::Shares, 0, 0, "shares of its size from birth to end, as [0, 1, 1, 0]"},
                       {"color", Type::ColorOrNull, 0, 0, "default a light grey; copies keep their object's own"},
                       {"colors", Type::Colors, 0, 0, "or each has one of these"},
                       {"colorOverLife", Type::Colors, 0, 0, "or each goes through these as it ages"},
                       {"glow", Type::Number, 0, 1000, "how brightly it shines, as a material's emission; default 0"},
                       {"glowOverLife", Type::Shares, 0, 0, "shares of that"},
                       {"opacity", Type::Number, 0, 0.99, "of a puff, through its middle; default 0.3"},
                       {"opacityOverLife", Type::Shares, 0, 0, "shares of that"},
                       {"streak", Type::Number, 0, 10, "how many seconds of its way a streak is long; default 0.02"},
                       {"spin", Type::Number, 0, 100, "turns a second about an axis of its own; default 0.7 for flat ones and copies that aren't ahead"},
                       {"ahead", Type::Bool, 0, 0, "true: turned to where it goes, its +Z ahead"},
                       {"roughness", Type::Number, 0, 1, "default 0.5"},
                       {"metallic", Type::Number, 0, 1, "default 0"},
                       {"transmission", Type::Number, 0, 1, "how clear, 1 as drops of water are; default 0"},
                       {"splash", Type::Settings, 0, 0, "what is born where one hits, at most 1000 at each: {\"count\": 5, \"speed\": 1, \"size\": 0.01, ...}, with the fields of how they move and look"},
                       {"burst", Type::Settings, 0, 0, "the same, where one is gone"},
                       {"trail", Type::Settings, 0, 0, "the same, all along its way, with a rate a second instead of a count"},
                       {"seed", Type::Whole, 0, 1000000000, "another number, another arrangement; default 1"},
                       {"rename", Type::Text, 0, 0, "a new name"},
                       {"remove", Type::True, 0, 0, "take them off; without a name, all"}},
                      "{\"op\": \"particles\", \"object\": \"Cloud\", \"rate\": 3000, \"from\": -40, \"speed\": 8, \"direction\": [0, -1, 0], \"look\": \"streak\", \"size\": 0.006, "
                      "\"over\": [\"Ground\"], \"onHit\": \"die\", \"showEmitter\": false, \"splash\": {\"count\": 4, \"speed\": 1.2, \"size\": 0.008}}"};
        ops << OpSpec{"skin", "Have a mesh follow bones: a Skin modifier, and how much each bone holds each point. Again finds it anew.",
                      {objectField(), objectsField(),
                       {"root", Type::Ref, 0, 0, "a bone: it and all bones under it are followed"},
                       {"bones", Type::Refs, 0, 0, "or these"},
                       {"weights", Type::Text, 0, 0,
                        "automatic (default), from where the bones lie at rest, or keep, the mesh's attributes \"weight:Bone name\""},
                       {"method", Type::Text, 0, 0, "linear (default), or volume, which keeps twisted joints full"}},
                      "{\"op\": \"skin\", \"object\": \"Body\", \"root\": \"Hips\"}"};
        ops << OpSpec{"pose", "Set keys on many bones at once at a frame, said as turns from how they lie at rest.",
                      {{"bones", Type::Turns, 0, 0,
                        "by name: degrees about the bone's own axes, X bending it with its end going to the front, Y twisting it, Z to the side; "
                        "or turn and move, scene units along the scene's axes; null as at rest"},
                       {"frame", Type::Whole, Timing::minFrame, lastFrame, "default the scene's first"},
                       {"from", Type::Whole, Timing::minFrame, lastFrame, "begin with the pose the keyed bones have at this frame"},
                       {"flip", Type::True, 0, 0, "from: left for right, by the names' .L and .R"},
                       {"root", Type::Ref, 0, 0, "from: only this bone and those under it; default all"},
                       {"ease", Type::Ease, 0, 0, "how they go on to the next key"}},
                      "{\"op\": \"pose\", \"frame\": 13, \"from\": 1, \"flip\": true}"};
        ops << OpSpec{"key", "Set keys on one channel; this is what starts a channel's animation.",
                      {objectField(), objectsField(),
                       {"channel", Type::Channel, 0, 0, "required"},
                       {"frame", Type::Whole, Timing::minFrame, lastFrame, "one key, or give keys"},
                       {"value", Type::Value, 0, 0, "default: what the object shows there; [x,y,z], a colour, a number or a bool"},
                       {"ease", Type::Ease, 0, 0, "how it goes on to the next key (for every key in keys that gives none); default the key's own, through among through keys, or smooth"},
                       {"each", Type::Whole, -lastFrame, lastFrame, "with several objects: how many frames later each does it than the one before"},
                       {"keys", Type::Keys, 0, 0, "[{\"frame\": 1, \"value\": ..., \"ease\": ...}, ...]"}},
                      "{\"op\": \"key\", \"object\": \"Ball\", \"channel\": \"position\", "
                      "\"keys\": [{\"frame\": 1, \"value\": [0, 0.5, 0]}, {\"frame\": 24, \"value\": [3, 0.5, 0]}]}"};
        ops << OpSpec{"retime", "Change when things happen: move keys in time, or play a range slower or faster, all channels alike.",
                      {{"object", Type::Ref, 0, 0, "default everything with keys"},
                       {"objects", Type::Refs, 0, 0, "or these"},
                       {"from", Type::Whole, Timing::minFrame, lastFrame, "the first frame it is about; default the scene's first (with shift, 0)"},
                       {"to", Type::Whole, Timing::minFrame, lastFrame, "the last; default the end of everything"},
                       {"shift", Type::Whole, -lastFrame, lastFrame, "frames later: all from from on, or only from from to to"},
                       {"stretch", Type::Number, 0.01, 100, "how many times as long from to to takes: 1.2 is 20% slower, 0.5 twice as fast"},
                       {"length", Type::Whole, 1, lastFrame, "or how many frames it takes"},
                       {"ripple", Type::Bool, 0, 0, "what is after to is carried along by a stretch, default true; false leaves it where it is"},
                       {"hold", Type::True, 0, 0, "what is half way at from stops there for the time a shift puts in, instead of taking longer"},
                       {"replace", Type::True, 0, 0, "keys landed on or passed go (the result names them), instead of refusing"},
                       {"keepLast", Type::True, 0, 0, "leave the scene's last frame"}},
                      "{\"op\": \"retime\", \"from\": 40, \"to\": 88, \"stretch\": 1.2}"};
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
        ops << OpSpec{"walk", "Have a character walk along a way on level ground, on two legs or any number: keys for what its feet reach for and for the bone that carries its legs, to edit as any others. ground then puts it on hills and stairs.",
                      {objectField(), objectsField(),
                       {"points", Type::Points2, 1, 0, "the places it walks to, [x, z] each, one after the other, from where it stands"},
                       {"path", Type::Ref, 0, 0, "instead: a curve it walks along, from its start to its end"},
                       {"gait", Type::Text, 0, 0, "walk (default) or trot, which on two legs is a jog"},
                       {"facing", Type::Number, -360, 360, "which way it faces at rest, in degrees from +Z towards +X; default as its toes point, or as four legs stand"},
                       {"speed", Type::Number, 0.0001, 10000, "units a second; default what is usual for legs that long, in a scene in metres"},
                       {"stride", Type::Number, 0.0001, 10000, "how far each foot goes at a time, which on two legs is two steps; default by its legs and speed. For stairs twice the depth of a tread, so that each step is on the next"},
                       {"frame", Type::Whole, Timing::minFrame, lastFrame, "when it begins; default the scene's first. Keys those have from there on are replaced, earlier ones kept"}},
                      "{\"op\": \"walk\", \"object\": \"Hips\", \"points\": [[0, 3], [2, 5]], \"speed\": 1.2}"};
        ops << OpSpec{"ground", "Put a motion made for level ground on a hill, stairs or rubble: feet, by what they reach for, a ball, a wheel, a car. What it makes are ordinary keys, and doing it again begins from the motion as it was before.",
                      {objectField(), objectsField(),
                       {"on", Type::Refs, 0, 0, "the ground: one mesh or several, or a collection, as they are drawn: hidden ones in that are left out. The highest of them at a place counts, but feet stay on the floor they are on, under a bridge or the next turn of a stair; leave out the crowns of trees"},
                       {"body", Type::Refs, 0, 0, "what goes up and down with the feet, and low enough for the legs to reach; default what it was the last time, or the uppermost bone over the legs with keys on its position, [] for none"},
                       {"tilt", Type::Bool, 0, 0, "true: lean what stands with the slope under it; default false. A body on more than two legs always leans with its feet"},
                       {"most", Type::Number, 0, 80, "the most it leans, in degrees; default 35"},
                       {"stride", Type::Number, 0, 50, "how many percent shorter or longer a step may get so that each foot lands on one tread; the walk may then end elsewhere, which is said. Default 0: steps go where they went"},
                       {"level", Type::Number, -lastFrame, lastFrame, "the height of the level ground the motion was made for; default 0"},
                       {"from", Type::Text, 0, 0, "where a key it made was taken away since: \"before\" begins from the motion as it was before the last time, \"now\" takes the keys as they are for a motion on level ground"},
                       {"undo", Type::True, 0, 0, "give back the motion as it was on level ground, of all that was put on the ground with it too"}},
                      "{\"op\": \"ground\", \"objects\": [\"Step.L\", \"Step.R\"], \"on\": [\"Hill\"], \"tilt\": true}"};
        ops << OpSpec{"simulate", "Let solid objects fall, collide, stack and roll until they lie still; what they do becomes ordinary keys.",
                      {objectField(), objectsField(),
                       {"still", Type::Refs, 0, 0, "what they hit, in its true shape: it stands still, or goes where its own keys take it and pushes them; "
                        "default every other mesh seen. Something must be under them, or they fall for ever"},
                       {"from", Type::Whole, Timing::minFrame, lastFrame, "the frame it begins at, with everything where it is then; default the scene's first. Their position and rotation keys from there on are replaced, earlier ones kept"},
                       {"to", Type::Whole, Timing::minFrame, lastFrame, "the frame it ends at; default the scene's last. The result says what still moves then: give it more"},
                       {"made", Type::Made, 0, 0, "wood (default), metal, stone, glass, plastic, rubber, ice, foam, or numbers of your own: {\"density\": 600, \"friction\": 0.5, \"bounce\": 0.25}, "
                        "density in kilograms a cubic unit, bounce 0 to 1. One for all, or one each by the name of an object or a collection, "
                        "still ones too, with \"all\" for the others: {\"Ball\": \"rubber\", \"all\": \"wood\"}"},
                       {"speed", Type::Speeds, 0, 0, "how fast each goes at the start, by its name or its collection's: units a second, {\"Ball\": [5, 0, 0]}, or with a spin in degrees a second about the scene's axes, "
                        "{\"Ball\": {\"move\": [5, 0, 0], \"turn\": [0, 90, 0]}}; left out, one with keys before from goes on as they had it going, and others start at rest"},
                       {"gravity", Type::Vec3, 0, 0, "units a second, each second; default [0, -9.81, 0], for a scene in metres"}},
                      "{\"op\": \"simulate\", \"objects\": [{\"collection\": \"Blocks\"}, \"Ball\"], \"made\": {\"Ball\": \"metal\"}, \"speed\": {\"Ball\": [6, 0, 0]}}"};
        ops << OpSpec{"drape", "Let a mesh, most often a plane, fall over things as cloth until it lies still, and keep that shape: tablecloths, blankets, curtains. Those named together meet and lie on each other.",
                      {objectField(), objectsField(),
                       {"over", Type::Refs, 0, 0, "what it falls on; default every other mesh seen. Begin with it just above and clear of them"},
                       {"pins", Type::Pins, 0, 0, "points that stay where they are, as a curtain's upper corners: by their numbers before it is cut finer, the nearest to a place in the scene, or all along a line between two places, [[x, y, z], [x, y, z]]"},
                       {"made", Type::Fabric, 0, 0, "cotton (default), silk, wool, denim, leather or rubber: how heavy, stiff and rough it is"},
                       {"detail", Type::Whole, 2, 240, "about how many pieces its longest side is cut into, as cloth folds only where it has points; default 60, some 10 seconds of work; twice as many take some 8 times as long"},
                       {"thickness", Type::Number, 0, 100, "how far it stays from what it lies on and from itself, in scene units; default 1/200 of its longest side"},
                       {"frame", Type::Whole, Timing::minFrame, lastFrame, "the frame the others are taken as they are at; default the scene's first"}},
                      "{\"op\": \"drape\", \"object\": \"Tablecloth\", \"over\": [\"Table\"], \"made\": \"silk\"}"};
        ops << OpSpec{"cloth", "Let a mesh move as cloth over frames, in the wind and with what it hangs from and hits as those move: flags, capes, curtains, a cloth pulled off a table. Those named together push each other; one simulated by an operation before only pushes.",
                      {objectField(), objectsField(),
                       {"pins", Type::Pins, 0, 0, "points that are held, and go where the object itself or pinnedTo goes: by their numbers before it is cut finer, the nearest to a place in the scene as it is at from, or all along a line between two places, [[x, y, z], [x, y, z]]. Of several cloths, for each by its name: {\"Cape\": [3, 4]}; made and pinnedTo take the same"},
                       {"pinnedTo", Type::Holder, 0, 0, "an object or a bone the pins go with; default the cloth object, with its own keys and parent"},
                       {"wind", Type::Vec3, 0, 0, "which way the air goes and how fast, units a second: 3 stirs a flag, 8 makes it stream, 15 is a storm; default still air"},
                       {"gust", Type::Number, 0, 1, "how much the wind comes and goes; default 0.5"},
                       {"over", Type::Refs, 0, 0, "what it hits, moving or not; default every other mesh seen. Begin with it clear of them"},
                       {"from", Type::Whole, Timing::minFrame, lastFrame, "the frame it begins at, as its mesh is then; default the scene's first"},
                       {"to", Type::Whole, Timing::minFrame, lastFrame, "the frame it ends at, and stays as it is then; default the scene's last"},
                       {"before", Type::Whole, 0, 2000, "frames it is given to hang and settle first, unseen, with all else as at from; default 0"},
                       {"made", Type::Fabric, 0, 0, "cotton (default), silk, wool, denim, leather or rubber"},
                       {"detail", Type::Whole, 2, 240, "about how many pieces its longest side is cut into; default 40"},
                       {"thickness", Type::Number, 0, 100, "how far it stays from what it hits and from itself, in scene units; default 1/200 of its longest side"}},
                      "{\"op\": \"cloth\", \"object\": \"Flag\", \"pins\": [[[0, 2, 0], [0, 3, 0]]], \"wind\": [8, 0, 1], \"before\": 48}"};
        ops << OpSpec{"scene", "The render settings, the camera renders come from, and the frame range.",
                      {{"width", Type::Whole, RenderSettings::minSize, RenderSettings::maxSize, "render width, default 1920"},
                       {"height", Type::Whole, RenderSettings::minSize, RenderSettings::maxSize, "default 1080"},
                       {"background", Type::Color, 0, 0, "default #404040"},
                       {"transparent", Type::Bool, 0, 0, "default false"},
                       {"exposure", Type::Number, -PictureView::maxExposure, PictureView::maxExposure,
                        "stops brighter or darker, each a doubling or a halving of the light; default 0. render --exposure auto finds one"},
                       {"view", Type::PictureViewName, 0, 0,
                        "filmic lets highlights roll off to white, as a new scene has it; standard ends at white, as an old one does"},
                       {"whiteBalance", Type::Number, PictureView::coolest, PictureView::warmest,
                        "the temperature in kelvin of the light that comes out white, 6500 (default) for daylight, 3200 for lamplight"},
                       {"shutter", Type::Number, 0, RenderSettings::maxShutter,
                        "motion blur: the share of a frame the shutter is open, around its middle; default 0 (none), 0.5 as on film"},
                       {"halo", Type::Bool, 0, 0,
                        "the halo round what glows, in plain and traced renders alike: true, as a new scene has it, or false for neither; an old scene that says nothing has it in plain ones only"},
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

} // namespace sceneops

namespace {

// The brief's and the window's longer names for three fields the file
// spells short.
const QHash<QString, QString> &aliases() {
    static const QHash<QString, QString> map{{"fieldOfView", "fov"}, {"spotAngle", "angle"}, {"castsShadow", "shadows"}};
    return map;
}

} // namespace

namespace sceneops {

QStringList kindNames() { return meshKinds() + QStringList{importedKind} + lightAndCameraKinds() + QStringList{boneKind}; }

QStringList channelNames() {
    return {"position", "rotation", "scale", "color", "metallic", "roughness", "emission", "strength", "fov", "height", "focus", "blur", "visible", "active", "along"};
}

QStringList modifierNames() { return {"mirror", "array", "subdivision", "bevel", "solidify", "boolean", "recipe"}; }

QString number(double value) { return QString::number(value, 'g', 10); }

// To seven digits, as some limits are floats: 0.001 isn't to read 0.001000000047.
QString rangeText(const Field &field) { return QString("%1 to %2").arg(QString::number(field.min, 'g', 7), QString::number(field.max, 'g', 7)); }

// What a type accepts, as the reference and the errors say it.
QString typeText(const Field &field) {
    switch (field.type) {
    case Type::Ref: return takesCollection(field.name) ? "index, name or {\"collection\": name}" : "index or name";
    case Type::Refs: return "[index or name or {\"collection\": name}, ...]";
    case Type::RefOrNull: return "index or name, or null";
    case Type::Group: return "a collection's name";
    case Type::GroupOrNull: return "a collection's name, or null";
    case Type::PartOrNull: return "a name, or null for the object's own";
    case Type::Comb: return "[x, y, z], a name, or null";
    case Type::NameOrNull: return "a name, or null";
    case Type::ColorOrNull: return "\"#rrggbb\" or [r, g, b] 0 to 1, or null";
    case Type::Colors: return "[colour, ...], or null";
    case Type::Shares: return "[number, ...], or null";
    case Type::Settings: return "{\"field\": value, ...}, or null";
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
    case Type::Channel: return channelNames().join("|") + "|number.<name>";
    case Type::Ease: return easeNames().join("|") + " or [x1, y1, x2, y2]";
    case Type::Mesh: return "{\"vertices\", \"faces\"}";
    case Type::Target: return "[x, y, z], index, name or {\"collection\": name}";
    case Type::Focus: return "distance " + rangeText(field) + ", [x, y, z], a name, {\"object\": index or name} or {\"collection\": name}";
    case Type::Modifiers: return "[modifier, ...]";
    case Type::Keys: return "[{\"frame\", \"value\", \"ease\"}, ...]";
    case Type::Value: return "the channel's value";
    case Type::Frames: return "[frame, ...]";
    case Type::ModifierType: return modifierNames().join("|");
    case Type::Recipe: return "\"builtin:name\", \"name\" or {\"name\", \"inputs\", \"nodes\", \"result\"}";
    case Type::Reads: return "{\"name\": {\"distance\": [a, b]} or {\"object\", \"channel\" or \"number\", \"space\" or \"from\"} or null, ...}";
    case Type::Inputs: return "{\"name\": number, text or null, ...}";
    case Type::Axes: return "[x, y, z] of true or false";
    case Type::Index: return "whole number";
    case Type::LightShape: return "rectangle|disc";
    case Type::PictureViewName: return "filmic|standard";
    case Type::Environment: return "{\"kind\": \"studio\"|\"sky\"|\"image\", ...} or null";
    case Type::Texture: return "{\"image\", \"normal\", \"roughness\", \"size\", \"rotation\", \"fit\"} or null";
    case Type::Points2: return "[[x, y], ...]";
    case Type::Points3: return "[[x, y, z], ...]";
    case Type::FontName: return "\"family\"";
    case Type::TextAlign: return "left, center or right";
    case Type::Turns: return "{\"Thigh.L\": [30, 0, 0], \"Hips\": {\"turn\": [0, 5, 0], \"move\": [0, -0.02, 0]}}";
    case Type::Bones: return "[{\"name\", \"head\", \"tail\", \"parent\", \"roll\"}, ...]";
    case Type::BlendParts: return "[{\"name\", and ball, box, from and to, or points, ...}, ...]";
    case Type::Radii: return "number or [number, ...]";
    case Type::Sides: return "x, y, z, several, like \"xz\", or \"\" for none";
    case Type::CurvePoints: return "[[x, y, z] or {\"at\", \"corner\", \"in\", \"out\", \"size\", \"tilt\"}, ...]";
    case Type::Outlines: return "[[[x, y], ...], ...]";
    case Type::Sizes: return "[number, ...]";
    case Type::Faces: return sideNames().join("|") + ", [face, ...] or a place {\"where\", \"inside\", \"near\", \"within\"}";
    case Type::Edges: return "sharp|" + sideNames().join("|") + ", [[a, b], ...] or a place, for the sharp edges round its faces";
    case Type::Share: return "both|mesh|material";
    case Type::Combine: return "difference|union|intersection";
    case Type::Wears: return "own|other";
    case Type::AttributeOn: return "point|edge|face|corner";
    case Type::AttributeType: return "number|whole|flag|vector2|vector3|color";
    case Type::Values: return "[value, ...]";
    case Type::Points: return "[point, ...]";
    case Type::Made: return "material or {object: material}";
    case Type::Speeds: return "{object: [x, y, z] or {\"move\", \"turn\"}}";
    case Type::Pins: return "[point, [x, y, z] or [[x, y, z], [x, y, z]], ...] or {cloth: the same}";
    case Type::Fabric: return "fabric or {cloth: fabric}";
    case Type::Holder: return "object or {cloth: object}";
    case Type::Strokes: return "[{\"brush\", \"at\", \"radius\", \"amount\", \"falloff\", \"move\"}, ...]";
    case Type::Vary: return "[{\"where\", \"color\", \"roughness\", \"bump\"}, ...] or null";
    case Type::Weight: return "a number or a formula";
    case Type::MirrorAxes: return "x, y, z or several, like \"xz\"";
    }
    return {};
}

// What a texture takes, after why one was refused.
QString textureHelp() {
    return QString(". A texture is {\"image\": \"builtin:wood\"} or {\"image\": \"photos/oak.png\"} (relative to the scene's "
                   "folder), with \"normal\", \"roughness\", \"metallic\", \"occlusion\", \"emission\" and \"opacity\" "
                   "pictures, \"alpha\" (cut, soft or solid: what clear parts do), \"cutoff\", \"size\" (scene units per tile), \"rotation\" "
                   "(degrees) and \"fit\" (stretch, keep, face, front, top or side) optional; the builtins are %1")
        .arg(builtinimages::names().join(", "));
}

// The fields of set (and add) that change a channel a key can drive, and
// the channel each one drives.
const QStringList &paintLooks() {
    static const QStringList list = QStringList{"color", "metallic", "roughness", "emission", "transmission", "ior", "texture", "vary"} + layerFields();
    return list;
}

const QHash<QString, Channel> &channelFields() {
    static const QHash<QString, Channel> map{
        {"position", Channel::Position}, {"move", Channel::Position},       {"restOn", Channel::Position},
        {"onFloor", Channel::Position},  {"onSurface", Channel::Position}, {"lean", Channel::Rotation}, {"rotation", Channel::Rotation},   {"rotate", Channel::Rotation},
        {"lookAt", Channel::Rotation},   {"scale", Channel::Scale},         {"scaleBy", Channel::Scale},
        {"color", Channel::Color},       {"metallic", Channel::Metallic},   {"roughness", Channel::Roughness},
        {"emission", Channel::Emission}, {"strength", Channel::Strength},   {"fov", Channel::FieldOfView}, {"height", Channel::Height},
        {"visible", Channel::Visible},   {"brightness", Channel::Strength},
        {"focus", Channel::Focus},       {"blur", Channel::Blur},           {"active", Channel::Active},
    };
    return map;
}

// Pairs of fields that say the same thing two ways.
const QVector<QPair<QString, QString>> &clashes() {
    static const QVector<QPair<QString, QString>> pairs{
        {"object", "objects"}, {"position", "move"}, {"rotation", "rotate"}, {"rotation", "lookAt"},
        {"rotate", "lookAt"},  {"scale", "scaleBy"}, {"restOn", "onFloor"},  {"restOn", "onSurface"}, {"onFloor", "onSurface"}, {"lookAt", "lean"}, {"frame", "rest"},
        {"frame", "keys"},     {"value", "keys"},    {"frame", "frames"},    {"remove", "apply"},
        {"strength", "brightness"}, {"radius", "profile"},   {"position", "head"}, {"rotation", "tail"}, {"length", "tail"},
    };
    return pairs;
}

bool isCollectionRef(const QJsonValue &value) {
    const QJsonObject object = value.toObject();
    return object.size() == 1 && object.value("collection").isString() && !object.value("collection").toString().trimmed().isEmpty();
}

bool takesCollection(const QString &field) { return field == "object" || field == "restOn" || field == "onSurface"; }

// The op with the long names of fields put as the file spells them.
bool normalise(QJsonObject *op, QString *why) {
    // A rule has a field of its own for a collection.
    if (op->value("op").toString() == "rule" && isCollectionRef(op->value("object")) && !op->contains("collection"))
        op->insert("collection", op->take("object").toObject().value("collection"));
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

bool makesShape(const QString &op) { return op == "lathe" || op == "extrude" || op == "sweep" || op == "curve" || op == "text" || op == "blend"; }

bool needsObjects(const QString &op) { return op != "add" && op != "skeleton" && op != "pose" && op != "scene" && op != "import" && op != "collection" && op != "rule" && op != "retime" && op != "recipe" && !makesShape(op); }

} // namespace sceneops

namespace {
// Whether two fields are the same one, said the same way.
bool sameField(const Field &a, const Field &b) {
    return a.name == b.name && a.type == b.type && a.min == b.min && a.max == b.max && a.help == b.help;
}

// What an operation's fields come to when nothing is said twice: its own, and
// which of those another says already it takes as well.
struct OwnFields {
    QVector<Field> own;
    QString also;
};
OwnFields ownFields(const OpSpec &spec) {
    OwnFields fields;
    QVector<Field> left;
    bool one = false, several = false;
    for (const Field &field : spec.fields) {
        if (sameField(field, objectField()))
            one = true;
        else if (sameField(field, objectsField()))
            several = true;
        else
            left << field;
    }
    QStringList also;
    if (one)
        also << (several ? "object or objects" : "object");
    // Those of add's that are the same here, once there are too many to say
    // again.
    const OpSpec *add = specFor("add");
    const auto shared = [&](const Field &field) {
        const Field *same = fieldOf(*add, field.name);
        return same && sameField(*same, field);
    };
    constexpr int many = 10;
    if (spec.name != "add" && std::count_if(left.cbegin(), left.cend(), shared) >= many) {
        QStringList without;
        for (const Field &field : add->fields)
            if (const Field *here = fieldOf(spec, field.name); !here)
                without << field.name;
        also << "every field of add" + (without.isEmpty() ? QString() : " but " + without.join(", "));
        left.removeIf(shared);
    }
    fields.own = left;
    fields.also = also.join("; ");
    return fields;
}

// One operation: what it does, its fields and an example.
// By itself an operation has its example, and its fields in columns. Among all
// the others it has neither, as an agent's shell cuts off what is too long.
QStringList opLines(const OpSpec &spec) {
    const OwnFields fields = ownFields(spec);
    QStringList lines{QString("%1: %2").arg(spec.name, spec.summary)};
    for (const Field &field : fields.own) {
        QString line = QString("  %1  %2").arg(field.name, -10).arg(typeText(field));
        if (!field.help.isEmpty())
            line += "; " + field.help;
        if (!field.more.isEmpty())
            line += ". " + field.more;
        lines << line;
    }
    if (!fields.also.isEmpty())
        lines << (fields.own.isEmpty() ? "  takes " : "  and ") + fields.also;
    lines << "  e.g. " + spec.example;
    return lines;
}

// What the notes at the end are asked for as.
const QString notesPart = "notes";
const QString allParts = "all";
} // namespace

QString opsSummary() {
    QStringList lines;
    for (const OpSpec &spec : specs()) {
        const OwnFields fields = ownFields(spec);
        QStringList names;
        for (const Field &field : fields.own)
            names << field.name;
        if (!fields.also.isEmpty())
            names << (names.isEmpty() ? "" : "+ ") + fields.also;
        lines << QString("  %1  %2").arg(spec.name, -14).arg(names.join(" "));
    }
    return lines.join("\n");
}

// The operation that does what another name asks for, as agents guess them from
// other programs, or none.
static QString operationFor(const QString &name) {
    static const QHash<QString, QString> meant{
        {"delete", "remove"}, {"move", "set"}, {"rotate", "set"}, {"scale", "set"}, {"transform", "set"}, {"rename", "set"}, {"color", "set"},
        {"material", "set"}, {"texture", "set"}, {"copy", "duplicate"}, {"group", "collection"}, {"union", "boolean"}, {"difference", "boolean"},
        {"intersection", "boolean"}, {"cut", "boolean"}, {"join", "boolean"}, {"animate", "key"}, {"keyframe", "key"}, {"path", "follow"}, {"track", "aim"}, {"trackto", "aim"}, {"lookat", "aim"}, {"constraint", "aim"},
        {"array", "modifier"}, {"mirror", "modifier"}, {"subdivision", "modifier"}, {"solidify", "modifier"}, {"camera", "add"}, {"light", "add"},
        {"cube", "add"}, {"sphere", "add"}, {"cylinder", "add"}, {"cone", "add"}, {"torus", "add"}, {"plane", "add"}, {"sun", "add"},
        {"point", "add"}, {"spot", "add"}, {"area", "add"}, {"mesh", "add"}, {"environment", "scene"}, {"render", "scene"}, {"revolve", "lathe"},
        {"metaball", "blend"}, {"metaballs", "blend"}, {"smoothunion", "blend"}, {"fillet", "blend"}, {"tube", "curve"}, {"pipe", "curve"}, {"formula", "drive"}, {"physics", "simulate"}, {"terrain", "ground"}, {"footplant", "ground"}, {"walkcycle", "walk"}, {"gait", "walk"}, {"trot", "walk"}, {"run", "walk"}, {"step", "walk"}, {"steps", "walk"}, {"plant", "ground"}, {"flag", "cloth"}, {"wind", "cloth"}, {"cape", "cloth"},
        {"channel", "key"}, {"channels", "key"}, {"keys", "key"}, {"keyframes", "key"}, {"ease", "key"}, {"uv", "unwrap"}, {"uvs", "unwrap"}, {"vary", "add"}, {"shading", "add"}, {"merge", "boolean"}, {"profile", "lathe"}, {"outline", "extrude"}, {"weights", "skin"}, {"armature", "skeleton"}, {"rig", "skeleton"}, {"fabric", "cloth"},
        {"fur", "hair"}, {"grass", "hair"}, {"strands", "hair"}, {"sparks", "particles"}, {"rain", "particles"}, {"snow", "particles"}, {"dust", "particles"}, {"smoke", "particles"},
        {"panel", "inset"}, {"panels", "inset"}, {"tile", "inset"}, {"tiles", "inset"}, {"windows", "inset"}, {"insetfaces", "inset"}, {"individual", "inset"}, {"raise", "inset"}, {"extrudeindividual", "extrudeFaces"},
        {"grid", "divide"}, {"subdivide", "divide"}, {"split", "divide"}, {"mask", "paint"}, {"assign", "paint"}, {"confetti", "particles"}, {"embers", "particles"}, {"leaves", "particles"}, {"emitter", "particles"}, {"emit", "particles"}, {"swarm", "particles"}};
    return meant.value(name.toLower());
}

QString opsReference(const QStringList &parts, QString *error) {
    QStringList names{notesPart, allParts};
    for (const OpSpec &spec : specs())
        names << spec.name;
    QStringList said, unknown;
    for (const QString &part : parts) {
        if (part == allParts) {
            for (const OpSpec &spec : specs())
                said << opLines(spec).join("\n");
            said << opsNotes();
            continue;
        }
        if (!names.contains(part)) {
            // One wrong name doesn't keep back the rest, which would have to be asked for again.
            static const QStringList commands{"bake", "check", "describe", "diff", "export", "look", "match", "variant"};
            const QString meant = operationFor(part);
            if (commands.contains(part))
                said << QString("%1 is no operation and a command of its own: omablend %2 --help, omablend guide.").arg(quoted(part), part);
            else if (meant.isEmpty())
                unknown << QString("There is no operation %1.%2").arg(quoted(part), didYouMean(part, names));
            else if (!parts.contains(meant))
                said << QString("There is no operation %1: this is for %2.\n").arg(quoted(part), meant) + opLines(*specFor(meant)).join("\n");
            continue;
        }
        said << (part == notesPart ? opsNotes() : opLines(*specFor(part)).join("\n"));
    }
    said.removeDuplicates();
    if (!unknown.isEmpty())
        *error = unknown.join(" ") + (std::all_of(unknown.cbegin(), unknown.cend(), [](const QString &one) { return one.contains("Did you mean"); })
                                          ? QString(" --ops-help alone lists them all.") : " --ops-help takes " + names.join(", ") + ".");
    return said.join("\n\n");
}

// What there is, to choose from: an agent that has read it asks for the few
// operations it needs, instead of reading every field of all of them.
QString opsReference() {
    QStringList lines{
        "omablend edit: operations, a JSON array applied in order, all or none.",
        "What one takes, with its types, ranges and an example: --ops-help lathe, or several names at once.",
        "--ops-help notes has the values of keys, eases and textures. --ops-help all prints everything, which",
        "is long: send it to a file.",
        "",
        "An object is named by its index in the list (as it stands at that point in the batch) or by its",
        "name; \"objects\" takes a list of them, or {\"collection\": name}. Numbers are scene units (Y up), angles degrees.",
        "Values go in as given (the rest pose the file stores); with \"frame\" they are keys, as shown there.",
        "A channel with keys needs \"frame\" (sets a key there) or \"rest\": true (the value under the keys);",
        "only \"key\" starts keys.",
        "fieldOfView, spotAngle and castsShadow are read as fov, angle and shadows.",
        ""};
    for (const OpSpec &spec : specs())
        lines << QString("  %1  %2").arg(spec.name, -14).arg(spec.summary);
    return lines.join("\n");
}

QString opsNotes() {
    QStringList lines;
    lines << "Key values: position, rotation, scale [x, y, z]; color \"#rrggbb\" or [r, g, b]; metallic, roughness 0 to 1;"
          << "emission, strength 0 to 1000; fov 5 to 150; height 0.001 to 100000; visible true or false; active true, a cut to that camera, which holds"
          << "until another has one. Channels by kind: position, rotation, visible on all; scale on meshes and bones; color, metallic, roughness,"
          << "emission on meshes; color, strength on lights; fov, height, focus, blur, active on cameras."
          << "Eases, from a key to the next: smooth starts and stops; through passes keys without stopping or overshooting;"
          << "easeIn starts slowly, easeOut ends slowly; overshoot goes a tenth past and back; bounce lands and bounces;"
          << "anticipate draws back a tenth first, anticipateOvershoot does both; elastic swings past and back as on a spring;"
          << "linear is even; constant stands and jumps. Any other timing: [x1, y1, x2, y2], a curve as CSS's cubic-bezier has it,"
          << "x 0 to 1 the share of the time, y the share of the way: [0.7, 0, 0.1, 1] is slow, very fast, slow; y below 0 draws back, over 1 goes too far."
          << "Results name every object made or changed as {\"index\", \"name\"}, by its place after the whole batch."
          << ""
          << "Textures: \"texture\": {\"image\": ..., \"normal\": ..., \"roughness\": ..., \"size\": 1, \"rotation\": 0} on add or set,"
          << "null removes it. The image multiplies the colour (set the colour \"#ffffff\" to see it as it is); size is the"
          << "scene units one tile covers, whatever the object's scale. A path is a local file, relative to the scene's"
          << "folder; its tiles keep its proportions (\"fit\": \"keep\"). \"fit\": \"face\" instead lays it exactly once over the"
          << "object's broadest side, for a poster or a screen, and front, top or side name the side. Or a builtin pattern,"
          << "which needs no file and brings its own normal and roughness maps (below)."
          << "More pictures, each a path: \"metallic\", \"occlusion\" and \"opacity\" are grey, \"emission\" is in colour. The metallic and"
          << "emission ones are multiplied by the material's metallic and emission, so set those to 1. An image's own clear parts"
          << "are cut out or see-through as the image is; \"alpha\": \"cut\" (with a \"cutoff\", 0.5), \"soft\" or \"solid\" says it."
          << "The builtins:";
    for (const QString &name : builtinimages::names())
        lines << QString("  builtin:%1  %2; tile %3").arg(name, -9).arg(builtinimages::summary(name)).arg(builtinimages::naturalSize(name));
    lines << "  Like {\"op\": \"set\", \"object\": \"Floor\", \"color\": \"#ffffff\", \"texture\": {\"image\": \"builtin:planks\"}}";
    return lines.join("\n");
}
