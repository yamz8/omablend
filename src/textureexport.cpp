#include "textureexport.h"

#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QSaveFile>

#include "sceneimage.h"

TextureMapping textureMapping(const QString &kind, const QVector3D &scale, const SceneTexture &texture) {
    TextureMapping mapping;
    mapping.kind = kind;
    mapping.scale = scale;
    mapping.size = texture.tileSize();
    mapping.rotation = texture.rotation;
    mapping.upright = texture.upright();
    mapping.fit = texture.fit;
    mapping.proportion = texture.proportion();
    return mapping;
}

namespace {
QByteArray png(const QImage &image) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return bytes;
}

QByteArray fileBytes(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// The bytes the image is placed as, and the file name it would like.
QByteArray placedBytes(const QString &path, QString *name) {
    if (sceneimage::isBuiltin(path)) {
        // "builtin:wood/normal" is written as builtin-wood-normal.png.
        *name = QString(path).replace(':', '-').replace('/', '-') + ".png";
        return png(sceneimage::load(path));
    }
    *name = QFileInfo(path).fileName().simplified().replace(' ', '_');
    return fileBytes(path);
}
} // namespace

QByteArray embeddedImage(const QString &path, QString *mime) {
    if (!sceneimage::isBuiltin(path) && sceneimage::probe(path) != sceneimage::Status::Ok)
        return {};
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (!sceneimage::isBuiltin(path) && (suffix == "png" || suffix == "jpg" || suffix == "jpeg")) {
        const QByteArray bytes = fileBytes(path);
        // A file named .png that is really something else is re-encoded.
        // So is a photo that says which way up it goes, as others don't heed it.
        const bool isPng = bytes.startsWith("\x89PNG"), isJpeg = bytes.startsWith("\xff\xd8");
        if ((isPng || isJpeg) && QImageReader(path).transformation() == QImageIOHandler::TransformationNone) {
            *mime = isPng ? "image/png" : "image/jpeg";
            return bytes;
        }
    }
    const QImage image = sceneimage::load(path);
    if (image.isNull())
        return {};
    *mime = "image/png";
    return png(image);
}

QByteArray gltfRoughnessImage(const QString &path) {
    QImage image = sceneimage::load(path);
    if (image.isNull())
        return {};
    image = image.convertToFormat(QImage::Format_RGBA8888);
    for (int y = 0; y < image.height(); ++y) {
        uchar *line = image.scanLine(y);
        for (int x = 0; x < image.width(); ++x) {
            // The roughness is the red, as the window reads it.
            line[4 * x + 1] = line[4 * x];
            line[4 * x + 2] = 255;
            line[4 * x + 3] = 255;
        }
    }
    return png(image);
}

QString placeImage(const QString &path, const QString &folder, QSet<QString> *taken, QString *detail) {
    QString name;
    const QByteArray bytes = placedBytes(path, &name);
    if (bytes.isEmpty()) {
        *detail = QString("can't read the image %1").arg(path);
        return {};
    }
    const QDir dir(folder);
    // The image is already where it would go.
    if (!sceneimage::isBuiltin(path)
        && QFileInfo(path).canonicalFilePath() == QFileInfo(dir.filePath(name)).canonicalFilePath()) {
        taken->insert(name);
        return name;
    }
    return placeBytes(name, bytes, folder, taken, detail);
}

QString placeBytes(const QString &name, const QByteArray &bytes, const QString &folder, QSet<QString> *taken, QString *detail) {
    const QDir dir(folder);
    const QString base = QFileInfo(name).completeBaseName(), suffix = QFileInfo(name).suffix();
    for (int n = 1;; ++n) {
        const QString candidate = n == 1 ? name : QString("%1-%2.%3").arg(base).arg(n).arg(suffix);
        const QString target = dir.filePath(candidate);
        if (QFileInfo::exists(target)) {
            // The same image, put there before or by this export: used.
            if (fileBytes(target) == bytes) {
                taken->insert(candidate);
                return candidate;
            }
            continue;
        }
        QSaveFile file(target);
        file.setDirectWriteFallback(false);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
            *detail = file.errorString();
            return {};
        }
        taken->insert(candidate);
        return candidate;
    }
}
