#include "sceneimage.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QMutex>
#include <QRegularExpression>
#include <vector>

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
    // Found out when they are first asked for: -1 for not yet.
    int clear[2] = {-1, -1};
    QImage spread;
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

bool isMemory(const QString &path) { return path.startsWith(memoryPrefix); }

QString keep(const QImage &image) {
    QMutexLocker locker(&cacheLock());
    static quint64 next = 1;
    const QString name = memoryPrefix + QString::number(next++);
    Cached held;
    held.image = image.convertToFormat(QImage::Format_RGBA8888);
    held.status = held.image.isNull() ? Status::Missing : Status::Ok;
    held.size = held.image.sizeInBytes();
    cache().insert(name, held);
    return name;
}

void release(const QString &name) {
    if (!isMemory(name))
        return;
    QMutexLocker locker(&cacheLock());
    cache().remove(name);
}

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
    if (path.isEmpty() || isBuiltin(path) || isMemory(path) || QDir::isAbsolutePath(path))
        return path.isEmpty() || isBuiltin(path) || isMemory(path) ? path : QDir::cleanPath(path);
    return QDir::cleanPath(QDir(folder.isEmpty() ? QDir::currentPath() : folder).absoluteFilePath(path));
}

QString relative(const QString &path, const QString &folder) {
    if (path.isEmpty() || isBuiltin(path) || isMemory(path) || folder.isEmpty())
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
    if (isMemory(path)) {
        QMutexLocker locker(&cacheLock());
        const auto found = cache().constFind(path);
        return found != cache().constEnd() && !found->image.isNull() ? Status::Ok : Status::Missing;
    }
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
    if (isMemory(path)) {
        QMutexLocker locker(&cacheLock());
        const auto found = cache().constFind(path);
        if (found == cache().constEnd() || found->image.isNull()) {
            result = Status::Missing;
            return {};
        }
        result = Status::Ok;
        return found->image;
    }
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

namespace {
Clear lookForClear(const QImage &image, bool grey) {
    // A few stray pixels, or a JPEG's wavering, make nothing clear.
    constexpr int whole = 250, there = 230, gone = 25;
    qint64 clear = 0, between = 0;
    for (int y = 0; y < image.height(); ++y) {
        const uchar *line = image.constScanLine(y) + (grey ? 0 : 3);
        for (int x = 0; x < image.width(); ++x) {
            const int value = line[4 * x];
            clear += value < whole;
            between += value < there && value > gone;
        }
    }
    const qint64 all = qint64(image.width()) * image.height();
    if (clear <= all / 5000)
        return Clear::None;
    return between * 4 < clear ? Clear::Cut : Clear::Soft;
}

// Each pixel that isn't there given the colour of the nearest that are, near
// enough: the image is halved again and again, each time by what is there of
// four pixels, and what is missing is taken from the half back up.
QImage spreadOut(QImage image) {
    struct Level {
        int width, height;
        std::vector<uchar> pixels; // Red, green, blue and whether there is one.
    };
    std::vector<Level> levels;
    Level first{image.width(), image.height(), std::vector<uchar>(size_t(image.width()) * size_t(image.height()) * 4)};
    for (int y = 0; y < image.height(); ++y) {
        const uchar *from = image.constScanLine(y);
        uchar *to = &first.pixels[size_t(y) * size_t(first.width) * 4];
        for (int x = 0; x < image.width(); ++x, from += 4, to += 4) {
            const bool there = from[3] > 0;
            for (int c = 0; c < 3; ++c)
                to[c] = there ? from[c] : 0;
            to[3] = there;
        }
    }
    levels.push_back(std::move(first));
    while (levels.back().width > 1 || levels.back().height > 1) {
        const Level &fine = levels.back();
        Level half{(fine.width + 1) / 2, (fine.height + 1) / 2, {}};
        half.pixels.resize(size_t(half.width) * size_t(half.height) * 4);
        for (int y = 0; y < half.height; ++y)
            for (int x = 0; x < half.width; ++x) {
                int sum[3] = {0, 0, 0}, count = 0;
                for (int j = 2 * y; j < std::min(2 * y + 2, fine.height); ++j)
                    for (int i = 2 * x; i < std::min(2 * x + 2, fine.width); ++i) {
                        const uchar *p = &fine.pixels[(size_t(j) * size_t(fine.width) + size_t(i)) * 4];
                        if (p[3])
                            sum[0] += p[0], sum[1] += p[1], sum[2] += p[2], ++count;
                    }
                uchar *to = &half.pixels[(size_t(y) * size_t(half.width) + size_t(x)) * 4];
                for (int c = 0; c < 3; ++c)
                    to[c] = uchar(count ? sum[c] / count : 0);
                to[3] = count > 0;
            }
        levels.push_back(std::move(half));
    }
    for (size_t at = levels.size() - 1; at-- > 0;) {
        Level &fine = levels[at];
        const Level &half = levels[at + 1];
        for (int y = 0; y < fine.height; ++y)
            for (int x = 0; x < fine.width; ++x) {
                uchar *p = &fine.pixels[(size_t(y) * size_t(fine.width) + size_t(x)) * 4];
                if (p[3])
                    continue;
                const uchar *from = &half.pixels[(size_t(y / 2) * size_t(half.width) + size_t(x / 2)) * 4];
                std::copy(from, from + 4, p);
            }
    }
    const Level &full = levels.front();
    for (int y = 0; y < image.height(); ++y) {
        uchar *to = image.scanLine(y);
        const uchar *from = &full.pixels[size_t(y) * size_t(full.width) * 4];
        for (int x = 0; x < image.width(); ++x, from += 4, to += 4)
            if (to[3] == 0)
                std::copy(from, from + 3, to);
    }
    return image;
}
} // namespace

Clear clearOf(const QImage &pixels, bool grey) {
    if (pixels.isNull() || (!grey && !pixels.hasAlphaChannel()))
        return Clear::None;
    return lookForClear(pixels.convertToFormat(QImage::Format_RGBA8888), grey);
}

Clear clearParts(const QString &path, bool grey) {
    if (path.isEmpty() || (isBuiltin(path) && !grey))
        return Clear::None;
    // Most images have no alpha at all, and say so without being decoded.
    if (!grey) {
        const QImage::Format format = QImageReader(path).imageFormat();
        if (format != QImage::Format_Invalid && format != QImage::Format_Indexed8 && QImage::toPixelFormat(format).alphaUsage() == QPixelFormat::IgnoresAlpha)
            return Clear::None;
    }
    const QImage image = load(path);
    if (image.isNull())
        return Clear::None;
    {
        QMutexLocker locker(&cacheLock());
        if (const auto found = cache().constFind(path); found != cache().constEnd() && found->clear[grey] >= 0)
            return Clear(found->clear[grey]);
    }
    const Clear clear = lookForClear(image, grey);
    QMutexLocker locker(&cacheLock());
    if (const auto found = cache().find(path); found != cache().end() && found->image.cacheKey() == image.cacheKey())
        found->clear[grey] = int(clear);
    return clear;
}

QImage spread(const QString &path, Status *status) {
    const QImage image = load(path, status);
    if (image.isNull())
        return image;
    {
        QMutexLocker locker(&cacheLock());
        if (const auto found = cache().constFind(path); found != cache().constEnd() && !found->spread.isNull())
            return found->spread;
    }
    const QImage made = spreadOut(image);
    QMutexLocker locker(&cacheLock());
    if (const auto found = cache().find(path); found != cache().end() && found->image.cacheKey() == image.cacheKey())
        found->spread = made;
    return made;
}

QImage withAlpha(const QImage &color, const QImage &clear, int channel) {
    if (clear.isNull())
        return {};
    const QSize size = clear.size().expandedTo(color.size());
    // Its own alpha counts for nothing, and mustn't darken it as it is made larger.
    QImage from = color.convertToFormat(QImage::Format_RGBX8888);
    if (!from.isNull() && from.size() != size)
        from = from.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGBX8888);
    QImage grey(clear.size(), QImage::Format_Grayscale8);
    const QImage whole = clear.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < grey.height(); ++y) {
        const uchar *line = whole.constScanLine(y) + channel;
        uchar *to = grey.scanLine(y);
        for (int x = 0; x < grey.width(); ++x)
            to[x] = line[4 * x];
    }
    if (grey.size() != size)
        grey = grey.scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_Grayscale8);
    QImage both(size, QImage::Format_RGBA8888);
    if (both.isNull() || grey.isNull())
        return {};
    both.fill(Qt::white);
    for (int y = 0; y < size.height(); ++y) {
        const uchar *colors = from.isNull() ? nullptr : from.constScanLine(y), *alpha = grey.constScanLine(y);
        uchar *to = both.scanLine(y);
        for (int x = 0; x < size.width(); ++x) {
            if (colors)
                std::copy(colors + 4 * x, colors + 4 * x + 3, to + 4 * x);
            to[4 * x + 3] = alpha[x];
        }
    }
    return both;
}

QSize sizeOf(const QString &path) {
    if (path.isEmpty())
        return {};
    if (isBuiltin(path) || isMemory(path))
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
