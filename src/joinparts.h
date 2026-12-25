#pragma once

#include <QString>
#include <QVector3D>
#include <QVector>

#include "materialparts.h"
#include "meshboolean.h"

struct SceneObject;

// How the materials of one solid come along when it is joined to another, or
// cuts it, for a boolean that is baked and one that stays a modifier alike.
//
// What comes from the other solid keeps the material it had. The other's own
// becomes one of the object's parts (see materialparts.h), named after the
// other: unless it looks just like the object's own, or like a part there is,
// which its faces then wear. The other's parts come by their names. Where the
// object has another by that name that looks the same they are one, and where
// that looks different the one that comes is numbered: "Legs 2". Only those
// that some face of the result wears come at all.

// What a solid brings: how it looks itself, by its object's name, then its
// parts; and which of them each face of it wears, empty when all wear the first.
struct Brought {
    QVector<MaterialPart> looks;
    QVector<int> ofFaces;

    bool operator==(const Brought &other) const { return looks == other.looks && ofFaces == other.ofFaces; }
};

// How the object looks itself, without a name.
MaterialPart ownLook(const SceneObject &object);
// What the object brings, as it is seen with its modifiers.
Brought broughtBy(const SceneObject &object);

// What one join came to: which of the other's looks some face wears, and the
// number each has now. The faces hold for as long as these do, whatever the
// colours become.
struct Joining {
    QVector<bool> seen;
    QVector<int> numbers;
    // Whether texture coordinates were laid for what had none.
    bool laid = false;

    bool operator==(const Joining &other) const { return seen == other.seen && numbers == other.numbers && laid == other.laid; }
};

// Adds the looks that are seen to the object's parts, and says the number each
// has there. False when there would be more than an object can have.
bool takeLooks(const MaterialPart &own, const QVector<MaterialPart> &looks, const QVector<bool> &seen, QVector<MaterialPart> *parts,
               QVector<int> *numbers);

// meshBoolean() with what b brings, whose faces are numbered anew. a's are
// numbered by *parts, which gets those that come. Both are in the space of a,
// whose object has this scale. Fails as meshBoolean() does, and as `crowded`.
ShapeResult joinWithLooks(const PolyMesh &a, PolyMesh b, BooleanKind kind, const Brought &brought, const QVector3D &scale,
                          const MaterialPart &own, QVector<MaterialPart> *parts, Joining *joining = nullptr);
