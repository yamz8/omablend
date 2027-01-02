#pragma once

#include <QVector>
#include <functional>
#include <memory>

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
// What bends, a skin, a shape key, a recipe, a cloth and the hair on it, has its
// points at evenly spread times as well, at most 32 stretches of them, and as
// many as are needed for the straight ways between them to look the same. They
// are where a plain render has them (see shuttermoments.h), which holds a shape
// that leaps, or has other points all at once, at the frame's side of that. What
// can't be told point by point even so is as at the frame. All of it takes no
// more than mostBent bytes: there are fewer times where it would.
//
// Colours, materials and the strength of a light are those of the frame.
namespace PathTrace {

constexpr qint64 mostBent = qint64(1) << 29;

// How the things of one scene bend, for the next to be known to bend the same:
// what each was made of at every time that was looked at, which is little beside
// the points that came of it. Nothing changes one once it is made, so threads
// may share it.
struct KnownBends;
struct BendMemory {
    // Of the scene before, if any, and then of this one; null where nothing bends.
    std::shared_ptr<const KnownBends> known;
    // Stops where anything bends otherwise than is known, and works out no shape.
    bool onlyKnown = false;
    // Whether all of it was known. What bends has its number then, and no points.
    bool same = false;
};

// Writes into a copy of the scene as shown at the frame, and into the eye on
// it, what moves. The objects are as stored, in the order of those the copy
// was made of; camera is the row of the one the eye is. With a shutter of 0,
// or where nothing moves, both stay exactly as they were. stopped is asked as it
// goes, and once it says true this soon ends, with what was written of no use.
// With a memory that knows something, its numbers are given to what bends as it
// says; that is for who has made something of the points already.
void addMotion(SceneCopy *copy, Eye *eye, const QVector<SceneObject> &stored, int camera, double frame, double shutter, qint64 mostBent = PathTrace::mostBent,
               const std::function<bool()> &stopped = {}, BendMemory *memory = nullptr);

} // namespace PathTrace
