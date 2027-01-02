#include "backendparts.h"
#include "depthoffield.h"
#include "glassorder.h"
#include "roomlight.h"
#include "shownscene.h"
#include "studiokey.h"

#include <QBuffer>
#include <QEventLoopLocker>
#include <QFileInfo>
#include <QImageWriter>
#include <QMap>
#include <QSaveFile>
#include <QThread>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "backend.h"
#include "cuts.h"

// Backend's lights, cameras, surroundings and renders.

using namespace backendparts;

// Lights, cameras and rendering.

QVariantMap Backend::shadowFit() const {
    if (!m_shadowFitValid) {
        const ShadowFit fit = fitShadows(objects(), &m_meshBoxes);
        QVariantMap lamps;
        for (auto it = fit.lamps.cbegin(); it != fit.lamps.cend(); ++it)
            lamps.insert(QString::number(it.key()), it.value());
        m_shadowFit = {{"scale", fit.scale}, {"sun", fit.sun}, {"sunMargin", fit.sunMargin}, {"lamps", lamps}, {"middle", fit.middle}, {"radius", fit.radius}};
        m_shadowFitValid = true;
    }
    return m_shadowFit;
}

QVariantMap Backend::roomLight() const {
    RoomLight found;
    if (const int row = rowOf(activeCameraId()); row >= 0)
        found = roomLightAt(objects(), objects()[row], m_render.environment, double(m_render.width) / m_render.height);
    return {{"share", found.share}, {"reaches", found.reaches}, {"shutIn", found.shutIn()}};
}

bool Backend::showsGlass() const {
    return std::any_of(m_objects.cbegin(), m_objects.cend(),
                       [](const SceneObject &object) {
                           if (!object.hasMesh())
                               return false;
                           const QVector<MaterialPart> parts = shownParts(object);
                           return object.material.transmission > 0
                               || std::any_of(parts.cbegin(), parts.cend(), [](const MaterialPart &part) { return part.material.transmission > 0; });
                       });
}

QVariantMap Backend::glassOrder(const QVariantList &clouds) const {
    const int row = rowOf(activeCameraId());
    if (row < 0 || !showsGlass())
        return {{"deepest", 0}, {"levels", QVariantMap()}};
    // The clouds go by numbers below 0, the first by -1.
    QVector<SoftCloud> soft;
    for (qsizetype i = 0; i < clouds.size(); ++i)
        if (const QVariantList box = clouds[i].toList(); box.size() == 3)
            soft.append({int(-1 - i), box[0].value<QVector3D>(), box[1].value<QVector3D>(), box[2].toBool()});
    const GlassOrder order = ::glassOrder(objects(), objects()[row], double(m_render.width) / std::max(1, m_render.height), soft);
    QVariantMap levels;
    for (auto one = order.levels.cbegin(); order.deepest > 0 && one != order.levels.cend(); ++one)
        levels.insert(QString::number(one.key()), one.value());
    return {{"deepest", order.deepest}, {"levels", levels}};
}

bool Backend::showsHoles() const {
    return std::any_of(m_objects.cbegin(), m_objects.cend(), [](const SceneObject &object) {
        return object.hasMesh()
            && (object.material.texture.isClear()
                || std::any_of(object.parts.cbegin(), object.parts.cend(), [](const MaterialPart &part) { return part.material.texture.isClear(); }));
    });
}

// Called once rows have come or gone. The active camera may be another by it,
// which is said of its row, and whoever is still to hear of the rows would
// take that for a row they don't know.
void Backend::settleStage() {
    if (std::exchange(m_restage, false))
        updateStage();
}

void Backend::updateStudioKey() {
    if (m_stageStale || m_batch)
        return;
    const bool on = studioKeyOn(objects(), m_render.environment);
    if (std::exchange(m_stage.studioKey, on) != on)
        emit stageChanged();
}

void Backend::updateStage() {
    m_stageStale = m_batch;
    if (m_batch)
        return;
    Stage stage;
    int first = -1, marked = -1;
    // A light hidden at this frame lights nothing at it.
    for (const SceneObject &object : objects()) {
        if (object.isLight() && object.visible)
            ++stage.lights;
        if (object.isCamera()) {
            ++stage.cameras;
            if (first < 0)
                first = object.id;
            if (object.activeCamera && marked < 0)
                marked = object.id;
        }
    }
    stage.studioKey = studioKeyOn(objects(), m_render.environment);
    stage.activeCamera = marked >= 0 ? marked : first;
    if (const int row = rowOf(m_lookFrom); row >= 0 && m_objects[row].isCamera())
        stage.activeCamera = m_lookFrom;
    const int before = m_stage.activeCamera;
    m_stage.activeCamera = stage.activeCamera;
    stage.activeCameraMap = get(stage.activeCamera);
    m_stage.activeCamera = before;
    if (stage == m_stage)
        return;
    m_stage = stage;
    // The cameras' rows say which is active; a change of it repaints both.
    if (before != stage.activeCamera) {
        for (int id : {before, stage.activeCamera})
            if (const int row = rowOf(id); row >= 0)
                emit dataChanged(index(row), index(row), {ActiveCameraRole});
        if (m_selectedId == before || m_selectedId == stage.activeCamera)
            emit selectedChanged();
    }
    emit stageChanged();
}

void Backend::lookFrom(int cameraId) {
    m_lookFrom = cameraId;
    updateStage();
}

// One setting applied to every listed object it means something to, as one
// step. edit() changes the object and says whether it did.
void Backend::editObjects(const QList<int> &ids, double value, const ObjectEdit &edit) {
    if (!std::isfinite(value))
        return;
    if (m_pendingDrag)
        finishDrag();
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || made.contains(row))
            continue;
        SceneObject object = m_objects[row];
        if (edit(object, objects()[row], value, m_frame))
            made.insert(row, object);
    }
    if (made.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    putRows(made);
    record(before);
}

void Backend::setStrength(const QList<int> &ids, double strength) {
    editObjects(ids, strength, [](SceneObject &object, const SceneObject &shown, double value, int frame) {
        const float clamped = qBound(0.0f, float(value), maxStrength);
        if (!object.isLight() || shown.strength == clamped)
            return false;
        return keyOrRest(&object, Channel::Strength, frame, {clamped, 0, 0}, [&] { object.strength = clamped; });
    });
}

void Backend::setSpotAngle(const QList<int> &ids, double degrees) {
    editObjects(ids, degrees, [](SceneObject &object, const SceneObject &, double value, int) {
        const float clamped = qBound(minSpotAngle, float(value), maxSpotAngle);
        if (object.kind != "spot" || object.spotAngle == clamped)
            return false;
        object.spotAngle = clamped;
        return true;
    });
}

void Backend::setBoneLength(const QList<int> &ids, double length) {
    editObjects(ids, length, [](SceneObject &object, const SceneObject &, double value, int) {
        const float clamped = qBound(minBoneLength, float(value), maxBoneLength);
        if (!object.isBone() || object.length == clamped)
            return false;
        object.length = clamped;
        return true;
    });
}

namespace {
// Puts one of an area light's measures into it, and says if that changes it.
bool putSize(SceneObject *object, float LightPanel::*side, double value) {
    const float size = qBound(LightPanel::minSize, float(value), LightPanel::maxSize);
    if (object->kind != "area" || object->panel.*side == size)
        return false;
    object->panel.*side = size;
    return true;
}
} // namespace

void Backend::setPanelWidth(const QList<int> &ids, double width) {
    editObjects(ids, width, [](SceneObject &object, const SceneObject &, double value, int) { return putSize(&object, &LightPanel::width, value); });
}

void Backend::setPanelHeight(const QList<int> &ids, double height) {
    editObjects(ids, height, [](SceneObject &object, const SceneObject &, double value, int) { return putSize(&object, &LightPanel::height, value); });
}

void Backend::setPanelDisc(const QList<int> &ids, bool disc) {
    editObjects(ids, disc ? 1 : 0, [](SceneObject &object, const SceneObject &, double value, int) {
        if (object.kind != "area" || object.panel.disc == (value != 0))
            return false;
        object.panel.disc = value != 0;
        return true;
    });
}

void Backend::setCastsShadow(const QList<int> &ids, bool casts) {
    editObjects(ids, casts ? 1 : 0, [](SceneObject &object, const SceneObject &, double value, int) {
        if (!object.isLight() || object.castsShadow == (value != 0))
            return false;
        object.castsShadow = value != 0;
        return true;
    });
}

void Backend::setFieldOfView(const QList<int> &ids, double degrees) {
    editObjects(ids, degrees, [](SceneObject &object, const SceneObject &shown, double value, int frame) {
        const float clamped = qBound(minFieldOfView, float(value), maxFieldOfView);
        if (!object.isCamera() || shown.fieldOfView == clamped)
            return false;
        return keyOrRest(&object, Channel::FieldOfView, frame, {clamped, 0, 0}, [&] { object.fieldOfView = clamped; });
    });
}

void Backend::setParallelHeight(const QList<int> &ids, double height) {
    editObjects(ids, height, [](SceneObject &object, const SceneObject &shown, double value, int frame) {
        const float wanted = parallelHeightFrom(value);
        if (!object.isCamera() || shown.parallelHeight == wanted)
            return false;
        if (wanted > 0)
            return keyOrRest(&object, Channel::Height, frame, {wanted, 0, 0}, [&] { object.parallelHeight = wanted; });
        // Under keys it would have one still.
        object.tracks.removeIf([](const Track &track) { return track.channel == Channel::Height; });
        object.parallelHeight = 0;
        return true;
    });
}

void Backend::setParallel(const QList<int> &ids, bool parallel) {
    if (!parallel)
        return setParallelHeight(ids, 0);
    // Each has a height of its own, all in one step.
    const QVector<SceneObject> shown = objects();
    editObjects(ids, 0, [&](SceneObject &object, const SceneObject &now, double, int) {
        if (!object.isCamera() || now.parallelHeight > 0)
            return false;
        object.parallelHeight = parallelHeightFrom(2 * autoFocus(shown, now) * std::tan(qDegreesToRadians(double(now.fieldOfView)) / 2));
        return true;
    });
}

bool Backend::lookThroughCamera() {
    if (m_stage.activeCamera < 0) {
        setError(SceneError::NoCamera);
        return false;
    }
    if (m_error.kind == SceneError::NoCamera)
        clearError();
    return true;
}

void Backend::setActiveCamera(int id) {
    const int row = rowOf(id);
    // The mark that counts is the first one.
    const auto marked = std::find_if(m_objects.cbegin(), m_objects.cend(), [](const SceneObject &o) { return o.isCamera() && o.activeCamera; });
    if (row < 0 || !m_objects[row].isCamera() || (marked != m_objects.cend() && marked->id == id))
        return;
    finishDrag();
    const Snapshot before = snapshot();
    // One camera carries the mark; the rest lose it.
    for (int r = 0; r < count(); ++r) {
        SceneObject &object = m_objects[r];
        const bool active = object.id == id;
        if (object.isCamera() && object.activeCamera != active) {
            object.activeCamera = active;
            changed(r);
        }
    }
    record(before);
}

void Backend::useCamera(int id) {
    if (cameraCuts(m_objects).isEmpty())
        setActiveCamera(id);
    else
        setKeyAt(id, channelName(Channel::Active), m_frame, {1, 0, 0}, easeName(Ease::Constant));
}

int Backend::placeCamera(const QVector3D &position, const QVector3D &rotation) {
    const int id = m_stage.activeCamera;
    if (id < 0) {
        finishDrag();
        const Snapshot before = snapshot();
        SceneObject object;
        object.id = m_nextId++;
        object.kind = cameraKind;
        object.name = freshName(cameraKind);
        object.position = position;
        object.rotation = rotation;
        object.color = Qt::white;
        insert(count(), object);
        emit countChanged();
        record(before);
        select(object.id);
        return object.id;
    }
    aim(id, position, rotation);
    return id;
}

void Backend::restoreRender(const RenderSettings &render) {
    if (render == m_render)
        return;
    m_render = render;
    emit renderSettingsChanged();
}

void Backend::setRenderSettings(const RenderSettings &settings) {
    RenderSettings next = settings;
    next.width = qBound(RenderSettings::minSize, next.width, RenderSettings::maxSize);
    next.height = qBound(RenderSettings::minSize, next.height, RenderSettings::maxSize);
    // Opaque RGB, as the file writes it, so it compares equal read back:
    // see-through is the transparent setting's.
    next.background = next.background.isValid() ? next.background.toRgb() : m_render.background;
    next.background.setAlpha(255);
    if (next == m_render)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    restoreRender(next);
    record(before);
}

QVariantMap Backend::pictureViewMap() const {
    const PictureView &view = m_render.view;
    const QMatrix3x3 balance = view.balance();
    const auto row = [&](int at) { return QVector3D(balance(at, 0), balance(at, 1), balance(at, 2)); };
    return {{"exposure", view.exposure}, {"view", viewName(view.filmic)}, {"whiteBalance", view.whiteBalance},
            {"plain", view.isPlain()},   {"filmic", view.filmic},         {"red", row(0)},
            {"green", row(1)},           {"blue", row(2)}};
}

void Backend::setPictureView(const QVariantMap &changes) {
    RenderSettings next = m_render;
    const auto number = [&](const char *key, double low, double high, double *to) {
        bool ok = false;
        const double value = changes.value(key).toDouble(&ok);
        if (ok && std::isfinite(value))
            *to = std::clamp(value, low, high);
    };
    number("exposure", -PictureView::maxExposure, PictureView::maxExposure, &next.view.exposure);
    number("whiteBalance", PictureView::coolest, PictureView::warmest, &next.view.whiteBalance);
    if (changes.contains("view"))
        viewFromName(changes.value("view").toString(), &next.view.filmic);
    setRenderSettings(next);
}

void Backend::setShutter(double share) {
    if (!std::isfinite(share))
        return;
    RenderSettings next = m_render;
    next.shutter = std::clamp(share, 0.0, RenderSettings::maxShutter);
    setRenderSettings(next);
}

void Backend::setHalo(bool halo) {
    RenderSettings next = m_render;
    next.halo = halo;
    setRenderSettings(next);
}

QVariantMap Backend::environmentMap() const {
    const Environment &e = m_render.environment;
    return {{"kind", e.kind},          {"image", e.image},         {"strength", e.strength},
            {"rotation", e.rotation},  {"visible", e.visible},     {"sunHeight", e.sunHeight},
            {"key", e.key},
            {"imageName", QFileInfo(e.image).fileName()}};
}

void Backend::setEnvironment(const QVariantMap &changes) {
    RenderSettings next = m_render;
    Environment &e = next.environment;
    if (changes.contains("kind") && EnvironmentFile::kinds().contains(changes.value("kind").toString()))
        e.kind = changes.value("kind").toString();
    if (changes.contains("image")) {
        const QString image = changes.value("image").toString();
        if (EnvironmentFile::isLocalPath(image))
            e.image = EnvironmentFile::resolve(image, m_filePath.isEmpty() ? QString() : QFileInfo(m_filePath).absolutePath());
    }
    auto number = [&](const char *key, double low, double high, double *to) {
        bool ok = false;
        const double value = changes.value(key).toDouble(&ok);
        if (changes.contains(key) && ok && std::isfinite(value))
            *to = std::clamp(value, low, high);
    };
    number("strength", 0, Environment::maxStrength, &e.strength);
    number("rotation", -Environment::maxRotation, Environment::maxRotation, &e.rotation);
    number("sunHeight", 0, 90, &e.sunHeight);
    if (changes.contains("visible"))
        e.visible = changes.value("visible").toBool();
    if (changes.contains("key") && EnvironmentFile::keyChoices().contains(changes.value("key").toString()))
        e.key = changes.value("key").toString();
    // An image environment with no image yet stays as it was until one is
    // chosen.
    if (e.isImage() && e.image.isEmpty())
        return;
    setRenderSettings(next);
}

void Backend::chooseEnvironmentImage() { choose("environment"); }

void Backend::setRenderSize(int width, int height) {
    RenderSettings next = m_render;
    next.width = width;
    next.height = height;
    setRenderSettings(next);
}

void Backend::setRenderBackground(const QColor &color) {
    if (!color.isValid())
        return;
    RenderSettings next = m_render;
    next.background = color;
    setRenderSettings(next);
}

void Backend::setRenderTransparent(bool transparent) {
    RenderSettings next = m_render;
    next.transparent = transparent;
    setRenderSettings(next);
}

bool Backend::startRender(bool gpu) {
    // No camera is said first: it is the one the user can do something
    // about on any machine.
    if (m_stage.activeCamera < 0) {
        setError(SceneError::NoCamera);
        return false;
    }
    if (!gpu) {
        setError(SceneError::RenderNeedsGpu);
        return false;
    }
    if (m_savingRender) {
        setError(SceneError::RenderBusy);
        return false;
    }
    clearError();
    return true;
}

// A variant, as QML passes a grab's image, or null when the grab failed.
void Backend::chooseSaveRender(const QVariant &rendered) {
    const QImage image = rendered.value<QImage>();
    if (image.isNull()) {
        setError(SceneError::RenderFailed);
        emit finished("render", false);
        return;
    }
    // The render is the size the scene asks for, whatever the display's
    // scale made of the grab: a fractional scale rounds, and can come back
    // a pixel or a whole factor off.
    const QSize wanted(m_render.width, m_render.height);
    m_renderImage = image.size() == wanted ? image
                                           : image.scaled(wanted, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    m_renderImage.setDevicePixelRatio(1);
    choose("render");
}

namespace {

// The PNG's bytes, or empty.
QByteArray pngBytes(const QImage &image) {
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, "png");
    return writer.write(image) ? data : QByteArray();
}

// Written beside the file and renamed over it, as a scene is.
bool writeFile(const QString &path, const QByteArray &data, QString *detail) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        *detail = file.errorString();
        return false;
    }
    return true;
}

} // namespace

bool Backend::saveRender(const QImage &image, const QString &path) {
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::RenderOverScene, {fileName()});
        return false;
    }
    const QByteArray data = image.isNull() ? QByteArray() : pngBytes(image);
    QString detail;
    if (data.isEmpty()) {
        setError(SceneError::RenderFailed);
        return false;
    }
    if (!writeFile(path, data, &detail)) {
        setError(SceneError::RenderSaveFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}

// Encodes and writes the render on a thread of its own, so a large one
// doesn't stop the window, and finishes once it is on disk.
void Backend::startSaveRender(const QString &path) {
    const QImage image = std::exchange(m_renderImage, QImage());
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::RenderOverScene, {fileName()});
        emit finished("render", false);
        return;
    }
    m_savingRender = true;
    emit savingRenderChanged();
    struct Outcome {
        bool encoded = false, written = false;
        QString detail;
    };
    auto outcome = std::make_shared<Outcome>();
    QThread *thread = QThread::create([image, path, outcome] {
        const QByteArray data = pngBytes(image);
        outcome->encoded = !data.isEmpty();
        outcome->written = outcome->encoded && writeFile(path, data, &outcome->detail);
    });
    // As an import does, the app outlives its window until the file is done.
    auto locker = std::make_shared<QEventLoopLocker>();
    connect(thread, &QThread::finished, this, [this, outcome, path, name, locker]() mutable {
        if (!outcome->encoded)
            setError(SceneError::RenderFailed);
        else if (!outcome->written)
            setError(SceneError::RenderSaveFailed, {name.isEmpty() ? path : name, outcome->detail});
        else
            clearError();
        m_savingRender = false;
        emit savingRenderChanged();
        emit finished("render", outcome->written);
        locker.reset();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
