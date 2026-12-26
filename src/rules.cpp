#include "rules.h"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <cmath>

#include "describe.h"
#include "describeremarks.h"
#include "motionreport.h"
#include "scenediff.h"
#include "sceneindex.h"
#include "shadowfit.h"
#include "shownscene.h"

namespace {
const QStringList axes{"x", "y", "z"};

bool needsWith(const QString &kind) { return kind == "restsOn" || kind == "touches" || kind == "gap"; }
bool takesWith(const QString &kind) { return needsWith(kind) || kind == "apart" || kind == "accept"; }
bool takesAmount(const QString &kind) { return kind == "size" || kind == "top" || kind == "gap"; }

QString num(double value) { return QString::number(value, 'g', 5); }

QString amountText(const Rule &rule) {
    if (rule.is)
        return num(*rule.is);
    if (rule.min && rule.max)
        return num(*rule.min) + " to " + num(*rule.max);
    return rule.min ? "at least " + num(*rule.min) : "at most " + num(rule.max.value_or(0));
}

// An amount as kept, or why not.
bool holds(const Rule &rule, double now) {
    // A hair over, as a float is not quite the number typed.
    const double slack = 1e-6 * std::max(1.0, std::abs(now));
    if (rule.is)
        return std::abs(now - *rule.is) <= rule.within + slack;
    return (!rule.min || now >= *rule.min - slack) && (!rule.max || now <= *rule.max + slack);
}
} // namespace

QStringList ruleKinds() { return {"restsOn", "onFloor", "touches", "apart", "size", "top", "gap", "place", "inView", "accept"}; }

QString ruleProblem(const Rule &rule, QString *field) {
    const auto wrong = [&](const QString &name, const QString &why) {
        if (field)
            *field = name;
        return why;
    };
    if (!ruleKinds().contains(rule.kind))
        return wrong("rule", "rule is one of " + ruleKinds().join(", "));
    const bool accepts = rule.kind == "accept";
    if (accepts ? !rule.object.isEmpty() && !rule.collection.isEmpty() : rule.object.isEmpty() == rule.collection.isEmpty())
        return wrong("object", "a rule is about an object or about a collection");
    if (needsWith(rule.kind) && rule.with.isEmpty())
        return wrong("with", rule.kind + " needs \"with\", the other object");
    if (rule.kind == "place" && rule.object.isEmpty())
        return wrong("object", "place is about one object");
    if (!takesWith(rule.kind) && !rule.with.isEmpty())
        return wrong("with", rule.kind + " is about one object, without \"with\"");
    if (!rule.with.isEmpty() && rule.with == rule.object)
        return wrong("with", "\"with\" is another object than the rule's own");
    if (rule.kind == "size" ? !axes.contains(rule.axis) : !rule.axis.isEmpty() && (rule.kind != "gap" || !axes.contains(rule.axis)))
        return wrong("axis", rule.kind == "size" || rule.kind == "gap" ? QString("axis is x, y or z") : rule.kind + " takes no axis");
    const bool any = rule.is || rule.min || rule.max;
    if (!takesAmount(rule.kind) && any)
        return wrong("is", rule.kind + " takes no amount");
    if (takesAmount(rule.kind) && !any)
        return wrong("is", rule.kind + " needs an amount: \"is\", or \"min\", \"max\" or both");
    if (rule.is && (rule.min || rule.max))
        return wrong("is", "give \"is\", or \"min\" and \"max\", not both");
    if (rule.min && rule.max && *rule.min > *rule.max)
        return wrong("min", "min is more than max");
    if (accepts && rule.what != "all" && rule.what != everyMotion && !findingKinds().contains(rule.what) && !motionKinds().contains(rule.what))
        return wrong("what", "\"what\" to accept is all or one of " + findingKinds().join(", ") + ", or of an animation motion or one of " + motionKinds().join(", "));
    if (!accepts && (!rule.what.isEmpty() || !rule.cases.isEmpty()))
        return wrong(rule.what.isEmpty() ? "cases" : "what", "only accept takes \"what\"");
    if (accepts && rule.must)
        return wrong("must", "accept promises nothing, so there is nothing that must hold");
    if (!(rule.within >= 0))
        return wrong("within", "within is 0 or more");
    return {};
}

QJsonArray rulesToJson(const Rules &rules) {
    QJsonArray list;
    for (const Rule &rule : rules) {
        QJsonObject entry = rule.extra;
        entry.insert("id", rule.key);
        entry.insert("rule", rule.kind);
        for (const auto &[name, text] : {std::pair("object", &rule.object), std::pair("collection", &rule.collection), std::pair("with", &rule.with),
                                         std::pair("axis", &rule.axis), std::pair("what", &rule.what), std::pair("note", &rule.note)})
            if (!text->isEmpty())
                entry.insert(name, *text);
        for (const auto &[name, amount] : {std::pair("is", &rule.is), std::pair("min", &rule.min), std::pair("max", &rule.max)})
            if (*amount)
                entry.insert(name, **amount);
        if (rule.within != Rule::defaultWithin)
            entry.insert("within", rule.within);
        if (rule.kind == "place") {
            QJsonArray at;
            for (int i = 0; i < 3; ++i)
                at << QString::number(rule.at[i], 'g', 9).toDouble();
            entry.insert("at", at);
        }
        if (rule.kind == "accept") {
            QJsonObject cases;
            for (auto it = rule.cases.cbegin(); it != rule.cases.cend(); ++it)
                cases.insert(it.key(), it.value());
            entry.insert("cases", cases);
        }
        if (rule.must)
            entry.insert("must", true);
        list << entry;
    }
    return list;
}

bool rulesFromJson(const QJsonValue &value, Rules *rules, int *number, QString *field) {
    rules->clear();
    *number = 0;
    *field = "rules";
    if (!value.isArray())
        return false;
    QSet<QString> keys;
    for (const QJsonValue &item : value.toArray()) {
        ++*number;
        QJsonObject entry = item.toObject();
        Rule rule;
        rule.key = entry.take("id").toString();
        *field = "id";
        if (!isId(rule.key) || keys.contains(rule.key))
            return false;
        keys << rule.key;
        rule.kind = entry.take("rule").toString();
        for (const auto &[name, text] : {std::pair("object", &rule.object), std::pair("collection", &rule.collection), std::pair("with", &rule.with),
                                         std::pair("axis", &rule.axis), std::pair("what", &rule.what), std::pair("note", &rule.note)}) {
            const QJsonValue given = entry.take(name);
            *field = name;
            if (!given.isUndefined() && !given.isString())
                return false;
            *text = given.toString();
        }
        for (const auto &[name, amount] : {std::pair("is", &rule.is), std::pair("min", &rule.min), std::pair("max", &rule.max)}) {
            const QJsonValue given = entry.take(name);
            *field = name;
            if (given.isUndefined())
                continue;
            if (!given.isDouble() || !std::isfinite(given.toDouble()))
                return false;
            *amount = given.toDouble();
        }
        const QJsonValue within = entry.take("within"), must = entry.take("must"), at = entry.take("at");
        *field = "within";
        if (!within.isUndefined() && !within.isDouble())
            return false;
        rule.within = within.toDouble(Rule::defaultWithin);
        *field = "must";
        if (!must.isUndefined() && !must.isBool())
            return false;
        rule.must = must.toBool();
        *field = "at";
        const QJsonArray place = at.toArray();
        if (rule.kind == "place" ? place.size() != 3 : !at.isUndefined())
            return false;
        for (int i = 0; i < place.size(); ++i) {
            if (!place[i].isDouble())
                return false;
            rule.at[i] = float(place[i].toDouble());
        }
        const QJsonValue cases = entry.take("cases");
        *field = "cases";
        if (!cases.isUndefined() && !cases.isObject())
            return false;
        const QJsonObject known = cases.toObject();
        for (auto it = known.begin(); it != known.end(); ++it) {
            if (!it.value().isDouble())
                return false;
            rule.cases.insert(it.key(), it.value().toDouble());
        }
        if (!ruleProblem(rule, field).isEmpty())
            return false;
        rule.extra = entry;
        *rules << rule;
    }
    return true;
}

namespace {
// What the rules are about, copied out of the scene; everything here is by
// its place in `objects`.
struct RuleWork {
    struct Subject {
        QVector<int> places;
        int with = -1;
    };
    Rules rules;
    QVector<Subject> subjects;
    QVector<RuleState> states;
    QVector<SceneObject> objects;
    QVector<bool> visible;
    Timing timing;
    DescribeOptions options;
};

RuleWork gather(const SceneState &state) {
    RuleWork work;
    work.rules = state.rules;
    work.subjects.resize(state.rules.size());
    work.states.resize(state.rules.size());
    work.timing = state.timing;
    work.options.renderWidth = state.render.width;
    work.options.renderHeight = state.render.height;
    if (state.rules.isEmpty())
        return work;
    QHash<QString, int> rowOf;
    for (int row = 0; row < state.objects.size(); ++row)
        rowOf.insert(state.objects[row].key, row);
    QSet<int> involved, alone;
    for (int i = 0; i < state.rules.size(); ++i) {
        const Rule &rule = state.rules[i];
        RuleWork::Subject &subject = work.subjects[i];
        // It promises nothing, so there is nothing to measure.
        if (rule.kind == "accept")
            continue;
        if (!rule.collection.isEmpty()) {
            const QSet<QString> tree = collectionTree(state.collections, rule.collection);
            for (int row = 0; row < state.objects.size(); ++row)
                if (tree.contains(state.objects[row].collection) && state.objects[row].key != rule.with && state.objects[row].hasMesh())
                    subject.places << row;
            if (collectionRow(state.collections, rule.collection) < 0)
                work.states[i].why = "the collection is gone";
        } else if (const int row = rowOf.value(rule.object, -1); row >= 0) {
            subject.places << row;
        } else {
            work.states[i].why = "the object is gone";
        }
        if (!rule.with.isEmpty()) {
            subject.with = rowOf.value(rule.with, -1);
            if (subject.with >= 0)
                involved << subject.with;
            else if (work.states[i].why.isEmpty())
                work.states[i].why = "the other object is gone";
        }
        for (int row : std::as_const(subject.places)) {
            involved << row;
            if (rule.kind == "apart" && rule.with.isEmpty())
                alone << row;
        }
    }

    // Only what the rules are about is measured, and what is near one that
    // is to stand clear of everything.
    const QVector<SceneObject> shown = shownScene(state.objects, state.timing.first);
    if (!alone.isEmpty() && involved.size() <= maxRuleObjects) {
        MeshBoxes boxes;
        fitShadows(shown, &boxes);
        for (int row = 0; row < shown.size() && involved.size() <= maxRuleObjects; ++row) {
            const MeshBoxes::Placed &a = boxes.placed[row];
            // A hidden one is in nobody's way, unless it is named.
            if (a.vertices.isEmpty() || !shown[row].visible || involved.contains(row))
                continue;
            for (int other : std::as_const(alone)) {
                const MeshBoxes::Placed &b = boxes.placed[other];
                if (!b.vertices.isEmpty() && a.low.x() <= b.high.x() && a.high.x() >= b.low.x() && a.low.y() <= b.high.y()
                    && a.high.y() >= b.low.y() && a.low.z() <= b.high.z() && a.high.z() >= b.low.z()) {
                    involved << row;
                    break;
                }
            }
        }
    }
    if (involved.size() > maxRuleObjects) {
        for (RuleState &one : work.states)
            one.checked = false;
        return work;
    }
    // The camera sees them as it does in the whole scene.
    for (int row = 0; row < shown.size(); ++row)
        if (shown[row].isCamera())
            involved << row;
    QVector<int> rows(involved.cbegin(), involved.cend());
    std::sort(rows.begin(), rows.end());
    QHash<int, int> placeOf;
    for (int row : std::as_const(rows)) {
        placeOf.insert(row, int(work.objects.size()));
        SceneObject object = shown[row];
        work.visible << object.visible;
        object.tracks.clear();
        object.parent = 0;
        object.collection.clear();
        object.material.texture = {};
        // A hidden one is measured where it is.
        object.visible = true;
        object.withheld = false;
        work.objects << object;
    }
    for (RuleWork::Subject &subject : work.subjects) {
        for (int &row : subject.places)
            row = placeOf.value(row);
        subject.with = placeOf.value(subject.with, -1);
    }
    return work;
}

QVector<RuleState> measure(const RuleWork &work) {
    QVector<RuleState> states = work.states;
    if (work.objects.isEmpty()) {
        for (RuleState &one : states)
            one.ok = one.why.isEmpty();
        return states;
    }
    DescribeOptions options = work.options;
    for (const RuleWork::Subject &subject : work.subjects)
        for (int me : subject.places)
            if (subject.with >= 0)
                options.pairs << qMakePair(std::min(me, subject.with), std::max(me, subject.with));
    const QJsonObject described = describeScene(work.objects, work.timing, work.timing.first, {}, options);
    const QJsonArray objects = described.value("objects").toArray(), overlapping = described.value("relations").toObject().value("overlaps").toArray(),
                     meeting = described.value("relations").toObject().value("touching").toArray();
    // By each of the two, the other and how deep.
    QHash<int, QVector<QPair<int, double>>> overlaps;
    QSet<QPair<int, int>> touching;
    const auto end = [](const QJsonValue &pair, const char *which) {
        return pair.toObject().value(QLatin1String(which)).toObject().value("index").toInt();
    };
    for (const QJsonValue &pair : overlapping) {
        const double depth = pair.toObject().value("depth").toDouble();
        overlaps[end(pair, "a")] << qMakePair(end(pair, "b"), depth);
        overlaps[end(pair, "b")] << qMakePair(end(pair, "a"), depth);
    }
    for (const QJsonValue &pair : meeting)
        touching << qMakePair(end(pair, "a"), end(pair, "b")) << qMakePair(end(pair, "b"), end(pair, "a"));

    const auto entry = [&](int place) { return objects[place].toObject(); };
    const auto edge = [&](int place, const char *which, int axis) {
        return entry(place).value("bounds").toObject().value(QLatin1String(which)).toArray()[axis].toDouble();
    };
    const auto gapAlong = [&](int a, int b, int axis) {
        return std::max(edge(a, "min", axis) - edge(b, "max", axis), edge(b, "min", axis) - edge(a, "max", axis));
    };
    const auto gapBetween = [&](int a, int b) { return std::max({gapAlong(a, b, 0), gapAlong(a, b, 1), gapAlong(a, b, 2)}); };
    // How deep one is in the other, or 0.
    const auto depthIn = [&](int a, int b) {
        for (const auto &[other, depth] : overlaps.value(a))
            if (other == b)
                return depth;
        return 0.0;
    };
    // Why the rule doesn't hold of one of its objects, or empty.
    const auto brokenFor = [&](const Rule &rule, int me, int with, RuleState *found) -> QString {
        if (rule.kind == "place") {
            const double off = (work.objects[me].position - rule.at).length();
            found->now = off;
            return off <= rule.within + 1e-5 ? QString() : "it is " + num(off) + " away from there";
        }
        for (int one : {me, with})
            if (one >= 0 && !entry(one).value("bounds").isObject())
                return work.objects[one].name + " has no shape to measure";
        if (rule.kind == "onFloor") {
            const double bottom = edge(me, "min", 1);
            return entry(me).value("onFloor").toBool() ? QString()
                : bottom > 0                           ? "it floats " + num(bottom) + " above it"
                                                       : "it is sunk " + num(-bottom) + " into it";
        }
        if (rule.kind == "inView") {
            const QString view = entry(me).value("inCameraView").toString();
            return view == "full"   ? QString()
                : view == "partial" ? QString("part of it is out of view")
                : view == "none"    ? QString("it is out of view")
                                    : QString("there is no camera");
        }
        if (rule.kind == "restsOn") {
            for (const QJsonValue &one : entry(me).value("restsOn").toArray())
                if (one.toObject().value("index").toInt() == with)
                    return {};
            if (std::max(gapAlong(me, with, 0), gapAlong(me, with, 2)) > 0)
                return "it isn't over it";
            const double above = edge(me, "min", 1) - edge(with, "max", 1);
            return above > 0                ? "it floats " + num(above) + " above it"
                : depthIn(me, with) > 0 ? "it is " + num(depthIn(me, with)) + " into it"
                                            : QString("it doesn't stand on it");
        }
        if (rule.kind == "touches") {
            if (touching.contains(qMakePair(me, with)))
                return {};
            if (depthIn(me, with) > 0)
                return "it is " + num(depthIn(me, with)) + " into it";
            const double gap = gapBetween(me, with);
            return gap > 0 ? "it is " + num(gap) + " away" : QString("it is near it but doesn't touch");
        }
        if (rule.kind == "apart") {
            for (const auto &[other, depth] : overlaps.value(me))
                if (with >= 0 ? other == with : work.visible[other])
                    return "it is " + num(depth) + " into " + work.objects[other].name;
            return {};
        }
        const int axis = int(axes.indexOf(rule.axis));
        const double now = rule.kind == "size" ? edge(me, "max", axis) - edge(me, "min", axis)
            : rule.kind == "top"               ? edge(me, "max", 1)
            : axis >= 0                        ? gapAlong(me, with, axis)
                                               : gapBetween(me, with);
        found->now = now;
        return holds(rule, now) ? QString() : "it is " + num(now);
    };
    for (int i = 0; i < work.rules.size(); ++i) {
        const Rule &rule = work.rules[i];
        RuleState &found = states[i];
        for (int me : work.subjects[i].places) {
            if (!found.why.isEmpty())
                break;
            found.why = brokenFor(rule, me, work.subjects[i].with, &found);
            if (!found.why.isEmpty() && !rule.collection.isEmpty())
                found.why = work.objects[me].name + ": " + found.why;
        }
        found.ok = found.why.isEmpty();
    }
    return states;
}
} // namespace

std::function<QVector<RuleState>()> ruleCheck(const SceneState &state) {
    return [work = gather(state)] { return measure(work); };
}

QVector<RuleState> checkRules(const SceneState &state) { return measure(gather(state)); }

QVector3D rulePlace(const SceneState &state, int row) { return shownScene(state.objects, state.timing.first)[row].position; }

QString ruleText(const Rule &rule, const SceneState &state) {
    const auto name = [&](const QString &key) {
        for (const SceneObject &object : state.objects)
            if (object.key == key)
                return object.name;
        return "(gone #" + key + ")";
    };
    const bool many = !rule.collection.isEmpty();
    if (rule.kind == "accept") {
        const QString what = rule.what == "all" ? QString("what is said") : "\"" + rule.what + "\"";
        const QString of = many ? "everything in " + collectionPath(state.collections, rule.collection)
            : rule.object.isEmpty() ? QString("the scene") : name(rule.object);
        return QString("Accepted: %1 of %2%3, %4 case%5")
            .arg(what, of, rule.with.isEmpty() ? QString() : " with " + name(rule.with)).arg(rule.cases.size()).arg(rule.cases.size() == 1 ? "" : "s");
    }
    const QString it = !many ? name(rule.object)
        : collectionRow(state.collections, rule.collection) < 0 ? "Everything in (gone #" + rule.collection + ")"
                                                                : "Everything in " + collectionPath(state.collections, rule.collection);
    const QString with = rule.with.isEmpty() ? QString() : name(rule.with);
    if (rule.kind == "restsOn")
        return it + " rests on " + with;
    if (rule.kind == "onFloor")
        return it + " is on the floor";
    if (rule.kind == "touches")
        return it + " touches " + with;
    if (rule.kind == "apart")
        return it + " doesn't overlap " + (with.isEmpty() ? QString("anything") : with);
    if (rule.kind == "size")
        return QString("%1 is %2 along %3").arg(it, amountText(rule), rule.axis);
    if (rule.kind == "top")
        return QString("The top of %1 is at %2").arg(it, amountText(rule));
    if (rule.kind == "gap")
        return QString("%1 is %2 from %3%4").arg(it, amountText(rule), with, rule.axis.isEmpty() ? QString() : " along " + rule.axis);
    if (rule.kind == "place")
        return QString("%1 stays at %2 %3 %4").arg(it, num(rule.at.x()), num(rule.at.y()), num(rule.at.z()));
    return it + " is in the camera's view";
}

QJsonArray rulesReport(const SceneState &state) {
    const QVector<RuleState> states = checkRules(state);
    QJsonArray list;
    for (int i = 0; i < state.rules.size(); ++i) {
        const Rule &rule = state.rules[i];
        QJsonObject one{{"id", rule.key}, {"rule", rule.kind}, {"says", ruleText(rule, state)},
                        {"ok", states[i].checked ? QJsonValue(states[i].ok) : QJsonValue()}, {"must", rule.must}};
        if (!states[i].why.isEmpty())
            one.insert("why", states[i].why);
        if (!rule.note.isEmpty())
            one.insert("note", rule.note);
        list << one;
    }
    return list;
}

QJsonArray newlyBroken(const QJsonArray &before, const QJsonArray &after) {
    QSet<QString> was;
    for (const QJsonValue &one : before)
        if (one.toObject().value("ok") == QJsonValue(false))
            was << one.toObject().value("id").toString();
    QJsonArray list;
    for (const QJsonValue &one : after)
        if (one.toObject().value("ok") == QJsonValue(false) && !was.contains(one.toObject().value("id").toString()))
            list << one;
    return list;
}

QStringList rulesText(const QJsonArray &report, bool all) {
    QStringList lines;
    for (const QJsonValue &value : report) {
        const QJsonObject one = value.toObject();
        const bool broken = one.value("ok") == QJsonValue(false), unchecked = one.value("ok").isNull();
        if (!all && !broken && !unchecked)
            continue;
        QString line = QString("%1rule #%2: %3").arg(broken ? "! " : "  ", one.value("id").toString(), one.value("says").toString());
        if (broken)
            line += ", but " + one.value("why").toString();
        else
            line += unchecked ? QString("  not checked, as too many objects are in it") : QString("  kept");
        if (one.value("must").toBool())
            line += "  (must)";
        if (one.contains("note"))
            line += "  (" + one.value("note").toString() + ")";
        lines << line;
    }
    return lines;
}
