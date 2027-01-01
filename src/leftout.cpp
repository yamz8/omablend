#include "leftout.h"

#include <QHash>

#include <algorithm>

#include "attributes.h"
#include "cuts.h"
#include "materialparts.h"
#include "sceneroom.h"
#include "skin.h"
#include "smoothing.h"
#include "shownscene.h"
#include "texcoords.h"

QString namedShort(const QStringList &names) {
    constexpr int most = 3;
    QStringList said;
    for (const QString &name : names.mid(0, names.size() > most + 1 ? most : most + 1))
        said << u'"' + name + u'"';
    if (said.isEmpty())
        return {};
    const QString last = names.size() > said.size() ? QStringLiteral("%1 more").arg(names.size() - said.size()) : said.takeLast();
    return said.isEmpty() ? last : said.join(", ") + " and " + last;
}

// Those whose recipe comes to nothing with its numbers as they are at rest, as
// a title does of which no letter has come.
QStringList emptyAtRest(const QVector<SceneObject> &objects) {
    QStringList empty;
    for (const SceneObject &object : objects)
        if (object.isExported() && !object.mesh.isEmpty() && !object.modifiers.isEmpty() && evaluatedMesh(object).isEmpty())
            empty << object.name;
    return empty;
}

QVector<int> rowsCutWhileMoving(const QVector<SceneObject> &objects) {
    QVector<int> cut;
    const QVector<bool> animated = animatedRows(objects), reading = readingRows(objects);
    const bool any = animated.contains(true);
    QHash<QString, int> rows;
    for (int row = 0; row < objects.size(); ++row)
        rows.insert(objects[row].key, row);
    for (int row = 0; row < objects.size(); ++row) {
        if (!objects[row].isExported())
            continue;
        // Nor does a recipe whose numbers go by the frame or by a path.
        const bool remade = std::any_of(objects[row].modifiers.cbegin(), objects[row].modifiers.cend(), [&](const Modifier &one) {
            return std::any_of(one.formulas.cbegin(), one.formulas.cend(), [&](const RigNumber &number) {
                return number.formula.uses("frame") || ((animated[row] || (any && reading[row])) && !number.formula.isConstant());
            });
        });
        if (remade) {
            cut << row;
            continue;
        }
        // The bones a skin follows are no cut.
        if (objects[row].hasSkin())
            continue;
        for (const QString &tool : cutBy(objects[row]))
            if (animated[row] || animated[rows.value(tool, row)]) {
                cut << row;
                break;
            }
    }
    return cut;
}

QStringList cutWhileMoving(const QVector<SceneObject> &objects) {
    QStringList names;
    for (int row : rowsCutWhileMoving(objects))
        names << objects[row].name;
    return names;
}

bool changesOverTime(const SceneObject &object, Channel channel, bool animated) {
    return trackFor(object.tracks, channel) || std::any_of(object.rig.drives.cbegin(), object.rig.drives.cend(), [&](const RigDrive &drive) {
               return drive.target.channel == channel && (drive.formula.uses("frame") || (animated && !drive.formula.isConstant()));
           });
}

namespace {
QStringList shapesLeftOut(const QVector<SceneObject> &objects, const QString &format, bool materials) {
    QStringList staged, bones, hidden, moving, hairy, giving, inner, sheens, untinted, shaded, varied, attributes;
    const QVector<bool> animated = animatedRows(objects), bent = bentRows(objects, animated);
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        if (!object.wanted || object.tool)
            continue;
        if (onlyEmits(object)) {
            giving << object.name;
            continue;
        }
        if (object.isLight() || object.isCamera()) {
            staged << object.name;
            continue;
        }
        if (object.isBone()) {
            bones << object.name;
            continue;
        }
        if (animated[row] || bent[row])
            moving << object.name;
        if (!object.particles.isEmpty())
            giving << object.name;
        if (!object.hairs.isEmpty())
            hairy << object.name;
        // At rest is what the file has, whatever keys say of when it is seen.
        if (!object.inWindow())
            hidden << object.name;
        const QVector<WornMaterial> worn = wornMaterials(object).list;
        if (std::any_of(worn.cbegin(), worn.cend(), [](const WornMaterial &one) { return one.material.vary.isSet(); }))
            varied << object.name;
        if (!materials)
            continue;
        if (std::any_of(worn.cbegin(), worn.cend(), [](const WornMaterial &one) { return one.material.layers.subsurface > 0; }))
            inner << object.name;
        if (std::any_of(worn.cbegin(), worn.cend(), [](const WornMaterial &one) {
                const MaterialLayers &layers = one.material.layers;
                return layers.sheen > 0 && (layers.sheenColor != QColor(255, 255, 255) || layers.sheenRoughness != MaterialLayers::defaultSheenRoughness);
            }))
            sheens << object.name;
        if (std::any_of(worn.cbegin(), worn.cend(), [](const WornMaterial &one) {
                return !one.material.texture.image.isEmpty() && (one.color.rgb() & 0xffffff) != 0xffffff;
            }))
            untinted << object.name;
        if (std::any_of(worn.cbegin(), worn.cend(), [](const WornMaterial &one) { return !one.material.texture.occlusion.isEmpty(); }))
            shaded << object.name;
        const bool parted = !shownParts(object).isEmpty();
        for (const Attribute &attribute : object.mesh.attributes)
            if (attribute.name != uvName && !saidByNormals(object.mesh, attribute, object.material.shading) && !(parted && attribute.name == materialAttribute)
                && !(object.hasSkin() && attribute.name.startsWith(weightPrefix)) && !attributes.contains(attribute.name))
                attributes << attribute.name;
    }
    QStringList said;
    const auto say = [&](const QStringList &names, const QString &sentence) {
        if (!names.isEmpty())
            said << sentence.arg(format, namedShort(names));
    };
    say(staged, QStringLiteral("%1 has no lights or cameras, so these are left out: %2."));
    say(bones, QStringLiteral("%1 has no bones, so these are left out: %2."));
    say(moving, QStringLiteral("%1 can't move; these are as they are at rest: %2."));
    say(hairy, QStringLiteral("%1 has no hair, so what grows on these is left out (USD takes it along): %2."));
    say(giving, QStringLiteral("%1 has no particles, so what these give off is left out: %2."));
    say(hidden, QStringLiteral("Hidden objects are in the %1, where nothing hides them: %2."));
    say(inner, QStringLiteral("%1's materials have no subsurface, which is left out: %2."));
    say(sheens, QStringLiteral("%1 says how much sheen there is but not its colour or roughness, which are left out: %2."));
    say(untinted, QStringLiteral("An image is multiplied by the colour in %1 as here, but some programs, Blender among them, show it untinted: %2."));
    say(shaded, QStringLiteral("%1 has no pictures of occlusion, so they are left out: %2."));
    say(varied, materials ? QStringLiteral("What varies by formulas on these is left out of the %1, which has the plain material (omablend bake puts it in pictures): %2.")
                          : QStringLiteral("%1 has no materials, so what varies by formulas on these is left out, bumps too: %2."));
    say(attributes, QStringLiteral("%1 has no attributes other than uv; these are left out: %2."));
    return leftOutForRoom(objects) + said;
}
} // namespace

QStringList objLeftOut(const QVector<SceneObject> &objects) { return shapesLeftOut(objects, QStringLiteral("OBJ"), true); }

QStringList stlLeftOut(const QVector<SceneObject> &objects) { return shapesLeftOut(objects, QStringLiteral("STL"), false); }
