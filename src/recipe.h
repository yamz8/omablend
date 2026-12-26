#pragma once

#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QMatrix4x4>
#include <QString>
#include <QStringList>
#include <QVector>

#include <limits>
#include <memory>

#include "formula.h"
#include "materialparts.h"
#include "meshes.h"

// A recipe makes a shape from a few numbers: a staircase from its steps, a
// fence from its length. It is a graph of nodes, each making something of
// what others made, and an object wears it as a modifier (see modifiers.h)
// with numbers of its own, so the shape can be changed at any time and two
// objects can wear one recipe differently.
//
//   {"name": "Stairs",
//    "inputs": {"steps": {"value": 8, "least": 1, "most": 100, "whole": true},
//               "rise": 0.18, "run": 0.28},
//    "nodes": {
//      "tread": {"node": "cube", "size": [1, 0.04, "run"]},
//      "places": {"node": "places", "count": "steps",
//                 "at": [0, "(index + 1) * rise", "index * run"]},
//      "stairs": {"node": "copy", "of": "tread", "on": "places"}},
//    "result": "stairs"}
//
// It can name materials, "materials": {"Wood": {"color": "#8a5a3c"}}, which a
// "paint" node puts on a shape. An object that wears the recipe and has a
// material of that name itself is shown with its own.
//
// Wherever a node takes a number it takes a formula too (see formula.h),
// which can name the recipe's inputs and its "number" nodes, and, where a
// field is worked out for each place, point or face, what recipeNodes() says
// of that one, such as index, x or ny.
//
// What passes between nodes is either a mesh or places: points in space, each
// with a turn and a size of its own, in an order, so that they are a path as
// well. "base" is the mesh of the object that wears the recipe, as the
// modifiers before it left it.
struct RecipeInput {
    enum Kind { Number, Object };

    QString name;
    Kind kind = Number;
    double value = 0;
    double least = -1e6, most = 1e6;
    bool whole = false;
    QString about;

    // The number as this input takes it: within its limits, whole if it is to be.
    double fitted(double number) const;
    bool operator==(const RecipeInput &other) const {
        return name == other.name && kind == other.kind && value == other.value && least == other.least && most == other.most
            && whole == other.whole && about == other.about;
    }
};

// What a field of a node takes.
enum class RecipeTakes {
    Mesh,    // The name of a node that makes a mesh.
    Meshes,  // One, or a list of them.
    Places,  // The name of a node that makes places.
    Either,  // One that makes either.
    Number,  // A number or a formula, worked out once.
    Vector,  // Three of them.
    Size,    // Three, or one for all three.
    Each,    // A formula worked out for each place, point or face.
    EachVector,
    EachSize,
    Points2, // [[x, y], ...], each a number or a formula.
    Points3,
    Flag,    // true or false.
    Word,    // One of a few words.
    Input,   // The name of an input that is an object.
    Material, // The name of one of its materials.
};

struct RecipeField {
    const char *name;
    RecipeTakes takes;
    const char *otherwise; // What it is when left out, as JSON; null when it is needed, "" when it may be missing.
    const char *about;
    const char *words = ""; // For Word, separated by spaces.
};
struct RecipeNodeKind {
    enum Makes { Mesh, Places, Number, Same }; // Same: what its "of" is.
    const char *name;
    Makes makes;
    const char *about;
    const char *names; // What its Each fields can use besides inputs.
    QVector<RecipeField> fields;
};
// Every kind of node there is. The reader, the messages and the help are all
// made from this.
const QVector<RecipeNodeKind> &recipeNodes();
const RecipeNodeKind *recipeNodeKind(const QString &name);

struct RecipeNode {
    QString name;
    const RecipeNodeKind *kind = nullptr;
    // As it was written, for the file, and ready to be worked out.
    QJsonObject written;
    QHash<QString, QVector<Formula>> numbers;
    QHash<QString, QStringList> links;
};

struct Recipe {
    static constexpr int maxInputs = 64, maxNodes = 256, maxPlaces = 100000;

    QString name, about;
    // What its shapes are made of, for "paint" nodes to name: colours and the
    // rest as an object's material has them (see materialparts.h).
    QVector<MaterialPart> materials;
    QVector<RecipeInput> inputs; // In the order of their names.
    QVector<RecipeNode> nodes;   // Each after all it is made from.
    QString result;

    const RecipeInput *input(const QString &named) const;
    const RecipeNode *node(const QString &named) const;
    // The nodes that make a mesh, any of which an object can show.
    QStringList shapes() const;

    QJsonObject toJson() const;
    // Reads it, or null with why: a sentence naming the node and the field.
    static std::shared_ptr<const Recipe> read(const QJsonValue &value, QString *why);

    bool operator==(const Recipe &other) const { return toJson() == other.toJson(); }
    bool operator!=(const Recipe &other) const { return !(*this == other); }
};

// The nodes and functions there are, in plain text, for `omablend recipe`.
QString recipeHelp();

// What a recipe is given: a number for each input that isn't to be as the
// recipe has it, and for each that is an object, its mesh and where that is in
// the space of the wearer.
struct RecipeObject {
    PolyMesh mesh;
    QMatrix4x4 into;
};
struct RecipeGiven {
    QMap<QString, double> numbers;
    QHash<QString, RecipeObject> objects;
    PolyMesh base;
    // The materials the wearer has, which take the place of the recipe's by name.
    QVector<MaterialPart> parts;
    // How many points and faces its nodes may make in all (see sceneroom.h).
    qint64 room = std::numeric_limits<qint64>::max();
};
struct RecipeMade {
    PolyMesh mesh;
    // The wearer's materials and then those the recipe brought, which the
    // mesh's faces are numbered by.
    QVector<MaterialPart> parts;
    QString trouble; // Why there is none, in plain English, or empty.
    // The trouble is only that there is nothing in it, as in a title of which
    // no letter has come yet.
    bool nothing = false;
    qint64 work = 0; // How much of the room it took, also when it came to nothing.
    bool ok() const { return trouble.isEmpty(); }
};
// The mesh of the node named, or of the recipe's result. Never more than so
// many faces or vertices: one that would be is trouble, said before it is made.
RecipeMade makeRecipe(const Recipe &recipe, const RecipeGiven &given, const QString &shows = {});
