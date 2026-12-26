#include "rig.h"

#include <QJsonArray>
#include <QMultiHash>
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

// The angles that say a turn. Those of a turn about one axis alone are had back
// all the way round, where the usual way folds them past a quarter turn.
QVector3D anglesOf(QQuaternion turn) {
    turn.normalize();
    if (turn.scalar() < 0)
        turn = -turn;
    const QVector3D way = turn.vector();
    for (int axis = 0; axis < 3; ++axis) {
        QVector3D aside = way;
        aside[axis] = 0;
        if (aside.length() > 1e-6f)
            continue;
        QVector3D angles;
        angles[axis] = float(qRadiansToDegrees(2 * std::atan2(double(way[axis]), double(turn.scalar()))));
        return angles;
    }
    return tidyAngles(turn.toEulerAngles());
}

// The row whose number of a name a row knows, or -1.
int ownerOf(const QVector<RigNode> &nodes, const QString &name, int row, bool aboveOnly) {
    int at = aboveOnly ? nodes[row].parent : row;
    for (qsizetype steps = 0; at >= 0 && steps <= nodes.size(); ++steps, at = nodes[at].parent)
        if (nodes[at].rig->numbers.contains(name))
            return at;
    return -1;
}
// That of the nearest that follows a path, itself or one above, or -1.
int followerOf(const QVector<RigNode> &nodes, int row) {
    for (qsizetype steps = 0; row >= 0 && steps <= nodes.size(); ++steps, row = nodes[row].parent)
        if (nodes[row].rig->follow.isSet())
            return row;
    return -1;
}
// A number of another object counts for as many as this, as each of them takes
// more work to look up.
constexpr int readDepth = 10;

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

void putParts(Pose *to, const Pose &from, int parts) {
    const Pose had = *to;
    if (parts & LooksPart) {
        *to = from;
        to->position = had.position, to->along = had.along;
        to->rotation = had.rotation;
        to->scale = had.scale;
    }
    if (parts & PlacePart)
        to->position = from.position, to->along = from.along;
    if (parts & TurnPart)
        to->rotation = from.rotation;
    if (parts & SizePart)
        to->scale = from.scale;
}

RigPart rigPartOf(Channel channel) {
    switch (channel) {
    case Channel::Position:
    case Channel::Along: return PlacePart;
    case Channel::Rotation: return TurnPart;
    case Channel::Scale: return SizePart;
    default: return LooksPart;
    }
}

QJsonObject RigRead::json(const std::function<QJsonValue(const QString &)> &named) const {
    if (what == Distance)
        return {{"distance", QJsonArray{named(object), named(other)}}};
    if (what == OfNumber)
        return {{"object", named(object)}, {"number", number}};
    QJsonObject said{{"object", named(object)}, {"channel", rigTargetName(target)}};
    if (space == World)
        said.insert("space", "world");
    else if (space == Object)
        said.insert("from", named(other));
    return said;
}

QString RigRead::text(const std::function<QString(const QString &)> &named) const {
    if (what == Distance)
        return QString("distance(%1, %2)").arg(named(object), named(other));
    const QString said = named(object) + '.' + (what == OfNumber ? number : rigTargetName(target));
    return space == World ? said + " (world)" : space == Object ? said + QString(" (from %1)").arg(named(other)) : said;
}

QString RigRead::take(const QJsonObject &json) {
    *this = RigRead();
    if (json.contains("distance")) {
        if (json.size() > 1)
            return "distance is between where the two are in the scene, and takes nothing beside it: no space, from, object or channel";
        what = Distance;
        return json.value("distance").toArray().size() == 2 ? QString() : QString("distance is between two objects: [\"Door\", \"Visitor\"]");
    }
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!QStringList{"object", "channel", "number", "space", "from"}.contains(it.key()))
            return QString("there is no \"%1\" in what is read; it has distance alone, or object with channel or number, and space or from").arg(it.key());
    if (!json.contains("object"))
        return "say what to read: {\"distance\": [\"Door\", \"Visitor\"]}, {\"object\": \"Crank\", \"channel\": \"rotation.x\"} or {\"object\": \"Sofa\", \"number\": \"width\"}";
    if (json.contains("channel") == json.contains("number"))
        return "say one of channel, like \"position.y\", and number, like \"width\"";
    QString name = json.value("channel").toString();
    if (json.contains("number") || name.startsWith("number.")) {
        what = OfNumber;
        number = json.contains("number") ? json.value("number").toString() : name.mid(7);
        if (!isRigNumberName(number))
            return QString("number: \"%1\" can't be the name of a number").arg(number);
    } else if (!rigTargetFromName(name, &target)) {
        Channel channel;
        const QString first = name.section('.', 0, 0);
        if (channelFromName(first, &channel) && channel != Channel::Active && channelSize(channel) > 1)
            return QString("channel: %1 is three numbers: say which, as in \"%1.%2\"").arg(first, channel == Channel::Color ? "r" : "x");
        if (name.startsWith("shape."))
            return "channel: how much of a shape shows can't be read: read what says it, as a number of its object that its weight and this both go by";
        return QString("channel: \"%1\" can't be read; those are position.x, rotation.y, scale.z, color.r and the like, and metallic, roughness, emission, "
                       "strength, fov, height, focus, blur, visible and along").arg(name);
    }
    if (!json.contains("space") && !json.contains("from"))
        return {};
    if (json.contains("space") && json.contains("from"))
        return "give space or from, not both: from is another object to measure by";
    const bool sized = what == OfChannel && target.channel == Channel::Scale;
    if (what != OfChannel || (target.channel != Channel::Position && target.channel != Channel::Rotation && !(sized && json.contains("space"))))
        return json.contains("from") ? QString("from: only a position or a rotation is measured from an object") : QString("space: only a position, a rotation or a scale has one");
    if (json.contains("from")) {
        space = Object;
        return {};
    }
    const QString by = json.value("space").toString();
    space = by == "world" ? World : Parent;
    return by == "world" || by == "parent" ? QString() : QString("space: parent, as a formula on the channel has it, or world");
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
            const int at = followerOf(m_nodes, row);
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
        if (found->isPlain()) {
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
        const RigReads *reads = found->read ? m_nodes[at].reads.get() : nullptr;
        *result = found->read ? (reads ? readOff(*found->read, *reads, depth, known, why) : none) : value(found->formula, at, name, found->value, depth, known, why);
        known->insert(which, *result);
        return std::isfinite(*result);
    }
    if (why && why->isEmpty())
        *why = QString("there is no number \"%1\" on it or on anything above it").arg(name);
    return false;
}

double RigScope::readOff(const RigRead &read, const RigReads &reads, int depth, Found *known, QString *why) const {
    const int row = reads.rows.value(read.object, -1), other = read.other.isEmpty() ? -1 : reads.rows.value(read.other, -1);
    if (row < 0 || (other < 0 && !read.other.isEmpty())) {
        if (why && why->isEmpty())
            *why = "what it reads is gone";
        return none;
    }
    if (read.what == RigRead::OfNumber) {
        double value = none;
        QString trouble;
        if (!number(read.number, row, false, depth + readDepth, known, &value, &trouble) && why && why->isEmpty())
            *why = trouble.startsWith("of what") ? trouble : "of what it reads, " + trouble;
        return value;
    }
    if (!m_seen)
        return none;
    const QVector<Pose> &poses = m_seen->poses;
    if (read.what == RigRead::Distance)
        return double((poses[row].position - poses[other].position).length());
    const Channel channel = read.target.channel;
    if (channel == Channel::Along)
        return m_alongs.value(row, none);
    if (read.space == RigRead::Parent && (channel == Channel::Position || channel == Channel::Rotation || channel == Channel::Scale))
        return double(within(row, channel, reads)[read.target.axis]);
    if (read.space == RigRead::Object) {
        const QQuaternion back = turned(poses[other].rotation).inverted();
        const QVector3D from = channel == Channel::Position ? back.rotatedVector(poses[row].position - poses[other].position)
                                                            : anglesOf(back * turned(poses[row].rotation));
        return double(from[read.target.axis]);
    }
    return double(channelValue(poses[row], channel)[read.target.axis]);
}

QVector3D RigScope::within(int row, Channel channel, const RigReads &reads) const {
    const RigNode &node = m_nodes[row];
    const Pose &shown = m_seen->poses[row], &own = m_seen->own[row];
    // What is put in its place after its parent has taken it along has no place of
    // its own to go by, so it is measured as it is shown.
    const bool put = (node.rig->follow.isSet() && node.path >= 0 && node.measured) || reads.ends[row] >= 0 || (node.target >= 0 && !node.limb.isEmpty())
        || (channel == Channel::Rotation && node.aimed >= 0);
    if (channel == Channel::Scale)
        return put ? shown.scale : own.scale;
    if (node.parent < 0)
        return channelValue(shown, channel);
    const Pose &from = put ? m_seen->poses[node.parent] : m_seen->rests[node.parent], &pose = put ? shown : own;
    if (channel == Channel::Position)
        return turned(from.rotation).inverted().rotatedVector(pose.position - from.position);
    // Its turns are counted as long as they can be: a crank keyed to 720 reads as that.
    if (!put && m_seen->turns[row])
        return *m_seen->turns[row];
    if (!put && from.rotation.isNull())
        return own.rotation;
    return anglesOf(turned(from.rotation).inverted() * turned(pose.rotation));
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
              Pose *pose, int later, std::optional<QVector3D> *turn, QString *why) {
    const RigNode &node = nodes[row];
    const Rig &rig = *node.rig;
    pose->along = float(along);
    for (Channel channel : {Channel::Position, Channel::Rotation, Channel::Scale, Channel::Color, Channel::Metallic, Channel::Roughness,
                            Channel::Emission, Channel::Strength, Channel::FieldOfView, Channel::Height, Channel::Focus, Channel::Blur, Channel::Visible}) {
        if (!rig.drivesChannel(channel) || (later & rigPartOf(channel)))
            continue;
        const QQuaternion parent = parentRest ? turned(parentRest->rotation) : QQuaternion();
        QVector3D value = channelValue(*pose, channel);
        if (channel == Channel::Position && parentRest)
            value = parent.inverted().rotatedVector(value - parentRest->position);
        else if (channel == Channel::Rotation)
            value = rig.within;
        for (const RigDrive &drive : rig.drives) {
            if (drive.target.channel != channel || (node.reads && node.reads->led.contains({row, int(&drive - rig.drives.constData())})))
                continue;
            QString trouble;
            const double driven = scope.value(drive.formula, row, value[drive.target.axis], &trouble);
            if (std::isfinite(driven) && std::abs(driven) < 1e9)
                value[drive.target.axis] = float(driven);
            else if (why && why->isEmpty())
                *why = rigTargetName(drive.target) + ": " + (trouble.isEmpty() ? QString("it comes to too large a number") : trouble);
        }
        if (channel == Channel::Rotation && turn)
            *turn = value;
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
    if (!aim.share.text.isEmpty() && !(nodes[row].reads && nodes[row].reads->led.contains({row, -1})))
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

QVector<RigStep> rigSteps(QVector<RigNode> *nodes) {
    const QVector<int> order = rigOrder(nodes);
    if (!nodes->isEmpty() && nodes->first().reads && nodes->first().reads->ends.size() == nodes->size())
        return nodes->first().reads->steps;
    QVector<RigStep> steps;
    steps.reserve(order.size());
    for (int row : order)
        steps << RigStep{row};
    return steps;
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
        for (auto it = list[row].rig.numbers.cbegin(); it != list[row].rig.numbers.cend(); ++it) {
            // One that never was worked out has nothing to stay at.
            if (!it->read || !std::isfinite(it->value) || (keys.contains(it->read->object) && (it->read->other.isEmpty() || keys.contains(it->read->other))))
                continue;
            const QString name = it.key();
            const double value = it->value;
            RigNumber plain;
            plain.value = value;
            (*objects)[row].rig.numbers.insert(name, plain);
            it = std::as_const(*objects)[row].rig.numbers.constFind(name);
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
    return found != object.rig.numbers.cend() && found->isPlain();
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
    for (RigNumber &number : rig->numbers)
        if (number.read && (keys.contains(number.read->object) || keys.contains(number.read->other))) {
            RigRead read = *number.read;
            read.object = keys.value(read.object, read.object);
            read.other = keys.value(read.other, read.other);
            number.read = std::make_shared<const RigRead>(read);
        }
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

namespace {
// Works out what the formulas of a scene read, and what has to come first for it.
// Each object is up to four things that wait for others: its place, turn, size and
// looks. What waits for the same is one, so most objects stay whole.
class ReadOrder {
public:
    ReadOrder(const QVector<SceneObject> &objects, const QVector<RigNode> &asked) : m_objects(objects), m_nodes(asked), m_reads(std::make_shared<RigReads>()) {
        // Without the links that close a loop of their own. Of those that are left
        // none does, so any other loop has something read in it.
        rigOrder(&m_nodes);
        const qsizetype count = objects.size();
        for (const SceneObject &object : objects)
            for (const RigNumber &number : object.rig.numbers)
                if (number.read)
                    for (const QString &key : {number.read->object, number.read->other})
                        if (!key.isEmpty())
                            m_reads->rows.insert(key, -1);
        for (int row = 0; row < count; ++row)
            if (const auto found = m_reads->rows.find(objects[row].key); found != m_reads->rows.end())
                *found = row;
        m_reads->leans.resize(count);
        m_reads->ends.fill(-1, count);
        for (int row = 0; row < count; ++row)
            for (int bone : m_nodes[row].limb)
                m_reads->ends[bone] = row;
        m_has.fill(0, count);
        for (int row = 0; row < count; ++row) {
            const Rig &rig = objects[row].rig;
            for (int i = 0; i < rig.drives.size(); ++i)
                look(rig.drives[i].formula, row, placeOf(rigPartOf(rig.drives[i].target.channel)), i);
            if (m_nodes[row].aimed >= 0 && !rig.aim.share.text.isEmpty())
                look(rig.aim.share.formula, row, 1, -1);
        }
        for (const Need &need : std::as_const(m_needs))
            m_has[need.row] |= 1 << need.part;
        link();
        QVector<int> order = sorted();
        for (const Edge &edge : std::as_const(m_edges))
            if (edge.need >= 0 && m_together[edge.from] == m_together[edge.to]) {
                if (m_reads->led.isEmpty())
                    m_reads->circle = said(edge);
                m_reads->led.insert({m_needs[edge.need].row, m_needs[edge.need].drive});
            }
        if (!m_reads->led.isEmpty()) {
            m_edges.removeIf([this](const Edge &edge) { return edge.need >= 0 && m_reads->led.contains({m_needs[edge.need].row, m_needs[edge.need].drive}); });
            order = sorted();
        }
        QSet<int> selfish; // Rows that read themselves, whose parts can't be put together again.
        for (const Need &need : std::as_const(m_needs))
            if (need.row == need.of)
                selfish << need.row;
        for (int thing : std::as_const(order)) {
            const int row = thing / 4;
            int parts = 0;
            for (int part = 0; part < 4; ++part)
                if (thingOf(row, part) == thing)
                    parts |= 1 << part;
            if (!m_reads->steps.isEmpty() && m_reads->steps.last().row == row && !selfish.contains(row))
                m_reads->steps.last().parts |= parts;
            else
                m_reads->steps << RigStep{row, parts, 0};
        }
        for (RigStep &step : m_reads->steps)
            step.later = m_has[step.row] & ~step.parts;
    }
    std::shared_ptr<const RigReads> made() const { return m_reads; }

private:
    // A formula of a row that goes by a part of another.
    struct Need {
        int row, part, drive, of, ofPart;
        QString by; // The name the formula has for it.
    };
    enum Why { UnderIt, OnIt, BehindIt, AimsAt, WithLimb, ReachesFor, Itself, Reading };
    struct Edge {
        int from, to;
        Why why;
        int need = -1;
    };

    static int placeOf(RigPart part) { return part == PlacePart ? 0 : part == TurnPart ? 1 : part == SizePart ? 2 : 3; }

    // Finds all that a formula reads, through the numbers it is made of.
    void look(const Formula &formula, int row, int part, int drive) {
        struct Ahead {
            const Formula *formula;
            int at;
            QString own, by;
            int depth;
            bool elsewhere; // Whether it is a formula of what is read.
        };
        if (formula.isConstant())
            return;
        QVector<Ahead> ahead{{&formula, row, {}, {}, 0, false}};
        QSet<QPair<int, QString>> met;
        const auto need = [&](int of, int ofPart, const QString &by) {
            m_needs << Need{row, part, drive, of, ofPart, by};
            if (of != row && !m_reads->leans[row].contains(of))
                m_reads->leans[row] << of;
        };
        for (qsizetype next = 0; next < ahead.size(); ++next) {
            const Ahead one = ahead[next];
            for (const QString &name : one.formula->names()) {
                const QString by = one.by.isEmpty() ? name : one.by;
                if (name == "frame") {
                    if (one.at != row && !m_reads->leans[row].contains(one.at))
                        m_reads->leans[row] << one.at;
                    continue;
                }
                if (name == "along") {
                    if (const int at = followerOf(m_nodes, one.at); at >= 0 && one.elsewhere)
                        need(at, 0, by);
                    else if (at >= 0)
                        m_alongs << QPair<int, int>(4 * row + part, at);
                    continue;
                }
                if (name == "value")
                    continue;
                int at = ownerOf(m_nodes, name, one.at, name == one.own), depth = one.depth + 1;
                bool elsewhere = one.elsewhere;
                QString known = name;
                while (at >= 0 && depth <= maxDepth && !met.contains({at, known})) {
                    met << QPair<int, QString>(at, known);
                    if (trackFor(m_objects[at].tracks, {Channel::Number, known})) {
                        if (at != row && !m_reads->leans[row].contains(at))
                            m_reads->leans[row] << at;
                        break;
                    }
                    const RigNumber &number = *m_nodes[at].rig->numbers.constFind(known);
                    if (!number.read) {
                        if (!number.text.isEmpty())
                            ahead << Ahead{&number.formula, at, known, by, depth, elsewhere};
                        break;
                    }
                    const RigRead &read = *number.read;
                    const int of = m_reads->rows.value(read.object, -1), other = m_reads->rows.value(read.other, -1);
                    if (of < 0)
                        break;
                    if (read.what != RigRead::OfNumber) {
                        need(of, read.what == RigRead::Distance ? 0 : placeOf(rigPartOf(read.target.channel)), by);
                        if (other >= 0 && !(read.what == RigRead::OfChannel && read.target.channel == Channel::Rotation))
                            need(other, 0, by);
                        if (other >= 0 && read.what == RigRead::OfChannel)
                            need(other, 1, by);
                        break;
                    }
                    elsewhere = true;
                    known = read.number;
                    at = ownerOf(m_nodes, known, of, false);
                    depth += readDepth;
                }
            }
        }
    }

    // The thing that has a part of a row: the first of those put together.
    int thingOf(int row, int part) const {
        const RigNode &node = m_nodes[row];
        const int has = m_has[row];
        // A limb is bent as one.
        if (part == 0 || !node.limb.isEmpty() || m_reads->ends[row] >= 0 || (part == 1 && !(has & 3) && node.aimed < 0) || (part == 2 && !(has & 7))
            || (part == 3 && !(has & 9)))
            return 4 * row;
        return 4 * row + part;
    }

    void link() {
        const int count = int(m_nodes.size());
        const auto add = [&](int row, int part, int of, int ofPart, Why why) {
            const int from = thingOf(row, part), to = thingOf(of, ofPart);
            if (from != to)
                m_edges << Edge{from, to, why};
        };
        for (int row = 0; row < count; ++row) {
            const RigNode &node = m_nodes[row];
            if (const int parent = node.parent; parent >= 0) {
                add(row, 0, parent, 0, UnderIt);
                for (int part = 0; part < 3; ++part)
                    add(row, part, parent, 1, UnderIt);
                // A size that a formula gives is the parent's alone.
                if (!m_nodes[parent].rig->drivesChannel(Channel::Scale))
                    for (int part : {0, 2})
                        add(row, part, parent, 2, UnderIt);
            }
            if (node.path >= 0) {
                add(row, 0, node.path, 0, OnIt);
                add(row, 0, node.path, 1, OnIt);
                add(row, 1, node.path, 1, OnIt);
                add(row, 1, row, 0, Itself);
            }
            if (node.behind >= 0)
                add(row, 0, node.behind, 0, BehindIt);
            if (node.aimed >= 0) {
                add(row, 1, node.aimed, 0, AimsAt);
                add(row, 1, node.aimed, 1, AimsAt);
                add(row, 1, row, 0, Itself);
            }
            // It grows along its own axes.
            if (m_has[row] & TurnPart)
                add(row, 2, row, 1, Itself);
            for (int end : node.after)
                for (int part = 0; part < 3; ++part)
                    add(row, part, end, 0, WithLimb);
            for (int other : {node.target, node.pole})
                for (int part = 0; other >= 0 && part < 3; ++part)
                    add(row, 0, other, part, ReachesFor);
        }
        for (const auto &[thing, at] : std::as_const(m_alongs))
            add(thing / 4, thing % 4, at, 0, Itself);
        for (int i = 0; i < m_needs.size(); ++i) {
            const Need &need = m_needs[i];
            const int end = m_reads->ends[need.of];
            m_edges << Edge{thingOf(need.row, need.part), end >= 0 ? thingOf(end, 0) : thingOf(need.of, need.ofPart), Reading, i};
        }
    }

    // Every thing after what it waits for, by Tarjan's way of finding what goes round:
    // m_together has the same number for things that wait for each other.
    QVector<int> sorted() {
        const int count = 4 * int(m_nodes.size());
        QVector<int> first(count + 1, 0), to(m_edges.size());
        for (const Edge &edge : std::as_const(m_edges))
            ++first[edge.from + 1];
        for (int i = 0; i < count; ++i)
            first[i + 1] += first[i];
        QVector<int> next = first;
        for (const Edge &edge : std::as_const(m_edges))
            to[next[edge.from]++] = edge.to;
        next = first;
        QVector<int> order, met(count, -1), low(count, 0), under, held;
        m_together.fill(-1, count);
        int seen = 0, groups = 0;
        for (int start = 0; start < count; ++start) {
            if (met[start] >= 0 || thingOf(start / 4, start % 4) != start)
                continue;
            under << start;
            while (!under.isEmpty()) {
                const int at = under.last();
                if (met[at] < 0) {
                    met[at] = low[at] = seen++;
                    held << at;
                }
                if (next[at] < first[at + 1]) {
                    const int other = to[next[at]++];
                    if (met[other] < 0)
                        under << other;
                    else if (m_together[other] < 0)
                        low[at] = std::min(low[at], met[other]);
                    continue;
                }
                under.removeLast();
                if (!under.isEmpty())
                    low[under.last()] = std::min(low[under.last()], low[at]);
                if (low[at] != met[at])
                    continue;
                int one;
                do {
                    one = held.takeLast();
                    m_together[one] = groups;
                    order << one;
                } while (one != at);
                ++groups;
            }
        }
        return order;
    }

    // The way round from something read back to who reads it.
    QString said(const Edge &closing) const {
        QHash<int, int> came; // The edge each thing was come to by.
        QVector<int> ahead{closing.to};
        QMultiHash<int, int> out;
        for (int i = 0; i < m_edges.size(); ++i)
            if (m_together[m_edges[i].from] == m_together[closing.from] && m_together[m_edges[i].to] == m_together[closing.from])
                out.insert(m_edges[i].from, i);
        for (qsizetype next = 0; next < ahead.size() && !came.contains(closing.from) && closing.from != closing.to; ++next)
            for (int i : out.values(ahead[next]))
                if (const int to = m_edges[i].to; to != closing.to && !came.contains(to)) {
                    came.insert(to, i);
                    ahead << to;
                }
        QVector<Edge> round;
        for (int at = closing.from; at != closing.to && came.contains(at); at = m_edges[came.value(at)].from)
            round.prepend(m_edges[came.value(at)]);
        round.prepend(closing);
        static const char *const parts[] = {"place", "turn", "size", "look"};
        QStringList steps;
        for (const Edge &edge : std::as_const(round)) {
            const QString name = m_objects[edge.from / 4].name, other = m_objects[edge.to / 4].name;
            if (edge.need >= 0) {
                const Need &need = m_needs[edge.need];
                const QString what = need.drive < 0 ? QString("aim") : rigTargetName(m_objects[need.row].rig.drives[need.drive].target);
                steps << QString("%1's %2 goes by the %3 of %4 (\"%5\")").arg(m_objects[need.row].name, what, parts[need.ofPart], need.of == need.row ? "itself" : m_objects[need.of].name, need.by);
            } else if (edge.why != Itself) {
                const char *const whys[] = {"is under", "follows", "keeps behind", "aims at", "goes with the limb of", "reaches for"};
                steps << QString("%1 %2 %3").arg(name, whys[edge.why], other);
            }
        }
        // Of many the first few tell as much.
        if (steps.size() > 6)
            steps = steps.first(5) << QString("and so on through %1 more").arg(steps.size() - 5);
        return QString("what a formula reads can't go by it in turn: ") + steps.join(", ");
    }

    const QVector<SceneObject> &m_objects;
    QVector<RigNode> m_nodes;
    std::shared_ptr<RigReads> m_reads;
    QVector<int> m_has, m_together; // The parts of each row whose formulas read something.
    QVector<Need> m_needs;
    QVector<Edge> m_edges;
    QVector<QPair<int, int>> m_alongs;
};
} // namespace

QString readCircle(const QVector<SceneObject> &objects) {
    if (std::none_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) { return object.rig.reads(); }))
        return {};
    const QVector<RigNode> nodes = rigNodes(objects);
    const RigReads &reads = *nodes.first().reads;
    if (!reads.circle.isEmpty())
        return reads.circle;
    // Numbers can go round among themselves, with nothing's place in it.
    using Named = QPair<int, QString>;
    const auto goesBy = [&](const Named &one) {
        QVector<Named> all;
        const RigNumber &number = *nodes[one.first].rig->numbers.constFind(one.second);
        const auto add = [&](const QString &name, int row, bool aboveOnly) {
            if (const int at = ownerOf(nodes, name, row, aboveOnly); at >= 0)
                all << Named(at, name);
        };
        if (number.read && number.read->what == RigRead::OfNumber) {
            if (const int row = reads.rows.value(number.read->object, -1); row >= 0)
                add(number.read->number, row, false);
        } else {
            for (const QString &name : number.formula.names())
                if (name != "frame" && name != "value" && name != "along")
                    add(name, one.first, name == one.second);
        }
        return all;
    };
    QHash<Named, bool> met; // Whether all it goes by has been looked at.
    for (int row = 0; row < objects.size(); ++row)
        for (auto it = objects[row].rig.numbers.cbegin(); it != objects[row].rig.numbers.cend(); ++it) {
            if (!it->read || it->read->what != RigRead::OfNumber || met.contains({row, it.key()}))
                continue;
            QVector<QPair<Named, QVector<Named>>> under{{Named(row, it.key()), goesBy({row, it.key()})}};
            met.insert({row, it.key()}, false);
            while (!under.isEmpty()) {
                if (under.last().second.isEmpty()) {
                    met.insert(under.takeLast().first, true);
                    continue;
                }
                const Named next = under.last().second.takeLast();
                const auto found = met.constFind(next);
                if (found == met.cend()) {
                    met.insert(next, false);
                    under << QPair<Named, QVector<Named>>(next, goesBy(next));
                } else if (!*found) {
                    QStringList steps;
                    bool reading = false;
                    qsizetype from = 0;
                    while (under[from].first != next)
                        ++from;
                    for (qsizetype i = from; i < under.size(); ++i) {
                        const Named one = under[i].first, other = i + 1 < under.size() ? under[i + 1].first : next;
                        reading |= bool(nodes[one.first].rig->numbers.constFind(one.second)->read);
                        if (steps.size() < 6)
                            steps << QString("%1's %2 goes by %3's %4").arg(objects[one.first].name, one.second, objects[other.first].name, other.second);
                    }
                    if (reading)
                        return QString("a number can't go by one that goes by it in turn: ") + steps.join(", ");
                }
            }
        }
    return {};
}

QStringList keptReads(const QVector<SceneObject> &before, const QVector<SceneObject> &after) {
    if (std::none_of(before.cbegin(), before.cend(), [](const SceneObject &object) { return object.rig.reads(); }))
        return {};
    QHash<QString, int> had, has;
    for (int row = 0; row < before.size(); ++row)
        had.insert(before[row].key, row);
    for (int row = 0; row < after.size(); ++row)
        has.insert(after[row].key, row);
    QStringList said;
    QVector<bool> moved;
    for (const SceneObject &object : before) {
        const int now = has.value(object.key, -1);
        for (auto it = object.rig.numbers.cbegin(); now >= 0 && it != object.rig.numbers.cend(); ++it) {
            if (!it->read)
                continue;
            const auto kept = after[now].rig.numbers.constFind(it.key());
            if (kept == after[now].rig.numbers.cend() || !kept->isPlain())
                continue;
            QStringList gone;
            bool moves = false;
            for (const QString &key : {it->read->object, it->read->other}) {
                const int row = had.value(key, -1);
                if (key.isEmpty() || row < 0 || has.contains(key))
                    continue;
                if (moved.isEmpty())
                    moved = animatedRows(before);
                gone << before[row].name;
                moves |= moved[row] || !before[row].rig.drives.isEmpty();
            }
            if (!gone.isEmpty())
                said << QString("%1's number %2 was read off %3, which %4 gone: it stays at %5%6")
                            .arg(after[now].name, it.key(), gone.join(" and "), gone.size() > 1 ? "are" : "is", QString::number(kept->value, 'g', 6),
                                 moves ? QString(" and stands still from now on, though %1 moved").arg(gone.join(" or ")) : QString());
        }
    }
    return said;
}

QVector<bool> readingRows(const QVector<SceneObject> &objects) {
    QVector<bool> rows(objects.size(), false);
    if (std::none_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) { return object.rig.reads(); }))
        return rows;
    const QVector<int> parents = parentRows(objects);
    for (int row = 0; row < objects.size(); ++row)
        for (int up = row, steps = 0; up >= 0 && !rows[row] && steps <= objects.size(); ++steps, up = parents[up])
            rows[row] = objects[up].rig.reads();
    return rows;
}

QVector<RigNode> rigNodes(const QVector<SceneObject> &objects, bool ordered) {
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
    if (ordered && std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) { return object.rig.reads(); })) {
        const std::shared_ptr<const RigReads> reads = ReadOrder(objects, nodes).made();
        for (RigNode &node : nodes)
            node.reads = reads;
    }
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
    const QVector<RigStep> steps = rigSteps(&nodes);
    const bool reading = bool(nodes.first().reads);
    RigSeen seen;
    seen.alongs.fill(0, before.size());
    QVector<Pose> &rest = seen.poses;
    rest.resize(before.size());
    if (reading) {
        // At rest what is shown is what it is at rest, and its own.
        for (int row = 0; row < before.size(); ++row)
            rest[row] = restPose(before[row]);
        seen.rests = seen.own = rest;
        seen.turns.resize(before.size());
    }
    QVector<double> &alongs = seen.alongs;
    RigScope scope(nodes, alongs, 1);
    if (reading)
        scope.setSeen(&seen);
    QVector<bool> moved(before.size(), false), differs(before.size(), false);
    for (const RigStep &step : steps) {
        const int row = step.row;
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
        if (object.rig.follow.isSet() && (step.parts & PlacePart))
            alongs[row] = rigAlong(nodes, scope, row, object.rig.along, alongs);
        std::optional<QVector3D> turn;
        if (object.rig.acts())
            applyRig(nodes, scope, row, node.parent >= 0 ? &rest[node.parent] : nullptr, node.path >= 0 ? &rest[node.path] : nullptr,
                     alongs[row], &pose, step.later, &turn);
        if (node.aimed >= 0 && aimSettles(object) && (step.parts & TurnPart)) {
            if (!(step.parts & PlacePart))
                pose.position = rest[row].position;
            applyAim(nodes, scope, row, rest[node.aimed], &pose);
        }
        if (step.parts != WholeRig) {
            Pose whole = rest[row];
            putParts(&whole, pose, step.parts);
            pose = whole;
        }
        if (samePose(pose, stored)) {
            pose = stored;
            moved[row] = differs[row] = false;
        } else {
            moved[row] = !near(pose.position, stored.position) || !near(pose.rotation, stored.rotation);
            differs[row] = true;
        }
        rest[row] = pose;
        if (reading) {
            seen.rests[row] = seen.own[row] = pose;
            if (step.parts & TurnPart)
                seen.turns[row] = turn;
        }
    }
    // What is made of the numbers comes when every place is known, as they may be
    // read off any of them.
    QVector<int> changed;
    for (const RigStep &step : steps) {
        if (!(step.parts & PlacePart))
            continue;
        const int row = step.row;
        const SceneObject &object = before[row];
        if (differs[row])
            setPose(&(*objects)[row], rest[row]);
        if (hasFormulas(object) && setInputs(&(*objects)[row], scope, row))
            differs[row] = true;
        for (auto it = object.rig.numbers.cbegin(); it != object.rig.numbers.cend(); ++it) {
            double value = 0;
            if (!it->isPlain() && scope.number(it.key(), row, &value) && value != it->value) {
                (*objects)[row].rig.numbers[it.key()].value = value;
                differs[row] = true;
            }
        }
        RigScope still = scope;
        still.setBend(std::array<double, 4>{});
        for (auto it = object.rig.shapes.cbegin(); it != object.rig.shapes.cend(); ++it) {
            const double value = it->text.isEmpty() ? it->value : (it->bone.isEmpty() ? scope : still).value(it->formula, row, it->value);
            if (std::isfinite(value) && value != it->value) {
                (*objects)[row].rig.shapes[it.key()].value = value;
                differs[row] = true;
            }
        }
        if (object.rig.follow.isSet() && std::abs(alongs[row] - object.rig.along) > 1e-9) {
            (*objects)[row].rig.along = alongs[row];
            differs[row] = true;
        }
        if (differs[row])
            changed << row;
    }
    return changed;
}

void settleInputs(QVector<SceneObject> *shown, const RigSeen &seen, double frame) {
    const QVector<SceneObject> objects = *shown;
    if (!hasRigs(objects))
        return;
    QVector<RigNode> nodes = rigNodes(objects);
    for (int row = 0; row < objects.size(); ++row)
        nodes[row].tracks = &objects[row].tracks;
    const QVector<double> &alongs = seen.alongs;
    RigScope scope(nodes, alongs, frame);
    if (!seen.own.isEmpty())
        scope.setSeen(&seen);
    for (int row = 0; row < objects.size(); ++row) {
        const Rig &rig = objects[row].rig;
        if (rig.follow.isSet() && alongs.value(row, rig.along) != rig.along)
            (*shown)[row].rig.along = alongs[row];
        if (hasFormulas(objects[row]))
            setInputs(&(*shown)[row], scope, row);
        for (auto it = rig.numbers.cbegin(); it != rig.numbers.cend(); ++it)
            if (double value = 0; (!it->isPlain() || trackFor(objects[row].tracks, {Channel::Number, it.key()}))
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

void settleShapes(const QVector<SceneObject> &rest, QVector<SceneObject> *shown, const RigSeen &seen, double frame) {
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
            RigScope scope(nodes, seen.alongs, frame);
            if (!seen.own.isEmpty())
                scope.setSeen(&seen);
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
    const QVector<bool> reading = readingRows(objects);
    const QVector<RigNode> asked = rigNodes(objects, std::any_of(rows.cbegin(), rows.cend(), [&](int row) { return reading[row]; }));
    QVector<RigNode> nodes = asked;
    rigOrder(&nodes);
    QVector<double> alongs;
    alongs.reserve(objects.size());
    for (const SceneObject &one : objects)
        alongs << one.rig.along;
    RigScope scope(nodes, alongs, 1);
    RigSeen seen;
    const RigReads *reads = nodes.first().reads.get();
    if (reads) {
        for (const SceneObject &one : objects)
            seen.poses << restPose(one);
        seen.rests = seen.own = seen.poses;
        seen.turns.resize(objects.size());
        scope.setSeen(&seen);
    }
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
        for (int i = 0; i < object.rig.drives.size(); ++i) {
            const RigDrive &drive = object.rig.drives[i];
            if (reads && reads->led.contains({row, i}))
                troubles << rigTargetName(drive.target) + ": what it reads goes by it in turn, so it does nothing";
            else
                check(rigTargetName(drive.target), drive.formula);
        }
        if (reads && reads->led.contains({row, -1}))
            troubles << "the share of its aim: what it reads goes by it in turn, so it does nothing";
        else if (!object.rig.aim.share.text.isEmpty())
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
