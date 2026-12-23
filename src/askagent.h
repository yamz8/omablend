#pragma once

#include <QString>

class Backend;

// Hands a request to the person's Omarchy agent, as the window's / key does:
// omarchy-agent-prompt opens whichever agent they chose, with what they
// typed, the scene's path and what they had selected. The agent then works
// through the command line, and its edits appear in the window (see
// livesession.h).
QString agentPrompt(const Backend &backend, const QString &request);
// False where Omarchy's launcher isn't installed or doesn't start.
bool startAgent(const Backend &backend, const QString &request);
