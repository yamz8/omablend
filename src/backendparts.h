#pragma once

#include <QSet>

#include "backend.h"
#include "cuts.h"

// What more than one of the files that make up Backend uses, and nothing else
// should.

namespace backendparts {

// The roles a frame can change: everything a track drives, never the mesh.
inline const QList<int> shownRoles{Backend::PositionRole, Backend::RotationRole, Backend::ScaleRole,
                            Backend::ColorRole,    Backend::VisibleRole,  Backend::MetallicRole,
                            Backend::RoughnessRole, Backend::EmissionRole, Backend::StrengthRole,
                            Backend::PartsRole,
                            Backend::FieldOfViewRole, Backend::ParallelHeightRole, Backend::OutlinedRole, Backend::ActiveCameraRole};

bool sameShown(const SceneObject &a, const SceneObject &b);
// Whether an object at two frames is made the same: cut by the same, bent and
// shaped as much, with the same numbers in its modifiers, and of the same size
// where one of these measures in the scene.
bool sameMade(const SceneObject &a, const SceneObject &b);

// One channel of a stored object set to a value given as shown: a key at
// the frame when the object has a track of the channel, else the rest value
// by `rest`. Whether it changed anything.
bool keyOrRest(SceneObject *object, const Keyed &channel, int frame, const QVector3D &value,
               const std::function<void()> &rest);

QVector3D colorValue(const QColor &color);

// The object's own part of this name, to be changed. One that only a recipe
// brings is taken over as the recipe has it, and one there is none of yet
// starts plain.
MaterialPart partToEdit(const SceneObject &object, const QString &name);
// Has the object hold it: its number, from 1, or 0 when there is no room.
int putPart(SceneObject *object, MaterialPart part);

void takeMaterial(SceneObject *object, const SceneObject &from);

// After the placed objects have been put where they go in `scene`, puts
// every descendant that isn't placed itself where its nearest placed
// ancestor's change takes it, from where it was in `from`: the scene before
// the change, or the drag's start, so a drag's previews are each worked out
// afresh and never drift. A descendant under an ancestor that didn't change
// goes back to just as it was in `from`. Hidden descendants are carried
// too, so showing one finds it with the rest.
//
// This is the stored carry, from an ancestor's rest pose to its new rest
// pose, and it moves the descendants' rest poses only. An edit that lands
// in a key leaves the ancestor's rest pose as it was, so it carries nothing
// here: the descendants follow the key when a frame is shown (see
// shownscene.h), and carrying them here as well would move them twice. A
// descendant's own keys are never touched: keys are where things are in the
// scene, so a keyed channel stays where its keys put it.
// What the ground made of an object's keys is remembered no longer when none of those
// for its place are left. To be asked after any change to them.
void forgetGround(SceneObject *object);
void carryDescendants(QVector<SceneObject> *scene, const QVector<SceneObject> &from, const QSet<int> &placed);

// Where a turn being placed came from, which says how a key is to have it.
enum class Turns {
    Typed,   // As given, whole turns and all.
    Dragged, // Nearest what the track shows at the frame.
    Aimed,   // Worked out, as looking at something is: the shortest way from
             // the key before and to the key after (see turnAmongKeys()).
};

// The stored scene with objects put where placements say they are shown at
// the frame, worked out from `start`, and their descendants carried.
//
// With nothing animated this is the scene as it always was: each placed
// object at its placement (a light or a camera keeping its scale) and its
// descendants carried. Otherwise, parents first, each channel the placement
// changes from what the object showed is taken back through the parent's
// carry, D⁻¹ = M(parent rest) · M(parent shown)⁻¹, worked out with the
// parent as it is now placed; with no carry (the usual case) the value is
// stored bit for bit as given. It then goes in a key at the frame or in the
// rest pose (see Backend::setTransform()), and only rest moves carry
// descendants (see carryDescendants()).
QVector<SceneObject> placeObjects(const QVector<SceneObject> &start, const QVector<ObjectPlacement> &placements,
                                  int frame, Turns turns, const QSet<int> &posed = {});

// The bones that skins follow, and what limbs reach for: moved by hand with no keys
// on them they are posed, by a key at the frame. In their rest pose the mesh would
// stay as it is, and the bone only leave it.
QSet<int> posedObjects(const QVector<SceneObject> &objects);
// Placements by hand, with that of a foot or a hand that reaches for a target given
// to the target, which it then follows: moved itself it would stay where it is.
QVector<ObjectPlacement> reachingPlacements(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown,
                                            const QVector<ObjectPlacement> &placements);

} // namespace backendparts
