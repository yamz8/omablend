#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QVector>

struct SceneObject;

// A named group of objects, to find, select, hide, move and export together.
// Collections hang in one another like folders, and an object is in one of
// them (SceneObject::collection) or in none. It says nothing of where an
// object is: that is a parent's to do, which may be in another collection.
struct Collection {
    // Its lasting id, as an object has one (see sceneindex.h).
    QString key;
    QString name;
    // The id of the one it is in, or empty.
    QString parent;
    // A hidden one hides all in it, and in those in it, whatever each says
    // of itself; shown again, each is as it was.
    bool visible = true;
    // Fields of its entry in the file that Omablend doesn't know.
    QJsonObject extra;

    bool operator==(const Collection &o) const {
        return key == o.key && name == o.name && parent == o.parent && visible == o.visible && extra == o.extra;
    }
    bool operator!=(const Collection &o) const { return !(*this == o); }
};
using Collections = QVector<Collection>;

// Its place in the list, or -1.
int collectionRow(const Collections &collections, const QString &key);
// The one with the key and all those in it, at any depth.
QSet<QString> collectionTree(const Collections &collections, const QString &key);
// Those hidden, by themselves or by one they are in.
QSet<QString> hiddenCollections(const Collections &collections);
// "House / Kitchen", or empty for none.
QString collectionPath(const Collections &collections, const QString &key);
// The first name no other in the same one has: "Chairs", then "Chairs 2".
QString freeCollectionName(const Collections &collections, const QString &base, const QString &parent, const QString &except = {});

// Sets SceneObject::withheld by the collections, and says in which rows it
// was otherwise. An object in one that isn't there is taken out of it.
QVector<int> withhold(QVector<SceneObject> *objects, const Collections &collections);

QJsonArray collectionsToJson(const Collections &collections);
// False, with which one (counting from 1) and what of it was wrong, for one
// with no id or name, two with one id, or one that is in itself.
bool collectionsFromJson(const QJsonValue &value, Collections *collections, int *number, QString *field);
