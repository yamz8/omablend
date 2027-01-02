#include "sceneopsparts.h"

#include <QJsonObject>
#include <QQuaternion>
#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>

#include "backend.h"
#include "cuts.h"
#include "ground.h"
#include "meshedit.h"
#include "meshes.h"
#include "modifiers.h"
#include "physics.h"
#include "picking.h"
#include "sceneops.h"
#include "shapekeys.h"
#include "shownscene.h"
#include "skin.h"

// The operations that let things fall (see physics.h): simulate, whose result is
// ordinary keys, drape, whose result is the cloth's own mesh, and cloth, whose
// result is a shape of it for every frame (see shapekeys.h) with keys on each.

using namespace sceneops;

namespace {

struct Material {
    const char *name;
    physics::Stuff stuff;
};
const std::array<Material, 8> materials{{{"wood", {600, 0.5, 0.25, 0.015}},
                                         {"metal", {7800, 0.35, 0.25, 0.005}},
                                         {"stone", {2500, 0.7, 0.1, 0.02}},
                                         {"glass", {2500, 0.4, 0.3, 0.005}},
                                         {"plastic", {1000, 0.35, 0.4, 0.01}},
                                         {"rubber", {1100, 1, 0.75, 0.02}},
                                         {"ice", {917, 0.05, 0.1, 0.003}},
                                         {"foam", {40, 0.8, 0.2, 0.05}}}};

struct Fabric {
    const char *name;
    double weight, stiffness, friction;
};
const std::array<Fabric, 6> fabrics{{{"cotton", 0.2, 0.4, 0.5},
                                     {"silk", 0.08, 0.2, 0.25},
                                     {"wool", 0.4, 0.5, 0.6},
                                     {"denim", 0.45, 0.6, 0.6},
                                     {"leather", 0.9, 0.75, 0.6},
                                     {"rubber", 1.2, 0.7, 1}}};

template <typename List>
QStringList namesOf(const List &list) {
    QStringList names;
    for (const auto &one : list)
        names << QString::fromLatin1(one.name);
    return names;
}

// What says something of all others where a field names objects one by one.
const QString allOthers = "all";

physics::Vec toVec(const QVector3D &v) { return {double(v.x()), double(v.y()), double(v.z())}; }
QVector3D fromVec(const physics::Vec &v) { return {float(v.x), float(v.y), float(v.z)}; }
physics::Quat toQuat(const QQuaternion &q) { return {double(q.scalar()), double(q.x()), double(q.y()), double(q.z())}; }
QQuaternion fromQuat(const physics::Quat &q) { return QQuaternion(float(q.w), float(q.x), float(q.y), float(q.z)); }
QQuaternion turnOf(const QVector3D &angles) { return QQuaternion::fromEulerAngles(angles); }

// Whether it is numbers of somebody's own for a material, and not a list of objects by name.
bool isOwnStuff(const QJsonValue &value) {
    const QJsonObject own = value.toObject();
    return !own.isEmpty() && std::none_of(own.begin(), own.end(), [](const QJsonValue &one) { return one.isString() || one.isObject(); })
        && std::any_of(own.begin(), own.end(), [](const QJsonValue &one) { return one.isDouble(); });
}

QString stuffProblem(const QJsonValue &value) {
    const QStringList names = namesOf(materials);
    if (value.isString())
        return names.contains(value.toString()) ? QString()
                                                : QString("%1 is none of %2%3").arg(quoted(value.toString()), names.join(", "), didYouMean(value.toString(), names));
    const QJsonObject own = value.toObject();
    if (!value.isObject() || own.isEmpty())
        return QString("%1 is neither one of %2 nor {\"density\", \"friction\", \"bounce\"}").arg(shown(value), names.join(", "));
    for (auto it = own.begin(); it != own.end(); ++it) {
        const double most = it.key() == "density" ? 100000 : it.key() == "friction" ? 10 : it.key() == "bounce" ? 1 : -1;
        if (most < 0)
            return QString("%1 is none of density, friction and bounce").arg(quoted(it.key()));
        if (!it->isDouble() || it->toDouble() < (it.key() == "density" ? 0.01 : 0) || it->toDouble() > most)
            return QString("%1 is a number up to %2, and this is %3").arg(it.key(), number(most), shown(*it));
    }
    return {};
}

physics::Stuff stuffOf(const QJsonValue &value) {
    physics::Stuff stuff = materials[0].stuff;
    for (const Material &one : materials)
        if (value.toString() == QLatin1String(one.name))
            stuff = one.stuff;
    const QJsonObject own = value.toObject();
    stuff.density = own.value("density").toDouble(stuff.density);
    stuff.friction = own.value("friction").toDouble(stuff.friction);
    stuff.bounce = own.value("bounce").toDouble(stuff.bounce);
    return stuff;
}

// What a field that names objects says of each: by its name, by a collection it is in, or of all others.
class Said {
public:
    bool read(const Run &run, const QJsonObject &given, const QString &field, QString *error) {
        for (auto it = given.begin(); it != given.end(); ++it) {
            if (it.key() == allOthers) {
                m_others = *it;
                continue;
            }
            QVector<int> ids;
            QString why;
            const QString group = findCollection(run.backend.collections(), it.key(), &why);
            if (const int id = run.resolve(it.key(), field, error); id >= 0)
                m_by.insert(id, *it);
            else if (!group.isEmpty())
                for (int one : run.backend.collectionObjects(group))
                    m_group.insert(one, *it);
            else
                return false;
        }
        error->clear();
        return true;
    }
    QJsonValue of(int id) const {
        return m_by.contains(id) ? m_by.value(id) : m_group.contains(id) ? m_group.value(id) : m_others;
    }

private:
    QHash<int, QJsonValue> m_by, m_group;
    QJsonValue m_others{QJsonValue::Undefined};
};

// An object's surface, turned and sized as given.
std::vector<physics::Vec> surfaceOf(const SceneObject &object, const QMatrix4x4 &place) {
    const PolyMesh mesh = evaluatedMesh(object);
    std::vector<physics::Vec> points, corners;
    for (const QVector3D &p : mesh.vertices)
        points.push_back(toVec(place.map(p)));
    const bool mirrored = place.determinant() < 0;
    for (int f = 0; f < int(mesh.faces.size()); ++f)
        for (const std::array<int, 3> &t : faceTriangles(mesh, f))
            for (int i : {0, mirrored ? 2 : 1, mirrored ? 1 : 2})
                corners.push_back(points[size_t(t[size_t(i)])]);
    return corners;
}

// The surface of one whose shape changes, over the frames: the faces are cut into triangles as at the
// first one, since a face that bends could be cut the other way at the next.
class Bending {
public:
    explicit Bending(const SceneObject &first) {
        const PolyMesh mesh = evaluatedMesh(first);
        m_faces = mesh.faces;
        for (int f = 0; f < int(mesh.faces.size()); ++f)
            for (const std::array<int, 3> &t : faceTriangles(mesh, f))
                m_triangles.push_back(t);
    }
    // False when it has other faces now.
    bool corners(const SceneObject &now, std::vector<physics::Vec> *corners) const {
        const PolyMesh mesh = evaluatedMesh(now);
        if (!(mesh.faces == m_faces))
            return false;
        const QMatrix4x4 place = objectTransform(now);
        std::vector<physics::Vec> points;
        for (const QVector3D &p : mesh.vertices)
            points.push_back(toVec(place.map(p)));
        const bool mirrored = place.determinant() < 0;
        corners->clear();
        for (const std::array<int, 3> &t : m_triangles)
            for (int i : {0, mirrored ? 2 : 1, mirrored ? 1 : 2})
                corners->push_back(points[size_t(t[size_t(i)])]);
        return true;
    }

private:
    FaceList m_faces;
    std::vector<std::array<int, 3>> m_triangles;
};

// The parts of a mesh that hang together, each a shape with no hollows and the
// solid it is. filled says whether one of them had hollows that are lost.
struct Shapes {
    std::vector<physics::Convex> pieces;
    std::vector<physics::Solid> solids;
    bool filled = false;
};

void addShapes(const SceneObject &object, const QMatrix4x4 &place, Shapes *shapes) {
    const PolyMesh mesh = evaluatedMesh(object);
    std::vector<int> with(size_t(mesh.vertices.size()));
    std::iota(with.begin(), with.end(), 0);
    const auto top = [&](int i) {
        while (with[size_t(i)] != i)
            i = with[size_t(i)] = with[size_t(with[size_t(i)])];
        return i;
    };
    QHash<MeshEdge, int> edges;
    for (const Face face : mesh.faces)
        for (qsizetype c = 0; c < face.size(); ++c) {
            const int a = face[c], b = face[(c + 1) % face.size()];
            with[size_t(top(a))] = top(b);
            ++edges[makeEdge(a, b)];
        }
    QMap<int, std::vector<physics::Vec>> points, corners;
    QSet<int> open;
    for (auto it = edges.cbegin(); it != edges.cend(); ++it)
        if (*it != 2)
            open.insert(top(it.key().a));
    QSet<int> used;
    for (const Face face : mesh.faces)
        for (int v : face)
            used.insert(v);
    // More parts than this are one, as a heap of leaves would take for ever.
    constexpr int most = 64;
    QSet<int> tops;
    for (int v : std::as_const(used))
        tops.insert(top(v));
    const bool whole = tops.size() > most;
    for (int v = 0; v < mesh.vertices.size(); ++v)
        if (used.contains(v))
            points[whole ? 0 : top(v)].push_back(toVec(place.map(mesh.vertices[v])));
    for (int f = 0; f < int(mesh.faces.size()); ++f)
        for (const std::array<int, 3> &t : faceTriangles(mesh, f))
            for (int v : t)
                corners[whole ? 0 : top(v)].push_back(toVec(place.map(mesh.vertices[v])));
    for (auto it = points.cbegin(); it != points.cend(); ++it) {
        const physics::Convex piece = physics::shapeOf(*it);
        const physics::Solid full = physics::solidOf(piece);
        const physics::Solid own = whole || open.contains(it.key()) ? physics::Solid() : physics::solidOf(corners[it.key()]);
        const bool sound = own.volume > 1e-3 * full.volume && own.volume < 1.05 * full.volume;
        shapes->pieces.push_back(piece);
        shapes->solids.push_back(sound ? own : full);
        // The notch of an L is seen by how much less of it there is; a bowl's
        // inside, where it is open, by its corners well inside the hull.
        shapes->filled |= sound && own.volume < 0.92 * full.volume;
        if (piece.kind == physics::Convex::Hull && !sound)
            for (const physics::Vec &p : *it) {
                double deep = 1e300;
                for (size_t f = 0; f < piece.faces.size(); ++f)
                    deep = std::min(deep, dot(piece.normals[f], piece.points[size_t(piece.faces[f][0])] - p));
                if (deep > 0.05 * piece.radius) {
                    shapes->filled = true;
                    break;
                }
            }
    }
}

// How one that stands still is made: as itself, of one shape when it has no hollows, which is
// quicker and more even to lie on.
void makeStill(const SceneObject &object, const QMatrix4x4 &sized, const std::vector<physics::Vec> &inside, physics::Body *body) {
    body->moves = false;
    body->surface = surfaceOf(object, sized);
    Shapes shapes;
    addShapes(object, sized, &shapes);
    if (shapes.pieces.size() != 1 || shapes.filled)
        return;
    const physics::Convex &piece = shapes.pieces[0];
    const double full = physics::volumeOf(piece), own = physics::solidOf(body->surface).volume;
    // A room things are in is its walls; so is what isn't closed, as a floor is.
    if (std::abs(own - full) > 0.01 * full || std::any_of(inside.begin(), inside.end(), [&](const physics::Vec &p) { return physics::holds(piece, p); }))
        return;
    body->pieces = {piece};
    body->surface.clear();
}

QMatrix4x4 sizedOnly(const QVector3D &scale) {
    QMatrix4x4 place;
    place.scale(scale);
    return place;
}

// The fewest keys that go through what was recorded, a value a frame, as near as `off` allows: it
// says how far a value is from the one at a frame, as a part of what may be.
// Between two keys the ease that comes nearest is taken, and where none is near
// enough another key is put where they are farthest off.
Track thinned(Channel channel, int from, const QVector<QVector3D> &recorded, const std::function<double(const QVector3D &, int)> &off) {
    Track track{channel, {}, {}};
    int last = int(recorded.size()) - 1;
    // What lies still at the end needs no more keys.
    while (last > 0 && off(recorded[last], last - 1) < 0.02 && off(recorded.last(), last - 1) < 0.02)
        --last;
    if (last == 0)
        return track;
    const auto key = [&](int at) { return Key{from + at, recorded[at], Ease::Through}; };
    // A blow shows as a sharp bend. With keys on both sides of it, what comes
    // between two blows is a plain fall or rise, which one ease says whole.
    const auto bend = [&](int f) { return f < 1 || f >= last ? 0.0 : off(recorded[f - 1] + recorded[f + 1] - recorded[f], f); };
    track.keys = {key(0)};
    for (int f = 1; f < last; ++f)
        if (bend(f) > 3 * std::max(bend(f - 2), bend(f + 2)) + 2)
            track.keys << key(f);
    track.keys << key(last);
    const auto worst = [&](int k, int *where) {
        double most = 0;
        const int begin = track.keys[k].frame - from, end = track.keys[k + 1].frame - from;
        for (int f = begin + 1; f < end; ++f) {
            QVector3D value;
            valueAt(track, from + f, &value);
            if (const double d = off(value, f); d > most) {
                most = d;
                if (where)
                    *where = f;
            }
        }
        return most;
    };
    // From a frame, the farthest that one ease alone goes to.
    const auto reach = [&](int f, int end, Ease *how) {
        for (int to = std::min(end, f + 240); to > f + 1; --to)
            for (Ease ease : {Ease::EaseIn, Ease::EaseOut, Ease::Linear}) {
                bool fits = true;
                for (int at = f + 1; at < to && fits; ++at) {
                    const float t = float(at - f) / float(to - f), s = ease == Ease::EaseIn ? t * t : ease == Ease::EaseOut ? t * (2 - t) : t;
                    fits = off(recorded[f] + (recorded[to] - recorded[f]) * s, at) <= 1;
                }
                if (fits) {
                    *how = ease;
                    return to;
                }
            }
        *how = Ease::Linear;
        return f + 1;
    };
    // An ease changes how fast the keys at its ends are gone through, so those beside it are looked at again.
    const QVector<Key> blows = track.keys;
    const auto refine = [&] {
        for (bool again = true; again;) {
            again = false;
            for (int k = 0; k + 1 < track.keys.size(); ++k) {
                int where = 0;
                if (worst(k, &where) <= 1)
                    continue;
                Ease best = track.keys[k].ease;
                double least = 1;
                bool found = false;
                for (Ease ease : {Ease::Linear, Ease::EaseIn, Ease::EaseOut}) {
                    if (track.keys[k].ease != Ease::Through)
                        break;
                    track.keys[k].ease = ease;
                    const double beside = std::max(k > 0 ? worst(k - 1, nullptr) : 0.0, k + 2 < track.keys.size() ? worst(k + 1, nullptr) : 0.0);
                    if (const double most = std::max(worst(k, nullptr), beside); most <= least)
                        least = most, best = ease, found = true;
                    track.keys[k].ease = Ease::Through;
                }
                again = true;
                if (found) {
                    track.keys[k].ease = best;
                    continue;
                }
                track.keys[k].ease = Ease::Through;
                track.keys.insert(k + 1, key(where));
                ++k;
            }
        }
    };
    refine();
    // Between two blows, take the plain eases where they need fewer keys.
    QVector<Key> fewest;
    for (int k = 0; k + 1 < blows.size(); ++k) {
        const int begin = blows[k].frame - from, end = blows[k + 1].frame - from;
        QVector<Key> plain, curved;
        for (int f = begin; f < end;) {
            Key next = key(f);
            f = reach(f, end, &next.ease);
            plain << next;
        }
        for (const Key &one : std::as_const(track.keys))
            if (one.frame >= blows[k].frame && one.frame < blows[k + 1].frame)
                curved << one;
        fewest << (plain.size() < curved.size() ? plain : curved);
    }
    fewest << blows.last();
    track.keys = fewest;
    refine();
    return track;
}

// Says of a list the first few, and how many more there are.
void list(QJsonObject *into, const QString &name, const QJsonArray &all) {
    constexpr qsizetype most = 20;
    if (all.isEmpty())
        return;
    QJsonArray first;
    for (qsizetype i = 0; i < std::min(all.size(), most); ++i)
        first << all[i];
    into->insert(name, first);
    if (all.size() > most)
        into->insert(name + "More", int(all.size() - most));
}

// "Ball, Crate and 3 more".
QString someOf(const QJsonArray &all, const QString &field = {}) {
    QStringList names;
    for (qsizetype i = 0; i < std::min<qsizetype>(all.size(), 5); ++i)
        names << (field.isEmpty() ? all[i] : all[i].toObject().value(field)).toString();
    if (all.size() > 5)
        names << QString("%1 more").arg(all.size() - 5);
    const QString last = names.takeLast();
    return names.isEmpty() ? last : names.join(", ") + " and " + last;
}

double rounded(double value) { return std::round(value * 1000) / 1000; }

// Every other thing with a surface that is seen, at a frame.
QVector<int> othersSeen(const QVector<SceneObject> &shown, const QSet<int> &without) {
    QVector<int> ids;
    for (const SceneObject &object : shown)
        if (object.hasMesh() && object.visible && !object.tool && !without.contains(object.id))
            ids << object.id;
    return ids;
}

// A mesh as cloth, cut finer where it is too coarse to fold.
struct Made {
    PolyMesh mesh;
    physics::Cloth cloth; // In the scene's space.
    QMatrix4x4 back;      // From there to the mesh's own.
    float size = 0;       // Its longest side.
};

QString text(const QVector3D &p) { return QString("[%1, %2, %3]").arg(p.x()).arg(p.y()).arg(p.z()); }

bool makeCloth(const Run &run, const SceneObject &object, const QJsonObject &op, int detailAtFirst, Made *made, QString *error) {
    if (!object.hasMesh()) {
        *error = QString("%1 is %2, and only a mesh can be cloth").arg(nameOf(object), kindOf(object));
        return run.because("nothing", {object.name});
    }
    const Fabric *fabric = &fabrics[0];
    if (op.contains("made")) {
        const QString name = op.value("made").toString();
        const auto found = std::find_if(fabrics.begin(), fabrics.end(), [&](const Fabric &one) { return name == QLatin1String(one.name); });
        if (found == fabrics.end()) {
            *error = QString("made: %1 is none of %2%3").arg(quoted(name), namesOf(fabrics).join(", "), didYouMean(name, namesOf(fabrics)));
            return false;
        }
        fabric = &*found;
    }
    if (std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) { return one.enabled && one.type != Modifier::Subdivision && one.type != Modifier::Solidify; })) {
        *error = QString("%1 has modifiers, which would change the shape it comes to: apply them first (a subdivision and a solidify may stay)").arg(nameOf(object));
        return run.because("modifiers", {object.name});
    }
    const QMatrix4x4 place = objectTransform(object);
    bool turnsBack = false;
    made->back = place.inverted(&turnsBack);
    if (!turnsBack) {
        *error = QString("%1 has a scale of 0").arg(nameOf(object));
        return run.because("flat", {object.name});
    }
    PolyMesh &mesh = made->mesh;
    mesh = object.mesh;
    const auto longest = [&] {
        float most = 0;
        for (const Face face : mesh.faces)
            for (qsizetype c = 0; c < face.size(); ++c)
                most = std::max(most, (place.map(mesh.vertices[face[c]]) - place.map(mesh.vertices[face[(c + 1) % face.size()]])).length());
        return most;
    };
    QVector3D low(1e30f, 1e30f, 1e30f), high = -low;
    for (const QVector3D &p : std::as_const(mesh.vertices))
        for (int axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], place.map(p)[axis]);
            high[axis] = std::max(high[axis], place.map(p)[axis]);
        }
    const QVector3D box = high - low;
    const float size = made->size = std::max({box.x(), box.y(), box.z()});
    // Cloth folds only where it has points.
    const int detail = op.value("detail").toInt(detailAtFirst);
    constexpr int mostPoints = 60000;
    while (longest() > 1.5f * size / float(detail) && mesh.vertices.size() * 4 < mostPoints) {
        QSet<int> faces;
        for (int f = 0; f < int(mesh.faces.size()); ++f)
            faces.insert(f);
        mesh = subdivideFaces(mesh, faces);
    }
    if (mesh.vertices.size() > mostPoints) {
        *error = QString("%1 has %2 points, and cloth can have %3").arg(nameOf(object)).arg(mesh.vertices.size()).arg(mostPoints);
        return run.because("points", {object.name});
    }
    physics::Cloth &cloth = made->cloth;
    for (const QVector3D &p : std::as_const(mesh.vertices))
        cloth.points.push_back(toVec(place.map(p)));
    QSet<MeshEdge> edges;
    for (int f = 0; f < int(mesh.faces.size()); ++f) {
        const Face face = mesh.faces.at(f);
        for (const std::array<int, 3> &t : faceTriangles(mesh, f))
            cloth.triangles.push_back(t);
        const int count = int(face.size());
        for (int c = 0; c < count; ++c) {
            const int a = face[c], b = face[(c + 1) % count];
            if (a != b && !edges.contains(makeEdge(a, b))) {
                edges.insert(makeEdge(a, b));
                cloth.threads.push_back({a, b});
            }
            // Every corner to the next but one holds the face as it is.
            if (count > 3 && (count > 4 || c < 2))
                cloth.slants.push_back({a, face[(c + 2) % count]});
        }
    }
    const auto pinned = [&](int point) {
        if (std::find(cloth.pinned.begin(), cloth.pinned.end(), point) == cloth.pinned.end())
            cloth.pinned.push_back(point);
    };
    for (const QJsonValue &pin : op.value("pins").toArray()) {
        if (const QJsonArray ends = pin.toArray(); ends.size() == 2) {
            const physics::Vec from = toVec(vec(ends[0])), way = toVec(vec(ends[1])) - from;
            const double near = 0.3 * double(longest());
            const size_t had = cloth.pinned.size();
            for (size_t i = 0; i < cloth.points.size(); ++i) {
                const physics::Vec d = cloth.points[i] - from;
                const double along = dot(way, way) > 0 ? std::clamp(dot(d, way) / dot(way, way), 0.0, 1.0) : 0;
                if (length(d - way * along) <= near)
                    pinned(int(i));
            }
            if (cloth.pinned.size() == had) {
                *error = QString("pins: no point of %1 lies on the line from %2 to %3").arg(nameOf(object), text(vec(ends[0])), text(vec(ends[1])));
                return false;
            }
            continue;
        }
        if (pin.isDouble() && pin.toInt() >= object.mesh.vertices.size()) {
            *error = QString("pins: %1 has points 0 to %2, not %3").arg(nameOf(object)).arg(object.mesh.vertices.size() - 1).arg(pin.toInt());
            return false;
        }
        const physics::Vec wanted = toVec(pin.isDouble() ? place.map(object.mesh.vertices[pin.toInt()]) : vec(pin));
        const auto nearest = std::min_element(cloth.points.begin(), cloth.points.end(),
                                              [&](const physics::Vec &a, const physics::Vec &b) { return length(a - wanted) < length(b - wanted); });
        pinned(int(nearest - cloth.points.begin()));
    }
    cloth.thickness = op.value("thickness").toDouble(0.005 * double(size));
    cloth.weight = fabric->weight, cloth.stiffness = fabric->stiffness, cloth.friction = fabric->friction;
    return true;
}

// What it falls on: those named, or every other mesh seen. Cloths of one operation meet as
// cloth, and aren't things that lie there for each other.
bool whatItHits(const Run &run, int id, const QVector<int> &cloths, const QVector<SceneObject> &shown, const QJsonObject &op, QVector<int> *over, QString *error) {
    if (op.contains("over")) {
        if (!run.resolveAll(op.value("over").toArray(), "over", over, error))
            return false;
        over->removeIf([&](int one) { return one != id && cloths.contains(one); });
        for (int one : std::as_const(*over))
            if (one == id || !run.object(one).hasMesh()) {
                *error = QString("over: %1 is %2").arg(nameOf(run.object(one)), one == id ? "the cloth itself" : kindOf(run.object(one)) + ", which has no surface to lie on");
                return false;
            }
    } else {
        *over = othersSeen(shown, QSet<int>(cloths.cbegin(), cloths.cend()));
    }
    return true;
}

// The cloths of an operation in the scene's order, so that the order they are named in changes
// nothing, and what the operation says of each: the fields that name them one by one, made plain.
struct Asked {
    QVector<int> ids;
    QVector<QJsonObject> ops;
};
bool askedOf(const Run &run, const QVector<int> &ids, const QJsonObject &op, Asked *asked, QString *error) {
    asked->ids = ids;
    std::sort(asked->ids.begin(), asked->ids.end(), [&](int a, int b) { return run.rowOf(a) < run.rowOf(b); });
    asked->ids.erase(std::unique(asked->ids.begin(), asked->ids.end()), asked->ids.end());
    asked->ops.fill(op, asked->ids.size());
    for (const char *field : {"pins", "made", "pinnedTo"}) {
        if (!op.value(QLatin1String(field)).isObject())
            continue;
        const QJsonObject given = op.value(QLatin1String(field)).toObject();
        Said said;
        if (!said.read(run, given, field, error))
            return false;
        for (auto it = given.begin(); it != given.end(); ++it) {
            QString ignored;
            if (const int id = it.key() == allOthers ? -1 : run.resolve(it.key(), field, &ignored); id >= 0 && !asked->ids.contains(id)) {
                *error = QString("%1: %2 is none of the cloths of this operation").arg(QLatin1String(field), nameOf(run.object(id)));
                return false;
            }
        }
        for (qsizetype i = 0; i < asked->ids.size(); ++i) {
            const QJsonValue one = said.of(asked->ids[i]);
            one.isUndefined() ? asked->ops[i].remove(QLatin1String(field)) : void(asked->ops[i].insert(QLatin1String(field), one));
        }
    }
    return true;
}

// What they did as cloth before goes, so that doing it again begins where it began.
void forgetCloth(Backend &backend, const QVector<int> &ids) {
    backend.editRigs(QList<int>(ids.cbegin(), ids.cend()), [](SceneObject &one) {
        for (const QString &name : one.rig.shapes.keys())
            if (isFrameShape(name))
                one.rig.shapes.remove(name);
        one.tracks.removeIf([](const Track &track) { return track.channel == Channel::Shape && isFrameShape(track.number); });
        one.mesh.shapes.removeIf([](const ShapeKey &shape) { return isFrameShape(shape.name); });
        return true;
    });
}

// Linked copies among the cloths get a mesh each, as each comes to a shape of its own. The first
// keeps the one they had, with any copy that isn't among them.
void partCloths(Run &run, const QVector<int> &ids, QJsonArray *words) {
    QSet<QString> had;
    for (int id : ids) {
        const SceneObject object = run.object(id);
        if (object.hasMesh() && had.contains(object.meshId) && run.backend.unlink({id}, true, false))
            *words << QString("%1 has a mesh of its own now, as it falls by itself").arg(object.name);
        had.insert(object.meshId);
    }
    // One that has its mesh and moves as cloth, but isn't among them, goes on doing so.
    const QVector<SceneObject> stored = run.stored();
    for (int id : ids) {
        const SceneObject object = run.object(id);
        const auto other = std::find_if(stored.cbegin(), stored.cend(), [&](const SceneObject &one) {
            return one.hasMesh() && one.meshId == object.meshId && !ids.contains(one.id)
                && std::any_of(one.tracks.cbegin(), one.tracks.cend(), [](const Track &track) { return track.channel == Channel::Shape && isFrameShape(track.number); });
        });
        if (object.hasMesh() && other != stored.cend() && run.backend.unlink({id}, true, false))
            *words << QString("%1 has a mesh of its own now, as %2 goes on moving as cloth with the one they shared").arg(object.name, other->name);
    }
}

// Several that meet take longer the more touch each other, up to some six times as long as
// one by one: more than this would run for the better part of an hour.
bool isTooMuch(const Run &run, const std::vector<Made> &made, double frames, const QString &remedy, QString *error) {
    double points = 0;
    for (const Made &one : made)
        points += double(one.cloth.points.size());
    const bool one = made.size() < 2;
    const double most = one ? 2.4e7 : 4e6;
    if (points * frames <= most)
        return false;
    *error = QString("%1 of %2 points%3 too much to work out over %4 frames, at most %5 points: %6")
                 .arg(one ? QString("a cloth") : QString("%1 cloths").arg(made.size())).arg(points).arg(one ? " is" : " together are").arg(frames).arg(std::floor(most / frames)).arg(remedy);
    run.because(one ? "long" : "much");
    return true;
}

const QString crowded = "%1 lies on itself or on another cloth in more places than can be followed, %2: give a lower detail, a smaller thickness or fewer cloths";

// How a cloth went through something, in the result and in words.
void tellTangle(QJsonObject *said, QJsonArray *words, const QString &field, const QString &through, int threads, int worst, int first, int left, const QString &advice, const QString &with = {}) {
    if (threads <= 0)
        return;
    QJsonObject one{{"threads", threads}, {"frame", worst}, {"from", first}, {"atEnd", left}};
    if (with.isEmpty()) {
        said->insert(field, one);
    } else {
        one.insert("object", with);
        QJsonArray all = said->value(field).toArray();
        all << one;
        said->insert(field, all);
    }
    *words << QString("it goes through %1 from frame %2, worst at frame %3 in %4 places, and %5%6").arg(through).arg(first).arg(worst).arg(threads)
                  .arg(left ? QString("is still so in %1 at the end").arg(left) : QString("has come out by the end"), advice.isEmpty() ? QString() : ": " + advice);
}

} // namespace

namespace sceneops {

QString madeProblem(const QJsonValue &value) {
    if (value.isString() || isOwnStuff(value))
        return stuffProblem(value);
    if (!value.isObject() || value.toObject().isEmpty())
        return QString("a material for all, or {\"Ball\": \"rubber\", \"all\": \"wood\"}, not ") + shown(value);
    const QJsonObject each = value.toObject();
    for (auto it = each.begin(); it != each.end(); ++it)
        if (const QString why = stuffProblem(*it); !why.isEmpty())
            return it.key() + ": " + why;
    return {};
}

QString speedProblem(const QJsonValue &value) {
    const QJsonObject each = value.toObject();
    if (each.isEmpty())
        return "{\"Ball\": [5, 0, 0]}, units a second, not " + shown(value);
    for (auto it = each.begin(); it != each.end(); ++it) {
        const QJsonObject both = it->toObject();
        bool fits = vec3(*it) || !both.isEmpty();
        for (auto part = both.begin(); part != both.end(); ++part)
            fits = fits && (part.key() == "move" || part.key() == "turn") && vec3(*part);
        if (!fits)
            return it.key() + " takes [x, y, z], units a second, or {\"move\": [x, y, z], \"turn\": [x, y, z]}, the second degrees a second";
    }
    return {};
}

// What a field takes for all cloths, or for each by its name.
QString eachProblem(const QJsonValue &value, const std::function<QString(const QJsonValue &)> &problemOf) {
    const QJsonObject each = value.toObject();
    if (each.isEmpty())
        return problemOf(value);
    for (auto it = each.begin(); it != each.end(); ++it)
        if (const QString why = problemOf(*it); !why.isEmpty())
            return it.key() + ": " + why;
    return {};
}

QString fabricProblem(const QJsonValue &value) {
    return eachProblem(value, [](const QJsonValue &one) {
        const QStringList names = namesOf(fabrics);
        return names.contains(one.toString()) ? QString() : QString("%1 is none of %2%3").arg(one.isString() ? quoted(one.toString()) : shown(one), names.join(", "), didYouMean(one.toString(), names));
    });
}

QString holderProblem(const QJsonValue &value) {
    return eachProblem(value, [](const QJsonValue &one) {
        return one.isString() || one.isDouble() ? QString() : "an object or a bone, by its name, or one for each cloth, {\"Cape\": \"Chest\"}, not " + shown(one);
    });
}

QString pinsProblem(const QJsonValue &value) {
    if (!value.toObject().isEmpty())
        return eachProblem(value, pinsProblem);
    const QJsonArray list = value.toArray();
    if (!list.isEmpty() && std::all_of(list.begin(), list.end(), [](const QJsonValue &one) {
            const QJsonArray ends = one.toArray();
            return vec3(one) || (ends.size() == 2 && vec3(ends[0]) && vec3(ends[1])) || (one.isDouble() && one.toDouble() >= 0 && one.toDouble() == std::floor(one.toDouble()));
        }))
        return {};
    return "a list of points by their numbers, of places [x, y, z] in the scene, each holding the point nearest to it, or of lines [[x, y, z], [x, y, z]], each holding every point along it";
}

bool applySimulate(Run &run, const QVector<int> &asked, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const Timing timing = backend.timing();
    const int from = op.value("from").toInt(timing.first), to = op.value("to").toInt(std::max(timing.last, from + 1));
    if (to <= from) {
        *error = QString("to (%1) must be after from (%2)").arg(to).arg(from);
        return false;
    }
    if (to - from >= maxKeysPerTrack) {
        *error = QString("%1 frames are more than a track can hold: %2").arg(to - from).arg(maxKeysPerTrack);
        return run.because("frames");
    }
    // One under another that moves goes with it, as a part of it.
    const QSet<int> all(asked.cbegin(), asked.cend());
    QVector<int> movers;
    QSet<int> taken;
    QHash<int, QVector<int>> members;
    for (int id : asked) {
        bool part = false;
        for (int up = backend.parentOf(id); up > 0 && !part; up = backend.parentOf(up))
            part = all.contains(up);
        if (part)
            continue;
        QVector<int> own{id};
        // In the scene's order, as a set has another on every run, and what is
        // worked out in another order ends a little elsewhere.
        const QSet<int> under = backend.descendantsOf({id});
        for (const SceneObject &object : run.stored())
            if (object.id != id && under.contains(object.id))
                own << object.id;
        movers << id;
        members.insert(id, own);
        for (int one : std::as_const(own))
            taken.insert(one);
    }
    constexpr int most = 2000;
    if (movers.size() > most) {
        *error = QString("%1 objects are too many to move at once: %2 at most").arg(movers.size()).arg(most);
        return run.because("many");
    }
    const QVector<SceneObject> stored = run.stored(), shown = shownScene(stored, from);
    const QVector<bool> animated = animatedRows(stored);
    const auto at = [&](int id) -> const SceneObject & { return shown[run.rowOf(id)]; };
    QVector<int> still;
    if (op.contains("still")) {
        if (!run.resolveAll(op.value("still").toArray(), "still", &still, error))
            return false;
        for (int id : std::as_const(still)) {
            if (taken.contains(id)) {
                *error = QString("still: %1 is one of those that move, or goes with one").arg(nameOf(run.object(id)));
                return false;
            }
            if (!run.object(id).hasMesh()) {
                *error = QString("still: %1 is %2, which has no surface to hit").arg(nameOf(run.object(id)), kindOf(run.object(id)));
                return false;
            }
        }
    } else {
        still = othersSeen(shown, taken);
    }
    Said made, speeds;
    const QJsonValue given = op.value("made");
    if (!made.read(run, given.isString() || isOwnStuff(given) ? QJsonObject{{allOthers, given}} : given.toObject(), "made", error) || !speeds.read(run, op.value("speed").toObject(), "speed", error))
        return false;

    const QVector3D gravity = op.contains("gravity") ? vec(op.value("gravity")) : QVector3D(0, -9.81f, 0);
    // A whole number of steps a frame, 480 a second or a few more.
    const int steps = std::max(1, int(std::ceil(480.0 / timing.fps)));
    physics::World world(toVec(gravity), double(steps) * timing.fps);
    QJsonArray filled;
    std::vector<physics::Vec> middles;
    double lowest = 1e300;
    QVector<double> sizes;
    for (int id : std::as_const(movers)) {
        const SceneObject &object = run.object(id);
        for (Channel channel : {Channel::Position, Channel::Rotation})
            if (const QString why = keyRefused(object, channel); !why.isEmpty()) {
                *error = why;
                return run.because("driven", {object.name});
            }
        for (int up = backend.parentOf(id); up > 0; up = backend.parentOf(up))
            if (animated[run.rowOf(up)] || run.object(up).rig.follow.isSet()) {
                *error = QString("%1 is carried by %2, which moves by itself: unparent it, or have %2 fall with all under it").arg(nameOf(object), nameOf(run.object(up)));
                return run.because("carried", {object.name, run.object(up).name});
            }
        physics::Body body;
        const SceneObject &top = at(id);
        const QQuaternion back = turnOf(top.rotation).inverted();
        Shapes shapes;
        for (int one : std::as_const(members[id])) {
            const SceneObject &member = at(one);
            if (!member.hasMesh() || member.tool || (one != id && !member.visible))
                continue;
            if (member.hasSkin()) {
                *error = QString("%1 has a skin, and its bones say what shape it has: it can't fall as one solid thing").arg(nameOf(member));
                return run.because("skin", {member.name});
            }
            QMatrix4x4 place;
            place.rotate(back);
            place.translate(-top.position);
            addShapes(member, place * objectTransform(member), &shapes);
        }
        if (shapes.pieces.empty()) {
            *error = QString("%1 is %2 with no mesh under it, so it has nothing to fall with").arg(nameOf(object), kindOf(object));
            return run.because("nothing", {object.name});
        }
        body.pieces = shapes.pieces;
        body.solid = physics::together(shapes.solids);
        body.start = {toVec(top.position), toQuat(turnOf(top.rotation))};
        body.stuff = stuffOf(made.of(id));
        const QJsonValue speed = speeds.of(id);
        if (!speed.isUndefined()) {
            body.speed = toVec(vec(speed.isArray() ? speed : speed.toObject().value("move")));
            body.spin = toVec(vec(speed.toObject().value("turn")) * float(M_PI / 180));
        } else if (const QVector<int> frames = keyFrames(object.tracks); !frames.isEmpty() && frames.first() < from) {
            // It goes on as its keys had it going.
            const Pose before = ownPose(object, from - 0.5), after = ownPose(object, from);
            body.speed = toVec((after.position - before.position) * float(2 * timing.fps));
            float angle = 0;
            QVector3D axis;
            (turnOf(after.rotation) * turnOf(before.rotation).inverted()).getAxisAndAngle(&axis, &angle);
            if (angle > 180)
                angle -= 360;
            body.spin = toVec(axis * (angle * float(M_PI / 180 * 2 * timing.fps)));
        }
        const int number = world.add(body);
        middles.push_back(world.middle(number));
        double size = 0;
        for (const physics::Convex &piece : body.pieces)
            size = std::max(size, length(piece.centre) + std::hypot(piece.radius, piece.half));
        sizes << size;
        if (shapes.filled)
            filled << object.name;
    }
    // Where keys take those that stand still for the rest, twice a frame.
    QVector<QVector<Pose>> poses;
    if (std::any_of(still.cbegin(), still.cend(), [&](int id) { return animated[run.rowOf(id)]; }))
        for (int half = 0; half <= 2 * (to - from); ++half)
            poses << shownPoses(stored, from + half / 2.0);
    // Those that do more than go somewhere: bent, cut otherwise or resized. What only could, as a
    // body that stands through all of these frames, is as solid as the rest.
    const int perStep = steps % 2 ? 2 : 1; // Halves of a frame, or whole ones where a half isn't a whole number of steps.
    int half = -1;
    QVector<SceneObject> now;
    const auto seen = [&](int at) -> const QVector<SceneObject> & {
        if (at != half)
            now = shownScene(stored, from + at / 2.0), half = at;
        return now;
    };
    QSet<int> reshaped;
    {
        const QVector<bool> may = reshapedRows(stored, animated);
        QHash<int, PolyMesh> first;
        for (int id : std::as_const(still)) {
            const int row = run.rowOf(id);
            if (may[row] || std::any_of(stored[row].modifiers.cbegin(), stored[row].modifiers.cend(), [&](const Modifier &one) { return animated[row] && one.type == Modifier::Recipe; }))
                first.insert(id, evaluatedMesh(at(id)));
            else if (std::any_of(poses.cbegin(), poses.cend(), [&](const QVector<Pose> &all) { return all[row].scale != poses[0][row].scale; }))
                reshaped.insert(id);
        }
        for (int one = 1; one <= 2 * (to - from) && !first.isEmpty(); ++one) {
            if (!run.going(0, error))
                return false;
            for (auto it = first.begin(); it != first.end();) {
                const PolyMesh mesh = evaluatedMesh(seen(one)[run.rowOf(it.key())]);
                bool same = mesh.faces == it->faces && mesh.vertices.size() == it->vertices.size();
                // Single precision trembles by a millionth or so.
                for (qsizetype i = 0; i < mesh.vertices.size() && same; ++i)
                    same = (mesh.vertices[i] - it->vertices[i]).length() <= 1e-5f * std::max(1.0f, it->vertices[i].length());
                if (!same)
                    reshaped.insert(it.key());
                it = same ? std::next(it) : first.erase(it);
            }
        }
    }
    QString trouble, troubled;
    for (int id : std::as_const(still)) {
        const SceneObject &object = at(id);
        physics::Body body;
        body.stuff = stuffOf(made.of(id));
        if (reshaped.contains(id)) {
            // Where it goes is in its surface too, so that it stays where it is itself.
            const Bending bending(object);
            body.moves = false;
            bending.corners(object, &body.surface);
            body.pathStep = 0.5 * perStep / timing.fps;
            body.bent = [&, bending, row = run.rowOf(id)](int step, std::vector<physics::Vec> *corners) {
                const int at = std::min(step * perStep, 2 * (to - from));
                const SceneObject &then = seen(at)[row];
                if (bending.corners(then, corners))
                    return true;
                if (trouble.isEmpty())
                    trouble = QString("%1 has other faces at frame %2 than at %3, as a live boolean gives it, so what it hits can't be worked out: apply its modifiers first, or say with still what stands still and leave it out").arg(nameOf(then)).arg(from + at / 2.0).arg(from), troubled = then.name;
                return false;
            };
        } else {
            body.start = {toVec(object.position), toQuat(turnOf(object.rotation))};
            std::vector<physics::Vec> inside;
            for (const physics::Vec &p : middles)
                inside.push_back(toVec(turnOf(object.rotation).inverted().rotatedVector(fromVec(p) - object.position)));
            makeStill(object, sizedOnly(object.scale), inside, &body);
        }
        if (animated[run.rowOf(id)] && !reshaped.contains(id)) {
            body.pathStep = 0.5 / timing.fps;
            for (const QVector<Pose> &all : std::as_const(poses))
                body.path.push_back({toVec(all[run.rowOf(id)].position), toQuat(turnOf(all[run.rowOf(id)].rotation))});
        }
        const QMatrix4x4 place = objectTransform(object);
        for (const QVector3D &p : evaluatedMesh(object).vertices)
            lowest = std::min(lowest, double(place.map(p).y()));
        world.add(body);
    }
    const auto nameAt = [&](int body) { return body < movers.size() ? run.object(movers[body]).name : run.object(still[body - movers.size()]).name; };
    QJsonArray overlapped;
    for (const physics::Overlap &one : world.overlaps(1e-9)) {
        const double size = std::min(sizes[one.a], one.b < sizes.size() ? sizes[one.b] : 1e300);
        if (one.depth > 0.01 * size)
            overlapped << QJsonObject{{"object", nameAt(one.a)}, {"with", nameAt(one.b)}, {"depth", rounded(one.depth)}};
    }

    QVector<QVector<QVector3D>> places(movers.size()), turns(movers.size());
    QVector<QVector<QQuaternion>> exact(movers.size());
    int restsFrom = -1;
    for (int frame = from; frame <= to; ++frame) {
        if (!run.going(double(frame - from) / (to - from), error))
            return false;
        if (frame > from)
            world.advance(1.0 / timing.fps);
        if (!trouble.isEmpty()) {
            *error = trouble;
            return run.because("faces", {troubled});
        }
        bool rest = true;
        for (int i = 0; i < movers.size(); ++i) {
            const physics::Place place = world.place(i);
            const QQuaternion turn = fromQuat(place.turn);
            exact[i] << turn;
            // The first is as the object has it, to the last digit.
            places[i] << (frame == from ? at(movers[i]).position : fromVec(place.at));
            turns[i] << (frame == from ? at(movers[i]).rotation : nearestSameTurn(turn.toEulerAngles(), turns[i].last()));
            rest = rest && world.rests(i);
        }
        restsFrom = !rest ? -1 : restsFrom < 0 ? frame : restsFrom;
    }

    QHash<int, QVector<Track>> tracks;
    int keys = 0;
    QJsonArray unmoved;
    for (int i = 0; i < movers.size(); ++i) {
        // Three thousandths of its size, on its surface as at its middle.
        const double near = 0.003 * sizes[i];
        const Track place = thinned(Channel::Position, from, places[i], [&](const QVector3D &value, int f) { return double((value - places[i][f]).length()) / near; });
        const Track turn = thinned(Channel::Rotation, from, turns[i], [&](const QVector3D &value, int f) {
            const QQuaternion d = turnOf(value).inverted() * exact[i][f];
            return 2 * double(d.vector().length()) * sizes[i] / near;
        });
        tracks.insert(movers[i], {place, turn});
        keys += int(place.keys.size() + turn.keys.size());
        if (place.keys.isEmpty() && turn.keys.isEmpty())
            unmoved << nameAt(i);
    }
    QStringList grounded;
    backend.editRigs(QList<int>(movers.cbegin(), movers.cend()), [&](SceneObject &object) {
        const qsizetype mover = movers.indexOf(object.id);
        // What it did from there on before goes, as when this is done a second time.
        for (Channel channel : {Channel::Position, Channel::Rotation})
            if (const Track *old = trackFor(object.tracks, channel)) {
                const Track had = *old;
                // A move it is taken out of keeps the way it had come by then: the
                // same ease over the shorter way would be another.
                const auto next = std::find_if(had.keys.cbegin(), had.keys.cend(), [&](const Key &key) { return key.frame >= from; });
                if (next != had.keys.cbegin() && next != had.keys.cend() && next->frame > from) {
                    const Key &begun = *(next - 1);
                    if (begun.ease != Ease::Linear && begun.ease != Ease::Constant && begun.value != next->value)
                        for (int frame = begun.frame; frame < from; ++frame) {
                            QVector3D value;
                            valueAt(had, frame, &value);
                            setKey(&object.tracks, channel, frame, value, Ease::Linear);
                        }
                }
                for (const Key &key : had.keys)
                    if (key.frame >= from)
                        removeKey(&object.tracks, channel, key.frame);
                // What never changed as it fell has no new keys, and without the old ones it
                // would lie as it does at rest and not as it did when it began to fall.
                const Track &made = tracks[object.id][channel == Channel::Position ? 0 : 1];
                if (next != had.keys.cend() && made.keys.isEmpty())
                    setKey(&object.tracks, channel, from, (channel == Channel::Position ? places : turns)[mover].first(), Ease::Linear), ++keys;
            }
        // It falls now rather than walks, and what it was on level ground is no part of that.
        if (object.ground.isSet() && trackFor(object.tracks, Channel::Position))
            grounded << nameOf(object);
        object.ground = {};
        for (const Track &track : tracks.value(object.id))
            for (const Key &key : track.keys)
                setKey(&object.tracks, track.channel, key.frame, key.value, key.ease);
        return true;
    });

    QJsonArray fell, going;
    int resting = 0;
    for (int i = 0; i < movers.size(); ++i) {
        const physics::Vec speed = world.speed(i), spin = world.spin(i), middle = world.middle(i);
        if (world.rests(i))
            ++resting;
        else if (middle.y < lowest - sizes[i] && gravity.y() < 0)
            fell << nameAt(i);
        else
            going << QJsonObject{{"object", nameAt(i)}, {"speed", rounded(length(speed))}, {"turning", rounded(length(spin) * 180 / M_PI)}};
    }
    QJsonObject said{{"from", from}, {"to", to}, {"keys", keys}, {"atRest", resting}};
    if (restsFrom >= 0)
        said.insert("allRestFrom", restsFrom);
    list(&said, "stillMoving", going);
    list(&said, "fellOff", fell);
    list(&said, "overlapped", overlapped);
    list(&said, "neverMoved", unmoved);
    list(&said, "hollowsFilled", filled);
    outcome->extra.insert("simulated", said);

    // The same in words, with what to do about it.
    QJsonArray words;
    words << QString("%1 of %2 at rest at frame %3%4, in %5 keys").arg(resting).arg(movers.size()).arg(to)
                 .arg(restsFrom >= 0 ? QString(", all of them from frame %1").arg(restsFrom) : QString()).arg(keys);
    if (!going.isEmpty())
        words << QString("still moving at the end: %1; a later to gives them time").arg(someOf(going, "object"));
    if (!fell.isEmpty())
        words << QString("fell past everything: %1; there was nothing under them").arg(someOf(fell));
    if (!overlapped.isEmpty()) {
        const QJsonObject first = overlapped[0].toObject();
        words << QString("in each other from the start, and pushed apart: %1 in %2 by %3%4").arg(first.value("object").toString(), first.value("with").toString(), number(first.value("depth").toDouble()),
                                                                                                  overlapped.size() > 1 ? QString(", and %1 more").arg(overlapped.size() - 1) : QString());
    }
    if (!unmoved.isEmpty())
        words << QString("never moved: %1").arg(someOf(unmoved));
    if (!filled.isEmpty())
        words << QString("hit things as if their hollows were filled: %1; what stands still has its true shape, and so has what is made of parts that don't join").arg(someOf(filled));
    if (!grounded.isEmpty())
        words << groundForgotten(grounded);
    outcome->extra.insert("said", words);
    outcome->ids = movers;
    return true;
}

bool applyDrape(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const int frame = op.value("frame").toInt(run.first());
    Asked asked;
    if (!askedOf(run, ids, op, &asked, error))
        return false;
    QJsonArray draped, words;
    partCloths(run, asked.ids, &words);
    forgetCloth(backend, asked.ids);
    const QVector<SceneObject> shown = shownScene(run.stored(), frame);
    const qsizetype count = asked.ids.size();
    const auto at = [&](qsizetype i) -> const SceneObject & { return shown[run.rowOf(asked.ids[i])]; };
    std::vector<Made> made(static_cast<size_t>(count));
    std::vector<std::vector<std::vector<physics::Vec>>> surfaces(static_cast<size_t>(count));
    std::vector<physics::Falling> falling;
    for (qsizetype i = 0; i < count; ++i) {
        QVector<int> over;
        if (!makeCloth(run, at(i), asked.ops[i], 60, &made[size_t(i)], error) || !whatItHits(run, asked.ids[i], asked.ids, shown, op, &over, error))
            return false;
        for (int one : std::as_const(over))
            surfaces[size_t(i)].push_back(surfaceOf(shown[run.rowOf(one)], objectTransform(shown[run.rowOf(one)])));
        if (made[size_t(i)].cloth.points.empty()) {
            *error = QString("%1 has no points to fall").arg(nameOf(at(i)));
            return run.because("nothing", {at(i).name});
        }
        falling.push_back({&made[size_t(i)].cloth, &surfaces[size_t(i)], nullptr});
    }
    constexpr double seconds = 12;
    if (isTooMuch(run, made, seconds * 12, "give a lower detail, or drape them in operations of their own", error))
        return false;
    std::vector<physics::Met> met;
    const std::vector<physics::Settled> all = physics::settle(falling, {0, -9.81, 0}, seconds, &met, [&](double share) { return run.going(share, error); });
    if (!error->isEmpty())
        return false;
    for (qsizetype i = 0; i < count; ++i) {
        const physics::Settled &settled = all[size_t(i)];
        if (settled.crowded) {
            *error = crowded.arg(nameOf(at(i)), QString("after %1 seconds").arg(number(rounded(settled.seconds))));
            return run.because("crowded", {at(i).name});
        }
        if (settled.lost) {
            *error = QString("%1 was thrown about so fast that it can't be followed: begin with it clear of everything").arg(nameOf(at(i)));
            return run.because("lost", {at(i).name});
        }
    }
    for (qsizetype i = 0; i < count; ++i) {
        const physics::Settled &settled = all[size_t(i)];
        const SceneObject &object = at(i);
        const int id = asked.ids[i];
        PolyMesh &mesh = made[size_t(i)].mesh;
        float bottom = 1e30f, top = -1e30f;
        for (int p = 0; p < mesh.vertices.size(); ++p) {
            const QVector3D place = fromVec(settled.points[size_t(p)]);
            bottom = std::min(bottom, place.y()), top = std::max(top, place.y());
            mesh.vertices[p] = made[size_t(i)].back.map(place);
        }
        mesh.makePlain();
        // Folds are round, however sharp they look at this many points.
        if (object.material.shading == Shading::Auto)
            backend.setShading({id}, shadingName(Shading::Smooth));
        if (!backend.setMesh(id, mesh)) {
            *error = QString("%1 came to a shape that can't be kept").arg(nameOf(object));
            return false;
        }
        QJsonObject said{{"object", object.name}, {"points", int(mesh.vertices.size())}, {"seconds", rounded(settled.seconds)}, {"atRest", settled.rests},
                         {"from", rounded(double(bottom))}, {"to", rounded(double(top))}};
        words << QString("%1 lies still after %2 seconds, from %3 to %4 high").arg(object.name, number(rounded(settled.seconds)), number(rounded(double(bottom))), number(rounded(double(top))));
        if (!settled.rests) {
            said.insert("speed", rounded(settled.fastest));
            words.replace(words.size() - 1, QString("%1 still moves after %2 seconds, and is kept as it was then: drape it again to go on").arg(object.name, number(rounded(settled.seconds))));
        }
        if (settled.stretched > 0.03) {
            said.insert("stretched", rounded(settled.stretched));
            words << QString("some of its threads are off their length by %1 % and more").arg(rounded(100 * settled.stretched));
        }
        if (bottom < -100 * made[size_t(i)].size)
            said.insert("fellAway", true), words << QString("nothing stopped %1: put it over something").arg(object.name);
        if (settled.through > 0) {
            said.insert("throughOthers", settled.through);
            words << QString("it goes through what it lies on in %1 places: begin with it clear of everything, or give a higher detail or thickness").arg(settled.through);
        }
        if (settled.crossed > 0) {
            said.insert("throughItself", settled.crossed);
            words << QString("it goes through itself in %1 places").arg(settled.crossed);
        }
        QJsonArray others;
        for (const physics::Met &one : met)
            if ((one.a == int(i) || one.b == int(i)) && one.crossed > 0) {
                const QString with = at(one.a == int(i) ? one.b : one.a).name;
                others << QJsonObject{{"object", with}, {"threads", one.crossed}};
                if (one.a == int(i))
                    words << QString("it goes through %1 in %2 places: begin with them clear of each other").arg(with).arg(one.crossed);
            }
        if (!others.isEmpty())
            said.insert("throughCloth", others);
        draped << said;
    }
    outcome->extra.insert("draped", draped);
    outcome->extra.insert("said", words);
    outcome->ids = ids;
    return true;
}

bool applyCloth(Run &run, const QVector<int> &ids, const QJsonObject &op, Outcome *outcome, QString *error) {
    Backend &backend = run.backend;
    const Timing timing = backend.timing();
    const int from = op.value("from").toInt(timing.first), to = op.value("to").toInt(std::max(timing.last, from + 1));
    if (to <= from) {
        *error = QString("to (%1) must be after from (%2)").arg(to).arg(from);
        return false;
    }
    if (to - from >= maxShapeKeys) {
        *error = QString("%1 frames are more than a mesh can hold shapes for: %2").arg(to - from).arg(maxShapeKeys - 1);
        return run.because("frames");
    }
    Asked asked;
    if (!askedOf(run, ids, op, &asked, error))
        return false;
    QJsonArray parted;
    partCloths(run, asked.ids, &parted);
    forgetCloth(backend, asked.ids);
    const QVector<SceneObject> stored = run.stored(), shown = shownScene(stored, from);
    // A mesh that follows bones bends though it has no keys and never moves as an object.
    const QVector<bool> animated = animatedRows(stored), bent = reshapedRows(stored, animated);
    const QVector<SceneObject> later[2]{shownScene(stored, (from + to) / 2), shownScene(stored, to)};

    struct One {
        int id = 0, row = 0, holder = 0;
        QVector<int> over;
        QMatrix4x4 held, back;
        std::vector<std::vector<physics::Vec>> surfaces, still; // As they are now, and as it began.
        std::vector<Bending> bending;
        physics::Flow flow;
        QVector<Track> tracks;
        QVector3D low{1e30f, 1e30f, 1e30f}, high{-1e30f, -1e30f, -1e30f};
    };
    const size_t count = size_t(asked.ids.size());
    std::vector<One> cloths(count);
    std::vector<Made> made(count);
    QString trouble, troubled;
    QString halted;
    // Every cloth asks for the same frame, one after the other.
    int seen = -1;
    QVector<SceneObject> now;
    const auto sceneAt = [&](int frame) -> const QVector<SceneObject> & {
        if (frame != seen)
            now = shownScene(stored, from + frame), seen = frame;
        return now;
    };
    for (size_t i = 0; i < count; ++i) {
        One &one = cloths[i];
        const QJsonObject &own = asked.ops[qsizetype(i)];
        one.id = one.holder = asked.ids[qsizetype(i)];
        one.row = run.rowOf(one.id);
        const SceneObject &object = shown[one.row];
        if (!stored[one.row].mesh.shapes.isEmpty()) {
            *error = QString("%1 has shapes of its own (%2), and cloth takes one for every frame: remove them first").arg(nameOf(object), stored[one.row].mesh.shapes.first().name);
            return run.because("shapes", {object.name});
        }
        if (!makeCloth(run, object, own, 40, &made[i], error) || !whatItHits(run, one.id, asked.ids, shown, op, &one.over, error))
            return false;
        if (made[i].cloth.points.empty()) {
            *error = QString("%1 has no points to move").arg(nameOf(object));
            return run.because("nothing", {object.name});
        }
        if (own.contains("pinnedTo")) {
            if ((one.holder = run.resolve(own.value("pinnedTo"), "pinnedTo", error)) < 0)
                return false;
            if (made[i].cloth.pinned.empty()) {
                *error = "pinnedTo says what the pins go with: say which points with pins";
                return false;
            }
        }
        one.held = objectTransform(shown[run.rowOf(one.holder)]).inverted();
        one.back = made[i].back;
        for (int id : std::as_const(one.over)) {
            const int other = run.rowOf(id);
            one.surfaces.push_back(surfaceOf(shown[other], objectTransform(shown[other])));
            one.bending.emplace_back(shown[other]);
            one.flow.bends = one.flow.bends || bent[other];
            for (const QVector<SceneObject> &then : later)
                one.flow.bends = one.flow.bends || (animated[other] && evaluatedMesh(then[other]).vertices != evaluatedMesh(shown[other]).vertices);
        }
        one.still = one.surfaces;
        one.flow.frames = to - from;
        one.flow.frameSeconds = 1.0 / timing.fps;
        one.flow.before = op.value("before").toDouble() / timing.fps;
        one.flow.wind = toVec(vec(op.value("wind")));
        one.flow.gust = op.value("gust").toDouble(0.5);
        one.flow.at = [&, i](int frame, std::vector<std::vector<physics::Vec>> *next, std::vector<physics::Vec> *pinned) {
            One &one = cloths[i];
            const QVector<SceneObject> &now = sceneAt(frame);
            for (size_t k = 0; k < one.surfaces.size(); ++k) {
                const int other = run.rowOf(one.over[int(k)]);
                if (!animated[other] && !bent[other])
                    continue;
                if (!one.bending[k].corners(now[other], &one.surfaces[k]))
                    trouble = QString("%1 has other faces at frame %2 than at %3, as a live boolean gives it, so the cloth can't follow it: apply its modifiers first, or leave it out of over").arg(nameOf(now[other])).arg(from + frame).arg(from), troubled = now[other].name;
            }
            *next = one.surfaces;
            const QMatrix4x4 went = objectTransform(now[run.rowOf(one.holder)]) * one.held;
            for (int point : made[i].cloth.pinned)
                pinned->push_back(toVec(went.map(fromVec(made[i].cloth.points[size_t(point)]))));
            one.back = objectTransform(now[one.row]).inverted();
        };
        made[i].mesh.makePlain();
        one.flow.done = [&, i](int frame, const std::vector<physics::Vec> &points) {
            One &one = cloths[i];
            PolyMesh &mesh = made[i].mesh;
            QVector<QVector3D> moves(mesh.vertices.size());
            for (int p = 0; p < mesh.vertices.size(); ++p) {
                const QVector3D place = fromVec(points[size_t(p)]);
                for (int axis = 0; axis < 3; ++axis)
                    one.low[axis] = std::min(one.low[axis], place[axis]), one.high[axis] = std::max(one.high[axis], place[axis]);
                moves[p] = one.back.map(place) - mesh.vertices[p];
            }
            if (frame > 0 || one.flow.before > 0) {
                const int at = from + frame;
                const QString name = frameShapeName(at);
                mesh.shapes << shapeKeyOf(name, moves);
                Track track;
                track.channel = Channel::Shape, track.number = name;
                if (frame > 0)
                    track.keys << Key{at - 1, {}, Ease::Linear};
                track.keys << Key{at, {1, 0, 0}, Ease::Linear};
                if (at < to)
                    track.keys << Key{at + 1, {}, Ease::Linear};
                one.tracks << track;
            }
            return trouble.isEmpty() && run.going(double(frame) / (to - from), &halted);
        };
    }
    if (isTooMuch(run, made, to - from + op.value("before").toDouble(), made.size() < 2 ? "give a lower detail or fewer frames" : "give a lower detail or fewer frames, or simulate them in operations of their own", error))
        return false;
    std::vector<physics::Falling> falling;
    for (size_t i = 0; i < count; ++i)
        falling.push_back({&made[i].cloth, &cloths[i].still, &cloths[i].flow});
    std::vector<physics::Met> met;
    const std::vector<physics::Flowed> all = physics::flow(falling, {0, -9.81, 0}, &met);
    if (!halted.isEmpty()) {
        *error = halted;
        return false;
    }
    if (!trouble.isEmpty()) {
        *error = trouble;
        return run.because("faces", {troubled});
    }
    for (size_t i = 0; i < count; ++i) {
        if (all[i].crowded) {
            *error = crowded.arg(nameOf(shown[cloths[i].row]), QString("by frame %1").arg(from + all[i].lostAt));
            return run.because("crowded", {shown[cloths[i].row].name});
        }
        if (all[i].lost) {
            *error = QString("%1 was thrown about so fast by frame %2 that it can't be followed: begin with it clear of everything, and look whether its pins go through what it hits").arg(nameOf(shown[cloths[i].row])).arg(from + all[i].lostAt);
            return run.because("lost", {shown[cloths[i].row].name});
        }
    }
    QJsonArray moved, words = parted;
    for (size_t i = 0; i < count; ++i) {
        const One &one = cloths[i];
        const physics::Flowed &flowed = all[i];
        const SceneObject &object = shown[one.row];
        const PolyMesh &mesh = made[i].mesh;
        const QVector3D &low = one.low, &high = one.high;
        if (object.material.shading == Shading::Auto)
            backend.setShading({one.id}, shadingName(Shading::Smooth));
        if (!backend.setMesh(one.id, mesh)) {
            *error = QString("%1 came to shapes that can't be kept").arg(nameOf(object));
            return false;
        }
        backend.editRigs({one.id}, [&](SceneObject &changed) {
            changed.tracks << one.tracks;
            return true;
        });
        QJsonObject said{{"object", object.name}, {"points", int(mesh.vertices.size())}, {"pinned", int(made[i].cloth.pinned.size())},
                         {"first", from}, {"last", to}, {"speedAtEnd", rounded(flowed.fastest)},
                         {"min", QJsonArray{rounded(double(low.x())), rounded(double(low.y())), rounded(double(low.z()))}},
                         {"max", QJsonArray{rounded(double(high.x())), rounded(double(high.y())), rounded(double(high.z()))}}};
        words << QString("%1 moves as cloth over frames %2-%3: %4 points, %5 pinned, within %6 to %7").arg(object.name).arg(from).arg(to).arg(mesh.vertices.size())
                     .arg(made[i].cloth.pinned.size()).arg(text(low), text(high));
        if (flowed.stretched > 0.05) {
            said.insert("stretched", rounded(flowed.stretched));
            words << QString("it is stretched by up to %1 %: what pulls it goes fast or far").arg(rounded(100 * flowed.stretched));
        }
        tellTangle(&said, &words, "throughOthers", "what it hits", flowed.through, from + flowed.throughAt, from + flowed.throughFrom, flowed.throughAtEnd,
                   "look there; begin with it clear of everything, or give a higher detail or thickness");
        tellTangle(&said, &words, "throughItself", "itself", flowed.crossed, from + flowed.crossedAt, from + flowed.crossedFrom, flowed.crossedAtEnd, {});
        QJsonArray ignored;
        for (const physics::Met &two : met)
            if (two.a == int(i) || two.b == int(i)) {
                const QString with = shown[cloths[size_t(two.a == int(i) ? two.b : two.a)].row].name;
                tellTangle(&said, two.a == int(i) ? &words : &ignored, "throughCloth", with, two.crossed, from + two.crossedAt, from + two.crossedFrom, two.crossedAtEnd,
                           "begin with them clear of each other", with);
            }
        if (low.y() < -100 * made[i].size)
            said.insert("fellAway", true), words << QString("nothing stopped %1: put it over something, or pin it").arg(object.name);
        moved << said;
    }
    outcome->extra.insert("cloth", moved);
    outcome->extra.insert("said", words);
    outcome->ids = ids;
    return true;
}

} // namespace sceneops
