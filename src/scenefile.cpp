#include "scenefile.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <charconv>
#include <cmath>
#include <utility>

#include "meshedit.h"
#include "meshes.h"

namespace {
// A float as the shortest decimal that reads back as the same float, so the
// file says 0.1 rather than 0.10000000149011612 and still round-trips exactly.
double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    // Read back with Qt rather than strtod, which follows the C locale and
    // would stop at the point under a Danish one.
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}

QJsonArray toArray(const QVector3D &vector) {
    return {shortest(vector.x()), shortest(vector.y()), shortest(vector.z())};
}

bool fromArray(const QJsonValue &value, QVector3D *vector) {
    const QJsonArray array = value.toArray();
    if (!value.isArray() || array.size() != 3)
        return false;
    float parts[3];
    for (int i = 0; i < 3; ++i) {
        if (!array[i].isDouble() || !std::isfinite(array[i].toDouble()))
            return false;
        parts[i] = float(array[i].toDouble());
    }
    *vector = {parts[0], parts[1], parts[2]};
    return true;
}

QString colorName(const QColor &color) {
    return color.name(color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb);
}

QJsonObject meshToJson(const PolyMesh &mesh) {
    QJsonArray vertices, faces;
    for (const QVector3D &vertex : mesh.vertices)
        vertices << toArray(vertex);
    for (const QVector<int> &face : mesh.faces) {
        QJsonArray corners;
        for (int corner : face)
            corners << corner;
        faces << corners;
    }
    return {{"vertices", vertices}, {"faces", faces}};
}

// A mesh as the file has it, or false for one that isn't whole: a vertex
// that isn't three numbers, or a face with fewer than three corners, a
// corner that isn't a vertex, or one corner twice. Vertices no face uses
// are dropped, as a mesh has none.
bool meshFromJson(const QJsonValue &value, PolyMesh *mesh) {
    const QJsonObject object = value.toObject();
    if (!value.isObject() || !object.value("vertices").isArray() || !object.value("faces").isArray())
        return false;
    PolyMesh read;
    for (const QJsonValue &vertex : object.value("vertices").toArray()) {
        QVector3D point;
        if (!fromArray(vertex, &point))
            return false;
        read.vertices << point;
    }
    for (const QJsonValue &face : object.value("faces").toArray()) {
        if (!face.isArray())
            return false;
        QVector<int> corners;
        for (const QJsonValue &corner : face.toArray()) {
            const double number = corner.toDouble(-1);
            if (!corner.isDouble() || number != std::floor(number) || number < 0 || number >= read.vertices.size())
                return false;
            corners << int(number);
        }
        read.faces << corners;
    }
    if (!isValidMesh(read))
        return false;
    *mesh = withoutUnusedVertices(read);
    return true;
}

// Indented JSON puts every number on a line of its own. A list of numbers
// (a position, a vertex, a face) reads better on one, and makes a mesh a
// few lines per face rather than a few dozen.
QByteArray tidy(const QByteArray &json) {
    // A list opens with a line break, which a string can't hold unescaped,
    // so a name that looks like a list is never touched.
    static const QRegularExpression numbers(QStringLiteral(
        "\\[\\n\\s*((?:-?[0-9][-+0-9.eE]*|true|false)(?:,\\s*(?:-?[0-9][-+0-9.eE]*|true|false))*)?\\s*\\]"));
    static const QRegularExpression space(QStringLiteral(",\\s*"));
    const QString text = QString::fromUtf8(json);
    QString out;
    out.reserve(text.size());
    qsizetype from = 0;
    for (auto it = numbers.globalMatch(text); it.hasNext();) {
        const QRegularExpressionMatch match = it.next();
        out += QStringView(text).mid(from, match.capturedStart() - from);
        out += '[' + match.captured(1).replace(space, ", ") + ']';
        from = match.capturedEnd();
    }
    out += QStringView(text).mid(from);
    return out.toUtf8();
}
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
        if (!object.castsShadow)
            light.insert("shadows", false);
        if (!light.isEmpty())
            entry->insert("light", light);
    } else {
        QJsonObject camera;
        if (object.fieldOfView != fresh.fieldOfView)
            camera.insert("fov", shortest(object.fieldOfView));
        if (object.activeCamera)
            camera.insert("active", true);
        if (!camera.isEmpty())
            entry->insert("camera", camera);
    }
}

// A number in a range, or false.
bool numberIn(const QJsonValue &value, float low, float high, float *out) {
    if (!value.isDouble() || !std::isfinite(value.toDouble()) || value.toDouble() < low || value.toDouble() > high)
        return false;
    *out = float(value.toDouble());
    return true;
}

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
        if (settings.contains("shadows") && !settings.value("shadows").isBool())
            return false;
        object->castsShadow = settings.value("shadows").toBool(true);
    } else {
        if (settings.contains("fov")
            && !numberIn(settings.value("fov"), minFieldOfView, maxFieldOfView, &object->fieldOfView))
            return false;
        if (settings.contains("active") && !settings.value("active").isBool())
            return false;
        object->activeCamera = settings.value("active").toBool(false);
    }
    return true;
}

QJsonArray modifiersToJson(const QVector<Modifier> &modifiers) {
    QJsonArray list;
    for (const Modifier &modifier : modifiers) {
        QJsonObject entry{{"type", modifierTypeName(modifier.type)}};
        switch (modifier.type) {
        case Modifier::Mirror:
            entry.insert("axes", QJsonArray{modifier.axes[0], modifier.axes[1], modifier.axes[2]});
            break;
        case Modifier::Array:
            entry.insert("count", modifier.count);
            entry.insert("offset", toArray(modifier.offset));
            break;
        case Modifier::Subdivision:
            entry.insert("levels", modifier.levels);
            break;
        }
        if (!modifier.enabled)
            entry.insert("enabled", false);
        list << entry;
    }
    return list;
}

// The object's "modifiers", each checked, or false with what was wrong.
bool modifiersFromJson(const QJsonValue &value, const QString &number, QVector<Modifier> *modifiers, SceneError *error) {
    if (!value.isArray()) {
        *error = {SceneError::BadField, {number, "modifiers"}};
        return false;
    }
    const QJsonArray list = value.toArray();
    if (list.size() > maxModifiers) {
        *error = {SceneError::TooManyModifiers, {number, QString::number(maxModifiers)}};
        return false;
    }
    for (qsizetype i = 0; i < list.size(); ++i) {
        const QString place = QString::number(i + 1);
        auto bad = [&](const QString &field) {
            *error = {SceneError::BadModifier, {number, place, field}};
            return false;
        };
        if (!list[i].isObject())
            return bad("type");
        const QJsonObject entry = list[i].toObject();
        Modifier modifier;
        if (!entry.value("type").isString())
            return bad("type");
        if (!modifierTypeFromName(entry.value("type").toString(), &modifier.type)) {
            *error = {SceneError::UnknownModifier, {number, place, entry.value("type").toString()}};
            return false;
        }
        if (entry.contains("enabled") && !entry.value("enabled").isBool())
            return bad("enabled");
        modifier.enabled = entry.value("enabled").toBool(true);
        // The other types' fields are refused rather than dropped.
        QStringList others{"axes", "count", "offset", "levels"};
        switch (modifier.type) {
        case Modifier::Mirror: others.removeOne("axes"); break;
        case Modifier::Array: others.removeOne("count"), others.removeOne("offset"); break;
        case Modifier::Subdivision: others.removeOne("levels"); break;
        }
        for (const QString &field : std::as_const(others))
            if (entry.contains(field))
                return bad(field);
        if (modifier.type == Modifier::Mirror) {
            const QJsonArray axes = entry.value("axes").toArray();
            if (!entry.value("axes").isArray() || axes.size() != 3)
                return bad("axes");
            for (int a = 0; a < 3; ++a) {
                if (!axes[a].isBool())
                    return bad("axes");
                modifier.axes[a] = axes[a].toBool();
            }
        } else if (modifier.type == Modifier::Subdivision) {
            const double levels = entry.value("levels").toDouble(-1);
            if (!entry.value("levels").isDouble() || levels != std::floor(levels) || levels < 1
                || levels > maxSubdivisionLevel)
                return bad("levels");
            modifier.levels = int(levels);
        } else {
            const double count = entry.value("count").toDouble(-1);
            if (!entry.value("count").isDouble() || count != std::floor(count) || count < 1 || count > maxArrayCount)
                return bad("count");
            modifier.count = int(count);
            if (!fromArray(entry.value("offset"), &modifier.offset))
                return bad("offset");
            for (int a = 0; a < 3; ++a)
                if (std::abs(modifier.offset[a]) > maxArrayOffset)
                    return bad("offset");
        }
        *modifiers << modifier;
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
    return true;
}
} // namespace

QByteArray sceneToJson(const QVector<SceneObject> &objects, const RenderSettings &render) {
    QJsonArray list;
    const QVector<int> parents = parentRows(objects);
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        QJsonObject entry{{"name", object.name},
                          {"kind", object.kind},
                          {"position", toArray(object.position)},
                          {"rotation", toArray(object.rotation)},
                          {"scale", toArray(object.scale)},
                          {"color", colorName(object.color)}};
        if (object.hasMesh())
            entry.insert("mesh", meshToJson(object.mesh));
        // Only a hidden object says so, so a scene with nothing hidden is
        // written as it always was.
        if (!object.visible)
            entry.insert("visible", false);
        // The same for the material: only what differs from the default is
        // written, so a scene with plain objects is written as it always was.
        // A light or a camera has no surface and never writes one.
        const SurfaceMaterial &material = object.hasMesh() ? object.material : SurfaceMaterial();
        const SurfaceMaterial plain;
        if (material.metallic != plain.metallic)
            entry.insert("metallic", shortest(material.metallic));
        if (material.roughness != plain.roughness)
            entry.insert("roughness", shortest(material.roughness));
        if (material.emission != plain.emission)
            entry.insert("emission", shortest(material.emission));
        if (material.shading != plain.shading)
            entry.insert("shading", shadingName(material.shading));
        if (object.isLight() || object.isCamera())
            writeStaging(object, &entry);
        // Only an object with modifiers says so.
        if (object.hasMesh() && !object.modifiers.isEmpty())
            entry.insert("modifiers", modifiersToJson(object.modifiers));
        // The parent by its place in the list, as names needn't be unique;
        // only a linked object says so.
        if (parents[row] >= 0)
            entry.insert("parent", parents[row]);
        list << entry;
    }
    QJsonObject root{{"format", "omablend"}, {"version", sceneVersion}, {"objects", list}};
    if (render != RenderSettings())
        root.insert("render", renderToJson(render));
    return tidy(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

bool sceneFromJson(const QByteArray &data, QVector<SceneObject> *objects, SceneError *error, RenderSettings *render) {
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(data, &parse);
    if (parse.error != QJsonParseError::NoError) {
        *error = {SceneError::NotJson, {parse.errorString()}};
        return false;
    }
    const QJsonObject root = document.object();
    const QJsonValue version = root.value("version");
    if (!document.isObject() || root.value("format").toString() != "omablend" || !version.isDouble()
        || version.toDouble() != std::floor(version.toDouble()) || version.toDouble() < 1
        || !root.value("objects").isArray()) {
        *error = {SceneError::NotAScene, {}};
        return false;
    }
    if (version.toDouble() > sceneVersion) {
        *error = {SceneError::NewerVersion, {}};
        return false;
    }

    RenderSettings settings;
    if (root.contains("render")) {
        QString field;
        if (!renderFromJson(root.value("render"), &settings, &field)) {
            *error = {SceneError::BadRenderSetting, {field}};
            return false;
        }
    }

    QVector<SceneObject> read;
    bool activeSeen = false;
    const QJsonArray list = root.value("objects").toArray();
    for (qsizetype i = 0; i < list.size(); ++i) {
        const QString number = QString::number(i + 1);
        auto bad = [&](const QString &field) {
            *error = {SceneError::BadField, {number, field}};
            return false;
        };
        const QJsonObject entry = list[i].toObject();
        if (!list[i].isObject())
            return bad("kind");
        SceneObject object;
        object.id = int(i) + 1;
        if (!entry.value("kind").isString())
            return bad("kind");
        object.kind = entry.value("kind").toString();
        const bool imported = object.kind == importedKind;
        const bool staged = isLightKind(object.kind) || isCameraKind(object.kind);
        if (!meshKinds().contains(object.kind) && !imported && !staged) {
            *error = {SceneError::UnknownKind, {number, object.kind}};
            return false;
        }
        object.name = entry.value("name").toString().trimmed();
        if (object.name.isEmpty())
            return bad("name");
        if (!fromArray(entry.value("position"), &object.position))
            return bad("position");
        if (!fromArray(entry.value("rotation"), &object.rotation))
            return bad("rotation");
        if (!fromArray(entry.value("scale"), &object.scale))
            return bad("scale");
        const QString color = entry.value("color").toString();
        // QColor also takes SVG names; the file keeps to #rrggbb and #aarrggbb.
        if (!color.startsWith('#') || !QColor::isValidColorName(color))
            return bad("color");
        object.color = QColor::fromString(color);
        // An imported mesh has no primitive to stand in for it.
        if (imported && (version.toDouble() < 2 || !entry.contains("mesh")))
            return bad("mesh");
        if (entry.contains("visible") && !entry.value("visible").isBool())
            return bad("visible");
        object.visible = entry.value("visible").toBool(true);
        // A material field is a number in its range, or left out for the
        // default; one out of range is refused rather than quietly clamped.
        auto readNumber = [&](const char *field, float low, float high, float *out) {
            if (!entry.contains(field))
                return true;
            const QJsonValue value = entry.value(field);
            const double number = value.toDouble();
            if (!value.isDouble() || !std::isfinite(number) || number < low || number > high)
                return false;
            *out = float(number);
            return true;
        };
        if (!readNumber("metallic", 0, 1, &object.material.metallic))
            return bad("metallic");
        if (!readNumber("roughness", 0, 1, &object.material.roughness))
            return bad("roughness");
        if (!readNumber("emission", 0, SurfaceMaterial::maxEmission, &object.material.emission))
            return bad("emission");
        if (entry.contains("shading")
            && (!entry.value("shading").isString()
                || !shadingFromName(entry.value("shading").toString(), &object.material.shading)))
            return bad("shading");
        if (staged) {
            // A light or a camera has no shape to carry, no scale, and no
            // surface for a material: a file that gives it one is refused,
            // as one giving it a mesh is, rather than the field dropped.
            if (entry.contains("mesh"))
                return bad("mesh");
            for (const char *field : {"metallic", "roughness", "emission", "shading"})
                if (entry.contains(field))
                    return bad(field);
            object.scale = {1, 1, 1};
            QString field;
            if (!readStaging(entry, &object, &field))
                return bad(field);
            if (object.activeCamera && std::exchange(activeSeen, true))
                return bad("camera");
        } else if (entry.contains("light") || entry.contains("camera")) {
            return bad(entry.contains("light") ? "light" : "camera");
        } else if (version.toDouble() < 2 || !entry.contains("mesh")) {
            object.mesh = makePrimitive(object.kind);
        } else if (!meshFromJson(entry.value("mesh"), &object.mesh)) {
            return bad("mesh");
        }
        if (entry.contains("modifiers")) {
            // A light or a camera has no mesh to modify.
            if (staged) {
                *error = {SceneError::StagedModifiers, {number}};
                return false;
            }
            if (!modifiersFromJson(entry.value("modifiers"), number, &object.modifiers, error))
                return false;
        }
        // The parent's place in the list, counting from 0. Kept for now as
        // the id the parent is read with, which is one more; it is checked
        // once every object is read, as a child may come before its parent.
        if (entry.contains("parent")) {
            const double parent = entry.value("parent").toDouble(-1);
            if (!entry.value("parent").isDouble() || parent != std::floor(parent) || parent < 0 || parent >= list.size())
                return bad("parent");
            object.parent = int(parent) + 1;
        }
        read << object;
    }
    // A loop of parents has no top for its objects to hang from: refused,
    // naming the first object in it.
    for (qsizetype i = 0; i < read.size(); ++i) {
        int up = read[i].parent;
        for (qsizetype steps = 0; up > 0 && steps < read.size(); ++steps) {
            if (up == read[i].id) {
                *error = {SceneError::ParentLoop, {QString::number(i + 1)}};
                return false;
            }
            up = read[up - 1].parent;
        }
    }
    *objects = read;
    if (render)
        *render = settings;
    return true;
}
