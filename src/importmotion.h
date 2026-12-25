#pragma once

#include <QMap>
#include <QString>
#include <QVector>

#include "animation.h"
#include "backend.h"

// The motion of a file that is read, whatever format it came in: where each object
// is seen at every frame, made into keys.
struct SeenMotion {
    // One for each frame, in the scene; none for an object that doesn't move by itself.
    QVector<QVector3D> positions, rotations, scales;
    QMap<QString, QVector<float>> shapes; // How much of each of its shapes.
    bool isPlaced() const { return !positions.isEmpty(); }
};

// How many frames a second the times, in seconds, were made at: the first of the
// usual ones that has them all on whole frames, or 30.
int frameRateOf(const QVector<double> &times);

// The angles of the same turn that are nearest to these, going round as often as
// it takes, so that a thing turning on and on doesn't turn back.
QVector3D nearestTurn(const QVector3D &angles, const QVector3D &to);

// Gives the objects keys that have them seen so, the first of seen being at frame
// `first`. An object's parent is its place in the list from 1. Its keys are
// its own, as it is before its parent takes it along (see shownscene.h). Only
// as many as it takes: where a line from one key to the next has it right, those
// between are left out.
void giveMotion(QVector<SceneObject> *objects, const QVector<SeenMotion> &seen, int first);

// The keys of objects made at one frame rate moved to another, frame 1 of
// theirs going to `first`.
void retime(QVector<SceneObject> *objects, int fps, int to, int first);
