#include "builtinrecipes.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>

#include "recipe.h"

namespace {
const QMap<QString, std::shared_ptr<const Recipe>> &all() {
    static const QMap<QString, std::shared_ptr<const Recipe>> recipes = [] {
        QMap<QString, std::shared_ptr<const Recipe>> read;
        for (const QFileInfo &found : QDir(":/recipes").entryInfoList({"*.json"})) {
            const QString name = found.completeBaseName();
            QFile file(found.filePath());
            QString why;
            if (!file.open(QIODevice::ReadOnly))
                continue;
            if (const auto recipe = Recipe::read(QJsonDocument::fromJson(file.readAll()).object(), &why))
                read.insert(name, recipe);
            else
                qWarning("recipe %s: %s", qPrintable(name), qPrintable(why));
        }
        return read;
    }();
    return recipes;
}
} // namespace

QStringList builtinrecipes::names() { return all().keys(); }

std::shared_ptr<const Recipe> builtinrecipes::named(const QString &name) {
    return all().value(name.startsWith("builtin:") ? name.mid(8) : name);
}
