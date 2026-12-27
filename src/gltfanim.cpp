#include "gltfanim.h"

#include <QJsonArray>
#include <QQuaternion>
#include <QtEndian>
#include <algorithm>
#include <cstring>

#include "lights.h"
#include "picking.h"
#include "reach.h"

namespace {
// glTF's number for a float component.
constexpr int Float = 5126;

void append(QByteArray *bytes, float value) {
    quint32 bits;
    memcpy(&bits, &value, 4);
    bits = qToLittleEndian(bits);
    bytes->append(reinterpret_cast<const char *>(&bits), 4);
}

bool samePlace(const Pose &a, const Pose &b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
}

// As the exporter writes a node's rotation, so a baked key and the node's
// own rotation agree.
QQuaternion quaternion(const QVector3D &euler) { return QQuaternion::fromEulerAngles(euler).normalized(); }

// One node's baked keys, a value per frame.
struct Baked {
    bool moving = false;
    bool blinks = false; // Hidden in some frame, and so shrunk to nothing there.
    QVector<bool> hidden;
    QVector<QVector3D> translations, scales;
    QVector<QQuaternion> rotations;

    void add(const QVector3D &translation, QQuaternion rotation, const QVector3D &scale) {
        // q and -q are the same turn, but a player interpolating from one
        // to the other goes the long way round; keeping each key on the
        // previous one's side keeps every step the short one.
        if (!rotations.isEmpty() && QQuaternion::dotProduct(rotations.last(), rotation) < 0)
            rotation = -rotation;
        translations << translation;
        rotations << rotation;
        scales << scale;
    }
};
} // namespace

QVector<Pose> posesAt(const QVector<AnimatedNode> &nodes, double frame, RigSeen *out) {
    const qsizetype count = nodes.size();
    RigSeen seen;
    QVector<Pose> &poses = seen.poses;
    poses.resize(count);
    // carried() works on scene objects; these carry only what it reads, and
    // are reused so a frame allocates next to nothing.
    SceneObject start, before, after;
    const QString meshKind = QStringLiteral("cube");
    QVector<RigNode> rigs(count);
    bool reaching = false;
    for (qsizetype i = 0; i < count; ++i) {
        const auto link = [&](int row) { return row >= 0 && row < count ? row : -1; };
        rigs[i] = {&nodes[i].rig, link(nodes[i].parent), link(nodes[i].path), link(nodes[i].behind), nodes[i].measured, !nodes[i].hasMesh, &nodes[i].tracks,
                   link(nodes[i].target), link(nodes[i].pole), nodes[i].limb, nodes[i].after, link(nodes[i].aimed), nodes[i].reads};
        reaching |= !nodes[i].limb.isEmpty();
    }
    const bool reading = count > 0 && nodes.first().reads;
    QVector<Pose> &rests = seen.rests;
    if (reaching || reading)
        for (const AnimatedNode &node : nodes)
            rests << node.rest;
    QVector<double> &come = seen.alongs;
    come.fill(0, count);
    RigScope scope(rigs, come, frame);
    if (reading) {
        seen.own.resize(count);
        seen.turns.resize(count);
        scope.setSeen(&seen);
    }
    // Parents first, and so on up; a link that closes a loop counts for nothing.
    // Where formulas read other objects a row may come up more than once, for a part
    // of it at a time.
    for (const RigStep &step : rigSteps(&rigs)) {
        const int index = step.row;
        const AnimatedNode &node = nodes[index];
        const RigNode &rig = rigs[index];
        Pose pose = posed(node.rest, node.tracks, frame);
        if (node.rig.follow.isSet() && (step.parts & PlacePart))
            come[index] = rigAlong(rigs, scope, index, pose.along, come);
        // A formula says where it is by its parent at rest, and is carried
        // with it from there; what follows a path is where the path has it.
        const bool follows = node.rig.follow.isSet() && rig.path >= 0 && rig.measured;
        std::optional<QVector3D> turn;
        if (node.rig.acts())
            applyRig(rigs, scope, index, rig.parent >= 0 ? &nodes[rig.parent].rest : nullptr, rig.path >= 0 ? &poses[rig.path] : nullptr,
                     come[index], &pose, step.later, reading ? &turn : nullptr);
        if (reading) {
            // It grows along its own axes, so its turn is asked for once more.
            if ((step.parts & SizePart) && (step.later & TurnPart))
                pose.rotation = seen.own[index].rotation;
            putParts(&seen.own[index], pose, step.parts);
            if (step.parts & TurnPart)
                seen.turns[index] = turn;
        }
        // One that reaches is put on its limb first, whatever keys its place has,
        // and is then taken with the limb to where they have it.
        const bool reaches = rig.target >= 0 && !rig.limb.isEmpty();
        const Pose own = pose;
        if (reaches)
            pose.position = node.rest.position;
        if (rig.parent >= 0 && !follows) {
            const Pose &parentRest = nodes[rig.parent].rest;
            Pose parentShown = poses[rig.parent];
            // A size a formula gives is the parent's alone.
            if (nodes[rig.parent].rig.drivesChannel(Channel::Scale))
                parentShown.scale = parentRest.scale;
            if (!samePlace(parentRest, parentShown)) {
                start.kind = node.hasMesh ? meshKind : cameraKind;
                start.position = pose.position;
                start.rotation = pose.rotation;
                start.scale = pose.scale;
                before.position = parentRest.position;
                before.rotation = parentRest.rotation;
                before.scale = parentRest.scale;
                after.position = parentShown.position;
                after.rotation = parentShown.rotation;
                after.scale = parentShown.scale;
                const SceneObject moved = carried(start, before, after);
                pose.position = moved.position;
                pose.rotation = moved.rotation;
                pose.scale = moved.scale;
            }
        }
        if (rig.aimed >= 0 && (step.parts & TurnPart)) {
            if (!(step.parts & PlacePart))
                pose.position = poses[index].position;
            applyAim(rigs, scope, index, poses[rig.aimed], &pose);
        }
        if (step.parts == WholeRig)
            poses[index] = pose;
        else
            putParts(&poses[index], pose, step.parts);
        if (reaches)
            applyReach(rigs, index, rests, own, &poses);
    }
    const QVector<Pose> shown = poses;
    if (out)
        *out = std::move(seen);
    return shown;
}

int appendAnimation(QJsonObject *gltf, QByteArray *bin, const QVector<AnimatedNode> &nodes,
                    const QVector<int> &nodeIndex, const Timing &timing, const QVector<Pose> &written) {
    // A node list the indices don't match can't say where anything goes.
    if (!nodeIndex.isEmpty() && nodeIndex.size() != nodes.size())
        return 0;
    const int frames = std::max(1, timing.last - timing.first + 1);
    const double fps = std::max(timing.fps, 1);

    // A node is baked from the first frame where it isn't at rest; the
    // frames before are its rest pose, filled in then, so nothing is kept
    // for a node that never moves.
    QVector<Baked> baked(nodes.size());
    for (int k = 0; k < frames; ++k) {
        const QVector<Pose> poses = posesAt(nodes, timing.first + k);
        for (qsizetype i = 0; i < nodes.size(); ++i) {
            const Pose &pose = poses[i];
            const Pose &rest = written.isEmpty() ? nodes[i].rest : written[i];
            Baked &node = baked[i];
            // A hidden bone still shapes what it did, so it isn't shrunk.
            if (nodes[i].hasMesh && !nodes[i].bone && (trackFor(nodes[i].tracks, Channel::Visible) || nodes[i].rig.drivesChannel(Channel::Visible))) {
                node.hidden << !pose.visible;
                node.blinks = node.blinks || !pose.visible;
            }
            if (!node.moving) {
                if (samePlace(pose, rest))
                    continue;
                node.moving = true;
                node.translations.reserve(frames);
                node.rotations.reserve(frames);
                node.scales.reserve(frames);
                for (int before = 0; before < k; ++before)
                    node.add(rest.position, quaternion(rest.rotation), rest.scale);
            }
            node.add(pose.position, quaternion(pose.rotation), pose.scale);
        }
    }
    // A node with no glTF node of its own (a negative index) still carries
    // its children above, but has nothing in the file to move.
    int animated = 0;
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        Baked &node = baked[i];
        if (!nodeIndex.isEmpty() && nodeIndex[i] < 0)
            node.moving = node.blinks = false;
        // One that stands still has its own size in every frame it is seen.
        if (node.blinks && !node.moving)
            node.scales.fill((written.isEmpty() ? nodes[i].rest : written[i]).scale, frames);
        for (int k = 0; node.blinks && k < frames; ++k)
            if (node.hidden[k])
                node.scales[k] = {};
        animated += node.moving || node.blinks;
    }
    if (!animated)
        return 0;

    QJsonArray views = gltf->value("bufferViews").toArray();
    QJsonArray accessors = gltf->value("accessors").toArray();
    // Each accessor gets a view of its own over what was just appended. An
    // animation's views have no target: they are neither vertices nor
    // indices.
    auto accessor = [&](qsizetype from, int count, const char *type) {
        views << QJsonObject{{"buffer", 0}, {"byteOffset", int(from)}, {"byteLength", int(bin->size() - from)}};
        accessors << QJsonObject{{"bufferView", int(views.size() - 1)}, {"componentType", Float},
                                 {"count", count}, {"type", type}};
        return int(accessors.size() - 1);
    };

    // Whatever is in the buffer already, each view starts on four bytes.
    while (bin->size() % 4)
        bin->append('\0');

    // One time line for every sampler. A sampler's input must say its min
    // and max, which are the floats as written.
    qsizetype from = bin->size();
    float lastTime = 0;
    for (int k = 0; k < frames; ++k) {
        lastTime = float(k / fps);
        append(bin, lastTime);
    }
    const int times = accessor(from, frames, "SCALAR");
    QJsonObject timeAccessor = accessors[times].toObject();
    timeAccessor.insert("min", QJsonArray{0.0});
    timeAccessor.insert("max", QJsonArray{double(lastTime)});
    accessors[times] = timeAccessor;

    QJsonArray channels, samplers;
    auto sampler = [&](int output, int node, const char *path, bool steps = false) {
        samplers << QJsonObject{{"input", times}, {"output", output}, {"interpolation", steps ? "STEP" : "LINEAR"}};
        channels << QJsonObject{{"sampler", int(samplers.size() - 1)},
                                {"target", QJsonObject{{"node", node}, {"path", path}}}};
    };
    auto vectors = [&](const QVector<QVector3D> &values) {
        const qsizetype start = bin->size();
        for (const QVector3D &v : values) {
            append(bin, v.x());
            append(bin, v.y());
            append(bin, v.z());
        }
        return accessor(start, int(values.size()), "VEC3");
    };
    for (qsizetype i = 0; i < nodes.size(); ++i) {
        const Baked &node = baked[i];
        if (!node.moving && !node.blinks)
            continue;
        const int target = nodeIndex.isEmpty() ? int(i) : nodeIndex[i];
        if (!node.moving) {
            sampler(vectors(node.scales), target, "scale", true);
            continue;
        }
        sampler(vectors(node.translations), target, "translation");

        // Qt's quaternion is scalar first; glTF's puts it last.
        from = bin->size();
        for (const QQuaternion &q : node.rotations) {
            append(bin, q.x());
            append(bin, q.y());
            append(bin, q.z());
            append(bin, q.scalar());
        }
        sampler(accessor(from, int(node.rotations.size()), "VEC4"), target, "rotation");

        sampler(vectors(node.scales), target, "scale", node.blinks);
    }

    QJsonArray animations = gltf->value("animations").toArray();
    animations << QJsonObject{{"name", "Animation"}, {"channels", channels}, {"samplers", samplers}};
    gltf->insert("bufferViews", views);
    gltf->insert("accessors", accessors);
    gltf->insert("animations", animations);

    QJsonArray buffers = gltf->value("buffers").toArray();
    QJsonObject buffer = buffers.isEmpty() ? QJsonObject() : buffers[0].toObject();
    buffer.insert("byteLength", int(bin->size()));
    if (buffers.isEmpty())
        buffers << buffer;
    else
        buffers[0] = buffer;
    gltf->insert("buffers", buffers);
    return animated;
}
