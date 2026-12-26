#pragma once

#include <QColor>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVector3D>

// Keyframe animation, on its own: no scene, no window. An object carries
// tracks, one per animated channel; a track's keys say what the value is at
// whole frames, and valueAt() says what it is in between. Evaluating is pure:
// showing a frame never changes what is stored.

// What a track animates. Vector channels use all of Key::value; the others
// use its x. Color is linear-free sRGB red, green, blue in 0..1; Visible is
// 0 or 1 and always steps. Active is a cut to a camera: its keys are always 1,
// and the camera with the latest one is the one looked through until another
// has one (cameraAt() in shownscene.h), so it is no part of a pose. Along is how far
// something has come along the path it follows (see rig.h). Shape is how much of
// a shape its mesh shows, by the shape's name (see shapekeys.h).
enum class Channel { Position, Rotation, Scale, Color, Metallic, Roughness, Emission, Strength, FieldOfView, Height, Focus, Blur, Visible, Active, Along, Number, Shape };

// How the value travels from a key to the next one: a key's ease is about
// what comes after it, and the last key's is about nothing.
//
// Every one but Through has a shape of its own, the same wherever it is used:
// Smooth starts and ends at rest, EaseIn starts at rest and arrives at speed
// (evenly faster, as a thing falls), EaseOut leaves at speed and comes to
// rest, Overshoot goes a tenth too far and comes back, and Bounce lands and
// bounces three times, each lower. Bounce never passes the key.
//
// Through goes past the keys at either end of it without stopping, where the
// move goes on. It is a cubic whose speed at a key is made of the keys on both
// sides: the same coming in as going out, so a run of Through keys is one
// unbroken move. It is held low enough never to pass a key and come back, and
// it is nothing at a key where the value turns round, at the first key and at
// the last. Each of a vector's three numbers is worked out by itself. Next to
// another ease it takes up that one's speed, so EaseIn, Through, EaseOut is one
// move, and next to one that stands still it comes to rest.
enum class Ease { Constant, Linear, Smooth, Through, EaseIn, EaseOut, Overshoot, Bounce };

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

// What a track is about: a channel, of which an object has at most one track
// each, or one of the object's own numbers (see rig.h), each a track of its own.
// A channel alone is taken wherever one of these is asked for.
struct Keyed {
    Channel channel = Channel::Position;
    QString number;
    Keyed(Channel which = Channel::Position, const QString &name = {}) : channel(which), number(name) {}
    bool operator==(const Keyed &other) const { return channel == other.channel && number == other.number; }
    bool operator!=(const Keyed &other) const { return !(*this == other); }
};

// Keys are kept sorted by frame, one per frame.
struct Track {
    Channel channel = Channel::Position;
    QVector<Key> keys;
    QString number; // The number's or the shape's name, for Channel::Number and Channel::Shape alone.
    Keyed of() const { return {channel, number}; }
    bool operator==(const Track &other) const { return channel == other.channel && number == other.number && keys == other.keys; }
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
    float parallelHeight = 0; // Of a camera without perspective (see SceneObject).
    float focus = 0;
    float blur = 0;
    float along = 0; // How far along the path it follows (see rig.h).
    bool visible = true;
};

// File and UI names: "position", "rotation", "scale", "color", "metallic",
// "roughness", "emission", "strength", "fov", "height", "focus", "blur", "visible", "active"; "constant",
// "linear", "smooth", "through", "easeIn", "easeOut", "overshoot", "bounce".
QString channelName(Channel channel);
bool channelFromName(const QString &name, Channel *channel);
// The same with the numbers and shapes among them: "number.width", "shape.smile".
// Whether an object has one of that name is for the caller to see.
QString keyedName(const Keyed &keyed);
bool keyedFromName(const QString &name, Keyed *keyed);
QString easeName(Ease ease);
bool easeFromName(const QString &name, Ease *ease);
// Every ease's name, in the order they are offered.
QStringList easeNames();
// 3 for position, rotation, scale and color; 1 for the rest.
int channelSize(Channel channel);
// Which kinds of object have the channel: every object has position,
// rotation, scale and visible; meshes have color and the material ones;
// lights have color and strength; cameras have fov, height, focus, blur and active.
bool channelFits(Channel channel, bool hasMesh, bool isLight, bool isCamera);

// The track's value at a frame, which may be between whole frames. Before the
// first key it is the first key's value, after the last the last's. An
// Overshoot stops where the channel's own range does (a roughness of 1), and
// never turns a scale inside out. False when the track has no keys.
bool valueAt(const Track &track, double frame, QVector3D *value);
// The pose with every track's value at the frame written over it.
Pose posed(const Pose &rest, const QVector<Track> &tracks, double frame);
// One channel of a pose, read and written the way keys hold it. Color is
// red, green, blue in 0..1 (an invalid colour reads as black) and is clamped
// to 0..1 when written, keeping the pose colour's alpha; Visible reads 0 or
// 1 and is written true for x >= 0.5. Active reads 1 and writes nothing.
QVector3D channelValue(const Pose &pose, Channel channel);
void setChannelValue(Pose *pose, Channel channel, const QVector3D &value);

// Key editing. Each returns whether anything changed, keeps keys sorted and
// one per frame, and drops a track left without keys. A new track goes in
// channel order, so equal edits give equal track lists. A key's frame must
// lie in Timing::minFrame..maxFrame and its value be finite; a one-number
// channel keeps only x (y and z are stored as 0), and Visible stores 1 for
// x >= 0.5 and 0 otherwise, and Active always 1. A track holds at most maxKeysPerTrack keys: a
// new key past that is refused, replacing one is not, and a copy that would
// overfill any track changes nothing at all.
bool setKey(QVector<Track> *tracks, const Keyed &channel, int frame, const QVector3D &value, Ease ease = Ease::Smooth);
bool removeKey(QVector<Track> *tracks, const Keyed &channel, int frame);
bool removeKeysAt(QVector<Track> *tracks, int frame);
bool dropTrack(QVector<Track> *tracks, const Keyed &channel);
// Moves every key at `from` to `to`, replacing keys already there.
bool moveKeys(QVector<Track> *tracks, int from, int to);
// Copies every key at `from` to `to`, replacing keys already there.
bool copyKeys(QVector<Track> *tracks, int from, int to);
bool setEase(QVector<Track> *tracks, int frame, Ease ease);
// The ease a key set at the frame has when none is asked for: that of the key
// there, or Through where the move it lands in is one, which it would
// otherwise bring to a stop, or Smooth.
Ease easeFor(const QVector<Track> &tracks, const Keyed &channel, int frame);
bool hasKey(const QVector<Track> &tracks, const Keyed &channel, int frame);
const Track *trackFor(const QVector<Track> &tracks, const Keyed &channel);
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
