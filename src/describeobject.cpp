#include "describeparts.h"

#include <QJsonArray>
#include <algorithm>
#include <unordered_set>

#include "curve.h"
#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "modifiers.h"

// What an object carries: its attributes, modifiers and keys.

using namespace describing;

namespace describing {

// What a mesh's attributes are, and between what values: the values
// themselves are in the file.
QJsonObject curveReport(const Curve &curve) {
    constexpr int mostPoints = 64;
    QJsonObject report{{"pointCount", int(curve.points.size())}, {"length", clean(curveLength(curve))}, {"closed", curve.closed}};
    if (curve.profile.isEmpty())
        report.insert("radius", clean(curve.radius));
    else
        report.insert("profileCorners", int(curve.profile.size()));
    if (curve.points.size() <= mostPoints)
        report.insert("points", curveToJson(curve).value("points"));
    return report;
}

QJsonArray attributesReport(const PolyMesh &mesh) {
    QJsonArray list;
    for (const Attribute &attribute : mesh.attributes) {
        QJsonObject entry{{"name", attribute.name},
                          {"on", attributeOnName(attribute.on)},
                          {"type", attributeTypeName(attribute.type)},
                          {"count", attribute.values.size() / attribute.width()}};
        QJsonArray low, high;
        for (int i = 0; i < attribute.width() && !attribute.values.isEmpty(); ++i) {
            float least = attribute.values[i], most = least;
            for (qsizetype at = i; at < attribute.values.size(); at += attribute.width()) {
                least = std::min(least, attribute.values[at]);
                most = std::max(most, attribute.values[at]);
            }
            low << clean(least);
            high << clean(most);
        }
        entry.insert("min", attribute.width() == 1 && !low.isEmpty() ? low[0] : QJsonValue(low));
        entry.insert("max", attribute.width() == 1 && !high.isEmpty() ? high[0] : QJsonValue(high));
        list << entry;
    }
    return list;
}

QJsonArray modifiersJson(const QVector<SceneObject> &stored, const SceneObject &object) {
    QJsonArray list;
    const QVector<ModifierTrouble> troubles = cutBy(object).isEmpty() ? QVector<ModifierTrouble>() : modifierTroubles(object);
    const QStringList said = recipeTroubles(object);
    for (qsizetype i = 0; i < object.modifiers.size(); ++i) {
        const Modifier &modifier = object.modifiers[i];
        QJsonObject entry{{"type", modifierTypeName(modifier.type)}, {"enabled", modifier.enabled}};
        switch (modifier.type) {
        case Modifier::Mirror:
            entry.insert("axes", QJsonArray{modifier.axes[0], modifier.axes[1], modifier.axes[2]});
            break;
        case Modifier::Array:
            entry.insert("count", modifier.count);
            entry.insert("offset", typedVec(modifier.offset));
            break;
        case Modifier::Subdivision:
            entry.insert("levels", modifier.levels);
            break;
        case Modifier::Boolean: {
            entry.insert("how", booleanName(modifier.how));
            const int with = rowWith(stored, modifier.with);
            entry.insert("with", with < 0 ? QJsonValue() : QJsonValue(ref(stored, with)));
            entry.insert("keep", modifier.keep);
            if (const QString trouble = troubleText(troubles.value(i), with < 0 ? QString() : stored[with].name); !trouble.isEmpty())
                entry.insert("trouble", trouble);
            break;
        }
        case Modifier::Recipe: {
            entry.insert("recipe", modifier.recipe->name);
            // Every input, as what it isn't given is what it can be given.
            QJsonObject inputs;
            for (const RecipeInput &input : modifier.recipe->inputs) {
                if (input.kind == RecipeInput::Number) {
                    inputs.insert(input.name, input.fitted(modifier.numbers.value(input.name, input.value)));
                } else {
                    const int with = rowWith(stored, modifier.objects.value(input.name));
                    inputs.insert(input.name, with < 0 ? QJsonValue() : QJsonValue(ref(stored, with)));
                }
            }
            entry.insert("inputs", inputs);
            entry.insert("shows", modifier.shows.isEmpty() ? modifier.recipe->result : modifier.shows);
            if (!said.value(i).isEmpty())
                entry.insert("trouble", said[i]);
            break;
        }
        }
        list << entry;
    }
    return list;
}

QJsonArray tracksJson(const QVector<Track> &tracks) {
    QJsonArray list;
    for (const Track &track : tracks) {
        // How it goes between the keys, each ease once; the last key's is about
        // nothing, unless there is no other.
        QStringList eases;
        for (qsizetype i = 0; i < std::max(qsizetype(1), track.keys.size() - 1); ++i)
            if (const QString ease = easeName(track.keys[i].ease); !eases.contains(ease))
                eases << ease;
        list << QJsonObject{{"channel", channelName(track.channel)},
                            {"keys", int(track.keys.size())},
                            {"first", track.keys.first().frame},
                            {"last", track.keys.last().frame},
                            {"eases", QJsonArray::fromStringList(eases)}};
    }
    return list;
}

// Whether the object has the one in the row cut out of it, as shown.
bool hasCutOut(const QVector<SceneObject> &stored, const SceneObject &object, int with) {
    for (qsizetype i = 0; i < object.modifiers.size(); ++i)
        if (const Modifier &modifier = object.modifiers[i]; modifier.type == Modifier::Boolean && modifier.enabled
            && modifier.how == BooleanKind::Difference && modifier.with == stored[with].key)
            return modifierTroubles(object).value(i) == ModifierTrouble::None;
    return false;
}

bool madeWith(const SceneObject &a, const SceneObject &b) {
    const auto uses = [](const SceneObject &object, const SceneObject &other) {
        return std::any_of(object.modifiers.cbegin(), object.modifiers.cend(),
                           [&](const Modifier &modifier) { return modifier.enabled && modifier.uses().contains(other.key); });
    };
    return uses(a, b) || uses(b, a);
}

} // namespace describing
