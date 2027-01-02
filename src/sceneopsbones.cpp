#include "sceneopsparts.h"

#include <QJsonObject>
#include <cmath>
#include <limits>

#include "backend.h"
#include "bones.h"
#include "sceneops.h"

// The operations on bones (see bones.h).

using namespace sceneops;

namespace {

QJsonArray list(const QVector3D &v) { return {double(v.x()), double(v.y()), double(v.z())}; }

} // namespace

namespace sceneops {

void placeBone(QJsonObject *fields) {
    const QJsonValue head = fields->take("head"), tail = fields->take("tail"), roll = fields->take("roll");
    if (!head.isUndefined())
        fields->insert("position", head);
    if (tail.isUndefined())
        return;
    const QVector3D along = vec(tail) - vec(fields->value("position"));
    fields->insert("rotation", list(boneRotation(along, float(roll.toDouble()))));
    fields->insert("length", std::max(double(along.length()), double(minBoneLength)));
}

QString bonesProblem(const QJsonValue &bones) {
    static const QStringList known{"name", "head", "tail", "parent", "roll"};
    const QJsonArray all = bones.toArray();
    if (all.isEmpty())
        return "a list of at least one, each {\"name\": \"Hips\", \"head\": [0, 1, 0], \"tail\": [0, 1.2, 0]}";
    QHash<QString, int> places;
    for (int i = 0; i < all.size(); ++i) {
        const QJsonObject bone = all[i].toObject();
        const QString name = bone.value("name").toString().trimmed();
        const QString which = name.isEmpty() ? QString("number %1").arg(i) : quoted(name);
        if (name.isEmpty())
            return which + " has no name";
        if (places.contains(name))
            return which + " is there twice, and a bone is found by its name";
        places.insert(name, i);
        for (auto it = bone.begin(); it != bone.end(); ++it)
            if (!known.contains(it.key()))
                return QString("%1 has a field \"%2\"; a bone takes %3.%4").arg(which, it.key(), known.join(", "), didYouMean(it.key(), known));
        for (const char *end : {"head", "tail"})
            if (bone.contains(end) && !vec3(bone.value(end)))
                return QString("%1's %2 is not [x, y, z]").arg(which, end);
        if (!bone.contains("tail"))
            return which + " has no tail, where it ends";
        if (bone.contains("roll") && !bone.value("roll").isDouble())
            return which + "'s roll is not a number of degrees";
        if (bone.contains("parent") && !bone.value("parent").isNull() && !bone.value("parent").isString())
            return which + "'s parent is not the name of a bone";
        if (!bone.contains("head") && !bone.value("parent").isString())
            return which + " has no head, and no parent whose tail it could go on from";
    }
    for (int i = 0; i < all.size(); ++i) {
        const QString name = all[i].toObject().value("name").toString().trimmed();
        QString up = name;
        for (int steps = 0; !up.isEmpty(); ++steps) {
            const QString parent = all[places.value(up)].toObject().value("parent").toString().trimmed();
            if (!parent.isEmpty() && !places.contains(parent))
                return QString("%1's parent %2 is not in the list.%3 To hang them all from something in the scene, give the operation a parent")
                    .arg(quoted(up), quoted(parent), didYouMean(parent, places.keys()));
            if (steps > all.size())
                return QString("%1's parents lead back to itself").arg(quoted(name));
            up = parent;
        }
    }
    return {};
}

bool applySkeleton(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    struct Bone {
        QString name, parent;
        QVector3D head, tail;
        float roll = 0;
    };
    QVector<Bone> bones;
    QHash<QString, int> places;
    const QJsonArray given = op.value("bones").toArray();
    for (const QJsonValue &one : given) {
        const QJsonObject bone = one.toObject();
        places.insert(bone.value("name").toString().trimmed(), int(bones.size()));
        bones << Bone{bone.value("name").toString().trimmed(), bone.value("parent").toString().trimmed(), vec(bone.value("head")),
                      vec(bone.value("tail")), float(bone.value("roll").toDouble())};
    }
    // One with no head goes on from its parent, wherever that is in the list.
    for (int i = 0; i < bones.size(); ++i)
        if (!given[i].toObject().contains("head"))
            bones[i].head = bones[places.value(bones[i].parent)].tail;
    if (op.value("mirror").toBool()) {
        const qsizetype count = bones.size();
        int made = 0;
        for (qsizetype i = 0; i < count; ++i) {
            const Bone bone = bones[i];
            const QString name = otherSide(bone.name), parent = otherSide(bone.parent);
            if (name.isEmpty() || places.contains(name))
                continue;
            const auto across = [](const QVector3D &v) { return QVector3D(v.x() == 0 ? 0 : -v.x(), v.y(), v.z()); };
            bones << Bone{name, parent.isEmpty() ? bone.parent : parent, across(bone.head), across(bone.tail), -bone.roll};
            ++made;
        }
        for (qsizetype i = 0; i < bones.size(); ++i)
            places.insert(bones[i].name, int(i));
        if (!made) {
            *error = "mirror: none of the bones has a side in its name, as \"Hand.L\" does, that the other side isn't there for already";
            return false;
        }
    }
    int parent = 0;
    if (op.contains("parent") && (parent = run.resolve(op.value("parent"), "parent", error)) < 0)
        return false;
    QString group;
    if (op.contains("collection") && (group = run.groupToFill(op.value("collection").toString(), "collection", error)).isEmpty())
        return false;
    QVector<SceneObject> objects;
    for (const Bone &bone : std::as_const(bones)) {
        const QVector3D along = bone.tail - bone.head;
        if (along.length() < minBoneLength || along.length() > maxBoneLength) {
            *error = QString("bones: %1 is %2 long, from its head to its tail, and a bone is from %3 to %4")
                         .arg(quoted(bone.name), number(double(along.length())), number(double(minBoneLength)), number(double(maxBoneLength)));
            return false;
        }
        SceneObject object;
        object.kind = boneKind;
        object.name = bone.name;
        object.position = bone.head;
        object.rotation = boneRotation(along, bone.roll);
        object.length = along.length();
        object.collection = group;
        // Its place in the list, counting from 1, is what addObjects() takes.
        object.parent = places.contains(bone.parent) ? places.value(bone.parent) + 1 : 0;
        objects << object;
    }
    const int first = run.backend.count();
    run.backend.addObjects(objects);
    QList<int> tops;
    for (int row = first; row < run.backend.count(); ++row) {
        const SceneObject &made = run.stored()[row];
        outcome->ids << made.id;
        if (made.parent == 0)
            tops << made.id;
    }
    if (parent > 0)
        run.backend.setParent(tops, parent);
    return true;
}

} // namespace sceneops
