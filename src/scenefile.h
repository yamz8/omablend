#pragma once

#include <QByteArray>
#include <QStringList>
#include <QVector>

#include "backend.h"

// The .omablend file: versioned JSON, one entry per object, in list order.
//
//   {
//     "format": "omablend",
//     "version": 2,
//     "objects": [
//       {"name": "Cube", "kind": "cube", "position": [0, 0.5, 0],
//        "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#b8bcc4",
//        "mesh": {"vertices": [[-0.5, -0.5, -0.5], ...],
//                 "faces": [[4, 5, 7, 6], ...]}}
//     ]
//   }
//
// Version 2 added the mesh: the object's vertices in its own space, and its
// faces as lists of vertex numbers counting from 0, counter-clockwise seen
// from outside. Version 1 had none, and its objects, or a version 2 object
// written without one, get the primitive their kind names. An object
// imported from another tool has the kind "mesh", which has no primitive,
// so it must carry its mesh.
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
// Lights and cameras are objects too, of kind "sun", "point", "spot" or
// "camera", with no mesh, a scale of [1, 1, 1], and their colour the
// light's. A light may say how it shines, and a camera how wide it sees and
// whether it is the one renders come from; each field may be left out for
// its default, and only what differs from it is written:
//
//   {"name": "Spot", "kind": "spot", ..., "color": "#ffffff",
//    "light": {"strength": 10, "angle": 45, "shadows": true}}
//   {"name": "Camera", "kind": "camera", ...,
//    "camera": {"fov": 50, "active": true}}
//
// "angle" is a spot's alone. At most one camera is active; with none, the
// first is. The scene's render settings sit beside the objects, written only
// when they aren't the defaults (1920 by 1080 on #404040):
//
//   "render": {"width": 1280, "height": 720, "background": "#202020",
//              "transparent": true}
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
//                 {"type": "subdivision", "levels": 2}]
//
// A mirror needs its three axes, X, Y and Z, an array its count (1 to 100,
// the original included) and its offset (in scene units along the object's
// own axes, each at most 10000 either way), and a subdivision its levels (a
// whole number, 1 to 4). "enabled" may be left out for true, and only a
// disabled modifier writes it. An unknown type, a field missing, out of
// range or belonging to another type, more than 16
// modifiers, or modifiers on a light or a camera make the file fail to
// open. Only an object with modifiers writes the field, so this needed no
// new version either; an older Omablend opens such a file without them,
// each object's own mesh as it is.
//
// Ids are the running app's, not the file's, so they aren't written.
constexpr int sceneVersion = 2;

// The file's bytes for these objects. Comparing them is also how the scene
// tells whether it differs from what was saved.
QByteArray sceneToJson(const QVector<SceneObject> &objects, const RenderSettings &render = {});

// Reads a scene into objects (ids from 1 in list order) and returns true, or
// returns false with what was wrong in error, its file argument left out for
// the caller to put first. The render settings go in render when given.
bool sceneFromJson(const QByteArray &data, QVector<SceneObject> *objects, SceneError *error,
                   RenderSettings *render = nullptr);
