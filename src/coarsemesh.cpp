#include "coarsemesh.h"

#include <QHash>
#include <algorithm>
#include <array>
#include <cmath>
#include <queue>
#include <vector>

namespace {
// The squared distances to a set of planes, each counted by a weight, as a
// function of a place.
struct Quadric {
    double xx = 0, xy = 0, xz = 0, xw = 0, yy = 0, yz = 0, yw = 0, zz = 0, zw = 0, ww = 0, weight = 0;
    void add(const QVector3D &n, double w, double times) {
        const double x = n.x(), y = n.y(), z = n.z();
        xx += times * x * x, xy += times * x * y, xz += times * x * z, xw += times * x * w;
        yy += times * y * y, yz += times * y * z, yw += times * y * w;
        zz += times * z * z, zw += times * z * w, ww += times * w * w;
        weight += times;
    }
    void add(const Quadric &o) {
        xx += o.xx, xy += o.xy, xz += o.xz, xw += o.xw, yy += o.yy, yz += o.yz, yw += o.yw, zz += o.zz, zw += o.zw, ww += o.ww;
        weight += o.weight;
    }
    // Their mean at p.
    double at(const QVector3D &p) const {
        const double x = p.x(), y = p.y(), z = p.z();
        const double sum = xx * x * x + 2 * xy * x * y + 2 * xz * x * z + 2 * xw * x + yy * y * y + 2 * yz * y * z + 2 * yw * y
            + zz * z * z + 2 * zw * z + ww;
        return weight > 0 ? std::max(0.0, sum) / weight : 0;
    }
};

struct Triangle {
    int at[3];
    bool gone = false;
    bool has(int v) const { return at[0] == v || at[1] == v || at[2] == v; }
};

struct Vertex {
    QVector3D place;
    Quadric planes;
    std::vector<int> triangles;
    // Which positions of the surface have come together here.
    std::vector<int> corners;
    // And where they were, each place once.
    std::vector<QVector3D> origins;
    int version = 0;
};

struct Edge {
    double cost;
    int a, b, versionA, versionB;
    QVector3D place;
    bool operator<(const Edge &other) const { return cost > other.cost; }
};

// How far p is from a triangle, squared. (After Ericson, Real-Time Collision
// Detection, 5.1.5.)
float squaredDistance(const QVector3D &p, const QVector3D &a, const QVector3D &b, const QVector3D &c) {
    const auto dot = [](const QVector3D &u, const QVector3D &v) { return QVector3D::dotProduct(u, v); };
    const QVector3D ab = b - a, ac = c - a, ap = p - a, bp = p - b, cp = p - c;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap), d3 = dot(ab, bp), d4 = dot(ac, bp), d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d1 <= 0 && d2 <= 0)
        return ap.lengthSquared();
    if (d3 >= 0 && d4 <= d3)
        return bp.lengthSquared();
    if (d6 >= 0 && d5 <= d6)
        return cp.lengthSquared();
    const float vc = d1 * d4 - d3 * d2, vb = d5 * d2 - d1 * d6, va = d3 * d6 - d5 * d4;
    if (vc <= 0 && d1 >= 0 && d3 <= 0)
        return (ap - ab * (d1 / (d1 - d3))).lengthSquared();
    if (vb <= 0 && d2 >= 0 && d6 <= 0)
        return (ap - ac * (d2 / (d2 - d6))).lengthSquared();
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0)
        return (bp - (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)))).lengthSquared();
    const float whole = va + vb + vc;
    return whole > 0 ? (ap - ab * (vb / whole) - ac * (vc / whole)).lengthSquared() : ap.lengthSquared();
}

// Every position goes to the mean of those in its cell of a grid.
void toGrid(std::vector<Vertex> *vertices, std::vector<Triangle> *triangles, const QVector3D &low, float cell) {
    QHash<quint64, int> cells;
    std::vector<int> to(vertices->size());
    std::vector<Vertex> made;
    std::vector<int> count;
    for (size_t v = 0; v < vertices->size(); ++v) {
        quint64 key = 0;
        for (int k = 0; k < 3; ++k)
            key = key << 21 | quint64((((*vertices)[v].place[k] - low[k]) / cell));
        auto found = cells.constFind(key);
        if (found == cells.constEnd()) {
            found = cells.insert(key, int(made.size()));
            made.emplace_back();
            count.push_back(0);
        }
        to[v] = *found;
        Vertex &into = made[size_t(*found)];
        into.place += (*vertices)[v].place;
        into.corners.insert(into.corners.end(), (*vertices)[v].corners.begin(), (*vertices)[v].corners.end());
        ++count[size_t(*found)];
    }
    for (size_t v = 0; v < made.size(); ++v)
        made[v].place /= float(count[v]), made[v].origins = {made[v].place};
    std::vector<Triangle> left;
    for (Triangle triangle : *triangles) {
        for (int &v : triangle.at)
            v = to[size_t(v)];
        if (triangle.at[0] != triangle.at[1] && triangle.at[1] != triangle.at[2] && triangle.at[0] != triangle.at[2])
            left.push_back(triangle);
    }
    *vertices = std::move(made);
    *triangles = std::move(left);
}
} // namespace

Mesh coarseMesh(const Mesh &surface, float within) {
    const qsizetype before = surface.indices.size() / 3;
    // A box, or less, has nothing to spare.
    if (before <= 24)
        return surface;
    QVector3D low = surface.positions.first(), high = low;
    for (const QVector3D &p : surface.positions)
        for (int k = 0; k < 3; ++k) {
            low[k] = std::min(low[k], p[k]);
            high[k] = std::max(high[k], p[k]);
        }
    const QVector3D size = high - low;
    const float widest = std::max({size.x(), size.y(), size.z()});
    if (!(widest > 0))
        return surface;

    // Corners at one place that face different ways are one vertex here.
    std::vector<Vertex> vertices;
    std::vector<int> vertexOf(size_t(surface.positions.size()));
    QHash<QVector<float>, int> places;
    for (qsizetype i = 0; i < surface.positions.size(); ++i) {
        const QVector3D &p = surface.positions.at(i);
        const QVector<float> key{p.x(), p.y(), p.z()};
        auto found = places.constFind(key);
        if (found == places.constEnd()) {
            found = places.insert(key, int(vertices.size()));
            vertices.emplace_back();
            vertices.back().place = p;
            vertices.back().origins = {p};
        }
        vertexOf[size_t(i)] = *found;
        vertices[size_t(*found)].corners.push_back(int(i));
    }
    std::vector<Triangle> triangles;
    triangles.reserve(size_t(before));
    for (qsizetype t = 0; t < before; ++t) {
        Triangle triangle;
        for (int k = 0; k < 3; ++k)
            triangle.at[k] = vertexOf[surface.indices.at(3 * t + k)];
        if (triangle.at[0] != triangle.at[1] && triangle.at[1] != triangle.at[2] && triangle.at[0] != triangle.at[2])
            triangles.push_back(triangle);
    }
    // One of a great many is brought down to what a grid as fine as the
    // allowance holds first, which is quick.
    const float allowed = widest * within;
    if (triangles.size() > 20000)
        toGrid(&vertices, &triangles, low, allowed);

    const auto cross = [&](const Triangle &t) {
        return QVector3D::crossProduct(vertices[size_t(t.at[1])].place - vertices[size_t(t.at[0])].place,
                                       vertices[size_t(t.at[2])].place - vertices[size_t(t.at[0])].place);
    };
    QHash<quint64, int> sides; // How many triangles an edge is on.
    const auto edgeKey = [](int a, int b) { return quint64(std::min(a, b)) << 32 | quint64(std::max(a, b)); };
    for (size_t t = 0; t < triangles.size(); ++t) {
        const QVector3D normal = cross(triangles[t]);
        const double area = double(normal.length()) / 2;
        const QVector3D n = normal.normalized();
        for (int k = 0; k < 3; ++k) {
            Vertex &vertex = vertices[size_t(triangles[t].at[k])];
            vertex.triangles.push_back(int(t));
            vertex.planes.add(n, -double(QVector3D::dotProduct(n, vertex.place)), area);
            ++sides[edgeKey(triangles[t].at[k], triangles[t].at[(k + 1) % 3])];
        }
    }
    // A rim holds its line, by planes that stand on it.
    for (const Triangle &triangle : triangles) {
        const QVector3D n = cross(triangle).normalized();
        for (int k = 0; k < 3; ++k) {
            const int a = triangle.at[k], b = triangle.at[(k + 1) % 3];
            if (sides.value(edgeKey(a, b)) != 1)
                continue;
            const QVector3D along = vertices[size_t(b)].place - vertices[size_t(a)].place;
            const QVector3D wall = QVector3D::crossProduct(along, n).normalized();
            for (int v : {a, b})
                vertices[size_t(v)].planes.add(wall, -double(QVector3D::dotProduct(wall, vertices[size_t(a)].place)), double(along.lengthSquared()));
        }
    }

    const double most = double(allowed) * double(allowed);
    std::priority_queue<Edge> edges;
    const auto consider = [&](int a, int b) {
        const Vertex &from = vertices[size_t(a)], &to = vertices[size_t(b)];
        Quadric planes = from.planes;
        planes.add(to.planes);
        Edge edge{0, a, b, from.version, to.version, from.place};
        edge.cost = planes.at(from.place);
        for (const QVector3D &place : {to.place, (from.place + to.place) / 2})
            if (const double cost = planes.at(place); cost < edge.cost)
                edge.cost = cost, edge.place = place;
        if (edge.cost <= most)
            edges.push(edge);
    };
    for (auto it = sides.cbegin(); it != sides.cend(); ++it)
        consider(int(it.key() >> 32), int(it.key() & 0xffffffff));

    qsizetype left = qsizetype(triangles.size());
    // Whether the triangles round v would turn over, or be squeezed to
    // slivers, with it at the place.
    const auto turns = [&](int v, int other, const QVector3D &place) {
        for (int t : vertices[size_t(v)].triangles) {
            const Triangle &triangle = triangles[size_t(t)];
            if (triangle.gone || triangle.has(other))
                continue;
            QVector3D p[3];
            for (int k = 0; k < 3; ++k)
                p[k] = triangle.at[k] == v ? place : vertices[size_t(triangle.at[k])].place;
            const QVector3D now = QVector3D::crossProduct(p[1] - p[0], p[2] - p[0]), was = cross(triangle);
            if (QVector3D::dotProduct(now, was) <= 0.2f * now.length() * was.length())
                return true;
        }
        return false;
    };
    // Whether every place that has come to either end is still near the
    // surface with both at the place. The planes give only a mean, in which a
    // table's thin leg is little beside its top.
    const auto strays = [&](int a, int b, const QVector3D &place) {
        const Vertex &from = vertices[size_t(a)], &to = vertices[size_t(b)];
        // As many as it is quick to look at each time.
        if (from.origins.size() + to.origins.size() > 48)
            return true;
        std::vector<std::array<QVector3D, 3>> round;
        for (int v : {a, b})
            for (int t : vertices[size_t(v)].triangles) {
                const Triangle &triangle = triangles[size_t(t)];
                if (triangle.gone || triangle.has(v == a ? b : a))
                    continue;
                std::array<QVector3D, 3> p;
                for (int k = 0; k < 3; ++k)
                    p[size_t(k)] = triangle.at[k] == v ? place : vertices[size_t(triangle.at[k])].place;
                round.push_back(p);
            }
        for (const std::vector<QVector3D> *origins : {&from.origins, &to.origins})
            for (const QVector3D &origin : *origins)
                if (std::none_of(round.begin(), round.end(),
                                 [&](const auto &p) { return squaredDistance(origin, p[0], p[1], p[2]) <= float(most); }))
                    return true;
        return false;
    };
    // Fewer than four can't enclose anything.
    while (!edges.empty() && left > 8) {
        const Edge edge = edges.top();
        edges.pop();
        Vertex &a = vertices[size_t(edge.a)], &b = vertices[size_t(edge.b)];
        if (a.version != edge.versionA || b.version != edge.versionB || turns(edge.a, edge.b, edge.place) || turns(edge.b, edge.a, edge.place)
            || strays(edge.a, edge.b, edge.place))
            continue;
        a.place = edge.place;
        a.planes.add(b.planes);
        a.corners.insert(a.corners.end(), b.corners.begin(), b.corners.end());
        a.origins.insert(a.origins.end(), b.origins.begin(), b.origins.end());
        ++a.version;
        b.version = -1;
        for (int t : b.triangles) {
            Triangle &triangle = triangles[size_t(t)];
            if (triangle.gone)
                continue;
            if (triangle.has(edge.a)) {
                triangle.gone = true;
                --left;
                continue;
            }
            for (int &v : triangle.at)
                if (v == edge.b)
                    v = edge.a;
            a.triangles.push_back(t);
        }
        b.triangles.clear();
        std::vector<int> &own = a.triangles;
        own.erase(std::remove_if(own.begin(), own.end(), [&](int t) { return triangles[size_t(t)].gone; }), own.end());
        std::vector<int> round;
        for (int t : own)
            for (int v : triangles[size_t(t)].at)
                if (v != edge.a)
                    round.push_back(v);
        std::sort(round.begin(), round.end());
        round.erase(std::unique(round.begin(), round.end()), round.end());
        for (int v : round)
            consider(edge.a, v);
    }
    // Not worth holding a second time.
    if (left * 4 > before * 3)
        return surface;

    // Each corner takes its normal, and its part of the texture, from those
    // that came to its vertex and face as its triangle does.
    Mesh coarse;
    const bool textured = !surface.texcoords.isEmpty();
    QHash<QVector<float>, quint32> made;
    for (const Triangle &triangle : triangles) {
        if (triangle.gone)
            continue;
        const QVector3D flat = cross(triangle).normalized();
        for (int v : triangle.at) {
            const Vertex &vertex = vertices[size_t(v)];
            QVector3D normal;
            int nearest = vertex.corners.front();
            float best = -1e30f;
            for (int corner : vertex.corners) {
                const float facing = QVector3D::dotProduct(surface.normals.at(corner), flat);
                if (facing > 0.7f)
                    normal += surface.normals.at(corner);
                const float score = facing - (surface.positions.at(corner) - vertex.place).length() / widest;
                if (score > best)
                    best = score, nearest = corner;
            }
            normal = normal.isNull() ? flat : normal.normalized();
            QVector<float> key{float(v), normal.x(), normal.y(), normal.z()};
            if (textured)
                key << float(nearest);
            auto found = made.constFind(key);
            if (found == made.constEnd()) {
                found = made.insert(key, quint32(coarse.positions.size()));
                coarse.positions << vertex.place;
                coarse.normals << normal;
                if (textured) {
                    coarse.texcoords << surface.texcoords.at(nearest);
                    coarse.tangents << surface.tangents.at(nearest);
                    coarse.binormals << surface.binormals.at(nearest);
                }
            }
            coarse.indices << *found;
        }
        coarse.faceOf << 0;
    }
    return coarse;
}

Mesh scaledMesh(Mesh surface, const QVector3D &scale) {
    for (QVector3D &p : surface.positions)
        p *= scale;
    for (QVector3D &n : surface.normals)
        n = (n / scale).normalized();
    return surface;
}
