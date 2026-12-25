#include "sculpt.h"

#include <QStringList>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

#include "parallel.h"

namespace {
using V = QVector3D;
constexpr float inf = std::numeric_limits<float>::infinity();
// Small enough that a small brush passes most of the mesh by, large enough
// that the boxes are few beside the points.
constexpr int leafSize = 160;
constexpr int mostLevels = 64;

float dot(const V &a, const V &b) { return V::dotProduct(a, b); }
V cross(const V &a, const V &b) { return V::crossProduct(a, b); }

void take(V *low, V *high, const V &p) {
    for (int i = 0; i < 3; ++i) {
        (*low)[i] = std::min((*low)[i], p[i]);
        (*high)[i] = std::max((*high)[i], p[i]);
    }
}

float awaySquared(const V &low, const V &high, const V &p) {
    float sum = 0;
    for (int i = 0; i < 3; ++i) {
        const float away = std::max({0.0f, low[i] - p[i], p[i] - high[i]});
        sum += away * away;
    }
    return sum;
}

V nearestOn(const V &a, const V &b, const V &c, const V &p) {
    const V ab = b - a, ac = c - a, ap = p - a;
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0)
        return a;
    const V bp = p - b;
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return b;
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0)
        return a + ab * (d1 / std::max(d1 - d3, 1e-30f));
    const V cp = p - c;
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return c;
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0)
        return a + ac * (d2 / std::max(d2 - d6, 1e-30f));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0)
        return b + (c - b) * ((d4 - d3) / std::max((d4 - d3) + (d5 - d6), 1e-30f));
    const float whole = va + vb + vc;
    return whole > 0 ? a + ab * (vb / whole) + ac * (vc / whole) : a;
}

float rayMeets(const V &from, const V &way, const V &a, const V &b, const V &c) {
    const V e1 = b - a, e2 = c - a, p = cross(way, e2);
    const float det = dot(e1, p);
    if (std::abs(det) < 1e-12f * std::max(1e-12f, e1.length() * e2.length()))
        return -1;
    const V s = from - a;
    // A hair over, so that no ray slips between two faces.
    constexpr float hair = 1e-5f;
    const float u = dot(s, p) / det;
    if (u < -hair || u > 1 + hair)
        return -1;
    const V q = cross(s, e1);
    const float v = dot(way, q) / det;
    if (v < -hair || u + v > 1 + hair)
        return -1;
    return dot(e2, q) / det;
}

template <typename With>
void eachTriangle(const PolyMesh &mesh, int f, const With &with) {
    const Face face = mesh.faces.at(f);
    if (face.size() <= 4) {
        for (int i = 2; i < face.size(); ++i)
            with(mesh.vertices.at(face[0]), mesh.vertices.at(face[i - 1]), mesh.vertices.at(face[i]));
        return;
    }
    for (const auto &cut : faceTriangles(mesh, f))
        with(mesh.vertices.at(cut[0]), mesh.vertices.at(cut[1]), mesh.vertices.at(cut[2]));
}

// How much of a stroke is left this far from its line, as a part of the radius.
float left(Falloff falloff, float x) {
    if (x >= 1)
        return 0;
    const float y = 1 - x;
    switch (falloff) {
    case Falloff::Smooth: return y * y * (3 - 2 * y);
    case Falloff::Round: return std::sqrt(1 - x * x);
    case Falloff::Sharp: return y * y;
    case Falloff::Flat: return std::min(1.0f, y * 8);
    }
    return 0;
}

float ramp(float x, float from, float to) {
    const float t = std::clamp((x - from) / (to - from), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// A slope for every whole place, blended between them: Perlin's noise, about
// -0.7 to 0.7 and 0 on average.
float slopeAt(int x, int y, int z, const V &away) {
    quint32 h = quint32(x) * 0x8da6b343u ^ quint32(y) * 0xd8163841u ^ quint32(z) * 0xcb1ab31fu;
    h = (h ^ (h >> 15)) * 0x2c1b3c6du;
    h = (h ^ (h >> 12)) * 0x297a2d39u;
    h ^= h >> 15;
    const float u = (h & 1023) / 511.5f - 1, v = ((h >> 10) & 1023) / 511.5f - 1, w = ((h >> 20) & 1023) / 511.5f - 1;
    return u * away.x() + v * away.y() + w * away.z();
}
float noise(const V &p) {
    const int x = int(std::floor(p.x())), y = int(std::floor(p.y())), z = int(std::floor(p.z()));
    const V in(p.x() - x, p.y() - y, p.z() - z);
    const auto ease = [](float t) { return t * t * t * (t * (t * 6 - 15) + 10); };
    const float u = ease(in.x()), v = ease(in.y()), w = ease(in.z());
    float sum = 0;
    for (int i = 0; i < 8; ++i) {
        const int a = i & 1, b = (i >> 1) & 1, c = i >> 2;
        sum += (a ? u : 1 - u) * (b ? v : 1 - v) * (c ? w : 1 - w) * slopeAt(x + a, y + b, z + c, in - V(float(a), float(b), float(c)));
    }
    return sum;
}
// Large bumps with smaller ones on them.
float roughness(const V &p) {
    float sum = 0, size = 1, high = 1;
    for (int octave = 0; octave < 4; ++octave, size *= 2.03f, high *= 0.45f)
        sum += high * noise(p * size + V(17.3f, 5.1f, 9.7f) * float(octave + 1));
    return std::clamp(sum * 1.4f, -1.0f, 1.0f);
}

constexpr std::array<const char *, 9> brushes{"draw", "inflate", "crease", "grab", "smooth", "flatten", "pinch", "rough", "mask"};
constexpr std::array<const char *, 4> falloffs{"smooth", "round", "sharp", "flat"};
template <typename Which, size_t count>
bool named(const std::array<const char *, count> &names, const QString &name, Which *which) {
    for (size_t i = 0; i < count; ++i)
        if (name == QLatin1String(names[i])) {
            *which = Which(i);
            return true;
        }
    return false;
}
template <size_t count>
QStringList listOf(const std::array<const char *, count> &names) {
    QStringList list;
    for (const char *name : names)
        list << name;
    return list;
}
} // namespace

QString brushName(Brush brush) { return brushes[size_t(brush)]; }
bool brushFromName(const QString &name, Brush *brush) { return named(brushes, name, brush); }
QStringList brushNames() { return listOf(brushes); }
QString falloffName(Falloff falloff) { return falloffs[size_t(falloff)]; }
bool falloffFromName(const QString &name, Falloff *falloff) { return named(falloffs, name, falloff); }
QStringList falloffNames() { return listOf(falloffs); }
bool movesByLength(Brush brush) { return brush == Brush::Draw || brush == Brush::Inflate || brush == Brush::Crease || brush == Brush::Rough; }

// The line of a stroke, or of one of its mirror images.
struct Sculptor::Path {
    std::vector<V> at, normal;
    // How far over the line the plane to flatten to lies.
    std::vector<float> lift;
    V move;
    struct Near {
        float distance = inf;
        V at, normal;
        float lift = 0;
    };
    float awaySquaredFrom(const V &low, const V &high) const {
        // Of the pieces' own boxes: near enough to pass a leaf by.
        float least = inf;
        for (size_t i = 0; i < std::max<size_t>(1, at.size() - 1); ++i) {
            const V &p = at[i], &q = at[std::min(i + 1, at.size() - 1)];
            float sum = 0;
            for (int k = 0; k < 3; ++k) {
                const float away = std::max({0.0f, low[k] - std::max(p[k], q[k]), std::min(p[k], q[k]) - high[k]});
                sum += away * away;
            }
            least = std::min(least, sum);
        }
        return least;
    }
    Near near(const V &p) const {
        Near best;
        float least = inf;
        size_t piece = 0;
        float share = 0;
        for (size_t i = 0; i < std::max<size_t>(1, at.size() - 1); ++i) {
            const V along = at[std::min(i + 1, at.size() - 1)] - at[i];
            const float t = std::clamp(dot(p - at[i], along) / std::max(along.lengthSquared(), 1e-30f), 0.0f, 1.0f);
            const float away = (at[i] + along * t - p).lengthSquared();
            if (away < least)
                least = away, piece = i, share = t;
        }
        const size_t other = std::min(piece + 1, at.size() - 1);
        best.distance = std::sqrt(least);
        best.at = at[piece] + (at[other] - at[piece]) * share;
        if (!normal.empty())
            best.normal = unitVector(normal[piece] * (1 - share) + normal[other] * share);
        if (!lift.empty())
            best.lift = lift[piece] * (1 - share) + lift[other] * share;
        return best;
    }
};

Sculptor::Sculptor(const PolyMesh &mesh, bool inward) : m_mesh(mesh), m_around(vertexFaces(mesh)), m_facing(inward ? -1 : 1) {
    const int faces = int(m_mesh.faces.size());
    const PolyMesh &read = m_mesh;
    m_order.resize(size_t(faces));
    std::iota(m_order.begin(), m_order.end(), 0);
    std::vector<V> middles(static_cast<size_t>(faces));
    inRuns(faces, 20000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype f = begin; f < end; ++f)
            middles[size_t(f)] = faceCenter(read, int(f));
    });
    // Halving always comes to the same tree, so every node's place in the list
    // is known before it is made and the halves can be sorted side by side.
    m_nodes.resize(faces ? size_t(nodesFor(faces)) : 0);
    if (faces)
        build(0, 0, faces, middles, mostRuns());
    m_leafOf.resize(size_t(faces));
    for (size_t n = 0; n < m_nodes.size(); ++n)
        if (m_nodes[n].count) {
            m_nodes[n].leaf = int(m_leaves.size());
            for (int i = m_nodes[n].first; i < m_nodes[n].first + m_nodes[n].count; ++i)
                m_leafOf[size_t(m_order[size_t(i)])] = int(m_leaves.size());
            m_leaves.push_back(int(n));
        }
    m_local.assign(size_t(m_mesh.vertices.size()), -1);
    m_points.reserve(size_t(m_mesh.vertices.size()));
    m_firstPoint.push_back(0);
    for (int n : m_leaves) {
        for (int i = m_nodes[size_t(n)].first; i < m_nodes[size_t(n)].first + m_nodes[size_t(n)].count; ++i)
            for (int vertex : read.faces.at(m_order[size_t(i)]))
                if (m_local[size_t(vertex)] < 0) {
                    m_local[size_t(vertex)] = 0;
                    m_points.push_back(vertex);
                }
        m_firstPoint.push_back(int(m_points.size()));
    }
    std::fill(m_local.begin(), m_local.end(), -1);
    inRuns(qsizetype(m_leaves.size()), 64, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype l = begin; l < end; ++l)
            enclose(&m_nodes[size_t(m_leaves[size_t(l)])]);
    });
    for (size_t n = m_nodes.size(); n-- > 0;)
        if (!m_nodes[n].count)
            enclose(&m_nodes[n]);
}

int Sculptor::nodesFor(int faces) { return faces <= leafSize ? 1 : 1 + nodesFor(faces / 2) + nodesFor(faces - faces / 2); }

void Sculptor::build(int node, int first, int last, const std::vector<QVector3D> &middles, int threads) {
    Node &made = m_nodes[size_t(node)];
    if (last - first <= leafSize) {
        made.first = first;
        made.count = last - first;
        return;
    }
    V low(inf, inf, inf), high(-inf, -inf, -inf);
    for (int i = first; i < last; ++i)
        take(&low, &high, middles[size_t(m_order[size_t(i)])]);
    const V size = high - low;
    const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
    const int middle = first + (last - first) / 2;
    // By number where two are as far along, so that the order is one and the same.
    std::nth_element(m_order.begin() + first, m_order.begin() + middle, m_order.begin() + last, [&](int a, int b) {
        const float p = middles[size_t(a)][axis], q = middles[size_t(b)][axis];
        return p != q ? p < q : a < b;
    });
    made.next = node + 1 + nodesFor(middle - first);
    const int next = made.next;
    if (threads > 1 && last - first > 20000) {
        std::thread other([&] { build(next, middle, last, middles, threads / 2); });
        build(node + 1, first, middle, middles, threads - threads / 2);
        other.join();
    } else {
        build(node + 1, first, middle, middles, 1);
        build(next, middle, last, middles, 1);
    }
}

void Sculptor::enclose(Node *node) const {
    node->low = V(inf, inf, inf);
    node->high = V(-inf, -inf, -inf);
    if (node->count) {
        for (int i = node->first; i < node->first + node->count; ++i)
            for (int vertex : m_mesh.faces.at(m_order[size_t(i)]))
                take(&node->low, &node->high, m_mesh.vertices.at(vertex));
        return;
    }
    for (const Node *child : {static_cast<const Node *>(node) + 1, m_nodes.data() + node->next}) {
        take(&node->low, &node->high, child->low);
        take(&node->low, &node->high, child->high);
    }
}

void Sculptor::refit(const std::vector<int> &moved) {
    std::vector<char> stale(m_leaves.size());
    for (int vertex : moved)
        for (const auto &corner : m_around->at(vertex))
            stale[size_t(m_leafOf[size_t(corner.face)])] = 1;
    std::vector<int> list;
    for (size_t l = 0; l < stale.size(); ++l)
        if (stale[l])
            list.push_back(m_leaves[l]);
    inRuns(qsizetype(list.size()), 16, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i)
            enclose(&m_nodes[size_t(list[size_t(i)])]);
    });
    for (size_t n = m_nodes.size(); n-- > 0;)
        if (!m_nodes[n].count)
            enclose(&m_nodes[n]);
}

// As long as twice its area.
QVector3D Sculptor::faceWay(int f) const {
    const Face face = m_mesh.faces.at(f);
    const V &from = m_mesh.vertices.at(face[0]);
    V sum;
    for (int i = 2; i < face.size(); ++i)
        sum += cross(m_mesh.vertices.at(face[i - 1]) - from, m_mesh.vertices.at(face[i]) - from);
    return sum * m_facing;
}

QVector3D Sculptor::normalAt(int vertex) const {
    V sum;
    for (const auto &corner : m_around->at(vertex))
        sum += faceWay(corner.face);
    return unitVector(sum);
}

float Sculptor::spacingAt(int f) const {
    const Face face = m_mesh.faces.at(f);
    float sum = 0;
    for (int i = 0; i < face.size(); ++i)
        sum += (m_mesh.vertices.at(face[i]) - m_mesh.vertices.at(face[(i + 1) % face.size()])).length();
    return sum / float(face.size());
}

Sculptor::Hit Sculptor::first(const QVector3D &from, const QVector3D &way) const {
    Hit hit;
    float least = inf;
    if (m_nodes.empty())
        return hit;
    const auto enters = [&](const Node &box) {
        float near = 0, far = least;
        for (int i = 0; i < 3; ++i) {
            const float over = std::abs(way[i]) > 1e-20f ? 1 / way[i] : 1e20f;
            const float a = (box.low[i] - from[i]) * over, b = (box.high[i] - from[i]) * over;
            near = std::max(near, std::min(a, b));
            far = std::min(far, std::max(a, b));
        }
        return near <= far * (1 + 4e-6f) + 1e-9f;
    };
    std::array<int, mostLevels> stack;
    int waiting = 0;
    stack[size_t(waiting++)] = 0;
    while (waiting) {
        const int at = stack[size_t(--waiting)];
        const Node &node = m_nodes[size_t(at)];
        if (!enters(node))
            continue;
        if (!node.count) {
            stack[size_t(waiting++)] = node.next;
            stack[size_t(waiting++)] = at + 1;
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i) {
            const int face = m_order[size_t(i)];
            eachTriangle(m_mesh, face, [&](const V &a, const V &b, const V &c) {
                if (const float away = rayMeets(from, way, a, b, c); away >= 0 && away < least)
                    least = away, hit.face = face;
            });
        }
    }
    if (hit.hits()) {
        hit.distance = least;
        hit.at = from + way * least;
        hit.normal = unitVector(faceWay(hit.face));
    }
    return hit;
}

Sculptor::Hit Sculptor::nearest(const QVector3D &point) const {
    Hit hit;
    float least = inf;
    if (m_nodes.empty())
        return hit;
    std::array<int, mostLevels> stack;
    int waiting = 0;
    stack[size_t(waiting++)] = 0;
    while (waiting) {
        const int at = stack[size_t(--waiting)];
        const Node &node = m_nodes[size_t(at)];
        if (awaySquared(node.low, node.high, point) >= least)
            continue;
        if (!node.count) {
            const Node &a = m_nodes[size_t(at) + 1], &b = m_nodes[size_t(node.next)];
            const bool second = awaySquared(b.low, b.high, point) < awaySquared(a.low, a.high, point);
            stack[size_t(waiting++)] = second ? at + 1 : node.next;
            stack[size_t(waiting++)] = second ? node.next : at + 1;
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i) {
            const int face = m_order[size_t(i)];
            eachTriangle(m_mesh, face, [&](const V &a, const V &b, const V &c) {
                const V on = nearestOn(a, b, c, point);
                if (const float away = (on - point).lengthSquared(); away < least)
                    least = away, hit.face = face, hit.at = on;
            });
        }
    }
    if (hit.hits()) {
        hit.distance = std::sqrt(least);
        hit.normal = unitVector(faceWay(hit.face));
    }
    return hit;
}

QVector<QVector3D> lineThrough(const QVector<QVector3D> &points, float step) {
    QVector<QVector3D> line;
    const qsizetype last = points.size() - 1;
    for (qsizetype i = 0; i < last; ++i) {
        // Each piece is bent by the points on both sides of it.
        const V b = points[i], c = points[i + 1], a = i ? points[i - 1] : b * 2 - c, d = i + 2 <= last ? points[i + 2] : c * 2 - b;
        const int steps = std::clamp(int(std::ceil((c - b).length() / std::max(step, 1e-6f))), 1, 400);
        for (int s = 0; s < steps; ++s) {
            const float t = float(s) / float(steps);
            line << (b * 2 + (c - a) * t + (a * 2 - b * 5 + c * 4 - d) * (t * t) + (b * 3 - a - c * 3 + d) * (t * t * t)) * 0.5f;
        }
    }
    if (last >= 0)
        line << points[last];
    return line;
}

QVector<QVector3D> Sculptor::along(const QVector<QVector3D> &points, float radius) const {
    QVector<QVector3D> line = lineThrough(points, radius * 0.25f);
    for (QVector3D &point : line)
        if (const Hit hit = nearest(point); hit.hits())
            point = hit.at;
    return line;
}

Sculptor::Result Sculptor::apply(const Stroke &stroke) {
    Result result;
    const float radius = stroke.radius;
    if (!(radius > 0) || !std::isfinite(radius) || !std::isfinite(stroke.amount)) {
        result.error = "a stroke needs a radius above 0";
        return result;
    }
    if (stroke.everywhere && (stroke.brush == Brush::Draw || stroke.brush == Brush::Crease || stroke.brush == Brush::Flatten || stroke.brush == Brush::Pinch || stroke.brush == Brush::Grab)) {
        result.error = QString("%1 needs a place: only inflate, smooth, rough and mask go over all of it").arg(brushName(stroke.brush));
        return result;
    }
    if (!stroke.everywhere && stroke.points.isEmpty()) {
        result.error = "a stroke needs at least one point";
        return result;
    }

    // The line and its mirror images.
    std::vector<Path> paths;
    if (!stroke.everywhere)
        for (int image = 0; image < 8; ++image) {
            if (image & ~stroke.mirror)
                continue;
            const V turn(image & 1 ? -1 : 1, image & 2 ? -1 : 1, image & 4 ? -1 : 1);
            Path path;
            for (const V &point : stroke.points)
                path.at.push_back(stroke.centre + (point - stroke.centre) * turn);
            path.move = stroke.move * turn;
            paths.push_back(path);
        }

    // The leaves within reach, and then their points, in the leaves' order.
    std::vector<int> leaves;
    for (size_t l = 0; l < m_leaves.size(); ++l) {
        const Node &node = m_nodes[size_t(m_leaves[l])];
        bool within = stroke.everywhere;
        for (size_t p = 0; p < paths.size() && !within; ++p)
            within = paths[p].awaySquaredFrom(node.low, node.high) < radius * radius;
        if (within)
            leaves.push_back(int(l));
    }
    const PolyMesh &mesh = m_mesh;
    std::vector<std::vector<int>> found(static_cast<size_t>(mostRuns()));
    inRuns(qsizetype(leaves.size()), 8, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype l = begin; l < end; ++l)
            for (int i = m_firstPoint[size_t(leaves[size_t(l)])]; i < m_firstPoint[size_t(leaves[size_t(l)]) + 1]; ++i) {
                const int vertex = m_points[size_t(i)];
                bool within = stroke.everywhere;
                for (size_t p = 0; p < paths.size() && !within; ++p)
                    within = paths[p].near(mesh.vertices.at(vertex)).distance < radius;
                if (within)
                    found[size_t(run)].push_back(vertex);
            }
    });
    std::vector<int> reached;
    for (const std::vector<int> &some : found)
        reached.insert(reached.end(), some.begin(), some.end());
    const qsizetype count = qsizetype(reached.size());
    if (!count)
        return result;
    std::vector<V> normals(static_cast<size_t>(count));
    inRuns(count, 2000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i)
            normals[size_t(i)] = normalAt(reached[size_t(i)]);
    });

    // Which way the surface faces on the whole at each step of the line, and
    // for flattening the middle of what is there: of what faces as the surface
    // does right at the line, so that the back of a thin thing has no say.
    const bool flatten = stroke.brush == Brush::Flatten;
    for (Path &path : paths) {
        path.normal.assign(path.at.size(), V());
        std::vector<V> middles = path.at;
        inRuns(qsizetype(path.at.size()), count > 4000 ? 1 : 1000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype s = begin; s < end; ++s) {
                const V at = path.at[size_t(s)], facing = nearest(at).normal;
                const float reach = flatten ? radius : radius * 0.6f;
                V way = facing * 1e-6f, middle;
                float sum = 0;
                for (qsizetype i = 0; i < count; ++i) {
                    const V &p = mesh.vertices.at(reached[size_t(i)]);
                    const float away = (p - at).lengthSquared();
                    if (away >= reach * reach || dot(normals[size_t(i)], facing) <= 0)
                        continue;
                    const float weight = left(Falloff::Smooth, std::sqrt(away) / reach);
                    way += normals[size_t(i)] * weight;
                    middle += p * weight;
                    sum += weight;
                }
                path.normal[size_t(s)] = unitVector(way);
                if (flatten && sum > 0)
                    middles[size_t(s)] = middle / sum;
            }
        });
        // Flattening goes by the planes; the line itself is what the distance
        // is from, so the middle is said as how far the plane is along its way.
        path.lift.resize(path.at.size());
        for (size_t s = 0; s < path.at.size(); ++s)
            path.lift[s] = dot(middles[s] - path.at[s], path.normal[s]);
    }

    // A sharp tip narrower than the faces would be met by some points and missed
    // by the next, a saw instead of a line: it is blunted by as much as they
    // are apart.
    float blunt = 0;
    if (stroke.falloff == Falloff::Sharp && !stroke.everywhere)
        blunt = std::min(spacingAt(nearest(stroke.points[0]).face) / radius, 0.5f);
    const float tip = left(stroke.falloff, blunt);

    const float *mask = m_mask.isEmpty() ? nullptr : m_mask.constData();
    std::vector<float> weights(static_cast<size_t>(count));
    std::vector<V> moved(static_cast<size_t>(count));
    inRuns(count, 1000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const int vertex = reached[size_t(i)];
            const V p = mesh.vertices.at(vertex), &normal = normals[size_t(i)];
            const float loose = mask && stroke.brush != Brush::Mask ? 1 - mask[vertex] : 1;
            V sum;
            float whole = 0, most = 0;
            if (stroke.everywhere) {
                most = whole = 1;
                if (stroke.brush == Brush::Inflate)
                    sum = normal * stroke.amount;
                else if (stroke.brush == Brush::Rough)
                    sum = normal * (stroke.amount * roughness(p / radius));
            }
            // Where two mirror images meet each has its share, so that what is
            // drawn on the middle is neither doubled nor creased there.
            for (const Path &path : paths) {
                const Path::Near near = path.near(p);
                float weight = blunt > 0 ? left(stroke.falloff, std::hypot(near.distance / radius, blunt)) / tip : left(stroke.falloff, near.distance / radius);
                // Not through to the far side of a thin thing.
                if (stroke.brush != Brush::Grab)
                    weight *= ramp(dot(normal, near.normal), -0.35f, 0.05f);
                if (weight <= 0)
                    continue;
                V way;
                const V in = near.at - p, across = in - near.normal * dot(in, near.normal);
                switch (stroke.brush) {
                case Brush::Draw: way = near.normal * stroke.amount; break;
                case Brush::Inflate: way = normal * stroke.amount; break;
                case Brush::Crease: way = near.normal * stroke.amount + across * 0.4f; break;
                case Brush::Grab: way = path.move; break;
                case Brush::Flatten: way = near.normal * ((dot(in, near.normal) + near.lift) * std::clamp(stroke.amount, 0.0f, 1.0f)); break;
                case Brush::Pinch: way = across * (0.8f * std::clamp(stroke.amount, -1.0f, 1.0f)); break;
                case Brush::Rough: way = normal * (stroke.amount * roughness(p / (radius * 0.4f))); break;
                case Brush::Smooth:
                case Brush::Mask: break;
                }
                sum += way * weight;
                whole += weight;
                most = std::max(most, weight);
            }
            weights[size_t(i)] = most * loose;
            moved[size_t(i)] = whole > 0 ? p + sum * (most * loose / whole) : p;
        }
    });
    if (stroke.brush == Brush::Mask) {
        if (m_mask.isEmpty())
            m_mask.fill(0, m_mesh.vertices.size());
        for (qsizetype i = 0; i < count; ++i) {
            float &held = m_mask[reached[size_t(i)]];
            held = std::clamp(held + weights[size_t(i)] * stroke.amount, 0.0f, 1.0f);
            result.points += weights[size_t(i)] > 0;
        }
        return result;
    }
    if (stroke.brush == Brush::Smooth)
        smooth(reached, weights, stroke, &moved);

    V *vertices = m_mesh.vertices.data();
    std::vector<int> changed;
    for (qsizetype i = 0; i < count; ++i) {
        V &vertex = vertices[reached[size_t(i)]];
        result.points += weights[size_t(i)] > 0;
        if (vertex == moved[size_t(i)])
            continue;
        vertex = moved[size_t(i)];
        changed.push_back(reached[size_t(i)]);
    }
    refit(changed);
    return result;
}

// Each point goes part of the way to the middle of its neighbours, over and
// over: as often as it takes to even out what is smaller than the brush,
// which on a fine mesh is many times.
void Sculptor::smooth(const std::vector<int> &reached, const std::vector<float> &weights, const Stroke &stroke, std::vector<QVector3D> *moved) {
    const qsizetype count = qsizetype(reached.size());
    const V *vertices = m_mesh.vertices.constData();
    for (qsizetype i = 0; i < count; ++i)
        m_local[size_t(reached[size_t(i)])] = int(i);
    // Neighbours, those in the stroke by their place in it and the others,
    // which stay still, by their number below -1.
    std::vector<std::vector<int>> found(static_cast<size_t>(mostRuns()));
    std::vector<int> firstOf(static_cast<size_t>(count) + 1);
    // Added up as whole millionths of the radius, which come to the same in any
    // order: how many threads there are mustn't change how often it is smoothed.
    std::vector<qint64> lengths(static_cast<size_t>(mostRuns()));
    const int runs = inRuns(count, 1000, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<int> &all = found[size_t(run)];
        std::vector<int> around;
        for (qsizetype i = begin; i < end; ++i) {
            const int vertex = reached[size_t(i)];
            around.clear();
            for (const auto &corner : m_around->at(vertex)) {
                const Face face = m_mesh.faces.at(corner.face);
                around.push_back(face[(corner.corner + 1) % face.size()]);
                around.push_back(face[(corner.corner + face.size() - 1) % face.size()]);
            }
            std::sort(around.begin(), around.end());
            // An open border goes by its own two neighbours alone, or it would
            // shrink away from where it is.
            bool border = false;
            for (size_t k = 0; k < around.size(); ++k)
                border |= std::count(around.begin(), around.end(), around[k]) == 1;
            // And a corner of it stays, or a square would become round.
            V turn(1, 0, 0), other = turn;
            if (border) {
                int ends = 0;
                for (int neighbour : around)
                    if (std::count(around.begin(), around.end(), neighbour) == 1)
                        (ends++ ? other : turn) = unitVector(vertices[neighbour] - vertices[vertex]);
            }
            const bool corner = border && dot(turn, other) > -0.5f;
            const size_t before = all.size();
            for (size_t k = 0; k < around.size() && !corner; ++k) {
                if (k && around[k] == around[k - 1])
                    continue;
                if (border && std::count(around.begin(), around.end(), around[k]) != 1)
                    continue;
                lengths[size_t(run)] += qint64(std::min((vertices[around[k]] - vertices[vertex]).length() / stroke.radius, 1e5f) * 1e6f);
                const int local = m_local[size_t(around[k])];
                all.push_back(local >= 0 ? local : -1 - around[k]);
            }
            firstOf[size_t(i) + 1] = int(all.size() - before);
        }
    });
    std::vector<int> neighbours;
    qint64 length = 0;
    for (const std::vector<int> &some : found)
        neighbours.insert(neighbours.end(), some.begin(), some.end());
    for (int run = 0; run < runs; ++run)
        length += lengths[size_t(run)];
    for (qsizetype i = 0; i < count; ++i) {
        firstOf[size_t(i) + 1] += firstOf[size_t(i)];
        m_local[size_t(reached[size_t(i)])] = -1;
    }
    if (neighbours.empty())
        return;
    const double spacing = std::max(double(length) / 1e6 / double(neighbours.size()), 1e-5); // In radii.
    const float amount = std::clamp(stroke.amount, 0.0f, 1.0f), wide = float(0.3 / spacing);
    const int passes = std::clamp(int(std::lround(4 * amount * wide * wide)), int(std::ceil(4 * amount)), 300);
    std::vector<V> now(static_cast<size_t>(count)), next(static_cast<size_t>(count));
    for (qsizetype i = 0; i < count; ++i)
        now[size_t(i)] = vertices[reached[size_t(i)]];
    for (int pass = 0; pass < passes; ++pass) {
        inRuns(count, 4000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                V sum;
                const int first = firstOf[size_t(i)], last = firstOf[size_t(i) + 1];
                for (int k = first; k < last; ++k) {
                    const int neighbour = neighbours[size_t(k)];
                    sum += neighbour >= 0 ? now[size_t(neighbour)] : vertices[-1 - neighbour];
                }
                next[size_t(i)] = last > first ? now[size_t(i)] + (sum / float(last - first) - now[size_t(i)]) * (0.5f * weights[size_t(i)]) : now[size_t(i)];
            }
        });
        now.swap(next);
    }
    *moved = now;
}
