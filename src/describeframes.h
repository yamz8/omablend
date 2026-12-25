#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QVector>

#include "describe.h"

// What happens in a scene over a stretch of frames, for `omablend describe
// --frames`: what describeScene() says of each, summed up as where every thing
// that moves goes, and in which frames which of them touch, overlap or hang free.

// The most frames looked at in one go.
constexpr int describeMostFrames = 2000;

// frames are in order and at least one; only are the rows told of, all that
// move when empty. "frames" in the result has where those are at each.
QJsonObject describeFrames(const QVector<SceneObject> &stored, const Timing &timing, const QList<int> &frames, const QString &file,
                           const DescribeOptions &options, const QVector<int> &only);
QString framesReportText(const QJsonObject &report);
