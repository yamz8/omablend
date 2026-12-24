#include "pathscene.h"

#include "depthoffield.h"
#include "modifiers.h"
#include "picking.h"

namespace PathTrace {

SceneCopy SceneCopy::of(const QVector<SceneObject> &shown, const Environment &environment) {
    SceneCopy copy;
    copy.environment = environment;
    for (qsizetype row = 0; row < shown.size(); ++row) {
        const SceneObject &object = shown[row];
        if (!object.visible)
            continue;
        if (object.isLight()) {
            copy.lamps << Lamp{object.kind, object.color, object.position, object.rotation, object.strength, object.spotAngle, object.castsShadow};
            continue;
        }
        if (!object.hasMesh())
            continue;
        Body body;
        body.mesh = evaluatedMesh(object);
        if (body.mesh.isEmpty())
            continue;
        body.shading = drawnShading(object);
        if (const SceneTexture &texture = object.material.texture; texture.isSet())
            body.mapping = TextureMapping{object.kind, object.scale, texture.tileSize(), texture.rotation, texture.upright()};
        body.place = objectTransform(object);
        body.color = object.color;
        body.material = object.material;
        body.row = int(row);
        body.name = object.name, body.key = object.key, body.materialId = object.materialId;
        copy.bodies << body;
    }
    return copy;
}

Eye Eye::of(const SceneObject &camera, const QVector<SceneObject> &shown) {
    return {camera.position, QQuaternion::fromEulerAngles(camera.rotation), camera.fieldOfView, camera.blur,
            camera.blur > 0 ? float(focusOf(shown, camera)) : 0};
}

} // namespace PathTrace
