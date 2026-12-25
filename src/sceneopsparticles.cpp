#include "sceneopsparts.h"

#include <QJsonObject>

#include "backend.h"
#include "particles.h"
#include "particlescene.h"
#include "sceneops.h"

// The operation that has an object give off particles (see particles.h).

using namespace sceneops;

namespace sceneops {

namespace {
// The fields as the file has them: colours one way only, and objects by their
// lasting ids. Of the settings within settings too.
bool asKept(Run &run, QJsonObject *fields, const QString &within, QString *error) {
    if (QColor rgb; fields->contains("color") && color(fields->value("color"), &rgb))
        (*fields)["color"] = rgb.name();
    for (const char *name : {"colors", "colorOverLife"}) {
        const QString field = QLatin1String(name);
        if (!fields->value(field).isArray())
            continue;
        QJsonArray list;
        for (const QJsonValue &one : fields->value(field).toArray()) {
            QColor rgb;
            list << (color(one, &rgb) ? QJsonValue(rgb.name()) : one);
        }
        (*fields)[field] = list;
    }
    if (const QJsonValue copies = fields->value("copies"); fields->contains("copies") && !copies.isNull()) {
        const int id = run.resolve(copies, within + "copies", error);
        if (id < 0)
            return false;
        if (!run.object(id).hasMesh()) {
            *error = QString("%1copies: %2 is %3, and only an object with a mesh can be copied").arg(within, nameOf(run.object(id)), kindOf(run.object(id)));
            return false;
        }
        (*fields)["copies"] = run.object(id).key;
    }
    if (fields->value("over").isArray()) {
        QVector<int> ids;
        if (!run.resolveAll(fields->value("over").toArray(), within + "over", &ids, error))
            return false;
        QJsonArray keys;
        for (const int id : std::as_const(ids)) {
            if (!run.object(id).hasMesh()) {
                *error = QString("%1over: %2 is %3, which has no surface to hit").arg(within, nameOf(run.object(id)), kindOf(run.object(id)));
                return false;
            }
            keys << run.object(id).key;
        }
        (*fields)["over"] = keys;
    }
    for (const char *name : {"splash", "burst", "trail"}) {
        const QString field = QLatin1String(name);
        if (!fields->value(field).isObject())
            continue;
        QJsonObject inner = fields->value(field).toObject();
        if (!asKept(run, &inner, field + '.', error))
            return false;
        (*fields)[field] = inner;
    }
    return true;
}
} // namespace

bool applyParticles(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    QVector<int> ids;
    if (!run.targets(op, &ids, error))
        return false;
    QJsonObject fields = op;
    for (const char *other : {"op", "object", "objects", "name", "rename", "remove"})
        fields.remove(QLatin1String(other));
    const QString named = op.value("name").toString().trimmed(), renamed = op.value("rename").toString().trimmed();
    const bool removes = op.contains("remove");
    if (removes && (!fields.isEmpty() || op.contains("rename"))) {
        *error = "remove takes the particles off, so nothing else can be said of them";
        return false;
    }
    if (!asKept(run, &fields, {}, error))
        return false;
    // All are worked out before any is changed.
    QHash<int, QVector<Particles>> made;
    for (const int id : std::as_const(ids)) {
        const SceneObject &object = run.object(id);
        if (!object.hasMesh()) {
            *error = QString("%1 is %2, and only an object with a mesh gives off particles: add one, a small sphere or a plane, and hide it with \"showEmitter\": false").arg(nameOf(object), kindOf(object));
            return false;
        }
        QVector<Particles> sets = object.particles;
        QStringList names;
        for (const Particles &set : std::as_const(sets))
            names << quoted(set.name);
        const auto at = [&](const QString &name) {
            return std::find_if(sets.cbegin(), sets.cend(), [&](const Particles &set) { return set.name == name; }) - sets.cbegin();
        };
        const QString called = named.isEmpty() ? QString() : " called " + quoted(named);
        if (removes) {
            if (sets.isEmpty() || (!named.isEmpty() && at(named) == sets.size())) {
                *error = QString("%1 has no particles%2%3").arg(nameOf(object), called, names.isEmpty() ? QString() : ", only " + names.join(", "));
                return false;
            }
            if (named.isEmpty())
                sets.clear();
            else
                sets.removeAt(at(named));
            made.insert(id, sets);
            continue;
        }
        if (named.isEmpty() && sets.size() > 1) {
            *error = QString("%1 gives off more than one kind of particles: say which by name, %2").arg(nameOf(object), names.join(" or "));
            return false;
        }
        const qsizetype which = named.isEmpty() ? 0 : at(named);
        if (which == sets.size()) {
            if (sets.size() >= maxParticleSets) {
                *error = QString("%1 has %2 sets of particles already, the most an object can have").arg(nameOf(object)).arg(maxParticleSets);
                return false;
            }
            if (!renamed.isEmpty()) {
                *error = QString("%1 has no particles%2 to rename").arg(nameOf(object), called);
                return false;
            }
            Particles fresh;
            if (!named.isEmpty())
                fresh.name = named;
            sets << fresh;
        }
        QJsonObject change = fields;
        if (!renamed.isEmpty()) {
            if (at(renamed) != sets.size() && at(renamed) != which) {
                *error = QString("%1 has particles called %2 already").arg(nameOf(object), quoted(renamed));
                return false;
            }
            change.insert("name", renamed);
        }
        QString why;
        if (!particlesFromJson(change, &sets[which], &why)) {
            *error = why;
            return false;
        }
        made.insert(id, sets);
    }
    run.backend.editRigs(QList<int>(ids.cbegin(), ids.cend()), [&](SceneObject &one) {
        one.particles = made.value(one.id);
        return true;
    });
    outcome->ids = ids;
    if (!removes) {
        const Timing timing = run.backend.timing();
        QJsonArray notes;
        for (const int id : std::as_const(ids)) {
            const int row = run.rowOf(id);
            const SceneObject &object = run.object(id);
            for (int i = 0; i < object.particles.size(); ++i) {
                const Particles &set = object.particles[i];
                if (!named.isEmpty() && set.name != named && set.name != renamed)
                    continue;
                // What matters most is checked where it can still be put
                // right: whether any come, and where they go. At the frame
                // where the first are old enough to have got somewhere.
                const int from = set.from == Particles::unset ? timing.first : set.from;
                const int frame = std::max(from, std::min(timing.last, from + int(std::lround(double(set.life) * timing.fps * 0.5))));
                notes << QString("%1's %2: %3").arg(nameOf(object), set.name, reportWords(particleReport(run.stored(), row, i, timing, frame), frame));
                for (const QString &trouble : particleTroubles(run.stored(), row, i, timing))
                    notes << QString("%1's %2: %3").arg(nameOf(object), set.name, trouble);
            }
        }
        outcome->extra.insert("notes", notes);
    }
    return true;
}

} // namespace sceneops
