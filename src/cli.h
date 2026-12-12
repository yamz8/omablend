#pragma once

#include <QStringList>

// The command line, after Hype's src/cli.cpp: `omablend [open] [scene]` opens
// the window, and check, export, import, skill, help, --help, and --version run
// without a display, for scripts and agents.

// Whether these arguments (the program's name left out) open the window.
// Decided before QGuiApplication exists, since everything else must run with
// no display at all.
bool wantsWindow(const QStringList &arguments);

// The scene the window opens on, or empty, for arguments that want a window.
QString sceneArgument(const QStringList &arguments);

// Runs a display-free command, with the program's name first, and returns
// the exit code: 0 when it worked, 1 when it didn't, with errors on stderr.
int runCli(const QStringList &arguments);
