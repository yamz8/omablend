#pragma once

#include <QQuaternion>
#include <QVector3D>
#include <QVector>

#include "rig.h"

// Reaching: the bones of a limb bent so that its end comes to a place, as a leg
// is so that its foot stands where it was planted.
//
// The bone with the reach is the end of the limb (a foot, a hand) and rides its
// target as if it were the target's child: what the target has moved and turned
// since rest is what the end does. The two may so stand apart at rest, and at
// rest the end's place is its own and no bone turns, however far the target is.
// The bones above it are bent to bring it there, from how their keys and
// parents have them at the frame.
//
// A pole says which way a limb bends: turned about the line from its start to its end,
// the bend keeps the angle to the pole it has at rest. Without one it bends as it stands.

// The turn of each bone of a limb. joints has where each starts and where the
// last one ends; they are put where the turns bring them. front is the way
// a limb that is quite straight bends, and stretch lets it grow to reach,
// by as many times as is returned in longer.
QVector<QQuaternion> reachTurns(QVector<QVector3D> *joints, const QVector3D &goal, const QVector3D &front, bool stretch,
                                double *longer);

// Puts a row that reaches, and its limb, where the reach has them. rests are the
// poses at rest and poses those at the frame, all of the limb's and what it
// reaches for worked out; own is the row's by its keys alone.
void applyReach(const QVector<RigNode> &nodes, int row, const QVector<Pose> &rests, const Pose &own, QVector<Pose> *poses);

// The rotation of an object turned this much more, of the angles that say it
// those nearest to what it had.
QVector3D turnedBy(const QQuaternion &turn, const QVector3D &rotation);

// Whether a limb is as good as straight at rest, so that how it stands doesn't
// say which way it bends.
bool standsStraight(const QVector<QVector3D> &joints);
