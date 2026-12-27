#include "cuts.h"

#include <QHash>
#include <QQuaternion>
#include <algorithm>
#include <cmath>

#include "backend.h"
#include "sceneroom.h"
#include "skin.h"

namespace {
bool isCut(const Modifier &modifier) { return modifier.type == Modifier::Boolean; }
bool usesOthers(const Modifier &modifier) { return !modifier.uses().isEmpty(); }

// The place of `piece` in `object`'s own space, false when the object is
// scaled to nothing. Worked out in doubles and put on a grid of a millionth of
// the object's own measure: two that are moved along together nearly always
// stay as they were to the last digit, so nothing is cut again, and a quarter
// turn, which a quaternion only nearly holds, is a whole one.
bool placeWithin(const SceneObject &object, const SceneObject &piece, QMatrix4x4 *into) {
    double turned[3][3], own[3][3];
    const auto fill = [](const QVector3D &angles, double (&to)[3][3]) {
        const QQuaternion q = QQuaternion::fromEulerAngles(angles);
        double w = q.scalar(), x = q.x(), y = q.y(), z = q.z();
        const double length = std::sqrt(w * w + x * x + y * y + z * z);
        w /= length, x /= length, y /= length, z /= length;
        const double made[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
                                   {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
                                   {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                to[r][c] = made[r][c];
    };
    fill(object.rotation, own);
    fill(piece.rotation, turned);
    into->setToIdentity();
    for (int r = 0; r < 3; ++r) {
        if (object.scale[r] == 0)
            return false;
        // A row of the object's turn undone is a column of the turn.
        double row[4] = {0, 0, 0, 0};
        for (int k = 0; k < 3; ++k) {
            for (int c = 0; c < 3; ++c)
                row[c] += own[k][r] * turned[k][c] * piece.scale[c] / object.scale[r];
            row[3] += own[k][r] * (double(piece.position[k]) - double(object.position[k])) / object.scale[r];
        }
        const double largest = std::max({std::abs(row[0]), std::abs(row[1]), std::abs(row[2])});
        const double step = largest > 0 ? std::ldexp(1.0, std::ilogb(largest) - 20) : 0;
        for (int c = 0; c < 4; ++c)
            (*into)(r, c) = float(step > 0 ? std::round(row[c] / step) * step : row[c]);
    }
    return true;
}
} // namespace

bool hasCuts(const QVector<SceneObject> &objects) {
    return std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) {
        return std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), usesOthers);
    });
}

QVector<QString> cutBy(const SceneObject &object) {
    QVector<QString> keys;
    for (const Modifier &modifier : object.modifiers)
        for (const QString &key : modifier.uses())
            if (!keys.contains(key))
                keys << key;
    return keys;
}

QVector<int> settleCuts(QVector<SceneObject> *objects, const std::function<int(const QString &)> &rowOf, RoomFor asked) {
    // Read through this, so that nothing is written to, and so copied from
    // the lists that share it, but where it differs.
    const QVector<SceneObject> &list = std::as_const(*objects);
    QVector<int> cut;
    QHash<QString, int> rows;
    QHash<QString, bool> tools; // By lasting id, whether it is seen.
    for (int row = 0; row < list.size(); ++row) {
        bool cuts = false;
        for (const Modifier &modifier : list[row].modifiers) {
            for (const QString &key : modifier.uses()) {
                cuts = true;
                const auto known = tools.constFind(key);
                tools.insert(key, (modifier.keep || !isCut(modifier)) && (known == tools.constEnd() || *known));
            }
        }
        if (cuts)
            cut << row;
    }
    if (rowOf)
        for (auto it = tools.cbegin(); it != tools.cend(); ++it)
            rows.insert(it.key(), rowOf(it.key()));
    else if (!tools.isEmpty())
        for (int row = 0; row < list.size(); ++row)
            if (tools.contains(list[row].key))
                rows.insert(list[row].key, row);

    QSet<int> toolRows, changed;
    const bool shown = asked != RoomFor::Scene;
    ModifierRoom room(list, asked != RoomFor::Unasked);
    for (auto it = tools.cbegin(); it != tools.cend(); ++it)
        if (const int row = rows.value(it.key(), -1); row >= 0 && !*it)
            toolRows.insert(row);
    for (int row = 0; row < list.size(); ++row) {
        const bool tool = !toolRows.isEmpty() && toolRows.contains(row);
        if (list[row].tool != tool) {
            (*objects)[row].tool = tool;
            changed.insert(row);
        }
        if (list[row].overRoom && !shown && (room.plenty() || list[row].modifiers.isEmpty())) {
            (*objects)[row].overRoom = false;
            changed.insert(row);
        }
        if (!list[row].pieces.isEmpty() && cutBy(list[row]).isEmpty()) {
            (*objects)[row].pieces.clear();
            changed.insert(row);
        }
    }

    // What cuts may be cut itself, and is settled first.
    enum { Untouched, Under, Done };
    QHash<int, int> state;
    const std::function<void(int)> settle = [&](int row) {
        state[row] = Under;
        QVector<ModifierPiece> pieces;
        QVector<QString> named;
        for (const Modifier &modifier : list[row].modifiers)
            if (modifier.enabled)
                for (const QString &key : modifier.uses())
                    if (!named.contains(key))
                        named << key;
        for (const QString &key : std::as_const(named)) {
            const int other = rows.value(key, -1);
            if (other < 0 || other == row || !list[other].hasMesh())
                continue;
            if (!room.plenty() || !cutBy(list[other]).isEmpty()) {
                if (state.value(other) == Under)
                    continue;
                if (state.value(other) == Untouched)
                    settle(other);
            }
            ModifierPiece piece;
            piece.key = key;
            piece.name = list[other].name;
            if (!placeWithin(list[row], list[other], &piece.into))
                continue;
            // Its materials are numbered by its own parts, which mean nothing here:
            // a boolean they come along with is told of them beside it.
            piece.mesh = withoutParts(evaluatedMesh(list[other]));
            if (std::any_of(list[row].modifiers.cbegin(), list[row].modifiers.cend(),
                            [&](const Modifier &modifier) { return modifier.enabled && modifier.bringsLooks() && modifier.with == key; }))
                piece.brought = broughtBy(list[other]);
            // A recipe can follow the curve itself, whatever is done to its mesh.
            piece.mesh.curve = list[other].mesh.curve;
            pieces << piece;
        }
        state[row] = Done;
        if (pieces != list[row].pieces) {
            (*objects)[row].pieces = pieces;
            changed.insert(row);
        }
        if (room.plenty())
            return;
        const bool over = (shown && list[row].overRoom) || !room.takes(list[row], row);
        if (over != list[row].overRoom) {
            (*objects)[row].overRoom = over;
            changed.insert(row);
        }
    };
    // Who is let in goes by the list, so where there isn't room for all each is asked.
    if (!room.plenty()) {
        cut.clear();
        for (int row = 0; row < list.size(); ++row)
            if (!list[row].modifiers.isEmpty())
                cut << row;
    }
    for (int row : std::as_const(cut))
        if (state.value(row) == Untouched)
            settle(row);
    QVector<int> told(changed.cbegin(), changed.cend());
    std::sort(told.begin(), told.end());
    return told;
}

namespace {
bool leadsBack(const QHash<QString, QVector<QString>> &uses, const QString &object, const QString &with) {
    QVector<QString> next{with};
    QSet<QString> seen;
    while (!next.isEmpty()) {
        const QString at = next.takeLast();
        if (at == object)
            return true;
        if (seen.contains(at))
            continue;
        seen.insert(at);
        next += uses.value(at);
    }
    return false;
}

QHash<QString, QVector<QString>> usesOf(const QVector<SceneObject> &objects) {
    QHash<QString, QVector<QString>> uses;
    for (const SceneObject &object : objects)
        if (const QVector<QString> by = cutBy(object); !by.isEmpty())
            uses.insert(object.key, by);
    return uses;
}
} // namespace

bool cutsLeadBack(const QVector<SceneObject> &objects, const QString &object, const QString &with) {
    return leadsBack(usesOf(objects), object, with);
}

QVector<int> dropLostCuts(QVector<SceneObject> *objects) {
    QVector<int> rows;
    if (!hasCuts(*objects))
        return rows;
    QSet<QString> solids, bones;
    for (const SceneObject &object : std::as_const(*objects))
        if (object.isBone())
            bones.insert(object.key);
        else
        if (object.hasMesh())
            solids.insert(object.key);
    QHash<QString, QVector<QString>> uses = usesOf(*objects);
    for (int row = 0; row < objects->size(); ++row) {
        const SceneObject &object = std::as_const(*objects)[row];
        const auto lost = [&](const QString &key) { return !solids.contains(key) || leadsBack(uses, object.key, key); };
        QVector<Modifier> kept;
        for (Modifier modifier : object.modifiers) {
            if (isCut(modifier) && lost(modifier.with))
                continue;
            if (modifier.type == Modifier::Skin) {
                // What the bones that are left hold is shared among them.
                modifier.bones.removeIf([&](const SkinBone &one) { return !bones.contains(one.bone); });
                if (modifier.bones.isEmpty())
                    continue;
            }
            modifier.objects.removeIf([&](const auto &entry) { return lost(entry.value()); });
            kept << modifier;
        }
        if (kept == object.modifiers)
            continue;
        (*objects)[row].modifiers = kept;
        uses.insert(std::as_const(*objects)[row].key, cutBy(std::as_const(*objects)[row]));
        rows << row;
    }
    return rows;
}

QVector<bool> reshapedRows(const QVector<SceneObject> &objects, const QVector<bool> &animated) {
    QVector<bool> rows = bentRows(objects, animated);
    if (!hasCuts(objects))
        return rows;
    QHash<QString, int> byKey;
    for (int row = 0; row < objects.size(); ++row)
        byKey.insert(objects[row].key, row);
    // One that is cut may cut another.
    for (bool more = true; more;) {
        more = false;
        for (int row = 0; row < objects.size(); ++row) {
            if (rows[row])
                continue;
            for (const QString &key : cutBy(objects[row]))
                if (const int other = byKey.value(key, -1); other >= 0 && (animated[other] || rows[other]))
                    rows[row] = more = true;
        }
    }
    return rows;
}
