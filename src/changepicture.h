#pragma once

#include <QImage>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>

#include "look.h"

class Backend;
struct SceneObject;

// A change as a picture: the scene before on the left and after on the
// right, a row for each view, the same view on both sides and framed on what
// changed. What was added is outlined in green on the right, what was removed
// in red on the left, and anything else that changed in amber on both, its
// old place dashed on the right when it is another.

struct ChangeMark {
    enum How { Added, Removed, Changed };
    QString name;
    How how = Changed;
    // Where it is in each; empty where it isn't.
    LookBox before, after;
};
// What diffScenes() says changed between the two, as they show now.
QVector<ChangeMark> changeMarks(const QJsonObject &diff, const QVector<SceneObject> &before, const QVector<SceneObject> &after);

// The same for the window to list and outline: the first `most` of them, each
// {"key", "name", "how": "added" | "removed" | "changed", "deeds": ["moved"],
// "moved": whether its box is elsewhere, "old", "now": {"center", "size"}},
// key being its lasting id.
QVariantList changeItems(const QJsonObject &diff, const QVector<SceneObject> &before, const QVector<SceneObject> &after, int most);

// What the views are framed on: the marks with some of what is around them,
// or without any, both scenes whole.
LookBox changeBounds(const QVector<ChangeMark> &marks, const LookBox &scenes);

// The two columns as composeLookSheet() drew them put side by side under a
// line that says which is which and what changed, the marks outlined.
// `rows` are the pictures' places in a column, one per view; the views are
// each side's own, as the camera may have moved.
constexpr int changeHeader = 28;
QImage composeChange(const QImage &before, const QImage &after, const QVector<LookView> &viewsBefore,
                     const QVector<LookView> &viewsAfter, const QVector<QRect> &rows, const QVector<ChangeMark> &marks, const QString &summary);

// Several versions of one scene side by side, up to four in a row, each
// under its caption, all at one scale and seen from the same places, with
// what its diff says it changed outlined. False with *error set.
struct SceneVersion {
    Backend *scene;
    QString caption;
    QJsonObject diff; // Empty for the one the others are versions of.
};
bool drawVersions(const QVector<SceneVersion> &versions, const QString &path, QString *error, const QStringList &views);

// Draws the change to a PNG: the three-quarter view, front, top, and the
// camera's where both have one, or the views named. False with *error set.
bool drawChange(Backend *before, Backend *after, const QJsonObject &diff, const QString &path, QString *error, QStringList views = {});
