#include "importimages.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QSaveFile>
#include <algorithm>
#include <array>
#include <cmath>

#include "heldimages.h"
#include "materialparts.h"
#include "objimport.h"
#include "sceneimage.h"

namespace {
const QString markStart = QStringLiteral(":import/");

// A name out of a file from anywhere, as one that is safe to write: the last
// part of a path, Windows ones too, with nothing in it that means anything to
// a file system or a shell.
QString cleanName(const QString &name, const QString &suffix) {
    QString last = name.section('/', -1).section('\\', -1);
    // Whatever ending it had, its bytes say what it is.
    for (const char *ending : {".png", ".jpg", ".jpeg", ".webp"})
        if (last.endsWith(QLatin1StringView(ending), Qt::CaseInsensitive))
            last.chop(qstrlen(ending));
    QString out;
    for (QChar c : std::as_const(last)) {
        const bool plain = c.isLetterOrNumber() || c == '-' || c == '_' || c == '.';
        if (plain)
            out += c;
        else if (!out.endsWith('-'))
            out += '-';
    }
    // One that begins with a dot would be hidden.
    while (out.startsWith('.') || out.startsWith('-'))
        out.remove(0, 1);
    out = out.left(60);
    while (out.endsWith('.') || out.endsWith('-'))
        out.chop(1);
    return (out.isEmpty() ? QStringLiteral("image") : out) + '.' + suffix;
}

QByteArray pngOf(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

// How large the image says it is, once it is one this reads: checked before
// anything is decoded.
QSize sizeOf(const QByteArray &bytes, QString *why) {
    const QString suffix = imageSuffix(bytes);
    if (suffix.isEmpty()) {
        *why = QStringLiteral("it isn't a PNG, a JPEG or a WebP");
        return {};
    }
    QBuffer buffer(const_cast<QByteArray *>(&bytes));
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, suffix.toLatin1());
    reader.setAutoDetectImageFormat(false);
    const QSize size = reader.size();
    if (!size.isValid() || size.isEmpty()) {
        *why = QStringLiteral("it can't be read");
        return {};
    }
    if (size.width() > sceneimage::maxSide || size.height() > sceneimage::maxSide) {
        *why = QString("it is larger than %1 pixels on a side").arg(sceneimage::maxSide);
        return {};
    }
    return size;
}

uchar channelOf(QRgb pixel, int channel) {
    return uchar(channel == 0 ? qRed(pixel) : channel == 1 ? qGreen(pixel) : channel == 2 ? qBlue(pixel) : qAlpha(pixel));
}
} // namespace

QString imageSuffix(const QByteArray &bytes) {
    if (bytes.startsWith("\x89PNG\r\n\x1a\n"))
        return QStringLiteral("png");
    if (bytes.startsWith("\xff\xd8\xff"))
        return QStringLiteral("jpg");
    if (bytes.startsWith("RIFF") && bytes.mid(8, 4) == "WEBP")
        return QStringLiteral("webp");
    return {};
}

QImage importedPixels(const QByteArray &bytes, QString *why) {
    if (!sizeOf(bytes, why).isValid())
        return {};
    QBuffer buffer(const_cast<QByteArray *>(&bytes));
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, imageSuffix(bytes).toLatin1());
    reader.setAutoDetectImageFormat(false);
    // Its size is checked already; this is Qt's own guard, in megabytes.
    reader.setAllocationLimit(int(qint64(sceneimage::maxSide) * sceneimage::maxSide * 4 / (1024 * 1024)));
    const QImage image = reader.read();
    if (image.isNull())
        *why = QStringLiteral("it can't be read");
    return image;
}

QString ImageStore::add(const QString &name, const QByteArray &bytes, QString *why) {
    const QByteArray hash = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    if (const auto found = m_marks.constFind(hash); found != m_marks.constEnd())
        return *found;
    if (!sizeOf(bytes, why).isValid())
        return {};
    const QString suffix = imageSuffix(bytes);
    if (suffix == "webp") {
        const QImage image = pixels(bytes, why);
        const QString mark = image.isNull() ? QString() : add(name, image, why);
        if (!mark.isEmpty())
            m_marks.insert(hash, mark);
        return mark;
    }
    m_bytes += bytes.size();
    if (m_bytes > maxBytes) {
        *why = QString("the images come to more than %1 MB").arg(maxBytes / (1024 * 1024));
        return {};
    }
    const QString mark = markStart + QString::number(images.size());
    // A copy of its own, as a reader may hand over a piece of its file.
    images << ImportedImage{cleanName(name, suffix), QByteArray(bytes.constData(), bytes.size())};
    m_marks.insert(hash, mark);
    return mark;
}

QString ImageStore::add(const QString &name, const QImage &pixels, QString *why) { return add(name, pngOf(pixels), why); }

QImage ImageStore::pixels(const QByteArray &bytes, QString *why) {
    const QSize size = sizeOf(bytes, why);
    if (!size.isValid())
        return {};
    m_pixels += qint64(size.width()) * size.height();
    if (m_pixels > maxPixels) {
        *why = QStringLiteral("there are more images than Omablend works through");
        return {};
    }
    return importedPixels(bytes, why);
}

ChannelLook lookAtChannel(const QImage &pixels, int channel) {
    // A JPEG of one flat value still wavers a little.
    constexpr int waver = 6;
    const QImage image = pixels.convertToFormat(channel == 3 ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    std::array<qint64, 256> counts{};
    for (int y = 0; y < image.height(); ++y) {
        const QRgb *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x)
            ++counts[channelOf(line[x], channel)];
    }
    const qint64 all = qint64(image.width()) * image.height();
    // A few stray pixels don't make a map of it, nor does an uneven one's
    // middle move for them.
    const auto valueAt = [&](qint64 place) {
        qint64 passed = 0;
        for (int value = 0; value < 256; ++value)
            if ((passed += counts[size_t(value)]) > place)
                return value;
        return 255;
    };
    const qint64 strays = all / 1000;
    const int low = valueAt(strays), high = valueAt(all - 1 - strays), middle = valueAt(all / 2);
    return {high - low <= waver, float(middle) / 255};
}

QImage greyOf(const QImage &pixels, int channel) {
    const QImage image = pixels.convertToFormat(channel == 3 ? QImage::Format_ARGB32 : QImage::Format_RGB32);
    QImage grey(image.size(), QImage::Format_Grayscale8);
    for (int y = 0; y < image.height(); ++y) {
        const QRgb *from = reinterpret_cast<const QRgb *>(image.constScanLine(y));
        uchar *to = grey.scanLine(y);
        for (int x = 0; x < image.width(); ++x)
            to[x] = channelOf(from[x], channel);
    }
    return grey;
}

QString nameOfChannel(const QString &name, const QString &what) { return name.section('.', 0, 0) + '-' + what; }

TextureAlpha alphaOf(const QImage &pixels, bool grey) {
    switch (sceneimage::clearOf(pixels, grey)) {
    case sceneimage::Clear::None: break;
    case sceneimage::Clear::Cut: return TextureAlpha::Cut;
    case sceneimage::Clear::Soft: return TextureAlpha::Soft;
    }
    return TextureAlpha::Unsaid;
}

QString glowImage(ImageStore *images, const QString &name, const QByteArray &bytes, std::array<double, 3> times, float *emission, QString *why) {
    why->clear();
    const double most = std::max({times[0], times[1], times[2]});
    *emission = 0;
    if (!(most > 0))
        return {};
    QString mark;
    if (std::min({times[0], times[1], times[2]}) > 0.99 * most) {
        mark = images->add(name, bytes, why);
    } else {
        QImage pixels = images->pixels(bytes, why);
        if (pixels.isNull())
            return {};
        pixels = pixels.convertToFormat(QImage::Format_RGB32);
        std::array<std::array<uchar, 256>, 3> table;
        for (size_t c = 0; c < 3; ++c)
            for (int i = 0; i < 256; ++i) {
                const double shown = i / 255.0, light = (shown <= 0.04045 ? shown / 12.92 : std::pow((shown + 0.055) / 1.055, 2.4)) * times[c] / most;
                table[c][size_t(i)] = uchar(std::lround(255 * (light <= 0.0031308 ? light * 12.92 : 1.055 * std::pow(light, 1 / 2.4) - 0.055)));
            }
        for (int y = 0; y < pixels.height(); ++y) {
            QRgb *line = reinterpret_cast<QRgb *>(pixels.scanLine(y));
            for (int x = 0; x < pixels.width(); ++x)
                line[x] = qRgb(table[0][size_t(qRed(line[x]))], table[1][size_t(qGreen(line[x]))], table[2][size_t(qBlue(line[x]))]);
        }
        mark = images->add(nameOfChannel(name, "glow"), pixels, why);
    }
    if (!mark.isEmpty())
        *emission = float(std::min(most, double(SurfaceMaterial::maxEmission)));
    return mark;
}

void placeImages(ObjImport *model, HeldImages *held) {
    if (model->images.isEmpty())
        return;
    QString why;
    const QString folder = held->folder(&why);
    QVector<QString> paths(model->images.size());
    for (qsizetype i = 0; i < model->images.size() && !folder.isEmpty(); ++i) {
        const ImportedImage &image = model->images[i];
        const QFileInfo wish(image.name);
        // Two of one name are numbered; one brought in before and brought in
        // again is the same file.
        for (int n = 1;; ++n) {
            const QString path = QDir(folder).filePath(
                n == 1 ? image.name : QString("%1-%2.%3").arg(wish.completeBaseName()).arg(n).arg(wish.suffix()));
            if (QFile there(path); there.exists()) {
                if (there.size() == image.bytes.size() && there.open(QIODevice::ReadOnly) && there.readAll() == image.bytes) {
                    paths[i] = path;
                    break;
                }
                continue;
            }
            QSaveFile file(path);
            file.setDirectWriteFallback(false);
            if (file.open(QIODevice::WriteOnly) && file.write(image.bytes) == image.bytes.size() && file.commit())
                paths[i] = path;
            else
                why = file.errorString();
            break;
        }
    }
    const auto settle = [&](QString *path) {
        if (path->startsWith(markStart))
            *path = paths.value(path->mid(markStart.size()).toInt());
    };
    for (SceneObject &object : model->objects) {
        forEachTexture(&object, [&](SceneTexture &texture) {
            const bool colored = !texture.image.isEmpty(), hadOpacity = !texture.opacity.isEmpty();
            for (const TexturePicture &picture : texturePictures())
                settle(&(texture.*picture.path));
            // What was to be clear by a picture that isn't there is whole.
            if (texture.alpha != TextureAlpha::Unsaid && (hadOpacity ? texture.opacity.isEmpty() : texture.image.isEmpty())) {
                texture.alpha = TextureAlpha::Unsaid;
                texture.cutoff = SceneTexture::defaultCutoff;
            }
            // One is nothing without the colour image it had.
            if ((colored && texture.image.isEmpty()) || !texture.isSet())
                texture = SceneTexture();
        });
    }
    if (paths.contains(QString()))
        model->leftOut << QString("Textures couldn't be written, so some are left out: %1.").arg(why);
    model->images.clear();
}

ObjImport readModelWithImages(const QString &path, HeldImages *held) {
    ObjImport model = readModel(path);
    placeImages(&model, held);
    return model;
}
