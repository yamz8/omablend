#include "materialparts.h"

#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "modifiers.h"

bool operator==(const MaterialPart &a, const MaterialPart &b) {
    return a.name == b.name && a.color == b.color && a.material == b.material;
}

QString partNameProblem(const QString &name) {
    if (name.isEmpty())
        return QStringLiteral("a part needs a name");
    if (name != name.trimmed() || name.size() > 100)
        return QStringLiteral("a part's name is at most 100 letters, with no space at either end");
    return {};
}

int partNamed(const QVector<MaterialPart> &parts, const QString &name) {
    for (qsizetype i = 0; i < parts.size(); ++i)
        if (parts[i].name == name)
            return int(i);
    return -1;
}

QVector<MaterialPart> shownParts(const SceneObject &object) {
    QVector<MaterialPart> parts = object.parts;
    if (!object.hasMesh() || object.modifiers.isEmpty())
        return parts;
    evaluatedMesh(object);
    if (object.evaluated && object.evaluated->holdsFor(object))
        parts += object.evaluated->broughtParts();
    return parts;
}

QString cameFrom(const SceneObject &object, const QString &name) {
    const int at = partNamed(shownParts(object), name);
    return at < object.parts.size() || !object.evaluated ? QString() : object.evaluated->looks.from.value(at);
}

namespace {
Attribute *worn(PolyMesh *mesh) {
    for (Attribute &one : mesh->attributes)
        if (one.name == materialAttribute && one.on == AttributeOn::Face && one.type == AttributeType::Whole)
            return &one;
    return nullptr;
}
const Attribute *worn(const PolyMesh &mesh) {
    const Attribute *one = attributeNamed(mesh, materialAttribute);
    return one && one->on == AttributeOn::Face && one->type == AttributeType::Whole ? one : nullptr;
}
} // namespace

QVector<int> partOfFaces(const PolyMesh &mesh, qsizetype count) {
    const Attribute *one = worn(mesh);
    if (!one || count < 1 || one->values.size() != mesh.faces.size())
        return {};
    QVector<int> parts(mesh.faces.size(), 0);
    bool any = false;
    for (qsizetype f = 0; f < parts.size(); ++f)
        if (const float value = std::round(one->values[f]); value >= 1 && value <= float(count)) {
            parts[f] = int(value);
            any = true;
        }
    return any ? parts : QVector<int>();
}

WornMaterials wornMaterials(const SceneObject &object) {
    WornMaterials worn;
    const WornMaterial own{0, {}, object.color, object.material};
    if (!object.hasMesh()) {
        worn.list << own;
        return worn;
    }
    const PolyMesh mesh = evaluatedMesh(object);
    const QVector<MaterialPart> parts = shownParts(object);
    const QVector<int> ofFaces = partOfFaces(mesh, parts.size());
    QVector<bool> seen(parts.size() + 1, false);
    for (int part : ofFaces)
        seen[part] = true;
    if (ofFaces.isEmpty() || seen[0])
        worn.list << own;
    for (qsizetype i = 0; i < parts.size(); ++i)
        if (seen[i + 1])
            worn.list << WornMaterial{int(i) + 1, parts[i].name, parts[i].color, parts[i].material};
    if (worn.list.size() > 1)
        worn.ofFaces = ofFaces;
    return worn;
}

QVariantList wornMap(const SceneObject &object) {
    // Said of every object at every change, and nearly all have one material.
    if (!object.hasMesh() || (object.parts.isEmpty() && object.modifiers.isEmpty()))
        return {};
    const WornMaterials worn = wornMaterials(object);
    if (worn.list.size() == 1 && worn.list.first().part == 0)
        return {};
    const int count = int(shownParts(object).size());
    QVariantList list;
    for (const WornMaterial &one : worn.list) {
        const SurfaceMaterial &m = one.material;
        list << QVariantMap{{"part", one.part}, {"count", count}, {"color", one.color}, {"metallic", m.metallic}, {"roughness", m.roughness},
                            {"emission", m.emission}, {"transmission", m.transmission}, {"ior", m.ior}, {"clearcoat", m.layers.clearcoat},
                            {"clearcoatRoughness", m.layers.clearcoatRoughness}, {"texture", textureMap(m.texture)},
                            {"vary", m.vary.isSet() ? varyMap(m.vary, VaryStance::of(object)) : QVariantMap()}};
    }
    return list;
}

Mesh trianglesOfPart(const Mesh &surface, const QVector<int> &ofFaces, int part) {
    if (ofFaces.isEmpty())
        return surface;
    Mesh made;
    QVector<int> moved(surface.positions.size(), -1);
    for (qsizetype t = 0; t < surface.faceOf.size(); ++t) {
        if (ofFaces.value(surface.faceOf[t]) != part)
            continue;
        made.faceOf << surface.faceOf[t];
        for (int c = 0; c < 3; ++c) {
            const quint32 from = surface.indices[3 * t + c];
            if (moved[from] < 0) {
                moved[from] = int(made.positions.size());
                made.positions << surface.positions[from];
                made.normals << surface.normals[from];
                if (!surface.texcoords.isEmpty())
                    made.texcoords << surface.texcoords[from];
                if (!surface.tangents.isEmpty())
                    made.tangents << surface.tangents[from], made.binormals << surface.binormals[from];
            }
            made.indices << quint32(moved[from]);
        }
    }
    return made;
}

int highestPart(const PolyMesh &mesh) {
    for (const Attribute &one : mesh.attributes)
        if (one.name == materialAttribute && one.on == AttributeOn::Face && one.type == AttributeType::Whole && !one.values.isEmpty())
            return int(*std::max_element(one.values.cbegin(), one.values.cend()));
    return 0;
}

void setPartOfFaces(PolyMesh *mesh, const QVector<int> &faces, int part) {
    Attribute *one = worn(mesh);
    if (!one) {
        if (part == 0)
            return;
        // Another sort of thing by that name would hide this one.
        mesh->attributes.removeIf([](const Attribute &other) { return other.name == materialAttribute; });
        mesh->attributes << Attribute{materialAttribute, AttributeOn::Face, AttributeType::Whole, QVector<float>(mesh->faces.size(), 0)};
        one = &mesh->attributes.last();
    }
    for (int face : faces)
        if (face >= 0 && face < one->values.size())
            one->values[face] = float(part);
    // None at all is said by not saying it.
    if (std::all_of(one->values.cbegin(), one->values.cend(), [](float value) { return value == 0; }))
        *mesh = withoutParts(*mesh);
}

void wearParts(PolyMesh *mesh, const QVector<int> &ofFaces) {
    mesh->attributes.removeIf([](const Attribute &one) { return one.name == materialAttribute; });
    if (std::all_of(ofFaces.cbegin(), ofFaces.cend(), [](int part) { return part == 0; }))
        return;
    mesh->attributes << Attribute{materialAttribute, AttributeOn::Face, AttributeType::Whole, QVector<float>(ofFaces.cbegin(), ofFaces.cend())};
}

void renumberParts(PolyMesh *mesh, const std::function<int(int)> &to) {
    if (Attribute *one = worn(mesh))
        for (float &value : one->values)
            value = float(to(int(std::clamp(std::round(value), 0.0f, 1e6f))));
}

PolyMesh withoutParts(PolyMesh mesh) {
    if (worn(std::as_const(mesh)))
        mesh.attributes.removeIf([](const Attribute &one) { return one.name == materialAttribute; });
    return mesh;
}

void forEachTexture(SceneObject *object, const std::function<void(SceneTexture &)> &with) {
    with(object->material.texture);
    // Left alone when there are none, as asking would part shared data.
    if (!object->parts.isEmpty())
        for (MaterialPart &part : object->parts)
            with(part.material.texture);
}

void forEachTexture(const SceneObject &object, const std::function<void(const SceneTexture &)> &with) {
    with(object.material.texture);
    for (const MaterialPart &part : object.parts)
        with(part.material.texture);
}
