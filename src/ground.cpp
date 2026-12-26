#include "ground.h"

#include <QtMath>
#include <algorithm>
#include <cmath>

#include "meshes.h"
#include "modifiers.h"
#include "picking.h"

using V = QVector3D;

Ground::Ground(const QVector<SceneObject> &shown, const QVector<int> &rows) {
    float low = std::numeric_limits<float>::infinity();
    m_top = -low;
    for (int row : rows) {
        const SceneObject &object = shown[row];
        if (!object.hasMesh())
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        const QMatrix4x4 place = objectTransform(object);
        QVector<V> points;
        points.reserve(mesh.vertices.size());
        for (const V &p : mesh.vertices) {
            points << place.map(p);
            low = std::min(low, points.last().y());
            m_top = std::max(m_top, points.last().y());
        }
        QVector<int> corners;
        corners.reserve(6 * mesh.faces.size());
        for (int f = 0; f < int(mesh.faces.size()); ++f) {
            const Face face = mesh.faces[f];
            if (face.size() == 3)
                corners << face[0] << face[1] << face[2];
            else
                for (const std::array<int, 3> &t : faceTriangles(mesh, f))
                    corners << t[0] << t[1] << t[2];
        }
        if (!corners.isEmpty())
            m_surfaces.push_back({row, std::make_unique<TriangleTree>(points, TriangleTree::sorted(points, corners), false)});
    }
    if (isEmpty())
        m_top = low = 0;
    for (const Surface &one : m_surfaces) {
        const TriangleTree::Node &box = one.tree->nodes().front();
        m_size = std::max({m_size, box.high.x() - box.low.x(), box.high.z() - box.low.z()});
    }
}

Ground::Spot Ground::at(double x, double z) const {
    const auto look = [&](double px, double pz) {
        Spot spot;
        float nearest = std::numeric_limits<float>::infinity();
        // From a height of its own size over it, as a ray that starts on a surface may miss it.
        const V from(float(px), m_top + 0.01f * m_size, float(pz)), down(0, -1, 0);
        for (const Surface &one : m_surfaces) {
            const TriangleTree::Hit hit = one.tree->first(from, down, nearest);
            if (!hit.hits())
                continue;
            nearest = hit.distance;
            spot.row = one.row;
            const V normal = one.tree->normal(hit.triangle);
            spot.normal = normal.y() < 0 ? -normal : normal;
            // By the triangle's plane rather than the ray, which is far off and rounded.
            const V corner = one.tree->triangle(hit.triangle)[0];
            spot.height = spot.normal.y() > 1e-4f ? double(corner.y()) - (double(spot.normal.x()) * (px - double(corner.x())) + double(spot.normal.z()) * (pz - double(corner.z()))) / double(spot.normal.y())
                                                  : double(from.y() - hit.distance);
        }
        return spot;
    };
    Spot spot = look(x, z);
    // Just on the line between two triangles, and at the rim, rounding can have a
    // ray miss both, so it is tried a hair to each side.
    const double hair = 2e-6 * std::max(double(m_size), std::max(std::abs(x), std::abs(z)));
    for (const auto &[dx, dz] : {std::pair(hair, hair * 0.7), std::pair(-hair, -hair * 0.7), std::pair(hair, -hair * 0.7), std::pair(-hair, hair * 0.7)})
        if (!spot.found())
            spot = look(x + dx, z + dz);
    return spot;
}

double Ground::topOver(float x0, float x1, float z0, float z1) const {
    float top = -std::numeric_limits<float>::infinity();
    const float hair = 1e-5f * m_size;
    for (const Surface &one : m_surfaces) {
        const std::vector<TriangleTree::Node> &nodes = one.tree->nodes();
        std::vector<int> left{0};
        while (!left.empty()) {
            const int at = left.back();
            const TriangleTree::Node &node = nodes[size_t(at)];
            left.pop_back();
            if (node.high.y() <= top || node.low.x() > x1 + hair || node.high.x() < x0 - hair || node.low.z() > z1 + hair || node.high.z() < z0 - hair)
                continue;
            if (node.count > 0) {
                top = node.high.y();
                continue;
            }
            left.push_back(node.next);
            left.push_back(at + 1);
        }
    }
    return double(top);
}

QQuaternion GroundSlope::turn(double most) const {
    const double steep = std::hypot(x, z);
    if (steep < 1e-6)
        return {};
    // About the level line across the slope.
    const double angle = std::min(qRadiansToDegrees(std::atan(steep)), most);
    return QQuaternion::fromAxisAndAngle(V::crossProduct(V(0, 1, 0), V(float(-x), 0, float(-z)).normalized()), float(angle));
}

GroundSlope slopeUnder(const Ground &ground, const QVector<V> &places) {
    GroundSlope slope;
    std::vector<std::pair<V, Ground::Spot>> spots;
    double x = 0, y = 0, z = 0;
    for (const V &p : places)
        if (const Ground::Spot spot = ground.at(p.x(), p.z()); spot.found()) {
            spots.emplace_back(p, spot);
            x += double(p.x()), y += spot.height, z += double(p.z());
        }
    slope.found = int(spots.size());
    if (spots.empty())
        return slope;
    const double count = double(spots.size());
    x /= count, y /= count, z /= count;
    // How the faces there lie, and how the plane that goes nearest to them all does.
    double facesX = 0, facesZ = 0, xx = 0, xz = 0, zz = 0, xy = 0, zy = 0, top = -std::numeric_limits<double>::infinity(), low = -top;
    for (const auto &[p, spot] : spots) {
        const double up = std::max(0.05, double(spot.normal.y()));
        facesX -= double(spot.normal.x()) / up / count;
        facesZ -= double(spot.normal.z()) / up / count;
        const double dx = double(p.x()) - x, dz = double(p.z()) - z, dy = spot.height - y;
        xx += dx * dx, xz += dx * dz, zz += dz * dz, xy += dx * dy, zy += dz * dy;
        top = std::max(top, spot.height), low = std::min(low, spot.height);
    }
    slope.x = facesX, slope.z = facesZ;
    const double wide = xx + zz, det = xx * zz - xz * xz;
    if (count < 3 || wide < 1e-12)
        return slope;
    // Places in a row say nothing of the slope across it: there the faces do.
    if (det > 1e-4 * wide * wide) {
        slope.x = (xy * zz - zy * xz) / det;
        slope.z = (zy * xx - xy * xz) / det;
    }
    if (std::hypot(slope.x - facesX, slope.z - facesZ) < 0.18)
        return slope;
    // What is under them rises otherwise than its faces do: a step is there. It is
    // the upper level that is stood on, and that is as steep as its own faces.
    slope.edge = true;
    slope.x = slope.z = 0;
    double held = 0;
    for (const auto &[p, spot] : spots)
        if (spot.height > top - 0.15 * (top - low)) {
            const double up = std::max(0.05, double(spot.normal.y()));
            slope.x -= double(spot.normal.x()) / up;
            slope.z -= double(spot.normal.z()) / up;
            ++held;
        }
    slope.x /= held, slope.z /= held;
    return slope;
}

QVector<V> pointsOver(const SceneObject &object, int most) {
    QVector<V> points;
    if (!object.hasMesh())
        return points;
    const PolyMesh mesh = evaluatedMesh(object);
    const QMatrix4x4 place = objectTransform(object);
    const qsizetype every = std::max<qsizetype>(1, (mesh.vertices.size() + most - 1) / most);
    for (qsizetype i = 0; i < mesh.vertices.size(); i += every)
        points << place.map(mesh.vertices[i]);
    if (every > 1 || points.isEmpty())
        return points;
    V low = points.first(), high = low;
    for (const V &p : std::as_const(points))
        for (int i = 0; i < 3; ++i)
            low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
    const float step = std::max({high.x() - low.x(), high.y() - low.y(), high.z() - low.z()}) / 8;
    for (int f = 0; f < int(mesh.faces.size()) && step > 0; ++f)
        for (const std::array<int, 3> &t : faceTriangles(mesh, f)) {
            const V a = place.map(mesh.vertices[t[0]]), b = place.map(mesh.vertices[t[1]]) - a, c = place.map(mesh.vertices[t[2]]) - a;
            const int parts = std::min(8, int(std::ceil(std::max({b.length(), c.length(), (b - c).length()}) / step)));
            for (int i = 0; i <= parts; ++i)
                for (int k = 0; k <= parts - i && parts > 1; ++k)
                    if (points.size() < 2 * most)
                        points << a + b * (float(i) / float(parts)) + c * (float(k) / float(parts));
        }
    return points;
}
