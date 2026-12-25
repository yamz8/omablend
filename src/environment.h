#pragma once

#include <QJsonObject>
#include <QJsonValue>
#include <QString>
#include <QVector3D>

// What lights the scene from all around, besides its own lights, and what
// metal reflects: the scene's "environment", at the root of its file.
//
//   "environment": {"kind": "sky", "sunHeight": 35, "strength": 1,
//                   "rotation": 0, "visible": false}
//   "environment": {"kind": "image", "image": "room.hdr"}
//
// "studio" is the built-in studio image, as every scene had before the
// environment was a setting, and it is what a scene without the field gets.
// "sky" is a clear sky made in code, with a sun sunHeight degrees above the
// horizon (0 to 90) that casts a shadow: see SkyModel in envprobe.h. "image"
// is an equirectangular panorama: a Radiance .hdr, or a PNG or JPEG read as
// low range.
//
// "strength" (0 to 100, default 1) scales all its light; "rotation" (-360 to
// 360 degrees, default 0) turns it about Y, the way an object's Y rotation
// turns, its sun with it; "visible" (default false) draws it behind the
// scene in place of the render's background colour, though a transparent
// render stays clear. Only what differs from the default is written, and
// the whole field only when it isn't the studio as it always was, so older
// scenes are written byte for byte as before.
//
// "key" says whether the studio's key light shines: "on", "off", or "auto",
// off once a light or a glowing object lights the scene (see studiokey.h). A
// new scene has "auto"; without the field any light, but no glow, puts it
// out, as it always was. The operations and describe have it with the
// environment, where it belongs; the scene's file has it in "render" as
// "studioKey", since an older Omablend refuses a file with an environment
// field it doesn't know, and every new scene has this one.
//
// The image is a local file, written relative to the scene's folder where
// it can be and read from there; in memory it is held as an absolute path,
// so Save As to another folder keeps it. A URL (anything with a scheme) or
// a Qt resource path makes the file fail to open. A missing, unreadable or
// oversized image doesn't: the scene opens, is lit by the studio instead,
// and check, render and the window say which file it is.
struct Environment {
    static constexpr double maxStrength = 100;
    static constexpr double maxRotation = 360;
    static constexpr double defaultSunHeight = 35;

    QString kind = "studio";
    QString image;
    double strength = 1;
    double rotation = 0;
    bool visible = false;
    double sunHeight = defaultSunHeight;
    QString key; // "on", "off", "auto", or empty for a scene that doesn't say.

    bool isStudio() const { return kind == "studio"; }
    bool isSky() const { return kind == "sky"; }
    bool isImage() const { return kind == "image"; }

    bool operator==(const Environment &other) const {
        return kind == other.kind && image == other.image && strength == other.strength
            && rotation == other.rotation && visible == other.visible && sunHeight == other.sunHeight && key == other.key;
    }
    bool operator!=(const Environment &other) const { return !(*this == other); }
};

namespace EnvironmentFile {
// The kinds, as the file names them.
QStringList kinds();
// What "key" may be.
QStringList keyChoices();

// The field as the file writes it, the image relative to folder where it
// can be (folder empty: as held). Empty for the default, and without "key",
// which the file has elsewhere.
QJsonObject toJson(const Environment &environment, const QString &folder = {});
// Reads the field into environment, or returns false with the key that is
// wrong in field. The image is kept as written: see resolve().
bool fromJson(const QJsonValue &value, Environment *environment, QString *field);

// Whether a path names a local file: no scheme ("https:", "file:"), no Qt
// resource (":/" or "qrc:"). A drive letter is not taken for a scheme.
bool isLocalPath(const QString &path);
// The image made absolute against folder, the scene's, when it is relative.
QString resolve(const QString &path, const QString &folder);
// The image as the file in folder writes it: relative where it lies under
// or beside folder, absolute otherwise.
QString relative(const QString &absolute, const QString &folder);

// What is wrong with the environment's image, or nothing: missing, not a
// file, unreadable or too large. For check, render and the window.
QString imageProblem(const Environment &environment);

// The environment for describe and check: its kind and settings, and for a
// sky its sun's direction and light; the image as held, and its problem.
QJsonObject describe(const Environment &environment);
} // namespace EnvironmentFile
