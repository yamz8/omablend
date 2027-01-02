#include "pathmotion.h"

#include <algorithm>
#include <cmath>

#include "course.h"
#include "picking.h"
#include "shownscene.h"
#include "shuttermoments.h"

namespace PathTrace {

using namespace Shutter;

namespace {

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

// Something that bends: a mesh, or one of the hairs on it.
struct Bender {
    static constexpr int most = 32;
    int row, hair;
    PolyMesh mesh; // At the frame.
    std::shared_ptr<const HairStrands> strands;
    // Its shape at times so many of `most` after the opening.
    QVector<QVector3D> places[most + 1];
    std::shared_ptr<const HairStrands> sways[most + 1];
    int stretches = 0;
    bool followed = true;

    qsizetype size() const { return strands ? qsizetype(strands->count) * strands->each : mesh.vertices.size(); }
    // About what one time of it takes, here and in the tracer with its tree.
    qint64 bytes() const { return qint64(size()) * (strands ? 60 : 150); }
    QVector3D point(int time, qsizetype i) const {
        if (!strands)
            return places[time][i];
        const float *p = sways[time]->points.data() + 4 * i;
        return {p[0], p[1], p[2]};
    }
    void take(int time, const SceneObject &then) {
        if (strands) {
            sways[time] = hairStrands(then, hair);
            followed = followed && sways[time] && sways[time]->count == strands->count && sways[time]->each == strands->each;
        } else {
            const PolyMesh now = drawnMesh(then);
            places[time] = now.vertices;
            followed = followed && now.vertices.size() == mesh.vertices.size() && now.faces == mesh.faces;
        }
    }
    bool stands(int step) const {
        for (int time = 0; time <= most; time += step)
            if (strands ? sways[time] != strands && sways[time]->points != strands->points : places[time] != mesh.vertices)
                return false;
        return true;
    }
    // How far off half way between two times is, at most, where there is one so
    // many after each. A few strands of thousands may leap, as they find another
    // way round what they lie on, and no number of times would do for those.
    double off(int step) const {
        if (size() == 0)
            return 0;
        std::vector<float> far(size_t(size()), 0.0f);
        for (int time = step; time < most; time += 2 * step)
            for (qsizetype i = 0; i < size(); ++i)
                far[size_t(i)] = std::max(far[size_t(i)], (point(time, i) - (point(time - step, i) + point(time + step, i)) / 2).lengthSquared());
        const auto worst = far.begin() + (qsizetype(far.size()) - 1 - (strands ? qsizetype(far.size()) / 200 : 0));
        std::nth_element(far.begin(), worst, far.end());
        return std::sqrt(double(*worst));
    }
    // Half a thousandth of its size, as for what moves, and twice that for hair,
    // which has far more points and lies too close for more to be seen.
    double least() const {
        if (size() == 0)
            return 0;
        const auto at = [&](qsizetype i) { return strands ? QVector3D(strands->points[size_t(4 * i)], strands->points[size_t(4 * i + 1)], strands->points[size_t(4 * i + 2)]) : mesh.vertices[i]; };
        QVector3D low = at(0), high = low;
        for (qsizetype i = 1; i < size(); ++i)
            for (int k = 0; k < 3; ++k)
                low[k] = std::min(low[k], at(i)[k]), high[k] = std::max(high[k], at(i)[k]);
        return (strands ? 1e-3 : 5e-4) * double((high - low).length()) / 2;
    }
};

void addBends(SceneCopy *copy, const QVector<SceneObject> &stored, double frame, double shutter, qint64 mostBytes, const std::function<bool()> &stopped) {
    ShutterMoments moments(stored, shownScene(stored, frame), frame, shutter, stopped);
    if (stopped())
        return;
    std::vector<Bender> benders;
    for (const SceneCopy::Body &body : std::as_const(copy->bodies))
        if (!body.grains && moments.mayBend(body.row) && (benders.empty() || benders.back().row != body.row || benders.back().hair != body.hair)) {
            Bender one;
            one.row = body.row, one.hair = body.hair, one.mesh = body.mesh, one.strands = body.strands;
            benders.push_back(std::move(one));
        }
    if (benders.empty())
        return;
    const auto look = [&](int from, int step) {
        for (int time = from; time <= Bender::most && !stopped(); time += step) {
            const QVector<SceneObject> then = moments.at(double(time) / Bender::most);
            for (Bender &one : benders)
                if (one.followed)
                    one.take(time, then[one.row]);
        }
    };
    const auto taken = [&](int stretches) {
        qint64 all = 0;
        for (const Bender &one : benders)
            all += one.followed ? one.bytes() * (stretches + 1) : 0;
        return all;
    };
    // An error left of a quarter with every halving is what a smooth way has.
    int stretches = 8;
    while (stretches > 2 && taken(stretches) > mostBytes)
        stretches /= 2, copy->coarseBends = true;
    look(0, Bender::most / stretches);
    if (stopped())
        return;
    const auto tidy = [&] {
        benders.erase(std::remove_if(benders.begin(), benders.end(), [&](const Bender &one) { return !one.followed || one.stands(Bender::most / stretches); }), benders.end());
    };
    tidy();
    const auto wanting = [&] {
        return std::any_of(benders.cbegin(), benders.cend(), [&](const Bender &one) { return one.off(Bender::most / stretches) / 4 > one.least(); });
    };
    while (!benders.empty() && stretches < Bender::most && wanting()) {
        if (taken(2 * stretches) > mostBytes) {
            copy->coarseBends = true;
            break;
        }
        look(Bender::most / stretches / 2, Bender::most / stretches);
        if (stopped())
            return;
        stretches *= 2;
        tidy();
    }
    for (Bender &one : benders) {
        // As few as say the same.
        one.stretches = stretches;
        const double least = one.least();
        for (double off = 0; one.stretches > 1; one.stretches /= 2)
            if ((off += one.off(Bender::most / one.stretches)) > least)
                break;
        const int step = Bender::most / one.stretches;
        QVector<QVector<QVector3D>> bends;
        QVector<std::shared_ptr<const HairStrands>> sways;
        for (int time = 0; time <= Bender::most; time += step)
            if (one.strands)
                sways << one.sways[time];
            else
                bends << one.places[time];
        for (SceneCopy::Body &body : copy->bodies)
            if (body.row == one.row && body.hair == one.hair && !body.grains)
                body.bends = bends, body.sways = sways;
    }
}

} // namespace

void addMotion(SceneCopy *copy, Eye *eye, const QVector<SceneObject> &stored, int camera, double frame, double shutter, qint64 mostBent, const std::function<bool()> &asked) {
    if (!(shutter > 0) || !(isAnimated(stored) || hairSways(stored)))
        return;
    const auto stopped = [&] { return asked && asked(); };
    addBends(copy, stored, frame, shutter, mostBent, stopped);
    const QVector<bool> animated = animatedRows(stored);
    const auto mayMove = [&](int row) { return row >= 0 && row < animated.size() && animated[row]; };
    Times times(stored, frame, shutter);
    // An object of several materials is several bodies, one after the other.
    int before = -1;
    QVector<QMatrix4x4> places;
    for (SceneCopy::Body &body : copy->bodies) {
        if (stopped())
            return;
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
