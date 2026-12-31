#include "agentcommands.h"
#include "cli.h"

#include <QCommandLineParser>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <cstdio>
#include <utility>

#include "backend.h"
#include "editsave.h"
#include "livesession.h"
#include "match.h"
#include "matchfit.h"
#include "matchview.h"
#include "scenelock.h"
#include "sceneops.h"
#include "shownscene.h"

// omablend match: see agentcommands.h for the contract, and match.h for how a
// scene is laid on a picture.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

// The sheet of all the pictures, of the scene they were compared with.
bool drawSheet(const Match::Scene &scene, const QVector<Match::ViewMatch> &matches, const std::vector<Match::Sight> &sights, const QString &file) {
    QVector<Match::Compared> views;
    for (qsizetype v = 0; v < matches.size(); ++v)
        views << Match::Compared{&matches[v], &sights[size_t(v)].picture};
    QSaveFile sheet(file);
    return sheet.open(QIODevice::WriteOnly) && Match::sheet(scene, views).save(&sheet, "PNG") && sheet.commit();
}

void printLeftOut(const QVector<SceneObject> &objects) {
    if (const QStringList left = Match::leftOut(objects); !left.isEmpty())
        print(stdout, "Not compared, as match goes by the edges of solid things: " + left.join(", ") + ". What the picture shows of that may be taken for something else.");
}

template <typename Fail>
int fit(const QCommandLineParser &parser, Backend &backend, bool inWindow, const QString &path, std::vector<Match::Sight> &sights, const Fail &failWith) {
    const QString source = parser.value("fit");
    QFile in(source);
    if (!(source == "-" ? in.open(stdin, QIODevice::ReadOnly) : in.open(QIODevice::ReadOnly)))
        return failWith(QString("Could not read what to fit from %1: %2.").arg(source == "-" ? "stdin" : source, in.errorString()));
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(in.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError)
        return failWith(QString("What to fit isn't JSON: %1 at character %2.").arg(parseError.errorString()).arg(parseError.offset));
    if (!document.isArray())
        return failWith("What to fit is a JSON array of edit's operations with open numbers in them, like "
                        "[{\"op\": \"set\", \"object\": \"Mug\", \"position\": {\"fit\": 0.2}}].");
    Match::Fitted fitted;
    QString error;
    int failedAt = -1;
    if (!Match::fit(backend, backend.currentFrame(), document.array(), sights, &fitted, &error, &failedAt, [](const QString &how) { fprintf(stderr, "%s\n", qPrintable(how)); }, parser.isSet("effort") ? parser.value("effort").toDouble() : 1))
        return failWith(error, {{"failedAt", failedAt >= 0 ? QJsonValue(failedAt) : QJsonValue()}});

    if (parser.isSet("out")) {
        // The scene as it was found, whether or not it is kept.
        Backend found;
        found.keepNoHistory();
        found.startFrom(backend);
        QJsonArray results;
        if (!applyOps(found, fitted.ops, &results, &error, &failedAt))
            return failWith(error);
        Match::Shapes shapes;
        const Match::Scene scene(PathTrace::SceneCopy::of(found.shownAt(backend.currentFrame()), found.environment()), shapes);
        if (!drawSheet(scene, fitted.after, sights, parser.value("out")))
            return failWith(QString("%1 could not be written.").arg(parser.value("out")));
    }
    if (parser.isSet("ops-out")) {
        QSaveFile file(parser.value("ops-out"));
        if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(fitted.ops).toJson()) < 0 || !file.commit())
            return failWith(QString("%1 could not be written: %2.").arg(parser.value("ops-out"), file.errorString()));
    }

    // Before it is saved, as `backend` is then the scene that comes of it.
    const QVector<SceneObject> objects = backend.objects();
    const QStringList left = Match::leftOut(objects);
    // A fit that lays nothing on the picture is no change to make to anyone's scene.
    const bool json = parser.isSet("json"), keeps = fitted.matches && fitted.better;
    EditJob job;
    job.path = path, job.out = parser.value("save-as"), job.inWindow = inWindow;
    job.write = keeps && !parser.isSet("dry-run");
    QJsonObject saved, extra;
    if (keeps && !editAndSave(backend, job, fitted.ops, &saved, &error, &extra))
        return failWith(error, extra);
    const bool written = job.write && saved.value("saved").toBool(true);
    if (json) {
        QJsonObject result = Match::toJson(fitted);
        result.insert("ok", keeps || fitted.matches);
        result.insert("file", QFileInfo(keeps ? job.target : path).absoluteFilePath());
        result.insert("written", written);
        result.insert("inWindow", saved.contains("saved"));
        if (keeps)
            result.insert("changes", saved.value("changes"));
        if (parser.isSet("out"))
            result.insert("sheet", QFileInfo(parser.value("out")).absoluteFilePath());
        result.insert("leftOut", QJsonArray::fromStringList(left));
        print(result);
    } else {
        for (const QString &line : Match::toText(fitted))
            print(stdout, line);
        for (const Match::ViewMatch &match : std::as_const(fitted.after)) {
            print(stdout, QString("%1 from %2 now:").arg(match.picture, match.camera));
            for (const QString &line : Match::toText(match, parser.isSet("all")))
                print(stdout, line);
        }
        printLeftOut(objects);
        if (parser.isSet("out"))
            print(stdout, "Drew " + parser.value("out"));
        if (parser.isSet("ops-out"))
            print(stdout, "Wrote the operations to " + parser.value("ops-out"));
        if (keeps)
            print(stdout, !job.write                ? QString("Would save (dry run) %1").arg(job.target)
                          : !saved.contains("saved") ? QString("Saved %1").arg(job.target)
                          : written                  ? QString("Changed in the open window, and saved %1").arg(job.target)
                                                     : QString("Changed in the open window, which has unsaved changes of the person's, so %1 is not saved yet").arg(job.target));
    }
    if (keeps)
        return 0;
    print(stderr, fitted.matches ? "Nothing was found that lies better on the picture than the scene does, so it is left as it was."
                                 : "Nothing was written: the scene doesn't lie on the picture, wherever it was tried from. Begin nearer (omablend match without --fit says how far off "
                                   "each thing is), or give fewer numbers or narrower bounds.");
    return fitted.matches ? 0 : 1;
}
} // namespace

int matchCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Say how a scene lies against a picture of what it should be: for each object how far its edges are from the picture's, which way, and what that is in "
        "scene units. The picture's colours and light needn't be the scene's. Needs no GPU. Exits 0 also when they differ. With --fit it finds the numbers that "
        "lay the scene on the picture and changes the scene, as edit does.");
    parser.addHelpOption();
    parser.addPositionalArgument("match", "Compare a scene with a picture", "match");
    parser.addPositionalArgument("scene", "An .omablend scene", "<scene>");
    parser.addPositionalArgument("picture", "A photograph, a drawing or a render", "[<picture>]");
    parser.addOption({"camera", "The camera the picture was taken from, by index or name (default: the active one)", "ref"});
    parser.addOption({"view", Match::viewHelp(), "picture=camera"});
    parser.addOption({"fit", "Find the open numbers in these operations, a file or - for stdin: edit's own, a number written {\"fit\": [least, most]} or, for so much to either "
                             "side of what it is, {\"fit\": 0.5} (omablend guide match)", "ops.json"});
    parser.addOption({"save-as", "With --fit: save to this file and leave the scene as it was", "file"});
    parser.addOption({"effort", "With --fit: how much work it may do before it ends with the best so far, 1 being the usual, some half a minute for fifty numbers", "times"});
    parser.addOption({"dry-run", "With --fit: leave the scene as it was, still writing --out and --ops-out if asked"});
    parser.addOption({"ops-out", "With --fit: write the operations with the numbers found in them", "ops.json"});
    parser.addOption({"out", "Draw the scene's edges over the picture, the picture and the scene's forms side by side, and the worst places larger", "sheet.png"});
    parser.addOption({"frame", "The frame of the animation the picture shows (default: the first)", "N"});
    parser.addOption({"all", "List every object, however many"});
    parser.addOption({"json", "Print the result as JSON"});
    int failed = 0;
    if (!takeCommandArguments(parser, arguments, &failed))
        return failed;

    const bool json = parser.isSet("json");
    const QStringList positional = parser.positionalArguments().mid(1);
    const auto failWith = [&](const QString &message, const QJsonObject &extra = {}) {
        if (json) {
            QJsonObject result{{"ok", false}, {"error", message}};
            for (auto it = extra.begin(); it != extra.end(); ++it)
                result.insert(it.key(), it.value());
            print(result);
        }
        print(stderr, message);
        return 1;
    };
    if (positional.isEmpty())
        return failWith("Name an .omablend scene and the picture to match it with. See omablend match --help.");
    if (positional.size() > 2)
        return failWith(QString("%1 is extra: name one scene and one picture, and more pictures with --view picture=camera.").arg(positional[2]));
    if (!Match::Scene::available())
        return failWith("This Omablend was built without Embree, which match needs.");
    if (parser.isSet("out") && QFileInfo(parser.value("out")).suffix().toLower() != "png")
        return failWith("--out takes a file ending in .png.");
    for (const char *option : {"save-as", "dry-run", "ops-out", "effort"})
        if (parser.isSet(option) && !parser.isSet("fit"))
            return failWith(QString("--%1 goes with --fit; without it match changes nothing.").arg(option));
    if (bool number = true; parser.isSet("effort") && (!(parser.value("effort").toDouble(&number) >= 0.01 && parser.value("effort").toDouble() <= 1000) || !number))
        return failWith("--effort is how many times the usual work it may do, from 0.01 to 1000.");
    if (positional.size() < 2 && !parser.isSet("view"))
        return failWith("Name the picture to match the scene with.");
    if (positional.size() < 2 && parser.isSet("camera"))
        return failWith("--camera goes with the picture named after the scene; with --view, name it there: --view photo.png=Camera.");

    bool inWindow = false;
    Backend backend;
    backend.keepNoHistory();
    if (!openAsShown(&backend, positional[0], &inWindow))
        return failWith(backend.error());
    if (parser.isSet("frame")) {
        bool number = false;
        const int frame = parser.value("frame").toInt(&number);
        if (!number || frame < Timing::minFrame || frame > Timing::maxFrame)
            return failWith(QString("--frame takes a frame from %1 to %2.").arg(Timing::minFrame).arg(Timing::maxFrame));
        backend.setCurrentFrame(frame);
    }

    QString error;
    std::vector<Match::Sight> sights;
    if (positional.size() == 2) {
        Match::Sight sight;
        if (!sight.take(positional[1], parser.value("camera"), &error))
            return failWith(error);
        sights.push_back(std::move(sight));
    }
    for (const QString &view : parser.values("view")) {
        Match::Sight sight;
        // The first = after the file's ending, as what follows can have more.
        static const QRegularExpression parts("^(.*?\\.[A-Za-z0-9]{2,5})=(.*)$");
        const QRegularExpressionMatch match = parts.match(view);
        if (!match.hasMatch())
            return failWith(QString("--view takes a picture and where it is seen from, like side.png=Camera; \"%1\" isn't that.").arg(view));
        if (!sight.take(match.captured(1), match.captured(2), &error))
            return failWith("--view " + view + ": " + error);
        sights.push_back(std::move(sight));
    }

    // Check every destination before fitting or drawing. Only the scene itself
    // may be edited in place, even when another name points to the same file.
    QStringList outputs;
    for (const QString &option : QStringList{"save-as", "out", "ops-out"}) {
        if (!parser.isSet(option))
            continue;
        const QString file = parser.value(option);
        if (file.isEmpty())
            return failWith(QString("Name a file with --%1.").arg(option));
        if (option != "save-as" && sameSceneFile(file, positional[0]))
            return failWith(QString("--%1 would write over the scene %2.").arg(option, positional[0]));
        for (const Match::Sight &sight : sights)
            if (sameSceneFile(file, sight.file))
                return failWith(QString("--%1 would write over the picture %2.").arg(option, sight.file));
        if (const QString source = parser.value("fit"); !source.isEmpty() && source != "-" && sameSceneFile(file, source))
            return failWith(QString("--%1 would write over the operations in %2.").arg(option, source));
        for (const QString &other : std::as_const(outputs))
            if (sameSceneFile(file, parser.value(other)))
                return failWith(QString("Name different files for --%1 and --%2.").arg(option, other));
        outputs << option;
    }

    if (parser.isSet("fit"))
        return fit(parser, backend, inWindow, positional[0], sights, failWith);
    const QVector<SceneObject> objects = backend.objects();
    Match::Shapes shapes;
    const Match::Scene scene(PathTrace::SceneCopy::of(objects, backend.environment()), shapes);
    if (!scene.problem().isEmpty())
        return failWith(scene.problem());
    QVector<Match::ViewMatch> matches;
    for (Match::Sight &sight : sights) {
        Match::View view;
        if (!sight.resolve(objects, scene, &view, &error))
            return failWith(error);
        sight.fillWhenCovered(scene, view);
        Match::ViewMatch match = Match::compare(scene, view, sight.picture, Match::named(objects));
        match.picture = sight.file;
        matches << match;
    }
    if (parser.isSet("out") && !drawSheet(scene, matches, sights, parser.value("out")))
        return failWith(QString("%1 could not be written.").arg(parser.value("out")));

    if (json) {
        QJsonArray views;
        for (const Match::ViewMatch &match : std::as_const(matches))
            views << Match::toJson(match);
        QJsonObject result{{"ok", true}, {"file", backend.filePath()}, {"views", views}, {"leftOut", QJsonArray::fromStringList(Match::leftOut(objects))}};
        if (parser.isSet("out"))
            result.insert("sheet", QFileInfo(parser.value("out")).absoluteFilePath());
        print(result);
        return 0;
    }
    for (const Match::ViewMatch &match : std::as_const(matches)) {
        print(stdout, QString("%1 from %2, %3 × %4").arg(match.picture, match.camera).arg(match.whole.width()).arg(match.whole.height()));
        for (const QString &line : Match::toText(match, parser.isSet("all")))
            print(stdout, line);
    }
    printLeftOut(objects);
    if (parser.isSet("out"))
        print(stdout, "Drew " + parser.value("out"));
    return 0;
}
