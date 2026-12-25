#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QSize>
#include <QVariant>

#include "depthoffield.h"

class Backend;
class QQuickItemGrabResult;

// Draws a RenderScene through its camera's lens: a frame for each point of
// the lens plan (see depthoffield.h), the eye moved there and the view
// sheared so the focus plane stays put, each grabbed and averaged in linear
// light, then handed over as one picture. F12's render, an animation's
// frames in the window and every render on the command line go through it,
// so they blur alike.
//
// start() says whether it began: a camera with no blur needs none of it, and
// the caller then grabs the view once, as it always did. Once begun it ends
// with exactly one finished(), the image null when a grab failed. The view
// is given its lens properties (lensOn, lensFocus, lensShift) while it runs
// and lensOn is turned off again at the end.
class LensRender : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool running READ running NOTIFY runningChanged)
    // How many frames the last start() draws, and how many are done.
    Q_PROPERTY(int samples READ samples NOTIFY runningChanged)
    Q_PROPERTY(int done READ done NOTIFY progressed)

public:
    explicit LensRender(QObject *parent = nullptr);

    bool running() const { return m_view != nullptr; }
    int samples() const { return int(m_plan.samples.size()); }
    int done() const { return m_accumulator.count(); }
    // Milliseconds the last finished run took.
    qint64 elapsed() const { return m_elapsed; }

    // Begins drawing view (a RenderScene) of the scene's active camera as it
    // shows now, each frame grabbed at grabSize (as the caller's own grab
    // would be) and the plan made for a picture `height` pixels high. False,
    // with nothing begun, when the camera has no blur or a run is under way.
    Q_INVOKABLE bool start(QQuickItem *view, QObject *scene, const QSize &grabSize, int height);
    // The same with a plan made already (tests, and the command line's).
    bool start(QQuickItem *view, const LensPlan &plan, const QSize &grabSize);
    // Stops without a finished().
    Q_INVOKABLE void cancel();

signals:
    void runningChanged();
    void progressed();
    // The averaged picture, as a QImage, or null when a grab failed.
    void finished(const QVariant &image);

private:
    void next();
    void grab();
    void grabbed();
    void stop();

    QPointer<QQuickItem> m_view;
    LensPlan m_plan;
    QSize m_grabSize;
    LensAccumulator m_accumulator;
    LensAccumulator m_blank; // As it begins for this scene.
    QSharedPointer<QQuickItemGrabResult> m_grab;
    QElapsedTimer m_timer;
    qint64 m_elapsed = 0;
};
