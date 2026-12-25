#include "scenefileparts.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <charconv>
#include <cmath>
#include <utility>

#include "builtinrecipes.h"
#include "cuts.h"
#include "modelling.h"
#include "recipe.h"

// Modifiers in the file.

using namespace scenefile;

namespace scenefile {

QString RecipeTable::nameOf(const std::shared_ptr<const Recipe> &recipe) {
    for (const auto &[known, name] : std::as_const(m_named))
        if (known == recipe || *known == *recipe)
            return name;
    QString name = recipe->name;
    for (int n = 2; json.contains(name); ++n)
        name = QString("%1 %2").arg(recipe->name).arg(n);
    m_named << qMakePair(recipe, name);
    QJsonObject entry = recipe->toJson();
    entry.remove("name"); // It is the entry's own.
    json.insert(name, entry);
    return name;
}

bool recipesFromJson(const QJsonValue &value, ReadRecipes *recipes, QString *why) {
    if (!value.isObject()) {
        *why = "\"recipes\" is {\"name\": recipe, ...}";
        return false;
    }
    const QJsonObject all = value.toObject();
    for (auto it = all.begin(); it != all.end(); ++it) {
        QJsonObject entry = it.value().toObject();
        entry.insert("name", it.key());
        const auto recipe = Recipe::read(entry, why);
        if (!recipe) {
            *why = '"' + it.key() + "\": " + *why;
            return false;
        }
        recipes->insert(it.key(), recipe);
    }
    return true;
}

QJsonArray modifiersToJson(const QVector<Modifier> &modifiers, RecipeTable *recipes) {
    QJsonArray list;
    for (const Modifier &modifier : modifiers) {
        QJsonObject entry{{"type", modifierTypeName(modifier.type)}};
        switch (modifier.type) {
        case Modifier::Mirror:
            entry.insert("axes", QJsonArray{modifier.axes[0], modifier.axes[1], modifier.axes[2]});
            break;
        case Modifier::Array:
            entry.insert("count", modifier.count);
            entry.insert("offset", toArray(modifier.offset));
            break;
        case Modifier::Subdivision:
            entry.insert("levels", modifier.levels);
            break;
        case Modifier::Boolean:
            entry.insert("how", booleanName(modifier.how));
            entry.insert("with", modifier.with);
            if (modifier.keep)
                entry.insert("keep", true);
            if (modifier.wears != Modifier::Wears::Usual)
                entry.insert("wears", wearsName(modifier.wears));
            break;
        case Modifier::Recipe: {
            entry.insert("recipe", recipes->nameOf(modifier.recipe));
            QJsonObject inputs;
            for (auto it = modifier.numbers.cbegin(); it != modifier.numbers.cend(); ++it)
                inputs.insert(it.key(), it.value());
            // One that is worked out is its formula, not what that came to.
            for (auto it = modifier.formulas.cbegin(); it != modifier.formulas.cend(); ++it)
                inputs.insert(it.key(), it->text);
            for (auto it = modifier.objects.cbegin(); it != modifier.objects.cend(); ++it)
                inputs.insert(it.key(), it.value());
            if (!inputs.isEmpty())
                entry.insert("inputs", inputs);
            if (!modifier.shows.isEmpty())
                entry.insert("shows", modifier.shows);
            break;
        }
        case Modifier::Skin: {
            entry.insert("method", skinMethodName(modifier.method));
            QJsonArray bones;
            for (const SkinBone &one : modifier.bones)
                bones << QJsonObject{{"bone", one.bone}, {"weights", one.weights}};
            entry.insert("bones", bones);
            break;
        }
        case Modifier::Bevel:
            entry.insert("width", shortest(modifier.width));
            entry.insert("segments", modifier.segments);
            if (modifier.marks.isEmpty())
                entry.insert("angle", shortest(modifier.angle));
            else
                entry.insert("marks", modifier.marks);
            break;
        case Modifier::Solidify:
            entry.insert("thickness", shortest(modifier.thickness));
            entry.insert("side", shortest(modifier.side));
            if (!modifier.rims)
                entry.insert("rims", false);
            if (!modifier.even)
                entry.insert("even", false);
            break;
        }
        if (!modifier.enabled)
            entry.insert("enabled", false);
        list << entry;
    }
    return list;
}

// The object's "modifiers", each checked, or false with what was wrong.
bool modifiersFromJson(const QJsonValue &value, const QString &number, const ReadRecipes &recipes, QVector<Modifier> *modifiers,
                       SceneError *error) {
    if (!value.isArray()) {
        *error = {SceneError::BadField, {number, "modifiers"}};
        return false;
    }
    const QJsonArray list = value.toArray();
    if (list.size() > maxModifiers) {
        *error = {SceneError::TooManyModifiers, {number, QString::number(maxModifiers)}};
        return false;
    }
    for (qsizetype i = 0; i < list.size(); ++i) {
        const QString place = QString::number(i + 1);
        auto bad = [&](const QString &field) {
            *error = {SceneError::BadModifier, {number, place, field}};
            return false;
        };
        if (!list[i].isObject())
            return bad("type");
        const QJsonObject entry = list[i].toObject();
        Modifier modifier;
        if (!entry.value("type").isString())
            return bad("type");
        if (!modifierTypeFromName(entry.value("type").toString(), &modifier.type)) {
            *error = {SceneError::UnknownModifier, {number, place, entry.value("type").toString()}};
            return false;
        }
        if (entry.contains("enabled") && !entry.value("enabled").isBool())
            return bad("enabled");
        modifier.enabled = entry.value("enabled").toBool(true);
        // The other types' fields are refused rather than dropped.
        QStringList others{"axes", "count", "offset", "levels", "how", "with", "keep", "wears", "recipe", "inputs", "shows", "bones", "method",
                           "width", "segments", "angle", "marks", "thickness", "side", "rims", "even"};
        const auto its = [&](const QStringList &fields) {
            for (const QString &field : fields)
                others.removeOne(field);
        };
        switch (modifier.type) {
        case Modifier::Mirror: others.removeOne("axes"); break;
        case Modifier::Array: others.removeOne("count"), others.removeOne("offset"); break;
        case Modifier::Subdivision: others.removeOne("levels"); break;
        case Modifier::Boolean: others.removeOne("how"), others.removeOne("with"), others.removeOne("keep"), others.removeOne("wears"); break;
        case Modifier::Recipe: others.removeOne("recipe"), others.removeOne("inputs"), others.removeOne("shows"); break;
        case Modifier::Skin: others.removeOne("bones"), others.removeOne("method"); break;
        case Modifier::Bevel: its({"width", "segments", "angle", "marks"}); break;
        case Modifier::Solidify: its({"thickness", "side", "rims", "even"}); break;
        }
        for (const QString &field : std::as_const(others))
            if (entry.contains(field))
                return bad(field);
        if (modifier.type == Modifier::Mirror) {
            const QJsonArray axes = entry.value("axes").toArray();
            if (!entry.value("axes").isArray() || axes.size() != 3)
                return bad("axes");
            for (int a = 0; a < 3; ++a) {
                if (!axes[a].isBool())
                    return bad("axes");
                modifier.axes[a] = axes[a].toBool();
            }
        } else if (modifier.type == Modifier::Boolean) {
            if (entry.contains("how") && !booleanFromName(entry.value("how").toString(), &modifier.how))
                return bad("how");
            if (entry.contains("keep") && !entry.value("keep").isBool())
                return bad("keep");
            modifier.keep = entry.value("keep").toBool();
            if (entry.contains("wears") && !wearsFromName(entry.value("wears").toString(), &modifier.wears))
                return bad("wears");
            // Looked up once every object is read: what it names may come
            // after it. A place in the list is as good as a lasting id.
            const QJsonValue with = entry.value("with");
            if (with.isDouble() && with.toDouble() >= 0 && with.toDouble() == std::floor(with.toDouble()))
                modifier.with = '#' + QString::number(with.toDouble(), 'f', 0);
            else if (isId(with.toString()))
                modifier.with = with.toString();
            else
                return bad("with");
        } else if (modifier.type == Modifier::Recipe) {
            const QString name = entry.value("recipe").toString();
            modifier.recipe = name.startsWith("builtin:") ? builtinrecipes::named(name) : recipes.value(name);
            if (!modifier.recipe)
                return bad("recipe");
            if (entry.contains("inputs") && !entry.value("inputs").isObject())
                return bad("inputs");
            const QJsonObject inputs = entry.value("inputs").toObject();
            for (auto it = inputs.begin(); it != inputs.end(); ++it) {
                const RecipeInput *input = modifier.recipe->input(it.key());
                if (!input)
                    return bad("inputs." + it.key());
                if (input->kind == RecipeInput::Number && it.value().isString()) {
                    RigNumber number;
                    number.text = it.value().toString();
                    QString why;
                    if (!Formula::read(number.text, &number.formula, &why))
                        return bad("inputs." + it.key());
                    modifier.formulas.insert(it.key(), number);
                    continue;
                }
                if (input->kind == RecipeInput::Object ? !isId(it.value().toString()) : !it.value().isDouble())
                    return bad("inputs." + it.key());
                if (input->kind == RecipeInput::Object)
                    modifier.objects.insert(it.key(), it.value().toString());
                else
                    modifier.numbers.insert(it.key(), input->fitted(it.value().toDouble()));
            }
            modifier.shows = entry.value("shows").toString();
            if (entry.contains("shows") && !modifier.recipe->shapes().contains(modifier.shows))
                return bad("shows");
        } else if (modifier.type == Modifier::Skin) {
            if (entry.contains("method") && !skinMethodFromName(entry.value("method").toString(), &modifier.method))
                return bad("method");
            const QJsonArray bones = entry.value("bones").toArray();
            for (const QJsonValue &one : bones) {
                const QJsonObject bone = one.toObject();
                if (!isId(bone.value("bone").toString()) || bone.value("weights").toString().isEmpty())
                    return bad("bones");
                modifier.bones << SkinBone{bone.value("bone").toString(), bone.value("weights").toString()};
            }
            // One mesh follows one set of bones.
            if (bones.isEmpty() || std::any_of(modifiers->cbegin(), modifiers->cend(), [](const Modifier &other) { return other.type == Modifier::Skin; }))
                return bad("bones");
        } else if (modifier.type == Modifier::Bevel || modifier.type == Modifier::Solidify) {
            // What is left out is as a new one has it.
            const auto number = [&](const char *field, double low, double high, float *into) {
                if (!entry.contains(QLatin1String(field)))
                    return true;
                const double value = entry.value(QLatin1String(field)).toDouble(low - 1);
                *into = float(value);
                return entry.value(QLatin1String(field)).isDouble() && value >= low && value <= high;
            };
            const auto flag = [&](const char *field, bool *into) {
                *into = entry.value(QLatin1String(field)).toBool(*into);
                return !entry.contains(QLatin1String(field)) || entry.value(QLatin1String(field)).isBool();
            };
            if (!number("width", 0, maxModifierWidth, &modifier.width))
                return bad("width");
            if (!number("angle", 0, 180, &modifier.angle))
                return bad("angle");
            const double segments = entry.value("segments").toDouble(entry.contains("segments") ? 0 : 1);
            if (segments != std::floor(segments) || segments < 1 || segments > maxBevelSegments)
                return bad("segments");
            modifier.segments = int(segments);
            // Marks say which edges, so an angle beside them would mean nothing.
            if (entry.contains("marks") && (entry.value("marks").toString().isEmpty() || entry.contains("angle")))
                return bad("marks");
            modifier.marks = entry.value("marks").toString();
            if (!number("thickness", 0, maxModifierWidth, &modifier.thickness))
                return bad("thickness");
            if (!number("side", -1, 1, &modifier.side))
                return bad("side");
            if (!flag("rims", &modifier.rims))
                return bad("rims");
            if (!flag("even", &modifier.even))
                return bad("even");
        } else if (modifier.type == Modifier::Subdivision) {
            const double levels = entry.value("levels").toDouble(-1);
            if (!entry.value("levels").isDouble() || levels != std::floor(levels) || levels < 1
                || levels > maxSubdivisionLevel)
                return bad("levels");
            modifier.levels = int(levels);
        } else {
            const double count = entry.value("count").toDouble(-1);
            if (!entry.value("count").isDouble() || count != std::floor(count) || count < 1 || count > maxArrayCount)
                return bad("count");
            modifier.count = int(count);
            if (!fromArray(entry.value("offset"), &modifier.offset))
                return bad("offset");
            for (int a = 0; a < 3; ++a)
                if (std::abs(modifier.offset[a]) > maxArrayOffset)
                    return bad("offset");
        }
        *modifiers << modifier;
    }
    return true;
}

// What the boolean modifiers name, by lasting id: refused where it isn't
// there, has no surface, or leads back to the object.
bool readCuts(QVector<SceneObject> *read, SceneError *error) {
    if (!hasCuts(*read))
        return true;
    giveIds(read, NewIds::FromPlace);
    const auto problem = [&](int row, qsizetype modifier) {
        const Modifier &one = read->at(row).modifiers[modifier];
        *error = {SceneError::BadModifier, {QString::number(row + 1), QString::number(modifier + 1), one.recipe ? "inputs" : one.type == Modifier::Skin ? "bones" : "with"}};
        return false;
    };
    QHash<QString, int> rows;
    for (int row = 0; row < read->size(); ++row)
        rows.insert(read->at(row).key, row);
    for (int row = 0; row < read->size(); ++row) {
        for (qsizetype i = 0; i < read->at(row).modifiers.size(); ++i) {
            const Modifier modifier = read->at(row).modifiers[i];
            for (const QString &key : modifier.objects)
                if (const int with = rows.value(key, -1); with < 0 || !read->at(with).hasMesh())
                    return problem(row, i);
            for (const SkinBone &one : modifier.bones)
                if (const int bone = rows.value(one.bone, -1); bone < 0 || !read->at(bone).isBone())
                    return problem(row, i);
            if (modifier.type != Modifier::Boolean)
                continue;
            const int with = modifier.with.startsWith('#') ? modifier.with.mid(1).toInt() : rows.value(modifier.with, -1);
            if (with < 0 || with >= read->size() || !read->at(with).hasMesh())
                return problem(row, i);
            (*read)[row].modifiers[i].with = read->at(with).key;
        }
    }
    QVector<SceneObject> whole = *read;
    if (const QVector<int> looped = dropLostCuts(&whole); !looped.isEmpty())
        for (qsizetype i = 0; i < read->at(looped.first()).modifiers.size(); ++i)
            if (i >= whole[looped.first()].modifiers.size() || read->at(looped.first()).modifiers[i] != whole[looped.first()].modifiers[i])
                return problem(looped.first(), i);
    return true;
}

} // namespace scenefile
