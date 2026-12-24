// The Backend's collections: see collections.h.

#include <algorithm>

#include "backend.h"
#include "sceneindex.h"

// Puts these in place of the scene's, and hides or shows what they do. The
// caller says so to the views, by updateDirty().
void Backend::restoreCollections(const Collections &collections) {
    const bool changed = collections != m_collections;
    m_collections = collections;
    // Objects may have come back from an undo as they were, too.
    if (!withhold(&m_objects, m_collections).isEmpty())
        m_shownValid = false;
    const bool any = !hiddenCollections(m_collections).isEmpty();
    if (std::exchange(m_anyWithheld, any) != any)
        m_shownValid = false;
    if (changed)
        emit collectionsChanged();
}

void Backend::setCollections(const Collections &collections) {
    if (collections == m_collections)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    QSet<int> seen;
    for (const SceneObject &object : objects())
        if (object.visible)
            seen << object.id;
    restoreCollections(collections);
    // What is hidden leaves the selection, as when it is hidden itself.
    QSet<int> gone;
    for (const SceneObject &object : objects())
        if (!object.visible && seen.contains(object.id))
            gone << object.id;
    record(before);
    if (m_selected.intersects(gone))
        setSelection(m_selected - gone, m_selectedId);
}

QVariantList Backend::collectionList() const {
    QHash<QString, int> objects;
    for (const SceneObject &object : std::as_const(m_objects))
        if (!object.collection.isEmpty())
            ++objects[object.collection];
    const QSet<QString> hidden = hiddenCollections(m_collections);
    QVariantList list;
    const auto add = [&](const auto &self, const QString &parent, int depth) -> void {
        QVector<Collection> here;
        for (const Collection &collection : m_collections)
            if (collection.parent == parent)
                here << collection;
        std::stable_sort(here.begin(), here.end(), [](const Collection &a, const Collection &b) {
            return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
        });
        for (const Collection &collection : std::as_const(here)) {
            list << QVariantMap{{"key", collection.key},          {"name", collection.name},
                                {"depth", depth},                 {"visible", collection.visible},
                                {"shown", !hidden.contains(collection.key)}, {"objects", objects.value(collection.key)}};
            self(self, collection.key, depth + 1);
        }
    };
    add(add, {}, 0);
    return list;
}

QString Backend::addCollection(const QString &name, const QString &parent) {
    if (!parent.isEmpty() && collectionRow(m_collections, parent) < 0)
        return {};
    Collections next = m_collections;
    Collection made;
    made.key = freshId();
    made.parent = parent;
    made.name = freeCollectionName(next, name.trimmed().isEmpty() ? tr("Collection") : name.trimmed(), parent);
    next << made;
    setCollections(next);
    return made.key;
}

void Backend::renameCollection(const QString &key, const QString &name) {
    const int row = collectionRow(m_collections, key);
    if (row < 0 || name.trimmed().isEmpty())
        return;
    Collections next = m_collections;
    next[row].name = freeCollectionName(next, name.trimmed(), next[row].parent, key);
    setCollections(next);
}

void Backend::setCollectionVisible(const QString &key, bool visible) {
    const int row = collectionRow(m_collections, key);
    if (row < 0)
        return;
    Collections next = m_collections;
    next[row].visible = visible;
    setCollections(next);
}

bool Backend::moveCollection(const QString &key, const QString &parent) {
    const int row = collectionRow(m_collections, key);
    if (row < 0 || (!parent.isEmpty() && collectionRow(m_collections, parent) < 0)
        || collectionTree(m_collections, key).contains(parent))
        return false;
    Collections next = m_collections;
    if (next[row].parent != parent) {
        next[row].name = freeCollectionName(next, next[row].name, parent, key);
        next[row].parent = parent;
    }
    setCollections(next);
    return true;
}

void Backend::removeCollection(const QString &key, bool objects) {
    const int row = collectionRow(m_collections, key);
    if (row < 0)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    const QSet<QString> tree = objects ? collectionTree(m_collections, key) : QSet<QString>{key};
    const QString up = m_collections[row].parent;
    const QList<int> inside = objects ? collectionObjects(key) : QList<int>();
    Snapshot target = before;
    target.collections.removeIf([&](const Collection &collection) { return tree.contains(collection.key); });
    for (Collection &collection : target.collections)
        if (tree.contains(collection.parent)) {
            collection.name = freeCollectionName(target.collections, collection.name, up, collection.key);
            collection.parent = up;
        }
    if (objects) {
        // What stays stays where it is, linked to its nearest ancestor that
        // stays too, or to none, as when objects are removed by hand.
        const QSet<int> gone(inside.cbegin(), inside.cend());
        QHash<int, int> parents;
        for (const SceneObject &object : std::as_const(target.objects))
            parents.insert(object.id, object.parent);
        target.objects.removeIf([&](const SceneObject &object) { return gone.contains(object.id); });
        for (SceneObject &object : target.objects)
            while (gone.contains(object.parent))
                object.parent = parents.value(object.parent);
        target.selectedIds -= gone;
    } else {
        for (SceneObject &object : target.objects)
            if (object.collection == key)
                object.collection = up;
    }
    restore(target);
    record(before);
}

void Backend::setCollection(const QList<int> &ids, const QString &key) {
    if (!key.isEmpty() && collectionRow(m_collections, key) < 0)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    Snapshot target = before;
    bool any = false;
    for (int id : ids)
        if (const int row = rowOf(id); row >= 0 && std::as_const(target.objects)[row].collection != key) {
            target.objects[row].collection = key;
            any = true;
        }
    if (!any)
        return;
    restore(target);
    record(before);
    emit collectionsChanged();
}

QList<int> Backend::collectionObjects(const QString &key) const {
    const QSet<QString> tree = collectionTree(m_collections, key);
    QList<int> ids;
    for (const SceneObject &object : std::as_const(m_objects))
        if (tree.contains(object.collection))
            ids << object.id;
    return ids;
}

void Backend::selectCollection(const QString &key, bool add) {
    if (m_editing)
        return;
    QSet<int> ids;
    int first = -1;
    for (int id : collectionObjects(key))
        if (objects()[rowOf(id)].visible) {
            ids << id;
            first = first < 0 ? id : first;
        }
    if (!ids.isEmpty())
        setSelection(add ? m_selected + ids : ids, add && m_selectedId >= 0 ? m_selectedId : first);
}

QString Backend::collectSelected(const QString &name) {
    const QList<int> ids = selectedIds();
    if (ids.isEmpty())
        return {};
    finishDrag();
    const Snapshot before = snapshot();
    QString parent = m_objects[rowOf(ids.first())].collection;
    for (int id : ids)
        if (m_objects[rowOf(id)].collection != parent)
            parent.clear();
    Snapshot target = before;
    Collection made;
    made.key = freshId();
    made.parent = parent;
    made.name = freeCollectionName(m_collections, name.trimmed().isEmpty() ? tr("Collection") : name.trimmed(), parent);
    target.collections << made;
    for (int id : ids)
        target.objects[rowOf(id)].collection = made.key;
    restore(target);
    record(before);
    return made.key;
}
