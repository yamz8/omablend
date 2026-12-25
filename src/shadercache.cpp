#include "shadercache.h"

#include <QDir>
#include <QLockFile>
#include <QStandardPaths>
#include <memory>

bool claimShaderCache() {
    // Whoever set this knows better.
    if (qEnvironmentVariableIsSet("QT_DISABLE_SHADER_DISK_CACHE"))
        return false;
    static std::unique_ptr<QLockFile> claim;
    if (claim)
        return claim->isLocked();
    const QString folder = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(folder);
    claim = std::make_unique<QLockFile>(folder + "/shaders.lock");
    // A window may hold it for days. One left by a process that is gone is still
    // taken over.
    claim->setStaleLockTime(0);
    if (!claim->tryLock(0))
        qputenv("QT_DISABLE_SHADER_DISK_CACHE", "1");
    return claim->isLocked();
}
