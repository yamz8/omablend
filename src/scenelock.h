#pragma once

#include <QLockFile>
#include <QString>

// Where Omablend's running programs meet over one scene: a folder only this
// user can read, under XDG_RUNTIME_DIR (or the temp folder where there is
// none), with a lock and a socket per scene, named by a hash of the scene's
// real path so every way of naming a file finds the same ones. Where that
// folder's own path is too long for a socket, a short one in /tmp stands in.

// The folder, made if it isn't there; empty when it can't be made, or
// belongs to someone else.
QString sceneRuntimeFolder();
// The file in it for a scene, with this ending ("lock", "sock"); empty
// without a folder. The scene needn't exist yet.
QString sceneRuntimeFile(const QString &scenePath, const QString &ending);

// Held from reading a scene to writing it back, so two edits made at once
// happen one after the other and neither is lost. It is never kept while
// waiting on a person or on another program. A lock left by a program that
// died is taken over. Where there is no folder to lock in, it counts as
// held: a scene can always be saved.
class SceneLock {
public:
    explicit SceneLock(const QString &scenePath, int waitMilliseconds);
    bool held() const { return m_held; }

private:
    QLockFile m_file;
    bool m_held = false;
};
