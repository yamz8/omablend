#include "tracedview.h"

#include <QElapsedTimer>
#include <QQuickWindow>
#include <QSGImageNode>
#include <QTimer>

#include "particlescene.h"
#include "pathscene.h"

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
        m_particles = {};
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
    if (m_scene && m_camera->lookingThrough())
        for (const SceneObject &object : m_scene->objects())
            if (object.id == m_scene->activeCameraId()) {
                view.blur = float(object.blur);
                view.focus = float(object.focus);
            }
    return view;
}

// What particles go by besides the objects as shown, or none of it.
TracedView::ParticlesAt TracedView::particlesNow() const {
    if (!m_scene || !hasParticles(m_scene->storedObjects()))
        return {};
    return {m_scene->currentFrame(), m_scene->timing(), m_scene->storedObjects()};
}

void TracedView::look() {
    if (!m_on)
        return;
    if (!m_stale) {
        if (m_scene && m_scene->objects() == m_objects && m_scene->environment() == m_environment && particlesNow() == m_particles && viewNow() == m_view)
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
    const ParticlesAt particles = particlesNow();
    if (!particles.stored.isEmpty()) {
        QElapsedTimer since;
        since.start();
        std::vector<ParticleCloud> clouds;
        if (!particleClouds(particles.stored, m_scene->objects(), particles.timing, particles.frame, &clouds, [&] { return since.elapsed() > slice; })) {
            // What was worked out is kept: once more when the window has had its turn.
            QTimer::singleShot(0, this, &TracedView::tell);
            return;
        }
    }
    // Held until both are told, so they are one start.
    m_trace.hold();
    m_view = viewNow();
    m_trace.setView(m_view);
    if (m_objects.isEmpty() || m_scene->objects() != m_objects || m_scene->environment() != m_environment || !(particles == m_particles)) {
        m_objects = m_scene->objects();
        m_environment = m_scene->environment();
        m_particles = particles;
        m_trace.setScene(m_objects, m_environment, [&](PathTrace::SceneCopy *copy) {
            if (!particles.stored.isEmpty())
                PathTrace::addParticles(copy, particles.stored, m_objects, particles.timing, particles.frame, 0);
        });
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
