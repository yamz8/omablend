#pragma once

#include <QMatrix4x4>
#include <QVector3D>
#include <QVector>

#include <array>

// A mesh moved by bones: each point is held by up to four of them, and goes
// where they go, each as much as its weight says. This knows nothing of scenes
// or of how the weights came about (see boneweights.h for that).

// As many bones as can hold one point. glTF, FBX and the engines that read
// them have it so too.
constexpr int mostInfluences = 4;

// Which bones hold each point and how much: the largest first, 1 in all, and
// bone 0 with weight 0 where fewer than four do.
struct SkinWeights {
    QVector<std::array<quint16, mostInfluences>> bones;
    QVector<std::array<float, mostInfluences>> weights;

    qsizetype size() const { return bones.size(); }
    bool isEmpty() const { return bones.isEmpty(); }
    bool operator==(const SkinWeights &other) const { return bones == other.bones && weights == other.weights; }
    bool operator!=(const SkinWeights &other) const { return !(*this == other); }
};

enum class SkinMethod {
    // The mean of where each bone would put the point. What engines do; a
    // joint loses volume when it is twisted or sharply bent.
    Linear,
    // The mean of the motions themselves (Kavan et al. 2007, Skinning with Dual
    // Quaternions), which keeps the volume and can bulge where a joint bends.
    // Any scale in the bones is blended by itself first, as a dual quaternion
    // can only turn and move.
    DualQuaternion
};

// The points as the bones move them. fromRest has, for each bone, the matrix
// that takes a point from where it is at rest to where the bone has it now, so
// all identities change nothing. A point nothing holds stays where it is, and
// so do those past the end of the weights; a bone past the end of fromRest is
// taken to be at rest.
//
// size is the scale the points are drawn with. In a space stretched along one
// axis a turn is no turn any more, and the mean of motions means nothing, so
// that mean is taken where the points are drawn. The linear mean is the same in
// both.
QVector<QVector3D> skinned(const QVector<QVector3D> &points, const SkinWeights &weights,
                           const QVector<QMatrix4x4> &fromRest, SkinMethod method = SkinMethod::Linear,
                           const QVector3D &size = {1, 1, 1});
