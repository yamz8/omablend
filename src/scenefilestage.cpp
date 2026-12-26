#include "scenefileparts.h"

#include <QJsonObject>
#include <charconv>
#include <cmath>

#include "cuts.h"
#include "depthoffield.h"

// Lights, cameras and render settings in the file.

using namespace scenefile;

namespace scenefile {

// A light's or camera's own settings, only those that differ from a new
// one's, so a file says no more than it must.
void writeStaging(const SceneObject &object, QJsonObject *entry) {
    const SceneObject fresh;
    if (object.isLight()) {
        QJsonObject light;
        if (object.strength != fileStrength(object.kind))
            light.insert("strength", shortest(object.strength));
        if (object.kind == "spot" && object.spotAngle != fresh.spotAngle)
            light.insert("angle", shortest(object.spotAngle));
        if (object.kind == "area") {
            if (object.panel.disc)
                light.insert("shape", panelShapeName(true));
            if (object.panel.width != fresh.panel.width)
                light.insert("width", shortest(object.panel.width));
            if (!object.panel.disc && object.panel.height != fresh.panel.height)
                light.insert("height", shortest(object.panel.height));
        }
        if (!object.castsShadow)
            light.insert("shadows", false);
        if (!light.isEmpty())
            entry->insert("light", light);
    } else {
        QJsonObject camera;
        if (object.fieldOfView != fresh.fieldOfView)
            camera.insert("fov", shortest(object.fieldOfView));
        if (object.parallelHeight > 0)
            camera.insert("height", shortest(object.parallelHeight));
        if (object.activeCamera)
            camera.insert("active", true);
        // Depth of field, only when set (see depthoffield.h).
        if (object.focus > 0)
            camera.insert("focus", shortest(object.focus));
        if (object.blur > 0)
            camera.insert("blur", shortest(object.blur));
        if (!camera.isEmpty())
            entry->insert("camera", camera);
    }
}

} // namespace scenefile

namespace {

// A number in a range, or false.
bool numberIn(const QJsonValue &value, float low, float high, float *out) {
    if (!value.isDouble() || !std::isfinite(value.toDouble()) || value.toDouble() < low || value.toDouble() > high)
        return false;
    *out = float(value.toDouble());
    return true;
}

} // namespace

namespace scenefile {

// The settings a light or camera entry has, each checked, or false with the
// field that is wrong.
bool readStaging(const QJsonObject &entry, SceneObject *object, QString *field) {
    const bool light = object->isLight();
    const QString key = light ? "light" : "camera";
    if (entry.contains(light ? "camera" : "light")) {
        *field = light ? "camera" : "light";
        return false;
    }
    object->strength = fileStrength(object->kind);
    if (!entry.contains(key))
        return true;
    *field = key;
    if (!entry.value(key).isObject())
        return false;
    const QJsonObject settings = entry.value(key).toObject();
    if (light) {
        if (settings.contains("strength") && !numberIn(settings.value("strength"), 0, maxStrength, &object->strength))
            return false;
        if (settings.contains("angle")
            && (object->kind != "spot" || !numberIn(settings.value("angle"), minSpotAngle, maxSpotAngle, &object->spotAngle)))
            return false;
        for (const char *key : {"width", "height", "shape"})
            if (settings.contains(key) && object->kind != "area")
                return false;
        LightPanel &panel = object->panel;
        if ((settings.contains("width") && !numberIn(settings.value("width"), LightPanel::minSize, LightPanel::maxSize, &panel.width))
            || (settings.contains("height") && !numberIn(settings.value("height"), LightPanel::minSize, LightPanel::maxSize, &panel.height))
            || (settings.contains("shape") && !panelShapeFrom(settings.value("shape").toString(), &panel.disc)))
            return false;
        if (settings.contains("shadows") && !settings.value("shadows").isBool())
            return false;
        object->castsShadow = settings.value("shadows").toBool(true);
    } else {
        if (settings.contains("fov")
            && !numberIn(settings.value("fov"), minFieldOfView, maxFieldOfView, &object->fieldOfView))
            return false;
        // Compared as written, as focus is below.
        if (const QJsonValue height = settings.value("height"); settings.contains("height")) {
            if (!height.isDouble() || (height.toDouble() != 0 && !(height.toDouble() >= minParallelHeight && height.toDouble() <= maxParallelHeight)))
                return false;
            object->parallelHeight = float(height.toDouble());
        }
        if (settings.contains("active") && !settings.value("active").isBool())
            return false;
        object->activeCamera = settings.value("active").toBool(false);
        // Compared as written, so 0.05 itself is in range though it is a
        // hair under the float nearest it.
        const QJsonValue focus = settings.value("focus");
        if (settings.contains("focus")
            && (!focus.isDouble() || !(focus.toDouble() >= minFocus && focus.toDouble() <= maxFocus)))
            return false;
        if (settings.contains("focus"))
            object->focus = float(focus.toDouble());
        if (settings.contains("blur") && !numberIn(settings.value("blur"), 0, maxBlur, &object->blur))
            return false;
    }
    return true;
}

QJsonObject renderToJson(const RenderSettings &render) {
    QJsonObject json;
    const RenderSettings defaults;
    if (render.width != defaults.width || render.height != defaults.height)
        json.insert("width", render.width), json.insert("height", render.height);
    if (render.background != defaults.background)
        json.insert("background", colorName(render.background));
    if (render.transparent)
        json.insert("transparent", true);
    if (render.view.exposure != 0)
        json.insert("exposure", render.view.exposure);
    if (render.view.filmic)
        json.insert("view", viewName(true));
    if (render.view.whiteBalance != PictureView::neutral)
        json.insert("whiteBalance", render.view.whiteBalance);
    if (render.shutter != 0)
        json.insert("shutter", render.shutter);
    if (render.halo)
        json.insert("halo", *render.halo);
    if (!render.environment.key.isEmpty())
        json.insert("studioKey", render.environment.key);
    return json;
}

bool renderFromJson(const QJsonValue &value, RenderSettings *render, QString *field) {
    *field = "render";
    if (!value.isObject())
        return false;
    const QJsonObject json = value.toObject();
    for (const char *size : {"width", "height"}) {
        if (!json.contains(size))
            continue;
        const double number = json.value(size).toDouble(-1);
        if (!json.value(size).isDouble() || number != std::floor(number) || number < RenderSettings::minSize
            || number > RenderSettings::maxSize) {
            *field = size;
            return false;
        }
        (qstrcmp(size, "width") == 0 ? render->width : render->height) = int(number);
    }
    if (json.contains("background")) {
        const QString color = json.value("background").toString();
        if (!color.startsWith('#') || !QColor::isValidColorName(color)) {
            *field = "background";
            return false;
        }
        render->background = QColor::fromString(color);
    }
    if (json.contains("transparent")) {
        if (!json.value("transparent").isBool()) {
            *field = "transparent";
            return false;
        }
        render->transparent = json.value("transparent").toBool();
    }
    const auto number = [&](const char *name, double low, double high, double *to) {
        const QJsonValue given = json.value(QLatin1String(name));
        if (given.isUndefined())
            return true;
        *field = name;
        if (!given.isDouble() || !(given.toDouble() >= low && given.toDouble() <= high))
            return false;
        *to = given.toDouble();
        return true;
    };
    if (!number("exposure", -PictureView::maxExposure, PictureView::maxExposure, &render->view.exposure)
        || !number("whiteBalance", PictureView::coolest, PictureView::warmest, &render->view.whiteBalance)
        || !number("shutter", 0, RenderSettings::maxShutter, &render->shutter))
        return false;
    if (json.contains("view") && !viewFromName(json.value("view").toString(), &render->view.filmic)) {
        *field = "view";
        return false;
    }
    if (json.contains("halo")) {
        if (!json.value("halo").isBool()) {
            *field = "halo";
            return false;
        }
        render->halo = json.value("halo").toBool();
    }
    if (json.contains("studioKey")) {
        render->environment.key = json.value("studioKey").toString();
        if (!EnvironmentFile::keyChoices().contains(render->environment.key)) {
            *field = "studioKey";
            return false;
        }
    }
    return true;
}

} // namespace scenefile
