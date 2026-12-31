#include "agentcommands.h"
#include "cli.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonDocument>
#include <cstdio>

#include "changepicture.h"
#include "livesession.h"
#include "scenediff.h"
#include "scenelock.h"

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
    parser.addOption({"picture", "Draw both, side by side, framed on what changed; needs a GPU", "out.png"});
    parser.addOption({"views", "Which views the picture has: front, back, right, left, top, bottom, persp, camera", "list"});
    parser.addPositionalArgument("diff", QString());
    parser.addPositionalArgument("before", ".omablend scene", "<before>");
    parser.addPositionalArgument("after", ".omablend scene", "[<after>]");
    int failed = 0;
    if (!takeCommandArguments(parser, arguments, &failed))
        return failed;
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
    if (parser.isSet("views") && !parser.isSet("picture"))
        return refuse("--views is about the --picture.");
    if (parser.isSet("picture")) {
        for (const QString &file : files)
            if (sameSceneFile(parser.value("picture"), file))
                return refuse("The picture would be written over the scene. Name another .png.");
        QString error;
        QStringList views;
        const auto hasCamera = [](const Backend &scene) { return scene.activeCameraId() >= 0; };
        if (parser.isSet("views") && !parseLookViews(parser.value("views"), hasCamera(before) && hasCamera(after), &views, &error))
            return refuse(error);
        if (!drawChange(&before, &after, diff, parser.value("picture"), &error, {views, {}, {0, 0, 1, 1}}))
            return refuse(error);
        diff.insert("picture", QFileInfo(parser.value("picture")).absoluteFilePath());
    }
    if (json) {
        diff.insert("ok", true);
        diff.insert("before", QFileInfo(files[0]).absoluteFilePath());
        diff.insert("after", QFileInfo(files.last()).absoluteFilePath());
        print(diff);
    } else {
        print(stdout, diffText(diff, 200));
        if (parser.isSet("picture"))
            print(stdout, "Drew " + parser.value("picture"));
    }
    return 0;
}
