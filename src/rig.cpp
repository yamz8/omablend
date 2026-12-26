#include "rig.h"

#include <QQuaternion>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

#include "backend.h"
#include "curve.h"
#include "picking.h"
#include "shownscene.h"

namespace {
constexpr double none = std::numeric_limits<double>::quiet_NaN();
// How many numbers may lead to one another, one after the other: each takes
// some of the stack.
constexpr int maxDepth = 1000;

QQuaternion turned(const QVector3D &angles) { return QQuaternion::fromEulerAngles(angles).normalized(); }

bool near(const QVector3D &a, const QVector3D &b) {
    for (int i = 0; i < 3; ++i)
        if (std::abs(a[i] - b[i]) > 1e-5f * std::max(1.0f, std::abs(a[i])))
            return false;
    return true;
}

bool samePose(const Pose &a, const Pose &b) {
    for (Channel channel : {Channel::Position, Channel::Rotation, Channel::Scale, Channel::Color, Channel::Metallic, Channel::Roughness,
                            Channel::Emission, Channel::Strength, Channel::FieldOfView, Channel::Height, Channel::Focus, Channel::Blur, Channel::Visible})
        if (!near(channelValue(a, channel), channelValue(b, channel)))
            return false;
    return true;
}

bool hasFormulas(const SceneObject &object) {
    return std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) { return !one.formulas.isEmpty(); });
}

void place(SceneObject *object, const Pose &pose) {
    object->position = pose.position;
    object->rotation = pose.rotation;
    object->scale = pose.scale;
}
} // namespace

bool isRigNumberName(const QString &name) { return isFormulaName(name) && name != "value" && name != "along" && name != "frame"; }

bool rigTargetFromName(const QString &name, RigTarget *target) {
    const QString channel = name.section('.', 0, 0), axis = name.section('.', 1);
    if (!channelFromName(channel, &target->channel) || target->channel == Channel::Active)
        return false;
    target->axis = 0;
    if (channelSize(target->channel) == 1)
        return !name.contains('.');
    target->axis = int(QString(target->channel == Channel::Color ? "rgb" : "xyz").indexOf(axis));
    return axis.size() == 1 && target->axis >= 0;
}

QString rigTargetName(const RigTarget &target) {
    const QString name = channelName(target.channel);
    return channelSize(target.channel) == 1 ? name : name + '.' + QString(target.channel == Channel::Color ? "rgb" : "xyz")[target.axis];
}

bool Rig::drivesChannel(Channel channel) const {
    return std::any_of(drives.cbegin(), drives.cend(), [channel](const RigDrive &one) { return one.target.channel == channel; });
}

const RigDrive *Rig::drive(const RigTarget &target) const {
    for (const RigDrive &one : drives)
        if (one.target == target)
            return &one;
    return nullptr;
}

namespace {
const char *const sideNames[] = {"x", "-x", "y", "-y", "z", "-z"};
}
QString rigSideName(RigSide side) { return sideNames[int(side)]; }
bool rigSideFromName(const QString &name, RigSide *side) {
    for (int i = 0; i < 6; ++i)
        if (name == QLatin1String(sideNames[i])) {
            *side = RigSide(i);
            return true;
        }
    return false;
}

bool Rig::usesFrame() const {
    return std::any_of(drives.cbegin(), drives.cend(), [](const RigDrive &one) { return one.formula.uses("frame"); })
        || std::any_of(numbers.cbegin(), numbers.cend(), [](const RigNumber &one) { return one.formula.uses("frame"); })
        || std::any_of(shapes.cbegin(), shapes.cend(), [](const RigShape &one) { return one.formula.uses("frame"); }) || aim.share.formula.uses("frame");
}

RigPath::RigPath(const Curve &curve, const QVector3D &scale) : m_closed(curve.closed) {
    for (QVector3D place : curvePath(curve).places) {
        place *= scale;
        if (m_places.isEmpty() || (place - m_places.last()).length() > 1e-6f)
            m_places << place;
    }
    if (m_closed && m_places.size() > 1 && (m_places.first() - m_places.last()).length() > 1e-6f)
        m_places << m_places.first();
    if (m_places.size() < 2)
        return;
    double reach = 0;
    m_reach << 0;
    for (qsizetype i = 1; i < m_places.size(); ++i)
        m_reach << (reach += double((m_places[i] - m_places[i - 1]).length()));
    // At a place between two pieces it faces between the two, so that what
    // follows turns smoothly where the path is drawn in straight pieces.
    const qsizetype last = m_places.size() - 1;
    for (qsizetype i = 0; i <= last; ++i) {
        QVector3D in = i > 0 ? m_places[i] - m_places[i - 1] : m_closed ? m_places[last] - m_places[last - 1] : QVector3D();
        QVector3D out = i < last ? m_places[i + 1] - m_places[i] : m_closed ? m_places[1] - m_places[0] : QVector3D();
        QVector3D way = in.normalized() + out.normalized();
        if (way.length() < 1e-4f)
            way = out.isNull() ? in : out;
        const double flat = std::hypot(double(way.x()), double(way.z()));
        // Straight up or down it goes on facing as it did.
        double heading = flat > 1e-6 * way.length() ? qRadiansToDegrees(std::atan2(double(way.x()), double(way.z())))
                                                    : m_headings.isEmpty() ? 0 : m_headings.last();
        if (!m_headings.isEmpty())
            heading += 360 * std::round((m_headings.last() - heading) / 360);
        m_headings << heading;
        m_pitches << qRadiansToDegrees(std::atan2(double(way.y()), flat));
    }
}

void RigPath::at(double along, QVector3D *place, double *heading, double *pitch) const {
    if (m_reach.isEmpty()) {
        *place = m_places.value(0);
        *heading = *pitch = 0;
        return;
    }
    const double whole = length();
    double rounds = 0;
    if (m_closed) {
        rounds = std::floor(along / whole);
        along -= rounds * whole;
    }
    const auto next = std::upper_bound(m_reach.cbegin() + 1, m_reach.cend() - 1, along);
    const qsizetype to = next - m_reach.cbegin(), from = to - 1;
    const double t = (along - m_reach[from]) / (m_reach[to] - m_reach[from]);
    // Past either end t is outside 0 to 1, and it goes straight on.
    *place = m_places[from] + float(t) * (m_places[to] - m_places[from]);
    const double turn = std::clamp(t, 0.0, 1.0);
    *heading = m_headings[from] + (m_headings[to] - m_headings[from]) * turn + rounds * (m_headings.last() - m_headings.first());
    *pitch = m_pitches[from] + (m_pitches[to] - m_pitches[from]) * turn;
}

double RigScope::value(const Formula &formula, int row, double present, QString *why) const {
    Found found;
    return value(formula, row, {}, present, 0, &found, why);
}

bool RigScope::number(const QString &name, int row, double *result, QString *why) const {
    Found found;
    return number(name, row, false, 0, &found, result, why);
}

double RigScope::value(const Formula &formula, int row, const QString &own, double present, int depth, Found *known, QString *why) const {
    QVarLengthArray<double, 8> values;
    for (const QString &name : formula.names()) {
        double number = none;
        if (name == "frame") {
            number = m_frame;
        } else if (name == "value") {
            number = present;
        } else if (const qsizetype bend = m_bend ? bendNames.indexOf(name) : -1; bend >= 0) {
            number = (*m_bend)[size_t(bend)];
        } else if (name == "along") {
            int at = row;
            for (qsizetype steps = 0; at >= 0 && steps <= m_nodes.size() && !m_nodes[at].rig->follow.isSet(); ++steps)
                at = m_nodes[at].parent;
            if (at >= 0)
                number = m_alongs.value(at, none);
            else if (why && why->isEmpty())
                *why = "\"along\" is how far it has come along a path, and neither it nor anything above it follows one";
        } else if (!this->number(name, row, name == own, depth + 1, known, &number, why)) {
            return none;
        }
        values << number;
    }
    const double result = formula.value(values.constData());
    if (!std::isfinite(result) && why && why->isEmpty())
        *why = "it comes to no number, as a division by 0 does";
    return result;
}

bool RigScope::number(const QString &name, int row, bool aboveOnly, int depth, Found *known, double *result, QString *why) const {
    if (depth > maxDepth) {
        if (why && why->isEmpty())
            *why = QString("it leads through more than %1 numbers, one after the other").arg(maxDepth);
        return false;
    }
    int at = aboveOnly ? m_nodes[row].parent : row;
    for (qsizetype steps = 0; at >= 0 && steps <= m_nodes.size(); ++steps, at = m_nodes[at].parent) {
        const auto found = m_nodes[at].rig->numbers.constFind(name);
        if (found == m_nodes[at].rig->numbers.constEnd())
            continue;
        const Track *track = m_nodes[at].tracks ? trackFor(*m_nodes[at].tracks, {Channel::Number, name}) : nullptr;
        if (QVector3D keyed; track && valueAt(*track, m_frame, &keyed)) {
            *result = keyed.x();
            return true;
        }
        if (found->text.isEmpty()) {
            *result = found->value;
            return std::isfinite(*result);
        }
        // Many may lead to one number, so each is worked out once; met again
        // while it is still being worked out, it leads back to itself.
        const QPair<int, QString> which(at, name);
        if (const auto before = known->constFind(which); before != known->constEnd()) {
            if (!*before && why && why->isEmpty())
                *why = QString("\"%1\" leads back to itself").arg(name);
            *result = before->value_or(none);
            return std::isfinite(*result);
        }
        known->insert(which, std::nullopt);
        *result = value(found->formula, at, name, found->value, depth, known, why);
        known->insert(which, *result);
        return std::isfinite(*result);
    }
    if (why && why->isEmpty())
        *why = QString("there is no number \"%1\" on it or on anything above it").arg(name);
    return false;
}

double rigAlong(const QVector<RigNode> &nodes, const RigScope &scope, int row, double present, const QVector<double> &alongs) {
    const Rig &rig = *nodes[row].rig;
    if (nodes[row].behind >= 0)
        return alongs.value(nodes[row].behind) - rig.follow.gap;
    if (const RigDrive *drive = rig.drive({Channel::Along, 0}))
        if (const double driven = scope.value(drive->formula, row, present); std::isfinite(driven))
            return driven;
    return present;
}

void applyRig(const QVector<RigNode> &nodes, const RigScope &scope, int row, const Pose *parentRest, const Pose *path, double along,
              Pose *pose, QString *why) {
    const RigNode &node = nodes[row];
    const Rig &rig = *node.rig;
    pose->along = float(along);
    for (Channel channel : {Channel::Position, Channel::Rotation, Channel::Scale, Channel::Color, Channel::Metallic, Channel::Roughness,
                            Channel::Emission, Channel::Strength, Channel::FieldOfView, Channel::Height, Channel::Focus, Channel::Blur, Channel::Visible}) {
        if (!rig.drivesChannel(channel))
            continue;
        const QQuaternion parent = parentRest ? turned(parentRest->rotation) : QQuaternion();
        QVector3D value = channelValue(*pose, channel);
        if (channel == Channel::Position && parentRest)
            value = parent.inverted().rotatedVector(value - parentRest->position);
        else if (channel == Channel::Rotation)
            value = rig.within;
        for (const RigDrive &drive : rig.drives) {
            if (drive.target.channel != channel)
                continue;
            QString trouble;
            const double driven = scope.value(drive.formula, row, value[drive.target.axis], &trouble);
            if (std::isfinite(driven) && std::abs(driven) < 1e9)
                value[drive.target.axis] = float(driven);
            else if (why && why->isEmpty())
                *why = rigTargetName(drive.target) + ": " + (trouble.isEmpty() ? QString("it comes to too large a number") : trouble);
        }
        if (channel == Channel::Position && parentRest)
            value = parentRest->position + parent.rotatedVector(value);
        else if (channel == Channel::Rotation && parentRest && !parentRest->rotation.isNull())
            value = tidyAngles((parent * turned(value)).normalized().toEulerAngles());
        // What a channel can't be is taken to the nearest it can.
        else if (channel == Channel::Metallic || channel == Channel::Roughness)
            value.setX(std::clamp(value.x(), 0.0f, 1.0f));
        else if (channel == Channel::Emission || channel == Channel::Strength || channel == Channel::Focus || channel == Channel::Blur)
            value.setX(std::max(value.x(), 0.0f));
        else if (channel == Channel::FieldOfView)
            value.setX(std::clamp(value.x(), minFieldOfView, maxFieldOfView));
        else if (channel == Channel::Height)
            value.setX(std::clamp(value.x(), float(minParallelHeight), float(maxParallelHeight)));
        setChannelValue(pose, channel, value);
    }

    if (!rig.follow.isSet() || !path || !nodes[row].measured) {
        if (rig.follow.isSet() && why && why->isEmpty())
            *why = "the path it follows is gone, or is no curve any more";
        return;
    }
    QVector3D place;
    double heading = 0, pitch = 0;
    nodes[row].measured->at(along, &place, &heading, &pitch);
    const QQuaternion lies = turned(path->rotation), way = lies * turned({float(-pitch), float(heading), 0});
    pose->position = path->position + lies.rotatedVector(place) + way.rotatedVector(rig.follow.offset);
    if (!rig.follow.face)
        return;
    if (path->rotation.isNull() && rig.follow.turn.isNull() && !node.looksBack)
        pose->rotation = {float(-pitch), float(heading), 0};
    else if (path->rotation.isNull() && rig.follow.turn.isNull())
        pose->rotation = {float(pitch), float(heading + 180), 0};
    else
        pose->rotation = tidyAngles(((node.looksBack ? way * turned({0, 180, 0}) : way) * turned(rig.follow.turn)).normalized().toEulerAngles());
}

void applyAim(const QVector<RigNode> &nodes, const RigScope &scope, int row, const Pose &target, Pose *pose) {
    const RigAim &aim = nodes[row].rig->aim;
    const QQuaternion own = turned(pose->rotation);
    const QVector3D way = target.position + turned(target.rotation).rotatedVector(aim.offset) - pose->position;
    // At the very place it aims at there is no way to face.
    if (!(way.length() > 1e-6f))
        return;
    double share = aim.share.value;
    if (!aim.share.text.isEmpty())
        share = scope.value(aim.share.formula, row, share);
    share = std::isfinite(share) ? std::clamp(share, 0.0, 1.0) : 1;
    const QVector3D sides[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    const QVector3D side = sides[int(aim.side)];
    QQuaternion to;
    QVector3D angles;
    bool plain = false; // Whether the angles are known as they are.
    if (aim.level && side.y() == 0) {
        const double across = std::hypot(double(way.x()), double(way.z())), pitch = qRadiansToDegrees(std::atan2(double(way.y()), across));
        // How far round the side is from +Z.
        const double round = aim.side == RigSide::X ? 90 : aim.side == RigSide::MinusX ? -90 : aim.side == RigSide::MinusZ ? 180 : 0;
        // Straight up or down every heading faces it, and it keeps its own.
        const double heading = across < 1e-6 * double(way.length()) ? pose->rotation.y() + round : qRadiansToDegrees(std::atan2(double(way.x()), double(way.z())));
        plain = aim.side == RigSide::Z || aim.side == RigSide::MinusZ;
        angles = QVector3D(float(aim.side == RigSide::Z ? -pitch : pitch), float(std::remainder(heading - round, 360.0)), 0);
        to = plain ? turned(angles) : turned({float(-pitch), float(heading), 0}) * turned({0, float(-round), 0});
    } else {
        to = QQuaternion::rotationTo(own.rotatedVector(side), way.normalized()) * own;
    }
    const double between = 2 * qRadiansToDegrees(std::acos(std::min(1.0, std::abs(double(QQuaternion::dotProduct(own.normalized(), to.normalized()))))));
    if (between * share > aim.most)
        share = aim.most / between;
    if (share < 1)
        to = QQuaternion::slerp(own, to, float(share)), plain = false;
    pose->rotation = tidyAngles(plain ? angles : to.normalized().toEulerAngles());
}

bool aimSettles(const SceneObject &object) { return object.rig.aim.settles() && !object.isBone(); }

namespace {
// Whether what this row aims at waits for the row itself.
bool aimsAtItself(const QVector<RigNode> &nodes, int row) {
    QVector<bool> seen(nodes.size(), false);
    QVector<int> waiting{nodes[row].aimed};
    while (!waiting.isEmpty()) {
        const int at = waiting.takeLast();
        if (at < 0 || seen[at])
            continue;
        if (at == row)
            return true;
        seen[at] = true;
        const RigNode &node = nodes[at];
        waiting << node.parent << node.path << node.behind << node.target << node.pole << node.aimed << node.after;
    }
    return false;
}

// Parents first and so on, with the links that close a loop cut. `lost` is set when
// one of them was no aim.
QVector<int> orderOf(QVector<RigNode> *nodes, bool *lost) {
    const qsizetype count = nodes->size();
    QVector<int> order, waiting;
    order.reserve(count);
    enum : char { Untouched, Under, Done };
    QVector<char> state(count, Untouched);
    for (int first = 0; first < count; ++first) {
        waiting << first;
        while (!waiting.isEmpty()) {
            const int row = waiting.last();
            RigNode &node = (*nodes)[row];
            if (state[row] == Untouched) {
                state[row] = Under;
                for (int other : {node.parent, node.path, node.behind, node.target, node.pole, node.aimed})
                    if (other >= 0 && state[other] == Untouched)
                        waiting << other;
                for (int other : std::as_const(node.after))
                    if (state[other] == Untouched)
                        waiting << other;
                continue;
            }
            waiting.removeLast();
            if (state[row] == Done)
                continue;
            // One not done by now waits for this one: a loop.
            for (int *other : {&node.parent, &node.path, &node.behind, &node.target, &node.pole, &node.aimed})
                if (*other >= 0 && state[*other] != Done) {
                    *lost |= other != &node.aimed;
                    *other = -1;
                }
            *lost |= node.after.removeIf([&](int other) { return state[other] != Done; }) > 0;
            state[row] = Done;
            order << row;
        }
    }
    return order;
}
} // namespace

QVector<int> rigOrder(QVector<RigNode> *nodes) {
    const QVector<RigNode> asked = *nodes;
    bool lost = false;
    const QVector<int> order = orderOf(nodes, &lost);
    if (!lost || std::none_of(asked.cbegin(), asked.cend(), [](const RigNode &node) { return node.aimed >= 0; }))
        return order;
    // Which link closes a loop hangs on where it is entered, and an aim gives way
    // before a parent or a path does, wherever they are in the list.
    *nodes = asked;
    for (int row = 0; row < asked.size(); ++row)
        if (asked[row].aimed >= 0 && aimsAtItself(asked, row))
            (*nodes)[row].aimed = -1;
    return orderOf(nodes, &lost);
}

bool hasRig(const SceneObject &object) { return !object.rig.isEmpty() || hasFormulas(object); }

bool hasRigs(const QVector<SceneObject> &objects) { return std::any_of(objects.cbegin(), objects.cend(), hasRig); }

bool changesWithFrame(const SceneObject &object) {
    // An aim that isn't stored is only there in what is shown, so that is made anew.
    return !object.tracks.isEmpty() || object.rig.usesFrame() || (object.rig.aim.isSet() && !aimSettles(object))
        || std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) {
               return std::any_of(one.formulas.cbegin(), one.formulas.cend(), [](const RigNumber &number) { return number.formula.uses("frame"); });
           });
}

QVector<int> dropLostPaths(QVector<SceneObject> *objects) {
    const QVector<SceneObject> &list = std::as_const(*objects);
    QSet<QString> keys;
    for (const SceneObject &object : list)
        keys << object.key;
    QVector<int> dropped;
    for (int row = 0; row < list.size(); ++row) {
        const RigFollow follow = list[row].rig.follow;
        const RigReach reach = list[row].rig.reach;
        const bool lost = reach.isSet() && !keys.contains(reach.target);
        if (lost || (!reach.pole.isEmpty() && !keys.contains(reach.pole))) {
            if (lost)
                (*objects)[row].rig.reach = {};
            else
                (*objects)[row].rig.reach.pole.clear();
            dropped << row;
        }
        if (list[row].rig.aim.isSet() && !keys.contains(list[row].rig.aim.target)) {
            (*objects)[row].rig.aim = {};
            if (dropped.isEmpty() || dropped.last() != row)
                dropped << row;
        }
        const QMap<QString, RigShape> shapes = list[row].rig.shapes;
        for (auto it = shapes.cbegin(); it != shapes.cend(); ++it)
            if (!it->bone.isEmpty() && !keys.contains(it->bone)) {
                (*objects)[row].rig.shapes[it.key()].bone.clear();
                if (dropped.isEmpty() || dropped.last() != row)
                    dropped << row;
            }
        if (follow.isSet() && !keys.contains(follow.path)) {
            (*objects)[row].rig.follow = {};
            (*objects)[row].rig.along = 0;
        } else if (!follow.behind.isEmpty() && !keys.contains(follow.behind)) {
            (*objects)[row].rig.follow.behind.clear();
        } else {
            continue;
        }
        if (dropped.isEmpty() || dropped.last() != row)
            dropped << row;
    }
    return dropped;
}

bool canKey(const SceneObject &object, const Keyed &channel) {
    if (channel.channel == Channel::Shape)
        return object.hasMesh() && shapeNamed(object.mesh, channel.number) && object.rig.shapes.value(channel.number).text.isEmpty();
    if (channel.channel != Channel::Number)
        return channelFits(channel.channel, object.hasMesh(), object.isLight(), object.isCamera());
    const auto found = object.rig.numbers.constFind(channel.number);
    return found != object.rig.numbers.cend() && found->text.isEmpty();
}

double numberAt(const SceneObject &object, const QString &name, double frame) {
    QVector3D keyed;
    const Track *track = trackFor(object.tracks, {Channel::Number, name});
    return track && valueAt(*track, frame, &keyed) ? keyed.x() : object.rig.numbers.value(name).value;
}

double shapeAt(const SceneObject &object, const QString &name, double frame) {
    QVector3D keyed;
    const Track *track = trackFor(object.tracks, {Channel::Shape, name});
    return track && valueAt(*track, frame, &keyed) ? keyed.x() : object.rig.shapes.value(name).value;
}

bool dropLostNumberKeys(SceneObject *object) {
    return object->tracks.removeIf([object](const Track &track) {
        return track.channel == Channel::Number && !object->rig.numbers.contains(track.number);
    }) > 0;
}

void exchangePaths(Rig *rig, const QHash<QString, QString> &keys) {
    rig->follow.path = keys.value(rig->follow.path, rig->follow.path);
    rig->follow.behind = keys.value(rig->follow.behind, rig->follow.behind);
    rig->reach.target = keys.value(rig->reach.target, rig->reach.target);
    rig->reach.pole = keys.value(rig->reach.pole, rig->reach.pole);
    rig->aim.target = keys.value(rig->aim.target, rig->aim.target);
    for (RigShape &shape : rig->shapes)
        shape.bone = keys.value(shape.bone, shape.bone);
}

namespace {
// The limbs of those that reach, and who has to wait for them. A bone is bent by
// one of them at most, and none reaches for what its own limb carries.
void findLimbs(const QVector<SceneObject> &objects, const QHash<QString, int> &rows, QVector<RigNode> *nodes) {
    QVector<int> ends; // By row, the end of the limb it is a bone of.
    for (int row = 0; row < objects.size(); ++row) {
        const RigReach &reach = objects[row].rig.reach;
        if (!reach.isSet() || !objects[row].isBone())
            continue;
        if (ends.isEmpty())
            ends.fill(-1, objects.size());
        RigNode &node = (*nodes)[row];
        for (int up = node.parent; up >= 0 && up != row && node.limb.size() < reach.bones; up = (*nodes)[up].parent) {
            if (!objects[up].isBone() || objects[up].rig.reach.isSet() || ends[up] >= 0)
                break;
            ends[up] = row;
            node.limb.prepend(up);
        }
        const auto carries = [&](int other) {
            for (qsizetype steps = 0; other >= 0 && steps <= objects.size(); ++steps, other = (*nodes)[other].parent)
                if (other == row || ends[other] == row)
                    return true;
            return false;
        };
        node.target = rows.value(reach.target, -1);
        node.pole = reach.pole.isEmpty() ? -1 : rows.value(reach.pole, -1);
        if (carries(node.target))
            node.target = -1;
        if (carries(node.pole))
            node.pole = -1;
    }
    if (ends.isEmpty())
        return;
    for (int row = 0; row < objects.size(); ++row) {
        RigNode &node = (*nodes)[row];
        for (int other : {node.parent, node.path, node.target, node.pole, node.aimed})
            if (const int end = other < 0 ? -1 : ends[other]; end >= 0 && end != row && end != ends[row] && !node.after.contains(end))
                node.after << end;
    }
}
} // namespace

QVector<RigNode> rigNodes(const QVector<SceneObject> &objects) {
    const QVector<int> parents = parentRows(objects);
    QHash<QString, int> rows;
    for (const SceneObject &object : objects)
        if (object.rig.follow.isSet() || object.rig.reach.isSet() || object.rig.aim.isSet())
            for (const QString &key : {object.rig.follow.path, object.rig.follow.behind, object.rig.reach.target, object.rig.reach.pole, object.rig.aim.target})
                if (!key.isEmpty())
                    rows.insert(key, -1);
    if (!rows.isEmpty())
        for (int row = 0; row < objects.size(); ++row)
            if (const auto found = rows.find(objects[row].key); found != rows.end())
                *found = row;
    QHash<int, std::shared_ptr<const RigPath>> measured;
    QVector<RigNode> nodes(objects.size());
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        RigNode &node = nodes[row];
        node.rig = &object.rig;
        node.parent = parents[row];
        node.looksBack = !object.hasScale();
        if (object.rig.aim.isSet())
            node.aimed = rows.value(object.rig.aim.target, -1);
        if (!object.rig.follow.isSet())
            continue;
        node.path = rows.value(object.rig.follow.path, -1);
        node.behind = object.rig.follow.behind.isEmpty() ? -1 : rows.value(object.rig.follow.behind, -1);
        if (node.path < 0 || !objects[node.path].mesh.curve)
            continue;
        auto &path = measured[node.path];
        if (!path)
            path = std::make_shared<RigPath>(*objects[node.path].mesh.curve, objects[node.path].scale);
        node.measured = path;
    }
    findLimbs(objects, rows, &nodes);
    return nodes;
}

namespace {
// Sets the inputs of an object's recipes that are formulas; whether any changed.
bool setInputs(SceneObject *object, const RigScope &scope, int row) {
    bool changed = false;
    const QVector<Modifier> &modifiers = std::as_const(object->modifiers);
    for (qsizetype i = 0; i < modifiers.size(); ++i) {
        const QMap<QString, RigNumber> formulas = modifiers[i].formulas;
        for (auto it = formulas.cbegin(); it != formulas.cend(); ++it) {
            const RecipeInput *input = modifiers[i].recipe ? modifiers[i].recipe->input(it.key()) : nullptr;
            if (!input)
                continue;
            const double present = modifiers[i].numbers.value(it.key(), input->value);
            const double driven = scope.value(it->formula, row, present);
            if (!std::isfinite(driven) || input->fitted(driven) == present)
                continue;
            object->modifiers[i].numbers.insert(it.key(), input->fitted(driven));
            changed = true;
        }
    }
    return changed;
}
} // namespace

QVector<int> settleRigs(QVector<SceneObject> *objects) {
    const QVector<SceneObject> before = *objects; // The rigs are read from this one.
    if (!hasRigs(before))
        return {};
    QVector<RigNode> nodes = rigNodes(before);
    const QVector<int> order = rigOrder(&nodes);
    QVector<double> alongs(before.size(), 0);
    const RigScope scope(nodes, alongs, 1);
    QVector<Pose> rest(before.size());
    QVector<bool> moved(before.size(), false);
    QVector<int> changed;
    for (int row : order) {
        const SceneObject &object = before[row];
        const RigNode &node = nodes[row];
        const Pose stored = restPose(object);
        Pose pose = stored;
        // Moved by its own formulas, a parent takes its children along; made
        // larger by them it doesn't, as their sizes are for them to say.
        if (node.parent >= 0 && moved[node.parent]) {
            SceneObject from = before[node.parent], to = from;
            place(&to, rest[node.parent]);
            to.scale = from.scale;
            const SceneObject taken = carried(object, from, to);
            pose.position = taken.position;
            pose.rotation = taken.rotation;
        }
        if (object.rig.follow.isSet())
            alongs[row] = rigAlong(nodes, scope, row, object.rig.along, alongs);
        if (object.rig.acts())
            applyRig(nodes, scope, row, node.parent >= 0 ? &rest[node.parent] : nullptr, node.path >= 0 ? &rest[node.path] : nullptr,
                     alongs[row], &pose);
        if (node.aimed >= 0 && aimSettles(object))
            applyAim(nodes, scope, row, rest[node.aimed], &pose);
        bool differs = false;
        if (samePose(pose, stored)) {
            pose = stored;
        } else {
            moved[row] = !near(pose.position, stored.position) || !near(pose.rotation, stored.rotation);
            setPose(&(*objects)[row], pose);
            differs = true;
        }
        rest[row] = pose;
        if (hasFormulas(object) && setInputs(&(*objects)[row], scope, row))
            differs = true;
        for (auto it = object.rig.numbers.cbegin(); it != object.rig.numbers.cend(); ++it) {
            double value = 0;
            if (!it->text.isEmpty() && scope.number(it.key(), row, &value) && value != it->value) {
                (*objects)[row].rig.numbers[it.key()].value = value;
                differs = true;
            }
        }
        RigScope still = scope;
        still.setBend(std::array<double, 4>{});
        for (auto it = object.rig.shapes.cbegin(); it != object.rig.shapes.cend(); ++it) {
            const double value = it->text.isEmpty() ? it->value : (it->bone.isEmpty() ? scope : still).value(it->formula, row, it->value);
            if (std::isfinite(value) && value != it->value) {
                (*objects)[row].rig.shapes[it.key()].value = value;
                differs = true;
            }
        }
        if (object.rig.follow.isSet() && std::abs(alongs[row] - object.rig.along) > 1e-9) {
            (*objects)[row].rig.along = alongs[row];
            differs = true;
        }
        if (differs)
            changed << row;
    }
    return changed;
}

void settleInputs(QVector<SceneObject> *shown, const QVector<double> &alongs, double frame) {
    const QVector<SceneObject> objects = *shown;
    if (!hasRigs(objects))
        return;
    QVector<RigNode> nodes = rigNodes(objects);
    for (int row = 0; row < objects.size(); ++row)
        nodes[row].tracks = &objects[row].tracks;
    const RigScope scope(nodes, alongs, frame);
    for (int row = 0; row < objects.size(); ++row) {
        const Rig &rig = objects[row].rig;
        if (rig.follow.isSet() && alongs.value(row, rig.along) != rig.along)
            (*shown)[row].rig.along = alongs[row];
        if (hasFormulas(objects[row]))
            setInputs(&(*shown)[row], scope, row);
        for (auto it = rig.numbers.cbegin(); it != rig.numbers.cend(); ++it)
            if (double value = 0; (!it->text.isEmpty() || trackFor(objects[row].tracks, {Channel::Number, it.key()}))
                && scope.number(it.key(), row, &value) && value != it->value)
                (*shown)[row].rig.numbers[it.key()].value = value;
    }
}

namespace {
// How far a bone is turned from rest against what it hangs from: all of it, and
// about each of its own ways.
std::array<double, 4> bendOf(const QVector<SceneObject> &rest, const QVector<SceneObject> &shown, int bone, int parent) {
    const auto within = [&](const QVector<SceneObject> &objects) {
        const QQuaternion own = QQuaternion::fromEulerAngles(objects[bone].rotation);
        return parent < 0 ? own : QQuaternion::fromEulerAngles(objects[parent].rotation).conjugated() * own;
    };
    QQuaternion turn = (within(rest).conjugated() * within(shown)).normalized();
    // The same turn the shorter way round.
    if (turn.scalar() < 0)
        turn = -turn;
    const double cosine = turn.scalar(), sine = turn.vector().length();
    std::array<double, 4> bend{qRadiansToDegrees(2 * std::atan2(sine, cosine))};
    for (int i = 0; i < 3; ++i)
        bend[size_t(i) + 1] = qRadiansToDegrees(2 * std::atan2(double(turn.vector()[i]), cosine));
    // A bone at rest is bent by nothing, and not by what rounding leaves.
    for (double &one : bend)
        one = std::round(one * 1000) / 1000;
    return bend;
}
} // namespace

void settleShapes(const QVector<SceneObject> &rest, QVector<SceneObject> *shown, const QVector<double> &alongs, double frame) {
    const auto shapes = [](const SceneObject &object) { return !object.mesh.shapes.isEmpty() && (!object.rig.shapes.isEmpty() || !object.tracks.isEmpty()); };
    if (rest.size() != shown->size() || std::none_of(rest.cbegin(), rest.cend(), shapes))
        return;
    const QVector<SceneObject> objects = *shown;
    QVector<RigNode> nodes;
    QVector<int> parents;
    QHash<QString, int> rows;
    for (int row = 0; row < objects.size(); ++row) {
        if (!shapes(objects[row]))
            continue;
        QMap<QString, RigShape> now = objects[row].rig.shapes;
        for (const Track &track : objects[row].tracks)
            if (track.channel == Channel::Shape && shapeNamed(objects[row].mesh, track.number))
                now[track.number].value = shapeAt(objects[row], track.number, frame);
        for (RigShape &shape : now) {
            if (shape.text.isEmpty())
                continue;
            if (nodes.isEmpty()) {
                nodes = rigNodes(objects);
                for (int each = 0; each < objects.size(); ++each)
                    nodes[each].tracks = &objects[each].tracks;
                parents = parentRows(objects);
            }
            RigScope scope(nodes, alongs, frame);
            if (!shape.bone.isEmpty()) {
                if (rows.isEmpty())
                    for (int each = 0; each < objects.size(); ++each)
                        rows.insert(objects[each].key, each);
                const int bone = rows.value(shape.bone, -1);
                scope.setBend(bone < 0 ? std::array<double, 4>{} : bendOf(rest, objects, bone, parents[bone]));
            }
            if (const double value = scope.value(shape.formula, row, shape.value); std::isfinite(value))
                shape.value = value;
        }
        // Told apart by what they come to, which == leaves out for a formula.
        bool differs = now.size() != objects[row].rig.shapes.size();
        for (auto it = now.cbegin(); !differs && it != now.cend(); ++it)
            differs = it->value != objects[row].rig.shapes.value(it.key()).value;
        if (differs)
            (*shown)[row].rig.shapes = now;
    }
}

QStringList rigTroubles(const QVector<SceneObject> &objects, int row) { return rigTroubles(objects, QVector<int>{row}).value(row); }

QHash<int, QStringList> rigTroubles(const QVector<SceneObject> &objects, const QVector<int> &rows) {
    QHash<int, QStringList> all;
    if (std::none_of(rows.cbegin(), rows.cend(), [&](int row) { return hasRig(objects[row]); }))
        return all;
    const QVector<RigNode> asked = rigNodes(objects);
    QVector<RigNode> nodes = asked;
    rigOrder(&nodes);
    QVector<double> alongs;
    alongs.reserve(objects.size());
    for (const SceneObject &one : objects)
        alongs << one.rig.along;
    const RigScope scope(nodes, alongs, 1);
    for (const int row : rows) {
        const SceneObject &object = objects[row];
        if (!hasRig(object))
            continue;
        QStringList troubles;
        if (nodes[row].path != asked[row].path || nodes[row].behind != asked[row].behind)
            troubles << "what it follows follows it in turn, so it stays where it is";
        if (object.rig.aim.isSet()) {
            if (nodes[row].aimed < 0)
                troubles << "what it aims at is gone or goes where it goes, so it faces as it did";
            if (std::any_of(asked.cbegin(), asked.cend(), [&](const RigNode &one) { return one.limb.contains(row); }))
                troubles << "a reach bends it, which says how it is turned, so its aim does nothing";
            if (nodes[row].aimed >= 0 && aimSettles(object)) {
                const bool keyed = trackFor(object.tracks, Channel::Rotation);
                const bool driven = std::any_of(object.rig.drives.cbegin(), object.rig.drives.cend(), [](const RigDrive &drive) { return rigTargetName(drive.target).startsWith("rotation"); });
                if (keyed || driven)
                    troubles << QString("aim says its whole turn, so the %1 on its rotation %2 nothing: give the aim a share or most, or aim a parent of it instead")
                                    .arg(keyed && driven ? "keys and the formula" : keyed ? "keys" : "formula", keyed ? "do" : "does");
            }
        }
        if (!object.rig.follow.behind.isEmpty() && asked[row].behind < 0)
            troubles << "the one it is to keep behind is gone";
        if (const RigReach &reach = object.rig.reach; reach.isSet()) {
            if (!object.isBone())
                troubles << "only a bone reaches, so its reach does nothing";
            else if (asked[row].limb.isEmpty())
                troubles << "it has no bone above it that is free to bend, so it can't reach";
            else if (asked[row].limb.size() < reach.bones)
                troubles << QString("it is to bend %1 bones and only %2 above it are free to").arg(reach.bones).arg(asked[row].limb.size());
            if (object.isBone() && nodes[row].target < 0)
                troubles << "what it reaches for is gone or goes where it goes, so it stays as it is";
            if (object.isBone() && !reach.pole.isEmpty() && nodes[row].pole < 0)
                troubles << "the pole of its reach is gone or goes where it goes, so it counts for nothing";
        }
        const auto check = [&](const QString &name, const Formula &formula) {
            QString why;
            if (!std::isfinite(scope.value(formula, row, 0, &why)))
                troubles << QString("%1: %2").arg(name, why);
        };
        for (auto it = object.rig.numbers.cbegin(); it != object.rig.numbers.cend(); ++it) {
            QString why;
            double value = 0;
            if (!scope.number(it.key(), row, &value, &why))
                troubles << QString("%1: %2").arg(it.key(), why);
        }
        for (const RigDrive &drive : object.rig.drives)
            check(rigTargetName(drive.target), drive.formula);
        if (!object.rig.aim.share.text.isEmpty())
            check("the share of its aim", object.rig.aim.share.formula);
        for (auto it = object.rig.shapes.cbegin(); it != object.rig.shapes.cend(); ++it) {
            if (it->text.isEmpty())
                continue;
            RigScope bent = scope;
            if (!it->bone.isEmpty())
                bent.setBend(std::array<double, 4>{});
            QString why;
            if (!std::isfinite(bent.value(it->formula, row, 0, &why)))
                troubles << QString("shape.%1: %2").arg(it.key(), why);
        }
        for (const Modifier &modifier : object.modifiers)
            for (auto it = modifier.formulas.cbegin(); it != modifier.formulas.cend(); ++it)
                check(it.key(), it->formula);
        if (object.rig.follow.isSet() && !asked[row].measured)
            troubles << "the path it follows is gone, or is no curve any more";
        if (!troubles.isEmpty())
            all.insert(row, troubles);
    }
    return all;
}
