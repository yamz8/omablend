#pragma once

#include <QString>
#include <QStringList>

#include <memory>

struct Recipe;

// The recipes Omablend comes with, named "builtin:stairs" wherever a recipe
// is asked for. A scene that uses one holds the whole of it, so it stays as it
// is when a later version has another.
namespace builtinrecipes {
// Their short names, without "builtin:", in order.
QStringList names();
// The one named, with or without "builtin:", or null.
std::shared_ptr<const Recipe> named(const QString &name);
}
