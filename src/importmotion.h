#pragma once

#include <QMap>
#include <QString>
#include <QVector>

#include "animation.h"
#include "backend.h"
#include "importparts.h"

// The motion of a file that is read, whatever format it came in: where each object
// is seen at every frame, made into keys.
struct SeenMotion {
    // One for each frame, in the scene; none for an object that doesn't move by itself.
    QVector<QVector3D> positions, rotations, scales;
    QMap<QString, QVector<float>> shapes; // How much of each of its shapes.
    bool isPlaced() const { return !positions.isEmpty(); }
};

// Of all shapes that change in a file, how many weights are worked out: fifteen faces
// of fifty shapes for as long as a track can be.
inline constexpr qint64 maxWeighings = 8 * 1000 * 1000;

// How many frames a second the times, in seconds, were made at: the first of the
// usual ones that has them all on whole frames, or 30.
int frameRateOf(const QVector<double> &times);

// Adds where an object is at one more frame. rest is the object as it stands, whose
// mirrored ways it keeps. False when it is sheared there, by something above it
// that is stretched one way: then it is turned and scaled as near to that as can be.
bool seeAt(const SceneObject &rest, const Place &at, SeenMotion *seen);

// Gives the objects keys that have them seen so, the first of seen being at frame
// `first`. An object's parent is its place in the list from 1. Its keys are
// its own, as it is before its parent takes it along (see shownscene.h). Only
// as many as it takes: where a line from one key to the next has it right, those
// between are left out.
void giveMotion(QVector<SceneObject> *objects, const QVector<SeenMotion> &seen, int first);
