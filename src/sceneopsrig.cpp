#include "sceneopsparts.h"

#include <QJsonObject>
#include <cmath>
#include <limits>
#include <memory>
#include <tuple>

#include "backend.h"
#include "gltfanim.h"
#include "picking.h"
#include "reach.h"
#include "rig.h"
#include "sceneops.h"
#include "shownscene.h"

// The operations on numbers, formulas and paths (see rig.h).

using namespace sceneops;

namespace {

// Why a formula can't be read, saying where a name that was meant for an object
// went, or empty.
QString readFormula(const QString &text, RigNumber *number) {
    QString why;
    number->text = text.trimmed();
    return Formula::read(number->text, &number->formula, &why) ? QString() : why;
}

QStringList drivesOf(const SceneObject &object, Channel channel) {
    QStringList said;
    for (const RigDrive &drive : object.rig.drives)
        if (drive.target.channel == channel)
            said << QString("%1 is \"%2\"").arg(rigTargetName(drive.target), drive.text);
    return said;
}

bool isPlace(Channel channel, const Rig &rig) {
    return rig.follow.isSet() && (channel == Channel::Position || (channel == Channel::Rotation && rig.follow.face));
}

QVector<RigNode> nodesOf(const Run &run) {
    QVector<RigNode> nodes = rigNodes(run.stored(), false);
    rigOrder(&nodes);
    return nodes;
}

// Whether a row knows every name a formula has, or why not. One that comes to no
// number just now, as by a division by 0, still fits: what it is made of may
// change. A name nothing has is a slip.
bool namesFit(const QVector<RigNode> &nodes, int row, const Formula &formula, QString *why, const QStringList &also = {}) {
    QStringList wanted = formula.names(), known = QStringList{"value", "frame"} + also;
    wanted.removeIf([&](const QString &name) { return also.contains(name); });
    wanted.removeAll("value");
    wanted.removeAll("frame");
    for (qsizetype steps = 0; !wanted.isEmpty() && row >= 0 && steps <= nodes.size(); ++steps, row = nodes[row].parent) {
        if (nodes[row].rig->follow.isSet())
            known << "along";
        known << nodes[row].rig->numbers.keys();
        wanted.removeIf([&](const QString &name) { return known.contains(name); });
    }
    if (wanted.isEmpty())
        return true;
    known.removeDuplicates();
    const QString name = wanted.first();
    *why = name == "along" ? QString("\"along\" is how far it has come along a path, and neither it nor anything above it follows one")
                           : QString("there is no number \"%1\" on it or on anything above it; it knows %2").arg(name, known.join(", "))
                                 + didYouMean(name, known);
    return false;
}

} // namespace

namespace sceneops {

bool formulaFits(const Run &run, int id, const QString &text, QString *why) {
    RigNumber number;
    *why = readFormula(text, &number);
    return why->isEmpty() && namesFit(nodesOf(run), run.rowOf(id), number.formula, why);
}

QString keyRefused(const SceneObject &object, const Keyed &keyed) {
    const Channel channel = keyed.channel;
    if (channel == Channel::Number) {
        const auto found = object.rig.numbers.constFind(keyed.number);
        if (found == object.rig.numbers.cend())
            return QString("%1 has no number \"%2\" of its own%3: give it one with the number operation, or key the object that has it")
                .arg(nameOf(object), keyed.number,
                     object.rig.numbers.isEmpty() ? QString() : ", only " + object.rig.numbers.keys().join(", "));
        if (found->read)
            return QString("%1's %2 is read off another object, and has either that or keys: key what it reads, or give it a plain number first").arg(nameOf(object), keyed.number);
        return found->text.isEmpty() ? QString()
                                     : QString("%1's %2 is a formula (%3), and has either that or keys: key a number it is made of, or put frame in it")
                                           .arg(nameOf(object), keyed.number, found->text);
    }
    if (channel == Channel::Shape) {
        if (!object.hasMesh())
            return QString("%1 is %2, which has no shapes").arg(nameOf(object), kindOf(object));
        if (!shapeNamed(object.mesh, keyed.number)) {
            QStringList names;
            for (const ShapeKey &shape : object.mesh.shapes)
                names << shape.name;
            return QString("%1 has no shape \"%2\"%3: make one with the shape operation").arg(nameOf(object), keyed.number, names.isEmpty() ? QString() : ", only " + names.join(", "));
        }
        const QString text = object.rig.shapes.value(keyed.number).text;
        return text.isEmpty() ? QString()
                              : QString("%1's shape %2 has a formula for its weight (%3), and has either that or keys: give it a plain weight first").arg(nameOf(object), keyed.number, text);
    }
    if (isPlace(channel, object.rig))
        return QString("%1 follows a path, which says its %2: key along instead").arg(nameOf(object), channelName(channel));
    if (channel == Channel::Rotation && aimSettles(object))
        return QString("%1 aims at another object, which says its whole turn, so keys would do nothing: give the aim a share or most, "
                       "aim a parent of it instead, or stop it with the aim operation's target null").arg(nameOf(object));
    const QStringList drives = drivesOf(object, channel);
    if (channel == Channel::Along && !object.rig.follow.isSet())
        return QString("%1 follows no path: give it one with the follow operation first").arg(nameOf(object));
    if (channel == Channel::Along && !object.rig.follow.behind.isEmpty())
        return QString("%1 keeps behind another, which says how far along it is: key that one").arg(nameOf(object));
    if (drives.isEmpty())
        return {};
    if (channel == Channel::Rotation)
        return QString("%1's rotation has a formula (%2), and has either those or keys: put frame in the formula, or remove it with drive")
            .arg(nameOf(object), drives.join(", "));
    // A formula that says "value" builds on the keys.
    const bool heard = channelSize(channel) > drives.size()
        || std::any_of(object.rig.drives.cbegin(), object.rig.drives.cend(),
                       [channel](const RigDrive &drive) { return drive.target.channel == channel && drive.formula.uses("value"); });
    if (heard)
        return {};
    return QString("%1's %2 has a formula, which keys wouldn't change (%3): use value in it for what the keys say, or remove it with drive")
        .arg(nameOf(object), channelName(channel), drives.join(", "));
}

QString setRefused(const SceneObject &object, Channel channel) {
    if (isPlace(channel, object.rig))
        return QString("%1 follows a path, which says its %2: change along, offset or turn with the follow operation").arg(nameOf(object), channelName(channel));
    if (channel == Channel::Rotation && aimSettles(object))
        return QString("%1 aims at another object, which says its rotation: change that with the aim operation, whose target null stops it").arg(nameOf(object));
    const QStringList drives = drivesOf(object, channel);
    if (drives.isEmpty() || (channel != Channel::Rotation && drives.size() < channelSize(channel)))
        return {};
    return QString("%1's %2 has a formula (%3): change what that is made of, or the formula with drive").arg(nameOf(object), channelName(channel), drives.join(", "));
}

QString setUndone(const SceneObject &object, const QVector3D &asked) {
    for (int axis = 0; axis < 3; ++axis)
        if (const RigDrive *drive = object.rig.drive({Channel::Position, axis}); drive && std::abs(object.position[axis] - asked[axis]) > 1e-3f)
            return QString("%1's %2 has a formula (\"%3\"), which has it at %4, not %5: change what that is made of, or the formula with drive")
                .arg(nameOf(object), rigTargetName(drive->target), drive->text, number(std::round(object.position[axis] * 1000.0) / 1000), number(std::round(asked[axis] * 1000.0) / 1000));
    return {};
}

bool applyFormulas(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const bool drives = op.value("op").toString() == "drive";
    const QJsonObject given = op.value(drives ? "drives" : "numbers").toObject();
    const QJsonObject reads = op.value("reads").toObject();
    QHash<QString, RigNumber> read, offs;
    QHash<QString, RigTarget> targets;
    for (auto it = reads.begin(); it != reads.end(); ++it) {
        const QString field = "reads." + it.key();
        if (!isRigNumberName(it.key())) {
            *error = QString("%1: \"%2\" can't name a number: a name is letters, digits and _, and none of the words formulas have").arg(field, it.key());
            return false;
        }
        if (!drives && given.contains(it.key())) {
            *error = QString("%1: numbers has a \"%2\" too: a number is read or given, not both").arg(field, it.key());
            return false;
        }
        if (it.value().isNull())
            continue;
        const QJsonObject said = it.value().toObject();
        RigRead one;
        if (const QString why = one.take(said); !why.isEmpty()) {
            *error = field + ": " + why;
            return false;
        }
        const bool apart = one.what == RigRead::Distance;
        const int of = run.resolve(apart ? said["distance"][0] : said.value("object"), field + (apart ? ".distance" : ".object"), error);
        if (of < 0)
            return false;
        one.object = run.object(of).key;
        if (apart || one.space == RigRead::Object) {
            const int other = run.resolve(apart ? said["distance"][1] : said.value("from"), field + (apart ? ".distance" : ".from"), error);
            if (other < 0)
                return false;
            if (other == of) {
                *error = QString("%1: %2 is measured from itself, which is always 0: name two").arg(field, nameOf(run.object(of)));
                return false;
            }
            one.other = run.object(other).key;
        }
        const SceneObject &object = run.object(of);
        const Channel channel = one.target.channel;
        if (one.what == RigRead::OfChannel) {
            if (channel == Channel::Along ? !object.rig.follow.isSet() : !channelFits(channel, object.hasMesh(), object.isLight(), object.isCamera()) || (channel == Channel::Scale && !object.hasScale())) {
                *error = channel == Channel::Along ? QString("%1: %2 follows no path, so it has come along none").arg(field, nameOf(object))
                                                   : QString("%1: %2 is %3, which has no %4").arg(field, nameOf(object), kindOf(object), channelName(channel));
                return false;
            }
        }
        RigNumber number;
        number.value = std::numeric_limits<double>::quiet_NaN();
        number.read = std::make_shared<const RigRead>(one);
        offs.insert(it.key(), number);
    }
    for (auto it = given.begin(); it != given.end(); ++it) {
        if (drives) {
            RigTarget target;
            if (!rigTargetFromName(it.key(), &target)) {
                Channel channel;
                *error = channelFromName(it.key().section('.', 0, 0), &channel) && channel != Channel::Active && channelSize(channel) > 1
                    ? QString("drives: %1 is three numbers: say which, as in \"%1.%2\"").arg(it.key().section('.', 0, 0), channel == Channel::Color ? "r" : "x")
                    : QString("drives: \"%1\" isn't something a formula can set; those are position.x, rotation.y, scale.z, color.r and the like, "
                              "and metallic, roughness, emission, strength, fov, height, focus, blur, visible and along").arg(it.key());
                return false;
            }
            targets.insert(it.key(), target);
        } else if (!isRigNumberName(it.key())) {
            *error = QString("numbers: \"%1\" can't name one: a name is letters, digits and _, and none of the words formulas have").arg(it.key());
            return false;
        }
        if (it.value().isNull())
            continue;
        RigNumber number;
        number.value = it.value().toDouble();
        // A plain number is as good a formula as any.
        if (it.value().isString() || drives)
            if (const QString why = readFormula(it.value().isString() ? it.value().toString() : sceneops::number(number.value), &number); !why.isEmpty()) {
                *error = QString("%1: %2").arg(it.key(), why);
                return false;
            }
        read.insert(it.key(), number);
    }
    for (int id : ids) {
        const SceneObject object = run.object(id);
        for (auto it = targets.cbegin(); it != targets.cend(); ++it) {
            const Channel channel = it->channel;
            if (!read.contains(it.key())) {
                if (object.rig.drive(*it))
                    continue;
                *error = QString("drives: %1 has no formula on %2").arg(nameOf(object), it.key());
                return false;
            }
            if (!channelFits(channel, object.hasMesh(), object.isLight(), object.isCamera()) || (channel == Channel::Scale && !object.hasScale()))
                *error = QString("drives: %1 is %2, which has no %3").arg(nameOf(object), kindOf(object), channelName(channel));
            else if (isPlace(channel, object.rig))
                *error = QString("drives: %1 follows a path, which says its %2").arg(nameOf(object), channelName(channel));
            else if (channel == Channel::Rotation && aimSettles(object))
                *error = QString("drives: %1 aims at another object, which says its whole turn, so a formula would do nothing: "
                                 "aim a parent of it instead, or stop it with the aim operation's target null").arg(nameOf(object));
            else if (channel == Channel::Rotation && trackFor(object.tracks, channel))
                *error = QString("drives: %1's rotation has keys, and has either those or formulas: remove them with unkey first").arg(nameOf(object));
            else if (channel == Channel::Along && !object.rig.follow.isSet())
                *error = QString("drives: %1 follows no path: give it one with the follow operation first").arg(nameOf(object));
            else if (channel == Channel::Along && !object.rig.follow.behind.isEmpty())
                *error = QString("drives: %1 keeps behind another, which says how far along it is").arg(nameOf(object));
            else
                continue;
            return false;
        }
        for (auto it = given.begin(); !drives && it != given.end(); ++it)
            if (it.value().isNull() && !object.rig.numbers.contains(it.key())) {
                *error = QString("numbers: %1 has no \"%2\" of its own").arg(nameOf(object), it.key());
                return false;
            } else if (!it.value().isNull() && trackFor(object.tracks, {Channel::Number, it.key()})) {
                *error = QString("numbers: %1's %2 has keys, which say what it is: change those with {\"op\": \"key\", \"channel\": \"number.%2\"}, "
                                 "or remove them with unkey first").arg(nameOf(object), it.key());
                return false;
            }
    }
    for (int id : ids)
        for (auto it = reads.begin(); it != reads.end(); ++it) {
            const SceneObject &object = run.object(id);
            if (const auto had = object.rig.numbers.constFind(it.key()); it.value().isNull() && (had == object.rig.numbers.cend() || !had->read)) {
                *error = QString("reads: %1 reads no \"%2\"").arg(nameOf(object), it.key());
                return false;
            }
            if (trackFor(object.tracks, {Channel::Number, it.key()})) {
                *error = QString("reads: %1's %2 has keys, which say what it is: remove them with unkey first, or take another name").arg(nameOf(object), it.key());
                return false;
            }
        }
    // All as one change, as everything is put in its place after each.
    const QVector<SceneObject> stored = run.stored();
    backend.editRigs(QList<int>(ids.cbegin(), ids.cend()), [&](SceneObject &one) {
        for (auto it = reads.begin(); it != reads.end(); ++it)
            if (it.value().isNull())
                one.rig.numbers.remove(it.key());
            else
                one.rig.numbers.insert(it.key(), offs.value(it.key()));
        for (auto it = given.begin(); it != given.end(); ++it) {
            if (!drives) {
                if (it.value().isNull())
                    one.rig.numbers.remove(it.key()), dropLostNumberKeys(&one);
                else
                    one.rig.numbers.insert(it.key(), read.value(it.key()));
                continue;
            }
            const RigTarget target = targets.value(it.key());
            if (target.channel == Channel::Rotation && !one.rig.drivesChannel(Channel::Rotation)) {
                one.rig.within = one.rotation;
                if (const int parent = backend.parentOf(one.id); parent > 0)
                    one.rig.within = tidyAngles((QQuaternion::fromEulerAngles(stored[run.rowOf(parent)].rotation).inverted()
                                                 * QQuaternion::fromEulerAngles(one.rotation)).toEulerAngles());
            }
            one.rig.drives.removeIf([&](const RigDrive &drive) { return drive.target == target; });
            if (read.contains(it.key()))
                one.rig.drives << RigDrive{target, read.value(it.key()).text, read.value(it.key()).formula};
        }
        // In one order, so that the same formulas are the same.
        std::sort(one.rig.drives.begin(), one.rig.drives.end(), [](const RigDrive &a, const RigDrive &b) {
            return a.target.channel != b.target.channel ? a.target.channel < b.target.channel : a.target.axis < b.target.axis;
        });
        return true;
    });
    const QVector<RigNode> nodes = nodesOf(run);
    for (int id : ids)
        for (auto it = read.cbegin(); it != read.cend(); ++it)
            if (QString why; !it->text.isEmpty() && !namesFit(nodes, run.rowOf(id), it->formula, &why)) {
                *error = QString("%1: %2").arg(it.key(), why);
                return false;
            }
    for (auto it = offs.cbegin(); it != offs.cend(); ++it) {
        if (it->read->what != RigRead::OfNumber)
            continue;
        const int of = run.rowOf(backend.withKey(it->read->object));
        QStringList known;
        for (int up = of, steps = 0; up >= 0 && steps <= nodes.size(); ++steps, up = nodes[up].parent)
            known << nodes[up].rig->numbers.keys();
        if (!known.contains(it->read->number)) {
            known.removeDuplicates();
            *error = QString("reads.%1: %2 has no number \"%3\", nor has anything above it; %4").arg(it.key(), nameOf(run.stored()[of]), it->read->number,
                         known.isEmpty() ? QString("it knows none: give it one with the number operation") : "it knows " + known.join(", "))
                + didYouMean(it->read->number, known);
            return false;
        }
    }
    outcome->ids = ids;
    // What the numbers now come to, so that needn't be asked for.
    QJsonObject come;
    for (int id : ids)
        for (auto it = run.object(id).rig.numbers.cbegin(); it != run.object(id).rig.numbers.cend(); ++it)
            if (!it->isPlain() && ((!drives && read.contains(it.key())) || offs.contains(it.key())))
                come.insert(it.key(), it->value);
    if (ids.size() == 1 && !come.isEmpty())
        outcome->extra.insert("numbers", come);
    reportTroubles(run, ids, outcome);
    return true;
}

bool applyShapeOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    outcome->ids = ids;
    const QString name = op.value("name").toString(), rename = op.value("rename").toString();
    const bool remove = op.contains("remove");
    int from = -1, bone = -1;
    if (op.contains("from") && (from = run.resolve(op.value("from"), "from", error)) < 0)
        return false;
    if (op.contains("bone") && !op.value("bone").isNull()) {
        if ((bone = run.resolve(op.value("bone"), "bone", error)) < 0)
            return false;
        if (!run.object(bone).isBone()) {
            *error = QString("bone: %1 is no bone").arg(nameOf(run.object(bone)));
            return false;
        }
    }
    RigNumber weight;
    if (const QJsonValue given = op.value("weight"); given.isString()) {
        if (const QString why = readFormula(given.toString(), &weight); !why.isEmpty()) {
            *error = "weight: " + why;
            return false;
        }
    } else {
        weight.value = given.toDouble();
    }
    // The meshes first, each once however many share it.
    QHash<QString, PolyMesh> made;
    const PolyMesh taken = from < 0 ? PolyMesh() : shapedBy(run.object(from).mesh, shapeWeights(run.object(from)));
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (!object.hasMesh()) {
            *error = QString("%1 is %2, which has no shapes").arg(nameOf(object), kindOf(object));
            return false;
        }
        if (made.contains(object.meshId))
            continue;
        PolyMesh mesh = object.mesh;
        const ShapeKey *old = shapeNamed(mesh, name);
        if (!old && (remove || !rename.isEmpty())) {
            *error = QString("%1 has no shape \"%2\"").arg(nameOf(object), name);
            return false;
        }
        if (!rename.isEmpty() && rename != name && shapeNamed(mesh, rename)) {
            *error = QString("%1 has a shape \"%2\" already").arg(nameOf(object), rename);
            return false;
        }
        if (from >= 0 && taken.vertices.size() != mesh.vertices.size()) {
            *error = QString("from: %1 has %2 points and %3 has %4: a shape says where each point goes, so the two must have the same, as a duplicate does")
                         .arg(nameOf(run.object(from))).arg(taken.vertices.size()).arg(nameOf(object)).arg(mesh.vertices.size());
            return false;
        }
        if (!old && mesh.shapes.size() >= maxShapeKeys) {
            *error = QString("%1 has %2 shapes, the most a mesh can hold").arg(nameOf(object)).arg(maxShapeKeys);
            return false;
        }
        if (remove) {
            mesh.shapes.removeIf([&](const ShapeKey &shape) { return shape.name == name; });
        } else if (!rename.isEmpty()) {
            mesh.shapes[old - mesh.shapes.constData()].name = rename;
        } else if (from >= 0 || !old) {
            QVector<QVector3D> moves(mesh.vertices.size());
            for (qsizetype i = 0; from >= 0 && i < moves.size(); ++i)
                moves[i] = taken.vertices[i] - mesh.vertices[i];
            putShape(&mesh, shapeKeyOf(name, moves));
        }
        made.insert(object.meshId, mesh);
    }
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        const bool keyed = trackFor(object.tracks, {Channel::Shape, name});
        const RigShape now = object.rig.shapes.value(name);
        if (op.contains("weight") && keyed) {
            *error = QString("weight: %1's shape %2 has keys, which say how much of it shows: change those with {\"op\": \"key\", \"channel\": \"shape.%2\"}, or remove them "
                             "with unkey first").arg(nameOf(object), name);
            return false;
        }
        const Formula formula = op.contains("weight") ? weight.formula : now.formula;
        const QString text = op.contains("weight") ? weight.text : now.text;
        if (bone >= 0 && std::none_of(bendNames.cbegin(), bendNames.cend(), [&](const QString &bend) { return !text.isEmpty() && formula.uses(bend); })) {
            *error = "bone: a formula in weight says what its bend does, like \"min(bend / 90, 1)\"";
            return false;
        }
        const bool bent = bone >= 0 || (!op.contains("bone") && !now.bone.isEmpty());
        if (QString why; op.contains("weight") && !weight.text.isEmpty() && !namesFit(nodesOf(run), run.rowOf(id), weight.formula, &why, bent ? bendNames : QStringList())) {
            *error = "weight: " + why;
            if (!bent && std::any_of(bendNames.cbegin(), bendNames.cend(), [&](const QString &bend) { return weight.formula.uses(bend); }))
                *error = "weight: bend is how far a bone is bent: say which with bone";
            return false;
        }
    }
    for (int id : ids) {
        const PolyMesh mesh = made.value(run.object(id).meshId);
        // Those that share the mesh get it with the first of them, and are left
        // without the weights of what is gone. A new name goes for them all.
        if (mesh != run.object(id).mesh) {
            QList<int> users;
            for (const SceneObject &one : run.stored())
                if (one.meshId == run.object(id).meshId)
                    users << one.id;
            if (!rename.isEmpty() || remove)
                backend.editRigs(users, [&](SceneObject &one) {
                    one.mesh = mesh;
                    if (remove || rename == name) {
                        one.rig.shapes.remove(name);
                        one.tracks.removeIf([&](const Track &track) { return remove && track.of() == Keyed(Channel::Shape, name); });
                        return true;
                    }
                    if (one.rig.shapes.contains(name))
                        one.rig.shapes.insert(rename, one.rig.shapes.take(name));
                    for (Track &track : one.tracks)
                        if (track.of() == Keyed(Channel::Shape, name))
                            track.number = rename;
                    return true;
                });
            else
                backend.setMesh(id, mesh);
        }
    }
    if (op.contains("weight") || op.contains("bone"))
        backend.editRigs(QList<int>(ids.cbegin(), ids.cend()), [&](SceneObject &one) {
            RigShape shape = one.rig.shapes.value(name);
            if (op.contains("weight"))
                static_cast<RigNumber &>(shape) = weight;
            if (op.contains("bone"))
                shape.bone = bone >= 0 ? run.object(bone).key : QString();
            if (shape.text.isEmpty())
                shape.bone.clear();
            if (shape.text.isEmpty() && shape.value == 0)
                one.rig.shapes.remove(name);
            else
                one.rig.shapes.insert(name, shape);
            return true;
        });
    if (const ShapeKey *shape = shapeNamed(run.object(ids.first()).mesh, rename.isEmpty() ? name : rename)) {
        outcome->extra.insert("moves", movedBy(*shape));
        outcome->extra.insert("points", run.object(ids.first()).mesh.vertices.size());
    }
    return true;
}

bool applyAimOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    outcome->ids = ids;
    if (op.value("target").isNull() && op.contains("target")) {
        if (op.size() > 3) {
            *error = "target: null has it aim at nothing, so the rest says nothing";
            return false;
        }
        backend.stopAims(QSet<int>(ids.cbegin(), ids.cend()));
        return true;
    }
    int target = -1;
    if (op.contains("target") && (target = run.resolve(op.value("target"), "target", error)) < 0)
        return false;
    RigNumber share{1};
    if (const QJsonValue given = op.value("share"); given.isString()) {
        if (const QString why = readFormula(given.toString(), &share); !why.isEmpty()) {
            *error = "share: " + why;
            return false;
        }
    } else {
        share.value = given.toDouble(1);
        if (share.value < 0 || share.value > 1) {
            *error = "share: 0 for none of the turn to 1 for all of it";
            return false;
        }
    }
    RigSide side = RigSide::Z;
    if (op.contains("side") && !rigSideFromName(op.value("side").toString(), &side)) {
        *error = "side: x, -x, y, -y, z or -z, the side of it that faces the target";
        return false;
    }
    for (int id : ids) {
        const SceneObject object = run.object(id);
        if (target < 0 && !object.rig.aim.isSet()) {
            *error = QString("%1 aims at nothing yet: give target").arg(nameOf(object));
            return false;
        }
        const bool first = !object.rig.aim.isSet();
        RigAim aim = object.rig.aim;
        if (first) {
            aim.side = object.hasScale() ? RigSide::Z : RigSide::MinusZ;
            aim.level = !object.isBone();
        }
        if (target > 0) {
            const SceneObject &at = run.object(target);
            aim.target = at.key;
            // Its middle, unless told otherwise, along its own axes so that it goes and turns with it.
            aim.offset = QQuaternion::fromEulerAngles(at.rotation).conjugated().rotatedVector(centreOf(at) - at.position);
            for (int axis = 0; axis < 3; ++axis)
                aim.offset[axis] = float(std::round(double(aim.offset[axis]) * 1e4) / 1e4);
        }
        if (op.contains("offset"))
            aim.offset = vec(op.value("offset"));
        if (op.contains("side"))
            aim.side = side;
        aim.level = op.value("level").toBool(aim.level);
        if (op.contains("share"))
            aim.share = share;
        aim.most = op.value("most").toDouble(aim.most);
        if (!aim.share.text.isEmpty())
            if (QString why; !namesFit(nodesOf(run), run.rowOf(id), aim.share.formula, &why)) {
                *error = "share: " + why;
                return false;
            }

        // Tried on a copy, since whether it leads back to itself hangs on all the others.
        QVector<SceneObject> tried = run.stored();
        const int row = run.rowOf(id);
        tried[row].rig.aim = aim;
        const QVector<RigNode> asked = rigNodes(tried, false);
        QVector<RigNode> nodes = asked;
        rigOrder(&nodes);
        for (qsizetype one = 0; one < nodes.size(); ++one)
            if (nodes[one].aimed != asked[one].aimed || nodes[one].parent != asked[one].parent || nodes[one].path != asked[one].path
                || nodes[one].behind != asked[one].behind || nodes[one].target != asked[one].target || nodes[one].pole != asked[one].pole
                || nodes[one].after != asked[one].after) {
                *error = QString("target: %1 goes where %2 goes, or aims at it in turn, so it would lead back to itself")
                             .arg(nameOf(run.object(backend.withKey(aim.target))), nameOf(object));
                return false;
            }
        for (const RigNode &one : asked)
            if (one.limb.contains(row)) {
                *error = QString("%1 is bent by the reach of %2, which says how it is turned: aim the bone above or below that limb")
                             .arg(nameOf(object), nameOf(tried[&one - asked.constData()]));
                return false;
            }
        backend.editRigs({id}, [&](SceneObject &one) {
            const bool changes = !(one.rig.aim == aim);
            one.rig.aim = aim;
            return changes;
        });
    }
    reportTroubles(run, ids, outcome);
    return true;
}

bool applyReachOp(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    outcome->ids = ids;
    if (op.value("target").isNull() && op.contains("target")) {
        if (op.size() > 3) {
            *error = "target: null has it reach for nothing, so the rest says nothing";
            return false;
        }
        backend.editRigs(QList<int>(ids.cbegin(), ids.cend()), [](SceneObject &one) {
            const bool did = one.rig.reach.isSet();
            one.rig.reach = {};
            return did;
        });
        return true;
    }
    int target = -1, pole = -1;
    if (op.contains("target") && (target = run.resolve(op.value("target"), "target", error)) < 0)
        return false;
    if (op.contains("pole") && !op.value("pole").isNull() && (pole = run.resolve(op.value("pole"), "pole", error)) < 0)
        return false;
    QStringList straight;
    for (int id : ids) {
        const SceneObject object = run.object(id);
        if (!object.isBone()) {
            *error = QString("%1 is no bone: the one that reaches is the bone at the end of a limb, as a foot or a hand").arg(nameOf(object));
            return false;
        }
        if (target < 0 && !object.rig.reach.isSet()) {
            *error = QString("%1 reaches for nothing yet: give target").arg(nameOf(object));
            return false;
        }
        if (object.rig.follow.isSet() || object.rig.drivesChannel(Channel::Position) || object.rig.drivesChannel(Channel::Rotation)) {
            *error = QString("%1's place has %2, which the reach would overrule: remove that first")
                         .arg(nameOf(object), object.rig.follow.isSet() ? "a path" : "formulas");
            return false;
        }
        RigReach reach = object.rig.reach;
        if (target > 0)
            reach.target = run.object(target).key;
        if (op.contains("pole"))
            reach.pole = pole > 0 ? run.object(pole).key : QString();
        reach.bones = op.value("bones").toInt(reach.bones);
        reach.stretch = op.value("stretch").toBool(reach.stretch);
        reach.turn = op.value("turn").toBool(reach.turn);

        // Tried on a copy, since whether it can be done hangs on every other limb.
        QVector<SceneObject> tried = run.stored();
        const int row = run.rowOf(id);
        tried[row].rig.reach = reach;
        const QVector<RigNode> asked = rigNodes(tried, false);
        QVector<RigNode> nodes = asked;
        rigOrder(&nodes);
        const RigNode &node = asked[row];
        if (node.limb.size() < reach.bones) {
            const int above = node.limb.isEmpty() ? node.parent : asked[node.limb.first()].parent;
            *error = above >= 0 && tried[above].isBone()
                ? QString("bones: %1 is bent by another reach already, so %2 has only %3 above it").arg(nameOf(tried[above]), nameOf(object)).arg(node.limb.size())
                : QString("bones: %1 has only %2 above it to bend, not %3").arg(nameOf(object)).arg(node.limb.size()).arg(reach.bones);
            return false;
        }
        for (int bone : node.limb)
            if (tried[bone].rig.aim.isSet()) {
                *error = QString("%1 aims at another, and the reach would say how it is turned: stop its aim with target: null, or give fewer bones")
                             .arg(nameOf(tried[bone]));
                return false;
            }
        for (const auto &[field, row, key] : {std::tuple("target", node.target, reach.target), std::tuple("pole", node.pole, reach.pole)})
            if (row < 0 && !key.isEmpty()) {
                *error = QString("%1: %2 goes where %3 and its limb go, so it would lead back to itself; one with no parent, or the figure's own, will do")
                             .arg(field, nameOf(run.object(backend.withKey(key))), nameOf(object));
                return false;
            }
        for (qsizetype one = 0; one < nodes.size(); ++one)
            if (nodes[one].target != asked[one].target || nodes[one].pole != asked[one].pole || nodes[one].parent != asked[one].parent
                || nodes[one].after != asked[one].after || nodes[one].aimed != asked[one].aimed) {
                *error = QString("target: %1 and %2 would wait for each other").arg(nameOf(object), nameOf(tried[one]));
                return false;
            }
        QVector<QVector3D> joints;
        for (int bone : node.limb)
            joints << tried[bone].position;
        joints << object.position;
        if (reach.pole.isEmpty() && standsStraight(joints))
            straight << nameOf(object);
        backend.editRigs({id}, [&](SceneObject &one) {
            const bool changes = !(one.rig.reach == reach);
            one.rig.reach = reach;
            return changes;
        });
    }
    if (!straight.isEmpty())
        outcome->extra.insert("note", QString("The limb of %1 stands straight at rest, so it bends to the front of its first bone; bend it a little at "
                                              "rest, or give a pole, for another way.").arg(straight.join(" and ")));
    reportTroubles(run, ids, outcome);
    return true;
}

bool applyFollow(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    outcome->ids = ids;
    if (op.value("path").isNull() && op.contains("path")) {
        if (op.size() > 3) {
            *error = "path: null has it follow nothing, so the rest says nothing";
            return false;
        }
        backend.editRigs(QList<int>(ids.cbegin(), ids.cend()), [](SceneObject &one) {
            const bool did = one.rig.follow.isSet();
            one.rig.follow = {};
            one.rig.along = 0;
            one.rig.drives.removeIf([](const RigDrive &drive) { return drive.target.channel == Channel::Along; });
            one.tracks.removeIf([](const Track &track) { return track.channel == Channel::Along; });
            return did;
        });
        return true;
    }
    int path = -1, behind = -1;
    if (op.contains("path")) {
        if ((path = run.resolve(op.value("path"), "path", error)) < 0)
            return false;
        if (!run.object(path).mesh.curve) {
            *error = QString("path: %1 is no curve; make one with the curve operation").arg(nameOf(run.object(path)));
            return false;
        }
    }
    if (op.contains("behind") && !op.value("behind").isNull() && (behind = run.resolve(op.value("behind"), "behind", error)) < 0)
        return false;
    if (behind > 0 && !run.object(behind).rig.follow.isSet()) {
        *error = QString("behind: %1 follows no path itself").arg(nameOf(run.object(behind)));
        return false;
    }
    if (op.contains("along") && behind > 0) {
        *error = "give along or behind, not both: one that keeps behind another is as far along as that has it";
        return false;
    }
    // Several with a gap are a train: each keeps behind the one before it.
    const bool train = ids.size() > 1 && (op.contains("gap") || behind > 0);
    int before = behind;
    for (int id : ids) {
        const SceneObject object = run.object(id);
        if (path < 0 && !object.rig.follow.isSet()) {
            *error = QString("%1 follows no path yet: give path, a curve").arg(nameOf(object));
            return false;
        }
        if (object.rig.reach.isSet()) {
            *error = QString("%1 reaches for another, which a path would overrule: stop that with reach first").arg(nameOf(object));
            return false;
        }
        const QString pathKey = path > 0 ? run.object(path).key : object.rig.follow.path;
        if (id == path || pathKey == object.key || (path > 0 && backend.descendantsOf({id}).contains(path))) {
            *error = QString("path: %1 is under %2, so it would follow itself").arg(nameOf(run.object(path)), nameOf(object));
            return false;
        }
        for (int up = before, steps = 0; up > 0 && steps <= run.stored().size(); ++steps) {
            if (up == id) {
                *error = QString("behind: %1 keeps behind %2 already, so they would wait for each other")
                             .arg(nameOf(run.object(before)), nameOf(object));
                return false;
            }
            const QString next = run.object(up).rig.follow.behind;
            up = next.isEmpty() ? -1 : backend.withKey(next);
        }
        if (object.rig.drivesChannel(Channel::Position) || object.rig.drivesChannel(Channel::Rotation)) {
            *error = QString("%1's place has formulas, which the path would overrule: remove them with drive first").arg(nameOf(object));
            return false;
        }
        const bool keeps = before > 0;
        if (keeps && (trackFor(object.tracks, Channel::Along) || object.rig.drivesChannel(Channel::Along))) {
            *error = QString("behind: %1's along has %2 of its own: remove those first")
                         .arg(nameOf(object), trackFor(object.tracks, Channel::Along) ? "keys" : "a formula");
            return false;
        }
        if (op.contains("along") && !keeps && object.rig.drivesChannel(Channel::Along)) {
            *error = setRefused(object, Channel::Along);
            return false;
        }
        const QString behindKey = keeps ? run.object(before).key : QString();
        backend.editRigs({id}, [&](SceneObject &one) {
            RigFollow &follow = one.rig.follow;
            follow.path = pathKey;
            if (keeps || op.contains("behind") || train)
                follow.behind = behindKey;
            if (op.contains("gap"))
                follow.gap = op.value("gap").toDouble();
            if (op.contains("offset"))
                follow.offset = vec(op.value("offset"));
            if (op.contains("face"))
                follow.face = op.value("face").toBool();
            if (op.contains("turn"))
                follow.turn = vec(op.value("turn"));
            if (op.contains("along") && !keeps)
                one.rig.along = op.value("along").toDouble();
            return true;
        });
        if (train)
            before = id;
    }
    // How long the path is, which is what along goes by.
    const int on = backend.withKey(run.object(ids.first()).rig.follow.path);
    const RigPath measured(*run.object(on).mesh.curve, run.object(on).scale);
    outcome->extra.insert("path", QJsonObject{{"length", std::round(measured.length() * 1000) / 1000}, {"closed", measured.isClosed()}});
    reportTroubles(run, ids, outcome);
    return true;
}

} // namespace sceneops
