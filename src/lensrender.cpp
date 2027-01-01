#include "lensrender.h"

#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QQmlEngine>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QVector2D>

#include <cmath>
#include <numeric>

#include "backend.h"
#include "particlescene.h"
#include "shownscene.h"
#include "shuttermoments.h"

LensRender::LensRender(QObject *parent) : QObject(parent) {}
LensRender::~LensRender() = default;

bool LensRender::start(QQuickItem *view, QObject *scene, const QSize &grabSize, int height) {
    auto *backend = qobject_cast<Backend *>(scene);
    if (!backend || running())
        return false;
    m_momentCount = 0;
    m_farthest = 0;
    const QVector<SceneObject> objects = backend->objects();
    int camera = 0;
    while (camera < objects.size() && objects[camera].id != backend->activeCameraId())
        ++camera;
    if (camera == objects.size())
        return false;
    const RenderSettings settings = backend->renderSettings();
    m_blank = LensAccumulator(settings.view.filmic, settings.background, settings.transparent);
    const LensPlan plan = lensPlan(objects, objects[camera], height);
    const QVector<SceneObject> &stored = backend->storedObjects();
    if (!view || !view->window() || !(settings.shutter > 0) || !(isAnimated(stored) || hasParticles(stored) || hairSways(stored)) || !view->property("shutterOn").isValid())
        return start(view, plan, grabSize);
    auto moments = std::make_unique<ShutterMoments>(stored, objects, backend->currentFrame(), settings.shutter);
    const QRectF region = view->property("region").toRectF();
    m_farthest = moments->farthest(backend->timing(), camera, QSize(std::max(1, height * settings.width / settings.height), height),
                                   region.isEmpty() ? QRectF(0, 0, 1, 1) : region);
    m_momentCount = momentsFor(m_farthest);
    if (m_momentCount == 0)
        return start(view, plan, grabSize);
    m_plan = plan;
    if (plan.active()) {
        // The points on the lens go outwards one by one, so they are taken in
        // an order that has every part of it at any time.
        m_momentCount = std::max(m_momentCount, int(plan.samples.size()));
        const QVector<QPointF> points = lensSamples(m_momentCount);
        int step = std::max(1, int(std::lround(m_momentCount * 0.618)));
        while (std::gcd(step, m_momentCount) != 1)
            ++step;
        m_plan.samples.resize(m_momentCount);
        for (int i = 0; i < m_momentCount; ++i)
            m_plan.samples[i] = points[int(qint64(i) * step % m_momentCount)];
        view->setProperty("lensFocus", plan.focus);
        view->setProperty("lensOn", true);
    }
    m_scene = backend;
    m_view = view;
    m_grabSize = grabSize;
    m_moments = std::move(moments);
    m_moment = 0;
    m_timer.start();
    view->setProperty("shutterShare", 0);
    view->setProperty("shutterOn", true);
    connect(view->window(), &QQuickWindow::afterAnimating, this, &LensRender::aboutToDraw);
    // A window no screen shows never waits for the graphics card, so a hundred
    // moments would all be handed to it at once: what they are drawn with stays
    // in memory until they are, and a card kept busy for that long is reset by
    // the system, which leaves the picture black. So each is seen through first.
    connect(view->window(), &QQuickWindow::afterRendering, this, [] {
        if (QOpenGLContext *context = QOpenGLContext::currentContext())
            context->functions()->glFinish();
    }, Qt::DirectConnection);
    // Taken up from the event loop, whichever thread draws.
    connect(view->window(), &QQuickWindow::frameSwapped, this, &LensRender::drawn, Qt::QueuedConnection);
    emit runningChanged();
    nextMoment();
    return true;
}

// Has the views told of the next moment, for the frame after to draw.
void LensRender::nextMoment() {
    const double time = (m_moment + 0.5) / m_momentCount;
    const QVector<SceneObject> shown = m_moments->at(time);
    if (m_plan.active())
        for (const SceneObject &object : shown)
            if (object.id == m_scene->activeCameraId()) {
                // One with no focus of its own stays on what it was on.
                const QPointF point = m_plan.samples[m_moment] * object.blur / 2;
                m_view->setProperty("lensFocus", object.focus > 0 ? double(object.focus) : m_plan.focus);
                m_view->setProperty("lensShift", QVector2D(float(point.x()), float(point.y())));
            }
    m_scene->showMoment(shown, (time - 0.5) * m_scene->shutter() / m_scene->timing().fps);
    // The meshes and pictures of the moments before are JavaScript's to let go
    // of, which doesn't know how large they are.
    if (m_moment % 8 == 7)
        if (QQmlEngine *engine = qmlEngine(m_view))
            engine->collectGarbage();
    m_waiting = true;
    m_view->update();
    m_view->window()->update();
}

// Just before a frame is drawn: one that a moment waits for is its own, and any
// other, as a window draws when it likes, counts for nothing.
void LensRender::aboutToDraw() {
    if (!m_moments || !m_view)
        return;
    // Nor may it begin the sum anew, as it would right after the first moment.
    m_view->setProperty("shutterFirst", m_waiting && m_moment == 0);
    m_view->setProperty("shutterShare", m_waiting ? 1.0 / m_momentCount : 0.0);
    m_drawing = m_drawing || m_waiting;
    m_waiting = false;
}

void LensRender::drawn() {
    if (!m_moments || !m_drawing)
        return;
    m_drawing = false;
    if (!m_view || !m_scene) {
        stop();
        emit finished(QVariant());
        return;
    }
    ++m_moment;
    emit progressed();
    if (m_moment < m_momentCount)
        return nextMoment();
    m_view->setProperty("shutterShare", 0.0);
    grab();
}

bool LensRender::start(QQuickItem *view, const LensPlan &plan, const QSize &grabSize) {
    if (!view || !view->window() || !plan.active() || running())
        return false;
    m_view = view;
    m_plan = plan;
    m_grabSize = grabSize;
    m_accumulator = m_blank;
    m_timer.start();
    view->setProperty("lensFocus", plan.focus);
    view->setProperty("lensOn", true);
    emit runningChanged();
    next();
    return true;
}

void LensRender::next() {
    const int index = m_accumulator.count();
    const QPointF point = m_plan.samples[index] * m_plan.radius;
    m_view->setProperty("lensShift", QVector2D(float(point.x()), float(point.y())));
    // The grab draws the view in the next frame, which already has the eye
    // where it was just moved: grabbing at once gave the very same picture
    // as waiting two frames first, at half the time.
    grab();
}

void LensRender::grab() {
    if (!m_view)
        return stop();
    m_grab = m_view->grabToImage(m_grabSize);
    if (!m_grab) {
        stop();
        emit finished(QVariant());
        return;
    }
    // Taken up from the event loop, not inside the grab's own signal: the
    // grab is let go of there, and the next one started.
    connect(m_grab.data(), &QQuickItemGrabResult::ready, this, &LensRender::grabbed, Qt::QueuedConnection);
}

void LensRender::grabbed() {
    if (!running())
        return;
    const QImage image = m_grab ? m_grab->image() : QImage();
    m_grab.reset();
    if (image.isNull()) {
        stop();
        emit finished(QVariant());
        return;
    }
    if (m_moments) {
        m_elapsed = m_timer.elapsed();
        stop();
        emit finished(QVariant::fromValue(image));
        return;
    }
    m_accumulator.add(image);
    emit progressed();
    if (m_accumulator.count() < m_plan.samples.size())
        return next();
    const QImage result = m_accumulator.result();
    m_elapsed = m_timer.elapsed();
    stop();
    emit finished(QVariant::fromValue(result));
}

void LensRender::cancel() {
    if (running())
        stop();
}

void LensRender::stop() {
    if (m_grab)
        disconnect(m_grab.data(), nullptr, this, nullptr);
    m_grab.reset();
    if (m_moments) {
        if (m_view && m_view->window())
            disconnect(m_view->window(), nullptr, this, nullptr);
        // It stays where it is, for a frame to go through as it comes: Quick 3D
        // makes its pipelines anew whenever an effect comes or goes and keeps
        // the old ones, some 10 MB with each frame of a video.
        if (m_view) {
            m_view->setProperty("shutterFirst", true);
            m_view->setProperty("shutterShare", 1);
        }
        if (m_scene)
            m_scene->endMoments();
        m_moments.reset();
        m_waiting = m_drawing = false;
    }
    if (m_view) {
        m_view->setProperty("lensOn", false);
        m_view->setProperty("lensShift", QVector2D());
    }
    m_view = nullptr;
    emit runningChanged();
}
