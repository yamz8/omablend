#include "lensrender.h"

#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QVector2D>

#include "backend.h"

LensRender::LensRender(QObject *parent) : QObject(parent) {}

bool LensRender::start(QQuickItem *view, QObject *scene, const QSize &grabSize, int height) {
    auto *backend = qobject_cast<Backend *>(scene);
    if (!backend || running())
        return false;
    const QVector<SceneObject> &objects = backend->objects();
    for (const SceneObject &object : objects)
        if (object.id == backend->activeCameraId()) {
            const RenderSettings settings = backend->renderSettings();
            m_blank = LensAccumulator(settings.view.filmic, settings.background, settings.transparent);
            return start(view, lensPlan(objects, object, height), grabSize);
        }
    return false;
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
    if (m_view) {
        m_view->setProperty("lensOn", false);
        m_view->setProperty("lensShift", QVector2D());
    }
    m_view = nullptr;
    emit runningChanged();
}
