#include "sculpt.h"

#include <QStringList>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <iterator>
#include <numeric>
#include <utility>

#include "keptthreads.h"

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

float usualAmount(Brush brush, float radius) {
    switch (brush) {
    case Brush::Draw:
    case Brush::Inflate:
    case Brush::Rough: return radius / 4;
    case Brush::Crease: return -radius / 4;
    case Brush::Smooth:
    case Brush::Pinch: return 0.5f;
    default: return 1;
    }
}
Falloff usualFalloff(Brush brush) { return brush == Brush::Crease ? Falloff::Sharp : Falloff::Smooth; }

// The line of a stroke, or of one of its mirror images.
struct Sculptor::Path {
    std::vector<V> at, normal;
    // How far over the line the plane to flatten to lies.
    std::vector<float> lift;
    std::vector<float> pressure;
    V turn; // What makes this image of what was drawn.
    V move;
    struct Near {
        float distance = inf;
        V at, normal;
        float lift = 0, pressure = 1;
    };
    size_t pieces() const { return std::max<size_t>(1, at.size() - 1); }
    float awaySquaredFrom(const V &low, const V &high, size_t piece) const {
        // Of the piece's own box: near enough to pass a leaf by.
        const V &p = at[piece], &q = at[std::min(piece + 1, at.size() - 1)];
        float sum = 0;
        for (int k = 0; k < 3; ++k) {
            const float away = std::max({0.0f, low[k] - std::max(p[k], q[k]), std::min(p[k], q[k]) - high[k]});
            sum += away * away;
        }
        return sum;
    }
    // The nearest of these pieces, which are all that come within reach.
    Near near(const V &p, const std::vector<int> &some) const {
        Near best;
        float least = inf;
        size_t piece = 0;
        float share = 0;
        for (int i : some) {
            const V along = at[std::min(size_t(i) + 1, at.size() - 1)] - at[size_t(i)];
            const float t = std::clamp(dot(p - at[size_t(i)], along) / std::max(along.lengthSquared(), 1e-30f), 0.0f, 1.0f);
            const float away = (at[size_t(i)] + along * t - p).lengthSquared();
            if (away < least)
                least = away, piece = size_t(i), share = t;
        }
        if (least == inf)
            return best;
        const size_t other = std::min(piece + 1, at.size() - 1);
        best.distance = std::sqrt(least);
        best.at = at[piece] + (at[other] - at[piece]) * share;
        best.normal = unitVector(normal[piece] * (1 - share) + normal[other] * share);
        best.lift = lift[piece] * (1 - share) + lift[other] * share;
        if (!pressure.empty())
            best.pressure = pressure[piece] * (1 - share) + pressure[other] * share;
        return best;
    }
};

Sculptor::~Sculptor() = default;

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
    m_normals.resize(size_t(m_mesh.vertices.size()));
    m_wokenAt.assign(m_leaves.size(), 0);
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
    ++m_state;
    std::vector<char> stale(m_leaves.size());
    for (int vertex : moved)
        for (const auto &corner : m_around->at(vertex))
            stale[size_t(m_leafOf[size_t(corner.face)])] = 1;
    std::vector<int> list;
    for (size_t l = 0; l < stale.size(); ++l)
        if (stale[l])
            list.push_back(m_leaves[l]);
    inKeptRuns(qsizetype(list.size()), 16, [&](qsizetype begin, qsizetype end, int) {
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

Sculptor::Hit Sculptor::nearest(const QVector3D &point) const { return nearestWithin(point, inf); }

Sculptor::Hit Sculptor::nearest(const QVector3D &point, const Hit &neighbour) const {
    if (neighbour.hits()) {
        // A little over, so that one just as far off is still found.
        const float least = (neighbour.at - point).lengthSquared() * 1.01f;
        if (const Hit hit = nearestWithin(point, least); hit.hits())
            return hit;
    }
    return nearest(point);
}

// The nearest whose distance squared is under this.
Sculptor::Hit Sculptor::nearestWithin(const QVector3D &point, float least) const {
    Hit hit;
    if (m_nodes.empty())
        return hit;
    const V *vertices = m_mesh.vertices.constData();
    // What is found on a triangle may by rounding lie this far outside its box.
    float hair = 0;
    for (int i = 0; i < 3; ++i)
        hair = std::max({hair, std::abs(point[i]), std::abs(m_nodes[0].low[i]), std::abs(m_nodes[0].high[i])});
    const V off = V(1, 1, 1) * (hair * 1e-6f);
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
            // Most of a leaf's faces are out of the question by their boxes alone.
            V low(inf, inf, inf), high(-inf, -inf, -inf);
            for (int vertex : m_mesh.faces.at(face))
                take(&low, &high, vertices[vertex]);
            if (awaySquared(low - off, high + off, point) >= least)
                continue;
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

namespace {
int stepsBetween(const V &a, const V &b, float step) { return std::clamp(int(std::ceil((b - a).length() / std::max(step, 1e-6f))), 1, 400); }
} // namespace

QVector<QVector3D> lineThrough(const QVector<QVector3D> &points, float step) {
    QVector<QVector3D> line;
    const qsizetype last = points.size() - 1;
    for (qsizetype i = 0; i < last; ++i) {
        // Each piece is bent by the points on both sides of it.
        const V b = points[i], c = points[i + 1], a = i ? points[i - 1] : b * 2 - c, d = i + 2 <= last ? points[i + 2] : c * 2 - b;
        const int steps = stepsBetween(b, c, step);
        for (int s = 0; s < steps; ++s) {
            const float t = float(s) / float(steps);
            line << (b * 2 + (c - a) * t + (a * 2 - b * 5 + c * 4 - d) * (t * t) + (b * 3 - a - c * 3 + d) * (t * t * t)) * 0.5f;
        }
    }
    if (last >= 0)
        line << points[last];
    return line;
}

QVector<float> pressuresThrough(const QVector<QVector3D> &points, const QVector<float> &pressure, float step) {
    QVector<float> line;
    if (pressure.size() != points.size())
        return line;
    for (qsizetype i = 0; i + 1 < points.size(); ++i) {
        const int steps = stepsBetween(points[i], points[i + 1], step);
        for (int s = 0; s < steps; ++s)
            line << pressure[i] + (pressure[i + 1] - pressure[i]) * float(s) / float(steps);
    }
    if (!points.isEmpty())
        line << pressure.last();
    return line;
}

QVector<QVector3D> Sculptor::along(const QVector<QVector3D> &points, float radius) const {
    QVector<QVector3D> line = lineThrough(points, radius * 0.25f);
    for (QVector3D &point : line)
        if (const Hit hit = nearest(point); hit.hits())
            point = hit.at;
    return line;
}

QString Sculptor::troubleWith(const Stroke &stroke) const {
    if (!(stroke.radius > 0) || !std::isfinite(stroke.radius) || !std::isfinite(stroke.amount))
        return "a stroke needs a radius above 0";
    if (stroke.everywhere && (stroke.brush == Brush::Draw || stroke.brush == Brush::Crease || stroke.brush == Brush::Flatten || stroke.brush == Brush::Pinch || stroke.brush == Brush::Grab))
        return QString("%1 needs a place: only inflate, smooth, rough and mask go over all of it").arg(brushName(stroke.brush));
    if (!stroke.everywhere && stroke.points.isEmpty())
        return "a stroke needs at least one point";
    return {};
}

// The line and its mirror images.
std::vector<Sculptor::Path> Sculptor::pathsOf(const Stroke &stroke) const {
    std::vector<Path> paths;
    if (stroke.everywhere)
        return paths;
    for (int image = 0; image < 8; ++image) {
        if (image & ~stroke.mirror)
            continue;
        Path path;
        path.turn = V(image & 1 ? -1 : 1, image & 2 ? -1 : 1, image & 4 ? -1 : 1);
        for (const V &point : stroke.points)
            path.at.push_back(stroke.centre + (point - stroke.centre) * path.turn);
        if (stroke.pressure.size() == stroke.points.size())
            path.pressure.assign(stroke.pressure.cbegin(), stroke.pressure.cend());
        path.move = stroke.move * path.turn;
        paths.push_back(path);
    }
    return paths;
}

// The leaves within reach of the lines from one of their pieces on, in order.
std::vector<int> Sculptor::leavesNear(const std::vector<Path> &paths, float radius, size_t fromPiece) const {
    std::vector<char> near(m_leaves.size());
    std::array<int, mostLevels> stack;
    for (const Path &path : paths)
        for (size_t piece = fromPiece; !path.at.empty() && !m_nodes.empty() && piece < path.pieces(); ++piece) {
            int waiting = 0;
            stack[size_t(waiting++)] = 0;
            while (waiting) {
                const int at = stack[size_t(--waiting)];
                const Node &node = m_nodes[size_t(at)];
                if (path.awaySquaredFrom(node.low, node.high, piece) >= radius * radius)
                    continue;
                if (node.count) {
                    near[size_t(node.leaf)] = 1;
                } else {
                    stack[size_t(waiting++)] = node.next;
                    stack[size_t(waiting++)] = at + 1;
                }
            }
        }
    std::vector<int> leaves;
    for (size_t l = 0; l < near.size(); ++l)
        if (near[l])
            leaves.push_back(int(l));
    return leaves;
}

void Sculptor::wake(const std::vector<int> &leaves) {
    std::vector<int> asleep;
    for (int leaf : leaves)
        if (m_wokenAt[size_t(leaf)] != m_state)
            asleep.push_back(leaf);
    // A point is one leaf's alone, so no two threads write the same.
    inKeptRuns(qsizetype(asleep.size()), 12, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype l = begin; l < end; ++l) {
            const size_t leaf = size_t(asleep[size_t(l)]);
            for (int i = m_firstPoint[leaf]; i < m_firstPoint[leaf + 1]; ++i)
                m_normals[size_t(m_points[size_t(i)])] = normalAt(m_points[size_t(i)]);
            m_wokenAt[leaf] = m_state;
        }
    });
}

// Which way the surface faces on the whole at each step of the line from one
// on, and for flattening the middle of what is there: of what faces as the
// surface does right at the line, so that the back of a thin thing has no say.
// The leaves within the stroke's reach are awake.
void Sculptor::orient(Path *path, const Stroke &stroke, size_t from) const {
    const bool flatten = stroke.brush == Brush::Flatten;
    const float reach = flatten ? stroke.radius : stroke.radius * 0.6f;
    path->normal.resize(path->at.size());
    path->lift.resize(path->at.size());
    inKeptRuns(qsizetype(path->at.size() - from), 4, [&](qsizetype begin, qsizetype end, int) {
        std::array<int, mostLevels> stack;
        for (size_t s = from + size_t(begin); s < from + size_t(end); ++s) {
            const V at = path->at[s], facing = nearest(at).normal;
            V way = facing * 1e-6f, middle;
            float sum = 0;
            int waiting = 0;
            stack[size_t(waiting++)] = 0;
            while (waiting) {
                const int number = stack[size_t(--waiting)];
                const Node &node = m_nodes[size_t(number)];
                if (awaySquared(node.low, node.high, at) >= reach * reach)
                    continue;
                if (!node.count) {
                    stack[size_t(waiting++)] = node.next;
                    stack[size_t(waiting++)] = number + 1;
                    continue;
                }
                for (int i = m_firstPoint[size_t(node.leaf)]; i < m_firstPoint[size_t(node.leaf) + 1]; ++i) {
                    const int vertex = m_points[size_t(i)];
                    const V &p = m_mesh.vertices.at(vertex), &normal = m_normals[size_t(vertex)];
                    const float away = (p - at).lengthSquared();
                    if (away >= reach * reach || dot(normal, facing) <= 0)
                        continue;
                    const float weight = left(Falloff::Smooth, std::sqrt(away) / reach);
                    way += normal * weight;
                    middle += p * weight;
                    sum += weight;
                }
            }
            path->normal[s] = unitVector(way);
            // Flattening goes by the planes; the line itself is what the distance
            // is from, so the middle is said as how far the plane is along its way.
            path->lift[s] = flatten && sum > 0 ? dot(middle / sum - at, path->normal[s]) : 0;
        }
    });
}

// A sharp tip narrower than the faces would be met by some points and missed
// by the next, a saw instead of a line: it is blunted by as much as they
// are apart.
float Sculptor::bluntness(const Stroke &stroke) const {
    if (stroke.falloff != Falloff::Sharp || stroke.everywhere)
        return 0;
    return std::min(spacingAt(nearest(stroke.points[0]).face) / stroke.radius, 0.5f);
}

Sculptor::Pushed Sculptor::push(const Stroke &stroke, const std::vector<Path> &paths, const std::vector<int> &leaves, float blunt, const QVector3D *others) {
    const float radius = stroke.radius, tip = left(stroke.falloff, blunt);
    const float *mask = m_mask.isEmpty() || stroke.brush == Brush::Mask ? nullptr : m_mask.constData();
    std::vector<Pushed> found(static_cast<size_t>(mostRuns()));
    inKeptRuns(qsizetype(leaves.size()), 6, [&](qsizetype begin, qsizetype end, int run) {
        Pushed &pushed = found[size_t(run)];
        std::vector<std::vector<int>> pieces(paths.size());
        for (qsizetype l = begin; l < end; ++l) {
            const size_t leaf = size_t(leaves[size_t(l)]);
            const Node &node = m_nodes[size_t(m_leaves[leaf])];
            // A long line has only a few pieces near any one leaf.
            for (size_t p = 0; p < paths.size(); ++p) {
                pieces[p].clear();
                for (size_t piece = 0; piece < paths[p].pieces(); ++piece)
                    if (paths[p].awaySquaredFrom(node.low, node.high, piece) < radius * radius)
                        pieces[p].push_back(int(piece));
            }
            for (int i = m_firstPoint[leaf]; i < m_firstPoint[leaf + 1]; ++i) {
                const int vertex = m_points[size_t(i)];
                const V p = m_mesh.vertices.at(vertex), &normal = m_normals[size_t(vertex)];
                const float loose = mask ? 1 - mask[vertex] : 1;
                V sum;
                float whole = 0, most = 0;
                bool within = stroke.everywhere;
                if (stroke.everywhere) {
                    most = whole = 1;
                    if (stroke.brush == Brush::Inflate)
                        sum = normal * stroke.amount;
                    else if (stroke.brush == Brush::Rough)
                        sum = normal * (stroke.amount * roughness(p / radius));
                }
                // Where two mirror images meet each has its share, so that what is
                // drawn on the middle is neither doubled nor creased there.
                for (size_t image = 0; image < paths.size(); ++image) {
                    const Path &path = paths[image];
                    const Path::Near near = path.near(p, pieces[image]);
                    if (near.distance >= radius)
                        continue;
                    within = true;
                    float weight = blunt > 0 ? left(stroke.falloff, std::hypot(near.distance / radius, blunt)) / tip : left(stroke.falloff, near.distance / radius);
                    weight *= near.pressure;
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
                if (!within)
                    continue;
                pushed.points.push_back(vertex);
                pushed.weights.push_back(most * loose);
                pushed.moved.push_back(whole > 0 ? p + sum * (most * loose / whole) : p);
            }
        }
    });
    Pushed all = std::move(found[0]);
    for (size_t run = 1; run < found.size(); ++run) {
        all.points.insert(all.points.end(), found[run].points.begin(), found[run].points.end());
        all.weights.insert(all.weights.end(), found[run].weights.begin(), found[run].weights.end());
        all.moved.insert(all.moved.end(), found[run].moved.begin(), found[run].moved.end());
    }
    if (stroke.brush == Brush::Smooth)
        smooth(all.points, all.weights, stroke, others, &all.moved);
    return all;
}

Sculptor::Result Sculptor::apply(const Stroke &stroke) {
    Result result;
    result.error = troubleWith(stroke);
    if (!result.ok())
        return result;
    std::vector<Path> paths = pathsOf(stroke);
    std::vector<int> leaves;
    if (stroke.everywhere) {
        leaves.resize(m_leaves.size());
        std::iota(leaves.begin(), leaves.end(), 0);
    } else {
        leaves = leavesNear(paths, stroke.radius, 0);
    }
    if (leaves.empty())
        return result;
    wake(leaves);
    for (Path &path : paths)
        orient(&path, stroke, 0);
    const Pushed pushed = push(stroke, paths, leaves, bluntness(stroke), m_mesh.vertices.constData());
    result.points = std::count_if(pushed.weights.begin(), pushed.weights.end(), [](float weight) { return weight > 0; });
    if (stroke.brush == Brush::Mask) {
        if (pushed.points.empty())
            return result;
        if (m_mask.isEmpty())
            m_mask.fill(0, m_mesh.vertices.size());
        float *held = m_mask.data();
        for (size_t i = 0; i < pushed.points.size(); ++i)
            held[pushed.points[i]] = std::clamp(held[pushed.points[i]] + pushed.weights[i] * stroke.amount, 0.0f, 1.0f);
        return result;
    }
    V *vertices = m_mesh.vertices.data();
    std::vector<int> changed;
    for (size_t i = 0; i < pushed.points.size(); ++i) {
        V &vertex = vertices[pushed.points[i]];
        if (vertex == pushed.moved[i])
            continue;
        vertex = pushed.moved[i];
        changed.push_back(pushed.points[i]);
    }
    refit(changed);
    if (!m_drawing)
        m_shown.clear(); // Another stroke's, and out of date.
    return result;
}

void Sculptor::begin(const Stroke &stroke) {
    if (m_drawing)
        abandon();
    m_drawing = true;
    m_stroke = stroke;
    m_stroke.everywhere = false;
    m_stroke.points.clear();
    m_stroke.pressure.clear();
    m_unlaid.clear();
    m_paths = pathsOf(m_stroke);
    ready();
    m_shownMask = m_mask;
}

void Sculptor::ready() {
    m_isTouched.resize(size_t(m_mesh.vertices.size()));
    // Each kept from the last stroke, as it is again what the mesh has.
    if (m_shown.size() != m_mesh.vertices.size())
        m_shown = m_mesh.vertices;
    m_shown.detach();
}

std::vector<int> Sculptor::extend(const QVector<QVector3D> &places, const QVector<float> &pressure, const QVector3D &move) {
    std::vector<int> changed;
    if (!m_drawing || places.isEmpty() || m_nodes.empty() || !(m_stroke.radius > 0))
        return changed;
    // The line is as it was up to where it changes, which is near its end: a new
    // place bends the last piece before it, and none further back.
    const float step = m_stroke.radius * 0.25f;
    const QVector<V> unlaid = lineThrough(places, step);
    QVector<float> pressed = pressuresThrough(places, pressure, step);
    if (pressed.isEmpty() && !m_stroke.pressure.isEmpty())
        pressed.fill(1, unlaid.size());
    qsizetype same = 0;
    if (pressed.isEmpty() == m_stroke.pressure.isEmpty())
        while (same < std::min(unlaid.size(), m_unlaid.size()) && unlaid[same] == m_unlaid[same]
               && (pressed.isEmpty() || pressed[same] == m_stroke.pressure[same]))
            ++same;
    const bool moves = m_stroke.brush == Brush::Grab && move != m_stroke.move;
    if (same == unlaid.size() && same == m_unlaid.size() && !moves)
        return changed;
    const size_t firstPiece = same && !moves ? size_t(same) - 1 : 0;
    std::vector<int> leaves = leavesNear(m_paths, m_stroke.radius, firstPiece);
    m_stroke.points.resize(same);
    for (qsizetype i = same; i < unlaid.size(); ++i) {
        const Hit hit = nearest(unlaid[i]);
        m_stroke.points << (hit.hits() ? hit.at : unlaid[i]);
    }
    if (!same)
        m_blunt = bluntness(m_stroke);
    m_stroke.pressure = pressed;
    m_stroke.move = move;
    m_unlaid = unlaid;
    std::vector<Path> paths = pathsOf(m_stroke);
    const std::vector<int> now = leavesNear(paths, m_stroke.radius, firstPiece);
    std::vector<int> all;
    std::set_union(leaves.begin(), leaves.end(), now.begin(), now.end(), std::back_inserter(all));
    wake(all);
    for (size_t p = 0; p < paths.size(); ++p) {
        paths[p].normal.assign(m_paths[p].normal.begin(), m_paths[p].normal.begin() + same);
        paths[p].lift.assign(m_paths[p].lift.begin(), m_paths[p].lift.begin() + same);
        orient(&paths[p], m_stroke, size_t(same));
    }
    m_paths = std::move(paths);

    // All the points of those leaves: one the line has left goes back.
    const bool masks = m_stroke.brush == Brush::Mask;
    if (masks && m_shownMask.isEmpty())
        m_shownMask.fill(0, m_mesh.vertices.size());
    const Pushed pushed = push(m_stroke, m_paths, all, m_blunt, m_shown.constData());
    for (size_t i = 0; i < pushed.points.size(); ++i)
        m_local[size_t(pushed.points[i])] = int(i);
    V *shown = masks ? nullptr : m_shown.data();
    float *held = masks ? m_shownMask.data() : nullptr;
    for (int leaf : all)
        for (int i = m_firstPoint[size_t(leaf)]; i < m_firstPoint[size_t(leaf) + 1]; ++i) {
            const int vertex = m_points[size_t(i)];
            const int at = std::exchange(m_local[size_t(vertex)], -1);
            if (masks) {
                const float before = m_mask.isEmpty() ? 0 : m_mask.at(vertex);
                const float value = at < 0 ? before : std::clamp(before + pushed.weights[size_t(at)] * m_stroke.amount, 0.0f, 1.0f);
                if (held[vertex] == value)
                    continue;
                held[vertex] = value;
            } else {
                const V &place = at < 0 ? m_mesh.vertices.at(vertex) : pushed.moved[size_t(at)];
                if (shown[vertex] == place)
                    continue;
                shown[vertex] = place;
            }
            changed.push_back(vertex);
            if (!std::exchange(m_isTouched[size_t(vertex)], char(1)))
                m_touched.push_back(vertex);
        }
    return changed;
}

std::vector<int> Sculptor::finish(Result *result) {
    if (!m_drawing)
        return {};
    std::vector<int> changed;
    Result got;
    if (m_stroke.brush == Brush::Smooth) {
        // How often a stroke smooths goes by all it reaches, and as it was drawn
        // it was smoothed a part at a time.
        const std::vector<int> before = m_touched;
        got = apply(m_stroke);
        const V *vertices = std::as_const(m_mesh).vertices.constData();
        V *shown = m_shown.data();
        const auto settle = [&](int vertex) {
            if (shown[vertex] != vertices[vertex])
                shown[vertex] = vertices[vertex], changed.push_back(vertex);
        };
        for (int vertex : before)
            settle(vertex);
        for (int leaf : leavesNear(m_paths, m_stroke.radius * 1.5f, 0))
            for (int i = m_firstPoint[size_t(leaf)]; i < m_firstPoint[size_t(leaf) + 1]; ++i)
                settle(m_points[size_t(i)]);
    } else if (m_stroke.brush == Brush::Mask) {
        m_mask = m_shownMask;
        got.points = qsizetype(m_touched.size());
    } else if (!m_touched.empty()) {
        V *vertices = m_mesh.vertices.data();
        std::vector<int> moved;
        for (int vertex : m_touched)
            if (vertices[vertex] != m_shown.at(vertex))
                vertices[vertex] = m_shown.at(vertex), moved.push_back(vertex);
        got.points = qsizetype(moved.size());
        refit(moved);
    }
    for (int vertex : m_touched)
        m_isTouched[size_t(vertex)] = 0;
    m_touched.clear();
    m_drawing = false;
    if (result)
        *result = got;
    return changed;
}

std::vector<int> Sculptor::abandon() {
    std::vector<int> changed;
    if (!m_drawing)
        return changed;
    changed.swap(m_touched);
    V *shown = changed.empty() || m_stroke.brush == Brush::Mask ? nullptr : m_shown.data();
    for (int vertex : changed) {
        m_isTouched[size_t(vertex)] = 0;
        if (shown)
            shown[vertex] = m_mesh.vertices.at(vertex);
    }
    m_drawing = false;
    return changed;
}

QVector3D Sculptor::shownAt(const Hit &hit) const {
    if (!m_drawing || !hit.hits() || m_stroke.brush == Brush::Mask)
        return hit.at;
    // As the face's corners have moved, those nearest the place counting most.
    const Face face = m_mesh.faces.at(hit.face);
    V sum;
    float whole = 0;
    for (int vertex : face) {
        const float weight = 1 / std::max((m_mesh.vertices.at(vertex) - hit.at).lengthSquared(), 1e-20f);
        sum += (m_shown.at(vertex) - m_mesh.vertices.at(vertex)) * weight;
        whole += weight;
    }
    return hit.at + sum / whole;
}

std::vector<int> Sculptor::moveTo(const QVector<QVector3D> &vertices) {
    abandon();
    std::vector<int> moved;
    if (vertices.size() != m_mesh.vertices.size() || vertices.constData() == std::as_const(m_mesh).vertices.constData())
        return moved;
    const V *was = std::as_const(m_mesh).vertices.constData(), *now = vertices.constData();
    for (qsizetype i = 0; i < vertices.size(); ++i)
        if (was[i] != now[i])
            moved.push_back(int(i));
    m_mesh.vertices = vertices;
    if (!m_shown.isEmpty()) {
        V *shown = m_shown.data();
        for (int vertex : moved)
            shown[vertex] = now[vertex];
    }
    refit(moved);
    return moved;
}

// Each point goes part of the way to the middle of its neighbours, over and
// over: as often as it takes to even out what is smaller than the brush,
// which on a fine mesh is many times.
void Sculptor::smooth(const std::vector<int> &reached, const std::vector<float> &weights, const Stroke &stroke, const QVector3D *others, std::vector<QVector3D> *moved) {
    const qsizetype count = qsizetype(reached.size());
    const V *vertices = std::as_const(m_mesh).vertices.constData();
    for (qsizetype i = 0; i < count; ++i)
        m_local[size_t(reached[size_t(i)])] = int(i);
    // Neighbours, those in the stroke by their place in it and the others,
    // which stay still, by their number below -1.
    std::vector<std::vector<int>> found(static_cast<size_t>(mostRuns()));
    std::vector<int> firstOf(static_cast<size_t>(count) + 1);
    // Added up as whole millionths of the radius, which come to the same in any
    // order: how many threads there are mustn't change how often it is smoothed.
    std::vector<qint64> lengths(static_cast<size_t>(mostRuns()));
    const int runs = inKeptRuns(count, 1000, [&](qsizetype begin, qsizetype end, int run) {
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
    // Four numbers a point, which a processor adds at once; and the neighbours
    // that stay still behind those that move, so that all are found alike.
    struct alignas(16) Four {
        float at[4];
    };
    const auto four = [](const V &v) { return Four{{v.x(), v.y(), v.z(), 0}}; };
    std::vector<Four> now(static_cast<size_t>(count));
    for (qsizetype i = 0; i < count; ++i)
        now[size_t(i)] = four(vertices[reached[size_t(i)]]);
    for (int &neighbour : neighbours)
        if (neighbour < 0) {
            now.push_back(four(others[-1 - neighbour]));
            neighbour = int(now.size()) - 1;
        }
    // What is the same in every pass is worked out once.
    struct Share {
        int first, count;
        float share, way;
    };
    std::vector<Share> shares(static_cast<size_t>(count));
    for (size_t i = 0; i < shares.size(); ++i) {
        const int some = firstOf[i + 1] - firstOf[i];
        shares[i] = {firstOf[i], some, some ? 1 / float(some) : 0, 0.5f * weights[i]};
    }
    std::vector<Four> next = now;
    Four *const both[2] = {now.data(), next.data()};
    const Share *const all = shares.data();
    const int *const near = neighbours.data();
    m_started += inRounds(count, 1000, passes, [=](qsizetype begin, qsizetype end, int pass) {
        const Four *from = both[pass % 2];
        Four *to = both[1 - pass % 2];
        for (qsizetype i = begin; i < end; ++i) {
            const Share of = all[i];
            if (!of.count)
                continue;
            const int *const one = near + of.first;
            Four sum{};
            if (of.count == 4) { // As nearly all have, and quicker for being known.
                for (int k = 0; k < 4; ++k)
                    for (int n = 0; n < 4; ++n)
                        sum.at[n] += from[one[k]].at[n];
            } else {
                for (int k = 0; k < of.count; ++k)
                    for (int n = 0; n < 4; ++n)
                        sum.at[n] += from[one[k]].at[n];
            }
            for (int n = 0; n < 4; ++n)
                to[i].at[n] = from[i].at[n] + (sum.at[n] * of.share - from[i].at[n]) * of.way;
        }
    });
    const Four *done = both[passes % 2];
    for (qsizetype i = 0; i < count; ++i)
        (*moved)[size_t(i)] = V(done[i].at[0], done[i].at[1], done[i].at[2]);
}
