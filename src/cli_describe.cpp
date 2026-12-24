#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "backend.h"
#include "describe.h"
#include "livesession.h"
#include "scenediff.h"
#include "scenefile.h"

// omablend describe: the scene in numbers, worked out by describeScene()
// with no window and no GPU. See agentcommands.h for the shape it prints.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }
} // namespace

int describeCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Say what is in a scene in numbers, at a frame (the scene's first by default), with no window and no GPU: "
        "each object's world-space bounds (of its mesh with modifiers applied), its parts, whether it is on the floor "
        "or rests on another object and what it floats above, what overlaps or touches what, what the camera sees "
        "and where on the render, the lights, and warnings worth acting on. --object limits the objects listed, and "
        "the relations, to those named, by place (from 0) or by name; repeat it for more.");
    parser.addHelpOption();
    parser.addPositionalArgument("describe", "Say what is in a scene in numbers", "describe");
    parser.addPositionalArgument("scene", "An .omablend scene", "<scene>");
    parser.addOption({"frame", "Describe the scene as shown at this frame", "N"});
    parser.addOption({"object", "List only this object, by place or name (repeatable)", "ref"});
    parser.addOption({"collection", "List only what is in this collection, by name (repeatable)", "name"});
    parser.addOption({"json", "Print the result as JSON"});
    parser.process(arguments);
    const bool json = parser.isSet("json");
    const QString path = parser.positionalArguments().value(1);
    auto refuse = [&](const QString &message, const QString &file) {
        if (json)
            print({{"ok", false}, {"file", file}, {"error", message}});
        print(stderr, message);
        return 1;
    };
    if (path.isEmpty())
        return refuse("Name an .omablend scene.", QString());
    if (parser.positionalArguments().size() > 2)
        return refuse("Describe one scene at a time.", QFileInfo(path).absoluteFilePath());
    Backend backend;
    if (!openAsShown(&backend, path))
        return refuse(backend.error(), QFileInfo(path).absoluteFilePath());
    const QString file = backend.filePath();
    const Timing timing = backend.timing();
    int frame = timing.first;
    if (parser.isSet("frame")) {
        bool number = false;
        frame = parser.value("frame").toInt(&number);
        if (!number || frame < Timing::minFrame || frame > Timing::maxFrame)
            return refuse(QString("--frame takes a frame from %1 to %2.").arg(Timing::minFrame).arg(Timing::maxFrame), file);
    }
    DescribeOptions options;
    options.renderWidth = backend.renderWidth();
    options.renderHeight = backend.renderHeight();
    options.environment = backend.environment();
    options.view = backend.renderSettings().view;
    options.collections = backend.collections();
    options.unknownFields = unknownFields(backend.storedObjects(), backend.extraFields());
    for (const QString &reference : parser.values("object")) {
        QString error;
        const int row = resolveObject(backend.storedObjects(), reference, &error);
        if (row < 0)
            return refuse(error, file);
        if (!options.only.contains(row))
            options.only << row;
    }
    for (const QString &reference : parser.values("collection")) {
        QString error;
        const QString key = resolveCollection(backend.collections(), reference, &error);
        if (key.isEmpty())
            return refuse("--collection: " + error + ".", file);
        const QList<int> inside = backend.collectionObjects(key);
        // To list none is to list all, which was not asked.
        if (inside.isEmpty())
            return refuse(QString("The collection \"%1\" is empty.").arg(reference), file);
        for (int id : inside)
            if (const int row = backend.rowOf(id); !options.only.contains(row))
                options.only << row;
    }
    QJsonObject description = describeScene(backend.storedObjects(), timing, frame, file, options);
    const QJsonArray rules = rulesReport(SceneState::of(backend));
    description.insert("rules", rules);
    if (json) {
        print(description);
    } else {
        QStringList text{describeText(description)};
        text << rulesText(rules, true);
        print(stdout, text.join('\n'));
    }
    return 0;
}
