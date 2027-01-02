#include "describe.h"

#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QPointF>
#include <QQuaternion>
#include <QSet>
#include <QStringList>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

#include "backend.h"
#include "curve.h"
#include "cuts.h"
#include "depthoffield.h"
#include "describeparts.h"
#include "modifiers.h"
#include "particlescene.h"
#include "parallel.h"
#include "sceneroom.h"
#include "scenefile.h"
#include "shownscene.h"
#include "varypictures.h"
#include "studiokey.h"
#include "text.h"

using namespace describing;

namespace describing {

double typed(float value) { return clean(QString::number(value).toDouble()); }

// A number as an agent wants to read it: worked-out values (a turned
// corner, a sum of offsets) carry float noise in their last digits, so
// they are put on the nearest hundred-thousandth, and -0 is 0.
double clean(double value) {
    if (!std::isfinite(value))
        return 0;
    const double rounded = std::round(value * 1e5) / 1e5;
    return rounded == 0 ? 0.0 : rounded;
}

} // namespace describing

namespace {
// What an area light shines from.
void addPanel(const SceneObject &object, QJsonObject *light) {
    if (object.kind != "area")
        return;
    light->insert("shape", panelShapeName(object.panel.disc));
    light->insert("width", double(object.panel.width));
    light->insert("height", double(object.panel.tall()));
}


QJsonArray vec(const QVector3D &v) { return {clean(v.x()), clean(v.y()), clean(v.z())}; }

} // namespace

namespace describing {

QJsonArray typedVec(const QVector3D &v) { return {typed(v.x()), typed(v.y()), typed(v.z())}; }

} // namespace describing

namespace {

QJsonValue boxJson(const Box &box) {
    if (!box.valid())
        return QJsonValue::Null;
    return QJsonObject{{"min", vec(box.min)}, {"max", vec(box.max)}, {"size", vec(box.size())}, {"center", vec(box.center())}};
}

} // namespace

namespace describing {

// How far apart two boxes are along the axis that separates them most;
// zero or less when they meet or overlap on every axis.
float boxGap(const Box &a, const Box &b) {
    float gap = -inf;
    for (int i = 0; i < 3; ++i)
        gap = std::max({gap, a.min[i] - b.max[i], b.min[i] - a.max[i]});
    return gap;
}

// Whether the one box is all in the other.
bool isIn(const Box &one, const Box &other, float tol) {
    for (int i = 0; i < 3; ++i)
        if (one.min[i] < other.min[i] - tol || one.max[i] > other.max[i] + tol)
            return false;
    return true;
}

QJsonObject ref(const QVector<SceneObject> &objects, int row) {
    return {{"index", row}, {"name", objects[row].name}};
}

QString refText(const QJsonValue &value) {
    const QJsonObject object = value.toObject();
    return QString("%1 [%2]").arg(object.value("name").toString()).arg(object.value("index").toInt());
}

// The row of the object with the lasting id, or -1.
int rowWith(const QVector<SceneObject> &objects, const QString &key) {
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].key == key)
            return row;
    return -1;
}

} // namespace describing

namespace {

// The render camera as numbers, as RenderScene.qml places it: at the
// camera's place, turned by its rotation, looking along its -Z, with its
// vertical field of view and the render's aspect.
struct Frustum {
    QVector3D position;
    QQuaternion back;
    float tanV = 0, tanH = 0;
    bool level = false; // Without perspective: those are half the picture's size at any depth.
    float at(float depth) const { return level ? 1 : depth; }
    QVector3D local(const QVector3D &p) const { return back.rotatedVector(p - position); }
    bool inside(const QVector3D &p) const {
        const QVector3D l = local(p);
        const float depth = -l.z();
        const float slack = 1e-5f;
        return depth >= describeClipNear && (level || depth <= describeClipFar) && std::abs(l.x()) <= at(depth) * tanH + slack
            && std::abs(l.y()) <= at(depth) * tanV + slack;
    }
    // Normalised screen coordinates, 0..1 left to right and top to bottom.
    QPointF screen(const QVector3D &l) const {
        const float depth = -l.z();
        return {(l.x() / (at(depth) * tanH) + 1) / 2, (1 - l.y() / (at(depth) * tanV)) / 2};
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
    const QVector<QVector3D> vertices = worldVertices(shape);
    if (vertices.isEmpty())
        return view;
    const bool all = std::all_of(vertices.cbegin(), vertices.cend(), [&](const QVector3D &p) { return frustum.inside(p); });
    double u0 = inf, u1 = -inf, v0 = inf, v1 = -inf;
    auto take = [&](const QVector3D &l) {
        const QPointF s = frustum.screen(l);
        u0 = std::min(u0, s.x());
        u1 = std::max(u1, s.x());
        v0 = std::min(v0, s.y());
        v1 = std::max(v1, s.y());
    };
    QVector<QVector3D> locals;
    locals.reserve(vertices.size());
    bool beyond = true, behind = false;
    for (const QVector3D &p : vertices) {
        locals << frustum.local(p);
        beyond = beyond && -locals.last().z() > describeClipFar;
        if (-locals.last().z() >= describeClipNear)
            take(locals.last());
        else
            behind = true;
    }
    // No edge crosses the near plane when nothing is behind it.
    for (const Face face : behind ? shape.cast->form->mesh.faces : FaceList()) {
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

} // namespace

namespace describing {

QJsonObject warning(const QString &code, const QString &message, const QJsonArray &objects) {
    QJsonObject entry{{"code", code}, {"message", message}};
    if (!objects.isEmpty())
        entry.insert("objects", objects);
    return entry;
}

} // namespace describing

namespace {

QString refPlain(const QVector<SceneObject> &objects, int row) { return QString("%1 [%2]").arg(objects[row].name).arg(row); }

const QString relationsMethod =
    "Part by part (each connected piece of an object's evaluated mesh), for each pair of visible objects with a "
    "mesh. Two parts that are their own convex hulls (boxes, balls, cylinders, array-built pieces) are parted by a "
    "separating-axis test, which is exact for flat-sided ones; every other pair, hollow, bent or round, by the parts' "
    "own triangles: they touch where those come within the tolerance, and overlap where one is deeper than that "
    "inside the other. A pair that says byHull has a part of too many triangles to go through, and counts it as its "
    "hull, full where it is hollow. Two objects touch when they are within the smaller of their two tolerances: "
    "each object's is a fiftieth of its longest side, and at most the one given here.";

const QString depthMeans =
    "How far one of the two would have to move to come clear, along the axis where they overlap least: for boxes "
    "the smallest side of their overlap, for something sunk through a plane how deep it is sunk; for hollow and "
    "bent shapes the least of the straight, slanting and square ways out. where is the box round where they meet.";

const QString supportMethod =
    "onFloor: the object's lowest point is within its tolerance of y = 0. restsOn: its lowest points are within the "
    "tolerance (the smaller of the two objects') of another visible object's upper side under them, or, when it would "
    "float by those, some other part of its underside is, on a slope or an edge: a vase in a tray, a box on a ramp. A side "
    "within 10 degrees of upright holds nothing up, and what is inside a thing only when nothing else does. below: "
    "what is nearest under it, another visible object or the floor, with how far it would fall before it met that, "
    "negative when it is sunk into it by less than half its height. above: the nearest part of another visible object "
    "straight over its highest points, with the gap between, negative in the same way.";

// Two that meet, and how.
struct Met {
    int a, b;
    PairResult pair;
};

// How many of its pairs each object keeps when there are too many to tell all.
int fewestPairs(int objects) { return std::max(4, describeMostPairs / std::max(1, objects)); }

// The pairs of one kind. A thousand objects in one place are half a million
// pairs, more than anyone reads and gigabytes as JSON: past describeMostPairs
// each object keeps its deepest, and what is left out is counted. The ground a
// thousand trees stand in keeps them all, as each tree has few.
class PairList {
public:
    PairList(int objects, const QSet<QPair<int, int>> &wanted) : m_objects(objects), m_wanted(wanted) {}

    void add(const Met &met) {
        m_pairs.push_back(met);
        if (m_pairs.size() > 4 * size_t(describeMostPairs) && m_pairs.size() > 2 * m_shortened)
            shorten();
    }

    const std::vector<Met> &kept() {
        if (m_pairs.size() + size_t(m_leftOut) > size_t(describeMostPairs))
            shorten();
        return m_pairs;
    }
    int leftOut() const { return m_leftOut; }

private:
    void shorten() {
        const auto inOrder = [](const Met &one, const Met &other) { return std::pair(one.a, one.b) < std::pair(other.a, other.b); };
        std::sort(m_pairs.begin(), m_pairs.end(), [&](const Met &one, const Met &other) {
            return one.pair.depth != other.pair.depth ? one.pair.depth > other.pair.depth : inOrder(one, other);
        });
        const int most = fewestPairs(m_objects);
        std::vector<int> told(size_t(m_objects), 0);
        const auto from = std::remove_if(m_pairs.begin(), m_pairs.end(), [&](const Met &met) {
            const int ofA = told[size_t(met.a)]++, ofB = told[size_t(met.b)]++;
            return ofA >= most && ofB >= most && !m_wanted.contains(qMakePair(met.a, met.b));
        });
        m_leftOut += int(m_pairs.end() - from);
        m_pairs.erase(from, m_pairs.end());
        std::sort(m_pairs.begin(), m_pairs.end(), inOrder);
        m_shortened = m_pairs.size();
    }

    int m_objects;
    const QSet<QPair<int, int>> &m_wanted;
    std::vector<Met> m_pairs;
    size_t m_shortened = 0;
    int m_leftOut = 0;
};

// The same for what each rests on: how many of them are left out, by row.
QVector<int> shortenRests(QVector<QVector<int>> &resting, const QSet<QPair<int, int>> &wanted) {
    const int count = int(resting.size()), most = fewestPairs(count);
    QVector<int> leftOut(count, 0);
    qsizetype all = 0;
    for (const QVector<int> &rows : std::as_const(resting))
        all += rows.size();
    if (all <= describeMostPairs)
        return leftOut;
    for (int row = 0; row < count; ++row) {
        QVector<int> kept;
        for (int other : std::as_const(resting[row]))
            if (kept.size() < most || wanted.contains(qMakePair(std::min(row, other), std::max(row, other))))
                kept << other;
        leftOut[row] = int(resting[row].size() - kept.size());
        resting[row] = kept;
    }
    return leftOut;
}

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

DescribeOptions describeOptions(const Backend &backend) {
    DescribeOptions options;
    options.renderWidth = backend.renderWidth();
    options.renderHeight = backend.renderHeight();
    options.environment = backend.environment();
    options.view = backend.renderSettings().view;
    options.shutter = backend.renderSettings().shutter;
    options.halo = backend.renderSettings().halo;
    options.collections = backend.collections();
    options.unknownFields = unknownFields(backend.storedObjects(), backend.extraFields());
    return options;
}

QJsonObject describeScene(const QVector<SceneObject> &stored, const Timing &timing, int frame, const QString &file,
                          const DescribeOptions &options) {
    const QVector<SceneObject> shown = shownScene(stored, frame);
    const int count = int(shown.size());
    const QVector<int> parents = parentRows(stored);
    const QVector<bool> animated = animatedRows(stored);
    // What is wrong with formulas and paths, asked of all at once.
    QVector<int> rigRows;
    for (int row = 0; row < count; ++row)
        if (hasRig(stored[row]))
            rigRows << row;
    const QHash<int, QStringList> rigged = rigTroubles(stored, rigRows);
    QVector<int> every(count);
    std::iota(every.begin(), every.end(), 0);
    const QVector<Shape> shapes = shapesOf(shown, every);
    ParticlesDrawn particlesDrawn;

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
    QVector<QVector<int>> resting(count), leaning(count);
    PairList overlapping(count, options.pairs), touches(count, options.pairs);
    meetings(shapes, nearPairs(shapes, meshRows), listed, [&](int a, int b, const PairContact &contact) {
        const float tol = toleranceOf(shapes[a], shapes[b]);
        const bool aInB = isIn(shapes[a].box, shapes[b].box, tol), bInA = isIn(shapes[b].box, shapes[a].box, tol);
        Stand aOnB = contact.aOnB, bOnA = contact.bOnA;
        // Each on the other, as a peg and the wall it goes into: what is in it is
        // held by it, and else the smaller by the larger.
        if (aOnB != Stand::None && aOnB == bOnA) {
            const auto longest = [&](int row) {
                const QVector3D size = shapes[row].box.size();
                return std::max({size.x(), size.y(), size.z()});
            };
            (aInB != bInA ? aInB : longest(a) < longest(b)) ? bOnA = Stand::None : aOnB = Stand::None;
        }
        // A room's ceiling touches the cupboard in it, and a book's cover its
        // pages, but neither stands on them unless nothing else holds it, as a
        // parasol does on its pole.
        if (aOnB > bOnA)
            (aOnB == Stand::Stands && !bInA ? resting : leaning)[a] << b;
        else if (bOnA > aOnB)
            (bOnA == Stand::Stands && !aInB ? resting : leaning)[b] << a;
        Met met{a, b, contact.result};
        // One that has cut its own place in the other fills it, whatever
        // their hulls say.
        if (met.pair.contact == Contact::Overlapping && (hasCutOut(stored, shown[a], b) || hasCutOut(stored, shown[b], a)))
            met.pair.contact = Contact::Touching;
        if (met.pair.contact == Contact::Overlapping)
            overlapping.add(met);
        else if (met.pair.contact == Contact::Touching)
            touches.add(met);
    });
    const auto pairsJson = [&](PairList &list, bool deep) {
        QJsonArray pairs;
        for (const Met &met : list.kept()) {
            QJsonObject entry{{"a", ref(stored, met.a)}, {"b", ref(stored, met.b)}, {"where", boxJson(met.pair.where)}};
            if (met.pair.sampled)
                entry.insert("sampled", true);
            if (met.pair.byHull)
                entry.insert("byHull", true);
            if (madeWith(stored[met.a], stored[met.b]))
                entry.insert("madeWith", true);
            if (deep)
                entry.insert("depth", clean(met.pair.depth));
            pairs << entry;
        }
        return pairs;
    };
    const QJsonArray overlaps = pairsJson(overlapping, true), touching = pairsJson(touches, false);
    // What its lowest points say comes first: only what floats by those is held by
    // what it leans on, or else falls until any of it meets something.
    QVector<Support> supports = supportsOf(shapes, meshRows, listed);
    QVector<int> floating;
    for (int row = 0; row < count; ++row) {
        if (!listed[row] || !shapes[row].box.valid() || !resting[row].isEmpty() || supports[row].belowGap <= shapes[row].tolerance
            || std::abs(shapes[row].box.min.y()) <= shapes[row].tolerance)
            continue;
        if (leaning[row].isEmpty()) {
            floating << row;
            continue;
        }
        resting[row] = leaning[row];
        supports[row].belowGap = 0;
        supports[row].below = *std::min_element(resting[row].cbegin(), resting[row].cend());
    }
    fallsOnto(shapes, meshRows, floating, &supports);
    for (QVector<int> &rows : resting)
        std::sort(rows.begin(), rows.end());
    const QVector<int> restsLeftOut = shortenRests(resting, options.pairs);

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
        frustum.level = camera.parallelHeight > 0;
        frustum.tanV = frustum.level ? camera.parallelHeight / 2 : float(std::tan(qDegreesToRadians(double(camera.fieldOfView)) / 2));
        frustum.tanH = float(frustum.tanV * aspect);
        View *view = views.data();
        inRuns(count, 8, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype row = begin; row < end; ++row)
                if (shapes[row].mesh)
                    view[row] = viewOf(shapes[row], frustum);
        });
    }

    QVector<QVector<int>> childrenOf(count);
    for (int row = 0; row < count; ++row)
        if (parents[row] >= 0)
            childrenOf[parents[row]] << row;
    QJsonArray objects;
    for (int row = 0; row < count; ++row) {
        if (!listed[row])
            continue;
        const SceneObject &object = shown[row];
        const Shape &shape = shapes[row];
        QJsonArray children;
        for (int other : std::as_const(childrenOf[row]))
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
        if (restsLeftOut[row] > 0)
            entry.insert("restsOnLeftOut", restsLeftOut[row]);
        if (!object.collection.isEmpty())
            entry.insert("collection", collectionPath(options.collections, object.collection));
        // Said, as making the object itself visible wouldn't show it.
        if (object.withheld)
            entry.insert("hiddenByCollection", true);
        if (onlyEmits(object))
            entry.insert("onlyEmits", true);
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
        // Of a mesh someone gave or cut, whether it is a solid, and how much it holds.
        if (const Form *form = shape.cast ? shape.cast->form.get() : nullptr; form && form->measured && form->used > 0) {
            const Soundness sound = soundnessOf(*form);
            entry.insert("closed", sound.looseEdges == 0);
            if (sound.looseEdges > 0)
                entry.insert("looseEdges", sound.looseEdges);
            else
                entry.insert("volume", clean(std::abs(sound.volume * double(shape.cast->scale.x()) * double(shape.cast->scale.y()) * double(shape.cast->scale.z()))));
            if (sound.insideOut > 0)
                entry.insert("insideOut", sound.insideOut);
        }
        if (object.mesh.curve)
            entry.insert("curve", curveReport(*object.mesh.curve));
        if (object.mesh.text)
            entry.insert("text", textToJson(*object.mesh.text));
        if (object.mesh.blend)
            entry.insert("blend", blendReport(*object.mesh.blend));
        if (object.hasMesh() && !object.mesh.attributes.isEmpty())
            entry.insert("attributes", attributesReport(object.mesh));
        if (shape.parts.size() > describeMaxParts)
            entry.insert("partsTruncated", int(shape.parts.size()) - describeMaxParts);
        if (shape.cut)
            entry.insert("cut", true);
        if (isLeftOut(object))
            entry.insert("noRoom", true);
        if (!stored[row].tracks.isEmpty())
            entry.insert("tracks", tracksJson(stored[row].tracks));
        rigReport(shown, row, rigged.value(row), &entry);
        if (!object.hairs.isEmpty())
            entry.insert("hair", hairJson(object));
        if (!object.particles.isEmpty())
            entry.insert("particles", particlesJson(stored, shown, row, timing, frame, &particlesDrawn));
        if (shape.mesh) {
            QJsonObject material{{"color", object.color.name(object.color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb)},
                                 {"metallic", typed(object.material.metallic)},
                                 {"roughness", typed(object.material.roughness)},
                                 {"emission", typed(object.material.emission)},
                                 {"transmission", typed(object.material.transmission)},
                                 {"ior", typed(object.material.ior)},
                                 {"shading", shadingName(object.material.shading)},
                                 {"texture", textureReport(object.material.texture, QFileInfo(file).absolutePath())}};
            // The layers only where it has them, as most surfaces don't.
            const QJsonObject layers = layersToJson(object.material.layers);
            for (auto it = layers.begin(); it != layers.end(); ++it)
                material.insert(it.key(), it.value());
            if (object.material.vary.isSet())
                material.insert("vary", object.material.vary.json());
            entry.insert("material", material);
            if (const QJsonArray several = materialsReport(object, QFileInfo(file).absolutePath()); !several.isEmpty())
                entry.insert("materials", several);
        } else {
            entry.insert("material", QJsonValue::Null);
        }
        if (shape.box.valid()) {
            const float bottom = shape.box.min.y();
            entry.insert("onFloor", std::abs(bottom) <= shape.tolerance);
            entry.insert("tolerance", clean(shape.tolerance));
            // What is nearest under its lowest points: the floor, or a part
            // of another visible object, or one that it is sunk into.
            const Support &support = supports[row];
            const float belowGap = support.belowGap, aboveGap = support.aboveGap;
            const int belowRow = support.below, aboveRow = support.above;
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
            addPanel(object, &light);
            entry.insert("light", light);
        } else if (object.isCamera()) {
            // Without perspective it has a height and no angle.
            const bool level = object.parallelHeight > 0;
            QJsonObject camera{{level ? "height" : "fieldOfView", typed(level ? object.parallelHeight : object.fieldOfView)},
                               {"renders", row == cameraRow},
                               {"direction", vec(QQuaternion::fromEulerAngles(object.rotation).rotatedVector({0, 0, -1}))}};
            // Depth of field, when set (see depthoffield.h).
            if (object.focus > 0)
                camera.insert("focus", typed(object.focus));
            if (object.blur > 0)
                camera.insert("blur", typed(object.blur));
            entry.insert("camera", camera);
        } else if (object.isBone()) {
            entry.insert("bone", QJsonObject{{"length", typed(object.length)},
                                             {"tail", vec(boneTail(object.position, object.rotation, object.scale, object.length))}});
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
            {"aspect", clean(aspect)},
            {"clip", QJsonArray{clean(describeClipNear), clean(describeClipFar)}},
            {"sees", sees},
            {"misses", misses},
            {"hidden", hidden},
            {"note", "Whether an object's mesh is inside the camera's frustum only, not whether something in front "
                     "hides it. screen is the box it covers in the render, 0 to 1 from the top left, cut to the "
                     "frame; distance is from the camera to the middle of its bounds."}};
        if (frustum.level) {
            cameraEntry.insert("height", typed(camera.parallelHeight));
            cameraEntry.insert("width", clean(2 * double(frustum.tanH)));
        } else {
            cameraEntry.insert("fieldOfView", typed(camera.fieldOfView));
            cameraEntry.insert("horizontalFieldOfView", clean(qRadiansToDegrees(2 * std::atan(frustum.tanH))));
        }
        // Depth of field: where the camera focuses, what is there, and how
        // deep the sharp part of the picture is (see depthoffield.h).
        if (camera.blur > 0) {
            const double focus = focusOf(shown, camera);
            const SharpRange range = sharpRange(camera, focus);
            QJsonArray atFocus, inFocus, depths;
            for (int row = 0; row < count; ++row) {
                if (!shapes[row].mesh || !shapes[row].visible || views[row].inView == "none"
                    || shapes[row].vertices == 0)
                    continue;
                double nearest = std::numeric_limits<double>::max(), farthest = -nearest;
                for (const QVector3D &vertex : worldVertices(shapes[row])) {
                    const double depth = depthAlong(camera, vertex);
                    nearest = std::min(nearest, depth);
                    farthest = std::max(farthest, depth);
                }
                nearest = std::max(nearest, double(describeClipNear));
                if (farthest < nearest)
                    continue;
                const double middle = std::max(depthAlong(camera, shapes[row].box.center()), double(describeClipNear));
                const double blur = circleOfConfusion(camera, focus, middle);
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
                                                            "%3.")
                                                        .arg(sharpCircle)
                                                        .arg(focusedCircle)
                                                        .arg(frustum.level ? "blur * |depth - focus| / (focus * height)"
                                                                           : "blur * |depth - focus| / (2 * depth * focus * tan(fov / 2))")}});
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
        addPanel(object, &light);
        lights << light;
    }

    int animatedObjects = 0, keys = 0;
    for (const SceneObject &object : stored) {
        animatedObjects += !object.tracks.isEmpty();
        for (const Track &track : object.tracks)
            keys += int(track.keys.size());
    }

    QJsonArray cuts;
    for (const auto &[frame, row] : cameraCuts(stored))
        cuts << QJsonObject{{"frame", frame}, {"camera", QJsonObject{{"index", row}, {"name", stored[row].name}}}};

    // What an agent would want pointed out.
    QJsonArray warnings;
    for (const QString &unknown : options.unknownFields)
        warnings << warning("unknown-field", unknown);
    for (int row : std::as_const(rigRows))
        for (const QString &wrong : rigged.value(row))
            warnings << warning("formula", QString("%1: %2.").arg(refPlain(stored, row), wrong), QJsonArray{ref(stored, row)});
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
    if ((environment.isStudio() || !imageProblem.isEmpty()) && studioKeyOn(shown, environment)) {
        if (environment.key.isEmpty() && litBy == 0 && glowingLight(shown) >= enoughGlow)
            warnings << warning("studio-light-with-glow", "What glows in the scene lights it, and the built-in studio light shines on it "
                                                          "as well. To light it by the glow alone: "
                                                          "{\"op\": \"scene\", \"environment\": {\"key\": \"auto\"}}.");
        else if (litBy == 0)
            warnings << warning("no-light", "The scene has no visible light: renders are lit by the built-in studio light "
                                            "until it has one.");
    }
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
            for (int p = 0; p < shapes[row].parts.size(); ++p) {
                const Part &part = shapes[row].parts[p];
                bool in = true;
                for (int i = 0; i < 3; ++i)
                    in = in && frustum.position[i] > part.box.min[i] + tol && frustum.position[i] < part.box.max[i] - tol;
                // In its box is not yet in it: in a hollow one, or beside a
                // backdrop, the camera sees all there is.
                const auto surface = in ? surfaceOf(shapes[row], p) : nullptr;
                if (surface && !surface->holds(frustum.position))
                    continue;
                if (in) {
                    warnings << warning("camera-inside",
                                        QString("The camera %1 is inside %2.").arg(refPlain(stored, cameraRow), refPlain(stored, row))
                                            + (frustum.level ? " It has no perspective, so it can stand back as far as it likes: its picture is the same, with nothing cut off." : ""),
                                        QJsonArray{ref(stored, cameraRow), ref(stored, row)});
                    break;
                }
            }
        }
    }
    for (int row = 0; row < count; ++row)
        if (shapes[row].mesh && shapes[row].cast)
            if (const QString text = insideOutText(refPlain(stored, row), soundnessOf(*shapes[row].cast->form)); !text.isEmpty())
                warnings << warning("inside-out", text, QJsonArray{ref(stored, row)});
    // Faces painted with a material the object hasn't got.
    for (int row : std::as_const(meshRows)) {
        const int most = highestPart(stored[row].mesh);
        if (most > stored[row].parts.size())
            warnings << warning("no-such-material",
                                QString("%1 has faces painted with material %2 and has %3 besides its own: they are drawn in its own. "
                                        "paint makes one, or null in its place gives them back.")
                                    .arg(refPlain(stored, row)).arg(most).arg(stored[row].parts.size()),
                                QJsonArray{ref(stored, row)});
    }
    // An image a texture names that can't be read: the object is drawn
    // without it.
    for (int row = 0; row < count; ++row) forEachTexture(stored[row], [&](const SceneTexture &texture) {
        const QJsonValue report = textureReport(texture, QFileInfo(file).absolutePath());
        for (const QJsonValue &each : report.toObject().value("missing").toArray()) {
            const QJsonObject missing = each.toObject();
            warnings << warning("missing-image",
                                QString("%1's texture %2 %3 is %4: it is drawn without it.")
                                    .arg(refPlain(stored, row), missing.value("field").toString(),
                                         missing.value("path").toString(), missing.value("status").toString()),
                                QJsonArray{ref(stored, row)});
        }
        const QJsonArray pixels = report.toObject().value("pixels").toArray();
        const double shape = pixels.size() == 2 ? pixels[0].toDouble() / pixels[1].toDouble() : 1;
        if (texture.fit == TextureFit::Stretch && std::max(shape, 1 / shape) > 1.05)
            warnings << warning("image-squeezed",
                                QString("%1's image is %2 x %3 pixels and is drawn in square tiles. \"fit\" in its texture: \"face\" lays it "
                                        "once over its broadest side, \"keep\" repeats it in its own proportions.")
                                    .arg(refPlain(stored, row)).arg(pixels[0].toInt()).arg(pixels[1].toInt()),
                                QJsonArray{ref(stored, row)});
        if (report.toObject().value("clearDrawnSolid").toBool())
            warnings << warning("clear-drawn-solid",
                                QString("%1's image has clear parts, and they are drawn solid. \"alpha\" in its texture: \"cut\" leaves them out, as for "
                                        "leaves, \"soft\" lets through as much as they are clear, and \"solid\" says they are meant to be.")
                                    .arg(refPlain(stored, row)),
                                QJsonArray{ref(stored, row)});
    });
    // A picture is multiplied by the material's own number, and by 0 it is nothing.
    for (int row = 0; row < count; ++row) {
        const auto idle = [&](const SurfaceMaterial &material) {
            const bool own = &material == &stored[row].material;
            for (const auto &[picture, field, number, channel] :
                 {std::tuple(material.texture.metallic, "metallic", material.metallic, Channel::Metallic),
                  std::tuple(material.texture.emission, "emission", material.emission, Channel::Emission)})
                if (!picture.isEmpty() && number <= 0 && !(own && trackFor(stored[row].tracks, channel)))
                    warnings << warning("idle-picture",
                                        QString("%1's %2 picture does nothing, as it is multiplied by the material's %2, which is 0: set that to 1.")
                                            .arg(refPlain(stored, row), QLatin1StringView(field)),
                                        QJsonArray{ref(stored, row)});
        };
        idle(stored[row].material);
        for (const MaterialPart &part : stored[row].parts)
            idle(part.material);
    }
    QVector<float> largest;
    for (int row : std::as_const(meshRows)) {
        const QVector3D size = shapes[row].box.size();
        largest << std::max({size.x(), size.y(), size.z()});
    }
    QVector<float> sorted = largest;
    std::sort(sorted.begin(), sorted.end());
    const float median = sorted.isEmpty() ? 0 : sorted[sorted.size() / 2];
    // Fewer places of each are looked at where a thousand things vary.
    const auto varying = std::count_if(shown.cbegin(), shown.cend(), [](const SceneObject &object) {
        return object.material.vary.isSet() || std::any_of(object.parts.cbegin(), object.parts.cend(), [](const MaterialPart &part) { return part.material.vary.isSet(); });
    });
    const int varyLooks = int(std::clamp<qsizetype>(131072 / std::max<qsizetype>(1, varying), 128, 2048));
    for (int row = 0; row < count; ++row) {
        const Shape &shape = shapes[row];
        if (!shape.mesh)
            continue;
        const bool roomless = isLeftOut(shown[row]);
        if (roomless)
            warnings << warning("no-room", noRoomText(shown[row], refPlain(stored, row)), QJsonArray{ref(stored, row)});
        if (stored[row].unmade)
            continue;
        if (!shape.box.valid()) {
            // A text or a curve is only empty when it would be too large.
            QString why;
            if (const PolyMesh &mesh = stored[row].mesh; mesh.isEmpty() && mesh.text)
                textMesh(*mesh.text, &why);
            else if (mesh.isEmpty() && mesh.curve)
                why = curveProblem(*mesh.curve);
            if (why.endsWith('.'))
                why.chop(1);
            warnings << warning("empty-mesh", QString("%1 has no faces to draw%2.").arg(refPlain(stored, row), why.isEmpty() ? QString() : ": " + why),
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
        if (stored[row].mesh.curve)
            if (const QString folds = curveFolds(*stored[row].mesh.curve); !folds.isEmpty())
                warnings << warning("curve-folds",
                                    QString("%1's curve folds into itself: %2. Make it thinner there, or ease the bend.")
                                        .arg(refPlain(stored, row), folds),
                                    QJsonArray{ref(stored, row)});
        if (stored[row].mesh.text)
            if (const QString wrong = textWarning(*stored[row].mesh.text); !wrong.isEmpty())
                warnings << warning("text", QString("%1's text: %2.").arg(refPlain(stored, row), wrong), QJsonArray{ref(stored, row)});
        const QStringList edges = roomless ? QStringList() : edgeTroubles(shown[row]);
        for (qsizetype i = 0; i < edges.size(); ++i)
            if (!edges[i].isEmpty() && didNothing(modifierTroubles(shown[row]).value(i)))
                warnings << warning("modifier", QString("%1's modifier %2, a %3, does nothing: %4.")
                                                    .arg(refPlain(stored, row)).arg(i).arg(modifierTypeName(stored[row].modifiers[i].type), edges[i]),
                                    QJsonArray{ref(stored, row)});
        const QStringList said = recipeTroubles(shown[row]);
        for (qsizetype i = 0; i < said.size(); ++i)
            if (!said[i].isEmpty())
                warnings << warning("recipe",
                                    QString("%1's modifier %2, the recipe \"%3\", can't be made: %4.")
                                        .arg(refPlain(stored, row)).arg(i).arg(stored[row].modifiers[i].recipe->name, said[i]),
                                    QJsonArray{ref(stored, row)});
        if (!roomless && !cutBy(stored[row]).isEmpty()) {
            const QVector<ModifierTrouble> troubles = modifierTroubles(shown[row]);
            for (qsizetype i = 0; i < troubles.size(); ++i) {
                const Modifier &modifier = stored[row].modifiers[i];
                if (troubles[i] == ModifierTrouble::Unheld)
                    warnings << warning("skin", QString("%1's modifier %2, a skin, does nothing: %3.").arg(refPlain(stored, row)).arg(i).arg(troubleText(troubles[i], {})),
                                        QJsonArray{ref(stored, row)});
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
        for (int i = 0; i < stored[row].particles.size(); ++i)
            for (const QString &wrong : particleTroubles(stored, row, i, timing))
                warnings << warning("particles", QString("%1's %2: %3.").arg(refPlain(stored, row), stored[row].particles[i].name, wrong), QJsonArray{ref(stored, row)});
        for (const QString &wrong : varyFaults(shown[row], varyLooks))
            warnings << warning("vary", QString("%1's %2.").arg(refPlain(stored, row), wrong), QJsonArray{ref(stored, row)});
        const QStringList hairs = hairTroubles(shown[row]);
        for (qsizetype i = 0; i < hairs.size(); ++i)
            if (!hairs[i].isEmpty())
                warnings << warning("hair", QString("%1's %2: %3.").arg(refPlain(stored, row), stored[row].hairs[i].name, hairs[i]), QJsonArray{ref(stored, row)});
        if (shape.cut && !roomless)
            warnings << warning("cut-short",
                                QString("%1's modifiers were cut short at the limit of %2 faces.").arg(refPlain(stored, row)).arg(maxEvaluatedFaces),
                                QJsonArray{ref(stored, row)});
    }
    // The pictures of a whole scene share one limit, seen from where it is rendered.
    if (varying > 0) {
        const QSize picture(options.renderWidth, options.renderHeight);
        VaryView view;
        if (cameraRow >= 0 && !picture.isEmpty())
            view = varyView(shown[cameraRow], picture);
        for (const VaryFault &wrong : varyPictureFaults(shown, view))
            for (int row = 0; row < shown.size(); ++row)
                if (shown[row].id == wrong.id)
                    warnings << warning("vary", wrong.text, QJsonArray{ref(stored, row)});
    }
    // Those in one place are told of together, by the first of them.
    std::vector<QVector<int>> places;
    QHash<QPair<int, int>, std::vector<size_t>> placesOf;
    for (int row : std::as_const(meshRows)) {
        const Shape &shape = shapes[row];
        std::vector<size_t> &alike = placesOf[qMakePair(shape.vertices, shape.faces)];
        const auto same = std::find_if(alike.cbegin(), alike.cend(), [&](size_t place) {
            const Box &box = shapes[places[place].first()].box;
            return (box.min - shape.box.min).length() < 1e-4f && (box.max - shape.box.max).length() < 1e-4f;
        });
        if (same != alike.cend()) {
            places[*same] << row;
            continue;
        }
        alike.push_back(places.size());
        places.push_back({row});
    }
    for (const QVector<int> &rows : places) {
        if (rows.size() < 2)
            continue;
        QJsonArray refs;
        for (int row : rows)
            refs << ref(stored, row);
        const QString first = refPlain(stored, rows[0]), second = refPlain(stored, rows[1]);
        warnings << warning("coincident",
                            rows.size() == 2 ? QString("%1 and %2 are in exactly the same place: one hides the other.").arg(first, second)
                                             : QString("%1, %2 and %3 more are in exactly the same place: one hides the others.")
                                                   .arg(first, second).arg(rows.size() - 2),
                            refs);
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

    QJsonObject relations{{"overlaps", overlaps},
                          {"touching", touching},
                          {"tolerance", clean(describeTolerance)},
                          {"method", relationsMethod},
                          {"depthMeans", depthMeans}};
    if (overlapping.leftOut())
        relations.insert("overlapsLeftOut", overlapping.leftOut());
    if (touches.leftOut())
        relations.insert("touchingLeftOut", touches.leftOut());

    return QJsonObject{
        {"ok", true},
        {"file", file},
        {"frame", frame},
        {"units", "scene units; Y is up"},
        {"bounds", boxJson(sceneBox)},
        {"boundsOf", "visible objects with a mesh"},
        {"tolerance", clean(describeTolerance)},
        {"objects", objects},
        {"relations", relations},
        {"supportMethod", supportMethod},
        {"collections", collectionsReport(stored, options.collections)},
        {"camera", cameraJson},
        {"lights", lights},
        {"environment", EnvironmentFile::describe(environment)},
        {"picture", QJsonObject{{"exposure", options.view.exposure},
                                {"view", viewName(options.view.filmic)},
                                {"whiteBalance", options.view.whiteBalance},
                                {"shutter", options.shutter},
                                {"halo", options.halo ? QJsonValue(*options.halo) : QJsonValue()}}},
        {"animation", QJsonObject{{"first", timing.first},
                                  {"last", timing.last},
                                  {"fps", timing.fps},
                                  {"animatedObjects", animatedObjects},
                                  {"keys", keys},
                                  {"cuts", cuts}}},
        {"warnings", warnings}};
}
