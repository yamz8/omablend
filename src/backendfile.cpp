#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <algorithm>

#include "askagent.h"
#include "backend.h"
#include "environment.h"
#include "heldimages.h"
#include "scenediff.h"
#include "scenefile.h"
#include "sceneimage.h"
#include "scenelock.h"

// The Backend and its scene's file: opening and saving, noticing when
// another program (an agent, a text editor, git) changes the file, and
// taking a changed scene in as one step to undo. The rule throughout is that
// nobody's work is lost without being asked: a save never writes over a
// file that changed since it was read, and a changed file never replaces
// edits that aren't saved.

namespace {
// How long the window waits for another program to finish with the file.
constexpr int lockWait = 3000;

QByteArray hashOf(const QByteArray &data) { return QCryptographicHash::hash(data, QCryptographicHash::Sha256); }

// The bytes' hash, or empty for a file that isn't there or can't be read.
QByteArray hashOnDisk(const QString &path) {
    QFile file(path);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
        return {};
    return hash.result();
}

struct ReadScene {
    QVector<SceneObject> objects; // Ids and parents as the reader gives them, from 1.
    RenderSettings render;
    Timing timing;
    Collections collections;
    Rules rules;
    QJsonObject extra;
    int version = 0;
};

bool readScene(const QByteArray &data, const QString &path, ReadScene *scene, SceneError *problem) {
    if (!sceneFromJson(data, &scene->objects, problem, &scene->render, &scene->timing, &scene->extra, &scene->version,
                       &scene->collections, &scene->rules))
        return false;
    // Image paths are held absolute while the scene is open (see
    // environment.h and sceneimage.h).
    const QString folder = QFileInfo(path).absolutePath();
    scene->render.environment.image = EnvironmentFile::resolve(scene->render.environment.image, folder);
    for (SceneObject &object : scene->objects)
        forEachTexture(&object, [&](SceneTexture &texture) { texture = absoluteTexture(texture, folder); });
    return true;
}

// Gives the objects these ids, their parents following them.
void renumber(QVector<SceneObject> *objects, const QVector<int> &ids) {
    for (int row = 0; row < objects->size(); ++row) {
        SceneObject &object = (*objects)[row];
        object.id = ids[row];
        object.parent = object.parent > 0 && object.parent <= ids.size() ? ids[object.parent - 1] : 0;
    }
}
} // namespace

bool Backend::open(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        const QString name = QFileInfo(path).fileName();
        setError(SceneError::ReadFailed, {name.isEmpty() ? path : name, file.errorString()});
        return false;
    }
    return openData(file.readAll(), path);
}

bool Backend::openData(const QByteArray &data, const QString &path) {
    ReadScene scene;
    SceneError problem;
    if (!readScene(data, path, &scene, &problem)) {
        setError(problem.kind, QStringList{QFileInfo(path).fileName()} + problem.args);
        return false;
    }
    // Ids go on from the running count, so no id ever comes back meaning a
    // different object.
    QVector<int> fresh;
    for (int row = 0; row < scene.objects.size(); ++row)
        fresh << m_nextId++;
    renumber(&scene.objects, fresh);
    startScene(scene.objects, scene.render, scene.timing, scene.collections, scene.rules, scene.extra, path);
    m_diskHash = hashOf(data);
    m_diskVersion = scene.version;
    return true;
}

// A scene opened or made new: nothing selected, nothing to undo, at its
// first frame, and saved as it stands.
void Backend::startScene(const QVector<SceneObject> &objects, const RenderSettings &render, const Timing &timing,
                         const Collections &collections, const Rules &rules, const QJsonObject &extra, const QString &path) {
    setEditing(false);
    setPlaying(false);
    ++m_sceneNumber;
    m_dragIds.clear();
    m_pendingDrag = false;
    m_pending.clear();
    const int countBefore = count();
    const int selectedBefore = m_selectedId;
    const int frameBefore = m_frame;
    beginResetModel();
    m_objects = objects;
    giveIds(&m_objects, NewIds::FromPlace);
    setHairRate(&m_objects, timing.fps);
    m_collections = collections;
    m_rules = rules;
    withhold(&m_objects, m_collections);
    m_anyWithheld = !hiddenCollections(m_collections).isEmpty();
    m_index.forget();
    m_selectedId = -1;
    m_selected.clear();
    m_frame = timing.first;
    endResetModel();
    resetAnnounced();
    settleStage();
    emit collectionsChanged();
    emit rulesChanged();
    if (m_frame != frameBefore)
        emit currentFrameChanged();
    if (count() != countBefore)
        emit countChanged();
    if (selectedBefore >= 0) {
        emit selectionChanged();
        emit selectedChanged();
    }
    m_undo.clear();
    m_redo.clear();
    dismissChange();
    emit undoChanged();
    m_extra = extra;
    m_saved = m_objects;
    restoreRender(render);
    m_savedRender = m_render;
    restoreTiming(timing);
    m_savedTiming = m_timing;
    m_savedCollections = m_collections;
    m_savedRules = m_rules;
    updateDirty();
    m_diskHash.clear();
    m_diskVersion = 0;
    m_keptOld.clear();
    setDiskConflict(false);
    setFilePath(path);
    clearError();
    setNotice(0, {});
    emit dragEnded();
}

void Backend::newScene() { startScene({}, RenderSettings::forNewScene(), {}, {}, {}, {}, {}); }

QByteArray Backend::sceneData(const QString &folder, const QHash<QString, QString> &moved) const {
    QByteArray data;
    const SceneSink sink = [&](QByteArrayView piece) {
        data += piece;
        return true;
    };
    sendScene(sink, folder, moved);
    return data;
}

bool Backend::sendScene(const SceneSink &sink, const QString &folder, const QHash<QString, QString> &moved) const {
    QVector<SceneObject> written = m_objects;
    movePaths(&written, moved);
    if (!folder.isEmpty())
        for (SceneObject &object : written)
            forEachTexture(&object, [&](SceneTexture &texture) { texture = relativeTexture(texture, folder); });
    return sendSceneJson(sink, written, m_render, m_timing, folder, m_extra, m_collections, m_rules);
}

bool Backend::changedOnDisk() const {
    if (m_filePath.isEmpty() || m_diskHash.isEmpty())
        return false;
    // A file taken away holds nothing to lose: saving puts it back.
    const QByteArray now = hashOnDisk(m_filePath);
    return !now.isEmpty() && now != m_diskHash;
}

bool Backend::save() {
    if (m_filePath.isEmpty()) {
        setError(SceneError::NoFile);
        return false;
    }
    return writeTo(m_filePath, false);
}

bool Backend::saveAs(const QString &path) { return writeTo(path, true); }

bool Backend::writeTo(const QString &path, bool overwrite) {
    const QString name = QFileInfo(path).fileName();
    const SceneLock lock(path, lockWait);
    if (!lock.held()) {
        setError(SceneError::SceneBusy, {name});
        return false;
    }
    if (!overwrite && changedOnDisk()) {
        setDiskConflict(true);
        setError(SceneError::ChangedOnDisk, {name});
        return false;
    }
    return saveLocked(path);
}

bool Backend::saveLocked(const QString &path) {
    const QString name = QFileInfo(path).fileName();
    // An older Omablend can't open what is written now, so the first save over
    // a file it could leaves that file beside the new one, and nothing is
    // written if it can't. One kept before is never written over.
    m_keptOld.clear();
    const bool over = QFileInfo(path).absoluteFilePath() == m_filePath && m_diskVersion > 0 && m_diskVersion < sceneVersion;
    if (over && QFileInfo::exists(path)) {
        const QFileInfo info(path);
        const QString old = info.dir().filePath(QString("%1.version-%2.omablend").arg(info.completeBaseName()).arg(m_diskVersion));
        if (!QFileInfo::exists(old)) {
            QFile file(path);
            if (!file.copy(old)) {
                setError(SceneError::SaveFailed, {name, file.errorString()});
                return false;
            }
            m_keptOld = old;
        }
    }
    // The images of models imported since the last save go beside the scene.
    QString why;
    const QHash<QString, QString> moved = m_held->settle(m_objects, path, &why);
    if (!why.isEmpty()) {
        setError(SceneError::SaveFailed, {name, why});
        return false;
    }
    // Written beside the file and renamed over it, so a failure halfway
    // leaves the last good save; never rewritten in place.
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto write = [&](QByteArrayView piece) {
        hash.addData(piece);
        return file.write(piece.data(), piece.size()) == piece.size();
    };
    // Image paths are written relative to the folder the scene goes to.
    if (!file.open(QIODevice::WriteOnly) || !sendScene(write, QFileInfo(path).absolutePath(), moved) || !file.commit()) {
        setError(SceneError::SaveFailed, {name.isEmpty() ? path : name, file.errorString()});
        return false;
    }
    m_diskHash = hash.result();
    m_diskVersion = sceneVersion;
    if (!moved.isEmpty())
        followImages(moved);
    markSaved();
    setFilePath(path);
    // The rename put another file in the watched one's place.
    watchFile();
    clearError();
    if (!m_keptOld.isEmpty() && m_fileNotice == FileNotice::None) {
        setNotice(0, QFileInfo(m_keptOld).fileName());
        setFileNotice(FileNotice::KeptOld);
    }
    return true;
}

// The scene here names its images where the save put them. It isn't a step to
// undo: they are the same images.
void Backend::followImages(const QHash<QString, QString> &moved) {
    for (auto it = moved.begin(); it != moved.end(); ++it)
        sceneimage::copied(it.key(), it.value());
    QVector<int> rows;
    for (int row = 0; row < m_objects.size(); ++row) {
        bool names = false;
        forEachTexture(std::as_const(m_objects)[row], [&](const SceneTexture &texture) {
            for (const TexturePicture &picture : texturePictures())
                names = names || moved.contains(texture.*picture.path);
        });
        if (names)
            rows << row;
    }
    movePaths(&m_objects, moved);
    for (int row : std::as_const(rows))
        changed(row);
}

void Backend::markSaved() {
    m_saved = m_objects;
    m_savedRender = m_render;
    m_savedTiming = m_timing;
    m_savedCollections = m_collections;
    m_savedRules = m_rules;
    setDiskConflict(false);
    updateDirty(true);
}

// Watching the file. The folder is watched too: a save by renaming replaces
// the file, which ends the watch on it, and one that was deleted comes back
// as a new one.

void Backend::setWatching(bool watching) {
    if (watching == m_watching)
        return;
    m_watching = watching;
    if (watching) {
        m_diskTimer.setSingleShot(true);
        m_diskTimer.setInterval(60);
        connect(&m_diskTimer, &QTimer::timeout, this, &Backend::checkDisk);
        connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_diskTimer, qOverload<>(&QTimer::start));
        connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_diskTimer, qOverload<>(&QTimer::start));
        connect(this, &Backend::fileChanged, this, &Backend::watchFile);
        // A change that came in the middle of a drag waits for its end.
        connect(this, &Backend::dragEnded, this, [this] {
            if (std::exchange(m_diskWaiting, false))
                m_diskTimer.start();
        });
    } else {
        m_diskTimer.disconnect(this);
        m_watcher.disconnect(&m_diskTimer);
    }
    watchFile();
}

void Backend::watchFile() {
    const QStringList before = m_watcher.files() + m_watcher.directories();
    QStringList wanted;
    if (m_watching && !m_filePath.isEmpty())
        for (const QString &path : {m_filePath, QFileInfo(m_filePath).absolutePath()})
            if (QFileInfo::exists(path))
                wanted << path;
    if (before == wanted)
        return;
    if (!before.isEmpty())
        m_watcher.removePaths(before);
    if (!wanted.isEmpty())
        m_watcher.addPaths(wanted);
}

void Backend::checkDisk() {
    watchFile();
    if (m_filePath.isEmpty())
        return;
    if (!m_dragIds.isEmpty()) {
        m_diskWaiting = true;
        return;
    }
    if (!changedOnDisk()) {
        // Put back as it was, by git or by an undo elsewhere.
        if (m_diskConflict) {
            setDiskConflict(false);
            clearError();
        }
        return;
    }
    if (m_dirty)
        setDiskConflict(true);
    else
        loadFromDisk();
}

void Backend::setDiskConflict(bool conflict) {
    if (conflict == m_diskConflict)
        return;
    m_diskConflict = conflict;
    emit diskConflictChanged();
}

bool Backend::loadFromDisk() {
    const QString name = QFileInfo(m_filePath).fileName();
    QFile file(m_filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        setError(SceneError::ReadFailed, {name, file.errorString()});
        return false;
    }
    const QByteArray data = file.readAll();
    ReadScene scene;
    SceneError problem;
    if (!readScene(data, m_filePath, &scene, &problem)) {
        // The scene in the window stays, and so does the last hash: a save
        // still asks before it writes over what is there.
        setError(problem.kind, QStringList{name} + problem.args);
        return false;
    }
    renumber(&scene.objects, matchingIds(scene.objects));
    m_extra = scene.extra;
    takeScene(scene.objects, scene.render, scene.timing, scene.collections, scene.rules);
    // Written by an agent, or by git or an editor.
    if (!m_change.isEmpty()) {
        m_change.insert("file", true);
        emit changeNoted();
    }
    m_diskHash = hashOf(data);
    m_diskVersion = scene.version;
    markSaved();
    clearError();
    setFileNotice(FileNotice::Reloaded);
    return true;
}

void Backend::keepOverDisk() {
    if (!m_diskConflict)
        return;
    m_diskHash = hashOnDisk(m_filePath);
    setDiskConflict(false);
    clearError();
}

// Each object the file holds is taken for the one here with its lasting id.
// One without an id, or with one nobody here has (the file was from before
// ids, and another program was the first to give it any), is taken for the
// one with the same place, name and kind; failing that, for the first left
// with its name and kind. The selection, edit mode and the undo steps go by id, so
// they then stay on the same things. The rest are new.
QVector<int> Backend::matchingIds(const QVector<SceneObject> &objects) {
    QVector<int> ids(objects.size(), 0);
    QSet<int> used;
    const auto alike = [](const SceneObject &a, const SceneObject &b) { return a.name == b.name && a.kind == b.kind; };
    for (int row = 0; row < objects.size(); ++row) {
        const int id = objects[row].key.isEmpty() ? -1 : withKey(objects[row].key);
        if (id > 0 && !used.contains(id)) {
            ids[row] = id;
            used.insert(id);
        }
    }
    for (int row = 0; row < objects.size() && row < count(); ++row) {
        if (!ids[row] && !used.contains(m_objects[row].id) && alike(objects[row], m_objects[row])) {
            ids[row] = m_objects[row].id;
            used.insert(ids[row]);
        }
    }
    QHash<QPair<QString, QString>, QVector<int>> left;
    for (const SceneObject &object : std::as_const(m_objects))
        if (!used.contains(object.id))
            left[{object.name, object.kind}] << object.id;
    for (int row = 0; row < objects.size(); ++row) {
        if (ids[row])
            continue;
        const auto found = left.find({objects[row].name, objects[row].kind});
        ids[row] = found != left.end() && !found->isEmpty() ? found->takeFirst() : m_nextId++;
    }
    return ids;
}

// What the file left without a lasting id keeps the one it has here: the
// object's, and its mesh's and its material's, unless another object in the
// file has taken that, as two that the file holds apart aren't linked.
void Backend::keepIds(QVector<SceneObject> *objects) const {
    QSet<QString> keys, meshes, materials;
    for (const SceneObject &object : std::as_const(*objects))
        keys << object.key, meshes << object.meshId, materials << object.materialId;
    const auto keep = [](QString *id, const QString &own, QSet<QString> *taken) {
        if (!id->isEmpty() || taken->contains(own))
            return;
        *id = own;
        *taken << own;
    };
    for (SceneObject &object : *objects) {
        const int row = rowOf(object.id);
        if (row < 0)
            continue;
        keep(&object.key, m_objects[row].key, &keys);
        if (!object.hasMesh())
            continue;
        keep(&object.meshId, m_objects[row].meshId, &meshes);
        keep(&object.materialId, m_objects[row].materialId, &materials);
    }
}

// The whole scene changed by something other than the person's own hand: one
// step, with the selection left where they had it.
void Backend::takeScene(const QVector<SceneObject> &objects, const RenderSettings &render, const Timing &timing,
                        const Collections &collections, const Rules &rules, bool told) {
    finishDrag();
    // It adds to a change that is still being shown.
    const qsizetype steps = stepsMade();
    const qsizetype from = m_stepsGone + (m_changeTo == m_undo.size() ? m_changeFrom : m_undo.size());
    const Snapshot before = snapshot();
    const QSet<int> selected = m_selected;
    const int active = m_selectedId;
    Snapshot target = before;
    target.objects = objects;
    keepIds(&target.objects);
    giveIds(&target.objects, NewIds::FromPlace);
    target.render = render;
    target.timing = timing;
    target.collections = collections;
    target.rules = rules;
    restore(target);
    if (!m_editing)
        setSelection(selected, active);
    if (!sameScene(before.objects, m_objects) || before.render != m_render || before.timing != m_timing
        || before.collections != m_collections || before.rules != m_rules)
        record(before);
    // The step a long change began with may be let go: then it is shown from
    // the oldest there still is.
    if (told && stepsMade() > steps)
        noteChange(std::max<qsizetype>(0, from - m_stepsGone));
}

void Backend::startFrom(const Backend &other) {
    // With a drag that is held apart as it is seen, or what is then taken from
    // the copy would put it back.
    startScene(other.m_pendingDrag ? other.m_pending : other.m_objects, other.m_render, other.m_timing, other.m_collections, other.m_rules, other.m_extra, other.m_filePath);
    m_nextId = other.m_nextId;
    m_imageFolder = other.m_imageFolder;
    m_held = other.m_held;
}

void Backend::startWith(const SceneState &state) {
    startScene(state.objects, state.render, state.timing, state.collections, state.rules, {}, {});
    for (const SceneObject &object : state.objects)
        m_nextId = std::max(m_nextId, object.id + 1);
}

void Backend::startWith(const SceneState &state, const Images &images) {
    startWith(state);
    m_imageFolder = images.folder;
    m_held = images.held;
}

void Backend::takeWork(const SceneState &state) {
    QVector<SceneObject> objects = state.objects;
    renumber(&objects, matchingIds(objects));
    takeScene(objects, state.render, state.timing, state.collections, state.rules, false);
}

void Backend::takeState(const SceneState &state) {
    QVector<SceneObject> objects = state.objects;
    renumber(&objects, matchingIds(objects));
    takeScene(objects, state.render, state.timing, state.collections, state.rules);
}

void Backend::takeFrom(const Backend &other, int operations) {
    m_nextId = std::max(m_nextId, other.m_nextId);
    takeScene(other.m_objects, other.m_render, other.m_timing, other.m_collections, other.m_rules);
    setFileNotice(FileNotice::EditedLive, operations);
}

void Backend::setFileNotice(FileNotice kind, int operations) {
    m_fileNotice = kind;
    m_fileNoticeCount = operations;
    emit noticeChanged();
}

bool Backend::recover(const QByteArray &data, const QString &path, const QByteArray &disk) {
    ReadScene scene;
    SceneError problem;
    if (!readScene(data, path, &scene, &problem)) {
        setError(problem.kind, QStringList{QFileInfo(path).fileName()} + problem.args);
        return false;
    }
    // The step back is to what the file holds, when it can still be read.
    if (path.isEmpty() || !QFileInfo::exists(path) || !open(path)) {
        newScene();
        setFilePath(path);
    }
    renumber(&scene.objects, matchingIds(scene.objects));
    m_extra = scene.extra;
    takeScene(scene.objects, scene.render, scene.timing, scene.collections, scene.rules);
    // The person's own work, given back.
    dismissChange();
    if (!disk.isEmpty())
        m_diskHash = disk;
    clearError();
    updateDirty();
    return true;
}

bool Backend::askAgent(const QString &request) {
    if (request.trimmed().isEmpty() || m_filePath.isEmpty())
        return false;
    if (!startAgent(*this, request.trimmed())) {
        setError(SceneError::NoAgent);
        return false;
    }
    clearError();
    return true;
}
