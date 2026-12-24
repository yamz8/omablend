#include "collections.h"

#include <algorithm>

#include "backend.h"
#include "sceneindex.h"

int collectionRow(const Collections &collections, const QString &key) {
    if (key.isEmpty())
        return -1;
    const auto found = std::find_if(collections.cbegin(), collections.cend(), [&](const Collection &c) { return c.key == key; });
    return found == collections.cend() ? -1 : int(found - collections.cbegin());
}

QSet<QString> collectionTree(const Collections &collections, const QString &key) {
    QSet<QString> tree;
    if (collectionRow(collections, key) < 0)
        return tree;
    tree << key;
    // One may stand before the one it is in, so until nothing is added.
    for (qsizetype before = 0; before != tree.size();) {
        before = tree.size();
        for (const Collection &collection : collections)
            if (tree.contains(collection.parent))
                tree << collection.key;
    }
    return tree;
}

QSet<QString> hiddenCollections(const Collections &collections) {
    QSet<QString> hidden;
    for (const Collection &collection : collections)
        if (!collection.visible && !hidden.contains(collection.key))
            hidden += collectionTree(collections, collection.key);
    return hidden;
}

QString collectionPath(const Collections &collections, const QString &key) {
    QStringList names;
    for (int row = collectionRow(collections, key); row >= 0 && names.size() < collections.size();
         row = collectionRow(collections, collections[row].parent))
        names.prepend(collections[row].name);
    return names.join(" / ");
}

QString freeCollectionName(const Collections &collections, const QString &base, const QString &parent, const QString &except) {
    QSet<QString> taken;
    for (const Collection &collection : collections)
        if (collection.parent == parent && collection.key != except)
            taken << collection.name;
    QString name = base;
    for (int number = 2; taken.contains(name); ++number)
        name = base + ' ' + QString::number(number);
    return name;
}

QVector<int> withhold(QVector<SceneObject> *objects, const Collections &collections) {
    QSet<QString> known;
    for (const Collection &collection : collections)
        known << collection.key;
    const QSet<QString> hidden = hiddenCollections(collections);
    QVector<int> rows;
    // Written to only where it differs, as the list is shared with undo's.
    for (int row = 0; row < objects->size(); ++row) {
        const SceneObject &object = std::as_const(*objects)[row];
        const bool lost = !object.collection.isEmpty() && !known.contains(object.collection);
        const bool withheld = !lost && hidden.contains(object.collection);
        if (lost)
            (*objects)[row].collection.clear();
        if (std::as_const(*objects)[row].withheld == withheld)
            continue;
        (*objects)[row].withheld = withheld;
        rows << row;
    }
    return rows;
}

QJsonArray collectionsToJson(const Collections &collections) {
    QJsonArray list;
    for (const Collection &collection : collections) {
        QJsonObject entry = collection.extra;
        entry.insert("id", collection.key);
        entry.insert("name", collection.name);
        if (!collection.parent.isEmpty())
            entry.insert("parent", collection.parent);
        if (!collection.visible)
            entry.insert("visible", false);
        list << entry;
    }
    return list;
}

bool collectionsFromJson(const QJsonValue &value, Collections *collections, int *number, QString *field) {
    collections->clear();
    *number = 0;
    *field = "collections";
    if (!value.isArray())
        return false;
    QSet<QString> keys;
    for (const QJsonValue &item : value.toArray()) {
        ++*number;
        QJsonObject entry = item.toObject();
        Collection collection;
        collection.key = entry.take("id").toString();
        *field = "id";
        if (!isId(collection.key) || keys.contains(collection.key))
            return false;
        keys << collection.key;
        collection.name = entry.take("name").toString().trimmed();
        *field = "name";
        if (collection.name.isEmpty())
            return false;
        const QJsonValue parent = entry.take("parent"), visible = entry.take("visible");
        *field = "parent";
        if (!parent.isUndefined() && !isId(parent.toString()))
            return false;
        collection.parent = parent.toString();
        *field = "visible";
        if (!visible.isUndefined() && !visible.isBool())
            return false;
        collection.visible = visible.toBool(true);
        collection.extra = entry;
        *collections << collection;
    }
    // Each in one that is there, and none in itself.
    *field = "parent";
    for (*number = 1; *number <= collections->size(); ++*number) {
        QString up = collections->at(*number - 1).parent;
        for (qsizetype steps = 0; !up.isEmpty(); ++steps) {
            const int row = collectionRow(*collections, up);
            if (row < 0 || steps >= collections->size())
                return false;
            up = collections->at(row).parent;
        }
    }
    return true;
}
