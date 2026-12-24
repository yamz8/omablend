#include "describe.h"

#include <QFileInfo>

#include <QHash>
#include <QJsonArray>
#include <QMatrix4x4>
#include <QPointF>
#include <QQuaternion>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

#include "backend.h"
#include "depthoffield.h"
#include "lights.h"
#include "attributes.h"
#include "cuts.h"
#include "modifiers.h"
#include "picking.h"
#include "shownscene.h"

namespace {
constexpr float inf = std::numeric_limits<float>::infinity();

// A number as an agent wants to read it: worked-out values (a turned
// corner, a sum of offsets) carry float noise in their last digits, so
// they are put on the nearest hundred-thousandth, and -0 is 0.
double clean(double value) {
    if (!std::isfinite(value))
        return 0;
    const double rounded = std::round(value * 1e5) / 1e5;
    return rounded == 0 ? 0.0 : rounded;
}
QJsonArray vec(const QVector3D &v) { return {clean(v.x()), clean(v.y()), clean(v.z())}; }
// A value as it was typed, the short number a float holds, as check writes
// it: 0.6, not 0.6000000238.
double typed(float value) { return clean(QString::number(value).toDouble()); }
QJsonArray typedVec(const QVector3D &v) { return {typed(v.x()), typed(v.y()), typed(v.z())}; }

struct Box {
    QVector3D min{inf, inf, inf}, max{-inf, -inf, -inf};
    bool valid() const { return min.x() <= max.x(); }
    void add(const QVector3D &p) {
        for (int i = 0; i < 3; ++i) {
            min[i] = std::min(min[i], p[i]);
            max[i] = std::max(max[i], p[i]);
        }
    }
    void add(const Box &other) {
        if (other.valid()) {
            add(other.min);
            add(other.max);
        }
    }
    QVector3D size() const { return max - min; }
    QVector3D center() const { return (min + max) / 2; }
};

QJsonValue boxJson(const Box &box) {
    if (!box.valid())
        return QJsonValue::Null;
    return QJsonObject{{"min", vec(box.min)}, {"max", vec(box.max)}, {"size", vec(box.size())}, {"center", vec(box.center())}};
}

// How far apart two boxes are along the axis that separates them most;
// zero or less when they meet or overlap on every axis.
float boxGap(const Box &a, const Box &b) {
    float gap = -inf;
    for (int i = 0; i < 3; ++i)
        gap = std::max({gap, a.min[i] - b.max[i], b.min[i] - a.max[i]});
    return gap;
}

// A rectangle on the ground plane, X then Z.
struct Patch {
    float x0 = inf, x1 = -inf, z0 = inf, z1 = -inf;
    void add(const QVector3D &p) {
        x0 = std::min(x0, p.x());
        x1 = std::max(x1, p.x());
        z0 = std::min(z0, p.z());
        z1 = std::max(z1, p.z());
    }
};

// Whether two spans on one axis share more than a sliver: a point lying in
// the other span counts, two boxes standing flush side by side don't.
bool spansMeet(float a0, float a1, float b0, float b1, float tol) {
    const float overlap = std::min(a1, b1) - std::max(a0, b0);
    const float narrow = std::min(a1 - a0, b1 - b0);
    return overlap >= std::min(narrow * 0.5f, tol) - 1e-5f;
}
bool patchesMeet(const Patch &a, const Patch &b, float tol) {
    return spansMeet(a.x0, a.x1, b.x0, b.x1, tol) && spansMeet(a.z0, a.z1, b.z0, b.z1, tol);
}

// A direction with its sign put so that it and its opposite are one key,
// on a grid of about a twentieth of a degree.
quint64 directionKey(QVector3D d) {
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) > 1e-6f) {
            if (d[i] < 0)
                d = -d;
            break;
        }
    }
    auto q = [](float c) { return quint64(std::lround(c * 1024) + 2048); };
    return q(d.x()) << 24 | q(d.y()) << 12 | q(d.z());
}

// One connected piece of an object's evaluated mesh, in world space.
struct Part {
    Box box;
    QVector<QVector3D> points;
    // Its faces' normals and its edges' directions, each direction once.
    QVector<QVector3D> normals;
    QVector<QVector3D> edges;
    bool manyEdges = false;
    // Where its lowest and highest points are, seen from above.
    Patch bottom, top;
};

// The edge directions a part keeps for the separating-axis test's cross
// products: a box has 3, a cylinder of 32 sides 17; a ball has hundreds,
// and then its face normals alone are tested.
constexpr int maxEdgeDirections = 64;

// An object as the description needs it.
struct Shape {
    bool mesh = false;
    bool visible = true;
    Box box;
    QVector<Part> parts;
    PolyMesh world;
    int vertices = 0, faces = 0;
    bool cut = false;
    // Where its lowest and highest points are, seen from above.
    Patch bottom, top;
    // How near counts as touching it (see describeTolerance).
    float tolerance = describeTolerance;
};

float toleranceOf(const Shape &a, const Shape &b) { return std::min(a.tolerance, b.tolerance); }

int findRoot(QVector<int> &up, int v) {
    while (up[v] != v) {
        up[v] = up[up[v]];
        v = up[v];
    }
    return v;
}

Shape makeShape(const SceneObject &object) {
    Shape shape;
    shape.visible = object.visible;
    if (!object.hasMesh())
        return shape;
    shape.mesh = true;
    const PolyMesh evaluated = evaluatedMesh(object, &shape.cut);
    shape.vertices = int(evaluated.vertices.size());
    shape.faces = int(evaluated.faces.size());
    const QMatrix4x4 transform = objectTransform(object);
    shape.world.faces = evaluated.faces;
    shape.world.vertices.reserve(evaluated.vertices.size());
    for (const QVector3D &v : evaluated.vertices)
        shape.world.vertices << transform.map(v);
    const QVector<QVector3D> &points = shape.world.vertices;

    // The pieces: vertices joined by sharing a face.
    const int count = int(points.size());
    QVector<int> up(count);
    for (int v = 0; v < count; ++v)
        up[v] = v;
    QVector<bool> used(count, false);
    for (const Face face : evaluated.faces) {
        for (int corner : face) {
            used[corner] = true;
            const int a = findRoot(up, face.first()), b = findRoot(up, corner);
            if (a != b)
                up[b] = a;
        }
    }
    QHash<int, int> partOfRoot;
    QVector<int> partOf(count, -1);
    // Numbered in the order their first faces come, so the original of an
    // array is part 0 and its copies follow.
    for (const Face face : evaluated.faces) {
        const int root = findRoot(up, face.first());
        if (!partOfRoot.contains(root)) {
            partOfRoot.insert(root, int(shape.parts.size()));
            shape.parts.append(Part());
        }
    }
    for (int v = 0; v < count; ++v) {
        if (!used[v])
            continue;
        partOf[v] = partOfRoot.value(findRoot(up, v));
        Part &part = shape.parts[partOf[v]];
        part.points << points[v];
        part.box.add(points[v]);
        shape.box.add(points[v]);
    }
    QVector<std::unordered_set<quint64>> normalKeys(shape.parts.size()), edgeKeys(shape.parts.size());
    for (int f = 0; f < evaluated.faces.size(); ++f) {
        const Face face = evaluated.faces[f];
        const int p = partOf[face.first()];
        Part &part = shape.parts[p];
        const QVector3D normal = faceNormal(shape.world, f);
        if (normal.lengthSquared() > 1e-18f) {
            const QVector3D n = normal.normalized();
            if (normalKeys[p].insert(directionKey(n)).second)
                part.normals << n;
        }
        if (part.manyEdges)
            continue;
        for (int c = 0; c < face.size(); ++c) {
            const QVector3D d = points[face[(c + 1) % face.size()]] - points[face[c]];
            if (d.lengthSquared() <= 1e-18f)
                continue;
            const QVector3D e = unitVector(d);
            if (edgeKeys[p].insert(directionKey(e)).second)
                part.edges << e;
        }
        if (part.edges.size() > maxEdgeDirections) {
            part.manyEdges = true;
            part.edges.clear();
        }
    }
    if (shape.box.valid()) {
        const QVector3D size = shape.box.size();
        shape.tolerance = std::clamp(describeToleranceShare * std::max({size.x(), size.y(), size.z()}), describeLeastTolerance,
                                     describeTolerance);
    }
    const float tol = shape.tolerance;
    for (Part &part : shape.parts) {
        for (const QVector3D &p : std::as_const(part.points)) {
            if (p.y() <= part.box.min.y() + tol)
                part.bottom.add(p);
            if (p.y() >= part.box.max.y() - tol)
                part.top.add(p);
        }
    }
    for (int v = 0; v < count; ++v)
        if (used[v] && points[v].y() <= shape.box.min.y() + tol)
            shape.bottom.add(points[v]);
    for (int v = 0; v < count; ++v)
        if (used[v] && points[v].y() >= shape.box.max.y() - tol)
            shape.top.add(points[v]);
    return shape;
}

// The directions every pair is tested along: the scene's axes, so the test
// is never looser than the parts' boxes, and the diagonals between them.
const QVector<QVector3D> &fixedAxes() {
    static const QVector<QVector3D> axes = [] {
        QVector<QVector3D> list{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, -1, 0}, {1, 0, 1}, {1, 0, -1},
                                {0, 1, 1}, {0, 1, -1}, {1, 1, 1}, {1, 1, -1}, {1, -1, 1}, {-1, 1, 1}};
        for (QVector3D &axis : list)
            axis.normalize();
        return list;
    }();
    return axes;
}

// A pair of parts costs (axes) × (points of both) projections. A pair may
// take up to maxPairBudget of them, and all pairs together about
// sceneBudget, a fraction of a second; past its share a pair's face
// normals are sampled evenly to keep within it.
constexpr double maxPairBudget = 4e6, minPairBudget = 1e5, sceneBudget = 1.5e8;

// The separating-axis test on the two parts' convex hulls: the overlap of
// their projections along the axis where it is least. Positive, it is how
// far one must move to come clear along that axis (the depth); negative,
// how far apart they are along the axis that parts them best.
// sampled, if given, is set when the normals had to be sampled.
float leastOverlap(const Part &a, const Part &b, float tol, double pairBudget, bool *sampled) {
    QVector<QVector3D> axes = fixedAxes();
    const double points = double(a.points.size() + b.points.size());
    const int normals = int(a.normals.size() + b.normals.size());
    const int room = int(std::max(0.0, pairBudget / std::max(1.0, points) - axes.size()));
    const int stride = normals <= room ? 1 : int(std::ceil(double(normals) / std::max(1, room)));
    if (stride > 1)
        *sampled = true;
    for (int i = 0; i < normals; i += stride)
        axes << (i < a.normals.size() ? a.normals[i] : b.normals[i - a.normals.size()]);
    if (!a.manyEdges && !b.manyEdges && double(a.edges.size()) * b.edges.size() * points <= pairBudget) {
        for (const QVector3D &ea : a.edges) {
            for (const QVector3D &eb : b.edges) {
                const QVector3D cross = QVector3D::crossProduct(ea, eb);
                if (cross.lengthSquared() > 1e-8f)
                    axes << cross.normalized();
            }
        }
    }
    float least = inf;
    for (const QVector3D &axis : std::as_const(axes)) {
        float a0 = inf, a1 = -inf, b0 = inf, b1 = -inf;
        for (const QVector3D &p : a.points) {
            const float d = QVector3D::dotProduct(p, axis);
            a0 = std::min(a0, d);
            a1 = std::max(a1, d);
        }
        for (const QVector3D &p : b.points) {
            const float d = QVector3D::dotProduct(p, axis);
            b0 = std::min(b0, d);
            b1 = std::max(b1, d);
        }
        least = std::min(least, std::min(a1 - b0, b1 - a0));
        if (least < -tol)
            break;
    }
    return least;
}

enum class Contact { Apart, Touching, Overlapping };

struct PairResult {
    Contact contact = Contact::Apart;
    float depth = 0;
    bool sampled = false;
    Box where;
};

// How many pairs of parts of the two lie within the tolerance by their boxes.
int candidatePairs(const Shape &a, const Shape &b) {
    const float tol = toleranceOf(a, b);
    int pairs = 0;
    if (!a.box.valid() || !b.box.valid() || boxGap(a.box, b.box) > tol)
        return 0;
    for (const Part &pa : a.parts) {
        if (boxGap(pa.box, b.box) > tol)
            continue;
        for (const Part &pb : b.parts)
            pairs += boxGap(pa.box, pb.box) <= tol;
    }
    return pairs;
}

PairResult compare(const Shape &a, const Shape &b, double pairBudget) {
    const float tol = toleranceOf(a, b);
    PairResult result;
    if (!a.box.valid() || !b.box.valid() || boxGap(a.box, b.box) > tol)
        return result;
    for (const Part &pa : a.parts) {
        if (boxGap(pa.box, b.box) > tol)
            continue;
        for (const Part &pb : b.parts) {
            if (boxGap(pa.box, pb.box) > tol)
                continue;
            const float least = leastOverlap(pa, pb, tol, pairBudget, &result.sampled);
            if (least < -tol)
                continue;
            Box where;
            for (int i = 0; i < 3; ++i) {
                where.min[i] = std::max(pa.box.min[i], pb.box.min[i]);
                where.max[i] = std::min(pa.box.max[i], pb.box.max[i]);
                // Parts a hair apart meet in a box turned inside out: its
                // middle is where they meet.
                if (where.min[i] > where.max[i])
                    where.min[i] = where.max[i] = (where.min[i] + where.max[i]) / 2;
            }
            if (least > tol) {
                if (result.contact != Contact::Overlapping || least > result.depth) {
                    result.depth = least;
                    result.where = where;
                }
                result.contact = Contact::Overlapping;
            } else if (result.contact == Contact::Apart) {
                result.contact = Contact::Touching;
                result.where = where;
            } else if (result.contact == Contact::Touching) {
                result.where.add(where);
            }
        }
    }
    return result;
}

// Whether some part of a sits on top of some part of b: its lowest point
// within the tolerance of b's highest, where the two are, seen from above.
bool restsOn(const Shape &a, const Shape &b) {
    const float tol = toleranceOf(a, b);
    for (const Part &pa : a.parts) {
        for (const Part &pb : b.parts) {
            if (std::abs(pa.box.min.y() - pb.box.max.y()) <= tol && patchesMeet(pa.bottom, pb.top, tol))
                return true;
        }
    }
    return false;
}

QJsonObject ref(const QVector<SceneObject> &objects, int row) {
    return {{"index", row}, {"name", objects[row].name}};
}

QString refText(const QJsonValue &value) {
    const QJsonObject object = value.toObject();
    return QString("%1 [%2]").arg(object.value("name").toString()).arg(object.value("index").toInt());
}

// What a mesh's attributes are, and between what values: the values
// themselves are in the file.
QJsonArray attributesReport(const PolyMesh &mesh) {
    QJsonArray list;
    for (const Attribute &attribute : mesh.attributes) {
        QJsonObject entry{{"name", attribute.name},
                          {"on", attributeOnName(attribute.on)},
                          {"type", attributeTypeName(attribute.type)},
                          {"count", attribute.values.size() / attribute.width()}};
        QJsonArray low, high;
        for (int i = 0; i < attribute.width() && !attribute.values.isEmpty(); ++i) {
            float least = attribute.values[i], most = least;
            for (qsizetype at = i; at < attribute.values.size(); at += attribute.width()) {
                least = std::min(least, attribute.values[at]);
                most = std::max(most, attribute.values[at]);
            }
            low << clean(least);
            high << clean(most);
        }
        entry.insert("min", attribute.width() == 1 && !low.isEmpty() ? low[0] : QJsonValue(low));
        entry.insert("max", attribute.width() == 1 && !high.isEmpty() ? high[0] : QJsonValue(high));
        list << entry;
    }
    return list;
}

// The row of the object with the lasting id, or -1.
int rowWith(const QVector<SceneObject> &objects, const QString &key) {
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].key == key)
            return row;
    return -1;
}

QJsonArray modifiersJson(const QVector<SceneObject> &stored, const SceneObject &object) {
    QJsonArray list;
    const QVector<ModifierTrouble> troubles = cutBy(object).isEmpty() ? QVector<ModifierTrouble>() : modifierTroubles(object);
    for (qsizetype i = 0; i < object.modifiers.size(); ++i) {
        const Modifier &modifier = object.modifiers[i];
        QJsonObject entry{{"type", modifierTypeName(modifier.type)}, {"enabled", modifier.enabled}};
        switch (modifier.type) {
        case Modifier::Mirror:
            entry.insert("axes", QJsonArray{modifier.axes[0], modifier.axes[1], modifier.axes[2]});
            break;
        case Modifier::Array:
            entry.insert("count", modifier.count);
            entry.insert("offset", typedVec(modifier.offset));
            break;
        case Modifier::Subdivision:
            entry.insert("levels", modifier.levels);
            break;
        case Modifier::Boolean: {
            entry.insert("how", booleanName(modifier.how));
            const int with = rowWith(stored, modifier.with);
            entry.insert("with", with < 0 ? QJsonValue() : QJsonValue(ref(stored, with)));
            entry.insert("keep", modifier.keep);
            if (const QString trouble = troubleText(troubles.value(i), with < 0 ? QString() : stored[with].name); !trouble.isEmpty())
                entry.insert("trouble", trouble);
            break;
        }
        }
        list << entry;
    }
    return list;
}

QJsonArray tracksJson(const QVector<Track> &tracks) {
    QJsonArray list;
    for (const Track &track : tracks)
        list << QJsonObject{{"channel", channelName(track.channel)},
                            {"keys", int(track.keys.size())},
                            {"first", track.keys.first().frame},
                            {"last", track.keys.last().frame}};
    return list;
}

// The render camera as numbers, as RenderScene.qml places it: at the
// camera's place, turned by its rotation, looking along its -Z, with its
// vertical field of view and the render's aspect.
struct Frustum {
    QVector3D position;
    QQuaternion back;
    float tanV = 0, tanH = 0;
    QVector3D local(const QVector3D &p) const { return back.rotatedVector(p - position); }
    bool inside(const QVector3D &p) const {
        const QVector3D l = local(p);
        const float depth = -l.z();
        const float slack = 1e-5f;
        return depth >= describeClipNear && depth <= describeClipFar && std::abs(l.x()) <= depth * tanH + slack
            && std::abs(l.y()) <= depth * tanV + slack;
    }
    // Normalised screen coordinates, 0..1 left to right and top to bottom.
    QPointF screen(const QVector3D &l) const {
        const float depth = -l.z();
        return {(l.x() / (depth * tanH) + 1) / 2, (1 - l.y() / (depth * tanV)) / 2};
    }
};

struct View {
    QString inView = "none";
    bool hasScreen = false;
    double u0 = 0, u1 = 0, v0 = 0, v1 = 0;
};

// How much of the mesh the frustum takes in: all of it, some, or none,
// and the box on screen of what is in front of the camera, the mesh cut at
// the near plane first so that what reaches behind the camera doesn't
// throw the box out.
View viewOf(const Shape &shape, const Frustum &frustum) {
    View view;
    if (shape.world.vertices.isEmpty())
        return view;
    bool all = true;
    for (const QVector3D &p : shape.world.vertices)
        all = all && frustum.inside(p);
    double u0 = inf, u1 = -inf, v0 = inf, v1 = -inf;
    auto take = [&](const QVector3D &l) {
        const QPointF s = frustum.screen(l);
        u0 = std::min(u0, s.x());
        u1 = std::max(u1, s.x());
        v0 = std::min(v0, s.y());
        v1 = std::max(v1, s.y());
    };
    QVector<QVector3D> locals;
    locals.reserve(shape.world.vertices.size());
    bool beyond = true;
    for (const QVector3D &p : shape.world.vertices) {
        locals << frustum.local(p);
        beyond = beyond && -locals.last().z() > describeClipFar;
        if (-locals.last().z() >= describeClipNear)
            take(locals.last());
    }
    for (const Face face : shape.world.faces) {
        for (int c = 0; c < face.size(); ++c) {
            const QVector3D &p = locals[face[c]], &q = locals[face[(c + 1) % face.size()]];
            const float dp = -p.z() - describeClipNear, dq = -q.z() - describeClipNear;
            if ((dp < 0) != (dq < 0))
                take(p + (q - p) * (dp / (dp - dq)));
        }
    }
    if (u0 > u1 || beyond || u1 < 0 || u0 > 1 || v1 < 0 || v0 > 1)
        return view;
    view.inView = all ? "full" : "partial";
    view.hasScreen = true;
    view.u0 = std::clamp(u0, 0.0, 1.0);
    view.u1 = std::clamp(u1, 0.0, 1.0);
    view.v0 = std::clamp(v0, 0.0, 1.0);
    view.v1 = std::clamp(v1, 0.0, 1.0);
    return view;
}

QJsonObject warning(const QString &code, const QString &message, const QJsonArray &objects = {}) {
    QJsonObject entry{{"code", code}, {"message", message}};
    if (!objects.isEmpty())
        entry.insert("objects", objects);
    return entry;
}

QString refPlain(const QVector<SceneObject> &objects, int row) { return QString("%1 [%2]").arg(objects[row].name).arg(row); }

// Whether the object has the one in the row cut out of it, as shown.
bool hasCutOut(const QVector<SceneObject> &stored, const SceneObject &object, int with) {
    for (qsizetype i = 0; i < object.modifiers.size(); ++i)
        if (const Modifier &modifier = object.modifiers[i]; modifier.type == Modifier::Boolean && modifier.enabled
            && modifier.how == BooleanKind::Difference && modifier.with == stored[with].key)
            return modifierTroubles(object).value(i) == ModifierTrouble::None;
    return false;
}

const QString relationsMethod =
    "A separating-axis test, part by part (each connected piece of an object's evaluated mesh), on the convex hulls "
    "of the parts of each pair of visible objects with a mesh, along the scene's axes and diagonals, the parts' face "
    "normals (an even sample of them for parts with many faces, more so in scenes with many close pairs; such a "
    "pair says sampled) and the cross products of their edge directions when they have few, which is exact for "
    "convex flat-faced parts such as boxes and array-built pieces, while a part that is not convex (a torus, an "
    "L-shaped mesh) counts as its hull and a round one as its faces, so things can read as touching or overlapping "
    "when they only come close, never the other way round. Two objects touch when they are within the smaller of "
    "their two tolerances: each object's is a fiftieth of its longest side, and at most the one given here.";
const QString depthMeans =
    "How far one of the two would have to move to come clear, along the axis where they overlap least: for boxes "
    "the smallest side of their overlap, for something sunk through a plane how deep it is sunk; where is the "
    "overlap of the two parts' boxes.";
const QString supportMethod =
    "onFloor: the object's lowest point is within its tolerance of y = 0. restsOn: a part of it has its lowest "
    "point within the tolerance (the smaller of the two objects') of the highest point of a part of another visible object, where the two meet seen "
    "from above. below and above: the nearest part of another visible object (or the floor) under its lowest "
    "point and over its highest, where they meet seen from above, with the gap between (negative when sunk into "
    "it by less than half its height). Each part is judged by its highest and lowest level only, so something on "
    "a lower level of a one-piece mesh (the seat of a chair made as one piece) reads as floating over it.";
} // namespace

// Each collection by its path, and what is in it itself.
QJsonArray collectionsReport(const QVector<SceneObject> &stored, const Collections &collections) {
    QHash<QString, QJsonArray> inside;
    for (int row = 0; row < stored.size(); ++row)
        if (!stored[row].collection.isEmpty())
            inside[stored[row].collection] << row;
    const QSet<QString> hidden = hiddenCollections(collections);
    QJsonArray list;
    for (const Collection &collection : collections)
        list << QJsonObject{{"id", collection.key},
                            {"name", collectionPath(collections, collection.key)},
                            {"visible", !hidden.contains(collection.key)},
                            {"objects", inside.value(collection.key)}};
    return list;
}

QJsonObject describeScene(const QVector<SceneObject> &stored, const Timing &timing, int frame, const QString &file,
                          const DescribeOptions &options) {
    const QVector<SceneObject> shown = shownScene(stored, frame);
    const int count = int(shown.size());
    const QVector<int> parents = parentRows(stored);
    const QVector<bool> animated = animatedRows(stored);
    QVector<Shape> shapes;
    shapes.reserve(count);
    for (const SceneObject &object : shown)
        shapes << makeShape(object);

    QHash<QString, int> meshUsers, materialUsers;
    for (const SceneObject &object : stored)
        if (object.hasMesh() && !object.meshId.isEmpty())
            ++meshUsers[object.meshId], ++materialUsers[object.materialId];

    QVector<bool> listed(count, options.only.isEmpty());
    for (int row : options.only)
        if (row >= 0 && row < count)
            listed[row] = true;

    // The scene's bounds: what a render can show of it.
    Box sceneBox;
    QVector<int> meshRows;
    for (int row = 0; row < count; ++row) {
        if (shapes[row].mesh && shapes[row].visible && shapes[row].box.valid()) {
            sceneBox.add(shapes[row].box);
            meshRows << row;
        }
    }

    // What touches what, among the visible meshes, the pairs near enough
    // by their boxes found first to share the time out between them.
    QVector<QPair<int, int>> near;
    double candidates = 0;
    for (int i = 0; i < meshRows.size(); ++i) {
        for (int j = i + 1; j < meshRows.size(); ++j) {
            const int a = meshRows[i], b = meshRows[j];
            if (boxGap(shapes[a].box, shapes[b].box) > toleranceOf(shapes[a], shapes[b]))
                continue;
            near << qMakePair(a, b);
            // Counted whether listed or not, so a pair gets the same
            // answer with --object as without.
            candidates += candidatePairs(shapes[a], shapes[b]);
        }
    }
    const double pairBudget = std::clamp(sceneBudget / std::max(1.0, candidates), minPairBudget, maxPairBudget);
    QJsonArray overlaps, touching;
    QVector<QVector<int>> resting(count);
    for (const auto &[a, b] : std::as_const(near)) {
        if (restsOn(shapes[a], shapes[b]))
            resting[a] << b;
        if (restsOn(shapes[b], shapes[a]))
            resting[b] << a;
        if (!listed[a] && !listed[b])
            continue;
        PairResult pair = compare(shapes[a], shapes[b], pairBudget);
        // One that has cut its own place in the other fills it, whatever
        // their hulls say.
        if (pair.contact == Contact::Overlapping && (hasCutOut(stored, shown[a], b) || hasCutOut(stored, shown[b], a)))
            pair.contact = Contact::Touching;
        QJsonObject entry{{"a", ref(stored, a)}, {"b", ref(stored, b)}, {"where", boxJson(pair.where)}};
        if (pair.sampled)
            entry.insert("sampled", true);
        if (pair.contact == Contact::Overlapping) {
            entry.insert("depth", clean(pair.depth));
            overlaps << entry;
        } else if (pair.contact == Contact::Touching) {
            touching << entry;
        }
    }
    for (QVector<int> &rows : resting)
        std::sort(rows.begin(), rows.end());

    // The camera renders are made from: the one marked, or else the first.
    int cameraRow = -1;
    for (int row = 0; row < count; ++row) {
        if (!shown[row].isCamera())
            continue;
        if (cameraRow < 0 || (shown[row].activeCamera && !shown[cameraRow].activeCamera))
            cameraRow = row;
    }
    const double aspect = options.renderHeight > 0 ? double(options.renderWidth) / options.renderHeight : 16.0 / 9;
    Frustum frustum;
    QVector<View> views(count);
    if (cameraRow >= 0) {
        const SceneObject &camera = shown[cameraRow];
        frustum.position = camera.position;
        frustum.back = QQuaternion::fromEulerAngles(camera.rotation).inverted();
        frustum.tanV = float(std::tan(qDegreesToRadians(double(camera.fieldOfView)) / 2));
        frustum.tanH = float(frustum.tanV * aspect);
        for (int row = 0; row < count; ++row)
            if (shapes[row].mesh)
                views[row] = viewOf(shapes[row], frustum);
    }

    QJsonArray objects;
    for (int row = 0; row < count; ++row) {
        if (!listed[row])
            continue;
        const SceneObject &object = shown[row];
        const Shape &shape = shapes[row];
        QJsonArray children;
        for (int other = 0; other < count; ++other)
            if (parents[other] == row)
                children << ref(stored, other);
        QJsonArray parts;
        for (int p = 0; p < std::min(int(shape.parts.size()), describeMaxParts); ++p)
            parts << boxJson(shape.parts[p].box);
        QJsonArray rests;
        for (int other : std::as_const(resting[row]))
            rests << ref(stored, other);
        QJsonArray keyFrames;
        {
            QVector<int> frames;
            for (const Track &track : stored[row].tracks)
                for (const Key &key : track.keys)
                    frames << key.frame;
            std::sort(frames.begin(), frames.end());
            frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
            for (int f : std::as_const(frames))
                keyFrames << f;
        }
        QJsonObject entry{{"id", object.key},
                          {"index", row},
                          {"name", object.name},
                          {"kind", object.kind},
                          {"parent", parents[row] >= 0 ? QJsonValue(ref(stored, parents[row])) : QJsonValue()},
                          {"children", children},
                          {"visible", object.visible},
                          {"position", vec(object.position)},
                          {"rotation", vec(object.rotation)},
                          {"scale", vec(object.scale)},
                          {"bounds", boxJson(shape.box)},
                          {"vertices", shape.vertices},
                          {"faces", shape.faces},
                          {"parts", parts},
                          {"modifiers", modifiersJson(stored, object)},
                          {"animated", animated[row]},
                          {"keyFrames", keyFrames},
                          {"restsOn", rests}};
        if (!object.collection.isEmpty())
            entry.insert("collection", collectionPath(options.collections, object.collection));
        // Said, as making the object itself visible wouldn't show it.
        if (object.withheld)
            entry.insert("hiddenByCollection", true);
        // Nor would making this one visible: it is there to cut or join these.
        if (object.tool) {
            QJsonArray shapesOf;
            for (int other = 0; other < count; ++other)
                if (cutBy(stored[other]).contains(object.key))
                    shapesOf << ref(stored, other);
            entry.insert("onlyShapes", shapesOf);
        }
        // How many others change with it when its mesh or its material does.
        if (const int others = meshUsers.value(object.meshId) - 1; others > 0)
            entry.insert("sharesMeshWith", others);
        if (const int others = materialUsers.value(object.materialId) - 1; others > 0)
            entry.insert("sharesMaterialWith", others);
        if (object.hasMesh() && !object.mesh.attributes.isEmpty())
            entry.insert("attributes", attributesReport(object.mesh));
        if (shape.parts.size() > describeMaxParts)
            entry.insert("partsTruncated", int(shape.parts.size()) - describeMaxParts);
        if (shape.cut)
            entry.insert("cut", true);
        if (!stored[row].tracks.isEmpty())
            entry.insert("tracks", tracksJson(stored[row].tracks));
        if (shape.mesh) {
            entry.insert("material",
                         QJsonObject{{"color", object.color.name(object.color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb)},
                                     {"metallic", typed(object.material.metallic)},
                                     {"roughness", typed(object.material.roughness)},
                                     {"emission", typed(object.material.emission)},
                                     {"transmission", typed(object.material.transmission)},
                                     {"ior", typed(object.material.ior)},
                                     {"shading", shadingName(object.material.shading)},
                                     {"texture", textureReport(object.material.texture, QFileInfo(file).absolutePath())}});
        } else {
            entry.insert("material", QJsonValue::Null);
        }
        if (shape.box.valid()) {
            const float bottom = shape.box.min.y();
            entry.insert("onFloor", std::abs(bottom) <= shape.tolerance);
            entry.insert("tolerance", clean(shape.tolerance));
            const float top = shape.box.max.y();
            // What is nearest under its lowest point, where the two meet
            // seen from above: the floor, or a part of another visible
            // object whose top is at or under it, or that it is sunk into.
            // An object level with the floor (a floor plane) is named
            // rather than the floor itself.
            float belowGap = bottom;
            int belowRow = -1;
            float aboveGap = inf;
            int aboveRow = -1;
            for (int other : std::as_const(meshRows)) {
                if (other == row)
                    continue;
                const float tol = toleranceOf(shape, shapes[other]);
                for (const Part &part : shapes[other].parts) {
                    const float under = bottom - part.box.max.y();
                    // Sunk counts while most of it stands out above: a shelf
                    // run through the legs isn't sunk into them.
                    const float half = (top - bottom) / 2;
                    const bool sunk = under < -tol && -under < half && part.box.min.y() < top;
                    if ((under >= -tol || sunk) && patchesMeet(shape.bottom, part.top, tol)
                        && (std::abs(under) < std::abs(belowGap) - 1e-5f
                            || (belowRow < 0 && std::abs(under) <= std::abs(belowGap) + 1e-5f))) {
                        belowGap = under;
                        belowRow = other;
                    }
                    const float over = part.box.min.y() - top;
                    const bool poked = over < -tol && -over < half && part.box.max.y() > bottom;
                    if ((over >= -tol || poked) && std::abs(over) < std::abs(aboveGap) && patchesMeet(shape.top, part.bottom, tol)) {
                        aboveGap = over;
                        aboveRow = other;
                    }
                }
            }
            entry.insert("below", QJsonObject{{"gap", clean(belowGap)},
                                              {"object", belowRow >= 0 ? QJsonValue(ref(stored, belowRow)) : QJsonValue()},
                                              {"floor", belowRow < 0}});
            entry.insert("above", aboveRow >= 0 ? QJsonValue(QJsonObject{{"gap", clean(aboveGap)}, {"object", ref(stored, aboveRow)}})
                                                : QJsonValue());
        } else {
            entry.insert("onFloor", QJsonValue::Null);
            entry.insert("below", QJsonValue::Null);
            entry.insert("above", QJsonValue::Null);
        }
        if (cameraRow >= 0 && shape.mesh) {
            const View &view = views[row];
            entry.insert("inCameraView", view.inView);
            if (view.hasScreen) {
                entry.insert("screen", QJsonObject{{"min", QJsonArray{clean(view.u0), clean(view.v0)}},
                                                   {"max", QJsonArray{clean(view.u1), clean(view.v1)}}});
                entry.insert("distance", clean((shape.box.center() - frustum.position).length()));
            }
        } else {
            entry.insert("inCameraView", QJsonValue::Null);
        }
        if (object.isLight()) {
            QJsonObject light{{"strength", typed(object.strength)},
                              {"color", object.color.name()},
                              {"shadows", object.castsShadow}};
            // A point light shines every way; a sun and a spot along -Z.
            if (object.kind != "point")
                light.insert("direction", vec(QQuaternion::fromEulerAngles(object.rotation).rotatedVector({0, 0, -1})));
            if (object.kind == "spot")
                light.insert("angle", typed(object.spotAngle));
            entry.insert("light", light);
        } else if (object.isCamera()) {
            QJsonObject camera{{"fieldOfView", typed(object.fieldOfView)},
                               {"renders", row == cameraRow},
                               {"direction", vec(QQuaternion::fromEulerAngles(object.rotation).rotatedVector({0, 0, -1}))}};
            // Depth of field, when set (see depthoffield.h).
            if (object.focus > 0)
                camera.insert("focus", typed(object.focus));
            if (object.blur > 0)
                camera.insert("blur", typed(object.blur));
            entry.insert("camera", camera);
        }
        objects << entry;
    }

    QJsonValue cameraJson;
    if (cameraRow >= 0) {
        const SceneObject &camera = shown[cameraRow];
        QJsonArray sees, misses, hidden;
        for (int row = 0; row < count; ++row) {
            if (!shapes[row].mesh)
                continue;
            if (!shapes[row].visible) {
                hidden << ref(stored, row);
                continue;
            }
            const View &view = views[row];
            QJsonObject entry = ref(stored, row);
            if (view.inView == "none") {
                misses << entry;
                continue;
            }
            entry.insert("view", view.inView);
            entry.insert("screen", QJsonObject{{"min", QJsonArray{clean(view.u0), clean(view.v0)}},
                                               {"max", QJsonArray{clean(view.u1), clean(view.v1)}}});
            entry.insert("distance", clean((shapes[row].box.center() - frustum.position).length()));
            sees << entry;
        }
        QJsonObject cameraEntry{
            {"index", cameraRow},
            {"name", camera.name},
            {"position", vec(camera.position)},
            {"rotation", vec(camera.rotation)},
            {"direction", vec(QQuaternion::fromEulerAngles(camera.rotation).rotatedVector({0, 0, -1}))},
            {"fieldOfView", typed(camera.fieldOfView)},
            {"horizontalFieldOfView", clean(qRadiansToDegrees(2 * std::atan(frustum.tanH)))},
            {"aspect", clean(aspect)},
            {"clip", QJsonArray{clean(describeClipNear), clean(describeClipFar)}},
            {"sees", sees},
            {"misses", misses},
            {"hidden", hidden},
            {"note", "Whether an object's mesh is inside the camera's frustum only, not whether something in front "
                     "hides it. screen is the box it covers in the render, 0 to 1 from the top left, cut to the "
                     "frame; distance is from the camera to the middle of its bounds."}};
        // Depth of field: where the camera focuses, what is there, and how
        // deep the sharp part of the picture is (see depthoffield.h).
        if (camera.blur > 0) {
            const double focus = focusOf(shown, camera);
            const SharpRange range = sharpRange(camera.blur, focus, camera.fieldOfView);
            QJsonArray atFocus, inFocus, depths;
            for (int row = 0; row < count; ++row) {
                if (!shapes[row].mesh || !shapes[row].visible || views[row].inView == "none"
                    || shapes[row].world.vertices.isEmpty())
                    continue;
                double nearest = std::numeric_limits<double>::max(), farthest = -nearest;
                for (const QVector3D &vertex : shapes[row].world.vertices) {
                    const double depth = depthAlong(camera, vertex);
                    nearest = std::min(nearest, depth);
                    farthest = std::max(farthest, depth);
                }
                nearest = std::max(nearest, double(describeClipNear));
                if (farthest < nearest)
                    continue;
                const double middle = std::max(depthAlong(camera, shapes[row].box.center()), double(describeClipNear));
                const double blur = circleOfConfusion(camera.blur, focus, camera.fieldOfView, middle);
                QJsonObject entry = ref(stored, row);
                entry.insert("depth", QJsonArray{clean(nearest), clean(farthest)});
                entry.insert("blur", clean(blur));
                depths << entry;
                if (nearest <= focus && farthest >= focus)
                    atFocus << ref(stored, row);
                // Its middle near enough sharp: a floor the focus plane
                // crosses far from its middle doesn't count.
                if (blur <= focusedCircle)
                    inFocus << ref(stored, row);
            }
            cameraEntry.insert("depthOfField",
                               QJsonObject{{"focus", clean(focus)},
                                           {"focusSet", camera.focus > 0},
                                           {"blur", typed(camera.blur)},
                                           {"sharp", QJsonArray{clean(range.near), std::isinf(range.far) ? QJsonValue() : QJsonValue(clean(range.far))}},
                                           {"atFocus", atFocus},
                                           {"inFocus", inFocus},
                                           {"objects", depths},
                                           {"note", QString("focus is the distance along the view that is sharp; sharp is the depth "
                                                            "range blurred less than %1 of the picture's height (null far: to the "
                                                            "horizon); atFocus are the objects the focus plane cuts, inFocus those "
                                                            "whose middle is blurred less than %2; each object's depth is its "
                                                            "nearest and farthest along the view, and blur how wide its middle is "
                                                            "blurred, as a share of the picture's height: "
                                                            "blur * |depth - focus| / (2 * depth * focus * tan(fov / 2)).")
                                                        .arg(sharpCircle)
                                                        .arg(focusedCircle)}});
        }
        cameraJson = cameraEntry;
    }

    QJsonArray lights;
    int litBy = 0;
    for (int row = 0; row < count; ++row) {
        const SceneObject &object = shown[row];
        if (!object.isLight())
            continue;
        litBy += object.visible;
        QJsonObject light{{"index", row},
                          {"name", object.name},
                          {"kind", object.kind},
                          {"strength", typed(object.strength)},
                          {"color", object.color.name()},
                          {"visible", object.visible},
                          {"shadows", object.castsShadow},
                          {"position", vec(object.position)}};
        if (object.kind != "point")
            light.insert("direction", vec(QQuaternion::fromEulerAngles(object.rotation).rotatedVector({0, 0, -1})));
        if (object.kind == "spot")
            light.insert("angle", typed(object.spotAngle));
        lights << light;
    }

    int animatedObjects = 0, keys = 0;
    for (const SceneObject &object : stored) {
        animatedObjects += !object.tracks.isEmpty();
        for (const Track &track : object.tracks)
            keys += int(track.keys.size());
    }

    // What an agent would want pointed out.
    QJsonArray warnings;
    for (const QString &unknown : options.unknownFields)
        warnings << warning("unknown-field", unknown);
    if (cameraRow < 0)
        warnings << warning("no-camera", "The scene has no camera: render has nothing to render from. Add an object "
                                         "of kind camera.");
    if (cameraJson.isObject() && cameraJson.toObject().contains("depthOfField")) {
        const QJsonObject depth = cameraJson.toObject().value("depthOfField").toObject();
        if (depth.value("inFocus").toArray().isEmpty() && !depth.value("objects").toArray().isEmpty())
            warnings << warning("nothing-in-focus",
                                QString("The camera %1 focuses %2 ahead, and nothing it sees is in focus there: every object "
                                        "is blurred. Focus it on one: {\"op\": \"set\", \"object\": %3, \"focus\": \"<name>\"}.")
                                    .arg(refPlain(stored, cameraRow), QString::number(depth.value("focus").toDouble()), QString::number(cameraRow)),
                                QJsonArray{ref(stored, cameraRow)});
    }
    // The environment lights the scene too (environment.h): a sky or an
    // image is light enough on its own, and a sky has a sun of its own.
    const Environment &environment = options.environment;
    const QString imageProblem = EnvironmentFile::imageProblem(environment);
    int suns = 0;
    for (const SceneObject &object : shown)
        suns += object.kind == "sun" && object.visible;
    if (litBy == 0 && (environment.isStudio() || !imageProblem.isEmpty()))
        warnings << warning("no-light", "The scene has no visible light: renders are lit by the built-in studio light "
                                        "until it has one.");
    if (!imageProblem.isEmpty())
        warnings << warning("environment-image", QString("The environment's image %1 is %2: renders are lit by the "
                                                         "studio in its place.").arg(environment.image, imageProblem));
    if (environment.isSky() && suns > 0)
        warnings << warning("two-suns", "The sky has a sun of its own and the scene has another: two shadows. "
                                        "Hide or remove the scene's sun, or turn the sky with sunHeight and rotation.");
    if (cameraRow >= 0 && !meshRows.isEmpty()) {
        bool seen = false;
        for (int row : std::as_const(meshRows))
            seen = seen || views[row].inView != "none";
        if (!seen)
            warnings << warning("camera-sees-nothing",
                                QString("The camera %1 sees none of the scene's visible objects.").arg(refPlain(stored, cameraRow)),
                                QJsonArray{ref(stored, cameraRow)});
        for (int row : std::as_const(meshRows)) {
            const float tol = shapes[row].tolerance;
            for (const Part &part : shapes[row].parts) {
                bool in = true;
                for (int i = 0; i < 3; ++i)
                    in = in && frustum.position[i] > part.box.min[i] + tol && frustum.position[i] < part.box.max[i] - tol;
                if (in) {
                    warnings << warning("camera-inside",
                                        QString("The camera %1 is inside the box of %2.").arg(refPlain(stored, cameraRow), refPlain(stored, row)),
                                        QJsonArray{ref(stored, cameraRow), ref(stored, row)});
                    break;
                }
            }
        }
    }
    // An image a texture names that can't be read: the object is drawn
    // without it.
    for (int row = 0; row < count; ++row) {
        const QJsonValue report = textureReport(stored[row].material.texture, QFileInfo(file).absolutePath());
        for (const QJsonValue &each : report.toObject().value("missing").toArray()) {
            const QJsonObject missing = each.toObject();
            warnings << warning("missing-image",
                                QString("%1's texture %2 %3 is %4: it is drawn without it.")
                                    .arg(refPlain(stored, row), missing.value("field").toString(),
                                         missing.value("path").toString(), missing.value("status").toString()),
                                QJsonArray{ref(stored, row)});
        }
    }
    QVector<float> largest;
    for (int row : std::as_const(meshRows)) {
        const QVector3D size = shapes[row].box.size();
        largest << std::max({size.x(), size.y(), size.z()});
    }
    QVector<float> sorted = largest;
    std::sort(sorted.begin(), sorted.end());
    const float median = sorted.isEmpty() ? 0 : sorted[sorted.size() / 2];
    for (int row = 0; row < count; ++row) {
        const Shape &shape = shapes[row];
        if (!shape.mesh)
            continue;
        if (!shape.box.valid()) {
            warnings << warning("empty-mesh", QString("%1 has no faces to draw.").arg(refPlain(stored, row)),
                                QJsonArray{ref(stored, row)});
            continue;
        }
        const QVector3D size = shape.box.size();
        const float big = std::max({size.x(), size.y(), size.z()});
        if (shape.box.max.y() < -shape.tolerance)
            warnings << warning("below-floor",
                                QString("%1 is entirely below the floor (its top is at y %2).").arg(refPlain(stored, row)).arg(clean(shape.box.max.y())),
                                QJsonArray{ref(stored, row)});
        if (big < 1e-4f)
            warnings << warning("zero-size", QString("%1 has no size: is a scale 0?").arg(refPlain(stored, row)),
                                QJsonArray{ref(stored, row)});
        else if (stored[row].kind != "plane" && stored[row].kind != importedKind
                 && std::min({size.x(), size.y(), size.z()}) < 1e-6f)
            warnings << warning("flat", QString("%1 is flat along one axis: is a scale 0?").arg(refPlain(stored, row)),
                                QJsonArray{ref(stored, row)});
        else if (shape.visible && meshRows.size() >= 3 && big > 100 * median)
            warnings << warning("enormous",
                                QString("%1 is %2 across, over a hundred times the scene's typical object (%3).")
                                    .arg(refPlain(stored, row)).arg(clean(big)).arg(clean(median)),
                                QJsonArray{ref(stored, row)});
        else if (shape.visible && meshRows.size() >= 3 && big * 100 < median)
            warnings << warning("tiny",
                                QString("%1 is %2 across, under a hundredth of the scene's typical object (%3).")
                                    .arg(refPlain(stored, row)).arg(clean(big)).arg(clean(median)),
                                QJsonArray{ref(stored, row)});
        if (!cutBy(stored[row]).isEmpty()) {
            const QVector<ModifierTrouble> troubles = modifierTroubles(shown[row]);
            for (qsizetype i = 0; i < troubles.size(); ++i) {
                const Modifier &modifier = stored[row].modifiers[i];
                if (modifier.type != Modifier::Boolean || troubles[i] == ModifierTrouble::None || troubles[i] == ModifierTrouble::Short)
                    continue;
                const int with = rowWith(stored, modifier.with);
                warnings << warning("boolean",
                                    QString("%1's modifier %2, a %3, does nothing: %4.")
                                        .arg(refPlain(stored, row)).arg(i).arg(booleanName(modifier.how),
                                             troubleText(troubles[i], with < 0 ? QString() : stored[with].name)),
                                    with < 0 ? QJsonArray{ref(stored, row)} : QJsonArray{ref(stored, row), ref(stored, with)});
            }
        }
        if (shape.cut)
            warnings << warning("cut-short",
                                QString("%1's modifiers were cut short at the limit of %2 faces.").arg(refPlain(stored, row)).arg(maxEvaluatedFaces),
                                QJsonArray{ref(stored, row)});
    }
    for (int i = 0; i < meshRows.size(); ++i) {
        const Shape &a = shapes[meshRows[i]];
        for (int j = i + 1; j < meshRows.size(); ++j) {
            const Shape &b = shapes[meshRows[j]];
            if (a.vertices == b.vertices && a.faces == b.faces && (a.box.min - b.box.min).length() < 1e-4f
                && (a.box.max - b.box.max).length() < 1e-4f)
                warnings << warning("coincident",
                                    QString("%1 and %2 are in exactly the same place: one hides the other.")
                                        .arg(refPlain(stored, meshRows[i]), refPlain(stored, meshRows[j])),
                                    QJsonArray{ref(stored, meshRows[i]), ref(stored, meshRows[j])});
        }
    }
    {
        QHash<QString, QVector<int>> byName;
        QStringList order;
        for (int row = 0; row < count; ++row) {
            if (!byName.contains(stored[row].name))
                order << stored[row].name;
            byName[stored[row].name] << row;
        }
        for (const QString &name : std::as_const(order)) {
            const QVector<int> &rows = byName[name];
            if (rows.size() < 2)
                continue;
            QJsonArray refs;
            QStringList places;
            for (int row : rows) {
                refs << ref(stored, row);
                places << QString::number(row);
            }
            warnings << warning("duplicate-name",
                                QString("%1 objects are named \"%2\" (at %3): name them by place, or rename one.")
                                    .arg(rows.size()).arg(name, places.join(", ")),
                                refs);
        }
    }

    return QJsonObject{
        {"ok", true},
        {"file", file},
        {"frame", frame},
        {"units", "scene units; Y is up"},
        {"bounds", boxJson(sceneBox)},
        {"boundsOf", "visible objects with a mesh"},
        {"tolerance", clean(describeTolerance)},
        {"objects", objects},
        {"relations", QJsonObject{{"overlaps", overlaps},
                                  {"touching", touching},
                                  {"tolerance", clean(describeTolerance)},
                                  {"method", relationsMethod},
                                  {"depthMeans", depthMeans}}},
        {"supportMethod", supportMethod},
        {"collections", collectionsReport(stored, options.collections)},
        {"camera", cameraJson},
        {"lights", lights},
        {"environment", EnvironmentFile::describe(environment)},
        {"animation", QJsonObject{{"first", timing.first},
                                  {"last", timing.last},
                                  {"fps", timing.fps},
                                  {"animatedObjects", animatedObjects},
                                  {"keys", keys}}},
        {"warnings", warnings}};
}

namespace {
// A number for the text: three decimals at most, no trailing zeros.
QString num(double value) {
    const double rounded = std::round(value * 1000) / 1000;
    return QString::number(rounded == 0 ? 0.0 : rounded);
}
// A gap: to the hundred-thousandth when it is small, as a hair's breadth is
// what matters on something modelled in metres.
QString gapText(double value) {
    return std::abs(value) < 0.01 ? QString::number(std::round(value * 1e5) / 1e5, 'g', 4) : num(value);
}
QString vecText(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    QStringList parts;
    for (const QJsonValue &c : a)
        parts << num(c.toDouble());
    return parts.join(' ');
}
QString sizeText(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    return QString("%1 × %2 × %3").arg(num(a[0].toDouble()), num(a[1].toDouble()), num(a[2].toDouble()));
}
QVector3D toVector(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    return QVector3D(float(a[0].toDouble()), float(a[1].toDouble()), float(a[2].toDouble()));
}
QString refsText(const QJsonArray &refs) {
    QStringList names;
    for (const QJsonValue &r : refs)
        names << refText(r);
    return names.join(", ");
}
} // namespace

QString describeText(const QJsonObject &d) {
    QStringList lines;
    const QJsonArray objects = d.value("objects").toArray();
    QString head = QString("%1 at frame %2").arg(d.value("file").toString()).arg(d.value("frame").toInt());
    if (d.value("bounds").isObject()) {
        const QJsonObject b = d.value("bounds").toObject();
        head += QString(": visible meshes span %1, x %2 to %3, y %4 to %5, z %6 to %7")
                    .arg(sizeText(b.value("size")))
                    .arg(num(b.value("min").toArray()[0].toDouble()), num(b.value("max").toArray()[0].toDouble()),
                         num(b.value("min").toArray()[1].toDouble()), num(b.value("max").toArray()[1].toDouble()),
                         num(b.value("min").toArray()[2].toDouble()), num(b.value("max").toArray()[2].toDouble()));
    } else {
        head += ": no visible mesh";
    }
    lines << head;
    for (const QJsonValue &value : objects) {
        const QJsonObject o = value.toObject();
        QString line = QString("%1  %2  %3").arg(o.value("index").toInt()).arg(o.value("name").toString(), o.value("kind").toString());
        if (o.value("bounds").isObject()) {
            const QJsonObject b = o.value("bounds").toObject();
            line += QString("  size %1  at %2  y %3 to %4")
                        .arg(sizeText(b.value("size")), vecText(b.value("center")))
                        .arg(num(b.value("min").toArray()[1].toDouble()), num(b.value("max").toArray()[1].toDouble()));
            if ((toVector(b.value("center")) - toVector(o.value("position"))).length() > o.value("tolerance").toDouble(describeTolerance))
                line += QString("  (origin %1)").arg(vecText(o.value("position")));
            const QVector3D r = toVector(o.value("rotation"));
            if (!r.isNull())
                line += QString("  turned %1").arg(vecText(o.value("rotation")));
            const QJsonArray rests = o.value("restsOn").toArray();
            QStringList support;
            if (o.value("onFloor").toBool())
                support << "on the floor";
            if (!rests.isEmpty())
                support << "rests on " + refsText(rests);
            if (support.isEmpty()) {
                const QJsonObject below = o.value("below").toObject();
                const double gap = below.value("gap").toDouble();
                const QString what = below.value("object").isObject() ? refText(below.value("object")) : QString("the floor");
                if (gap > 0)
                    line += QString("  floats %1 above %2").arg(gapText(gap), what);
                else
                    line += QString("  sunk %1 into %2").arg(gapText(-gap), what);
            } else {
                line += "  " + support.join(", ");
            }
            // A gap or a clash just over its top, as a leg a little short
            // of the seat it holds up: small next to its height.
            if (o.value("above").isObject()) {
                const QJsonObject above = o.value("above").toObject();
                const double gap = above.value("gap").toDouble();
                const double height = b.value("size").toArray()[1].toDouble();
                if (std::abs(gap) > o.value("tolerance").toDouble(describeTolerance) && std::abs(gap) <= std::max(0.05, 0.1 * height))
                    line += gap > 0 ? QString("  %1 short of %2 above").arg(gapText(gap), refText(above.value("object")))
                                    : QString("  pokes %1 into %2 above").arg(gapText(-gap), refText(above.value("object")));
            }
        } else if (o.value("position").isArray()) {
            line += QString("  at %1").arg(vecText(o.value("position")));
            if (o.value("bounds").isNull() && o.value("material").isObject())
                line += "  no faces";
            if (!toVector(o.value("rotation")).isNull())
                line += QString("  turned %1").arg(vecText(o.value("rotation")));
            if (o.value("light").isObject()) {
                const QJsonObject l = o.value("light").toObject();
                line += QString("  strength %1").arg(num(l.value("strength").toDouble()));
                if (l.contains("direction"))
                    line += "  pointing " + vecText(l.value("direction"));
            }
            if (o.value("camera").isObject()) {
                const QJsonObject c = o.value("camera").toObject();
                line += QString("  field of view %1  looking %2%3")
                            .arg(num(c.value("fieldOfView").toDouble()), vecText(c.value("direction")),
                                 c.value("renders").toBool() ? "  renders" : "");
            }
        }
        const QString view = o.value("inCameraView").toString();
        if (view == "partial")
            line += "  partly in view";
        else if (view == "none")
            line += "  out of view";
        if (!o.value("visible").toBool())
            line += o.value("hiddenByCollection").toBool() ? "  hidden by its collection" : "  hidden";
        if (o.contains("collection"))
            line += "  in " + o.value("collection").toString();
        if (o.value("parent").isObject())
            line += "  parent " + refText(o.value("parent"));
        if (o.value("animated").toBool()) {
            QStringList frames;
            for (const QJsonValue &f : o.value("keyFrames").toArray())
                frames << QString::number(f.toInt());
            line += frames.isEmpty() ? QString("  moves with its parent") : "  keys at " + frames.join(", ");
        }
        lines << line;
        // The second line: what it is made of, when it isn't one piece.
        QStringList detail;
        const QJsonArray parts = o.value("parts").toArray();
        if (o.value("material").isObject())
            detail << QString("%1 vertices, %2 faces").arg(o.value("vertices").toInt()).arg(o.value("faces").toInt());
        const int mesh = o.value("sharesMeshWith").toInt(), material = o.value("sharesMaterialWith").toInt();
        if (mesh > 0 && mesh == material)
            detail << QString("shares its mesh and material with %1 other%2").arg(mesh).arg(mesh == 1 ? "" : "s");
        else {
            if (mesh > 0)
                detail << QString("shares its mesh with %1 other%2").arg(mesh).arg(mesh == 1 ? "" : "s");
            if (material > 0)
                detail << QString("shares its material with %1 other%2").arg(material).arg(material == 1 ? "" : "s");
        }
        const QString texture = textureText(o.value("material").toObject().value("texture"));
        if (!texture.isEmpty())
            detail << texture;
        const QJsonArray attributes = o.value("attributes").toArray();
        if (o.contains("onlyShapes")) {
            QStringList names;
            for (const QJsonValue &one : o.value("onlyShapes").toArray())
                names << refText(one);
            detail << "not drawn: only shapes " + names.join(", ");
        }
        if (!attributes.isEmpty()) {
            QStringList names;
            for (const QJsonValue &attribute : attributes)
                names << QString("%1 (%2 on each %3)").arg(attribute["name"].toString(), attribute["type"].toString(), attribute["on"].toString());
            detail << "attributes " + names.join(", ");
        }
        if (!o.value("modifiers").toArray().isEmpty()) {
            QStringList mods;
            for (const QJsonValue &m : o.value("modifiers").toArray()) {
                const QJsonObject mod = m.toObject();
                QString text = mod.value("type").toString();
                if (text == "array")
                    text += QString(" %1 × (%2)").arg(mod.value("count").toInt()).arg(vecText(mod.value("offset")));
                else if (text == "subdivision")
                    text += QString(" %1").arg(mod.value("levels").toInt());
                else if (text == "boolean") {
                    text = mod.value("how").toString() + " with " + refText(mod.value("with"));
                    if (mod.contains("trouble"))
                        text += " (does nothing: " + mod.value("trouble").toString() + ")";
                }
                else if (text == "mirror") {
                    const QJsonArray axes = mod.value("axes").toArray();
                    for (int a = 0; a < 3; ++a)
                        if (axes[a].toBool())
                            text += QString(" ") + "XYZ"[a];
                }
                if (!mod.value("enabled").toBool())
                    text += " (off)";
                mods << text;
            }
            detail << "modifiers " + mods.join(", ");
        }
        if (parts.size() > 1 || o.contains("partsTruncated")) {
            const int total = int(parts.size()) + o.value("partsTruncated").toInt();
            QStringList where;
            for (int p = 0; p < std::min(int(parts.size()), 8); ++p) {
                const QJsonObject part = parts[p].toObject();
                where << QString("%1 at %2").arg(sizeText(part.value("size")), vecText(part.value("center")));
            }
            if (total > where.size())
                where << QString("and %1 more").arg(total - where.size());
            detail << QString("%1 parts: %2").arg(total).arg(where.join("; "));
        }
        if (!detail.isEmpty() && (parts.size() > 1 || !o.value("modifiers").toArray().isEmpty() || !texture.isEmpty() || !attributes.isEmpty() || o.contains("onlyShapes")))
            lines << "   " + detail.join("  ");
    }

    const QJsonObject relations = d.value("relations").toObject();
    const QJsonArray overlaps = relations.value("overlaps").toArray(), touching = relations.value("touching").toArray();
    if (overlaps.isEmpty() && touching.isEmpty()) {
        lines << "Nothing overlaps or touches.";
    } else {
        for (const QJsonValue &value : overlaps) {
            const QJsonObject o = value.toObject();
            lines << QString("overlap  %1 and %2, %3 deep").arg(refText(o.value("a")), refText(o.value("b")), num(o.value("depth").toDouble()));
        }
        for (const QJsonValue &value : touching) {
            const QJsonObject o = value.toObject();
            lines << QString("touch    %1 and %2").arg(refText(o.value("a")), refText(o.value("b")));
        }
    }
    lines << QString("(contact within %1 units, tested part by part on convex hulls: close round or hollow shapes can "
                     "read as touching or overlapping)")
                 .arg(num(relations.value("tolerance").toDouble()));

    if (d.value("camera").isObject()) {
        const QJsonObject c = d.value("camera").toObject();
        QStringList seen;
        for (const QJsonValue &value : c.value("sees").toArray()) {
            const QJsonObject s = value.toObject();
            const QJsonArray lo = s.value("screen").toObject().value("min").toArray(), hi = s.value("screen").toObject().value("max").toArray();
            seen << QString("%1 %2 (x %3-%4, y %5-%6)")
                        .arg(refText(s), s.value("view").toString(), num(lo[0].toDouble()), num(hi[0].toDouble()),
                             num(lo[1].toDouble()), num(hi[1].toDouble()));
        }
        lines << QString("camera %1 at %2 looking %3, field of view %4 (%5 across)")
                     .arg(refText(c), vecText(c.value("position")), vecText(c.value("direction")),
                          num(c.value("fieldOfView").toDouble()), num(c.value("horizontalFieldOfView").toDouble()));
        lines << "  sees " + (seen.isEmpty() ? QString("nothing") : seen.join(", "));
        if (c.value("depthOfField").isObject()) {
            const QJsonObject f = c.value("depthOfField").toObject();
            const QJsonArray sharp = f.value("sharp").toArray();
            QStringList blurs;
            for (const QJsonValue &value : f.value("objects").toArray())
                blurs << QString("%1 %2").arg(refText(value.toObject()), num(value.toObject().value("blur").toDouble()));
            lines << QString("  depth of field: blur %1, focus %2%3 (%4), sharp from %5 to %6")
                         .arg(num(f.value("blur").toDouble()), num(f.value("focus").toDouble()),
                              f.value("focusSet").toBool() ? QString() : QString(" (none set: what is in the middle)"),
                              f.value("atFocus").toArray().isEmpty() ? QString("nothing there") : "on " + refsText(f.value("atFocus").toArray()),
                              num(sharp[0].toDouble()), sharp[1].isNull() ? QString("the horizon") : num(sharp[1].toDouble()));
            if (!blurs.isEmpty())
                lines << "  blurred by (share of the picture's height): " + blurs.join(", ");
        }
        if (!c.value("misses").toArray().isEmpty())
            lines << "  misses " + refsText(c.value("misses").toArray());
        lines << "  (frustum only, not what hides what; screen 0 to 1 from the top left)";
    } else {
        lines << "no camera";
    }
    const QJsonArray lights = d.value("lights").toArray();
    if (!lights.isEmpty()) {
        QStringList names;
        for (const QJsonValue &value : lights) {
            const QJsonObject l = value.toObject();
            names << QString("%1 %2 %3%4").arg(refText(l), l.value("kind").toString(), num(l.value("strength").toDouble()),
                                               l.value("visible").toBool() ? "" : " hidden");
        }
        lines << "lights " + names.join(", ");
    }
    const QJsonObject environment = d.value("environment").toObject();
    if (environment.value("kind").toString() != "studio" || environment.value("strength").toDouble() != 1
        || environment.value("rotation").toDouble() != 0 || environment.value("visible").toBool()) {
        QString line = "environment " + environment.value("kind").toString();
        if (environment.contains("image"))
            line += " " + environment.value("image").toString();
        if (environment.contains("sunHeight"))
            line += " sun " + num(environment.value("sunHeight").toDouble()) + " degrees up";
        line += QString(", strength %1, rotation %2").arg(num(environment.value("strength").toDouble()),
                                                           num(environment.value("rotation").toDouble()));
        if (environment.value("visible").toBool())
            line += ", visible";
        lines << line;
        const QJsonObject sun = environment.value("sun").toObject();
        if (!sun.isEmpty())
            lines << QString("  its sun shines %1, %2, brightness %3")
                         .arg(vecText(sun.value("direction")), sun.value("color").toString(),
                              num(sun.value("brightness").toDouble()));
    }
    const QJsonObject animation = d.value("animation").toObject();
    if (animation.value("animatedObjects").toInt() > 0)
        lines << QString("animation frames %1-%2 at %3 fps, %4 animated")
                     .arg(animation.value("first").toInt())
                     .arg(animation.value("last").toInt())
                     .arg(animation.value("fps").toInt())
                     .arg(animation.value("animatedObjects").toInt());
    for (const QJsonValue &value : d.value("warnings").toArray())
        lines << "warning: " + value.toObject().value("message").toString();
    return lines.join('\n');
}
