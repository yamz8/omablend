#include "editsave.h"

#include <QFileInfo>
#include <cstdio>

#include "backend.h"
#include "livesession.h"
#include "scenediff.h"
#include "scenefile.h"
#include "scenelock.h"
#include "sceneops.h"

QString existsAlready(const QString &path) {
    return QString("%1 exists already; leave out --new to edit it, or give --replace to start it over from nothing.").arg(path);
}

bool editAndSave(Backend &backend, EditJob &job, const QJsonArray &ops, QJsonObject *result, QString *error, QJsonObject *extra) {
    const QString file = QFileInfo(job.path).absoluteFilePath();
    const auto failWith = [&](const QString &message, const QJsonObject &more = {}) {
        *error = message, *extra = more;
        return false;
    };
    // --out may name the scene itself, in whatever way: that is saving it over
    // itself, with the same care for others who are changing it.
    const bool elsewhere = !job.out.isEmpty() && !sameSceneFile(job.out, job.path);
    job.target = elsewhere ? job.out : job.path;
    job.inPlace = job.write && !elsewhere;
    if (job.inWindow && job.inPlace) {
        // Long enough for the person to finish a drag or answer a dialog,
        // and said on stderr, so whoever waits knows what for.
        const int wait = job.waitMilliseconds;
        const LiveAnswer answer = askWindow(job.path, {{"do", "edit"}, {"ops", ops}}, wait, [&] {
            fprintf(stderr, "%s\n", qPrintable(QString("Waiting up to %1 seconds: the person's window is %2.").arg(wait / 1000).arg(busyText(windowBusyWith(job.path)))));
        }, 2000, job.givenUp);
        if (answer.status == LiveAnswer::NoAnswer) {
            const QString with = windowBusyWith(job.path);
            if (!with.isEmpty() && job.givenUp && job.givenUp())
                return failWith("Stopped while waiting for the person's window.");
            QJsonObject more{{"file", file}};
            if (!with.isEmpty())
                more.insert("busyWith", with);
            return failWith(noAnswerText(with, wait), more);
        }
        if (answer.status == LiveAnswer::Answered) {
            if (!answer.reply.value("ok").toBool()) {
                QJsonObject more = answer.reply;
                more.remove("ok");
                more.remove("error");
                return failWith(answer.reply.value("error").toString(), more);
            }
            *result = answer.reply;
            return true;
        }
        // Closed just now: the file is what there is.
    }

    // From here to the save no other Omablend may write the scene, and it is
    // read again if one did while the operations were coming in.
    const SceneLock lock(job.target, job.write ? 30000 : 0);
    if (job.write && !lock.held())
        return failWith(QString("Another program has been changing %1 for 30 seconds; try again.").arg(job.target), {{"file", file}});
    if (job.fresh && QFileInfo::exists(job.target)) {
        if (!job.replace && job.write)
            return failWith(existsAlready(job.target), {{"file", file}});
        // A slip in the path must not cost someone their notes or a picture.
        if (Backend there; job.replace && QFileInfo(job.target).size() > 0 && !there.open(job.target))
            return failWith(QString("%1 is no scene that can be read, so it isn't written over. Give another name, or remove it first.").arg(job.target), {{"file", file}});
        // A person's work is changed in steps they can undo, and never started over.
        if (job.replace && askWindow(job.target, {{"do", "scene"}}).status != LiveAnswer::NoWindow)
            return failWith(QString("%1 is open in the person's window, so it can't be started over. Leave out --replace to change what is there.").arg(job.target), {{"file", file}});
    }
    if (!job.fresh && job.inPlace && (job.inWindow || backend.changedOnDisk()) && !backend.open(job.path))
        return failWith(backend.error(), {{"file", file}});

    const SceneState before = SceneState::of(backend);
    if (job.before)
        job.before(backend);
    QJsonArray results;
    QString why;
    int failedAt = -1;
    if (!applyOps(backend, ops, &results, &why, &failedAt)) {
        const QJsonValue op = failedAt >= 0 ? ops[failedAt].toObject().value("op") : QJsonValue();
        return failWith(why, {{"failedAt", failedAt >= 0 ? QJsonValue(failedAt) : QJsonValue()}, {"op", op.isString() ? op : QJsonValue()}});
    }

    const QJsonObject changes = diffShort(diffScenes(before, SceneState::of(backend)));
    if (const QString refused = refusedByRules(changes); !refused.isEmpty())
        return failWith(refused, {{"file", file}, {"rules", changes.value("rules")}});

    if (job.write && !backend.saveLocked(job.target))
        return failWith(backend.error(), {{"file", QFileInfo(job.target).absoluteFilePath()}});

    *result = {{"ok", true},
               {"applied", int(ops.size())},
               {"results", results},
               {"objects", backend.count()},
               {"changes", changes},
               {"warnings", QJsonArray::fromStringList(unknownFields(backend.storedObjects(), backend.extraFields()) + cutShort(backend.storedObjects()))}};
    if (!backend.keptOld().isEmpty())
        result->insert("keptOld", backend.keptOld());
    return true;
}
