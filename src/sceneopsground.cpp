#include "sceneopsparts.h"

#include <QMatrix4x4>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <optional>

#include "ground.h"
#include "modifiers.h"
#include "picking.h"
#include "reach.h"
#include "shownscene.h"
#include "skin.h"
#include "skinning.h"
#include "stepfit.h"

// The ground operation: a motion made for level ground, put on ground that isn't.
//
// Each thing is raised by what its underside meets. Where it stands it is raised
// by one height for as long as it does; where it rolls or slides along, by that of
// every frame; and in the air the raise goes over from the one to the next, by the
// lowest arch that clears what is between. The keys stay what they were, raised,
// and only where the move between two of them would leave the ground, or go
// through it, others are put among them.
//
// What the motion was before is kept with the object (SceneObject::ground), so
// that doing it again begins from there.

using namespace sceneops;
using V = QVector3D;

namespace {

// One thing that goes over the ground, frame by frame as it did on level ground.
struct Walker {
    int id = 0, row = -1;
    // Points of its underside, in its own space.
    QVector<V> points;
    float size = 0;
    std::vector<double> ceiling; // By frame, over what height nothing is its ground; none for all.
    double below(size_t f) const { return ceiling.empty() ? std::numeric_limits<double>::infinity() : ceiling[f]; }
    std::vector<Pose> poses; // As it was.
    std::vector<Pose> now;   // The same, or a little sooner or later where it waits.
    std::vector<QMatrix4x4> flat;
    std::vector<V> places;
    std::vector<float> low; // The lowest of its points.
    enum Doing { Air, Stands, Goes };
    std::vector<Doing> doing;
    bool rolls = false;     // Over and over.
    std::vector<int> stand; // Which of the stands a frame is in, or -1.
    struct Stand {
        int from, to;
    };
    std::vector<Stand> stands;
    std::vector<double> raise;
    std::vector<V> shift; // Along the ground, where it waits before a stair.
    // Along its way, where its steps are made a little shorter or longer: by frame,
    // on the ground, and in the air before it is first there and after it was last.
    std::vector<V> stepped;
    V steppedFirst, steppedLast;
    // For a leg to clear the ground: how many frames a foot waits while it is lifted from
    // the stand that ends at a frame, or is over the one that begins there before it is
    // set down, and at each frame in the air how much higher it is than it has to be.
    QHash<int, int> waits, sooner;
    QSet<int> hopeless; // The frames before those in the air in which none of that helped.
    std::vector<double> lift;
    std::vector<double> clear; // How far over the ground it is then, in the air.
    std::vector<QQuaternion> tilt;
    // As it was at a frame that may be between two.
    Pose poseAt(double f) const {
        const size_t before = size_t(std::clamp(f, 0.0, double(poses.size() - 1))), after = std::min(before + 1, poses.size() - 1);
        const float t = float(std::clamp(f - double(before), 0.0, 1.0));
        Pose pose = poses[before];
        if (t <= 0 || before == after)
            return pose;
        const QQuaternion turn = QQuaternion::slerp(QQuaternion::fromEulerAngles(pose.rotation), QQuaternion::fromEulerAngles(poses[after].rotation), t);
        pose.position += (poses[after].position - pose.position) * t;
        pose.scale += (poses[after].scale - pose.scale) * t;
        pose.rotation = nearestSameTurn(turn.toEulerAngles(), pose.rotation);
        return pose;
    }
    QVector<int> missing;  // The frames with nothing under it.
    QVector<QPair<int, double>> aside; // Those that were moved off one, and how far.
    QVector<int> onEdge;   // The first frames of stands on an edge.
};

// A foot and the limb that brings it to one of the walkers.
struct Leg {
    int end = -1, start = -1; // Rows.
    size_t walker = 0;
    V place;                  // Where the end is at rest, in its target's space.
    double length = 0;
    QVector<int> bones; // Rows, from the top.
    // Of what is drawn of it, where it is at rest, and the bones that hold it with how
    // much of it: near the ankle a skin goes with the foot as well.
    struct Point {
        V at;
        std::array<int, 4> rows{-1, -1, -1, -1};
        std::array<float, 4> shares{};
        SkinMethod method = SkinMethod::Linear;
    };
    std::vector<Point> points;
};

// Those that walk together, and how their steps are fitted to the ground.
struct Walk {
    int body = -1; // Its row, or that of the one that walks by itself.
    std::vector<size_t> feet; // Of the walkers.
    StepWay way;
    struct Step {
        size_t foot = 0;
        std::vector<int> stands; // More than one where it is put down again on the spot.
        int from = 0, to = 0;    // Frames.
        int before = -1;         // The step that brought the same foot to where it was.
        double along = 0, length = 0;
        QVector<V> sole; // Seen from above.
        QVector<V> over; // Of the leg above it while it stands, as high as over the level.
        bool begins = false, together = false;
    };
    std::vector<Step> steps;
    bool loops = false;
    double size = 0; // Of the largest foot.
    std::vector<double> by; // How far each is moved.
    std::vector<QHash<int, double>> known; // How bad a place is, by step and cell.
};

const Key *keyAt(const Track *track, int frame) {
    if (!track)
        return nullptr;
    const auto at = std::lower_bound(track->keys.cbegin(), track->keys.cend(), frame, [](const Key &key, int f) { return key.frame < f; });
    return at != track->keys.cend() && at->frame == frame ? &*at : nullptr;
}

void putTrack(QVector<Track> *tracks, Channel channel, const Track *track) {
    dropTrack(tracks, channel);
    if (track)
        for (const Key &key : track->keys)
            setKey(tracks, channel, key.frame, key.value, key.ease);
}

// The keys as they would be with the ground taken away again. What has been
// changed by hand since is changed by as much there. Null, with why, where that
// can't be told.
std::optional<QVector<Track>> withoutGround(const SceneObject &object, bool asItIs, QString *error) {
    if (!object.ground.isSet() || asItIs)
        return object.tracks;
    QVector<Track> tracks = object.tracks;
    for (Channel channel : groundedChannels) {
        const Track *now = trackFor(object.tracks, channel), *made = trackFor(object.ground.made, channel), *flat = trackFor(object.ground.flat, channel);
        if (!made)
            continue;
        if (now && *now == *made) {
            putTrack(&tracks, channel, flat);
            continue;
        }
        const bool whole = now && std::all_of(made->keys.cbegin(), made->keys.cend(), [&](const Key &key) { return keyAt(now, key.frame); });
        if (!whole) {
            *error = QString("%1 was put on the ground before, and since then some of its %2 keys were taken away or moved, so what it was "
                             "before can't be told from them: give \"from\": \"before\" to begin from how it was before the last time, or \"now\" to take the keys as they are for a motion on level ground")
                         .arg(nameOf(object), channelName(channel));
            return std::nullopt;
        }
        const auto was = [&](int frame) {
            V value = channelValue(restPose(object), channel);
            if (flat)
                valueAt(*flat, frame, &value);
            return value;
        };
        QVector<Track> result;
        for (const Key &key : now->keys) {
            const Key *old = keyAt(made, key.frame), *first = keyAt(flat, key.frame);
            if (old && *old == key) {
                if (first)
                    setKey(&result, channel, key.frame, first->value, first->ease);
                continue;
            }
            V then;
            valueAt(*made, key.frame, &then);
            setKey(&result, channel, key.frame, was(key.frame) + (key.value - then), old && old->ease == key.ease && first ? first->ease : key.ease);
        }
        putTrack(&tracks, channel, trackFor(result, channel));
    }
    return tracks;
}

double degreesOf(const QQuaternion &turn) { return 2 * qRadiansToDegrees(std::acos(std::clamp(double(std::abs(turn.scalar())), 0.0, 1.0))); }

SceneObject placedAs(const SceneObject &object, const Pose &pose) {
    SceneObject placed;
    placed.kind = object.kind;
    placed.position = pose.position;
    placed.rotation = pose.rotation;
    placed.scale = pose.scale;
    return placed;
}
QMatrix4x4 matrixOf(const SceneObject &object, const Pose &pose) { return objectTransform(placedAs(object, pose)); }

// What of a mesh the bone holds more than any other does, with all that hold it.
void addHeld(const QVector<SceneObject> &scene, const SceneObject &object, const QString &bone, std::vector<Leg::Point> *points) {
    for (const Modifier &modifier : object.modifiers) {
        if (modifier.type != Modifier::Skin || !modifier.enabled)
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        const SkinWeights weights = skinWeights(mesh, modifier.bones);
        if (weights.size() != mesh.vertices.size())
            continue;
        std::vector<int> rows;
        for (const auto &one : modifier.bones)
            rows.push_back(int(std::find_if(scene.cbegin(), scene.cend(), [&](const SceneObject &other) { return other.key == one.bone; }) - scene.cbegin()));
        const QMatrix4x4 place = objectTransform(object);
        for (qsizetype p = 0; p < mesh.vertices.size(); ++p) {
            if (weights.weights[p][0] <= 0.5f || modifier.bones[weights.bones[p][0]].bone != bone)
                continue;
            Leg::Point point;
            point.at = place.map(mesh.vertices[p]), point.method = modifier.method;
            for (int k = 0; k < 4; ++k)
                if (weights.weights[p][k] > 0 && rows[size_t(weights.bones[p][k])] < int(scene.size()))
                    point.rows[size_t(k)] = rows[size_t(weights.bones[p][k])], point.shares[size_t(k)] = weights.weights[p][k];
            points->push_back(point);
        }
    }
}

// Some of the points, evenly out of them all.
QVector<V> fewer(const QVector<V> &points, int most) {
    if (points.size() <= most)
        return points;
    QVector<V> some;
    const double every = double(points.size()) / most;
    for (int i = 0; i < most; ++i)
        some << points[qsizetype(i * every)];
    return some;
}

// The lowest points, which say how the ground lies under it.
QVector<V> soleOf(const QVector<V> &placed, float low, float size, float within = 0.06f) {
    QVector<V> sole;
    for (const V &p : placed)
        if (p.y() <= low + within * size)
            sole << p;
    return sole;
}

QVector<V> placedBy(const QVector<V> &points, const QMatrix4x4 &place) {
    QVector<V> placed;
    placed.reserve(points.size());
    for (const V &p : points)
        placed << place.map(p);
    return placed;
}

// Keys for a value that is known at every frame: those there are, and more where
// what they give is no longer good. wrong says how far off a value is there, 0 for
// good. Every frame is looked at again after each round, and a frame with a key is right.
Track fitted(Track track, int first, const std::vector<V> &wanted, const std::function<double(int, const V &)> &wrong) {
    const int last = first + int(wanted.size()) - 1;
    for (int round = 0; round < 400; ++round) {
        QVector<Key> &keys = track.keys;
        QVector<int> add;
        qsizetype at = 0;
        double worst = 0;
        int worstAt = -1;
        const auto finish = [&] {
            if (worstAt >= 0)
                add << worstAt;
            worst = 0, worstAt = -1;
        };
        for (int frame = first; frame <= last; ++frame) {
            while (at < keys.size() && keys[at].frame <= frame) {
                ++at;
                finish();
            }
            V value;
            valueAt(track, frame, &value);
            if (const double off = wrong(frame, value); off > worst && !keyAt(&track, frame))
                worst = off, worstAt = frame;
        }
        finish();
        if (add.isEmpty() || keys.size() + add.size() > maxKeysPerTrack)
            return track;
        QVector<Track> tracks{track};
        for (int frame : std::as_const(add)) {
            const auto after = std::upper_bound(keys.begin(), keys.end(), frame, [](int f, const Key &key) { return f < key.frame; });
            Ease ease = Ease::Through;
            if (after != keys.begin() && after != keys.end()) {
                const Key before = *(after - 1);
                if (before.ease == Ease::Constant) {
                    ease = Ease::Constant;
                } else if (before.ease == Ease::Linear && after->frame - before.frame > 3) {
                    // It comes from the one and goes to the other at the speed it had.
                    setKey(&tracks, track.channel, before.frame + 1, wanted[size_t(before.frame + 1 - first)], Ease::Through);
                    setKey(&tracks, track.channel, after->frame - 1, wanted[size_t(after->frame - 1 - first)], Ease::Linear);
                    if (frame == after->frame - 1)
                        ease = Ease::Linear;
                } else if (before.ease == Ease::Linear) {
                    ease = Ease::Linear;
                } else {
                    setKey(&tracks, track.channel, before.frame, before.value, Ease::Through);
                }
            }
            setKey(&tracks, track.channel, frame, wanted[size_t(frame - first)], ease);
        }
        if (tracks[0] == track)
            return track;
        track = tracks[0];
    }
    return track;
}

QString framesSaid(const QVector<int> &frames) {
    QStringList spans;
    for (qsizetype i = 0; i < frames.size();) {
        qsizetype j = i;
        while (j + 1 < frames.size() && frames[j + 1] == frames[j] + 1)
            ++j;
        if (spans.size() == 6) {
            spans << "...";
            break;
        }
        spans << (i == j ? QString::number(frames[i]) : QString("%1-%2").arg(frames[i]).arg(frames[j]));
        i = j + 1;
    }
    return spans.join(", ");
}

QJsonArray framesJson(const QVector<int> &frames) {
    QJsonArray list;
    for (int frame : frames)
        list << frame;
    return list;
}

class Grounding {
public:
    Grounding(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) : m_run(run), m_op(op), m_outcome(outcome), m_error(error) {}

    bool apply(const QVector<int> &ids) {
        m_ids = ids;
        findCompany();
        if (!findLegs() || !findBody() || !takeAway())
            return false;
        if (m_op.value("undo").toBool())
            return putBack();
        if (!m_op.contains("on")) {
            *m_error = "on: say which object, or several, the ground is";
            return false;
        }
        for (const QJsonValue &one : m_op.value("on").toArray())
            if (!one.isObject())
                if (const int id = m_run.resolve(one, "on", m_error); id >= 0)
                    m_named << id;
        if (!m_run.resolveAll(m_op.value("on").toArray(), "on", &m_on, m_error) || !check() || !measure())
            return false;
        for (Walker &walker : m_walkers) {
            see(&walker);
            walker.rolls = walkerRolls(walker);
        }
        findStoreys();
        if (m_op.value("stride").toDouble() > 0) {
            stepOut();
            findStoreys();
        }
        leave();
        write();
        tell();
        return true;
    }

private:
    bool fail(const QString &why) {
        *m_error = why;
        return false;
    }
    const QVector<SceneObject> &stored() const { return m_run.stored(); }

    // What was put on the ground together is so again, or taken off it: the bodies that
    // went with the feet asked for, and the other feet that went with those.
    void findCompany() {
        const Backend &backend = m_run.backend;
        QVector<int> left = m_ids;
        QSet<int> met(m_ids.cbegin(), m_ids.cend());
        while (!left.isEmpty()) {
            const int id = left.takeFirst();
            const SceneObject &object = m_run.object(id);
            int with = 0;
            for (const QString &key : object.ground.with) {
                const int other = backend.withKey(key);
                if (other <= 0) {
                    m_gone << key;
                    continue;
                }
                // It was put on the ground with something else since, or is off it.
                if (!m_run.object(other).ground.with.contains(object.key)) {
                    if (!m_apart.contains(other))
                        m_apart << other;
                    continue;
                }
                ++with;
                if (!met.contains(other))
                    left << other, met << other;
            }
            if (object.ground.body && (with > 0 || !m_ids.contains(id))) {
                m_had << id;
                m_ids.removeOne(id);
            } else if (!m_ids.contains(id)) {
                m_ids << id;
                m_joined << id;
            }
        }
    }

    // The limbs that reach for what is grounded.
    bool findLegs() {
        const QVector<RigNode> nodes = rigNodes(stored());
        for (int row = 0; row < stored().size(); ++row) {
            const RigNode &node = nodes[row];
            const int target = node.target < 0 ? -1 : int(m_ids.indexOf(stored()[node.target].id));
            if (target < 0 || node.limb.isEmpty())
                continue;
            Leg leg;
            leg.end = row;
            leg.start = node.limb.first();
            leg.bones = node.limb;
            leg.walker = size_t(target);
            const SceneObject &aim = stored()[node.target];
            leg.place = objectTransform(aim).inverted().map(stored()[row].position);
            for (qsizetype i = 0; i < node.limb.size(); ++i)
                leg.length += double((stored()[i + 1 < node.limb.size() ? node.limb[i + 1] : row].position - stored()[node.limb[i]].position).length());
            m_legs.push_back(leg);
        }
        return true;
    }

    // What is carried by the legs: what was asked for, or was the last time, or the
    // uppermost bone over them that has keys of its own.
    bool findBody() {
        const bool undo = m_op.value("undo").toBool(), named = m_op.contains("body");
        if (named) {
            if (!m_op.value("body").isNull() && !m_run.resolveAll(m_op.value("body").toArray(), "body", &m_body, m_error))
                return false;
            for (int id : std::as_const(m_body))
                if (m_ids.contains(id))
                    return fail(QString("body: %1 is among those that stand on the ground themselves").arg(nameOf(m_run.object(id))));
        }
        for (int id : std::as_const(m_had))
            if (!m_body.contains(id))
                (named && !undo ? m_left : m_body) << id;
        const QVector<int> parents = parentRows(stored());
        const auto over = [&](const Leg &leg, const auto &work) {
            for (int up = leg.start, steps = 0; up >= 0 && steps < stored().size(); up = parents[up], ++steps)
                work(up);
        };
        const auto carries = [&](int body, int foot) {
            if (QVector<int> &feet = m_feet[body]; !feet.contains(foot))
                feet << foot;
        };
        if (!named && !undo) {
            QSet<int> carried;
            for (int id : std::as_const(m_body))
                for (const QString &key : m_run.object(id).ground.with)
                    if (const int foot = m_run.backend.withKey(key); m_ids.contains(foot))
                        carries(id, foot), carried << foot;
            for (const Leg &leg : m_legs) {
                const int foot = m_ids[int(leg.walker)];
                int found = -1;
                over(leg, [&](int up) {
                    if (trackFor(stored()[up].tracks, Channel::Position))
                        found = stored()[up].id;
                });
                if (found < 0 || carried.contains(foot) || m_ids.contains(found))
                    continue;
                if (!m_body.contains(found))
                    m_body << found;
                carries(found, foot);
            }
        } else {
            for (const Leg &leg : m_legs)
                over(leg, [&](int up) {
                    if (const int id = stored()[up].id; m_body.contains(id))
                        carries(id, m_ids[int(leg.walker)]);
                });
        }
        // One that is over none of the legs goes with all there are.
        for (int id : std::as_const(m_body))
            if (m_feet.value(id).isEmpty())
                m_feet[id] = m_ids;
        return true;
    }

    bool takeAway() {
        const QString from = m_op.value("from").toString();
        if (!from.isEmpty() && from != "before" && from != "now")
            return fail("from: \"before\" or \"now\"");
        m_scene = stored();
        for (int id : m_ids + m_body + m_left) {
            SceneObject &object = m_scene[m_run.rowOf(id)];
            if (m_apart.contains(id) && !object.ground.isSet())
                m_twice << id;
            m_again = m_again || (object.ground.isSet() && from != "now");
            if (from == "before") {
                for (Channel channel : groundedChannels)
                    if (object.ground.isSet() && trackFor(object.ground.made, channel))
                        putTrack(&object.tracks, channel, trackFor(object.ground.flat, channel));
                continue;
            }
            const std::optional<QVector<Track>> tracks = withoutGround(object, from == "now", m_error);
            if (!tracks)
                return false;
            object.tracks = *tracks;
        }
        return true;
    }

    // What was the body the last time and isn't now is as it was before.
    void leave() {
        for (int id : std::as_const(m_left))
            m_run.backend.editRigs({id}, [&](SceneObject &object) {
                object.tracks = m_scene[m_run.rowOf(id)].tracks;
                object.ground = {};
                return true;
            });
        m_outcome->ids << m_left;
    }

    // What there is to say of those that were put on the ground with it.
    QJsonArray companyTold() const {
        const auto names = [&](const QVector<int> &ids) {
            QStringList list;
            for (int id : ids)
                list << nameOf(m_run.object(id));
            const qsizetype more = list.size() - 20;
            return list.mid(0, 20).join(", ") + (more > 0 ? QString(" and %1 more").arg(more) : QString());
        };
        QJsonArray said;
        if (!m_joined.isEmpty())
            said << QString("%1 %2 put on the ground with that, so this is done to %3 as well").arg(names(m_joined), m_joined.size() == 1 ? "was" : "were", m_joined.size() == 1 ? "it" : "them");
        if (!m_left.isEmpty())
            said << QString("%1 %2 now, so %3 as before %4 put on the ground")
                        .arg(names(m_left), m_left.size() == 1 ? "is no body" : "are no bodies", m_left.size() == 1 ? "it is" : "they are", m_left.size() == 1 ? "it was" : "they were");
        if (!m_gone.isEmpty())
            said << QString("%1 that %2 put on the ground with that %3 in the scene no more").arg(m_gone.size() == 1 ? QString("One") : QString::number(m_gone.size()), m_gone.size() == 1 ? "was" : "were", m_gone.size() == 1 ? "is" : "are");
        if (QVector<int> apart = m_apart; !apart.isEmpty()) {
            apart.removeIf([&](int id) { return m_ids.contains(id) || m_body.contains(id); });
            if (!apart.isEmpty())
                said << QString("%1 %2 put on the ground with that too, but %3 changed otherwise since: left as %4").arg(names(apart), apart.size() == 1 ? "was" : "were", apart.size() == 1 ? "was" : "were", apart.size() == 1 ? "it is" : "they are");
        }
        return said;
    }

    bool putBack() {
        QStringList none;
        for (int id : m_ids + m_body)
            if (!m_run.object(id).ground.isSet())
                none << nameOf(m_run.object(id));
        if (none.size() == m_ids.size() + m_body.size())
            return fail(QString("undo: %1 %2 not been put on the ground").arg(none.join(", "), none.size() == 1 ? "has" : "have"));
        for (int id : m_ids + m_body)
            m_run.backend.editRigs({id}, [&](SceneObject &object) {
                object.tracks = m_scene[m_run.rowOf(id)].tracks;
                object.ground = {};
                return true;
            });
        m_outcome->ids = m_ids + m_body;
        if (const QJsonArray said = companyTold(); !said.isEmpty())
            m_outcome->extra.insert("said", said);
        return true;
    }

    bool check() {
        const QVector<bool> moves = animatedRows(m_scene);
        for (int id : m_ids + m_body) {
            const SceneObject &object = m_scene[m_run.rowOf(id)];
            const QString name = nameOf(object);
            if (object.rig.reach.isSet()) {
                const int target = m_run.backend.withKey(object.rig.reach.target);
                return fail(QString("%1 goes where %2 is: put that on the ground instead").arg(name, target > 0 ? nameOf(m_run.object(target)) : QString("what it reaches for")));
            }
            if (object.rig.follow.isSet())
                return fail(QString("%1 follows a path, which has no keys to raise. Raise the path instead, its points on the ground: "
                                    "describe scene.omablend --at X,Z says how high that is at each")
                                .arg(name));
            if (object.rig.drive({Channel::Position, 0}) || object.rig.drive({Channel::Position, 1}) || object.rig.drive({Channel::Position, 2}))
                return fail(QString("%1's place is worked out by a formula, which keys can't change: take that away with drive first").arg(name));
            if (m_op.value("tilt").toBool() && !m_body.contains(id) && (object.rig.drivesChannel(Channel::Rotation) || object.rig.aim.isSet()))
                return fail(QString("%1 is turned by %2, so it can't be tilted: leave out tilt").arg(name, object.rig.aim.isSet() ? "what it aims at" : "a formula"));
            if (!m_body.contains(id) && !moves[m_run.rowOf(id)])
                return fail(QString("%1 doesn't move, so there is no motion to put on the ground. To stand it there: {\"op\": \"set\", \"object\": %1, \"onSurface\": %2}")
                                .arg(name, m_on.isEmpty() ? QString("...") : nameOf(m_run.object(m_on.first()))));
        }
        const QSet<int> own = [&] {
            QSet<int> all = m_run.backend.descendantsOf(QSet<int>(m_ids.cbegin(), m_ids.cend()));
            for (int id : m_ids + m_body)
                all.insert(id);
            return all;
        }();
        QVector<int> meshes;
        for (int id : std::as_const(m_on)) {
            if (own.contains(id))
                return fail(QString("on: %1 is one of those that are to stand on it, or hangs from one").arg(nameOf(m_run.object(id))));
            if (m_run.object(id).hasMesh())
                meshes << id;
        }
        if (meshes.isEmpty())
            return fail(m_on.isEmpty() ? QString("on: there is nothing in that collection") : QString("on: %1 is %2, which has no surface").arg(nameOf(m_run.object(m_on.first())), kindOf(m_run.object(m_on.first()))));
        m_on = meshes;
        return true;
    }

    // Where all is at every frame, on level ground.
    bool measure() {
        const Timing timing = m_run.backend.timing();
        m_first = timing.first;
        int last = timing.last;
        for (int id : m_ids + m_body)
            for (int frame : keyFrames(m_scene[m_run.rowOf(id)].tracks)) {
                m_first = std::min(m_first, frame);
                last = std::max(last, frame);
            }
        const int frames = last - m_first + 1;
        if (frames > maxKeysPerTrack)
            return fail(QString("the motion takes %1 frames, and at most %2 can be put on the ground").arg(frames).arg(maxKeysPerTrack));
        const QVector<bool> moves = animatedRows(m_scene);
        QVector<int> rows;
        QSet<int> named;
        for (int id : std::as_const(m_on)) {
            const int row = m_run.rowOf(id);
            rows << row;
            if (m_named.contains(id))
                named << row;
        }
        m_ground.emplace(m_scene, rows, named, m_first);
        m_groundMoves = m_ground->moves();
        const double level = m_op.value("level").toDouble();
        m_level = level;
        const QVector<int> parents = parentRows(m_scene);
        m_carried.resize(size_t(m_scene.size()));
        for (int row = 0; row < m_scene.size(); ++row)
            m_carried[size_t(row)] = parents[row] >= 0 && moves[parents[row]];
        for (size_t i = 0; i < size_t(m_ids.size()); ++i) {
            Walker walker;
            walker.id = m_ids[int(i)];
            walker.row = m_run.rowOf(walker.id);
            findPoints(&walker, i);
            m_walkers.push_back(walker);
        }
        for (int frame = m_first; frame <= last; ++frame) {
            const QVector<Pose> poses = shownPoses(m_scene, frame);
            m_poses.push_back({});
            for (int id : m_ids + m_body)
                m_poses.back().insert(m_run.rowOf(id), poses[m_run.rowOf(id)]);
            for (const Leg &leg : m_legs)
                m_poses.back().insert(leg.start, poses[leg.start]);
            for (Walker &walker : m_walkers) {
                walker.poses.push_back(poses[walker.row]);
                walker.now.push_back(poses[walker.row]);
                walker.flat.emplace_back();
                walker.places.emplace_back();
                walker.low.push_back(0);
                putAt(&walker, walker.now.size() - 1, poses[walker.row]);
            }
            // It is asked about where they are, and a little ahead and aside of that where
            // one waits before a stair or is moved off its edge.
            std::vector<Ground::Area> areas;
            const size_t f = m_poses.size() - 1;
            for (const Walker &walker : m_walkers) {
                constexpr float inf = std::numeric_limits<float>::infinity();
                Ground::Area area{inf, -inf, inf, -inf};
                for (const V &p : walker.points) {
                    const V at = walker.flat[f].map(p);
                    area = {std::min(area.x0, at.x()), std::max(area.x1, at.x()), std::min(area.z0, at.z()), std::max(area.z1, at.z())};
                }
                const float room = walker.size;
                areas.push_back({area.x0 - room, area.x1 + room, area.z0 - room, area.z1 + room});
            }
            m_ground->addFrame(poses, areas);
        }
        if (!m_ground->isThere())
            return fail(QString("on: all of that is hidden, and what isn't drawn is no ground. To use %1 all the same, name it by itself").arg(nameOf(m_run.object(m_on.first()))));
        for (int id : std::as_const(m_named))
            if (const int row = m_run.rowOf(id); m_on.contains(id) && !shownScene(m_scene, m_first)[row].visible)
                m_unseen << id;
        return true;
    }

    std::shared_ptr<const Ground> groundAt(size_t f) const { return m_ground->at(f); }

    // The underside of a foot is that of the mesh its bone holds, and of a thing what
    // is drawn of it and of what hangs from it.
    void findPoints(Walker *walker, size_t index) {
        QVector<V> points;
        const auto addAll = [&](int id) {
            points << pointsOver(m_run.object(id));
            QVector<int> rows;
            for (int under : m_run.backend.descendantsOf({id}))
                rows << m_run.rowOf(under);
            std::sort(rows.begin(), rows.end());
            for (int row : std::as_const(rows))
                if (const SceneObject &object = stored()[row]; !m_ids.contains(object.id) && object.visible && !object.tool && !object.hasSkin())
                    points << pointsOver(object);
        };
        double length = 0;
        for (const Leg &leg : m_legs)
            if (leg.walker == index) {
                const SceneObject &end = stored()[leg.end];
                for (const SceneObject &object : stored())
                    if (object.hasSkin()) {
                        std::vector<Leg::Point> held;
                        addHeld(stored(), object, end.key, &held);
                        for (const Leg::Point &point : held)
                            points << point.at;
                    }
                addAll(end.id);
                length = std::max(length, leg.length);
            }
        addAll(walker->id);
        const QMatrix4x4 inside = objectTransform(stored()[walker->row]).inverted();
        V low(1, 1, 1), high = -low;
        low *= std::numeric_limits<float>::infinity(), high *= std::numeric_limits<float>::infinity();
        for (V &p : points) {
            for (int i = 0; i < 3; ++i)
                low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
            p = inside.map(p);
        }
        walker->points = fewer(points, 1500);
        walker->size = points.isEmpty() ? 0 : std::max({high.x() - low.x(), high.y() - low.y(), high.z() - low.z()});
        // What has no shape stands with its own place.
        if (points.isEmpty())
            walker->points << V();
        if (walker->size <= 0)
            walker->size = length > 0 ? float(length) / 3 : 0.3f;
    }

    // Under a bridge and on a winding stair there are several floors over each other. Those
    // that walk together begin on the one from which they go on with the fewest leaps, the
    // highest where it is all the same, and stay on what a leg can reach from the one before.
    void findStoreys() {
        std::vector<std::vector<size_t>> groups;
        QSet<int> taken;
        for (int pass = 0; pass < 2; ++pass)
            for (const Leg &leg : m_legs) {
                const int foot = m_walkers[leg.walker].id;
                if (taken.contains(foot))
                    continue;
                std::vector<size_t> group{leg.walker};
                for (int body : std::as_const(m_body))
                    if (const QVector<int> feet = m_feet.value(body); pass == 0 && feet.contains(foot)) {
                        group.clear();
                        for (size_t i = 0; i < m_walkers.size(); ++i)
                            if (feet.contains(m_walkers[i].id))
                                group.push_back(i);
                        break;
                    }
                if (pass == 0 && group.size() < 2)
                    continue;
                for (size_t i : group)
                    taken << m_walkers[i].id;
                groups.push_back(group);
            }
        for (const std::vector<size_t> &group : groups) {
            double reach = 0;
            for (const Leg &leg : m_legs)
                if (std::find(group.cbegin(), group.cend(), leg.walker) != group.cend())
                    reach = std::max(reach, leg.length);
            struct Place {
                size_t foot;
                int from;
                std::vector<double> floors;
            };
            std::vector<Place> places;
            for (size_t foot : group) {
                Walker &walker = m_walkers[foot];
                walker.ceiling.clear();
                for (const Walker::Stand &stand : walker.stands) {
                    const size_t f = size_t(stand.from);
                    const QVector<V> sole = soleOf(placedBy(walker.points, walker.flat[f]), walker.low[f], walker.size);
                    V middle = walker.stepped.empty() ? V() : walker.stepped[f];
                    for (const V &p : sole)
                        middle += p / float(sole.size());
                    places.push_back({foot, stand.from, groundAt(f)->floors(double(middle.x()), double(middle.z()), 1.5 * reach)});
                }
            }
            std::stable_sort(places.begin(), places.end(), [](const Place &a, const Place &b) { return a.from < b.from; });
            const auto begin = std::find_if(places.cbegin(), places.cend(), [](const Place &place) { return !place.floors.empty(); });
            if (begin == places.cend())
                continue;
            std::vector<double> best;
            int fewest = std::numeric_limits<int>::max();
            for (double start : begin->floors) {
                double at = start;
                int leaps = 0;
                std::vector<double> heights;
                for (const Place &place : places) {
                    if (!place.floors.empty()) {
                        const auto next = std::find_if(place.floors.cbegin(), place.floors.cend(), [&](double floor) { return floor <= at + reach; });
                        const double to = next == place.floors.cend() ? place.floors.back() : *next;
                        leaps += std::abs(to - at) > reach;
                        at = to;
                    }
                    heights.push_back(at);
                }
                if (leaps < fewest)
                    best = heights, fewest = leaps;
            }
            for (size_t foot : group) {
                std::vector<double> &ceiling = m_walkers[foot].ceiling;
                ceiling.assign(m_poses.size(), 0);
                size_t f = 0;
                double at = best.front();
                const auto until = [&](size_t to, double height) {
                    for (; f < to; ++f)
                        ceiling[f] = height + 1.25 * reach;
                };
                bool first = true;
                for (size_t i = 0; i < places.size(); ++i)
                    if (places[i].foot == foot) {
                        // In the air it is under what is over both.
                        const auto stand = std::find_if(m_walkers[foot].stands.cbegin(), m_walkers[foot].stands.cend(), [&](const Walker::Stand &one) { return one.from == places[i].from; });
                        until(size_t(stand->from), first ? best[i] : std::max(at, best[i]));
                        until(size_t(stand->to) + 1, best[i]);
                        at = best[i], first = false;
                    }
                until(ceiling.size(), at);
            }
            // Where nothing is overhead all of the ground counts, as it does for a ball.
            if (std::none_of(group.cbegin(), group.cend(), [&](size_t foot) { return isUnder(m_walkers[foot]); }))
                for (size_t foot : group)
                    m_walkers[foot].ceiling.clear();
        }
    }

    // Whether a foot ever goes under something that is over its ceiling.
    bool isUnder(const Walker &walker) const {
        for (size_t f = 0; f < m_poses.size(); ++f) {
            QVector<V> points = placedBy(walker.points, walker.flat[f]);
            for (V &p : points)
                p += walker.stepped.empty() ? V() : walker.stepped[f];
            V low = points.first(), high = low;
            for (const V &p : std::as_const(points))
                for (int i : {0, 2})
                    low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
            const std::shared_ptr<const Ground> ground = groundAt(f);
            const double ceiling = walker.ceiling[f];
            if (ground->topOver(low.x(), high.x(), low.z(), high.z()) <= ceiling)
                continue;
            for (const V &p : fewer(points, 60))
                if (ground->at(p.x(), p.z()).height > ceiling && ground->at(p.x(), p.z(), ceiling).height <= ceiling)
                    return true;
        }
        return false;
    }

    // Those that walk together, step by step in the order they are taken.
    std::vector<Walk> walks() const {
        const int frames = int(m_poses.size());
        std::vector<Walk> all;
        std::vector<bool> taken(m_walkers.size(), false);
        const auto add = [&](int body, const std::vector<size_t> &feet) {
            Walk walk;
            walk.body = body, walk.feet = feet;
            for (size_t foot : feet)
                taken[foot] = true, walk.size = std::max(walk.size, double(m_walkers[foot].size));
            if (feet.empty() || !takeSteps(&walk, frames))
                return;
            all.push_back(walk);
        };
        for (int id : m_body) {
            std::vector<size_t> feet;
            for (size_t i = 0; i < m_walkers.size(); ++i)
                if (!taken[i] && m_feet.value(id).contains(m_walkers[i].id))
                    feet.push_back(i);
            add(m_run.rowOf(id), feet);
        }
        // Legs under one thing that has no keys, or was left out, walk together too.
        const QVector<int> parents = parentRows(stored());
        QHash<int, std::vector<size_t>> under;
        QVector<int> tops;
        for (const Leg &leg : m_legs) {
            int top = leg.start;
            for (int steps = 0; parents[top] >= 0 && steps < stored().size(); ++steps)
                top = parents[top];
            if (std::vector<size_t> &feet = under[top]; !taken[leg.walker] && std::find(feet.begin(), feet.end(), leg.walker) == feet.end())
                feet.push_back(leg.walker);
            if (!tops.contains(top))
                tops << top;
        }
        for (int top : std::as_const(tops))
            add(-1, under[top]);
        for (size_t i = 0; i < m_walkers.size(); ++i)
            if (!taken[i])
                add(m_walkers[i].row, {i});
        return all;
    }

    bool takeSteps(Walk *walk, int frames) const {
        QVector<int> cycles;
        for (size_t foot : walk->feet) {
            const Walker &walker = m_walkers[foot];
            const size_t first = walk->steps.size();
            for (size_t i = 0; i < walker.stands.size(); ++i) {
                const Walker::Stand &stand = walker.stands[i];
                if (walk->steps.size() > first && (walker.places[size_t(stand.from)] - walker.places[size_t(walk->steps.back().from)]).length() < 0.05f * walker.size) {
                    walk->steps.back().stands.push_back(int(i));
                    walk->steps.back().to = stand.to;
                    continue;
                }
                Walk::Step step;
                step.foot = foot, step.stands = {int(i)}, step.from = stand.from, step.to = stand.to, step.begins = stand.from == 0;
                if (walk->steps.size() > first)
                    cycles << stand.from - walk->steps.back().from;
                walk->steps.push_back(step);
            }
        }
        if (walk->steps.size() < 2)
            return false;
        std::sort(cycles.begin(), cycles.end());
        std::vector<V> places(static_cast<size_t>(frames));
        for (size_t f = 0; f < places.size(); ++f) {
            if (walk->body >= 0)
                places[f] = m_poses[f][walk->body].position;
            else
                for (size_t foot : walk->feet)
                    places[f] += m_walkers[foot].poses[f].position / float(walk->feet.size());
        }
        walk->way = StepWay(places, cycles.isEmpty() ? 0 : cycles[cycles.size() / 2]);
        if (walk->way.length() < 0.5 * walk->size)
            return false;
        std::stable_sort(walk->steps.begin(), walk->steps.end(), [](const Walk::Step &a, const Walk::Step &b) { return a.from < b.from; });
        // As it was at first, but for the place: then it is to be so afterwards too.
        const auto went = [&](int row) { return m_poses.back()[row].position - m_poses.front()[row].position; };
        const auto turned = [&](int row) {
            const QQuaternion a = QQuaternion::fromEulerAngles(m_poses.front()[row].rotation), b = QQuaternion::fromEulerAngles(m_poses.back()[row].rotation);
            return std::abs(QQuaternion::dotProduct(a, b)) < 0.9999f;
        };
        const V far = went(walk->body >= 0 ? walk->body : m_walkers[walk->feet.front()].row);
        walk->loops = walk->body < 0 || !turned(walk->body);
        for (size_t foot : walk->feet)
            walk->loops = walk->loops && !turned(m_walkers[foot].row) && (went(m_walkers[foot].row) - far).length() < 0.02 * walk->size;
        for (size_t i = 0; i < walk->steps.size(); ++i) {
            Walk::Step &step = walk->steps[i];
            const Walker &walker = m_walkers[step.foot];
            for (size_t j = i; j-- > 0 && step.before < 0;)
                if (walk->steps[j].foot == step.foot)
                    step.before = int(j);
            const size_t f = size_t((step.from + step.to) / 2);
            step.along = walk->way.nearest(walker.places[f], f, 2 * walk->size + 0.1 * walk->way.length());
            const double from = step.before >= 0 ? walk->steps[size_t(step.before)].along : walk->way.nearest(walker.places[0], 0, 2 * walk->size + 0.1 * walk->way.length());
            step.length = std::abs(step.along - from) / double(walk->feet.size());
            step.together = walk->loops && step.to == frames - 1 && i > 0 && walk->steps[i - 1].to == frames - 1;
            step.sole = soleAbove(walker, step);
        }
        walk->known.resize(walk->steps.size());
        return true;
    }

    // Where all of a sole is while it stands, as it rolls on its toes too: its outline, with
    // toes that are widest a little over the ground, and some of what is in that.
    QVector<V> soleAbove(const Walker &walker, const Walk::Step &step) const {
        QVector<V> all;
        const int some = std::max(1, (step.to - step.from) / 6);
        for (int f = step.from; f <= step.to; f += some)
            all << soleOf(placedBy(walker.points, walker.flat[size_t(f)]), walker.low[size_t(f)], walker.size, 0.15f);
        QVector<V> sole = fewer(all, 24);
        for (int i = 0; i < 16; ++i) {
            const double angle = i * M_PI / 8;
            const V way{float(std::cos(angle)), 0, float(std::sin(angle))};
            sole << *std::max_element(all.cbegin(), all.cend(), [&](const V &a, const V &b) { return V::dotProduct(a, way) < V::dotProduct(b, way); });
        }
        return sole;
    }

    // How much of a foot, of its length, may hang over the edge of a tread: the heel up a
    // stair and the toes down it, as of anyone who climbs on the balls of their feet.
    static constexpr double overhang = 0.4;
    struct Hangs {
        bool over = false;  // Some of it is over the edge.
        bool tight = false; // A riser is so near that the calf would touch it.
    };
    // So far in from the edge of a foot, towards its middle.
    static V inwards(const V &p, const V &middle, double by) {
        V way = middle - p;
        way.setY(0);
        return p + way * float(std::min(1.0, by / std::max(1e-9, double(way.length()))));
    }

    // Whether all of a sole is on one level: from the middle of it each place is as high
    // as the slopes there say, with no riser between. With hangs, a little of it may be over
    // lower ground, and whether any is is told there.
    bool isLevel(const QVector<V> &sole, const StepMove &move, double size, size_t frame, double below, Hangs *hangs = nullptr) const {
        const std::shared_ptr<const Ground> ground = groundAt(frame);
        V middle;
        for (const V &p : sole)
            middle += p / float(sole.size());
        const auto at = [&](const V &p) {
            const V moved = move.by(p);
            return ground->at(double(p.x() + moved.x()), double(p.z() + moved.z()), below);
        };
        const auto slope = [&](const Ground::Spot &spot, const V &along) {
            const V by = move.turn.rotatedVector(along);
            return -(double(spot.normal.x()) * double(by.x()) + double(spot.normal.z()) * double(by.z())) / std::max(0.05, double(spot.normal.y()));
        };
        const Ground::Spot here = at(middle);
        if (!here.found())
            return false;
        const auto higher = [&](const V &p) {
            const Ground::Spot spot = at(p);
            return spot.found() ? spot.height - here.height - (slope(here, p - middle) + slope(spot, p - middle)) / 2 : -std::numeric_limits<double>::infinity();
        };
        if (hangs)
            hangs->tight = std::any_of(sole.cbegin(), sole.cend(), [&](const V &p) { return higher(inwards(p, middle, -0.12 * size)) > 0.06 * size; });
        return std::all_of(sole.cbegin(), sole.cend(), [&](const V &p) {
            const double by = higher(p);
            if (std::abs(by) < 0.06 * size)
                return true;
            if (!hangs || by > 0 || !std::isfinite(by))
                return false;
            hangs->over = true;
            return std::abs(higher(inwards(p, middle, overhang * size))) < 0.06 * size;
        });
    }

    double cellOf(const Walk &walk) const { return 0.02 * walk.size; }

    // 1 where a foot can't stand, and a little where it only just can.
    double wrongAt(Walk *walk, size_t i, double by) const {
        const auto wrong = [&](int cell) {
            const auto known = walk->known[i].constFind(cell);
            if (known != walk->known[i].cend())
                return *known;
            const Walk::Step &step = walk->steps[i];
            const StepMove moved = walk->way.between(step.along, step.along + cell * cellOf(*walk));
            Hangs hangs;
            const bool stands = isLevel(step.sole, moved, double(m_walkers[step.foot].size), size_t(step.from), m_walkers[step.foot].below(size_t(step.from)), &hangs);
            const double is = !stands ? 1 : (hangs.over ? 0.03 : 0) + (hangs.tight ? 0.05 : 0) + (step.over.isEmpty() ? 0 : std::min(0.3, legWrong(step, moved) / walk->size));
            walk->known[i].insert(cell, is);
            return is;
        };
        const int cell = int(std::lround(by / cellOf(*walk)));
        return wrong(cell) >= 1 ? 1 : wrong(cell) + 0.01 * ((wrong(cell - 1) >= 1) + (wrong(cell + 1) >= 1));
    }

    std::vector<double> fit(Walk *walk, double most) const {
        std::vector<StepAsk> asked;
        for (const Walk::Step &step : walk->steps)
            asked.push_back({step.length, step.begins, step.together});
        return fitSteps(asked, most, cellOf(*walk), [&](size_t i, double by) { return wrongAt(walk, i, by); });
    }

    int badOf(Walk *walk, const std::vector<double> &by) const {
        int bad = 0;
        for (size_t i = 0; i < by.size(); ++i)
            bad += wrongAt(walk, i, by[i]) >= 1;
        return bad;
    }

    // Steps a little shorter or longer, so that each foot is on one tread.
    void stepOut() {
        if (m_groundMoves)
            return;
        findLegPoints();
        m_walks = walks();
        seeLegs();
        const size_t frames = m_poses.size();
        for (Walk &walk : m_walks) {
            walk.by = fit(&walk, m_op.value("stride").toDouble() / 100);
            const double last = walk.by.back();
            std::vector<double> mean(frames, 0);
            for (size_t foot : walk.feet) {
                Walker &walker = m_walkers[foot];
                // By how much at each frame: evenly from the one stand to the next.
                std::vector<double> by(frames, 0);
                int then = -1;
                double had = 0;
                const auto until = [&](int to, double next) {
                    for (int f = then + 1; f < to; ++f)
                        by[size_t(f)] = then < 0 && to > 0 ? next * f / to : had + (next - had) * (f - then) / (to - then);
                };
                for (size_t i = 0; i < walk.steps.size(); ++i)
                    if (const Walk::Step &step = walk.steps[i]; step.foot == foot) {
                        until(step.from, walk.by[i]);
                        std::fill(by.begin() + step.from, by.begin() + step.to + 1, walk.by[i]);
                        then = step.to, had = walk.by[i];
                    }
                if (then < int(frames) - 1) {
                    until(int(frames) - 1, last);
                    by.back() = last;
                }
                walker.stepped.assign(frames, V());
                std::vector<QQuaternion> turns(frames);
                const auto put = [&](size_t f, const StepMove &move) {
                    walker.stepped[f] = move.by(walker.places[f]);
                    turns[f] = move.turn;
                };
                const double reach = 2 * walk.size + 0.1 * walk.way.length();
                for (size_t f = 0; f < frames; ++f) {
                    mean[f] += by[f] / double(walk.feet.size());
                    const double along = walk.way.nearest(walker.places[f], f, reach);
                    put(f, walk.way.between(along, along + by[f]));
                }
                // To a hair the same for as long as it stands.
                for (size_t i = 0; i < walk.steps.size(); ++i)
                    if (const Walk::Step &step = walk.steps[i]; step.foot == foot)
                        for (int f = step.from; f <= step.to; ++f)
                            put(size_t(f), walk.way.between(step.along, step.along + walk.by[i]));
                // Round a bend it points along the way where it is now.
                for (size_t f = 0; f < frames; ++f)
                    if (!turns[f].isIdentity()) {
                        V &rotation = walker.poses[f].rotation;
                        rotation = nearestSameTurn((turns[f] * QQuaternion::fromEulerAngles(rotation)).normalized().toEulerAngles(), f > 0 ? walker.poses[f - 1].rotation : rotation);
                        putAt(&walker, f, walker.poses[f]);
                    }
                walker.steppedFirst = walker.stepped.front(), walker.steppedLast = walker.stepped.back();
            }
            // What they carry goes by as much as they do between them, evened like its height.
            const int wide = std::max(2, m_run.backend.timing().fps / 6);
            std::vector<StepMove> &body = m_stepped[walk.body >= 0 ? m_scene[walk.body].id : -1];
            for (int f = 0; f < int(frames); ++f) {
                const int reach = std::min({wide, f, int(frames) - 1 - f});
                double sum = 0;
                for (int g = f - reach; g <= f + reach; ++g)
                    sum += mean[size_t(g)];
                const double along = walk.way.at(size_t(f));
                body.push_back(walk.way.between(along, along + sum / (2 * reach + 1)));
            }
            // Others over the same feet go with it.
            for (int id : std::as_const(m_body))
                if (!m_stepped.contains(id) && std::any_of(walk.feet.cbegin(), walk.feet.cend(), [&](size_t foot) { return m_feet.value(id).contains(m_walkers[foot].id); })) {
                    const std::vector<StepMove> same = body;
                    m_stepped.insert(id, same);
                    break;
                }
        }
    }

    // How deep the level a foot is on is along the way, and how long the foot is.
    std::pair<double, double> roomFor(const Walk &walk, size_t i, double by) const {
        const Walk::Step &step = walk.steps[i];
        const StepMove onward = walk.way.between(step.along - 0.01 * walk.size, step.along + 0.01 * walk.size);
        const V ahead = (onward.to - onward.from).normalized();
        double low = std::numeric_limits<double>::infinity(), high = -low;
        V middle;
        for (const V &p : step.sole) {
            const double at = double(V::dotProduct(p, ahead));
            low = std::min(low, at), high = std::max(high, at);
            middle += p / float(step.sole.size());
        }
        double deep = 0;
        for (int way : {-1, 1})
            for (int k = 1; k <= 200; ++k) {
                // From the middle outward, until there is a riser.
                const QVector<V> pair{middle, middle, middle + ahead * float(way * k * 0.02 * walk.size)};
                if (!isLevel(pair, walk.way.between(step.along, step.along + by), walk.size, size_t(step.from), m_walkers[step.foot].below(size_t(step.from))))
                    break;
                deep += 0.02 * walk.size;
            }
        return {deep, high - low};
    }

    QString nameOfWalk(const Walk &walk) const {
        QStringList names;
        for (size_t foot : walk.feet)
            names << nameOf(stored()[m_walkers[foot].row]);
        return names.join(" and ");
    }

    // What became of the steps, or what would make them fit.
    void tellSteps(QJsonArray *said, QJsonArray *trouble) {
        const double most = m_op.value("stride").toDouble();
        const auto round = [](double value, double parts) { return std::round(value * parts) / parts; };
        if (most <= 0) {
            if (m_groundMoves || std::all_of(m_walkers.cbegin(), m_walkers.cend(), [](const Walker &walker) { return walker.onEdge.isEmpty(); }))
                return;
            for (Walk &walk : walks()) {
                if (std::all_of(walk.feet.cbegin(), walk.feet.cend(), [&](size_t foot) { return m_walkers[foot].onEdge.isEmpty(); }))
                    continue;
                const int bad = badOf(&walk, std::vector<double>(walk.steps.size(), 0));
                int least = bad, enough = 0;
                for (int percent = 5; percent <= 50 && least > 0; percent += 5)
                    if (const int left = badOf(&walk, fit(&walk, percent / 100.0)); left < least)
                        least = left, enough = percent;
                if (enough > 0)
                    *said << QString("Shorter or longer steps would put %1 on the treads: give \"stride\": %2, by which each changes at most so many percent%3")
                                 .arg(nameOfWalk(walk)).arg(enough).arg(least > 0 ? QString(", and %1 of %2 still can't be").arg(least).arg(walk.steps.size()) : QString());
            }
            return;
        }
        if (m_groundMoves) {
            *trouble << "stride: the ground moves, and steps are fitted only to what stands still: they are as long as they were";
            return;
        }
        if (m_walks.empty())
            *trouble << "stride: nothing here takes steps, so there are none to fit";
        QJsonArray told;
        for (Walk &walk : m_walks) {
            const QString name = walk.body >= 0 ? nameOf(stored()[walk.body]) : nameOfWalk(walk);
            double shortest = std::numeric_limits<double>::infinity(), longest = 0, less = 0, more = 0;
            QVector<int> shallow, bound, begins;
            std::pair<double, double> room;
            for (size_t i = 0; i < walk.steps.size(); ++i) {
                const Walk::Step &step = walk.steps[i];
                if (step.before >= 0) {
                    const Walk::Step &before = walk.steps[size_t(step.before)];
                    const double was = std::abs(step.along - before.along), now = std::abs(step.along + walk.by[i] - before.along - walk.by[size_t(step.before)]);
                    shortest = std::min(shortest, now), longest = std::max(longest, now);
                    if (was > 0)
                        less = std::min(less, now / was - 1), more = std::max(more, now / was - 1);
                }
                if (wrongAt(&walk, i, walk.by[i]) < 1)
                    continue;
                if (step.begins)
                    begins << m_first + step.from;
                else if (const std::pair<double, double> here = roomFor(walk, i, walk.by[i]); here.first < (1 - overhang) * here.second)
                    shallow << m_first + step.from, room = here;
                else
                    bound << m_first + step.from;
            }
            const double moved = walk.by.back();
            const int row = walk.body >= 0 ? walk.body : m_walkers[walk.feet.front()].row;
            const V end = m_ends.value(row);
            const QJsonArray place{round(double(end.x()), 1e4), round(double(end.y()), 1e4), round(double(end.z()), 1e4)};
            QJsonObject one{{"object", stored()[row].name}, {"changed", QJsonArray{round(100 * less, 10), round(100 * more, 10)}}, {"moved", round(moved, 1e4)}, {"ends", place}};
            if (longest > 0)
                one.insert("strides", QJsonArray{round(shortest, 1e4), round(longest, 1e4)});
            if (const QVector<int> all = shallow + bound + begins; !all.isEmpty())
                one.insert("unfitted", framesJson(all));
            told << one;
            if (std::abs(moved) > 0.5 * cellOf(walk))
                *said << QString("%1 ends %2 %3 along its way, at %4, %5, %6: what comes after has to begin there")
                             .arg(name).arg(std::abs(moved), 0, 'f', 3).arg(moved < 0 ? "less far" : "farther").arg(place[0].toDouble()).arg(place[1].toDouble()).arg(place[2].toDouble());
            if (!begins.isEmpty())
                *trouble << QString("%1 begins on an edge, and where the walk begins stays: move the walk or the ground").arg(name);
            if (!shallow.isEmpty())
                *trouble << QString("%1 has no tread to step on from %2: the ground there is level for about %3, and the foot is %4 long")
                                .arg(name, framesSaid(shallow)).arg(room.first, 0, 'f', 2).arg(room.second, 0, 'f', 2);
            if (!bound.isEmpty()) {
                int enough = 0;
                const int bad = int((shallow + bound + begins).size());
                for (int percent = int(most / 5) * 5 + 5; percent <= 50 && enough == 0; percent += 5)
                    if (badOf(&walk, fit(&walk, percent / 100.0)) < bad)
                        enough = percent;
                *trouble << QString("%1 would have to change its steps by more than %2 percent to be on a tread from %3%4")
                                .arg(name).arg(most).arg(framesSaid(bound), enough > 0 ? QString(": \"stride\": %1 does more").arg(enough) : QString(", and 50 wouldn't do either: have walk make the steps, with \"stride\" twice as long as a tread is deep"));
            }
            if (std::any_of(walk.by.cbegin(), walk.by.cend(), [&](double by) { return std::abs(by) > 0.25 * walk.size; }))
                tellCompanions(walk, name, trouble);
        }
        if (!told.isEmpty())
            m_outcome->extra.insert("steps", told);
    }

    // What had keys of its own that kept it beside the walk is where it was.
    void tellCompanions(const Walk &walk, const QString &name, QJsonArray *trouble) const {
        const int row = walk.body >= 0 ? walk.body : m_walkers[walk.feet.front()].row;
        QSet<int> own(m_ids.cbegin(), m_ids.cend());
        own.unite(QSet<int>(m_body.cbegin(), m_body.cend()));
        own.unite(m_run.backend.descendantsOf(own));
        for (int id : std::as_const(m_on))
            own.insert(id);
        QVector<int> with;
        for (int other = 0; other < m_scene.size(); ++other)
            if (!own.contains(m_scene[other].id) && !m_carried[size_t(other)] && trackFor(m_scene[other].tracks, Channel::Position) && !m_scene[other].rig.follow.isSet() && !m_scene[other].rig.reach.isSet())
                with << other;
        if (with.isEmpty())
            return;
        // It stayed within a tenth of the way of where it was beside it.
        QHash<int, V> first;
        for (int k = 0; k <= 8; ++k) {
            const size_t f = (m_poses.size() - 1) * size_t(k) / 8;
            const QVector<Pose> poses = shownPoses(m_scene, m_first + int(f));
            with.removeIf([&](int other) {
                V off = poses[other].position - m_poses[f][row].position;
                off.setY(0);
                if (k == 0)
                    first.insert(other, off);
                return double((off - first[other]).length()) > 0.1 * walk.way.length();
            });
        }
        QStringList names;
        for (int other : std::as_const(with))
            names << nameOf(m_scene[other]);
        if (!names.isEmpty())
            *trouble << QString("%1 went along with %2 by keys of %3 own and still %4 as before, though the steps are others now")
                            .arg(names.mid(0, 10).join(", ") + (names.size() > 10 ? QString(" and %1 more").arg(names.size() - 10) : QString()), name, names.size() == 1 ? "its" : "their", names.size() == 1 ? "goes" : "go");
    }

    // What is drawn of a leg's bones, each in its own space. Where there is nothing, a line.
    void findLegPoints() {
        for (Leg &leg : m_legs)
            if (leg.points.empty())
                findLegPoints(&leg);
    }

    // Where the legs are over the steps they stand at, as they were on the level: a foot
    // is rather set down where its calf isn't in the step behind it.
    void seeLegs() {
        QHash<int, QVector<Pose>> poses;
        for (Walk &walk : m_walks)
            for (Walk::Step &step : walk.steps)
                for (const Leg &leg : m_legs)
                    if (leg.walker == step.foot)
                        for (int f : {step.from, (3 * step.from + step.to) / 4}) {
                            if (!poses.contains(f))
                                poses.insert(f, shownPoses(m_scene, m_first + f));
                            for (V p : fewer(placesOf(leg, m_scene, poses[f]), 80)) {
                                p.setY(p.y() - float(m_level));
                                step.over << p;
                            }
                        }
    }

    // How far that would be in the ground.
    double legWrong(const Walk::Step &step, const StepMove &move) const {
        const std::shared_ptr<const Ground> ground = groundAt(size_t(step.from));
        const double below = m_walkers[step.foot].below(size_t(step.from));
        double sum = 0, most = 0;
        int count = 0;
        for (const V &p : step.sole) {
            const V moved = move.by(p);
            if (const Ground::Spot spot = ground->at(double(p.x() + moved.x()), double(p.z() + moved.z()), below); spot.found())
                sum += spot.height, ++count;
        }
        if (count == 0)
            return 0;
        for (const V &p : step.over)
            if (const V there = p + move.by(p) + V(0, float(sum / count), 0); double(p.y()) < 2 * double(m_walkers[step.foot].size))
                most = std::max(most, inGround(*ground, there, 0, below));
        return most;
    }

    void findLegPoints(Leg *leg) const {
        const QVector<int> parents = parentRows(stored());
        for (qsizetype i = 0; i < leg->bones.size(); ++i) {
            const SceneObject &bone = stored()[leg->bones[i]];
            std::vector<Leg::Point> points;
            const auto add = [&](const V &at) {
                Leg::Point point;
                point.at = at, point.rows[0] = leg->bones[i], point.shares[0] = 1;
                points.push_back(point);
            };
            for (int row = 0; row < stored().size(); ++row) {
                const SceneObject &object = stored()[row];
                if (object.hasSkin()) {
                    addHeld(stored(), object, bone.key, &points);
                    continue;
                }
                if (!object.hasMesh() || !object.visible || object.tool)
                    continue;
                int up = parents[row];
                for (int steps = 0; up >= 0 && !leg->bones.contains(up) && up != leg->end && steps < stored().size(); ++steps)
                    up = parents[up];
                if (up == leg->bones[i])
                    for (const V &p : pointsOver(object))
                        add(p);
            }
            const V from = bone.position, to = stored()[i + 1 < leg->bones.size() ? leg->bones[i + 1] : leg->end].position;
            if (points.empty())
                for (int k = 0; k <= 8; ++k)
                    add(from + (to - from) * (float(k) / 8));
            const size_t every = points.size() / 400 + 1;
            for (size_t k = 0; k < points.size(); k += every)
                leg->points.push_back(points[k]);
        }
    }

    // Where that is with the bones as they are at a frame, by the same mean of them that it
    // is drawn with: by the ankle the two are centimetres apart.
    QVector<V> placesOf(const Leg &leg, const QVector<SceneObject> &scene, const QVector<Pose> &poses) const {
        QHash<int, quint16> places;
        QVector<QMatrix4x4> fromRest;
        QVector<V> placed;
        for (const SkinMethod method : {SkinMethod::Linear, SkinMethod::DualQuaternion}) {
            QVector<V> points;
            SkinWeights weights;
            for (const Leg::Point &point : leg.points) {
                if (point.method != method)
                    continue;
                std::array<quint16, 4> bones{};
                std::array<float, 4> shares{};
                const float whole = std::accumulate(point.shares.begin(), point.shares.end(), 0.0f);
                for (size_t k = 0; k < 4; ++k) {
                    const int row = point.rows[k];
                    if (row < 0)
                        continue;
                    if (!places.contains(row)) {
                        places.insert(row, quint16(fromRest.size()));
                        fromRest << matrixOf(scene[row], poses[row]) * objectTransform(stored()[row]).inverted();
                    }
                    bones[k] = places[row], shares[k] = point.shares[k] / whole;
                }
                points << point.at;
                weights.bones << bones;
                weights.weights << shares;
            }
            if (!points.isEmpty())
                placed += skinned(points, weights, fromRest, method);
        }
        return placed;
    }

    // How far a leg is in the ground at a frame, at the worst.
    double digs(const Leg &leg, const QVector<SceneObject> &scene, const QVector<Pose> &poses, const Ground *ground, double below) const {
        double most = 0;
        const QVector<V> placed = placesOf(leg, scene, poses);
        if (!ground) {
            for (const V &p : placed)
                most = std::max(most, m_level - double(p.y()));
            return most;
        }
        V low = placed.first(), high = low;
        for (const V &p : placed)
            for (int i = 0; i < 3; ++i)
                low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
        const double top = ground->topOver(low.x(), high.x(), low.z(), high.z());
        for (const V &p : placed)
            if (top - double(p.y()) > most)
                most = std::max(most, inGround(*ground, p, 0.012 * leg.length, below));
        return most;
    }

    // How far a place is under the ground, or nothing where it is out of that a hair to
    // the side: a calf that touches a riser is as deep under the tread as that is high.
    static double inGround(const Ground &ground, const V &p, double hair, double below) {
        const Ground::Spot spot = ground.at(p.x(), p.z(), below);
        const double deep = spot.found() ? spot.height - double(p.y()) : 0;
        if (deep <= 0)
            return 0;
        for (int i = 0; i < 8; ++i) {
            const Ground::Spot beside = ground.at(double(p.x()) + hair * std::cos(i * M_PI / 4), double(p.z()) + hair * std::sin(i * M_PI / 4), below);
            if (beside.found() && beside.height <= double(p.y()))
                return 0;
        }
        return deep;
    }

    // Whether a foot has to be lifted higher for its leg to clear the ground as it
    // swings, and by how much then. A leg that stands can't be helped by that.
    bool liftLegs(const QVector<SceneObject> &level, bool enough) {
        const size_t frames = m_poses.size();
        if (m_levelDigs.empty()) {
            m_levelDigs.assign(m_legs.size(), std::vector<double>(frames, 0));
            findLegPoints();
            for (size_t f = 0; f < frames; ++f) {
                const QVector<Pose> poses = shownPoses(level, m_first + int(f));
                for (size_t i = 0; i < m_legs.size(); ++i)
                    m_levelDigs[i][f] = digs(m_legs[i], level, poses, nullptr, 0);
            }
        }
        std::vector<std::vector<double>> in(m_legs.size(), std::vector<double>(frames, 0));
        for (size_t f = 0; f < frames; ++f) {
            const QVector<Pose> poses = shownPoses(m_scene, m_first + int(f));
            const std::shared_ptr<const Ground> ground = groundAt(f);
            for (size_t i = 0; i < m_legs.size(); ++i)
                in[i][f] = digs(m_legs[i], m_scene, poses, ground.get(), m_walkers[m_legs[i].walker].below(f)) - m_levelDigs[i][f];
        }
        if (m_firstDigs.empty())
            m_firstDigs = in;
        const bool edges = !m_walks.empty() || std::any_of(m_walkers.cbegin(), m_walkers.cend(), [](const Walker &walker) { return !walker.onEdge.isEmpty() || !walker.aside.isEmpty(); });
        bool more = false;
        for (size_t i = 0; i < m_legs.size(); ++i) {
            const Leg &leg = m_legs[i];
            Walker &walker = m_walkers[leg.walker];
            std::vector<double> &by = walker.lift;
            by.resize(frames, 0);
            QVector<int> stands, stuck, lifted;
            // No higher than it can come from and go down to where it stands without a leap.
            std::vector<double> may(frames, 0.4 * leg.length);
            const double fast = 0.1 * double(walker.size);
            for (size_t f = 0; f < frames; ++f)
                may[f] = walker.doing[f] != Walker::Air ? 0 : std::min(may[f], f > 0 ? may[f - 1] + fast : may[f]);
            for (size_t f = frames - 1; f-- > 0;)
                may[f] = std::min(may[f], may[f + 1] + fast);
            double worst = 0, standing = 0;
            QSet<int> hurried; // Once a round.
            // What it stood on last before a frame in the air, and will next.
            const auto between = [&](size_t f) {
                int a = int(f), b = int(f);
                while (a >= 0 && walker.doing[size_t(a)] == Walker::Air)
                    --a;
                while (b < int(frames) && walker.doing[size_t(b)] == Walker::Air)
                    ++b;
                return std::pair(a, b);
            };
            // Near where it stood, or will, it does better to go straight up or down there.
            const auto waited = [&](size_t f) {
                const auto [a, b] = between(f);
                const bool late = int(f) - a > b - int(f);
                const int most = (b - a) / 4, at = late ? b : a;
                if (at < 0 || at >= int(frames) || std::min(int(f) - a, b - int(f)) > most)
                    return false;
                int &has = late ? walker.sooner[at] : walker.waits[at];
                if (hurried.contains(at))
                    return true;
                if (has >= most)
                    return false;
                ++has;
                hurried << at;
                return true;
            };
            // One that is hardly better for it goes as it would have.
            const auto givesUp = [&](size_t f) {
                const auto [a, b] = between(f);
                if (walker.hopeless.contains(a) || in[i][f] < 0.5 * m_firstDigs[i][f])
                    return false;
                walker.hopeless << a;
                walker.waits.remove(a), walker.sooner.remove(b);
                std::fill(by.begin() + a + 1, by.begin() + b, 0);
                return true;
            };
            for (size_t f = 0; f < frames; ++f) {
                const bool swings = walker.doing[f] == Walker::Air;
                if (in[i][f] > (swings ? 0.005 : 0.02) * leg.length) {
                    (swings ? worst : standing) = std::max(swings ? worst : standing, in[i][f]);
                    if (!swings)
                        stands << m_first + int(f);
                    else if (walker.hopeless.contains(between(f).first))
                        stuck << m_first + int(f);
                    else if (!enough && waited(f))
                        more = true;
                    else if (!enough && by[f] >= may[f] && givesUp(f))
                        more = true;
                    else if (enough || by[f] >= may[f])
                        stuck << m_first + int(f);
                    else
                        by[f] = std::min(may[f], by[f] + 1.2 * in[i][f]), more = true;
                }
                if (by[f] > 0)
                    lifted << m_first + int(f);
            }
            const QString end = nameOf(stored()[leg.end]), aim = nameOf(stored()[walker.row]);
            if (!stands.isEmpty())
                m_trouble << QString("The leg of %1 is in the ground as it stands in %2, by as much as %3%4").arg(end, framesSaid(stands)).arg(standing, 0, 'f', 3)
                                 .arg(!edges ? QString() : m_op.value("stride").toDouble() > 0 ? QString(": a larger \"stride\" or deeper treads give it room") : QString(": \"stride\": 25 may put it where there is room"));
            if (!stuck.isEmpty())
                m_trouble << QString("The leg of %1 goes into the ground as it swings in %2, by as much as %3: %4 can't be lifted out of that in the time it has").arg(end, framesSaid(stuck)).arg(worst, 0, 'f', 3).arg(aim);
            m_lifted[int(i)] = lifted.isEmpty() ? QString() : QString("%1 is lifted higher in %2, by as much as %3, so that the leg over it clears the ground").arg(aim, framesSaid(lifted)).arg(*std::max_element(by.begin(), by.end()), 0, 'f', 3);
        }
        return more;
    }

    // How far it is to be raised at a frame for its underside to meet the ground as
    // it met the level one. Nothing where there is none under it.
    std::optional<double> meets(const Walker &walker, size_t f, const QQuaternion &tilt) const {
        QMatrix4x4 place;
        place.translate(walker.places[f] + walker.shift[f]);
        place.rotate(tilt);
        place.translate(-walker.places[f]);
        place *= walker.flat[f];
        QVector<V> points = placedBy(walker.points, place);
        V least = points.first(), greatest = least;
        for (const V &p : std::as_const(points))
            for (int i : {0, 2})
                least[i] = std::min(least[i], p[i]), greatest[i] = std::max(greatest[i], p[i]);
        const std::shared_ptr<const Ground> ground = groundAt(f);
        const double top = ground->topOver(least.x(), greatest.x(), least.z(), greatest.z());
        // The lowest first, as one that is over the others can't meet what is no higher
        // than the highest there is, and then no more need be asked about.
        std::sort(points.begin(), points.end(), [](const V &a, const V &b) { return a.y() < b.y(); });
        std::optional<double> most;
        for (const V &p : std::as_const(points)) {
            if (top - double(p.y()) <= most.value_or(-std::numeric_limits<double>::infinity()))
                break;
            if (const Ground::Spot spot = ground->at(p.x(), p.z(), walker.below(f)); spot.found())
                most = std::max(most.value_or(-std::numeric_limits<double>::infinity()), spot.height - double(p.y()));
        }
        // On the level it kept some way over it, or into it, and does so here.
        if (most)
            *most -= m_level - double(walker.low[f]);
        return most;
    }

    // What it does when.
    void see(Walker *walker) const {
        const size_t frames = walker->low.size();
        const float size = walker->size, eps = 0.012f * size;
        const float base = std::max(float(m_level), *std::min_element(walker->low.begin(), walker->low.end())) + eps;
        const auto isLow = [&](size_t f) { return walker->low[f] <= base; };
        walker->doing.assign(frames, Walker::Air);
        walker->stand.assign(frames, -1);
        for (size_t f = 0; f < frames;) {
            size_t to = f;
            // As it rolls on its toes it may be a little higher, and stands all the same.
            const auto still = [&](size_t g) { return (g == f ? isLow(g) : walker->low[g] <= base + 0.05f * size) && (walker->places[g] - walker->places[f]).length() <= 0.004f * size; };
            while (to + 1 < frames && still(f) && still(to + 1))
                ++to;
            // What goes on slowly all the while doesn't stand, though it gets nowhere in a few frames.
            double way = 0;
            for (size_t g = f; g < to; ++g)
                way += double((walker->places[g + 1] - walker->places[g]).length());
            const bool creeps = way > 0.0002 * double(size) * double(to - f) && double((walker->places[to] - walker->places[f]).length()) > 0.5 * way;
            if (to > f && !creeps) {
                for (size_t g = f; g <= to; ++g)
                    walker->stand[g] = int(walker->stands.size());
                walker->stands.push_back({int(f), int(to)});
            }
            f = to + 1;
        }
        for (size_t f = 0; f < frames;) {
            if (!isLow(f) || walker->stand[f] >= 0) {
                if (walker->stand[f] >= 0)
                    walker->doing[f] = Walker::Stands;
                ++f;
                continue;
            }
            size_t to = f;
            double way = 0;
            while (to + 1 < frames && isLow(to + 1) && walker->stand[to + 1] < 0) {
                way += double((walker->places[to + 1] - walker->places[to]).length());
                ++to;
            }
            // As it is lifted off or put down it is low and goes some way, which is
            // part of the step; dragged from stand to stand, or rolling, it is on the ground.
            const bool after = f > 0 && walker->stand[f - 1] >= 0, before = to + 1 < frames && walker->stand[to + 1] >= 0;
            if (after == before || way > 0.5 * double(size))
                std::fill(walker->doing.begin() + long(f), walker->doing.begin() + long(to) + 1, Walker::Goes);
            f = to + 1;
        }
    }

    QQuaternion tiltAt(Walker *walker, size_t f, bool *edge) const {
        QVector<V> placed = placedBy(walker->points, walker->flat[f]);
        for (V &p : placed)
            p += walker->shift[f];
        QVector<V> sole = fewer(soleOf(placed, walker->low[f], walker->size), 60);
        // What hangs over an edge by a little says nothing of how the rest stands.
        const auto heightAt = [&](const V &p) {
            const Ground::Spot spot = groundAt(f)->at(p.x(), p.z(), walker->below(f));
            return spot.found() ? spot.height : -std::numeric_limits<double>::infinity();
        };
        QVector<V> on;
        V middle;
        double top = -std::numeric_limits<double>::infinity();
        for (const V &p : std::as_const(sole))
            top = std::max(top, heightAt(p)), middle += p / float(sole.size());
        const auto stands = [&](const V &p) { return heightAt(p) > top - 0.06 * double(walker->size); };
        std::copy_if(sole.cbegin(), sole.cend(), std::back_inserter(on), stands);
        if (!walker->rolls && std::all_of(sole.cbegin(), sole.cend(), [&](const V &p) { return stands(p) || stands(inwards(p, middle, overhang * double(walker->size))); }))
            sole = on;
        const GroundSlope slope = slopeUnder(*groundAt(f), sole, walker->below(f));
        *edge = slope.edge || (slope.found > 0 && slope.found * 2 < sole.size());
        return m_op.value("tilt").toBool() && !walker->rolls ? slope.turn(m_op.value("most").toDouble(35)) : QQuaternion();
    }

    // How far to move a foot whose toes or heel are just over the edge of a higher
    // step, so that it stands before that rather than on it; nothing, with edge, where
    // more of it than that is over one.
    V besideEdge(const Walker &walker, size_t f, bool *edge) const {
        QVector<V> points = placedBy(walker.points, walker.flat[f]);
        for (V &p : points)
            p += walker.shift[f];
        // How far each would have it raised. On ground without steps they come one
        // close after the other, and at a step there is a gap between them.
        const double none = -std::numeric_limits<double>::infinity(), size = double(walker.size);
        const auto needs = [&](const V &p) {
            const Ground::Spot spot = groundAt(f)->at(p.x(), p.z(), walker.below(f));
            return spot.found() ? spot.height - double(p.y()) : none;
        };
        std::vector<double> all;
        for (const V &p : points)
            all.push_back(needs(p));
        std::vector<double> sorted = all;
        std::sort(sorted.begin(), sorted.end(), std::greater<>());
        double gap = 0.06 * size, over = none;
        for (size_t i = 0; i + 1 < sorted.size() && sorted[i] > sorted[0] - size && sorted[i + 1] > none; ++i)
            if (sorted[i] - sorted[i + 1] > gap)
                gap = sorted[i] - sorted[i + 1], over = (sorted[i] + sorted[i + 1]) / 2;
        // Only the lowest points say what it stands on: a leg over it has gaps too.
        V middle, above;
        int count = 0, sole = 0, below = 0;
        for (qsizetype i = 0; i < points.size(); ++i) {
            if (all[size_t(i)] > over && over > none)
                above += points[i], ++count;
            if (double(points[i].y()) <= double(walker.low[f]) + 0.06 * size) {
                middle += points[i], ++sole;
                below += all[size_t(i)] <= over;
            }
        }
        if (count == 0 || below == 0)
            return {};
        // One that only hangs over the edge a little stands well where it is.
        const auto isLow = [&](const V &p) { return double(p.y()) <= double(walker.low[f]) + 0.06 * size; };
        if (!walker.rolls && std::all_of(points.cbegin(), points.cend(), [&](const V &p) { return !isLow(p) || needs(p) > over || needs(inwards(p, middle / float(sole), overhang * size)) > over; }))
            return {};
        *edge = true;
        V way = middle / float(sole) - above / float(count);
        way.setY(0);
        // Along the ground's edges, where that is nearly the way.
        if (std::abs(way.x()) < 0.35f * std::abs(way.z()))
            way.setX(0);
        else if (std::abs(way.z()) < 0.35f * std::abs(way.x()))
            way.setZ(0);
        way.normalize();
        for (int step = 1; step <= 15; ++step) {
            const V aside = way * (0.01f * float(step) * walker.size);
            if (std::none_of(points.cbegin(), points.cend(), [&](const V &p) { return needs(p + aside) > over; })) {
                *edge = false;
                return aside;
            }
        }
        return {};
    }

    // A ball or a wheel turns over as it goes, and has no way up to be tilted from. What
    // goes round a bend keeps the side up that was up, however far it turns.
    bool walkerRolls(const Walker &walker) const {
        double turned = 0;
        const V up(0, 1, 0), side = QQuaternion::fromEulerAngles(walker.poses.front().rotation).inverted().rotatedVector(up);
        for (const Pose &pose : walker.poses)
            turned = std::max(turned, qRadiansToDegrees(std::acos(std::clamp(double(QQuaternion::fromEulerAngles(pose.rotation).rotatedVector(side).y()), -1.0, 1.0))));
        return turned > 100;
    }

    void walk(Walker *walker) {
        const size_t frames = walker->low.size();
        const bool leans = m_op.value("tilt").toBool() && !walker->rolls;
        walker->raise.assign(frames, 0);
        walker->shift.assign(frames, V());
        if (!walker->stepped.empty())
            walker->shift = walker->stepped;
        walker->clear.assign(frames, std::numeric_limits<double>::infinity());
        walker->tilt.assign(frames, QQuaternion());
        std::vector<bool> known(frames, false);
        for (const Walker::Stand &stand : walker->stands) {
            // Tilted by how the ground lies when it is flattest on it.
            size_t flattest = size_t(stand.from);
            qsizetype most = -1;
            const size_t some = std::max<size_t>(1, size_t(stand.to - stand.from) / 8);
            for (size_t f = size_t(stand.from); f <= size_t(stand.to); f += some)
                if (const qsizetype on = soleOf(placedBy(walker->points, walker->flat[f]), walker->low[f], walker->size, 0.02f).size(); on > most)
                    most = on, flattest = f;
            bool edge = false;
            QQuaternion tilt = tiltAt(walker, flattest, &edge);
            if (!m_groundMoves) {
                V aside = besideEdge(*walker, flattest, &edge);
                // The toes reach farther as it rolls on them.
                for (size_t f = size_t(stand.from); f <= size_t(stand.to) && !edge; f += some) {
                    bool there = false;
                    if (const V more = besideEdge(*walker, f, &there); more.length() > aside.length())
                        aside = more;
                }
                if (!aside.isNull()) {
                    for (size_t f = size_t(stand.from); f <= size_t(stand.to); ++f)
                        walker->shift[f] += aside;
                    walker->aside << qMakePair(m_first + stand.from, double(aside.length()));
                    tilt = tiltAt(walker, flattest, &edge);
                }
            }
            std::optional<double> raise;
            for (size_t f = size_t(stand.from); f <= size_t(stand.to); ++f) {
                walker->tilt[f] = tilt;
                const bool ask = m_groundMoves || (f - size_t(stand.from)) % some == 0 || f == flattest;
                if (const std::optional<double> here = ask ? meets(*walker, f, tilt) : std::nullopt) {
                    raise = m_groundMoves ? *here : std::max(*here, raise.value_or(*here));
                    walker->raise[f] = *here;
                    known[f] = m_groundMoves;
                } else if (ask && m_groundMoves) {
                    walker->missing << m_first + int(f);
                }
            }
            if (!m_groundMoves)
                for (size_t f = size_t(stand.from); f <= size_t(stand.to); ++f) {
                    if (raise)
                        walker->raise[f] = *raise, known[f] = true;
                    else
                        walker->missing << m_first + int(f);
                }
            if (edge && raise)
                walker->onEdge << m_first + stand.from;
        }
        for (size_t f = 0; f < frames; ++f) {
            if (walker->doing[f] != Walker::Goes)
                continue;
            bool edge = false;
            if (leans)
                walker->tilt[f] = tiltAt(walker, f, &edge);
            if (const std::optional<double> here = meets(*walker, f, walker->tilt[f]))
                walker->raise[f] = *here, known[f] = true;
            else
                walker->missing << m_first + int(f);
        }
        std::sort(walker->missing.begin(), walker->missing.end());
        // Between those: in the air, or over a hole, where it goes on as if there were none.
        for (size_t f = 0; f < frames;) {
            if (known[f]) {
                ++f;
                continue;
            }
            size_t to = f;
            while (to + 1 < frames && !known[to + 1])
                ++to;
            arch(walker, int(f) - 1, int(to) + 1);
            f = to + 1;
        }
        // One held in the air by a key is held there still, over all the time of it.
        if (const Track *track = trackFor(m_scene[walker->row].tracks, Channel::Position))
            for (qsizetype k = 0; k + 1 < track->keys.size(); ++k) {
                if (track->keys[k].ease != Ease::Constant)
                    continue;
                const size_t from = size_t(track->keys[k].frame - m_first), to = size_t(track->keys[k + 1].frame - m_first);
                double most = walker->raise[from];
                for (size_t f = from; f < to; ++f)
                    most = walker->doing[f] == Walker::Air ? std::max(most, walker->raise[f]) : most;
                for (size_t f = from; f < to; ++f)
                    if (walker->doing[f] == Walker::Air)
                        walker->raise[f] = most;
            }
    }

    // Has it be so at a frame.
    void putAt(Walker *walker, size_t f, const Pose &pose) const {
        walker->now[f] = pose;
        walker->flat[f] = matrixOf(m_scene[walker->row], pose);
        walker->places[f] = pose.position;
        walker->low[f] = std::numeric_limits<float>::infinity();
        for (const V &p : std::as_const(walker->points))
            walker->low[f] = std::min(walker->low[f], walker->flat[f].map(p).y());
    }

    // The raise from one frame that is on the ground to the next. A foot before a
    // stair has to be over it before it goes on, which in one frame would be a leap: then
    // it waits a little while it is lifted, or is there a little sooner to be set down.
    void arch(Walker *walker, int a, int b) {
        const int frames = int(walker->low.size());
        // One that a key holds in the air goes nowhere that it could wait before.
        const Track *track = trackFor(m_scene[walker->row].tracks, Channel::Position);
        const bool held = track && std::any_of(track->keys.cbegin(), track->keys.cend(), [&](const Key &key) { return key.ease == Ease::Constant && key.frame >= m_first + a && key.frame < m_first + b; });
        const int most = held ? 0 : (b - a) / 4;
        if (a < 0 && b >= frames)
            return;
        const double fast = 0.2 * double(walker->size);
        int waits = std::min(most, walker->waits.value(a)), sooner = std::min(most, walker->sooner.value(b));
        for (;;) {
            const auto [up, down] = archWith(walker, a, b, waits, sooner);
            const bool wait = up > fast && waits < most, soon = down > fast && sooner < most;
            if (!wait && !soon)
                return;
            waits += wait, sooner += soon;
        }
    }

    // The lowest line, bent one way only, that is over every height it is given.
    class Arch {
    public:
        void add(int f, double height) {
            const auto under = [&] {
                const auto &[f0, h0] = m_ends[m_ends.size() - 2];
                const auto &[f1, h1] = m_ends.back();
                return (h1 - h0) * (f - f0) <= (height - h0) * (f1 - f0);
            };
            while (m_ends.size() > 1 && under())
                m_ends.pop_back();
            m_ends.emplace_back(f, height);
        }
        double at(int f) const {
            size_t i = 0;
            while (i + 2 < m_ends.size() && m_ends[i + 1].first < f)
                ++i;
            if (m_ends.size() < 2)
                return m_ends.front().second;
            const auto &[f0, h0] = m_ends[i];
            const auto &[f1, h1] = m_ends[i + 1];
            return h0 + (h1 - h0) * double(f - f0) / double(f1 - f0);
        }

    private:
        std::vector<std::pair<int, double>> m_ends;
    };

    // The raise in between that keeps the underside over what it passes, and how fast it
    // goes up at its beginning and down at its end. It is an arch over the motion as it
    // was, or, where that is lower, one from the ground to the ground, as a foot that is
    // lifted over a stair needn't be lifted by what it was on the level as well.
    std::pair<double, double> archWith(Walker *walker, int a, int b, int waits, int sooner) {
        const int frames = int(walker->low.size());
        const bool begins = a >= 0, ends = b < frames;
        const QQuaternion tiltA = begins ? walker->tilt[size_t(a)] : walker->tilt[size_t(b)], tiltB = ends ? walker->tilt[size_t(b)] : tiltA;
        const bool steps = !walker->stepped.empty();
        const V shiftA = begins ? walker->shift[size_t(a)] : steps ? walker->steppedFirst : walker->shift[size_t(b)];
        const V shiftB = ends ? walker->shift[size_t(b)] : steps ? walker->steppedLast : shiftA;
        const double from = begins ? walker->raise[size_t(a)] : walker->raise[size_t(b)], to = ends ? walker->raise[size_t(b)] : from;
        const int first = begins ? a : 0, last = ends ? b : frames - 1;
        Arch over, whole;
        // How high it was lifted over the level ground, of which it keeps a good part over a stair.
        double lifted = 0;
        for (int f = first; f <= last; ++f)
            lifted = std::max(lifted, double(walker->low[size_t(f)]) - m_level);
        const auto lowAt = [&](int f) { return double(walker->low[size_t(f)]); };
        const auto add = [&](int f, double raise) {
            over.add(f, raise);
            whole.add(f, raise + lowAt(f));
        };
        add(first, from);
        for (int f = first + begins; f <= last - ends; ++f) {
            const size_t at = size_t(f);
            const double t = double(f - first) / std::max(1, last - first);
            const QQuaternion tilt = QQuaternion::slerp(tiltA, tiltB, float(t * t * (3 - 2 * t)));
            walker->tilt[at] = tilt;
            // All it does is by a clock that waits, but for its being raised. Half way it is where it was, so that it is set down no faster than before.
            const double middle = (first + last) / 2.0, begin = first + waits, end = last - sooner;
            const double then = f < middle ? middle - (middle - first) * std::min(1.0, (middle - f) / (middle - begin)) : middle + (last - middle) * std::min(1.0, (f - middle) / std::max(1e-9, end - middle));
            if (waits + sooner > 0)
                putAt(walker, at, walker->poseAt(then));
            // Over from where it was set aside for a stair to where it is next.
            const float by = float((then - first) / std::max(1, last - first));
            const V shift = shiftA * (1 - by) + shiftB * by;
            walker->shift[at] = shift;
            // No more room than it had over the level ground is asked for.
            const double was = std::max(0.0, double(walker->low[at]) - m_level);
            walker->clear[at] = std::numeric_limits<double>::infinity();
            if (const std::optional<double> here = meets(*walker, at, tilt); here && f > first && f < last) {
                const double more = walker->lift.empty() ? 0 : walker->lift[at];
                walker->clear[at] = was - *here - more;
                add(f, *here - was + std::min(was, std::max(0.06 * double(walker->size), walker->rolls ? 0.0 : 0.4 * lifted)) + more);
            }
        }
        if (last > first)
            add(last, to);
        for (int f = first + begins; f <= last - ends; ++f) {
            const double straight = from + (to - from) * double(f - first) / std::max(1, last - first);
            walker->raise[size_t(f)] = std::max(straight, std::min(over.at(f), whole.at(f) - lowAt(f)));
            walker->clear[size_t(f)] += walker->raise[size_t(f)];
        }
        // What it did over level ground is none of the ground's doing.
        const auto speed = [&](int f, double way) {
            const double raised = way * (walker->raise[size_t(f)] - walker->raise[size_t(f - 1)]), went = way * double(walker->low[size_t(f)] - walker->low[size_t(f - 1)]);
            return raised < 0.02 * double(walker->size) ? 0 : raised + std::max(0.0, went);
        };
        return {begins && b > a + 1 ? speed(a + 1, 1) : 0, ends && b > a + 1 ? speed(b, -1) : 0};
    }

    // How a body on more than two feet leans, frame by frame, with the ground its feet have
    // under them: a beast goes up a hill or a stair along it, where one on two legs stays
    // upright. None where there are no more than two, or something else turns it than keys.
    std::vector<QQuaternion> bodyLeans(int body, const std::vector<V> &middles, const std::vector<StepMove> &stepped) const {
        const QVector<int> feet = m_feet[body];
        const size_t frames = m_poses.size();
        const SceneObject &object = m_scene[m_run.rowOf(body)];
        std::vector<const Leg *> legs;
        for (const Leg &leg : m_legs)
            if (feet.contains(m_walkers[leg.walker].id))
                legs.push_back(&leg);
        if (feet.size() < 3 || legs.size() < 3 || object.rig.drivesChannel(Channel::Rotation) || object.rig.aim.isSet())
            return {};
        // Under each leg the ground goes evenly from where its foot stands to where it stands
        // next, and then is evened over a whole round of the feet, in which each has stood.
        std::vector<std::vector<double>> under;
        QVector<int> cycles;
        for (const Leg *leg : legs) {
            const Walker &walker = m_walkers[leg->walker];
            std::vector<double> &height = under.emplace_back(walker.raise);
            if (walker.stands.empty())
                continue;
            for (size_t i = 0; i + 1 < walker.stands.size(); ++i) {
                const int from = walker.stands[i].to, to = walker.stands[i + 1].from;
                cycles << to - walker.stands[i].from;
                for (int f = from + 1; f < to; ++f)
                    height[size_t(f)] = walker.raise[size_t(from)] + (walker.raise[size_t(to)] - walker.raise[size_t(from)]) * (f - from) / (to - from);
            }
            std::fill(height.begin(), height.begin() + walker.stands.front().from, walker.raise[size_t(walker.stands.front().from)]);
            std::fill(height.begin() + walker.stands.back().to, height.end(), walker.raise[size_t(walker.stands.back().to)]);
        }
        std::sort(cycles.begin(), cycles.end());
        const int wide = std::max(cycles.isEmpty() ? 0 : cycles[cycles.size() / 2] / 2, m_run.backend.timing().fps / 6);
        for (std::vector<double> &height : under)
            height = evened(height, wide);
        std::vector<QQuaternion> leans(frames);
        for (size_t f = 0; f < frames; ++f) {
            // The plane that goes nearest to what is under them all.
            double y = 0, xx = 0, xz = 0, zz = 0, xy = 0, zy = 0;
            for (const std::vector<double> &height : under)
                y += height[f] / double(legs.size());
            for (size_t i = 0; i < legs.size(); ++i) {
                const V from = movedBy(stepped, f, m_poses[f][legs[i]->start].position) - middles[f];
                const double dx = double(from.x()), dz = double(from.z()), dy = under[i][f] - y;
                xx += dx * dx, xz += dx * dz, zz += dz * dz, xy += dx * dy, zy += dz * dy;
            }
            const double wider = xx + zz, det = xx * zz - xz * xz;
            // Legs in one row say nothing of how it lies across that.
            if (wider < 1e-12 || det < 1e-4 * wider * wider)
                continue;
            leans[f] = GroundSlope{(xy * zz - zy * xz) / det, (zy * xx - xy * xz) / det}.turn(m_op.value("most").toDouble(35));
        }
        return leans;
    }

    static V movedBy(const std::vector<StepMove> &stepped, size_t f, const V &place) { return stepped.empty() ? place : place + stepped[f].by(place); }

    // Each the mean of those about it, as many to each side: fewer towards either end, which
    // stay what they are, as something stands there as it was put.
    static std::vector<double> evened(const std::vector<double> &values, int reach) {
        const int frames = int(values.size());
        std::vector<double> even(values.size());
        for (int f = 0; f < frames; ++f) {
            const int to = std::min({reach, f, frames - 1 - f});
            double sum = 0;
            for (int g = f - to; g <= f + to; ++g)
                sum += values[size_t(g)];
            even[size_t(f)] = sum / (2 * to + 1);
        }
        return even;
    }

    // How what the legs carry is moved.
    struct Carried {
        std::vector<double> raise;
        std::vector<V> middles;          // Between its legs, about which it leans.
        std::vector<QQuaternion> leans; // Or none at all.
        double lowered = 0;
    };

    // It is raised as far as the feet are between them, evenly, and never so far that a
    // leg has to be longer than it is.
    Carried carry(int body) {
        const QVector<int> feet = m_feet[body];
        const std::vector<StepMove> stepped = m_stepped.value(body);
        const int frames = int(m_poses.size());
        Carried all;
        std::vector<double> &raise = all.raise, low(size_t(frames), 0);
        raise.assign(size_t(frames), 0);
        all.middles.assign(size_t(frames), V());
        const auto legs = std::count_if(m_legs.cbegin(), m_legs.cend(), [&](const Leg &leg) { return feet.contains(m_walkers[leg.walker].id); });
        for (const Leg &leg : m_legs)
            if (feet.contains(m_walkers[leg.walker].id))
                for (size_t f = 0; f < size_t(frames); ++f)
                    all.middles[f] += movedBy(stepped, f, m_poses[f][leg.start].position) / float(legs);
        all.leans = bodyLeans(body, all.middles, stepped);
        for (size_t f = 0; f < size_t(frames); ++f)
            for (const Walker &walker : m_walkers)
                if (feet.contains(walker.id))
                    raise[f] += walker.raise[f] / double(feet.size());
        const int wide = std::max(2, m_run.backend.timing().fps / 6);
        raise = evened(raise, wide);
        for (const Leg &leg : m_legs) {
            QVector<int> tooFar;
            const Walker &walker = m_walkers[leg.walker];
            if (!feet.contains(walker.id))
                continue;
            for (size_t f = 0; f < size_t(frames); ++f) {
                const V upright = movedBy(stepped, f, m_poses[f][leg.start].position), was = walker.flat[f].map(leg.place);
                const V start = all.leans.empty() ? upright : all.middles[f] + all.leans[f].rotatedVector(upright - all.middles[f]);
                const V end = walker.places[f] + walker.tilt[f].rotatedVector(was - walker.places[f]) + walker.shift[f] + V(0, float(walker.raise[f]), 0);
                // How high its upper end may be for the leg not to be quite straight.
                const auto highest = [&](const V &foot, const V &start) {
                    const double aside = std::hypot(double(foot.x() - start.x()), double(foot.z() - start.z())), length = 0.975 * leg.length;
                    return aside < length ? double(foot.y()) + std::sqrt(length * length - aside * aside) - double(start.y()) : -std::numeric_limits<double>::infinity();
                };
                // Where it was too short on level ground too, it is so by no more.
                const double before = std::min(0.0, highest(movedBy(stepped, f, matrixOf(m_scene[walker.row], m_poses[f][walker.row]).map(leg.place)), upright)), room = highest(end, start);
                if (!std::isfinite(room) || !std::isfinite(before)) {
                    if (std::isfinite(before))
                        tooFar << m_first + int(f);
                    continue;
                }
                low[f] = std::max(low[f], raise[f] - (room - before));
            }
            if (!tooFar.isEmpty())
                m_trouble << QString("%1's leg can't reach where %2 goes in %3, however low the body is: take shorter steps there")
                                 .arg(nameOf(stored()[leg.end]), nameOf(stored()[walker.row]), framesSaid(tooFar));
        }
        // Lowered in good time, and by as much for a while, so that it doesn't jerk.
        const int around = std::max(2, m_run.backend.timing().fps / 8);
        std::vector<double> held(low.size());
        for (int f = 0; f < frames; ++f)
            for (int g = std::max(0, f - around); g <= std::min(frames - 1, f + around); ++g)
                held[size_t(f)] = std::max(held[size_t(f)], low[size_t(g)]);
        held = evened(held, around);
        // It begins and ends as it stood, and isn't low there for what is still to come: of a leg
        // that is straight a hair less height already bends the knee a good way.
        for (int f = 0; f < frames; ++f) {
            const double u = std::min(1.0, std::min(f, frames - 1 - f) / double(3 * around));
            held[size_t(f)] = low[size_t(f)] + (held[size_t(f)] - low[size_t(f)]) * u * u * (3 - 2 * u);
        }
        for (size_t f = 0; f < size_t(frames); ++f) {
            raise[f] -= held[f];
            all.lowered = std::max(all.lowered, held[f]);
        }
        return all;
    }

    struct Goal {
        int id = 0, row = -1;
        std::vector<Pose> poses; // As it is to be shown.
        double tight = 0, lowered = 0, leans = 0;
        const Walker *walker = nullptr;
        bool turns = false;
    };

    // Walks and writes it, and again with a foot lifted higher where the leg over it
    // went into the ground as it swung.
    void write() {
        const QVector<SceneObject> level = m_scene;
        const std::vector<Walker> before = m_walkers;
        QJsonArray told;
        for (int round = 0;; ++round) {
            m_trouble.clear();
            for (Walker &walker : m_walkers)
                walk(&walker);
            told = writeAll();
            if (m_legs.empty() || !liftLegs(level, round == 16))
                break;
            m_scene = level;
            for (size_t i = 0; i < m_walkers.size(); ++i) {
                Walker again = before[i];
                again.lift = m_walkers[i].lift, again.waits = m_walkers[i].waits, again.sooner = m_walkers[i].sooner, again.hopeless = m_walkers[i].hopeless;
                m_walkers[i] = again;
            }
        }
        // All in one, as each change to the scene costs as much as the scene is large.
        for (int id : m_ids + m_body)
            m_outcome->ids << id;
        m_run.backend.editRigs(m_ids + m_body, [&](SceneObject &one) {
            const SceneObject &made = std::as_const(m_scene)[m_run.rowOf(one.id)];
            one.tracks = made.tracks;
            one.ground = made.ground;
            return true;
        });
        m_outcome->extra.insert("grounded", told);
    }

    QJsonArray writeAll() {
        std::vector<Goal> goals;
        for (const Walker &walker : m_walkers) {
            Goal goal;
            goal.id = walker.id, goal.row = walker.row, goal.walker = &walker, goal.tight = 0.003 * double(walker.size);
            for (size_t f = 0; f < walker.raise.size(); ++f) {
                Pose pose = walker.now[f];
                pose.position += walker.shift[f] + V(0, float(walker.raise[f]), 0);
                goal.turns = goal.turns || !(pose.rotation == m_poses[f][walker.row].rotation);
                if (!walker.tilt[f].isIdentity()) {
                    goal.turns = true;
                    pose.rotation = nearestSameTurn((walker.tilt[f] * QQuaternion::fromEulerAngles(pose.rotation)).normalized().toEulerAngles(), pose.rotation);
                }
                goal.poses.push_back(pose);
            }
            goals.push_back(goal);
        }
        if (!m_body.isEmpty()) {
            double length = 0;
            for (const Leg &leg : m_legs)
                length = std::max(length, leg.length);
            for (int id : std::as_const(m_body)) {
                Goal goal;
                goal.id = id, goal.row = m_run.rowOf(id), goal.tight = length > 0 ? 0.006 * length : 0.003;
                const Carried all = carry(id);
                goal.lowered = all.lowered;
                for (size_t f = 0; f < all.raise.size(); ++f) {
                    Pose pose = m_poses[f][goal.row];
                    if (m_stepped.contains(id)) {
                        const StepMove &move = m_stepped[id][f];
                        pose.position += move.by(pose.position);
                        if (!move.turn.isIdentity()) {
                            goal.turns = true;
                            pose.rotation = nearestSameTurn((move.turn * QQuaternion::fromEulerAngles(pose.rotation)).normalized().toEulerAngles(), goal.poses.empty() ? pose.rotation : goal.poses.back().rotation);
                        }
                    }
                    if (!all.leans.empty() && !all.leans[f].isIdentity()) {
                        goal.turns = true;
                        goal.leans = std::max(goal.leans, degreesOf(all.leans[f]));
                        pose.position = all.middles[f] + all.leans[f].rotatedVector(pose.position - all.middles[f]);
                        pose.rotation = nearestSameTurn((all.leans[f] * QQuaternion::fromEulerAngles(pose.rotation)).normalized().toEulerAngles(), goal.poses.empty() ? pose.rotation : goal.poses.back().rotation);
                    }
                    pose.position.setY(float(double(pose.position.y()) + all.raise[f]));
                    goal.poses.push_back(pose);
                }
                goals.push_back(goal);
            }
        }
        const QVector<int> parents = parentRows(m_scene);
        const auto depth = [&](int row) {
            int levels = 0;
            for (int up = parents[row]; up >= 0 && levels <= m_scene.size(); up = parents[up])
                ++levels;
            return levels;
        };
        for (const Goal &goal : goals)
            m_ends.insert(goal.row, goal.poses.back().position);
        std::stable_sort(goals.begin(), goals.end(), [&](const Goal &a, const Goal &b) { return depth(a.row) < depth(b.row); });
        QJsonArray told;
        for (const Goal &goal : goals)
            told << writeOne(goal, parents[goal.row]);
        return told;
    }

    QJsonObject writeOne(const Goal &goal, int parent) {
        SceneObject &object = m_scene[goal.row];
        const QVector<Track> before = object.tracks;
        const size_t frames = goal.poses.size();
        std::vector<V> places, turns;
        for (size_t f = 0; f < frames; ++f) {
            const Pose own = ownPose(object, m_first + int(f));
            Pose pose = goal.poses[f];
            if (parent >= 0 && m_carried[size_t(goal.row)]) {
                const Pose above = shownPoses(m_scene, m_first + int(f))[parent];
                const SceneObject back = carried(placedAs(object, pose), placedAs(m_scene[parent], above), m_scene[parent]);
                pose.position = back.position;
                pose.rotation = nearestSameTurn(back.rotation, own.rotation);
            }
            places.push_back(pose.position);
            turns.push_back(pose.rotation);
        }
        const Walker *walker = goal.walker;
        const bool free = !m_carried[size_t(goal.row)];
        // How far off a place is, in its own tightness: nothing up to 1.
        const auto placeWrong = [&](int frame, const V &value) {
            const size_t f = size_t(frame - m_first);
            const V off = value - places[f];
            // What stands is kept to a hair; what rolls or slides along needn't be.
            const double loose = walker && walker->doing[f] == Walker::Goes ? 2 * goal.tight : goal.tight;
            if (walker && walker->doing[f] == Walker::Air && free) {
                // In the air it may go its own way, over what is under it.
                const double aside = std::hypot(double(off.x()), double(off.z())), size = double(walker->size);
                const double room = std::max(0.0, walker->clear[f]);
                const double down = std::max(0.0, -double(off.y())), may = room < 0.06 * size ? 0 : std::min(0.3 * room, 0.1 * size);
                return std::max({aside / (0.02 * size) - 1, down / std::max(may, goal.tight) - 1, double(off.y()) / (0.4 * size) - 1, 0.0});
            }
            return std::max(0.0, double(off.length()) / loose - 1);
        };
        Track track{Channel::Position, {}, {}};
        if (const Track *had = trackFor(before, Channel::Position))
            track = *had;
        else
            track.keys << Key{m_first, places.front(), Ease::Through} << Key{m_first + int(frames) - 1, places.back(), Ease::Through};
        for (Key &key : track.keys)
            key.value = places[size_t(key.frame - m_first)];
        track = fitted(track, m_first, places, placeWrong);
        putTrack(&object.tracks, Channel::Position, &track);

        if (goal.turns) {
            const auto turnWrong = [&](int frame, const V &value) {
                const size_t f = size_t(frame - m_first);
                const QQuaternion off = QQuaternion::fromEulerAngles(turns[f]).inverted() * QQuaternion::fromEulerAngles(value);
                const double angle = 2 * qRadiansToDegrees(std::acos(std::clamp(double(std::abs(off.normalized().scalar())), 0.0, 1.0)));
                return std::max(0.0, angle / (walker && walker->doing[f] == Walker::Air && walker->clear[f] > 0.06 * double(walker->size) ? 3 : 0.5) - 1);
            };
            Track turned{Channel::Rotation, {}, {}};
            if (const Track *had = trackFor(before, Channel::Rotation))
                turned = *had;
            QVector<Track> all{turned};
            for (Key &key : all[0].keys)
                key.value = turns[size_t(key.frame - m_first)];
            if (turned.keys.isEmpty()) {
                all.clear();
                for (const Walker::Stand &stand : walker ? walker->stands : std::vector<Walker::Stand>())
                    for (int f : {stand.from, stand.to})
                        setKey(&all, Channel::Rotation, m_first + f, turns[size_t(f)], Ease::Through);
                if (all.isEmpty())
                    setKey(&all, Channel::Rotation, m_first, turns.front(), Ease::Through);
            }
            turned = fitted(all[0], m_first, turns, turnWrong);
            putTrack(&object.tracks, Channel::Rotation, &turned);
        }

        GroundMemory memory;
        for (Channel channel : groundedChannels) {
            const Track *was = trackFor(before, channel), *now = trackFor(object.tracks, channel);
            if (channel == Channel::Rotation && !goal.turns)
                continue;
            if (was)
                memory.flat << *was;
            if (now)
                memory.made << *now;
        }
        memory.body = !walker;
        QVector<int> with = m_feet.value(goal.id);
        if (walker)
            for (int id : std::as_const(m_body))
                if (m_feet.value(id).contains(goal.id))
                    with << id;
        std::sort(with.begin(), with.end(), [&](int a, int b) { return m_run.rowOf(a) < m_run.rowOf(b); });
        for (int id : std::as_const(with))
            memory.with << m_run.object(id).key;
        object.ground = memory;
        const auto keys = [](const QVector<Track> &tracks) {
            const Track *track = trackFor(tracks, Channel::Position);
            return track ? int(track->keys.size()) : 0;
        };
        QJsonObject said{{"object", object.name}, {"id", object.key}, {"keysBefore", keys(before)}, {"keysAfter", keys(object.tracks)}};
        if (walker) {
            double leans = 0;
            for (const QQuaternion &tilt : walker->tilt)
                leans = std::max(leans, degreesOf(tilt));
            const auto [least, most] = std::minmax_element(walker->raise.begin(), walker->raise.end());
            said.insert("stands", int(walker->stands.size()));
            said.insert("raised", QJsonArray{std::round(*least * 1e4) / 1e4, std::round(*most * 1e4) / 1e4});
            said.insert("tilted", std::round(leans * 10) / 10);
            if (!walker->missing.isEmpty())
                said.insert("noGround", framesJson(walker->missing));
            if (!walker->onEdge.isEmpty())
                said.insert("onEdge", framesJson(walker->onEdge));
        } else {
            said.insert("lowered", std::round(goal.lowered * 1e4) / 1e4);
            if (goal.leans > 0)
                said.insert("tilted", std::round(goal.leans * 10) / 10);
        }
        return said;
    }

    void tell() {
        QJsonArray said = companyTold(), trouble;
        for (int id : std::as_const(m_unseen))
            said << hiddenGround(nameOf(m_run.object(id)));
        if (m_again)
            said << "Begun from the motion as it was before it was put on the ground, with what was changed since.";
        for (const Walker &walker : m_walkers) {
            const QString name = nameOf(stored()[walker.row]);
            if (!walker.missing.isEmpty())
                trouble << QString("%1 has no ground under it in %2: it goes on there at the height it had").arg(name, framesSaid(walker.missing));
            if (!walker.onEdge.isEmpty())
                trouble << QString("%1 stands partly over an edge from %2: it is put on the upper side, and part of it has nothing under it")
                               .arg(name, framesSaid(walker.onEdge));
            if (!walker.aside.isEmpty()) {
                QVector<int> frames;
                double most = 0;
                for (const auto &[frame, far] : walker.aside)
                    frames << frame, most = std::max(most, far);
                said << QString("%1 is set down as much as %2 aside from %3, before the edge of a step rather than with its end on it").arg(name).arg(most, 0, 'f', 3).arg(framesSaid(frames));
            }
            // Up a wall there is no way but straight up it.
            QVector<int> leaps;
            for (size_t f = 1; f < walker.raise.size(); ++f)
                if (walker.doing[f] == Walker::Goes && walker.doing[f - 1] == Walker::Goes && std::abs(walker.raise[f] - walker.raise[f - 1]) > 0.25 * double(walker.size)
                    && std::abs(walker.raise[f] - walker.raise[f - 1]) > 1.5 * double((walker.places[f] - walker.places[f - 1]).length()))
                    leaps << m_first + int(f);
            if (!leaps.isEmpty())
                trouble << QString("%1 slides along the ground and comes to a wall or a drop at %2, where it leaps: lift it over that with a key").arg(name, framesSaid(leaps));
            if (m_op.value("tilt").toBool() && walker.rolls)
                said << QString("%1 turns over as it goes, so it isn't tilted").arg(name);
        }
        for (const QString &one : std::as_const(m_lifted))
            if (!one.isEmpty())
                said << one;
        tellSteps(&said, &trouble);
        for (int id : std::as_const(m_twice))
            trouble << QString("%1 was put on the ground with that before, and what it did until then is no longer remembered: if its keys are still those, it is raised twice now")
                           .arg(nameOf(m_run.object(id)));
        for (const QString &one : std::as_const(m_trouble))
            trouble << one;
        if (!said.isEmpty())
            m_outcome->extra.insert("said", said);
        if (!trouble.isEmpty())
            m_outcome->extra.insert("trouble", trouble);
    }

    Run &m_run;
    const QJsonObject &m_op;
    Outcome *m_outcome;
    QString *m_error;
    QVector<int> m_ids, m_body, m_on;
    QHash<int, QVector<int>> m_feet; // What stands for each body.
    // Of the last time: the bodies, those that aren't any more, and what is done with it as it was then.
    QVector<int> m_had, m_left, m_joined, m_apart, m_twice;
    QSet<QString> m_gone;
    QVector<int> m_named, m_unseen; // Of the ground, those that weren't swept in, and which of those are hidden.
    QVector<SceneObject> m_scene; // With the ground taken away, and then as it is written.
    std::vector<bool> m_carried;  // By a parent that moves.
    std::vector<Leg> m_legs;
    std::vector<Walker> m_walkers;
    std::vector<QHash<int, Pose>> m_poses; // By frame and row, of those that matter.
    std::optional<MovingGround> m_ground;
    bool m_groundMoves = false, m_again = false;
    int m_first = 1;
    double m_level = 0;
    QStringList m_trouble;
    std::vector<Walk> m_walks;
    QHash<int, std::vector<StepMove>> m_stepped; // By body, how far it is moved along its way at each frame.
    QHash<int, V> m_ends;                 // By row, where each is at the last frame.
    QMap<int, QString> m_lifted;          // By leg, what is said of its being lifted.
    std::vector<std::vector<double>> m_firstDigs; // The same in the ground, before a foot is lifted for it.
    std::vector<std::vector<double>> m_levelDigs; // By leg and frame, how far it was in the ground before.
};

} // namespace

namespace sceneops {

// A ground, and what it was made of.
class GroundKept {
public:
    GroundKept(QVector<SceneObject> of, std::unique_ptr<Ground> made) : objects(std::move(of)), ground(std::move(made)) {}
    // What a boolean cuts by isn't in the object, so one with any is made anew.
    bool isOf(const QVector<SceneObject> &others) const {
        return std::equal(objects.cbegin(), objects.cend(), others.cbegin(), others.cend(),
                          [](const SceneObject &a, const SceneObject &b) { return a.id == b.id && a.pieces.isEmpty() && b.pieces.isEmpty() && a.posed == b.posed && a.sameContent(b); });
    }
    QVector<SceneObject> objects;
    std::unique_ptr<Ground> ground;
};

bool standOnSurface(Run &run, const QVector<int> &ids, const QVector<int> &on, bool swept, double lean, bool atFrame, bool direct, QString *error) {
    Backend &backend = run.backend;
    QSet<int> own(ids.cbegin(), ids.cend());
    own += backend.descendantsOf(own);
    QVector<SceneObject> under;
    QVector<int> hidden;
    for (int id : on) {
        if (!swept && own.contains(id)) {
            *error = QString("onSurface: %1 is what is to stand on it, or hangs from that").arg(nameOf(run.object(id)));
            return false;
        }
        if (own.contains(id) || !run.object(id).hasMesh())
            continue;
        // What isn't drawn is no ground, unless it was named by itself.
        if (swept && !run.shownObject(id).visible)
            hidden << id;
        else
            under << run.shownObject(id);
    }
    if (under.isEmpty() && !hidden.isEmpty()) {
        *error = QString("onSurface: all that has a surface in the collection is hidden, and what isn't drawn is no ground. To use %1 all the same, name it by itself").arg(nameOf(run.object(hidden.first())));
        return false;
    }
    if (!swept && !under.isEmpty() && !under.first().visible)
        if (const QString said = hiddenGround(nameOf(under.first())); !run.said.contains(said))
            run.said << said;
    if (under.isEmpty()) {
        *error = QString("onSurface: %1").arg(!swept ? QString("%1 is %2, which has no surface to stand on").arg(nameOf(run.object(on.first())), kindOf(run.object(on.first())))
                                                             : QString("nothing in the collection has a surface to stand on"));
        return false;
    }
    if (!run.ground || !run.ground->isOf(under)) {
        QVector<int> rows;
        for (int row = 0; row < under.size(); ++row)
            rows << row;
        run.ground = std::make_shared<GroundKept>(under, std::make_unique<Ground>(under, rows));
    }
    const Ground &ground = *run.ground->ground;
    QStringList nothing;
    for (int id : ids) {
        const auto placed = [&](int which) { return atFrame ? run.shownObject(which) : run.object(which); };
        const SceneObject object = placed(id);
        QVector<V> points = pointsOver(object);
        for (int child : backend.descendantsOf({id}))
            if (run.shownObject(child).visible)
                points << pointsOver(placed(child));
        if (points.isEmpty()) {
            *error = QString("%1 has an empty mesh, so it has no bottom to stand on").arg(nameOf(object));
            return false;
        }
        // What it stands on: its lowest points along the way that is up for it, which
        // leans already when this is done again.
        const QQuaternion turned = QQuaternion::fromEulerAngles(object.rotation);
        V up;
        for (const V &axis : {V(1, 0, 0), V(0, 1, 0), V(0, 0, 1)})
            if (const V way = turned.rotatedVector(axis); std::abs(way.y()) > std::abs(up.y()) + 1e-4f)
                up = way.y() < 0 ? -way : way;
        if (lean <= 0)
            up = V(0, 1, 0);
        const auto soleAlong = [&](const V &way) {
            double low = std::numeric_limits<double>::infinity(), high = -low;
            for (const V &p : std::as_const(points))
                low = std::min(low, double(V::dotProduct(p, way))), high = std::max(high, double(V::dotProduct(p, way)));
            QVector<V> sole;
            for (const V &p : std::as_const(points))
                if (double(V::dotProduct(p, way)) <= low + 0.02 * (high - low))
                    sole << p;
            return sole;
        };
        QVector<V> sole = soleAlong(up);
        const GroundSlope slope = slopeUnder(ground, sole);
        if (slope.found == 0) {
            nothing << nameOf(object);
            continue;
        }
        V position = object.position, rotation = object.rotation;
        if (lean > 0) {
            const QQuaternion turn = QQuaternion::rotationTo(up, slope.turn(lean).rotatedVector(V(0, 1, 0)));
            V middle;
            for (const V &p : std::as_const(sole))
                middle += p / float(sole.size());
            // About where it stands, so that it does so where it was put.
            for (V &p : sole)
                p = middle + turn.rotatedVector(p - middle);
            position = middle + turn.rotatedVector(position - middle);
            if (V::dotProduct(turn.rotatedVector(up), up) < 0.9999999f)
                rotation = nearestSameTurn((turn * turned).normalized().toEulerAngles(), rotation);
        }
        // So far down that nothing of it hangs over the ground; on an edge that would
        // have it go into the upper side, so there it stands on that.
        double least = std::numeric_limits<double>::infinity(), most = -least;
        for (const V &p : std::as_const(sole))
            if (const Ground::Spot spot = ground.at(p.x(), p.z()); spot.found()) {
                least = std::min(least, spot.height - double(p.y()));
                most = std::max(most, spot.height - double(p.y()));
            }
        if (!std::isfinite(least)) {
            nothing << nameOf(object);
            continue;
        }
        position.setY(float(std::round((double(position.y()) + (slope.edge ? most : least)) * 1e6) / 1e6));
        if (direct) {
            backend.setRestValue(id, "position", position);
            if (lean > 0)
                backend.setRestValue(id, "rotation", rotation);
        } else {
            backend.setTransform(id, position, rotation, object.scale);
        }
    }
    if (nothing.isEmpty())
        return true;
    const qsizetype more = nothing.size() - 20;
    *error = QString("onSurface: there is no ground under %1%2").arg(nothing.mid(0, 20).join(", "), more > 0 ? QString(" and %1 more").arg(more) : QString());
    return false;
}

bool applyGround(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    return Grounding(run, op, outcome, error).apply(ids);
}

} // namespace sceneops
