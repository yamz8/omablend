#include "tracedview.h"

#include <QElapsedTimer>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QTimer>
#include <QtMath>

#include "hair.h"
#include "particlescene.h"
#include "pathscene.h"
#include "shownscene.h"

namespace {
// Milliseconds without a change before the tracer is told. It waits a little
// itself as well (LiveTrace::startDelay).
constexpr int settleTime = 50;
// How long particles are worked on at a time, when a frame of them takes long.
constexpr int slice = 40;
} // namespace

TracedView::TracedView(QQuickItem *parent) : QQuickItem(parent) {
    setFlag(ItemHasContents);
    m_settle.setSingleShot(true);
    m_settle.setInterval(settleTime);
    connect(&m_settle, &QTimer::timeout, this, &TracedView::tell);
    connect(&m_trace, &LiveTrace::pictureChanged, this, [this] {
        m_newPicture = true;
        update();
        emit progressed();
    });
    connect(&m_trace, &LiveTrace::stateChanged, this, &TracedView::progressed);
}

void TracedView::setScene(Backend *scene) {
    if (scene == m_scene)
        return;
    if (m_scene)
        m_scene->disconnect(this);
    m_scene = scene;
    if (scene) {
        connect(scene, &Backend::sceneTouched, this, &TracedView::look);
        connect(scene, &Backend::timingChanged, this, &TracedView::look);
        connect(scene, &Backend::currentFrameChanged, this, &TracedView::look);
        connect(scene, &Backend::renderSettingsChanged, this, &TracedView::look);
        connect(scene, &Backend::stageChanged, this, &TracedView::look);
        connect(scene, &Backend::dragEnded, this, &TracedView::look);
    }
    emit sceneChanged();
    look();
}

void TracedView::setCamera(OrbitCamera *camera) {
    if (camera == m_camera)
        return;
    if (m_camera)
        m_camera->disconnect(this);
    m_camera = camera;
    if (camera)
        connect(camera, &OrbitCamera::changed, this, &TracedView::look);
    emit cameraChanged();
    look();
}

void TracedView::setOn(bool on) {
    if (on == m_on)
        return;
    m_on = on;
    m_settle.stop();
    m_stale = true;
    if (on) {
        m_settle.start();
    } else {
        m_trace.stop();
        m_objects.clear();
        m_behind = {};
    }
    update();
    emit onChanged();
    emit progressed();
}

void TracedView::setBusy(bool busy) {
    if (busy == m_busy)
        return;
    m_busy = busy;
    if (busy) {
        m_settle.stop();
        m_trace.hold();
    } else if (m_on && m_stale) {
        m_settle.start();
    } else {
        m_trace.resume();
    }
    emit busyChanged();
}

void TracedView::setBackground(const QColor &background) {
    if (background == m_background)
        return;
    m_background = background;
    emit backgroundChanged();
    look();
}

LiveView TracedView::viewNow() const {
    LiveView view;
    if (!m_camera)
        return view;
    view.position = m_camera->position();
    view.rotation = m_camera->rotation();
    view.fieldOfView = float(m_camera->fieldOfView());
    view.parallelHeight = float(m_camera->parallelHeight());
    const qreal scale = window() ? window()->effectiveDevicePixelRatio() : 1;
    view.size = (size() * scale).toSize();
    view.background = m_background;
    if (m_scene)
        view.picture = m_scene->renderSettings().view, view.halo = m_scene->renderSettings().tracedHalo();
    // The free view is sharp all over; the camera's has its lens.
    if (const int row = cameraRow(); row >= 0) {
        const SceneObject &object = m_scene->objects()[row];
        view.blur = float(object.blur);
        view.focus = float(object.focus);
        view.around = object.parallelHeight > 0 ? view.parallelHeight / float(object.parallelHeight)
                                                : float(std::tan(qDegreesToRadians(m_camera->fieldOfView() / 2)) / std::tan(qDegreesToRadians(double(object.fieldOfView) / 2)));
    }
    return view;
}

int TracedView::cameraRow() const {
    if (m_scene && m_camera && m_camera->lookingThrough()) {
        const QVector<SceneObject> &objects = m_scene->objects();
        for (int row = 0; row < objects.size(); ++row)
            if (objects[row].id == m_scene->activeCameraId())
                return row;
    }
    return -1;
}

// None of it where nothing in the picture goes by it. While a value is dragged
// out, what is stored isn't what is shown, and there is no blur until it ends.
TracedView::Behind TracedView::behindNow() const {
    if (!m_scene)
        return {};
    const QVector<SceneObject> &stored = m_scene->storedObjects();
    const int camera = cameraRow();
    const double shutter = camera >= 0 && !m_scene->dragging() ? m_scene->shutter() : 0;
    const bool particles = hasParticles(stored);
    if (!particles && !(shutter > 0 && (isAnimated(stored) || hairSways(stored))))
        return {};
    return {m_scene->currentFrame(), m_scene->timing(), stored, shutter, camera};
}

void TracedView::look() {
    if (!m_on)
        return;
    if (!m_stale) {
        if (m_scene && m_scene->objects() == m_objects && m_scene->environment() == m_environment && behindNow() == m_behind && viewNow() == m_view)
            return;
        m_stale = true;
        m_trace.hold();
        update();
        emit progressed();
    }
    if (!m_busy)
        m_settle.start();
}

void TracedView::tell() {
    if (!m_on || m_busy || !m_scene || !m_camera)
        return;
    const Behind behind = behindNow();
    const bool particles = hasParticles(behind.stored);
    if (particles) {
        QElapsedTimer since;
        since.start();
        std::vector<ParticleCloud> clouds;
        if (!particleClouds(behind.stored, m_scene->objects(), behind.timing, behind.frame, &clouds, [&] { return since.elapsed() > slice; })) {
            // What was worked out is kept: once more when the window has had its turn.
            QTimer::singleShot(0, this, &TracedView::tell);
            return;
        }
    }
    // Held until both are told, so they are one start.
    m_trace.hold();
    m_view = viewNow();
    m_trace.setView(m_view);
    if (m_objects.isEmpty() || m_scene->objects() != m_objects || m_scene->environment() != m_environment || !(behind == m_behind)) {
        m_objects = m_scene->objects();
        m_environment = m_scene->environment();
        m_behind = behind;
        m_trace.setScene(m_objects, m_environment, [&](PathTrace::SceneCopy *copy) {
            if (particles)
                PathTrace::addParticles(copy, behind.stored, m_objects, behind.timing, behind.frame, behind.shutter);
        }, {behind.stored, behind.camera, double(behind.frame), behind.shutter});
    }
    m_stale = false;
    m_trace.resume();
    update();
    emit progressed();
}

void TracedView::geometryChange(const QRectF &now, const QRectF &before) {
    QQuickItem::geometryChange(now, before);
    if (now.size() != before.size())
        look();
}

void TracedView::itemChange(ItemChange change, const ItemChangeData &data) {
    QQuickItem::itemChange(change, data);
    if (change == ItemDevicePixelRatioHasChanged)
        look();
}

QSGNode *TracedView::updatePaintNode(QSGNode *old, UpdatePaintNodeData *) {
    auto *node = static_cast<QSGImageNode *>(old);
    if (!shown()) {
        delete node;
        return nullptr;
    }
    if (!node || m_newPicture) {
        QSGTexture *texture = window()->createTextureFromImage(m_trace.picture());
        if (!texture) {
            delete node;
            return nullptr;
        }
        if (!node) {
            node = window()->createImageNode();
            node->setOwnsTexture(true);
        }
        node->setTexture(texture); // The one before goes with this.
        // The first picture is small, and stretched over the view.
        node->setFiltering(QSGTexture::Linear);
        m_newPicture = false;
    }
    node->setRect(boundingRect());
    return node;
}
