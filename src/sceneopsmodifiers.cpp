#include "sceneopsparts.h"

#include "blendops.h"

#include <QFileInfo>
#include <QHash>
#include <QJsonObject>

#include "agentcommands.h"
#include "builtinrecipes.h"
#include "recipe.h"
#include "backend.h"
#include "cuts.h"
#include "environment.h"
#include "sceneindex.h"
#include "sceneops.h"
#include "texture.h"

// The operations on modifiers.

using namespace sceneops;

namespace sceneops {

// Whether an object can be cut by, or joined with, the other as it stands.
bool canCutBy(const Run &run, int id, int with, QString *error) {
    const SceneObject &object = run.object(id), &other = run.object(with);
    if (id == with)
        *error = QString("with: %1 is the object itself").arg(nameOf(other));
    else if (!other.hasMesh())
        *error = QString("with: %1 is %2, which has no shape to cut by").arg(nameOf(other), kindOf(other));
    else if (!run.backend.canCut(id, with))
        *error = QString("with: %1 is itself shaped by %2, so it can't shape it in turn").arg(nameOf(other), nameOf(object));
    else
        return true;
    return false;
}

// What each boolean among these objects' modifiers that does nothing has
// wrong with it, for the result: later operations may yet put it right. And
// what of a text or a blend isn't drawn as it was asked for.
void reportTroubles(const Run &run, const QVector<int> &ids, Outcome *outcome) {
    QVector<int> rows;
    for (int id : ids)
        rows << run.rowOf(id);
    const QHash<int, QStringList> rigs = rigTroubles(run.stored(), rows);
    QJsonArray list;
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (object.mesh.text && !object.unmade)
            if (const QString wrong = textWarning(*object.mesh.text); !wrong.isEmpty())
                list << nameOf(object) + "'s text: " + wrong;
        if (object.mesh.blend)
            if (const QString wrong = blendTrouble(*object.mesh.blend); !wrong.isEmpty())
                list << nameOf(object) + "'s blend: " + wrong;
        const QStringList said = recipeTroubles(object);
        for (qsizetype i = 0; i < said.size(); ++i)
            if (!said[i].isEmpty())
                list << QString("%1's modifier %2 does nothing: the recipe \"%3\" can't be made: %4")
                            .arg(nameOf(object)).arg(i).arg(object.modifiers[i].recipe->name, said[i]);
        const QStringList edges = edgeTroubles(object);
        for (qsizetype i = 0; i < edges.size(); ++i)
            if (!edges[i].isEmpty())
                list << QString("%1's modifier %2, a %3%4: %5")
                            .arg(nameOf(object)).arg(i).arg(modifierTypeName(object.modifiers[i].type),
                                 didNothing(modifierTroubles(object).value(i)) ? ", does nothing" : "", edges[i]);
        for (const QString &wrong : rigs.value(run.rowOf(id)))
            list << nameOf(object) + "'s " + wrong;
        if (cutBy(object).isEmpty())
            continue;
        for (const ModifierTrouble trouble : modifierTroubles(object))
            if (trouble == ModifierTrouble::Unheld)
                list << nameOf(object) + "'s skin does nothing: " + troubleText(trouble, {});
        const QVector<ModifierTrouble> troubles = modifierTroubles(object);
        for (qsizetype i = 0; i < troubles.size(); ++i) {
            const Modifier &modifier = object.modifiers[i];
            if (modifier.type != Modifier::Boolean || troubles[i] == ModifierTrouble::None)
                continue;
            const int with = run.backend.withKey(modifier.with);
            list << QString("%1's modifier %2 does nothing: %3")
                        .arg(nameOf(object)).arg(i).arg(troubleText(troubles[i], with < 0 ? QString() : run.object(with).name));
        }
    }
    if (!list.isEmpty())
        outcome->extra.insert("trouble", list);
}

void reportMissingImages(const Run &run, const QVector<int> &ids, Outcome *outcome) {
    QVector<SceneObject> objects;
    for (int id : ids)
        objects << run.object(id);
    const QStringList missing = missingImages(objects, QFileInfo(run.backend.filePath()).absolutePath());
    if (missing.isEmpty())
        return;
    QJsonArray list = outcome->extra.value("trouble").toArray();
    for (const QString &one : missing)
        list << one;
    outcome->extra.insert("trouble", list);
}

void reportLostAims(const Run &run, Outcome *outcome) {
    QVector<int> aiming;
    for (const SceneObject &object : run.stored())
        if (object.rig.aim.isSet())
            aiming << object.id;
    if (!aiming.isEmpty())
        reportTroubles(run, aiming, outcome);
}

} // namespace sceneops

namespace {

// The recipe a field names or holds.
std::shared_ptr<const Recipe> recipeFrom(const Run &run, const QJsonValue &value, QString *error) {
    if (value.isObject()) {
        const auto recipe = Recipe::read(value, error);
        // Two that differ can't have one name in a scene: changing "the
        // stairs" would mean either.
        if (const auto known = recipe ? run.backend.recipeNamed(recipe->name) : nullptr; known && *known != *recipe) {
            *error = QString("recipe: the scene has another called \"%1\": give this one another name, or change that one with the recipe operation")
                         .arg(recipe->name);
            return nullptr;
        }
        return recipe;
    }
    const QString name = value.toString();
    if (const auto recipe = name.startsWith("builtin:") ? builtinrecipes::named(name) : run.backend.recipeNamed(name))
        return recipe;
    *error = QString("recipe: there is no recipe \"%1\"; there are builtin:%2, and those the scene's objects wear, by name")
                 .arg(name, builtinrecipes::names().join(", builtin:"));
    return nullptr;
}

// A recipe's own numbers and objects, those named; null puts one back.
bool setInputs(Run &run, int id, int index, const QJsonObject &inputs, QString *error) {
    const std::shared_ptr<const Recipe> recipe = run.object(id).modifiers[index].recipe;
    for (auto it = inputs.begin(); it != inputs.end(); ++it) {
        const RecipeInput *input = recipe->input(it.key());
        if (!input) {
            QStringList names;
            for (const RecipeInput &one : recipe->inputs)
                names << one.name;
            *error = QString("inputs: the recipe \"%1\" has no input \"%2\"; it has %3")
                         .arg(recipe->name, it.key(), names.isEmpty() ? QString("none") : names.join(", "));
            return false;
        }
        if (input->kind == RecipeInput::Object) {
            int with = -1;
            if (!it.value().isNull()) {
                with = run.resolve(it.value(), "inputs." + it.key(), error);
                if (with < 0 || !canCutBy(run, id, with, error))
                    return false;
            }
            run.backend.setRecipeObject(id, index, it.key(), with);
            continue;
        }
        if (it.value().isString()) {
            // Named here, as an object given where a number goes reads as a formula.
            QString why;
            if (!formulaFits(run, id, it.value().toString(), &why)) {
                *error = QString("inputs: %1 is a number or a formula: %2").arg(it.key(), why);
                return false;
            }
            run.backend.setRecipeFormula(id, index, it.key(), it.value().toString());
            continue;
        }
        const double number = it.value().toDouble(input->value);
        if (input->fitted(number) != number) {
            *error = QString("inputs: %1 is %2 from %3 to %4, not %5")
                         .arg(it.key(), input->whole ? QString("a whole number") : QString("a number"))
                         .arg(input->least).arg(input->most).arg(number);
            return false;
        }
        run.backend.setRecipeNumber(id, index, it.key(), number);
    }
    return true;
}

// A modifier's fields set on the one at index, which is of type.
bool configureModifier(Run &run, int id, int index, const QJsonObject &fields, QString *error) {
    Backend &backend = run.backend;
    const Modifier modifier = run.object(id).modifiers[index];
    for (auto it = fields.begin(); it != fields.end(); ++it) {
        const int owner = modifierFieldType(it.key());
        if (owner >= 0 && owner != int(modifier.type)) {
            *error = QString("%1 is %2 field, and modifier %3 of %4 is %5")
                         .arg(it.key(), modifierFieldOwner(it.key()))
                         .arg(index)
                         .arg(nameOf(run.object(id)), withArticle(modifierTypeName(modifier.type)));
            return false;
        }
    }
    if (fields.contains("axes")) {
        const QJsonArray axes = fields.value("axes").toArray();
        backend.setMirrorAxes(id, index, axes[0].toBool(), axes[1].toBool(), axes[2].toBool());
    }
    if (fields.contains("count"))
        backend.setArrayCount(id, index, fields.value("count").toInt());
    if (fields.contains("offset"))
        backend.setArrayOffset(id, index, vec(fields.value("offset")));
    if (fields.contains("levels"))
        backend.setSubdivisionLevels(id, index, fields.value("levels").toInt());
    for (const char *field : {"width", "segments", "angle", "thickness", "side"})
        if (fields.contains(QLatin1String(field)))
            backend.setModifierNumber(id, index, QLatin1String(field), fields.value(QLatin1String(field)).toDouble());
    for (const char *field : {"rims", "even"})
        if (fields.contains(QLatin1String(field)))
            backend.setSolidifySwitch(id, index, QLatin1String(field), fields.value(QLatin1String(field)).toBool());
    if (fields.contains("marks"))
        backend.setBevelMarks(id, index, fields.value("marks").toString());
    if (fields.contains("with")) {
        const int with = run.resolve(fields.value("with"), "with", error);
        if (with < 0 || !canCutBy(run, id, with, error))
            return false;
        backend.setBooleanWith(id, index, with);
    }
    if (fields.contains("how"))
        backend.setBooleanHow(id, index, fields.value("how").toString());
    if (fields.contains("method")) {
        if (SkinMethod method; !skinMethodFromName(fields.value("method").toString(), &method)) {
            *error = "method: linear, or volume, which keeps a twisted joint from thinning";
            return false;
        }
        backend.setSkinMethod(id, index, fields.value("method").toString());
    }
    if (fields.contains("keep"))
        backend.setBooleanKeep(id, index, fields.value("keep").toBool());
    if (Modifier::Wears wears; fields.contains("wears") && wearsFromName(fields.value("wears").toString(), &wears))
        backend.setBooleanWears(id, index, wears);
    if (fields.contains("recipe") && !run.object(id).modifiers[index].recipe)
        return false;
    if (fields.contains("recipe")) {
        const auto recipe = recipeFrom(run, fields.value("recipe"), error);
        if (!recipe)
            return false;
        backend.setRecipe(id, index, recipe);
    }
    if (fields.contains("inputs") && !setInputs(run, id, index, fields.value("inputs").toObject(), error))
        return false;
    if (fields.contains("shows")) {
        const std::shared_ptr<const Recipe> recipe = run.object(id).modifiers[index].recipe;
        const QString node = fields.value("shows").toString();
        if (!recipe->shapes().contains(node)) {
            *error = QString("shows: the recipe \"%1\" has no node \"%2\" that makes a mesh; it has %3")
                         .arg(recipe->name, node, recipe->shapes().join(", "));
            return false;
        }
        backend.setRecipeShows(id, index, node);
    }
    if (fields.contains("enabled"))
        backend.setModifierEnabled(id, index, fields.value("enabled").toBool());
    return true;
}

} // namespace

namespace sceneops {

// Adds a modifier of the fields' type and sets its fields; its place, or -1.
int addModifier(Run &run, int id, const QJsonObject &fields, QString *error) {
    const SceneObject &object = run.object(id);
    if (!object.hasMesh()) {
        *error = QString("%1 is %2, and only objects with a mesh have modifiers").arg(nameOf(object), kindOf(object));
        return -1;
    }
    if (object.modifiers.size() >= maxModifiers) {
        *error = QString("%1 has %2 modifiers already, the most an object can have").arg(nameOf(object)).arg(maxModifiers);
        return -1;
    }
    if (fields.value("type").toString() == "boolean") {
        const int with = run.resolve(fields.value("with"), "with", error);
        if (with < 0 || !canCutBy(run, id, with, error))
            return -1;
        const int index = run.backend.addBoolean(id, with, fields.value("how").toString("difference"));
        QJsonObject rest = fields;
        rest.remove("with");
        return configureModifier(run, id, index, rest, error) ? index : -1;
    }
    if (fields.value("type").toString() == "recipe") {
        const auto recipe = recipeFrom(run, fields.value("recipe"), error);
        const int index = recipe ? run.backend.addRecipe(id, recipe) : -1;
        QJsonObject rest = fields;
        rest.remove("recipe");
        return index >= 0 && configureModifier(run, id, index, rest, error) ? index : -1;
    }
    if (fields.value("type").toString() == "skin") {
        *error = "a skin needs bones and weights: add it with the skin operation";
        return -1;
    }
    const int index = run.backend.addModifier(id, fields.value("type").toString());
    if (index < 0) {
        *error = QString("%1 can't take %2 modifier").arg(nameOf(object), withArticle(fields.value("type").toString()));
        return -1;
    }
    return configureModifier(run, id, index, fields, error) ? index : -1;
}

bool applyRecipeOp(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    const auto recipe = Recipe::read(op.value("recipe"), error);
    if (!recipe)
        return false;
    for (const SceneObject &object : QVector<SceneObject>(run.stored())) {
        bool wears = false;
        for (int i = 0; i < object.modifiers.size(); ++i)
            if (object.modifiers[i].recipe && object.modifiers[i].recipe->name == recipe->name) {
                run.backend.setRecipe(object.id, i, recipe);
                wears = true;
            }
        if (wears)
            outcome->ids << object.id;
    }
    if (outcome->ids.isEmpty()) {
        *error = QString("no object wears a recipe called \"%1\"; put it on one with a modifier of type recipe").arg(recipe->name);
        return false;
    }
    reportTroubles(run, outcome->ids, outcome);
    return true;
}

bool applyModifierOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    QJsonObject fields = op;
    for (const QString field : {"op", "object", "objects", "index", "remove", "apply"})
        fields.remove(field);
    QJsonArray places;
    QStringList baked;
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (!op.contains("index")) {
            const int index = addModifier(run, id, fields, error);
            if (index < 0)
                return false;
            places << index;
            continue;
        }
        if (!object.hasMesh()) {
            *error = QString("%1 is %2, and only objects with a mesh have modifiers").arg(nameOf(object), kindOf(object));
            return false;
        }
        const int size = int(object.modifiers.size());
        int index = op.value("index").toInt();
        if (index < 0)
            index += size;
        if (index < 0 || index >= size) {
            *error = size == 0 ? QString("%1 has no modifiers; add one with \"type\"").arg(nameOf(object))
                               : QString("%1 has %2 modifier%3, 0 to %4 (or -1 for the last), and %5 isn't one of them")
                                     .arg(nameOf(object))
                                     .arg(size)
                                     .arg(size == 1 ? "" : "s")
                                     .arg(size - 1)
                                     .arg(op.value("index").toInt());
            return false;
        }
        const Modifier modifier = object.modifiers[index];
        if (op.contains("type") && op.value("type").toString() != modifierTypeName(modifier.type)) {
            *error = QString("modifier %1 of %2 is %3, not %4")
                         .arg(index)
                         .arg(nameOf(object), withArticle(modifierTypeName(modifier.type)), withArticle(op.value("type").toString()));
            return false;
        }
        if (op.contains("remove")) {
            backend.removeModifier(id, index);
        } else if (op.contains("apply")) {
            if (!modifier.enabled) {
                *error = QString("modifier %1 of %2 is disabled, so applying it would bake nothing: enable it first, or remove it")
                             .arg(index)
                             .arg(nameOf(object));
                return false;
            }
            const SceneObject before = object;
            QHash<QString, QString> namesOf;
            for (const QString &key : cutBy(before))
                if (const int with = backend.withKey(key); with >= 0)
                    namesOf.insert(key, run.object(with).name);
            if (!backend.applyModifier(id, index)) {
                *error = QString("modifier %1 of %2 can't be applied").arg(index).arg(nameOf(before));
                for (int i = 0; i <= index; ++i)
                    if (before.modifiers[i].enabled && before.modifiers[i].type == Modifier::Skin)
                        *error += ": a skin follows its bones and has nothing to bake at rest; apply those before it, or remove it";
                if (before.overRoom)
                    *error += ": " + troubleText(ModifierTrouble::NoRoom, {});
                if (evaluatedMesh(before).isEmpty())
                    *error += ": it makes nothing with its numbers as they are now";
                PolyMesh made;
                QVector<ShapeKey> shapes;
                QString why;
                if (!before.mesh.shapes.isEmpty() && !shapesThrough(before, index + 1, &made, &shapes, &why))
                    *error += ": " + why + ", so its shapes can't come along; remove that one first with the shape operation";
                const QVector<ModifierTrouble> troubles = modifierTroubles(before);
                for (int i = 0; i <= index && !before.overRoom; ++i)
                    if (before.modifiers[i].type == Modifier::Boolean && troubles.value(i) != ModifierTrouble::None) {
                        const int with = backend.withKey(before.modifiers[i].with);
                        *error += QString(": %1 does nothing, as %2")
                                      .arg(i == index ? QString("it") : QString("modifier %1").arg(i),
                                           troubleText(troubles[i], with < 0 ? QString() : run.object(with).name));
                        break;
                    }
                const QStringList edges = edgeTroubles(before);
                for (int i = 0; i <= index && !before.overRoom; ++i)
                    if (!edges[i].isEmpty() && didNothing(troubles.value(i))) {
                        *error += QString(": %1 does nothing, as %2").arg(i == index ? QString("it") : QString("modifier %1").arg(i), edges[i]);
                        break;
                    }
                const QStringList said = recipeTroubles(before);
                for (int i = 0; i <= index && i < said.size(); ++i)
                    if (!said[i].isEmpty()) {
                        *error += QString(": the recipe \"%1\" can't be made: %2").arg(before.modifiers[i].recipe->name, said[i]);
                        break;
                    }
                return false;
            }
            // What was there only to make the cut has gone with it.
            for (const QString &key : cutBy(before))
                if (backend.withKey(key) < 0)
                    baked << namesOf.value(key);
        } else if (!configureModifier(run, id, index, fields, error)) {
            return false;
        }
        places << index;
    }
    outcome->ids = ids;
    outcome->ids.removeIf([&](int id) { return run.rowOf(id) < 0; });
    outcome->extra.insert("modifiers", places);
    if (!baked.isEmpty())
        outcome->extra.insert("removedWithIt", QJsonArray::fromStringList(baked));
    reportTroubles(run, outcome->ids, outcome);
    return true;
}

} // namespace sceneops
