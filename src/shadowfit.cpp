#include "shadowfit.h"

#include <QMatrix4x4>
#include <algorithm>

#include "backend.h"
#include "modifiers.h"
#include "picking.h"

double shadowShare(double reach) {
    if (!(reach > 0) || reach >= 4)
        return 1;
    return reach >= 1 ? reach * reach / 16 : reach / 16;
}

MeshBoxes::Box MeshBoxes::of(const QVector<QVector3D> &vertices) {
    const auto found = m_kept.constFind(vertices.constData());
    if (found != m_kept.cend() && found->vertices.size() == vertices.size())
        return found->box;
    Box box{vertices.first(), vertices.first()};
    for (const QVector3D &p : vertices) {
        for (int i = 0; i < 3; ++i) {
            box.low[i] = std::min(box.low[i], p[i]);
            box.high[i] = std::max(box.high[i], p[i]);
        }
    }
    // Shapes that are gone aren't held on to for long.
    if (m_kept.size() > 256)
        m_kept.clear();
    m_kept.insert(vertices.constData(), {vertices, box});
    return box;
}

ShadowFit fitShadows(const QVector<SceneObject> &shown, MeshBoxes *boxes) {
    QVector<QVector3D> middles;
    QVector3D low, high;
    // By row; one that is another object by now is seen to differ.
    boxes->placed.resize(shown.size());
    MeshBoxes::Placed *placed = boxes->placed.data();
    for (qsizetype row = 0; row < shown.size(); ++row) {
        const SceneObject &object = shown[row];
        if (!object.visible || !object.hasMesh())
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.vertices.isEmpty())
            continue;
        MeshBoxes::Placed &kept = placed[row];
        if (kept.vertices.constData() == mesh.vertices.constData() && kept.vertices.size() == mesh.vertices.size() && kept.position == object.position && kept.rotation == object.rotation
            && kept.scale == object.scale) {
            if (middles.isEmpty())
                low = kept.low, high = kept.high;
            for (int i = 0; i < 3; ++i) {
                low[i] = std::min(low[i], kept.low[i]);
                high[i] = std::max(high[i], kept.high[i]);
            }
            middles << kept.middle;
            continue;
        }
        const MeshBoxes::Box box = boxes->of(mesh.vertices);
        QVector3D &from = kept.low, &to = kept.high;
        const QMatrix4x4 place = objectTransform(object);
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D p = place.map(QVector3D(corner & 1 ? box.high.x() : box.low.x(), corner & 2 ? box.high.y() : box.low.y(),
                                                    corner & 4 ? box.high.z() : box.low.z()));
            if (corner == 0)
                from = to = p;
            for (int i = 0; i < 3; ++i) {
                from[i] = std::min(from[i], p[i]);
                to[i] = std::max(to[i], p[i]);
            }
        }
        if (middles.isEmpty())
            low = from, high = to;
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], from[i]);
            high[i] = std::max(high[i], to[i]);
        }
        kept.vertices = mesh.vertices;
        kept.position = object.position, kept.rotation = object.rotation, kept.scale = object.scale;
        kept.middle = place.map((box.low + box.high) / 2);
        middles << kept.middle;
    }

    ShadowFit fit;
    if (middles.isEmpty())
        return fit;
    const QVector3D size = high - low;
    fit.sun = shadowShare(std::max({size.x(), size.y(), size.z()}));
    double least = 1;
    for (const SceneObject &object : shown) {
        if (!object.visible || !object.isLight() || object.kind == "sun")
            continue;
        float reach = 0;
        for (const QVector3D &middle : std::as_const(middles))
            reach = std::max(reach, (middle - object.position).length());
        const double share = shadowShare(reach);
        fit.lamps.insert(object.id, share);
        if (object.castsShadow)
            least = std::min(least, share);
    }
    fit.scale = 1 / least;
    return fit;
}
