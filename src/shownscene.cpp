#include "shownscene.h"

#include <QSet>
#include <algorithm>
#include <cmath>

#include "cuts.h"
#include "gltfexport.h"

Pose restPose(const SceneObject &object) {
    Pose pose;
    pose.position = object.position;
    pose.rotation = object.rotation;
    pose.scale = object.scale;
    pose.color = object.color;
    pose.metallic = object.material.metallic;
    pose.roughness = object.material.roughness;
    pose.emission = object.material.emission;
    pose.strength = object.strength;
    pose.fieldOfView = object.fieldOfView;
    pose.parallelHeight = object.parallelHeight;
    pose.focus = object.focus;
    pose.blur = object.blur;
    pose.visible = object.visible;
    pose.along = float(object.rig.along);
    return pose;
}

void setPose(SceneObject *object, const Pose &pose) {
    object->position = pose.position;
    object->rotation = pose.rotation;
    object->scale = pose.scale;
    object->color = pose.color;
    object->material.metallic = pose.metallic;
    object->material.roughness = pose.roughness;
    object->material.emission = pose.emission;
    object->strength = pose.strength;
    object->fieldOfView = pose.fieldOfView;
    object->parallelHeight = pose.parallelHeight;
    object->focus = pose.focus;
    object->blur = pose.blur;
    object->visible = pose.visible;
}

Pose ownPose(const SceneObject &object, double frame) { return posed(restPose(object), object.tracks, frame); }

bool isAnimated(const QVector<SceneObject> &objects) {
    return std::any_of(objects.cbegin(), objects.cend(), changesWithFrame);
}

QVector<AnimatedNode> animatedNodes(const QVector<SceneObject> &objects) {
    const QVector<int> parents = parentRows(objects);
    QVector<AnimatedNode> nodes;
    nodes.reserve(objects.size());
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        nodes << AnimatedNode{restPose(object), object.tracks, parents[row], object.hasScale(), object.rig, -1, -1, nullptr, object.isBone()};
    }
    if (hasRigs(objects)) {
        const QVector<RigNode> rigs = rigNodes(objects);
        for (qsizetype row = 0; row < objects.size(); ++row) {
            nodes[row].path = rigs[row].path;
            nodes[row].behind = rigs[row].behind;
            nodes[row].measured = rigs[row].measured;
            nodes[row].target = rigs[row].target;
            nodes[row].pole = rigs[row].pole;
            nodes[row].limb = rigs[row].limb;
            nodes[row].after = rigs[row].after;
            nodes[row].aimed = rigs[row].aimed;
            nodes[row].reads = rigs[row].reads;
        }
    }
    return nodes;
}

QVector<bool> animatedRows(const QVector<SceneObject> &objects) {
    QVector<bool> rows(objects.size(), false);
    if (!isAnimated(objects))
        return rows;
    // Parents first, and a path and what goes ahead before what follows: each
    // moves by itself or with one of those.
    QVector<RigNode> nodes = rigNodes(objects);
    if (nodes.first().reads) {
        // What is read may be anywhere, so each that moves tells those that go by it.
        const QVector<QVector<int>> &leans = nodes.first().reads->leans;
        QVector<QVector<int>> tells(nodes.size());
        QVector<int> moving;
        for (int row = 0; row < nodes.size(); ++row) {
            const RigNode &node = nodes[row];
            for (int other : QVector<int>{node.parent, node.path, node.behind, node.target, node.pole, node.aimed} + leans[row])
                if (other >= 0)
                    tells[other] << row;
            if (node.target >= 0)
                tells[row] += node.limb;
            if (changesWithFrame(objects[row]))
                moving << row;
        }
        while (!moving.isEmpty()) {
            const int row = moving.takeLast();
            if (rows[row])
                continue;
            rows[row] = true;
            moving += tells[row];
        }
        return rows;
    }
    for (const int row : rigOrder(&nodes)) {
        const RigNode &node = nodes[row];
        const auto moves = [&](int other) { return other >= 0 && rows[other]; };
        rows[row] = changesWithFrame(objects[row]) || moves(node.parent) || moves(node.path) || moves(node.behind) || moves(node.target)
            || moves(node.pole) || moves(node.aimed);
        // A limb moves with what its end reaches for.
        if (rows[row] && node.target >= 0)
            for (int bone : node.limb)
                rows[bone] = true;
    }
    return rows;
}

QVector<Pose> shownPoses(const QVector<SceneObject> &objects, double frame) {
    return posesAt(animatedNodes(objects), frame);
}

QVector<SceneObject> aimedAtRest(const QVector<SceneObject> &objects, double frame) {
    const auto unstored = [](const SceneObject &object) { return object.rig.aim.isSet() && !object.isBone() && !aimSettles(object); };
    if (std::none_of(objects.cbegin(), objects.cend(), unstored))
        return objects;
    QHash<int, int> rows;
    for (int row = 0; row < objects.size(); ++row)
        rows.insert(objects[row].id, row);
    QVector<SceneObject> still = objects;
    for (SceneObject &object : still)
        object.tracks.clear();
    const QVector<Pose> shown = shownPoses(still, frame);
    still = objects;
    for (int row = 0; row < objects.size(); ++row) {
        bool turns = false;
        int above = row;
        for (qsizetype steps = 0; above >= 0 && !turns && steps <= objects.size(); ++steps) {
            turns = unstored(objects[above]);
            above = rows.value(objects[above].parent, -1);
        }
        if (turns && !objects[row].isBone()) {
            still[row].position = shown[row].position;
            still[row].rotation = shown[row].rotation;
            still[row].scale = shown[row].scale;
        }
    }
    return still;
}

QVector<QPair<int, int>> cameraCuts(const QVector<SceneObject> &objects) {
    QVector<QPair<int, int>> cuts;
    for (int row = 0; row < objects.size(); ++row)
        if (const Track *track = trackFor(objects[row].tracks, Channel::Active))
            for (const Key &key : track->keys)
                cuts << QPair<int, int>(key.frame, row);
    std::sort(cuts.begin(), cuts.end());
    // Of two at once the first in the list is the one that counts.
    cuts.erase(std::unique(cuts.begin(), cuts.end(), [](const auto &a, const auto &b) { return a.first == b.first; }), cuts.end());
    return cuts;
}

int cameraAt(const QVector<SceneObject> &objects, double frame) {
    int camera = -1;
    for (const auto &[at, row] : cameraCuts(objects))
        if (at <= frame)
            camera = row;
    return camera;
}

QVector<SceneObject> shownScene(const QVector<SceneObject> &objects, double frame) { return shownScene(objects, frame, {}); }

QVector<SceneObject> shownScene(const QVector<SceneObject> &objects, double frame, const HeldPoses &held) {
    QVector<SceneObject> shown = objects;
    if (isAnimated(objects)) {
        const QVector<bool> animated = animatedRows(objects);
        RigSeen seen;
        QVector<Pose> poses = posesAt(animatedNodes(objects), frame, &seen);
        if (held.poses)
            held.poses(&poses);
        for (qsizetype row = 0; row < shown.size(); ++row)
            if (animated[row]) {
                // Its hair grows and shrinks with it rather than anew.
                if (!std::as_const(shown)[row].hairs.isEmpty())
                    shown[row].hairScale = objects[row].scale;
                // And what its material varies by stays where it is on it.
                shown[row].rested = true, shown[row].restRotation = objects[row].rotation, shown[row].restScale = objects[row].scale;
                setPose(&shown[row], poses[row]);
            }
        settleInputs(&shown, seen, frame);
        settleShapes(objects, &shown, seen, frame);
        if (const int camera = cameraAt(objects, held.poses ? held.frame : frame); camera >= 0)
            for (qsizetype row = 0; row < shown.size(); ++row)
                if (std::as_const(shown)[row].activeCamera != (row == camera))
                    shown[row].activeCamera = row == camera;
    }
    // Bent first, as what is bent may cut.
    if (hasCuts(objects)) {
        settleSkins(objects, &shown);
        settleCuts(&shown, {}, RoomFor::Frame);
    } else if (isAnimated(objects)) {
        // A number with keys may ask for more at this frame. The list is made this
        // scene's own first, as what is worked out is kept in it.
        shown.detach();
        settleCuts(&shown, {}, RoomFor::Frame);
    }
    for (qsizetype row = 0; row < shown.size(); ++row)
        if (const SceneObject &object = std::as_const(shown)[row]; hairSways(object))
            shown[row].hairTime = frame / std::max(1, object.hairRate);
    // Written to only where something is hidden, as the list may be shared.
    for (qsizetype row = 0; row < shown.size(); ++row) {
        const SceneObject &object = std::as_const(shown)[row];
        const bool unseen = object.tool || onlyEmits(object);
        const bool outlined = unseen && object.visible && !object.withheld;
        const bool visible = object.visible && !unseen && !object.withheld;
        if (object.outlined == outlined && object.visible == visible)
            continue;
        shown[row].outlined = outlined;
        shown[row].visible = visible;
    }
    return shown;
}

bool shiftKeys(QVector<Track> *tracks, const QVector<int> &frames, int delta, bool copy) {
    if (delta == 0 || frames.isEmpty())
        return false;
    const QSet<int> from(frames.cbegin(), frames.cend());
    for (int frame : from) {
        const qint64 to = qint64(frame) + delta;
        if (to < Timing::minFrame || to > Timing::maxFrame)
            return false;
    }
    QVector<Track> result = *tracks;
    for (Track &track : result) {
        // Every listed key is lifted first and then put down, so keys moved
        // onto each other's frames (10 and 11 by one) all arrive.
        QVector<Key> lifted, kept;
        for (const Key &key : std::as_const(track.keys))
            (from.contains(key.frame) ? lifted : kept) << key;
        if (lifted.isEmpty())
            continue;
        if (copy)
            kept = track.keys;
        for (Key key : std::as_const(lifted)) {
            key.frame += delta;
            const auto at = std::lower_bound(kept.begin(), kept.end(), key.frame,
                                             [](const Key &k, int f) { return k.frame < f; });
            if (at != kept.end() && at->frame == key.frame)
                *at = key;
            else
                kept.insert(at, key);
        }
        if (kept.size() > maxKeysPerTrack)
            return false;
        track.keys = kept;
    }
    if (result == *tracks)
        return false;
    *tracks = result;
    return true;
}

bool writeSceneGlb(const QVector<SceneObject> &objects, const Timing &timing, float aspect, const QString &path, QString *detail,
                   QStringList *leftOut, GltfCounts *counts) {
    return writeGlbBytes(sceneGlbBytes(objects, timing, counts, aspect, leftOut), path, detail);
}

QVector3D nearestTurn(const QVector3D &angles, const QVector3D &reference) {
    QVector3D result;
    for (int i = 0; i < 3; ++i) {
        const double turns = std::round((double(reference[i]) - angles[i]) / 360.0);
        result[i] = float(angles[i] + 360.0 * turns);
    }
    return result;
}

namespace {

// The three angles that say the same turn another way.
QVector3D otherWay(const QVector3D &angles) { return {180 - angles.x(), angles.y() + 180, angles.z() + 180}; }

double apart(const QVector3D &a, const QVector3D &b) {
    double sum = 0;
    for (int i = 0; i < 3; ++i)
        sum += std::abs(double(a[i]) - b[i]);
    return sum;
}

} // namespace

QVector3D nearestSameTurn(const QVector3D &angles, const QVector3D &reference) {
    const QVector3D one = nearestTurn(angles, reference), other = nearestTurn(otherWay(angles), reference);
    // The other way is only taken when it is clearly nearer, so rounding
    // never swaps the numbers a person sees.
    return apart(other, reference) < apart(one, reference) - 1e-2 ? other : one;
}

QVector3D turnAmongKeys(const Track &track, int frame, const QVector3D &angles) {
    Track others = track;
    others.keys.removeIf([frame](const Key &key) { return key.frame == frame; });
    QVector3D between;
    if (!valueAt(others, frame, &between))
        return angles;
    const Key *before = nullptr, *after = nullptr;
    for (const Key &key : std::as_const(others.keys))
        if (key.frame < frame)
            before = &key;
        else if (!after)
            after = &key;
    if (!before || !after)
        return nearestSameTurn(angles, before ? before->value : after->value);

    // Each angle on its own: of those a whole turn apart, the one that makes
    // the way through it shortest. Any angle between the two keys is as short
    // as another; then it is the one nearest what is shown there now, and at
    // last the one nearest the key before.
    constexpr double same = 1e-2;
    double length = 0;
    const auto settled = [&](const QVector3D &way, double *total) {
        QVector3D result;
        *total = 0;
        for (int i = 0; i < 3; ++i) {
            const double from = before->value[i], to = after->value[i];
            double best = 0, cost = -1;
            for (const double near : {double(between[i]), from, to}) {
                const double angle = way[i] + 360.0 * std::round((near - way[i]) / 360.0);
                const double sum = std::abs(angle - from) + std::abs(to - angle);
                const double nearer = std::abs(angle - between[i]) - std::abs(best - between[i]);
                if (cost < 0 || sum < cost - same
                    || (sum < cost + same && (nearer < -same || (nearer < same && std::abs(angle - from) < std::abs(best - from))))) {
                    best = angle;
                    cost = sum;
                }
            }
            result[i] = float(best);
            *total += cost;
        }
        return result;
    };
    double otherLength = 0;
    const QVector3D one = settled(angles, &length), other = settled(otherWay(angles), &otherLength);
    return otherLength < length - same ? other : one;
}
