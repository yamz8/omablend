#pragma once

#include <QColor>
#include <QString>
#include <QVariantList>
#include <QVector>
#include <functional>

#include "materiallayers.h"
#include "meshes.h"
#include "texture.h"
#include "vary.h"

struct SceneObject;

// How an object's surface looks beyond its colour: how metallic it is and
// how rough, from 0 to 1, how strongly it glows in its own colour, from 0
// up, and how its faces are shaded. The defaults look as objects did before
// there were materials.
struct SurfaceMaterial {
    static constexpr float defaultRoughness = 0.6f;
    // Far brighter than anything needs; a guard against a typo of a few
    // extra digits rather than a limit anyone should meet.
    static constexpr float maxEmission = 1000;
    float metallic = 0;
    float roughness = defaultRoughness;
    float emission = 0;
    // How much light goes through rather than being scattered, 0 for none to
    // 1 for clear glass, tinted by the colour; and how strongly it bends
    // there: 1 not at all, water 1.33, glass 1.5, diamond 2.4.
    static constexpr float defaultIor = 1.5f, minIor = 1, maxIor = 3;
    float transmission = 0;
    float ior = defaultIor;
    Shading shading = Shading::Auto;
    // A clear coat, a sheen and light under the skin (see materiallayers.h).
    MaterialLayers layers;
    // An image on the surface (see texture.h); unset for none.
    SceneTexture texture;
    // What changes over the surface by itself (see vary.h).
    MaterialVary vary;

    bool isDefault() const { return *this == SurfaceMaterial(); }
    bool operator==(const SurfaceMaterial &other) const {
        return metallic == other.metallic && roughness == other.roughness && emission == other.emission
            && transmission == other.transmission && ior == other.ior && shading == other.shading
            && layers == other.layers && texture == other.texture && vary == other.vary;
    }
    bool operator!=(const SurfaceMaterial &other) const { return !(*this == other); }
};

// Several materials on one object: a chair's seat and its legs, a window's
// frame and its pane.
//
// An object has its own colour and material, and may have `parts`, each a
// material with a name. Which faces wear which is said by the mesh, in the
// whole-number face attribute "material" (see attributes.h): 1 for the first
// part, 2 for the second, and 0, or no such attribute, for the object's own.
// So it comes through every edit, modifier and cut as attributes do.
//
// In a scene file the parts stand with the rest of the material, and are
// shared with it:
//
//   "parts": [{"name": "Legs", "color": "#3a2a1c", "metallic": 1}]
//
// A recipe names materials as well (see recipe.h). A part of the object with
// the same name takes the place of the recipe's; the others are shown as the
// recipe has them, and come after the object's own parts.
struct MaterialPart {
    QString name;
    QColor color{"#b8bcc4"};
    // How it is shaded stays the whole object's to say.
    SurfaceMaterial material;
};
constexpr int maxMaterialParts = 64;
inline const QString materialAttribute = QStringLiteral("material");

bool operator==(const MaterialPart &a, const MaterialPart &b);
inline bool operator!=(const MaterialPart &a, const MaterialPart &b) { return !(a == b); }

// Whether a part can be called this, and why not in English.
QString partNameProblem(const QString &name);
// The place of the part of this name, from 0, or -1.
int partNamed(const QVector<MaterialPart> &parts, const QString &name);

// What the object is shown with: its own parts, then those its recipes bring
// and those of the solids joined into it (see joinparts.h).
QVector<MaterialPart> shownParts(const SceneObject &object);
// The lasting id of the object that brings the part, which is where to change
// it, or empty for one of the object's own or a recipe's.
QString cameFrom(const SceneObject &object, const QString &name);

// One material as it is worn: what to draw, trace or export an object in, a
// piece for each. Every one of them but the first is a part's.
struct WornMaterial {
    int part = 0; // 0 for the object's own.
    QString name; // The part's, empty for the object's own.
    QColor color;
    SurfaceMaterial material;
};
struct WornMaterials {
    // Those some face wears, in order; always at least one.
    QVector<WornMaterial> list;
    // The part of each face of evaluatedMesh(), empty when there is only one.
    QVector<int> ofFaces;
};
WornMaterials wornMaterials(const SceneObject &object);
// The same for QML, each {"part", "count" (how many parts there are), "color",
// "metallic", ..., "texture"}: empty for an object in its own material alone,
// which is drawn from its own roles.
QVariantList wornMap(const SceneObject &object);

// The triangles of a surface whose faces wear this part, with the points they
// use. Cut from the whole surface after its normals are made, so that it is as
// smooth across the seam as it is elsewhere.
Mesh trianglesOfPart(const Mesh &surface, const QVector<int> &ofFaces, int part);

// The part each face of a mesh wears, 1 for the first of `count`, 0 for the
// object's own material; empty when every face wears that one. A number that
// names no part is 0.
QVector<int> partOfFaces(const PolyMesh &mesh, qsizetype count);
// The highest number any face has, whether or not there is such a part.
int highestPart(const PolyMesh &mesh);
// Has these faces wear a part, by its number.
void setPartOfFaces(PolyMesh *mesh, const QVector<int> &faces, int part);
// Has every face wear the part said for it, one number for each face.
void wearParts(PolyMesh *mesh, const QVector<int> &ofFaces);
// Every number in the mesh's "material" given another, by `to`.
void renumberParts(PolyMesh *mesh, const std::function<int(int)> &to);
// The mesh without its "material".
PolyMesh withoutParts(PolyMesh mesh);

// Every texture the object has, its own first and then its parts'.
void forEachTexture(SceneObject *object, const std::function<void(SceneTexture &)> &with);
void forEachTexture(const SceneObject &object, const std::function<void(const SceneTexture &)> &with);
