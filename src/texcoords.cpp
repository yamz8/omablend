#include "texcoords.h"

#include "attributes.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
const float Pi = 3.14159265358979323846f;

// How much longer one side must be than the other for the grain to turn
// along it.
const float grainRatio = 1.25f;
// A face nearer level than this (its normal's Y, in scaled space) is a
// cylinder's or cone's cap rather than its side.
const float capSlope = 0.7f;

struct Frame {
    QVector3D u, v;
};

// An ellipse's circumference from its half-axes, by Ramanujan's formula.
float ellipse(float a, float b) {
    a = std::abs(a), b = std::abs(b);
    return Pi * (3 * (a + b) - std::sqrt((3 * a + b) * (a + 3 * b)));
}

QVector3D safeScale(const QVector3D &scale) {
    QVector3D out;
    for (int i = 0; i < 3; ++i)
        out[i] = std::abs(scale[i]) < 1e-6f ? (scale[i] < 0 ? -1e-6f : 1e-6f) : scale[i];
    return out;
}

// The projection for a face facing along axis (0, 1, 2 for X, Y, Z) in the
// direction of sign. U is the horizontal (X, or Z on a face looking along
// X) unless the face may turn and its other side is clearly longer; on a
// wall it is signed so V points up, and then V is chosen so that U, V and
// the normal turn the right way round, so the image never reads mirrored.
Frame boxFrame(int axis, float sign, const QVector3D &extent, bool upright) {
    QVector3D n;
    n[axis] = sign;
    const int horizontal = axis == 0 ? 2 : 0;
    const int other = axis == 1 ? 2 : 1;
    int along = horizontal;
    if ((axis == 1 || !upright) && extent[other] > grainRatio * extent[horizontal])
        along = other;
    QVector3D u;
    u[along] = 1;
    if (axis != 1 && along == horizontal && QVector3D::crossProduct(n, u).y() < 0)
        u = -u;
    return {u, QVector3D::crossProduct(n, u)};
}

// The axis a face's normal is nearest. Ties, as on a 45-degree bevel, go
// the same way every time, Y first, then X: by a margin, so that float
// noise doesn't pick a different axis for each face of a chamfer.
int nearestAxis(const QVector3D &n) {
    const float x = std::abs(n.x()), y = std::abs(n.y()), z = std::abs(n.z());
    const float margin = 1e-3f;
    if (y + margin >= x && y + margin >= z)
        return 1;
    return x + margin >= z ? 0 : 2;
}

// The axis an image fitted to a side is projected along. The broadest side is
// the one along the thinnest of the object's three sizes: of equal ones the
// front, then the top.
int fittedAxis(TextureFit fit, const QVector3D &extent) {
    if (fit != TextureFit::Face)
        return fit == TextureFit::Front ? 2 : fit == TextureFit::Top ? 1 : 0;
    int axis = 2;
    for (const int other : {1, 0})
        if (extent[other] < 0.999f * extent[axis])
            axis = other;
    return axis;
}

// The coordinates of an image laid once over a side.
QVector<QVector<QVector2D>> fittedCoordinates(const PolyMesh &mesh, const QVector<QVector3D> &points, const QVector3D &scale,
                                              const QVector3D &low, const QVector3D &extent, const TextureMapping &mapping) {
    const int axis = fittedAxis(mapping.fit, extent);
    const float turn = mapping.rotation * Pi / 180, cosTurn = std::cos(turn), sinTurn = std::sin(turn);
    QVector<QVector<QVector2D>> result(mesh.faces.size());
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const float facing = faceNormal(mesh, f)[axis] / scale[axis];
        const Frame frame = boxFrame(axis, facing < 0 ? -1.0f : 1.0f, extent, true);
        for (const int corner : mesh.faces[f]) {
            QVector3D p = points[corner] - low - extent / 2;
            for (int i = 0; i < 3; ++i)
                p[i] /= std::max(extent[i], 1e-6f);
            const float u = QVector3D::dotProduct(p, frame.u), v = QVector3D::dotProduct(p, frame.v);
            result[f] << QVector2D(u * cosTurn - v * sinTurn + 0.5f, u * sinTurn + v * cosTurn + 0.5f);
        }
    }
    return result;
}

// An angle brought within half a turn of another.
float near(float angle, float to) {
    while (angle - to > Pi)
        angle -= 2 * Pi;
    while (angle - to < -Pi)
        angle += 2 * Pi;
    return angle;
}

// Around the Y axis, 0 at +Z and a quarter turn at +X, so the seam at a
// half turn is at the back.
float longitude(const QVector3D &d) { return std::atan2(d.x(), d.z()); }

// Whether every face still faces out from the centre as a sphere's do
// (sphere), or as a solid turned about the Y axis does on its sides, so the
// wrap fits: a sphere with an array modifier, or a cylinder edited out of
// shape, gets the box projection instead.
bool fitsWrap(const PolyMesh &mesh, const QVector<QVector3D> &points, const QVector3D &center, const QVector3D &radii,
              bool sphere) {
    for (int f = 0; f < mesh.faces.size(); ++f) {
        QVector3D c;
        for (int corner : mesh.faces[f])
            c += points[corner];
        c /= float(mesh.faces[f].size());
        QVector3D n;
        const Face face = mesh.faces[f];
        for (qsizetype i = 0; i < face.size(); ++i)
            n += QVector3D::crossProduct(points[face[i]] - c, points[face[(i + 1) % face.size()]] - c);
        n = unitVector(n);
        if (n.isNull())
            continue;
        QVector3D d = (c - center) / radii;
        if (sphere) {
            if (d.length() < 0.5f || d.length() > 1.1f)
                return false;
            if (QVector3D::dotProduct(n, (d / radii).normalized()) < 0.7f)
                return false;
        } else if (std::abs(n.y()) < capSlope) {
            d.setY(0);
            QVector3D side = n;
            side.setY(0);
            if (d.length() < 0.2f || d.length() > 1.1f || side.lengthSquared() < 1e-12f)
                return false;
            if (QVector3D::dotProduct(side.normalized(), (d / radii).normalized()) < 0.7f)
                return false;
        }
    }
    return true;
}
} // namespace

const Attribute *ownTextureCoordinates(const PolyMesh &mesh) {
    const Attribute *uv = attributeNamed(mesh, uvName);
    return uv && uv->on == AttributeOn::Corner && uv->type == AttributeType::Vector2
            && uv->values.size() == mesh.faces.cornerCount() * 2
        ? uv
        : nullptr;
}

QVector<QVector<QVector2D>> textureCoordinates(const PolyMesh &mesh, const TextureMapping &mapping) {
    QVector<QVector<QVector2D>> result(mesh.faces.size());
    if (mesh.vertices.isEmpty())
        return result;
    // One that is bent has its texture where it is with nothing bending it.
    if (!mesh.unbent.isEmpty() && mesh.unbent.size() == mesh.vertices.size()) {
        PolyMesh still = mesh;
        still.vertices = std::exchange(still.unbent, {});
        return textureCoordinates(still, mapping);
    }
    const QVector3D scale = safeScale(mapping.scale);
    const float size = mapping.size > 0 ? mapping.size : 1;
    const float turn = mapping.rotation * Pi / 180;
    const float cosTurn = std::cos(turn), sinTurn = std::sin(turn);
    auto rotate = [&](float u, float v) { return QVector2D(u * cosTurn - v * sinTurn, u * sinTurn + v * cosTurn); };
    // A tile that keeps its image's proportions is lower than it is wide, or
    // higher, once it is turned.
    const float across = mapping.fit == TextureFit::Keep && mapping.proportion > 0 ? mapping.proportion : 1;
    auto lay = [&](float u, float v) {
        const QVector2D turned = rotate(u, v);
        return QVector2D(turned.x(), turned.y() * across);
    };

    // Its own, when it has them, and nothing else is asked for: a size of 1 lays the image once over 0 to 1.
    if (const Attribute *own = liesOnce(mapping.fit) ? nullptr : ownTextureCoordinates(mesh)) {
        const float *uv = own->values.constData();
        for (int f = 0; f < mesh.faces.size(); ++f)
            for (qsizetype c = 0; c < mesh.faces[f].size(); ++c, uv += 2)
                result[f] << rotate(uv[0] / size, uv[1] / size);
        return result;
    }

    // The mesh as big as it is in the scene, and its box.
    QVector<QVector3D> points;
    points.reserve(mesh.vertices.size());
    QVector3D low = mesh.vertices.first() * scale, high = low;
    for (const QVector3D &vertex : mesh.vertices) {
        const QVector3D p = vertex * scale;
        points << p;
        for (int i = 0; i < 3; ++i)
            low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
    }
    const QVector3D extent = high - low;
    if (liesOnce(mapping.fit))
        return fittedCoordinates(mesh, points, scale, low, extent, mapping);
    const QVector3D center = (low + high) / 2;
    QVector3D radii = extent / 2;
    for (int i = 0; i < 3; ++i)
        radii[i] = std::max(radii[i], 1e-6f);

    const bool sphere = mapping.kind == "sphere" && fitsWrap(mesh, points, center, radii, true);
    const bool turned = (mapping.kind == "cylinder" || mapping.kind == "cone") && fitsWrap(mesh, points, center, radii, false);
    // A whole number of tiles around, so the wrap meets itself at the seam.
    const float around = std::max(1.0f, std::round(ellipse(radii.x(), radii.z()) / size));
    const float meridian = ellipse(radii.y(), (radii.x() + radii.z()) / 2) / 2;
    // On a tall cylinder (a table leg) the grain runs along it.
    const bool grainAlong = turned && !mapping.upright && extent.y() > grainRatio * ellipse(radii.x(), radii.z());


    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        QVector<QVector2D> &out = result[f];
        out.resize(face.size());
        // The normal as the face stands in the scene: a normal is scaled by
        // the inverse of what scales the points.
        QVector3D normal = faceNormal(mesh, f) / scale;
        normal = normal.lengthSquared() > 1e-24f ? normal.normalized() : QVector3D(0, 1, 0);
        QVector3D middle;
        for (int corner : face)
            middle += points[corner];
        middle /= float(face.size());

        const bool wrapSide = sphere || (turned && std::abs(normal.y()) < capSlope);
        if (wrapSide) {
            const QVector3D dm = (middle - center) / radii;
            const float middleAngle = longitude(dm);
            for (qsizetype c = 0; c < face.size(); ++c) {
                const QVector3D d = (points[face[c]] - center) / radii;
                const float flat = std::hypot(d.x(), d.z());
                // At a pole the longitude is the face's own.
                const float angle = flat < 1e-4f ? middleAngle : near(longitude(d), middleAngle);
                const float aroundU = angle / (2 * Pi) * around;
                float u, v;
                if (sphere) {
                    u = aroundU;
                    v = (std::atan2(d.y(), flat) + Pi / 2) / Pi * meridian / size;
                } else if (grainAlong) {
                    u = (points[face[c]].y() - low.y()) / size;
                    v = -aroundU;
                } else {
                    u = aroundU;
                    v = (points[face[c]].y() - low.y()) / size;
                }
                out[c] = lay(u, v);
            }
            continue;
        }

        const int axis = nearestAxis(normal);
        const Frame frame = boxFrame(axis, normal[axis] < 0 ? -1.0f : 1.0f, extent, mapping.upright);
        for (qsizetype c = 0; c < face.size(); ++c) {
            const QVector3D p = points[face[c]] - low;
            out[c] = lay(QVector3D::dotProduct(p, frame.u) / size, QVector3D::dotProduct(p, frame.v) / size);
        }
    }
    return result;
}

Mesh triangulateTextured(const PolyMesh &mesh, Shading shading, const TextureMapping &mapping) {
    return triangulate(mesh, shading, textureCoordinates(mesh, mapping));
}
