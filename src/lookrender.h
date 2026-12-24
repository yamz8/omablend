#pragma once

#include <QImage>
#include <QString>
#include <QVector>

#include "look.h"

class Backend;

// Draws the scene as it shows now in each of these views, one after another
// in one offscreen window (see offscreenrender.h), each picture of its
// view's area's size, for `omablend look` and for the pictures of a change.
// Returns none with *error set when there is no GPU or it failed.
QVector<QImage> drawLookViews(Backend *backend, const QVector<LookView> &views, QString *error);
