#include "sceneopsparts.h"

#include <QJsonObject>
#include <QQuaternion>
#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "bones.h"
#include "picking.h"
#include "sceneops.h"
#include "shownscene.h"
#include "skin.h"

// The operations that have a mesh follow bones, and that pose them.

using namespace sceneops;

namespace {

// A turn about a bone's own axes, from how it lies at rest.
QQuaternion turnOf(const SceneObject &bone, const QVector3D &rotation) {
    return QQuaternion::fromEulerAngles(bone.rotation).inverted() * QQuaternion::fromEulerAngles(rotation);
}

struct BonePose {
    bool turned = false, moved = false;
    QQuaternion turn;
    QVector3D move; // From rest, along the scene's axes.
};

} // namespace

namespace sceneops {

bool applySkin(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    QVector<int> ids;
    if (!run.targets(op, &ids, error))
        return false;
    if (op.contains("root") == op.contains("bones")) {
        *error = "skin needs the bones to follow: root, for a bone and all bones under it, or bones, a list";
        return false;
    }
    SkinMethod method = SkinMethod::Linear;
    if (op.contains("method") && !skinMethodFromName(op.value("method").toString(), &method)) {
        *error = "method: linear, or volume, which keeps a twisted joint from thinning";
        return false;
    }
    const QString weigh = op.value("weights").toString("automatic");
    if (weigh != "automatic" && weigh != "keep") {
        *error = "weights: automatic, found from where the bones lie, or keep, those its attributes have";
        return false;
    }
    QVector<int> chosen;
    if (!run.resolveAll(op.contains("root") ? QJsonArray{op.value("root")} : op.value("bones").toArray(), op.contains("root") ? "root" : "bones", &chosen, error))
        return false;
    for (int id : std::as_const(chosen))
        if (!run.object(id).isBone()) {
            *error = QString("%1: %2 is %3, not a bone").arg(op.contains("root") ? "root" : "bones", nameOf(run.object(id)), kindOf(run.object(id)));
            return false;
        }
    if (op.contains("root"))
        for (int child : run.backend.descendantsOf(QSet<int>(chosen.cbegin(), chosen.cend())))
            if (!chosen.contains(child) && run.object(child).isBone())
                chosen << child;
    QVector<SceneObject> bones;
    QVector<SkinBone> skin;
    QStringList names;
    for (int id : std::as_const(chosen)) {
        const SceneObject &bone = run.object(id);
        if (names.contains(bone.name)) {
            *error = QString("two of the bones are called %1, and their weights go by their names: rename one").arg(quoted(bone.name));
            return false;
        }
        names << bone.name;
        bones << bone;
        skin << SkinBone{bone.key, weightPrefix + bone.name};
    }
    QVector<const SceneObject *> all;
    for (const SceneObject &bone : std::as_const(bones))
        all << &bone;
    QJsonArray notes;
    for (int id : std::as_const(ids)) {
        const SceneObject object = run.object(id);
        if (!object.hasMesh()) {
            *error = QString("%1 is %2, and only objects with a mesh can follow bones").arg(nameOf(object), kindOf(object));
            return false;
        }
        bool has = false;
        for (const Modifier &modifier : object.modifiers) {
            has |= modifier.type == Modifier::Skin;
            if (!has && weigh == "automatic" && modifier.enabled && (modifier.type == Modifier::Boolean || modifier.type == Modifier::Recipe)) {
                *error = QString("%1's %2 makes points that the weights on its own mesh say nothing of: apply that modifier first")
                             .arg(nameOf(object), modifierTypeName(modifier.type));
                return false;
            }
        }
        if (!has && object.modifiers.size() >= maxModifiers) {
            *error = QString("%1 has %2 modifiers already, the most an object can have").arg(nameOf(object)).arg(maxModifiers);
            return false;
        }
        QString why;
        int unreached = 0;
        const auto weights = [&](SceneObject &made) { return setAutomaticWeights(&made, all, skin, &unreached, &why); };
        run.backend.setSkin(id, weigh == "automatic" ? std::function<bool(SceneObject &)>(weights) : nullptr, skin, method);
        if (!why.isEmpty()) {
            *error = QString("%1 can't be given weights: %2").arg(nameOf(object), why);
            return false;
        }
        if (unreached > 0)
            notes << QString("%1: no bone sees %2 of its points, in parts of their own; they go with what is nearest").arg(nameOf(object)).arg(unreached);
        const SceneObject &now = run.object(id);
        evaluatedMesh(now);
        if (now.evaluated && now.evaluated->skin && now.evaluated->skin->loose > 0 && now.evaluated->skin->loose < now.evaluated->skin->mesh.vertices.size())
            notes << QString("%1: %2 of its points have no weights and stay with the object").arg(nameOf(now)).arg(now.evaluated->skin->loose);
    }
    outcome->ids = ids;
    if (!notes.isEmpty())
        outcome->extra.insert("notes", notes);
    reportTroubles(run, ids, outcome);
    return true;
}

QString poseProblem(const QJsonValue &bones) {
    const QJsonObject all = bones.toObject();
    if (all.isEmpty())
        return "{\"Thigh.L\": [30, 0, 0], ...}, degrees about each bone's own axes from rest, or {\"turn\": [x, y, z], \"move\": [x, y, z]}";
    for (auto it = all.begin(); it != all.end(); ++it) {
        if (it.value().isNull() || vec3(it.value()))
            continue;
        const QJsonObject pose = it.value().toObject();
        for (auto field = pose.begin(); field != pose.end(); ++field)
            if ((field.key() != "turn" && field.key() != "move") || !vec3(field.value()))
                return quoted(it.key()) + " takes turn and move, each [x, y, z]";
        if (pose.isEmpty())
            return quoted(it.key()) + " takes [x, y, z] degrees from rest, {\"turn\": ..., \"move\": ...}, or null for as it is at rest";
    }
    return {};
}

bool applyPose(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const int frame = op.value("frame").toInt(backend.firstFrame());
    // In the scene's order, parents and children alike: each is posed from
    // how it lies at rest, so none waits for another.
    QMap<int, BonePose> poses;
    if (op.contains("from")) {
        QSet<int> under;
        if (op.contains("root")) {
            const int root = run.resolve(op.value("root"), "root", error);
            if (root < 0)
                return false;
            under = backend.descendantsOf({root});
            under.insert(root);
        }
        const double from = op.value("from").toInt();
        const bool flip = op.value("flip").toBool();
        QHash<QString, int> named;
        QVector<int> taken;
        for (const SceneObject &object : run.stored())
            if (object.isBone() && (!op.contains("root") || under.contains(object.id))) {
                taken << object.id;
                named.insert(object.name, object.id);
            }
        for (int id : std::as_const(taken)) {
            const SceneObject &bone = run.object(id);
            const Track *turns = trackFor(bone.tracks, Channel::Rotation), *moves = trackFor(bone.tracks, Channel::Position);
            if (!turns && !moves)
                continue;
            const Pose then = ownPose(bone, from);
            BonePose pose;
            pose.turned = turns, pose.moved = moves;
            pose.turn = turnOf(bone, then.rotation);
            pose.move = then.position - bone.position;
            int to = id;
            if (flip) {
                // Across x = 0. Bones that mirror each other have their own
                // X axes turned round, so a bend stays a bend, and what goes
                // to a side goes to the other.
                pose.turn = QQuaternion(pose.turn.scalar(), pose.turn.x(), -pose.turn.y(), -pose.turn.z());
                pose.move.setX(-pose.move.x());
                if (const QString other = otherSide(bone.name); !other.isEmpty())
                    to = named.value(other, -1);
            }
            if (to >= 0)
                poses.insert(to, pose);
        }
        if (poses.isEmpty()) {
            *error = "from: no bone there has any keys to take a pose from";
            return false;
        }
    }
    const QJsonObject bones = op.value("bones").toObject();
    for (auto it = bones.begin(); it != bones.end(); ++it) {
        const int id = run.resolve(it.key(), "bones", error);
        if (id < 0)
            return false;
        if (!run.object(id).isBone()) {
            *error = QString("bones: %1 is %2, not a bone").arg(nameOf(run.object(id)), kindOf(run.object(id)));
            return false;
        }
        BonePose &pose = poses[id];
        const QJsonObject both = it.value().toObject();
        const QJsonValue turn = it.value().isArray() ? it.value() : both.value("turn");
        if (it.value().isNull())
            pose = BonePose{true, trackFor(run.object(id).tracks, Channel::Position) != nullptr, {}, {}};
        if (vec3(turn))
            pose.turned = true, pose.turn = QQuaternion::fromEulerAngles(vec(turn));
        if (vec3(both.value("move")))
            pose.moved = true, pose.move = vec(both.value("move"));
    }
    const QString ease = op.value("ease").toString();
    for (auto it = poses.cbegin(); it != poses.cend(); ++it) {
        const SceneObject bone = run.object(it.key());
        if (it->turned) {
            QVector3D angles = tidyAngles((QQuaternion::fromEulerAngles(bone.rotation) * it->turn).toEulerAngles());
            // The same turn, said so that it is a short way from the keys
            // around it: angles are blended one by one.
            if (const Track *track = trackFor(bone.tracks, Channel::Rotation))
                angles = turnAmongKeys(*track, frame, angles);
            else
                angles = nearestSameTurn(angles, bone.rotation);
            backend.setKeyAt(it.key(), "rotation", frame, angles, ease);
        }
        if (it->moved)
            backend.setKeyAt(it.key(), "position", frame, bone.position + it->move, ease);
        outcome->ids << it.key();
    }
    return true;
}

} // namespace sceneops
