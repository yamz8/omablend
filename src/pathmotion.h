#pragma once

#include <QVector>

#include "pathscene.h"

// Motion blur: where the things of a scene are while the shutter is open, for
// the traced render to smear them along.
//
// The shutter is open for a share of a frame, the scene's "shutter", half of
// it before the frame and half after, as Cycles has it. Every path of light
// is given a time of its own in that, from 0 at the opening to 1 at the
// closing, and meets the scene as it is then: the frame itself is at a half.
//
// Where a thing is at a time is worked out as for any frame, whole or not
// (posesAt() in gltfanim.h), so keys and their easings, parents, formulas and
// paths all count. The tracer is given it at evenly spread times and goes
// straight from one to the next, so there are as many as it takes for that to
// be the same: two for what goes straight on, more for what turns, never more
// than 3.6 degrees apart until there are 128 of them.
//
// What jumps doesn't pass through what is between. A picture has the side of
// the jump that its frame is on: up to there, or from there on, the thing
// stands where it was at the jump. So has it only what is seen at the frame,
// and only the camera that is looked through then, wherever a cut falls.
//
// Only places move, and a camera's lens. Colours, materials, the strength of
// a light and the shape of a mesh are those of the frame. A plain render goes further and
// has shapes change meanwhile too: see shuttermoments.h.
namespace PathTrace {

// Writes into a copy of the scene as shown at the frame, and into the eye on
// it, what moves. The objects are as stored, in the order of those the copy
// was made of; camera is the row of the one the eye is. With a shutter of 0,
// or where nothing moves, both stay exactly as they were.
void addMotion(SceneCopy *copy, Eye *eye, const QVector<SceneObject> &stored, int camera, double frame, double shutter);

} // namespace PathTrace
