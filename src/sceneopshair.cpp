#include "sceneopsparts.h"

#include <QJsonObject>

#include "backend.h"
#include "hair.h"
#include "sceneops.h"
#include "shownscene.h"

// The operation that has a surface grow hair (see hair.h).

using namespace sceneops;

namespace sceneops {

bool applyHair(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    QVector<int> ids;
    if (!run.targets(op, &ids, error))
        return false;
    QJsonObject fields = op;
    for (const char *other : {"op", "object", "objects", "name", "rename", "remove"})
        fields.remove(QLatin1String(other));
    // The file has colours in one way only.
    for (const char *field : {"color", "tipColor", "otherColor", "otherTip"})
        if (QColor rgb; fields.contains(QLatin1String(field)) && color(fields.value(QLatin1String(field)), &rgb))
            fields[QLatin1String(field)] = rgb.name();
    const QString named = op.value("name").toString().trimmed(), renamed = op.value("rename").toString().trimmed();
    if (op.contains("strands") && op.contains("density")) {
        *error = "strands says how many there are and density how many to a square unit: give one";
        return false;
    }
    const bool removes = op.contains("remove");
    if (removes && (!fields.isEmpty() || op.contains("rename"))) {
        *error = "remove takes the hair off, so nothing else can be said of it";
        return false;
    }
    // All are worked out before any is changed.
    QHash<int, QVector<Hair>> made;
    for (const int id : std::as_const(ids)) {
        const SceneObject &object = run.object(id);
        if (!object.hasMesh()) {
            *error = QString("%1 is %2, and hair grows only on objects with a mesh").arg(nameOf(object), kindOf(object));
            return false;
        }
        QVector<Hair> hairs = object.hairs;
        QStringList names;
        for (const Hair &hair : std::as_const(hairs))
            names << quoted(hair.name);
        const auto at = [&](const QString &name) {
            return std::find_if(hairs.cbegin(), hairs.cend(), [&](const Hair &hair) { return hair.name == name; }) - hairs.cbegin();
        };
        if (removes) {
            if (hairs.isEmpty() || (!named.isEmpty() && at(named) == hairs.size())) {
                *error = QString("%1 has no hair%2%3").arg(nameOf(object), named.isEmpty() ? QString() : " called " + quoted(named), names.isEmpty() ? QString() : ", only " + names.join(", "));
                return false;
            }
            if (named.isEmpty())
                hairs.clear();
            else
                hairs.removeAt(at(named));
            made.insert(id, hairs);
            continue;
        }
        if (named.isEmpty() && hairs.size() > 1) {
            *error = QString("%1 has more than one hair: say which by name, %2").arg(nameOf(object), names.join(" or "));
            return false;
        }
        qsizetype which = named.isEmpty() ? 0 : at(named);
        if (which == hairs.size()) {
            if (hairs.size() >= maxHairs) {
                *error = QString("%1 has %2 hairs already, the most an object can have").arg(nameOf(object)).arg(maxHairs);
                return false;
            }
            if (!renamed.isEmpty()) {
                *error = QString("%1 has no hair%2 to rename").arg(nameOf(object), named.isEmpty() ? QString() : " called " + quoted(named));
                return false;
            }
            Hair fresh;
            if (!named.isEmpty())
                fresh.name = named;
            hairs << fresh;
        }
        QJsonObject change = fields;
        if (!renamed.isEmpty()) {
            if (at(renamed) != hairs.size() && at(renamed) != which) {
                *error = QString("%1 has a hair called %2 already").arg(nameOf(object), quoted(renamed));
                return false;
            }
            change.insert("name", renamed);
        } else if (!named.isEmpty()) {
            change.insert("name", named);
        }
        QString why;
        if (!hairFromJson(change, &hairs[which], &why)) {
            *error = why;
            return false;
        }
        // What it names is asked for now, when a wrong name can still be put
        // right.
        SceneObject tried = run.shownObject(id);
        tried.hairs = {std::as_const(hairs)[which]};
        const Hair &hair = tried.hairs.constFirst();
        if (const QString trouble = hairTroubles(tried).constFirst(); !trouble.isEmpty() && !hairStrands(tried, 0)) {
            *error = QString("%1's hair can't grow: %2").arg(nameOf(object), trouble);
            if (!hair.where.isEmpty() || !hair.lengthBy.isEmpty() || !hair.combBy.isEmpty())
                *error += ". Set an attribute first with the attribute operation";
            return false;
        }
        made.insert(id, hairs);
    }
    run.backend.editRigs(QList<int>(ids.cbegin(), ids.cend()), [&](SceneObject &one) {
        one.hairs = made.value(one.id);
        return true;
    });
    outcome->ids = ids;
    if (!removes) {
        QJsonArray notes;
        for (const int id : std::as_const(ids)) {
            const SceneObject &shown = run.shownObject(id);
            const QStringList troubles = hairTroubles(shown);
            for (qsizetype i = 0; i < shown.hairs.size(); ++i) {
                if (named.isEmpty() || shown.hairs[i].name == named || shown.hairs[i].name == renamed)
                    notes << QString("%1: %2").arg(nameOf(shown), hairWords(shown, int(i)));
                if (!troubles[i].isEmpty())
                    notes << QString("%1's %2: %3").arg(nameOf(shown), shown.hairs[i].name, troubles[i]);
            }
        }
        outcome->extra.insert("notes", notes);
    }
    return true;
}

} // namespace sceneops
