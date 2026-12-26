#pragma once

#include <QByteArray>
#include <QStringList>
#include <QVector>

#include "backend.h"
#include "rules.h"

// The .omablend file: versioned JSON, one entry per object, in list order.
//
//   {
//     "format": "omablend",
//     "version": 3,
//     "objects": [
//       {"name": "Cube", "kind": "cube", "position": [0, 0.5, 0],
//        "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#b8bcc4",
//        "mesh": {"vertices": [[-0.5, -0.5, -0.5], ...],
//                 "faces": [[4, 5, 7, 6], ...]}}
//     ]
//   }
//
// An object still in the shape its kind starts as leaves the mesh out, so a
// scene of primitives stays a few lines each. The primitives in meshes.cpp
// are therefore part of the format: changing one changes saved scenes.
//
// Version 2 added the mesh: the object's vertices in its own space, and its
// faces as lists of vertex numbers counting from 0, counter-clockwise seen
// from outside. Version 1 had none, and its objects, or a version 2 object
// written without one, get the primitive their kind names. An object
// imported from another tool has the kind "mesh", which has no primitive,
// so it must carry its mesh.
//
// An object made from a curve has {"curve": {...}} for its mesh: the points
// and the section it is made from, described in curve.h, and no vertices, as
// they are made again from those. It needed no new version either.
// One made from text has {"text": {...}} in the same way (see text.h), and one
// made of parts that flow together {"blend": {...}} (see blend.h).
//
// An object can also say "visible": false, for one hidden in the viewport.
// Without it an object is visible, which is how files from before it open,
// so it needed no new version, and only hidden objects write it.
//
// An object's material is four more optional fields, added the same way:
// "metallic" and "roughness" from 0 to 1, "emission" from 0 up (to 1000),
// and "shading", one of "auto", "flat" and "smooth". Each is written only
// when it differs from the default (0, 0.6, 0 and "auto"), so a scene with
// plain objects is written byte for byte as before. A value of the wrong
// type or out of range makes the file fail to open. Only an object with a
// mesh has a material: a light or a camera that names one of these fields
// fails to open, as one with a mesh does.
//
// Glass is two more, added the same way: "transmission" from 0 to 1, how much
// light goes through, and "ior" from 1 to 3 (1.5), how strongly it bends.
//
// So are the layers a surface may have (see materiallayers.h): a clear coat,
// "clearcoat" and "clearcoatRoughness" from 0 to 1 (both 0); a sheen, "sheen"
// (0) and "sheenRoughness" (0.5) from 0 to 1 and "sheenColor" ("#ffffff"); and
// light that wanders under the surface, "subsurface" from 0 to 1 (0),
// "subsurfaceRadius" from 0 to 100 scene units (0.1) and "subsurfaceColor"
// ("#ffffff"). The colours are "#rrggbb". An older Omablend opens a scene with
// them and draws it without.
//
// A mesh object's material may also carry a "texture" (see texture.h), an
// image on its surface with optional normal and roughness maps; only a
// textured object writes it. Its paths are written as they are held, so
// Backend makes them relative to the scene's folder before it saves (see
// sceneimage.h). A texture that isn't an object, has no image, a key it
// doesn't know, a URL or an unknown builtin for a path, or a size or a
// rotation out of range, makes the file fail to open; an image that is
// missing or can't be read doesn't, as the scene draws without it.
//
// An object may have more materials than its own, "parts", worn by the faces
// its mesh says (see materialparts.h). An older Omablend opens it with every
// face in the object's own.
//
// Lights and cameras are objects too, of kind "sun", "point", "spot", "area"
// or "camera", with no mesh, a scale of [1, 1, 1], and their colour the
// light's. A light may say how it shines, and a camera how wide it sees and
// whether it is the one renders come from; each field may be left out for
// its default, and only what differs from it is written:
//
//   {"name": "Spot", "kind": "spot", ..., "color": "#ffffff",
//    "light": {"strength": 10, "angle": 45, "shadows": true}}
//   {"name": "Camera", "kind": "camera", ...,
//    "camera": {"fov": 50, "active": true}}
//
// "angle" is a spot's alone, and "width", "height" and "shape" ("rectangle",
// or "disc", as wide as its width) an area light's (see lightpanel.h). At most one camera is active; with none, the
// first is. A camera may also have depth of field (see depthoffield.h):
// "focus", the distance along its view that is sharp (0.05 to 10000), and
// "blur", the lens's width in scene units (0, off, to 10), each written
// only when set; an older Omablend opens the file without the blur. One without
// perspective has a "height" (0.001 to 100000), the scene units its picture
// shows from top to bottom, written only when it has one and beside the "fov" it
// goes back to; an older Omablend opens it with that. The scene's render settings sit beside the objects, written only
// when they aren't the defaults (1920 by 1080 on #404040):
//
//   "render": {"width": 1280, "height": 720, "background": "#202020",
//              "transparent": true,
//              "exposure": 1, "view": "filmic", "whiteBalance": 3200,
//              "shutter": 0.5, "studioKey": "auto", "halo": true}
//
// "exposure", "view" and "whiteBalance" are how the light becomes a picture
// (see pictureview.h), "shutter" how much of a frame, 0 to 1, a render smears
// what moves over (see pathmotion.h and shuttermoments.h), "studioKey" whether
// the studio's key light shines (see environment.h), and "halo" whether what
// glows has a halo round it, plain and traced (see halo.h). A file that leaves
// them out is drawn as it always was; a new scene is made with "filmic", "auto"
// and a halo, so its file says so.
//
// These needed no new version either: a file without them opens as before,
// and an older Omablend refuses a light or a camera as a kind it doesn't
// know rather than dropping it.
//
// An object may be parented to another, "parent": 1, by the parent's place
// in "objects" counting from 0, as names needn't be unique; it may come
// before its parent. Its own position, rotation and scale are still where
// it is in the scene, not relative to the parent: the link only makes
// moving the parent in the window carry it. A parent that isn't an object
// in the list, or a chain of parents that comes back to where it began (an
// object its own parent, or two each other's), makes the file fail to
// open. Only a linked object writes it, so this needed no new version
// either; an older Omablend opens such a file without the links, every
// object still in its place.
//
// An object with a mesh may carry modifiers (see modifiers.h), applied in
// the order listed:
//
//   "modifiers": [{"type": "mirror", "axes": [true, false, false]},
//                 {"type": "array", "count": 4, "offset": [2.2, 0, 0],
//                  "enabled": false},
//                 {"type": "subdivision", "levels": 2},
//                 {"type": "boolean", "how": "difference", "with": "k3f9a2"}]
//
// A mirror needs its three axes, X, Y and Z, an array its count (1 to 100,
// the original included) and its offset (in scene units along the object's
// own axes, each at most 10000 either way), and a subdivision its levels (a
// whole number, 1 to 4). A boolean needs the object it cuts by or joins,
// "with", by lasting id or by place in the list; "how" is difference (the
// default), union or intersection, and "keep" true draws that object as well.
// "wears" says whose materials the faces that come of it have, "own" or
// "other": the other's when left out for a union, else the object's own.
// Objects that cut each other in a ring are refused. "enabled" may be left
// out for true, and only a disabled modifier writes it. An unknown type, a
// field missing, out of range or belonging to another type, more than 16
// modifiers, or modifiers on a light or a camera make the file fail to
// open. Only an object with modifiers writes the field, so this needed no
// new version either; an older Omablend opens such a file without them,
// each object's own mesh as it is.
//
// An object may have numbers with names, formulas that set its fields from
// those, and a path it follows (see rig.h, and scenefilerig.cpp for every field):
//
//   "numbers": {"width": 2.1, "seat": "width / 3"},
//   "drives": {"position.x": "width / 2"}, "along": 6,
//   "follow": {"path": "<id>", "gap": 2.4, "behind": "<id>"}
//
// Keyframe animation (see animation.h and shownscene.h) is two more
// optional parts. The scene's frame range and speed sit at the root:
//
//   "animation": {"first": 1, "last": 120, "fps": 24}
//
// whole numbers, frames 0 to 100000 with last at or after first, and 1 to
// 120 frames a second; a field left out takes its default (1, 120, 24), and
// the whole is written only when it isn't the default. An object may carry
// tracks, at most one per channel, each with its keys in frame order, one
// per frame:
//
//   "tracks": [{"channel": "position",
//               "keys": [{"ease": "smooth", "frame": 1, "value": [0, 0, 0]},
//                        {"ease": "linear", "frame": 48, "value": [2, 0, 0]}]},
//              {"channel": "visible",
//               "keys": [{"ease": "constant", "frame": 60, "value": 0}]}]
//
// A channel is "position", "rotation", "scale" (any object), "color" (an
// object with a mesh, or a light), "metallic", "roughness", "emission" (an
// object with a mesh), "strength" (a light), "fov", "height", "focus", "blur" (a
// camera) or "visible" (any object). Position, rotation, scale and colour
// keys hold three numbers, the rest one: colour parts, metallic and
// roughness 0 to 1, emission 0 to 1000, strength 0 to 1000, fov 5 to 150,
// height 0.001 to 100000, focus 0.05 to 10000, blur 0 to 10, visible 0 or 1
// (true and false are read too); rotation is degrees as keyed, never
// wrapped. A key's "ease" ("constant", "linear", "smooth", "through", "easeIn",
// "easeOut", "overshoot", "bounce", "anticipate", "anticipateOvershoot" or
// "elastic", or a curve of its own as four numbers, [x1, y1, x2, y2], see
// animation.h) is how the value goes on to the next key, smooth when left out. A key's frame is a
// whole number from 0 to 100000 and may lie outside the scene's range.
// Keys, like the rest pose, are where things are in the scene, not relative
// to a parent. An unknown channel or ease, a channel the object can't have,
// two tracks of one channel, a track with no keys, keys out of order or two
// on one frame, a value of the wrong shape or out of range, or more than
// 10000 keys in a track make the file fail to open. Only an animated object
// writes tracks, so this needed no new version either; an older Omablend
// opens such a file without its animation, every object at rest.
//
// Version 3 added lasting ids and sharing. An object's "id" is its own for
// good, whatever it is renamed to and wherever it moves in the list; one
// without gets one when it is opened, and two with the same are refused. (The
// running app's own numbers, SceneObject::id, aren't written.) A "parent" may
// be such an id instead of a place.
//
// A mesh that isn't its kind's primitive is held once at the root, under an
// id of its own, and an object names it. Objects that name the same one
// share it: editing it on one edits it on all. One that says "copyOf" has
// its own, which is only like that one until either is edited, so ten
// thousand copies are written as one whether or not they are shared. A
// shared primitive is there by name. A material is held at the root too when
// objects share it; otherwise its fields are in the object, as always, and
// an object that names one has none of those fields itself:
//
//   "objects": [
//     {"id": "k7m2xq9d", "name": "Chair", "mesh": "c4hrtw8s", "material": "q2wk7bnd", ...},
//     {"id": "r3vt8hje", "name": "Chair 2", "mesh": "c4hrtw8s", "material": "q2wk7bnd", ...},
//     {"id": "w9ycb2fp", "name": "Chair 3", "mesh": {"copyOf": "c4hrtw8s"}, "color": "#aa3322", ...}],
//   "meshes": {"c4hrtw8s": {"vertices": [...], "faces": [...]}, "tn5jy3ga": {"primitive": "cube"}},
//   "materials": {"q2wk7bnd": {"color": "#b8bcc4", "roughness": 0.3}}
//
// A mesh written in the object itself is read as before, and is the
// object's own. A mesh or a material no object names isn't kept.
//
// Collections (see collections.h) are at the root, each with an id and a
// name, the id of the one it is in if it is in one, and "visible": false if
// it is hidden. An object names the one it is in:
//
//   "objects": [{"id": "k7m2xq9d", "name": "Chair", "collection": "h3dn8rwa", ...}],
//   "collections": [{"id": "p6vk2jtc", "name": "House"},
//                   {"id": "h3dn8rwa", "name": "Kitchen", "parent": "p6vk2jtc", "visible": false}]
//
// Two with one id, one in itself, or an object or a collection in one that
// isn't there make the file fail to open. Only a scene that has some writes
// them, so this needed no new version: an older Omablend keeps the fields as
// ones it doesn't know, and shows everything.
//
// Rules (see rules.h) are at the root as well, and need no new version either:
//
//   "rules": [{"id": "w4c9mz2e", "rule": "restsOn", "object": "k7m2xq9d", "with": "t8n3bqrv"},
//             {"id": "y6d2hk5s", "rule": "top", "object": "k7m2xq9d", "is": 0.45, "must": true},
//             {"id": "b8f3wq2n", "rule": "accept", "object": "k7m2xq9d", "what": "overlaps",
//              "cases": {"overlaps k7m2xq9d t8n3bqrv": 0.12}}]
constexpr int sceneVersion = 3;

// The scene's "environment" (see environment.h) sits at the root too,
// written only when it isn't the studio as it always was.
//
// The file's bytes for these objects. Comparing them is also how the scene
// tells whether it differs from what was saved. An environment image is
// written relative to folder, the file's, when one is given.
QByteArray sceneToJson(const QVector<SceneObject> &objects, const RenderSettings &render = {},
                       const Timing &timing = {}, const QString &folder = {}, const QJsonObject &extra = {},
                       const Collections &collections = {}, const Rules &rules = {});

// The same bytes handed to sink a piece at a time, as a large scene's are too
// many to hold for no need. False as soon as sink is.
bool sendSceneJson(const SceneSink &sink, const QVector<SceneObject> &objects, const RenderSettings &render = {},
                   const Timing &timing = {}, const QString &folder = {}, const QJsonObject &extra = {},
                   const Collections &collections = {}, const Rules &rules = {});

// Reads a scene into objects (ids from 1 in list order) and returns true, or
// returns false with what was wrong in error, its file argument left out for
// the caller to put first. The render settings go in render, and the frame
// range and speed in timing, when given, and the version the file
// is in fileVersion.
bool sceneFromJson(const QByteArray &data, QVector<SceneObject> *objects, SceneError *error,
                   RenderSettings *render = nullptr, Timing *timing = nullptr, QJsonObject *extra = nullptr,
                   int *fileVersion = nullptr, Collections *collections = nullptr, Rules *rules = nullptr);

// A field Omablend doesn't know, on an object, in its light or camera, or at
// the root or in its render or animation settings, never stops a scene
// opening, as a newer version may have written it. It is kept (in
// SceneObject::extra and *extra above) and written back, and it does
// nothing, which is worth saying when it is a typo: one sentence for each,
// naming the field it was probably meant to be.
QStringList unknownFields(const QVector<SceneObject> &objects, const QJsonObject &extra);
