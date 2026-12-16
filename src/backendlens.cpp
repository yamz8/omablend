#include <cmath>
#include <functional>

#include "backend.h"
#include "depthoffield.h"

// The Backend's setters for a camera's depth of field, kept here beside
// depthoffield.h. They work as setFieldOfView() does: each a step of its
// own, a key at the frame shown when the channel has a track, the rest
// value when it hasn't.

namespace {
bool keyOrRest(SceneObject *object, Channel channel, int frame, float value, const std::function<void()> &rest) {
    if (const Track *track = trackFor(object->tracks, channel)) {
        Ease ease = Ease::Smooth;
        for (const Key &key : track->keys)
            if (key.frame == frame)
                ease = key.ease;
        return setKey(&object->tracks, channel, frame, {value, 0, 0}, ease);
    }
    rest();
    return true;
}
} // namespace

void Backend::setFocus(const QList<int> &ids, double distance) {
    editObjects(ids, distance, [](SceneObject &object, const SceneObject &shown, double value, int frame) {
        const float clamped = qBound(float(minFocus), float(value), float(maxFocus));
        if (!object.isCamera() || shown.focus == clamped)
            return false;
        return keyOrRest(&object, Channel::Focus, frame, clamped, [&] { object.focus = clamped; });
    });
}

void Backend::setBlur(const QList<int> &ids, double amount) {
    if (!std::isfinite(amount))
        return;
    if (m_pendingDrag)
        finishDrag();
    const float clamped = qBound(0.0f, float(amount), float(maxBlur));
    const QVector<SceneObject> shown = objects();
    QVector<SceneObject> edited = m_objects;
    QList<int> rows;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || rows.contains(row) || !edited[row].isCamera() || shown[row].blur == clamped)
            continue;
        SceneObject &object = edited[row];
        keyOrRest(&object, Channel::Blur, m_frame, clamped, [&] { object.blur = clamped; });
        // A blur needs a focus: one never set is set to where the render
        // would focus anyway, so the file, describe and the panel say it.
        if (clamped > 0 && object.focus <= 0 && !trackFor(object.tracks, Channel::Focus))
            object.focus = float(autoFocus(shown, shown[row]));
        rows << row;
    }
    if (rows.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row] = edited[row];
        changed(row);
    }
    record(before);
}

bool Backend::focusOn(int cameraId, int targetId) {
    const QVector<SceneObject> &shown = objects();
    const int cameraRow = rowOf(cameraId), targetRow = rowOf(targetId);
    if (cameraRow < 0 || targetRow < 0 || cameraRow == targetRow || !shown[cameraRow].isCamera())
        return false;
    const double depth = depthAlong(shown[cameraRow], centreOfBounds(shown[targetRow]));
    if (depth < minFocus)
        return false;
    setFocus({cameraId}, depth);
    return true;
}
