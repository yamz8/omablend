#include "environment.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImageReader>
#include <QJsonArray>
#include <QQuaternion>
#include <QRegularExpression>
#include <QSet>
#include <cmath>

#include "envprobe.h"
#include "lightlevel.h"

namespace {
// Numbers as the file writes them: no more digits than a person types.
double tidy(double value) { return std::round(value * 1e6) / 1e6; }

QJsonArray vec(const QVector3D &v) { return {tidy(v.x()), tidy(v.y()), tidy(v.z())}; }
} // namespace

namespace EnvironmentFile {

QStringList kinds() { return {"studio", "sky", "image"}; }

QStringList keyChoices() { return {"auto", "on", "off"}; }

QJsonObject toJson(const Environment &environment, const QString &folder) {
    Environment plain;
    plain.key = environment.key;
    if (environment == plain)
        return {};
    QJsonObject json{{"kind", environment.kind}};
    if (!environment.image.isEmpty())
        json.insert("image", folder.isEmpty() ? environment.image : relative(environment.image, folder));
    if (environment.strength != plain.strength)
        json.insert("strength", environment.strength);
    if (environment.rotation != plain.rotation)
        json.insert("rotation", environment.rotation);
    if (environment.visible)
        json.insert("visible", true);
    if (environment.sunHeight != plain.sunHeight)
        json.insert("sunHeight", environment.sunHeight);
    return json;
}

bool fromJson(const QJsonValue &value, Environment *environment, QString *field) {
    *field = "environment";
    if (!value.isObject())
        return false;
    const QJsonObject json = value.toObject();
    const QSet<QString> known{"kind", "image", "strength", "rotation", "visible", "sunHeight", "key"};
    for (auto it = json.begin(); it != json.end(); ++it) {
        if (!known.contains(it.key())) {
            *field = "environment field " + it.key();
            return false;
        }
    }
    Environment read;
    if (json.contains("kind")) {
        read.kind = json.value("kind").toString();
        if (!kinds().contains(read.kind)) {
            *field = "environment kind (studio, sky or image)";
            return false;
        }
    }
    if (json.contains("key")) {
        read.key = json.value("key").toString();
        if (!keyChoices().contains(read.key)) {
            *field = "environment key (auto, on or off)";
            return false;
        }
    }
    if (json.contains("image")) {
        read.image = json.value("image").toString();
        if (!json.value("image").isString() || read.image.trimmed().isEmpty() || !isLocalPath(read.image)) {
            *field = "environment image (a local file, not a URL)";
            return false;
        }
    }
    if (read.isImage() && read.image.isEmpty()) {
        *field = "environment image (kind image needs one)";
        return false;
    }
    auto number = [&](const char *key, double low, double high, double *to) {
        if (!json.contains(key))
            return true;
        const double n = json.value(key).toDouble(qQNaN());
        if (!json.value(key).isDouble() || !std::isfinite(n) || n < low || n > high) {
            *field = QString("environment %1 (%2 to %3)").arg(key).arg(low).arg(high);
            return false;
        }
        *to = n;
        return true;
    };
    if (!number("strength", 0, Environment::maxStrength, &read.strength)
        || !number("rotation", -Environment::maxRotation, Environment::maxRotation, &read.rotation)
        || !number("sunHeight", 0, 90, &read.sunHeight))
        return false;
    if (json.contains("visible")) {
        if (!json.value("visible").isBool()) {
            *field = "environment visible (true or false)";
            return false;
        }
        read.visible = json.value("visible").toBool();
    }
    *environment = read;
    return true;
}

bool isLocalPath(const QString &path) {
    if (path.startsWith(":/") || path.startsWith("qrc:", Qt::CaseInsensitive))
        return false;
    // A scheme is a letter and then letters, digits, +, - or . before a
    // colon; one letter alone is a drive.
    static const QRegularExpression scheme("^[A-Za-z][A-Za-z0-9+.-]+:");
    return !scheme.match(path).hasMatch();
}

QString resolve(const QString &path, const QString &folder) {
    if (path.isEmpty() || !isLocalPath(path))
        return path;
    QString expanded = path;
    if (expanded == "~" || expanded.startsWith("~/"))
        expanded = QDir::homePath() + expanded.mid(1);
    if (QDir::isAbsolutePath(expanded) || folder.isEmpty())
        return QDir::cleanPath(QFileInfo(expanded).absoluteFilePath());
    return QDir::cleanPath(QDir(folder).absoluteFilePath(expanded));
}

QString relative(const QString &absolute, const QString &folder) {
    if (absolute.isEmpty() || folder.isEmpty() || !QDir::isAbsolutePath(absolute))
        return absolute;
    const QString path = QDir(folder).relativeFilePath(absolute);
    // Beside or below the scene, or a folder or two up: relative, so the
    // two can move together. Further than that, or another root: as is.
    if (path.startsWith("../../../") || QDir::isAbsolutePath(path))
        return absolute;
    return path;
}

QString imageProblem(const Environment &environment) {
    if (!environment.isImage())
        return {};
    const QFileInfo info(environment.image);
    if (!info.exists())
        return "missing";
    if (!info.isFile())
        return "not a file";
    if (!info.isReadable())
        return "unreadable";
    if (info.size() > PanoramaFile::maxBytes)
        return QString("too large (over %1 MB)").arg(PanoramaFile::maxBytes / (1024 * 1024));
    if (info.suffix().compare("exr", Qt::CaseInsensitive) == 0)
        return "OpenEXR, which isn't read; save it as a Radiance .hdr";
    // Its first bytes, so a file that is no image at all is told at once;
    // one broken further in is found when it is baked.
    QFile file(environment.image);
    if (!file.open(QIODevice::ReadOnly))
        return "unreadable";
    const QByteArray head = file.peek(16);
    if (head.startsWith("#?RADIANCE") || head.startsWith("#?RGBE"))
        return {};
    if (info.suffix().compare("hdr", Qt::CaseInsensitive) == 0 || !QImageReader(&file).canRead())
        return "not an image Omablend reads (.hdr, .png or .jpg)";
    return {};
}

QJsonObject describe(const Environment &environment) {
    QJsonObject json{{"kind", environment.kind},
                     {"strength", tidy(environment.strength)},
                     {"rotation", tidy(environment.rotation)},
                     {"visible", environment.visible}};
    if (!environment.key.isEmpty())
        json.insert("key", environment.key);
    if (environment.isSky()) {
        json.insert("sunHeight", tidy(environment.sunHeight));
        // The sun as a light: the way it shines (as a light's direction in
        // describe), its colour and its brightness on a surface facing it.
        const QVector3D toward = QQuaternion::fromEulerAngles(0, float(environment.rotation), 0)
                                     .rotatedVector(SkyModel::sunDirection(environment.sunHeight));
        json.insert("sun", QJsonObject{{"direction", vec(-toward)},
                                       {"color", SkyModel::sunColor(environment.sunHeight).name()},
                                       {"brightness", tidy(std::round(LightLevel::sunFactor
                                                                      * SkyModel::sunBrightness(environment.sunHeight)
                                                                      * environment.strength * 100) / 100)}});
    }
    if (environment.isImage()) {
        json.insert("image", environment.image);
        const QString problem = imageProblem(environment);
        if (!problem.isEmpty())
            json.insert("problem", problem);
    }
    return json;
}
} // namespace EnvironmentFile
