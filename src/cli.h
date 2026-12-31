#pragma once

#include <QStringList>

class QCommandLineParser;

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

// The error on stderr, and {"ok":false,"error":...} on stdout when --json was
// given. Exit code 1, as every other failure is. The words are the same in both.
int commandFailed(const QStringList &arguments, const QString &message);

// Parses as QCommandLineParser::process does, but a bad option is reported
// through commandFailed instead of the process exiting before --json can be
// honoured. --help and --version still exit. False means *failed is the exit code.
bool takeCommandArguments(QCommandLineParser &parser, const QStringList &arguments, int *failed);
