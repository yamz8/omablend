#include "motionreport.h"

#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <cmath>

// The report on a motion as a person or an agent reads it: what looks wrong,
// each in a line or two with where, when and how much, and then in short what
// touches what and what moves. Made from the JSON, so the two never disagree.

namespace {

constexpr int mostFaults = 20, mostContacts = 14, mostMoves = 14, mostSpans = 6;

QString num(double value) {
    int digits = 3;
    if (const double size = std::abs(value); size > 0 && size < 0.01)
        digits = std::min(7, int(std::ceil(-std::log10(size))) + 1);
    const QString text = QString::number(value, 'f', digits);
    return text.contains('.') ? QString(text).remove(QRegularExpression("\\.?0+$")).replace(QRegularExpression("^-0$"), "0") : text;
}
QString place(const QJsonValue &value) {
    const QJsonArray at = value.toArray();
    return num(at[0].toDouble()) + " " + num(at[1].toDouble()) + " " + num(at[2].toDouble());
}
QString name(const QJsonValue &ref) { return QString("%1 [%2]").arg(ref["name"].toString()).arg(ref["index"].toInt()); }

QString spansText(const QJsonArray &spans) {
    QStringList said;
    for (const QJsonValue &span : spans) {
        if (said.size() == mostSpans) {
            said << QString("%1 more").arg(spans.size() - mostSpans);
            break;
        }
        const int first = span[0].toInt(), last = span[1].toInt();
        said << (first == last ? QString::number(first) : QString("%1-%2").arg(first).arg(last));
    }
    return said.join(", ");
}

QString partOf(const QJsonObject &fault, const QString &object, const QString &bone) {
    return fault.contains(bone) ? name(fault.value(bone)) + " of " + name(fault.value(object)) : name(fault.value(object));
}

QString faultText(const QJsonObject &fault) {
    const QString kind = fault.value("kind").toString(), code = fault.value("code").toString();
    const QString me = partOf(fault, "object", "bone");
    const QString other = !fault.contains("with") ? QString() : fault.value("with").isObject() ? partOf(fault, "with", "withBone") : QStringLiteral("the floor");
    QString line = me;
    if (code == "itself")
        line = name(fault.value("bone")) + " and " + name(fault.value("withBone")) + " of " + name(fault.value("object")) + " are in each other";
    else if (code == "floor")
        line += " is below the floor";
    else if (kind == "into")
        line += " goes into " + other;
    else if (kind == "slides")
        line += " on " + other;
    else if (kind == "hovers")
        line += " hangs over " + other;
    line += QString(kind == "loops" ? ", %1" : ", in %1").arg(kind == "loops" ? "first to last" : spansText(fault.value("frames").toArray()));
    line += ": " + fault.value("says").toString();
    if (fault.contains("at"))
        line += ", at " + place(fault.value("at"));
    if (fault.contains("acceptedAt"))
        line += QString(" (accepted at %1)").arg(num(fault.value("acceptedAt").toDouble()));
    return line;
}

// "Brick #" for "Brick 12": what is wrong with one of a wall is told once.
QString alike(const QJsonObject &fault) {
    static const QRegularExpression digits("\\b[A-Z]\\b|[\\d.]+[A-Z]?\\b");
    QString key = fault.value("kind").toString() + fault.value("code").toString() + fault.value("name").toString().replace(digits, "#");
    for (const QString part : {"object", "bone", "with", "withBone"})
        key += '|' + fault.value(part)["name"].toString().replace(digits, "#");
    return key;
}

} // namespace

QString motionText(const QJsonObject &report) {
    QStringList lines{QString("%1, frames %2 to %3 at %4 a second").arg(report.value("file").toString()).arg(report.value("first").toInt())
                          .arg(report.value("last").toInt()).arg(report.value("fps").toInt())};
    for (const QJsonValue &said : report.value("skipped").toArray())
        lines << "note: " + said.toString();

    const QJsonArray faults = report.value("faults").toArray(), moves = report.value("moves").toArray();
    QVector<QJsonObject> first;
    QHash<QString, int> placeOf;
    QVector<QStringList> more;
    for (const QJsonValue &value : faults) {
        const QJsonObject fault = value.toObject();
        const QString key = alike(fault);
        if (placeOf.contains(key)) {
            // Whichever of the two is another tells them apart.
            const QJsonObject &told = first[placeOf.value(key)];
            const QString part = fault.contains("bone") && fault.value("bone") != told.value("bone") ? "bone" : fault.value("object") != told.value("object") ? "object" : "with";
            more[placeOf.value(key)] << QString("%1 at %2").arg(fault.value(part).isObject() ? fault.value(part)["name"].toString() : name(fault.value("object"))).arg(fault.value("worst").toInt());
            continue;
        }
        placeOf.insert(key, int(first.size()));
        first << fault;
        more << QStringList();
    }
    const QJsonArray lens = report.value("lens").toArray();
    if (moves.isEmpty() && lens.isEmpty()) {
        lines << "Nothing moves.";
        return lines.join('\n');
    }
    if (first.isEmpty())
        lines << (report.value("skipped").toArray().isEmpty() ? "Nothing looks wrong." : "Nothing looks wrong in what was looked at; the notes above tell what wasn't.");
    else
        lines << "Looks wrong, the worst first:";
    for (int i = 0; i < std::min<int>(mostFaults, int(first.size())); ++i) {
        const QJsonObject &fault = first[i];
        lines << QString("  %1. %2  %3").arg(i + 1).arg(fault.value("kind").toString().leftJustified(6), faultText(fault));
        const QJsonArray also = fault.value("also").toArray();
        QStringList with;
        for (int k = 0; k < std::min<int>(4, int(also.size())); ++k)
            with << also[k].toString();
        if (!with.isEmpty())
            lines << "       so " + QString(also.size() == 1 ? "does " : "do ") + with.join(", ") + (also.size() > 4 ? QString(" and %1 more").arg(also.size() - 4) : QString());
        if (!more[i].isEmpty())
            lines << QString("       and %1 more like it: ").arg(more[i].size()) + more[i].mid(0, 4).join(", ") + (more[i].size() > 4 ? ", ..." : "");
        if (fault.contains("mend"))
            lines << "       " + fault.value("mend").toString();
    }
    if (first.size() > mostFaults)
        lines << QString("  %1 more, less likely wrong, are in --json").arg(first.size() - mostFaults);
    if (const qsizetype quiet = report.value("accepted").toArray().size())
        lines << QString("%1 accepted as meant.").arg(quiet);

    // What was simulated touches more than anyone reads, and what only brushes
    // something is seldom asked for.
    QStringList stands;
    QSet<QString> touchedBy;
    int others = 0;
    for (const QJsonValue &value : report.value("contacts").toArray()) {
        const QJsonObject one = value.toObject();
        // One brick of a wall is told of for all of them, but either foot by itself.
        static const QRegularExpression digits("\\d[\\d.]*");
        QString key;
        for (const QString part : {"object", "bone", "on"})
            key += '|' + one.value(part)["name"].toString().replace(digits, "#");
        if (one.contains("recorded") || one.contains("brushes") || stands.size() == mostContacts || touchedBy.contains(key)) {
            ++others;
            continue;
        }
        touchedBy << key;
        QJsonArray spans;
        double slid = 0;
        for (const QJsonValue &span : one.value("stands").toArray()) {
            spans << span["frames"];
            slid = std::max(slid, span["slides"].toDouble());
        }
        stands << QString("  %1 on %2 in %3, %4").arg(partOf(one, "object", "bone"), one.value("on").isObject() ? name(one.value("on")) : QString("the floor"), spansText(spans),
                                                      one.contains("rolls") ? QString("rolling") : slid < 5e-4 ? QString("still") : QString("sliding %1 at most").arg(num(slid)));
    }
    if (!stands.isEmpty()) {
        lines << "Touches what is under it:";
        lines << stands;
        if (others)
            lines << QString("  %1 more in --json").arg(others);
    }

    QStringList said;
    QSet<int> boned;
    int left = 0, recorded = 0;
    QJsonObject farthest;
    // First what carries the others.
    QVector<QJsonObject> ordered;
    for (const bool carried : {false, true})
        for (const QJsonValue &value : moves)
            if (value.toObject().contains("carried") == carried)
                ordered << value.toObject();
    QSet<QString> told;
    for (const QJsonObject &one : std::as_const(ordered)) {
        if (!one.value("byItself").toBool() && !one.contains("bends"))
            continue;
        // Hundreds that were simulated are one thing to read of.
        if (one.contains("recorded") && one.value("kind").toString() != "bone") {
            ++recorded;
            if (farthest.isEmpty() || one.value("farthest").toDouble() > farthest.value("farthest").toDouble())
                farthest = one;
            continue;
        }
        // Of a skeleton the first bone says where it all goes.
        if (one.value("kind").toString() == "bone" && boned.contains(one.value("family").toInt())) {
            ++left;
            continue;
        }
        if (one.value("kind").toString() == "bone")
            boned << one.value("family").toInt();
        if (said.size() == mostMoves || told.contains(alike(one))) {
            ++left;
            continue;
        }
        told << alike(one);
        const QJsonArray frames = one.value("frames").toArray();
        QString line = "  " + name(one);
        if (frames.isEmpty())
            line += " comes and goes";
        else
            line += QString(" in %1-%2").arg(frames[0].toInt()).arg(frames[1].toInt());
        const double goes = one.value("goes").toDouble(), turns = one.value("turns").toDouble();
        if (goes > 0)
            line += QString(": goes %1, from %2 to %3, fastest %4 a frame at %5").arg(num(goes), place(one.value("from")), place(one.value("to")),
                                                                                    num(one["fastest"]["perFrame"].toDouble())).arg(one["fastest"]["frame"].toInt());
        if (turns >= 1)
            line += QString("%1 turns %2 degrees").arg(goes > 0 ? "," : ":", QString::number(turns, 'f', 0));
        if (one.contains("changesSize"))
            line += ", changes its size";
        if (one.contains("bends"))
            line += QString("%1 bends, its points going %2 a frame at most, at %3").arg(goes > 0 || turns >= 1 ? "," : ":", num(one["bends"]["perFrame"].toDouble())).arg(one["bends"]["frame"].toInt());
        said << line;
    }
    if (recorded)
        said << QString("  %1 with a key on every frame, as simulate makes them; %2 goes farthest, %3 from where it began")
                    .arg(recorded == 1 ? QString("1 thing") : QString("%1 things").arg(recorded), name(farthest), num(farthest.value("farthest").toDouble()));
    if (!said.isEmpty()) {
        lines << "Moves:";
        lines << said;
        if (left)
            lines << QString("  %1 more in --json").arg(left);
    }
    if (!lens.isEmpty()) {
        lines << "Lens:";
        for (const QJsonValue &value : lens) {
            const QJsonObject one = value.toObject();
            QStringList ways;
            for (const QString channel : {"fov", "height", "focus", "blur"})
                if (const QJsonObject way = one.value(channel).toObject(); !way.isEmpty())
                    ways << QString("%1 %2 to %3 in %4-%5, fastest %6 a frame at %7").arg(channel, num(way["from"].toDouble()), num(way["to"].toDouble())).arg(way["frames"][0].toInt())
                                .arg(way["frames"][1].toInt()).arg(num(way["fastest"]["perFrame"].toDouble())).arg(way["fastest"]["frame"].toInt());
            lines << "  " + name(value) + ": " + ways.join("; ");
        }
    }
    if (const QJsonArray cuts = report.value("cuts").toArray(); !cuts.isEmpty()) {
        QStringList at;
        for (const QJsonValue &cut : cuts)
            if (at.size() < 8)
                at << QString("%1 at %2").arg(cut["object"]["name"].toString()).arg(cut["frame"].toInt());
        lines << "Jumps on purpose, by a key that holds: " + at.join(", ") + (cuts.size() > 8 ? QString(" and %1 more").arg(cuts.size() - 8) : QString());
    }
    if (const QJsonArray out = report.value("emerges").toArray(); !out.isEmpty()) {
        QStringList who;
        for (const QJsonValue &one : out)
            if (who.size() < 8)
                who << QString("%1 at %2").arg(one["object"]["name"].toString()).arg(one["frames"][0].toInt());
        lines << "Comes out of the ground or goes down into it whole: " + who.join(", ") + (out.size() > 8 ? QString(" and %1 more").arg(out.size() - 8) : QString());
    }
    if (const int soft = report.value("softPairs").toInt())
        lines << QString("%1 pairs of things that grow or shrink are in each other, as puffs of smoke are.").arg(soft);
    if (const qsizetype made = report.value("madeTogether").toArray().size())
        lines << QString("%1 overlap%2 as they were made, and no deeper: describe tells of those.").arg(made == 1 ? QString("1 pair") : QString("%1 pairs").arg(made), made == 1 ? "s" : "");
    return lines.join('\n');
}
