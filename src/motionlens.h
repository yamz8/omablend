#pragma once

#include <QJsonArray>
#include <QString>
#include <QVector>

#include "backend.h"

// What a camera's lens does over a stretch of frames, for `omablend describe
// --motion`: how its zoom, focus and blur go, zooms and focuses that are another
// from one frame to the next, and a focus that leaves what is looked at.
//
// A focus is put on one thing after another on purpose, and a shot may begin or
// end out of focus. So it is wrong only where nothing the camera aims at, or has
// had in its middle, is sharp for longer than a moment, and only when the focus
// hasn't gone to something else that is seen.
struct LensFault {
    int row = -1; // The camera's.
    QString kind, code;
    int from = 0, to = 0, worst = 0;
    double amount = 0, weight = 0;
    QString text, mend;
};
struct LensSeen {
    QJsonArray moves; // An entry a camera whose lens changes, {"index", "name", "id", "fov": {...}, ...}.
    QVector<LensFault> faults;
    int every = 1; // One in so many frames was looked at for what is sharp.
};
LensSeen lensSeen(const QVector<SceneObject> &stored, int first, int last, int fps);
