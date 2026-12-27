#include "clothpins.h"

#include <QSet>
#include <algorithm>

#include "backend.h"
#include "meshedit.h"
#include "picking.h"

namespace {
QJsonArray listOf(const QVector3D &p) { return {p.x(), p.y(), p.z()}; }

struct Placed {
    QVector<QVector3D> points;
    QVector3D low{1e30f, 1e30f, 1e30f}, high{-1e30f, -1e30f, -1e30f};
    bool flat = false; // Lying rather than hanging.
};

Placed placed(const SceneObject &object) {
    Placed all;
    const QMatrix4x4 place = objectTransform(object);
    for (const QVector3D &p : object.mesh.vertices) {
        all.points << place.map(p);
        for (int axis = 0; axis < 3; ++axis) {
            all.low[axis] = std::min(all.low[axis], all.points.last()[axis]);
            all.high[axis] = std::max(all.high[axis], all.points.last()[axis]);
        }
    }
    const QVector3D box = all.high - all.low;
    all.flat = box.y() < 0.25f * std::max(box.x(), box.z());
    return all;
}
} // namespace

QJsonArray edgePins(const SceneObject &object) {
    const Placed all = placed(object);
    const float size = all.flat ? all.high.z() - all.low.z() : all.high.y() - all.low.y();
    const auto there = [&](int i) { return all.flat ? all.points[i].z() - all.low.z() <= 0.01f * size : all.high.y() - all.points[i].y() <= 0.01f * size; };
    QJsonArray pins;
    QSet<int> held;
    QSet<MeshEdge> seen;
    for (const Face face : object.mesh.faces)
        for (qsizetype c = 0; c < face.size(); ++c) {
            const int a = face[c], b = face[(c + 1) % face.size()];
            if (a == b || !there(a) || !there(b) || seen.contains(makeEdge(a, b)))
                continue;
            seen.insert(makeEdge(a, b));
            held << a << b;
            pins << QJsonArray{listOf(all.points[a]), listOf(all.points[b])};
        }
    // One that comes to a point is held by it.
    for (int i = 0; i < all.points.size(); ++i)
        if (there(i) && !held.contains(i))
            pins << listOf(all.points[i]);
    return pins;
}

QJsonArray cornerPins(const SceneObject &object) {
    const Placed all = placed(object);
    const QVector3D box = all.high - all.low;
    QVector<QVector3D> ways;
    if (all.flat)
        ways = {{-1, 0, -1}, {1, 0, -1}, {1, 0, 1}, {-1, 0, 1}};
    else // Along the wider of the two ways it can hang.
        ways = box.x() >= box.z() ? QVector<QVector3D>{{-1, 1, 0}, {1, 1, 0}} : QVector<QVector3D>{{0, 1, -1}, {0, 1, 1}};
    QJsonArray pins;
    QSet<int> held;
    for (const QVector3D &way : std::as_const(ways)) {
        int best = -1;
        for (int i = 0; i < all.points.size(); ++i)
            if (best < 0 || QVector3D::dotProduct(all.points[i], way) > QVector3D::dotProduct(all.points[best], way))
                best = i;
        if (best >= 0 && !held.contains(best)) {
            held << best;
            pins << listOf(all.points[best]);
        }
    }
    return pins;
}
