#include "recipe.h"
#include "sceneimage.h"
#include "scenefileparts.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <cmath>
#include <functional>

// Recipes read from JSON and written to it (see recipe.h).

namespace {
QString quoted(const QString &text) { return '"' + text + '"'; }

// What a formula may name for each place, point or face, which an input or a
// node can't be called.
const QStringList &eachNames() {
    static const QStringList names{"index", "total", "t", "x", "y", "z", "nx", "ny", "nz"};
    return names;
}

bool usableName(const QString &name, QString *why) {
    if (name == "base")
        *why = "\"base\" is the object's own mesh, so nothing else can be called that";
    else if (eachNames().contains(name))
        *why = quoted(name) + " is what formulas call something of each place or point, so nothing else can be called that";
    else if (!isFormulaName(name))
        *why = quoted(name) + " can't be a name: use letters, digits and _, starting with a letter, and none of the words formulas have";
    else
        return true;
    return false;
}

QString oneOf(const QStringList &names) { return names.isEmpty() ? QString("there are none") : "there are " + names.join(", "); }

bool readInput(const QString &name, const QJsonValue &value, RecipeInput *input, QString *why) {
    input->name = name;
    if (!usableName(name, why))
        return false;
    const QString where = "input " + quoted(name) + ": ";
    if (value.isDouble()) {
        input->value = value.toDouble();
    } else if (value.isObject()) {
        const QJsonObject fields = value.toObject();
        static const QStringList known{"object", "value", "least", "most", "whole", "about"};
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            if (!known.contains(it.key())) {
                *why = where + "there is no field " + quoted(it.key()) + "; " + oneOf(known);
                return false;
            }
            const bool flag = it.key() == "object" || it.key() == "whole";
            if (flag ? !it.value().isBool() : it.key() == "about" ? !it.value().isString() : !it.value().isDouble()) {
                *why = where + it.key() + (flag ? " is true or false" : it.key() == "about" ? " is text" : " is a number");
                return false;
            }
        }
        input->about = fields.value("about").toString();
        if (fields.value("object").toBool()) {
            input->kind = RecipeInput::Object;
            for (const char *field : {"value", "least", "most", "whole"})
                if (fields.contains(field)) {
                    *why = where + "an object has no " + field;
                    return false;
                }
            return true;
        }
        if (!fields.contains("value")) {
            *why = where + "it needs a \"value\", or \"object\": true for one that is an object";
            return false;
        }
        input->value = fields.value("value").toDouble();
        input->least = fields.value("least").toDouble(input->least);
        input->most = fields.value("most").toDouble(input->most);
        input->whole = fields.value("whole").toBool();
    } else {
        *why = where + "it is a number, or {\"value\", \"least\", \"most\", \"whole\", \"about\"}, or {\"object\": true}";
        return false;
    }
    if (input->least > input->most || input->fitted(input->value) != input->value) {
        *why = where + "its value isn't within its own limits";
        return false;
    }
    return true;
}

class NodeReader {
public:
    NodeReader(const Recipe &recipe, const QJsonObject &nodes) : m_recipe(recipe), m_nodes(nodes) {}

    bool read(RecipeNode *node, const QJsonValue &value, QString *why) {
        m_where = "node " + quoted(node->name) + ": ";
        if (!usableName(node->name, why))
            return false;
        if (m_recipe.input(node->name)) {
            *why = m_where + "there is an input of that name";
            return false;
        }
        const QJsonObject written = value.toObject();
        QStringList kinds;
        for (const RecipeNodeKind &kind : recipeNodes())
            kinds << kind.name;
        if (!written.value("node").isString()) {
            *why = m_where + "it needs \"node\", what it does: " + kinds.join(", ");
            return false;
        }
        node->kind = recipeNodeKind(written.value("node").toString());
        if (!node->kind) {
            *why = m_where + "there is no kind " + quoted(written.value("node").toString()) + "; " + oneOf(kinds);
            return false;
        }
        node->written = written;
        QStringList fields;
        for (const RecipeField &field : node->kind->fields)
            fields << field.name;
        for (auto it = written.begin(); it != written.end(); ++it)
            if (it.key() != "node" && !fields.contains(it.key())) {
                *why = m_where + node->kind->name + " has no field " + quoted(it.key()) + "; " + oneOf(fields);
                return false;
            }
        for (const RecipeField &field : node->kind->fields) {
            QJsonValue given = written.value(QLatin1String(field.name));
            if (given.isUndefined()) {
                if (!field.otherwise) {
                    *why = m_where + node->kind->name + " needs " + quoted(field.name) + ", " + field.about;
                    return false;
                }
                if (!*field.otherwise)
                    continue;
                given = QJsonDocument::fromJson(QByteArray("[") + field.otherwise + "]").array().first();
            }
            if (!readField(node, field, given)) {
                *why = m_where + field.name + ": " + m_why;
                return false;
            }
        }
        return true;
    }

private:
    bool wrong(const QString &why) {
        m_why = why;
        return false;
    }

    bool formula(const QJsonValue &value, const QStringList &each, QVector<Formula> *into) {
        if (value.isDouble()) {
            *into << Formula(value.toDouble());
            return true;
        }
        if (!value.isString())
            return wrong("a number or a formula in quotes is expected");
        Formula made;
        if (!Formula::read(value.toString(), &made, &m_why))
            return false;
        for (const QString &name : made.names()) {
            if (each.contains(name))
                continue;
            if (const RecipeInput *input = m_recipe.input(name); input && input->kind == RecipeInput::Number)
                continue;
            if (m_nodes.value(name).toObject().value("node").toString() == "number")
                continue;
            if (eachNames().contains(name))
                return wrong(quoted(name) + " means nothing here" + (each.isEmpty() ? QString(", as this is worked out once") : "; there are " + each.join(", ")));
            QStringList known = each;
            for (const RecipeInput &input : m_recipe.inputs)
                if (input.kind == RecipeInput::Number)
                    known << input.name;
            for (auto it = m_nodes.begin(); it != m_nodes.end(); ++it)
                if (it.value().toObject().value("node").toString() == "number")
                    known << it.key();
            return wrong("there is no number called " + quoted(name) + "; " + oneOf(known));
        }
        *into << made;
        return true;
    }

    bool formulas(const QJsonArray &list, const QStringList &each, QVector<Formula> *into) {
        for (const QJsonValue &value : list)
            if (!formula(value, each, into))
                return false;
        return true;
    }

    bool link(const QJsonValue &value, QStringList *into) {
        if (!value.isString())
            return wrong("the name of a node is expected");
        const QString name = value.toString();
        if (name != "base" && !m_nodes.contains(name)) {
            QStringList known = m_nodes.keys();
            known.prepend("base");
            return wrong("there is no node " + quoted(name) + "; " + oneOf(known));
        }
        *into << name;
        return true;
    }

    bool readField(RecipeNode *node, const RecipeField &field, const QJsonValue &value) {
        const QString name = field.name;
        const QStringList each = QString(node->kind->names).split(' ', Qt::SkipEmptyParts);
        QVector<Formula> &numbers = node->numbers[name];
        switch (field.takes) {
        case RecipeTakes::Mesh:
        case RecipeTakes::Places:
        case RecipeTakes::Either: return link(value, &node->links[name]);
        case RecipeTakes::Meshes:
            if (!value.isArray())
                return link(value, &node->links[name]);
            if (value.toArray().isEmpty())
                return wrong("the list is empty");
            for (const QJsonValue &one : value.toArray())
                if (!link(one, &node->links[name]))
                    return false;
            return true;
        case RecipeTakes::Number: return formula(value, {}, &numbers);
        case RecipeTakes::Each: return formula(value, each, &numbers);
        case RecipeTakes::Vector:
        case RecipeTakes::EachVector:
            if (value.toArray().size() != 3)
                return wrong("[x, y, z] is expected, each a number or a formula in quotes");
            return formulas(value.toArray(), field.takes == RecipeTakes::Vector ? QStringList() : each, &numbers);
        case RecipeTakes::Size:
        case RecipeTakes::EachSize: {
            const QStringList names = field.takes == RecipeTakes::Size ? QStringList() : each;
            if (!value.isArray())
                return formula(value, names, &numbers);
            if (value.toArray().size() != 3)
                return wrong("one number, or [x, y, z], is expected");
            return formulas(value.toArray(), names, &numbers);
        }
        case RecipeTakes::Points2:
        case RecipeTakes::Points3: {
            const int wide = field.takes == RecipeTakes::Points2 ? 2 : 3;
            if (value.toArray().size() < 2 || value.toArray().size() > 10000)
                return wrong("a list of points is expected, 2 to 10000 of them");
            for (const QJsonValue &point : value.toArray())
                if (point.toArray().size() != wide)
                    return wrong(wide == 2 ? "each point is [x, y]" : "each point is [x, y, z]");
                else if (!formulas(point.toArray(), {}, &numbers))
                    return false;
            return true;
        }
        case RecipeTakes::Flag:
            if (!value.isBool())
                return wrong("true or false is expected");
            numbers << Formula(value.toBool() ? 1 : 0);
            return true;
        case RecipeTakes::Word: {
            const QStringList words = QString(field.words).split(' ');
            if (!words.contains(value.toString()))
                return wrong("one of " + words.join(", ") + " is expected");
            numbers << Formula(double(words.indexOf(value.toString())));
            return true;
        }
        case RecipeTakes::Material: {
            QStringList known;
            for (const MaterialPart &one : m_recipe.materials)
                known << one.name;
            if (known.isEmpty())
                return wrong("the recipe has no \"materials\", {\"name\": {\"color\": \"#rrggbb\", ...}}");
            if (!value.isString() || !known.contains(value.toString()))
                return wrong("there is no material " + quoted(value.toString()) + "; " + oneOf(known));
            node->links[name] << value.toString();
            return true;
        }
        case RecipeTakes::Input:
            if (const RecipeInput *input = m_recipe.input(value.toString()); !input || input->kind != RecipeInput::Object)
                return wrong("the name of an input with \"object\": true is expected");
            node->links[name] << value.toString();
            return true;
        }
        return true;
    }

    const Recipe &m_recipe;
    const QJsonObject m_nodes;
    QString m_where, m_why;
};

} // namespace

double RecipeInput::fitted(double number) const {
    if (whole)
        number = std::round(number);
    return std::max(least, std::min(most, number));
}

const RecipeInput *Recipe::input(const QString &named) const {
    for (const RecipeInput &one : inputs)
        if (one.name == named)
            return &one;
    return nullptr;
}

const RecipeNode *Recipe::node(const QString &named) const {
    for (const RecipeNode &one : nodes)
        if (one.name == named)
            return &one;
    return nullptr;
}

namespace {
// What the node makes, following those that make what they are given.
RecipeNodeKind::Makes makes(const Recipe &recipe, const QString &name) {
    if (name == "base")
        return RecipeNodeKind::Mesh;
    const RecipeNode *node = recipe.node(name);
    if (!node)
        return RecipeNodeKind::Mesh;
    return node->kind->makes == RecipeNodeKind::Same ? makes(recipe, node->links.value("of").value(0)) : node->kind->makes;
}
} // namespace

QStringList Recipe::shapes() const {
    QStringList names;
    // Each node comes after what it is made of, so one pass tells what all make.
    QHash<QString, RecipeNodeKind::Makes> made;
    for (const RecipeNode &one : nodes) {
        const RecipeNodeKind::Makes makes = one.kind->makes == RecipeNodeKind::Same
            ? made.value(one.links.value("of").value(0), RecipeNodeKind::Mesh) : one.kind->makes;
        made.insert(one.name, makes);
        if (makes == RecipeNodeKind::Mesh)
            names << one.name;
    }
    names.sort();
    return names;
}

QJsonObject Recipe::toJson() const {
    QJsonObject json{{"name", name}}, given, made;
    if (!about.isEmpty())
        json.insert("about", about);
    if (!materials.isEmpty()) {
        QJsonObject named;
        for (const QJsonValue &one : scenefile::partsToJson(materials)) {
            QJsonObject entry = one.toObject();
            const QString called = entry.take("name").toString();
            named.insert(called, entry);
        }
        json.insert("materials", named);
    }
    for (const RecipeInput &one : inputs) {
        if (one.kind == RecipeInput::Object) {
            QJsonObject fields{{"object", true}};
            if (!one.about.isEmpty())
                fields.insert("about", one.about);
            given.insert(one.name, fields);
            continue;
        }
        const RecipeInput plain;
        QJsonObject fields{{"value", one.value}};
        if (one.least != plain.least)
            fields.insert("least", one.least);
        if (one.most != plain.most)
            fields.insert("most", one.most);
        if (one.whole)
            fields.insert("whole", true);
        if (!one.about.isEmpty())
            fields.insert("about", one.about);
        given.insert(one.name, fields.size() == 1 ? QJsonValue(one.value) : QJsonValue(fields));
    }
    for (const RecipeNode &one : nodes)
        made.insert(one.name, one.written);
    if (!given.isEmpty())
        json.insert("inputs", given);
    json.insert("nodes", made);
    json.insert("result", result);
    return json;
}

std::shared_ptr<const Recipe> Recipe::read(const QJsonValue &value, QString *why) {
    const auto fail = [&](const QString &text) {
        *why = text;
        return nullptr;
    };
    if (!value.isObject())
        return fail("a recipe is {\"name\", \"inputs\", \"nodes\", \"result\"}");
    const QJsonObject json = value.toObject();
    static const QStringList known{"name", "about", "materials", "inputs", "nodes", "result"};
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!known.contains(it.key()))
            return fail("a recipe has no field " + quoted(it.key()) + "; " + oneOf(known));
    auto recipe = std::make_shared<Recipe>();
    recipe->name = json.value("name").toString();
    if (recipe->name.trimmed().isEmpty() || recipe->name != recipe->name.trimmed() || recipe->name.size() > 200)
        return fail("a recipe needs a \"name\"");
    if (json.contains("about") && !json.value("about").isString())
        return fail("about is text");
    recipe->about = json.value("about").toString();
    if (json.contains("materials") && !json.value("materials").isObject())
        return fail("materials is {\"name\": {\"color\": \"#rrggbb\", ...}, ...}");
    const QJsonObject materials = json.value("materials").toObject();
    if (materials.size() > maxMaterialParts)
        return fail(QString("it has %1 materials, and %2 is the most").arg(materials.size()).arg(maxMaterialParts));
    for (auto it = materials.begin(); it != materials.end(); ++it) {
        QJsonObject entry = it.value().toObject();
        if (!it.value().isObject() || entry.contains("name"))
            return fail("material " + quoted(it.key()) + " is {\"color\": \"#rrggbb\", ...}, and its name is before it");
        entry.insert("name", it.key());
        QString field;
        if (!scenefile::partsFromJson(QJsonArray{entry}, &recipe->materials, &field))
            return fail("material " + quoted(it.key()) + ": " + field.section('.', 1) + " is wrong");
        // A recipe goes from scene to scene, where a file wouldn't be found.
        const SceneTexture &texture = recipe->materials.last().material.texture;
        for (const TexturePicture &picture : texturePictures())
            if (const QString &image = texture.*picture.path; !image.isEmpty() && !sceneimage::isBuiltin(image))
                return fail("material " + quoted(it.key()) + ": a recipe's images are builtin ones, like \"builtin:wood\"; give the object a material of this name for another");
    }
    if (json.contains("inputs") && !json.value("inputs").isObject())
        return fail("inputs is {\"name\": value, ...}");
    const QJsonObject inputs = json.value("inputs").toObject(), nodes = json.value("nodes").toObject();
    if (inputs.size() > maxInputs)
        return fail(QString("it has %1 inputs, and %2 is the most").arg(inputs.size()).arg(maxInputs));
    for (auto it = inputs.begin(); it != inputs.end(); ++it) {
        RecipeInput input;
        if (!readInput(it.key(), it.value(), &input, why))
            return nullptr;
        recipe->inputs << input;
    }
    if (nodes.isEmpty())
        return fail("a recipe needs \"nodes\", {\"name\": {\"node\": what it does, ...}, ...}");
    if (nodes.size() > maxNodes)
        return fail(QString("it has %1 nodes, and %2 is the most").arg(nodes.size()).arg(maxNodes));
    QVector<RecipeNode> read;
    QHash<QString, int> places;
    NodeReader reader(*recipe, nodes);
    for (auto it = nodes.begin(); it != nodes.end(); ++it) {
        RecipeNode node;
        node.name = it.key();
        if (!reader.read(&node, it.value(), why))
            return nullptr;
        places.insert(node.name, int(read.size()));
        read << node;
    }
    // Each after what it is made from, so none can be made from itself.
    enum { Untouched, Under, Done };
    QVector<int> state(read.size(), Untouched);
    QString loop;
    const std::function<bool(int)> put = [&](int at) {
        if (state[at] == Done)
            return true;
        if (state[at] == Under) {
            loop = read[at].name;
            return false;
        }
        state[at] = Under;
        QStringList needs;
        for (const RecipeField &field : read[at].kind->fields) {
            if (field.takes != RecipeTakes::Input && field.takes != RecipeTakes::Material)
                needs += read[at].links.value(field.name);
            for (const Formula &formula : read[at].numbers.value(field.name))
                for (const QString &name : formula.names())
                    if (places.contains(name))
                        needs << name;
        }
        for (const QString &name : std::as_const(needs))
            if (places.contains(name) && !put(places.value(name)))
                return false;
        state[at] = Done;
        recipe->nodes << read[at];
        return true;
    };
    for (int at = 0; at < read.size(); ++at)
        if (!put(at))
            return fail("node " + quoted(loop) + " is made from itself, by way of what it names");
    for (const RecipeNode &node : std::as_const(recipe->nodes))
        for (const RecipeField &field : node.kind->fields) {
            if (field.takes == RecipeTakes::Input || field.takes == RecipeTakes::Material)
                continue;
            for (const QString &name : node.links.value(field.name)) {
                const RecipeNodeKind::Makes made = makes(*recipe, name);
                const bool either = field.takes == RecipeTakes::Either;
                const bool wantsPlaces = field.takes == RecipeTakes::Places
                    || (either && qstrcmp(field.name, "else") == 0 && makes(*recipe, node.links.value("of").value(0)) == RecipeNodeKind::Places);
                const bool any = either && qstrcmp(field.name, "else") != 0;
                if (made == RecipeNodeKind::Number || (!any && (made == RecipeNodeKind::Places) != wantsPlaces))
                    return fail(QString("node %1: %2: %3 makes %4, and %5 is needed")
                                    .arg(quoted(node.name), QLatin1String(field.name), quoted(name),
                                         QLatin1String(made == RecipeNodeKind::Number ? "a number" : made == RecipeNodeKind::Places ? "places" : "a mesh"),
                                         QLatin1String(any ? "a mesh or places" : wantsPlaces ? "places" : "a mesh")));
            }
        }
    recipe->result = json.value("result").toString();
    const QStringList shapes = recipe->shapes();
    if (!shapes.contains(recipe->result))
        return fail("\"result\" names the node whose mesh is shown; " + oneOf(shapes));
    return recipe;
}
