// How much memory the steps back keep, and which are let go when it is too
// much: see undoLimit() in backend.h.

#include "backend.h"

#include <QSet>
#include <algorithm>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace {
// Less than this apart isn't worth looking twice at.
constexpr qint64 slight = 256 * 1024;

template <typename Item, typename Visit>
void visitArray(const QVector<Item> &array, const Visit &visit) {
    visit(array.constData(), qint64(array.capacity()) * qint64(sizeof(Item)));
}

template <typename Visit>
void visitMesh(const PolyMesh &mesh, const Visit &visit) {
    visitArray(mesh.vertices, visit);
    mesh.faces.eachArray(visit);
    for (const Attribute &attribute : mesh.attributes)
        visitArray(attribute.values, visit);
    for (const ShapeKey &shape : mesh.shapes) {
        visitArray(shape.points, visit);
        visitArray(shape.moves, visit);
    }
}

// The large arrays an object holds by itself.
template <typename Visit>
void visitOwn(const SceneObject &object, const Visit &visit) {
    visitMesh(object.mesh, visit);
    for (const ModifierPiece &piece : object.pieces)
        visitMesh(piece.mesh, visit);
    for (const QVector<Track> *tracks : {&object.tracks, &object.ground.flat, &object.ground.made})
        for (const Track &track : *tracks)
            visitArray(track.keys, visit);
}

// And those of what its modifiers made, which could be made again.
template <typename Visit>
void visitMade(const SceneObject &object, const Visit &visit) {
    // After a change it is still what it was made as before, until it is next
    // asked for.
    if (!object.evaluated || !object.evaluated->holdsFor(object))
        return;
    visitMesh(object.evaluated->base, visit);
    visitMesh(object.evaluated->result, visit);
    if (object.evaluated->skin) {
        visitMesh(object.evaluated->skin->mesh, visit);
        visitArray(object.evaluated->skin->weights.bones, visit);
        visitArray(object.evaluated->skin->weights.weights, visit);
    }
    for (const ModifierPiece &piece : object.evaluated->pieces)
        visitMesh(piece.mesh, visit);
}

// Whether the two hold the very same arrays. This is asked of every object at
// every step, so it looks at no more than the lists they are in.
bool holdsTheSame(const SceneObject &a, const SceneObject &b) {
    return a.mesh.vertices.constData() == b.mesh.vertices.constData() && a.mesh.faces.isSameAs(b.mesh.faces)
        && a.mesh.attributes.constData() == b.mesh.attributes.constData() && a.mesh.shapes.constData() == b.mesh.shapes.constData()
        && a.pieces.constData() == b.pieces.constData()
        && a.tracks.constData() == b.tracks.constData() && a.ground.made.constData() == b.ground.made.constData() && a.evaluated == b.evaluated && (!b.evaluated || b.evaluated->holdsFor(b));
}
} // namespace

qint64 Backend::defaultUndoLimit() {
    constexpr qint64 most = qint64(1) << 30;
#if defined(Q_OS_UNIX) && defined(_SC_PHYS_PAGES)
    static const qint64 memory = qint64(sysconf(_SC_PHYS_PAGES)) * sysconf(_SC_PAGESIZE);
    if (memory > 0)
        return std::min(most, memory / 8);
#endif
    return most;
}

void Backend::setUndoLimit(qint64 bytes) {
    m_undoLimit = std::max<qint64>(0, bytes);
    const qsizetype steps = m_undo.size();
    trimUndo();
    if (m_undo.size() != steps) {
        // Steps are told by their place, and those have moved.
        dismissChange();
        emit undoChanged();
    }
}

qint64 Backend::undoBytes() const {
    qint64 bytes = 0;
    for (const Snapshot &step : m_undo)
        bytes += step.bytes;
    return bytes;
}

// Objects are mostly the same from one step to the next, and are told to be by
// where their arrays lie, with nothing read. What is left, where it is much, is
// looked for in the whole of the scene after, as a copy of one that was removed
// may have it too.
void Backend::weigh(Snapshot *step, const QVector<SceneObject> &after) {
    step->bytes = step->spare = 0;
    if (step->objects.constData() != after.constData())
        step->bytes = step->objects.capacity() * qint64(sizeof(SceneObject));
    step->bytes += (step->elements.vertices.size() + 2 * step->elements.edges.size() + step->elements.faces.size()) * qint64(sizeof(int));

    QVector<const SceneObject *> apart;
    QVector<SceneObject> then; // The same objects as they are after.
    qsizetype next = 0;
    for (const SceneObject &object : std::as_const(step->objects)) {
        // Steps never reorder objects, so past those that came the next is it.
        qsizetype at = next;
        while (at < after.size() && at < next + 4 && after[at].id != object.id)
            ++at;
        const bool found = at < after.size() && after[at].id == object.id;
        if (found)
            next = at + 1;
        if (!found || !holdsTheSame(object, after[at]))
            apart << &object;
        if (found && !apart.isEmpty() && apart.last() == &object)
            then << after[at];
    }
    // Each array is counted once, however many objects share it.
    QSet<const void *> known;
    const auto know = [&](const void *data, qint64) { known.insert(data); };
    qint64 most = 0;
    const auto add = [&](const void *, qint64 bytes) { most += bytes; };
    for (const SceneObject *object : std::as_const(apart)) {
        visitOwn(*object, add);
        visitMade(*object, add);
    }
    for (const SceneObject &object : most < slight ? then : after) {
        visitOwn(object, know);
        visitMade(object, know);
    }
    const auto weighed = [&](qint64 *sum) {
        return [&known, sum](const void *data, qint64 bytes) {
            if (bytes > 0 && !known.contains(data)) {
                known.insert(data);
                *sum += bytes;
            }
        };
    };
    for (const SceneObject *object : std::as_const(apart))
        visitOwn(*object, weighed(&step->bytes));
    for (const SceneObject *object : std::as_const(apart))
        visitMade(*object, weighed(&step->spare));
    step->bytes += step->spare;
}

void Backend::trimUndo() {
    qint64 bytes = undoBytes();
    // What modifiers made goes first, as going back there only takes a little
    // longer without it. Not where someone else has the very same list, as a
    // thread that saves it might.
    for (qsizetype i = 0; i + 1 < m_undo.size() && bytes > m_undoLimit; ++i) {
        const Snapshot &step = std::as_const(m_undo)[i];
        if (!step.spare || !step.objects.isDetached())
            continue;
        for (const SceneObject &object : step.objects)
            object.evaluated.reset();
        bytes -= step.spare;
        m_undo[i].bytes -= step.spare;
        m_undo[i].spare = 0;
    }
    qsizetype gone = 0;
    while (gone + 1 < m_undo.size() && bytes > m_undoLimit)
        bytes -= std::as_const(m_undo)[gone++].bytes;
    if (gone) {
        m_undo.remove(0, gone);
        m_stepsGone += gone;
    }
}
