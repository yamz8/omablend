#include "importmotion.h"

#include <QQuaternion>
#include <algorithm>
#include <cmath>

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
    // Put at the end, and whole: they are given in the order tracks are kept in, and
    // looking through all of them for each of thousands of shapes takes seconds.
    Track track{channel.channel, {}, channel.number};
    const auto add = [&](int frame) {
        Key key;
        key.frame = first + frame;
        key.value = values[frame];
        key.ease = Ease::Linear;
        track.keys << key;
    };
    if (!std::all_of(values.cbegin(), values.cend(), [&](const QVector3D &value) { return alike(value, values.first()); })) {
        for (int frame : neededFrames(values, near))
            add(frame);
    } else if (!alike(values.first(), rest)) {
        add(0);
    }
    if (!track.keys.isEmpty())
        object->tracks << track;
}
} // namespace

bool seeAt(const SceneObject &rest, const Place &at, SeenMotion *seen) {
    QVector3D rotation = rest.rotation, scale = rest.scale;
    const auto sign = [](float part) { return part < 0 ? -1.0 : 1.0; };
    const Vector signs{sign(rest.scale.x()), sign(rest.scale.y()), sign(rest.scale.z())};
    // What hangs from something stretched one way is sheared as it turns under
    // it. It still turns.
    const bool whole = split(at, signs, &rotation, &scale);
    if (!whole)
        splitNearest(at, signs, &rotation, &scale);
    seen->positions << positionOf(at);
    seen->rotations << rotation;
    seen->scales << (rest.hasScale() ? scale : rest.scale);
    return whole;
}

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
        const auto giveShapes = [&] {
            for (auto it = motion.shapes.cbegin(); it != motion.shapes.cend(); ++it) {
                QVector<QVector3D> values;
                for (float weight : it.value())
                    values << QVector3D(weight, 0, 0);
                if (!values.isEmpty())
                    giveKeys(&object, {Channel::Shape, it.key()}, values, {float(rest[row].rig.shapes.value(it.key()).value), 0, 0}, 5e-4f, first);
            }
        };
        if (!motion.isPlaced()) {
            giveShapes();
            continue;
        }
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
                // By how much a stretched parent stretches what is turned under it
                // isn't undone by its opposite, so that is found the way it goes.
                if (goes.scale != stays.scale) {
                    const QVector3D gets = carried(before, stays, goes).scale;
                    for (int axis = 0; axis < 3; ++axis)
                        if (gets[axis] != 0)
                            before.scale[axis] *= own.scale[axis] / gets[axis];
                }
            }
            positions << before.position;
            rotations << nearestSameTurn(before.rotation, rotations.isEmpty() ? rest[row].rotation : rotations.last());
            scales << before.scale;
            far = std::max(far, (before.position - rest[row].position).length());
        }
        // A foot that is to stand still shows a tenth of a millimetre at most.
        giveKeys(&object, Channel::Position, positions, rest[row].position, std::clamp(far * 1e-4f, 1e-5f, 1e-1f), first);
        giveKeys(&object, Channel::Rotation, rotations, rest[row].rotation, 0.02f, first);
        if (rest[row].hasScale())
            giveKeys(&object, Channel::Scale, scales, rest[row].scale, 2e-4f * std::max(1e-3f, rest[row].scale.length()), first);
        giveShapes();
    }
}
