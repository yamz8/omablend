#include "trianglecontact.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

namespace {
constexpr float inf = std::numeric_limits<float>::infinity();
constexpr int leafSize = 4;
// Deep enough for any tree, as each level halves what is in it.
constexpr int mostLevels = 64;

using V = QVector3D;
float dot(const V &a, const V &b) { return V::dotProduct(a, b); }
V cross(const V &a, const V &b) { return V::crossProduct(a, b); }

void take(V *low, V *high, const V &p) {
    for (int i = 0; i < 3; ++i) {
        (*low)[i] = std::min((*low)[i], p[i]);
        (*high)[i] = std::max((*high)[i], p[i]);
    }
}

// Where along the ray it meets the triangle, or below 0.
float rayMeets(const V &from, const V &way, const V *t) {
    const V e1 = t[1] - t[0], e2 = t[2] - t[0], p = cross(way, e2);
    const float det = dot(e1, p);
    if (std::abs(det) < 1e-12f * std::max(1e-12f, e1.length() * e2.length()))
        return -1;
    const V s = from - t[0];
    const float u = dot(s, p) / det;
    if (u < 0 || u > 1)
        return -1;
    const V q = cross(s, e1);
    const float v = dot(way, q) / det;
    if (v < 0 || u + v > 1)
        return -1;
    return dot(e2, q) / det;
}

bool rayMeetsBox(const V &from, const V &inverse, const TriangleTree::Node &box, float most) {
    float near = 0, far = most;
    for (int i = 0; i < 3; ++i) {
        const float a = (box.low[i] - from[i]) * inverse[i], b = (box.high[i] - from[i]) * inverse[i];
        // inverseOf() never gives infinity, so there is always a number here.
        near = std::max(near, std::min(a, b));
        far = std::min(far, std::max(a, b));
    }
    // A hair more, as a flat box's near and far are one number rounded twice.
    return near <= far * (1 + 4e-6f) + 1e-9f;
}

V inverseOf(const V &way) {
    const auto over = [](float c) { return std::abs(c) > 1e-20f ? 1 / c : std::copysign(1e20f, c); };
    return {over(way.x()), over(way.y()), over(way.z())};
}

V nearestOn(const V *t, const V &p) {
    const V ab = t[1] - t[0], ac = t[2] - t[0], ap = p - t[0];
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0)
        return t[0];
    const V bp = p - t[1];
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return t[1];
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0)
        return t[0] + ab * (d1 / (d1 - d3));
    const V cp = p - t[2];
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return t[2];
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0)
        return t[0] + ac * (d2 / (d2 - d6));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0)
        return t[1] + (t[2] - t[1]) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    const float whole = va + vb + vc;
    return whole > 0 ? t[0] + ab * (vb / whole) + ac * (vc / whole) : t[0];
}

float boxAway(const TriangleTree::Node &box, const V &p) {
    V away;
    for (int i = 0; i < 3; ++i)
        away[i] = std::max({0.0f, box.low[i] - p[i], p[i] - box.high[i]});
    return away.length();
}

float boxesAway(const TriangleTree::Node &a, const TriangleTree::Node &b) {
    V away;
    for (int i = 0; i < 3; ++i)
        away[i] = std::max({0.0f, a.low[i] - b.high[i], b.low[i] - a.high[i]});
    return away.length();
}

// The middle of where two stretches are nearest, and how near.
float stretchesAway(const V &p0, const V &p1, const V &q0, const V &q1, V *where) {
    const V d1 = p1 - p0, d2 = q1 - q0, r = p0 - q0;
    const float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r), c = dot(d1, r), b = dot(d1, d2);
    const float denominator = a * e - b * b;
    float s = denominator > 1e-12f * a * e ? std::clamp((b * f - c * e) / denominator, 0.0f, 1.0f) : 0;
    float t = e > 0 ? (b * s + f) / e : 0;
    if (t < 0 || t > 1) {
        t = std::clamp(t, 0.0f, 1.0f);
        s = a > 0 ? std::clamp((b * t - c) / a, 0.0f, 1.0f) : 0;
    }
    const V p = p0 + d1 * s, q = q0 + d2 * t;
    *where = (p + q) / 2;
    return (p - q).length();
}

// How far apart two triangles are, 0 when they cross, and the middle of where
// they are nearest.
float trianglesAway(const V *a, const V *b, V *where) {
    float least = inf;
    for (int swap = 0; swap < 2; ++swap, std::swap(a, b)) {
        for (int i = 0; i < 3; ++i) {
            const V way = a[(i + 1) % 3] - a[i];
            if (const float at = rayMeets(a[i], way, b); at >= 0 && at <= 1) {
                *where = a[i] + way * at;
                return 0;
            }
            const V on = nearestOn(b, a[i]);
            if (const float away = (on - a[i]).length(); away < least) {
                least = away;
                *where = (on + a[i]) / 2;
            }
        }
    }
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            V at;
            if (const float away = stretchesAway(a[i], a[(i + 1) % 3], b[j], b[(j + 1) % 3], &at); away < least) {
                least = away;
                *where = at;
            }
        }
    return least;
}

// The triangles of the tree whose boxes reach into the box.
std::vector<int> trianglesIn(const TriangleTree &tree, const V &low, const V &high) {
    std::vector<int> found;
    TriangleTree::Node box;
    box.low = low;
    box.high = high;
    const auto &nodes = tree.nodes();
    std::array<int, mostLevels> stack;
    int waiting = 0;
    stack[waiting++] = 0;
    while (waiting) {
        const int at = stack[--waiting];
        const TriangleTree::Node &node = nodes[at];
        if (boxesAway(node, box) > 0)
            continue;
        if (node.count) {
            for (int i = node.first; i < node.first + node.count; ++i) {
                TriangleTree::Node own{V(inf, inf, inf), V(-inf, -inf, -inf)};
                for (int c = 0; c < 3; ++c)
                    take(&own.low, &own.high, tree.triangle(i)[c]);
                if (boxesAway(own, box) <= 0)
                    found.push_back(i);
            }
        } else {
            stack[waiting++] = node.next;
            stack[waiting++] = at + 1;
        }
    }
    return found;
}

// The triangle cut to the box, as a polygon.
std::vector<V> cutTo(const V *t, const V &low, const V &high) {
    std::vector<V> polygon{t[0], t[1], t[2]};
    for (int side = 0; side < 6 && !polygon.empty(); ++side) {
        const int axis = side / 2;
        const float sign = side % 2 ? 1 : -1, edge = side % 2 ? high[axis] : -low[axis];
        std::vector<V> kept;
        for (size_t i = 0; i < polygon.size(); ++i) {
            const V &p = polygon[i], &q = polygon[(i + 1) % polygon.size()];
            const float dp = sign * p[axis] - edge, dq = sign * q[axis] - edge;
            if (dp <= 0)
                kept.push_back(p);
            if ((dp < 0 && dq > 0) || (dp > 0 && dq < 0))
                kept.push_back(p + (q - p) * (dp / (dp - dq)));
        }
        polygon = std::move(kept);
    }
    return polygon;
}

// How many points of a surface stand for all of it.
constexpr size_t mostSamples = 160;

// Points all over the part of a surface that lies in the box, close enough
// that something of the box's size can't hide between them.
std::vector<V> samplesIn(const TriangleTree &tree, const V &low, const V &high) {
    const std::vector<int> triangles = trianglesIn(tree, low, high);
    const size_t stride = std::max<size_t>(1, triangles.size() / mostSamples);
    const float step = std::max(1e-9f, (high - low).length() / 10);
    std::vector<V> points;
    for (size_t i = 0; i < triangles.size(); i += stride) {
        const std::vector<V> polygon = cutTo(tree.triangle(triangles[i]), low, high);
        if (polygon.size() < 3)
            continue;
        V middle;
        for (const V &p : polygon)
            middle += p;
        middle /= float(polygon.size());
        points.push_back(middle);
        float reach = 0;
        for (const V &p : polygon)
            reach = std::max(reach, (p - middle).length());
        // Rings round the middle, the outermost a hair inside the edge.
        const int rings = std::clamp(int(std::ceil(reach / step)), 1, 6);
        for (size_t c = 0; c < polygon.size(); ++c) {
            const V &p = polygon[c], &q = polygon[(c + 1) % polygon.size()];
            const int along = std::clamp(int(std::ceil((q - p).length() / step)), 1, 6);
            for (int ring = 1; ring <= rings; ++ring)
                for (int s = 0; s < along; ++s)
                    points.push_back(middle + (p + (q - p) * (float(s) / along) - middle) * (0.999f * ring / rings));
        }
    }
    if (points.size() > 2 * mostSamples) {
        std::vector<V> fewer;
        const double every = double(points.size()) / (2 * mostSamples);
        for (size_t i = 0; i < 2 * mostSamples; ++i)
            fewer.push_back(points[size_t(i * every)]);
        points = std::move(fewer);
    }
    return points;
}

struct Deep {
    std::vector<V> points; // Those deeper in than reach.
    V deepest;
    float most = 0;
    int nearest = -1; // The triangle of the other nearest the deepest.
};

Deep deepIn(const TriangleTree &solid, const std::vector<V> &points, float reach) {
    Deep deep;
    if (!solid.closed())
        return deep;
    const TriangleTree::Node &box = solid.nodes().front();
    for (const V &p : points) {
        // Nothing is farther in than from the box's nearest side; and near the
        // surface, where most points are, is quicker told than inside.
        float in = inf;
        for (int i = 0; i < 3; ++i)
            in = std::min({in, p[i] - box.low[i], box.high[i] - p[i]});
        if (in <= reach || solid.distance(p, reach) < reach || !solid.holds(p))
            continue;
        deep.points.push_back(p);
        // How deep exactly matters only of the deepest.
        if (in <= deep.most || solid.distance(p, deep.most) < deep.most)
            continue;
        int triangle = -1;
        if (const float away = solid.distance(p, inf, &triangle); away > deep.most) {
            deep.most = away;
            deep.deepest = p;
            deep.nearest = triangle;
        }
    }
    if (deep.most <= reach)
        return {};
    constexpr size_t enough = 48;
    if (deep.points.size() > enough) {
        std::vector<V> fewer{deep.deepest};
        for (size_t i = 0; i < enough; ++i)
            fewer.push_back(deep.points[i * deep.points.size() / enough]);
        deep.points = std::move(fewer);
    }
    return deep;
}

// How far one has to go along `way` for every one of the points to leave the
// solid, or no farther than `most`.
float wayOut(const TriangleTree &solid, const std::vector<V> &points, const V &way, float most) {
    float farthest = 0;
    for (const V &p : points) {
        if (const TriangleTree::Hit hit = solid.first(p, way); hit.hits())
            farthest = std::max(farthest, hit.distance);
        if (farthest >= most)
            return most;
    }
    return farthest;
}

// Two surfaces with no inside to be in that pass through each other: how far
// the one reaches through the other, on the side where it is least.
float throughDepth(const TriangleTree &a, const TriangleTree &b, int inA, int inB) {
    float least = inf;
    const TriangleTree *one = &a, *other = &b;
    int triangle = inB;
    for (int swap = 0; swap < 2; ++swap, std::swap(one, other), triangle = inA) {
        const V normal = other->normal(triangle), at = other->triangle(triangle)[0];
        float before = 0, behind = 0;
        for (int i = 0; i < one->count(); ++i)
            for (int c = 0; c < 3; ++c) {
                const float side = dot(normal, one->triangle(i)[c] - at);
                before = std::max(before, side);
                behind = std::max(behind, -side);
            }
        least = std::min({least, before, behind});
    }
    return least;
}

struct Meeting {
    float nearest = inf;
    V low{inf, inf, inf}, high{-inf, -inf, -inf};
    int inA = -1, inB = -1;
    int count = 0;
};

// Where the two come within reach of each other. It stops once it knows
// enough of the places to say where they are.
// Whether two triangles are farther apart than reach, as their boxes or the
// planes they lie in say at once. False says nothing.
bool farApart(const V *a, const V *b, float reach) {
    for (int i = 0; i < 3; ++i) {
        const auto [a0, a1] = std::minmax({a[0][i], a[1][i], a[2][i]});
        const auto [b0, b1] = std::minmax({b[0][i], b[1][i], b[2][i]});
        if (a0 - b1 > reach || b0 - a1 > reach)
            return true;
    }
    for (int swap = 0; swap < 2; ++swap, std::swap(a, b)) {
        const V square = cross(a[1] - a[0], a[2] - a[0]);
        const float most = reach * square.length();
        const float s0 = dot(square, b[0] - a[0]), s1 = dot(square, b[1] - a[0]), s2 = dot(square, b[2] - a[0]);
        if (std::min({s0, s1, s2}) > most || std::max({s0, s1, s2}) < -most)
            return true;
    }
    return false;
}

Meeting meetingOf(const TriangleTree &a, const TriangleTree &b, float reach) {
    constexpr int enough = 256;
    Meeting meeting;
    std::vector<std::pair<int, int>> stack{{0, 0}};
    while (!stack.empty() && meeting.count < enough) {
        const auto [i, j] = stack.back();
        stack.pop_back();
        const TriangleTree::Node &na = a.nodes()[i], &nb = b.nodes()[j];
        if (boxesAway(na, nb) > reach)
            continue;
        if (na.count && nb.count) {
            for (int s = na.first; s < na.first + na.count; ++s)
                for (int t = nb.first; t < nb.first + nb.count; ++t) {
                    V where;
                    if (farApart(a.triangle(s), b.triangle(t), reach))
                        continue;
                    const float away = trianglesAway(a.triangle(s), b.triangle(t), &where);
                    if (away > reach)
                        continue;
                    take(&meeting.low, &meeting.high, where);
                    ++meeting.count;
                    if (away < meeting.nearest) {
                        meeting.nearest = away;
                        meeting.inA = s;
                        meeting.inB = t;
                    }
                }
        } else if (nb.count || (!na.count && (na.high - na.low).lengthSquared() >= (nb.high - nb.low).lengthSquared())) {
            stack.push_back({na.next, j});
            stack.push_back({i + 1, j});
        } else {
            stack.push_back({i, nb.next});
            stack.push_back({i, j + 1});
        }
    }
    return meeting;
}

const std::vector<V> &ways() {
    static const std::vector<V> list = [] {
        std::vector<V> all;
        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y)
                for (int z = -1; z <= 1; ++z)
                    if (x || y || z)
                        all.push_back(V(float(x), float(y), float(z)).normalized());
        // Straight along an axis first, as most ways out are.
        std::stable_sort(all.begin(), all.end(), [](const V &a, const V &b) {
            const auto straight = [](const V &v) { return std::max({std::abs(v.x()), std::abs(v.y()), std::abs(v.z())}); };
            return straight(a) > straight(b);
        });
        return all;
    }();
    return list;
}
} // namespace

TriangleTree::TriangleTree(QVector<QVector3D> corners, bool closed) : m_closed(closed) {
    const int count = int(corners.size() / 3);
    std::vector<int> order(count);
    std::iota(order.begin(), order.end(), 0);
    std::vector<V> middles(count);
    const V *given = corners.constData();
    for (int i = 0; i < count; ++i)
        middles[i] = (given[3 * i] + given[3 * i + 1] + given[3 * i + 2]) / 3;
    m_nodes.reserve(size_t(count) + 1);
    const auto build = [&](auto &&self, int first, int last) -> void {
        const size_t at = m_nodes.size();
        m_nodes.push_back({V(inf, inf, inf), V(-inf, -inf, -inf)});
        V low(inf, inf, inf), high(-inf, -inf, -inf);
        for (int i = first; i < last; ++i) {
            for (int c = 0; c < 3; ++c)
                take(&m_nodes[at].low, &m_nodes[at].high, given[3 * order[i] + c]);
            take(&low, &high, middles[order[i]]);
        }
        if (last - first <= leafSize) {
            m_nodes[at].first = first;
            m_nodes[at].count = last - first;
            return;
        }
        const V size = high - low;
        const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
        const int middle = (first + last) / 2;
        std::nth_element(order.begin() + first, order.begin() + middle, order.begin() + last,
                         [&](int a, int b) { return middles[a][axis] < middles[b][axis]; });
        self(self, first, middle);
        m_nodes[at].next = int(m_nodes.size());
        self(self, middle, last);
    };
    build(build, 0, count);
    m_corners.resize(corners.size());
    V *sorted = m_corners.data();
    for (int i = 0; i < count; ++i)
        for (int c = 0; c < 3; ++c)
            sorted[3 * i + c] = given[3 * order[i] + c];
}

QVector3D TriangleTree::normal(int which) const {
    const V *t = triangle(which);
    return cross(t[1] - t[0], t[2] - t[0]).normalized();
}

TriangleTree::Hit TriangleTree::first(const QVector3D &from, const QVector3D &way) const {
    Hit hit;
    float nearest = inf;
    const V inverse = inverseOf(way);
    std::array<int, mostLevels> stack;
    int waiting = 0;
    stack[waiting++] = 0;
    while (waiting) {
        const int at = stack[--waiting];
        const Node &node = m_nodes[at];
        if (!rayMeetsBox(from, inverse, node, nearest))
            continue;
        if (!node.count) {
            stack[waiting++] = node.next;
            stack[waiting++] = at + 1;
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i)
            if (const float t = rayMeets(from, way, triangle(i)); t >= 0 && t < nearest) {
                nearest = t;
                hit = {t, i};
            }
    }
    return hit;
}

int TriangleTree::crossings(const QVector3D &from, const QVector3D &way) const {
    int count = 0;
    const V inverse = inverseOf(way);
    std::array<int, mostLevels> stack;
    int waiting = 0;
    stack[waiting++] = 0;
    while (waiting) {
        const int at = stack[--waiting];
        const Node &node = m_nodes[at];
        if (!rayMeetsBox(from, inverse, node, inf))
            continue;
        if (!node.count) {
            stack[waiting++] = node.next;
            stack[waiting++] = at + 1;
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i)
            count += rayMeets(from, way, triangle(i)) >= 0;
    }
    return count;
}

bool TriangleTree::holds(const QVector3D &point) const {
    if (!m_closed || boxAway(m_nodes.front(), point) > 0)
        return false;
    // Ways no edge of anything typed by hand runs along. A ray through an edge
    // may count it twice, so when two disagree a third says which is right.
    static const std::array<V, 3> askew{V(0.5377f, 0.7721f, 0.3388f).normalized(), V(-0.7431f, 0.2917f, 0.6023f).normalized(),
                                        V(0.3119f, -0.5571f, 0.7697f).normalized()};
    const bool one = crossings(point, askew[0]) % 2, two = crossings(point, askew[1]) % 2;
    return one == two ? one : crossings(point, askew[2]) % 2;
}

float TriangleTree::distance(const QVector3D &point, float within, int *triangle) const {
    float nearest = within;
    std::array<int, mostLevels> stack;
    int waiting = 0;
    stack[waiting++] = 0;
    while (waiting) {
        const int at = stack[--waiting];
        const Node &node = m_nodes[at];
        if (boxAway(node, point) >= nearest)
            continue;
        if (!node.count) {
            // The nearer child is looked in first, which mostly spares the other.
            const bool second = boxAway(m_nodes[node.next], point) < boxAway(m_nodes[at + 1], point);
            stack[waiting++] = second ? at + 1 : node.next;
            stack[waiting++] = second ? node.next : at + 1;
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i)
            if (const float away = (nearestOn(this->triangle(i), point) - point).length(); away < nearest) {
                nearest = away;
                if (triangle)
                    *triangle = i;
            }
    }
    return nearest;
}

SurfaceContact contactOf(const TriangleTree &a, const TriangleTree &b, float reach) {
    SurfaceContact contact;
    const TriangleTree::Node &boxA = a.nodes().front(), &boxB = b.nodes().front();
    if (boxesAway(boxA, boxB) > reach)
        return contact;
    const Meeting meeting = meetingOf(a, b, reach);
    contact.touching = meeting.count > 0;
    contact.low = meeting.low;
    contact.high = meeting.high;
    // Surfaces that don't meet are apart, unless the one is all inside the
    // other, and then any point of it is.
    if (!contact.touching && !b.holds(a.triangle(0)[0]) && !a.holds(b.triangle(0)[0]))
        return contact;
    V low, high;
    for (int i = 0; i < 3; ++i) {
        low[i] = std::max(boxA.low[i], boxB.low[i]) - reach;
        high[i] = std::min(boxA.high[i], boxB.high[i]) + reach;
    }
    const Deep ofA = deepIn(b, samplesIn(a, low, high), reach), ofB = deepIn(a, samplesIn(b, low, high), reach);
    if (ofA.points.empty() && ofB.points.empty()) {
        if (!a.closed() && !b.closed() && meeting.nearest == 0)
            contact.depth = throughDepth(a, b, meeting.inA, meeting.inB);
        contact.overlapping = contact.depth > reach;
        return contact;
    }
    // Every way out that is likely the shortest: straight, aslant, and square
    // to the surface nearest to where it is deepest.
    std::vector<V> out = ways();
    if (ofA.nearest >= 0)
        out.push_back(b.normal(ofA.nearest));
    if (ofB.nearest >= 0)
        out.push_back(-a.normal(ofB.nearest));
    float least = inf;
    for (const V &way : out)
        least = std::min(least, std::max(wayOut(b, ofA.points, way, least), wayOut(a, ofB.points, -way, least)));
    contact.overlapping = true;
    contact.depth = least;
    contact.low = V(inf, inf, inf);
    contact.high = V(-inf, -inf, -inf);
    for (const Deep *deep : {&ofA, &ofB})
        for (const V &p : deep->points)
            take(&contact.low, &contact.high, p);
    return contact;
}

bool dropOnto(const TriangleTree &mover, const TriangleTree &still, float reach, float *drop, bool upwards) {
    const TriangleTree::Node &mine = mover.nodes().front(), &its = still.nodes().front();
    if (mine.low.x() > its.high.x() || mine.high.x() < its.low.x() || mine.low.z() > its.high.z() || mine.high.z() < its.low.z())
        return false;
    // Heights as they are when it falls, whichever way it does.
    const float sign = upwards ? -1 : 1;
    const float level = upwards ? -mine.high.y() : mine.low.y(), back = upwards ? -mine.low.y() : mine.high.y();
    const float itsLow = upwards ? -its.high.y() : its.low.y();
    if (itsLow > back)
        return false;
    const auto height = [sign](const V &p) { return sign * p.y(); };
    // A box between two heights, over the ground the other box covers.
    const auto slab = [&](const TriangleTree::Node &ground, float from, float to, V *low, V *high) {
        *low = ground.low;
        *high = ground.high;
        low->setY(std::min(sign * from, sign * to));
        high->setY(std::max(sign * from, sign * to));
    };
    const V onward(0, -sign, 0);
    constexpr size_t most = 160;
    float least = inf;
    // Straight on from its foremost points, those over the other.
    V low, high;
    slab(its, level - reach, level + reach, &low, &high);
    std::vector<V> foremost = samplesIn(mover, low, high);
    for (int i : trianglesIn(mover, low, high))
        for (int c = 0; c < 3; ++c)
            if (const V &p = mover.triangle(i)[c]; height(p) <= level + reach)
                foremost.push_back(p);
    for (size_t i = 0; i < std::min(most, foremost.size()); ++i) {
        const V &p = foremost.size() > most ? foremost[i * foremost.size() / most] : foremost[i];
        if (still.holds(p) && still.distance(p, 2 * reach) > reach) {
            if (const TriangleTree::Hit out = still.first(p, -onward); out.hits())
                least = std::min(least, -out.distance);
        } else if (const TriangleTree::Hit hit = still.first(p - onward * reach, onward); hit.hits()) {
            least = std::min(least, hit.distance - reach);
        }
    }
    // And back from the other's points nearest to it, as a table's top is
    // wider than its legs.
    if (itsLow <= level + reach) {
        slab(mine, itsLow, level + reach, &low, &high);
        std::vector<V> nearest;
        for (int i : trianglesIn(still, low, high))
            for (int c = 0; c < 3; ++c)
                if (const V &p = still.triangle(i)[c]; height(p) <= level + reach)
                    nearest.push_back(p);
        std::sort(nearest.begin(), nearest.end(), [&](const V &a, const V &b) { return height(a) > height(b); });
        if (nearest.size() > most)
            nearest.resize(most);
        for (const V &p : nearest)
            if (const TriangleTree::Hit hit = mover.first(p + onward * reach, -onward);
                hit.hits() && height(p) - reach + hit.distance <= level + reach)
                least = std::min(least, hit.distance - reach);
    }
    if (least == inf)
        return false;
    *drop = least;
    return true;
}
