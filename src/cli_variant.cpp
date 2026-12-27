#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonDocument>
#include <cstdio>
#include <memory>

#include "changepicture.h"
#include "livesession.h"
#include "scenelock.h"
#include "variants.h"

// omablend variant: tries of a scene beside it; see variants.h.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

// What a merge has to say beside what it changed, each on a line of its own.
QString saidOf(const QJsonObject &result) {
    QString text;
    for (const QJsonValue &one : result.value("said").toArray())
        text += '\n' + one.toString();
    return text;
}

QString help() {
    return "Usage: omablend variant <what> <scene> [...] [--json]\n\n"
           "Try something on a copy of a scene, several at once if need be, and take back what is good. The scene\n"
           "stays as it is until a variant is taken, and may be worked on meanwhile.\n\n"
           "  new <scene> <name> [--note \"...\"] [--from <variant>]\n"
           "      Make one of the scene as it is now, or of another variant. Prints its file: a scene like any\n"
           "      other, for edit, look, render and the rest.\n"
           "  list <scene>\n"
           "      The variants, each with its note and what it changed.\n"
           "  look <scene> <out.png> [<name>...] [--views persp,front] [--size 512x512] [--no-labels]\n"
           "      The scene and its variants, or those named, side by side at one scale; needs a GPU. What was\n"
           "      added, moved or reshaped is outlined, things that belong together as one; --no-labels has no outlines.\n"
           "  diff <scene> <name>\n"
           "      What taking it would change in the scene as it is now.\n"
           "  take <scene> <name> [--only <object>]... [--prefer scene|variant] [--dry-run]\n"
           "      Bring its changes into the scene, or only those of some objects. What each side alone changed\n"
           "      since the variant was made is kept, field by field. Where both changed one thing nothing is\n"
           "      done and the things are listed; --prefer then says whose to go by.\n"
           "  update <scene> <name> [--prefer scene|variant]\n"
           "      Bring what was done to the scene since into the variant.\n"
           "  drop <scene> <name>\n"
           "      Put the variant in the trash.\n\n"
           "Example:\n"
           "  omablend variant new room.omablend cosy --note \"Warmer, closer together\"\n"
           "  omablend edit room.variants/cosy.omablend --ops ops.json\n"
           "  omablend variant look room.omablend compare.png\n"
           "  omablend variant take room.omablend cosy --only Lamp --only Sofa";
}

QString changedText(const QJsonObject &changes) { return changes.value("summary").toString(); }
} // namespace

int variantCommand(const QStringList &arguments) {
    if (arguments.size() < 3 || arguments.contains("--help") || arguments.contains("-h")) {
        print(stdout, help());
        return 0;
    }
    QCommandLineParser parser;
    parser.addOption({"json", "Print the result as JSON"});
    parser.addOption({"note", "What it is for, in a few words", "text"});
    parser.addOption({"from", "Begin as another variant is", "variant"});
    parser.addOption({"views", "Which views the picture has", "list"});
    parser.addOption({"size", "Each tile's size in the picture", "WxH"});
    parser.addOption({"no-labels", "Outline nothing in the picture"});
    parser.addOption({"only", "Take only this object; may be repeated", "object"});
    parser.addOption({"prefer", "Whose to go by where both changed one thing: scene or variant", "side"});
    parser.addOption({"dry-run", "Say what would be done and do nothing"});
    const bool json = arguments.contains("--json");
    const auto failWith = [&](const QString &message, QJsonObject result = {}) {
        if (json) {
            result.insert("ok", false);
            result.insert("error", message);
            print(result);
        }
        print(stderr, message);
        return 1;
    };
    if (!parser.parse(arguments.mid(1)))
        return failWith(parser.errorText() + ". See omablend variant --help.");
    const QStringList given = parser.positionalArguments();
    const QString what = given.value(0);
    static const QHash<QString, QStringList> takes{{"new", {"note", "from"}}, {"list", {}}, {"look", {"views", "size", "no-labels"}}, {"diff", {}},
                                                   {"take", {"only", "prefer", "dry-run"}}, {"update", {"prefer"}}, {"drop", {}}};
    if (!takes.contains(what))
        return failWith(QString("\"%1\" is nothing to do with a variant: use new, list, look, diff, take, update or drop.").arg(what));
    for (const QString &option : parser.optionNames())
        if (option != "json" && !takes[what].contains(option))
            return failWith(QString("--%1 isn't for variant %2. See omablend variant --help.").arg(option, what));
    const int most = what == "list" ? 2 : what == "look" ? int(given.size()) : 3;
    if (given.size() < 2)
        return failWith("Name the .omablend scene.");
    if (given.size() < (what == "list" ? 2 : 3))
        return failWith(what == "look" ? "Name the picture to draw, ending in .png." : "Name the variant.");
    if (given.size() > most)
        return failWith(QString("%1 is extra. See omablend variant --help.").arg(given[most]));
    const QString prefer = parser.value("prefer");
    if (parser.isSet("prefer") && prefer != "scene" && prefer != "variant")
        return failWith("--prefer takes scene or variant.");

    const QString path = given[1], name = given.value(2), file = QFileInfo(path).absoluteFilePath();
    if (const QString of = sceneOfVariant(path); !of.isEmpty())
        return failWith(QString("%1 is itself a variant; name its scene, %2 (new --from makes one of a variant).").arg(path, of));
    Backend scene;
    scene.keepNoHistory();
    bool inWindow = false;
    if (!openAsShown(&scene, path, &inWindow))
        return failWith(scene.error(), {{"file", file}});
    QJsonObject result{{"ok", true}, {"file", file}};
    QString error;
    const auto done = [&](const QString &text) {
        if (json)
            print(result);
        else
            print(stdout, text);
        return 0;
    };

    if (what == "new") {
        OpenVariant from;
        if (parser.isSet("from") && !openVariant(path, parser.value("from"), &from, &error))
            return failWith(error, {{"file", file}});
        Variant made;
        // Of a variant, it begins where that one did, or its changes so far
        // would be none.
        Backend begun, now;
        const bool ofVariant = parser.isSet("from");
        for (Backend *one : {&begun, &now}) {
            one->keepNoHistory();
            one->startFrom(scene);
            if (ofVariant)
                one->takeState(one == &begun ? from.begun : from.now);
        }
        if (!makeVariant(path, begun, now, name, parser.value("note"), &made, &error))
            return failWith(error, {{"file", file}});
        result.insert("variant", QJsonObject{{"name", made.name}, {"file", made.path}, {"note", made.note}, {"made", made.made}});
        return done("Made " + made.path);
    }
    if (what == "list") {
        QJsonArray list;
        QStringList lines;
        for (const Variant &one : variantsOf(path)) {
            QJsonObject entry{{"name", one.name}, {"file", one.path}, {"note", one.note}, {"made", one.made}};
            QString line = one.name + (one.note.isEmpty() ? QString() : "  \"" + one.note + "\"");
            OpenVariant open;
            if (openVariant(path, one.name, &open, &error)) {
                const QJsonObject changes = diffScenes(open.begun, open.now);
                entry.insert("changes", diffShort(changes));
                entry.insert("taken", open.wasTaken);
                line += "\n  " + changedText(changes) + (open.wasTaken ? "; taken from before" : "") + "\n  " + one.path;
            } else {
                entry.insert("error", error);
                line += "\n  can't be opened: " + error;
            }
            list << entry;
            lines << line;
        }
        result.insert("variants", list);
        return done(lines.isEmpty() ? QString("No variants. Make one with omablend variant new %1 <name>.").arg(path) : lines.join('\n'));
    }
    if (what == "drop") {
        if (!dropVariant(path, name, &error))
            return failWith(error, {{"file", file}});
        result.insert("dropped", name);
        return done(QString("Dropped \"%1\".").arg(name));
    }
    if (what == "look") {
        QStringList names = given.mid(3);
        if (names.isEmpty())
            for (const Variant &one : variantsOf(path))
                names << one.name;
        if (names.isEmpty())
            return failWith("The scene has no variants to look at.", {{"file", file}});
        std::vector<std::unique_ptr<Backend>> scenes;
        QVector<SceneVersion> versions{{&scene, "The scene as it is", {}}};
        for (const QString &one : std::as_const(names)) {
            OpenVariant open;
            if (!openVariant(path, one, &open, &error))
                return failWith(error, {{"file", file}});
            for (const QString &input : variantHistory(path, one) + QStringList{open.variant.path})
                if (sameSceneFile(name, input))
                    return failWith(QString("The picture would be written over variant \"%1\". Name another .png.").arg(one));
            scenes.push_back(std::make_unique<Backend>());
            scenes.back()->keepNoHistory();
            scenes.back()->takeState(open.now);
            const QJsonObject diff = diffScenes(open.begun, open.now);
            versions << SceneVersion{scenes.back().get(), one + ": " + changedText(diff), diff};
        }
        VersionsLook look;
        look.outlines = !parser.isSet("no-labels");
        if (parser.isSet("size") && !parseTile(parser.value("size"), &look.tile, &error))
            return failWith(error);
        if (parser.isSet("views")) {
            bool camera = true;
            for (const SceneVersion &one : std::as_const(versions))
                camera = camera && one.scene->activeCameraId() >= 0;
            if (!parseLookViews(parser.value("views"), camera, &look.views, &error))
                return failWith(error);
        }
        if (!drawVersions(versions, name, &error, look))
            return failWith(error, {{"file", file}});
        result.insert("picture", QFileInfo(name).absoluteFilePath());
        result.insert("shows", QJsonArray::fromStringList(QStringList{QString()} + names));
        return done("Drew " + name);
    }

    OpenVariant variant;
    if (!openVariant(path, name, &variant, &error))
        return failWith(error, {{"file", file}});
    if (what == "update") {
        const SceneLock lock(variant.variant.path, 30000);
        if (!lock.held())
            return failWith(QString("Another program has been changing %1 for 30 seconds; try again.").arg(variant.variant.path));
        if (LiveAnswer open = askWindow(variant.variant.path, {{"do", "state"}}); open.status != LiveAnswer::NoWindow)
            return failWith("The variant is open in a window; close it there first.", {{"file", file}});
        // As it is now that nobody else writes it.
        OpenVariant now;
        if (!openVariant(path, name, &now, &error) || !updateVariant(now, scene, prefer, &result))
            return failWith(error.isEmpty() ? result.value("error").toString() : error, result);
        return done(QString("Brought into \"%1\": %2.").arg(name, changedText(result.value("changes").toObject())) + saidOf(result));
    }

    TakeOptions options;
    options.prefer = what == "diff" ? QString("variant") : prefer;
    for (const QString &one : parser.values("only")) {
        bool number = false;
        const int row = one.toInt(&number);
        options.only << (number ? QJsonValue(row) : QJsonValue(one));
    }
    const bool dry = what == "diff" || parser.isSet("dry-run");
    if (what == "diff") {
        // Rules are said, not kept: nothing is made of this.
        const SceneState before = SceneState::of(scene);
        MergeOptions merge;
        merge.preferTheirs = true;
        merge.taken = variant.wasTaken ? &variant.taken : nullptr;
        const MergeResult merged = mergeScenes(variant.begun, before, variant.now, merge);
        QJsonObject diff = diffScenes(before, merged.scene);
        diff.insert("ok", true);
        diff.insert("file", file);
        QJsonArray conflicts;
        for (const MergeConflict &one : merged.conflicts)
            conflicts << QJsonObject{{"id", one.id.isEmpty() ? QJsonValue() : QJsonValue(one.id)}, {"name", one.name}, {"field", one.field}};
        diff.insert("conflicts", conflicts);
        tellUngrounded(merged, &diff);
        result = diff;
        return done(diffText(diff, 200) + (merged.conflicts.isEmpty() ? QString() : "\nBoth changed: " + conflictsText(merged.conflicts)) + saidOf(diff));
    }
    bool saved = true;
    if (inWindow && !dry) {
        constexpr int wait = 30000;
        const LiveAnswer answer = askWindow(path, {{"do", "take"}, {"variant", name}, {"only", options.only}, {"prefer", prefer}}, wait, [&] {
            print(stderr, QString("Waiting up to %1 seconds: the person's window is %2.").arg(wait / 1000).arg(busyText(windowBusyWith(path))));
        });
        if (answer.status == LiveAnswer::NoAnswer)
            return failWith(noAnswerText(windowBusyWith(path), wait), {{"file", file}});
        if (answer.status == LiveAnswer::Answered) {
            if (!answer.reply.value("ok").toBool())
                return failWith(answer.reply.value("error").toString(), answer.reply);
            result = answer.reply;
            result.insert("file", file);
            saved = result.take("saved").toBool();
        } else {
            inWindow = false; // Closed just now.
        }
    }
    if (!inWindow || dry) {
        const SceneLock lock(path, dry ? 0 : 30000);
        if (!dry && !lock.held())
            return failWith(QString("Another program has been changing %1 for 30 seconds; try again.").arg(path), {{"file", file}});
        if (!dry && !scene.open(path))
            return failWith(scene.error(), {{"file", file}});
        if (!takeVariant(variant, &scene, options, &result))
            return failWith(result.value("error").toString(), result);
        if (!dry && !scene.saveLocked(path))
            return failWith(scene.error(), {{"file", file}});
        if (!dry)
            rememberTaken(variant);
        saved = !dry;
    }
    result.insert("inWindow", inWindow);
    if (!saved)
        result.insert("written", false);
    const int conflicts = int(result.value("conflicts").toArray().size());
    QString kept;
    for (const QJsonValue &one : result.value("keptNumbers").toArray())
        kept += one.toString() + ".\n";
    return done(diffText(result.value("changes").toObject()) + '\n' + kept
                + (dry                 ? QString("Would take \"%1\" (dry run)").arg(name)
                   : inWindow && !saved ? QString("Took \"%1\" in the open window, which has unsaved changes of the person's, so %2 is not saved yet").arg(name, path)
                   : inWindow          ? QString("Took \"%1\" in the open window, and saved %2").arg(name, path)
                                       : QString("Took \"%1\" into %2").arg(name, path))
                + (conflicts ? QString("; where both had changed one thing, %1 time%2, by the %3's").arg(conflicts).arg(conflicts == 1 ? "" : "s", prefer) : QString())
                + saidOf(result));
}
