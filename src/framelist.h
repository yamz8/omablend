#pragma once

#include <QList>
#include <QString>
#include <QStringList>

// The frames named on a command line, as render and describe take them.

QStringList withFramesValue(const QStringList &arguments);
QList<int> parseFrames(const QString &text);
QString framesText(const QList<int> &frames);
