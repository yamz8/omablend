#pragma once

#include <QImage>
#include <QString>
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
class OffscreenRenderer {
public:
    explicit OffscreenRenderer(Backend *scene);
    ~OffscreenRenderer();
    QImage render(SceneError::Kind *problem, QString *detail);

private:
    struct Window;
    Backend *m_scene;
    std::unique_ptr<Window> m_window;
    SceneError::Kind m_problem = SceneError::None;
    QString m_detail;
};
