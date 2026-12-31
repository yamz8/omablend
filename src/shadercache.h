#pragma once

#include <QByteArray>
#include <QString>

// Qt keeps the shaders it has made in one file for each app, and a process that
// draws waits its turn for it, asking less and less often the longer it waits.
// With several renders at once, as when agents work side by side, some waited until
// they gave up. So one process at a time uses the file, and any other makes its
// own shaders, which takes a fraction of a second.
//
// Qt never forgets a shader, and reads and writes the whole file for every process,
// which for one picture is most of the time once some versions of the app have
// left theirs there: six seconds with 20 MB, under one with what a scene needs. So
// the file is begun again when the app's shaders or Qt are others than it was
// made with, and when it has grown large over many runs.

// Call before anything is drawn. Whether this process has the file, until it ends.
bool claimShaderCache();

// Begins the shader files in this folder again if they are no longer worth reading.
// made says what the shaders are made from. A scene that needs a large file by itself
// has it: one that was filled within a few runs is let grow. Whether they were removed.
// Only for the process that has claimed them.
bool freshenShaders(const QString &folder, const QByteArray &made, qint64 limit = 3 << 20);
