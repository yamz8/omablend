#include "backendparts.h"

#include <QDir>
#include <QEventLoopLocker>
#include <QFileInfo>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <memory>
#include <utility>

#include "backend.h"
#include "cuts.h"
#include "filepicker.h"
#include "heldimages.h"
#include "importimages.h"
#include "meshes.h"
#include "objexport.h"
#include "objimport.h"
#include "leftout.h"
#include "sceneimage.h"
#include "shownscene.h"
#include "stlexport.h"
#include "usdexport.h"

// Backend's exports and imports, and the dialogs that choose their files.

using namespace backendparts;

namespace {
bool hasKeys(const QVector<SceneObject> &objects) {
    return std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) { return !object.tracks.isEmpty(); });
}
} // namespace

void Backend::exportOnly(const QSet<int> &ids) {
    for (SceneObject &object : m_objects) {
        object.wanted = ids.contains(object.id);
        // Asked for by name, it is wanted for itself.
        object.tool = false;
    }
    m_shownValid = false;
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
    if (!writeObj(meshObjects(aimedAtRest(m_objects, m_timing.first)), path, &detail)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    m_leftOut = objLeftOut(m_objects);
    return true;
}

bool Backend::exportGltf(const QString &path) {
    // Given the whole scene and its timing, which an animated export needs
    // (see writeSceneGlb()); exportWith() writes the objects with a mesh.
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::ExportOverScene, {fileName()});
        return false;
    }
    QString detail;
    QStringList leftOut;
    if (!writeSceneGlb(m_objects, m_timing, float(m_render.width) / float(m_render.height), path, &detail, &leftOut)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    setNotice(0, name);
    m_leftOut = leftOut;
    if (!m_leftOut.isEmpty())
        setFileNotice(FileNotice::NotCarried);
    return true;
}

bool Backend::exportStl(const QString &path) {
    if (!exportWith(path, writeStl))
        return false;
    m_leftOut = stlLeftOut(m_objects);
    return true;
}

bool Backend::exportUsd(const QString &path) {
    // Given the whole scene, as a mesh's parents place it and what is left
    // out is said.
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::ExportOverScene, {fileName()});
        return false;
    }
    QString detail;
    QStringList leftOut;
    if (!writeUsd(m_objects, {m_timing, float(m_render.width) / float(m_render.height)}, path, &detail, &leftOut)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    setNotice(0, name);
    m_leftOut = leftOut;
    if (!m_leftOut.isEmpty())
        setFileNotice(FileNotice::NotCarried);
    return true;
}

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
    if (!write(meshObjects(aimedAtRest(m_objects, m_timing.first)), path, &detail)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}

bool Backend::importModel(const QString &path) { return applyImport(readModelWithImages(path, m_held.get())); }

// Reads the file on a thread of its own, so a large one doesn't stop the
// window, and adds what it read once it is done.
void Backend::startImport(const QString &path) {
    setNotice(0, {});
    m_importing = true;
    emit importingChanged();
    auto result = std::make_shared<ObjImport>();
    QThread *thread = QThread::create([path, result, held = m_held] { *result = readModelWithImages(path, held.get()); });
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
    const QStringList leftOut = leftOutOf(result);
    addObjects(result.objects, result.keyed ? &result.timing : nullptr);
    clearError();
    // Set once the objects are in, as the step they make clears it.
    setNotice(result.droppedFaces, result.file);
    m_leftOut = leftOut;
    if (!m_leftOut.isEmpty() && result.droppedFaces == 0)
        setFileNotice(FileNotice::LeftOut);
    return true;
}

// Objects from elsewhere, added at the end as one step, the last selected.
void Backend::addObjects(QVector<SceneObject> objects, const Timing *timing) {
    if (objects.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    // A parent is one of those added, by its place among them; what is added
    // is never linked to what was here.
    const int first = m_nextId;
    const bool hasCamera = std::any_of(m_objects.cbegin(), m_objects.cend(), [](const SceneObject &object) { return object.isCamera(); });
    for (SceneObject &object : objects) {
        object.id = m_nextId++;
        object.parent = object.parent > 0 && object.parent <= objects.size() ? first + object.parent - 1 : 0;
        // The scene goes on looking through its own camera, if it has one.
        object.activeCamera = object.activeCamera && !hasCamera;
    }
    if (timing && !hasKeys(m_objects))
        restoreTiming(clamped(*timing));
    insert(count(), objects);
    emit countChanged();
    record(before);
    select(objects.last().id);
}

QStringList Backend::leftOutOf(const ObjImport &model) const {
    QStringList out = model.leftOut;
    if (model.keyed && hasKeys(m_objects) && model.timing.fps != m_timing.fps)
        out << QString("The file's motion is at %1 frames a second and plays at this scene's %2.").arg(model.timing.fps).arg(m_timing.fps);
    return out;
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

void Backend::chooseExportUsd() { m_exportFormat = "usda", choose("export"); }

void Backend::chooseExportUsdz() { m_exportFormat = "usdz", choose("export"); }

void Backend::chooseTextureImage(const QString &field) {
    m_textureField = field;
    m_textureIds = selectedIds();
    choose("texture");
}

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
        m_picker->importModel(dialogFolder());
    else if (action == "render")
        m_picker->saveRender(QDir(dialogFolder()).filePath(base + ".png"));
    else if (action == "environment")
        m_picker->openEnvironmentImage(m_render.environment.image.isEmpty()
                                           ? dialogFolder()
                                           : QFileInfo(m_render.environment.image).absolutePath());
    else if (action == "texture")
        m_picker->openImage(dialogFolder());
    else if (m_exportFormat == "glb")
        m_picker->exportGltf(QDir(dialogFolder()).filePath(base + ".glb"));
    else if (m_exportFormat == "stl")
        m_picker->exportStl(QDir(dialogFolder()).filePath(base + ".stl"));
    else if (m_exportFormat.startsWith("usd"))
        m_picker->exportUsd(QDir(dialogFolder()).filePath(base + '.' + m_exportFormat));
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
    const QString extension = action == "save" ? ".omablend"
        : action == "export"                   ? "." + m_exportFormat
        : action == "render"                   ? QStringLiteral(".png")
                                               : QString();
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
    else if (action == "render")
        return startSaveRender(path); // Finishes once the file is written.
    else if (action == "environment")
        ok = true, setEnvironment({{"kind", "image"}, {"image", path}});
    else if (action == "texture")
        ok = setTextureField(m_textureIds, m_textureField, path);
    else if (m_exportFormat == "glb")
        ok = exportGltf(path);
    else if (m_exportFormat == "stl")
        ok = exportStl(path);
    else if (m_exportFormat.startsWith("usd"))
        ok = exportUsd(path);
    else
        ok = exportObj(path);
    emit finished(action, ok);
}

void Backend::canceled() {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    if (action == "render")
        m_renderImage = {};
    clearError();
    emit finished(action, false);
}

void Backend::dialogFailed(const QString &detail) {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    if (action == "render")
        m_renderImage = {};
    if (detail.isEmpty())
        setError(SceneError::NoDialog);
    else
        setError(SceneError::DialogFailed, {detail});
    emit finished(action, false);
}
