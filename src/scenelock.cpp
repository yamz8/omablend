#include "scenelock.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <sys/stat.h>
#include <unistd.h>

QString sceneRuntimeFolder() {
    // Read here rather than from QStandardPaths, which warns on stderr when
    // the variable isn't set, as in a container.
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    const QString mine = "/omablend-" + QString::number(getuid());
    QString path = !runtime.isEmpty() && QFileInfo(runtime).isDir() ? runtime + "/omablend" : QDir::tempPath() + mine;
    // A socket's whole path has to fit in 107 bytes, and one that didn't
    // would leave a window nobody can find. Of a longer folder's name only a
    // hash is kept, so programs still meet when they were told the same one.
    constexpr qsizetype longest = 60;
    if (QFile::encodeName(path).size() > longest)
        path = "/tmp" + mine + '-' + QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256).toHex().left(12);
    const QByteArray name = QFile::encodeName(path);
    if (mkdir(name.constData(), 0700) != 0 && errno != EEXIST)
        return {};
    // In the shared temp folder someone else could have made it first.
    struct stat info;
    if (lstat(name.constData(), &info) != 0 || !S_ISDIR(info.st_mode) || info.st_uid != getuid()
        || (info.st_mode & 077) != 0)
        return {};
    return path;
}

QString sceneRuntimeFile(const QString &scenePath, const QString &ending) {
    const QString folder = sceneRuntimeFolder();
    if (folder.isEmpty())
        return {};
    // A file that isn't there yet has no real path, but its folder has.
    const QFileInfo info(scenePath);
    QString real = info.canonicalFilePath();
    if (real.isEmpty())
        real = QFileInfo(info.absolutePath()).canonicalFilePath() + '/' + info.fileName();
    const QByteArray hash = QCryptographicHash::hash(real.toUtf8(), QCryptographicHash::Sha256).toHex().left(24);
    return folder + '/' + QString::fromLatin1(hash) + '.' + ending;
}

SceneLock::SceneLock(const QString &scenePath, int waitMilliseconds) : m_file(sceneRuntimeFile(scenePath, "lock")) {
    if (m_file.fileName().isEmpty()) {
        m_held = true;
        return;
    }
    // Only a program that is gone loses its lock, never one that is slow.
    m_file.setStaleLockTime(0);
    m_held = m_file.tryLock(waitMilliseconds) || m_file.error() == QLockFile::PermissionError;
}
