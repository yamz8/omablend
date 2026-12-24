#include "objecttree.h"

#include <algorithm>

#include "backend.h"

void ObjectTree::setScene(Backend *scene) {
    if (scene == m_scene)
        return;
    beginResetModel();
    if (m_scene)
        m_scene->disconnect(this);
    m_scene = scene;
    m_entries.clear();
    m_flat = true;
    endResetModel();
    if (scene) {
        connect(scene, &QAbstractItemModel::rowsAboutToBeInserted, this, [this](const QModelIndex &, int first, int last) {
            if (m_flat)
                beginInsertRows({}, first, last);
        });
        connect(scene, &QAbstractItemModel::rowsInserted, this, [this] {
            if (m_flat)
                endInsertRows();
            m_stale |= !m_flat;
        });
        connect(scene, &QAbstractItemModel::rowsAboutToBeRemoved, this, [this](const QModelIndex &, int first, int last) {
            if (m_flat)
                beginRemoveRows({}, first, last);
        });
        connect(scene, &QAbstractItemModel::rowsRemoved, this, [this] {
            if (m_flat)
                endRemoveRows();
            m_stale |= !m_flat;
        });
        connect(scene, &QAbstractItemModel::modelAboutToBeReset, this, [this] { beginResetModel(); });
        connect(scene, &QAbstractItemModel::modelReset, this, [this] {
            m_flat = m_scene->collections().isEmpty();
            m_entries = m_flat ? QVector<Entry>() : entries();
            place();
            m_stale = false;
            endResetModel();
            updateActive();
        });
        connect(scene, &QAbstractItemModel::dataChanged, this,
                [this](const QModelIndex &first, const QModelIndex &last, const QList<int> &roles) { tell(first.row(), last.row(), roles); });
        connect(scene, &Backend::collectionsChanged, this, [this] { m_stale = true; });
        // Every change to the scene ends with this.
        connect(scene, &Backend::sceneTouched, this, [this] {
            if (m_stale)
                rebuild();
        });
        connect(scene, &Backend::selectionChanged, this, &ObjectTree::updateActive);
        connect(scene, &Backend::selectedChanged, this, &ObjectTree::updateActive);
        connect(scene, &Backend::countChanged, this, &ObjectTree::updateActive);
        rebuild();
    }
    emit sceneChanged();
}

int ObjectTree::rowCount(const QModelIndex &parent) const {
    if (parent.isValid() || !m_scene)
        return 0;
    return m_flat ? m_scene->rowCount() : int(m_entries.size());
}

QHash<int, QByteArray> ObjectTree::roleNames() const {
    return {{Backend::IdRole, "itemId"},         {Backend::NameRole, "itemName"},     {Backend::KindRole, "itemKind"},
            {Backend::SelectedRole, "itemSelected"}, {Backend::ActiveRole, "itemActive"}, {Backend::VisibleRole, "itemVisible"},
            {Backend::ParentRole, "itemParent"},     {DepthRole, "itemDepth"},            {KeyRole, "itemKey"},
            {OpenRole, "itemOpen"},                  {CountRole, "itemCount"},            {WithheldRole, "itemWithheld"}};
}

QVariant ObjectTree::data(const QModelIndex &index, int role) const {
    if (!m_scene || !index.isValid() || index.row() >= rowCount())
        return {};
    const Entry entry = m_flat ? Entry{} : m_entries[index.row()];
    if (m_flat || entry.id >= 0) {
        const int row = m_flat ? index.row() : m_scene->rowOf(entry.id);
        if (row < 0 || row >= m_scene->storedObjects().size())
            return {};
        switch (role) {
        case DepthRole: return entry.depth;
        case KeyRole: return m_scene->storedObjects()[row].collection;
        case OpenRole: return false;
        case CountRole: return 0;
        case WithheldRole: return m_scene->storedObjects()[row].withheld;
        // One that shows as an outline isn't hidden: its eye is open.
        case Backend::VisibleRole: return m_scene->objects()[row].inWindow();
        }
        return m_scene->data(m_scene->index(row), role);
    }
    const Collections &all = m_scene->collections();
    const int row = collectionRow(all, entry.key);
    if (row < 0)
        return {};
    switch (role) {
    case Backend::IdRole: case Backend::ParentRole: return -1;
    case Backend::NameRole: return all[row].name;
    case Backend::KindRole: return "collection";
    case Backend::VisibleRole: return all[row].visible;
    case Backend::SelectedRole: return false;
    case Backend::ActiveRole: return index.row() == m_activeRow;
    case DepthRole: return entry.depth;
    case KeyRole: return entry.key;
    case OpenRole: return !m_closed.contains(entry.key);
    case CountRole: return m_counts.value(entry.key);
    case WithheldRole: return hiddenCollections(all).contains(all[row].parent);
    }
    return {};
}

QVector<ObjectTree::Entry> ObjectTree::entries() const {
    const QVector<SceneObject> &objects = m_scene->storedObjects();
    QHash<QString, QVector<int>> inside;
    for (const SceneObject &object : objects)
        inside[object.collection] << object.id;
    QHash<QString, QVector<const Collection *>> folders;
    for (const Collection &collection : m_scene->collections())
        folders[collection.parent] << &collection;
    for (auto &list : folders)
        std::stable_sort(list.begin(), list.end(), [](const Collection *a, const Collection *b) {
            return a->name.compare(b->name, Qt::CaseInsensitive) < 0;
        });
    QVector<Entry> made;
    made.reserve(objects.size() + m_scene->collections().size());
    const auto add = [&](const auto &self, const QString &key, int depth) -> void {
        for (const Collection *folder : folders.value(key)) {
            made << Entry{-1, folder->key, depth};
            if (!m_closed.contains(folder->key))
                self(self, folder->key, depth + 1);
        }
        for (int id : inside.value(key))
            made << Entry{id, {}, depth};
    };
    add(add, {}, 0);
    return made;
}

// Where each object is in the entries, and how many each folder holds.
void ObjectTree::place() {
    m_places.clear();
    m_counts.clear();
    if (m_flat)
        return;
    m_places.fill(-1, m_scene->storedObjects().size());
    for (int row = 0; row < m_entries.size(); ++row)
        if (m_entries[row].id >= 0)
            m_places[m_scene->rowOf(m_entries[row].id)] = row;
    QHash<QString, QString> parents;
    for (const Collection &collection : m_scene->collections())
        parents.insert(collection.key, collection.parent);
    QHash<QString, int> own;
    for (const SceneObject &object : m_scene->storedObjects())
        ++own[object.collection];
    for (auto it = own.cbegin(); it != own.cend(); ++it)
        for (QString key = it.key(); !key.isEmpty(); key = parents.value(key))
            m_counts[key] += it.value();
}

void ObjectTree::rebuild() {
    m_stale = false;
    const bool flat = m_scene->collections().isEmpty();
    if (flat && m_flat) {
        updateActive();
        return;
    }
    // The rows there are, as entries, to compare with.
    if (m_flat) {
        m_entries.clear();
        for (const SceneObject &object : m_scene->storedObjects())
            m_entries << Entry{object.id, {}, 0};
        m_flat = false;
    }
    const QVector<Entry> next = entries();
    const qsizetype most = std::min(next.size(), m_entries.size());
    qsizetype head = 0, tail = 0;
    while (head < most && next[head] == m_entries[head])
        ++head;
    while (tail < most - head && next[next.size() - 1 - tail] == m_entries[m_entries.size() - 1 - tail])
        ++tail;
    if (const qsizetype gone = m_entries.size() - head - tail; gone > 0) {
        beginRemoveRows({}, int(head), int(head + gone - 1));
        m_entries.remove(head, gone);
        endRemoveRows();
    }
    if (const qsizetype come = next.size() - head - tail; come > 0) {
        beginInsertRows({}, int(head), int(head + come - 1));
        m_entries = next;
        endInsertRows();
    }
    m_flat = flat;
    if (flat)
        m_entries.clear();
    place();
    updateActive();
    if (const int rows = rowCount(); rows > 0)
        emit dataChanged(index(0), index(rows - 1));
}

// Passes on what changed of the Backend's rows, where they are here. What
// the list doesn't show, as where an object is, isn't passed on: a drag of
// many would have it look through them all.
void ObjectTree::tell(int first, int last, const QList<int> &roles) {
    static const QList<int> shown{Backend::NameRole, Backend::KindRole, Backend::SelectedRole, Backend::ActiveRole,
                                  Backend::VisibleRole, Backend::ParentRole};
    if (m_stale || (!roles.isEmpty() && std::none_of(roles.cbegin(), roles.cend(), [](int role) { return shown.contains(role); })))
        return;
    if (m_flat) {
        emit dataChanged(index(first), index(last), roles);
        return;
    }
    int from = -1, to = -1;
    for (int row = first; row <= last; ++row) {
        const int place = m_places.value(row, -1);
        if (place < 0)
            continue;
        if (from >= 0 && place != to + 1) {
            emit dataChanged(index(from), index(to), roles);
            from = -1;
        }
        from = from < 0 ? place : from;
        to = place;
    }
    if (from >= 0)
        emit dataChanged(index(from), index(to), roles);
}

void ObjectTree::updateActive() {
    if (!m_scene || m_stale)
        return;
    const int source = m_scene->rowOf(m_scene->selectedId());
    int active = source;
    if (!m_flat) {
        active = m_places.value(source, -1);
        // In a closed folder: the outermost closed one is what shows.
        if (source >= 0 && active < 0) {
            const Collections &all = m_scene->collections();
            QString closed;
            for (int row = collectionRow(all, m_scene->storedObjects()[source].collection); row >= 0; row = collectionRow(all, all[row].parent))
                if (m_closed.contains(all[row].key))
                    closed = all[row].key;
            for (int row = 0; row < m_entries.size() && active < 0; ++row)
                if (m_entries[row].id < 0 && m_entries[row].key == closed)
                    active = row;
        }
    }
    const int before = std::exchange(m_activeRow, active);
    if (before == active)
        return;
    for (int row : {before, active})
        if (row >= 0 && row < rowCount())
            emit dataChanged(index(row), index(row), {Backend::ActiveRole});
    emit activeRowChanged();
}

void ObjectTree::toggle(const QString &key) {
    if (!m_closed.remove(key))
        m_closed.insert(key);
    if (m_scene)
        rebuild();
}

int ObjectTree::reveal(const QString &key) {
    if (!m_scene)
        return -1;
    const Collections &all = m_scene->collections();
    for (int row = collectionRow(all, key); row >= 0; row = collectionRow(all, all[row].parent))
        m_closed.remove(all[row].key);
    rebuild();
    for (int row = 0; row < m_entries.size(); ++row)
        if (m_entries[row].id < 0 && m_entries[row].key == key)
            return row;
    return -1;
}

void ObjectTree::step(int by) {
    const int rows = rowCount();
    if (!rows)
        return;
    // With none active, down starts at the top and up at the bottom.
    int row = m_activeRow < 0 && by < 0 ? 0 : m_activeRow;
    for (int tries = 0; tries < rows; ++tries) {
        row = (row + by + rows) % rows;
        const int id = m_flat ? m_scene->storedObjects()[row].id : m_entries[row].id;
        if (id >= 0) {
            m_scene->select(id);
            return;
        }
    }
}
