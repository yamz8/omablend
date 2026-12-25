#include "backend.h"

#include <QSet>
#include <algorithm>
#include <utility>

#include "backendparts.h"
#include "materialparts.h"

// Backend's several materials on one object (see materialparts.h).

using namespace backendparts;

namespace {
// The object's own part of this name. One that only a recipe brings is taken
// over as the recipe has it, and one there is none of yet starts plain.
MaterialPart partToEdit(const SceneObject &object, const QString &name) {
    const QVector<MaterialPart> shown = shownParts(object);
    const int at = partNamed(shown, name);
    MaterialPart part;
    if (at >= 0)
        part = shown[at];
    part.name = name;
    return part;
}
} // namespace

bool Backend::paint(int id, const QString &name, const std::function<void(MaterialPart &)> &edit, const QVector<int> &faces) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].hasMesh())
        return false;
    finishDrag();
    SceneObject object = m_objects[row];
    int number = 0;
    if (!name.isEmpty()) {
        if (!partNameProblem(name).isEmpty())
            return false;
        MaterialPart part = partToEdit(object, name);
        if (edit)
            edit(part);
        // How it is shaded stays the object's to say.
        part.material.shading = Shading::Auto;
        int at = partNamed(object.parts, name);
        if (at < 0) {
            if (object.parts.size() >= maxMaterialParts)
                return false;
            at = int(object.parts.size());
            object.parts << part;
        } else {
            object.parts[at] = part;
        }
        number = at + 1;
    }
    if (!faces.isEmpty()) {
        setPartOfFaces(&object.mesh, faces, number);
        // As with any change to its faces, it is no longer made from its
        // curve or its words, which know nothing of them.
        if (object.mesh != m_objects[row].mesh)
            object.mesh.makePlain();
    }
    if (object.parts == m_objects[row].parts && object.mesh == m_objects[row].mesh)
        return true;
    const Snapshot before = snapshot();
    m_objects[row] = object;
    changed(row);
    record(before);
    return true;
}

bool Backend::removePart(int id, const QString &name) {
    const int row = rowOf(id);
    const int at = row < 0 ? -1 : partNamed(m_objects[row].parts, name);
    if (at < 0)
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    const QSet<int> users = known().usersOfMaterial(m_objects[row].materialId) + QSet<int>{id};
    // The numbers after it move up, in the meshes of all that have the
    // material. One of those shared with an object of another material would
    // change what that one wears, so it is parted from it.
    QHash<QString, QSet<int>> meshes;
    for (int user : users)
        meshes[m_objects[rowOf(user)].meshId].insert(user);
    const auto moved = [at](int number) { return number == at + 1 ? 0 : number > at + 1 ? number - 1 : number; };
    QVector<int> rows;
    for (auto it = meshes.cbegin(); it != meshes.cend(); ++it) {
        PolyMesh mesh = m_objects[rowOf(*it.value().cbegin())].mesh;
        renumberParts(&mesh, moved);
        const QString meshId = users.contains(known().usersOfMesh(it.key())) ? it.key() : freshId();
        for (int user : it.value()) {
            SceneObject &object = m_objects[rowOf(user)];
            object.mesh = mesh;
            object.meshId = meshId;
            object.parts.removeAt(at);
            rows << rowOf(user);
        }
    }
    for (int each : std::as_const(rows))
        changed(each);
    record(before);
    return true;
}

bool Backend::renamePart(int id, const QString &name, const QString &to) {
    const int row = rowOf(id);
    const int at = row < 0 ? -1 : partNamed(m_objects[row].parts, name);
    if (at < 0 || !partNameProblem(to).isEmpty())
        return false;
    if (to == name)
        return true;
    if (partNamed(shownParts(m_objects[row]), to) >= 0)
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].parts[at].name = to;
    changed(row);
    record(before);
    return true;
}
