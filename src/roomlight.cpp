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
} // namespace

RoomLight roomLightAt(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment, double aspect) {
    if (!camera.isCamera() || !covered(shown, camera.position))
        return {};
    return PathTrace::roomLight(PathTrace::SceneCopy::of(shown, environment), PathTrace::Eye::of(camera, shown), aspect);
}
