#include "describeframes.h"

#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QVector3D>
#include <algorithm>
#include <cmath>

#include "backend.h"

namespace {
QString num(double value) {
    const QString text = QString::number(std::abs(value) < 5e-4 ? 0 : value, 'f', 3);
    return text.contains('.') ? QString(text).remove(QRegularExpression("\\.?0+$")) : text;
}
QString place(const QJsonValue &value) {
    const QJsonArray at = value.toArray();
    return num(at[0].toDouble()) + " " + num(at[1].toDouble()) + " " + num(at[2].toDouble());
}
QVector3D vector(const QJsonValue &value) {
    const QJsonArray at = value.toArray();
    return {float(at[0].toDouble()), float(at[1].toDouble()), float(at[2].toDouble())};
}
QString name(const QJsonValue &ref) { return QString("%1 [%2]").arg(ref["name"].toString()).arg(ref["index"].toInt()); }

// The frames something holds in, as stretches: it goes on from one frame looked
// at to the next, so every 24th frame reads as a stretch as well.
struct Stretches {
    QVector<QPair<int, int>> spans; // First and last, as places in the list of frames.
    double depth = 0;
    int deepest = 0;

    void add(int at) {
        if (!spans.isEmpty() && spans.last().second == at - 1)
            spans.last().second = at;
        else
            spans << qMakePair(at, at);
    }
    QJsonArray json(const QList<int> &frames) const {
        QJsonArray list;
        for (const auto &[first, last] : spans)
            list << QJsonArray{frames[first], frames[last]};
        return list;
    }
};

QString spansText(const QJsonArray &spans) {
    constexpr int most = 12;
    QStringList said;
    for (const QJsonValue &span : spans) {
        if (said.size() == most) {
            said << QString("and %1 more times").arg(spans.size() - most);
            break;
        }
        const int first = span[0].toInt(), last = span[1].toInt();
        said << (first == last ? QString::number(first) : QString("%1-%2").arg(first).arg(last));
    }
    return said.join(", ");
}

struct Way {
    QJsonObject ref;
    QJsonValue from, to;
    QVector3D before, turnedBefore;
    double fastest = 0, lowest = 0;
    int fastestAt = 0, lowestAt = 0, firstMove = -1, lastMove = -1;
    bool moves = false;
    Stretches free, below;
};
} // namespace

QJsonObject describeFrames(const QVector<SceneObject> &stored, const Timing &timing, const QList<int> &frames, const QString &file,
                           const DescribeOptions &options, const QVector<int> &only) {
    QMap<int, Way> ways;
    QMap<QPair<int, int>, Stretches> touching, overlapping;
    QMap<QPair<int, int>, QJsonObject> pairs;
    QVector<QJsonArray> places;
    for (int at = 0; at < frames.size(); ++at) {
        const QJsonObject seen = describeScene(stored, timing, frames[at], file, options);
        const QJsonObject relations = seen.value("relations").toObject();
        QSet<int> met;
        const auto pairOf = [&](const QJsonObject &relation) {
            const QPair<int, int> pair(relation["a"]["index"].toInt(), relation["b"]["index"].toInt());
            pairs.insert(pair, QJsonObject{{"a", relation.value("a")}, {"b", relation.value("b")}});
            met << pair.first << pair.second;
            return pair;
        };
        for (const QJsonValue &one : relations.value("touching").toArray())
            touching[pairOf(one.toObject())].add(at);
        for (const QJsonValue &one : relations.value("overlaps").toArray()) {
            Stretches &stretch = overlapping[pairOf(one.toObject())];
            stretch.add(at);
            if (const double depth = one["depth"].toDouble(); depth > stretch.depth)
                stretch.depth = depth, stretch.deepest = frames[at];
        }
        QJsonArray here;
        for (const QJsonValue &value : seen.value("objects").toArray()) {
            const QJsonObject object = value.toObject();
            const int row = object.value("index").toInt();
            const bool solid = object.value("bounds").isObject();
            const QJsonValue middle = solid ? object["bounds"].toObject().value("center") : object.value("position");
            const QVector3D now = vector(middle), turned = vector(object.value("rotation"));
            Way &way = ways[row];
            QJsonObject entry{{"index", row}, {"name", object.value("name")}, {"center", middle}, {"rotation", object.value("rotation")},
                              {"visible", object.value("visible")}};
            if (solid) {
                entry.insert("min", object["bounds"].toObject().value("min"));
                entry.insert("max", object["bounds"].toObject().value("max"));
            }
            if (at == 0) {
                way.ref = {{"index", row}, {"name", object.value("name")}};
                way.from = middle;
                way.lowest = INFINITY;
            } else {
                const double step = double((now - way.before).length()) / (frames[at] - frames[at - 1]);
                if (step > 1e-5 || (turned - way.turnedBefore).length() > 1e-3f) {
                    way.moves = true;
                    if (way.firstMove < 0)
                        way.firstMove = frames[at - 1];
                    way.lastMove = frames[at];
                }
                if (step > way.fastest)
                    way.fastest = step, way.fastestAt = frames[at];
            }
            way.to = middle;
            way.before = now;
            way.turnedBefore = turned;
            if (solid && object.value("visible").toBool()) {
                const double low = vector(entry.value("min")).y();
                if (low < way.lowest)
                    way.lowest = low, way.lowestAt = frames[at];
                if (low < -double(describeTolerance))
                    way.below.add(at);
                if (!met.contains(row) && !object.value("onFloor").toBool() && object.value("restsOn").toArray().isEmpty())
                    way.free.add(at);
            }
            here << entry;
        }
        places << here;
    }

    const auto told = [&](int row) { return only.isEmpty() ? ways.value(row).moves : only.contains(row); };
    QJsonArray moving;
    for (auto it = ways.cbegin(); it != ways.cend(); ++it) {
        if (!told(it.key()))
            continue;
        const Way &way = it.value();
        QJsonObject entry = way.ref;
        entry.insert("moves", way.moves);
        entry.insert("from", way.from);
        entry.insert("to", way.to);
        if (way.moves)
            entry.insert("moving", QJsonArray{way.firstMove, way.lastMove});
        if (way.fastest > 0)
            entry.insert("fastest", QJsonObject{{"perFrame", way.fastest}, {"frame", way.fastestAt}});
        if (std::isfinite(way.lowest))
            entry.insert("lowest", QJsonObject{{"y", way.lowest}, {"frame", way.lowestAt}});
        if (!way.free.spans.isEmpty())
            entry.insert("touchesNothing", way.free.json(frames));
        if (!way.below.spans.isEmpty())
            entry.insert("belowFloor", way.below.json(frames));
        moving << entry;
    }
    const auto relationsOf = [&](const QMap<QPair<int, int>, Stretches> &found, bool deep) {
        QJsonArray list;
        for (auto it = found.cbegin(); it != found.cend(); ++it) {
            // Two things that both stand still are told of by describe itself.
            if (!told(it.key().first) && !told(it.key().second))
                continue;
            QJsonObject entry = pairs.value(it.key());
            entry.insert("frames", it.value().json(frames));
            if (deep)
                entry.insert("deepest", QJsonObject{{"depth", it.value().depth}, {"frame", it.value().deepest}});
            list << entry;
        }
        return list;
    };
    QJsonArray each;
    for (int at = 0; at < frames.size(); ++at) {
        QJsonArray objects;
        for (const QJsonValue &entry : std::as_const(places[at]))
            if (told(entry["index"].toInt()))
                objects << entry;
        each << QJsonObject{{"frame", frames[at]}, {"objects", objects}};
    }
    return {{"ok", true},
            {"file", file},
            {"units", "scene units; Y is up; speeds are per frame, of the middle"},
            {"first", frames.first()},
            {"last", frames.last()},
            {"looked", int(frames.size())},
            {"objects", moving},
            {"touching", relationsOf(touching, false)},
            {"overlaps", relationsOf(overlapping, true)},
            {"frames", each}};
}

QString framesReportText(const QJsonObject &report) {
    const int first = report.value("first").toInt(), last = report.value("last").toInt(), looked = report.value("looked").toInt();
    const QJsonArray objects = report.value("objects").toArray();
    QStringList lines{QString("%1, frames %2 to %3%4").arg(report.value("file").toString()).arg(first).arg(last)
                          .arg(looked == last - first + 1 ? QString() : QString(", %1 of them looked at").arg(looked))};
    if (objects.isEmpty())
        lines << "Nothing moves.";
    for (const QJsonValue &value : objects) {
        const QJsonObject one = value.toObject();
        QString line = name(one) + "  ";
        if (!one.value("moves").toBool()) {
            line += "stands still at " + place(one.value("from"));
        } else {
            line += QString("moves in %1-%2, from %3 to %4").arg(one["moving"][0].toInt()).arg(one["moving"][1].toInt())
                        .arg(place(one.value("from")), place(one.value("to")));
            if (one.contains("fastest"))
                line += QString(", fastest %1 a frame at %2").arg(num(one["fastest"]["perFrame"].toDouble())).arg(one["fastest"]["frame"].toInt());
            else
                line += ", turning on the spot";
        }
        if (one.contains("lowest"))
            line += QString("; lowest y %1 at %2").arg(num(one["lowest"]["y"].toDouble())).arg(one["lowest"]["frame"].toInt());
        lines << line;
        if (one.contains("belowFloor"))
            lines << "   below the floor in " + spansText(one.value("belowFloor").toArray());
        if (one.contains("touchesNothing"))
            lines << "   touches nothing in " + spansText(one.value("touchesNothing").toArray());
    }
    for (const QJsonValue &one : report.value("overlaps").toArray())
        lines << QString("overlap  %1 and %2 in %3, deepest %4 at %5").arg(name(one["a"]), name(one["b"]), spansText(one["frames"].toArray()),
                                                                          num(one["deepest"]["depth"].toDouble())).arg(one["deepest"]["frame"].toInt());
    for (const QJsonValue &one : report.value("touching").toArray())
        lines << QString("touch    %1 and %2 in %3").arg(name(one["a"]), name(one["b"]), spansText(one["frames"].toArray()));
    lines << "Places are of each thing's middle. --json has them at every frame; --object Name tells of one thing.";
    return lines.join('\n');
}
