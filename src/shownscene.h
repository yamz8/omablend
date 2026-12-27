#pragma once

#include <QVector>

#include <functional>

#include "animation.h"
#include "backend.h"
#include "gltfanim.h"

// A scene as it is shown at a frame, worked out from the objects as stored,
// with no window and no Backend: the viewport, the panel, renders and
// exports of an animation all see the same thing.
//
// An object as stored is its rest pose (position, rotation, scale, colour,
// material, a light's strength, a camera's field of view, visibility) and
// its tracks. At a frame each channel with a track shows the track's value
// (valueAt()), the rest show the rest pose; then, parents first, an object
// whose parent is shown away from the parent's rest pose is carried by the
// difference, D = M(parent shown) · M(parent rest)⁻¹ (carried() in
// picking.h). Only position, rotation and scale are carried. Showing a
// frame never changes what is stored.

// The object's rest pose, and the object with a pose written over its rest
// pose, every field of it.
Pose restPose(const SceneObject &object);
void setPose(SceneObject *object, const Pose &pose);
// The object's own pose at a frame: its tracks over its rest pose, before
// any parent carries it.
Pose ownPose(const SceneObject &object, double frame);

// Whether any object has a track.
bool isAnimated(const QVector<SceneObject> &objects);
// Each object as an AnimatedNode, in list order, its parent by row: what
// posesAt() and appendAnimation() take.
QVector<AnimatedNode> animatedNodes(const QVector<SceneObject> &objects);
// Per row, whether the object can show anything but its rest pose: it has a
// track, or an ancestor of it has one.
QVector<bool> animatedRows(const QVector<SceneObject> &objects);

// The objects as shown at the frame, which may be between whole frames.
// One whose collection is hidden is shown hidden, whatever its keys say.
// With neither anywhere it is the list itself, as cheap as a copy of it.
// Meshes and modifiers are the stored ones, and what a boolean cuts by is
// where the frame has it. One that is there only to cut or join another is
// hidden too, and `outlined` if it would be seen otherwise (see cuts.h).
QVector<SceneObject> shownScene(const QVector<SceneObject> &objects, double frame);
// The same for a moment while the shutter is open around a frame (see
// shuttermoments.h): poses is given what everything shows at the moment and
// puts what is to be held of it, before anything is made from it, and the
// camera is the one looked through at the frame.
struct HeldPoses {
    std::function<void(QVector<Pose> *)> poses;
    double frame = 0;
};
QVector<SceneObject> shownScene(const QVector<SceneObject> &objects, double moment, const HeldPoses &held);

// The row of the camera a cut has the scene look through at the frame, or -1
// when there is none yet: the one with the latest Active key at or before it,
// the first in the list of two at once. shownScene() marks it, and it alone, as
// the active one.
int cameraAt(const QVector<SceneObject> &objects, double frame);
// Every cut in the scene, in order: the frame and the camera's row.
QVector<QPair<int, int>> cameraCuts(const QVector<SceneObject> &objects);

// The shown pose of every object at the frame, as posesAt() gives it.
QVector<Pose> shownPoses(const QVector<SceneObject> &objects, double frame);

// The scene at rest, with what aims without that being stored (see
// RigAim::settles()) turned as it is seen there, and what is under it with it:
// what a file that holds no motion should show. Usually the list itself.
QVector<SceneObject> aimedAtRest(const QVector<SceneObject> &objects, double frame);

// Moves, or copies, every key at the listed frames of every track by delta
// frames, replacing keys already at the targets. All or nothing: false,
// changing nothing, when a target falls outside Timing::minFrame..maxFrame
// or a copy would overfill a track. Returns whether anything changed.
bool shiftKeys(QVector<Track> *tracks, const QVector<int> &frames, int delta, bool copy);

// The window's glTF export, given the whole stored scene, its timing and the
// shape of its render: Backend::exportGltf() writes through this, so how an
// animated scene is exported can change here without the Backend. It writes the
// objects at rest and, when anything moves, the animation baked per frame (see
// gltfexport.h); leftOut gets a sentence for each kind of thing it lacks.
bool writeSceneGlb(const QVector<SceneObject> &objects, const Timing &timing, float aspect, const QString &path, QString *detail,
                   QStringList *leftOut = nullptr, GltfCounts *counts = nullptr);

// The equivalent of each angle, give or take whole turns, nearest the
// reference's: so a turn that came back wrapped (-170 for 190) is keyed
// next to where the track already is, and a 0 → 720 spin stays two turns.
QVector3D nearestTurn(const QVector3D &angles, const QVector3D &reference);
// The same, choosing also between the two ways three angles say one turn: a
// thing tipped past straight up comes back as (180 - x, y + 180, z + 180),
// which would swing it all round on its way to a key.
QVector3D nearestSameTurn(const QVector3D &angles, const QVector3D &reference);
// A turn that was worked out, not typed, as the track is to key it at the
// frame: said with the angles that take the shortest way from the key before
// and on to the key after. A key at the frame itself isn't asked, as it is the
// one being replaced.
QVector3D turnAmongKeys(const Track &track, int frame, const QVector3D &angles);
