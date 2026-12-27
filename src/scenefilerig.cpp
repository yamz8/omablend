#include "scenefileparts.h"

#include <QJsonObject>
#include <cmath>
#include <limits>

#include "rig.h"

// Numbers, formulas and paths in the file (see rig.h):
//
//   "numbers": {"width": 2.1, "seat": "width / 3", "near": {"distance": ["<id>", "<id>"]},
//               "turn": {"object": "<id>", "channel": "rotation.x", "space": "world"}, "load": {"object": "<id>", "number": "width"}},
//   "shapes": {"smile": 0.5, "elbow": {"weight": "min(bend / 90, 1)", "bone": "<id>"}},
//   "drives": {"position.x": "seat / 2", "along": "frame * 0.1"},
//   "within": [0, 90, 0],
//   "follow": {"path": "<id>", "behind": "<id>", "gap": 2, "offset": [0, 0.1, 0],
//              "face": false, "turn": [0, 90, 0]},
//   "aim": {"target": "<id>", "offset": [0, 1.6, 0], "side": "-z", "level": false, "share": "look", "most": 60},
//   "reach": {"target": "<id>", "pole": "<id>", "bones": 3, "stretch": true, "turn": true},
//   "along": 3.5
//
// A formula is text, and what it comes to isn't written.

using namespace scenefile;

namespace scenefile {

void rigToJson(const Rig &rig, QJsonObject *entry) {
    QJsonObject numbers, drives;
    for (auto it = rig.numbers.cbegin(); it != rig.numbers.cend(); ++it)
        if (it->read)
            numbers.insert(it.key(), it->read->json([](const QString &key) { return QJsonValue(key); }));
        else
            numbers.insert(it.key(), it->text.isEmpty() ? QJsonValue(it->value) : QJsonValue(it->text));
    for (const RigDrive &drive : rig.drives)
        drives.insert(rigTargetName(drive.target), drive.text);
    if (!numbers.isEmpty())
        entry->insert("numbers", numbers);
    QJsonObject shapes;
    for (auto it = rig.shapes.cbegin(); it != rig.shapes.cend(); ++it) {
        const QJsonValue weight = it->text.isEmpty() ? QJsonValue(it->value) : QJsonValue(it->text);
        shapes.insert(it.key(), it->bone.isEmpty() ? weight : QJsonValue(QJsonObject{{"weight", weight}, {"bone", it->bone}}));
    }
    if (!shapes.isEmpty())
        entry->insert("shapes", shapes);
    if (!drives.isEmpty())
        entry->insert("drives", drives);
    if (rig.drivesChannel(Channel::Rotation) && !rig.within.isNull())
        entry->insert("within", toArray(rig.within));
    if (rig.along != 0)
        entry->insert("along", rig.along);
    if (rig.reach.isSet()) {
        QJsonObject reach{{"target", rig.reach.target}, {"bones", rig.reach.bones}};
        if (!rig.reach.pole.isEmpty())
            reach.insert("pole", rig.reach.pole);
        if (rig.reach.stretch)
            reach.insert("stretch", true);
        if (rig.reach.turn)
            reach.insert("turn", true);
        entry->insert("reach", reach);
    }
    if (rig.aim.isSet()) {
        QJsonObject aim{{"target", rig.aim.target}, {"side", rigSideName(rig.aim.side)}};
        if (!rig.aim.offset.isNull())
            aim.insert("offset", toArray(rig.aim.offset));
        if (!rig.aim.level)
            aim.insert("level", false);
        if (!rig.aim.share.text.isEmpty())
            aim.insert("share", rig.aim.share.text);
        else if (rig.aim.share.value != 1)
            aim.insert("share", rig.aim.share.value);
        if (rig.aim.most != 180)
            aim.insert("most", rig.aim.most);
        entry->insert("aim", aim);
    }
    if (!rig.follow.isSet())
        return;
    QJsonObject follow{{"path", rig.follow.path}};
    if (!rig.follow.behind.isEmpty())
        follow.insert("behind", rig.follow.behind);
    if (rig.follow.gap != 0)
        follow.insert("gap", rig.follow.gap);
    if (!rig.follow.offset.isNull())
        follow.insert("offset", toArray(rig.follow.offset));
    if (!rig.follow.face)
        follow.insert("face", false);
    if (!rig.follow.turn.isNull())
        follow.insert("turn", toArray(rig.follow.turn));
    entry->insert("follow", follow);
}

bool rigFromJson(const QJsonObject &entry, Rig *rig, QString *field) {
    const auto bad = [field](const QString &name) {
        *field = name;
        return false;
    };
    QString why;
    const QJsonObject numbers = entry.value("numbers").toObject(), drives = entry.value("drives").toObject();
    if (entry.contains("numbers") && !entry.value("numbers").isObject())
        return bad("numbers");
    if (entry.contains("drives") && !entry.value("drives").isObject())
        return bad("drives");
    for (auto it = numbers.begin(); it != numbers.end(); ++it) {
        RigNumber number;
        if (it.value().isObject()) {
            const QJsonObject said = it.value().toObject();
            RigRead read;
            if (!isRigNumberName(it.key()) || !read.take(said).isEmpty())
                return bad("numbers." + it.key());
            const bool apart = read.what == RigRead::Distance;
            read.object = (apart ? said["distance"][0] : said.value("object")).toString();
            read.other = (apart ? said["distance"][1] : said.value("from")).toString();
            if (read.object.isEmpty() || (read.other.isEmpty() && (apart || read.space == RigRead::Object)))
                return bad("numbers." + it.key());
            number.value = std::numeric_limits<double>::quiet_NaN();
            number.read = std::make_shared<const RigRead>(read);
            rig->numbers.insert(it.key(), number);
            continue;
        }
        number.value = it.value().toDouble();
        number.text = it.value().toString();
        if (!isRigNumberName(it.key()) || (!it.value().isDouble() && !it.value().isString())
            || (it.value().isString() && !Formula::read(number.text, &number.formula, &why)))
            return bad("numbers." + it.key());
        rig->numbers.insert(it.key(), number);
    }
    const QJsonObject shapes = entry.value("shapes").toObject();
    if (entry.contains("shapes") && !entry.value("shapes").isObject())
        return bad("shapes");
    for (auto it = shapes.begin(); it != shapes.end(); ++it) {
        const QJsonValue weight = it.value().isObject() ? it.value().toObject().value("weight") : it.value();
        RigShape shape;
        shape.value = weight.toDouble();
        shape.text = weight.toString();
        shape.bone = it.value().toObject().value("bone").toString();
        if (!isShapeName(it.key()) || (!weight.isDouble() && !weight.isString()) || std::abs(shape.value) > maxShapeWeight
            || (weight.isString() && !Formula::read(shape.text, &shape.formula, &why)))
            return bad("shapes." + it.key());
        rig->shapes.insert(it.key(), shape);
    }
    for (auto it = drives.begin(); it != drives.end(); ++it) {
        RigDrive drive;
        drive.text = it.value().toString();
        if (!rigTargetFromName(it.key(), &drive.target) || !Formula::read(drive.text, &drive.formula, &why))
            return bad("drives." + it.key());
        rig->drives << drive;
    }
    if (entry.contains("within") && !fromArray(entry.value("within"), &rig->within))
        return bad("within");
    if (entry.contains("along") && (!entry.value("along").isDouble() || std::abs(entry.value("along").toDouble()) > maxAlong))
        return bad("along");
    rig->along = entry.value("along").toDouble();
    if (entry.contains("reach")) {
        const QJsonObject reach = entry.value("reach").toObject();
        rig->reach.target = reach.value("target").toString();
        rig->reach.pole = reach.value("pole").toString();
        rig->reach.bones = reach.value("bones").toInt();
        rig->reach.stretch = reach.value("stretch").toBool();
        rig->reach.turn = reach.value("turn").toBool();
        if (rig->reach.target.isEmpty())
            return bad("reach.target");
        if (reach.contains("pole") && rig->reach.pole.isEmpty())
            return bad("reach.pole");
        if (rig->reach.bones < 1 || rig->reach.bones > maxReachBones)
            return bad("reach.bones");
        for (const char *name : {"stretch", "turn"})
            if (reach.contains(name) && !reach.value(name).isBool())
                return bad(QString("reach.") + name);
    }
    if (entry.contains("aim")) {
        const QJsonObject aim = entry.value("aim").toObject();
        rig->aim.target = aim.value("target").toString();
        if (rig->aim.target.isEmpty())
            return bad("aim.target");
        if (!rigSideFromName(aim.value("side").toString(), &rig->aim.side))
            return bad("aim.side");
        if (aim.contains("offset") && !fromArray(aim.value("offset"), &rig->aim.offset))
            return bad("aim.offset");
        if (aim.contains("level") && !aim.value("level").isBool())
            return bad("aim.level");
        rig->aim.level = aim.value("level").toBool(true);
        const QJsonValue share = aim.value("share");
        rig->aim.share.value = share.toDouble(1);
        rig->aim.share.text = share.toString();
        if (aim.contains("share") && !(share.isDouble() && rig->aim.share.value >= 0 && rig->aim.share.value <= 1)
            && !(share.isString() && Formula::read(rig->aim.share.text, &rig->aim.share.formula, &why)))
            return bad("aim.share");
        rig->aim.most = aim.value("most").toDouble(180);
        if (aim.contains("most") && (!aim.value("most").isDouble() || rig->aim.most < 0 || rig->aim.most > 180))
            return bad("aim.most");
    }
    if (!entry.contains("follow"))
        return true;
    const QJsonObject follow = entry.value("follow").toObject();
    rig->follow.path = follow.value("path").toString();
    rig->follow.behind = follow.value("behind").toString();
    rig->follow.gap = follow.value("gap").toDouble();
    rig->follow.face = follow.value("face").toBool(true);
    if (rig->follow.path.isEmpty())
        return bad("follow.path");
    if (follow.contains("behind") && rig->follow.behind.isEmpty())
        return bad("follow.behind");
    if (follow.contains("gap") && (!follow.value("gap").isDouble() || std::abs(rig->follow.gap) > maxAlong))
        return bad("follow.gap");
    if (follow.contains("face") && !follow.value("face").isBool())
        return bad("follow.face");
    if (follow.contains("offset") && !fromArray(follow.value("offset"), &rig->follow.offset))
        return bad("follow.offset");
    if (follow.contains("turn") && !fromArray(follow.value("turn"), &rig->follow.turn))
        return bad("follow.turn");
    return true;
}

} // namespace scenefile
