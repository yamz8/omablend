#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QVector>
#include <optional>

#include "rules.h"

// What a description says that may be a mistake, and what the scene is made
// of, so that a scene of hundreds of objects can be read in a few lines. All
// of it is worked out from the description describeScene() makes, so the short
// reading and the long one never disagree.

// One thing the description says of an object, or of two, that a person or an
// agent may have meant or not. The kinds:
//   floats    nothing is under it where it is lowest
//   sunk      its lowest point is inside what is under it
//   short     a small gap between its top and what is above
//   pokes     its top is a little inside what is above
//   overlaps  the two pass into each other
//   warnings  what the description warns of, told apart by code
struct Finding {
    QString kind;
    QString code; // Of a warning.
    // Places in the scene's list; b is -1 for the floor or for nothing.
    int a = -1, b = -1;
    // How far, in scene units; 0 for a warning.
    double amount = 0;
    // The two by lasting id, which name it in the file for good.
    QString key;
    // The whole sentence.
    QString text;
    // Nothing the scene stands on holds it up: it touches nothing, or only
    // things that touch nothing either.
    bool loose = false;
    // How likely it is a mistake, 0 to 100.
    double weight = 0;
    bool accepted = false;
    // Accepted as an overlap, which this is told another way: one case, and
    // counted and listed as one.
    bool retold = false;
    // What it was when it was accepted, when it has changed since.
    std::optional<double> was;
};

// Findings that say the same of things that are alike, told once.
struct Remark {
    QString kind, text;
    double weight = 0;
    QVector<int> findings; // The one told of first.
};

// Things that move in one piece or are named as one: a parent with its
// children, a collection, or objects numbered alike.
struct Thing {
    QString name;
    // How it is asked for: "--collection Bookshelf", "--tree 83".
    QString ask;
    QVector<int> rows;
};

struct SceneReading {
    QVector<Finding> findings;
    // The likeliest mistake first.
    QVector<Remark> remarks;
    QVector<Thing> things;
};

// The kinds a finding can be of, and those `--list` takes besides.
QStringList findingKinds();
QStringList listKinds();

// A remark at or over this is worth a look; the rest are likely meant.
constexpr double worthALook = 40;

// Rules of kind "accept" quieten what they accept. scope, when not empty, is
// the only rows looked at; what holds what up is still judged by the whole
// scene, which the description must therefore be of.
SceneReading readScene(const QJsonObject &description, const Rules &rules = {}, const QVector<int> &scope = {});

// The accepted ones, each as its kind and the places it is about ("overlaps 3
// 7"), or a warning's message.
QSet<QString> quietOf(const SceneReading &reading);

// How many cases the rules quieten, each once however many ways it is told.
int acceptedCases(const SceneReading &reading);

// The findings a rule of kind "accept" is to hold, as Rule::cases keeps them:
// those of its object with all under it, of its collection, or of the scene.
QMap<QString, double> casesFor(const Rule &rule, const QJsonObject &description, const QSet<int> &rows);

// The description with only these rows in its lists of objects and relations.
QJsonObject onlyRows(QJsonObject description, const QVector<int> &rows);

// The scene in a few dozen lines at most, however large it is.
QString briefText(const QJsonObject &description, const SceneReading &reading, const QVector<int> &scope = {});
// Every line of one of listKinds().
QString listText(const QString &kind, const QJsonObject &description, const SceneReading &reading);
// The reading as the "reading" of `describe --json`.
QJsonObject readingJson(const QJsonObject &description, const SceneReading &reading);
