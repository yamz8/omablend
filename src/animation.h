#pragma once

#include <QColor>
#include <QString>
#include <QVector>
#include <QVector3D>

// Keyframe animation, on its own: no scene, no window. An object carries
// tracks, one per animated channel; a track's keys say what the value is at
// whole frames, and valueAt() says what it is in between. Evaluating is pure:
// showing a frame never changes what is stored.

// What a track animates. Vector channels use all of Key::value; the others
// use its x. Color is linear-free sRGB red, green, blue in 0..1; Visible is
// 0 or 1 and always steps.
enum class Channel { Position, Rotation, Scale, Color, Metallic, Roughness, Emission, Strength, FieldOfView, Visible };

// How the value travels from a key to the next one.
enum class Ease { Constant, Linear, Smooth };

struct Key {
    int frame = 1;
    QVector3D value;
    Ease ease = Ease::Smooth;
    bool operator==(const Key &other) const = default;
};

// Keys are kept sorted by frame, one per frame.
struct Track {
    Channel channel = Channel::Position;
    QVector<Key> keys;
    bool operator==(const Track &other) const = default;
};

// The scene's frame range and speed.
struct Timing {
    static constexpr int minFrame = 0;
    static constexpr int maxFrame = 100000;
    static constexpr int minFps = 1;
    static constexpr int maxFps = 120;
    int first = 1;
    int last = 120;
    int fps = 24;
    bool operator==(const Timing &other) const = default;
};

inline constexpr int maxKeysPerTrack = 10000;

// Everything of one object that a track can drive. Rotation is in degrees as
// typed, never wrapped: a key at 0 and one at 720 turn twice.
struct Pose {
    QVector3D position;
    QVector3D rotation;
    QVector3D scale{1, 1, 1};
    QColor color;
    float metallic = 0;
    float roughness = 0.6f;
    float emission = 0;
    float strength = 1;
    float fieldOfView = 50;
    bool visible = true;
};

// File and UI names: "position", "rotation", "scale", "color", "metallic",
// "roughness", "emission", "strength", "fov", "visible"; "constant",
// "linear", "smooth".
QString channelName(Channel channel);
bool channelFromName(const QString &name, Channel *channel);
QString easeName(Ease ease);
bool easeFromName(const QString &name, Ease *ease);
// 3 for position, rotation, scale and color; 1 for the rest.
int channelSize(Channel channel);
// Which kinds of object have the channel: every object has position,
// rotation, scale and visible; meshes have color and the material ones;
// lights have color and strength; cameras have fov.
bool channelFits(Channel channel, bool hasMesh, bool isLight, bool isCamera);

// The track's value at a frame, which may be between whole frames. Before the
// first key it is the first key's value, after the last the last's. False
// when the track has no keys.
bool valueAt(const Track &track, double frame, QVector3D *value);
// The pose with every track's value at the frame written over it.
Pose posed(const Pose &rest, const QVector<Track> &tracks, double frame);
// One channel of a pose, read and written the way keys hold it.
QVector3D channelValue(const Pose &pose, Channel channel);
void setChannelValue(Pose *pose, Channel channel, const QVector3D &value);

// Key editing. Each returns whether anything changed, keeps keys sorted and
// one per frame, and drops a track left without keys.
bool setKey(QVector<Track> *tracks, Channel channel, int frame, const QVector3D &value, Ease ease = Ease::Smooth);
bool removeKey(QVector<Track> *tracks, Channel channel, int frame);
bool removeKeysAt(QVector<Track> *tracks, int frame);
// Moves every key at `from` to `to`, replacing keys already there.
bool moveKeys(QVector<Track> *tracks, int from, int to);
// Copies every key at `from` to `to`, replacing keys already there.
bool copyKeys(QVector<Track> *tracks, int from, int to);
bool setEase(QVector<Track> *tracks, int frame, Ease ease);
bool hasKey(const QVector<Track> &tracks, Channel channel, int frame);
const Track *trackFor(const QVector<Track> &tracks, Channel channel);
// Every frame that has a key on any track, ascending, each once.
QVector<int> keyFrames(const QVector<Track> &tracks);
// The nearest key frame strictly after or before `frame`, or -1.
int nextKeyFrame(const QVector<Track> &tracks, int frame);
int previousKeyFrame(const QVector<Track> &tracks, int frame);
