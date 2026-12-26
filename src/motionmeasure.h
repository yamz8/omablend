#pragma once

#include <QQuaternion>
#include <QString>
#include <QVector>
#include <QVector3D>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "backend.h"
#include "describeparts.h"

// What is so of a scene at each of a stretch of frames, measured on the shapes
// themselves as they are shown there: where everything is, what touches what
// is under it and how far it slides over that until the next frame, what goes
// into what, and how what bends keeps its form. It judges nothing: whether any
// of it is a fault is for motionfaults.cpp to say.
//
// The frames are worked out side by side, a few at a time and always the same
// few together, and only numbers are kept of each, so the answer is the same on
// any computer and a long scene takes no more memory than a short one, but for
// those numbers.

namespace motion {

// The ground at y = 0, where nothing in the scene is the ground itself.
inline constexpr int theGround = -1;

// An object with a surface.
struct Body {
    int row = -1;
    // Whether it goes anywhere, changes its shape, has bones, or is made anew
    // from frame to frame with other faces.
    bool moves = false, bends = false, skinned = false, remade = false;
    // It stands still, but on something that moves.
    bool waits = false;
    // Its longest side when the frames begin, and how near counts as touching.
    float size = 0, tolerance = 0;
    // The same for what it stands on: a smoothed sole may hang a little over
    // the ground it was made to stand on.
    float reach = 0;
    describing::Box still; // Where it is when the frames begin.
    int triangles = 0;
    // Too fine for its surface to be looked at.
    bool tooFine = false;
    // Every so many of its points are felt with for what is under it.
    int sparse = 1;
    // The rows of the bones of its skin; a part of it is a place in this list.
    QVector<int> bones;
};

// Where an object is. Everything has this, a bone and a camera as well.
struct PoseAt {
    QVector3D position, scale{1, 1, 1};
    QQuaternion turn;
    bool visible = true;
};

struct BodyAt {
    describing::Box box;
    bool visible = false;
    // How far its points go until the next frame looked at, on average.
    float stirred = 0;
};

struct Touch {
    int body = -1, part = -1, on = theGround;
    QVector3D place;
};
// Of what touches at two frames that follow each other: how far it went over
// what it touches, where it went least.
struct Slip {
    int body = -1, part = -1, on = theGround;
    float length = 0, rise = 0;
    QVector3D way, place;
};
struct Into {
    int a = -1, b = theGround;
    int partA = -1, partB = -1;
    float depth = 0;
    QVector3D place;
    QVector3D out; // What moves a out of b, if that is known.
};
// One part of a bending body in another part of it.
struct Fold {
    int body = -1, partA = -1, partB = -1;
    float depth = 0;
    QVector3D place;
    QVector3D out; // What moves partA out of partB.
};
// How much is left of the room in a joint, 1 for all of it.
struct Joint {
    int body = -1, part = -1;
    float share = 1;
    QVector3D place;
};
struct Stretch {
    int body = -1, part = -1, count = 0;
    float times = 1;
    QVector3D place;
};
// How far one that touches nothing is over what is under it.
struct Gap {
    int body = -1, over = theGround;
    float gap = 0;
};

struct FrameSeen {
    int frame = 0;
    // How many pairs whose boxes meet weren't looked at, for there being so many.
    int leftOut = 0;
    QVector<BodyAt> bodies; // Of those that move, by Measured::movers.
    std::vector<Touch> touches;
    std::vector<Slip> slips; // To the next frame looked at.
    std::vector<Into> into;
    std::vector<Fold> folds;
    std::vector<Joint> joints;
    std::vector<Stretch> stretches;
    std::vector<Gap> gaps;
};

struct Measured {
    int first = 0, last = 0;
    std::vector<Body> bodies;
    QVector<int> movers;   // Places in bodies.
    QVector<int> rows;     // Of all that moves, whether it has a surface or not.
    // For each of rows, where it is at every frame.
    std::vector<std::vector<PoseAt>> poses;
    // Every frame, or every so many where there is too much to look at.
    int stride = 1;
    std::vector<FrameSeen> frames;
    // What went into what, and which parts were in one another, at rest.
    std::vector<Into> restInto;
    std::vector<Fold> restFolds;
    // Whether y = 0 is the ground.
    bool ground = true;
    // How many things that move weren't looked at, for there being so many.
    int leftOut = 0;
    // The same of pairs at rest, and which pairs in the first frame.
    int restLeftOut = 0;
    std::set<std::pair<int, int>> notBegun;

    int count() const { return last - first + 1; }
};

// told are the rows that are asked about, every one when empty: what goes on
// between others isn't measured.
// With more than work to do, in nanoseconds of one processor as they are reckoned
// and not as they are measured, frames are left out between those looked at, down
// to about leastLooked of them, and then pairs of things in each. So a scene takes no
// more than a fixed time, and what is left out is the same on any computer.
constexpr double mostWork = 75e9;
inline constexpr int leastLooked = 60;
// With more frames than this between, a foot may have been lifted and put down
// again, and what slides isn't told.
inline constexpr int mostApart = 3;
Measured measured(const QVector<SceneObject> &stored, int first, int last, const QVector<bool> &told, double work = mostWork);

// The most frames in one go, and the most places kept, all things together.
inline constexpr int mostFrames = 2000;
inline constexpr qsizetype mostPlaces = 2000000;
// A mesh of more triangles than this isn't measured but for where it is.
inline constexpr int mostTriangles = 400000;

// Whether two that move belong together: one hangs from the other, or both
// follow the bones of one skeleton. Rows; each root is named by a row.
QVector<int> families(const QVector<SceneObject> &stored);
// Whether the one is above the other in the tree of parents.
bool hangsFrom(const QVector<int> &parents, int row, int above);

} // namespace motion
