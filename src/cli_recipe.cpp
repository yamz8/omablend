#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "builtinrecipes.h"
#include "describe.h"
#include "meshshape.h"
#include "recipe.h"

// omablend recipe: the recipes there are, the nodes they are made of, one of
// them whole, and a check of one in a file. See recipe.h.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

QString inputText(const RecipeInput &input) {
    if (input.kind == RecipeInput::Object)
        return QString("    %1: an object; %2").arg(input.name, input.about);
    const RecipeInput plain;
    QString range = input.whole ? "whole" : "";
    if (input.least != plain.least || input.most != plain.most)
        range += QString(range.isEmpty() ? "%1 to %2" : " %1 to %2").arg(input.least).arg(input.most);
    return QString("    %1: %2%3%4").arg(input.name).arg(input.value).arg(range.isEmpty() ? QString() : " (" + range + ")",
                                                                         input.about.isEmpty() ? QString() : "; " + input.about);
}
} // namespace

int recipeCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Shapes made from numbers, which an object wears as a modifier of type recipe and which can be changed at any time. "
        "With nothing named, lists the recipes Omablend comes with and their inputs. With the name of one, prints it whole, to "
        "start your own from. With a .json file, checks the recipe in it and says what it makes. --nodes lists every node, "
        "field and function a recipe can have.");
    parser.addHelpOption();
    parser.addPositionalArgument("recipe", "Shapes made from numbers", "recipe");
    parser.addPositionalArgument("name", "One of Omablend's own, or a .json file", "[<name>|<file.json>]");
    parser.addOption({"nodes", "List every node, its fields, and the functions of formulas"});
    parser.addOption({"json", "Print the result as JSON"});
    parser.process(arguments);
    const bool json = parser.isSet("json");
    const auto refuse = [&](const QString &message) {
        if (json)
            print({{"ok", false}, {"error", message}});
        print(stderr, message);
        return 1;
    };
    if (parser.isSet("nodes")) {
        print(stdout, recipeHelp());
        return 0;
    }
    const QString name = parser.positionalArguments().value(1);
    if (parser.positionalArguments().size() > 2)
        return refuse("Name one recipe at a time.");
    if (name.isEmpty()) {
        QJsonObject all;
        for (const QString &one : builtinrecipes::names()) {
            const auto recipe = builtinrecipes::named(one);
            QJsonObject entry = recipe->toJson();
            entry.remove("nodes");
            entry.insert("shapes", QJsonArray::fromStringList(recipe->shapes()));
            all.insert("builtin:" + one, entry);
            if (json)
                continue;
            print(stdout, "builtin:" + one);
            print(stdout, "    " + recipe->about);
            for (const RecipeInput &input : recipe->inputs)
                print(stdout, inputText(input));
        }
        if (json)
            print({{"ok", true}, {"recipes", all}});
        else
            print(stdout, "\nPut one on an object: {\"op\": \"add\", \"kind\": \"cube\", \"name\": \"Stairs\", \"modifiers\": [{\"type\": \"recipe\", "
                          "\"recipe\": \"builtin:stairs\", \"inputs\": {\"steps\": 14}}]}");
        return 0;
    }
    if (const auto recipe = builtinrecipes::named(name)) {
        print(recipe->toJson());
        return 0;
    }
    QFile file(name);
    if (!name.endsWith(".json"))
        return refuse(QString("There is no recipe \"%1\". There are builtin:%2; a recipe of your own is a .json file.")
                          .arg(name, builtinrecipes::names().join(", builtin:")));
    if (!file.open(QIODevice::ReadOnly))
        return refuse(QString("%1 can't be read: %2.").arg(name, file.errorString()));
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &parse);
    if (parse.error != QJsonParseError::NoError)
        return refuse(QString("%1 isn't JSON: %2 at character %3.").arg(name, parse.errorString()).arg(parse.offset));
    QString why;
    const auto recipe = Recipe::read(document.object(), &why);
    if (!recipe)
        return refuse(QString("%1: %2.").arg(name, why));
    // Tried with a cube for its wearer, and with no objects.
    bool objects = false;
    for (const RecipeInput &input : recipe->inputs)
        objects |= input.kind == RecipeInput::Object;
    QJsonObject result{{"ok", true}, {"name", recipe->name}, {"shapes", QJsonArray::fromStringList(recipe->shapes())}};
    if (objects) {
        result.insert("made", false);
        result.insert("note", "it needs objects, so it is made only when an object wears it");
    } else {
        RecipeGiven given;
        given.base = makePrimitive("cube");
        const RecipeMade made = makeRecipe(*recipe, given);
        if (!made.ok())
            return refuse(QString("%1: %2.").arg(name, made.trouble));
        QVector3D low = made.mesh.vertices.first(), high = low;
        for (const QVector3D &v : made.mesh.vertices)
            for (int axis = 0; axis < 3; ++axis)
                low[axis] = std::min(low[axis], v[axis]), high[axis] = std::max(high[axis], v[axis]);
        const auto list = [](const QVector3D &v) {
            QJsonArray numbers;
            for (int axis = 0; axis < 3; ++axis)
                numbers << QString::number(v[axis], 'g', 5).toDouble();
            return numbers;
        };
        result.insert("made", true);
        result.insert("faces", int(made.mesh.faces.size()));
        result.insert("closed", isClosedMesh(made.mesh));
        result.insert("bounds", QJsonObject{{"min", list(low)}, {"max", list(high)}});
    }
    if (json) {
        print(result);
        return 0;
    }
    print(stdout, QString("%1 is a good recipe.").arg(name));
    if (objects)
        print(stdout, "It needs objects, so it is made only when an object wears it.");
    else
        print(stdout, QString("On its own numbers it makes %1 faces, from %2 to %3.")
                          .arg(result.value("faces").toInt())
                          .arg(QString(QJsonDocument(result.value("bounds")["min"].toArray()).toJson(QJsonDocument::Compact)),
                               QString(QJsonDocument(result.value("bounds")["max"].toArray()).toJson(QJsonDocument::Compact))));
    return 0;
}
