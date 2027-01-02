#pragma once

#include <QColor>
#include <QPointer>
#include <QQuickItem>
#include <QTimer>

#include "backend.h"
#include "environment.h"
#include "livetrace.h"
#include "orbitcamera.h"

// The viewport's traced view: the scene as `render --traced` draws it, from
// where the view is, clearing up for as long as nothing changes.
//
// It lies under the 3D view and draws only the picture. While there is one
// (shown) the 3D view leaves its objects' surfaces out, though they still
// hide what is behind them, so the grid, the selection and everything edit
// mode draws lie over the picture as they do over the material preview. While
// there is none, as during a change and a moment after, the 3D view draws the
// material preview, and nothing here shows.
//
// Looked at through the scene's camera it has the blur a render has, of the lens
// and of what moves while the shutter is open. The free view is there to work in
// and has neither: it is sharp all over, and nothing is worked out for it.
class TracedView : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(Backend *scene READ scene WRITE setScene NOTIFY sceneChanged)
    Q_PROPERTY(OrbitCamera *camera READ camera WRITE setCamera NOTIFY cameraChanged)
    // Off lets go of the scene and the picture, and nothing runs.
    Q_PROPERTY(bool on READ on WRITE setOn NOTIFY onChanged)
    // Something is being dragged out or plays: nothing is traced until it
    // ends, so it has the whole processor.
    Q_PROPERTY(bool busy READ busy WRITE setBusy NOTIFY busyChanged)
    Q_PROPERTY(QColor background READ background WRITE setBackground NOTIFY backgroundChanged)
    // Whether this Omablend can trace at all.
    Q_PROPERTY(bool available READ available CONSTANT)
    // There is a picture of the scene and the view as they are now.
    Q_PROPERTY(bool shown READ shown NOTIFY progressed)
    // Paths per pixel in it, of how many.
    Q_PROPERTY(int samples READ samples NOTIFY progressed)
    Q_PROPERTY(int wanted READ wanted CONSTANT)
    Q_PROPERTY(bool failed READ failed NOTIFY progressed)

public:
    explicit TracedView(QQuickItem *parent = nullptr);

    Backend *scene() const { return m_scene; }
    void setScene(Backend *scene);
    OrbitCamera *camera() const { return m_camera; }
    void setCamera(OrbitCamera *camera);
    bool on() const { return m_on; }
    void setOn(bool on);
    bool busy() const { return m_busy; }
    void setBusy(bool busy);
    QColor background() const { return m_background; }
    void setBackground(const QColor &background);

    bool available() const { return LiveTrace::available(); }
    bool shown() const { return m_on && !m_stale && !m_trace.picture().isNull(); }
    int samples() const { return shown() ? m_trace.samples() : 0; }
    int wanted() const { return m_trace.wanted(); }
    // What is shown, or none.
    QImage picture() const { return shown() ? m_trace.picture() : QImage(); }
    // Whether what moves is blurred in it, besides particles, which always are
    // through the camera where the shutter is open.
    bool blurred() const { return shown() && m_trace.blurred(); }
    bool failed() const { return m_on && !m_stale && m_trace.state() == LiveTrace::Failed; }

signals:
    void sceneChanged();
    void cameraChanged();
    void onChanged();
    void busyChanged();
    void backgroundChanged();
    void progressed();

protected:
    QSGNode *updatePaintNode(QSGNode *old, UpdatePaintNodeData *) override;
    void geometryChange(const QRectF &now, const QRectF &before) override;
    void itemChange(ItemChange change, const ItemChangeData &data) override;

private:
    // What the picture goes by besides the objects as shown: for particles, and
    // for how things go while the shutter is open.
    struct Behind {
        int frame = 0;
        Timing timing;
        QVector<SceneObject> stored;
        double shutter = 0;
        int camera = -1; // The row of the one looked through.
        bool operator==(const Behind &other) const {
            return frame == other.frame && timing == other.timing && shutter == other.shutter && camera == other.camera && stored == other.stored;
        }
    };
    Behind behindNow() const;
    Behind m_behind;
    // The row of the camera looked through, or -1 in the free view.
    int cameraRow() const;
    // The view as it is now, looked through a camera or not.
    LiveView viewNow() const;
    // Something may have changed. If it did, the picture is of what was, and
    // the tracer is told once the changes have stopped coming: a slider sends
    // one for every pixel it moves, and each may be a large scene to look at.
    void look();
    void tell();

    QPointer<Backend> m_scene;
    QPointer<OrbitCamera> m_camera;
    bool m_on = false, m_busy = false;
    QColor m_background{"#404040"};
    LiveTrace m_trace;
    QTimer m_settle;
    // The tracer hasn't been told of what is there now.
    bool m_stale = true;
    // What it was told last. The objects share their data with the scene's,
    // so holding them costs nothing until one changes, and seeing that none
    // did takes no time.
    QVector<SceneObject> m_objects;
    Environment m_environment;
    LiveView m_view;
    bool m_newPicture = false;
};
