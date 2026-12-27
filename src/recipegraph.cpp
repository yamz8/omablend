#include "recipegraph.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QVariantList>
#include <algorithm>
#include <cmath>
#include <functional>

#include "scenefileparts.h"

// Recipes laid out and changed for the window (see recipegraph.h). Every change
// is made to the JSON and read again, so what it refuses and why is the same as
// for one an agent wrote.
namespace recipegraph {
namespace {
bool isLink(RecipeTakes takes) {
    return takes == RecipeTakes::Mesh || takes == RecipeTakes::Meshes || takes == RecipeTakes::Places || takes == RecipeTakes::Either;
}
bool isThree(RecipeTakes takes) { return takes == RecipeTakes::Vector || takes == RecipeTakes::EachVector; }
bool isSize(RecipeTakes takes) { return takes == RecipeTakes::Size || takes == RecipeTakes::EachSize; }
bool isPoints(RecipeTakes takes) { return takes == RecipeTakes::Points2 || takes == RecipeTakes::Points3; }

QJsonValue otherwiseOf(const RecipeField &field) {
    if (!field.otherwise || !*field.otherwise)
        return QJsonValue::Undefined;
    return QJsonDocument::fromJson(QByteArray("[") + field.otherwise + "]").array().first();
}

const RecipeField *fieldOf(const RecipeNode &node, const QString &name) {
    for (const RecipeField &field : node.kind->fields)
        if (name == QLatin1String(field.name))
            return &field;
    return nullptr;
}

RecipeNodeKind::Makes makes(const Recipe &recipe, const QString &name) {
    const RecipeNode *node = recipe.node(name);
    if (!node)
        return RecipeNodeKind::Mesh;
    return node->kind->makes == RecipeNodeKind::Same ? makes(recipe, node->links.value("of").value(0)) : node->kind->makes;
}

QString numberText(const QJsonValue &value) {
    return value.isDouble() ? QString::number(value.toDouble(), 'g', 10) : value.isBool() ? QString(value.toBool() ? "true" : "false") : value.toString();
}

// A field as a person would type it.
QStringList textsOf(const RecipeField &field, const QJsonValue &value) {
    if (value.isUndefined())
        return QStringList(isThree(field.takes) ? 3 : 1, QString());
    if (!value.isArray())
        return {numberText(value)};
    QStringList texts;
    for (const QJsonValue &one : value.toArray()) {
        if (!isPoints(field.takes)) {
            texts << numberText(one);
            continue;
        }
        QStringList point;
        for (const QJsonValue &part : one.toArray())
            point << numberText(part);
        texts << point.join(", ");
    }
    return isPoints(field.takes) ? QStringList{texts.join("; ")} : field.takes == RecipeTakes::Meshes ? QStringList{texts.join(", ")} : texts;
}

// Parts of a text at a sign that isn't within brackets, as a function's commas are.
QStringList partsAt(const QString &text, QChar sign) {
    QStringList parts{QString()};
    int depth = 0;
    for (const QChar c : text) {
        depth += c == '(' ? 1 : c == ')' ? -1 : 0;
        if (c == sign && depth == 0)
            parts << QString();
        else
            parts.last() += c;
    }
    for (QString &part : parts)
        part = part.trimmed();
    return parts;
}

// 0,5 as many a language writes it, and as the rest of the panel takes it. With
// a space after it, or anything else about, a comma is one between two things.
bool isDecimalComma(const QString &text) {
    static const QRegularExpression whole("^\\s*[-+]?\\d*,\\d+\\s*$");
    return whole.match(text).hasMatch();
}

QJsonValue numberFrom(const QString &typed) {
    const QString text = isDecimalComma(typed) ? QString(typed).replace(',', '.').trimmed() : typed.trimmed();
    bool plain = false;
    const double number = text.toDouble(&plain);
    // Qt reads "nan" and "inf" as numbers, which JSON has no way to keep: as
    // names nothing goes by, they are refused.
    return plain && std::isfinite(number) ? QJsonValue(number) : QJsonValue(text);
}

QJsonValue valueFrom(const RecipeField &field, const QStringList &texts) {
    const auto numbers = [](const QStringList &list) {
        QJsonArray all;
        for (const QString &one : list)
            all << numberFrom(one);
        return all;
    };
    if (field.takes == RecipeTakes::Flag)
        return texts.value(0) == "true" ? QJsonValue(true) : texts.value(0) == "false" ? QJsonValue(false) : QJsonValue(texts.value(0));
    if (isThree(field.takes) || isSize(field.takes)) {
        const QStringList parts = texts.size() == 1 && !isDecimalComma(texts[0]) ? partsAt(texts[0], ',') : texts;
        return parts.size() == 1 ? numberFrom(parts[0]) : QJsonValue(numbers(parts));
    }
    if (isPoints(field.takes)) {
        QJsonArray points;
        for (const QString &point : partsAt(texts.value(0), ';'))
            if (!point.isEmpty())
                points << numbers(partsAt(point, ','));
        return points;
    }
    if (field.takes == RecipeTakes::Meshes) {
        const QStringList names = texts.value(0).split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
        return names.size() == 1 ? QJsonValue(names[0]) : QJsonValue(QJsonArray::fromStringList(names));
    }
    if (field.takes == RecipeTakes::Number || field.takes == RecipeTakes::Each)
        return numberFrom(texts.value(0));
    return texts.value(0).trimmed();
}

// Every formula in a value changed.
QJsonValue eachFormula(const QJsonValue &value, const std::function<QString(const QString &)> &change) {
    if (value.isString())
        return change(value.toString());
    if (!value.isArray())
        return value;
    QJsonArray list;
    for (const QJsonValue &one : value.toArray())
        list << eachFormula(one, change);
    return list;
}

// A name in a formula in place of another; one before a bracket is a function.
QString inFormula(const QString &text, const QString &name, const QString &with) {
    const QRegularExpression word("(?<![\\w.])" + QRegularExpression::escape(name) + "(?!\\w)(?!\\s*\\()");
    QString made;
    qsizetype from = 0;
    for (auto found = word.globalMatch(text); found.hasNext();) {
        const QRegularExpressionMatch match = found.next();
        made += text.mid(from, match.capturedStart() - from) + with;
        from = match.capturedEnd();
    }
    return made + text.mid(from);
}

// The nodes as written, each of their fields changed by what it takes.
QJsonObject eachField(const Recipe &recipe, const std::function<QJsonValue(const RecipeNode &, const RecipeField &, const QJsonValue &)> &change) {
    QJsonObject nodes;
    for (const RecipeNode &node : recipe.nodes) {
        QJsonObject written = node.written;
        for (const RecipeField &field : node.kind->fields)
            if (const QString name = field.name; written.contains(name))
                written.insert(name, change(node, field, written.value(name)));
        nodes.insert(node.name, written);
    }
    return nodes;
}

Changed readBack(QJsonObject json, const QJsonObject &nodes, QString *why) {
    json.insert("nodes", nodes);
    return Recipe::read(json, why);
}

QSet<QString> usedNames(const Recipe &recipe) {
    QSet<QString> used{"base"};
    for (const RecipeNode &node : recipe.nodes)
        used << node.name;
    for (const RecipeInput &input : recipe.inputs)
        used << input.name;
    return used;
}

QString freeName(const QSet<QString> &used, const QString &like) {
    if (!used.contains(like))
        return like;
    for (int at = 2;; ++at)
        if (const QString name = QString("%1_%2").arg(like).arg(at); !used.contains(name))
            return name;
}

// What a new node has where it must be told something, so that it shows at once
// what it is for.
QJsonValue firstValue(const QString &kind, const RecipeField &field) {
    static const QHash<QString, const char *> known{
        {"lathe.profile", "[[0, 0], [0.5, 0], [0.3, 0.6], [0.4, 1]]"},
        {"extrude.outline", "[[-0.5, 0], [0.5, 0], [0.5, 1], [-0.5, 1]]"},
        {"extrude.depth", "0.2"},
        {"places.count", "3"},
        {"places.at", "[\"index\", 0, 0]"},
        {"grid.count", "[3, 1, 3]"},
        {"grid.step", "[1, 1, 1]"},
        {"circle.count", "8"},
        {"path.points", "[[0, 0, 0], [1, 0, 0], [1, 0, 1]]"},
        {"scatter.count", "50"},
        {"spread.count", "5"},
        {"shift.by", "[0, \"0.1 * sin(x * 360)\", 0]"},
        {"keep.where", "\"index % 2\""},
        {"raise.inset", "0.1"},
        {"raise.amount", "0.1"},
        {"bevel.width", "0.05"},
        {"move.by", "[0, 0.5, 0]"}};
    if (const char *json = known.value(kind + '.' + field.name))
        return QJsonDocument::fromJson(QByteArray("[") + json + "]").array().first();
    return field.otherwise ? QJsonValue(QJsonValue::Undefined) : QJsonValue(1);
}
} // namespace

QVector<Line> lines(const Recipe &recipe) {
    QVector<Line> all;
    for (const RecipeNode &node : recipe.nodes) {
        QSet<QString> named;
        for (const RecipeField &field : node.kind->fields) {
            if (field.takes == RecipeTakes::Material)
                continue;
            QSet<QString> from;
            for (const QString &name : node.links.value(field.name))
                if (!from.contains(name)) {
                    from << name;
                    all << Line{name, node.name, field.name, false};
                }
            for (const Formula &formula : node.numbers.value(field.name))
                for (const QString &name : formula.names())
                    if (recipe.node(name) && !named.contains(name)) {
                        named << name;
                        all << Line{name, node.name, field.name, true};
                    }
        }
    }
    return all;
}

QVector<Spot> laidOut(const Recipe &recipe) {
    const QVector<Line> all = lines(recipe);
    QVector<Spot> spots;
    QHash<QString, int> at;
    const auto put = [&](const QString &name, bool input) {
        if (at.contains(name))
            return;
        at.insert(name, int(spots.size()));
        spots << Spot{name, 0, 0, input};
    };
    for (const Line &line : all)
        if (!recipe.node(line.from))
            put(line.from, true);
    for (const RecipeNode &node : recipe.nodes)
        put(node.name, false);
    // The recipe has each node after all it is made from, so one pass will do.
    for (const RecipeNode &node : recipe.nodes)
        for (const Line &line : all)
            if (line.to == node.name)
                spots[at.value(node.name)].column = std::max(spots[at.value(node.name)].column, spots[at.value(line.from)].column + 1);
    // One used only further on stands just before what it is for, so its line is short.
    for (auto node = recipe.nodes.crbegin(); node != recipe.nodes.crend(); ++node) {
        int before = -1;
        for (const Line &line : all)
            if (line.from == node->name)
                before = before < 0 ? spots[at.value(line.to)].column - 1 : std::min(before, spots[at.value(line.to)].column - 1);
        if (before > spots[at.value(node->name)].column)
            spots[at.value(node->name)].column = before;
    }
    int columns = 0;
    for (const Spot &spot : std::as_const(spots))
        columns = std::max(columns, spot.column + 1);
    QVector<QVector<int>> rows(columns);
    for (int i = 0; i < spots.size(); ++i)
        rows[spots[i].column] << i;
    const auto number = [&] {
        for (const QVector<int> &column : std::as_const(rows))
            for (int row = 0; row < column.size(); ++row)
                spots[column[row]].row = row;
    };
    number();
    // Each beside the middle of what it is joined to, a few times over, so that few
    // lines cross.
    for (int round = 0; round < 6; ++round) {
        const bool onward = round % 2 == 0;
        for (int step = 0; step < columns; ++step) {
            QVector<int> &column = rows[onward ? step : columns - 1 - step];
            QHash<int, double> middle;
            for (const int i : std::as_const(column)) {
                double sum = 0;
                int count = 0;
                for (const Line &line : all)
                    if ((onward ? line.to : line.from) == spots[i].name) {
                        sum += spots[at.value(onward ? line.from : line.to)].row;
                        ++count;
                    }
                middle.insert(i, count > 0 ? sum / count : spots[i].row);
            }
            std::stable_sort(column.begin(), column.end(), [&](int a, int b) { return middle.value(a) < middle.value(b); });
            for (int row = 0; row < column.size(); ++row)
                spots[column[row]].row = row;
        }
    }
    return spots;
}

namespace {
// What is made of each node, and what each makes: worked out once for a whole
// board, as every field of every node asks.
struct Uses {
    QHash<QString, QStringList> of;
    QHash<QString, RecipeNodeKind::Makes> made;
    explicit Uses(const Recipe &recipe) {
        for (const Line &line : lines(recipe))
            of[line.from] << line.to;
        for (const RecipeNode &one : recipe.nodes)
            made.insert(one.name, makes(recipe, one.name));
    }
    // The node and all made of it, by any way.
    QSet<QString> after(const QString &node) const {
        QSet<QString> found{node};
        QStringList left{node};
        while (!left.isEmpty())
            for (const QString &one : of.value(left.takeLast()))
                if (!found.contains(one)) {
                    found << one;
                    left << one;
                }
        return found;
    }
};

QStringList choices(const Recipe &recipe, const QString &node, const RecipeField &field, const Uses &uses) {
    QStringList names;
    if (field.takes == RecipeTakes::Material) {
        for (const MaterialPart &one : recipe.materials)
            names << one.name;
        return names;
    }
    if (field.takes == RecipeTakes::Word)
        return QString(field.words).split(' ');
    if (field.takes == RecipeTakes::Input) {
        for (const RecipeInput &one : recipe.inputs)
            if (one.kind == RecipeInput::Object)
                names << one.name;
        return names;
    }
    if (!isLink(field.takes))
        return names;
    // What is made of the node, by any way, can't be what it is made of.
    const QSet<QString> after = uses.after(node);
    const bool places = field.takes == RecipeTakes::Places, either = field.takes == RecipeTakes::Either;
    if (!places)
        names << "base";
    for (const RecipeNode &one : recipe.nodes)
        if (const RecipeNodeKind::Makes made = uses.made.value(one.name); !after.contains(one.name) && made != RecipeNodeKind::Number
            && (either || (made == RecipeNodeKind::Places) == places))
            names << one.name;
    std::sort(names.begin() + (places ? 0 : 1), names.end());
    return names;
}
} // namespace

QStringList choices(const Recipe &recipe, const QString &node, const RecipeField &field) { return choices(recipe, node, field, Uses(recipe)); }

QVariantMap shown(const Recipe &recipe, const QString &shows) {
    static const char *const madeNames[] = {"mesh", "places", "number", "mesh"};
    const QVector<Spot> spots = laidOut(recipe);
    const Uses uses(recipe);
    int columns = 0, rows = 0;
    QVariantList nodes, joined, inputs;
    for (const Spot &spot : spots) {
        columns = std::max(columns, spot.column + 1);
        rows = std::max(rows, spot.row + 1);
        QVariantMap entry{{"name", spot.name}, {"column", spot.column}, {"row", spot.row}, {"input", spot.input}};
        const RecipeNode *node = recipe.node(spot.name);
        if (!node) {
            entry.insert("kind", spot.name == "base" ? QString() : QString("object"));
            entry.insert("makes", "mesh");
            entry.insert("about", spot.name == "base" ? QString() : recipe.input(spot.name) ? recipe.input(spot.name)->about : QString());
            entry.insert("fields", QVariantList());
            nodes << entry;
            continue;
        }
        entry.insert("kind", QLatin1String(node->kind->name));
        entry.insert("about", QLatin1String(node->kind->about));
        entry.insert("knows", QString(node->kind->names).split(' ', Qt::SkipEmptyParts));
        entry.insert("makes", QLatin1String(madeNames[makes(recipe, node->name)]));
        entry.insert("result", node->name == recipe.result);
        entry.insert("shown", node->name == (shows.isEmpty() ? recipe.result : shows));
        QVariantList fields;
        for (const RecipeField &field : node->kind->fields) {
            const QString name = field.name;
            const bool given = node->written.contains(name);
            const QString takes = isLink(field.takes) ? (field.takes == RecipeTakes::Meshes ? "links" : "link")
                : field.takes == RecipeTakes::Word || field.takes == RecipeTakes::Input || field.takes == RecipeTakes::Material ? "word"
                : field.takes == RecipeTakes::Flag ? "flag" : isPoints(field.takes) ? "points" : "number";
            fields << QVariantMap{{"name", name},
                                  {"takes", takes},
                                  {"about", QLatin1String(field.about)},
                                  {"given", given},
                                  {"needed", field.otherwise == nullptr},
                                  {"texts", textsOf(field, given ? node->written.value(name) : otherwiseOf(field))},
                                  {"choices", choices(recipe, node->name, field, uses)}};
        }
        entry.insert("fields", fields);
        nodes << entry;
    }
    for (const Line &line : lines(recipe))
        joined << QVariantMap{{"from", line.from}, {"to", line.to}, {"field", line.field}, {"number", line.number}};
    for (const RecipeInput &input : recipe.inputs)
        inputs << QVariantMap{{"name", input.name}, {"object", input.kind == RecipeInput::Object}, {"value", input.value}, {"least", input.least},
                              {"most", input.most}, {"whole", input.whole}, {"about", input.about}};
    return {{"name", recipe.name}, {"about", recipe.about}, {"result", recipe.result}, {"nodes", nodes}, {"lines", joined},
            {"inputs", inputs}, {"columns", columns}, {"rows", rows}};
}

QStringList texts(const Recipe &recipe, const QString &name, const QString &field) {
    const RecipeNode *node = recipe.node(name);
    const RecipeField *about = node ? fieldOf(*node, field) : nullptr;
    return about ? textsOf(*about, node->written.contains(field) ? node->written.value(field) : otherwiseOf(*about)) : QStringList();
}

Changed withField(const Recipe &recipe, const QString &name, const QString &field, const QStringList &texts, QString *why) {
    const RecipeNode *node = recipe.node(name);
    const RecipeField *about = node ? fieldOf(*node, field) : nullptr;
    if (!about) {
        *why = QString("there is no node \"%1\" with a field \"%2\"").arg(name, field);
        return nullptr;
    }
    const QJsonObject json = recipe.toJson();
    QJsonObject nodes = json.value("nodes").toObject(), written = node->written;
    if (std::all_of(texts.cbegin(), texts.cend(), [](const QString &text) { return text.trimmed().isEmpty(); }))
        written.remove(field);
    else if (const QJsonValue value = valueFrom(*about, texts); about->takes == RecipeTakes::Meshes && written.value(field).isArray() && value.isString())
        written.insert(field, QJsonArray{value}); // One in a list stays in it.
    else
        written.insert(field, value);
    nodes.insert(name, written);
    return readBack(json, nodes, why);
}

Changed withNode(const Recipe &recipe, const QString &kind, const QString &from, QString *name, QString *why) {
    const RecipeNodeKind *made = recipeNodeKind(kind);
    if (!made) {
        *why = QString("there is no kind of node called \"%1\"").arg(kind);
        return nullptr;
    }
    QJsonObject json = recipe.toJson(), nodes = json.value("nodes").toObject(), written{{"node", kind}};
    QSet<QString> used = usedNames(recipe);
    *name = freeName(used, kind);
    used << *name;
    const bool stands = from == "base" || recipe.node(from);
    const RecipeNodeKind::Makes given = makes(recipe, from);
    bool madeOf = false;
    for (const RecipeField &field : made->fields) {
        QJsonValue value = firstValue(kind, field);
        if (field.otherwise == nullptr && isLink(field.takes)) {
            const bool places = field.takes == RecipeTakes::Places;
            const bool fits = stands && !madeOf && given != RecipeNodeKind::Number
                && (field.takes == RecipeTakes::Either || (given == RecipeNodeKind::Places) == places);
            if (fits) {
                value = from;
                madeOf = true;
            } else if (!places) {
                value = "base";
            } else {
                // Some there are, or a few of its own.
                QString found;
                for (const RecipeNode &one : recipe.nodes)
                    if (makes(recipe, one.name) == RecipeNodeKind::Places)
                        found = one.name;
                if (found.isEmpty()) {
                    found = freeName(used, "places");
                    used << found;
                    nodes.insert(found, QJsonObject{{"node", "places"}, {"count", 3}, {"at", QJsonArray{"index", 0, 0}}});
                }
                value = found;
            }
        } else if (field.takes == RecipeTakes::Input) {
            QString found;
            for (const RecipeInput &one : recipe.inputs)
                if (one.kind == RecipeInput::Object)
                    found = one.name;
            if (found.isEmpty()) {
                found = freeName(used, "other");
                QJsonObject inputs = json.value("inputs").toObject();
                inputs.insert(found, QJsonObject{{"object", true}});
                json.insert("inputs", inputs);
            }
            value = found;
        } else if (field.takes == RecipeTakes::Material && field.otherwise == nullptr) {
            if (recipe.materials.isEmpty())
                json.insert("materials", QJsonObject{{"Paint", QJsonObject{{"color", "#c0704a"}}}});
            value = recipe.materials.isEmpty() ? QString("Paint") : recipe.materials.first().name;
        }
        if (!value.isUndefined())
            written.insert(QLatin1String(field.name), value);
    }
    nodes.insert(*name, written);
    // Put after the last, it is what is shown from now on.
    if (madeOf && from == recipe.result && made->makes != RecipeNodeKind::Places && made->makes != RecipeNodeKind::Number)
        json.insert("result", *name);
    return readBack(json, nodes, why);
}

Changed withoutNode(const Recipe &recipe, const QString &name, QString *why) {
    const RecipeNode *node = recipe.node(name);
    if (!node) {
        *why = QString("there is no node \"%1\"").arg(name);
        return nullptr;
    }
    // What stands in for it: what it was made of, where that is of the same sort.
    QString instead;
    for (const RecipeField &field : node->kind->fields)
        for (const QString &link : isLink(field.takes) ? node->links.value(field.name) : QStringList())
            if (instead.isEmpty() && makes(recipe, link) == makes(recipe, name))
                instead = link;
    const QString number = node->kind->makes == RecipeNodeKind::Number ? '(' + numberText(node->written.value("value")) + ')' : QString();
    QString lost;
    QJsonObject nodes = eachField(recipe, [&](const RecipeNode &user, const RecipeField &field, const QJsonValue &value) -> QJsonValue {
        if (!isLink(field.takes))
            return number.isEmpty() || field.takes == RecipeTakes::Word || field.takes == RecipeTakes::Input || field.takes == RecipeTakes::Material
                ? value : eachFormula(value, [&](const QString &text) { return inFormula(text, name, number); });
        if (!user.links.value(field.name).contains(name) || user.name == name)
            return value;
        QStringList links = user.links.value(field.name);
        if (instead.isEmpty())
            links.removeAll(name);
        else
            links.replaceInStrings(QRegularExpression('^' + QRegularExpression::escape(name) + '$'), instead);
        if (links.isEmpty())
            lost = user.name;
        return links.size() == 1 ? QJsonValue(links[0]) : QJsonValue(QJsonArray::fromStringList(links));
    });
    if (!lost.isEmpty()) {
        *why = QString("\"%1\" is made of it: have that made of something else first").arg(lost);
        return nullptr;
    }
    nodes.remove(name);
    QJsonObject json = recipe.toJson();
    if (recipe.result == name) {
        if (instead.isEmpty() || instead == "base") {
            *why = "it is what the recipe makes: have it make another first";
            return nullptr;
        }
        json.insert("result", instead);
    }
    return readBack(json, nodes, why);
}

Changed renamed(const Recipe &recipe, const QString &from, const QString &to, QString *why) {
    const QSet<QString> used = usedNames(recipe);
    if (from == "base" || !used.contains(from)) {
        *why = QString("there is nothing called \"%1\"").arg(from);
        return nullptr;
    }
    if (used.contains(to)) {
        *why = QString("there is a \"%1\" already").arg(to);
        return nullptr;
    }
    const auto called = [&](const QString &text) { return text == from ? to : text; };
    QJsonObject nodes = eachField(recipe, [&](const RecipeNode &, const RecipeField &field, const QJsonValue &value) -> QJsonValue {
        if (field.takes == RecipeTakes::Word || field.takes == RecipeTakes::Material)
            return value;
        const bool names = isLink(field.takes) || field.takes == RecipeTakes::Input;
        return eachFormula(value, [&](const QString &text) { return names ? called(text) : inFormula(text, from, to); });
    });
    if (nodes.contains(from))
        nodes.insert(to, nodes.take(from));
    QJsonObject json = recipe.toJson(), inputs = json.value("inputs").toObject();
    if (inputs.contains(from))
        inputs.insert(to, inputs.take(from));
    if (!inputs.isEmpty())
        json.insert("inputs", inputs);
    json.insert("result", called(recipe.result));
    return readBack(json, nodes, why);
}

Changed withResult(const Recipe &recipe, const QString &node, QString *why) {
    QJsonObject json = recipe.toJson();
    json.insert("result", node);
    return Recipe::read(json, why);
}

Changed withInput(const Recipe &recipe, const QString &name, const QJsonObject &fields, QString *why) {
    QJsonObject json = recipe.toJson(), inputs = json.value("inputs").toObject();
    const QJsonValue was = inputs.value(name);
    QJsonObject input = was.isObject() ? was.toObject() : QJsonObject{{"value", was.toDouble(1)}};
    if (!recipe.input(name) && recipe.node(name)) {
        *why = QString("there is a \"%1\" already").arg(name);
        return nullptr;
    }
    if (fields.value("object").toBool())
        input = {{"object", true}};
    for (auto it = fields.begin(); it != fields.end(); ++it)
        input.insert(it.key(), it.value());
    // Within the limits as they now are, so that these can be drawn in.
    if (!input.contains("object") && input.value("least").toDouble(-1e6) <= input.value("most").toDouble(1e6)) {
        RecipeInput like;
        like.least = input.value("least").toDouble(like.least);
        like.most = input.value("most").toDouble(like.most);
        like.whole = input.value("whole").toBool();
        input.insert("value", like.fitted(input.value("value").toDouble()));
    }
    inputs.insert(name, input);
    json.insert("inputs", inputs);
    return Recipe::read(json, why);
}

Changed withoutInput(const Recipe &recipe, const QString &name, QString *why) {
    QJsonObject json = recipe.toJson(), inputs = json.value("inputs").toObject();
    if (!recipe.input(name)) {
        *why = QString("there is no input \"%1\"").arg(name);
        return nullptr;
    }
    inputs.remove(name);
    json.insert("inputs", inputs);
    // A number that formulas name leaves its value behind.
    const RecipeInput input = *recipe.input(name);
    if (input.kind == RecipeInput::Object)
        return Recipe::read(json, why);
    const QString left = QString::number(input.value, 'g', 10);
    return readBack(json, eachField(recipe, [&](const RecipeNode &, const RecipeField &field, const QJsonValue &value) -> QJsonValue {
        if (isLink(field.takes) || field.takes == RecipeTakes::Word || field.takes == RecipeTakes::Material || field.takes == RecipeTakes::Input)
            return value;
        return eachFormula(value, [&](const QString &text) { return inFormula(text, name, input.value < 0 ? '(' + left + ')' : left); });
    }), why);
}

} // namespace recipegraph
