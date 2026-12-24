#pragma once

#include <QJsonObject>
#include <QVector>

#include "backend.h"

// What is different between two scenes, in words a person reads and numbers
// an agent checks. `omablend diff` says it of two files, and `omablend edit`
// of the scene before its operations and after.
struct SceneState {
    QVector<SceneObject> objects;
    RenderSettings render;
    Timing timing;
    Collections collections;
    Rules rules;

    static SceneState of(const Backend &backend) {
        return {backend.storedObjects(), backend.renderSettings(), backend.timing(), backend.collections(), backend.rules()};
    }
};

// What touches what is worked out pair by pair, for the objects moved or
// reshaped and what is near them. What moved as one keeps what it touches in
// itself and isn't looked at again, so moving a house costs what moving its
// walls would. With more pairs than this near each other the ones that matter
// most are compared, and `contacts` says how many weren't.
constexpr qsizetype maxComparedPairs = 6000;

// Objects are matched by their lasting ids, so a renamed one is the same.
//
// {
//   "same": false,
//   "summary": "moved 3, recoloured 1, 1 contact broken",
//   "added": [{"index", "name", "id"}],      (index: in the second scene)
//   "removed": [{"index", "name", "id"}],    (index: in the first)
//   "changed": [{"index", "name", "id", "how": ["moved"],
//                "fields": {"position": {"from": [..], "to": [..]},
//                           "keys": {"from": 5, "to": 6, "channels": [{"channel": "position",
//                               "moved": [{"first": 88, "last": 144, "by": 12, "keys": 5}],
//                               "added": [60], "removed": [..], "changed": [..]}]}}}],
//   "scene": {"width": {"from": 1920, "to": 1280}},
//   "collections": {"added": ["House"], "removed": [], "changed": []},
//   "contacts": {"broken": [{"a": {..}, "b": {..}}], "made": [..],
//                "overlapsMade": [{"a", "b", "depth"}], "overlapsGone": [..], "notCompared": 0},
//   "rules": {"broken": [..], "stillBroken": 0, "keptAgain": [..], "added": [..], "removed": [..]}
// }
//
// Rules are as rulesReport() lists them; broken ones are those the change
// broke, or that came with it and don't hold.
//
// Of an animation, moved is each run of keys that went as far, by the frames
// they were at; added, removed and changed (another value or ease) are frames.
//
// Contacts are those of the first frame, between objects that are in both
// scenes and visible in both.
//
// Not `measured`, it only compares what is stored: contacts are null and no
// rule is checked, which is quick however many objects there are.
QJsonObject diffScenes(const SceneState &before, const SceneState &after, bool measured = true);

// Of a diff, what an edit's result carries: its summary, contacts and rules.
// The rest says again, object by object, what the operations asked for.
QJsonObject diffShort(const QJsonObject &diff);

// The rules that must hold and that the change broke, as a sentence that
// refuses it; or empty.
QString refusedByRules(const QJsonObject &diff);

// The summary and a line for each change, at most this many.
QString diffText(const QJsonObject &diff, int most = 40);
