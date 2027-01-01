#pragma once

#include <QStringList>
#include <QVector>

#include "backend.h"

// What the exports share in saying what a file can't hold.

// '"Cup", "Plate" and 3 more'
QString namedShort(const QStringList &names);

// The objects a Boolean cuts by, or in, something that moves, and those a
// recipe makes of numbers that change: a file holds one shape for each, the
// one it has at rest.
QStringList cutWhileMoving(const QVector<SceneObject> &objects);
QVector<int> rowsCutWhileMoving(const QVector<SceneObject> &objects);
// Those of which nothing is to be seen at rest, by name.
QStringList emptyAtRest(const QVector<SceneObject> &objects);

// Whether something of an object besides where it is changes over time: by keys
// on the channel, or by a formula that has a moving thing or the frame in it.
// animated is the object's entry of animatedRows() (see shownscene.h).
bool changesOverTime(const SceneObject &object, Channel channel, bool animated);

// What an .obj or a .stl lacks of a scene, a sentence for each kind of thing.
// Both hold shapes as they are at rest, and an .obj their materials.
QStringList objLeftOut(const QVector<SceneObject> &objects);
QStringList stlLeftOut(const QVector<SceneObject> &objects);
