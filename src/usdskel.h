#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QVector>
#include <tuple>

#include "importparts.h"
#include "usdscene.h"

// What a USD scene says of bones and of the shapes of meshes (UsdSkel), read
// from its prims for usdimport.cpp, which makes objects of it.
//
// A Skeleton names its joints by paths, "Hips/Spine", in any order it likes,
// with where each was when meshes were bound to it and where it is when nothing
// moves it. A SkelAnimation has its own list of joints and the place each has
// against its parent over time, and how much shows of shapes it names. What
// binds a mesh to them may be said on any prim above it.
//
// Every count and number is checked, and one that can't be right refuses the
// file, with why as a clause about "it".

// Which prims say what of a mesh's skin, -1 for none: itself or any above it.
struct UsdBinding {
    int skeleton = -1, animation = -1; // The prims named.
    int indices = -1, weights = -1, placed = -1, joints = -1, method = -1; // Those that say it.
    int root = 0; // Which of the SkelRoots met it is in.
    bool operator!=(const UsdBinding &other) const {
        const auto all = [](const UsdBinding &one) {
            return std::tuple(one.skeleton, one.animation, one.indices, one.weights, one.placed, one.joints, one.method, one.root);
        };
        return all(*this) != all(other);
    }
};
// Has the prim's own say go before what is said above it. False past a limit
// of the scene's.
bool bindUsd(UsdScene &scene, int prim, UsdBinding *binding);

struct UsdSkeleton {
    struct Joint {
        Place bound, rest; // Where it was when bound, in the skeleton, and at rest, against its parent.
        int parent = -1;   // Before it.
        QByteArray path;
        QString name;
        // Of one Omablend wrote: its lasting id and that of its parent, and how long it is.
        QString id, over;
        float length = 0;
        bool isBone = true; // Or the mesh itself, for points that follow no bone.
    };
    QVector<Joint> joints;
    QHash<QByteArray, int> known; // By path.
    QVector<int> places;          // Of the joints in the file's order.
};
bool readUsdSkeleton(UsdScene &scene, int prim, UsdSkeleton *out, QString *why);

// Numbers over time, those between two samples on the way from one to the other.
class UsdTrack {
public:
    // wanted is how many numbers there are each time, or -1 for any. An empty
    // one isn't wrong, and isGiven() tells.
    bool open(UsdScene &scene, int prim, const QByteArray &name, qint64 wanted, bool turns, QString *why);
    bool isGiven() const { return !m_rest.isEmpty(); }
    // Those at a time, or false with why when they are broken there.
    bool at(UsdScene &scene, double time, QVector<double> *out, QString *why);
    const QVector<double> &rest() const { return m_rest; }
    const QVector<double> &times() const { return m_samples.times; }

private:
    bool sample(UsdScene &scene, qsizetype at, const QVector<double> **out, QString *why);
    UsdScene::Samples m_samples;
    QVector<double> m_rest;
    qint64 m_wanted = 0;
    bool m_turns = false;
    QString m_where;
    struct {
        qsizetype at = -1;
        QVector<double> numbers;
    } m_last[2];
};

struct UsdSkelMotion {
    QVector<QByteArray> joints, shapes;
    QHash<QByteArray, int> shapeAt; // Where among them each is.
    UsdTrack moves, turns, sizes, weights;
    // Whether it says where joints are: USD takes all three or none.
    bool places() const { return !joints.isEmpty() && moves.isGiven() && turns.isGiven() && sizes.isGiven(); }
};
bool readUsdMotion(UsdScene &scene, int prim, UsdSkelMotion *out, QString *why);
