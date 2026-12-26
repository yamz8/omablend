#include "scenefileparts.h"

#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

#include "cuts.h"
#include "depthoffield.h"

// Keys and the frame range in the file.

using namespace scenefile;

namespace scenefile {

QJsonArray tracksToJson(const QVector<Track> &tracks) {
    QJsonArray list;
    for (const Track &track : tracks) {
        QJsonArray keys;
        for (const Key &key : track.keys) {
            const QJsonValue value = channelSize(track.channel) == 3 ? QJsonValue(toArray(key.value))
                                                                     : QJsonValue(shortest(key.value.x()));
            keys << QJsonObject{{"frame", key.frame}, {"value", value}, {"ease", easeToJson(key.ease)}};
        }
        list << QJsonObject{{"channel", keyedName(track.of())}, {"keys", keys}};
    }
    return list;
}

} // namespace scenefile

namespace {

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
    case Channel::Height:
        *low = float(minParallelHeight), *high = float(maxParallelHeight);
        break;
    case Channel::Focus:
        *low = minFocus, *high = maxFocus;
        break;
    case Channel::Blur:
        *low = 0, *high = maxBlur;
        break;
    case Channel::Along:
    case Channel::Number:
        *low = float(-maxAlong), *high = float(maxAlong);
        break;
    case Channel::Shape:
        *low = float(-maxShapeWeight), *high = float(maxShapeWeight);
        break;
    default:
        break;
    }
}

// A key's value as the file has it, or false: three numbers or one, each
// finite and in the channel's range; visible is 0 or 1, or true or false,
// and active always 1.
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
    // A cut to the camera; there is no key that says not to.
    if (channel == Channel::Active) {
        *value = {1, 0, 0};
        return (json.isBool() && json.toBool()) || (json.isDouble() && json.toDouble() == 1);
    }
    if (!json.isDouble() || !std::isfinite(json.toDouble()))
        return false;
    *value = {float(json.toDouble()), 0, 0};
    return inRange(value->x());
}

} // namespace

namespace scenefile {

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
        Keyed keyed;
        if (!keyedFromName(name, &keyed)) {
            *error = {SceneError::UnknownChannel, {number, place, name}};
            return false;
        }
        track.channel = keyed.channel;
        track.number = keyed.number;
        if ((keyed.channel == Channel::Number && !object.rig.numbers.contains(keyed.number)) || (keyed.channel == Channel::Shape && !shapeNamed(object.mesh, keyed.number)) || !channelFits(track.channel, object.hasMesh(), object.isLight(), object.isCamera())) {
            *error = {SceneError::UnfitChannel, {number, object.kind, name}};
            return false;
        }
        if (trackFor(read, keyed)) {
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
                const QJsonValue ease = json.value("ease");
                if (!easeFromJson(ease, &key.ease)) {
                    if (ease.isArray())
                        *error = {SceneError::BadCurve, {number, place, keyPlace}};
                    else if (ease.isString())
                        *error = {SceneError::UnknownEase, {number, place, keyPlace, ease.toString()}};
                    else
                        return badKey("ease");
                    return false;
                }
            }
            track.keys << key;
        }
        read << track;
    }
    // Kept in channel order, as editing keeps them, so a file with its
    // tracks in another order reads as the same scene.
    std::stable_sort(read.begin(), read.end(), [](const Track &a, const Track &b) { return a.channel != b.channel ? a.channel < b.channel : a.number < b.number; });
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

} // namespace scenefile
