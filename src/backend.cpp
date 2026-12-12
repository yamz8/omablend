#include "backend.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <utility>

#include "filepicker.h"
#include "meshes.h"
#include "objexport.h"
#include "scenefile.h"

Backend::Backend(QObject *parent) : Backend(nullptr, parent) {}

Backend::Backend(FilePicker *picker, QObject *parent) : QAbstractListModel(parent), m_picker(picker) {
    m_saved = sceneToJson(m_objects);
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
    }
    return {};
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
Backend::Snapshot Backend::snapshot() const { return {m_objects, m_selectedId}; }

// Called after a change, with the scene from before it, to make it a step.
void Backend::record(const Snapshot &before) {
    m_undo << before;
    m_redo.clear();
    emit undoChanged();
    updateDirty();
}

// A drag still open when something else changes the scene becomes its own
// step first, so the two never merge into one.
void Backend::finishDrag() {
    if (m_dragId < 0)
        return;
    m_dragId = -1;
    if (m_objects != m_dragStart.objects)
        record(m_dragStart);
}

// Puts the scene back as it was in target with the fewest model changes, so
// the viewport keeps the delegates of objects that stay and only rebuilds
// what came or went. Steps never reorder objects, so what stays is in the
// same order on both sides; anything else falls back to a reset.
void Backend::restore(const Snapshot &target) {
    const int countBefore = count();
    QSet<int> present;
    for (const SceneObject &object : m_objects)
        present.insert(object.id);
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
    int restored = -1;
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
            restored = object.id;
        } else {
            inOrder = false;
        }
    }
    if (!inOrder || count() != target.objects.size())
        replaceAll(target.objects);
    if (count() != countBefore)
        emit countChanged();

    // Selection isn't undone, but it follows what the step touched: an object
    // that comes back is selected, as it was when it went; otherwise the
    // selection stays, or goes back to the step's own if it no longer exists.
    if (restored >= 0)
        select(restored);
    else if (rowOf(m_selectedId) < 0)
        select(target.selectedId);
}

void Backend::replaceAll(const QVector<SceneObject> &objects) {
    beginResetModel();
    m_objects = objects;
    if (rowOf(m_selectedId) < 0)
        m_selectedId = -1;
    endResetModel();
}

void Backend::updateDirty() {
    const bool dirty = sceneToJson(m_objects) != m_saved;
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
    record(before);
    if (id == m_selectedId)
        select(-1);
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
    const int row = rowOf(id);
    if (row < 0)
        return;
    if (m_dragId != id) {
        finishDrag();
        m_dragId = id;
        m_dragStart = snapshot();
    }
    SceneObject &object = m_objects[row];
    if (object.position == position && object.rotation == rotation && object.scale == scale)
        return;
    object.position = position;
    object.rotation = rotation;
    object.scale = scale;
    changed(row);
    updateDirty();
}

void Backend::commitTransform(int id) {
    if (id == m_dragId)
        finishDrag();
}

void Backend::cancelTransform(int id) {
    if (id != m_dragId)
        return;
    m_dragId = -1;
    const int row = rowOf(id);
    for (const SceneObject &object : std::as_const(m_dragStart.objects)) {
        if (object.id == id && row >= 0 && !(m_objects[row] == object)) {
            m_objects[row] = object;
            changed(row);
        }
    }
    updateDirty();
}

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

void Backend::undo() {
    // Undo in the middle of a drag takes back the drag, and only that.
    if (m_dragId >= 0) {
        cancelTransform(m_dragId);
        return;
    }
    if (m_undo.isEmpty())
        return;
    m_redo << snapshot();
    const Snapshot target = m_undo.takeLast();
    restore(target);
    emit undoChanged();
    updateDirty();
}

void Backend::redo() {
    if (m_dragId >= 0 || m_redo.isEmpty())
        return;
    m_undo << snapshot();
    const Snapshot target = m_redo.takeLast();
    restore(target);
    emit undoChanged();
    updateDirty();
}

void Backend::newScene() {
    m_dragId = -1;
    const int countBefore = count();
    const int selectedBefore = m_selectedId;
    beginResetModel();
    m_objects.clear();
    m_selectedId = -1;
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
    m_saved = sceneToJson(m_objects);
    updateDirty();
    setFilePath({});
    clearError();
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
    m_dragId = -1;
    const int countBefore = count();
    const int selectedBefore = m_selectedId;
    beginResetModel();
    m_objects = objects;
    m_selectedId = -1;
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
    m_saved = sceneToJson(m_objects);
    updateDirty();
    setFilePath(path);
    clearError();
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
    m_saved = data;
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

// Where a dialog starts: beside the scene, or in Documents for a new one.
QString Backend::dialogFolder() const {
    if (!m_filePath.isEmpty())
        return QFileInfo(m_filePath).absolutePath();
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return QDir(documents).exists() ? documents : QDir::homePath();
}

void Backend::chooseOpen() { choose("open"); }
void Backend::chooseSaveAs() { choose("save"); }
void Backend::chooseExportObj() { choose("export"); }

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
    const QString extension = action == "save" ? ".omablend" : action == "export" ? ".obj" : QString();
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
