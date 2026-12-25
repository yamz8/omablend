#include "sceneimage.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QMutex>
#include <QRegularExpression>

#include "builtinimages.h"

namespace sceneimage {

namespace {
// A builtin's name and map: "wood" and "" for "builtin:wood", "wood" and
// "normal" for "builtin:wood/normal".
void splitBuiltin(const QString &path, QString *name, QString *map) {
    const QString rest = path.mid(builtinPrefix.size());
    const qsizetype slash = rest.indexOf('/');
    *name = slash < 0 ? rest : rest.left(slash);
    *map = slash < 0 ? QString() : rest.mid(slash + 1);
}

struct Cached {
    QImage image;
    Status status = Status::Ok;
    qint64 size = -1;
    QDateTime modified;
};

// Every image read in this run. Images are implicitly shared, so handing
// one out copies no pixels.
QHash<QString, Cached> &cache() {
    static QHash<QString, Cached> images;
    return images;
}

QMutex &cacheLock() {
    static QMutex lock;
    return lock;
}
} // namespace

bool isBuiltin(const QString &path) { return path.startsWith(builtinPrefix); }

QString builtinName(const QString &path) {
    if (!isBuiltin(path))
        return {};
    QString name, map;
    splitBuiltin(path, &name, &map);
    return name;
}

QString refusal(const QString &path) {
    if (path.trimmed().isEmpty())
        return QStringLiteral("an image's path can't be blank");
    if (isBuiltin(path)) {
        QString name, map;
        splitBuiltin(path, &name, &map);
        const QStringList names = builtinimages::names();
        if (!names.contains(name))
            return QString("there is no builtin \"%1\"; the builtins are %2").arg(name, names.join(", "));
        if ((map == "normal" && !builtinimages::hasNormal(name)) || (map == "roughness" && !builtinimages::hasRoughness(name))
            || (!map.isEmpty() && map != "normal" && map != "roughness"))
            return QString("builtin \"%1\" has no map \"%2\"").arg(name, map);
        return {};
    }
    // A resource path, or anything with a scheme of two letters or more (a
    // single letter is a Windows drive, which is a local path).
    static const QRegularExpression scheme(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]+:"));
    if (path.startsWith(':') || scheme.match(path).hasMatch())
        return QStringLiteral("only a local file can be an image, not a URL or a resource");
    return {};
}

QString absolute(const QString &path, const QString &folder) {
    if (path.isEmpty() || isBuiltin(path) || QDir::isAbsolutePath(path))
        return path.isEmpty() || isBuiltin(path) ? path : QDir::cleanPath(path);
    return QDir::cleanPath(QDir(folder.isEmpty() ? QDir::currentPath() : folder).absoluteFilePath(path));
}

QString relative(const QString &path, const QString &folder) {
    if (path.isEmpty() || isBuiltin(path) || folder.isEmpty())
        return path;
    const QString full = absolute(path, folder);
    const QString near = QDir(folder).relativeFilePath(full);
    // Further away than two folders up, the image is more likely to stay
    // where it is than to move with the scene.
    if (near.startsWith("../../../") || QDir::isAbsolutePath(near))
        return full;
    return near;
}

QString statusName(Status status) {
    switch (status) {
    case Status::Missing: return QStringLiteral("missing");
    case Status::Unreadable: return QStringLiteral("unreadable");
    case Status::TooLarge: return QStringLiteral("too large");
    case Status::Ok: break;
    }
    return QStringLiteral("ok");
}

Status probe(const QString &path) {
    if (isBuiltin(path))
        return refusal(path).isEmpty() ? Status::Ok : Status::Missing;
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile())
        return Status::Missing;
    if (info.size() > maxFileBytes)
        return Status::TooLarge;
    QImageReader reader(path);
    if (!reader.canRead())
        return Status::Unreadable;
    const QSize size = reader.size();
    if (size.isValid() && (size.width() > maxSide || size.height() > maxSide))
        return Status::TooLarge;
    return Status::Ok;
}

QImage load(const QString &path, Status *status) {
    Status ignored;
    Status &result = status ? *status : ignored;
    if (isBuiltin(path)) {
        if (!refusal(path).isEmpty()) {
            result = Status::Missing;
            return {};
        }
        QMutexLocker locker(&cacheLock());
        auto found = cache().constFind(path);
        if (found != cache().constEnd()) {
            result = Status::Ok;
            return found->image;
        }
        locker.unlock();
        QString name, map;
        splitBuiltin(path, &name, &map);
        const QImage made = builtinimages::make(name, map).convertToFormat(QImage::Format_RGBA8888);
        locker.relock();
        cache().insert(path, {made, Status::Ok, 0, {}});
        result = made.isNull() ? Status::Missing : Status::Ok;
        return made;
    }

    const QFileInfo info(path);
    if (!info.exists() || !info.isFile()) {
        result = Status::Missing;
        return {};
    }
    {
        QMutexLocker locker(&cacheLock());
        auto found = cache().constFind(path);
        if (found != cache().constEnd() && found->size == info.size() && found->modified == info.lastModified()) {
            result = found->status;
            return found->image;
        }
    }
    Cached read{{}, Status::Ok, info.size(), info.lastModified()};
    if (info.size() > maxFileBytes) {
        read.status = Status::TooLarge;
    } else {
        QImageReader reader(path);
        reader.setAutoTransform(true);
        // Qt's own guard against an image that would decode to more memory
        // than any texture needs, in megabytes.
        reader.setAllocationLimit(int(qint64(maxSide) * maxSide * 4 / (1024 * 1024)));
        const QSize size = reader.size();
        if (size.isValid() && (size.width() > maxSide || size.height() > maxSide)) {
            read.status = Status::TooLarge;
        } else {
            QImage image = reader.read();
            if (image.isNull()) {
                read.status = Status::Unreadable;
            } else {
                if (image.width() > maxUploadSide || image.height() > maxUploadSide)
                    image = image.scaled(maxUploadSide, maxUploadSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
                read.image = image.convertToFormat(QImage::Format_RGBA8888);
            }
        }
    }
    QMutexLocker locker(&cacheLock());
    cache().insert(path, read);
    result = read.status;
    return read.image;
}

QSize sizeOf(const QString &path) {
    if (path.isEmpty())
        return {};
    if (isBuiltin(path))
        return load(path).size();
    struct Known {
        qint64 bytes;
        QDateTime modified;
        QSize size;
    };
    static QMutex lock;
    static QHash<QString, Known> known;
    const QFileInfo info(path);
    QMutexLocker locker(&lock);
    const auto found = known.constFind(path);
    if (found != known.constEnd() && found->bytes == info.size() && found->modified == info.lastModified())
        return found->size;
    QSize size;
    if (probe(path) == Status::Ok) {
        QImageReader reader(path);
        size = reader.size();
        // Some formats don't say until they are read.
        if (!size.isValid())
            size = load(path).size();
        else if (reader.transformation().testFlag(QImageIOHandler::TransformationRotate90))
            size.transpose();
    }
    known.insert(path, {info.size(), info.lastModified(), size});
    return size;
}

void copied(const QString &from, const QString &to) {
    const QFileInfo info(to);
    QMutexLocker locker(&cacheLock());
    const auto found = cache().constFind(from);
    if (found == cache().constEnd() || found->size != info.size())
        return;
    Cached same = *found;
    same.modified = info.lastModified();
    cache().insert(to, same);
}

} // namespace sceneimage
