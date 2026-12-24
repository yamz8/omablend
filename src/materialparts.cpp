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
        parts += object.evaluated->parts;
    return parts;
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
