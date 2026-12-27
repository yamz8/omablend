#include "variants.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <algorithm>

#include "agentcommands.h"
#include "ground.h"
#include "heldimages.h"
#include "rig.h"
#include "scenelock.h"

namespace {
const QString ending = ".omablend";

QString fileIn(const QString &scenePath, const QString &part, const QString &name, const QString &suffix = ending) {
    return QString("%1/%2%3%4").arg(variantsFolder(scenePath), part, name, suffix);
}
QString begunFile(const QString &scene, const QString &name) { return fileIn(scene, ".begun/", name); }
QString notesFile(const QString &scene, const QString &name) { return fileIn(scene, ".begun/", name, ".json"); }
QString takenFile(const QString &scene, const QString &name) { return fileIn(scene, ".taken/", name); }

bool writeScene(const Backend &scene, const QString &path, QString *error) {
    const QString folder = QFileInfo(path).absolutePath();
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    // Images only held so far go beside the scene itself: a window's own are
    // gone once it closes.
    QString why;
    const QHash<QString, QString> moved = scene.heldImages().settle(scene.storedObjects(), path, &why);
    if (!why.isEmpty()) {
        *error = QString("Could not write %1: %2.").arg(path, why);
        return false;
    }
    const auto written = [&] {
        const auto write = [&](QByteArrayView piece) { return file.write(piece.data(), piece.size()) == piece.size(); };
        return scene.sendScene(write, folder, moved) && file.commit();
    };
    if (QDir().mkpath(folder) && file.open(QIODevice::WriteOnly) && written())
        return true;
    *error = QString("Could not write %1: %2.").arg(path, file.errorString());
    return false;
}

bool readState(const QString &path, SceneState *state, QString *error) {
    Backend scene;
    if (!scene.open(path)) {
        *error = scene.error();
        return false;
    }
    *state = SceneState::of(scene);
    return true;
}

QJsonArray conflictsJson(const QVector<MergeConflict> &conflicts) {
    QJsonArray list;
    for (const MergeConflict &one : conflicts)
        list << QJsonObject{{"id", one.id.isEmpty() ? QJsonValue() : QJsonValue(one.id)}, {"name", one.name}, {"field", one.field}};
    return list;
}
} // namespace

void tellUngrounded(const MergeResult &merged, QJsonObject *result) {
    if (merged.ungrounded.isEmpty())
        return;
    QJsonArray list;
    QStringList names;
    for (const MergeConflict &one : merged.ungrounded) {
        list << QJsonObject{{"id", one.id}, {"name", one.name}};
        names << '"' + one.name + '"';
    }
    result->insert("ungrounded", list);
    result->insert("said", QJsonArray{groundForgotten(names)});
}

QString variantsFolder(const QString &scenePath) {
    const QFileInfo info(scenePath);
    return info.absoluteDir().filePath(info.completeBaseName() + ".variants");
}

QString variantNameProblem(const QString &name) {
    const bool plain = std::all_of(name.cbegin(), name.cend(), [](QChar c) { return c.isLetterOrNumber() || c == ' ' || c == '-' || c == '_'; });
    if (name.isEmpty() || name.size() > 64 || !plain || name != name.trimmed())
        return QString("\"%1\" can't name a variant: use up to 64 letters, digits, spaces, - and _.").arg(name);
    return {};
}

QVector<Variant> variantsOf(const QString &scenePath) {
    QVector<Variant> variants;
    const QDir folder(variantsFolder(scenePath));
    for (const QFileInfo &file : folder.entryInfoList({"*" + ending}, QDir::Files, QDir::Name)) {
        const QString name = file.completeBaseName();
        // One put there by hand has no beginning to compare it with.
        if (!variantNameProblem(name).isEmpty() || !QFileInfo::exists(begunFile(scenePath, name)))
            continue;
        QFile notes(notesFile(scenePath, name));
        const QJsonObject said = notes.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(notes.readAll()).object() : QJsonObject();
        variants << Variant{name, file.absoluteFilePath(), said.value("note").toString(), said.value("made").toString()};
    }
    std::stable_sort(variants.begin(), variants.end(), [](const Variant &a, const Variant &b) { return a.made < b.made; });
    return variants;
}

QString sceneOfVariant(const QString &path) {
    const QFileInfo info(path);
    QString folder = info.absolutePath();
    if (!folder.endsWith(".variants"))
        return {};
    folder.chop(int(qstrlen(".variants")));
    const QString scene = folder + ending;
    return QFileInfo::exists(begunFile(scene, info.completeBaseName())) ? scene : QString();
}

bool makeVariant(const QString &scenePath, const Backend &scene, const Backend &from, const QString &name, const QString &note,
                 Variant *made, QString *error) {
    *error = variantNameProblem(name);
    if (!error->isEmpty())
        return false;
    // Two agents may choose one name at the same moment.
    const QString path = fileIn(scenePath, {}, name);
    const SceneLock lock(path, 5000);
    if (!lock.held()) {
        *error = QString("Another program is making the variant \"%1\".").arg(name);
        return false;
    }
    if (QFileInfo::exists(path)) {
        *error = QString("There is a variant \"%1\" already.").arg(name);
        return false;
    }
    const QString now = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    QJsonObject said{{"made", now}};
    if (!note.isEmpty())
        said.insert("note", note);
    // The variant itself last: without its beginning it would be none.
    if (!writeScene(scene, begunFile(scenePath, name), error))
        return false;
    QSaveFile notes(notesFile(scenePath, name));
    if (!notes.open(QIODevice::WriteOnly) || notes.write(QJsonDocument(said).toJson()) < 0 || !notes.commit()) {
        *error = QString("Could not write %1: %2.").arg(notes.fileName(), notes.errorString());
        return false;
    }
    // Of an earlier one of this name.
    QFile::remove(takenFile(scenePath, name));
    if (!writeScene(from, path, error))
        return false;
    *made = {name, path, note, now};
    return true;
}

QStringList variantHistory(const QString &scenePath, const QString &name) {
    return {begunFile(scenePath, name), notesFile(scenePath, name), takenFile(scenePath, name)};
}

bool dropVariant(const QString &scenePath, const QString &name, QString *error) {
    *error = variantNameProblem(name);
    if (!error->isEmpty())
        return false;
    const QString path = fileIn(scenePath, {}, name);
    if (!QFileInfo::exists(path)) {
        *error = QString("There is no variant \"%1\".").arg(name);
        return false;
    }
    if (!QFile::moveToTrash(path) && !QFile::remove(path)) {
        *error = QString("Could not remove %1.").arg(path);
        return false;
    }
    for (const QString &file : variantHistory(scenePath, name))
        QFile::remove(file);
    // Folders with nothing left in them; rmdir takes no other.
    const QDir folder(variantsFolder(scenePath));
    folder.rmdir(".begun");
    folder.rmdir(".taken");
    QDir().rmdir(folder.absolutePath());
    return true;
}

bool openVariant(const QString &scenePath, const QString &name, OpenVariant *variant, QString *error) {
    QStringList names;
    for (const Variant &one : variantsOf(scenePath)) {
        names << one.name;
        if (one.name == name)
            variant->variant = one;
    }
    if (variant->variant.name.isEmpty()) {
        *error = QString("There is no variant \"%1\".").arg(name) + didYouMean(name, names)
            + (names.isEmpty() ? QString(" The scene has none.") : QString(" There are: %1.").arg(names.join(", ")));
        return false;
    }
    if (!readState(variant->variant.path, &variant->now, error) || !readState(begunFile(scenePath, name), &variant->begun, error))
        return false;
    const QString taken = takenFile(scenePath, name);
    variant->wasTaken = QFileInfo::exists(taken);
    return !variant->wasTaken || readState(taken, &variant->taken, error);
}

bool takeVariant(const OpenVariant &variant, Backend *scene, const TakeOptions &options, QJsonObject *result) {
    const auto refuse = [&](const QString &why) {
        result->insert("error", why);
        return false;
    };
    const SceneState &theirs = variant.now, mine = SceneState::of(*scene);
    MergeOptions merge;
    merge.preferTheirs = options.prefer == "variant";
    merge.taken = variant.wasTaken ? &variant.taken : nullptr;
    for (const QJsonValue &reference : options.only) {
        QString error, gone;
        if (const int row = resolveObject(theirs.objects, reference, &error); row >= 0)
            merge.only << theirs.objects[row].key;
        else if (const int was = reference.isString() ? resolveObject(variant.begun.objects, reference, &gone) : -1; was >= 0)
            merge.only << variant.begun.objects[was].key;
        else
            return refuse("In the variant: " + error);
    }
    const MergeResult merged = mergeScenes(variant.begun, mine, theirs, merge);
    result->insert("conflicts", conflictsJson(merged.conflicts));
    if (!merged.conflicts.isEmpty() && options.prefer.isEmpty())
        return refuse(QString("Nothing was changed: the scene and the variant both changed the same things since the variant was made. %1. "
                              "Say which to go by: prefer the variant's, or the scene's.")
                          .arg(conflictsText(merged.conflicts)));
    QStringList kept = keptReads(theirs.objects, merged.scene.objects) + keptReads(mine.objects, merged.scene.objects);
    kept.removeDuplicates();
    if (!kept.isEmpty())
        result->insert("keptNumbers", QJsonArray::fromStringList(kept));
    tellUngrounded(merged, result);
    const QJsonObject changes = diffScenes(mine, merged.scene);
    result->insert("changes", diffShort(changes));
    if (const QString refused = refusedByRules(changes); !refused.isEmpty())
        return refuse(refused);
    scene->takeState(merged.scene);
    return true;
}

bool takeInWindow(const OpenVariant &variant, Backend *window, const TakeOptions &options, QJsonObject *result) {
    Backend copy;
    copy.keepNoHistory();
    copy.startFrom(*window);
    if (!takeVariant(variant, &copy, options, result))
        return false;
    const bool clean = !window->dirty() && !window->changedOnDisk();
    window->takeFrom(copy, 1);
    rememberTaken(variant);
    result->insert("saved", clean && window->save());
    return true;
}

void rememberTaken(const OpenVariant &variant) {
    // Without it a later take may ask about what this one did; no more is lost.
    QString error;
    const QFileInfo info(variant.variant.path);
    Backend scene;
    scene.keepNoHistory();
    scene.takeState(variant.now);
    writeScene(scene, info.dir().filePath(".taken/" + info.fileName()), &error);
}

bool updateVariant(const OpenVariant &variant, const Backend &scene, const QString &prefer, QJsonObject *result) {
    const SceneState &mine = variant.now;
    MergeOptions options;
    options.preferTheirs = prefer == "scene";
    const MergeResult merged = mergeScenes(variant.begun, mine, SceneState::of(scene), options);
    result->insert("conflicts", conflictsJson(merged.conflicts));
    if (!merged.conflicts.isEmpty() && prefer.isEmpty()) {
        result->insert("error", QString("Nothing was changed: the scene and the variant both changed the same things since the variant was made. %1. "
                                        "Say which to go by: prefer the variant's, or the scene's.")
                                    .arg(conflictsText(merged.conflicts)));
        return false;
    }
    if (const QStringList kept = keptReads(mine.objects, merged.scene.objects); !kept.isEmpty())
        result->insert("keptNumbers", QJsonArray::fromStringList(kept));
    tellUngrounded(merged, result);
    result->insert("changes", diffShort(diffScenes(mine, merged.scene)));
    // Opened anew, for what the file holds that a merge knows nothing of.
    Backend file;
    file.keepNoHistory();
    const QFileInfo info(variant.variant.path);
    if (file.open(variant.variant.path))
        file.takeState(merged.scene);
    if (file.error().isEmpty())
        file.saveLocked(variant.variant.path);
    if (!file.error().isEmpty()) {
        result->insert("error", file.error());
        return false;
    }
    QString error;
    if (!writeScene(scene, info.dir().filePath(".begun/" + info.fileName()), &error)) {
        result->insert("error", error);
        return false;
    }
    QFile::remove(info.dir().filePath(".taken/" + info.fileName()));
    return true;
}
