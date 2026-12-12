#pragma once

#include <QImage>
#include <QString>

#include "backend.h"

// Renders the scene from its active camera at its render settings, through
// RenderScene.qml in a window of its own that is never shown on screen, for
// the command line: the platform must be one that draws without a display
// (offscreen), and Qt Quick must be on the GPU (QT_QUICK_BACKEND=rhi), or
// Qt Quick 3D draws nothing. It runs the event loop until the image is
// back. Returns the image, or a null one with problem set: NoCamera,
// RenderNeedsGpu, or RenderFailed with Qt's own words in detail, if any.
QImage renderOffscreen(Backend *scene, SceneError::Kind *problem, QString *detail);
