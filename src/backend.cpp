#include "backend.h"

#include "meshes.h"

// The foundation's scene: objects, selection, and transforms work, so the
// viewport and the window have something real to drive. Undo, files, and
// export are declared in backend.h and still to be built.

Backend::Backend(QObject *parent) : QAbstractListModel(parent) {}

int Backend::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : count(); }

QVariant Backend::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= count())
        return {};
    const SceneObject &object = m_objects[index.row()];
    switch (role) {
    case IdRole: return object.id;
    case NameRole: return object.name;
    case KindRole: return object.kind;
    case PositionRole: return object.position;
    case RotationRole: return object.rotation;
    case ScaleRole: return object.scale;
    case ColorRole: return object.color;
    case SelectedRole: return object.id == m_selectedId;
    }
    return {};
}

QHash<int, QByteArray> Backend::roleNames() const {
    return {{IdRole, "itemId"},       {NameRole, "itemName"},         {KindRole, "itemKind"},
            {PositionRole, "itemPosition"}, {RotationRole, "itemRotation"}, {ScaleRole, "itemScale"},
            {ColorRole, "itemColor"}, {SelectedRole, "itemSelected"}};
}

QStringList Backend::kinds() const { return meshKinds(); }

int Backend::rowOf(int id) const {
    for (int row = 0; row < count(); ++row) {
        if (m_objects[row].id == id)
            return row;
    }
    return -1;
}

QVariantMap Backend::toMap(const SceneObject &object) const {
    return {{"id", object.id},
            {"name", object.name},
            {"kind", object.kind},
            {"position", object.position},
            {"rotation", object.rotation},
            {"scale", object.scale},
            {"color", object.color}};
}

QVariantMap Backend::selected() const { return get(m_selectedId); }

QVariantMap Backend::get(int id) const {
    const int row = rowOf(id);
    return row < 0 ? QVariantMap() : toMap(m_objects[row]);
}

void Backend::changed(int row) {
    emit dataChanged(index(row), index(row));
    if (m_objects[row].id == m_selectedId)
        emit selectedChanged();
}

int Backend::add(const QString &kind, const QVector3D &position) {
    if (!meshKinds().contains(kind))
        return -1;
    SceneObject object;
    object.id = m_nextId++;
    object.kind = kind;
    object.position = position;
    // "Cube", then "Cube 2": the first number no object of the kind has.
    const QString base = kind.left(1).toUpper() + kind.mid(1);
    object.name = base;
    for (int n = 2; std::any_of(m_objects.cbegin(), m_objects.cend(), [&](const SceneObject &o) { return o.name == object.name; }); ++n)
        object.name = QString("%1 %2").arg(base).arg(n);

    beginInsertRows({}, count(), count());
    m_objects << object;
    endInsertRows();
    emit countChanged();
    select(object.id);
    return object.id;
}

int Backend::duplicate(int id) {
    const int row = rowOf(id);
    if (row < 0)
        return -1;
    const SceneObject source = m_objects[row];
    const int copy = add(source.kind, source.position + QVector3D(0.5f, 0, 0.5f));
    SceneObject &object = m_objects[rowOf(copy)];
    object.rotation = source.rotation;
    object.scale = source.scale;
    object.color = source.color;
    changed(rowOf(copy));
    return copy;
}

void Backend::remove(int id) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    beginRemoveRows({}, row, row);
    m_objects.remove(row);
    endRemoveRows();
    emit countChanged();
    if (id == m_selectedId)
        select(-1);
}

void Backend::rename(int id, const QString &name) {
    const int row = rowOf(id);
    if (row < 0 || name.trimmed().isEmpty() || m_objects[row].name == name.trimmed())
        return;
    m_objects[row].name = name.trimmed();
    changed(row);
}

void Backend::setColor(int id, const QColor &color) {
    const int row = rowOf(id);
    if (row < 0 || !color.isValid() || m_objects[row].color == color)
        return;
    m_objects[row].color = color;
    changed(row);
}

void Backend::setTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    previewTransform(id, position, rotation, scale);
}

void Backend::previewTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    SceneObject &object = m_objects[row];
    if (object.position == position && object.rotation == rotation && object.scale == scale)
        return;
    object.position = position;
    object.rotation = rotation;
    object.scale = scale;
    changed(row);
}

void Backend::commitTransform(int) {}
void Backend::cancelTransform(int) {}

void Backend::select(int id) {
    if (rowOf(id) < 0)
        id = -1;
    if (id == m_selectedId)
        return;
    const int before = rowOf(m_selectedId);
    m_selectedId = id;
    if (before >= 0)
        emit dataChanged(index(before), index(before), {SelectedRole});
    if (const int row = rowOf(id); row >= 0)
        emit dataChanged(index(row), index(row), {SelectedRole});
    emit selectionChanged();
    emit selectedChanged();
}

void Backend::selectNext() {
    if (count())
        select(m_objects[(rowOf(m_selectedId) + 1) % count()].id);
}

void Backend::selectPrevious() {
    if (count())
        select(m_objects[(qMax(rowOf(m_selectedId), 0) + count() - 1) % count()].id);
}

void Backend::undo() {}
void Backend::redo() {}

void Backend::newScene() {
    beginResetModel();
    m_objects.clear();
    m_selectedId = -1;
    endResetModel();
    emit countChanged();
    emit selectionChanged();
    emit selectedChanged();
}

bool Backend::open(const QString &) { return false; }
bool Backend::save() { return false; }
bool Backend::saveAs(const QString &) { return false; }
bool Backend::exportObj(const QString &) { return false; }
void Backend::chooseOpen() {}
void Backend::chooseSaveAs() {}
void Backend::chooseExportObj() {}
