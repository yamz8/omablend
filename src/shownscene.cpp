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
    pose.focus = object.focus;
    pose.blur = object.blur;
    pose.visible = object.visible;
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
    object->focus = pose.focus;
    object->blur = pose.blur;
    object->visible = pose.visible;
}

Pose ownPose(const SceneObject &object, double frame) { return posed(restPose(object), object.tracks, frame); }

bool isAnimated(const QVector<SceneObject> &objects) {
    return std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &o) { return !o.tracks.isEmpty(); });
}

QVector<AnimatedNode> animatedNodes(const QVector<SceneObject> &objects) {
    const QVector<int> parents = parentRows(objects);
    QVector<AnimatedNode> nodes;
    nodes.reserve(objects.size());
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        nodes << AnimatedNode{restPose(object), object.tracks, parents[row], object.hasMesh()};
    }
    return nodes;
}

QVector<bool> animatedRows(const QVector<SceneObject> &objects) {
    const QVector<int> parents = parentRows(objects);
    QVector<bool> rows(objects.size(), false);
    for (qsizetype row = 0; row < objects.size(); ++row) {
        // Up the chain to the first object with a track; a scene never
        // loops, but the walk is bounded all the same.
        int at = int(row);
        for (qsizetype steps = 0; at >= 0 && steps <= objects.size(); ++steps, at = parents[at]) {
            if (!objects[at].tracks.isEmpty()) {
                rows[row] = true;
                break;
            }
        }
    }
    return rows;
}

QVector<Pose> shownPoses(const QVector<SceneObject> &objects, double frame) {
    return posesAt(animatedNodes(objects), frame);
}

QVector<SceneObject> shownScene(const QVector<SceneObject> &objects, double frame) {
    QVector<SceneObject> shown = objects;
    if (isAnimated(objects)) {
        const QVector<bool> animated = animatedRows(objects);
        const QVector<Pose> poses = shownPoses(objects, frame);
        for (qsizetype row = 0; row < shown.size(); ++row)
            if (animated[row])
                setPose(&shown[row], poses[row]);
    }
    if (hasCuts(objects))
        settleCuts(&shown);
    // Written to only where something is hidden, as the list may be shared.
    for (qsizetype row = 0; row < shown.size(); ++row) {
        const SceneObject &object = std::as_const(shown)[row];
        const bool outlined = object.tool && object.visible && !object.withheld;
        const bool visible = object.visible && !object.tool && !object.withheld;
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

bool writeSceneGlb(const QVector<SceneObject> &objects, const Timing &timing, const QString &path, QString *detail) {
    return writeGlbBytes(sceneGlbBytes(objects, timing), path, detail);
}

QVector3D nearestTurn(const QVector3D &angles, const QVector3D &reference) {
    QVector3D result;
    for (int i = 0; i < 3; ++i) {
        const double turns = std::round((double(reference[i]) - angles[i]) / 360.0);
        result[i] = float(angles[i] + 360.0 * turns);
    }
    return result;
}
