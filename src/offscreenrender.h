#pragma once

#include <QImage>
#include <QSize>
#include <QString>
#include <QUrl>
#include <QVariantMap>
#include <memory>

#include "backend.h"

// Renders the scene from its active camera at its render settings, through
// RenderScene.qml in a window of its own that is never shown on screen, for
// the command line: the platform must be one that draws without a display
// (offscreen), and Qt Quick must be on the GPU (QT_QUICK_BACKEND=rhi), or
// Qt Quick 3D draws nothing. It runs the event loop until the image is
// back. Returns the image, or a null one with problem set: NoCamera,
// RenderNeedsGpu, or RenderFailed with Qt's own words in detail, if any.
QImage renderOffscreen(Backend *scene, SceneError::Kind *problem, QString *detail);

// The same, for many pictures of one scene: the window is made on the
// first render() and kept, so an animation's frames each cost a frame or
// two of drawing rather than a whole start. Each render() draws the scene
// as it shows then, so the caller sets the frame first; the window waits
// out a couple of frames for the change to reach the GPU before it grabs.
// After a problem every later render() gives it again.
//
// Made with a source, it draws that QML instead (look's LookScene.qml): its
// root is made with the Backend as "objects", the scene needs no camera, and
// each render() is at the size given, the properties set on the root first,
// so one window draws many views of one scene.
class OffscreenRenderer {
public:
    explicit OffscreenRenderer(Backend *scene);
    OffscreenRenderer(Backend *scene, const QUrl &source);
    ~OffscreenRenderer();
    QImage render(SceneError::Kind *problem, QString *detail);
    QImage render(const QSize &size, const QVariantMap &properties, SceneError::Kind *problem, QString *detail);

    // Of the last render(): how far the farthest went while the shutter was open,
    // in pixels, and how many moments of it were drawn, 0 for a still.
    double farthest() const { return m_farthest; }
    int moments() const { return m_moments; }

private:
    struct Window;
    QImage draw(const QSize &size, const QVariantMap &properties, SceneError::Kind *problem, QString *detail);
    Backend *m_scene;
    QUrl m_source{"qrc:/RenderScene.qml"};
    std::unique_ptr<Window> m_window;
    SceneError::Kind m_problem = SceneError::None;
    QString m_detail;
    double m_farthest = 0;
    int m_moments = 0;
};
