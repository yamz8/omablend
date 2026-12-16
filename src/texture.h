#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

struct SceneObject;

// An image on an object's surface, as the "texture" field of a mesh object
// in a scene file holds it:
//
//   "texture": {"image": "wood.png", "normal": "wood-normal.png",
//               "roughness": "wood-rough.png", "size": 1.0, "rotation": 0}
//
// "image" is the colour image, multiplied with the object's colour (white
// leaves it as it is); "normal" a tangent-space normal map; "roughness" a
// grey map multiplied with the material's roughness. Each is a path, stored
// relative to the scene file where it can be (see sceneimage.h), or a
// builtin pattern, "builtin:wood". A builtin image brings its own normal and
// roughness maps unless the texture names others. "size" is the scene units
// one tile covers, whatever the object's scale; left out, a file's image
// covers 1 and a builtin its natural size. "rotation" turns the image on the
// surface, in degrees. Only "image" is needed. The colour image is sRGB,
// the maps linear.
struct SceneTexture {
    static constexpr float maxSize = 10000;
    static constexpr float minSize = 0.001f;
    QString image, normal, roughness;
    float size = 0; // 0: not given, the image's own default.
    float rotation = 0;

    bool isSet() const { return !image.isEmpty(); }
    // The scene units one tile covers.
    float tileSize() const;
    // The maps drawn, the builtin's own where none is named: empty for none.
    QString normalMap() const;
    QString roughnessMap() const;
    // Whether the pattern keeps its rows level on walls (see
    // builtinimages::upright()); false for a file.
    bool upright() const;

    bool operator==(const SceneTexture &other) const {
        return image == other.image && normal == other.normal && roughness == other.roughness && size == other.size
            && rotation == other.rotation;
    }
    bool operator!=(const SceneTexture &other) const { return !(*this == other); }
};

// The field as a file holds it: paths relative to folder (see
// sceneimage::relative()), size and rotation only when given.
QJsonObject textureToJson(const SceneTexture &texture, const QString &folder = QString());

// Reads the field, paths as written. False with *why (a sentence, naming the
// key, such as "texture.size must be ...") for one that isn't an object, has
// no image, a key it doesn't know, a path that is a URL or an unknown
// builtin, or a number of the wrong type or out of range; *key is the key
// at fault ("image", "size", ...).
bool textureFromJson(const QJsonValue &value, SceneTexture *texture, QString *key = nullptr, QString *why = nullptr);

// Every image path in it resolved from folder (sceneimage::absolute()), or
// made relative to it (sceneimage::relative()).
SceneTexture absoluteTexture(const SceneTexture &texture, const QString &folder);
SceneTexture relativeTexture(const SceneTexture &texture, const QString &folder);

// For QML: {"image", "normal", "roughness": absolute paths or builtins as
// drawn, maps included, "" for none; "size": the tile size, "rotation",
// "upright"}, or an empty map for no texture.
QVariantMap textureMap(const SceneTexture &texture);

// What describe and check report: null for no texture, else {"image",
// "normal", "roughness" (the maps drawn, a builtin's own included, as paths
// relative to folder, or null for none), "size" (the tile size),
// "rotation", and "missing": [{"field", "path", "status"}] for each that
// can't be read}.
QJsonValue textureReport(const SceneTexture &texture, const QString &folder);
// "builtin:wood, tile 1 (normal and roughness maps)" or the like, and
// "; image missing: oak.png" for each that can't be read.
QString textureText(const QJsonValue &report);

// A sentence for each image the objects' textures name that can't be read,
// "Floor's texture image oak.png is missing", its path relative to folder.
QStringList missingImages(const QVector<SceneObject> &objects, const QString &folder);

// textureFields() with, for each of "image", "normal" and "roughness" that
// is named, "<field>Status": "ok", "missing", "unreadable" or "too large"
// (sceneimage::probe()), and "missing", the first field that can't be read
// or "".
QVariantMap textureStatus(const SceneTexture &texture);

// What the panel and describe show: {"image", "normal", "roughness" (as
// stored, "" for none), "size" (the tile size), "sizeGiven", "rotation",
// "builtin" (its name, or "")}.
QVariantMap textureFields(const SceneTexture &texture);
