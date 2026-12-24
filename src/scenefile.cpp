#include "scenefile.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStringList>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <utility>

#include "attributejson.h"
#include "cuts.h"
#include "environment.h"
#include "depthoffield.h"
#include "meshedit.h"
#include "meshes.h"
#include "modelling.h"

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
    for (const Face face : mesh.faces) {
        QJsonArray corners;
        for (int corner : face)
            corners << corner;
        faces << corners;
    }
    QJsonObject object{{"vertices", vertices}, {"faces", faces}};
    if (!mesh.attributes.isEmpty())
        object.insert("attributes", attributesToJson(mesh));
    return object;
}

// A mesh as the file has it, or false, with why in English, for one that
// isn't whole. Vertices no face uses are dropped, as a mesh has none.
bool meshFromJson(const QJsonValue &value, PolyMesh *mesh, QString *why) {
    const auto fail = [&](const QString &what) {
        *why = what;
        return false;
    };
    const QJsonObject object = value.toObject();
    if (!value.isObject() || !object.value("vertices").isArray() || !object.value("faces").isArray())
        return fail("it needs vertices and faces, each a list");
    PolyMesh read;
    for (const QJsonValue &vertex : object.value("vertices").toArray()) {
        QVector3D point;
        if (!fromArray(vertex, &point))
            return fail(QString("vertices[%1] must be three numbers").arg(read.vertices.size()));
        read.vertices << point;
    }
    for (const QJsonValue &face : object.value("faces").toArray()) {
        const qsizetype f = read.faces.size();
        QVector<int> corners;
        for (const QJsonValue &corner : face.toArray()) {
            const double number = corner.toDouble(-1);
            if (!corner.isDouble() || number != std::floor(number) || number < 0 || number >= read.vertices.size())
                return fail(QString("faces[%1][%2] must be a vertex's number, from 0 to %3")
                                .arg(f).arg(corners.size()).arg(read.vertices.size() - 1));
            if (corners.contains(int(number)))
                return fail(QString("faces[%1] names vertex %2 twice").arg(f).arg(int(number)));
            corners << int(number);
        }
        if (corners.size() < 3)
            return fail(QString("faces[%1] must list three or more vertices").arg(f));
        read.faces << corners;
    }
    if (!isValidMesh(read))
        return fail("its vertices and faces don't make a shape");
    if (object.contains("attributes") && !attributesFromJson(object.value("attributes"), &read, why))
        return false;
    *mesh = withoutUnusedVertices(read);
    return true;
}

// The fields each part of the file has. Anything else in it is kept aside.
const QStringList rootFields{"format", "version", "objects", "meshes", "materials", "render", "environment", "animation", "collections", "rules"};
const QStringList objectFields{"id", "material", "name",      "kind",     "position", "rotation", "scale",   "color",
                               "mesh",      "visible",  "metallic", "roughness", "emission", "shading",
                               "transmission", "ior",
                               "texture",   "modifiers", "parent",  "collection", "tracks",   "light",   "camera"};
const QStringList materialFields{"color", "metallic", "roughness", "emission", "transmission", "ior", "shading", "texture"};
const QStringList lightFields{"strength", "angle", "shadows"};
const QStringList cameraFields{"fov", "active", "focus", "blur"};
const QStringList renderFields{"width", "height", "background", "transparent"};
const QStringList animationFields{"first", "last", "fps"};

using Parts = QVector<QPair<QString, QStringList>>;
const Parts rootParts{{"render", renderFields}, {"animation", animationFields}};
const Parts objectParts{{"light", lightFields}, {"camera", cameraFields}};

// What json has beyond these fields, those of its parts under the part's
// own name.
QJsonObject unknownIn(const QJsonObject &json, const QStringList &fields, const Parts &parts) {
    QJsonObject unknown;
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!fields.contains(it.key()))
            unknown.insert(it.key(), it.value());
    for (const auto &[part, known] : parts)
        if (const QJsonObject inside = unknownIn(json.value(part).toObject(), known, {}); !inside.isEmpty())
            unknown.insert(part, inside);
    return unknown;
}

// Puts back what unknownIn() took, never over a field that is written.
void addUnknown(QJsonObject *json, const QJsonObject &unknown, const Parts &parts) {
    for (auto it = unknown.begin(); it != unknown.end(); ++it) {
        const bool part = std::any_of(parts.begin(), parts.end(), [&](const auto &p) { return p.first == it.key(); });
        if (!part) {
            json->insert(it.key(), it.value());
            continue;
        }
        QJsonObject inside = json->value(it.key()).toObject();
        addUnknown(&inside, it.value().toObject(), {});
        json->insert(it.key(), inside);
    }
}

// How many letters to add, drop or change to get from one word to the other.
int lettersApart(const QString &a, const QString &b) {
    QVector<int> row(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j)
        row[j] = j;
    for (int i = 1; i <= a.size(); ++i) {
        int corner = std::exchange(row[0], i);
        for (int j = 1; j <= b.size(); ++j) {
            const int change = corner + (a[i - 1].toLower() == b[j - 1].toLower() ? 0 : 1);
            corner = row[j];
            row[j] = std::min({row[j] + 1, row[j - 1] + 1, change});
        }
    }
    return row[b.size()];
}

void describeUnknown(const QString &where, const QJsonObject &unknown, const QStringList &fields, const Parts &parts,
                     QStringList *lines) {
    for (auto it = unknown.begin(); it != unknown.end(); ++it) {
        const auto part = std::find_if(parts.begin(), parts.end(), [&](const auto &p) { return p.first == it.key(); });
        if (part != parts.end()) {
            describeUnknown(where + "'s " + it.key(), it.value().toObject(), part->second, {}, lines);
            continue;
        }
        QString near;
        int best = it.key().size() > 4 ? 3 : 2;
        for (const QString &field : fields)
            if (const int apart = lettersApart(it.key(), field); apart < best)
                best = apart, near = field;
        *lines << QString("%1 has a field \"%2\" that Omablend doesn't know%3. It is kept in the file but does nothing.")
                      .arg(where, it.key(), near.isEmpty() ? QString() : QString(" (did you mean \"%1\"?)").arg(near));
    }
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
        // Depth of field, only when set (see depthoffield.h).
        if (object.focus > 0)
            camera.insert("focus", shortest(object.focus));
        if (object.blur > 0)
            camera.insert("blur", shortest(object.blur));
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
        case Modifier::Boolean:
            entry.insert("how", booleanName(modifier.how));
            entry.insert("with", modifier.with);
            if (modifier.keep)
                entry.insert("keep", true);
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
        QStringList others{"axes", "count", "offset", "levels", "how", "with", "keep"};
        switch (modifier.type) {
        case Modifier::Mirror: others.removeOne("axes"); break;
        case Modifier::Array: others.removeOne("count"), others.removeOne("offset"); break;
        case Modifier::Subdivision: others.removeOne("levels"); break;
        case Modifier::Boolean: others.removeOne("how"), others.removeOne("with"), others.removeOne("keep"); break;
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
        } else if (modifier.type == Modifier::Boolean) {
            if (entry.contains("how") && !booleanFromName(entry.value("how").toString(), &modifier.how))
                return bad("how");
            if (entry.contains("keep") && !entry.value("keep").isBool())
                return bad("keep");
            modifier.keep = entry.value("keep").toBool();
            // Looked up once every object is read: what it names may come
            // after it. A place in the list is as good as a lasting id.
            const QJsonValue with = entry.value("with");
            if (with.isDouble() && with.toDouble() >= 0 && with.toDouble() == std::floor(with.toDouble()))
                modifier.with = '#' + QString::number(with.toDouble(), 'f', 0);
            else if (isId(with.toString()))
                modifier.with = with.toString();
            else
                return bad("with");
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

QJsonArray tracksToJson(const QVector<Track> &tracks) {
    QJsonArray list;
    for (const Track &track : tracks) {
        QJsonArray keys;
        for (const Key &key : track.keys) {
            const QJsonValue value = channelSize(track.channel) == 3 ? QJsonValue(toArray(key.value))
                                                                     : QJsonValue(shortest(key.value.x()));
            keys << QJsonObject{{"frame", key.frame}, {"value", value}, {"ease", easeName(key.ease)}};
        }
        list << QJsonObject{{"channel", channelName(track.channel)}, {"keys", keys}};
    }
    return list;
}

// The range a key of the channel may hold, as the object's own field is
// held when it is read or edited.
void channelRange(Channel channel, float *low, float *high) {
    const float huge = std::numeric_limits<float>::max();
    *low = -huge, *high = huge;
    switch (channel) {
    case Channel::Color:
    case Channel::Metallic:
    case Channel::Roughness:
    case Channel::Visible:
        *low = 0, *high = 1;
        break;
    case Channel::Emission:
        *low = 0, *high = SurfaceMaterial::maxEmission;
        break;
    case Channel::Strength:
        *low = 0, *high = maxStrength;
        break;
    case Channel::FieldOfView:
        *low = minFieldOfView, *high = maxFieldOfView;
        break;
    case Channel::Focus:
        *low = minFocus, *high = maxFocus;
        break;
    case Channel::Blur:
        *low = 0, *high = maxBlur;
        break;
    default:
        break;
    }
}

// A key's value as the file has it, or false: three numbers or one, each
// finite and in the channel's range; visible is 0 or 1, or true or false.
bool keyValueFromJson(const QJsonValue &json, Channel channel, QVector3D *value) {
    float low, high;
    channelRange(channel, &low, &high);
    auto inRange = [&](float v) { return std::isfinite(v) && v >= low && v <= high; };
    if (channelSize(channel) == 3) {
        if (!fromArray(json, value))
            return false;
        return inRange(value->x()) && inRange(value->y()) && inRange(value->z());
    }
    if (channel == Channel::Visible) {
        if (json.isBool()) {
            *value = {json.toBool() ? 1.0f : 0.0f, 0, 0};
            return true;
        }
        if (!json.isDouble() || (json.toDouble() != 0 && json.toDouble() != 1))
            return false;
        *value = {float(json.toDouble()), 0, 0};
        return true;
    }
    if (!json.isDouble() || !std::isfinite(json.toDouble()))
        return false;
    *value = {float(json.toDouble()), 0, 0};
    return inRange(value->x());
}

// The object's "tracks", each checked against the object, or false with
// what was wrong.
bool tracksFromJson(const QJsonValue &value, const SceneObject &object, const QString &number, QVector<Track> *tracks,
                    SceneError *error) {
    if (!value.isArray()) {
        *error = {SceneError::BadField, {number, "tracks"}};
        return false;
    }
    const QJsonArray list = value.toArray();
    QVector<Track> read;
    for (qsizetype t = 0; t < list.size(); ++t) {
        const QString place = QString::number(t + 1);
        auto bad = [&](const QString &field) {
            *error = {SceneError::BadTrack, {number, place, field}};
            return false;
        };
        const QJsonObject entry = list[t].toObject();
        if (!list[t].isObject() || !entry.value("channel").isString())
            return bad("channel");
        Track track;
        const QString name = entry.value("channel").toString();
        if (!channelFromName(name, &track.channel)) {
            *error = {SceneError::UnknownChannel, {number, place, name}};
            return false;
        }
        if (!channelFits(track.channel, object.hasMesh(), object.isLight(), object.isCamera())) {
            *error = {SceneError::UnfitChannel, {number, object.kind, name}};
            return false;
        }
        if (trackFor(read, track.channel)) {
            *error = {SceneError::DuplicateChannel, {number, name}};
            return false;
        }
        if (!entry.value("keys").isArray() || entry.value("keys").toArray().isEmpty())
            return bad("keys");
        const QJsonArray keys = entry.value("keys").toArray();
        if (keys.size() > maxKeysPerTrack) {
            *error = {SceneError::TooManyKeys, {number, place, QString::number(maxKeysPerTrack)}};
            return false;
        }
        for (qsizetype k = 0; k < keys.size(); ++k) {
            const QString keyPlace = QString::number(k + 1);
            auto badKey = [&](const QString &field) {
                *error = {SceneError::BadKey, {number, place, keyPlace, field}};
                return false;
            };
            const QJsonObject json = keys[k].toObject();
            if (!keys[k].isObject())
                return badKey("frame");
            Key key;
            const double frame = json.value("frame").toDouble(-1);
            if (!json.value("frame").isDouble() || frame != std::floor(frame) || frame < Timing::minFrame
                || frame > Timing::maxFrame)
                return badKey("frame");
            key.frame = int(frame);
            // Checked here, as setting the key would quietly replace one
            // already at the frame.
            if (!track.keys.isEmpty() && key.frame <= track.keys.last().frame) {
                *error = {SceneError::UnsortedKeys, {number, place, keyPlace}};
                return false;
            }
            if (!keyValueFromJson(json.value("value"), track.channel, &key.value))
                return badKey("value");
            if (json.contains("ease")) {
                const QString ease = json.value("ease").toString();
                if (!json.value("ease").isString())
                    return badKey("ease");
                if (!easeFromName(ease, &key.ease)) {
                    *error = {SceneError::UnknownEase, {number, place, keyPlace, ease}};
                    return false;
                }
            }
            track.keys << key;
        }
        read << track;
    }
    // Kept in channel order, as editing keeps them, so a file with its
    // tracks in another order reads as the same scene.
    std::stable_sort(read.begin(), read.end(), [](const Track &a, const Track &b) { return a.channel < b.channel; });
    *tracks = read;
    return true;
}

QJsonObject timingToJson(const Timing &timing) {
    return {{"first", timing.first}, {"last", timing.last}, {"fps", timing.fps}};
}

bool timingFromJson(const QJsonValue &value, Timing *timing, QString *field) {
    *field = "animation";
    if (!value.isObject())
        return false;
    const QJsonObject json = value.toObject();
    Timing read;
    struct Part {
        const char *name;
        int *out;
        int low, high;
    };
    const Part parts[] = {{"first", &read.first, Timing::minFrame, Timing::maxFrame},
                          {"last", &read.last, Timing::minFrame, Timing::maxFrame},
                          {"fps", &read.fps, Timing::minFps, Timing::maxFps}};
    for (const Part &part : parts) {
        if (!json.contains(part.name))
            continue;
        const double number = json.value(part.name).toDouble(-1);
        if (!json.value(part.name).isDouble() || number != std::floor(number) || number < part.low
            || number > part.high) {
            *field = part.name;
            return false;
        }
        *part.out = int(number);
    }
    if (read.last < read.first) {
        *field = "last";
        return false;
    }
    *timing = read;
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

namespace {
// An object's colour and material, as its entry or the scene's "materials"
// holds them. Only what differs from the default is written, so a plain
// object stays a few lines.
QJsonObject materialToJson(const QColor &color, const SurfaceMaterial &material) {
    QJsonObject json{{"color", colorName(color)}};
    const SurfaceMaterial plain;
    if (material.metallic != plain.metallic)
        json.insert("metallic", shortest(material.metallic));
    if (material.roughness != plain.roughness)
        json.insert("roughness", shortest(material.roughness));
    if (material.emission != plain.emission)
        json.insert("emission", shortest(material.emission));
    if (material.transmission != plain.transmission)
        json.insert("transmission", shortest(material.transmission));
    if (material.ior != plain.ior)
        json.insert("ior", shortest(material.ior));
    if (material.shading != plain.shading)
        json.insert("shading", shadingName(material.shading));
    if (material.texture.isSet())
        json.insert("texture", textureToJson(material.texture));
    return json;
}

// Reads them back. False with the field at fault: a material field is a
// number in its range, or left out for the default; one out of range is
// refused rather than quietly clamped.
bool materialFromJson(const QJsonObject &entry, QColor *color, SurfaceMaterial *material, QString *field) {
    const auto bad = [&](const QString &name) {
        *field = name;
        return false;
    };
    const QString name = entry.value("color").toString();
    // QColor also takes SVG names; the file keeps to #rrggbb and #aarrggbb.
    if (!name.startsWith('#') || !QColor::isValidColorName(name))
        return bad("color");
    *color = QColor::fromString(name);
    struct Range {
        const char *field;
        float low, high;
        float *out;
    };
    for (const Range &range : {Range{"metallic", 0, 1, &material->metallic}, Range{"roughness", 0, 1, &material->roughness},
                               Range{"emission", 0, SurfaceMaterial::maxEmission, &material->emission},
                               Range{"transmission", 0, 1, &material->transmission},
                               Range{"ior", SurfaceMaterial::minIor, SurfaceMaterial::maxIor, &material->ior}}) {
        if (!entry.contains(range.field))
            continue;
        const QJsonValue value = entry.value(range.field);
        const double number = value.toDouble();
        if (!value.isDouble() || !std::isfinite(number) || number < range.low || number > range.high)
            return bad(range.field);
        *range.out = float(number);
    }
    if (entry.contains("shading")
        && (!entry.value("shading").isString() || !shadingFromName(entry.value("shading").toString(), &material->shading)))
        return bad("shading");
    if (entry.contains("texture")) {
        QString key;
        if (!textureFromJson(entry.value("texture"), &material->texture, &key))
            return bad(key.isEmpty() ? QStringLiteral("texture") : "texture." + key);
    }
    return true;
}

// The scene's "meshes" as it is written: each mesh once, however many
// objects have one like it.
class MeshTable {
public:
    explicit MeshTable(const QVector<SceneObject> &objects) {
        for (const SceneObject &object : objects)
            if (!object.meshId.isEmpty())
                ++m_users[object.meshId];
    }
    QJsonObject json;

    // What the object's "mesh" is: undefined to leave it out.
    QJsonValue of(const SceneObject &object) {
        const bool shared = m_users.value(object.meshId) > 1;
        // A primitive nobody has edited is made again from its kind. One
        // that is shared says so, or it would open as its own.
        if (object.mesh == makePrimitive(object.kind)) {
            if (!shared)
                return QJsonValue(QJsonValue::Undefined);
            if (!json.contains(object.meshId))
                json.insert(object.meshId, QJsonObject{{"primitive", object.kind}});
            return object.meshId;
        }
        // Objects with no ids, which only the app's own code makes, hold
        // their meshes themselves.
        if (object.meshId.isEmpty())
            return meshToJson(object.mesh);
        if (json.contains(object.meshId))
            return object.meshId;
        // One nobody shares may still be just like one written already, as
        // a copy is until it is edited.
        const QString like = written(object.mesh);
        if (!like.isEmpty() && !shared)
            return QJsonObject{{"copyOf", like}};
        json.insert(object.meshId, meshToJson(object.mesh));
        m_written[hash(object.mesh)] << QPair<QString, PolyMesh>{object.meshId, object.mesh};
        return object.meshId;
    }

private:
    // Meshes that share their points hash once: copies nearly always do.
    size_t hash(const PolyMesh &mesh) {
        const auto found = m_hashes.constFind(mesh.vertices.constData());
        if (found != m_hashes.constEnd())
            return *found;
        const size_t all = qHashBits(mesh.vertices.constData(), size_t(mesh.vertices.size()) * sizeof(QVector3D));
        m_hashes.insert(mesh.vertices.constData(), all);
        return all;
    }
    QString written(const PolyMesh &mesh) {
        for (const auto &[id, other] : m_written.value(hash(mesh)))
            if (other == mesh)
                return id;
        return {};
    }
    QHash<QString, int> m_users;
    QHash<const QVector3D *, size_t> m_hashes;
    QHash<size_t, QVector<QPair<QString, PolyMesh>>> m_written;
};

// The scene's "meshes" as it is read: each made once, when first asked for,
// and shared by every object that has it.
class ReadMeshes {
public:
    explicit ReadMeshes(const QJsonObject &table) : m_table(table) {}
    bool find(const QString &id, PolyMesh *mesh, QString *why) {
        if (const auto found = m_read.constFind(id); found != m_read.constEnd()) {
            *mesh = *found;
            return true;
        }
        if (!m_table.contains(id)) {
            *why = QString("the scene's meshes have no \"%1\"").arg(id);
            return false;
        }
        const QJsonObject entry = m_table.value(id).toObject();
        if (entry.contains("primitive")) {
            const QString kind = entry.value("primitive").toString();
            if (!meshKinds().contains(kind)) {
                *why = QString("mesh \"%1\" is no primitive Omablend knows").arg(id);
                return false;
            }
            *mesh = makePrimitive(kind);
        } else if (!meshFromJson(entry, mesh, why)) {
            return false;
        }
        m_read.insert(id, *mesh);
        return true;
    }

private:
    QJsonObject m_table;
    QHash<QString, PolyMesh> m_read;
};
} // namespace

QByteArray sceneToJson(const QVector<SceneObject> &objects, const RenderSettings &render, const Timing &timing,
                       const QString &folder, const QJsonObject &extra, const Collections &collections, const Rules &rules) {
    QJsonArray list;
    const QVector<int> parents = parentRows(objects);
    MeshTable meshes(objects);
    QJsonObject materials;
    QHash<QString, int> materialUsers;
    for (const SceneObject &object : objects)
        if (!object.materialId.isEmpty())
            ++materialUsers[object.materialId];
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        QJsonObject entry{{"name", object.name},
                          {"kind", object.kind},
                          {"position", toArray(object.position)},
                          {"rotation", toArray(object.rotation)},
                          {"scale", toArray(object.scale)}};
        if (!object.key.isEmpty())
            entry.insert("id", object.key);
        if (object.hasMesh())
            if (const QJsonValue mesh = meshes.of(object); !mesh.isUndefined())
                entry.insert("mesh", mesh);
        // Only a hidden object says so, so a scene with nothing hidden is
        // written as it always was.
        if (!object.visible)
            entry.insert("visible", false);
        // A light or a camera has no surface and never writes a material but
        // its colour. One that is shared is written once, in "materials".
        if (object.hasMesh() && materialUsers.value(object.materialId) > 1) {
            entry.insert("material", object.materialId);
            if (!materials.contains(object.materialId))
                materials.insert(object.materialId, materialToJson(object.color, object.material));
        } else {
            const QJsonObject look = materialToJson(object.color, object.hasMesh() ? object.material : SurfaceMaterial());
            for (auto it = look.begin(); it != look.end(); ++it)
                entry.insert(it.key(), it.value());
        }
        if (object.isLight() || object.isCamera())
            writeStaging(object, &entry);
        // Only an object with modifiers says so.
        if (object.hasMesh() && !object.modifiers.isEmpty())
            entry.insert("modifiers", modifiersToJson(object.modifiers));
        // The parent by its place in the list, as names needn't be unique;
        // only a linked object says so.
        if (parents[row] >= 0)
            entry.insert("parent", parents[row]);
        if (!object.collection.isEmpty())
            entry.insert("collection", object.collection);
        // Only an animated object says so.
        if (!object.tracks.isEmpty())
            entry.insert("tracks", tracksToJson(object.tracks));
        addUnknown(&entry, object.extra, objectParts);
        list << entry;
    }
    QJsonObject root{{"format", "omablend"}, {"version", sceneVersion}, {"objects", list}};
    if (!meshes.json.isEmpty())
        root.insert("meshes", meshes.json);
    if (!materials.isEmpty())
        root.insert("materials", materials);
    // The environment sits at the root, not in "render", though it is kept
    // with the render settings; each is written only when it isn't the
    // default.
    if (const QJsonObject settings = renderToJson(render); !settings.isEmpty())
        root.insert("render", settings);
    if (const QJsonObject environment = EnvironmentFile::toJson(render.environment, folder); !environment.isEmpty())
        root.insert("environment", environment);
    if (timing != Timing())
        root.insert("animation", timingToJson(timing));
    if (!collections.isEmpty())
        root.insert("collections", collectionsToJson(collections));
    if (!rules.isEmpty())
        root.insert("rules", rulesToJson(rules));
    addUnknown(&root, extra, rootParts);
    return tidy(QJsonDocument(root).toJson(QJsonDocument::Indented));
}

namespace {
// What the boolean modifiers name, by lasting id: refused where it isn't
// there, has no surface, or leads back to the object.
bool readCuts(QVector<SceneObject> *read, SceneError *error) {
    if (!hasCuts(*read))
        return true;
    giveIds(read, NewIds::FromPlace);
    const auto problem = [&](int row, qsizetype modifier) {
        *error = {SceneError::BadModifier, {QString::number(row + 1), QString::number(modifier + 1), "with"}};
        return false;
    };
    QHash<QString, int> rows;
    for (int row = 0; row < read->size(); ++row)
        rows.insert(read->at(row).key, row);
    for (int row = 0; row < read->size(); ++row) {
        for (qsizetype i = 0; i < read->at(row).modifiers.size(); ++i) {
            const Modifier modifier = read->at(row).modifiers[i];
            if (modifier.type != Modifier::Boolean)
                continue;
            const int with = modifier.with.startsWith('#') ? modifier.with.mid(1).toInt() : rows.value(modifier.with, -1);
            if (with < 0 || with >= read->size() || !read->at(with).hasMesh())
                return problem(row, i);
            (*read)[row].modifiers[i].with = read->at(with).key;
        }
    }
    QVector<SceneObject> whole = *read;
    if (const QVector<int> looped = dropLostCuts(&whole); !looped.isEmpty())
        for (qsizetype i = 0; i < read->at(looped.first()).modifiers.size(); ++i)
            if (i >= whole[looped.first()].modifiers.size() || read->at(looped.first()).modifiers[i] != whole[looped.first()].modifiers[i])
                return problem(looped.first(), i);
    return true;
}
} // namespace

bool sceneFromJson(const QByteArray &data, QVector<SceneObject> *objects, SceneError *error, RenderSettings *render,
                   Timing *timing, QJsonObject *extra, int *fileVersion, Collections *collections, Rules *rules) {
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
    if (root.contains("environment")) {
        QString field;
        if (!EnvironmentFile::fromJson(root.value("environment"), &settings.environment, &field)) {
            *error = {SceneError::BadRenderSetting, {field}};
            return false;
        }
    }

    Timing frames;
    if (root.contains("animation")) {
        QString field;
        if (!timingFromJson(root.value("animation"), &frames, &field)) {
            *error = {SceneError::BadAnimation, {field}};
            return false;
        }
    }

    Collections groups;
    if (root.contains("collections")) {
        int number = 0;
        QString field;
        if (!collectionsFromJson(root.value("collections"), &groups, &number, &field)) {
            *error = {SceneError::BadCollection, {QString::number(number), field}};
            return false;
        }
    }
    Rules promises;
    if (root.contains("rules")) {
        int number = 0;
        QString field;
        if (!rulesFromJson(root.value("rules"), &promises, &number, &field)) {
            *error = {SceneError::BadRule, {QString::number(number), field}};
            return false;
        }
    }
    QSet<QString> groupKeys;
    for (const Collection &group : std::as_const(groups))
        groupKeys << group.key;

    for (const char *table : {"meshes", "materials"})
        if (root.contains(table) && !root.value(table).isObject()) {
            *error = {SceneError::NotAScene, {}};
            return false;
        }
    ReadMeshes meshes(root.value("meshes").toObject());
    const QJsonObject materials = root.value("materials").toObject();
    QSet<QString> keys;
    QHash<int, QString> parentKeys;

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
        // An imported mesh has no primitive to stand in for it.
        if (imported && (version.toDouble() < 2 || !entry.contains("mesh")))
            return bad("mesh");
        if (entry.contains("visible") && !entry.value("visible").isBool())
            return bad("visible");
        object.visible = entry.value("visible").toBool(true);
        // Its lasting id; two objects can't have the same.
        if (entry.contains("id")) {
            object.key = entry.value("id").toString();
            if (!isId(object.key) || keys.contains(object.key))
                return bad("id");
            keys.insert(object.key);
        }
        if (entry.contains("collection")) {
            object.collection = entry.value("collection").toString();
            if (!groupKeys.contains(object.collection))
                return bad("collection");
        }
        // Its material is its own fields, or one of the scene's by id, and
        // never some of each, which would leave it unclear which counts.
        QJsonObject look = entry;
        if (entry.contains("material")) {
            object.materialId = entry.value("material").toString();
            if (staged || !isId(object.materialId) || !materials.value(object.materialId).isObject())
                return bad("material");
            for (const QString &field : materialFields)
                if (entry.contains(field))
                    return bad(field);
            look = materials.value(object.materialId).toObject();
        }
        if (QString field; !materialFromJson(look, &object.color, &object.material, &field))
            return bad(entry.contains("material") ? "material: " + field : field);
        if (staged) {
            // A light or a camera has no shape to carry, no scale, and no
            // surface for a material: a file that gives it one is refused,
            // as one giving it a mesh is, rather than the field dropped.
            if (entry.contains("mesh"))
                return bad("mesh");
            for (const char *field : {"metallic", "roughness", "emission", "transmission", "ior", "shading", "texture"})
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
        } else if (const QJsonValue mesh = entry.value("mesh"); mesh.isString() || mesh.toObject().contains("copyOf")) {
            // The scene's mesh with this id: the same one as the others
            // that name it, or its own that is like it for now.
            const QString id = mesh.isString() ? mesh.toString() : mesh.toObject().value("copyOf").toString();
            if (QString why; !isId(id) || !meshes.find(id, &object.mesh, &why)) {
                *error = {SceneError::BadMesh, {number, why.isEmpty() ? QStringLiteral("its mesh names no id") : why}};
                return false;
            }
            if (mesh.isString())
                object.meshId = id;
        } else if (QString why; !meshFromJson(entry.value("mesh"), &object.mesh, &why)) {
            *error = {SceneError::BadMesh, {number, why}};
            return false;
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
        if (entry.value("parent").isString()) {
            parentKeys.insert(int(i), entry.value("parent").toString());
        } else if (entry.contains("parent")) {
            const double parent = entry.value("parent").toDouble(-1);
            if (!entry.value("parent").isDouble() || parent != std::floor(parent) || parent < 0 || parent >= list.size())
                return bad("parent");
            object.parent = int(parent) + 1;
        }
        if (entry.contains("tracks") && !tracksFromJson(entry.value("tracks"), object, number, &object.tracks, error))
            return false;
        object.extra = unknownIn(entry, objectFields, objectParts);
        read << object;
    }
    // One named by its lasting id.
    for (auto it = parentKeys.begin(); it != parentKeys.end(); ++it) {
        const auto parent = std::find_if(read.cbegin(), read.cend(), [&](const SceneObject &o) { return o.key == it.value(); });
        if (it.value().isEmpty() || parent == read.cend()) {
            *error = {SceneError::BadField, {QString::number(it.key() + 1), "parent"}};
            return false;
        }
        read[it.key()].parent = parent->id;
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
    if (!readCuts(&read, error))
        return false;
    withhold(&read, groups);
    settleCuts(&read);
    *objects = read;
    if (collections)
        *collections = groups;
    if (rules)
        *rules = promises;
    if (render)
        *render = settings;
    if (timing)
        *timing = frames;
    if (extra)
        *extra = unknownIn(root, rootFields, rootParts);
    if (fileVersion)
        *fileVersion = version.toInt();
    return true;
}

QStringList unknownFields(const QVector<SceneObject> &objects, const QJsonObject &extra) {
    QStringList lines;
    describeUnknown("The scene", extra, rootFields, rootParts, &lines);
    for (qsizetype row = 0; row < objects.size(); ++row)
        describeUnknown(QString("Object %1 \"%2\"").arg(row).arg(objects[row].name), objects[row].extra, objectFields, objectParts,
                        &lines);
    return lines;
}
