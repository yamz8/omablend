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
enum class Channel { Position, Rotation, Scale, Color, Metallic, Roughness, Emission, Strength, FieldOfView, Focus, Blur, Visible };

// How the value travels from a key to the next one.
enum class Ease { Constant, Linear, Smooth };

struct Key {
    int frame = 1;
    QVector3D value;
    Ease ease = Ease::Smooth;
    // Spelled out, as the project is C++17 and can't default these.
    bool operator==(const Key &other) const {
        return frame == other.frame && value == other.value && ease == other.ease;
    }
    bool operator!=(const Key &other) const { return !(*this == other); }
};

// Keys are kept sorted by frame, one per frame.
struct Track {
    Channel channel = Channel::Position;
    QVector<Key> keys;
    bool operator==(const Track &other) const { return channel == other.channel && keys == other.keys; }
    bool operator!=(const Track &other) const { return !(*this == other); }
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
    bool operator==(const Timing &other) const {
        return first == other.first && last == other.last && fps == other.fps;
    }
    bool operator!=(const Timing &other) const { return !(*this == other); }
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
    float focus = 0;
    float blur = 0;
    bool visible = true;
};

// File and UI names: "position", "rotation", "scale", "color", "metallic",
// "roughness", "emission", "strength", "fov", "focus", "blur", "visible"; "constant",
// "linear", "smooth".
QString channelName(Channel channel);
bool channelFromName(const QString &name, Channel *channel);
QString easeName(Ease ease);
bool easeFromName(const QString &name, Ease *ease);
// 3 for position, rotation, scale and color; 1 for the rest.
int channelSize(Channel channel);
// Which kinds of object have the channel: every object has position,
// rotation, scale and visible; meshes have color and the material ones;
// lights have color and strength; cameras have fov, focus and blur.
bool channelFits(Channel channel, bool hasMesh, bool isLight, bool isCamera);

// The track's value at a frame, which may be between whole frames. Before the
// first key it is the first key's value, after the last the last's. False
// when the track has no keys.
bool valueAt(const Track &track, double frame, QVector3D *value);
// The pose with every track's value at the frame written over it.
Pose posed(const Pose &rest, const QVector<Track> &tracks, double frame);
// One channel of a pose, read and written the way keys hold it. Color is
// red, green, blue in 0..1 (an invalid colour reads as black) and is clamped
// to 0..1 when written, keeping the pose colour's alpha; Visible reads 0 or
// 1 and is written true for x >= 0.5.
QVector3D channelValue(const Pose &pose, Channel channel);
void setChannelValue(Pose *pose, Channel channel, const QVector3D &value);

// Key editing. Each returns whether anything changed, keeps keys sorted and
// one per frame, and drops a track left without keys. A new track goes in
// channel order, so equal edits give equal track lists. A key's frame must
// lie in Timing::minFrame..maxFrame and its value be finite; a one-number
// channel keeps only x (y and z are stored as 0), and Visible stores 1 for
// x >= 0.5 and 0 otherwise. A track holds at most maxKeysPerTrack keys: a
// new key past that is refused, replacing one is not, and a copy that would
// overfill any track changes nothing at all.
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

// Frames and seconds: frame `first` is at time 0, and each frame lasts
// 1 / fps seconds. An fps below 1 counts as 1.
double frameAtTime(const Timing &timing, double seconds);
double timeAtFrame(const Timing &timing, double frame);
// How many whole frames the range holds, last - first + 1, and at least 1.
int frameCount(const Timing &timing);
// The timing with fps and both ends forced into their limits; a last frame
// before the first is moved up to it.
Timing clamped(Timing timing);
