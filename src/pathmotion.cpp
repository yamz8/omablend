#include "pathmotion.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "gltfanim.h"
#include "shownscene.h"

namespace PathTrace {
namespace {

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

// The angle from one turn to another, the short way, in radians. By the way
// between them rather than its cosine, which can't tell small ones.
double angleBetween(const QQuaternion &a, const QQuaternion &b) {
    const QVector4D p = a.toVector4D(), q = b.toVector4D();
    const double apart = std::min((p - q).length(), (p + q).length());
    return 4 * std::asin(std::min(1.0, apart / 2));
}

double largestOf(const QVector3D &v) { return std::max({std::abs(v.x()), std::abs(v.y()), std::abs(v.z())}); }

// The poses of a scene at times within the shutter, each worked out once.
class Times {
public:
    Times(const QVector<SceneObject> &objects, double frame, double shutter)
        : m_nodes(animatedNodes(objects)), m_frame(frame), m_shutter(shutter) {}
    const Pose &at(int row, double time) {
        auto found = m_poses.find(time);
        if (found == m_poses.end())
            found = m_poses.emplace(time, posesAt(m_nodes, m_frame + (time - 0.5) * m_shutter)).first;
        return std::as_const(found->second)[row];
    }

private:
    QVector<AnimatedNode> m_nodes;
    double m_frame, m_shutter;
    std::map<double, QVector<Pose>> m_poses;
};

// How one thing goes, from the opening to the closing.
class Course {
public:
    // reach is how far the thing goes from its own middle.
    Course(Times &times, int row, double reach) : m_times(times), m_row(row), m_reach(reach) {
        // Nothing is looked for in what stands still, or in a part that does.
        for (int i = 0; i <= 2 * coarse; ++i)
            m_moves = m_moves || !(bare(i / (2.0 * coarse)) == bare(0.5));
        if (!m_moves)
            return;
        for (int part = 0; part < partCount; ++part)
            findJumps(Part(part));
        for (int i = 0; i < coarse; ++i)
            m_way += double((at((i + 1.0) / coarse).place - at(double(i) / coarse).place).length());
        // It may have done nothing but jump.
        m_moves = false;
        for (int i = 0; i <= 2 * coarse; ++i)
            m_moves = m_moves || !(at(i / (2.0 * coarse)) == at(0.5));
    }
    bool moves() const { return m_moves; }

    // Where it is at evenly spread times, the first at the opening and the
    // last at the closing: a power of two and one more.
    QVector<Stand> steps() {
        // Besides its middle, a place in each stretch that no even number of
        // whole turns brings round to where it was.
        QVector<double> asked;
        for (int i = 0; i < coarse; ++i)
            asked << (i + 0.5) / coarse << (i + 0.382) / coarse;
        int count = coarse;
        while (count < most && !holds(count, asked)) {
            count *= 2;
            asked.clear();
            for (int i = 0; i < count; ++i)
                asked << (i + 0.5) / count;
        }
        if (count == coarse) {
            for (int i = 0; i <= coarse; ++i)
                asked << double(i) / coarse;
            while (count > 1 && holds(count / 2, asked))
                count /= 2;
        }
        QVector<Stand> result;
        for (int i = 0; i <= count; ++i)
            result << at(double(i) / count);
        return result;
    }

private:
    // As many as Embree takes, less the one at the end.
    static constexpr int coarse = 8, most = 128;

    Stand bare(double time) {
        const Pose &pose = m_times.at(m_row, time);
        return {pose.position, pose.scale, QQuaternion::fromEulerAngles(pose.rotation), pose.fieldOfView, pose.parallelHeight, pose.focus, pose.blur};
    }
    // Each part of it held where a jump of that part ends its way.
    Stand at(double time) {
        const auto when = [&](Part part) { return std::clamp(time, m_from[part], m_to[part]); };
        Stand stand;
        stand.place = bare(when(Place)).place;
        stand.turn = bare(when(Turn)).turn;
        stand.size = bare(when(Size)).size;
        stand.fieldOfView = bare(when(FieldOfView)).fieldOfView;
        stand.height = bare(when(Height)).height;
        stand.focus = bare(when(Focus)).focus;
        stand.blur = bare(when(Blur)).blur;
        return stand;
    }

    static double apart(Part part, const Stand &a, const Stand &b) {
        switch (part) {
        case Place: return double((a.place - b.place).length());
        case Turn: return angleBetween(a.turn, b.turn);
        case Size: return largestOf(a.size - b.size);
        case FieldOfView: return std::abs(double(a.fieldOfView) - b.fieldOfView);
        case Height: return std::abs(double(a.height) - b.height);
        case Focus: return std::abs(double(a.focus) - b.focus);
        case Blur: return std::abs(double(a.blur) - b.blur);
        case partCount: break;
        }
        return 0;
    }
    // As far as a place may be off by its numbers alone: what a parent carries
    // is put on round ones (tidyVector() in picking.cpp).
    static double coarseness(const QVector3D &place) { return 4e-6 * std::max(1.0, largestOf(place)); }
    // A jump smaller than this can't be seen, or is only the numbers' own
    // coarseness.
    double least(Part part) {
        const Stand now = bare(0.5);
        switch (part) {
        case Place: return std::max(1e-3 * m_reach, coarseness(now.place));
        case Turn: return 1e-3;
        case Size: return std::max(1e-6, 1e-3 * largestOf(now.size));
        case FieldOfView: return 0.01;
        case Height: return std::max(1e-6, 1e-3 * now.height);
        case Focus: return std::max(1e-4, 1e-3 * now.focus);
        case Blur: return 1e-4;
        case partCount: break;
        }
        return 0;
    }

    // The jumps nearest the frame on either side of it.
    void findJumps(Part part) {
        double before = 0, after = 0;
        for (int i = coarse / 2; i < coarse; ++i)
            if (jumps(part, double(i) / coarse, (i + 1.0) / coarse, &before, &after)) {
                m_to[part] = before;
                break;
            }
        for (int i = coarse / 2 - 1; i >= 0; --i)
            if (jumps(part, double(i) / coarse, (i + 1.0) / coarse, &before, &after)) {
                m_from[part] = after;
                break;
            }
    }
    // Whether it jumps between two times, and the times just before and after.
    // What goes on evenly changes as much in one half of a short while as in
    // the other; a jump stays in one half however short the while is.
    bool jumps(Part part, double from, double to, double *before, double *after) {
        const double least = this->least(part);
        for (int halved = 0; halved < 20; ++halved) {
            const double middle = (from + to) / 2;
            const Stand now = bare(middle);
            const double first = apart(part, bare(from), now), second = apart(part, now, bare(to));
            if (std::abs(first - second) < least)
                return false;
            (first > second ? to : from) = middle;
        }
        *before = from, *after = to;
        return true;
    }

    // Whether going straight between so many steps is the same as going its
    // own way, at the times asked.
    bool holds(int count, const QVector<double> &asked) {
        // Half a thousandth of what is seen of it: its size or its way.
        const double off = std::max({5e-4 * m_reach, 5e-4 * m_way, coarseness(bare(0.5).place)});
        constexpr double mostTurn = 3.6 * M_PI / 180;
        for (const double time : asked) {
            const int step = std::min(int(time * count), count - 1);
            const Stand a = at(double(step) / count), b = at((step + 1.0) / count), now = at(time);
            const float t = float(time * count - step);
            const auto between = [t](float from, float to) { return from + (to - from) * t; };
            if (angleBetween(a.turn, b.turn) > mostTurn || angleBetween(QQuaternion::slerp(a.turn, b.turn, t), now.turn) > 2e-3
                || double((a.place + (b.place - a.place) * t - now.place).length()) > off
                || largestOf(a.size + (b.size - a.size) * t - now.size) > 1e-3 * largestOf(now.size) + 1e-6
                || std::abs(between(a.fieldOfView, b.fieldOfView) - now.fieldOfView) > 0.01f
                || std::abs(between(a.height, b.height) - now.height) > 1e-3f * now.height
                || std::abs(between(a.focus, b.focus) - now.focus) > 1e-3f * now.focus + 1e-4f
                || std::abs(between(a.blur, b.blur) - now.blur) > 1e-3f * now.blur + 1e-5f)
                return false;
        }
        return true;
    }

    Times &m_times;
    int m_row;
    double m_reach, m_way = 0;
    bool m_moves = false;
    double m_from[partCount] = {}, m_to[partCount] = {1, 1, 1, 1, 1, 1, 1};
};

// The steps as the tracer moves a mesh by them. It has to find its way back
// from the scene into the mesh, which there is none of once a side of it is
// nothing, so that is left a trace.
QVector<QMatrix4x4> placesOf(QVector<Stand> steps) {
    double most = 0;
    for (const Stand &step : std::as_const(steps))
        most = std::max(most, largestOf(step.size));
    const float trace = float(std::max(1e-4 * most, 1e-6));
    QVector<QMatrix4x4> places;
    for (Stand &step : steps) {
        for (int axis = 0; axis < 3; ++axis)
            if (std::abs(step.size[axis]) < trace)
                step.size[axis] = std::copysign(trace, step.size[axis]);
        QMatrix4x4 place;
        place.translate(step.place);
        place.rotate(step.turn);
        place.scale(step.size);
        places << place;
    }
    return places;
}

} // namespace

void addMotion(SceneCopy *copy, Eye *eye, const QVector<SceneObject> &stored, int camera, double frame, double shutter) {
    if (!(shutter > 0) || !isAnimated(stored))
        return;
    const QVector<bool> animated = animatedRows(stored);
    const auto mayMove = [&](int row) { return row >= 0 && row < animated.size() && animated[row]; };
    Times times(stored, frame, shutter);
    // An object of several materials is several bodies, one after the other.
    int before = -1;
    QVector<QMatrix4x4> places;
    for (SceneCopy::Body &body : copy->bodies) {
        if (!mayMove(body.row) || body.grains)
            continue;
        if (body.row != before) {
            before = body.row;
            places.clear();
            const QVector3D size(body.place.column(0).length(), body.place.column(1).length(), body.place.column(2).length());
            float reach = 0;
            for (const QVector3D &point : std::as_const(body.mesh.vertices))
                reach = std::max(reach, (point * size).lengthSquared());
            Course course(times, body.row, std::sqrt(reach));
            if (course.moves())
                places = placesOf(course.steps());
        }
        body.during = places;
        if (body.strands)
            for (QMatrix4x4 &place : body.during)
                place.scale(body.unscaled);
    }
    // What has no size of its own is judged by how far it goes.
    constexpr double point = 0.01;
    for (SceneCopy::Lamp &lamp : copy->lamps) {
        if (!mayMove(lamp.row))
            continue;
        Course course(times, lamp.row, point);
        if (course.moves())
            for (const Stand &step : course.steps())
                lamp.during << SceneCopy::Lamp::Step{step.place, step.turn};
    }
    if (mayMove(camera)) {
        Course course(times, camera, point);
        if (course.moves())
            for (const Stand &step : course.steps()) {
                Eye then = *eye;
                then.position = step.place, then.rotation = step.turn, then.fieldOfView = step.fieldOfView, then.parallelHeight = step.height, then.blur = step.blur;
                // With none set it stays on what it was on at the frame, or it
                // would jump as something else comes to the middle.
                if (step.focus > 0)
                    then.focus = step.focus;
                eye->during << then;
            }
    }
}

} // namespace PathTrace
