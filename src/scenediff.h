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

    static SceneState of(const Backend &backend) {
        return {backend.storedObjects(), backend.renderSettings(), backend.timing(), backend.collections()};
    }
};

// With more objects moved or reshaped than the first, or more near them than
// the second, what touches what isn't compared, as it is worked out pair by
// pair; `contacts` is then null.
constexpr int maxContactObjects = 200;
constexpr int maxNearObjects = 1000;

// Objects are matched by their lasting ids, so a renamed one is the same.
//
// {
//   "same": false,
//   "summary": "moved 3, recoloured 1, 1 contact broken",
//   "added": [{"index", "name", "id"}],      (index: in the second scene)
//   "removed": [{"index", "name", "id"}],    (index: in the first)
//   "changed": [{"index", "name", "id", "how": ["moved"],
//                "fields": {"position": {"from": [..], "to": [..]}}}],
//   "scene": {"width": {"from": 1920, "to": 1280}},
//   "collections": {"added": ["House"], "removed": [], "changed": []},
//   "contacts": {"broken": [{"a": {..}, "b": {..}}], "made": [..],
//                "overlapsMade": [{"a", "b", "depth"}], "overlapsGone": [..]}
// }
//
// Contacts are those of the first frame, between objects that are in both
// scenes and visible in both.
QJsonObject diffScenes(const SceneState &before, const SceneState &after);

// Of a diff, what an edit's result carries: its summary and contacts. The
// rest says again, object by object, what the operations asked for.
QJsonObject diffShort(const QJsonObject &diff);

// The summary and a line for each change, at most this many.
QString diffText(const QJsonObject &diff, int most = 40);
