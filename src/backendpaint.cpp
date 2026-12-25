#include "backend.h"

#include <QSet>
#include <algorithm>
#include <utility>

#include "backendparts.h"
#include "materialparts.h"
#include "modifiers.h"

// Backend's several materials on one object (see materialparts.h).

using namespace backendparts;

namespace backendparts {

MaterialPart partToEdit(const SceneObject &object, const QString &name) {
    const QVector<MaterialPart> shown = shownParts(object);
    const int at = partNamed(shown, name);
    MaterialPart part;
    if (at >= 0)
        part = shown[at];
    part.name = name;
    return part;
}

int putPart(SceneObject *object, MaterialPart part) {
    // How it is shaded stays the object's to say.
    part.material.shading = Shading::Auto;
    int at = partNamed(object->parts, part.name);
    if (at >= 0) {
        object->parts[at] = part;
        return at + 1;
    }
    if (object->parts.size() >= maxMaterialParts)
        return 0;
    object->parts << part;
    return int(object->parts.size());
}

} // namespace backendparts

bool Backend::paint(int id, const QString &name, const std::function<void(MaterialPart &)> &edit, const QVector<int> &faces) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].hasMesh())
        return false;
    finishDrag();
    SceneObject object = m_objects[row];
    // The faces' numbers are the mesh's and what they mean is the material's,
    // so those that share the one and not the other are strangers here.
    const QSet<int> users = known().usersOfMaterial(object.materialId) + QSet<int>{id};
    const QSet<int> strangers = known().usersOfMesh(object.meshId) - users;
    int number = 0;
    if (!name.isEmpty()) {
        if (!partNameProblem(name).isEmpty())
            return false;
        // One that comes with a joined solid is that object's to change.
        if (!cameFrom(object, name).isEmpty())
            return false;
        const qsizetype had = object.parts.size();
        MaterialPart part = partToEdit(object, name);
        if (edit)
            edit(part);
        number = putPart(&object, part);
        if (number == 0)
            return false;
        // In a mesh it shares, faces may have this number already for what it
        // is to another: they aren't what was asked to be painted.
        if (number > had && !faces.isEmpty() && !strangers.isEmpty()
            && std::any_of(strangers.cbegin(), strangers.cend(), [&](int other) { return std::as_const(m_objects)[rowOf(other)].parts.size() >= number; }))
            renumberParts(&object.mesh, [had](int each) { return each > had ? 0 : each; });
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
    QVector<int> rows{row};
    // Its faces now wear what the strangers' shouldn't, so the mesh is parted
    // from theirs, and stays shared among those that wear the same.
    if (object.mesh != m_objects[row].mesh && !strangers.isEmpty()) {
        const QSet<int> together = known().usersOfMesh(object.meshId) & users;
        object.meshId = freshId();
        for (int user : together)
            if (user != id) {
                m_objects[rowOf(user)].mesh = object.mesh;
                m_objects[rowOf(user)].meshId = object.meshId;
                rows << rowOf(user);
            }
    }
    m_objects[row] = object;
    for (int each : std::as_const(rows))
        changed(each);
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
    if (m_partOf == id && m_part == name)
        m_part = to;
    changed(row);
    record(before);
    return true;
}

// The one the window's panel shows and changes. It is only ever one object's,
// so with several selected, or another, it is that object's own again.
QString Backend::materialPart() const {
    const int row = rowOf(m_partOf);
    if (m_part.isEmpty() || row < 0 || m_selectedId != m_partOf || m_selected.size() != 1 || partNamed(shownParts(m_objects[row]), m_part) < 0
        || !cameFrom(m_objects[row], m_part).isEmpty())
        return {};
    return m_part;
}

void Backend::setMaterialPart(const QString &name) {
    if (name == materialPart())
        return;
    // What a joined solid brings is chosen, and changed, on that object.
    if (const int row = rowOf(m_selectedId); row >= 0 && !name.isEmpty() && !cameFrom(m_objects[row], name).isEmpty())
        return;
    // A slider's drag is of the one it began on.
    if (m_materialDrag)
        finishDrag();
    m_part = name;
    m_partOf = m_selectedId;
    emit selectedMaterialChanged();
}

bool Backend::changesPart(const QList<int> &ids) const {
    return ids.size() == 1 && ids.first() == m_partOf && !materialPart().isEmpty();
}

void Backend::addMaterialPart() {
    const int row = rowOf(m_selectedId);
    if (row < 0 || !m_objects[row].hasMesh())
        return;
    const QVector<MaterialPart> shown = shownParts(m_objects[row]);
    QString name;
    for (int i = 1; name.isEmpty() || partNamed(shown, name) >= 0; ++i)
        name = tr("Material %1").arg(i);
    // It starts as the object is, to be changed from there.
    const SceneObject from = m_objects[row];
    const QSet<int> faces = m_editing ? coveredFaces() : QSet<int>();
    if (paint(from.id, name, [&](MaterialPart &part) { part.color = from.color, part.material = from.material; }, QVector<int>(faces.cbegin(), faces.cend())))
        setMaterialPart(name);
}

void Backend::paintSelectedFaces() {
    const QSet<int> faces = m_editing ? coveredFaces() : QSet<int>();
    if (!faces.isEmpty())
        paint(m_selectedId, materialPart(), {}, QVector<int>(faces.cbegin(), faces.cend()));
}

// What the panel shows of them: the chosen one in place of the object's own.
void Backend::addPartsTo(QVariantMap *map, const SceneObject &object) const {
    const QVector<MaterialPart> shown = shownParts(object);
    map->insert("ownColor", object.color);
    if (shown.isEmpty())
        return;
    const PolyMesh mesh = evaluatedMesh(object);
    QVector<int> faces(shown.size() + 1, 0);
    const QVector<int> worn = partOfFaces(mesh, shown.size());
    for (int part : worn)
        ++faces[part];
    map->insert("ownFaces", worn.isEmpty() ? int(mesh.faces.size()) : faces[0]);
    QVariantList list;
    for (qsizetype i = 0; i < shown.size(); ++i) {
        const QString from = cameFrom(object, shown[i].name);
        list << QVariantMap{{"name", shown[i].name}, {"color", shown[i].color}, {"faces", faces[i + 1]},
                            {"fromRecipe", i >= object.parts.size() && from.isEmpty()}, {"joinedId", from.isEmpty() ? -1 : withKey(from)}};
    }
    map->insert("parts", list);
    const int at = partNamed(shown, materialPart());
    if (at < 0)
        return;
    map->insert("color", shown[at].color);
    addMaterialTo(map, shown[at].material);
}
