#pragma once

#include <QHash>
#include <QVector>

#include "backend.h"

// A recipe makes a shape anew at every frame, as the one does whose letters
// come one by one, and a file for another program holds one shape. But where
// whole pieces of it only move, turn and grow, each can be an object of its own
// under the one it is of, with keys, which every format has.
//
// What moves is found by comparing the points of the frames, not by knowing the
// recipe. A piece is a letter of a text, and of anything else what hangs
// together in the mesh before its modifiers. One that isn't there at a frame,
// as it has no size yet, is at a scale of 0 there.
//
// It goes in two steps, as what an object is made to look like for a file goes
// by all of its shape (see varyexport.h):
//
//   MovingPieces pieces(objects, timing);
//   file(pieces.apart(dressed(pieces.whole())));
class MovingPieces {
public:
    // More pieces than this in a scene, or pieces times frames, and they stay
    // together and at rest, which cutWhileMoving() then says.
    static constexpr int mostPieces = 8000;
    static constexpr qint64 mostPlaces = 4'000'000;

    MovingPieces(const QVector<SceneObject> &objects, const Timing &timing);

    // The objects with each that comes apart as it is when all of it is there,
    // and nothing left that changes its shape.
    const QVector<SceneObject> &whole() const { return m_whole; }
    // The same with the pieces at the end, given whole() with other looks.
    QVector<SceneObject> apart(const QVector<SceneObject> &dressed) const;
    // How many pieces there are of all.
    int count() const;

    struct Piece {
        QVector<int> faces; // Of the whole mesh.
        QVector3D middle;   // What it turns about, in the mesh's own space.
        // Where it is when all of it is there, in the scene, and the keys.
        QVector3D position, rotation, scale;
        QVector<Track> tracks;
    };

private:
    QVector<SceneObject> m_whole;
    QHash<int, QVector<Piece>> m_pieces; // By row.
};
