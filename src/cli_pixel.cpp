#include "agentcommands.h"
#include "cli.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "renderpasses.h"

// `omablend pixel`: what a traced render's passes say is at a pixel of the
// picture, for an agent that sees something in it and wants its name. It
// reads the file the passes are in and nothing else, so it answers for the
// scene as it was when it was drawn.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }

// Numbers as short as they are worth: a 16-bit colour has three figures.
double tidy(double value) { return QString::number(value, 'g', 5).toDouble(); }
QJsonArray three(const QVector<float> &values, qsizetype at) {
    return {tidy(values[at * 3]), tidy(values[at * 3 + 1]), tidy(values[at * 3 + 2])};
}
QString text(const QJsonArray &values) {
    QStringList parts;
    for (const QJsonValue &value : values)
        parts << QString::number(value.toDouble());
    return parts.join(' ');
}
} // namespace

int pixelCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Say what is at a pixel of a traced render: the object and its material, the point of the scene seen, the way "
        "the surface faces there, how far ahead of the camera it is, its own colour and the light it sends. Reads the "
        ".exr that render --traced --passes writes beside the picture. A pixel is X,Y from the picture's top left, "
        "from 0; name as many as you like.");
    parser.addHelpOption();
    parser.addPositionalArgument("pixel", "Say what is at a pixel of a traced render", "pixel");
    parser.addPositionalArgument("passes", "The .exr beside the picture", "<shot.exr>");
    parser.addPositionalArgument("at", "The pixels, like 320,180", "<X,Y>...");
    parser.addOption({"json", "Print the result as JSON"});
    int failed = 0;
    if (!takeCommandArguments(parser, arguments, &failed))
        return failed;
    const QStringList given = parser.positionalArguments().mid(1);
    const bool json = parser.isSet("json");
    const QString path = QFileInfo(given.value(0)).absoluteFilePath();
    const auto fail = [&](const QString &message) {
        if (json)
            fprintf(stdout, "%s", QJsonDocument(QJsonObject{{"ok", false}, {"file", path}, {"error", message}}).toJson().constData());
        print(stderr, message);
        return 1;
    };
    if (given.size() < 2)
        return fail("Name the .exr of a traced render, and a pixel like 320,180.");
    ExrFile::Image image;
    RenderPasses passes;
    QString error;
    if (!ExrFile::read(path, &image, &error) || !RenderPasses::fromImage(image, &passes, &error))
        return fail("Can't read " + given[0] + ": " + error);

    QJsonArray pixels;
    QStringList lines;
    for (const QString &where : given.mid(1)) {
        const QStringList parts = where.split(',');
        bool xOk = false, yOk = false;
        const int x = parts.value(0).toInt(&xOk), y = parts.value(1).toInt(&yOk);
        if (parts.size() != 2 || !xOk || !yOk || !QRect(QPoint(), passes.size).contains(x, y))
            return fail(QString("%1 is no pixel of the picture: give X,Y from 0,0 to %2,%3.")
                            .arg(where)
                            .arg(passes.size.width() - 1)
                            .arg(passes.size.height() - 1));
        const qsizetype at = qsizetype(y) * passes.size.width() + x;
        const QJsonArray light{tidy(passes.light[at * 4]), tidy(passes.light[at * 4 + 1]), tidy(passes.light[at * 4 + 2])};
        QJsonObject entry{{"pixel", QJsonArray{x, y}}, {"object", QJsonValue::Null}, {"light", light}};
        QString line = QString("%1,%2: nothing").arg(x).arg(y);
        for (const RenderPasses::SeenObject &seen : passes.objects) {
            if (seen.number != passes.object[at])
                continue;
            entry.insert("object", QJsonObject{{"index", seen.number - 1}, {"name", seen.name}, {"id", seen.key}});
            const QJsonArray position = three(passes.position, at), normal = three(passes.normal, at);
            entry.insert("position", position);
            entry.insert("normal", normal);
            entry.insert("depth", tidy(passes.depth[at]));
            entry.insert("albedo", three(passes.albedo, at));
            line = QString("%1,%2: \"%3\" (%4, #%5) at %6, facing %7, %8 ahead")
                       .arg(x)
                       .arg(y)
                       .arg(seen.name)
                       .arg(seen.number - 1)
                       .arg(seen.key, text(position), text(normal))
                       .arg(tidy(passes.depth[at]));
            for (const RenderPasses::SeenMaterial &material : passes.materials)
                if (material.number == passes.material[at]) {
                    QJsonObject worn{{"number", material.number}, {"id", material.key}, {"color", material.color.name()}};
                    if (!material.name.isEmpty())
                        worn.insert("name", material.name);
                    entry.insert("material", worn);
                }
        }
        pixels << entry;
        lines << line;
    }
    if (json)
        fprintf(stdout, "%s", QJsonDocument(QJsonObject{{"ok", true}, {"file", path}, {"width", passes.size.width()},
                                                        {"height", passes.size.height()}, {"pixels", pixels}})
                                  .toJson()
                                  .constData());
    else
        print(stdout, lines.join('\n'));
    return 0;
}
