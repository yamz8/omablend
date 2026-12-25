#pragma once

#include <QColor>
#include <QJsonObject>
#include <QMetaType>
#include <QMatrix4x4>
#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>

#include <memory>
#include <vector>

struct SceneObject;

// Hair, fur or grass on an object's surface.
//
// It belongs to the object and grows from its mesh as the modifiers leave it.
// Where each strand is rooted is worked out on the mesh at rest, with no bone
// turned and no shape added, and kept as a face and a place within it, so a
// strand stays on the same spot of the skin however that is bent. Nothing is
// drawn by chance: a strand is a function of its number and the seed, so the
// same hair comes out every time and on any number of threads, and asking for
// more strands adds to those there were.
//
// The strands are no part of the mesh. They are a list beside it, of a few
// points each, which every renderer turns into what it draws.

struct Hair {
    // An object may have several, as a coat and a mane, told apart by name.
    QString name = QStringLiteral("Hair");
    // How many there are, or, when density is above 0, how many to a square
    // unit of the surface.
    int strands = defaultStrands;
    float density = 0;
    // In scene units at the object's own scale, 0 for what suits the object
    // and how densely it grows. The thickness is from side to side, and the
    // tip's below 0 follows the root's.
    float length = 0, thickness = 0, tipThickness = -1;
    // The way it lies, in the object's own axes, or none; or by the name of a
    // Vector3 attribute that says it at each place.
    QVector3D comb;
    QString combBy;
    // How far it stands off the surface, in degrees, below 0 for what suits:
    // upright, or 35 where it is combed.
    float lift = -1;
    // How far it hangs, curls, waves and gathers in tufts, each from 0 to 1;
    // how many turns a curl or a wave makes along a strand; and about how many
    // strands make a tuft.
    float droop = 0, curl = 0, wave = 0, clump = 0;
    float turns = 3;
    int clumpSize = 40;
    float random = 0.3f;
    // The tip's is not valid where it is the root's.
    QColor color{"#6b4a30"}, tipColor;
    float roughness = 0.3f;
    int seed = 1;
    // Where it grows: how thickly, by a painted attribute from 0 to 1, how
    // long, by another, and on which of the object's materials; empty for
    // everywhere alike.
    QString where, lengthBy, part;

    static constexpr int defaultStrands = 20000;

    bool operator==(const Hair &other) const {
        return name == other.name && strands == other.strands && density == other.density && length == other.length
            && thickness == other.thickness && tipThickness == other.tipThickness && comb == other.comb && combBy == other.combBy
            && lift == other.lift && droop == other.droop && curl == other.curl && wave == other.wave && clump == other.clump
            && turns == other.turns && clumpSize == other.clumpSize && random == other.random && color == other.color
            && tipColor == other.tipColor && roughness == other.roughness && seed == other.seed && where == other.where
            && lengthBy == other.lengthBy && part == other.part;
    }
    bool operator!=(const Hair &other) const { return !(*this == other); }

    QColor tip() const { return tipColor.isValid() ? tipColor : color; }
    // Whether the two grow the same strands, whatever their colours.
    bool sameShape(const Hair &other) const;
};

constexpr int maxHairs = 8;               // On one object.
constexpr int maxStrands = 200000;        // Of one of them.
constexpr int maxShownStrands = 40000;    // Of one of them, in the window and the quick render.
constexpr float maxHairLength = 1000;

// As the file and the operation have it: only what isn't as it starts.
QJsonObject hairToJson(const Hair &hair);
// Reads what is given over `hair`. False, with why in English, when a field is
// out of its bounds or none of a hair's.
bool hairFromJson(const QJsonObject &json, Hair *hair, QString *why);

// The strands of one hair, all with as many points, in the space hairPlace()
// puts in the scene.
struct HairStrands {
    int count = 0;
    int each = 0;              // How many points a strand has.
    std::vector<float> points; // x, y, z and half the thickness, strand by strand.
    std::vector<QVector3D> normals; // The way out of the skin at each root.
    QVector3D low, high;       // The box round them.
    float length = 0, thickness = 0; // As they came out, for what was left to suit.
    int seed = 0;

    const float *strand(int i) const { return points.data() + size_t(i) * size_t(each) * 4; }
    // From 0 to 1, for telling a strand's shade from its neighbours'.
    float shade(int i) const;
};

Q_DECLARE_METATYPE(std::shared_ptr<const HairStrands>)

// The strands of the object's hair of this number, as it is shown: null when it
// has none or nothing grows. Kept, so asking again costs next to nothing, and
// what is alike shares one list.
std::shared_ptr<const HairStrands> hairStrands(const SceneObject &object, int which);

// Where the strands go in the scene. Their lengths are the scene's own, so only
// what the scale has changed by since rest is left of it here.
QMatrix4x4 hairPlace(const SceneObject &object);

// What is wrong with each of them, in English, or empty: an attribute or a
// material that isn't there, or nowhere for it to grow.
QStringList hairTroubles(const SceneObject &object);

// In a few words, as "20000 strands 0.12 long".
QString hairWords(const SceneObject &object, int which);
