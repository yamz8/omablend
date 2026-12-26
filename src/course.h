#pragma once

#include <QQuaternion>
#include <QVector>

#include <map>

#include "gltfanim.h"

struct SceneObject;

// How things go while the shutter is open, for motion blur, traced
// (pathmotion.h) and quick (shuttermoments.h) alike, so that both smear them
// over the same way. Times are from 0 at the opening to 1 at the closing, and
// the frame is at a half (see pathmotion.h for the rest of the rule).
namespace Shutter {

// What of a thing can change while the shutter is open.
enum Part { Place, Turn, Size, FieldOfView, Height, Focus, Blur, partCount };

struct Stand {
    QVector3D place, size{1, 1, 1};
    QQuaternion turn;
    float fieldOfView = 50, height = 0, focus = 0, blur = 0;
    bool operator==(const Stand &other) const {
        return place == other.place && size == other.size && turn == other.turn && fieldOfView == other.fieldOfView
            && height == other.height && focus == other.focus && blur == other.blur;
    }
};

// The angle from one turn to another, the short way, in radians.
double angleBetween(const QQuaternion &a, const QQuaternion &b);
double largestOf(const QVector3D &v);

// The poses of a scene at times within the shutter, each worked out once.
class Times {
public:
    Times(const QVector<SceneObject> &objects, double frame, double shutter);
    const QVector<Pose> &all(double time);
    const Pose &at(int row, double time) { return std::as_const(all(time))[row]; }

private:
    QVector<AnimatedNode> m_nodes;
    double m_frame, m_shutter;
    std::map<double, QVector<Pose>> m_poses;
};

// How one thing goes, from the opening to the closing.
class Course {
public:
    // reach is how far the thing goes from its own middle.
    Course(Times &times, int row, double reach);
    bool moves() const { return m_moves; }
    // How it stands at a time, in the angles its own keys have: everything
    // but its place, turn, size and lens is as given.
    Pose posed(double time, Pose rest);

    // Where it is at evenly spread times, the first at the opening and the
    // last at the closing: a power of two and one more.
    QVector<Stand> steps();

private:
    // As many as Embree takes, less the one at the end.
    static constexpr int coarse = 8, most = 128;

    Stand bare(double time);
    // Each part of it held where a jump of that part ends its way.
    Stand at(double time);

    static double apart(Part part, const Stand &a, const Stand &b);
    // A jump smaller than this can't be seen, or is only the numbers' own
    // coarseness.
    double least(Part part);

    // The jumps nearest the frame on either side of it.
    void findJumps(Part part);
    // Whether it jumps between two times, and the times just before and after.
    // What goes on evenly changes as much in one half of a short while as in
    // the other; a jump stays in one half however short the while is.
    bool jumps(Part part, double from, double to, double *before, double *after);

    // Whether going straight between so many steps is the same as going its
    // own way, at the times asked.
    bool holds(int count, const QVector<double> &asked);

    Times &m_times;
    int m_row;
    double m_reach, m_way = 0;
    bool m_moves = false;
    double m_from[partCount] = {}, m_to[partCount] = {1, 1, 1, 1, 1, 1, 1};
};

} // namespace Shutter
