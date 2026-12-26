#pragma once

#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include "scenediff.h"

// Two versions of one scene brought together, given the one both began as:
// what only one of them changed is as that one has it, field by field, so an
// object one of them moved and the other coloured is both. Everything is
// matched by its lasting id.
//
// "Mine" is the scene that takes, "theirs" the one it takes from (see
// variants.h). What both changed, each its own way, is a conflict: mine
// stays, or with `preferTheirs` theirs is taken, and either way it is told.

struct MergeOptions {
    bool preferTheirs = false;
    // The lasting ids of the objects to take, with the collections they are
    // in and the rules that are only about them; all there is when empty.
    QSet<QString> only;
    // Theirs as it was when it was last taken from, if it was: where mine is
    // still as that take left it, it isn't a change of mine's.
    const SceneState *taken = nullptr;
};

struct MergeConflict {
    QString id, name;  // The object, collection or rule; no id for the scene itself.
    QString field;     // "position", "mesh", "removed", "width", ...
    bool operator==(const MergeConflict &o) const { return id == o.id && field == o.field; }
};

struct MergeResult {
    // In mine's order, what theirs added after it. The objects' running
    // numbers are 1 and up in that order, their parents' among them.
    SceneState scene;
    QVector<MergeConflict> conflicts;
    // Those whose keys are now some of the one and some of the other, so that what
    // they were before they were put on the ground is known no more.
    QVector<MergeConflict> ungrounded;
};
MergeResult mergeScenes(const SceneState &base, const SceneState &mine, const SceneState &theirs, const MergeOptions &options = {});

// "Chair: position, colour; Lamp: removed", at most this many of them.
QString conflictsText(const QVector<MergeConflict> &conflicts, int most = 12);
