#include "backend.h"

#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "filepicker.h"
#include "gltfexport.h"
#include "meshes.h"
#include "objexport.h"
#include "objimport.h"
#include "scenefile.h"
#include "stlexport.h"

Backend::Backend(QObject *parent) : Backend(nullptr, parent) {}

Backend::Backend(FilePicker *picker, QObject *parent) : QAbstractListModel(parent), m_picker(picker) {
    if (m_picker) {
        connect(m_picker, &FilePicker::chosen, this, &Backend::chosen);
        connect(m_picker, &FilePicker::canceled, this, &Backend::canceled);
        connect(m_picker, &FilePicker::failed, this, &Backend::dialogFailed);
    }
}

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
    case SelectedRole: return m_selected.contains(object.id);
    case MeshRole: return QVariant::fromValue(object.mesh);
    case ActiveRole: return object.id == m_selectedId;
    case VisibleRole: return object.visible;
    case MetallicRole: return object.material.metallic;
    case RoughnessRole: return object.material.roughness;
    case EmissionRole: return object.material.emission;
    case ShadingRole: return shadingName(object.material.shading);
    }
    return {};
}

QHash<int, QByteArray> Backend::roleNames() const {
    return {{IdRole, "itemId"},       {NameRole, "itemName"},         {KindRole, "itemKind"},
            {PositionRole, "itemPosition"}, {RotationRole, "itemRotation"}, {ScaleRole, "itemScale"},
            {ColorRole, "itemColor"}, {SelectedRole, "itemSelected"}, {MeshRole, "itemMesh"},
            {ActiveRole, "itemActive"}, {VisibleRole, "itemVisible"},
            {MetallicRole, "itemMetallic"}, {RoughnessRole, "itemRoughness"}, {EmissionRole, "itemEmission"},
            {ShadingRole, "itemShading"}};
}

QStringList Backend::kinds() const { return meshKinds(); }

QString Backend::fileName() const { return QFileInfo(m_filePath).fileName(); }

QString Backend::error() const {
    const QStringList &a = m_error.args;
    auto arg = [&](int i) { return a.value(i); };
    switch (m_error.kind) {
    case SceneError::None: return {};
    case SceneError::NoFile: return tr("Choose where to save the scene first.");
    case SceneError::ReadFailed: return tr("Could not open %1: %2").arg(arg(0), arg(1));
    case SceneError::NotJson: return tr("%1 is not a scene file: %2").arg(arg(0), arg(1));
    case SceneError::NotAScene: return tr("%1 is not an Omablend scene.").arg(arg(0));
    case SceneError::NewerVersion: return tr("%1 was saved by a newer version of Omablend.").arg(arg(0));
    case SceneError::UnknownKind: return tr("%1: object %2 is a %3, which Omablend doesn't know.").arg(arg(0), arg(1), arg(2));
    case SceneError::BadField: return tr("%1: object %2 has no valid %3.").arg(arg(0), arg(1), arg(2));
    case SceneError::SaveFailed: return tr("Could not save %1: %2").arg(arg(0), arg(1));
    case SceneError::ExportFailed: return tr("Could not export %1: %2").arg(arg(0), arg(1));
    case SceneError::ExportOverScene: return tr("Export to a file other than the scene %1.").arg(arg(0));
    case SceneError::NoDialog: return tr("The desktop's file dialog is not available.");
    case SceneError::DialogFailed: return tr("The desktop's file dialog failed: %1").arg(arg(0));
    case SceneError::ImportTooLarge: return tr("%1 is larger than %2 MB, more than Omablend imports.").arg(arg(0), arg(1));
    case SceneError::ImportNoFaces: return tr("%1 has no faces to import.").arg(arg(0));
    case SceneError::ImportBadIndex: return tr("%1: line %2 names a vertex the file doesn't have.").arg(arg(0), arg(1));
    case SceneError::ImportBadVertex: return tr("%1: line %2 is not a vertex Omablend can read.").arg(arg(0), arg(1));
    case SceneError::ImportBusy: return tr("An import is still under way.");
    }
    return {};
}

QString Backend::notice() const {
    if (m_droppedFaces <= 0)
        return {};
    return tr("%n faces of %1 fold back on themselves and were left out.", "", m_droppedFaces).arg(m_noticeFile);
}

void Backend::setNotice(int droppedFaces, const QString &file) {
    if (droppedFaces == m_droppedFaces && file == m_noticeFile)
        return;
    m_droppedFaces = droppedFaces;
    m_noticeFile = file;
    emit noticeChanged();
}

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
            {"color", object.color},
            {"visible", object.visible},
            {"metallic", object.material.metallic},
            {"roughness", object.material.roughness},
            {"emission", object.material.emission},
            {"shading", shadingName(object.material.shading)}};
}

QVariantMap Backend::selected() const { return get(m_selectedId); }

QList<int> Backend::selectedIds() const {
    QList<int> ids;
    for (const SceneObject &object : m_objects)
        if (m_selected.contains(object.id))
            ids << object.id;
    return ids;
}

QVariantMap Backend::get(int id) const {
    const int row = rowOf(id);
    return row < 0 ? QVariantMap() : toMap(m_objects[row]);
}

void Backend::changed(int row) {
    // The selection is fitted to a changed mesh before anyone hears of it,
    // so nothing ever reads elements the mesh no longer has.
    const bool edited = m_objects[row].id == editId();
    if (edited)
        trimElements();
    emit dataChanged(index(row), index(row));
    if (m_objects[row].id == m_selectedId)
        emit selectedChanged();
    if (edited)
        emit elementsChanged();
}

// "Cube", then "Cube 2": the first number no object of the kind has.
QString Backend::freshName(const QString &kind) const {
    const QString base = kind.left(1).toUpper() + kind.mid(1);
    QString name = base;
    for (int n = 2; std::any_of(m_objects.cbegin(), m_objects.cend(), [&](const SceneObject &o) { return o.name == name; }); ++n)
        name = QString("%1 %2").arg(base).arg(n);
    return name;
}

void Backend::insert(int row, const SceneObject &object) {
    beginInsertRows({}, row, row);
    m_objects.insert(row, object);
    endInsertRows();
}

// Undo keeps whole scenes. They are small, and a whole scene can't be put
// back subtly wrong the way a list of inverse edits can.
Backend::Snapshot Backend::snapshot() const { return {m_objects, m_selectedId, editId(), m_elementMode, m_elements, m_selected}; }

// Called after a change, with the scene from before it, to make it a step.
void Backend::record(const Snapshot &before) {
    // A notice is about the change before this one.
    setNotice(0, {});
    m_undo << before;
    m_redo.clear();
    emit undoChanged();
    updateDirty();
}

// A drag still open when something else changes the scene becomes its own
// step first, so the two never merge into one.
void Backend::finishDrag() {
    if (m_dragIds.isEmpty())
        return;
    m_dragIds.clear();
    m_materialDrag = false;
    if (m_objects != m_dragStart.objects)
        record(m_dragStart);
}

// Opens a drag of these objects, unless one of the same objects is open
// already; a drag of others is finished first.
void Backend::beginDrag(const QSet<int> &ids, bool material) {
    if (ids == m_dragIds && material == m_materialDrag)
        return;
    finishDrag();
    m_dragIds = ids;
    m_materialDrag = material;
    m_dragStart = snapshot();
}

// Puts every dragged object back as the drag found it, with no step.
void Backend::cancelDrag() {
    if (m_dragIds.isEmpty())
        return;
    const QSet<int> ids = std::exchange(m_dragIds, {});
    m_materialDrag = false;
    const int edited = editId();
    // An extrusion changed the selection with the mesh; it goes back too.
    if (ids.contains(edited) && m_dragStart.editId == edited && m_dragStart.elementMode == m_elementMode)
        m_elements = m_dragStart.elements;
    for (const SceneObject &object : std::as_const(m_dragStart.objects)) {
        const int row = ids.contains(object.id) ? rowOf(object.id) : -1;
        if (row >= 0 && !(m_objects[row] == object)) {
            m_objects[row] = object;
            changed(row);
        }
    }
    if (ids.contains(edited))
        checkElements();
    updateDirty();
}

// Puts the scene back as it was in target with the fewest model changes, so
// the viewport keeps the delegates of objects that stay and only rebuilds
// what came or went. Steps never reorder objects, so what stays is in the
// same order on both sides; anything else falls back to a reset.
void Backend::restore(const Snapshot &target) {
    // In edit mode the elements go back to those the step was made from,
    // when it was made on this mesh in this element mode, before the mesh
    // changes under them.
    if (m_editing)
        m_elements = target.editId == m_selectedId && target.elementMode == m_elementMode ? target.elements : ElementSelection();
    const int countBefore = count();
    QSet<int> present, shown;
    for (const SceneObject &object : m_objects) {
        present.insert(object.id);
        if (object.visible)
            shown.insert(object.id);
    }
    QSet<int> wanted;
    for (const SceneObject &object : target.objects)
        wanted.insert(object.id);

    for (int row = count() - 1; row >= 0; --row) {
        if (!wanted.contains(m_objects[row].id)) {
            beginRemoveRows({}, row, row);
            m_objects.remove(row);
            endRemoveRows();
        }
    }
    QSet<int> restored;
    bool inOrder = true;
    for (int row = 0; row < target.objects.size() && inOrder; ++row) {
        const SceneObject &object = target.objects[row];
        if (row < count() && m_objects[row].id == object.id) {
            if (!(m_objects[row] == object)) {
                m_objects[row] = object;
                changed(row);
            }
        } else if (!present.contains(object.id)) {
            insert(row, object);
            restored.insert(object.id);
        } else {
            inOrder = false;
        }
    }
    if (!inOrder || count() != target.objects.size())
        replaceAll(target.objects);
    if (count() != countBefore)
        emit countChanged();
    leaveEditIfGone();

    // Selection isn't undone, but it follows what the step touched: objects
    // that come back are selected, as they were when they went; otherwise
    // the selection keeps what still exists, or goes back to the step's own
    // if none of it does. In edit mode it stays on the mesh being edited.
    // What the step hides leaves it, as hiding does.
    QSet<int> hidden;
    for (const SceneObject &object : std::as_const(m_objects))
        if (!object.visible && shown.contains(object.id))
            hidden.insert(object.id);
    setSelection(m_selected - hidden, m_selectedId);
    if (m_editing) {
        checkElements();
    } else if (!restored.isEmpty()) {
        setSelection(restored, target.selectedId);
    } else if (m_selected.isEmpty()) {
        setSelection(target.selectedIds - hidden, target.selectedId);
    }
}

void Backend::replaceAll(const QVector<SceneObject> &objects) {
    beginResetModel();
    m_objects = objects;
    trimElements();
    endResetModel();
    leaveEditIfGone();
    pruneSelection();
}

void Backend::updateDirty() {
    const bool dirty = m_objects.size() != m_saved.size()
        || !std::equal(m_objects.cbegin(), m_objects.cend(), m_saved.cbegin(),
                       [](const SceneObject &a, const SceneObject &b) { return a.sameContent(b); });
    if (dirty == m_dirty)
        return;
    m_dirty = dirty;
    emit dirtyChanged();
}

void Backend::setFilePath(const QString &path) {
    const QString absolute = path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath();
    if (absolute == m_filePath)
        return;
    m_filePath = absolute;
    emit fileChanged();
}

void Backend::setError(SceneError::Kind kind, const QStringList &args) {
    m_error = {kind, args};
    emit errorChanged();
    // An error says what matters now; an older notice would come back
    // once it clears, about something long past.
    setNotice(0, {});
}

void Backend::clearError() {
    if (m_error.kind == SceneError::None)
        return;
    m_error = {};
    emit errorChanged();
}

int Backend::add(const QString &kind, const QVector3D &position) {
    if (!meshKinds().contains(kind))
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    SceneObject object;
    object.id = m_nextId++;
    object.kind = kind;
    object.position = position;
    object.name = freshName(kind);
    object.mesh = makePrimitive(kind);
    insert(count(), object);
    emit countChanged();
    record(before);
    select(object.id);
    return object.id;
}

int Backend::duplicate(int id) {
    const int row = rowOf(id);
    if (row < 0)
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    SceneObject object = m_objects[rowOf(id)];
    object.id = m_nextId++;
    object.name = freshName(object.kind);
    object.position += QVector3D(0.5f, 0, 0.5f);
    insert(count(), object);
    emit countChanged();
    record(before);
    select(object.id);
    return object.id;
}

void Backend::remove(int id) {
    if (rowOf(id) < 0)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    const int row = rowOf(id);
    beginRemoveRows({}, row, row);
    m_objects.remove(row);
    endRemoveRows();
    emit countChanged();
    leaveEditIfGone();
    record(before);
    pruneSelection();
}

void Backend::rename(int id, const QString &name) {
    const int row = rowOf(id);
    if (row < 0 || name.trimmed().isEmpty() || m_objects[row].name == name.trimmed())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].name = name.trimmed();
    changed(row);
    record(before);
}

void Backend::setColor(int id, const QColor &color) {
    // Kept as RGB, so a colour picked as HSL compares equal to the same
    // colour read back from a file.
    const QColor rgb = color.toRgb();
    const int row = rowOf(id);
    if (row < 0 || !color.isValid() || m_objects[row].color == rgb)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].color = rgb;
    changed(row);
    record(before);
}

QList<int> Backend::duplicateSelected() {
    const QList<int> ids = selectedIds();
    if (ids.isEmpty())
        return {};
    finishDrag();
    const Snapshot before = snapshot();
    QList<int> copies;
    int active = -1;
    for (int id : ids) {
        SceneObject object = m_objects[rowOf(id)];
        object.id = m_nextId++;
        object.name = freshName(object.kind);
        object.position += QVector3D(0.5f, 0, 0.5f);
        insert(count(), object);
        copies << object.id;
        if (id == m_selectedId)
            active = object.id;
    }
    emit countChanged();
    record(before);
    setSelection(QSet<int>(copies.cbegin(), copies.cend()), active);
    return copies;
}

void Backend::removeSelected() {
    if (m_selected.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row = count() - 1; row >= 0; --row) {
        if (m_selected.contains(m_objects[row].id)) {
            beginRemoveRows({}, row, row);
            m_objects.remove(row);
            endRemoveRows();
        }
    }
    emit countChanged();
    leaveEditIfGone();
    record(before);
    pruneSelection();
}

void Backend::setColors(const QList<int> &ids, const QColor &color) {
    const QColor rgb = color.toRgb();
    if (!color.isValid())
        return;
    QList<int> rows;
    for (int id : ids)
        if (const int row = rowOf(id); row >= 0 && m_objects[row].color != rgb && !rows.contains(row))
            rows << row;
    if (rows.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row].color = rgb;
        changed(row);
    }
    record(before);
}

namespace {
// The material with field set to value, held to the field's range, or
// false for a field that isn't one or a value that isn't a number.
bool withField(SurfaceMaterial material, const QString &field, const QVariant &value, SurfaceMaterial *out) {
    if (field == "shading") {
        if (!shadingFromName(value.toString(), &material.shading))
            return false;
    } else {
        bool ok = false;
        const double number = value.toDouble(&ok);
        if (!ok || !std::isfinite(number))
            return false;
        if (field == "metallic")
            material.metallic = float(std::clamp(number, 0.0, 1.0));
        else if (field == "roughness")
            material.roughness = float(std::clamp(number, 0.0, 1.0));
        else if (field == "emission")
            material.emission = float(std::clamp(number, 0.0, double(SurfaceMaterial::maxEmission)));
        else
            return false;
    }
    *out = material;
    return true;
}
} // namespace

void Backend::setMaterial(const QList<int> &ids, const QString &field, double value) {
    applyMaterial(ids, field, value, false);
}

void Backend::setShading(const QList<int> &ids, const QString &shading) { applyMaterial(ids, "shading", shading, false); }

void Backend::previewMaterial(const QList<int> &ids, const QString &field, double value) {
    applyMaterial(ids, field, value, true);
}

void Backend::commitMaterial() {
    if (m_materialDrag)
        finishDrag();
}

void Backend::cancelMaterial() {
    if (m_materialDrag)
        cancelDrag();
}

// One field of every listed object's material: as a step of its own, or
// as part of a slider's drag, which a transform still open ends first.
void Backend::applyMaterial(const QList<int> &ids, const QString &field, const QVariant &value, bool preview) {
    QList<int> rows;
    QSet<int> present;
    QVector<SurfaceMaterial> materials;
    for (int id : ids) {
        const int row = rowOf(id);
        SurfaceMaterial changed;
        if (row < 0 || present.contains(id) || !withField(m_objects[row].material, field, value, &changed))
            continue;
        present.insert(id);
        if (changed == m_objects[row].material)
            continue;
        rows << row;
        materials << changed;
    }
    if (preview) {
        if (present.isEmpty())
            return;
        beginDrag(present, true);
    } else {
        if (rows.isEmpty())
            return;
        finishDrag();
    }
    const Snapshot before = preview ? Snapshot() : snapshot();
    for (qsizetype i = 0; i < rows.size(); ++i) {
        m_objects[rows[i]].material = materials[i];
        changed(rows[i]);
    }
    if (preview)
        updateDirty();
    else
        record(before);
}

void Backend::setVisible(int id, bool visible) {
    const int row = rowOf(id);
    if (row < 0 || m_objects[row].visible == visible)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].visible = visible;
    changed(row);
    record(before);
    if (!visible && m_selected.contains(id))
        setSelection(m_selected - QSet<int>{id}, m_selectedId);
}

void Backend::hideSelected() {
    QList<int> rows;
    for (int row = 0; row < count(); ++row)
        if (m_selected.contains(m_objects[row].id) && m_objects[row].visible)
            rows << row;
    if (rows.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row].visible = false;
        changed(row);
    }
    record(before);
    select(-1);
}

void Backend::showAll() {
    QList<int> rows;
    for (int row = 0; row < count(); ++row)
        if (!m_objects[row].visible)
            rows << row;
    if (rows.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row].visible = true;
        changed(row);
    }
    record(before);
}

void Backend::setTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    finishDrag();
    const SceneObject &current = m_objects.at(row);
    if (current.position == position && current.rotation == rotation && current.scale == scale)
        return;
    // The snapshot shares the list until it is written to, so the object is
    // only taken for writing after it, which gives the list its own copy.
    const Snapshot before = snapshot();
    SceneObject &object = m_objects[row];
    object.position = position;
    object.rotation = rotation;
    object.scale = scale;
    changed(row);
    record(before);
}

void Backend::previewTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    previewTransforms({{id, position, rotation, scale}});
}

void Backend::previewTransforms(const QVector<ObjectPlacement> &placements) {
    QSet<int> ids;
    for (const ObjectPlacement &placement : placements)
        if (rowOf(placement.id) >= 0)
            ids.insert(placement.id);
    if (ids.isEmpty())
        return;
    beginDrag(ids);
    bool moved = false;
    for (const ObjectPlacement &placement : placements) {
        const int row = rowOf(placement.id);
        if (row < 0)
            continue;
        SceneObject &object = m_objects[row];
        if (object.position == placement.position && object.rotation == placement.rotation && object.scale == placement.scale)
            continue;
        object.position = placement.position;
        object.rotation = placement.rotation;
        object.scale = placement.scale;
        changed(row);
        moved = true;
    }
    if (moved)
        updateDirty();
}

void Backend::commitTransform(int id) {
    if (m_dragIds.contains(id))
        finishDrag();
}

void Backend::cancelTransform(int id) {
    if (m_dragIds.contains(id))
        cancelDrag();
}

void Backend::commitTransforms() { finishDrag(); }

void Backend::cancelTransforms() { cancelDrag(); }

void Backend::select(int id) { setSelection(id >= 0 ? QSet<int>{id} : QSet<int>(), id); }

// The one place the selection changes. Only objects that exist are kept,
// and the active one is always among them: the one asked for if it is,
// else the first selected in list order, or none.
void Backend::setSelection(const QSet<int> &ids, int active) {
    QSet<int> kept;
    int first = -1;
    for (const SceneObject &object : std::as_const(m_objects)) {
        if (ids.contains(object.id)) {
            kept.insert(object.id);
            if (first < 0)
                first = object.id;
        }
    }
    if (!kept.contains(active))
        active = first;
    if (kept == m_selected && active == m_selectedId)
        return;
    // Edit mode belongs to the active object.
    if (active != m_selectedId)
        setEditing(false);
    const QSet<int> touched = m_selected + kept + QSet<int>{m_selectedId, active};
    const int before = m_selectedId;
    m_selected = kept;
    m_selectedId = active;
    for (int id : touched)
        if (const int row = rowOf(id); row >= 0)
            emit dataChanged(index(row), index(row), {SelectedRole, ActiveRole});
    emit selectionChanged();
    if (active != before)
        emit selectedChanged();
}

// Drops what no longer exists from the selection.
void Backend::pruneSelection() { setSelection(m_selected, m_selectedId); }

void Backend::toggleSelected(int id) {
    if (rowOf(id) < 0)
        return;
    QSet<int> ids = m_selected;
    if (ids.remove(id))
        setSelection(ids, m_selectedId);
    else
        setSelection(ids + QSet<int>{id}, id);
}

void Backend::selectObjects(const QList<int> &ids, bool extend) {
    QSet<int> chosen(ids.cbegin(), ids.cend());
    if (extend)
        chosen += m_selected;
    setSelection(chosen, m_selectedId);
}

void Backend::selectAll() {
    QSet<int> all;
    for (const SceneObject &object : std::as_const(m_objects))
        if (object.visible)
            all.insert(object.id);
    setSelection(all, m_selectedId);
}

void Backend::selectNext() {
    if (count())
        select(m_objects[(rowOf(m_selectedId) + 1) % count()].id);
}

void Backend::selectPrevious() {
    if (count())
        select(m_objects[(qMax(rowOf(m_selectedId), 0) + count() - 1) % count()].id);
}

void Backend::undo() {
    // Undo in the middle of a drag takes back the drag, and only that.
    if (!m_dragIds.isEmpty()) {
        cancelDrag();
        return;
    }
    if (m_undo.isEmpty())
        return;
    // A notice is about the step before; once steps are taken back or
    // redone it says nothing about the scene in front of the user.
    setNotice(0, {});
    m_redo << snapshot();
    const Snapshot target = m_undo.takeLast();
    restore(target);
    emit undoChanged();
    updateDirty();
}

void Backend::redo() {
    if (!m_dragIds.isEmpty() || m_redo.isEmpty())
        return;
    setNotice(0, {});
    m_undo << snapshot();
    const Snapshot target = m_redo.takeLast();
    restore(target);
    emit undoChanged();
    updateDirty();
}

void Backend::newScene() {
    setEditing(false);
    m_dragIds.clear();
    const int countBefore = count();
    const int selectedBefore = m_selectedId;
    beginResetModel();
    m_objects.clear();
    m_selectedId = -1;
    m_selected.clear();
    endResetModel();
    if (countBefore)
        emit countChanged();
    if (selectedBefore >= 0) {
        emit selectionChanged();
        emit selectedChanged();
    }
    m_undo.clear();
    m_redo.clear();
    emit undoChanged();
    m_saved = m_objects;
    updateDirty();
    setFilePath({});
    clearError();
    setNotice(0, {});
}

bool Backend::open(const QString &path) {
    const QString name = QFileInfo(path).fileName();
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(SceneError::ReadFailed, {name.isEmpty() ? path : name, file.errorString()});
        return false;
    }
    const QByteArray data = file.readAll();
    QVector<SceneObject> objects;
    SceneError problem;
    if (!sceneFromJson(data, &objects, &problem)) {
        setError(problem.kind, QStringList{name} + problem.args);
        return false;
    }

    // Ids go on from the running count, so no id ever comes back meaning a
    // different object.
    for (SceneObject &object : objects)
        object.id = m_nextId++;
    setEditing(false);
    m_dragIds.clear();
    const int countBefore = count();
    const int selectedBefore = m_selectedId;
    beginResetModel();
    m_objects = objects;
    m_selectedId = -1;
    m_selected.clear();
    endResetModel();
    if (count() != countBefore)
        emit countChanged();
    if (selectedBefore >= 0) {
        emit selectionChanged();
        emit selectedChanged();
    }
    m_undo.clear();
    m_redo.clear();
    emit undoChanged();
    m_saved = m_objects;
    updateDirty();
    setFilePath(path);
    clearError();
    setNotice(0, {});
    return true;
}

bool Backend::save() {
    if (m_filePath.isEmpty()) {
        setError(SceneError::NoFile);
        return false;
    }
    return saveAs(m_filePath);
}

bool Backend::saveAs(const QString &path) {
    const QByteArray data = sceneToJson(m_objects);
    // Written beside the file and renamed over it, so a failure halfway
    // leaves the last good save; never rewritten in place.
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        const QString name = QFileInfo(path).fileName();
        setError(SceneError::SaveFailed, {name.isEmpty() ? path : name, file.errorString()});
        return false;
    }
    m_saved = m_objects;
    updateDirty();
    setFilePath(path);
    clearError();
    return true;
}

bool Backend::exportObj(const QString &path) {
    const QString name = QFileInfo(path).fileName();
    // A scene whose file has gone has nothing left to overwrite.
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath(); !scene.isEmpty()) {
        for (const QString &target : {path, mtlPathFor(path)}) {
            if (QFileInfo(target).canonicalFilePath() == scene) {
                setError(SceneError::ExportOverScene, {fileName()});
                return false;
            }
        }
    }
    QString detail;
    if (!writeObj(m_objects, path, &detail)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}

bool Backend::exportGltf(const QString &path) { return exportWith(path, writeGlb); }
bool Backend::exportStl(const QString &path) { return exportWith(path, writeStl); }

// One file written by a writer that takes the whole scene, never over the
// scene's own file.
bool Backend::exportWith(const QString &path, SceneWriter write) {
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::ExportOverScene, {fileName()});
        return false;
    }
    QString detail;
    if (!write(m_objects, path, &detail)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}

bool Backend::importObj(const QString &path) { return applyImport(readObj(path)); }

// Reads the file on a thread of its own, so a large one doesn't stop the
// window, and adds what it read once it is done.
void Backend::startImport(const QString &path) {
    setNotice(0, {});
    m_importing = true;
    emit importingChanged();
    auto result = std::make_shared<ObjImport>();
    QThread *thread = QThread::create([path, result] { *result = readObj(path); });
    // Closing the window quits the event loop; the app stays up, windowless,
    // until the thread is done, rather than ending with it still running.
    auto locker = std::make_shared<QEventLoopLocker>();
    connect(thread, &QThread::finished, this, [this, result, locker]() mutable {
        const bool ok = applyImport(*result);
        m_importing = false;
        emit importingChanged();
        emit finished("import", ok);
        locker.reset();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

bool Backend::applyImport(const ObjImport &result) {
    if (!result.ok()) {
        setError(result.error.kind, result.error.args);
        return false;
    }
    addObjects(result.objects);
    clearError();
    // Set once the objects are in, as the step they make clears it.
    setNotice(result.droppedFaces, result.file);
    return true;
}

// Objects from elsewhere, added at the end as one step, the last selected.
void Backend::addObjects(QVector<SceneObject> objects) {
    if (objects.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (SceneObject &object : objects)
        object.id = m_nextId++;
    beginInsertRows({}, count(), count() + int(objects.size()) - 1);
    m_objects += objects;
    endInsertRows();
    emit countChanged();
    record(before);
    select(objects.last().id);
}

// Where a dialog starts: beside the scene, or in Documents for a new one.
QString Backend::dialogFolder() const {
    if (!m_filePath.isEmpty())
        return QFileInfo(m_filePath).absolutePath();
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return QDir(documents).exists() ? documents : QDir::homePath();
}

void Backend::chooseOpen() { choose("open"); }
void Backend::chooseSaveAs() { choose("save"); }
void Backend::chooseExportObj() { m_exportFormat = "obj", choose("export"); }
void Backend::chooseExportGltf() { m_exportFormat = "glb", choose("export"); }
void Backend::chooseExportStl() { m_exportFormat = "stl", choose("export"); }

void Backend::chooseImportObj() {
    // The window waits on an import, so this is only a guard: a second
    // would land its objects in the middle of the first's.
    // The running one finishes for both, so the window's wait ends once.
    if (m_importing) {
        setError(SceneError::ImportBusy);
        return;
    }
    choose("import");
}

void Backend::choose(const QString &action) {
    // A new dialog replaces one still open, which then never answers, so its
    // action finishes here.
    if (!m_pendingAction.isEmpty())
        emit finished(std::exchange(m_pendingAction, QString()), false);
    if (!m_picker) {
        setError(SceneError::NoDialog);
        emit finished(action, false);
        return;
    }
    // Set before asking: a picker that can't ask answers at once.
    m_pendingAction = action;
    const QString base = m_filePath.isEmpty() ? tr("Untitled") : QFileInfo(m_filePath).completeBaseName();
    if (action == "open")
        m_picker->openScene(dialogFolder());
    else if (action == "save")
        m_picker->saveScene(m_filePath.isEmpty() ? QDir(dialogFolder()).filePath(base + ".omablend") : m_filePath);
    else if (action == "import")
        m_picker->importObj(dialogFolder());
    else if (m_exportFormat == "glb")
        m_picker->exportGltf(QDir(dialogFolder()).filePath(base + ".glb"));
    else if (m_exportFormat == "stl")
        m_picker->exportStl(QDir(dialogFolder()).filePath(base + ".stl"));
    else
        m_picker->exportObj(QDir(dialogFolder()).filePath(base + ".obj"));
}

void Backend::chosen(const QUrl &url) {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    QString path = url.toLocalFile();
    // A name typed without an extension gets the one the dialog was for,
    // unless that would land on a file the dialog never asked about.
    const QString extension = action == "save" ? ".omablend" : action == "export" ? "." + m_exportFormat : QString();
    if (!path.isEmpty() && !extension.isEmpty() && QFileInfo(path).suffix().isEmpty()
        && !QFileInfo::exists(path + extension))
        path += extension;
    bool ok = false;
    if (path.isEmpty())
        setError(SceneError::DialogFailed, {url.toString()});
    else if (action == "open")
        ok = open(path);
    else if (action == "save")
        ok = saveAs(path);
    else if (action == "import")
        return startImport(path); // Finishes once the file is read.
    else if (m_exportFormat == "glb")
        ok = exportGltf(path);
    else if (m_exportFormat == "stl")
        ok = exportStl(path);
    else
        ok = exportObj(path);
    emit finished(action, ok);
}

void Backend::canceled() {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    clearError();
    emit finished(action, false);
}

void Backend::dialogFailed(const QString &detail) {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    if (detail.isEmpty())
        setError(SceneError::NoDialog);
    else
        setError(SceneError::DialogFailed, {detail});
    emit finished(action, false);
}

// Edit mode.

QString Backend::elementMode() const {
    switch (m_elementMode) {
    case VertexMode: return "vertex";
    case EdgeMode: return "edge";
    case FaceMode: return "face";
    }
    return {};
}

const SceneObject *Backend::editObject() const {
    const int row = rowOf(editId());
    return row < 0 ? nullptr : &m_objects[row];
}

QSet<int> Backend::coveredVertices() const {
    const SceneObject *object = editObject();
    if (!object)
        return {};
    switch (m_elementMode) {
    case VertexMode: return m_elements.vertices;
    case EdgeMode: return verticesOf(m_elements.edges);
    case FaceMode: return verticesOf(object->mesh, m_elements.faces);
    }
    return {};
}

QSet<MeshEdge> Backend::coveredEdges() const {
    const SceneObject *object = editObject();
    if (!object)
        return {};
    switch (m_elementMode) {
    case VertexMode: return edgesWithin(object->mesh, m_elements.vertices);
    case EdgeMode: return m_elements.edges;
    case FaceMode: return edgesOf(object->mesh, m_elements.faces);
    }
    return {};
}

QSet<int> Backend::coveredFaces() const {
    const SceneObject *object = editObject();
    if (!object)
        return {};
    switch (m_elementMode) {
    case VertexMode: return facesWithin(object->mesh, m_elements.vertices);
    case EdgeMode: return facesWithin(object->mesh, m_elements.edges);
    case FaceMode: return m_elements.faces;
    }
    return {};
}

QVariantMap Backend::editCounts() const {
    const SceneObject *object = editObject();
    if (!object)
        return {};
    return {{"vertices", int(object->mesh.vertices.size())},
            {"edges", int(meshEdges(object->mesh).size())},
            {"faces", int(object->mesh.faces.size())},
            {"selectedVertices", int(coveredVertices().size())},
            {"selectedEdges", int(coveredEdges().size())},
            {"selectedFaces", int(coveredFaces().size())}};
}

// Keeps only elements the edited mesh still has, after anything that may
// have changed it, and tells the window the counts may have moved.
void Backend::checkElements() {
    trimElements();
    emit elementsChanged();
}

void Backend::trimElements() {
    const SceneObject *object = editObject();
    if (!object) {
        m_elements = {};
    } else {
        const int vertices = int(object->mesh.vertices.size()), faces = int(object->mesh.faces.size());
        m_elements.vertices.removeIf([&](int v) { return v >= vertices; });
        m_elements.faces.removeIf([&](int f) { return f >= faces; });
        if (!m_elements.edges.isEmpty()) {
            const QVector<MeshEdge> all = meshEdges(object->mesh);
            const QSet<MeshEdge> existing(all.cbegin(), all.cend());
            m_elements.edges.removeIf([&](const MeshEdge &edge) { return !existing.contains(edge); });
        }
    }
}

// Edit mode ends with its object, or when an undo hides it.
void Backend::leaveEditIfGone() {
    const int row = rowOf(m_selectedId);
    if (m_editing && (row < 0 || !m_objects[row].visible))
        setEditing(false);
}

void Backend::setEditing(bool editing) {
    // A hidden mesh can't be seen to be edited.
    if (editing && (rowOf(m_selectedId) < 0 || !m_objects[rowOf(m_selectedId)].visible))
        editing = false;
    if (editing == m_editing)
        return;
    // A drag belongs to the mode it began in, and one cut short by leaving
    // that mode is taken back rather than kept half done.
    cancelDrag();
    m_editing = editing;
    m_elements = {};
    emit editingChanged();
    emit elementsChanged();
}

void Backend::setElementMode(const QString &mode) {
    const ElementMode to = mode == "edge" ? EdgeMode : mode == "face" ? FaceMode : mode == "vertex" ? VertexMode : m_elementMode;
    if (to == m_elementMode)
        return;
    // What was selected carries over as what it covers: faces become their
    // edges and vertices, and vertices the edges and faces they close.
    ElementSelection converted;
    if (to == VertexMode)
        converted.vertices = coveredVertices();
    else if (to == EdgeMode)
        converted.edges = coveredEdges();
    else
        converted.faces = coveredFaces();
    m_elementMode = to;
    m_elements = converted;
    emit elementModeChanged();
    emit elementsChanged();
}

void Backend::setElements(const ElementSelection &elements) {
    m_elements = {};
    if (m_elementMode == VertexMode)
        m_elements.vertices = elements.vertices;
    else if (m_elementMode == EdgeMode)
        m_elements.edges = elements.edges;
    else
        m_elements.faces = elements.faces;
    checkElements();
}

void Backend::selectElement(int index, bool toggle) {
    const SceneObject *object = editObject();
    if (!object)
        return;
    auto flip = [toggle](auto &set, const auto &element) {
        if (!toggle)
            set = {element};
        else if (set.contains(element))
            set.remove(element);
        else
            set.insert(element);
    };
    if (index < 0) {
        if (!toggle && !m_elements.isEmpty()) {
            m_elements = {};
            emit elementsChanged();
        }
        return;
    }
    if (m_elementMode == VertexMode && index < object->mesh.vertices.size()) {
        flip(m_elements.vertices, index);
    } else if (m_elementMode == FaceMode && index < object->mesh.faces.size()) {
        flip(m_elements.faces, index);
    } else if (m_elementMode == EdgeMode) {
        const QVector<MeshEdge> edges = meshEdges(object->mesh);
        if (index >= edges.size())
            return;
        flip(m_elements.edges, edges[index]);
    } else {
        return;
    }
    emit elementsChanged();
}

void Backend::selectAllElements() {
    const SceneObject *object = editObject();
    if (!object)
        return;
    ElementSelection all;
    if (m_elementMode == VertexMode) {
        for (int v = 0; v < object->mesh.vertices.size(); ++v)
            all.vertices.insert(v);
    } else if (m_elementMode == EdgeMode) {
        const QVector<MeshEdge> edges = meshEdges(object->mesh);
        all.edges = QSet<MeshEdge>(edges.cbegin(), edges.cend());
    } else {
        for (int f = 0; f < object->mesh.faces.size(); ++f)
            all.faces.insert(f);
    }
    m_elements = all;
    emit elementsChanged();
}

void Backend::clearElements() {
    if (m_elements.isEmpty())
        return;
    m_elements = {};
    emit elementsChanged();
}

// A finished change to the edited mesh, as one step, with the selection it
// leaves.
void Backend::setEditedMesh(const PolyMesh &mesh, const ElementSelection &elements) {
    const int row = rowOf(editId());
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].mesh = mesh;
    m_elements = elements;
    changed(row);
    record(before);
}

bool Backend::deleteElements() {
    const SceneObject *object = editObject();
    if (!object || m_elements.isEmpty())
        return false;
    PolyMesh mesh;
    if (m_elementMode == VertexMode)
        mesh = deleteVertices(object->mesh, m_elements.vertices);
    else if (m_elementMode == EdgeMode)
        mesh = deleteEdges(object->mesh, m_elements.edges);
    else
        mesh = deleteFaces(object->mesh, m_elements.faces);
    if (mesh == object->mesh) {
        clearElements();
        return false;
    }
    setEditedMesh(mesh, {});
    return true;
}

bool Backend::subdivideElements() {
    const SceneObject *object = editObject();
    const QSet<int> faces = coveredFaces();
    if (!object || faces.isEmpty())
        return false;
    QSet<int> made;
    const PolyMesh mesh = subdivideFaces(object->mesh, faces, &made);
    ElementSelection elements;
    if (m_elementMode == VertexMode)
        elements.vertices = verticesOf(mesh, made);
    else if (m_elementMode == EdgeMode)
        elements.edges = edgesOf(mesh, made);
    else
        elements.faces = made;
    setEditedMesh(mesh, elements);
    return true;
}

bool Backend::extrude(QVector3D *normal) {
    const SceneObject *object = editObject();
    if (!object)
        return false;
    Extrusion extrusion;
    const QSet<int> faces = coveredFaces();
    if (!faces.isEmpty()) {
        extrusion = extrudeFaces(object->mesh, faces);
    } else if (const QSet<MeshEdge> edges = coveredEdges(); !edges.isEmpty()) {
        extrusion = extrudeEdges(object->mesh, edges);
        if (extrusion.edges.isEmpty())
            return false;
    } else {
        return false;
    }
    const int id = object->id;
    beginDrag({id});
    ElementSelection elements;
    if (m_elementMode == VertexMode)
        elements.vertices = extrusion.vertices;
    else if (m_elementMode == EdgeMode)
        elements.edges = extrusion.faces.isEmpty() ? extrusion.edges : edgesOf(extrusion.mesh, extrusion.faces);
    else
        elements.faces = extrusion.faces;
    const int row = rowOf(id);
    m_objects[row].mesh = extrusion.mesh;
    m_elements = elements;
    changed(row);
    updateDirty();
    if (normal)
        *normal = extrusion.normal;
    return true;
}

void Backend::previewMesh(int id, const PolyMesh &mesh) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    beginDrag({id});
    if (m_objects[row].mesh == mesh)
        return;
    m_objects[row].mesh = mesh;
    changed(row);
    updateDirty();
}
