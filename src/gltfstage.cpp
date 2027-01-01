#include "gltfstage.h"

#include <QJsonArray>
#include <QtMath>
#include <algorithm>
#include <charconv>
#include <cmath>

#include "attributes.h"
#include "text.h"
#include "smoothing.h"
#include "depthoffield.h"
#include "leftout.h"
#include "lightlevel.h"
#include "shownscene.h"

namespace {
double linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

// A float as the shortest decimal that reads back as it.
double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}

QJsonObject own(const QJsonObject &entry) { return entry.value("extras").toObject().value("omablend").toObject(); }

// A number of ours in its range, or false for anything else.
bool take(const QJsonObject &from, const char *name, double low, double high, float *value) {
    const QJsonValue found = from.value(name);
    if (!found.isDouble() || !(found.toDouble() >= low && found.toDouble() <= high))
        return false;
    *value = float(found.toDouble());
    return true;
}

} // namespace

QJsonObject gltfLight(const SceneObject &light, bool switches) {
    const bool hidden = !light.inWindow() && !switches;
    const QColor color = light.color.toRgb();
    const bool sun = light.kind == u"sun";
    const double lit = hidden ? 0 : light.strength;
    QJsonObject kept{{"strength", shortest(light.strength)}, {"shadows", light.castsShadow}};
    if (hidden)
        kept.insert("hidden", true);
    const double intensity = sun ? M_PI * lit : M_PI * lit * LightLevel::fadeDistance2 / 2;
    QJsonObject entry{{"name", light.name},
                      {"type", sun ? QStringLiteral("directional") : light.kind},
                      {"color", QJsonArray{linear(color.redF()), linear(color.greenF()), linear(color.blueF())}},
                      {"intensity", intensity},
                      {"extras", QJsonObject{{"omablend", kept}}}};
    if (light.kind == u"spot") {
        const double outer = std::min(qDegreesToRadians(double(light.spotAngle)) / 2, M_PI / 2);
        entry.insert("spot", QJsonObject{{"innerConeAngle", outer * 0.75}, {"outerConeAngle", outer}});
    }
    return entry;
}

QJsonObject gltfCamera(const SceneObject &camera, float aspect) {
    QJsonObject kept{{"active", camera.activeCamera}};
    if (camera.focus > 0)
        kept.insert("focus", shortest(camera.focus));
    if (camera.blur > 0)
        kept.insert("blur", shortest(camera.blur));
    if (camera.parallelHeight > 0) {
        if (camera.fieldOfView != SceneObject().fieldOfView)
            kept.insert("fov", shortest(camera.fieldOfView));
        // Half of what it shows, across and up.
        const double half = shortest(camera.parallelHeight) / 2;
        return {{"name", camera.name},
                {"type", "orthographic"},
                {"orthographic", QJsonObject{{"xmag", half * shortest(aspect)}, {"ymag", half}, {"znear", 0.05}, {"zfar", 10000}}},
                {"extras", QJsonObject{{"omablend", kept}}}};
    }
    return {{"name", camera.name},
            {"type", "perspective"},
            {"perspective", QJsonObject{{"yfov", qDegreesToRadians(double(camera.fieldOfView))},
                                        {"aspectRatio", shortest(aspect)},
                                        {"znear", 0.05},
                                        {"zfar", 10000}}},
            {"extras", QJsonObject{{"omablend", kept}}}};
}

bool takeOwnLight(const QJsonObject &entry, SceneObject *light) {
    const QJsonObject kept = own(entry);
    if (!take(kept, "strength", 0, maxStrength, &light->strength))
        return false;
    light->castsShadow = kept.value("shadows").toBool(true);
    light->visible = !kept.value("hidden").toBool(false);
    return true;
}

bool takeOwnCamera(const QJsonObject &entry, SceneObject *camera) {
    const QJsonObject kept = own(entry);
    if (kept.isEmpty())
        return false;
    take(kept, "fov", minFieldOfView, maxFieldOfView, &camera->fieldOfView);
    take(kept, "focus", minFocus, maxFocus, &camera->focus);
    take(kept, "blur", 0, maxBlur, &camera->blur);
    camera->activeCamera = kept.value("active").toBool(false);
    return true;
}

QStringList gltfLeftOut(const QVector<SceneObject> &objects) {
    QStringList lamps, panels, dark, unshadowed, hidden, still, blurred, hairy, giving, inner, attributes, switched, thinned, unshaped, varied;
    const QVector<bool> animated = animatedRows(objects);
    const bool moving = isAnimated(objects);
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        if (!object.wanted || object.tool)
            continue;
        if (onlyEmits(object)) {
            giving << object.name;
            continue;
        }
        const auto changes = [&](Channel channel) { return changesOverTime(object, channel, animated[row]); };
        const bool hiddenForGood = !object.inWindow() && !changes(Channel::Visible) && !(moving && object.rig.drivesChannel(Channel::Visible));
        if (object.kind == u"area") {
            panels << object.name;
            continue;
        }
        if (object.isBone())
            continue;
        for (const Modifier &modifier : object.modifiers)
            if (modifier.enabled && modifier.type == Modifier::Skin && modifier.method == SkinMethod::DualQuaternion)
                thinned << object.name;
        if (object.isLight()) {
            if (object.kind != u"sun")
                lamps << object.name;
            if (hiddenForGood)
                dark << object.name;
            if (!object.castsShadow)
                unshadowed << object.name;
        } else if (object.isCamera()) {
            if (object.blur > 0 || changes(Channel::Blur))
                blurred << object.name;
        } else {
            if (hiddenForGood)
                hidden << object.name;
            if (!object.particles.isEmpty())
                giving << object.name;
            if (!object.hairs.isEmpty())
                hairy << object.name;
            PolyMesh plain;
            QVector<ShapeKey> shapes;
            QString why;
            if (!object.mesh.shapes.isEmpty() && !shapesThrough(object, object.modifiers.size(), &plain, &shapes, &why))
                unshaped << object.name;
            const QVector<WornMaterial> worn = wornMaterials(object).list;
            if (std::any_of(worn.cbegin(), worn.cend(), [](const WornMaterial &one) { return one.material.vary.isSet(); }))
                varied << object.name;
            if (std::any_of(worn.cbegin(), worn.cend(), [](const WornMaterial &one) { return one.material.layers.subsurface > 0; }))
                inner << object.name;
            // Which face wears which material is in the file, as pieces.
            const bool parted = !shownParts(object).isEmpty();
            for (const Attribute &attribute : object.mesh.attributes)
                if (attribute.name != u"uv" && !(object.mesh.text && textMarks().contains(attribute.name)) && !saidByNormals(object.mesh, attribute, object.material.shading) && !(object.hasSkin() && attribute.name.startsWith(weightPrefix)) && !(parted && attribute.name == materialAttribute) && !attributes.contains(attribute.name))
                    attributes << attribute.name;
        }
        QStringList keyed;
        if (object.isLight() && changes(Channel::Visible))
            switched << object.name;
        // Place, turn and size are baked, and with them how far along a path
        // a thing is and the numbers its formulas have.
        for (const Channel channel : {Channel::Color, Channel::Metallic, Channel::Roughness, Channel::Emission, Channel::Strength,
                                      Channel::FieldOfView, Channel::Height, Channel::Focus, Channel::Blur})
            if (changes(channel))
                keyed << channelName(channel);
        if (!keyed.isEmpty())
            still << QStringLiteral("%1 (%2)").arg(object.name, keyed.join(", "));
    }
    QStringList said;
    const auto say = [&](const QStringList &names, const QString &sentence) {
        if (!names.isEmpty())
            said << sentence.arg(namedShort(names));
    };
    say(panels, QStringLiteral("glTF has no area lights, so these are left out: %1. USD has them."));
    say(thinned, QStringLiteral("glTF bends every skin the linear way; those set to keep their volume are thinner at a twisted joint there: %1."));
    say(still, QStringLiteral("glTF animates only place, turn, size and shapes; what else changes is left out, and these stay as they are at rest: %1."));
    say(switched, QStringLiteral("glTF can't switch a light on and off; these are always on: %1."));
    if (const qsizetype cuts = cameraCuts(objects).size(); cuts > 0)
        said << QStringLiteral("glTF has no cuts between cameras: %1 left out. The cameras are all there.")
                    .arg(cuts == 1 ? QStringLiteral("1 cut is") : QStringLiteral("%1 cuts are").arg(cuts));
    say(cutWhileMoving(objects), QStringLiteral("What cuts and recipes make of these changes over time, and is as it is at rest: %1."));
    say(emptyAtRest(objects), QStringLiteral("Nothing is to be seen of these at rest, so there is nothing of them in the file; give their numbers a rest where they are whole: %1."));
    say(lamps, QStringLiteral("Lamps fade faster in glTF than here, by the square of the distance; they are as bright as here 3.2 units away, "
                              "brighter nearer and down to half as bright farther off: %1."));
    say(dark, QStringLiteral("Hidden lights are in the file with no light: %1."));
    say(unshadowed, QStringLiteral("glTF can't say that a light casts no shadow: %1."));
    say(blurred, QStringLiteral("glTF's cameras have no depth of field; focus and blur are kept for Omablend alone: %1."));
    say(hidden, QStringLiteral("Hidden objects are in the file, where nothing hides them: %1."));
    say(giving, QStringLiteral("glTF has no particles, so what these give off is left out: %1."));
    say(hairy, QStringLiteral("glTF has no hair, so what grows on these is left out (USD takes it along): %1."));
    say(varied, QStringLiteral("What varies by formulas on these is left out, and they have the plain material (omablend bake puts it in pictures): %1."));
    say(inner, QStringLiteral("glTF has no subsurface yet; it is kept for Omablend alone: %1."));
    say(unshaped, QStringLiteral("Shapes are left out where the modifiers make other points with one than without, as a cut does: %1."));
    say(attributes, QStringLiteral("Attributes other than uv are left out: %1."));
    return said;
}

QStringList gltfRehung(const QVector<SceneObject> &objects, const QVector<int> &rows, const QVector<int> &nodeIndex) {
    const QVector<int> parents = parentRows(objects);
    QStringList resized, missing;
    for (int row : rows)
        (nodeIndex[parents[row]] < 0 ? missing : resized) << objects[row].name;
    QStringList said;
    if (!resized.isEmpty())
        said << QStringLiteral("glTF gives a parent's size to its children, so what has a parent whose size is animated, or that is hidden for a "
                               "while, hangs from the next one above, or from nothing; it moves as it does here all the same: %1.")
                    .arg(namedShort(resized));
    if (!missing.isEmpty())
        said << QStringLiteral("These have a parent that isn't in the file, and hang from the next one above, or from nothing: %1.")
                    .arg(namedShort(missing));
    return said;
}
