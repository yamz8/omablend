#include "pathmotion.h"

#include <algorithm>
#include <cmath>

#include "course.h"
#include "shownscene.h"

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
