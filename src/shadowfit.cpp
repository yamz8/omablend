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

MeshBoxes::Box MeshBoxes::of(int id, const QVector<QVector3D> &vertices) {
    const auto found = m_kept.constFind(id);
    if (found != m_kept.cend() && found->vertices.constData() == vertices.constData() && found->vertices.size() == vertices.size())
        return found->box;
    Box box{vertices.first(), vertices.first()};
    for (const QVector3D &p : vertices) {
        for (int i = 0; i < 3; ++i) {
            box.low[i] = std::min(box.low[i], p[i]);
            box.high[i] = std::max(box.high[i], p[i]);
        }
    }
    m_kept.insert(id, {vertices, box});
    return box;
}

void MeshBoxes::keepOnly(const QSet<int> &ids) {
    m_kept.removeIf([&](const auto &entry) { return !ids.contains(entry.key()); });
}

ShadowFit fitShadows(const QVector<SceneObject> &shown, MeshBoxes *boxes) {
    QVector<QVector3D> middles;
    QVector3D low, high;
    QSet<int> meshes;
    for (const SceneObject &object : shown) {
        if (!object.visible || !object.hasMesh())
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.vertices.isEmpty())
            continue;
        const MeshBoxes::Box box = boxes->of(object.id, mesh.vertices);
        meshes.insert(object.id);
        const QMatrix4x4 place = objectTransform(object);
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D p = place.map(QVector3D(corner & 1 ? box.high.x() : box.low.x(), corner & 2 ? box.high.y() : box.low.y(),
                                                    corner & 4 ? box.high.z() : box.low.z()));
            if (middles.isEmpty() && corner == 0)
                low = high = p;
            for (int i = 0; i < 3; ++i) {
                low[i] = std::min(low[i], p[i]);
                high[i] = std::max(high[i], p[i]);
            }
        }
        middles << place.map((box.low + box.high) / 2);
    }

    boxes->keepOnly(meshes);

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
