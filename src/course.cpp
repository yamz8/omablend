#include "course.h"

#include <algorithm>
#include <cmath>

#include "shownscene.h"

namespace Shutter {
namespace {
// As far as a place may be off by its numbers alone: what a parent carries is
// put on round ones (tidyVector() in picking.cpp).
double coarseness(const QVector3D &place) { return 4e-6 * std::max(1.0, largestOf(place)); }
} // namespace

// By the way between them rather than its cosine, which can't tell small ones.
double angleBetween(const QQuaternion &a, const QQuaternion &b) {
    const QVector4D p = a.toVector4D(), q = b.toVector4D();
    const double apart = std::min((p - q).length(), (p + q).length());
    return 4 * std::asin(std::min(1.0, apart / 2));
}

double largestOf(const QVector3D &v) { return std::max({std::abs(v.x()), std::abs(v.y()), std::abs(v.z())}); }

Times::Times(const QVector<SceneObject> &objects, double frame, double shutter)
    : m_nodes(animatedNodes(objects)), m_frame(frame), m_shutter(shutter) {}

const QVector<Pose> &Times::all(double time) {
    auto found = m_poses.find(time);
    if (found == m_poses.end())
        found = m_poses.emplace(time, posesAt(m_nodes, m_frame + (time - 0.5) * m_shutter)).first;
    return found->second;
}

Course::Course(Times &times, int row, double reach) : m_times(times), m_row(row), m_reach(reach) {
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

QVector<Stand> Course::steps() {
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

Stand Course::bare(double time) {
    const Pose &pose = m_times.at(m_row, time);
    return {pose.position, pose.scale, QQuaternion::fromEulerAngles(pose.rotation), pose.fieldOfView, pose.parallelHeight, pose.focus, pose.blur};
}

Stand Course::at(double time) {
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

double Course::apart(Part part, const Stand &a, const Stand &b) {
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

double Course::least(Part part) {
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

void Course::findJumps(Part part) {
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

bool Course::jumps(Part part, double from, double to, double *before, double *after) {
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

bool Course::holds(int count, const QVector<double> &asked) {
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

Pose Course::posed(double time, Pose rest) {
    if (!m_moves)
        return rest;
    const auto then = [&](Part part) -> const Pose & { return m_times.at(m_row, std::clamp(time, m_from[part], m_to[part])); };
    rest.position = then(Place).position;
    rest.rotation = then(Turn).rotation;
    rest.scale = then(Size).scale;
    rest.fieldOfView = then(FieldOfView).fieldOfView;
    rest.parallelHeight = then(Height).parallelHeight;
    rest.focus = then(Focus).focus;
    rest.blur = then(Blur).blur;
    return rest;
}

} // namespace Shutter
