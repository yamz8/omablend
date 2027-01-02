#include "describeparts.h"

#include <QJsonArray>
#include <algorithm>
#include <unordered_set>
#include <utility>

#include "curve.h"
#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "modifiers.h"
#include "particlescene.h"
#include "shownparticles.h"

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

QJsonObject blendReport(const Blend &blend) {
    QJsonObject report = blendToJson(blend);
    const QStringList hidden = hiddenParts(blend);
    QJsonArray parts;
    for (const QJsonValue &part : report.value("parts").toArray()) {
        QJsonObject one = part.toObject();
        if (hidden.contains(one.value("name").toString()))
            one.insert("hidden", true);
        parts << one;
    }
    report.insert("parts", parts);
    return report;
}

QJsonArray attributesReport(const PolyMesh &mesh) {
    QJsonArray list;
    for (const Attribute &attribute : mesh.attributes) {
        QJsonObject entry{{"name", attribute.name},
                          {"on", attributeOnName(attribute.on)},
                          {"type", attributeTypeName(attribute.type)},
                          {"count", attribute.values.size() / attribute.width()}};
        if (attribute.on == AttributeOn::Edge && attribute.type == AttributeType::Flag)
            entry.insert("marked", attribute.values.size() - attribute.values.count(0.0f));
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

QJsonArray materialsReport(const SceneObject &object, const QString &folder) {
    QJsonArray list;
    const QVector<MaterialPart> shown = shownParts(object);
    if (shown.isEmpty())
        return list;
    const WornMaterials worn = wornMaterials(object);
    QHash<int, int> faces;
    for (int part : worn.ofFaces)
        ++faces[part];
    if (worn.ofFaces.isEmpty())
        faces[worn.list.first().part] = int(evaluatedMesh(object).faces.size());
    // The object's own first, as a null name, and then each by its name.
    list << QJsonObject{{"name", QJsonValue::Null}, {"faces", faces.value(0)}};
    for (qsizetype i = 0; i < shown.size(); ++i) {
        const SurfaceMaterial &m = shown[i].material;
        QJsonObject entry = layersToJson(m.layers);
        entry.insert("name", shown[i].name);
        entry.insert("faces", faces.value(int(i) + 1));
        entry.insert("color", shown[i].color.name(shown[i].color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb));
        entry.insert("metallic", typed(m.metallic));
        entry.insert("roughness", typed(m.roughness));
        for (const auto &[field, value] : {std::pair{"emission", m.emission}, {"transmission", m.transmission}})
            if (value > 0)
                entry.insert(field, typed(value));
        if (m.transmission > 0)
            entry.insert("ior", typed(m.ior));
        if (m.texture.isSet())
            entry.insert("texture", textureReport(m.texture, folder));
        if (m.vary.isSet())
            entry.insert("vary", m.vary.json());
        if (const QString key = cameFrom(object, shown[i].name); !key.isEmpty()) {
            for (const ModifierPiece &piece : object.pieces)
                if (piece.key == key)
                    entry.insert("joinedFrom", piece.name);
        } else if (i >= object.parts.size()) {
            entry.insert("fromRecipe", true);
        }
        list << entry;
    }
    return list;
}

QJsonArray hairJson(const SceneObject &object) {
    QJsonArray list;
    for (qsizetype i = 0; i < object.hairs.size(); ++i) {
        QJsonObject entry = hairToJson(object.hairs[i]);
        entry.insert("grows", hairWords(object, int(i)));
        list << entry;
    }
    return list;
}

QJsonArray particlesJson(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, int row, const Timing &timing, int frame, ParticlesDrawn *drawn) {
    QJsonArray list;
    for (int i = 0; i < stored[row].particles.size(); ++i) {
        QJsonObject entry = particlesNamed(particlesToJson(stored[row].particles[i]), [&](const QString &key) {
            const int other = rowWith(stored, key);
            return other < 0 ? QString() : stored[other].name;
        });
        const Particles &set = stored[row].particles[i];
        QJsonObject now = reportToJson(particleReport(stored, row, i, timing, frame));
        // Where a picture shows fewer than there are, how many that is. So few
        // that all are drawn for sure needn't be asked about.
        const bool copies = set.look == Particles::Look::Copies || std::any_of(set.children.cbegin(), set.children.cend(), [](const Particles &child) { return child.look == Particles::Look::Copies; });
        if (now["alive"].toInteger() > (copies ? 0 : maxShownParticles)) {
            if (!std::exchange(drawn->known, true)) {
                particleClouds(stored, shown, timing, frame, &drawn->clouds);
                drawn->inRender = ShownParticles::mostDrawn(drawn->clouds, shown, false);
                drawn->inWindow = ShownParticles::mostDrawn(drawn->clouds, shown, true);
            }
            qsizetype all = 0, inRender = 0, inWindow = 0;
            for (size_t k = 0; k < drawn->clouds.size(); ++k)
                if (const ParticleCloud &cloud = drawn->clouds[k]; cloud.row == row && cloud.set == i) {
                    const auto many = qsizetype(cloud.grains().size());
                    all += many, inRender += std::min(many, drawn->inRender[k]), inWindow += std::min(many, drawn->inWindow[k]);
                }
            if (inRender < all)
                now.insert("drawnInRender", inRender);
            if (inWindow < all)
                now.insert("drawnInWindow", inWindow);
        }
        entry.insert("now", now);
        list << entry;
    }
    return list;
}

// Whether a recipe's shape goes by noise() or random(), and whether what an object
// is made of varies by them: they are not the same numbers in both.
static bool hasNoise(const Recipe &recipe) {
    for (const RecipeNode &node : recipe.nodes)
        for (const QVector<Formula> &formulas : node.numbers)
            for (const Formula &formula : formulas)
                for (const Formula::Step &step : formula.steps())
                    if (step.op == Formula::Call && (step.function == Formula::Random || step.function == Formula::Noise))
                        return true;
    return false;
}

static bool variesByNoise(const SceneObject &object) {
    const auto varies = [](const SurfaceMaterial &material) { return material.vary.isSet() && material.vary.made().random; };
    return varies(object.material) || std::any_of(object.parts.cbegin(), object.parts.cend(), [&](const MaterialPart &part) { return varies(part.material); });
}

QJsonArray modifiersJson(const QVector<SceneObject> &stored, const SceneObject &object) {
    QJsonArray list;
    const QVector<ModifierTrouble> troubles = cutBy(object).isEmpty() ? QVector<ModifierTrouble>() : modifierTroubles(object);
    const QStringList said = recipeTroubles(object), edges = edgeTroubles(object);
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
            entry.insert("wears", modifier.bringsLooks() ? "other" : "own");
            if (const QString trouble = troubleText(troubles.value(i), with < 0 ? QString() : stored[with].name); !trouble.isEmpty())
                entry.insert("trouble", trouble);
            break;
        }
        case Modifier::Skin: {
            entry.insert("method", skinMethodName(modifier.method));
            QJsonArray bones;
            for (const SkinBone &one : modifier.bones)
                if (const int bone = rowWith(stored, one.bone); bone >= 0)
                    bones << stored[bone].name;
            entry.insert("bones", bones);
            if (modifier.enabled && object.evaluated && object.evaluated->skin)
                entry.insert("looseVertices", object.evaluated->skin->loose);
            if (const QString trouble = troubleText(troubles.value(i), {}); !trouble.isEmpty())
                entry.insert("trouble", trouble);
            break;
        }
        case Modifier::Bevel:
            entry.insert("width", typed(modifier.width));
            entry.insert("segments", modifier.segments);
            if (modifier.marks.isEmpty())
                entry.insert("angle", typed(modifier.angle));
            else
                entry.insert("marks", modifier.marks);
            break;
        case Modifier::Solidify:
            entry.insert("thickness", typed(modifier.thickness));
            entry.insert("side", typed(modifier.side));
            entry.insert("rims", modifier.rims);
            entry.insert("even", modifier.even);
            break;
        case Modifier::Recipe: {
            entry.insert("recipe", modifier.recipe->name);
            // Every input, as what it isn't given is what it can be given.
            QJsonObject inputs;
            for (const RecipeInput &input : modifier.recipe->inputs) {
                if (input.kind == RecipeInput::Number) {
                    const double number = input.fitted(modifier.numbers.value(input.name, input.value));
                    const auto formula = modifier.formulas.constFind(input.name);
                    if (formula == modifier.formulas.cend())
                        inputs.insert(input.name, number);
                    else
                        inputs.insert(input.name, QJsonObject{{"formula", formula->text}, {"value", number}});
                } else {
                    const int with = rowWith(stored, modifier.objects.value(input.name));
                    inputs.insert(input.name, with < 0 ? QJsonValue() : QJsonValue(ref(stored, with)));
                }
            }
            entry.insert("inputs", inputs);
            entry.insert("shows", modifier.shows.isEmpty() ? modifier.recipe->result : modifier.shows);
            if (!said.value(i).isEmpty())
                entry.insert("trouble", said[i]);
            if (hasNoise(*modifier.recipe) && variesByNoise(object))
                entry.insert("note", "noise and random give other numbers here than in the material's vary");
            break;
        }
        }
        if (!edges[i].isEmpty())
            entry.insert("trouble", edges[i]);
        list << entry;
    }
    return list;
}

// An object's numbers, formulas and path (see rig.h), those it has.
void rigReport(const QVector<SceneObject> &stored, int row, const QStringList &troubles, QJsonObject *entry) {
    const Rig &rig = stored[row].rig;
    QJsonObject numbers, drives;
    for (auto it = rig.numbers.cbegin(); it != rig.numbers.cend(); ++it)
        if (it->read)
            numbers.insert(it.key(), QJsonObject{{"read", it->read->json([&](const QString &key) {
                                                      const int of = rowWith(stored, key);
                                                      return of < 0 ? QJsonValue() : QJsonValue(ref(stored, of));
                                                  })},
                                                 {"value", std::isfinite(it->value) ? QJsonValue(it->value) : QJsonValue()}});
        else
            numbers.insert(it.key(), it->text.isEmpty() ? QJsonValue(it->value) : QJsonValue(QJsonObject{{"formula", it->text}, {"value", it->value}}));
    for (const RigDrive &drive : rig.drives)
        drives.insert(rigTargetName(drive.target), drive.text);
    if (!numbers.isEmpty())
        entry->insert("numbers", numbers);
    // Every shape its mesh has, as one that doesn't show is easily forgotten.
    QJsonObject shapes;
    for (const ShapeKey &shape : stored[row].mesh.shapes) {
        const RigShape weight = rig.shapes.value(shape.name);
        QJsonObject one{{"weight", std::round(weight.value * 1e4) / 1e4}, {"moves", movedBy(shape)}};
        if (!weight.text.isEmpty())
            one.insert("formula", weight.text);
        if (const int bone = weight.bone.isEmpty() ? -1 : rowWith(stored, weight.bone); bone >= 0)
            one.insert("bone", ref(stored, bone));
        shapes.insert(shape.name, one);
    }
    if (!shapes.isEmpty())
        entry->insert("shapes", shapes);
    if (!drives.isEmpty())
        entry->insert("drives", drives);
    if (rig.follow.isSet()) {
        const int path = rowWith(stored, rig.follow.path), behind = rowWith(stored, rig.follow.behind);
        QJsonObject follow{{"path", path < 0 ? QJsonValue() : QJsonValue(ref(stored, path))}, {"along", rig.along}, {"face", rig.follow.face}};
        if (path >= 0 && stored[path].mesh.curve)
            follow.insert("length", std::round(RigPath(*stored[path].mesh.curve, stored[path].scale).length() * 1000) / 1000);
        if (behind >= 0) {
            follow.insert("behind", ref(stored, behind));
            follow.insert("gap", rig.follow.gap);
        }
        if (!rig.follow.offset.isNull())
            follow.insert("offset", typedVec(rig.follow.offset));
        if (!rig.follow.turn.isNull())
            follow.insert("turn", typedVec(rig.follow.turn));
        entry->insert("follow", follow);
    }
    if (rig.aim.isSet()) {
        const int target = rowWith(stored, rig.aim.target);
        QJsonObject aim{{"target", target < 0 ? QJsonValue() : QJsonValue(ref(stored, target))}, {"side", rigSideName(rig.aim.side)}, {"level", rig.aim.level},
                        {"share", rig.aim.share.text.isEmpty() ? QJsonValue(rig.aim.share.value) : QJsonValue(rig.aim.share.text)}, {"most", rig.aim.most}};
        if (!rig.aim.offset.isNull())
            aim.insert("offset", typedVec(rig.aim.offset));
        entry->insert("aim", aim);
    }
    if (rig.reach.isSet()) {
        const int target = rowWith(stored, rig.reach.target), pole = rowWith(stored, rig.reach.pole);
        QJsonObject reach{{"target", target < 0 ? QJsonValue() : QJsonValue(ref(stored, target))}, {"bones", rig.reach.bones},
                          {"stretch", rig.reach.stretch}, {"turn", rig.reach.turn}};
        if (pole >= 0)
            reach.insert("pole", ref(stored, pole));
        entry->insert("reach", reach);
    }
    if (!troubles.isEmpty())
        entry->insert("trouble", QJsonArray::fromStringList(troubles));
}

QJsonArray tracksJson(const QVector<Track> &tracks) {
    QJsonArray list;
    for (const Track &track : tracks) {
        // How it goes between the keys, each ease once; the last key's is about
        // nothing, unless there is no other.
        QJsonArray eases;
        for (qsizetype i = 0; i < std::max(qsizetype(1), track.keys.size() - 1); ++i)
            if (const QJsonValue ease = easeToJson(track.keys[i].ease); !eases.contains(ease))
                eases << ease;
        list << QJsonObject{{"channel", keyedName(track.of())},
                            {"keys", int(track.keys.size())},
                            {"first", track.keys.first().frame},
                            {"last", track.keys.last().frame},
                            {"eases", eases}};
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
