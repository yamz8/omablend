#include "offscreenrender.h"

#include <limits>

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
#include "lensrender.h"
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

// The window and what it shows, made once and kept between renders.
struct OffscreenRenderer::Window {
    QQmlEngine engine;
    QQuickWindow window;
    std::unique_ptr<QObject> root;
    QQuickItem *view = nullptr;
    QSize size;
    bool failed = false;
    QString error;
    int frames = 0;
};

OffscreenRenderer::OffscreenRenderer(Backend *scene) : m_scene(scene) {}

OffscreenRenderer::OffscreenRenderer(Backend *scene, const QUrl &source)
    : m_scene(scene), m_source(source) {}

OffscreenRenderer::~OffscreenRenderer() {
    // The view goes before the engine that made it.
    if (m_window)
        m_window->root.reset();
}

QImage renderOffscreen(Backend *scene, SceneError::Kind *problem, QString *detail) {
    OffscreenRenderer renderer(scene);
    return renderer.render(problem, detail);
}

QImage OffscreenRenderer::render(SceneError::Kind *problem, QString *detail) {
    *problem = SceneError::None;
    if (m_problem == SceneError::None && m_scene->activeCameraId() < 0) {
        *problem = SceneError::NoCamera;
        return {};
    }
    const QSize size(m_scene->renderWidth(), m_scene->renderHeight());
    // The pictures are ready before the view asks, so the saved frame includes
    // the vary. The window does not wait: it shows the last ones meanwhile.
    m_scene->prepareVaryPictures(size);
    return draw(size, {}, problem, detail);
}

QImage OffscreenRenderer::render(const QSize &size, const QVariantMap &properties, SceneError::Kind *problem,
                                 QString *detail) {
    *problem = SceneError::None;
    m_scene->prepareVaryPictures(size, properties);
    return draw(size, properties, problem, detail);
}

QImage OffscreenRenderer::draw(const QSize &size, const QVariantMap &properties, SceneError::Kind *problem,
                               QString *detail) {
    auto fail = [&](SceneError::Kind kind) {
        m_problem = kind;
        m_detail = *detail;
        *problem = kind;
        return QImage();
    };
    if (m_problem != SceneError::None) {
        *detail = m_detail;
        *problem = m_problem;
        return {};
    }
    // The software renderer would never draw a frame of Qt Quick 3D, so
    // it is refused before anything waits on one.
    if (software(QQuickWindow::graphicsApi()) || QQuickWindow::sceneGraphBackend() == "software")
        return fail(SceneError::RenderNeedsGpu);
    const bool starting = !m_window;
    if (starting) {
        registerQmlTypes();
        m_window = std::make_unique<Window>();
        Window &w = *m_window;
        QQmlComponent component(&w.engine, m_source);
        w.window.setColor(Qt::transparent);
        w.window.resize(size);
        QVariantMap initial = properties;
        initial.insert("objects", QVariant::fromValue(m_scene));
        w.root.reset(component.createWithInitialProperties(initial));
        w.view = qobject_cast<QQuickItem *>(w.root.get());
        if (!w.view) {
            *detail = component.errorString();
            return fail(SceneError::RenderFailed);
        }
        w.view->setParentItem(w.window.contentItem());
        // Where there is no GPU at all the scene graph can't start, and Qt
        // ends the program unless someone takes the error.
        QObject::connect(&w.window, &QQuickWindow::sceneGraphError, &w.window,
                         [&w](QQuickWindow::SceneGraphError, const QString &message) {
                             w.failed = true;
                             w.error = message;
                         });
        // Each frame asks for the next, as the scene graph only draws a
        // window that changed.
        QObject::connect(&w.window, &QQuickWindow::frameSwapped, &w.window, [&w] {
            ++w.frames;
            w.window.update();
        });
        w.window.show();
    }
    Window &w = *m_window;
    // The meshes of the frame before are JavaScript's to let go of, which
    // doesn't know how large they are and would leave them for hundreds of
    // frames.
    if (!starting)
        w.engine.collectGarbage();
    if (!starting)
        for (auto it = properties.cbegin(); it != properties.cend(); ++it)
            w.root->setProperty(it.key().toUtf8().constData(), it.value());
    if (!starting && w.root->metaObject()->indexOfMethod("lightRoom()") >= 0)
        QMetaObject::invokeMethod(w.root.get(), "lightRoom");
    if (w.size != size) {
        w.size = size;
        w.window.resize(size);
        // One pixel of the view is one of the image, whatever the scale.
        w.view->setSize(QSizeF(size) / w.window.effectiveDevicePixelRatio());
    }
    // At the start a frame or two for the scene graph to start and the
    // scene to load its meshes; Qt Quick 3D draws a whole frame at once,
    // shadows and all. After, two for the frame just shown to be drawn.
    const int wanted = w.frames + (starting ? 3 : 2);
    // Several renders at once, as agents run them, share one graphics card
    // and take far longer than one does alone.
    constexpr int patience = 120000;
    const QString late = "No frame was drawn within two minutes; the computer may be busy with other renders.";
    const auto drawsInSoftware = [&] {
        return w.window.rendererInterface() && software(w.window.rendererInterface()->graphicsApi());
    };
    w.window.update();
    if (!waitFor([&] { return w.frames >= wanted || drawsInSoftware() || w.failed; }, patience) || w.failed) {
        if (w.failed) {
            *detail = w.error;
            return fail(SceneError::RenderNeedsGpu);
        }
        if (!drawsInSoftware())
            *detail = late;
        return fail(drawsInSoftware() ? SceneError::RenderNeedsGpu : SceneError::RenderFailed);
    }
    if (drawsInSoftware())
        return fail(SceneError::RenderNeedsGpu);
    // A camera with a blur is drawn through its lens, a frame for each
    // point on it, and averaged; one without is grabbed once, as before.
    if (w.view->property("lensOn").isValid()) {
        LensRender lens;
        QImage averaged;
        bool finished = false;
        QObject::connect(&lens, &LensRender::finished, &w.window, [&](const QVariant &image) {
            averaged = image.value<QImage>();
            finished = true;
        });
        // The blur is as wide as it is in the whole picture, of which this may
        // be a part.
        const double share = w.view->property("region").toRectF().height();
        const bool blurs = lens.start(w.view, m_scene, size, share > 0 ? int(size.height() / share) : size.height());
        m_farthest = lens.farthest(), m_moments = lens.moments();
        if (blurs) {
            // It may take hundreds of frames, so only one that is long in coming
            // is given up on.
            QElapsedTimer quiet;
            quiet.start();
            QObject::connect(&lens, &LensRender::progressed, &w.window, [&] { quiet.start(); });
            const bool came = waitFor([&] { return finished || w.failed || quiet.elapsed() > patience; }, std::numeric_limits<int>::max()) && finished;
            if (!came || averaged.isNull()) {
                if (!came && !w.failed)
                    *detail = late;
                lens.cancel();
                return fail(SceneError::RenderFailed);
            }
            return averaged;
        }
    }
    QSharedPointer<QQuickItemGrabResult> grab = w.view->grabToImage(size);
    bool ready = false;
    if (grab)
        QObject::connect(grab.data(), &QQuickItemGrabResult::ready, &w.window, [&] { ready = true; });
    if (grab && !waitFor([&] { return ready; }, patience))
        *detail = late;
    if (!grab || !ready || grab->image().isNull())
        return fail(SceneError::RenderFailed);
    return grab->image();
}
