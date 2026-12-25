#include "joinparts.h"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <functional>

#include "attributes.h"
#include "backend.h"
#include "modifiers.h"
#include "texcoords.h"
#include "textureexport.h"

MaterialPart ownLook(const SceneObject &object) {
    MaterialPart own{{}, object.color, object.material};
    // How it is shaded stays the whole object's to say.
    own.material.shading = Shading::Auto;
    return own;
}

Brought broughtBy(const SceneObject &object) {
    Brought brought;
    MaterialPart own = ownLook(object);
    // An object may be called anything, a part not quite.
    own.name = object.name.left(100).trimmed();
    if (own.name.isEmpty())
        own.name = QStringLiteral("Joined");
    brought.looks << own;
    const PolyMesh mesh = evaluatedMesh(object);
    const QVector<MaterialPart> parts = shownParts(object);
    brought.looks += parts;
    brought.ofFaces = partOfFaces(mesh, parts.size());
    return brought;
}

namespace {
bool alike(const MaterialPart &a, const MaterialPart &b) { return a.color == b.color && a.material == b.material; }

// Gives a mesh that has no texture coordinates those its textures would be
// laid by, for one tile to a scene unit, as a material's own size and turn
// are added when it is drawn. A mesh has them on all of its faces or on none,
// and those of the other solid would leave these with none.
void layOut(PolyMesh *mesh, const QVector3D &scale, const std::function<const SceneTexture *(int)> &textureOf) {
    const QVector<int> parts = partOfFaces(*mesh, 1000000);
    QHash<int, QVector<QVector<QVector2D>>> laid;
    QVector<float> values;
    values.reserve(mesh->faces.cornerCount() * 2);
    for (int f = 0; f < mesh->faces.size(); ++f) {
        const int part = parts.value(f);
        const SceneTexture *texture = textureOf(part);
        const bool lies = texture && texture->isSet() && !liesOnce(texture->fit);
        if (lies && !laid.contains(part)) {
            TextureMapping mapping = textureMapping(QString(), scale, *texture);
            mapping.size = 1;
            mapping.rotation = 0;
            laid.insert(part, textureCoordinates(*mesh, mapping));
        }
        for (int c = 0; c < std::as_const(mesh->faces)[f].size(); ++c) {
            const QVector2D at = lies ? laid[part][f][c] : QVector2D();
            values << at.x() << at.y();
        }
    }
    mesh->attributes.removeIf([](const Attribute &one) { return one.name == uvName; });
    mesh->attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, values};
}
} // namespace

bool takeLooks(const MaterialPart &own, const QVector<MaterialPart> &looks, const QVector<bool> &seen, QVector<MaterialPart> *parts,
               QVector<int> *numbers) {
    numbers->fill(0, looks.size());
    for (int i = 0; i < looks.size(); ++i) {
        const MaterialPart &look = looks[i];
        if (!seen.value(i))
            continue;
        if (i == 0) {
            if (alike(look, own))
                continue;
            // Its name is only its object's, so any that looks so will do:
            // ten bolts of steel are of one steel.
            const auto same = std::find_if(parts->cbegin(), parts->cend(), [&](const MaterialPart &one) { return alike(one, look); });
            if (same != parts->cend()) {
                (*numbers)[i] = int(same - parts->cbegin()) + 1;
                continue;
            }
        }
        for (int n = 1; (*numbers)[i] == 0; ++n) {
            MaterialPart named = look;
            if (n > 1)
                named.name = look.name.left(90).trimmed() + ' ' + QString::number(n);
            const int at = partNamed(*parts, named.name);
            if (at >= 0 && !alike((*parts)[at], look))
                continue;
            if (at < 0) {
                if (parts->size() >= maxMaterialParts)
                    return false;
                *parts << named;
            }
            (*numbers)[i] = at < 0 ? int(parts->size()) : at + 1;
        }
    }
    return true;
}

ShapeResult joinWithLooks(const PolyMesh &a, PolyMesh b, BooleanKind kind, const Brought &brought, const QVector3D &scale,
                          const MaterialPart &own, QVector<MaterialPart> *parts, Joining *joining) {
    const auto crowded = [] {
        ShapeResult result;
        result.error = QStringLiteral("together they have more than %1 materials, the most one object can have").arg(maxMaterialParts);
        result.crowded = true;
        return result;
    };
    Joining came;
    came.seen.fill(false, brought.looks.size());
    for (int f = 0; f < b.faces.size(); ++f)
        came.seen[brought.ofFaces.value(f)] = true;
    // Tried with every one its faces wear, before it is known which are left.
    QVector<MaterialPart> tried = *parts;
    if (!takeLooks(own, brought.looks, came.seen, &tried, &came.numbers)) {
        // Then with numbers that needn't be parts, to see which those are.
        for (int i = 0; i < came.numbers.size(); ++i)
            came.numbers[i] = int(parts->size()) + 1 + i;
    }
    QVector<int> ofFaces;
    for (int f = 0; f < b.faces.size(); ++f)
        ofFaces << came.numbers[brought.ofFaces.value(f)];
    wearParts(&b, ofFaces);
    PolyMesh first = a;
    // A number that names no part is the object's own, and is not to be taken
    // for one of those that come.
    const int had = int(parts->size());
    if (highestPart(first) > had)
        renumberParts(&first, [had](int number) { return number > had ? 0 : number; });

    if (const bool laidA = ownTextureCoordinates(first), laidB = ownTextureCoordinates(b); laidA != laidB) {
        if (laidB && (own.material.texture.isSet()
                      || std::any_of(parts->cbegin(), parts->cend(), [](const MaterialPart &one) { return one.material.texture.isSet(); }))) {
            layOut(&first, scale, [&](int part) { return part == 0 ? &own.material.texture : &(*parts)[part - 1].material.texture; });
            came.laid = true;
        } else if (laidA && std::any_of(brought.looks.cbegin(), brought.looks.cend(), [](const MaterialPart &one) { return one.material.texture.isSet(); })) {
            layOut(&b, scale, [&](int part) {
                const qsizetype look = came.numbers.indexOf(part);
                return look < 0 ? nullptr : &brought.looks[look].material.texture;
            });
            came.laid = true;
        }
    }

    ShapeResult result = meshBoolean(first, b, kind);
    if (!result.ok())
        return result;
    // Those no face is left of don't come.
    QSet<int> left;
    for (int number : partOfFaces(result.mesh, 1000000))
        left.insert(number);
    for (int i = 0; i < came.seen.size(); ++i)
        came.seen[i] = came.seen[i] && (came.numbers[i] == 0 || left.contains(came.numbers[i]));
    const QVector<int> before = came.numbers;
    tried = *parts;
    if (!takeLooks(own, brought.looks, came.seen, &tried, &came.numbers))
        return crowded();
    if (came.numbers != before)
        renumberParts(&result.mesh, [&](int number) {
            for (int i = 0; i < before.size(); ++i)
                if (number > had && came.seen[i] && before[i] == number)
                    return came.numbers[i];
            return number;
        });
    *parts = tried;
    if (joining)
        *joining = came;
    return result;
}
