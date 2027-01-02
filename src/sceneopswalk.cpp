#include "sceneopsparts.h"

#include <QtMath>
#include <algorithm>
#include <cmath>

#include "ground.h"
#include "picking.h"
#include "rig.h"
#include "shownscene.h"

// The walk operation: keys for what the feet of a character reach for, and for the body
// over them, so that it goes along a way on level ground. What it makes is what an agent
// would key by hand: two keys where a foot stands, one in the middle of its swing, and a
// body that goes evenly and is as low as its legs need. The ground operation takes over
// from there.

using namespace sceneops;
using V = QVector3D;

namespace {

struct Foot {
    int row = -1, end = -1; // What it reaches for, and the bone that does.
    QVector<int> starts;    // The uppermost bones of its legs; most have one.
    double length = 0;      // Of the leg.
    V rest;                 // From the middle of the body, seen from above, with what is ahead along +Z.
    double phase = 0;       // When in a round it is set down.
    double rolls = 0;       // How far its heel has come up as it is lifted, in degrees.
    struct Stand {
        double from, to, along; // Frames since the walk began, and how far along the body is over it.
    };
    std::vector<Stand> stands;
    QVector<Track> tracks; // Of what it reaches for, from the walk's first frame as 0.
};

QQuaternion heading(double degrees) { return QQuaternion::fromAxisAndAngle(0, 1, 0, float(degrees)); }

class Walking {
public:
    Walking(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) : m_run(run), m_op(op), m_outcome(outcome), m_error(error) {}

    bool apply(int id) {
        m_row = m_run.rowOf(id);
        m_from = m_op.contains("frame") ? m_op.value("frame").toInt() : m_run.backend.timing().first;
        m_shown = shownPoses(scene(), m_from);
        if (!findFeet() || !check() || !findWay())
            return false;
        setPace();
        // Before any step is taken, as there may be no end of them.
        if (m_from + m_last > Timing::maxFrame)
            return tooLong(m_from + m_last);
        takeSteps();
        for (Foot &foot : m_feet)
            keyFoot(&foot);
        keyBody();
        return write();
    }

private:
    bool fail(const QString &why) {
        *m_error = why;
        return false;
    }
    bool tooLong(double end) {
        return fail(QString("the walk would end at frame %1, and %2 is the last there is: walk faster, or not so far").arg(end, 0, 'f', 0).arg(Timing::maxFrame));
    }
    const QVector<SceneObject> &scene() const { return m_run.stored(); }
    const SceneObject &body() const { return scene()[m_row]; }

    // What the lowest limbs under the body reach for. A hand that reaches is higher up.
    bool findFeet() {
        const QVector<RigNode> nodes = rigNodes(scene());
        const QVector<int> parents = parentRows(scene());
        double lowest = std::numeric_limits<double>::infinity(), longest = 0;
        for (int row = 0; row < scene().size(); ++row) {
            const RigNode &node = nodes[row];
            if (node.target < 0 || node.limb.isEmpty())
                continue;
            int up = node.limb.first();
            for (int steps = 0; up >= 0 && up != m_row && steps < scene().size(); ++steps)
                up = parents[up];
            if (up != m_row)
                continue;
            double length = 0;
            for (qsizetype i = 0; i < node.limb.size(); ++i)
                length += double((scene()[i + 1 < node.limb.size() ? node.limb[i + 1] : row].position - scene()[node.limb[i]].position).length());
            const auto same = std::find_if(m_feet.begin(), m_feet.end(), [&](const Foot &foot) { return foot.row == node.target; });
            Foot &foot = same == m_feet.end() ? m_feet.emplace_back() : *same;
            foot.row = node.target, foot.end = row, foot.length = std::max(foot.length, length);
            foot.starts << node.limb.first();
            lowest = std::min(lowest, double(scene()[row].position.y())), longest = std::max(longest, length);
        }
        m_feet.erase(std::remove_if(m_feet.begin(), m_feet.end(), [&](const Foot &foot) { return double(scene()[foot.end].position.y()) > lowest + 0.3 * longest; }), m_feet.end());
        if (m_feet.size() < 2)
            return fail(QString("%1 has %2 under it that reaches for something, and a walk takes two feet or more: give each foot an object to go with by reach, and name "
                                "the bone that carries the legs (omablend guide characters)").arg(nameOf(body()), m_feet.empty() ? "no foot" : "one foot"));
        for (const Foot &foot : m_feet)
            m_middle += scene()[foot.starts.first()].position / float(m_feet.size());
        m_middle.setY(0);
        findFacing(parents);
        for (Foot &foot : m_feet) {
            foot.rest = heading(-m_facing).rotatedVector(scene()[foot.row].position - m_middle);
            m_high += double(scene()[foot.starts.first()].position.y() - scene()[foot.end].position.y()) / double(m_feet.size());
        }
        if (!(m_high > 0.05 * longest))
            return fail(QString("the legs of %1 lie flat, or go up from the feet: a walk takes a figure that stands, with its feet under it").arg(nameOf(body())));
        return true;
    }

    // Which way it faces at rest: as is said, or as its toes point, one side's with the other's.
    // Of four legs or more whose feet point nowhere, along the way they stand in, with what is
    // highest in front.
    void findFacing(const QVector<int> &parents) {
        if (m_op.contains("facing")) {
            m_facing = m_op.value("facing").toDouble();
            return;
        }
        V toes, low(1e9f, 0, 1e9f), high(-1e9f, 0, -1e9f);
        for (const Foot &foot : m_feet) {
            const SceneObject &bone = scene()[foot.end];
            if (bone.isBone())
                toes += QQuaternion::fromEulerAngles(bone.rotation).rotatedVector(V(0, 1, 0)) / float(m_feet.size());
            const V at = scene()[foot.row].position;
            low = V(std::min(low.x(), at.x()), 0, std::min(low.z(), at.z())), high = V(std::max(high.x(), at.x()), 0, std::max(high.z(), at.z()));
        }
        // To a quarter turn, as feet that point a little aside don't have it walk so.
        if (std::hypot(toes.x(), toes.z()) > 0.5f) {
            m_facing = 90 * std::round(qRadiansToDegrees(std::atan2(double(toes.x()), double(toes.z()))) / 90);
            return;
        }
        if (m_feet.size() < 4 || high.x() - low.x() < 1.3f * (high.z() - low.z()))
            return;
        float top = -std::numeric_limits<float>::infinity(), ahead = 0;
        for (int row = 0; row < scene().size(); ++row) {
            int up = row;
            for (int steps = 0; up >= 0 && up != m_row && steps < scene().size(); ++steps)
                up = parents[up];
            const SceneObject &object = scene()[row];
            if (up != m_row || !object.isBone())
                continue;
            const V tip = object.position + QQuaternion::fromEulerAngles(object.rotation).rotatedVector(V(0, object.length, 0));
            if (tip.y() > top)
                top = tip.y(), ahead = tip.x() - m_middle.x();
        }
        m_facing = ahead < 0 ? -90 : 90;
        m_said << QString("%1 is taken to face %2X by how its legs stand: \"facing\" says otherwise, in degrees from +Z towards +X").arg(nameOf(body()), ahead < 0 ? "-" : "+");
    }

    bool check() {
        if (const QString gait = m_op.value("gait").toString("walk"); gait != "walk" && gait != "trot")
            return fail(QString("gait is \"walk\" or \"trot\", not \"%1\"").arg(gait));
        const QVector<bool> moves = animatedRows(scene());
        const QVector<int> parents = parentRows(scene());
        QVector<int> rows{m_row};
        for (const Foot &foot : m_feet)
            rows << foot.row;
        for (int row : std::as_const(rows)) {
            const SceneObject &object = scene()[row];
            for (const Channel channel : {Channel::Position, Channel::Rotation})
                if (const QString why = keyRefused(object, channel); !why.isEmpty())
                    return fail(why);
            if (object.rig.aim.isSet() || object.rig.reach.isSet())
                return fail(QString("%1 %2 another, so it can't be given a walk of its own").arg(nameOf(object), object.rig.aim.isSet() ? "aims at" : "reaches for"));
            for (int up = parents[row], steps = 0; up >= 0 && steps < scene().size(); up = parents[up], ++steps)
                if (moves[up] || rows.contains(up))
                    return fail(QString("%1 hangs from %2, which goes along: unparent it, as a foot has to stay where it stands").arg(nameOf(object), nameOf(scene()[up])));
            // What was raised by the ground can't be gone on from on the level.
            if (object.ground.isSet())
                for (const Track &track : object.tracks)
                    if (!track.keys.isEmpty() && track.keys.first().frame < m_from)
                        return fail(QString("%1 is on the ground before frame %2 already: take that away with ground and \"undo\": true, walk on, and put all of it on the ground").arg(nameOf(object)).arg(m_from));
        }
        return true;
    }

    bool findWay() {
        if (m_op.contains("path") == m_op.contains("points"))
            return fail("give path, a curve to walk along, or points, the places to walk to");
        Curve way;
        if (m_op.contains("path")) {
            const int path = m_run.resolve(m_op.value("path"), "path", m_error);
            if (path < 0)
                return false;
            const SceneObject &object = m_run.object(path);
            if (!object.mesh.curve)
                return fail(QString("path: %1 is no curve; make one with the curve operation").arg(nameOf(object)));
            way = *object.mesh.curve;
            const QMatrix4x4 place = objectTransform(object);
            for (CurvePoint &point : way.points)
                point.at = place.map(point.at), point.in = place.mapVector(point.in), point.out = place.mapVector(point.out);
        } else {
            // From where it stands, the way it faces.
            const QQuaternion turned = QQuaternion::fromEulerAngles(m_shown[m_row].rotation) * QQuaternion::fromEulerAngles(body().rotation).inverted();
            const V ahead = (turned * heading(m_facing)).rotatedVector(V(0, 0, 1)), at = m_shown[m_row].position + turned.rotatedVector(m_middle - body().position);
            CurvePoint first;
            first.at = V(at.x(), 0, at.z());
            way.points << first;
            for (const QJsonValue &one : m_op.value("points").toArray()) {
                CurvePoint point;
                point.at = V(float(one[0].toDouble()), 0, float(one[1].toDouble()));
                if (point.at != way.points.last().at)
                    way.points << point;
            }
            if (way.points.size() > 1) {
                // What is behind it can't be walked to without turning round first.
                const V on = way.points[1].at - way.points[0].at, level = V(ahead.x(), 0, ahead.z()).normalized();
                if (V::dotProduct(on.normalized(), level) > -0.5f) {
                    way.points[0].handles = CurvePoint::Free;
                    way.points[0].out = level * (on.length() / 3), way.points[0].in = -way.points[0].out;
                } else {
                    m_said << QString("%1 faces away from where it walks first, and is turned round at frame %2 at once: a point beside it has it walk round").arg(nameOf(body())).arg(m_from);
                }
            }
        }
        for (CurvePoint &point : way.points)
            point.at.setY(0), point.in.setY(0), point.out.setY(0);
        m_way.emplace(way, V(1, 1, 1));
        if (m_way->length() < 0.1 * m_high)
            return fail("the way is too short for a step");
        // As many times round as it has gone by then, so that it doesn't spin back.
        V place;
        double turned = 0;
        placeAt(0, &place, &turned);
        const double off = double(m_shown[m_row].rotation.y() - body().rotation.y()) + m_facing - turned;
        m_turns = 360 * std::round(off / 360);
        // And from just the way it faces, as the first piece of a bend is a little off that.
        if (std::abs(off - m_turns) < 10)
            m_first = off - m_turns;
        return true;
    }

    // Which foot goes when, how long a round of them takes and how far it goes: as an
    // animal of that size does, by how high its legs are.
    void setPace() {
        QVector<double> rows; // From the hindmost feet to the foremost.
        for (const Foot &foot : m_feet)
            if (std::none_of(rows.cbegin(), rows.cend(), [&](double row) { return std::abs(row - double(foot.rest.z())) < 0.25 * m_high; }))
                rows << double(foot.rest.z());
        std::sort(rows.begin(), rows.end());
        const bool trots = m_op.value("gait").toString() == "trot", two = rows.size() == 1, four = rows.size() == 2;
        for (Foot &foot : m_feet) {
            const auto nearest = std::min_element(rows.cbegin(), rows.cend(), [&](double a, double b) { return std::abs(a - double(foot.rest.z())) < std::abs(b - double(foot.rest.z())); });
            const int row = int(nearest - rows.cbegin()), right = foot.rest.x() < 0;
            // Four walk one foot after the other, each forefoot after the hind foot of its
            // side; they trot, and six walk, with every other foot at once.
            foot.phase = four && !trots ? 0.25 * row + 0.5 * right : 0.5 * ((row + right) % 2);
            const V turned = scene()[foot.row].rotation;
            const double aside = qDegreesToRadians(m_facing - double(turned.y()));
            if (scene()[foot.end].rig.reach.turn && (std::abs(std::sin(aside)) < 1e-3 || (std::abs(std::cos(aside)) < 1e-3 && std::abs(turned.x()) < 1e-3f))) {
                // It rolls about what it reaches for, where that is under its toes.
                const SceneObject &bone = scene()[foot.end];
                const V tip = (heading(-m_facing) * QQuaternion::fromEulerAngles(bone.rotation)).rotatedVector(V(0, bone.length, 0));
                const double before = double(heading(-m_facing).rotatedVector(bone.position - scene()[foot.row].position).z() + tip.z());
                foot.rolls = tip.z() > 0 && before < 0.3 * double(tip.z()) ? (two ? 25 : 15) : 0;
            }
        }
        m_stands = two ? (trots ? 0.45 : 0.6) : four ? (trots ? 0.5 : 0.62) : 0.55;
        const double usual = (trots ? 0.9 : two ? 0.45 : four ? 0.4 : 0.3) * std::sqrt(9.81 * m_high);
        const double far = (two ? (trots ? 2.0 : 1.6) : four ? (trots ? 1.5 : 1.4) : 1.1) * m_high;
        double speed = m_op.value("speed").toDouble(), stride = m_op.value("stride").toDouble();
        // Faster is done by longer steps and quicker ones, as much of each, but shorter
        // steps are as quick as others.
        if (stride <= 0)
            stride = std::min(far * std::sqrt(speed > 0 ? speed / usual : 1), 1.1 * m_high / m_stands);
        if (speed <= 0)
            speed = usual * stride / far;
        const int fps = m_run.backend.timing().fps;
        m_round = std::max(4.0, stride / speed * fps);
        m_speed = stride / m_round;
        m_ramp = m_round / 2;
        m_last = m_way->length() / m_speed + m_ramp;
    }

    // How far along the body is: evenly, but for getting going and coming to a stop.
    double alongAt(double frame) const {
        const double f = std::clamp(frame, 0.0, m_last), ramp = std::min(m_ramp, m_last / 2), full = m_way->length() / (m_last - ramp);
        if (f < ramp)
            return full * f * f / (2 * ramp);
        if (f > m_last - ramp)
            return m_way->length() - full * (m_last - f) * (m_last - f) / (2 * ramp);
        return full * (f - ramp / 2);
    }

    // Where the middle of the body is there, and how far it has turned. As it is as long as
    // it is, it turns into a bend before it is there.
    void placeAt(double along, V *place, double *turned) const {
        double before = 0, after = 0, pitch = 0;
        V aside;
        const double some = std::max(0.0, std::min({0.25 * m_high, along, m_way->length() - along}));
        m_way->at(along - some, &aside, &before, &pitch);
        m_way->at(along + some, &aside, &after, &pitch);
        double here = 0;
        // A way that is closed begins again at its end, a turn back.
        m_way->at(std::min(along, m_way->length() * (1 - 1e-6)), place, &here, &pitch);
        *turned = m_turns + m_first * std::max(0.0, 1 - along / m_high) + here + (std::remainder(before - here, 360) + std::remainder(after - here, 360)) / 3;
    }

    Pose footAt(const Foot &foot, double along, double high, double steep) const {
        V place;
        double turned = 0;
        placeAt(along, &place, &turned);
        const SceneObject &object = scene()[foot.row];
        Pose pose = restPose(object);
        pose.position = place + heading(turned).rotatedVector(foot.rest) + V(0, float(high), 0);
        // Heel up, and then round with the way: added to the angles it has, as a bone that
        // lies along the ground can say one turn by many.
        const double aside = qDegreesToRadians(m_facing - double(object.rotation.y()));
        pose.rotation = object.rotation + V(float(steep * std::cos(aside)), float(turned - m_facing), float(-steep * std::sin(aside)));
        return pose;
    }

    void takeSteps() {
        for (Foot &foot : m_feet)
            for (int k = -2; foot.stands.empty() || foot.stands.back().along < m_way->length(); ++k) {
                // None has left the ground before the walk begins: the first to go has all its swing ahead.
                const double from = (k + foot.phase) * m_round, to = std::max(0.0, from + m_stands * m_round);
                // It stands where it is until it first goes on, and ends beside the others.
                const double along = from <= 0 ? 0 : to >= m_last ? m_way->length() : alongAt((from + to) / 2);
                if (!foot.stands.empty() && along <= foot.stands.back().along)
                    foot.stands.back().to = to;
                else
                    foot.stands.push_back({std::max(0.0, from), to, along});
                m_end = std::max({m_end, m_last, foot.stands.back().from});
            }
        // On more than two legs the body comes up to where it stands once the last foot is down:
        // a leg that is put down as it gets straight snaps.
        m_settles = m_feet.size() > 2 ? std::round(m_round / 12) : 0;
        m_end = std::ceil(m_end + m_settles);
    }

    // Two keys where it stands, and one between as its heel begins to come up, and three
    // as it swings, or one where there is no time for more.
    void keyFoot(Foot *foot) const {
        int last = -1;
        const auto add = [&](double frame, double along, double high, double steep) {
            const int f = int(std::lround(frame));
            if (f <= last)
                return;
            last = f;
            const Pose pose = footAt(*foot, along, high, steep);
            setKey(&foot->tracks, Channel::Position, f, pose.position, Ease::Through);
            setKey(&foot->tracks, Channel::Rotation, f, pose.rotation, Ease::Through);
        };
        for (size_t i = 0; i < foot->stands.size(); ++i) {
            const Foot::Stand &stand = foot->stands[i];
            add(stand.from, stand.along, 0, 0);
            if (i + 1 == foot->stands.size()) {
                add(m_end, stand.along, 0, 0);
                break;
            }
            const Foot::Stand &next = foot->stands[i + 1];
            // Less where it stands for a shorter time, as when it sets off.
            const double rolls = foot->rolls * std::min(1.0, (stand.to - stand.from) / (m_stands * m_round));
            if (rolls > 0)
                add(stand.from + 0.6 * (stand.to - stand.from), stand.along, 0, 0);
            add(stand.to, stand.along, 0, rolls);
            // It goes up before it goes on, and is over its place before it comes down: a foot that
            // does both at once drags along the ground as it leaves it and as it lands.
            const double swing = next.from - stand.to, far = next.along - stand.along;
            // As long to go up and to come down in a shorter swing, such as the first, as in any other.
            const double rises = std::min(swing / 3, std::max(0.2 * swing, 0.2 * (1 - m_stands) * m_round));
            // A frame after it stood it is clear of the ground already, and right over where it was.
            // On two legs it rolls off its toes instead.
            const bool lifts = swing >= 8 && m_feet.size() > 2;
            if (lifts)
                add(std::lround(stand.to) + 1, stand.along, 0.02 * m_high, rolls);
            if (swing >= 8)
                add(stand.to + rises, stand.along + 0.04 * far, 0.08 * m_high, 0.9 * rolls);
            add((stand.to + next.from) / 2, (stand.along + next.along) / 2, 0.12 * m_high, 0.5 * rolls);
            if (swing >= 8)
                add(next.from - rises, next.along - 0.04 * far, 0.08 * m_high, 0.1 * rolls);
            if (lifts)
                add(std::lround(next.from) - 1, next.along, 0.02 * m_high, 0);
        }
    }

    Pose bodyAt(double frame, double low) const {
        V place;
        double turned = 0;
        placeAt(alongAt(frame), &place, &turned);
        Pose pose = restPose(body());
        pose.position = place + heading(turned - m_facing).rotatedVector(pose.position - m_middle) - V(0, float(low), 0);
        pose.rotation = body().rotation + V(0, float(turned - m_facing), 0);
        return pose;
    }

    // The body goes along evenly, and as much lower than at rest as its legs need.
    void keyBody() {
        const int frames = int(m_end) + 1;
        // It begins and ends as it stands at rest, and bends its knees a little in between.
        const auto loose = [&](int f) {
            const double u = std::clamp(std::min(4 * f / m_round, (m_end - f) / (m_settles > 0 ? 2 * m_settles : m_round / 4)), 0.0, 1.0);
            return 0.02 * u * u * (3 - 2 * u);
        };
        std::vector<double> need(static_cast<size_t>(frames));
        for (int f = 0; f < frames; ++f)
            need[size_t(f)] = loose(f) * m_high;
        for (const Foot &foot : m_feet) {
            const SceneObject &target = scene()[foot.row];
            const V place = objectTransform(target).inverted().map(scene()[foot.end].position);
            for (int f = 0; f < frames; ++f) {
                SceneObject moved = target;
                valueAt(*trackFor(foot.tracks, Channel::Position), f, &moved.position);
                valueAt(*trackFor(foot.tracks, Channel::Rotation), f, &moved.rotation);
                const V end = objectTransform(moved).map(place);
                const Pose rest = restPose(body()), now = bodyAt(f, 0);
                const QQuaternion turn = QQuaternion::fromEulerAngles(now.rotation) * QQuaternion::fromEulerAngles(rest.rotation).inverted();
                for (int start : foot.starts) {
                    const V from = now.position + turn.rotatedVector(scene()[start].position - rest.position);
                    const double aside = std::hypot(double(end.x() - from.x()), double(end.z() - from.z())), length = (1 - loose(f)) * foot.length;
                    need[size_t(f)] = std::max(need[size_t(f)], double(from.y()) - double(end.y()) - (aside < length ? std::sqrt(length * length - aside * aside) : 0));
                }
            }
        }
        // Low in good time, and for a while, as the ground operation lowers a body.
        const int around = std::max(1, int(m_round / 12));
        std::vector<double> held(need.size()), low(need.size(), 0);
        for (int f = 0; f < frames; ++f)
            for (int g = std::max(0, f - around); g <= std::min(frames - 1, f + around); ++g)
                held[size_t(f)] = std::max(held[size_t(f)], need[size_t(g)]);
        for (int f = 0; f < frames; ++f)
            for (int g = f - around; g <= f + around; ++g)
                low[size_t(f)] += held[size_t(std::clamp(g, 0, frames - 1))] / (2 * around + 1);
        for (int f = 0; f < frames; ++f)
            low[size_t(f)] = need[size_t(f)] + (low[size_t(f)] - need[size_t(f)]) * std::min(1.0, 100 * loose(f));
        // Eight keys to a round, and what is between two of them is low enough as well.
        const int parts = std::clamp(int(std::lround(m_end / m_round * (m_round >= 16 ? 8 : 4))), 2, std::max(2, frames - 1));
        for (int round = 0; round < 8; ++round) {
            m_body.clear();
            QVector<int> keys;
            for (int k = 0; k <= parts; ++k) {
                const int f = int(std::lround(m_end * k / parts));
                const Pose pose = bodyAt(f, low[size_t(f)]);
                setKey(&m_body, Channel::Position, f, pose.position, Ease::Through);
                setKey(&m_body, Channel::Rotation, f, pose.rotation, Ease::Through);
                keys << f;
            }
            bool enough = true;
            for (int f = 0; f < frames; ++f) {
                V at;
                valueAt(*trackFor(m_body, Channel::Position), f, &at);
                const double more = double(at.y()) - (double(body().position.y()) - need[size_t(f)]);
                if (more <= 0.001 * m_high)
                    continue;
                enough = false;
                // Not where it begins and ends, which is as it stands at rest.
                for (int key : std::as_const(keys))
                    if (key != keys.first() && key != keys.last() && std::abs(key - f) <= std::max(1, int(m_end / parts)))
                        low[size_t(key)] += more;
            }
            if (enough)
                break;
        }
    }

    bool write() {
        const int end = m_from + int(m_end), id = body().id;
        if (end > Timing::maxFrame)
            return tooLong(end);
        const auto keyed = [&](int row, const QVector<Track> &made) {
            m_outcome->ids << scene()[row].id;
            m_run.backend.editRigs({scene()[row].id}, [&](SceneObject &object) {
                for (const Track &track : made) {
                    QVector<Key> kept;
                    if (const Track *had = trackFor(object.tracks, track.channel))
                        std::copy_if(had->keys.cbegin(), had->keys.cend(), std::back_inserter(kept), [&](const Key &key) { return key.frame < m_from; });
                    dropTrack(&object.tracks, track.channel);
                    for (const Key &key : std::as_const(kept))
                        setKey(&object.tracks, track.channel, key.frame, key.value, key.ease);
                    for (const Key &key : track.keys)
                        setKey(&object.tracks, track.channel, m_from + key.frame, key.value, key.ease);
                }
                object.ground = {};
                return true;
            });
        };
        keyed(m_row, m_body);
        QStringList names;
        int steps = 0;
        for (const Foot &foot : m_feet) {
            names << scene()[foot.row].name;
            steps += int(foot.stands.size()) - 1;
            keyed(foot.row, foot.tracks);
        }
        const V last = bodyAt(m_end, 0).position;
        const auto round = [](double value) { return std::round(value * 1e4) / 1e4; };
        const int fps = m_run.backend.timing().fps;
        m_outcome->extra.insert("walk", QJsonObject{{"object", m_run.object(id).name}, {"feet", QJsonArray::fromStringList(names)}, {"frames", QJsonArray{m_from, end}}, {"steps", steps},
                                                    {"length", round(m_way->length())}, {"stride", round(m_speed * m_round)}, {"speed", round(m_speed * fps)},
                                                    {"ends", QJsonArray{round(double(last.x())), round(double(last.y())), round(double(last.z()))}}});
        if (end > m_run.backend.timing().last)
            m_said << QString("The walk ends at frame %1 and the scene at %2: {\"op\": \"scene\", \"last\": %1} shows all of it").arg(end).arg(m_run.backend.timing().last);
        if (!m_said.isEmpty())
            m_outcome->extra.insert("said", QJsonArray::fromStringList(m_said));
        return true;
    }

    Run &m_run;
    const QJsonObject &m_op;
    Outcome *m_outcome;
    QString *m_error;
    int m_row = -1, m_from = 1;
    QVector<Pose> m_shown;
    std::vector<Foot> m_feet;
    V m_middle;        // Of the body over its feet, seen from above.
    double m_facing = 0; // At rest, in degrees from +Z towards +X.
    double m_high = 0; // From where a foot bends to where its leg begins.
    std::optional<RigPath> m_way;
    double m_turns = 0, m_first = 0; // Degrees added to all headings, and to the first.
    QStringList m_said;
    double m_round = 24, m_stands = 0.6, m_speed = 0, m_ramp = 0; // Frames, a share of them, and units a frame.
    double m_last = 0, m_end = 0; // When the body is there, and when all of it is over,
    double m_settles = 0;         // which is so many frames after the last foot is down.
    QVector<Track> m_body;
};

} // namespace

namespace sceneops {
bool applyWalk(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    if (ids.size() > 1) {
        *error = "walk takes one character at a time: name the bone that carries its legs";
        return false;
    }
    return Walking(run, op, outcome, error).apply(ids.first());
}
} // namespace sceneops
