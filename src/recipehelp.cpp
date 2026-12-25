#include "recipe.h"

// What `omablend recipe` says of nodes and formulas, made from their tables.

namespace {
QString takesText(const RecipeField &field) {
    switch (field.takes) {
    case RecipeTakes::Mesh: return "a mesh";
    case RecipeTakes::Meshes: return "a mesh or [mesh, ...]";
    case RecipeTakes::Places: return "places";
    case RecipeTakes::Either: return "a mesh or places";
    case RecipeTakes::Number: return "number";
    case RecipeTakes::Vector: return "[x, y, z]";
    case RecipeTakes::Size: return "number or [x, y, z]";
    case RecipeTakes::Each: return "number for each";
    case RecipeTakes::EachVector: return "[x, y, z] for each";
    case RecipeTakes::EachSize: return "number or [x, y, z] for each";
    case RecipeTakes::Points2: return "[[x, y], ...]";
    case RecipeTakes::Points3: return "[[x, y, z], ...]";
    case RecipeTakes::Flag: return "true or false";
    case RecipeTakes::Word: return QString(field.words).replace(' ', '|');
    case RecipeTakes::Input: return "an input";
    case RecipeTakes::Material: return "a material";
    }
    return {};
}
} // namespace

QString recipeHelp() {
    QStringList lines{
        "A recipe makes a mesh from numbers by a graph of nodes. It is JSON:",
        "",
        "  {\"name\": \"Posts\",",
        "   \"inputs\": {\"count\": {\"value\": 5, \"least\": 1, \"most\": 99, \"whole\": true, \"about\": \"how many\"},",
        "              \"gap\": 0.5, \"ground\": {\"object\": true}},",
        "   \"nodes\": {\"post\": {\"node\": \"cylinder\", \"size\": [0.1, 1, 0.1], \"at\": [0, 0.5, 0]},",
        "             \"row\": {\"node\": \"places\", \"count\": \"count\", \"at\": [\"index * gap\", 0, 0]},",
        "             \"posts\": {\"node\": \"copy\", \"of\": \"post\", \"on\": \"row\", \"turn\": [0, \"random(index) * 360\", 0]}},",
        "   \"result\": \"posts\"}",
        "",
        "Nodes name one another in any order. What they make is a mesh, or places: points with a turn and a size, in an",
        "order, so they are a path too. \"base\" is the mesh of the object that wears it. Everything is in that object's own",
        "space, so leave its scale at 1 for sizes in scene units. Y is up; angles are in degrees.",
        "",
        "\"materials\": {\"Wood\": {\"color\": \"#8a5a3c\", \"roughness\": 0.5}} beside \"nodes\" names what it is made of, for \"paint\" to use.",
        "An object that has a material of that name itself is shown with its own.",
        "",
        "Nodes (a field with no default is needed):"};
    for (const RecipeNodeKind &kind : recipeNodes()) {
        const char *const makes[] = {"a mesh", "places", "a number", "what it is given"};
        lines << QString("  %1: %2. Makes %3.").arg(QLatin1String(kind.name), QLatin1String(kind.about), QLatin1String(makes[kind.makes]));
        for (const RecipeField &field : kind.fields) {
            QString line = QString("      %1: %2; %3").arg(QLatin1String(field.name), takesText(field), QLatin1String(field.about));
            if (field.otherwise && *field.otherwise)
                line += QString("; default %1").arg(QLatin1String(field.otherwise));
            else if (field.otherwise)
                line += "; may be left out";
            lines << line;
        }
        if (*kind.names)
            lines << QString("      \"for each\" formulas can use %1").arg(QString(kind.names).replace(' ', ", "));
    }
    lines << ""
          << "A number can be a formula in quotes, with inputs, \"number\" nodes and, for each place, point or face: index (from"
          << "0), total (how many), t (0 to 1 along them all), x y z (where it is), nx ny nz (the way it faces). It has + - * / % ^,"
          << "< <= > >= == !=, and, or, not, pi, and:";
    for (const FormulaFunction &function : formulaFunctions())
        lines << QString("  %1  %2").arg(QLatin1String(function.name), -7).arg(QLatin1String(function.about));
    return lines.join('\n');
}
