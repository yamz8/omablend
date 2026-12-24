#include "agentcommands.h"

#include <QStringList>
#include <cmath>

#include "backend.h"

namespace {
QString placesOf(const QVector<SceneObject> &objects, const QString &name) {
    QStringList places;
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].name == name)
            places << QString::number(row);
    return places.join(", ");
}

int byName(const QVector<SceneObject> &objects, const QString &name, QString *error) {
    int found = -1, count = 0;
    for (int row = 0; row < objects.size(); ++row) {
        if (objects[row].name != name)
            continue;
        found = row;
        ++count;
    }
    if (count == 1)
        return found;
    // A lasting id, which nothing else begins like but a name that does.
    if (count == 0 && name.startsWith('#'))
        for (int row = 0; row < objects.size(); ++row)
            if (objects[row].key == QStringView(name).mid(1))
                return row;
    if (error)
        *error = count == 0 && name.startsWith('#') ? QString("No object has the id \"%1\".").arg(name.mid(1))
               : count == 0 ? QString("No object is named \"%1\".").arg(name)
                            : QString("%1 objects are named \"%2\" (at %3): name one by its place in the list.")
                                  .arg(count)
                                  .arg(name, placesOf(objects, name));
    return -1;
}

int byPlace(const QVector<SceneObject> &objects, double place, QString *error) {
    if (place == std::floor(place) && place >= 0 && place < objects.size())
        return int(place);
    if (error)
        *error = objects.isEmpty() ? QString("The scene has no objects.")
                                   : QString("No object is at %1: the scene's objects are 0 to %2.")
                                         .arg(place)
                                         .arg(objects.size() - 1);
    return -1;
}
} // namespace

int resolveObject(const QVector<SceneObject> &objects, const QJsonValue &reference, QString *error) {
    if (reference.isDouble())
        return byPlace(objects, reference.toDouble(), error);
    if (reference.isString())
        return byName(objects, reference.toString(), error);
    if (error)
        *error = "An object is named by its place in the list (a whole number) or by its name (a string).";
    return -1;
}

int resolveObject(const QVector<SceneObject> &objects, const QString &reference, QString *error) {
    bool digits = !reference.isEmpty();
    for (const QChar c : reference)
        digits = digits && c.isDigit();
    if (digits)
        return byPlace(objects, reference.toDouble(), error);
    return byName(objects, reference, error);
}
