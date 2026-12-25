#include "reach.h"

#include <QtMath>
#include <algorithm>
#include <cmath>

#include "picking.h"
#include "backend.h"
#include "shownscene.h"

namespace {

// The part of a vector across a line, and not along it.
QVector3D across(const QVector3D &v, const QVector3D &line) { return v - line * QVector3D::dotProduct(v, line); }

QQuaternion about(const QVector3D &axis, double radians) { return QQuaternion::fromAxisAndAngle(axis, float(qRadiansToDegrees(radians))); }

// How far one direction is turned from another about a line, in radians.
double angleAbout(const QVector3D &line, const QVector3D &from, const QVector3D &to) {
    return std::atan2(QVector3D::dotProduct(line, QVector3D::crossProduct(from, to)), QVector3D::dotProduct(from, to));
}

// The way a limb bends: from the line between its ends to its joint furthest from it.
// Null for one that is as good as straight.
QVector3D bendOf(const QVector<QVector3D> &joints) {
    double length = 0;
    for (qsizetype i = 1; i < joints.size(); ++i)
        length += (joints[i] - joints[i - 1]).length();
    const QVector3D line = (joints.last() - joints.first()).normalized();
    QVector3D most;
    for (qsizetype i = 1; i + 1 < joints.size(); ++i)
        if (const QVector3D off = across(joints[i] - joints.first(), line); off.lengthSquared() > most.lengthSquared())
            most = off;
    return most.length() > 1e-3 * length ? most.normalized() : QVector3D();
}

double cosine(double value) { return std::acos(std::clamp(value, -1.0, 1.0)); }

// Two bones: the angles of a triangle whose sides are known. in is the axis the
// limb's plane turns about, from the line to the bend.
QVector<QQuaternion> foldTwo(const QVector<QVector3D> &joints, const QVector3D &line, const QVector3D &bend, double wanted) {
    const QVector3D first = joints[1] - joints[0], second = joints[2] - joints[1];
    const double a = first.length(), b = second.length();
    const QVector3D in = QVector3D::crossProduct(line, bend);
    const double off = wanted > 1e-9 ? cosine((a * a + wanted * wanted - b * b) / (2 * a * wanted)) : M_PI / 2;
    const QVector3D knee = line * float(a * std::cos(off)) + bend * float(a * std::sin(off));
    const QVector3D end = line * float(wanted) - knee;
    return {about(in, angleAbout(in, first, knee)), about(in, angleAbout(in, second, end))};
}

// More: every joint is bent by as many times more or less as brings the ends that
// far apart, so that a tail or a spine curls all along itself and keeps its
// character. A straight one curls evenly.
QVector<QQuaternion> curl(const QVector<QVector3D> &joints, const QVector3D &in, bool straight, double wanted) {
    const qsizetype count = joints.size() - 1;
    QVector<QVector3D> ways(count), axes(count, in);
    QVector<double> bends(count, 0);
    double most = 0;
    for (qsizetype i = 0; i < count; ++i)
        ways[i] = joints[i + 1] - joints[i];
    for (qsizetype i = 1; i < count; ++i) {
        const QVector3D axis = QVector3D::crossProduct(ways[i - 1], ways[i]).normalized();
        if (straight || axis.isNull()) {
            bends[i] = straight ? 0.02 : 0;
        } else {
            axes[i] = axis;
            bends[i] = angleAbout(axis, ways[i - 1], ways[i]);
        }
        most = std::max(most, bends[i]);
    }
    QVector<QQuaternion> turns(count);
    const auto apart = [&](double more) {
        QVector3D end;
        QQuaternion turn;
        for (qsizetype i = 0; i < count; ++i) {
            turn = turn * about(axes[i], more * bends[i]);
            turns[i] = turn;
            end += turn.rotatedVector(ways[i]);
        }
        return double(end.length());
    };
    if (most <= 0)
        return turns;
    // Straightened, a limb is at its longest; curled from there, the first time it is
    // short enough is the one that is wanted. No joint closes on itself.
    const double tightest = std::max(0.0, qDegreesToRadians(170.0) / most - 1), step = qDegreesToRadians(2.0) / most;
    double loose = straight ? 0 : -1, tight = loose;
    while (tight < tightest && apart(tight) > wanted) {
        loose = tight;
        tight = std::min(tight + step, tightest);
    }
    for (int i = 0; i < 40; ++i) {
        const double middle = (loose + tight) / 2;
        (apart(middle) > wanted ? loose : tight) = middle;
    }
    apart(tight);
    return turns;
}

// Where the joints are with their bones turned so.
QVector<QVector3D> placed(const QVector<QVector3D> &joints, const QVector<QQuaternion> &turns, double longer) {
    QVector<QVector3D> now{joints.first()};
    for (qsizetype i = 0; i < turns.size(); ++i)
        now << now.last() + turns[i].rotatedVector(joints[i + 1] - joints[i]) * float(longer);
    return now;
}

// What curling can't do, as where one joint has all the bend: the joints drawn to
// the place and back to the start in turns (FABRIK).
void draw(const QVector<QVector3D> &joints, QVector<QQuaternion> *turns, const QVector3D &goal, double total) {
    QVector<QVector3D> now = placed(joints, *turns, 1);
    const qsizetype last = now.size() - 1;
    if ((now[last] - goal).length() <= 1e-4 * total)
        return;
    const auto beside = [](const QVector3D &from, const QVector3D &to, float length) { return from + (to - from).normalized() * length; };
    for (int round = 0; round < 60 && (now[last] - goal).length() > 1e-5 * total; ++round) {
        now[last] = goal;
        for (qsizetype i = last - 1; i >= 0; --i)
            now[i] = beside(now[i + 1], now[i], (joints[i + 1] - joints[i]).length());
        now[0] = joints[0];
        for (qsizetype i = 1; i <= last; ++i)
            now[i] = beside(now[i - 1], now[i], (joints[i] - joints[i - 1]).length());
    }
    for (qsizetype i = 0; i < last; ++i) {
        const QVector3D was = (*turns)[i].rotatedVector(joints[i + 1] - joints[i]);
        (*turns)[i] = QQuaternion::rotationTo(was, now[i + 1] - now[i]) * (*turns)[i];
    }
}

} // namespace

bool standsStraight(const QVector<QVector3D> &joints) { return joints.size() > 2 && bendOf(joints).isNull(); }

QVector3D turnedBy(const QQuaternion &turn, const QVector3D &rotation) {
    if (turn.isIdentity())
        return rotation;
    const QVector3D first = (turn * QQuaternion::fromEulerAngles(rotation)).normalized().toEulerAngles();
    const QVector3D a = nearestTurn(first, rotation), b = nearestTurn({180 - first.x(), first.y() + 180, first.z() + 180}, rotation);
    return (b - rotation).lengthSquared() < (a - rotation).lengthSquared() ? b : a;
}

QVector<QQuaternion> reachTurns(QVector<QVector3D> *joints, const QVector3D &goal, const QVector3D &front, bool stretch, double *longer) {
    const QVector<QVector3D> was = *joints;
    const qsizetype count = was.size() - 1;
    QVector<QQuaternion> turns(count);
    *longer = 1;
    double total = 0, longest = 0;
    for (qsizetype i = 0; i < count; ++i) {
        const double length = (was[i + 1] - was[i]).length();
        total += length;
        longest = std::max(longest, length);
    }
    const QVector3D ask = goal - was.first();
    const double distance = ask.length();
    if (count < 1 || total <= 0 || distance <= 1e-9 * total || (goal - was.last()).length() <= 1e-6 * total)
        return turns;
    // One bone longer than all the others together can't come nearer than what it is longer by.
    const double wanted = std::clamp(distance, std::max(0.0, 2 * longest - total), total);
    QVector3D line = (was.last() - was.first()).normalized();
    if (line.isNull())
        line = ask.normalized();
    if (count > 1) {
        QVector3D bend = bendOf(was);
        const bool straight = bend.isNull();
        if (straight)
            bend = across(front, line).normalized();
        if (bend.isNull())
            bend = across(std::abs(line.y()) < 0.9f ? QVector3D(0, 1, 0) : QVector3D(0, 0, 1), line).normalized();
        turns = count == 2 ? foldTwo(was, line, bend, wanted) : curl(was, QVector3D::crossProduct(bend, line), straight, wanted);
    }
    // Then the whole limb is swung over, the shortest way.
    const QVector3D end = placed(was, turns, 1).last() - was.first();
    const QQuaternion swing = QQuaternion::rotationTo(end.isNull() ? line : end, ask);
    for (QQuaternion &turn : turns)
        turn = swing * turn;
    if (count > 2)
        draw(was, &turns, was.first() + ask.normalized() * float(wanted), total);
    if (stretch && distance > total)
        *longer = distance / total;
    *joints = placed(was, turns, *longer);
    return turns;
}

void applyReach(const QVector<RigNode> &nodes, int row, const QVector<Pose> &rests, const Pose &own, QVector<Pose> *poses) {
    const RigNode &node = nodes[row];
    if (node.target < 0 || node.limb.isEmpty())
        return;
    const RigReach &reach = node.rig->reach;
    const auto as = [](const Pose &pose) {
        SceneObject object;
        object.position = pose.position;
        object.rotation = pose.rotation;
        object.scale = pose.scale;
        return object;
    };
    const auto same = [&](int one) {
        const Pose &a = rests[one], &b = (*poses)[one];
        return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
    };
    // With nothing moved since rest there is nothing to do, to the last digit.
    if (own.position == rests[row].position && own.rotation == rests[row].rotation && same(row) && same(node.target)
        && (node.pole < 0 || same(node.pole)) && std::all_of(node.limb.cbegin(), node.limb.cend(), same))
        return;

    const SceneObject ridden = carried(as(own), as(rests[node.target]), as((*poses)[node.target]));
    // The limb ends where the end stands on it at rest, whatever keys the end has.
    const int lower = node.limb.last();
    const auto jointsOf = [&](const QVector<Pose> &all) {
        QVector<QVector3D> joints;
        for (int bone : node.limb)
            joints << all[bone].position;
        joints << carried(as(rests[row]), as(rests[lower]), as(all[lower])).position;
        return joints;
    };
    QVector<QVector3D> joints = jointsOf(*poses);
    const QVector<QVector3D> was = joints;
    const QVector3D start = was.first(), goal = ridden.position;
    const int upper = node.limb.first();
    QVector3D front = QQuaternion::fromEulerAngles((*poses)[upper].rotation).rotatedVector({0, 0, 1});
    if (node.pole >= 0)
        front = (*poses)[node.pole].position - start;
    double longer = 1;
    QVector<QQuaternion> turns = reachTurns(&joints, goal, front, reach.stretch, &longer);

    const QVector3D line = (joints.last() - start).normalized();
    if (node.pole >= 0 && node.limb.size() > 1 && !line.isNull()) {
        // The bend is followed through the turns rather than measured
        // after them, as a limb stretched out straight has none to measure.
        const QVector<QVector3D> rest = jointsOf(rests);
        const QVector3D restLine = (rest.last() - rest.first()).normalized(), restBend = bendOf(rest);
        const QVector3D restPole = across(rests[node.pole].position - rest.first(), restLine), pole = across(front, line);
        const double held = restBend.isNull() || restPole.isNull() ? 0 : angleAbout(restLine, restPole, restBend);
        const QVector3D wasLine = (was.last() - start).normalized();
        QVector3D bend = bendOf(was);
        if (bend.isNull())
            bend = across(front, wasLine).normalized();
        bend = across(QQuaternion::rotationTo(wasLine, line).rotatedVector(bend), line);
        if (const QVector3D measured = bendOf(joints); !measured.isNull())
            bend = measured;
        if (pole.length() > 1e-6f && !bend.isNull()) {
            const QQuaternion twist = about(line, angleAbout(line, bend, pole) + held);
            for (QQuaternion &turn : turns)
                turn = twist * turn;
            for (QVector3D &joint : joints)
                joint = start + twist.rotatedVector(joint - start);
        }
    }

    for (qsizetype i = 0; i < node.limb.size(); ++i) {
        Pose &pose = (*poses)[node.limb[i]];
        pose.position = joints[i];
        pose.rotation = turnedBy(turns[i], pose.rotation);
        pose.scale.setY(pose.scale.y() * float(longer));
    }
    Pose &pose = (*poses)[row];
    // To the last digit where it was asked to be, so that a planted foot
    // doesn't tremble.
    pose.position = (joints.last() - goal).length() <= 1e-3f * (goal - start).length() ? goal : joints.last();
    pose.rotation = reach.turn ? ridden.rotation : turnedBy(turns.last(), pose.rotation);
}
