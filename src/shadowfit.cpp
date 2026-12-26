#include "shadowfit.h"

#include <QMatrix4x4>
#include <algorithm>
#include <cmath>

#include "backend.h"
#include "modifiers.h"
#include "picking.h"

double shadowShare(double reach) {
    if (!(reach > 0) || reach >= 4)
        return 1;
    return reach >= 1 ? reach * reach / 16 : reach / 16;
}

double shadowMargin(double reach) {
    return std::isfinite(reach) ? std::clamp(reach / 30, 1.0, 8.0) : 1;
}

namespace {
void widen(QVector3D *low, QVector3D *high, const QVector3D &p) {
    for (int i = 0; i < 3; ++i) {
        (*low)[i] = std::min((*low)[i], p[i]);
        (*high)[i] = std::max((*high)[i], p[i]);
    }
}
} // namespace

ShadowFit fitShadows(const QVector<SceneObject> &shown, MeshBoxes *boxes) {
    QVector<QVector3D> middles;
    QVector3D low, high;
    // A mesh several objects share is measured once.
    QHash<const void *, const MeshBoxes::Placed *> measured;
    boxes->placed.resize(shown.size());
    MeshBoxes::Placed *placed = boxes->placed.data();
    for (qsizetype row = 0; row < shown.size(); ++row) {
        const SceneObject &object = shown[row];
        // Of an object that was in this row before, everything differs that
        // could matter, or it has the same box.
        MeshBoxes::Placed &kept = placed[row];
        const PolyMesh mesh = object.visible && object.hasMesh() ? evaluatedMesh(object) : PolyMesh();
        if (mesh.vertices.isEmpty()) {
            kept = {};
            continue;
        }
        const void *address = mesh.vertices.constData();
        const bool sameMesh = kept.vertices.constData() == address && kept.vertices.size() == mesh.vertices.size();
        if (!sameMesh) {
            if (const MeshBoxes::Placed *other = measured.value(address)) {
                kept.meshLow = other->meshLow, kept.meshHigh = other->meshHigh;
            } else {
                kept.meshLow = kept.meshHigh = mesh.vertices.first();
                for (const QVector3D &p : mesh.vertices)
                    widen(&kept.meshLow, &kept.meshHigh, p);
            }
            kept.vertices = mesh.vertices;
            measured.insert(address, &kept);
        }
        if (!sameMesh || kept.position != object.position || kept.rotation != object.rotation || kept.scale != object.scale) {
            kept.position = object.position, kept.rotation = object.rotation, kept.scale = object.scale;
            const QVector3D ends[2] = {kept.meshLow, kept.meshHigh};
            const QMatrix4x4 place = objectTransform(object);
            for (int corner = 0; corner < 8; ++corner) {
                const QVector3D p = place.map(QVector3D(ends[corner & 1].x(), ends[corner >> 1 & 1].y(), ends[corner >> 2].z()));
                if (corner == 0)
                    kept.low = kept.high = p;
                widen(&kept.low, &kept.high, p);
            }
            kept.middle = place.map((kept.meshLow + kept.meshHigh) / 2);
        }
        if (middles.isEmpty())
            low = kept.low, high = kept.high;
        widen(&low, &high, kept.low);
        widen(&low, &high, kept.high);
        middles << kept.middle;
    }

    ShadowFit fit;
    if (middles.isEmpty())
        return fit;
    const QVector3D size = high - low;
    const double reach = std::max({size.x(), size.y(), size.z()});
    fit.middle = (low + high) / 2;
    fit.radius = size.length() / 2;
    fit.sun = shadowShare(reach);
    fit.sunMargin = shadowMargin(reach);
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
