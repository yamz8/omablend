#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QVector>

struct SceneObject;

// What makes a glTF file good to go on working with, done to the finished
// document: which node hangs from which, and what its materials are called.

// Puts each node under that of the object it is parented to, so moving a table
// in Blender takes what stands on it along. Everything stays where it is: a
// node's own place, and each key of its animation, is said from its parent's
// in place of the scene's origin. nodeIndex is each object's node, or -1 for
// one the file has none for, whose children go to the nearest above it that
// has; empty means node i is object i.
//
// A node's scale is its children's too in glTF, and not here, and a scaled and
// turned child couldn't be said at all. So one that has children gets a scale
// of 1, and its mesh's points are where the scale had put them. One whose
// scale is animated, or that is hidden for a while (which is a scale of 0, see
// gltfanim.h), can't be: its children go to the nearest above it that can.
//
// Returns the rows of the objects with a node that hangs from another than
// their own parent's, or from none for want of one.
QVector<int> nestNodes(QJsonObject *gltf, QByteArray *bin, const QVector<SceneObject> &objects, const QVector<int> &nodeIndex = {});

// Gives the mesh of an object that is larger one way than another its size, and
// the node a scale of 1, where a normal map of its own is laid on it by its own
// coordinates. Which ways the map's red and green lean the surface is worked out
// by the next program, and some, Blender among them, do so before the scale and
// some after it, which isn't the same unless the scale is even. To be called
// before nestNodes().
void evenOutBumps(QJsonObject *gltf, QByteArray *bin, const QVector<SceneObject> &objects, const QVector<int> &nodeIndex = {});

// Names each material after what wears it: the object, or what the names of
// several have in common, as "Leg" for "Leg 1" and "Leg 2". One of an object's
// parts (see materialparts.h) has the part's name. No two have the same.
void nameMaterials(QJsonObject *gltf);
