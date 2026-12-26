#include "backend.h"

#include <QJsonArray>
#include <QJsonObject>
#include <cmath>

#include "backendparts.h"
#include "curve.h"
#include "rig.h"
#include "sceneops.h"
#include "shapekeys.h"
#include "shownscene.h"

using namespace backendparts;

// Numbers, formulas and paths from the window (see rig.h). Each goes the way an
// agent's would, so what can be asked for and what is refused are the same.

bool Backend::applyRigOp(int id, const QJsonObject &op) {
    const auto trouble = [this](const QString &why) {
        if (std::exchange(m_formulaTrouble, why) != why)
            emit formulaTroubleChanged();
        return why.isEmpty();
    };
    if (m_pendingDrag)
        finishDrag();
    if (rowOf(id) < 0)
        return false;
    QJsonObject whole = op;
    if (!op.contains("objects"))
        whole.insert("object", '#' + m_objects[rowOf(id)].key);
    Backend copy;
    copy.startFrom(*this);
    QJsonArray results;
    QString why;
    int failedAt = -1;
    if (!applyOps(copy, {whole}, &results, &why, &failedAt))
        return trouble(why);
    QMap<int, SceneObject> made;
    for (const SceneObject &object : copy.storedObjects())
        if (const int row = rowOf(object.id); row >= 0 && !object.sameContent(std::as_const(m_objects)[row]))
            made.insert(row, object);
    if (!made.isEmpty()) {
        finishDrag();
        const Snapshot before = snapshot();
        putRows(made);
        record(before);
    }
    // What was taken may still not work out, as a formula that leads back to itself.
    return trouble(rigTroubles(m_objects, rowOf(id)).value(0));
}

bool Backend::setFormula(int id, const QString &target, const QString &text) {
    const QString first = target.section('.', 0, 0), rest = target.section('.', 1);
    const QJsonValue given = text.trimmed().isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(text.trimmed());
    if (first == "number")
        return applyRigOp(id, {{"op", "number"}, {"numbers", QJsonObject{{rest, given}}}});
    if (first == "shape") {
        // Without its formula it stays as much as the formula had it.
        const int row = rowOf(id);
        return row >= 0 && applyRigOp(id, {{"op", "shape"}, {"name", rest}, {"weight", given.isNull() ? QJsonValue(objects()[row].rig.shapes.value(rest).value) : given}});
    }
    if (first == "modifier")
        return applyRigOp(id, {{"op", "modifier"}, {"index", rest.section('.', 0, 0).toInt()}, {"inputs", QJsonObject{{rest.section('.', 1), given}}}});
    return applyRigOp(id, {{"op", "drive"}, {"drives", QJsonObject{{target, given}}}});
}

bool Backend::setNumber(int id, const QString &name, double value) {
    if (const int row = rowOf(id); row >= 0 && std::isfinite(value) && trackFor(m_objects[row].tracks, {Channel::Number, name}))
        return setKeyAt(id, "number." + name, m_frame, {float(std::clamp(value, -maxAlong, maxAlong)), 0, 0});
    return std::isfinite(value) && applyRigOp(id, {{"op", "number"}, {"numbers", QJsonObject{{name, value}}}});
}

bool Backend::setShapeWeight(int id, const QString &name, double value) {
    const int row = rowOf(id);
    if (row < 0 || !std::isfinite(value) || !shapeNamed(m_objects[row].mesh, name))
        return false;
    value = std::clamp(value, -maxShapeWeight, maxShapeWeight);
    if (trackFor(m_objects[row].tracks, {Channel::Shape, name}))
        return setKeyAt(id, "shape." + name, m_frame, {float(value), 0, 0});
    return applyRigOp(id, {{"op", "shape"}, {"name", name}, {"weight", value}});
}

void Backend::previewShapeWeight(int id, const QString &name, double value) {
    const int row = rowOf(id);
    if (row < 0 || !std::isfinite(value) || !shapeNamed(m_objects[row].mesh, name))
        return;
    beginDrag({id}, true, isAnimated(m_objects));
    SceneObject object = m_pendingDrag ? m_dragStart.objects[row] : m_objects[row];
    keyOrRest(&object, {Channel::Shape, name}, m_frame, {float(std::clamp(value, -maxShapeWeight, maxShapeWeight)), 0, 0}, [&] {
        RigShape &shape = object.rig.shapes[name];
        shape.value = std::clamp(value, -maxShapeWeight, maxShapeWeight);
        if (shape.value == 0 && shape.text.isEmpty())
            object.rig.shapes.remove(name);
    });
    if (m_pendingDrag) {
        m_pending = m_dragStart.objects;
        m_pending[row] = object;
        m_shownValid = false;
    } else {
        putRows({{row, object}});
    }
    updateDirty();
}

bool Backend::removeShape(int id, const QString &name) { return applyRigOp(id, {{"op", "shape"}, {"name", name}, {"remove", true}}); }

int Backend::shapeToTake(const QList<int> &) const {
    const int row = rowOf(m_selectedId);
    if (row < 0 || !m_objects[row].hasMesh())
        return -1;
    for (const SceneObject &object : m_objects)
        if (object.id != m_selectedId && m_selected.contains(object.id) && object.hasMesh() && object.meshId != m_objects[row].meshId
            && object.mesh.vertices.size() == m_objects[row].mesh.vertices.size())
            return object.id;
    return -1;
}

bool Backend::takeShape() {
    const int from = shapeToTake({});
    if (from < 0)
        return false;
    const SceneObject &other = m_objects[rowOf(from)];
    // Called what the other is, or that and a number.
    QString name = other.name.trimmed().left(maxShapeName - 10);
    for (int i = 2; shapeNamed(m_objects[rowOf(m_selectedId)].mesh, name); ++i)
        name = QString("%1 %2").arg(other.name.trimmed().left(maxShapeName - 10)).arg(i);
    return applyRigOp(m_selectedId, {{"op", "shape"}, {"name", name}, {"from", '#' + other.key}, {"weight", 1}});
}

int Backend::pathToFollow(const QList<int> &) const {
    for (const SceneObject &object : m_objects)
        if (object.id != m_selectedId && m_selected.contains(object.id) && object.mesh.curve)
            return object.id;
    return -1;
}

bool Backend::followSelected() {
    const int path = pathToFollow({});
    if (path < 0)
        return false;
    // The active one goes first, and the others selected each behind the last.
    QJsonArray objects{'#' + m_objects[rowOf(m_selectedId)].key};
    for (const SceneObject &object : std::as_const(m_objects))
        if (object.id != path && object.id != m_selectedId && m_selected.contains(object.id))
            objects << '#' + object.key;
    QJsonObject op{{"op", "follow"}, {"objects", objects}, {"path", '#' + m_objects[rowOf(path)].key}};
    if (objects.size() > 1)
        op.insert("gap", 1);
    return applyRigOp(m_selectedId, op);
}

bool Backend::stopFollowing(int id) { return applyRigOp(id, {{"op", "follow"}, {"path", QJsonValue::Null}}); }

bool Backend::setFollow(int id, const QString &field, const QVariant &value) {
    return applyRigOp(id, {{"op", "follow"}, {field, QJsonValue::fromVariant(value)}});
}

bool Backend::aimSelected() {
    if (m_selected.size() != 2)
        return false;
    for (const SceneObject &object : std::as_const(m_objects))
        if (object.id != m_selectedId && m_selected.contains(object.id))
            return applyRigOp(m_selectedId, {{"op", "aim"}, {"target", '#' + object.key}});
    return false;
}

bool Backend::stopAiming(int id) { return applyRigOp(id, {{"op", "aim"}, {"target", QJsonValue::Null}}); }

bool Backend::setAim(int id, const QString &field, const QVariant &value) {
    return applyRigOp(id, {{"op", "aim"}, {field, QJsonValue::fromVariant(value)}});
}

// With keys, it is a key at the frame shown.
bool Backend::setAlong(int id, double value) {
    const int row = rowOf(id);
    if (row < 0 || !std::isfinite(value))
        return false;
    if (trackFor(m_objects[row].tracks, Channel::Along))
        return setKeyAt(id, channelName(Channel::Along), m_frame, {float(std::clamp(value, -maxAlong, maxAlong)), 0, 0});
    return setFollow(id, "along", value);
}

void Backend::addRigTo(QVariantMap *map, int row) const {
    // As shown, since a number can have keys.
    const SceneObject &object = objects()[row];
    QVariantList numbers;
    for (auto it = object.rig.numbers.cbegin(); it != object.rig.numbers.cend(); ++it)
        numbers << QVariantMap{{"name", it.key()}, {"value", it->value},
                               {"formula", it->read ? it->read->text([this](const QString &key) {
                                   const int of = rowOf(withKey(key));
                                   return of < 0 ? QStringLiteral("?") : m_objects[of].name;
                               }) : it->text}};
    QVariantMap drives;
    for (const RigDrive &drive : object.rig.drives)
        drives.insert(rigTargetName(drive.target), drive.text);
    QVariantList shapes;
    for (const ShapeKey &shape : object.mesh.shapes) {
        const RigShape weight = object.rig.shapes.value(shape.name);
        shapes << QVariantMap{{"name", shape.name}, {"value", weight.value}, {"formula", weight.text}};
    }
    map->insert("shapes", shapes);
    map->insert("numbers", numbers);
    map->insert("drives", drives);
    if (const RigAim &aim = object.rig.aim; aim.isSet()) {
        const int target = rowOf(withKey(aim.target));
        map->insert("aim", QVariantMap{{"target", target < 0 ? QString() : m_objects[target].name}, {"level", aim.level}});
    }
    if (!object.rig.follow.isSet())
        return;
    const RigFollow &follow = object.rig.follow;
    const int path = rowOf(withKey(follow.path)), behind = follow.behind.isEmpty() ? -1 : rowOf(withKey(follow.behind));
    QVariantMap follows{{"path", path < 0 ? QString() : m_objects[path].name},
                        {"behind", behind < 0 ? QString() : m_objects[behind].name},
                        {"gap", follow.gap},
                        {"face", follow.face},
                        {"along", objects()[row].rig.along}};
    if (path >= 0 && m_objects[path].mesh.curve)
        follows.insert("length", RigPath(*m_objects[path].mesh.curve, m_objects[path].scale).length());
    map->insert("follow", follows);
}
