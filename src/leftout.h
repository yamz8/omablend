#pragma once

#include <QStringList>
#include <QVector>

#include "backend.h"

// What the exports share in saying what a file can't hold.

// '"Cup", "Plate" and 3 more'
QString namedShort(const QStringList &names);

// The objects a Boolean cuts by, or in, something that moves: a file holds one
// shape for each, the one it has at rest.
QStringList cutWhileMoving(const QVector<SceneObject> &objects);
