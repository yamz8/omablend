#include "pathscene.h"

#include <algorithm>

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

bool SceneCopy::looksLike(const SceneCopy &other) const {
    const auto sameMapping = [](const std::optional<TextureMapping> &a, const std::optional<TextureMapping> &b) {
        return a && b ? a->kind == b->kind && a->scale == b->scale && a->size == b->size && a->rotation == b->rotation && a->upright == b->upright
                      : !a && !b;
    };
    return environment == other.environment
        && std::equal(lamps.cbegin(), lamps.cend(), other.lamps.cbegin(), other.lamps.cend(), [](const Lamp &a, const Lamp &b) {
               return a.kind == b.kind && a.color == b.color && a.position == b.position && a.rotation == b.rotation && a.strength == b.strength
                   && a.spotAngle == b.spotAngle && a.castsShadow == b.castsShadow;
           })
        && std::equal(bodies.cbegin(), bodies.cend(), other.bodies.cbegin(), other.bodies.cend(), [&](const Body &a, const Body &b) {
               return a.place == b.place && a.color == b.color && a.shading == b.shading && a.material == b.material
                   && sameMapping(a.mapping, b.mapping) && a.mesh == b.mesh;
           });
}

Eye Eye::of(const SceneObject &camera, const QVector<SceneObject> &shown) {
    return {camera.position, QQuaternion::fromEulerAngles(camera.rotation), camera.fieldOfView, camera.blur,
            camera.blur > 0 ? float(focusOf(shown, camera)) : 0, {0, 0, 1, 1}};
}

} // namespace PathTrace
