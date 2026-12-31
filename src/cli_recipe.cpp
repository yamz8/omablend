#include "agentcommands.h"
#include "cli.h"

#include <QCommandLineParser>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "builtinrecipes.h"
#include "describe.h"
#include "meshshape.h"
#include "sceneroom.h"
#include "recipe.h"

// omablend recipe: the recipes there are, the nodes they are made of, one of
// them whole, and a check of one in a file. See recipe.h.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

const char howToWear[] = "\nPut one on an object: {\"op\": \"add\", \"kind\": \"cube\", \"name\": \"Stairs\", \"modifiers\": [{\"type\": \"recipe\", "
                         "\"recipe\": \"builtin:stairs\", \"inputs\": {\"steps\": 14}}]}";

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
        "With nothing named, lists the recipes Omablend comes with. With the names of some, says what their inputs are, and with "
        "--whole prints one as it is written, to start your own from. With a .json file, checks the recipe in it and says what it makes. --nodes lists every node, "
        "field and function a recipe can have.");
    parser.addHelpOption();
    parser.addPositionalArgument("recipe", "Shapes made from numbers", "recipe");
    parser.addPositionalArgument("name", "Some of Omablend's own, or a .json file", "[<name>...|<file.json>]");
    parser.addOption({"whole", "Print a recipe as it is written, with its nodes"});
    parser.addOption({"nodes", "List every node, its fields, and the functions of formulas"});
    parser.addOption({"json", "Print the result as JSON"});
    int failed = 0;
    if (!takeCommandArguments(parser, arguments, &failed))
        return failed;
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
    QStringList wanted = parser.positionalArguments().mid(1);
    const QString name = wanted.value(0);
    for (QString &one : wanted)
        if (one.startsWith("builtin:"))
            one = one.mid(8);
    // What some of the built-in ones take, for wearing them.
    if (!json && !parser.isSet("whole") && !wanted.isEmpty()
        && std::all_of(wanted.cbegin(), wanted.cend(), [](const QString &one) { return bool(builtinrecipes::named(one)); })) {
        for (const QString &one : std::as_const(wanted)) {
            const auto recipe = builtinrecipes::named(one);
            print(stdout, "builtin:" + one);
            print(stdout, "    " + recipe->about);
            for (const RecipeInput &input : recipe->inputs)
                print(stdout, inputText(input));
        }
        print(stdout, howToWear);
        return 0;
    }
    if (wanted.size() > 1)
        return refuse("Name one recipe at a time with --json, --whole or a file, or else only Omablend's own: " + builtinrecipes::names().join(", ") + ".");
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
            QStringList inputs;
            for (const RecipeInput &input : recipe->inputs)
                inputs << input.name;
            print(stdout, "    " + recipe->about + " (" + inputs.join(", ") + ")");
        }
        if (json)
            print({{"ok", true}, {"recipes", all}});
        else
            print(stdout, QString("\nWhat their inputs are, for one or several: omablend recipe stairs sofa") + howToWear);
        return 0;
    }
    if (const auto recipe = builtinrecipes::named(wanted.value(0))) {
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
        given.room = sceneRoom;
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
