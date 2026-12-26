#include "heldimages.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QUuid>

#include "backend.h"
#include "sceneimage.h"
#include "textureexport.h"

namespace {
QString lockIn(const QString &folder) { return folder + "/.lock"; }

bool isInside(const QString &path, const QString &folder) {
    return !folder.isEmpty() && QDir::cleanPath(path).startsWith(QDir::cleanPath(folder) + '/');
}
} // namespace

HeldImages::~HeldImages() {
    m_mine.reset();
    // The temporary one goes by itself.
    if (!m_temporary && !m_folder.isEmpty())
        QDir(m_folder).removeRecursively();
}

QString HeldImages::defaultRoot() {
    const QString state = qEnvironmentVariable("XDG_STATE_HOME");
    return (state.isEmpty() ? QDir::homePath() + "/.local/state" : state) + "/omablend/images";
}

QString HeldImages::folder(QString *why) {
    QMutexLocker locker(&m_lock);
    if (!m_folder.isEmpty())
        return m_folder;
    if (!m_root.isEmpty()) {
        const QString made = m_root + '/' + QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (QDir().mkpath(made)) {
            // Someone's work, for them alone.
            QFile::setPermissions(made, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
            m_mine = std::make_unique<QLockFile>(lockIn(made));
            m_mine->setStaleLockTime(0);
            m_mine->tryLock(0);
            return m_folder = made;
        }
    }
    m_temporary = std::make_unique<QTemporaryDir>();
    if (m_temporary->isValid())
        return m_folder = m_temporary->path();
    *why = m_temporary->errorString();
    m_temporary.reset();
    return {};
}

bool HeldImages::holds(const QString &path) const {
    QMutexLocker locker(&m_lock);
    return isInside(path, m_folder) || isInside(path, m_root) || isInside(path, defaultRoot());
}

QHash<QString, QString> HeldImages::settle(const QVector<SceneObject> &objects, const QString &scenePath, QString *why) const {
    QHash<QString, QString> moved;
    QSet<QString> taken;
    const QString folder = texturesFolder(scenePath);
    for (const SceneObject &object : objects) {
        QStringList paths;
        forEachTexture(object, [&](const SceneTexture &texture) {
            for (const TexturePicture &picture : texturePictures())
                paths << texture.*picture.path;
        });
        for (const QString &path : std::as_const(paths)) {
            if (path.isEmpty() || moved.contains(path) || sceneimage::isBuiltin(path) || !holds(path) || !QFileInfo::exists(path))
                continue;
            if (!QDir().mkpath(folder)) {
                *why = QString("the folder %1 can't be made").arg(folder);
                return moved;
            }
            const QString name = placeImage(path, folder, &taken, why);
            if (name.isEmpty())
                return moved;
            why->clear();
            moved.insert(path, QDir(folder).filePath(name));
        }
    }
    return moved;
}

void HeldImages::clearOld(const QString &root, const QString &recoveryFolder, int days) {
    const QDateTime before = QDateTime::currentDateTime().addDays(-days);
    for (const QFileInfo &held : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        // Only what this made: a folder named by a UUID.
        if (held.isSymLink() || QUuid(held.fileName()).isNull() || held.lastModified() > before)
            continue;
        bool named = false;
        for (const QFileInfo &copy : QDir(recoveryFolder).entryInfoList({"*.json"}, QDir::Files)) {
            QFile file(copy.absoluteFilePath());
            // One that can't be read may name it.
            named = named || !file.open(QIODevice::ReadOnly) || file.readAll().contains(held.fileName().toUtf8());
        }
        if (named)
            continue;
        QLockFile lock(lockIn(held.absoluteFilePath()));
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0))
            continue;
        lock.unlock();
        QDir(held.absoluteFilePath()).removeRecursively();
    }
}

QString texturesFolder(const QString &scenePath) {
    QString folder = QFileInfo(scenePath).absolutePath();
    // The variants of room.omablend are in room.variants beside it, with
    // their beginnings in a folder inside that.
    for (QString at = folder; at.contains('/') && at != "/"; at = QFileInfo(at).path())
        if (at.endsWith(".variants"))
            folder = QFileInfo(at).path();
    return QDir(folder).filePath("textures");
}

void movePaths(QVector<SceneObject> *objects, const QHash<QString, QString> &moved) {
    if (moved.isEmpty())
        return;
    for (SceneObject &object : *objects) {
        forEachTexture(&object, [&](SceneTexture &texture) {
            for (const TexturePicture &picture : texturePictures())
                if (const auto found = moved.constFind(texture.*picture.path); found != moved.constEnd())
                    texture.*picture.path = *found;
        });
    }
}
