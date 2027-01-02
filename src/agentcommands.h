#pragma once

#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

#include "collections.h"

struct SceneObject;

// The commands an agent builds a scene with, beside check, export and
// render: edit changes a scene by a list of operations, describe says what
// is in it in numbers, and look draws it from several sides at once. Each is
// in a file of its own (cli_edit.cpp, cli_describe.cpp, cli_look.cpp) and is
// run from runCli(). Like the other commands they speak English, take
// --json, exit 0 or 1, and put errors on stderr.
//
// ## Naming an object
//
// An object is its place in the "objects" list, counted from 0, which is
// also how the file writes a parent. So everywhere
// an object is named, in an operation, an option or a result, a reference is
// either
//   - a whole number: that place in the list as the scene stands at that
//     moment (inside one edit batch, after the operations before it), or
//   - a string: the name of exactly one object. A name no object has, or
//     that several have, is refused, and the error lists the places of the
//     objects that have it. A string that is no object's name and begins
//     with # is a lasting id: "#k7m2xq9d". It goes on meaning the same
//     object when others are removed or it is renamed.
// Every result that mentions an object gives its place and name: {"index":
// 2, "name": "Leg"}; an edit's results and describe's objects their "id".
//
// resolveObject() is that rule, shared by the three commands. It returns the
// row, or -1 with *error set to a sentence that says what was wrong.
int resolveObject(const QVector<SceneObject> &objects, const QJsonValue &reference, QString *error);
// The same for a reference typed as a command-line option: all digits is a
// place, anything else a name.
int resolveObject(const QVector<SceneObject> &objects, const QString &reference, QString *error);

// " Did you mean "Leg"?" when one of these is near what was typed, or empty.
QString didYouMean(const QString &typed, const QStringList &candidates);
// The one of these that what was typed is probably a slip for, or empty: nearer
// than didYouMean() asks, as it is for a name that may well be a new one. "Row 2"
// is no slip for "Row 1".
QString slipFor(const QString &typed, const QStringList &candidates);

// A collection is named by its name, by its path ("House / Kitchen") where
// several have the name, or by "#id". resolveCollection() returns its id, or
// an empty one with *error set. findCollection() leaves *error empty when
// there is just none of the name, for an operation that then makes it.
QString findCollection(const Collections &collections, const QString &reference, QString *error);
QString resolveCollection(const Collections &collections, const QString &reference, QString *error);

// ## omablend edit <scene> [--ops <file.json> | -] [--out <other.omablend>] [--new | --replace] [--dry-run] [--json]
//
// Applies a batch of operations to a scene and saves it (over itself, or to
// --out; a scene that doesn't exist yet starts empty when --new is given, and --replace starts it empty though it does).
// The batch is a JSON array, read from the file, or from stdin for "-" or
// when --ops is left out. All of it applies or none of it: the first
// operation that can't be done stops the batch, nothing is written, and the
// error names the operation by its place in the batch and says why. The
// result lists, per operation, the objects it made or changed, as
// references numbered as the scene stands after the whole batch. --new is
// refused when the file exists, and a missing file is refused without it;
// --dry-run applies and reports but writes nothing. A value given with no
// frame is stored exactly as given.
//
// Operations go through Backend, never by rewriting JSON, so parents carry
// children, modifiers and keys follow the same rules as in the window.
//
// An operation that sets a value on an object that has keys on that channel
// must say which frame it means, with "frame": n, and then sets a key there;
// with no "frame" it is refused, saying so. "rest": true instead changes the
// value underneath the keys. Nothing ever depends on a current frame the
// caller can't see.
//
// While a window has the scene open the batch is done there instead (see
// session below), and --json then has "inWindow": true; "written" is false
// when the window had unsaved changes, which stay the person's to save.
// "warnings" are sentences about fields of the file that do nothing, there
// only when it has any.
//
// ## omablend describe <scene> [--frame n] [--object <ref>]... [--tree <ref>]...
//    [--collection <name>]... [--list <kind>]... [--brief | --all] [--json]
//
// What is in the scene, in numbers, at a frame (the first by default). No
// GPU and no window. With --json it prints one object of this shape, which
// look's labels and the benchmark's scorer read, so it changes only by
// adding to it:
//
// {
//   "ok": true, "file": "/abs/scene.omablend", "frame": 1,
//   "units": "scene units; Y is up",
//   "bounds": {"min": [x,y,z], "max": [x,y,z], "size": [x,y,z], "center": [x,y,z]},
//   "objects": [
//     {
//       "id": "k7m2xq9d", "index": 0, "name": "Leg", "kind": "cube",
//       "parent": null | {"index": 3, "name": "Top"},
//       "children": [{"index": 1, "name": "Foot"}],
//       "visible": true,
//       "position": [x,y,z], "rotation": [x,y,z], "scale": [x,y,z],
//       "bounds": {"min": [..], "max": [..], "size": [..], "center": [..]},
//       "vertices": 32, "faces": 24,
//       "parts": [ {"min": [..], "max": [..], "size": [..], "center": [..]} ],
//       "material": {"color": "#b8bcc4", "metallic": 0, "roughness": 0.6, "emission": 0,
//                    "transmission": 0, "ior": 1.5, "shading": "auto", "texture": null},
//                    (and "clearcoat", "sheen", "subsurface" and their like where they are set)
//       "sharesMeshWith": 3, "sharesMaterialWith": 3, (how many others; only when some do)
//       "modifiers": [...as check writes them...],
//       "animated": false, "keyFrames": [],
//       "onFloor": true, "restsOn": [{"index": 4, "name": "Floor"}],
//       "tolerance": 0.005,
//       "inCameraView": "full" | "partial" | "none" | null
//     }
//   ],
//   "relations": {
//     "overlaps": [{"a": {"index":..,"name":..}, "b": {..}, "depth": 0.12}],
//     "touching": [{"a": {..}, "b": {..}}],
//     "method": "one sentence saying exactly what was tested"
//   },
//   "camera": null | {"index": 5, "name": "Camera", "position": [..], "rotation": [..], "fieldOfView": 50,
//                     "sees": [{"index":..,"name":..}], "misses": [{..}]},
//             (without perspective "height" and "width" in scene units in place of the two fields of view)
//   "lights": [{"index": 6, "name": "Key", "kind": "sun", "strength": 1}],
//   "animation": {"first": 1, "last": 120, "fps": 24, "animatedObjects": 0},
//   "reading": the short reading below, as readingJson() has it
// }
//
// As text, a scene that would fill more than 80 lines is told in short (see
// describeremarks.h): what is likeliest a mistake, ranked, and what each thing
// left out is asked for by. The JSON is always whole.
//
// "bounds" are world-space, axis-aligned, of the evaluated mesh (modifiers
// applied) as shown at the frame. "parts" are the bounds of each separate
// piece of that mesh (connected faces), so four table legs made by two
// array modifiers read as four parts, the same as four separate objects
// would read as four objects; a mesh in one piece has one part. A light or
// a camera has position only: null bounds, no parts. "inCameraView" is
// about the camera's frustum only, not about what hides what, and the
// output says so. For a light or a camera "material" and "onFloor" are
// null too. "tolerance" is how near something must be to count as touching
// the object: 0.005, or a fiftieth of its longest side when that is less;
// between two objects it is the smaller one's. Past 50,000 pairs of a kind
// each object keeps its first few, the deepest, and "overlapsLeftOut",
// "touchingLeftOut" and an object's "restsOnLeftOut" say how many aren't
// listed. describe.cpp adds to this shape (warnings, below/above gaps, screen
// boxes, light and camera details); readers ignore keys they don't
// know.

// ## omablend session [scene] [--select <ref>]... [--picture <out.png>] [--json]
//
// What the person has open in the window: selection, edit mode's elements,
// the frame, the view. Every command above goes by the window too: while a
// window has the scene open, edit changes it there, as one step to undo,
// and the others read it as the window has it, unsaved work included. See
// livesession.h.
int sessionCommand(const QStringList &arguments);
int editCommand(const QStringList &arguments);
int describeCommand(const QStringList &arguments);
// The recipes there are, their nodes, and a check of one (see recipe.h).
int recipeCommand(const QStringList &arguments);
// omablend diff <before> [<after>] [--json]: see scenediff.h for the shape.
int diffCommand(const QStringList &arguments);

// ## omablend variant <what> <scene> [...]
//
// Copies of a scene to try something on, compared side by side and taken
// back whole or in part; see variants.h and `omablend variant --help`.
int variantCommand(const QStringList &arguments);

// ## omablend look <scene> <out.png> [--frame n] [--views ...] [--object <ref>]... [--size WxH] [--json]
//
// One image with the scene from several sides at once (by default front,
// right, top and a three-quarter view, plus the scene's camera when it has
// one), each tile captioned with its view, objects labelled with their
// index and name, and a ground grid for scale. Small and quick by default.
// Needs a GPU, as render does. It never writes the scene. --json says which
// tile is where in the image and where each object's label is in it, and
// for a tile with too many objects to label them all ("marking"), which were
// labelled, grouped, given only their index, left out, hidden or out of view.
int lookCommand(const QStringList &arguments);

// ## omablend match <scene> <picture> [--camera ref] [--view picture=camera]... [--out sheet.png] [--json]
//
// How the scene lies against a picture of what it should be, object by object
// (see match.h). Exits 0 also when it lies badly, and writes nothing. The sheet
// has the scene's edges over each picture, and the scene's forms beside it.
//
// With --fit <ops.json | -> it finds the open numbers in a batch of edit's
// operations that lay the scene on the pictures (see matchfit.h), and saves
// what comes of it as edit does: in the open window as one step, or in the
// file, or with --save-as in another. When the scene doesn't lie on the
// pictures in the end nothing is written, and it exits 1. The same input gives
// the same numbers. --dry-run writes no scene; --ops-out writes the batch.
int matchCommand(const QStringList &arguments);

// ## omablend bake <scene> --object ref... [--from ref...] [--maps names] [--size px] [--samples N] [--out other.omablend] [--json]
//
// Works out pictures of a surface from the traced scene (see bake.h) and puts
// them on the object: its own, or with --from those of detailed objects that
// stand in the same place. Several objects share the pictures. An object
// without texture coordinates is laid out; one whose own overlap is refused
// unless --unwrap says to lay it out anew.
//
// The pictures go into "textures" beside the scene, numbered where the names
// are taken unless --replace says otherwise, and the scene is changed and saved
// as edit does it: in the open window as one step, or in the file. When it is
// stopped or anything fails there is neither a picture nor a change.
int bakeCommand(const QStringList &arguments);

// ## omablend pixel <shot.exr> <X,Y>... [--json]
//
// What is at a pixel of a traced render, read from the passes that
// render --traced --passes wrote beside it (see renderpasses.h). With --json:
//
// {"ok": true, "file": "/abs/shot.exr", "width": 640, "height": 360,
//  "pixels": [{"pixel": [320,180], "light": [r,g,b],
//              "object": null | {"index": 2, "name": "Leg", "id": "k7m2xq9d"},
//              (and only where there is an object:)
//              "material": {"number": 1, "id": "q2wk7bnd", "color": "#b8bcc4"},
//              "position": [x,y,z], "normal": [x,y,z], "depth": 4.2, "albedo": [r,g,b]}]}
//
// The colours are linear light, not the picture's own numbers.
int pixelCommand(const QStringList &arguments);
