#pragma once

#include <QByteArray>
#include <QStringList>
#include <QVector>

#include "backend.h"

// The .omablend file: versioned JSON, one entry per object, in list order.
//
//   {
//     "format": "omablend",
//     "version": 1,
//     "objects": [
//       {"name": "Cube", "kind": "cube", "position": [0, 0.5, 0],
//        "rotation": [0, 45, 0], "scale": [1, 1, 1], "color": "#b8bcc4"}
//     ]
//   }
//
// Ids are the running app's, not the file's, so they aren't written.
constexpr int sceneVersion = 1;

// The file's bytes for these objects. Comparing them is also how the scene
// tells whether it differs from what was saved.
QByteArray sceneToJson(const QVector<SceneObject> &objects);

// Reads a scene into objects (ids from 1 in list order) and returns true, or
// returns false with what was wrong in error, its file argument left out for
// the caller to put first.
bool sceneFromJson(const QByteArray &data, QVector<SceneObject> *objects, SceneError *error);
