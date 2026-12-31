#include "shadercache.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <memory>

namespace {
// What the app's own shaders say, and which Qt puts them together with its own.
QByteArray shadersMadeFrom() {
    QCryptographicHash hash(QCryptographicHash::Sha1);
    hash.addData(QByteArray(qVersion()));
    QStringList names;
    for (QDirIterator all(":/", {"*.vert", "*.frag", "*.glsl"}, QDir::Files, QDirIterator::Subdirectories); all.hasNext();)
        names << all.next();
    names.sort();
    for (const QString &name : std::as_const(names)) {
        QFile file(name);
        if (file.open(QIODevice::ReadOnly))
            hash.addData(name.toUtf8()), hash.addData(file.readAll());
    }
    return hash.result().toHex();
}
} // namespace

bool freshenShaders(const QString &folder, const QByteArray &made, qint64 limit) {
    // The shaders, and what the driver made of them.
    QStringList files;
    qint64 size = 0;
    for (QDirIterator all(folder, {"q3dshadercache.qsbc", "qqpc_*"}, QDir::Files, QDirIterator::Subdirectories); all.hasNext();) {
        const QString file = all.next();
        if (!file.contains("/q3dshadercache-") && !file.contains("/qtpipelinecache-"))
            continue;
        files << file;
        if (file.endsWith(".qsbc"))
            size += all.fileInfo().size();
    }
    const QString notePath = folder + "/shaders.json";
    QJsonObject note;
    if (QFile file(notePath); file.open(QIODevice::ReadOnly))
        note = QJsonDocument::fromJson(file.readAll()).object();
    const bool same = note.value("made").toString() == QLatin1String(made);
    int runs = note.value("runs").toInt();
    qint64 most = std::max(limit, qint64(note.value("most").toDouble()));
    bool old = !same;
    if (same && size > most) {
        // Filled at once, by scenes that need so much: begun again it would only be
        // made again at every run. Over many runs, most of it is of other scenes.
        if (runs <= 3)
            most = size * 2;
        else
            old = true;
    }
    if (old) {
        for (const QString &file : std::as_const(files))
            QFile::remove(file);
        runs = 0, most = limit;
    }
    QSaveFile file(notePath);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(QJsonObject{{"made", QString::fromLatin1(made)}, {"most", double(most)}, {"runs", std::min(runs + 1, 1000)}}).toJson());
        file.commit();
    }
    return old && !files.isEmpty();
}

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
    else
        freshenShaders(folder, shadersMadeFrom());
    return claim->isLocked();
}
