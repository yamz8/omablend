#pragma once

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QQuickItem>
#include <QSize>
#include <QVariant>

#include <memory>

#include "depthoffield.h"

class Backend;
class QQuickItemGrabResult;
class ShutterMoments;

// Draws a RenderScene through its camera's lens, and for as long as its shutter
// is open: many frames that come to one picture. F12's render, an animation's
// frames in the window and every render on the command line go through it, so
// they blur alike.
//
// Through a lens alone, there is a frame for each point of the lens plan (see
// depthoffield.h), the eye moved there and the view sheared so the focus plane
// stays put, each grabbed and averaged in linear light.
//
// Where something moves while the shutter is open, there is one for each of its
// moments (see shuttermoments.h), which the view adds up itself, as light and
// not as a picture (see ShutterEffect.qml), so only the last is grabbed. With a
// lens as well each moment is seen from another point of it. The scene shows
// its moments to every view of it meanwhile.
//
// start() says whether it began: a camera with no blur, with nothing that
// moves, needs none of it, and the caller then grabs the view once, as it
// always did. Once begun it ends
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
    ~LensRender() override;

    bool running() const { return m_view != nullptr; }
    int samples() const { return int(m_plan.samples.size()); }
    int done() const { return m_moments ? m_moment : m_accumulator.count(); }
    // Of the last start(): how many moments of an open shutter it draws, 0 where
    // nothing moves enough to see, and how far in pixels the farthest goes.
    int moments() const { return m_momentCount; }
    double farthest() const { return m_farthest; }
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
    void nextMoment();
    void aboutToDraw();
    void drawn();

    QPointer<QQuickItem> m_view;
    LensPlan m_plan;
    QSize m_grabSize;
    LensAccumulator m_accumulator;
    LensAccumulator m_blank; // As it begins for this scene.
    // Of a picture with motion blur: which moment is shown, whether it waits to
    // be drawn, and whether it is in the frame now being drawn.
    QPointer<Backend> m_scene;
    std::unique_ptr<ShutterMoments> m_moments;
    int m_moment = 0, m_momentCount = 0;
    double m_farthest = 0;
    bool m_waiting = false, m_drawing = false;
    QSharedPointer<QQuickItemGrabResult> m_grab;
    QElapsedTimer m_timer;
    qint64 m_elapsed = 0;
};
