#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include "recipe.h"

// A recipe as the window draws and changes it: nodes on a board, with lines
// from each to what is made of it. Where a node stands is worked out from what
// it is made of and never kept, so a recipe an agent wrote reads as well as one
// made by hand, and two versions differ only where they do.
namespace recipegraph {

struct Spot {
    QString name;
    int column = 0; // 0 for what is made of nothing, each other past all it is made from.
    int row = 0;
    bool input = false;
};
// Every input that is an object, and "base", where a node uses them, and every
// node. The inputs that are numbers are named in formulas, and get no line.
QVector<Spot> laidOut(const Recipe &recipe);

struct Line {
    QString from, to, field;
    bool number = false; // By a formula that names it, rather than made of it.
};
QVector<Line> lines(const Recipe &recipe);

// What the window shows: {"name", "result", "nodes": [...], "lines": [...],
// "inputs": [...], "columns", "rows"}. Each node has "fields", and each of those
// its "texts", as a person would type them: one, or three for x, y and z.
QVariantMap shown(const Recipe &recipe, const QString &shows);

// The changes a person can make to one. Each gives the recipe changed, or null
// with why it can't be, in the words an agent would be told.
using Changed = std::shared_ptr<const Recipe>;
// A field as typed: a text for each of its numbers. All empty is what it is when
// left out. texts() is what it has now, or is by itself.
QStringList texts(const Recipe &recipe, const QString &node, const QString &field);
Changed withField(const Recipe &recipe, const QString &node, const QString &field, const QStringList &texts, QString *why);
// A new one of a kind, made of `from` where it can be; name says what it is called.
Changed withNode(const Recipe &recipe, const QString &kind, const QString &from, QString *name, QString *why);
// Without it, what was made of it being made of what it was made of.
Changed withoutNode(const Recipe &recipe, const QString &node, QString *why);
// A node or an input called something else, wherever it is named.
Changed renamed(const Recipe &recipe, const QString &from, const QString &to, QString *why);
Changed withResult(const Recipe &recipe, const QString &node, QString *why);
// An input: {"value", "least", "most", "whole", "about"} or {"object": true}.
// What is left out stays as it is; a new one starts at 1 with no limits.
Changed withInput(const Recipe &recipe, const QString &name, const QJsonObject &fields, QString *why);
Changed withoutInput(const Recipe &recipe, const QString &name, QString *why);

// The nodes a field can be made from, without those made of the node itself.
QStringList choices(const Recipe &recipe, const QString &node, const RecipeField &field);
} // namespace recipegraph
