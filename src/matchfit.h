#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <vector>

#include "match.h"
#include "matchview.h"

class Backend;

// Fitting a scene to pictures: `omablend match --fit`.
//
// What may change is told as a batch of `edit`'s operations in which some of
// the numbers are open: {"fit": [least, most]}, or {"fit": 0.5} for so much to
// either side of what it is. So whatever an operation can set can be fitted (a
// camera, a sun's turn, where a mug stands, a lathe's points, a recipe's
// inputs), what an operation sees to is seen to all along (`restOn`, a parent's
// children, a formula), and what comes of it is a batch like any other.
//
// The numbers are found by least squares over the distances from the scene's
// edges to the picture's (match.h), each edge counting for less the farther off
// it is, so that what the picture has and the scene hasn't, or the other way
// round, pulls little. How the edges move with each number is seen by changing
// it a little and following them (matchscene.h). Between steps every edge is
// looked for anew, from far off at first and then nearer.
namespace Match {

// One open number.
struct OpenNumber {
    QString name;
    int op = 0;
    double least = 0, most = 0, start = 0;
};

// A place of the scene that somebody has seen in the picture: an operation only
// a fit has, {"op": "pin", "object": "Desk", "point": [1, 1, 1], "at": [620, 300]}.
// From a camera that is far off, the edges of a crowded picture lead anywhere;
// four or five pins lead there at once. They only say where to begin, so a few
// pixels don't matter: where it ends is told by the edges.
struct Pin {
    int op = 0;
    QJsonValue object; // Undefined for a point of the scene.
    QString part;      // Of a blend, or empty for all of the object.
    QVector3D point;   // Of the object's or the part's own box, -1 to 1 along each of its axes.
    double x = 0, y = 0;
    QString view;      // The picture, where there are several.
    QString who, text;
};

// A batch with open numbers in it.
class OpenOps {
public:
    // Reads the batch against the scene it is for. False with *error a sentence
    // and *failedAt the operation's place, or -1.
    bool read(const QJsonArray &ops, const Backend &scene, QString *error, int *failedAt);
    const QVector<OpenNumber> &numbers() const { return m_numbers; }
    const QVector<Pin> &pins() const { return m_pins; }
    // The batch with these numbers in place.
    QJsonArray with(const QVector<double> &values) const;

private:
    QJsonArray m_ops; // Each open number is {"open": its place, "times": n, "plus": n}.
    QVector<OpenNumber> m_numbers;
    QVector<Pin> m_pins;
};

struct FittedNumber {
    enum State {
        Found,
        AtBound,    // It would go farther, were it let.
        Unsure,     // The picture hardly tells, or tells it only together with others.
        Doubtful,   // Little of what it changes is found.
        Unmatched,  // What it changes isn't found in the picture.
        Forming,    // The same where all of it is still taking shape: the best so far.
    };
    QString name;
    double was = 0, now = 0;
    double giveOrTake = 0; // Two standard errors, as far as the edges tell.
    State state = Found;
    QStringList with;      // The numbers it can't be told apart from.
};

struct FittedPin {
    QString text;
    double off = 0; // Pixels, in the end.
};

struct Fitted {
    QVector<FittedNumber> numbers;
    QVector<FittedPin> pins;
    QJsonArray ops;
    // Each view before and after.
    QVector<ViewMatch> before, after;
    double foundBefore = 0, foundAfter = 0; // Of all edges, those on the picture's.
    double byChance = 0;
    bool matches = false; // Whether most of it lies on the picture, and more than chance has it.
    bool better = false;  // Than it was.
    // Whether it only covers what the pictures show, with few of its edges just
    // where they are to be: a form that is laid out and still to be worked on.
    bool forming = false;
    double covered = 0; // How much of what either covers both do, if the pictures tell.
    QStringList astray;   // The objects that don't, though,
    QStringList doubtful; // and those of which only a part is found.
    // How far the lens of each picture bends it, in pixels at its corners, outward
    // above 0. The scene's camera has no such lens.
    QVector<double> bent;
    int rounds = 0, starts = 0;
    bool early = false; // Whether it had done all it may before it was through.
};

// False with *error a sentence, and *failedAt the operation it is about, or -1.
// A picture whose plain rim the scene has things behind is no longer taken for
// one of things on nothing. After some seconds `tell` is told now and then how
// it goes. `effort` is how much work it may do, 1 being the usual.
bool fit(const Backend &backend, double frame, const QJsonArray &ops, std::vector<Sight> &sights, Fitted *fitted, QString *error, int *failedAt,
         const std::function<void(const QString &)> &tell = {}, double effort = 1);

QString stateName(FittedNumber::State state);
QJsonObject toJson(const Fitted &fitted);
QStringList toText(const Fitted &fitted);

} // namespace Match
