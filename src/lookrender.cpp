#include "lookrender.h"

#include "backend.h"
#include "offscreenrender.h"

QVector<QImage> drawLookViews(Backend *backend, const QVector<LookView> &views, QString *error) {
    OffscreenRenderer renderer(backend, QUrl("qrc:/LookScene.qml"));
    const QVector<SceneObject> objects = backend->objects();
    QVariantList colors;
    for (int row = 0; row < objects.size(); ++row)
        colors << lookShade(objects[row].color, row);
    bool withCamera = false;
    for (const LookView &view : views)
        withCamera = withCamera || view.name == "camera";
    QVector<QImage> pictures;
    for (const LookView &view : views) {
        const QVariantMap properties{
            {"view", view.name == "camera" ? "camera" : view.orthographic ? "orthographic" : "perspective"},
            {"eyePosition", view.position},
            {"eyeRotation", view.rotation},
            {"fieldOfView", view.fieldOfView},
            {"pixelsPerUnit", view.pixelsPerUnit},
            {"clipFar", view.clipFar},
            {"withCamera", withCamera},
            {"region", view.region},
            {"colors", colors}};
        SceneError::Kind problem = SceneError::None;
        QString detail;
        const QImage image = renderer.render(view.area.size(), properties, &problem, &detail);
        if (problem == SceneError::RenderNeedsGpu) {
            *error = "Looking needs a GPU, and Qt found no GPU renderer here"
                + (detail.isEmpty() ? QString(".")
                                    : " (" + detail.trimmed().chopped(detail.trimmed().endsWith('.') ? 1 : 0) + ").")
                + " Offscreen, Qt reaches the GPU through an X display (XWayland on a Wayland desktop), so "
                  "DISPLAY must be set, and QT_QUICK_BACKEND must not be software.";
            return {};
        }
        if (image.isNull()) {
            backend->setRenderError(SceneError::RenderFailed);
            *error = detail.isEmpty() ? backend->error() : backend->error() + " " + detail.trimmed();
            return {};
        }
        pictures << image;
    }
    return pictures;
}
