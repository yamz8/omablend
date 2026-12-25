#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QRegularExpression>
#include <cstdio>

#include "backend.h"
#include "livesession.h"
#include "match.h"
#include "matchview.h"
#include "shownscene.h"

// omablend match: see agentcommands.h for the contract, and match.h for how a
// scene is laid on a picture.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

// Several sheets, one below the other.
QImage stacked(const QVector<QImage> &sheets) {
    if (sheets.size() == 1)
        return sheets.first();
    int wide = 0, high = 0;
    for (const QImage &sheet : sheets)
        wide = std::max(wide, sheet.width()), high += sheet.height();
    QImage all(wide, high, QImage::Format_RGB32);
    all.fill(QColor("#16181d"));
    QPainter painter(&all);
    int y = 0;
    for (const QImage &sheet : sheets) {
        painter.drawImage(0, y, sheet);
        y += sheet.height();
    }
    return all;
}

} // namespace

int matchCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Say how a scene lies against a picture of what it should be: for each object how far its edges are from the picture's, which way, and what that is in "
        "scene units. The picture's colours and light needn't be the scene's. Needs no GPU. Exits 0 also when they differ.");
    parser.addHelpOption();
    parser.addPositionalArgument("match", "Compare a scene with a picture", "match");
    parser.addPositionalArgument("scene", "An .omablend scene", "<scene>");
    parser.addPositionalArgument("picture", "A photograph, a drawing or a render", "[<picture>]");
    parser.addOption({"camera", "The camera the picture was taken from, by index or name (default: the active one)", "ref"});
    parser.addOption({"view", Match::viewHelp(), "picture=camera"});
    parser.addOption({"out", "Draw the scene's edges over the picture, and the worst places larger", "sheet.png"});
    parser.addOption({"frame", "The frame of the animation the picture shows (default: the first)", "N"});
    parser.addOption({"all", "List every object, however many"});
    parser.addOption({"json", "Print the result as JSON"});
    parser.process(arguments);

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
    if (positional.size() < 2 && !parser.isSet("view"))
        return failWith("Name the picture to match the scene with.");
    if (positional.size() < 2 && parser.isSet("camera"))
        return failWith("--camera goes with the picture named after the scene; with --view, name it there: --view photo.png=Camera.");

    Backend backend;
    backend.keepNoHistory();
    if (!openAsShown(&backend, positional[0]))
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

    const QVector<SceneObject> objects = backend.objects();
    Match::Shapes shapes;
    const Match::Scene scene(PathTrace::SceneCopy::of(objects, backend.environment()), shapes);
    if (!scene.problem().isEmpty())
        return failWith(scene.problem());
    QVector<Match::ViewMatch> matches;
    QVector<QImage> sheets;
    for (Match::Sight &sight : sights) {
        Match::View view;
        if (!sight.resolve(objects, scene, &view, &error))
            return failWith(error);
        sight.fillWhenCovered(scene, view);
        Match::ViewMatch match = Match::compare(scene, view, sight.picture, Match::named(objects));
        match.picture = sight.file;
        if (parser.isSet("out"))
            sheets << Match::sheet(match, sight.picture);
        matches << match;
    }
    if (parser.isSet("out") && !stacked(sheets).save(parser.value("out")))
        return failWith(QString("%1 could not be written.").arg(parser.value("out")));

    if (json) {
        QJsonArray views;
        for (const Match::ViewMatch &match : std::as_const(matches))
            views << Match::toJson(match);
        QJsonObject result{{"ok", true}, {"file", backend.filePath()}, {"views", views}};
        if (parser.isSet("out"))
            result.insert("sheet", QFileInfo(parser.value("out")).absoluteFilePath());
        print(result);
        return 0;
    }
    for (const Match::ViewMatch &match : std::as_const(matches)) {
        print(stdout, QString("%1 from %2, %3 × %4").arg(match.picture, match.camera).arg(sights[size_t(&match - matches.constData())].picture.size().width())
                          .arg(sights[size_t(&match - matches.constData())].picture.size().height()));
        for (const QString &line : Match::toText(match, parser.isSet("all")))
            print(stdout, line);
    }
    if (parser.isSet("out"))
        print(stdout, "Drew " + parser.value("out"));
    return 0;
}
