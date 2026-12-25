#include "importmotion.h"

#include <QQuaternion>
#include <algorithm>
#include <cmath>

#include "objimport.h"
#include "picking.h"
#include "shownscene.h"

int frameRateOf(const QVector<double> &times) {
    for (int fps : {24, 25, 30, 48, 50, 60, 100, 120})
        if (std::all_of(times.cbegin(), times.cend(), [fps](double time) {
                // Times are floats, which tell long ones less finely.
                const double frame = time * fps;
                return std::abs(frame - std::round(frame)) < 0.01 + std::abs(frame) * 1e-6;
            }))
            return fps;
    return 30;
}

QVector3D nearestTurn(const QVector3D &angles, const QVector3D &to) {
    const auto near = [&to](QVector3D turn) {
        for (int i = 0; i < 3; ++i)
            turn[i] += 360 * std::round((to[i] - turn[i]) / 360);
        return turn;
    };
    const auto away = [&to](const QVector3D &turn) { return std::abs(turn.x() - to.x()) + std::abs(turn.y() - to.y()) + std::abs(turn.z() - to.z()); };
    // Any turn is said by two triples of angles.
    const QVector3D one = near(angles), other = near({180 - angles.x(), angles.y() + 180, angles.z() + 180});
    return away(other) < away(one) ? other : one;
}

namespace {
// The frames that need a key for lines between them to be this near everywhere.
QVector<int> neededFrames(const QVector<QVector3D> &values, float near) {
    QVector<bool> needed(values.size(), false);
    needed.first() = needed.last() = true;
    QVector<QPair<int, int>> spans{{0, int(values.size()) - 1}};
    while (!spans.isEmpty()) {
        const auto [from, to] = spans.takeLast();
        int worst = -1;
        float most = near;
        for (int i = from + 1; i < to; ++i) {
            const QVector3D line = values[from] + (values[to] - values[from]) * (float(i - from) / float(to - from));
            for (int axis = 0; axis < 3; ++axis)
                if (const float off = std::abs(values[i][axis] - line[axis]); off > most)
                    most = off, worst = i;
        }
        if (worst < 0)
            continue;
        needed[worst] = true;
        spans << qMakePair(from, worst) << qMakePair(worst, to);
    }
    QVector<int> frames;
    for (int i = 0; i < needed.size(); ++i)
        if (needed[i])
            frames << i;
    return frames;
}

void giveKeys(SceneObject *object, const Keyed &channel, const QVector<QVector3D> &values, const QVector3D &rest, float near, int first) {
    const auto alike = [near](const QVector3D &a, const QVector3D &b) {
        return std::abs(a.x() - b.x()) <= near && std::abs(a.y() - b.y()) <= near && std::abs(a.z() - b.z()) <= near;
    };
    if (std::all_of(values.cbegin(), values.cend(), [&](const QVector3D &value) { return alike(value, values.first()); })) {
        if (!alike(values.first(), rest))
            setKey(&object->tracks, channel, first, values.first(), Ease::Linear);
        return;
    }
    // Made whole and put in, as setting them one by one looks through all of
    // them each time.
    setKey(&object->tracks, channel, first, values.first(), Ease::Linear);
    for (Track &track : object->tracks)
        if (track.of() == channel) {
            track.keys.clear();
            for (int frame : neededFrames(values, near)) {
                Key key;
                key.frame = first + frame;
                key.value = values[frame];
                key.ease = Ease::Linear;
                track.keys << key;
            }
        }
}
} // namespace

void giveMotion(QVector<SceneObject> *objects, const QVector<SeenMotion> &seen, int first) {
    const QVector<SceneObject> rest = *objects;
    // Only what carrying reads is copied, once for each frame and object.
    const auto placed = [](const SceneObject &object) {
        SceneObject bare;
        bare.kind = object.kind;
        bare.position = object.position;
        bare.rotation = object.rotation;
        bare.scale = object.scale;
        return bare;
    };
    for (qsizetype row = 0; row < objects->size() && row < seen.size(); ++row) {
        const SeenMotion &motion = seen[row];
        SceneObject &object = (*objects)[row];
        const int parent = rest[row].parent - 1;
        for (auto it = motion.shapes.cbegin(); it != motion.shapes.cend(); ++it) {
            QVector<QVector3D> values;
            for (float weight : it.value())
                values << QVector3D(weight, 0, 0);
            if (!values.isEmpty())
                giveKeys(&object, {Channel::Shape, it.key()}, values, {float(rest[row].rig.shapes.value(it.key()).value), 0, 0}, 5e-4f, first);
        }
        if (!motion.isPlaced())
            continue;
        const bool hung = parent >= 0 && parent < seen.size() && seen[parent].isPlaced();
        SceneObject own = placed(rest[row]), stays, goes;
        if (hung)
            stays = goes = placed(rest[parent]);
        QVector<QVector3D> positions, rotations, scales;
        float far = 0;
        for (qsizetype k = 0; k < motion.positions.size(); ++k) {
            own.position = motion.positions[k];
            own.rotation = motion.rotations[k];
            own.scale = motion.scales[k];
            SceneObject before = own;
            if (hung) {
                goes.position = seen[parent].positions[k];
                goes.rotation = seen[parent].rotations[k];
                goes.scale = seen[parent].scales[k];
                before = carried(own, goes, stays);
            }
            positions << before.position;
            rotations << nearestTurn(before.rotation, rotations.isEmpty() ? rest[row].rotation : rotations.last());
            scales << before.scale;
            far = std::max(far, (before.position - rest[row].position).length());
        }
        // A foot that is to stand still shows a tenth of a millimetre at most.
        giveKeys(&object, Channel::Position, positions, rest[row].position, std::clamp(far * 1e-4f, 1e-5f, 1e-1f), first);
        giveKeys(&object, Channel::Rotation, rotations, rest[row].rotation, 0.02f, first);
        if (rest[row].hasScale())
            giveKeys(&object, Channel::Scale, scales, rest[row].scale, 2e-4f * std::max(1e-3f, rest[row].scale.length()), first);
    }
}

void retime(QVector<SceneObject> *objects, int fps, int to, int first) {
    if (fps == to && first == 1)
        return;
    for (SceneObject &object : *objects)
        for (Track &track : object.tracks) {
            QVector<Key> keys;
            for (Key key : std::as_const(track.keys)) {
                const double frame = first + (key.frame - 1) * double(to) / std::max(fps, 1);
                key.frame = int(std::clamp(std::round(frame), double(Timing::minFrame), double(Timing::maxFrame)));
                // Of two that land on one frame, the later is what goes on.
                if (!keys.isEmpty() && keys.last().frame == key.frame)
                    keys.last() = key;
                else
                    keys << key;
            }
            track.keys = keys;
        }
}

std::optional<Timing> fitMotion(ObjImport *model, const QVector<SceneObject> &scene, const Timing &timing) {
    if (!model->timing)
        return std::nullopt;
    if (!isAnimated(scene))
        return model->timing;
    retime(&model->objects, model->timing->fps, timing.fps, timing.first);
    return std::nullopt;
}
