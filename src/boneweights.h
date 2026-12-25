#pragma once

#include <QString>
#include <QVector3D>
#include <QVector>

#include "meshes.h"
#include "skinning.h"

// How much each bone holds each point of a mesh, found from where the bones lie
// in it, and the ways to change that. Pure functions: a mesh and bones in, weights
// out, the same for the same input however many processors there are.

// A bone at rest, in the mesh's own space.
struct BoneSegment {
    QVector3D head, tail; // The same for a bone that is only a point.
    // How thick it is. Distances are counted from this far out, so a thick bone
    // reaches farther than a thin one, and holds what is within it whole.
    float radius = 0;
};

struct WeightOptions {
    // How firmly each bone holds what is nearest to it. Higher keeps the joints
    // tight, lower spreads them out. 1 is as Blender has it; the paper's own is
    // a quarter.
    float heat = 1;
    // A bone that holds a point less than this lets go of it, fading out from
    // twice as much, so that far bones don't tug a little at everything.
    float least = 0.025f;
};

struct WeightResult {
    SkinWeights weights;
    // Why there are none: no bones, too many, or numbers that aren't any.
    QString error;
    // The points of loose parts that no bone sees, in order. They have weights
    // too, those of the nearest surface that has some, as a button goes with the
    // shirt, or else by plain distance; but they are worth a look.
    QVector<int> unreached;

    bool ok() const { return error.isEmpty(); }
};

// Weights by bone heat (Baran and Popovic 2007, Automatic Rigging and Animation
// of 3D Characters): the surface is warmed where it sees its nearest bone, more
// the nearer it is, and the warmth settles along the surface. It goes only
// along it, so what lies close by but is far to walk, as one leg from the other,
// isn't touched.
//
// Any mesh does: open, in loose parts, crossing itself, with edges of three
// faces or faces turned inside out. Every point gets weights that are 1 in all.
WeightResult automaticWeights(const PolyMesh &mesh, const QVector<BoneSegment> &bones, const WeightOptions &options = {});

struct Influence {
    int bone = 0;
    float weight = 0;
};
// Weights from any number of influences a point: the same bone's added up, the
// largest four kept, and 1 in all. Those below 0, not finite, or of no bone that
// can be written count for nothing, and a point left with none has weights of 0.
SkinWeights limited(const QVector<QVector<Influence>> &influences);

// The same weights in order and 1 in all. A point with none is left with none.
SkinWeights normalised(const SkinWeights &weights);

// Each point's weights brought towards the mean of its neighbours', by amount
// (0 to 1), as many times over as rounds says. With points given, only those
// change.
SkinWeights smoothed(const PolyMesh &mesh, const SkinWeights &weights, float amount = 0.5f, int rounds = 1,
                     const QVector<int> &points = {});

// One half of the mesh given the weights of the other, across the plane where
// the axis (0, 1 or 2) is 0. otherBone has, for each bone, the one on the other
// side: itself for one in the middle; bones past its end are their own. From the
// positive side to the negative, or the other way round. The halves needn't match
// point for point: each takes what the surface has across from it. Points on the
// plane are made even.
SkinWeights mirrored(const PolyMesh &mesh, const SkinWeights &weights, int axis, const QVector<int> &otherBone,
                     bool fromPositive = true);
