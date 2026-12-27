#pragma once

#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVector3D>
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <optional>

#include "animation.h"
#include "formula.h"

struct Curve;
struct SceneObject;

// What makes one number of a scene follow from others, so that a thing is
// changed in one place: a sofa's width, how far a train has come.
//
// An object can have numbers of its own, by name: {"width": 2.1, "seats": 3}.
// Its own formulas and those of everything under it, by parent, may use them,
// the nearest of a name counting. So a sofa is its frame with the numbers, and
// cushions, legs and throw as its children, and a copy of it has a width of its
// own. A number can have keys like any channel, as "number.width", and all that is
// made of it moves. It may be a formula itself, "width / seats"; of its own name in
// that, the one further up is meant.
//
// A formula drives one number of an object: "position.x", "scale.y",
// "roughness", "strength". A child's position and rotation are measured from
// its parent, along the parent's axes and in scene units, so the whole can be
// moved and turned. Besides numbers, a formula knows
//   value  what the object has there, by its keys or at rest
//   along  how far the nearest that follows a path, itself or one above, is
//   frame  the frame shown, 1 at rest
//
// A number can also be read off another object, wherever that goes: what one of
// its channels or numbers shows, or how far two are from each other (RigRead).
// It is known like any other from there on, so whatever takes a formula can go by
// it. To what is read belongs an order: what a thing's place goes by is worked out
// before the thing's place, its turn, size and looks each on their own, so that a
// lamp can shine by how far off it is itself (RigReads).
//
// And an object can follow a path, which is another object made from a curve:
// it stands `along` scene units from the path's start, and that is a channel
// with keys like any other. Past an end it goes straight on; a closed path goes
// round. One can keep its place `gap` behind another, as a wagon does.
//
// The Backend settles its list after every change (settleRigs()), so an object
// as stored always is where its formulas have it at rest, and reads right where
// nothing is known of any of this. At a frame posesAt() works them out anew.

// As far as anything goes along a path, either way.
inline constexpr double maxAlong = 1e6;
// Whether a number can have the name: one a formula can say, and none of those
// it knows already.
bool isRigNumberName(const QString &name);

// What a formula sets.
struct RigTarget {
    Channel channel = Channel::Position;
    int axis = 0; // 0 to 2 for x, y and z, or r, g and b of a colour.
    bool operator==(const RigTarget &other) const { return channel == other.channel && axis == other.axis; }
};
// "position.x", "color.r", "roughness". False for what is no such thing.
bool rigTargetFromName(const QString &name, RigTarget *target);
QString rigTargetName(const RigTarget &target);

// A number that another object says, as it is shown at the frame.
struct RigRead {
    enum What : quint8 { Distance, OfChannel, OfNumber };
    // What a place, a turn or a size is measured by: the parent of the one read,
    // as a formula on that channel is, the scene, or another object.
    enum Space : quint8 { Parent, World, Object };
    What what = OfChannel;
    Space space = Parent;
    QString object; // The lasting id of the one read, or of the first of two.
    QString other;  // That of the second of a distance, or of the one measured from.
    RigTarget target;
    QString number;
    bool operator==(const RigRead &o) const {
        return what == o.what && space == o.space && object == o.object && other == o.other && target == o.target && number == o.number;
    }
    // As a file or an operation says it, with what `named` calls the objects.
    QJsonObject json(const std::function<QJsonValue(const QString &)> &named) const;
    // The same in few words: "Crank.rotation.x", "distance(Door, Visitor)".
    QString text(const std::function<QString(const QString &)> &named) const;
    // Reads that back, but for the objects, whose fields are left to the caller:
    // "distance", or "object" and "from". What is wrong with it, or empty.
    QString take(const QJsonObject &json);
};

struct RigNumber {
    double value = 0; // What it comes to, for one that isn't plain. Of a read not worked out yet, not a number.
    QString text = {}; // The formula, or empty for a plain number.
    Formula formula = {};
    std::shared_ptr<const RigRead> read = nullptr; // What says it, for one that is read. It has no formula then.
    bool isPlain() const { return text.isEmpty() && !read; }
    bool operator==(const RigNumber &other) const {
        return text == other.text && (read == other.read || (read && other.read && *read == *other.read)) && (value == other.value || !isPlain());
    }
};

// How much of a shape its mesh shows (see shapekeys.h). Its formula can say how
// far a bone is bent from rest, for a shape that mends a joint as it bends:
// "bend" is the whole of the turn in degrees, never below 0, and "bendX", "bendY"
// and "bendZ" how far it is turned about each of the bone's own ways.
struct RigShape : RigNumber {
    QString bone; // Its lasting id, or empty.
    bool operator==(const RigShape &other) const { return RigNumber::operator==(other) && bone == other.bone; }
};
inline const QStringList bendNames{"bend", "bendX", "bendY", "bendZ"};

struct RigDrive {
    RigTarget target;
    QString text;
    Formula formula;
    bool operator==(const RigDrive &other) const { return target == other.target && text == other.text; }
};

struct RigFollow {
    QString path;       // The path's lasting id, or empty for none.
    QString behind;     // That of one to keep behind of, or empty.
    double gap = 0;     // How far.
    QVector3D offset;   // Aside, up and ahead of the path.
    bool face = true;   // Whether it turns with the path.
    QVector3D turn;     // Turned this much more, in degrees.
    bool isSet() const { return !path.isEmpty(); }
    bool operator==(const RigFollow &other) const {
        return path == other.path && behind == other.behind && gap == other.gap && offset == other.offset && face == other.face
            && turn == other.turn;
    }
};

// What the end of a limb of bones reaches for (see reach.h).
struct RigReach {
    QString target;       // The lasting id of what it reaches for, or empty for none.
    QString pole;         // That of what the limb bends towards, or empty.
    int bones = 2;        // How many bones above it bend.
    bool stretch = false; // Whether they grow to reach what is too far off.
    bool turn = false;    // Whether the end turns with the target, and not with the limb.
    bool isSet() const { return !target.isEmpty(); }
    bool operator==(const RigReach &other) const {
        return target == other.target && pole == other.pole && bones == other.bones && stretch == other.stretch && turn == other.turn;
    }
};
inline constexpr int maxReachBones = 64;

// Which side of an object faces what it aims at.
enum class RigSide { X, MinusX, Y, MinusY, Z, MinusZ };
QString rigSideName(RigSide side); // "x", "-x" and so on.
bool rigSideFromName(const QString &name, RigSide *side);

// What an object goes on facing, wherever either goes: a camera a runner, an
// eye a fly. It is turned once all else has placed it, and what hangs from it
// goes along.
struct RigAim {
    QString target;     // The lasting id of what it faces, or empty for nothing.
    QVector3D offset;   // From that one's place, along its axes and in scene units.
    RigSide side = RigSide::Z;
    bool level = true;  // Kept upright, or turned the shortest way from how it is.
    RigNumber share{1}; // How much of the turn it makes, 0 to 1.
    double most = 180;  // The furthest it turns from how it would be, in degrees.
    bool isSet() const { return !target.isEmpty(); }
    // Whether it comes to the same however it was turned before, so that an object
    // can be stored as aimed. Any other aim is only seen in what is shown.
    bool settles() const {
        return isSet() && level && side != RigSide::Y && side != RigSide::MinusY && share.text.isEmpty() && share.value >= 1 && most >= 180;
    }
    bool operator==(const RigAim &other) const {
        return target == other.target && offset == other.offset && side == other.side && level == other.level && share == other.share && most == other.most;
    }
};

struct Rig {
    QMap<QString, RigNumber> numbers;
    QMap<QString, RigShape> shapes; // Those of its mesh that weigh anything, by name.
    QVector<RigDrive> drives; // At most one to a target.
    RigFollow follow;
    RigReach reach;
    RigAim aim;
    double along = 0;
    // With a formula on any axis of the rotation, all three as measured from
    // the parent. They can't be had back from the object's own rotation, as
    // the same turn can be said by other angles.
    QVector3D within;

    bool isEmpty() const { return numbers.isEmpty() && shapes.isEmpty() && drives.isEmpty() && !follow.isSet() && !reach.isSet() && !aim.isSet() && along == 0; }
    // Whether it can put the object elsewhere at rest, or change it there, which a
    // reach never does.
    bool acts() const { return !drives.isEmpty() || follow.isSet() || aim.settles(); }
    bool drivesChannel(Channel channel) const;
    const RigDrive *drive(const RigTarget &target) const;
    bool reads() const {
        return std::any_of(numbers.cbegin(), numbers.cend(), [](const RigNumber &one) { return bool(one.read); });
    }
    // Whether anything in it depends on the frame by itself.
    bool usesFrame() const;
    bool operator==(const Rig &other) const {
        return numbers == other.numbers && shapes == other.shapes && drives == other.drives && follow == other.follow && reach == other.reach && aim == other.aim && along == other.along
            && (within == other.within || !drivesChannel(Channel::Rotation));
    }
    bool operator!=(const Rig &other) const { return !(*this == other); }
};

// A path measured for following: places in the path object's own space with its
// scale counted in, so that a unit along it is a scene unit.
class RigPath {
public:
    RigPath(const Curve &curve, const QVector3D &scale);
    double length() const { return m_reach.isEmpty() ? 0 : m_reach.last(); }
    bool isClosed() const { return m_closed; }
    // The place there, and the heading and pitch of the way on, in degrees. The
    // heading runs on past 180 rather than jumping to -180.
    void at(double along, QVector3D *place, double *heading, double *pitch) const;

private:
    QVector<QVector3D> m_places;
    QVector<double> m_reach, m_headings, m_pitches;
    bool m_closed = false;
};

// The parts of an object that are worked out each on their own where formulas read
// other objects, and together where they needn't be apart.
enum RigPart : quint8 { PlacePart = 1, TurnPart = 2, SizePart = 4, LooksPart = 8, WholeRig = 15 };
RigPart rigPartOf(Channel channel);
// Takes over some parts of a pose from another.
void putParts(Pose *to, const Pose &from, int parts);

struct RigStep {
    int row = 0;
    int parts = WholeRig;
    // Those of the row's parts whose formulas read what isn't known yet, which are
    // to be left alone.
    int later = 0;
};

// What the formulas of a scene read of its objects, and the order it asks for.
// There is one to a scene, and none for a scene in which nothing is read.
struct RigReads {
    QHash<QString, int> rows; // Of those read, by their lasting ids.
    QVector<RigStep> steps;   // What to work out, one after the other.
    // Formulas that read what goes by them in turn, which do nothing: by row and
    // place in its drives, or -1 for the share of its aim.
    QSet<QPair<int, int>> led;
    // Per row, those that what it shows goes by, besides its parent and the like.
    QVector<QVector<int>> leans;
    // Per row, the end of the limb it is a bone of, or -1: it is where it is only
    // when that one is done.
    QVector<int> ends;
    // For the first of `led`, who reads whom, all the way round.
    QString circle;
};

// Everything a rig needs of a scene to be worked out, a row to an object.
struct RigNode {
    const Rig *rig = nullptr; // Never null.
    int parent = -1, path = -1, behind = -1;
    // The path, where it is a curve.
    std::shared_ptr<const RigPath> measured;
    bool looksBack = false; // A camera or a light, which faces along -Z.
    // The keys its numbers may have, or null for them as they are at rest.
    const QVector<Track> *tracks = nullptr;
    // What it reaches for, the pole, and the bones that bend, from the top.
    int target = -1, pole = -1;
    QVector<int> limb;
    // The ends of limbs to be worked out first, as this one goes by a bone of theirs.
    QVector<int> after;
    // What it aims at.
    int aimed = -1;
    // The same for every row, or null.
    std::shared_ptr<const RigReads> reads = nullptr;
};

// What there is to be read of the objects at a frame, a row to each.
struct RigSeen {
    QVector<double> alongs; // How far each has come.
    QVector<Pose> poses, rests; // As shown, and at rest.
    // As its own keys and formulas have it, before its parent takes it along.
    QVector<Pose> own;
    // The turn its formulas gave it as measured from its parent, which can't be had
    // back from what it is shown with.
    QVector<std::optional<QVector3D>> turns;
};

// The numbers known to a row, looked up from it upward.
class RigScope {
public:
    // alongs has how far each row has come, for those worked out so far.
    RigScope(const QVector<RigNode> &nodes, const QVector<double> &alongs, double frame)
        : m_nodes(nodes), m_alongs(alongs), m_frame(frame) {}
    // What the objects show, without which nothing can be read of them. It is to
    // outlive this, and may still be being filled in.
    void setSeen(const RigSeen *seen) { m_seen = seen; }
    // The words of bendNames, for the formula of a shape that goes by a bone.
    void setBend(const std::optional<std::array<double, 4>> &bend) { m_bend = bend; }
    // What a formula comes to for a row; not finite, with why, when it can't be
    // worked out: a name nothing has, or one that leads back to itself.
    double value(const Formula &formula, int row, double present, QString *why = nullptr) const;
    // A number of a name for a row, or false when there is none.
    bool number(const QString &name, int row, double *result, QString *why = nullptr) const;

private:
    // What the numbers met on the way came to, by whose they are and their
    // name; nothing yet for those still being worked out.
    using Found = QHash<QPair<int, QString>, std::optional<double>>;
    // own is the number whose formula it is: by its own name it means the one
    // further up.
    double value(const Formula &formula, int row, const QString &own, double present, int depth, Found *known, QString *why) const;
    bool number(const QString &name, int row, bool aboveOnly, int depth, Found *known, double *result, QString *why) const;
    double readOff(const RigRead &read, const RigReads &reads, int depth, Found *known, QString *why) const;
    // A place, a turn or a size as measured from the parent.
    QVector3D within(int row, Channel channel, const RigReads &reads) const;
    const QVector<RigNode> &m_nodes;
    const QVector<double> &m_alongs;
    const RigSeen *m_seen = nullptr;
    double m_frame;
    std::optional<std::array<double, 4>> m_bend;
};

// What a row's rig makes of a pose: its formulas, with the parent as it is at
// rest, and then its place on its path, which is as `path` has it. The sides
// that are null aren't there. along is how far it has come. The first thing
// that couldn't be done goes in why, and is left as it was. Formulas on the parts
// in `later` are left alone, and turn gets the rotation its formulas say as they say it.
void applyRig(const QVector<RigNode> &nodes, const RigScope &scope, int row, const Pose *parentRest, const Pose *path, double along,
              Pose *pose, int later = 0, std::optional<QVector3D> *turn = nullptr, QString *why = nullptr);
// Turns a pose, which is where all else has it, to what its row aims at, whose pose is given.
void applyAim(const QVector<RigNode> &nodes, const RigScope &scope, int row, const Pose &target, Pose *pose);
// Whether an object is stored as its aim has it. A bone never is: how it lies at rest is what its skin goes by.
bool aimSettles(const SceneObject &object);
// How far a row has come: by its keys or at rest, by its formula, or behind.
double rigAlong(const QVector<RigNode> &nodes, const RigScope &scope, int row, double present, const QVector<double> &alongs);

// The order to work rows out in: each after its parent, its path, the one it
// keeps behind and what it reaches for, and a link that leads back counts for nothing and is cut.
QVector<int> rigOrder(QVector<RigNode> *nodes);
// The same as steps, which are more than the rows where parts of a row have to wait
// for what it reads.
QVector<RigStep> rigSteps(QVector<RigNode> *nodes);
// Who reads whom where that leads back to itself, as a sentence, or empty.
QString readCircle(const QVector<SceneObject> &objects);
// The numbers that were read off an object that is gone, and what they stay at, as
// sentences, by comparing a scene to what it was.
QStringList keptReads(const QVector<SceneObject> &before, const QVector<SceneObject> &after);
// Per row, whether it or anything above it reads another object, so that what it
// is made of may change though nothing of its own does.
QVector<bool> readingRows(const QVector<SceneObject> &objects);

// ordered is whether what formulas read is looked up as well, and what must come
// first for it: that takes a while in a large scene, and only who works out poses
// or numbers needs it.
QVector<RigNode> rigNodes(const QVector<SceneObject> &objects, bool ordered = true);
// Whether an object has any of this, and whether it changes from frame to frame
// by keys or a formula of its own.
bool hasRig(const SceneObject &object);
bool changesWithFrame(const SceneObject &object);
bool hasRigs(const QVector<SceneObject> &objects);

// Puts every object where its rig has it at rest, its children going along, and
// says which rows changed. Inputs of recipes that are formulas are set too.
QVector<int> settleRigs(QVector<SceneObject> *objects);
// The same inputs at a frame, for objects already posed, with what their numbers
// are then and how far along they are.
void settleInputs(QVector<SceneObject> *shown, const RigSeen &seen, double frame);

// How much of their shapes they show at a frame, for objects already posed: by keys,
// or by formulas, which may go by bones that have moved since rest.
void settleShapes(const QVector<SceneObject> &rest, QVector<SceneObject> *shown, const RigSeen &seen, double frame);
// The weight of a shape at a frame, by its keys if it has any.
double shapeAt(const SceneObject &object, const QString &name, double frame);

// Has them go without a path, one to keep behind or one to reach for that is gone, standing where
// they are, and numbers read off one that is gone stay what they were; says which did.
QVector<int> dropLostPaths(QVector<SceneObject> *objects);
// Whether the object can have keys on it: a channel of its kind, or a number or
// a shape of its own that is no formula.
bool canKey(const SceneObject &object, const Keyed &channel);
// What a number of its own is at a frame, by its keys if it has any.
double numberAt(const SceneObject &object, const QString &name, double frame);
// Takes away the keys of numbers the object doesn't have.
bool dropLostNumberKeys(SceneObject *object);
// Those that copies name instead of the originals, by lasting id.
void exchangePaths(Rig *rig, const QHash<QString, QString> &keys);

// What keeps an object's rig from working, in plain sentences.
QStringList rigTroubles(const QVector<SceneObject> &objects, int row);
// The same for many, those that have any by their row.
QHash<int, QStringList> rigTroubles(const QVector<SceneObject> &objects, const QVector<int> &rows);
