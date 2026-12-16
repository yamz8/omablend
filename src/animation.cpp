#include "animation.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

struct ChannelEntry {
    Channel channel;
    const char *name;
};

const ChannelEntry channelNames[] = {
    {Channel::Position, "position"}, {Channel::Rotation, "rotation"}, {Channel::Scale, "scale"},
    {Channel::Color, "color"},       {Channel::Metallic, "metallic"}, {Channel::Roughness, "roughness"},
    {Channel::Emission, "emission"}, {Channel::Strength, "strength"}, {Channel::FieldOfView, "fov"},
    {Channel::Focus, "focus"},       {Channel::Blur, "blur"},         {Channel::Visible, "visible"},
};

struct EaseEntry {
    Ease ease;
    const char *name;
};

const EaseEntry easeNames[] = {{Ease::Constant, "constant"}, {Ease::Linear, "linear"}, {Ease::Smooth, "smooth"}};

bool finite(const QVector3D &v) { return std::isfinite(v.x()) && std::isfinite(v.y()) && std::isfinite(v.z()); }

// A value the way a key of the channel stores it, so that two keys that mean
// the same thing compare equal.
QVector3D normalized(Channel channel, const QVector3D &value) {
    if (channel == Channel::Visible)
        return {value.x() >= 0.5f ? 1.0f : 0.0f, 0, 0};
    if (channelSize(channel) == 1)
        return {value.x(), 0, 0};
    return value;
}

bool frameInRange(int frame) { return frame >= Timing::minFrame && frame <= Timing::maxFrame; }

// The first key at or after the frame.
QVector<Key>::const_iterator keyAtOrAfter(const QVector<Key> &keys, int frame) {
    return std::lower_bound(keys.cbegin(), keys.cend(), frame, [](const Key &k, int f) { return k.frame < f; });
}

// The index of the track for a channel, or -1.
qsizetype trackIndex(const QVector<Track> &tracks, Channel channel) {
    for (qsizetype i = 0; i < tracks.size(); ++i)
        if (tracks[i].channel == channel)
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

void dropEmptyTracks(QVector<Track> *tracks) {
    tracks->removeIf([](const Track &t) { return t.keys.isEmpty(); });
}

// The track for a channel, made empty in channel order if there is none.
Track *trackToWrite(QVector<Track> *tracks, Channel channel) {
    const qsizetype found = trackIndex(*tracks, channel);
    if (found >= 0)
        return &(*tracks)[found];
    qsizetype at = 0;
    while (at < tracks->size() && int((*tracks)[at].channel) < int(channel))
        ++at;
    tracks->insert(at, Track{channel, {}});
    return &(*tracks)[at];
}

// Smoothstep: zero slope at both ends and never outside 0..1 for t in 0..1.
double smooth(double t) { return t * t * (3 - 2 * t); }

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

QString easeName(Ease ease) {
    for (const EaseEntry &entry : easeNames)
        if (entry.ease == ease)
            return entry.name;
    return {};
}

bool easeFromName(const QString &name, Ease *ease) {
    for (const EaseEntry &entry : easeNames)
        if (name == QLatin1String(entry.name)) {
            *ease = entry.ease;
            return true;
        }
    return false;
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
    case Channel::Focus:
    case Channel::Blur:
        return isCamera;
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
    const double s = a.ease == Ease::Smooth ? smooth(t) : t;
    QVector3D result;
    for (int i = 0; i < 3; ++i) {
        const double from = a.value[i], to = b.value[i];
        // Worked in double and kept between the two keys, so rounding can
        // never carry the value past either of them.
        const double v = from + (to - from) * s;
        result[i] = float(std::clamp(v, std::min(from, to), std::max(from, to)));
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
    case Channel::Focus:
        return {pose.focus, 0, 0};
    case Channel::Blur:
        return {pose.blur, 0, 0};
    case Channel::Visible:
        return {pose.visible ? 1.0f : 0.0f, 0, 0};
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
    case Channel::Focus:
        pose->focus = value.x();
        break;
    case Channel::Blur:
        pose->blur = value.x();
        break;
    case Channel::Visible:
        pose->visible = value.x() >= 0.5f;
        break;
    }
}

bool setKey(QVector<Track> *tracks, Channel channel, int frame, const QVector3D &value, Ease ease) {
    if (!frameInRange(frame) || !finite(value))
        return false;
    const qsizetype found = trackIndex(*tracks, channel);
    if (found >= 0) {
        const Track &track = (*tracks)[found];
        if (track.keys.size() >= maxKeysPerTrack && keyIndex(track, frame) < 0)
            return false;
    }
    return putKey(trackToWrite(tracks, channel), Key{frame, normalized(channel, value), ease});
}

bool removeKey(QVector<Track> *tracks, Channel channel, int frame) {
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

bool hasKey(const QVector<Track> &tracks, Channel channel, int frame) {
    const Track *track = trackFor(tracks, channel);
    return track && keyIndex(*track, frame) >= 0;
}

const Track *trackFor(const QVector<Track> &tracks, Channel channel) {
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
