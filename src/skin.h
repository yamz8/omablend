#pragma once

#include <QMatrix4x4>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

#include "meshes.h"
#include "skinning.h"

struct SceneObject;

// Meshes that follow bones (see bones.h and skinning.h). A Skin modifier (see
// modifiers.h) names bones by their lasting ids, and the mesh goes where they
// go as a scene is shown at a frame. How the scene stands at rest is how the
// mesh was made around the bones: there it is as it was, to the last digit,
// and moving a bone at rest moves the bone in the mesh.
//
// How much each bone holds each point is kept on the mesh, in one number
// attribute on its points for each bone that holds any. One each, and not the
// four largest packed together, because a number can be blended and a bone's
// place in a list can't: so subdivision, mirroring, cutting and every edit of
// the mesh carry the weights as they carry any other attribute, and an agent
// reads and sets them as it does those. A nought costs two bytes in the file.
// They are named for the bone, as "weight:Thigh.L", so that they can be read;
// the modifier holds which bone each is for, so renaming the bone changes
// nothing. They needn't come to 1: they are brought to it when they are used,
// the largest four of each point.

inline const QString weightPrefix = QStringLiteral("weight:");

// A bone a skin follows, by its lasting id, and the attribute with its weights.
struct SkinBone {
    QString bone, weights;
    bool operator==(const SkinBone &other) const { return bone == other.bone && weights == other.weights; }
};

// The weights of these bones on a mesh, ready to deform it by. loose gets how
// many of its points none of them holds.
SkinWeights skinWeights(const PolyMesh &mesh, const QVector<SkinBone> &bones, int *loose = nullptr);

// Has each half of a mesh that was mirrored across X held by the bones of its
// own side: what "weight:Hand.L" says of a point, "weight:Hand.R" says of its
// copy. The copies are the points from `first` on.
void swapSides(PolyMesh *mesh, qsizetype first);

// Weights found from where the bones lie in the mesh, put on it in place of
// those it had for them. The mesh is the object's own, though its mirror and
// arrays are counted in: half a body is held as the half it is. unreached
// gets how many points only the nearest bone was found for, and error why it
// couldn't be done.
bool setAutomaticWeights(SceneObject *object, const QVector<const SceneObject *> &bones, const QVector<SkinBone> &skin,
                         int *unreached, QString *error);

// Tells each object with a skin how far its bones are from rest: `shown` is
// the list `rest` at some frame, row by row.
void settleSkins(const QVector<SceneObject> &rest, QVector<SceneObject> *shown);
// The rows whose mesh changes its shape with the frame, as a bone it follows
// moves or more or less of one of its shapes shows; which of the list move is as animatedRows() has it.
QVector<bool> bentRows(const QVector<SceneObject> &objects, const QVector<bool> &animated);
