#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <charconv>

#include "backend.h"
#include "cuts.h"

// What the files that read and write a .omablend file share, and nothing else
// should.

namespace scenefile {

// A float as the shortest decimal that reads back as the same float, so the
// file says 0.1 rather than 0.10000000149011612 and still round-trips exactly.
double shortest(float value);

QJsonArray toArray(const QVector3D &vector);

bool fromArray(const QJsonValue &value, QVector3D *vector);

QString colorName(const QColor &color);

// The fields each part of the file has. Anything else in it is kept aside.
inline const QStringList rootFields{"format", "version", "objects", "meshes", "materials", "render", "environment", "animation", "collections", "rules", "recipes"};

inline const QStringList objectFields = QStringList{"id", "material", "name",      "kind",     "position", "rotation", "scale",   "color",
                               "mesh",      "visible",  "metallic", "roughness", "emission", "shading",
                               "transmission", "ior",
                               "texture",   "vary", "parts",    "modifiers", "hair", "particles", "parent",  "collection", "tracks", "ground", "numbers", "shapes", "drives", "within", "follow", "reach", "aim", "along",   "light",   "camera", "length"} + layerFields();

inline const QStringList materialFields = QStringList{"color", "metallic", "roughness", "emission", "transmission", "ior", "shading", "texture", "vary", "parts"} + layerFields();

inline const QStringList lightFields{"strength", "angle", "shadows", "width", "height", "shape"};

inline const QStringList cameraFields{"fov", "height", "active", "focus", "blur"};

inline const QStringList renderFields{"width", "height", "background", "transparent", "exposure", "view", "whiteBalance", "shutter", "halo", "studioKey"};

inline const QStringList animationFields{"first", "last", "fps"};

using Parts = QVector<QPair<QString, QStringList>>;

inline const Parts rootParts{{"render", renderFields}, {"animation", animationFields}};

inline const Parts objectParts{{"light", lightFields}, {"camera", cameraFields}};

// What json has beyond these fields, those of its parts under the part's
// own name.
QJsonObject unknownIn(const QJsonObject &json, const QStringList &fields, const Parts &parts);

// Puts back what unknownIn() took, never over a field that is written.
void addUnknown(QJsonObject *json, const QJsonObject &unknown, const Parts &parts);

// A light's or camera's own settings, only those that differ from a new
// one's, so a file says no more than it must.
void writeStaging(const SceneObject &object, QJsonObject *entry);

// The settings a light or camera entry has, each checked, or false with the
// field that is wrong.
bool readStaging(const QJsonObject &entry, SceneObject *object, QString *field);

// The recipes a file's modifiers wear, each written once, in "recipes", by its
// name. Two that differ under one name, as two merged scenes can have, get
// names that differ too.
class RecipeTable {
public:
    QString nameOf(const std::shared_ptr<const Recipe> &recipe);
    QJsonObject json;

private:
    QVector<QPair<std::shared_ptr<const Recipe>, QString>> m_named;
};
using ReadRecipes = QHash<QString, std::shared_ptr<const Recipe>>;
bool recipesFromJson(const QJsonValue &value, ReadRecipes *recipes, QString *why);

QJsonArray modifiersToJson(const QVector<Modifier> &modifiers, RecipeTable *recipes);

// The object's "modifiers", each checked, or false with what was wrong.
bool modifiersFromJson(const QJsonValue &value, const QString &number, const ReadRecipes &recipes, QVector<Modifier> *modifiers,
                       SceneError *error);

// An object's numbers, formulas and path (see rig.h), only those it has.
void rigToJson(const Rig &rig, QJsonObject *entry);
// Reads them, or false with the field that is wrong.
bool rigFromJson(const QJsonObject &entry, Rig *rig, QString *field);

QJsonArray tracksToJson(const QVector<Track> &tracks);

// The object's "tracks", each checked against the object, or false with
// what was wrong.
bool tracksFromJson(const QJsonValue &value, const SceneObject &object, const QString &number, QVector<Track> *tracks,
                    SceneError *error);

QJsonObject timingToJson(const Timing &timing);

bool timingFromJson(const QJsonValue &value, Timing *timing, QString *field);

QJsonObject renderToJson(const RenderSettings &render);

bool renderFromJson(const QJsonValue &value, RenderSettings *render, QString *field);

// An object's colour and material, as its entry or the scene's "materials"
// holds them. Only what differs from the default is written, so a plain
// object stays a few lines.
QJsonObject materialToJson(const QColor &color, const SurfaceMaterial &material);

// Reads them back. False with the field at fault: a material field is a
// number in its range, or left out for the default; one out of range is
// refused rather than quietly clamped.
bool materialFromJson(const QJsonObject &entry, QColor *color, SurfaceMaterial *material, QString *field);

// The other materials an object has (see materialparts.h), in just the same way.
QJsonArray partsToJson(const QVector<MaterialPart> &parts);
bool partsFromJson(const QJsonValue &value, QVector<MaterialPart> *parts, QString *field);

// What the boolean modifiers name, by lasting id: refused where it isn't
// there, has no surface, or leads back to the object.
bool readCuts(QVector<SceneObject> *read, SceneError *error);

} // namespace scenefile
