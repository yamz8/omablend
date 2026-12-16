#include "agentcommands.h"

#include <QCommandLineParser>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cstdio>

#include "backend.h"
#include "sceneops.h"

// omablend edit: see agentcommands.h for the contract, and sceneops.h for
// the operations, which this only reads, applies and saves.

namespace {
void print(FILE *stream, const QString &text) { fprintf(stream, "%s\n", qPrintable(text)); }
void print(const QJsonObject &object) { fprintf(stdout, "%s", QJsonDocument(object).toJson().constData()); }

QString help() {
    return "Usage: omablend edit <scene> [--ops <file.json> | -] [--out <other.omablend>] [--new] [--dry-run] [--json]\n\n"
           "Change a scene by a JSON array of operations, read from --ops (or stdin for - or when left out),\n"
           "all or none: the first that can't be done stops the batch and nothing is written. The scene is\n"
           "saved over itself, or to --out. --new starts an empty scene, for a file that doesn't exist yet;\n"
           "--dry-run applies the batch and reports it but writes nothing. Exits 0, or 1 with the reason on\n"
           "stderr (and as JSON with --json).\n\n"
           "Operations and their fields (omablend edit --ops-help for types, ranges and examples):\n"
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
        print(stdout, opsReference());
        return 0;
    }
    QCommandLineParser parser;
    parser.addOption({"ops", "The operations, a JSON array: a file, or - for stdin (the default)", "file"});
    parser.addOption({"out", "Save to this file and leave the scene as it was", "file"});
    parser.addOption({"new", "Start from an empty scene; the file must not exist yet"});
    parser.addOption({"dry-run", "Apply and report, but write nothing"});
    parser.addOption({"json", "Print the result as JSON"});
    parser.addOption({"ops-help", "Print every operation's fields, types and ranges"});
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
    if (!parser.parse(arguments.mid(1)))
        return failWith(parser.errorText() + ". See omablend edit --help.");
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
    Backend backend;
    if (fresh) {
        if (QFileInfo::exists(path))
            return failWith(QString("%1 exists already; leave out --new to edit it.").arg(path), {{"file", file}});
        // Image paths in the operations are relative to where the scene goes.
        backend.setImageFolder(QFileInfo(file).absolutePath());
    } else if (!QFileInfo::exists(path)) {
        return failWith(QString("%1 doesn't exist; add --new to start an empty scene there.").arg(path), {{"file", file}});
    } else if (!backend.open(path)) {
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

    QJsonArray results;
    QString error;
    int failedAt = -1;
    if (!applyOps(backend, ops, &results, &error, &failedAt)) {
        const QJsonValue op = failedAt >= 0 ? ops[failedAt].toObject().value("op") : QJsonValue();
        return failWith(error, {{"failedAt", failedAt >= 0 ? QJsonValue(failedAt) : QJsonValue()},
                                {"op", op.isString() ? op : QJsonValue()}});
    }

    const QString target = parser.isSet("out") ? parser.value("out") : path;
    const bool write = !parser.isSet("dry-run");
    if (write && !backend.saveAs(target))
        return failWith(backend.error(), {{"file", QFileInfo(target).absoluteFilePath()}});

    if (json) {
        QJsonObject result{{"ok", true},
                           {"file", QFileInfo(target).absoluteFilePath()},
                           {"applied", int(ops.size())},
                           {"results", results},
                           {"objects", backend.count()}};
        if (!write)
            result.insert("written", false);
        print(result);
        return 0;
    }
    for (const QJsonValue &value : std::as_const(results)) {
        const QJsonObject result = value.toObject();
        QStringList named;
        for (const QJsonValue &object : result.value("objects").toArray()) {
            const QJsonValue index = object.toObject().value("index");
            named << QString("%1 \"%2\"").arg(index.isNull() ? QString("(gone)") : QString::number(index.toInt()),
                                             object.toObject().value("name").toString());
        }
        QString line = result.value("op").toString() + " → " + (named.isEmpty() ? QString("done") : named.join(", "));
        if (result.value("removed").toBool())
            line += " (removed)";
        if (result.contains("modifiers")) {
            QStringList places;
            for (const QJsonValue &index : result.value("modifiers").toArray())
                places << QString::number(index.toInt());
            line += "  modifier " + places.join(", ");
        }
        print(stdout, line);
    }
    print(stdout, QString("%1 %2: %3 object%4")
                      .arg(write ? "Saved" : "Would save (dry run)", target)
                      .arg(backend.count())
                      .arg(backend.count() == 1 ? "" : "s"));
    return 0;
}
