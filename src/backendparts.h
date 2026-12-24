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
                            Backend::FieldOfViewRole, Backend::OutlinedRole};

bool sameShown(const SceneObject &a, const SceneObject &b);

// The ease a key set at the frame keeps: that of the key there, or smooth.
Ease easeAt(const QVector<Track> &tracks, Channel channel, int frame);

// One channel of a stored object set to a value given as shown: a key at
// the frame when the object has a track of the channel, else the rest value
// by `rest`. Whether it changed anything.
bool keyOrRest(SceneObject *object, Channel channel, int frame, const QVector3D &value,
               const std::function<void()> &rest);

QVector3D colorValue(const QColor &color);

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
void carryDescendants(QVector<SceneObject> *scene, const QVector<SceneObject> &from, const QSet<int> &placed);

// The stored scene with objects put where placements say they are shown at
// the frame, worked out from `start`, and their descendants carried. typed
// says the numbers were typed, which a key keeps as they are when nothing
// carries the object; a drag's turns are keyed nearest the track's own.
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
                                  int frame, bool typed);

} // namespace backendparts
