#pragma once

#include <QJsonObject>
#include <QStringList>
#include <QVector>

#include "backend.h"

// The lights and cameras of a glTF file, and what of a scene a glTF can't hold.
//
// Lights are KHR_lights_punctual. They keep their colour, and give a surface
// facing them the light they give it here, which is pi times their strength (a
// white surface then sends on its strength of light every way, see
// lightlevel.h). A sun's intensity is that, in lux. A lamp's is in candela, and
// fades as light does, with 1 / d², where it fades here as 1 / (1 + d² / 10),
// softer than light does. The two can only meet at one distance, which is √10
// units, some 3.2, about how far a lamp hangs from what it lights, and is the
// one the USD export has them meet at too. There the intensity I gives I / d²
// and must give pi * strength / 2, so I = 5 pi * strength. That makes a lamp
// 1.75 times as bright as here at 2 units, and half as bright far away. A spot's
// cone is half its angle, with the rim of the last quarter as its softness.
//
// These are the units a viewer that shows a glow of 1 as white works in, as
// three.js, Babylon.js and Blender's "Unitless" import do. One that means real
// daylight by a lux, as Blender's import does unless told, shows them dark.
//
// A camera has its field of view, or without perspective half of what it shows
// up and across, and the shape of the render. What glTF has no
// word for goes in "extras" under "omablend", which other tools pass over, so
// that our own import has it whole: a light's strength and whether it casts
// shadows, and a camera's focus, its blur and that it is the one renders use.

// The light or the camera of an object, as an entry of the file's list of
// them. One hidden for good gives no light; switches says that this one is seen
// at some time, as changesOverTime() has it.
QJsonObject gltfLight(const SceneObject &light, bool switches);
QJsonObject gltfCamera(const SceneObject &camera, float aspect);

// What our own export kept of a light or a camera, taken from its entry;
// whether there was any. Another tool may have put anything there, so what
// isn't right is passed over.
bool takeOwnLight(const QJsonObject &entry, SceneObject *light);
bool takeOwnCamera(const QJsonObject &entry, SceneObject *camera);

// A sentence, in English, for each kind of thing that isn't in the file as it
// is in the scene.
QStringList gltfLeftOut(const QVector<SceneObject> &objects);

// And on those that couldn't hang from their own parent, by their rows, as
// nestNodes() (see gltfnest.h) says. nodeIndex is each object's node, or -1.
QStringList gltfRehung(const QVector<SceneObject> &objects, const QVector<int> &rows, const QVector<int> &nodeIndex);
