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
// type or out of range makes the file fail to open.
//
// Ids are the running app's, not the file's, so they aren't written.
constexpr int sceneVersion = 2;

// The file's bytes for these objects. Comparing them is also how the scene
// tells whether it differs from what was saved.
QByteArray sceneToJson(const QVector<SceneObject> &objects);

// Reads a scene into objects (ids from 1 in list order) and returns true, or
// returns false with what was wrong in error, its file argument left out for
// the caller to put first.
bool sceneFromJson(const QByteArray &data, QVector<SceneObject> *objects, SceneError *error);
