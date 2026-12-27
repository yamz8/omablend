#include "sceneroom.h"

#include <algorithm>
#include <cmath>

#include "backend.h"
#include "blend.h"
#include "curve.h"
#include "recipe.h"
#include "text.h"

namespace {
bool sameSource(const PolyMesh &a, const PolyMesh &b) {
    const auto same = [](const auto &one, const auto &other) { return one && other && (one == other || *one == *other); };
    return same(a.curve, b.curve) || same(a.text, b.text) || same(a.blend, b.blend);
}

// Told alike for two that are the same, and seldom for two that aren't.
size_t sourceHash(const PolyMesh &mesh) {
    if (mesh.curve)
        return qHashMulti(1, mesh.curve->points.size(), mesh.curve->radius, mesh.curve->steps, mesh.curve->points.value(0).at.x());
    if (mesh.text)
        return qHashMulti(2, mesh.text->string, mesh.text->size, mesh.text->steps);
    return qHashMulti(3, mesh.blend->parts.size(), mesh.blend->detail, mesh.blend->soft);
}

PolyMesh madeAgain(const PolyMesh &mesh) {
    return mesh.curve ? curveMesh(*mesh.curve) : mesh.text ? textMesh(*mesh.text) : blendMesh(*mesh.blend);
}

bool anyModifiers(const SceneObject &object) {
    return object.hasMesh() && std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) { return one.enabled; });
}

// The same for two objects whose modifiers make the same shape, whichever
// arrays the two hold: by a few of the points, as there may be a million.
size_t shapeHash(const SceneObject &object) {
    const QVector<QVector3D> &points = object.mesh.vertices;
    size_t hash = qHashMulti(0, points.size(), object.mesh.faces.size(), object.modifiers.size());
    const qsizetype step = std::max<qsizetype>(1, points.size() / 32);
    for (qsizetype i = 0; i < points.size(); i += step)
        hash = qHashMulti(hash, points[i].x(), points[i].y(), points[i].z());
    for (const Modifier &one : object.modifiers) {
        hash = qHashMulti(hash, int(one.type), one.count, one.levels, one.offset.x(), one.width, one.thickness);
        for (const double number : one.numbers)
            hash = qHashMulti(hash, number);
    }
    return hash;
}
} // namespace

bool isMadeMesh(const PolyMesh &mesh) { return mesh.curve || mesh.text || mesh.blend; }

qint64 madeAtMost(const PolyMesh &mesh) {
    if (mesh.curve) {
        const Curve &curve = *mesh.curve;
        const qint64 round = curve.profile.isEmpty() ? curve.sides : curve.profile.size();
        return 2 * round * (curve.points.size() * qint64(curve.steps) + 2) + 2;
    }
    // A letter has some thirty bends at the most, each drawn front and back.
    if (mesh.text)
        return std::min<qint64>(mesh.text->string.size() * qint64(mesh.text->steps + 1) * 150, 2 * maxMadePoints);
    return mesh.blend ? blendAtMost(*mesh.blend) : 0;
}

PolyMesh unmadeMesh(const PolyMesh &mesh) {
    PolyMesh bare;
    bare.curve = mesh.curve;
    bare.text = mesh.text;
    bare.blend = mesh.blend;
    return bare;
}

QVector<int> settleMade(QVector<SceneObject> *objects) {
    const QVector<SceneObject> &list = std::as_const(*objects);
    QVector<int> changed;
    qint64 all = 0;
    bool lacking = false;
    for (const SceneObject &object : list)
        if (isMadeMesh(object.mesh))
            all += roomOf(object.mesh), lacking |= object.unmade;
    if (!lacking && all <= sceneRoom)
        return changed;
    struct Asked {
        PolyMesh mesh;
        bool in;
    };
    QMultiHash<size_t, Asked> asked;
    RoomLeft room;
    for (int row = 0; row < list.size(); ++row) {
        const SceneObject &object = list[row];
        // One that is too large by itself has nothing to draw anyway.
        if (!isMadeMesh(object.mesh) || (object.mesh.isEmpty() && !object.unmade))
            continue;
        const size_t hash = sourceHash(object.mesh);
        const auto [first, last] = std::as_const(asked).equal_range(hash);
        const auto same = std::find_if(first, last, [&](const Asked &one) { return sameSource(one.mesh, object.mesh); });
        PolyMesh mesh = object.mesh;
        bool in;
        qint64 lacked = 0;
        if (same != last) {
            mesh = same->mesh;
            in = same->in && room.takes(roomOf(mesh) / copiesPerRoom);
        } else {
            in = !room.closed() || madeAtMost(mesh) <= room.left();
            if (in && object.unmade && mesh.isEmpty()) {
                if (object.lacked > room.left())
                    lacked = object.lacked;
                else
                    mesh = madeAgain(mesh);
            }
            if (in) {
                const qint64 size = std::max(lacked, roomOf(mesh));
                in = room.takes(size);
                lacked = in ? 0 : size;
            }
            asked.insert(hash, {in ? mesh : object.mesh, in});
        }
        // No content, so nobody is told.
        if (lacked != object.lacked && (lacked > 0 || in))
            (*objects)[row].lacked = lacked;
        // One left out before may have been given a new mesh since.
        if (in ? !object.unmade : object.unmade && object.mesh.isEmpty())
            continue;
        SceneObject &own = (*objects)[row];
        // One that can't be made keeps what it is made from.
        own.mesh = in && isMadeMesh(mesh) ? mesh : unmadeMesh(own.mesh);
        own.unmade = !in;
        changed << row;
    }
    return changed;
}

ModifierRoom::ModifierRoom(const QVector<SceneObject> &objects, bool ask) : m_objects(objects) {
    bool any = false, named = false;
    for (qsizetype row = 0; ask && row < objects.size(); ++row)
        for (const Modifier &one : objects[row].modifiers)
            any |= one.enabled, named |= one.enabled && one.type == Modifier::Boolean;
    if (!any || !ask) {
        m_plenty = true;
        return;
    }
    if (named)
        for (int row = 0; row < objects.size(); ++row)
            m_rows.insert(objects[row].key, row);
    m_sizes.resize(objects.size());
    // What has been worked out already is known. What others shape may be about
    // to change with them.
    double most = 0;
    for (int row = 0; row < objects.size() && most <= double(sceneRoom); ++row) {
        const SceneObject &object = objects[row];
        if (!anyModifiers(object))
            continue;
        const bool alone = std::all_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) { return one.uses().isEmpty(); });
        const auto &made = object.evaluated;
        most += alone && made && !made->without && made->sameShapeFor(object) ? double(made->work) : atMost(row).work;
    }
    m_plenty = most <= double(sceneRoom);
}

const ModifierRoom::Size &ModifierRoom::atMost(int row) {
    if (m_sizes[row].known || m_sizes[row].asking)
        return m_sizes[row];
    m_sizes[row].asking = true;
    const SceneObject &object = m_objects[row];
    Size size;
    size.points = double(object.mesh.vertices.size()), size.faces = double(object.mesh.faces.size());
    // Only two kinds go by the corners, which take counting.
    if (std::any_of(object.modifiers.cbegin(), object.modifiers.cend(),
                    [](const Modifier &one) { return one.enabled && one.type != Modifier::Mirror && one.type != Modifier::Array; }))
        size.corners = double(object.mesh.faces.cornerCount());
    const double mostPoints = std::max<double>(maxEvaluatedVertices, size.points), mostFaces = std::max<double>(maxEvaluatedFaces, size.faces);
    for (const Modifier &one : object.modifiers) {
        if (!one.enabled)
            continue;
        const double before = size.points + size.faces;
        double also = 0;
        const auto times = [&](double by) { size.points *= by, size.faces *= by, size.corners *= by; };
        switch (one.type) {
        case Modifier::Mirror:
            for (const bool axis : one.axes)
                if (axis)
                    times(2);
            break;
        case Modifier::Array: times(one.count); break;
        case Modifier::Subdivision:
            for (int level = 0; level < one.levels && size.corners <= maxEvaluatedFaces; ++level) {
                size.points += size.corners + size.faces;
                size.faces = size.corners;
                size.corners *= 4;
            }
            break;
        case Modifier::Boolean: {
            const int with = m_rows.value(one.with, -1);
            const Size other = with < 0 || with == row ? Size() : atMost(with);
            also = other.points + other.faces;
            // Where the two meet there may be far more than each had.
            size.points = std::max(mostPoints, size.points + other.points), size.faces = std::max(mostFaces, size.faces + other.faces);
            size.corners = 4 * size.faces;
            break;
        }
        case Modifier::Recipe:
            // Any of its nodes may reach the limit, and each counts.
            size.points = maxEvaluatedVertices, size.faces = maxEvaluatedFaces, size.corners = 4 * size.faces;
            if (one.recipe)
                for (const RecipeNode &node : one.recipe->nodes)
                    size.work += (size.points + size.faces) * (1 + 12.0 * double(node.links.value("with").size()));
            break;
        case Modifier::Bevel: {
            const double pieces = (one.segments + 1) * (one.segments + 1);
            size.points += size.corners * pieces, size.faces += size.corners * pieces, size.corners += 4 * size.corners * pieces;
            break;
        }
        case Modifier::Solidify:
            size.points *= 2, size.faces = 2 * size.faces + size.corners, size.corners *= 6;
            break;
        case Modifier::Skin: break;
        }
        if (one.type != Modifier::Boolean)
            size.points = std::min(size.points, mostPoints), size.faces = std::min(size.faces, mostFaces);
        size.work += modifierWork(one.type, qint64(before + also + size.points + size.faces));
    }
    size.known = true;
    m_sizes[row] = size;
    return m_sizes[row];
}

bool ModifierRoom::takes(const SceneObject &object, int row) {
    if (m_plenty || !anyModifiers(object))
        return true;
    // Asked as if there were room, whatever was said of it before.
    SceneObject whole = object;
    whole.overRoom = false;
    const size_t hash = shapeHash(object);
    const auto [first, last] = std::as_const(m_asked).equal_range(hash);
    const auto same = std::find_if(first, last, [&](const Asked &one) { return one.made->sameShapeFor(whole); });
    if (same != last) {
        if (!same->in || !m_room.takes(roomOf(same->made->result) / copiesPerRoom))
            return false;
        if (!whole.evaluated || !whole.evaluated->holdsFor(whole))
            object.evaluated = same->made;
        return true;
    }
    if (m_room.closed() && atMost(row).work > double(m_room.left()))
        return false;
    if (object.refused && object.refused->work > m_room.left() && object.refused->sameShapeFor(whole)) {
        m_room.takes(object.refused->work);
        m_asked.insert(hash, {object.refused, false});
        return false;
    }
    evaluatedMesh(whole);
    const bool in = m_room.takes(whole.evaluated->work);
    if (in) {
        object.evaluated = whole.evaluated;
        object.refused = nullptr;
    } else {
        auto bare = std::make_shared<EvaluatedMeshCache>(*whole.evaluated);
        bare->result = {};
        bare->skin = nullptr;
        object.refused = bare;
    }
    m_asked.insert(hash, {in ? object.evaluated : object.refused, in});
    return in;
}

bool isLeftOut(const SceneObject &object) { return object.overRoom || object.unmade; }

QString noRoomText(const SceneObject &object, const QString &name) {
    const int millions = int(sceneRoom / 1000000);
    if (object.unmade) {
        const PolyMesh &mesh = object.mesh;
        return QStringLiteral("%1's %2 isn't made, so nothing of it is drawn: the scene's curves, texts and blends together have room for %3 million points and faces, and are over it. %4, on this or on those before it in the list.")
            .arg(name, mesh.curve ? QStringLiteral("curve") : mesh.text ? QStringLiteral("text") : QStringLiteral("blend"))
            .arg(millions)
            .arg(mesh.blend ? QStringLiteral("Give a higher detail") : QStringLiteral("Give fewer steps"));
    }
    return QStringLiteral("%1's modifiers aren't worked out, so it is shown without them: all the scene's modifiers together have room for %2 million points and faces, and are over it. Use fewer levels, copies or pieces, on this or on those before it in the list.")
        .arg(name).arg(millions);
}

QStringList leftOutForRoom(const QVector<SceneObject> &objects) {
    QStringList sentences;
    for (const SceneObject &object : objects)
        if (isLeftOut(object))
            sentences << noRoomText(object, object.name);
    return sentences;
}
