#include "agentcommands.h"
#include "cli.h"

#include <QCommandLineParser>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "livesession.h"

// omablend session: see agentcommands.h for the contract.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

QString named(const QJsonValue &reference) {
    return QString("%1 \"%2\"").arg(reference.toObject().value("index").toInt()).arg(reference.toObject().value("name").toString());
}

QString triple(const QJsonValue &value) {
    const QJsonArray v = value.toArray();
    return QString("%1 %2 %3").arg(v[0].toDouble()).arg(v[1].toDouble()).arg(v[2].toDouble());
}

QString stateText(const QJsonObject &state) {
    QStringList lines;
    const QString file = state.value("file").toString();
    const int objects = state.value("objects").toInt();
    lines << QString("%1: open in a window, %2 object%3%4")
                 .arg(file.isEmpty() ? QString("A scene not saved yet") : file)
                 .arg(objects)
                 .arg(objects == 1 ? "" : "s", state.value("unsaved").toBool() ? ", with unsaved changes" : "");
    QStringList selected;
    for (const QJsonValue &object : state.value("selected").toArray())
        selected << named(object) + (object == state.value("active") ? " (active)" : "");
    lines << "  selected: " + (selected.isEmpty() ? QString("nothing") : selected.join(", "));
    if (const QJsonObject editing = state.value("editing").toObject(); !editing.isEmpty()) {
        const auto count = [&](const char *what) { return editing.value(what).toArray().size(); };
        lines << QString("  editing its mesh by %1: %2 vertices, %3 edges, %4 faces selected (--json numbers them)")
                     .arg(editing.value("elements").toString())
                     .arg(count("vertices"))
                     .arg(count("edges"))
                     .arg(count("faces"));
    }
    if (state.value("sculpting").toBool())
        lines << "  sculpting it with brushes";
    lines << QString("  frame %1").arg(state.value("frame").toInt());
    if (const QJsonObject view = state.value("view").toObject(); !view.isEmpty())
        lines << QString("  view: from %1, turned %2, fov %3, %4%5")
                     .arg(triple(view.value("position")), triple(view.value("rotation")))
                     .arg(view.value("fov").toDouble())
                     .arg(view.value("shading").toString(),
                          view.value("throughCamera").toBool() ? ", through the scene's camera" : "");
    if (state.value("busy").toBool())
        lines << QString("  busy: %1, so an edit waits for it").arg(busyText(state.value("busyWith").toString()));
    return lines.join('\n');
}
} // namespace

int sessionCommand(const QStringList &arguments) {
    QCommandLineParser parser;
    parser.setApplicationDescription(
        "Say what the person has open in the window: the scene, whether it has unsaved changes, what they have selected "
        "(in edit mode, which vertices, edges and faces), the frame and where they are looking from. With no scene, every "
        "open window. --select points at objects: it selects them in the window and brings them into view. Nothing here "
        "changes the scene. Exits 1 when no window has the scene open.");
    parser.addHelpOption();
    parser.addPositionalArgument("session", "Say what the person has open", "session");
    parser.addPositionalArgument("scene", "An .omablend scene", "[scene]");
    parser.addOption({"select", "Select this object in the window, by place or name (repeatable)", "ref"});
    parser.addOption({"picture", "Save a picture of the window as the person sees it", "out.png"});
    parser.addOption({"json", "Print the result as JSON"});
    int failed = 0;
    if (!takeCommandArguments(parser, arguments, &failed))
        return failed;
    const bool json = parser.isSet("json");
    const auto fail = [&](const QString &message) {
        if (json)
            print({{"ok", false}, {"error", message}});
        print(stderr, message);
        return 1;
    };
    const QString path = parser.positionalArguments().value(1);
    if (path.isEmpty()) {
        if (parser.isSet("select") || parser.isSet("picture"))
            return fail("Name the scene whose window you mean.");
        const QVector<QJsonObject> windows = openWindows();
        if (json) {
            QJsonArray list;
            for (const QJsonObject &window : windows)
                list << window;
            print({{"ok", true}, {"windows", list}});
            return 0;
        }
        if (windows.isEmpty())
            print(stdout, "No Omablend window is open.");
        for (const QJsonObject &window : windows)
            print(stdout, stateText(window));
        return 0;
    }

    QJsonObject request{{"do", "state"}};
    if (parser.isSet("select")) {
        QJsonArray objects;
        for (const QString &reference : parser.values("select")) {
            bool number = false;
            const int row = reference.toInt(&number);
            objects << (number ? QJsonValue(row) : QJsonValue(reference));
        }
        request = {{"do", "select"}, {"objects", objects}};
    }
    const auto send = [&](const QJsonObject &what, QJsonObject *reply, QString *error) {
        const LiveAnswer answer = askWindow(path, what);
        *reply = answer.reply;
        *error = answer.status == LiveAnswer::NoWindow ? QString("No window has %1 open.").arg(path)
               : answer.status == LiveAnswer::NoAnswer ? QString("The person's window is %1. Try again shortly.").arg(busyText(windowBusyWith(path)))
                                                       : answer.reply.value("error").toString();
        return answer.status == LiveAnswer::Answered && answer.reply.value("ok").toBool();
    };
    QJsonObject state, picture;
    QString error;
    if (!send(request, &state, &error))
        return fail(error);
    if (parser.isSet("picture")) {
        // The window writes it, so the path must mean the same there.
        const QString file = QFileInfo(parser.value("picture")).absoluteFilePath();
        if (QFileInfo(file).suffix().toLower() != "png")
            return fail("Name a picture ending in .png.");
        if (!send({{"do", "picture"}, {"file", file}}, &picture, &error))
            return fail(error);
        state.insert("picture", file);
    }
    if (json)
        print(state);
    else
        print(stdout, stateText(state) + (picture.isEmpty() ? QString() : "\n  picture: " + state.value("picture").toString()));
    return 0;
}
