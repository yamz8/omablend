#include "sceneopsparts.h"

#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <utility>

#include "agentcommands.h"
#include "backend.h"
#include "cuts.h"
#include "ground.h"
#include "sceneindex.h"
#include "sceneops.h"
#include "shownscene.h"

// The operations on keys.

using namespace sceneops;

namespace {

QString framesText(const Track &track) {
    QStringList frames;
    for (const Key &key : track.keys)
        frames << QString::number(key.frame);
    if (frames.size() > 8)
        frames = frames.mid(0, 8) << "...";
    return frames.join(", ");
}

// "frame 88", "frames 88 and 90", the first few of many.
QString framesNamed(const QVector<int> &frames) {
    QStringList said;
    for (int frame : frames.mid(0, 8))
        said << QString::number(frame);
    if (frames.size() > 8)
        said << QString("%1 more").arg(frames.size() - 8);
    const QString last = said.takeLast();
    return said.isEmpty() ? "frame " + last : "frames " + said.join(", ") + " and " + last;
}

QString problemText(const RetimeProblem &problem, const QString &object) {
    const QString channel = keyedName(problem.channel);
    switch (problem.kind) {
    case RetimeProblem::BadRange: return "to must be after from, for there to be frames to stretch";
    case RetimeProblem::NoKeys: return "there are no keys there to move";
    case RetimeProblem::Collision:
        return QString("%1's %2 has %3 in the way at %4, which would be landed on or passed; give \"replace\": true to have %5 go, "
                       "or move less")
            .arg(object, channel, problem.frames.size() == 1 ? "a key" : "keys", framesNamed(problem.frames),
                 problem.frames.size() == 1 ? "it" : "them");
    case RetimeProblem::OutOfRange:
        return QString("a %1 key of %2 would go to frame %3, and frames go from %4 to %5")
            .arg(channel, object)
            .arg(problem.frames.value(0))
            .arg(Timing::minFrame)
            .arg(Timing::maxFrame);
    case RetimeProblem::TooMany:
        return QString("%1's %2 would have %3 keys, and a track holds %4 at most").arg(object, channel).arg(problem.frames.value(0)).arg(maxKeysPerTrack);
    case RetimeProblem::None: break;
    }
    return {};
}

// What the retiming became, in the result: each list says how many there are
// and names the first of them.
QJsonObject reportJson(const RetimeReport &report, const QVector<SceneObject> &objects, const Timing &before, const Timing &after) {
    constexpr qsizetype most = 20;
    QJsonObject json{{"keys", report.keys}, {"last", QJsonObject{{"from", before.last}, {"to", after.last}}}};
    const auto list = [&](const char *name, const auto &notes, const auto &fields) {
        if (notes.isEmpty())
            return;
        QJsonArray entries;
        for (const auto &note : notes.mid(0, most)) {
            QJsonObject entry = fields(note);
            entry.insert("object", objects[note.object].name);
            entry.insert("channel", keyedName(note.channel));
            entries << entry;
        }
        json.insert(name, entries);
        if (notes.size() > most)
            json.insert(QString("%1More").arg(name), int(notes.size() - most));
    };
    list("longer", report.longer, [](const RetimeNote &note) {
        return QJsonObject{{"from", QJsonArray{note.first, note.last}}, {"to", QJsonArray{note.newFirst, note.newLast}}};
    });
    list("held", report.held, [](const RetimeHeld &note) {
        return QJsonObject{{"from", note.frame}, {"to", note.until}, {"midMove", note.under}};
    });
    list("recorded", report.recorded, [](const RetimeRecorded &note) {
        return QJsonObject{{"keysBefore", note.before}, {"keysAfter", note.after}};
    });
    list("replaced", report.replaced, [](const RetimeLost &note) {
        QJsonArray frames;
        for (int frame : note.frames)
            frames << frame;
        return QJsonObject{{"frames", frames}};
    });
    return json;
}

} // namespace

namespace sceneops {

bool applyRetime(Run &run, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    QVector<int> ids;
    if ((op.contains("object") || op.contains("objects")) && !run.targets(op, &ids, error))
        return false;
    if (ids.isEmpty())
        for (const SceneObject &object : run.stored())
            if (!object.tracks.isEmpty())
                ids << object.id;
    const Timing before = backend.timing();
    Retime how;
    how.stretch = !op.contains("shift");
    how.from = op.contains("from") ? op.value("from").toInt() : how.stretch ? before.first : Timing::minFrame;
    how.to = op.value("to").toInt(-1);
    how.shift = op.value("shift").toInt();
    how.ripple = op.value("ripple").toBool(true);
    how.hold = op.value("hold").toBool();
    how.replace = op.value("replace").toBool();
    if (how.stretch && how.to < 0) {
        how.to = before.last;
        for (int id : std::as_const(ids))
            for (int frame : keyFrames(run.object(id).tracks))
                how.to = std::max(how.to, frame);
    }
    if (how.stretch) {
        how.length = op.contains("length") ? op.value("length").toInt()
                                           : int(std::lround(std::max(1.0, (how.to - how.from) * op.value("stretch").toDouble())));
        if (how.length == how.to - how.from) {
            *error = QString("frames %1 to %2 already take %3 frames, so nothing would change").arg(how.from).arg(how.to).arg(how.length);
            return false;
        }
    }
    RetimeReport report;
    RetimeProblem problem;
    if (!backend.retime(QList<int>(ids.cbegin(), ids.cend()), how, op.value("keepLast").toBool(), &report, &problem)) {
        const QString object = problem.object < ids.size() ? nameOf(run.object(ids[problem.object])) : QString();
        *error = problemText(problem, object);
        return false;
    }
    // The report counts by place among the objects asked for.
    QVector<SceneObject> objects;
    for (int id : std::as_const(ids))
        objects << run.object(id);
    for (int row : std::as_const(report.objects))
        outcome->ids << ids[row];
    outcome->extra.insert("retimed", reportJson(report, objects, before, backend.timing()));
    if (!report.ungrounded.isEmpty()) {
        QStringList names;
        for (int row : std::as_const(report.ungrounded))
            names << nameOf(objects[row]);
        outcome->extra.insert("said", QJsonArray{groundForgotten(names)});
    }
    return true;
}

bool applyKey(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const QString name = op.value("channel").toString();
    Keyed channel;
    keyedFromName(name, &channel);
    QJsonArray entries;
    for (const QJsonValue &entry : op.value("keys").toArray()) {
        QJsonObject key = entry.toObject();
        if (!key.contains("ease") && op.contains("ease"))
            key.insert("ease", op.value("ease"));
        entries << key;
    }
    if (!op.contains("keys")) {
        QJsonObject single{{"frame", op.value("frame")}};
        if (op.contains("value"))
            single.insert("value", op.value("value"));
        if (op.contains("ease"))
            single.insert("ease", op.value("ease"));
        entries << single;
    }
    const int each = op.value("each").toInt();
    int later = -each;
    for (int id : ids) {
        later += each;
        const SceneObject &object = run.object(id);
        if (const QString why = keyRefused(object, channel); !why.isEmpty()) {
            *error = why;
            return false;
        }
        if (!channelFits(channel.channel, object.hasMesh(), object.isLight(), object.isCamera())
            || (channel == Channel::Scale && !object.hasScale())) {
            if (channel == Channel::Height && object.kind == "area") {
                *error = nameOf(object) + " is an area light, whose height can't be keyed: it is the same in every frame.";
                return false;
            }
            *error = QString("%1 is %2, which has no %3 channel").arg(nameOf(object), kindOf(object), name);
            return false;
        }
        if (channel == Channel::FieldOfView && object.parallelHeight > 0) {
            *error = noAngle(object);
            return false;
        }
        for (const QJsonValue &entryValue : entries) {
            const QJsonObject entry = entryValue.toObject();
            const int frame = entry.value("frame").toInt() + later;
            if (frame < Timing::minFrame || frame > Timing::maxFrame) {
                *error = QString("each: %1's key would go to frame %2, and frames go from %3 to %4")
                             .arg(nameOf(object)).arg(frame).arg(Timing::minFrame).arg(Timing::maxFrame);
                return false;
            }
            const SceneObject now = run.object(id);
            QVector3D value;
            if (entry.contains("value"))
                keyValue(channel.channel, entry.value("value"), &value, error);
            else
                value = channel.channel == Channel::Number ? QVector3D(float(numberAt(now, channel.number, frame)), 0, 0)
                    : channel.channel == Channel::Shape ? QVector3D(float(shapeAt(now, channel.number, frame)), 0, 0)
                                                   : channelValue(ownPose(now, frame), channel.channel);
            if (channel == Channel::Height && value.x() <= 0) {
                *error = QString("%1 has perspective, so it has no height to set a key to: give a value, and it has no perspective in any frame").arg(nameOf(now));
                return false;
            }
            const Track *track = trackFor(now.tracks, channel);
            const QString ease = entry.value("ease").toString();
            if (!backend.setKeyAt(id, name, frame, value, ease) && track && track->keys.size() >= maxKeysPerTrack
                && !hasKey(now.tracks, channel, frame)) {
                *error = QString("%1's %2 track has %3 keys, the most a track can hold")
                             .arg(nameOf(now), name)
                             .arg(maxKeysPerTrack);
                return false;
            }
        }
    }
    outcome->ids = ids;
    return true;
}

bool applyUnkey(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    QVector<int> frames;
    if (op.contains("frame"))
        frames << op.value("frame").toInt();
    for (const QJsonValue &frame : op.value("frames").toArray())
        frames << frame.toInt();
    Keyed named;
    const bool oneChannel = op.contains("channel");
    if (oneChannel)
        keyedFromName(op.value("channel").toString(), &named);
    for (int id : ids) {
        const SceneObject object = run.object(id);
        if (object.tracks.isEmpty()) {
            *error = QString("%1 has no keys").arg(nameOf(object));
            return false;
        }
        const Track *only = oneChannel ? trackFor(object.tracks, named) : nullptr;
        if (oneChannel && !only) {
            QStringList channels;
            for (const Track &track : object.tracks)
                channels << keyedName(track.of());
            *error = QString("%1 has no keys on %2; it has keys on %3")
                         .arg(nameOf(object), keyedName(named), channels.join(", "));
            return false;
        }
        bool removedAny = false;
        for (const Track &track : object.tracks) {
            if (oneChannel && track.of() != named)
                continue;
            QVector<int> wanted = frames;
            if (wanted.isEmpty())
                for (const Key &key : track.keys)
                    wanted << key.frame;
            for (int frame : std::as_const(wanted)) {
                if (hasKey(object.tracks, track.of(), frame)) {
                    backend.removeKeyAt(id, keyedName(track.of()), frame);
                    removedAny = true;
                } else if (oneChannel) {
                    *error = QString("%1 has no %2 key at frame %3; its %2 keys are at %4")
                                 .arg(nameOf(object), keyedName(track.of()))
                                 .arg(frame)
                                 .arg(framesText(track));
                    return false;
                }
            }
        }
        if (!removedAny) {
            QStringList all;
            for (int frame : keyFrames(object.tracks))
                all << QString::number(frame);
            *error = QString("%1 has no key at frame %2; its keys are at %3")
                         .arg(nameOf(object))
                         .arg(frames.value(0))
                         .arg(all.join(", "));
            return false;
        }
    }
    outcome->ids = ids;
    return true;
}

bool applyClear(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    for (int id : ids)
        if (run.object(id).tracks.isEmpty()) {
            *error = QString("%1 has no keys to clear").arg(nameOf(run.object(id)));
            return false;
        }
    backend.selectObjects(QList<int>(ids.cbegin(), ids.cend()));
    backend.setCurrentFrame(op.contains("frame") ? op.value("frame").toInt() : run.first());
    backend.clearAnimation();
    backend.select(-1);
    backend.setCurrentFrame(run.first());
    outcome->ids = ids;
    return true;
}

} // namespace sceneops
