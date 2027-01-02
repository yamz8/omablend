#include "glassorder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include "backend.h"
#include "materialparts.h"
#include "modifiers.h"
#include "picking.h"

namespace {
// What of an object is glass or soft: the box round it along the object's own
// axes, in the scene, and the part of the picture that is in.
struct Pane {
    int id = 0;
    bool glass = false, cloud = false;
    std::array<QVector3D, 8> corners;
    std::array<QVector3D, 3> axes;
    QVector3D middle;
    float left = 0, right = 0, low = 0, high = 0;
    float nearest = 0;
};

bool glassy(const SurfaceMaterial &material) { return material.transmission > 0; }
// Neither is solid, so neither is in the picture that glass bends.
bool clear(const SurfaceMaterial &material) { return glassy(material) || (material.texture.isClear() && material.texture.alpha == TextureAlpha::Soft); }

bool boxOf(const SceneObject &object, QVector3D *low, QVector3D *high) {
    const PolyMesh mesh = evaluatedMesh(object);
    const WornMaterials worn = wornMaterials(object);
    bool any = false;
    const auto take = [&](const QVector3D &at) {
        if (!std::exchange(any, true))
            *low = *high = at;
        for (int k = 0; k < 3; ++k)
            (*low)[k] = std::min((*low)[k], at[k]), (*high)[k] = std::max((*high)[k], at[k]);
    };
    const auto glass = [&](int part) {
        return std::any_of(worn.list.cbegin(), worn.list.cend(), [&](const WornMaterial &one) { return one.part == part && clear(one.material); });
    };
    if (worn.ofFaces.isEmpty()) {
        if (!worn.list.isEmpty() && clear(worn.list.first().material))
            for (const QVector3D &vertex : mesh.vertices)
                take(vertex);
        return any;
    }
    QHash<int, bool> known;
    for (qsizetype f = 0; f < mesh.faces.size() && f < worn.ofFaces.size(); ++f) {
        const int part = worn.ofFaces[f];
        if (!known.contains(part))
            known.insert(part, glass(part));
        if (known.value(part))
            for (const int v : mesh.faces[f])
                take(mesh.vertices[v]);
    }
    return any;
}

// Whether the one may be seen through the other: 1 when a is before b, -1 when
// b is before a, 0 when neither can be. `eye` is where it is seen from, or with
// a w of 0 the way back to it, from afar.
int before(const Pane &a, const Pane &b, const QVector4D &eye) {
    const auto parted = [&](QVector3D axis) {
        const float length = axis.length();
        if (!(length > 1e-9f))
            return 2;
        axis /= length;
        float a0 = std::numeric_limits<float>::max(), a1 = -a0, b0 = a0, b1 = -a0;
        for (int i = 0; i < 8; ++i) {
            const float p = QVector3D::dotProduct(a.corners[i], axis), q = QVector3D::dotProduct(b.corners[i], axis);
            a0 = std::min(a0, p), a1 = std::max(a1, p), b0 = std::min(b0, q), b1 = std::max(b1, q);
        }
        // What stands on the other touches it.
        const float slack = 1e-4f * std::max(a1 - a0, b1 - b0);
        float to = QVector3D::dotProduct(eye.toVector3D(), axis);
        if (eye.w() == 0)
            to = std::abs(to) < 1e-6f ? (a0 + a1 + b0 + b1) / 4 : to > 0 ? std::numeric_limits<float>::max() : std::numeric_limits<float>::lowest();
        const bool under = a1 <= b0 + slack;
        if (!under && b1 > a0 + slack)
            return 2;
        // A plane between them: what is on the eye's side of it can't be behind.
        const float from = under ? a1 : b1, until = under ? b0 : a0;
        const bool lowFirst = to <= until, highFirst = to >= from;
        if (lowFirst && highFirst)
            return 0;
        return lowFirst == under ? 1 : -1;
    };
    int found = 2;
    const auto ask = [&](const QVector3D &axis) {
        if (found != 0) {
            const int one = parted(axis);
            if (one == 0 || found == 2)
                found = one;
        }
    };
    ask(a.middle - b.middle);
    for (const QVector3D &axis : a.axes)
        ask(axis);
    for (const QVector3D &axis : b.axes)
        ask(axis);
    for (const QVector3D &axis : {QVector3D(1, 0, 0), QVector3D(0, 1, 0), QVector3D(0, 0, 1)})
        ask(axis);
    if (found != 2)
        return found;
    // Smoke that reaches round a pane, or through it, is where its middle is, and
    // so are many small things of glass.
    if (a.glass != b.glass || a.cloud != b.cloud) {
        const bool aStands = a.cloud != b.cloud ? b.cloud : a.glass;
        const Pane &glass = aStands ? a : b, &soft = aStands ? b : a;
        QVector3D normal;
        float thinnest = std::numeric_limits<float>::max();
        bool within = true;
        for (const QVector3D &axis : glass.axes) {
            if (!(axis.length() > 1e-9f))
                continue;
            const QVector3D way = axis.normalized();
            float least = std::numeric_limits<float>::max(), most = -least;
            for (const QVector3D &corner : glass.corners)
                least = std::min(least, QVector3D::dotProduct(corner, way)), most = std::max(most, QVector3D::dotProduct(corner, way));
            const float at = QVector3D::dotProduct(soft.middle, way);
            within = within && at >= least && at <= most;
            if (most - least < thinnest)
                thinnest = most - least, normal = way;
        }
        const float side = QVector3D::dotProduct(soft.middle - glass.middle, normal);
        const float eyes = QVector3D::dotProduct(eye.w() == 0 ? eye.toVector3D() : eye.toVector3D() - glass.middle, normal);
        const bool glassFirst = within || (side > 0) != (eyes > 0);
        return glassFirst == aStands ? 1 : -1;
    }
    // One is in the other, or they cross: the outer one comes nearest.
    return a.nearest == b.nearest ? (a.id < b.id ? 1 : -1) : a.nearest < b.nearest ? 1 : -1;
}
} // namespace

ClearBox clearBox(const SceneObject &object) {
    const QVector<MaterialPart> parts = shownParts(object);
    const auto any = [&](bool (*is)(const SurfaceMaterial &)) {
        return is(object.material) || std::any_of(parts.cbegin(), parts.cend(), [&](const MaterialPart &part) { return is(part.material); });
    };
    ClearBox box;
    box.any = any(clear) && boxOf(object, &box.low, &box.high);
    box.glass = box.any && any(glassy);
    return box;
}

GlassOrder glassOrder(const QVector<SceneObject> &shown, const SceneObject &camera, double aspect, const QVector<SoftCloud> &clouds) {
    GlassOrder order;
    std::vector<Pane> panes;
    const QMatrix4x4 stands = [&] {
        QMatrix4x4 place;
        place.translate(camera.position);
        place.rotate(QQuaternion::fromEulerAngles(camera.rotation));
        return place;
    }();
    const QMatrix4x4 toEye = stands.inverted();
    const bool parallel = camera.parallelHeight > 0;
    const float tall = parallel ? camera.parallelHeight / 2 : std::tan(qDegreesToRadians(camera.fieldOfView) / 2), wide = tall * float(aspect);
    const auto add = [&](int id, bool glass, bool cloud, const QMatrix4x4 &place, const QVector3D &low, const QVector3D &high) {
        Pane pane;
        pane.id = id;
        pane.glass = glass, pane.cloud = cloud;
        pane.left = pane.low = pane.nearest = std::numeric_limits<float>::max(), pane.right = pane.high = std::numeric_limits<float>::lowest();
        bool around = false, seen = false;
        for (int i = 0; i < 8; ++i) {
            const QVector3D corner = place.map(QVector3D(i & 1 ? high.x() : low.x(), i & 2 ? high.y() : low.y(), i & 4 ? high.z() : low.z()));
            pane.corners[size_t(i)] = corner;
            pane.middle += corner / 8;
            const QVector3D at = toEye.map(corner);
            pane.nearest = std::min(pane.nearest, -at.z());
            const float ahead = parallel ? 1 : -at.z();
            seen = seen || -at.z() > 0;
            if (ahead <= 1e-4f) {
                around = true;
                continue;
            }
            const float x = at.x() / ahead / wide, y = at.y() / ahead / tall;
            pane.left = std::min(pane.left, x), pane.right = std::max(pane.right, x), pane.low = std::min(pane.low, y), pane.high = std::max(pane.high, y);
        }
        if (!seen)
            return;
        if (around)
            pane.left = pane.low = -1, pane.right = pane.high = 1;
        // Out of the picture there is nothing to see through or to be seen.
        if (pane.left > 1 || pane.right < -1 || pane.low > 1 || pane.high < -1)
            return;
        pane.axes = {place.mapVector({1, 0, 0}), place.mapVector({0, 1, 0}), place.mapVector({0, 0, 1})};
        panes.push_back(pane);
    };
    for (const SceneObject &object : shown) {
        if (!object.visible || !object.hasMesh())
            continue;
        if (const ClearBox box = clearBox(object); box.any)
            add(object.id, box.glass, false, objectTransform(object), box.low, box.high);
    }
    for (const SoftCloud &cloud : clouds)
        add(cloud.id, cloud.glass, true, QMatrix4x4(), cloud.low, cloud.high);
    for (const Pane &pane : panes)
        order.levels.insert(pane.id, 0);
    if (panes.size() < 2 || panes.size() > size_t(GlassOrder::mostObjects))
        return order;

    const QVector4D eye = parallel ? QVector4D(stands.mapVector({0, 0, 1}), 0) : QVector4D(camera.position, 1);
    // Glass bends what is behind it aside, so what is near it in the picture
    // counts too.
    constexpr float aside = 0.05f;
    struct Through {
        int front, back, panes;
    };
    std::vector<Through> through;
    for (size_t i = 0; i < panes.size(); ++i)
        for (size_t j = i + 1; j < panes.size(); ++j) {
            const Pane &a = panes[i], &b = panes[j];
            if (a.left > b.right + aside || b.left > a.right + aside || a.low > b.high + aside || b.low > a.high + aside)
                continue;
            // One soft thing is laid over another as it is.
            if (!a.glass && !b.glass)
                continue;
            if (const int first = before(a, b, eye)) {
                const Pane &front = first > 0 ? a : b, &back = first > 0 ? b : a;
                through.push_back({front.id, back.id, front.glass ? 1 : 0});
            }
        }
    // The longest way to each from what is in front, by the glass on it. Three
    // that overlap in a ring have none, and stop at the most.
    for (bool changed = true; changed;) {
        changed = false;
        for (const auto &[front, back, panes] : through) {
            const int level = std::min(GlassOrder::most, order.levels.value(front) + panes);
            if (order.levels.value(back) < level)
                order.levels[back] = level, changed = true;
        }
    }
    for (const int level : std::as_const(order.levels))
        order.deepest = std::max(order.deepest, level);
    return order;
}
