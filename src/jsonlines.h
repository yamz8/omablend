#pragma once

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

// A long answer as JSON that an agent can also read by its first lines, as it
// does with `| head`: the fields named in `first` come first, a line each, and a
// list of objects has one object to a line. A number to a line, as Qt's own
// indented form has it, makes a position five lines and the whole twice as long.
inline QByteArray jsonLines(const QJsonObject &object, const QStringList &first = {}) {
    QStringList keys = object.keys();
    for (qsizetype i = first.size(); i-- > 0;)
        if (keys.removeOne(first[i]))
            keys.prepend(first[i]);
    // Compact text of any value, which Qt writes only for objects and arrays.
    const auto text = [](const QJsonValue &value) {
        return QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact).sliced(1).chopped(1);
    };
    QByteArrayList lines;
    for (const QString &key : std::as_const(keys)) {
        const QJsonValue value = object.value(key);
        QByteArray line = text(key) + ": ";
        if (const QJsonArray list = value.toArray(); !list.isEmpty() && list.first().isObject()) {
            QByteArrayList items;
            for (const QJsonValue &item : list)
                items << "  " + text(item);
            line += "[\n" + items.join(",\n") + "\n]";
        } else {
            line += text(value);
        }
        lines << line;
    }
    return "{\n" + lines.join(",\n") + "\n}\n";
}
