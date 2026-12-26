#pragma once

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

#include "backend.h"
#include "motionmeasure.h"
#include "rules.h"

// What an animator would see wrong in an animation, for `omablend describe
// --motion`: feet that slide, things that jump, that go into each other or hang
// just over the ground, joints that lose their room, loops that don't close;
// and in short what moves and what touches what. It is measured by
// motionmeasure.h and judged in motionfaults.cpp.
//
// The kinds of fault, as a rule of kind "accept" names them:
//   slides   what stands goes over what it stands on, or a wheel doesn't roll
//   jumps    a place, a turn or a size is another from one frame to the next
//   jerks    a move stops dead at a key and goes on, turns sharply or trembles
//   into     two things, or two parts of one body, go into each other
//   hovers   it stands a little over what it should stand on
//   bends    a joint loses its room, or skin is stretched
//   loops    the end doesn't meet the beginning
//   focus    what the camera looks at is out of focus (see motionlens.h)
QStringList motionKinds();
// And the word for all of them.
inline const QString everyMotion = QStringLiteral("motion");

struct MotionOptions {
    int first = 1, last = 120;
    QVector<int> only; // The rows told of, all of them when empty.
    // Whether the end is to meet the beginning, whatever it looks like.
    bool loop = false;
    double work = motion::mostWork;
    Rules rules;
};

QJsonObject motionReport(const QVector<SceneObject> &stored, const Timing &timing, const MotionOptions &options, const QString &file);
QString motionText(const QJsonObject &report);

// The faults a rule of kind "accept" about motion is to hold, by their keys:
// those that are about one of these rows, or all of the scene's when empty.
QMap<QString, double> motionCases(const Rule &rule, const QJsonObject &report, const QVector<int> &rows, const QVector<SceneObject> &stored);
