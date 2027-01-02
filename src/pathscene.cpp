#include "pathscene.h"

#include <algorithm>

#include "depthoffield.h"
#include "materialparts.h"
#include "modifiers.h"
#include "picking.h"
#include "textureexport.h"
#include "studiokey.h"

namespace PathTrace {

QVector<SceneCopy::Body> SceneCopy::bodiesOf(const SceneObject &object, int row) {
    QVector<Body> bodies;
    Body body;
    body.mesh = drawnMesh(object);
    if (body.mesh.isEmpty())
        return bodies;
    const Shading shading = drawnShading(object);
    body.place = objectTransform(object);
    body.row = row;
    body.name = object.name, body.key = object.key, body.materialId = object.materialId;
    const WornMaterials worn = wornMaterials(object);
    if (std::any_of(worn.list.cbegin(), worn.list.cend(), [](const WornMaterial &one) { return one.material.vary.isSet(); }))
        body.stance = VaryStance::of(object, body.mesh);
    body.partCount = worn.ofFaces.isEmpty() ? 0 : int(shownParts(object).size());
    for (const WornMaterial &one : worn.list) {
        body.color = one.color;
        body.material = one.material;
        body.shading = shading == Shading::Smooth && one.material.transmission > 0 ? Shading::Rounded : shading;
        body.part = worn.ofFaces.isEmpty() ? -1 : one.part;
        body.partName = one.name;
        body.mapping.reset();
        if (one.material.texture.isSet())
            body.mapping = textureMapping(object.kind, object.scale, one.material.texture);
        body.materialId = one.part == 0 || object.materialId.isEmpty() ? object.materialId : object.materialId + '/' + one.name;
        bodies << body;
    }
    return bodies;
}

SceneCopy SceneCopy::of(const QVector<SceneObject> &shown, const Environment &environment) {
    SceneCopy copy;
    copy.environment = environment;
    copy.studioKey = studioKeyOn(shown, environment);
    for (qsizetype row = 0; row < shown.size(); ++row) {
        const SceneObject &object = shown[row];
        if (!object.visible)
            continue;
        if (object.isLight()) {
            copy.lamps << Lamp{object.kind, object.color, object.position, object.rotation, object.strength, object.spotAngle, object.castsShadow, object.panel, int(row), {}};
            continue;
        }
        if (!object.hasMesh())
            continue;
        const QVector<Body> bodies = bodiesOf(object, int(row));
        if (bodies.isEmpty())
            continue;
        copy.bodies << bodies;
        for (qsizetype i = 0; i < object.hairs.size(); ++i) {
            const Hair &hair = object.hairs[i];
            Body grown;
            grown.strands = hairStrands(object, int(i));
            if (!grown.strands)
                continue;
            grown.place = hairPlace(object);
            const QVector3D rest = object.hairScale.isNull() ? object.scale : object.hairScale;
            const auto undone = [](float scale) { return scale == 0 ? 0 : 1 / scale; };
            grown.unscaled = {undone(rest.x()), undone(rest.y()), undone(rest.z())};
            grown.color = hair.color, grown.hairColors = hair.colors();
            grown.material.roughness = hair.roughness;
            grown.row = int(row);
            grown.hair = int(i);
            grown.name = object.name, grown.key = object.key, grown.partName = hair.name;
            if (!object.key.isEmpty())
                grown.materialId = object.key + "/hair/" + hair.name;
            copy.bodies << grown;
        }
    }
    return copy;
}

bool SceneCopy::looksLike(const SceneCopy &other) const {
    return environment == other.environment && studioKey == other.studioKey
        && std::equal(lamps.cbegin(), lamps.cend(), other.lamps.cbegin(), other.lamps.cend(), [](const Lamp &a, const Lamp &b) {
               return a.kind == b.kind && a.color == b.color && a.position == b.position && a.rotation == b.rotation && a.strength == b.strength
                   && a.spotAngle == b.spotAngle && a.castsShadow == b.castsShadow && a.panel == b.panel && a.during == b.during;
           })
        && std::equal(bodies.cbegin(), bodies.cend(), other.bodies.cbegin(), other.bodies.cend(), [](const Body &a, const Body &b) {
               return a.place == b.place && a.color == b.color && a.shading == b.shading && a.material == b.material && a.stance == b.stance
                   && a.mapping == b.mapping && a.part == b.part && a.partCount == b.partCount && a.during == b.during && a.mesh == b.mesh
                   && a.strands == b.strands && a.hairColors == b.hairColors && a.bends == b.bends && a.sways == b.sways
                   && a.isSpent() == b.isSpent() && (!a.isSpent() || a.bend == b.bend) // Only its number tells what that is.
                   && (a.grains == b.grains || (a.grains && b.grains && *a.grains == *b.grains));
           });
}

Eye Eye::of(const SceneObject &camera, const QVector<SceneObject> &shown) {
    return {camera.position, QQuaternion::fromEulerAngles(camera.rotation), camera.fieldOfView, camera.parallelHeight, camera.blur,
            camera.blur > 0 ? float(focusOf(shown, camera)) : 0, {0, 0, 1, 1}, {}};
}

} // namespace PathTrace
