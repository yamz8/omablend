#include "studiokey.h"

#include <algorithm>
#include <cmath>

#include "backend.h"
#include "environment.h"
#include "materialparts.h"
#include "modifiers.h"
#include "picking.h"

namespace {
double linearOf(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

// Of the faces that wear the part, or of all when they all wear one.
double areaOf(const PolyMesh &mesh, const QVector3D &scale, const QVector<int> &ofFaces, int part) {
    double area = 0;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        if (!ofFaces.isEmpty() && ofFaces[f] != part)
            continue;
        const Face face = mesh.faces[f];
        for (qsizetype i = 2; i < face.size(); ++i) {
            const QVector3D a = mesh.vertices[face[0]] * scale;
            area += QVector3D::crossProduct(mesh.vertices[face[i - 1]] * scale - a, mesh.vertices[face[i]] * scale - a).length() / 2;
        }
    }
    return area;
}
} // namespace

double glowingLight(const QVector<SceneObject> &shown) {
    double sent = 0;
    QVector3D low, high;
    bool any = false;
    for (const SceneObject &object : shown)
        if (object.visible && object.hasMesh()) {
            const WornMaterials worn = wornMaterials(object);
            for (const WornMaterial &one : worn.list) {
                if (!(one.material.emission > 0))
                    continue;
                const QColor c = one.color;
                const double bright = 0.2126 * linearOf(c.redF()) + 0.7152 * linearOf(c.greenF()) + 0.0722 * linearOf(c.blueF());
                sent += bright * one.material.emission * areaOf(evaluatedMesh(object), object.scale, worn.ofFaces, one.part);
            }
        }
    if (sent <= 0)
        return 0;
    // How far it has to go: half the way across all there is to be seen.
    for (const SceneObject &object : shown) {
        if (!object.visible || !object.hasMesh())
            continue;
        const QMatrix4x4 place = objectTransform(object);
        for (const QVector3D &vertex : evaluatedMesh(object).vertices) {
            const QVector3D at = place.map(vertex);
            for (int i = 0; i < 3; ++i) {
                low[i] = any ? std::min(low[i], at[i]) : at[i];
                high[i] = any ? std::max(high[i], at[i]) : at[i];
            }
            any = true;
        }
    }
    const double reach = std::max(1e-3, double((high - low).length()) / 2);
    // Its faces send light over half of all ways, spread over a ball so wide.
    return sent / (4 * M_PI * reach * reach);
}

bool studioKeyOn(const QVector<SceneObject> &shown, const Environment &environment) {
    if (!environment.key.isEmpty() && environment.key != "auto")
        return environment.key == "on";
    const bool lit = std::any_of(shown.cbegin(), shown.cend(), [](const SceneObject &object) { return object.isLight() && object.visible; });
    return !lit && (environment.key.isEmpty() || glowingLight(shown) < enoughGlow);
}
