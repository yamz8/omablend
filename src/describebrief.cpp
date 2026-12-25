#include <QHash>
#include <QJsonArray>
#include <algorithm>

#include "describe.h"
#include "describeparts.h"
#include "describeremarks.h"

// The short reading of a scene in words: what is likely wrong, what the scene
// is made of, and how to ask for the rest.

using namespace describing;

namespace {

// The most of each that is told of before the rest is only counted.
constexpr int mostRemarks = 12, mostThingLines = 24;

QJsonObject objectAt(const QJsonObject &description, int row) { return description.value("objects").toArray().at(row).toObject(); }

QString several(qsizetype count, const QString &one) { return QString("%1 %2%3").arg(count).arg(one, count == 1 ? "" : "s"); }

Box boxIn(const QJsonObject &object) {
    Box box;
    const QJsonObject bounds = object.value("bounds").toObject();
    for (const char *corner : {"min", "max"}) {
        const QJsonArray at = bounds.value(QLatin1String(corner)).toArray();
        if (at.size() == 3)
            box.add(QVector3D(float(at[0].toDouble()), float(at[1].toDouble()), float(at[2].toDouble())));
    }
    return box;
}

// Where in the picture any of the thing is, as the boxes on screen of its
// objects taken together.
struct Shown {
    int seen = 0, hidden = 0;
    double x0 = 1, y0 = 1, x1 = 0, y1 = 0;
};

QString vectorText(const QVector3D &v, const QString &between) {
    return num(v.x()) + between + num(v.y()) + between + num(v.z());
}

// "3-9, 12": places in the list, told as runs.
QString placesText(QVector<int> rows, int most = 4) {
    std::sort(rows.begin(), rows.end());
    QStringList runs;
    for (int i = 0; i < rows.size();) {
        int j = i;
        while (j + 1 < rows.size() && rows[j + 1] == rows[j] + 1)
            ++j;
        if (runs.size() == most) {
            runs << "...";
            break;
        }
        runs << (i == j ? QString::number(rows[i]) : QString("%1-%2").arg(rows[i]).arg(rows[j]));
        i = j + 1;
    }
    return runs.join(", ");
}

QString thingLine(const QJsonArray &objects, const Thing &thing, bool camera) {
    Box all;
    Shown shown;
    bool animated = false;
    QStringList numbers;
    for (int row : thing.rows) {
        const QJsonObject object = objects.at(row).toObject();
        animated = animated || object.value("animated").toBool();
        const QJsonObject own = object.value("numbers").toObject();
        for (auto it = own.begin(); it != own.end(); ++it)
            numbers << QString("%1 = %2").arg(it.key(), num((it.value().isObject() ? it.value().toObject().value("value") : it.value()).toDouble()));
        if (!object.value("visible").toBool()) {
            ++shown.hidden;
            continue;
        }
        all.add(boxIn(object));
        const QJsonObject screen = object.value("screen").toObject();
        if (screen.isEmpty())
            continue;
        ++shown.seen;
        const QJsonArray low = screen.value("min").toArray(), high = screen.value("max").toArray();
        shown.x0 = std::min(shown.x0, low[0].toDouble());
        shown.y0 = std::min(shown.y0, low[1].toDouble());
        shown.x1 = std::max(shown.x1, high[0].toDouble());
        shown.y1 = std::max(shown.y1, high[1].toDouble());
    }
    QString line = QString("  %1 [%2]").arg(thing.name, placesText(thing.rows));
    if (thing.rows.size() > 1)
        line += QString("  %1 objects").arg(thing.rows.size());
    if (all.valid())
        line += QString("  %1 at %2").arg(vectorText(all.size(), " × "), vectorText(all.center(), " "));
    if (shown.hidden)
        line += shown.hidden == thing.rows.size() ? QString("  hidden") : QString("  %1 hidden").arg(shown.hidden);
    if (animated)
        line += "  animated";
    // What to change to change the whole of it.
    constexpr qsizetype most = 6;
    if (!numbers.isEmpty())
        line += "  numbers " + numbers.mid(0, most).join(", ") + (numbers.size() > most ? ", ..." : "");
    if (camera && all.valid()) {
        const auto place = [](double value) { return QString::number(value, 'f', 2); };
        line += shown.seen ? QString("  seen at x %1-%2 y %3-%4").arg(place(shown.x0), place(shown.x1), place(shown.y0), place(shown.y1))
                           : QString("  out of view");
    }
    return line;
}

QString kindText(const QString &kind) {
    static const QHash<QString, QString> texts{{"floats", "float over something"}, {"sunk", "are sunk into something"},
                                               {"short", "end just short of what is above"}, {"pokes", "poke into what is above"},
                                               {"overlaps", "overlaps"}, {"warnings", "warnings"}};
    return texts.value(kind);
}

// What isn't told of, by kind, with why it is likely meant and how to see it.
QStringList restText(const SceneReading &reading, const QSet<int> &told) {
    QStringList lines;
    for (const QString &kind : findingKinds()) {
        int count = 0, held = 0;
        for (int i = 0; i < reading.findings.size(); ++i) {
            const Finding &one = reading.findings[i];
            if (one.kind != kind || one.accepted || told.contains(i))
                continue;
            ++count;
            held += !one.loose;
        }
        if (!count)
            continue;
        QString line = QString("  %1 %2").arg(count).arg(kindText(kind));
        if (kind == "floats" && held)
            line += held == count ? QString(", held by what they touch") : QString(", %1 of them held by what they touch").arg(held);
        lines << QString("%1  (--list %2)").arg(line, kind);
    }
    if (const int accepted = acceptedCases(reading))
        lines << QString("  %1 accepted by the scene's rules  (--list accepted)").arg(accepted);
    return lines;
}

QString cameraText(const QJsonObject &description, const QSet<int> &asked) {
    const QJsonObject camera = description.value("camera").toObject();
    if (camera.isEmpty())
        return "no camera";
    int seen = 0, missed = 0;
    for (const QJsonValue &one : camera.value("sees").toArray())
        seen += asked.isEmpty() || asked.contains(one.toObject().value("index").toInt());
    for (const QJsonValue &one : camera.value("misses").toArray())
        missed += asked.isEmpty() || asked.contains(one.toObject().value("index").toInt());
    QString line = QString("camera %1 at %2 looking %3, field of view %4, sees %5 of %6 objects  (--list view)")
                       .arg(refText(camera), vecText(camera.value("position")), vecText(camera.value("direction")),
                            num(camera.value("fieldOfView").toDouble()))
                       .arg(seen).arg(seen + missed);
    if (const QJsonObject depth = camera.value("depthOfField").toObject(); !depth.isEmpty())
        line += QString("\n  focus %1, blur %2, %3 in focus").arg(num(depth.value("focus").toDouble()), num(depth.value("blur").toDouble()),
                                                                 several(depth.value("inFocus").toArray().size(), "object"));
    return line;
}

} // namespace

QString briefText(const QJsonObject &description, const SceneReading &reading, const QVector<int> &scope) {
    const QJsonArray objects = description.value("objects").toArray();
    QStringList lines{headText(description)};
    qsizetype count = scope.isEmpty() ? objects.size() : scope.size();
    lines << QString("%1%2, told in short.").arg(several(count, "object"), scope.isEmpty() ? QString() : QString(" asked for"));

    QSet<int> told;
    QStringList worst;
    int more = 0;
    for (const Remark &remark : reading.remarks) {
        if (remark.weight < worthALook)
            break;
        for (int i : remark.findings)
            if (reading.findings[i].weight >= worthALook)
                told << i;
        if (worst.size() < mostRemarks)
            worst << QString("  %1. %2").arg(worst.size() + 1).arg(remark.text);
        else
            ++more;
    }
    if (more)
        worst << QString("  and %1 more kinds of these; --list each kind below has them, likeliest first").arg(more);
    lines << (worst.isEmpty() ? QString("Nothing looks like a mistake.") : QString("Look at these first, the likeliest mistake first:"));
    lines << worst;
    if (const QStringList rest = restText(reading, told); !rest.isEmpty())
        lines << (worst.isEmpty() ? "Likely meant:" : "The rest is likely meant:") << rest;

    lines << leftOutText(description);

    lines << "What there is, each read as one thing [places in the list]:";
    const bool camera = description.value("camera").isObject();
    for (qsizetype i = 0; i < std::min<qsizetype>(reading.things.size(), mostThingLines); ++i)
        lines << thingLine(objects, reading.things[i], camera);
    if (reading.things.size() > mostThingLines) {
        QStringList names;
        qsizetype inside = 0;
        for (qsizetype i = mostThingLines; i < reading.things.size(); ++i) {
            inside += reading.things[i].rows.size();
            if (names.size() < 12)
                names << reading.things[i].name;
        }
        lines << QString("  and %1 more things, %2: %3%4").arg(reading.things.size() - mostThingLines).arg(several(inside, "object"), names.join(", "),
                                                               reading.things.size() - mostThingLines > names.size() ? ", ..." : "");
    }
    lines << cameraText(description, QSet<int>(scope.cbegin(), scope.cend())) << stageText(description);
    lines << QString("More: --object NAME, --tree NAME (it and its children), --collection NAME, --list %1, --all for every line, --json. "
                     "To have the scene accept what is meant: {\"op\": \"rule\", \"rule\": \"accept\", ...}.")
                 .arg(listKinds().join("|"));
    return lines.join('\n');
}

QString listText(const QString &kind, const QJsonObject &description, const SceneReading &reading) {
    QStringList lines;
    if (kind == "touches") {
        for (const QJsonValue &value : description.value("relations").toObject().value("touching").toArray())
            lines << QString("%1 and %2 touch").arg(refText(value.toObject().value("a")), refText(value.toObject().value("b")));
    } else if (kind == "objects") {
        for (const QJsonValue &value : description.value("objects").toArray()) {
            const QJsonObject object = value.toObject();
            QString line = QString("%1  %2  %3").arg(object.value("index").toInt()).arg(object.value("name").toString(), object.value("kind").toString());
            if (const QJsonObject bounds = object.value("bounds").toObject(); !bounds.isEmpty())
                line += QString("  %1 at %2").arg(sizeText(bounds.value("size")), vecText(bounds.value("center")));
            else
                line += "  at " + vecText(object.value("position"));
            lines << line;
        }
    } else if (kind == "view") {
        for (const QJsonValue &value : description.value("objects").toArray()) {
            const QJsonObject object = value.toObject(), screen = object.value("screen").toObject();
            if (screen.isEmpty() || !object.value("visible").toBool())
                continue;
            const QJsonArray low = screen.value("min").toArray(), high = screen.value("max").toArray();
            lines << QString("%1 %2 (x %3-%4, y %5-%6)")
                         .arg(refText(object), object.value("inCameraView").toString(), num(low[0].toDouble()), num(high[0].toDouble()),
                              num(low[1].toDouble()), num(high[1].toDouble()));
        }
    } else {
        QVector<const Finding *> these;
        for (const Finding &one : reading.findings)
            if (kind == "accepted" ? one.accepted && !one.retold : one.kind == kind && !one.accepted)
                these << &one;
        std::stable_sort(these.begin(), these.end(), [](const Finding *a, const Finding *b) { return a->weight > b->weight; });
        for (const Finding *one : std::as_const(these))
            lines << one->text + (one->loose || one->kind != "floats" ? QString() : QString("  (held by what it touches)"));
    }
    return lines.isEmpty() ? QString("No %1.").arg(kind) : lines.join('\n');
}

QJsonObject readingJson(const QJsonObject &description, const SceneReading &reading) {
    const auto refs = [&](const QVector<int> &rows) {
        QJsonArray list;
        for (int row : rows)
            if (row >= 0)
                list << QJsonObject{{"index", row}, {"name", objectAt(description, row).value("name")}};
        return list;
    };
    QJsonArray remarks, things;
    QJsonObject counts;
    const int accepted = acceptedCases(reading);
    for (const Finding &one : reading.findings)
        if (!one.accepted)
            counts.insert(one.kind, counts.value(one.kind).toInt() + 1);
    for (const Remark &remark : reading.remarks) {
        if (remark.weight < worthALook)
            break;
        const Finding &worst = reading.findings[remark.findings.first()];
        QJsonObject one{{"kind", remark.kind}, {"text", remark.text}, {"likely", std::round(remark.weight)},
                        {"objects", refs({worst.a, worst.b})}, {"count", int(remark.findings.size())}};
        if (worst.was)
            one.insert("acceptedAt", *worst.was);
        remarks << one;
    }
    for (const Thing &thing : reading.things) {
        QJsonArray places;
        for (int row : thing.rows)
            places << row;
        things << QJsonObject{{"name", thing.name}, {"ask", thing.ask}, {"objects", places}};
    }
    return {{"remarks", remarks}, {"counts", counts}, {"accepted", accepted}, {"things", things},
            {"note", "remarks are what is likeliest a mistake, by how likely (0 to 100); counts are all that is said, by kind"}};
}
