#include "animation.h"

#include <QJsonArray>
#include <QLocale>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <utility>

#include "lights.h"
#include "rig.h"
#include "shapekeys.h"

namespace {

struct ChannelEntry {
    Channel channel;
    const char *name;
};

const ChannelEntry channelNames[] = {
    {Channel::Position, "position"}, {Channel::Rotation, "rotation"}, {Channel::Scale, "scale"},
    {Channel::Color, "color"},       {Channel::Metallic, "metallic"}, {Channel::Roughness, "roughness"},
    {Channel::Emission, "emission"}, {Channel::Strength, "strength"}, {Channel::FieldOfView, "fov"}, {Channel::Height, "height"},
    {Channel::Focus, "focus"},       {Channel::Blur, "blur"},         {Channel::Visible, "visible"},
    {Channel::Active, "active"},     {Channel::Along, "along"},
};

struct EaseEntry {
    Ease::Kind ease;
    const char *name;
};

const EaseEntry easeEntries[] = {
    {Ease::Constant, "constant"}, {Ease::Linear, "linear"},   {Ease::Smooth, "smooth"},       {Ease::Through, "through"},
    {Ease::EaseIn, "easeIn"},     {Ease::EaseOut, "easeOut"}, {Ease::Overshoot, "overshoot"}, {Ease::Bounce, "bounce"},
    {Ease::Anticipate, "anticipate"}, {Ease::AnticipateOvershoot, "anticipateOvershoot"}, {Ease::Elastic, "elastic"},
};

bool finite(const QVector3D &v) { return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z()); }

// A value the way a key of the channel stores it, so that two keys that mean
// the same thing compare equal.
QVector3D normalized(Channel channel, const QVector3D &value) {
    if (channel == Channel::Visible)
        return {value.x() >= 0.5f ? 1.0f : 0.0f, 0, 0};
    if (channel == Channel::Active)
        return {1, 0, 0};
    if (channelSize(channel) == 1)
        return {value.x(), 0, 0};
    return value;
}

bool frameInRange(int frame) { return frame >= Timing::minFrame && frame <= Timing::maxFrame; }

// The first key at or after the frame.
QVector<Key>::const_iterator keyAtOrAfter(const QVector<Key> &keys, int frame) {
    return std::lower_bound(keys.cbegin(), keys.cend(), frame, [](const Key &k, int f) { return k.frame < f; });
}

// The index of the track for a channel or a number, or -1.
qsizetype trackIndex(const QVector<Track> &tracks, const Keyed &channel) {
    for (qsizetype i = 0; i < tracks.size(); ++i)
        if (tracks[i].channel == channel.channel && tracks[i].number == channel.number)
            return i;
    return -1;
}

// The index of the key at the frame, or -1.
qsizetype keyIndex(const Track &track, int frame) {
    const auto it = keyAtOrAfter(track.keys, frame);
    return it != track.keys.cend() && it->frame == frame ? it - track.keys.cbegin() : -1;
}

// Puts a key in the track, replacing one at the same frame. The caller has
// checked the frame, the value and the room.
bool putKey(Track *track, const Key &key) {
    const auto at = keyAtOrAfter(track->keys, key.frame) - track->keys.cbegin();
    if (at < track->keys.size() && track->keys[at].frame == key.frame) {
        if (track->keys[at] == key)
            return false;
        track->keys[at] = key;
        return true;
    }
    track->keys.insert(at, key);
    return true;
}

bool comesBefore(const Track &track, const Keyed &channel) {
    return track.channel != channel.channel ? track.channel < channel.channel : track.number < channel.number;
}

void dropEmptyTracks(QVector<Track> *tracks) {
    tracks->removeIf([](const Track &t) { return t.keys.isEmpty(); });
}

// The track for a channel, made empty in channel order if there is none, the
// numbers last and by name.
Track *trackToWrite(QVector<Track> *tracks, const Keyed &channel) {
    const qsizetype found = trackIndex(*tracks, channel);
    if (found >= 0)
        return &(*tracks)[found];
    qsizetype at = 0;
    while (at < tracks->size() && comesBefore((*tracks)[at], channel))
        ++at;
    tracks->insert(at, Track{channel.channel, {}, channel.number});
    return &(*tracks)[at];
}

// Smoothstep: zero slope at both ends and never outside 0..1 for t in 0..1.
double smooth(double t) { return t * t * (3 - 2 * t); }

// How far past the key Overshoot goes: this makes it a tenth of the way.
constexpr double overshootBy = 1.70158;

double overshoot(double t) {
    const double left = t - 1;
    return 1 + (overshootBy + 1) * left * left * left + overshootBy * left * left;
}

// A fall and three bounces, each a parabola: they meet at 1, which is the key.
double bounce(double t) {
    constexpr double steep = 7.5625, spans = 2.75;
    if (t < 1 / spans)
        return steep * t * t;
    const auto arc = [&](double middle, double low) {
        const double off = t - middle / spans;
        return steep * off * off + low;
    };
    return t < 2 / spans ? arc(1.5, 0.75) : t < 2.5 / spans ? arc(2.25, 0.9375) : arc(2.625, 0.984375);
}

// Back and forth by a tenth: each half of it an Overshoot, pulled harder as it
// has half the way.
double anticipateOvershoot(double t) {
    constexpr double by = overshootBy * 1.525;
    const auto half = [](double u) { return u * u * ((by + 1) * u - by) / 2; };
    return t < 0.5 ? half(2 * t) : 1 - half(2 - 2 * t);
}

// A spring let go of at rest. It turns at every sixth of the time, each time a
// third as far from the key; the last turn is at the key, where it stands still.
double elastic(double t) {
    constexpr double pi = 3.14159265358979323846, turns = 6;
    const double fade = std::log(3.0), angle = turns * pi * t;
    const double off = std::exp(-fade * turns * t) * (std::cos(angle) + fade / pi * std::sin(angle));
    return (1 - off) / (1 - std::pow(3.0, -turns));
}

// One coordinate of a curve from 0 to 1 with two points to pull it.
double along(double first, double second, double s) {
    const double left = 1 - s;
    return 3 * left * left * s * first + 3 * left * s * s * second + s * s * s;
}

// How far along a curve a time is. The curve never goes back in time, so there
// is one place, and halving finds it where Newton's steps would leave it.
double placeOnCurve(double x1, double x2, double time) {
    double low = 0, high = 1, s = time, last = 1;
    for (int i = 0; i < 100; ++i) {
        const double off = along(x1, x2, s) - time;
        if (off == 0)
            break;
        (off < 0 ? low : high) = s;
        const double left = 1 - s, slope = 3 * left * left * x1 + 6 * left * s * (x2 - x1) + 3 * s * s * (1 - x2);
        // Newton's step has to stay inside and be at most half the last one,
        // which it isn't where the curve is so flat that the steps only creep.
        double next = s - off / slope;
        if (!(next > low && next < high && std::abs(next - s) <= last / 2))
            next = (low + high) / 2;
        last = std::abs(next - s);
        s = next;
        if (last < 1e-15)
            break;
    }
    return s;
}

// A number a float can hold, or none at all. Adding 0 makes -0 a plain 0, which
// is how it is to be written.
float finiteFloat(const QJsonValue &value) {
    const double read = value.isDouble() ? value.toDouble() : std::numeric_limits<double>::quiet_NaN();
    return std::abs(read) <= double(std::numeric_limits<float>::max()) ? float(read) + 0.0f : std::numeric_limits<float>::quiet_NaN();
}

// A number as it was written, not as the float it is kept as.
double shortest(float value) {
    char buffer[32];
    const auto end = std::to_chars(buffer, buffer + sizeof buffer, value).ptr;
    return QByteArray(buffer, end - buffer).toDouble();
}

// How much one number of the value changes per frame from a key to the next.
double slope(const QVector<Key> &keys, qsizetype from, int part) {
    const Key &a = keys[from], &b = keys[from + 1];
    return (double(b.value[part]) - a.value[part]) / (double(b.frame) - a.frame);
}

// How fast one number of the value passes a key, per frame, for the Through
// on one side of it: before says which.
double speedThrough(const QVector<Key> &keys, qsizetype at, int part, bool before) {
    if (at == 0 || at == keys.size() - 1)
        return 0;
    const double in = slope(keys, at - 1, part), out = slope(keys, at, part);
    // Where it stands still or turns round, it stops.
    if (in * out <= 0)
        return 0;
    const Ease &other = keys[before ? at : at - 1].ease;
    if (other == Ease::Through) {
        // Fritsch and Butland's mean of the two slopes, nearer the one of the
        // shorter side. It is never over three times the lesser, which is
        // what keeps a cubic from passing its ends.
        const double first = double(keys[at].frame) - keys[at - 1].frame, second = double(keys[at + 1].frame) - keys[at].frame;
        const double a = 2 * second + first, b = second + 2 * first;
        return (a + b) / (a / in + b / out);
    }
    // Another ease goes its own way, and this one takes up its speed, as far
    // as it can without passing its ends.
    const double own = before ? in : out;
    const double share = before ? other.startSpeed() : other.endSpeed();
    // One that goes the other way at the key turns round there.
    if (share <= 0)
        return 0;
    const double speed = share * (before ? out : in);
    return std::abs(speed) > 3 * std::abs(own) ? 3 * own : speed;
}

// One number of the value a share of the way from a key to the next, for
// Through: the cubic with those speeds at its ends.
double through(const QVector<Key> &keys, qsizetype from, int part, double t) {
    const double a = keys[from].value[part], b = keys[from + 1].value[part];
    const double frames = double(keys[from + 1].frame) - keys[from].frame;
    const double start = speedThrough(keys, from, part, false) * frames, end = speedThrough(keys, from + 1, part, true) * frames;
    const double left = 1 - t;
    return a + (b - a) * smooth(t) + start * t * left * left - end * t * t * left;
}

// What an ease that passes its keys may not, for one number of a channel's value between
// two keys: the channel's own range, and for a scale nothing, as past it the
// shape is inside out.
std::pair<double, double> reachOf(Channel channel, double from, double to) {
    constexpr double most = std::numeric_limits<float>::max();
    switch (channel) {
    case Channel::Color:
    case Channel::Metallic:
    case Channel::Roughness: return {0, 1};
    case Channel::Emission:
    case Channel::Strength: return {0, maxStrength};
    case Channel::FieldOfView: return {minFieldOfView, maxFieldOfView};
    case Channel::Height: return {minParallelHeight, maxParallelHeight};
    case Channel::Focus: return {0.05, 10000};
    case Channel::Blur: return {0, 10};
    case Channel::Along:
    case Channel::Number: return {-maxAlong, maxAlong};
    case Channel::Shape: return {-maxShapeWeight, maxShapeWeight};
    case Channel::Scale: return {from >= 0 && to >= 0 ? 0 : -most, from <= 0 && to <= 0 ? 0 : most};
    default: return {-most, most};
    }
}

// Copies, or moves, every key at `from` to `to`.
bool transferKeys(QVector<Track> *tracks, int from, int to, bool move) {
    if (from == to || !frameInRange(to))
        return false;
    // All or nothing: a copy into a full track that has no key at `to` would
    // leave the frame half keyed. A move never grows a track.
    for (const Track &track : *tracks)
        if (keyIndex(track, from) >= 0 && keyIndex(track, to) < 0 && track.keys.size() >= maxKeysPerTrack && !move)
            return false;
    bool changed = false;
    for (Track &track : *tracks) {
        const qsizetype source = keyIndex(track, from);
        if (source < 0)
            continue;
        Key key = track.keys[source];
        key.frame = to;
        if (move) {
            track.keys.removeAt(source);
            changed = true;
        }
        changed |= putKey(&track, key);
    }
    return changed;
}

} // namespace

QString channelName(Channel channel) {
    for (const ChannelEntry &entry : channelNames)
        if (entry.channel == channel)
            return entry.name;
    return {};
}

bool channelFromName(const QString &name, Channel *channel) {
    for (const ChannelEntry &entry : channelNames)
        if (name == QLatin1String(entry.name)) {
            *channel = entry.channel;
            return true;
        }
    return false;
}

QString keyedName(const Keyed &keyed) {
    return keyed.channel == Channel::Number ? "number." + keyed.number
        : keyed.channel == Channel::Shape   ? "shape." + keyed.number
                                            : channelName(keyed.channel);
}

bool keyedFromName(const QString &name, Keyed *keyed) {
    keyed->number.clear();
    const bool shape = name.startsWith("shape.");
    if (!shape && !name.startsWith("number."))
        return channelFromName(name, &keyed->channel);
    keyed->channel = shape ? Channel::Shape : Channel::Number;
    keyed->number = name.mid(shape ? 6 : 7);
    return !keyed->number.isEmpty();
}

double Ease::shareAt(double t) const {
    switch (kind) {
    case Constant: return 0;
    case Linear: return t;
    case Smooth:
    case Through: return smooth(t);
    case EaseIn: return t * t;
    case EaseOut: return t * (2 - t);
    case Overshoot: return overshoot(t);
    case Bounce: return bounce(t);
    case Anticipate: return 1 - overshoot(1 - t);
    case AnticipateOvershoot: return anticipateOvershoot(t);
    case Elastic: return elastic(t);
    case Curve: return t <= 0 ? 0 : t >= 1 ? 1 : along(y1, y2, placeOnCurve(x1, x2, t));
    }
    return t;
}

double Ease::startSpeed() const {
    switch (kind) {
    case Linear: return 1;
    case EaseOut: return 2;
    case Overshoot: return overshootBy + 3;
    // The way to the first point that isn't where it starts.
    case Curve: return x1 != 0 || y1 != 0 ? double(y1) / x1 : x2 != 0 || y2 != 0 ? double(y2) / x2 : 1;
    default: return 0;
    }
}

double Ease::endSpeed() const {
    switch (kind) {
    case Linear: return 1;
    case EaseIn: return 2;
    case Anticipate: return overshootBy + 3;
    case Curve: return x2 != 1 || y2 != 1 ? (1 - double(y2)) / (1 - double(x2)) : x1 != 1 || y1 != 1 ? (1 - double(y1)) / (1 - double(x1)) : 1;
    default: return 0;
    }
}

bool Ease::passesKeys() const {
    switch (kind) {
    case Overshoot:
    case Anticipate:
    case AnticipateOvershoot:
    case Elastic: return true;
    // With both points between the keys, so is all of the curve.
    case Curve: return std::min(y1, y2) < 0 || std::max(y1, y2) > 1;
    default: return false;
    }
}

Ease curveNear(const Ease &ease) {
    const auto round = [](double number) { return float(std::round(number * 100) / 100); };
    switch (ease.kind) {
    case Ease::Curve: return ease;
    case Ease::AnticipateOvershoot: return {0.68f, -0.6f, 0.32f, 1.6f};
    case Ease::Constant:
    case Ease::Bounce:
    case Ease::Elastic: return curveNear(Ease::Smooth);
    // The rest are cubic in time, and with the points a third and two thirds
    // along so is the curve; its speeds at the ends then make it the same one.
    default: return {round(1 / 3.0), round(ease.startSpeed() / 3), round(2 / 3.0), round(1 - ease.endSpeed() / 3)};
    }
}

QString easeName(const Ease &ease) {
    if (ease.kind == Ease::Curve) {
        QStringList numbers;
        for (float number : {ease.x1, ease.y1, ease.x2, ease.y2})
            numbers << QString::number(shortest(number), 'g', QLocale::FloatingPointShortest);
        return '[' + numbers.join(", ") + ']';
    }
    for (const EaseEntry &entry : easeEntries)
        if (entry.ease == ease.kind)
            return entry.name;
    return {};
}

bool easeFromName(const QString &name, Ease *ease) {
    for (const EaseEntry &entry : easeEntries)
        if (name == QLatin1String(entry.name)) {
            *ease = entry.ease;
            return true;
        }
    return false;
}

QStringList easeNames() {
    QStringList names;
    for (const EaseEntry &entry : easeEntries)
        names << entry.name;
    return names;
}

QJsonValue easeToJson(const Ease &ease) {
    if (ease.kind != Ease::Curve)
        return easeName(ease);
    return QJsonArray{shortest(ease.x1), shortest(ease.y1), shortest(ease.x2), shortest(ease.y2)};
}

bool easeFromJson(const QJsonValue &json, Ease *ease, QString *why) {
    const auto wrong = [why](const QString &text) {
        if (why)
            *why = text;
        return false;
    };
    if (json.isString()) {
        const QString name = json.toString();
        return easeFromName(name, ease) || wrong(QString("ease must be one of %1, or a curve of its own as four numbers, [x1, y1, x2, y2], not \"%2\"")
                                                     .arg(easeNames().join(", "), name));
    }
    if (!json.isArray())
        return wrong(QString("ease must be a name, one of %1, or a curve of its own as four numbers, [x1, y1, x2, y2], like [0.3, 0, 0.1, 1]")
                         .arg(easeNames().join(", ")));
    const QJsonArray list = json.toArray();
    if (list.size() != 4)
        return wrong(QString("ease as a curve is four numbers, [x1, y1, x2, y2], like [0.3, 0, 0.1, 1], and this has %1").arg(list.size()));
    float read[4];
    const char *const names[] = {"x1", "y1", "x2", "y2"};
    for (int i = 0; i < 4; ++i)
        if (read[i] = finiteFloat(list[i]); std::isnan(read[i]))
            return wrong(QString("ease as a curve is four numbers, [x1, y1, x2, y2], like [0.3, 0, 0.1, 1], and its %1 is no number that can be used").arg(names[i]));
    for (int i : {0, 2})
        if (const double x = list[i].toDouble(); x < 0 || x > 1)
            return wrong(QString("ease: %1 is %2 and must be from 0 to 1, as x is a share of the time; only y1 and y2, shares of the way, "
                                 "may go below 0, to draw back, or over 1, to go too far")
                             .arg(names[i], QString::number(x)));
    *ease = Ease(read[0], read[1], read[2], read[3]);
    return true;
}

int channelSize(Channel channel) {
    switch (channel) {
    case Channel::Position:
    case Channel::Rotation:
    case Channel::Scale:
    case Channel::Color:
        return 3;
    default:
        return 1;
    }
}

bool channelFits(Channel channel, bool hasMesh, bool isLight, bool isCamera) {
    switch (channel) {
    case Channel::Position:
    case Channel::Rotation:
    case Channel::Scale:
    case Channel::Visible:
        return true;
    case Channel::Color:
        return hasMesh || isLight;
    case Channel::Metallic:
    case Channel::Roughness:
    case Channel::Emission:
        return hasMesh;
    case Channel::Strength:
        return isLight;
    case Channel::FieldOfView:
    case Channel::Height:
    case Channel::Focus:
    case Channel::Blur:
    case Channel::Active:
        return isCamera;
    case Channel::Shape:
        return hasMesh;
    case Channel::Along:
    case Channel::Number:
        return true;
    }
    return false;
}

bool valueAt(const Track &track, double frame, QVector3D *value) {
    const QVector<Key> &keys = track.keys;
    if (keys.isEmpty())
        return false;
    // A frame that is no number at all shows the first key rather than junk.
    if (std::isnan(frame) || frame <= keys.first().frame) {
        *value = keys.first().value;
        return true;
    }
    if (frame >= keys.last().frame) {
        *value = keys.last().value;
        return true;
    }
    // The last key at or before the frame; there is one after it, as the
    // frame is before the last key.
    const auto after = std::upper_bound(keys.cbegin(), keys.cend(), frame,
                                        [](double f, const Key &k) { return f < k.frame; });
    const Key &a = *(after - 1), &b = *after;
    const double t = (frame - a.frame) / double(b.frame - a.frame);
    if (t <= 0 || track.channel == Channel::Visible || a.ease == Ease::Constant) {
        *value = a.value;
        return true;
    }
    const double s = a.ease.shareAt(t);
    QVector3D result;
    for (int i = 0; i < 3; ++i) {
        const double from = a.value[i], to = b.value[i];
        // Worked in double and kept between the two keys, so rounding can
        // never carry the value past either of them; only an ease
        // that is meant to does, as far as the channel goes.
        const double v = a.ease == Ease::Through ? through(keys, &a - keys.constData(), i, t) : from + (to - from) * s;
        double low = std::min(from, to), high = std::max(from, to);
        if (from != to && a.ease.passesKeys()) {
            const auto [least, most] = reachOf(track.channel, from, to);
            low = std::min(low, least);
            high = std::max(high, most);
        }
        result[i] = float(std::clamp(v, low, high));
    }
    *value = result;
    return true;
}

Pose posed(const Pose &rest, const QVector<Track> &tracks, double frame) {
    // Only keyed channels are written, so the rest of the pose stays exactly
    // as it was (a colour read and written back would lose precision).
    Pose pose = rest;
    for (const Track &track : tracks) {
        QVector3D value;
        if (valueAt(track, frame, &value))
            setChannelValue(&pose, track.channel, value);
    }
    return pose;
}

QVector3D channelValue(const Pose &pose, Channel channel) {
    switch (channel) {
    case Channel::Position:
        return pose.position;
    case Channel::Rotation:
        return pose.rotation;
    case Channel::Scale:
        return pose.scale;
    case Channel::Color:
        if (!pose.color.isValid())
            return {};
        return {float(pose.color.redF()), float(pose.color.greenF()), float(pose.color.blueF())};
    case Channel::Metallic:
        return {pose.metallic, 0, 0};
    case Channel::Roughness:
        return {pose.roughness, 0, 0};
    case Channel::Emission:
        return {pose.emission, 0, 0};
    case Channel::Strength:
        return {pose.strength, 0, 0};
    case Channel::FieldOfView:
        return {pose.fieldOfView, 0, 0};
    case Channel::Height:
        return {pose.parallelHeight, 0, 0};
    case Channel::Focus:
        return {pose.focus, 0, 0};
    case Channel::Blur:
        return {pose.blur, 0, 0};
    case Channel::Visible:
        return {pose.visible ? 1.0f : 0.0f, 0, 0};
    case Channel::Active:
        return {1, 0, 0};
    case Channel::Along:
        return {pose.along, 0, 0};
    // A number isn't of the pose: a RigScope has it. Nor is a shape.
    case Channel::Number:
    case Channel::Shape:
        return {};
    }
    return {};
}

void setChannelValue(Pose *pose, Channel channel, const QVector3D &value) {
    switch (channel) {
    case Channel::Position:
        pose->position = value;
        break;
    case Channel::Rotation:
        pose->rotation = value;
        break;
    case Channel::Scale:
        pose->scale = value;
        break;
    case Channel::Color: {
        // Out of range, or not a number, QColor would turn extended or
        // invalid; a colour key is always plain 0..1.
        const auto unit = [](float c) { return std::isnan(c) ? 0.0f : std::clamp(c, 0.0f, 1.0f); };
        const float alpha = pose->color.isValid() ? pose->color.alphaF() : 1.0f;
        pose->color = QColor::fromRgbF(unit(value.x()), unit(value.y()), unit(value.z()), alpha);
        break;
    }
    case Channel::Metallic:
        pose->metallic = value.x();
        break;
    case Channel::Roughness:
        pose->roughness = value.x();
        break;
    case Channel::Emission:
        pose->emission = value.x();
        break;
    case Channel::Strength:
        pose->strength = value.x();
        break;
    case Channel::FieldOfView:
        pose->fieldOfView = value.x();
        break;
    case Channel::Height:
        pose->parallelHeight = value.x();
        break;
    case Channel::Focus:
        pose->focus = value.x();
        break;
    case Channel::Blur:
        pose->blur = value.x();
        break;
    case Channel::Visible:
        pose->visible = value.x() >= 0.5f;
        break;
    case Channel::Active:
    case Channel::Number:
    case Channel::Shape:
        break;
    case Channel::Along:
        pose->along = value.x();
        break;
    }
}

bool setKey(QVector<Track> *tracks, const Keyed &channel, int frame, const QVector3D &value, Ease ease) {
    if (!frameInRange(frame) || !finite(value))
        return false;
    const qsizetype found = trackIndex(*tracks, channel);
    if (found >= 0) {
        const Track &track = (*tracks)[found];
        if (track.keys.size() >= maxKeysPerTrack && keyIndex(track, frame) < 0)
            return false;
    }
    return putKey(trackToWrite(tracks, channel), Key{frame, normalized(channel.channel, value), ease});
}

bool removeKey(QVector<Track> *tracks, const Keyed &channel, int frame) {
    const qsizetype found = trackIndex(*tracks, channel);
    if (found < 0)
        return false;
    const qsizetype at = keyIndex((*tracks)[found], frame);
    if (at < 0)
        return false;
    (*tracks)[found].keys.removeAt(at);
    dropEmptyTracks(tracks);
    return true;
}

bool dropTrack(QVector<Track> *tracks, const Keyed &channel) {
    return tracks->removeIf([&channel](const Track &track) { return track.of() == channel; }) > 0;
}

bool removeKeysAt(QVector<Track> *tracks, int frame) {
    bool changed = false;
    for (Track &track : *tracks) {
        const qsizetype at = keyIndex(track, frame);
        if (at >= 0) {
            track.keys.removeAt(at);
            changed = true;
        }
    }
    dropEmptyTracks(tracks);
    return changed;
}

bool moveKeys(QVector<Track> *tracks, int from, int to) { return transferKeys(tracks, from, to, true); }

bool copyKeys(QVector<Track> *tracks, int from, int to) { return transferKeys(tracks, from, to, false); }

bool setEase(QVector<Track> *tracks, int frame, Ease ease) {
    bool changed = false;
    for (Track &track : *tracks) {
        const qsizetype at = keyIndex(track, frame);
        if (at >= 0 && track.keys[at].ease != ease) {
            track.keys[at].ease = ease;
            changed = true;
        }
    }
    return changed;
}

Ease easeFor(const QVector<Track> &tracks, const Keyed &channel, int frame) {
    const Track *track = trackFor(tracks, channel);
    if (!track || track->keys.isEmpty())
        return Ease::Smooth;
    const auto at = keyAtOrAfter(track->keys, frame);
    if (at != track->keys.cend() && at->frame == frame)
        return at->ease;
    const Key &beside = at == track->keys.cbegin() ? *at : *(at - 1);
    return beside.ease == Ease::Through ? Ease::Through : Ease::Smooth;
}

bool hasKey(const QVector<Track> &tracks, const Keyed &channel, int frame) {
    const Track *track = trackFor(tracks, channel);
    return track && keyIndex(*track, frame) >= 0;
}

const Track *trackFor(const QVector<Track> &tracks, const Keyed &channel) {
    const qsizetype found = trackIndex(tracks, channel);
    return found >= 0 ? &tracks[found] : nullptr;
}

QVector<int> keyFrames(const QVector<Track> &tracks) {
    QVector<int> frames;
    for (const Track &track : tracks)
        for (const Key &key : track.keys)
            frames << key.frame;
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

int nextKeyFrame(const QVector<Track> &tracks, int frame) {
    int best = -1;
    for (const Track &track : tracks) {
        const auto it = std::upper_bound(track.keys.cbegin(), track.keys.cend(), frame,
                                         [](int f, const Key &k) { return f < k.frame; });
        if (it != track.keys.cend() && (best < 0 || it->frame < best))
            best = it->frame;
    }
    return best;
}

int previousKeyFrame(const QVector<Track> &tracks, int frame) {
    int best = -1;
    for (const Track &track : tracks) {
        const auto it = keyAtOrAfter(track.keys, frame);
        if (it != track.keys.cbegin() && (it - 1)->frame > best)
            best = (it - 1)->frame;
    }
    return best;
}

double frameAtTime(const Timing &timing, double seconds) { return timing.first + seconds * std::max(timing.fps, 1); }

double timeAtFrame(const Timing &timing, double frame) { return (frame - timing.first) / std::max(timing.fps, 1); }

int frameCount(const Timing &timing) {
    const qint64 count = qint64(timing.last) - timing.first + 1;
    return int(std::clamp<qint64>(count, 1, std::numeric_limits<int>::max()));
}

Timing clamped(Timing timing) {
    timing.fps = std::clamp(timing.fps, Timing::minFps, Timing::maxFps);
    timing.first = std::clamp(timing.first, Timing::minFrame, Timing::maxFrame);
    timing.last = std::clamp(timing.last, timing.first, Timing::maxFrame);
    return timing;
}
