#include "backendparts.h"

#include <QSet>
#include <cmath>
#include <utility>

#include "backend.h"
#include "cuts.h"
#include "shownscene.h"

// Backend's places: transforms, dragging, and which object carries which.

using namespace backendparts;

void Backend::setTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    place(id, position, rotation, scale, false);
}

void Backend::typeTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    const QSet<int> posed = posedObjects(m_objects);
    const int row = rowOf(id);
    if (row < 0 || (!posed.contains(id) && !m_objects[row].rig.reach.isSet()))
        return setTransform(id, position, rotation, scale);
    finishDrag();
    const QVector<SceneObject> scene =
        placeObjects(m_objects, reachingPlacements(m_objects, objects(), {{id, position, rotation, scale}}), m_frame, Turns::Typed, posed);
    if (scene == m_objects)
        return;
    const Snapshot before = snapshot();
    writeScene(scene, {row});
    record(before);
}

void Backend::aim(int id, const QVector3D &position, const QVector3D &rotation) {
    if (const int row = rowOf(id); row >= 0)
        place(id, position, rotation, objects()[row].scale, true);
}

void Backend::place(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale, bool aimed) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    // "inf" and 1e300 read as numbers, and a scene saved with one can't be opened.
    for (const QVector3D &typed : {position, rotation, scale})
        if (!std::isfinite(typed.x()) || !std::isfinite(typed.y()) || !std::isfinite(typed.z()))
            return;
    finishDrag();
    // With nothing to carry and no key to set, only this object is touched.
    if (!known().animated() && known().childrenOf(id).isEmpty()) {
        SceneObject object = m_objects[row];
        object.position = position;
        object.rotation = rotation;
        // Scale means nothing to a light or a camera, which keeps its own.
        if (object.hasScale())
            object.scale = scale;
        if (object == m_objects[row])
            return;
        const Snapshot before = snapshot();
        putRows({{row, object}});
        record(before);
        return;
    }
    const QVector<SceneObject> scene = placeObjects(m_objects, {{id, position, rotation, scale}}, m_frame, aimed ? Turns::Aimed : Turns::Typed);
    if (scene == m_objects)
        return;
    // The snapshot shares the list until it is written to, so the objects
    // are only taken for writing after it, which gives the list its own copy.
    const Snapshot before = snapshot();
    writeScene(scene, {row});
    record(before);
}

// Stores every object of `scene` (the stored list with some objects
// changed) that differs, the rows in firstRows first and then the rest in
// list order, each told of as changed. Whether any differed.
bool Backend::writeScene(const QVector<SceneObject> &scene, const QList<int> &firstRows) {
    bool any = false;
    auto write = [&](int row) {
        if (row < 0 || row >= count() || row >= scene.size() || m_objects[row] == scene[row])
            return;
        m_objects[row] = scene[row];
        changed(row);
        any = true;
    };
    tellMany([&] {
        const QSet<int> written(firstRows.cbegin(), firstRows.cend());
        for (int row : firstRows)
            write(row);
        for (int row = 0; row < count(); ++row)
            if (!written.contains(row))
                write(row);
    });
    return any;
}

int Backend::parentOf(int id) const {
    const int row = rowOf(id);
    return row >= 0 && rowOf(m_objects[row].parent) >= 0 ? m_objects[row].parent : -1;
}

QSet<int> Backend::descendantsOf(const QSet<int> &ids) const {
    QSet<int> found;
    // Each pass adds the children of what was found; a scene is small, and
    // links never loop, so this ends after as many passes as the deepest
    // chain is long.
    QSet<int> frontier = ids;
    while (!frontier.isEmpty()) {
        QSet<int> next;
        for (int parent : std::as_const(frontier))
            for (int child : known().childrenOf(parent))
                if (!found.contains(child) && !ids.contains(child))
                    next.insert(child);
        found += next;
        frontier = next;
    }
    return found;
}

// Whether linking child to parent would make a loop: the parent is the
// child, or the child is one of the parent's ancestors.
bool Backend::wouldLoop(int child, int parent) const {
    for (int up = parent; up > 0; up = parentOf(up))
        if (up == child)
            return true;
    return false;
}

bool Backend::setParent(const QList<int> &children, int parent) {
    if (rowOf(parent) < 0)
        return false;
    QList<int> rows;
    for (int id : children) {
        const int row = rowOf(id);
        if (row < 0)
            continue;
        if (wouldLoop(id, parent))
            return false;
        if (m_objects[row].parent != parent && !rows.contains(row))
            rows << row;
    }
    if (rows.isEmpty())
        return true;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row].parent = parent;
        changed(row);
    }
    record(before);
    return true;
}

void Backend::clearParent(const QList<int> &ids) {
    QList<int> rows;
    for (int id : ids)
        if (const int row = rowOf(id); row >= 0 && m_objects[row].parent != 0 && !rows.contains(row))
            rows << row;
    if (rows.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row].parent = 0;
        changed(row);
    }
    record(before);
}

bool Backend::parentSelectedToActive() {
    QList<int> children = selectedIds();
    children.removeAll(m_selectedId);
    if (m_selectedId < 0 || children.isEmpty()) {
        setParentNotice(ParentNotice::NeedsTwo);
        return false;
    }
    const QString name = m_objects[rowOf(m_selectedId)].name;
    // Nor can one be put under what a formula has go by it.
    QVector<SceneObject> tried = m_objects;
    for (int id : std::as_const(children))
        if (!wouldLoop(id, m_selectedId))
            tried[rowOf(id)].parent = m_selectedId;
    const bool round = !readCircle(tried).isEmpty() && readCircle(m_objects).isEmpty();
    if (round || !setParent(children, m_selectedId)) {
        setParentNotice(ParentNotice::Loop, 0, name);
        return false;
    }
    // Set after the step, which clears the notice before it.
    setParentNotice(ParentNotice::Parented, int(children.size()), name);
    return true;
}

void Backend::clearSelectedParents() {
    int linked = 0;
    for (const SceneObject &object : std::as_const(m_objects))
        if (m_selected.contains(object.id) && object.parent != 0)
            ++linked;
    if (linked == 0)
        return;
    clearParent(selectedIds());
    setParentNotice(ParentNotice::Cleared, linked);
}

void Backend::previewTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    previewTransforms({{id, position, rotation, scale}});
}

void Backend::previewTransforms(const QVector<ObjectPlacement> &asked) {
    // Those posed are held apart until the drag ends, so what is stored is still as
    // it was when the drag began.
    const QSet<int> posed = posedObjects(m_pendingDrag ? m_dragStart.objects : std::as_const(m_objects));
    const QVector<ObjectPlacement> placements = posed.isEmpty() ? asked
        : reachingPlacements(std::as_const(m_objects), shownScene(m_objects, m_frame), asked);
    QSet<int> ids;
    for (const ObjectPlacement &placement : placements)
        if (rowOf(placement.id) >= 0)
            ids.insert(placement.id);
    if (ids.isEmpty())
        return;
    // The drag holds what the placements carry too, the same set on every
    // preview of one drag, so cancelling it puts the descendants back with
    // their ancestors. In an animated scene it is held apart until it is
    // committed.
    const QSet<int> carriedIds = descendantsOf(ids);
    beginDrag(ids + carriedIds, false, isAnimated(m_objects) || posed.intersects(ids));
    // With nothing carried and nothing keyed only the placed ones change, and
    // the rest of the scene needn't be looked at.
    if (!m_pendingDrag && carriedIds.isEmpty() && m_dragStart.objects.size() == count()) {
        QVector<int> moved;
        const QVector<SceneObject> &start = m_dragStart.objects;
        tellMany([&] {
            for (const ObjectPlacement &placement : placements) {
                const int row = rowOf(placement.id);
                if (row < 0)
                    continue;
                const SceneObject &from = start[row], &now = std::as_const(m_objects)[row];
                const QVector3D scale = from.hasScale() ? placement.scale : from.scale;
                if (now.position == placement.position && now.rotation == placement.rotation && now.scale == scale)
                    continue;
                SceneObject &object = m_objects[row];
                object.position = placement.position;
                object.rotation = placement.rotation;
                object.scale = scale;
                moved << row;
            }
            tellPlaced(moved);
        });
        if (!moved.isEmpty())
            updateDirty();
        return;
    }
    // Each preview is worked out afresh from where the drag started.
    const QVector<SceneObject> scene = placeObjects(m_dragStart.objects, placements, m_frame, Turns::Dragged, posed);
    if (m_pendingDrag) {
        if (scene != m_pending) {
            m_pending = scene;
            m_shownValid = false;
            updateDirty();
        }
        return;
    }
    QList<int> placedRows;
    for (const ObjectPlacement &placement : placements)
        if (const int row = rowOf(placement.id); row >= 0)
            placedRows << row;
    if (writeScene(scene, placedRows))
        updateDirty();
}

void Backend::commitTransform(int id) {
    if (m_dragIds.contains(id))
        finishDrag();
}

void Backend::cancelTransform(int id) {
    if (m_dragIds.contains(id))
        cancelDrag();
}

void Backend::commitTransforms() { finishDrag(); }

void Backend::cancelTransforms() { cancelDrag(); }
