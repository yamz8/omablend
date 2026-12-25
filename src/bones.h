#pragma once

#include <QString>
#include <QVector3D>
#include <QVector>

// Bones. A bone is an object like any other: it has a name, a place, a turn, a
// parent, keys and a collection. What it has instead of a mesh is a length: it
// goes from its own origin, its head, that many scene units along its own Y
// axis to its tail. It is drawn in the window as an outline and never rendered.
//
// A skeleton is bones parented to one another. As they stand at rest is how
// they fit the mesh they shape, and what a frame shows differs from that by
// their keys, so there is no separate pose to keep in step (see shownscene.h).

inline const QString boneKind = QStringLiteral("bone");
bool isBoneKind(const QString &kind);

inline constexpr float minBoneLength = 0.001f;
inline constexpr float maxBoneLength = 10000;

// The turn, in degrees, of a bone that points this way. Its Z axis is as near
// the scene's +Z, the front, as it can be (one that points along Z itself has
// it up), so that a positive turn about the bone's own X always swings its tail
// to the front, whichever way it points: forward for a thigh, a forearm and a
// spine alike. roll turns it that much about its own length.
QVector3D boneRotation(const QVector3D &way, float roll = 0);

// Where a bone of this place, turn, size and length ends.
QVector3D boneTail(const QVector3D &position, const QVector3D &rotation, const QVector3D &scale, float length);

// "Hand.R" for "Hand.L" and the other way round, also "hand_l", "Hand Left" and
// "LeftHand"; empty for a name with no side.
QString otherSide(const QString &name);
