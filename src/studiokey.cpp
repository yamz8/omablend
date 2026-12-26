#include "studiokey.h"

#include <QImage>
#include <algorithm>
#include <cmath>

#include "backend.h"
#include "environment.h"
#include "materialparts.h"
#include "modifiers.h"
#include "picking.h"
#include "sceneimage.h"
#include "texcoords.h"
#include "textureexport.h"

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
double luminanceOf(double r, double g, double b) { return 0.2126 * linearOf(r) + 0.7152 * linearOf(g) + 0.0722 * linearOf(b); }

// How bright the picture of what glows is where it lies on those faces, on
// average: most of such a picture is black.
double pictured(const SceneObject &object, const PolyMesh &mesh, const WornMaterials &worn, const WornMaterial &one) {
    const SceneTexture &texture = one.material.texture;
    const QImage image = sceneimage::load(texture.emission);
    if (image.isNull())
        return 0;
    const QVector<QVector<QVector2D>> at = textureCoordinates(mesh, textureMapping(object.kind, object.scale, texture));
    struct Triangle {
        QVector2D a, b, c;
        double area;
    };
    QVector<Triangle> triangles;
    double all = 0;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        if (!worn.ofFaces.isEmpty() && worn.ofFaces[f] != one.part)
            continue;
        const Face face = mesh.faces[f];
        for (qsizetype i = 2; i < face.size(); ++i) {
            const QVector3D a = mesh.vertices[face[0]] * object.scale;
            const double area = QVector3D::crossProduct(mesh.vertices[face[i - 1]] * object.scale - a, mesh.vertices[face[i]] * object.scale - a).length() / 2;
            triangles << Triangle{at[f][0], at[f][i - 1], at[f][i], area};
            all += area;
        }
    }
    if (!(all > 0))
        return 0;
    // Evenly over the surface, by where so many steps of the same area end.
    constexpr int most = 4096;
    const bool once = liesOnce(texture.fit);
    const auto within = [once](double t) { return once ? std::clamp(t, 0.0, 1.0) : t - std::floor(t); };
    double sum = 0, before = 0;
    qsizetype t = 0;
    for (int i = 0; i < most; ++i) {
        const double place = all * (i + 0.5) / most;
        while (t + 1 < triangles.size() && before + triangles[t].area < place)
            before += triangles[t++].area;
        double u = std::fmod(i * 0.7548776662, 1), v = std::fmod(i * 0.5698402910, 1);
        if (u + v > 1)
            u = 1 - u, v = 1 - v;
        const Triangle &here = triangles.at(t);
        const QVector2D uv = here.a + (here.b - here.a) * float(u) + (here.c - here.a) * float(v);
        const QRgb pixel = image.pixel(std::min(int(within(uv.x()) * image.width()), image.width() - 1),
                                       std::min(int((1 - within(uv.y())) * image.height()), image.height() - 1));
        sum += luminanceOf(qRed(pixel) / 255.0, qGreen(pixel) / 255.0, qBlue(pixel) / 255.0);
    }
    return sum / most;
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
                if (one.material.vary.isSet() && (one.material.emission > 0 || one.material.vary.made().glows)) {
                    const PolyMesh mesh = evaluatedMesh(object);
                    sent += variedGlow(object, worn, one) * areaOf(mesh, object.scale, worn.ofFaces, one.part);
                    continue;
                }
                if (!(one.material.emission > 0))
                    continue;
                const QColor c = one.color;
                const PolyMesh mesh = evaluatedMesh(object);
                // A picture of what glows has its own colours, in place of the object's.
                const double bright = one.material.texture.emission.isEmpty() ? luminanceOf(c.redF(), c.greenF(), c.blueF()) : pictured(object, mesh, worn, one);
                sent += bright * one.material.emission * areaOf(mesh, object.scale, worn.ofFaces, one.part);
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
