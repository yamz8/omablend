#pragma once

#include <QColor>
#include <QImage>
#include <QObject>
#include <QQuaternion>
#include <QSize>
#include <QString>
#include <QVector3D>
#include <QVector>
#include <functional>
#include <memory>

#include "pictureview.h"

struct Environment;
struct SceneObject;

// From where the live picture is taken, and how large it is.
struct LiveView {
    QVector3D position;
    QQuaternion rotation;
    float fieldOfView = 50; // Vertical, in degrees.
    float parallelHeight = 0; // Scene units from top to bottom without perspective (see PathTrace::Eye).
    // The lens, as a camera has it (see depthoffield.h): 0 for the free view,
    // which is sharp all over. A focus of 0 is on what is in the middle.
    float blur = 0, focus = 0;
    QSize size; // In real pixels.
    // What is seen past the scene, where the environment isn't shown behind
    // it. It may be clear, for the picture to be laid over something.
    QColor background{"#404040"};
    PictureView picture; // How the light is made into it.
    bool halo = false;   // Whether what glows has its halo (see halo.h).

    bool operator==(const LiveView &other) const {
        return position == other.position && rotation == other.rotation && fieldOfView == other.fieldOfView && parallelHeight == other.parallelHeight && blur == other.blur
            && focus == other.focus && size == other.size && background == other.background && picture == other.picture && halo == other.halo;
    }
    bool operator!=(const LiveView &other) const { return !(*this == other); }
};

namespace PathTrace {
struct SceneCopy;
}

// The traced render (pathtrace.h) as a picture that is there soon and clears
// up for as long as nothing changes, for the window's traced view.
//
// Everything here is called and signalled on one thread, the window's, and
// nothing here waits for the tracing, which other threads do at the lowest
// priority: at most four, and none once the picture is done. The one call
// that may take a while is setScene(), which finishes the mesh of an object
// whose modifiers haven't been worked out yet; the window has mostly drawn
// it by then, which works it out.
//
// ## Using it
//
//     live.setView(view); live.setScene(backend->objects(), backend->environment());
//
// starts it, in either order. Call either again on a change: what was being
// traced is dropped, picture() is null at once, and it starts anew a moment
// after the last change (startDelay), so a burst of them is one start.
// While something is dragged, the view is turned or an animation plays, call
// hold(), and resume() when it ends. Changes may be told while it is held,
// and only the last of each counts, so setScene() can wait until just before
// resume(). A hold with no change keeps the picture and goes on after it.
//
// So the window shows picture() whenever it isn't null, stretched over the
// view, and the material preview whenever it is.
//
// ## The picture
//
// Format_RGBA8888_Premultiplied, which Qt Quick uploads as it is, and sRGB:
// ready to be shown. It is exactly LiveView::size, but for the first one
// after a change, which is a quarter as wide and as high (rounded up) and is
// to be scaled up smoothly.
//
// Its light is the material preview's: the same lamps at the same strengths
// give a surface the same brightness, by the same exposure and view, and
// background is exactly the colour given. It differs above 0.6 of full
// white, where it eases towards white and the preview goes straight on and
// clips, so highlights are a little darker here and keep their shape; and it
// has the light that bounces, so a corner or a closed room is brighter. It is
// the picture `omablend render --traced` makes, at wanted() samples.
class LiveTrace : public QObject {
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    Q_PROPERTY(int samples READ samples NOTIFY pictureChanged)
    Q_PROPERTY(int wanted READ wanted CONSTANT)

public:
    enum State {
        Off,       // Not started, or stopped, or with no view to trace.
        Held,      // Held; picture() may still be one from before.
        Preparing, // Nothing of what is there now has been traced yet.
        Refining,  // There is a picture, and a better one is on the way.
        Done,      // It has all the samples wanted. Nothing runs.
        Failed,    // It can't: see problem().
    };
    Q_ENUM(State)

    explicit LiveTrace(QObject *parent = nullptr);
    // Stops, and waits the moment that takes.
    ~LiveTrace() override;

    // Whether this Omablend can trace at all: built with Embree.
    static bool available();
    // Milliseconds from the last change to the start.
    static constexpr int startDelay = 50;

    // The objects as shown (Backend::objects()): with the frame's animation
    // and what a drag previews. The hidden are left out here. Nothing of the
    // list is kept, only a copy that no other thread can harm.
    // particles, if any, are written into the copy by whoever has them
    // (pathgrains.h), as they go by more than what is shown.
    void setScene(const QVector<SceneObject> &shown, const Environment &environment, const std::function<void(PathTrace::SceneCopy *)> &particles = {});
    // One the same as before changes nothing.
    void setView(const LiveView &view);
    // These two set a mark and return; the threads see it by themselves.
    void hold();
    void resume();
    // As when it was made: lets go of the scene and the picture. The view is
    // kept, and the next setScene() starts it again.
    void stop();

    // Null until there is one of the scene and view as they are now. Cheap:
    // the pixels are shared.
    QImage picture() const;
    // Paths per pixel in picture(), of how many. 0 with no picture; 1 for the
    // small first one too.
    int samples() const;
    int wanted() const;
    State state() const;
    // In English, as pathtrace.h gives it; empty unless state() is Failed.
    QString problem() const;

signals:
    void pictureChanged();
    void stateChanged();

private:
    struct Shared;
    void restart(bool changed);
    void take(quint64 turn, const QImage &picture, int samples, const QString &problem);
    void update();

    std::shared_ptr<Shared> m_shared;
    LiveView m_view;
    QImage m_picture;
    QString m_problem;
    int m_samples = 0;
    bool m_hasScene = false, m_held = false;
    State m_state = Off;
};
