#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonDocument>
#include <cstdio>

#include "livesession.h"
#include "scenediff.h"

// omablend diff: what is different between two scenes; see scenediff.h.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }
} // namespace

int diffCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Say what is different between two versions of a scene: what was added, removed, moved, recoloured and so on, "
        "and which contacts were broken or made. Objects are matched by their lasting ids, so a renamed or reordered one "
        "is still the same. Named alone, a scene that is open in the window is compared, unsaved work included, with its "
        "file as last saved.");
    parser.addHelpOption();
    parser.addOption({"json", "Print the result as JSON"});
    parser.addPositionalArgument("diff", QString());
    parser.addPositionalArgument("before", ".omablend scene", "<before>");
    parser.addPositionalArgument("after", ".omablend scene", "[<after>]");
    parser.process(arguments);
    const bool json = parser.isSet("json");
    const auto refuse = [&](const QString &message) {
        if (json)
            print({{"ok", false}, {"error", message}});
        print(stderr, message);
        return 1;
    };
    const QStringList files = parser.positionalArguments().mid(1);
    if (files.isEmpty() || files.size() > 2)
        return refuse("Name two .omablend scenes, or one that is open in the window.");
    Backend before, after;
    if (!before.open(files[0]))
        return refuse(before.error());
    bool inWindow = false;
    if (!openAsShown(&after, files.last(), &inWindow))
        return refuse(after.error());
    if (files.size() == 1 && !inWindow)
        return refuse(QString("%1 isn't open in a window, so there is nothing to compare its file with; name a second scene.").arg(files[0]));
    QJsonObject diff = diffScenes(SceneState::of(before), SceneState::of(after));
    if (json) {
        diff.insert("ok", true);
        diff.insert("before", QFileInfo(files[0]).absoluteFilePath());
        diff.insert("after", QFileInfo(files.last()).absoluteFilePath());
        print(diff);
    } else {
        print(stdout, diffText(diff, 200));
    }
    return 0;
}
