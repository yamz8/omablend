#include "roomlight.h"

#include <algorithm>

#include "backend.h"
#include "modifiers.h"
#include "picking.h"
#include "pathtrace.h"

namespace {
// Whether some of the scene is over the point, or round it, by its boxes.
bool covered(const QVector<SceneObject> &shown, const QVector3D &point) {
    for (const SceneObject &object : shown) {
        if (!object.visible || !object.hasMesh())
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.vertices.isEmpty())
            continue;
        const QMatrix4x4 place = objectTransform(object);
        QVector3D low = place.map(mesh.vertices.first()), high = low;
        for (const QVector3D &vertex : mesh.vertices) {
            const QVector3D at = place.map(vertex);
            for (int i = 0; i < 3; ++i)
                low[i] = std::min(low[i], at[i]), high[i] = std::max(high[i], at[i]);
        }
        if (low.x() <= point.x() && point.x() <= high.x() && low.z() <= point.z() && point.z() <= high.z() && high.y() > point.y())
            return true;
    }
    return false;
}

// What was asked last, and the answer. One render asks several times of the
// same scene: the command that reports it, and each frame drawn to measure the
// light. All of a scene's shapes are made and sorted for the rays each time,
// which for a furnished room is seconds. The scene shares its shapes with the
// one it came from, so to keep it, and to see that it is the same, is cheap.
struct Asked {
    QVector<SceneObject> shown;
    SceneObject camera;
    Environment environment;
    double aspect = 0;
    RoomLight light;

    bool same(const QVector<SceneObject> &others, const SceneObject &eye, const Environment &around, double shape) const {
        return aspect == shape && environment == around && camera == eye && shown == others;
    }
};
} // namespace

static RoomLight measured(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment, double aspect) {
    if (!camera.isCamera() || !covered(shown, camera.position))
        return {};
    // One that is seen is read at its finest, which light alone doesn't need.
    Environment around = environment;
    around.visible = false;
    return PathTrace::roomLight(PathTrace::SceneCopy::of(shown, around), PathTrace::Eye::of(camera, shown), aspect);
}

RoomLight roomLightAt(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment, double aspect) {
    thread_local Asked last;
    if (!last.same(shown, camera, environment, aspect))
        last = {shown, camera, environment, aspect, measured(shown, camera, environment, aspect)};
    return last.light;
}
