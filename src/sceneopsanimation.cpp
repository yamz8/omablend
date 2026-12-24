#include "sceneopsparts.h"

#include <QJsonObject>
#include <utility>

#include "agentcommands.h"
#include "backend.h"
#include "cuts.h"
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

} // namespace

namespace sceneops {

bool applyKey(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const QString name = op.value("channel").toString();
    Channel channel;
    channelFromName(name, &channel);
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
    for (int id : ids) {
        const SceneObject &object = run.object(id);
        if (!channelFits(channel, object.hasMesh(), object.isLight(), object.isCamera())
            || (channel == Channel::Scale && !object.hasMesh())) {
            *error = QString("%1 is %2, which has no %3 channel").arg(nameOf(object), kindOf(object), name);
            return false;
        }
        for (const QJsonValue &entryValue : entries) {
            const QJsonObject entry = entryValue.toObject();
            const int frame = entry.value("frame").toInt();
            const SceneObject now = run.object(id);
            QVector3D value;
            if (entry.contains("value"))
                keyValue(channel, entry.value("value"), &value, error);
            else
                value = channelValue(ownPose(now, frame), channel);
            QString ease = entry.value("ease").toString();
            const Track *track = trackFor(now.tracks, channel);
            if (ease.isEmpty() && track)
                for (const Key &key : track->keys)
                    if (key.frame == frame)
                        ease = easeName(key.ease);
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
    Channel named = Channel::Position;
    const bool oneChannel = op.contains("channel");
    if (oneChannel)
        channelFromName(op.value("channel").toString(), &named);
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
                channels << channelName(track.channel);
            *error = QString("%1 has no keys on %2; it has keys on %3")
                         .arg(nameOf(object), channelName(named), channels.join(", "));
            return false;
        }
        bool removedAny = false;
        for (const Track &track : object.tracks) {
            if (oneChannel && track.channel != named)
                continue;
            QVector<int> wanted = frames;
            if (wanted.isEmpty())
                for (const Key &key : track.keys)
                    wanted << key.frame;
            for (int frame : std::as_const(wanted)) {
                if (hasKey(object.tracks, track.channel, frame)) {
                    backend.removeKeyAt(id, channelName(track.channel), frame);
                    removedAny = true;
                } else if (oneChannel) {
                    *error = QString("%1 has no %2 key at frame %3; its %2 keys are at %4")
                                 .arg(nameOf(object), channelName(track.channel))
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
