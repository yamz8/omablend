#include "blendops.h"

#include <QJsonArray>
#include <algorithm>

#include "agentcommands.h"
#include "blend.h"
#include "meshes.h"

namespace {
const QStringList wholeFields{"parts", "soft", "detail"};
// Those that say what shape a part is: one of another shape takes the place of
// all it had.
const QStringList ballFields{"ball"}, boxFields{"box", "round"}, limbFields{"from", "to", "radius", "flat", "round"}, pathFields{"points", "radius"};

// The fields the operation gives put over those the part has.
QJsonObject withFields(QJsonObject part, const QJsonObject &op) {
    const auto become = [&](const QStringList &shape) {
        for (const QStringList &fields : {ballFields, boxFields, limbFields, pathFields})
            for (const QString &field : fields)
                if (!shape.contains(field))
                    part.remove(field);
    };
    if (op.contains("ball"))
        become(ballFields);
    if (op.contains("box"))
        become(boxFields);
    if (op.contains("points")) {
        become(pathFields);
        // As many radii as there were points are of no use to more of them.
        if (!op.contains("radius") && part.value("radius").isArray() && part.value("radius").toArray().size() != op.value("points").toArray().size())
            part.remove("radius");
    }
    if (op.contains("from") || op.contains("to")) {
        if (part.contains("points") && part.value("radius").toArray().size() > 2)
            part.remove("radius");
        become(limbFields);
    }
    if (op.contains("flat") && !op.value("flat").toBool())
        part.remove("round");
    for (const QString &field : blendPartFields())
        if (op.contains(field))
            part.insert(field, op.value(field));
    return part;
}
QStringList namesOf(const QJsonArray &parts) {
    QStringList names;
    for (const QJsonValue &part : parts)
        names << part["name"].toString();
    return names;
}
} // namespace

const QStringList &blendPartFields() {
    static const QStringList fields{"name", "ball", "box", "from", "to", "points", "radius", "flat", "round", "at", "rotation", "soft", "cut", "mirror"};
    return fields;
}

QString blendProblem(const QJsonObject &op) {
    const bool changes = op.contains("object") || op.contains("objects"), part = op.contains("part");
    if (!changes) {
        if (!op.contains("parts"))
            return "blend needs \"parts\", a list like [{\"name\": \"body\", \"ball\": 0.5}, ...], or, to change one there is, its \"object\"";
        for (const QString &field : blendPartFields() + QStringList{"part", "remove", "before"})
            if (op.contains(field) && field != "name" && field != "rotation" && field != "soft")
                return QString("%1 is for a part: put it in the part's own entry in parts, or name the object to change a part of one there is").arg(field);
        return {};
    }
    const QStringList own = QStringList{"op", "object", "objects", "part", "remove", "before"} + wholeFields + blendPartFields();
    for (auto it = op.begin(); it != op.end(); ++it)
        if (!own.contains(it.key()))
            return QString("blend changes the form of an object, and %1 is for set").arg(it.key());
    if (!part) {
        for (const QString &field : blendPartFields() + QStringList{"remove", "before"})
            if (op.contains(field) && field != "soft")
                return QString("%1 is for one part: name it with part").arg(field);
        return op.contains("parts") || op.contains("soft") || op.contains("detail") ? QString()
                                                                                     : QString("blend changes nothing: give parts, soft or detail, or a part and what to change of it");
    }
    if (op.contains("parts") || op.contains("detail"))
        return QString("%1 is for the whole blend, and part for one of it: give them in operations of their own").arg(op.contains("parts") ? "parts" : "detail");
    if (op.contains("remove"))
        return op.size() == 4 ? QString() : QString("remove takes the object and the part, and nothing else");
    return op.size() > 3 ? QString() : QString("blend changes nothing of the part: give %1, before or remove").arg(blendPartFields().join(", "));
}

std::optional<PolyMesh> blendFrom(const QJsonObject &op, QString *error, QString *note) {
    QJsonObject json;
    for (const QString &field : wholeFields)
        if (op.contains(field))
            json.insert(field, op.value(field));
    Blend blend;
    if (!blendFromJson(json, &blend, error))
        return std::nullopt;
    const PolyMesh mesh = blendMesh(blend, error);
    if (mesh.isEmpty())
        return std::nullopt;
    QStringList chosen;
    for (const auto &[field, value] : {std::pair("soft", blend.soft), std::pair("detail", blend.detail)})
        if (!op.contains(field))
            chosen << QString("%1 %2").arg(field).arg(value);
    if (!chosen.isEmpty())
        *note = QString("%1, as none was given; %2 faces").arg(chosen.join(" and ")).arg(mesh.faces.size());
    return mesh;
}

bool changeBlend(Backend &backend, const SceneObject &object, const QJsonObject &op, QString *error) {
    const auto fail = [&](const QString &why) {
        *error = '"' + object.name + "\": " + why;
        return false;
    };
    if (!object.mesh.blend)
        return fail("it isn't a blend, or was changed into a plain mesh; make one with blend and parts");
    QJsonObject json = blendToJson(*object.mesh.blend);
    if (op.contains("part")) {
        QJsonArray parts = json.value("parts").toArray();
        const QString name = op.value("part").toString().trimmed();
        const QStringList names = namesOf(parts);
        qsizetype place = names.indexOf(name);
        const bool shaped = op.contains("ball") || op.contains("box") || op.contains("points") || (op.contains("from") && op.contains("to"));
        if (place < 0 && (op.contains("remove") || !shaped))
            return fail(QString("it has no part \"%1\": it has %2.%3%4").arg(name, names.join(", "), didYouMean(name, names),
                                                                            op.contains("remove") ? "" : " A new one needs its shape: ball, box, from and to, or points"));
        if (op.contains("remove")) {
            parts.removeAt(place);
        } else {
            QJsonObject part = place < 0 ? QJsonObject{{"name", name}} : parts[place].toObject();
            part = withFields(part, op);
            if (place < 0)
                place = parts.size(), parts << part;
            else
                parts[place] = part;
            if (op.contains("before")) {
                parts.removeAt(place);
                const QString other = op.value("before").toString().trimmed();
                const qsizetype to = namesOf(parts).indexOf(other);
                if (to < 0)
                    return fail(QString("before: it has no other part \"%1\": it has %2").arg(other, names.join(", ")));
                parts.insert(to, part);
            }
        }
        if (parts.isEmpty())
            return fail(QString("\"%1\" is its only part: remove the object instead").arg(name));
        json.insert("parts", parts);
    } else {
        for (const QString &field : wholeFields)
            if (op.contains(field))
                json.insert(field, op.value(field));
    }
    Blend blend;
    QString why;
    if (!blendFromJson(json, &blend, &why))
        return fail(why);
    PolyMesh mesh;
    if (RoughBlends::keepSkin() && object.mesh.shapes.isEmpty() && !object.unmade) {
        if (blendRefused(blend, &why))
            return fail(why);
        mesh.vertices = object.mesh.vertices, mesh.faces = object.mesh.faces;
        mesh.blend = std::make_shared<Blend>(blend);
    } else {
        mesh = blendMesh(blend, &why);
    }
    if (mesh.isEmpty())
        return fail(why);
    return backend.setBlend(object.id, mesh) || fail("that makes no shape");
}

QString blendTrouble(const Blend &blend) {
    QStringList adding, cutting;
    const QStringList hidden = hiddenParts(blend);
    for (const BlendPart &part : blend.parts)
        if (hidden.contains(part.name))
            (part.cut ? cutting : adding) << part.name;
    QStringList said;
    if (!adding.isEmpty())
        said << QString("%1 can't be seen: inside the others, cut away, or thinner than the detail of %2").arg(adding.join(", ")).arg(blend.detail);
    if (!cutting.isEmpty())
        said << QString("%1 cuts nothing: only the parts before it are cut by it").arg(cutting.join(", "));
    return said.join("; ");
}
