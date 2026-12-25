#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "backend.h"
#include "changepicture.h"
#include "pictureregion.h"
#include "livesession.h"
#include "scenefile.h"
#include "scenelock.h"
#include "scenediff.h"
#include "sceneops.h"

// omablend edit: see agentcommands.h for the contract, and sceneops.h for
// the operations, which this only reads, applies and saves.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }

// What a retiming did, a line for each kind of thing.
QStringList retimeText(const QJsonObject &retimed) {
    if (retimed.isEmpty())
        return {};
    const QJsonObject last = retimed.value("last").toObject();
    const int keys = retimed.value("keys").toInt(), from = last.value("from").toInt(), to = last.value("to").toInt();
    QStringList lines{QString("%1 key%2 moved; the scene's last frame %3")
                          .arg(keys)
                          .arg(keys == 1 ? "" : "s", from == to ? QString("stays %1").arg(to) : QString("goes %1 → %2").arg(from).arg(to))};
    const auto say = [&](const char *name, const auto &text) {
        for (const QJsonValue &value : retimed.value(name).toArray()) {
            const QJsonObject note = value.toObject();
            lines << QString("%1 %2 ").arg(note.value("object").toString(), note.value("channel").toString()) + text(note);
        }
        if (const int more = retimed.value(QString("%1More").arg(name)).toInt(); more > 0)
            lines << QString("and %1 more like that").arg(more);
    };
    say("longer", [](const QJsonObject &note) {
        const QJsonArray was = note.value("from").toArray(), now = note.value("to").toArray();
        return QString("was under way: its move over frames %1-%2 is now over %3-%4")
            .arg(was[0].toInt()).arg(was[1].toInt()).arg(now[0].toInt()).arg(now[1].toInt());
    });
    say("held", [](const QJsonObject &note) {
        return QString(note.value("midMove").toBool() ? "stops half way from frame %1 to %2" : "stands still from frame %1 to %2")
            .arg(note.value("from").toInt()).arg(note.value("to").toInt());
    });
    say("recorded", [](const QJsonObject &note) {
        return QString("has a key on every frame, worked out anew: %1 keys became %2")
            .arg(note.value("keysBefore").toInt()).arg(note.value("keysAfter").toInt());
    });
    say("replaced", [](const QJsonObject &note) {
        return "lost its keys at " + QVariant(note.value("frames").toArray().toVariantList()).toStringList().join(", ") + ", which were in the way";
    });
    return lines;
}

void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

QString help() {
    return "Usage: omablend edit <scene> [--ops <file.json> | -] [--out <other.omablend>] [--new] [--dry-run] [--picture <out.png>] [--json]\n\n"
           "Change a scene by a JSON array of operations, read from --ops (or stdin for - or when left out),\n"
           "all or none: the first that can't be done stops the batch and nothing is written. The scene is\n"
           "saved over itself, or to --out. --new starts an empty scene, for a file that doesn't exist yet;\n"
           "--dry-run applies the batch and reports it but writes nothing. --picture draws the scene before and\n"
           "after side by side, framed on what changed, with --dry-run too; it needs a GPU. --camera NAME has it show what that\n"
           "camera sees instead, and --region x,y,w,h that part of it (shares of the picture, 0 to 1). Exits 0, or 1 with the reason on\n"
           "stderr (and as JSON with --json).\n\n"
           "Operations and their fields (omablend edit --ops-help for what each does, --ops-help lathe for one's types, ranges and example):\n"
         + opsSummary()
         + "\n\nAn object is its index (a whole number, as the list stands at that point in the batch) or its name.\n"
           "A channel with keys needs \"frame\": n (sets a key there) or \"rest\": true (the value under the keys).\n\n"
           "Example:\n"
           "  omablend edit table.omablend --new --ops - <<'EOF'\n"
           "  [{\"op\": \"add\", \"kind\": \"cube\", \"name\": \"Top\", \"position\": [0, 1, 0], \"scale\": [2.4, 0.08, 1.4]},\n"
           "   {\"op\": \"add\", \"kind\": \"camera\", \"position\": [4, 3, 5], \"lookAt\": \"Top\"}]\n"
           "  EOF";
}

// Where in the text a parse error is, as line:column, which an agent can
// find in what it wrote.
QString place(const QByteArray &text, int offset) {
    int line = 1, column = 1;
    for (int i = 0; i < offset && i < text.size(); ++i) {
        if (text[i] == '\n')
            ++line, column = 1;
        else
            ++column;
    }
    return QString("line %1, column %2").arg(line).arg(column);
}
} // namespace

int editCommand(const QStringList &arguments) {
    const QStringList rest = arguments.mid(2);
    if (rest.contains("--help") || rest.contains("-h")) {
        print(stdout, help());
        return 0;
    }
    if (rest.contains("--ops-help")) {
        // What follows it names the parts wanted; without, it says what there is.
        QStringList parts;
        for (const QString &part : arguments.mid(arguments.indexOf("--ops-help") + 1))
            if (!part.startsWith('-'))
                parts << part;
        QString error;
        const QString text = parts.isEmpty() ? opsReference() : opsReference(parts, &error);
        if (!text.isEmpty())
            print(stdout, text);
        if (!error.isEmpty())
            print(stderr, error);
        return error.isEmpty() ? 0 : 1;
    }
    QCommandLineParser parser;
    parser.addOption({"ops", "The operations, a JSON array: a file, or - for stdin (the default)", "file"});
    parser.addOption({"out", "Save to this file and leave the scene as it was", "file"});
    parser.addOption({"new", "Start from an empty scene; the file must not exist yet"});
    parser.addOption({"dry-run", "Apply and report, but write nothing"});
    parser.addOption({"json", "Print the result as JSON"});
    parser.addOption({"ops-help", "Say what operations there are, or all that those named after it take"});
    parser.addOption({"picture", "Draw the scene before and after, side by side", "out.png"});
    parser.addOption({"camera", "Have the picture show what this camera sees, by its index or name after the edit", "ref"});
    parser.addOption({"region", "Have the picture show this part of what the camera sees", "x,y,w,h"});
    const bool json = rest.contains("--json");
    auto failWith = [&](const QString &message, const QJsonObject &extra = {}) {
        if (json) {
            QJsonObject result{{"ok", false}, {"error", message}};
            for (auto it = extra.begin(); it != extra.end(); ++it)
                result.insert(it.key(), it.value());
            print(result);
        }
        print(stderr, message);
        return 1;
    };
    // Draws the change when asked to. By then it is made, so a picture that
    // can't be drawn is said beside what was done and is no failure of it.
    const auto picture = [&](Backend *before, Backend *after, QJsonObject *result) {
        if (!parser.isSet("picture"))
            return;
        const QString path = parser.value("picture");
        QString error;
        ChangeLook look;
        parseRegion(parser.value("region"), &look.region);
        if (parser.isSet("camera")) {
            const int row = resolveObject(after->storedObjects(), parser.value("camera"), &error);
            if (row < 0 || !after->storedObjects()[row].isCamera()) {
                result->insert("pictureError", row < 0 ? "--camera: " + error : QString("--camera: that is no camera."));
                return;
            }
            look.camera = after->storedObjects()[row].key;
        }
        if (drawChange(before, after, diffScenes(SceneState::of(*before), SceneState::of(*after)), path, &error, look))
            result->insert("picture", QFileInfo(path).absoluteFilePath());
        else
            result->insert("pictureError", error);
    };
    // What was done, by the window or here, as JSON or as a line each.
    const auto report = [&](QJsonObject result, const QString &target, bool written) {
        const bool live = result.contains("saved");
        const bool saved = result.value("saved").toBool(true);
        if (json) {
            result.insert("file", QFileInfo(target).absoluteFilePath());
            result.insert("inWindow", live);
            if (!written || !saved)
                result.insert("written", false);
            result.remove("saved");
            print(result);
            return 0;
        }
        // Of a long batch only the first operations that merely went well are told
        // one by one, and the others counted: hundreds of lines would hide the few
        // that say something. The JSON has them all.
        const QJsonArray results = result.value("results").toArray();
        constexpr int longBatch = 40, toldFirst = 10, namedAtOnce = 12;
        static const QStringList plain{"op", "objects", "rule", "collection", "removed", "modifiers"};
        int told = 0;
        QMap<QString, int> untold;
        for (const QJsonValue &value : results) {
            const QJsonObject one = value.toObject();
            const QStringList fields = one.keys();
            if (results.size() > longBatch && std::all_of(fields.begin(), fields.end(), [](const QString &field) { return plain.contains(field); })
                && ++told > toldFirst) {
                ++untold[one.value("op").toString()];
                continue;
            }
            QStringList named;
            for (const QJsonValue &object : one.value("objects").toArray()) {
                const QJsonValue index = object.toObject().value("index");
                named << QString("%1 \"%2\"").arg(index.isNull() ? QString("(gone)") : QString::number(index.toInt()),
                                                 object.toObject().value("name").toString());
            }
            if (named.size() > namedAtOnce)
                named = named.mid(0, namedAtOnce - 2) << QString("and %1 more, to %2").arg(named.size() - namedAtOnce + 2).arg(named.last());
            if (const QJsonObject rule = one.value("rule").toObject(); !rule.isEmpty())
                named.prepend(QString("#%1 %2%3").arg(rule.value("id").toString(), rule.value("says").toString(),
                                                     rule.value("removed").toBool() ? " (removed)" : ""));
            if (const QJsonObject collection = one.value("collection").toObject(); !collection.isEmpty())
                named.prepend(QString("\"%1\"%2").arg(collection.value("name").toString(),
                                                    collection.value("removed").toBool() ? " removed" : collection.value("made").toBool() ? " made" : ""));
            QString line = one.value("op").toString() + " → " + (named.isEmpty() ? QString("done") : named.join(", "));
            if (one.value("removed").toBool())
                line += " (removed)";
            if (one.contains("modifiers")) {
                QStringList places;
                for (const QJsonValue &index : one.value("modifiers").toArray())
                    places << QString::number(index.toInt());
                line += "  modifier " + places.join(", ");
            }
            if (const int others = one.value("alsoChanged").toInt(); others > 0)
                line += QString("  and %1 other%2 that share it").arg(others).arg(others == 1 ? "" : "s");
            if (const QJsonArray gone = one.value("removedWithIt").toArray(); !gone.isEmpty())
                line += "  and removed " + QVariant(gone.toVariantList()).toStringList().join(", ") + ", which only made it";
            print(stdout, line);
            if (const QJsonArray baked = one.value("modifiersApplied").toArray(); !baked.isEmpty())
                print(stdout, "  applied its modifiers first (" + QVariant(baked.toVariantList()).toStringList().join(", ") + "), as it is cut the way it is seen");
            for (const QJsonValue &name : one.value("noLongerShares").toArray())
                print(stdout, "  \"" + name.toString() + "\" has a mesh of its own now, as others share its shape and not its material");
            if (one.contains("closed"))
                print(stdout, "  " + one.value("closed").toString());
            for (const QJsonValue &name : one.value("noLongerCurve").toArray())
                print(stdout, "  \"" + name.toString() + "\" is a plain mesh now, no longer a curve");
            for (const QJsonValue &name : one.value("noLongerText").toArray())
                print(stdout, "  \"" + name.toString() + "\" is a plain mesh now, no longer text");
            for (const QString &said : retimeText(one.value("retimed").toObject()))
                print(stdout, "  " + said);
            for (const QJsonValue &sentence : one.value("said").toArray())
                print(stdout, "  " + sentence.toString());
            for (const QJsonValue &trouble : one.value("trouble").toArray())
                print(stdout, "  " + trouble.toString());
        }
        if (!untold.isEmpty()) {
            QStringList counts;
            for (auto it = untold.cbegin(); it != untold.cend(); ++it)
                counts << QString("%1 %2").arg(it.value()).arg(it.key());
            print(stdout, "and " + counts.join(", ") + " (--json lists each)");
        }
        if (result.contains("keptOld"))
            print(stdout, "The scene as it was, for an older Omablend: " + result.value("keptOld").toString());
        for (const QJsonValue &warning : result.value("warnings").toArray())
            print(stdout, "warning: " + warning.toString());
        if (result.contains("changes"))
            print(stdout, diffText(result.value("changes").toObject()));
        if (result.contains("picture"))
            print(stdout, "Drew " + parser.value("picture"));
        if (result.contains("pictureError"))
            print(stderr, "The picture wasn't drawn: " + result.value("pictureError").toString());
        const int objects = result.value("objects").toInt();
        const QString what = !written ? QString("Would save (dry run) %1").arg(target)
                           : !live    ? QString("Saved %1").arg(target)
                           : saved    ? QString("Changed in the open window, and saved %1").arg(target)
                                      : QString("Changed in the open window, which has unsaved changes of the person's, so %1 "
                                                "is not saved yet")
                                            .arg(target);
        print(stdout, QString("%1: %2 object%3").arg(what).arg(objects).arg(objects == 1 ? "" : "s"));
        return 0;
    };
    if (!parser.parse(arguments.mid(1)))
        return failWith(parser.errorText() + ". See omablend edit --help.");
    if (parser.isSet("picture") && QFileInfo(parser.value("picture")).suffix().toLower() != "png")
        return failWith("--picture takes a file ending in .png.");
    for (const char *option : {"camera", "region"})
        if (parser.isSet(option) && !parser.isSet("picture"))
            return failWith(QString("--%1 is for the picture; name one with --picture out.png.").arg(option));
    if (QRectF region; parser.isSet("region") && !parseRegion(parser.value("region"), &region))
        return failWith(regionAdvice());
    const QStringList positional = parser.positionalArguments();
    if (positional.isEmpty())
        return failWith("Name the .omablend scene to edit. See omablend edit --help.");
    if (positional.size() > 1)
        return failWith(QString("Edit one scene at a time; %1 is extra. Operations go in --ops, or on stdin.").arg(positional[1]));
    const QString path = positional[0];
    const QString file = QFileInfo(path).absoluteFilePath();
    const bool fresh = parser.isSet("new");

    // The scene, before the operations, so a scene that can't be opened is
    // said before a batch that may be long.
    // While a window has it open, the scene is the window's.
    bool inWindow = false;
    Backend backend;
    backend.keepNoHistory();
    if (fresh) {
        if (QFileInfo::exists(path))
            return failWith(QString("%1 exists already; leave out --new to edit it.").arg(path), {{"file", file}});
        backend.newScene();
        // Image paths in the operations are relative to where the scene goes.
        backend.setImageFolder(QFileInfo(file).absolutePath());
    } else if (!QFileInfo::exists(path)) {
        return failWith(QString("%1 doesn't exist; add --new to start an empty scene there.").arg(path), {{"file", file}});
    } else if (!openAsShown(&backend, path, &inWindow)) {
        return failWith(backend.error(), {{"file", file}});
    }

    const QString source = parser.isSet("ops") ? parser.value("ops") : QString("-");
    QByteArray text;
    if (source == "-") {
        QFile in;
        if (!in.open(stdin, QIODevice::ReadOnly))
            return failWith("Could not read the operations from stdin.");
        text = in.readAll();
    } else {
        QFile in(source);
        if (!in.open(QIODevice::ReadOnly))
            return failWith(QString("Could not read the operations from %1: %2.").arg(source, in.errorString()));
        text = in.readAll();
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(text, &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return failWith(QString("The operations aren't JSON: %1 at %2.")
                            .arg(parseError.errorString(), place(text, parseError.offset)),
                        {{"failedAt", QJsonValue()}, {"op", QJsonValue()}});
    if (!document.isArray())
        return failWith("The operations must be a JSON array, [{\"op\": ...}, ...], even for one.",
                        {{"failedAt", QJsonValue()}, {"op", QJsonValue()}});
    const QJsonArray ops = document.array();

    // --out may name the scene itself, in whatever way: that is saving it over
    // itself, with the same care for others who are changing it.
    const bool elsewhere = parser.isSet("out") && !sameSceneFile(parser.value("out"), path);
    const QString target = elsewhere ? parser.value("out") : path;
    const bool write = !parser.isSet("dry-run");
    const bool inPlace = write && !elsewhere;
    if (inWindow && inPlace) {
        // Long enough for the person to finish a drag or answer a dialog,
        // and said on stderr, so whoever waits knows what for.
        constexpr int wait = 30000;
        const LiveAnswer answer = askWindow(path, {{"do", "edit"}, {"ops", ops}}, wait, [&] {
            print(stderr, QString("Waiting up to %1 seconds: the person's window is %2.")
                              .arg(wait / 1000)
                              .arg(busyText(windowBusyWith(path))));
        });
        if (answer.status == LiveAnswer::NoAnswer) {
            const QString with = windowBusyWith(path);
            QJsonObject extra{{"file", file}};
            if (!with.isEmpty())
                extra.insert("busyWith", with);
            return failWith(noAnswerText(with, wait), extra);
        }
        if (answer.status == LiveAnswer::Answered) {
            if (!answer.reply.value("ok").toBool()) {
                QJsonObject extra = answer.reply;
                extra.remove("ok");
                extra.remove("error");
                return failWith(answer.reply.value("error").toString(), extra);
            }
            QJsonObject reply = answer.reply;
            if (parser.isSet("picture")) {
                Backend after;
                if (openAsShown(&after, path))
                    picture(&backend, &after, &reply);
                else
                    reply.insert("pictureError", after.error());
            }
            return report(reply, target, true);
        }
        // Closed just now: the file is what there is.
    }

    // From here to the save no other Omablend may write the scene, and it is
    // read again if one did while the operations were coming in.
    const SceneLock lock(target, write ? 30000 : 0);
    if (write && !lock.held())
        return failWith(QString("Another program has been changing %1 for 30 seconds; try again.").arg(target), {{"file", file}});
    if (fresh && write && QFileInfo::exists(target))
        return failWith(QString("%1 exists already; leave out --new to edit it.").arg(target), {{"file", file}});
    if (!fresh && inPlace && (inWindow || backend.changedOnDisk()) && !backend.open(path))
        return failWith(backend.error(), {{"file", file}});

    const SceneState before = SceneState::of(backend);
    Backend old;
    if (parser.isSet("picture"))
        old.startFrom(backend);
    QJsonArray results;
    QString error;
    int failedAt = -1;
    if (!applyOps(backend, ops, &results, &error, &failedAt)) {
        const QJsonValue op = failedAt >= 0 ? ops[failedAt].toObject().value("op") : QJsonValue();
        return failWith(error, {{"failedAt", failedAt >= 0 ? QJsonValue(failedAt) : QJsonValue()},
                                {"op", op.isString() ? op : QJsonValue()}});
    }

    const QJsonObject changes = diffShort(diffScenes(before, SceneState::of(backend)));
    if (const QString refused = refusedByRules(changes); !refused.isEmpty())
        return failWith(refused, {{"file", file}, {"rules", changes.value("rules")}});

    if (write && !backend.saveLocked(target))
        return failWith(backend.error(), {{"file", QFileInfo(target).absoluteFilePath()}});

    QJsonObject result{{"ok", true},
                       {"applied", int(ops.size())},
                       {"results", results},
                       {"objects", backend.count()},
                       {"changes", changes},
                       {"warnings", QJsonArray::fromStringList(unknownFields(backend.storedObjects(), backend.extraFields())
                                                                  + cutShort(backend.storedObjects()))}};
    if (!backend.keptOld().isEmpty())
        result.insert("keptOld", backend.keptOld());
    picture(&old, &backend, &result);
    return report(result, target, write);
}
