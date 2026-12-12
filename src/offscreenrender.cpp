#include "offscreenrender.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QTimer>
#include <functional>
#include <memory>

#include "backend.h"
#include "qmltypes.h"

namespace {
// Runs the event loop until done() or the time is up.
bool waitFor(const std::function<bool()> &done, int milliseconds) {
    QElapsedTimer timer;
    timer.start();
    while (!done()) {
        if (timer.elapsed() > milliseconds)
            return false;
        QEventLoop loop;
        QTimer::singleShot(5, &loop, &QEventLoop::quit);
        loop.exec();
    }
    return true;
}

bool software(QSGRendererInterface::GraphicsApi api) {
    return api == QSGRendererInterface::Software || api == QSGRendererInterface::OpenVG;
}
} // namespace

QImage renderOffscreen(Backend *scene, SceneError::Kind *problem, QString *detail) {
    *problem = SceneError::None;
    if (scene->activeCameraId() < 0) {
        *problem = SceneError::NoCamera;
        return {};
    }
    // The software renderer would never draw a frame of Qt Quick 3D, so
    // it is refused before anything waits on one.
    if (software(QQuickWindow::graphicsApi()) || QQuickWindow::sceneGraphBackend() == "software") {
        *problem = SceneError::RenderNeedsGpu;
        return {};
    }
    const QSize size(scene->renderWidth(), scene->renderHeight());
    registerQmlTypes();
    QQmlEngine engine;
    QQmlComponent component(&engine, QUrl("qrc:/RenderScene.qml"));
    QQuickWindow window;
    window.setColor(Qt::transparent);
    window.resize(size);
    std::unique_ptr<QObject> root(component.createWithInitialProperties({{"objects", QVariant::fromValue(scene)}}));
    auto *view = qobject_cast<QQuickItem *>(root.get());
    if (!view) {
        *problem = SceneError::RenderFailed;
        *detail = component.errorString();
        return {};
    }
    view->setParentItem(window.contentItem());
    // Where there is no GPU at all the scene graph can't start, and Qt ends
    // the program unless someone takes the error.
    bool failed = false;
    QObject::connect(&window, &QQuickWindow::sceneGraphError, &window,
                     [&](QQuickWindow::SceneGraphError, const QString &message) {
                         failed = true;
                         *detail = message;
                     });
    // Each frame asks for the next, as the scene graph only draws a window
    // that changed.
    int frames = 0;
    QObject::connect(&window, &QQuickWindow::frameSwapped, &window, [&] {
        ++frames;
        window.update();
    });
    window.show();
    // One pixel of the view is one of the image, whatever the scale.
    const qreal ratio = window.effectiveDevicePixelRatio();
    view->setSize(QSizeF(size) / ratio);
    // A frame or two for the scene graph to start and the scene to load
    // its meshes; Qt Quick 3D draws a whole frame at once, shadows and all.
    const auto drawsInSoftware = [&] {
        return window.rendererInterface() && software(window.rendererInterface()->graphicsApi());
    };
    if (!waitFor([&] { return frames >= 3 || drawsInSoftware() || failed; }, 20000) || failed) {
        if (failed) {
            *problem = SceneError::RenderNeedsGpu;
            return {};
        }
        *problem = software(window.rendererInterface()->graphicsApi()) ? SceneError::RenderNeedsGpu
                                                                         : SceneError::RenderFailed;
        return {};
    }
    if (software(window.rendererInterface()->graphicsApi())) {
        *problem = SceneError::RenderNeedsGpu;
        return {};
    }
    QSharedPointer<QQuickItemGrabResult> grab = view->grabToImage(size);
    bool ready = false;
    if (grab)
        QObject::connect(grab.data(), &QQuickItemGrabResult::ready, &window, [&] { ready = true; });
    if (!grab || !waitFor([&] { return ready; }, 20000) || grab->image().isNull()) {
        *problem = SceneError::RenderFailed;
        return {};
    }
    return grab->image();
}
