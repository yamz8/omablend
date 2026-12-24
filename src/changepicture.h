#pragma once

#include <QImage>
#include <QJsonObject>
#include <QRectF>
#include <QSize>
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
    // Whether it was only given another look: it is where it was, as it was.
    bool looksOnly = false;
};
// What diffScenes() says changed between the two, as they show now.
QVector<ChangeMark> changeMarks(const QJsonObject &diff, const QVector<SceneObject> &before, const QVector<SceneObject> &after);

// Fewer marks: those of things that belong together, by a parent they hang from
// or a collection they are in, and changed alike as one, round all of them.
QVector<ChangeMark> marksTogether(const QJsonObject &diff, const QVector<ChangeMark> &marks, const Backend &before, const Backend &after);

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
// under its caption, all at one scale and seen from the same places. What its
// diff says it added, moved or reshaped is outlined, things that belong
// together as one; what only looks different is left for the picture to show.
// False with *error set.
struct SceneVersion {
    Backend *scene;
    QString caption;
    QJsonObject diff; // Empty for the one the others are versions of.
};
// A tile is this size, its caption strip included.
constexpr int changeTile = 384;
struct VersionsLook {
    QStringList views{"persp"};
    QSize tile{changeTile, changeTile};
    bool outlines = true;
};
bool drawVersions(const QVector<SceneVersion> &versions, const QString &path, QString *error, const VersionsLook &look);

// Draws the change to a PNG: the three-quarter view, front, top, and the
// camera's where both have one, or the views named. With a camera, by its
// lasting id, or a region (see pictureregion.h), only what it sees, or that
// part of it, and larger. False with *error set.
struct ChangeLook {
    QStringList views;
    QString camera;
    QRectF region{0, 0, 1, 1};
};
bool drawChange(Backend *before, Backend *after, const QJsonObject &diff, const QString &path, QString *error, const ChangeLook &look = {});
