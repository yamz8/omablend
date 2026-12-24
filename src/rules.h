#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>
#include <optional>

#include <functional>

struct SceneState;

// A promise the scene keeps: "the cup rests on the tray", "the seat is 45 cm
// high". It is saved with the scene and checked after every change, whoever
// makes it. A rule changes nothing by itself: it says when it is broken, and
// one that `must` hold has `omablend edit` refuse a batch that breaks it.
//
// The kinds, each about an object, or about every object in a collection:
//   restsOn   it stands on `with`
//   onFloor   its lowest point is at y = 0
//   touches   it touches `with`
//   apart     it overlaps nothing, or not `with` when one is given
//   size      its size along `axis` is `is`, or from `min` to `max`
//   top       its highest point is at `is`, or from `min` to `max`
//   gap       the space between its box and that of `with`, along `axis` or
//             where they are farthest apart
//   place     it is at `at`
//   inView    the camera renders come from sees all of it
//   accept    what describe says of it, or of the whole scene, is meant: it is
//             kept with how far off each thing was, and is told again only
//             when that changes. It promises nothing, so it never breaks.
// All are of the first frame, in scene units.
struct Rule {
    static constexpr double defaultWithin = 0.005;

    // Its lasting id, as an object has one.
    QString key;
    QString kind;
    // The lasting ids of the object, or of the collection, and of the other
    // object. One that isn't in the scene any more breaks the rule rather
    // than ends it: a promise isn't kept by throwing away the cup.
    QString object, collection, with;
    QString axis;
    std::optional<double> is, min, max;
    double within = defaultWithin;
    QVector3D at;
    // Of accept: a kind describe tells of, or "all", and each case it has, by
    // Finding::key (describeremarks.h), with its amount.
    QString what;
    QMap<QString, double> cases;
    bool must = false;
    // Why it is there, in the words of who made it.
    QString note;
    // Fields of its entry in the file that Omablend doesn't know.
    QJsonObject extra;

    bool operator==(const Rule &o) const {
        return key == o.key && kind == o.kind && object == o.object && collection == o.collection && with == o.with && axis == o.axis
            && is == o.is && min == o.min && max == o.max && within == o.within && at == o.at && must == o.must && note == o.note && extra == o.extra
            && what == o.what && cases == o.cases;
    }
    bool operator!=(const Rule &o) const { return !(*this == o); }
};
using Rules = QVector<Rule>;

QStringList ruleKinds();
// What is wrong with a rule's fields together, as a sentence, or empty; the
// field that is wrong in field when given.
QString ruleProblem(const Rule &rule, QString *field = nullptr);

QJsonArray rulesToJson(const Rules &rules);
// False with the rule's number, from 1, and the field that is wrong.
bool rulesFromJson(const QJsonValue &value, Rules *rules, int *number, QString *field);

struct RuleState {
    bool ok = true;
    // False when too many objects would have to be measured to tell.
    bool checked = true;
    // Why it is broken: "it floats 0.03 above it".
    QString why;
    // What was measured, for a kind that has an amount.
    std::optional<double> now;
};

// More objects than this are not measured for one check of the rules.
constexpr int maxRuleObjects = 1000;

// The state of each of the scene's rules, in their order.
QVector<RuleState> checkRules(const SceneState &state);

// The same in two parts. This one gathers what the rules are about, which is
// quick; the function it returns measures it, which may not be, and which
// holds copies of its own and so can be called on any thread.
std::function<QVector<RuleState>()> ruleCheck(const SceneState &state);

// Where an object is when a rule about its place is checked: in the first
// frame, wherever its keys or its parent's have it.
QVector3D rulePlace(const SceneState &state, int row);

// "Cup rests on Tray".
QString ruleText(const Rule &rule, const SceneState &state);

// Every rule as describe, check and edit's result list it:
// {"id", "rule", "says", "ok", "why", "must", "note"}, ok null when unchecked.
QJsonArray rulesReport(const SceneState &state);
// Those of the second that are broken and were not, or were not there, in the first.
QJsonArray newlyBroken(const QJsonArray &before, const QJsonArray &after);
// A line for each that is broken or couldn't be checked, or with all, for each.
QStringList rulesText(const QJsonArray &report, bool all);
