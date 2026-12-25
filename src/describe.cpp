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
#include <unordered_set>

#include "backend.h"
#include "cuts.h"
#include "depthoffield.h"
#include "describeparts.h"
#include "modifiers.h"
#include "scenefile.h"
#include "shownscene.h"
#include "studiokey.h"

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
    "onFloor: the object's lowest point is within its tolerance of y = 0. restsOn: a part of it stands within the "
    "tolerance (the smaller of the two objects') on another visible object, at the other's highest level or, where "
    "either is hollow or bent, anywhere on its surface: a vase in a tray, a cushion on a chair's seat. below and "
    "above: the nearest part of another visible object (or the floor) straight under its lowest points and over its "
    "highest, with the gap between (negative when sunk into it by less than half its height).";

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
    const QVector<QPair<int, int>> near = nearPairs(shapes, meshRows);
    const QVector<PairContact> contacts = contactsAmong(shapes, near, listed);
    QJsonArray overlaps, touching;
    QVector<QVector<int>> resting(count);
    for (int i = 0; i < near.size(); ++i) {
        const auto [a, b] = near[i];
        if (contacts[i].aOnB)
            resting[a] << b;
        if (contacts[i].bOnA)
            resting[b] << a;
        PairResult pair = contacts[i].result;
        // One that has cut its own place in the other fills it, whatever
        // their hulls say.
        if (pair.contact == Contact::Overlapping && (hasCutOut(stored, shown[a], b) || hasCutOut(stored, shown[b], a)))
            pair.contact = Contact::Touching;
        QJsonObject entry{{"a", ref(stored, a)}, {"b", ref(stored, b)}, {"where", boxJson(pair.where)}};
        if (pair.sampled)
            entry.insert("sampled", true);
        if (pair.byHull)
            entry.insert("byHull", true);
        if (madeWith(stored[a], stored[b]))
            entry.insert("madeWith", true);
        if (pair.contact == Contact::Overlapping) {
            entry.insert("depth", clean(pair.depth));
            overlaps << entry;
        } else if (pair.contact == Contact::Touching) {
            touching << entry;
        }
    }
    for (QVector<int> &rows : resting)
        std::sort(rows.begin(), rows.end());
    const QVector<Support> supports = supportsOf(shapes, meshRows, listed);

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
        if (object.mesh.curve)
            entry.insert("curve", curveReport(*object.mesh.curve));
        if (object.mesh.text)
            entry.insert("text", textToJson(*object.mesh.text));
        if (object.hasMesh() && !object.mesh.attributes.isEmpty())
            entry.insert("attributes", attributesReport(object.mesh));
        if (shape.parts.size() > describeMaxParts)
            entry.insert("partsTruncated", int(shape.parts.size()) - describeMaxParts);
        if (shape.cut)
            entry.insert("cut", true);
        if (!stored[row].tracks.isEmpty())
            entry.insert("tracks", tracksJson(stored[row].tracks));
        rigReport(stored, row, rigged.value(row), &entry);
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
            for (const Part &part : shapes[row].parts) {
                bool in = true;
                for (int i = 0; i < 3; ++i)
                    in = in && frustum.position[i] > part.box.min[i] + tol && frustum.position[i] < part.box.max[i] - tol;
                // In its box is not yet in it: in a hollow one, or beside a
                // backdrop, the camera sees all there is.
                const TriangleTree *surface = in ? surfaceOf(shapes[row], part) : nullptr;
                if (surface && !surface->holds(frustum.position))
                    continue;
                if (in) {
                    warnings << warning("camera-inside",
                                        QString("The camera %1 is inside %2.").arg(refPlain(stored, cameraRow), refPlain(stored, row)),
                                        QJsonArray{ref(stored, cameraRow), ref(stored, row)});
                    break;
                }
            }
        }
    }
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
    });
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
        if (stored[row].mesh.curve)
            if (const QString folds = curveFolds(*stored[row].mesh.curve); !folds.isEmpty())
                warnings << warning("curve-folds",
                                    QString("%1's curve folds into itself: %2. Make it thinner there, or ease the bend.")
                                        .arg(refPlain(stored, row), folds),
                                    QJsonArray{ref(stored, row)});
        if (stored[row].mesh.text)
            if (const QString wrong = textWarning(*stored[row].mesh.text); !wrong.isEmpty())
                warnings << warning("text", QString("%1's text: %2.").arg(refPlain(stored, row), wrong), QJsonArray{ref(stored, row)});
        const QStringList said = recipeTroubles(shown[row]);
        for (qsizetype i = 0; i < said.size(); ++i)
            if (!said[i].isEmpty())
                warnings << warning("recipe",
                                    QString("%1's modifier %2, the recipe \"%3\", can't be made: %4.")
                                        .arg(refPlain(stored, row)).arg(i).arg(stored[row].modifiers[i].recipe->name, said[i]),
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
        {"picture", QJsonObject{{"exposure", options.view.exposure},
                                {"view", viewName(options.view.filmic)},
                                {"whiteBalance", options.view.whiteBalance},
                                {"shutter", options.shutter}}},
        {"animation", QJsonObject{{"first", timing.first},
                                  {"last", timing.last},
                                  {"fps", timing.fps},
                                  {"animatedObjects", animatedObjects},
                                  {"keys", keys},
                                  {"cuts", cuts}}},
        {"warnings", warnings}};
}
