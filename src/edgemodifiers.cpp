#include "edgemodifiers.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <vector>

#include "attributes.h"
#include "bevelcore.h"
#include "parallel.h"

namespace {

struct Vec {
    double x = 0, y = 0, z = 0;
    Vec() = default;
    Vec(double x, double y, double z) : x(x), y(y), z(z) {}
    explicit Vec(const QVector3D &v) : x(v.x()), y(v.y()), z(v.z()) {}
    QVector3D point() const { return {float(x), float(y), float(z)}; }
};
Vec operator+(const Vec &a, const Vec &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(const Vec &a, const Vec &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(const Vec &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec &a, const Vec &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(const Vec &a, const Vec &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec &a) { return std::sqrt(dot(a, a)); }
Vec unit(const Vec &a) {
    const double l = length(a);
    return l > 0 ? a * (1 / l) : Vec();
}

// How big the mesh is, corner to corner.
double extentOf(const PolyMesh &mesh) {
    if (mesh.vertices.isEmpty())
        return 0;
    QVector3D low = mesh.vertices.first(), high = low;
    for (const QVector3D &v : mesh.vertices)
        for (int axis = 0; axis < 3; ++axis)
            low[axis] = std::min(low[axis], v[axis]), high[axis] = std::max(high[axis], v[axis]);
    return length(Vec(high) - Vec(low));
}

// The sides of a mesh in plain arrays: side i of a face goes from its corner
// i to the next.
class Weave {
public:
    explicit Weave(const PolyMesh &mesh) {
        const qsizetype faces = mesh.faces.size();
        first.reserve(size_t(faces) + 1);
        first.push_back(0);
        for (const Face face : mesh.faces) {
            const int f = int(first.size()) - 1;
            for (int corner : face)
                from.push_back(corner), faceOf.push_back(f);
            first.push_back(int(from.size()));
        }
        twin.assign(from.size(), -1);
        const auto ends = [&](int side) {
            const int a = from[size_t(side)], b = to(side);
            return std::pair<int, int>(std::min(a, b), std::max(a, b));
        };
        // In order of the lower end, the other end and the side. The first is by
        // counting, as a mesh whose points move has this done at every frame.
        int points = 0;
        for (int corner : from)
            points = std::max(points, corner + 1);
        std::vector<int> begin(size_t(points) + 1, 0), order(from.size());
        for (int side = 0; side < count(); ++side)
            ++begin[size_t(ends(side).first) + 1];
        std::partial_sum(begin.begin(), begin.end(), begin.begin());
        std::vector<int> next(begin.begin(), begin.end() - 1);
        for (int side = 0; side < count(); ++side)
            order[size_t(next[size_t(ends(side).first)]++)] = side;
        for (int point = 0; point < points; ++point)
            std::sort(order.begin() + begin[size_t(point)], order.begin() + begin[size_t(point) + 1], [&](int a, int b) {
                const int x = ends(a).second, y = ends(b).second;
                return x != y ? x < y : a < b;
            });
        for (size_t i = 0; i < order.size();) {
            size_t end = i + 1;
            const std::pair<int, int> edge = ends(order[i]);
            while (end < order.size() && ends(order[end]) == edge)
                ++end;
            if (end - i == 2 && from[size_t(order[i])] != from[size_t(order[i + 1])])
                twin[size_t(order[i])] = order[i + 1], twin[size_t(order[i + 1])] = order[i];
            i = end;
        }
    }
    int count() const { return int(from.size()); }
    int faces() const { return int(first.size()) - 1; }
    int next(int side) const {
        const int face = faceOf[size_t(side)];
        return side + 1 < first[size_t(face) + 1] ? side + 1 : first[size_t(face)];
    }
    int previous(int side) const {
        const int face = faceOf[size_t(side)];
        return side > first[size_t(face)] ? side - 1 : first[size_t(face) + 1] - 1;
    }
    int to(int side) const { return from[size_t(next(side))]; }

    std::vector<int> first, from, faceOf;
    std::vector<int> twin; // The one other side along the same edge, or -1.
};

// Twice a face's area, along its normal.
Vec areaOf(const PolyMesh &mesh, const Weave &weave, int face) {
    Vec sum;
    const int begin = weave.first[size_t(face)], end = weave.first[size_t(face) + 1];
    const Vec origin(mesh.vertices[weave.from[size_t(begin)]]);
    for (int i = begin + 1; i + 1 < end; ++i)
        sum = sum + cross(Vec(mesh.vertices[weave.from[size_t(i)]]) - origin, Vec(mesh.vertices[weave.from[size_t(i) + 1]]) - origin);
    return sum;
}

// Its longest side.
int longestOf(const PolyMesh &mesh, const Weave &weave, int face, double *length2) {
    int longest = -1;
    *length2 = -1;
    for (int i = weave.first[size_t(face)]; i < weave.first[size_t(face) + 1]; ++i) {
        const Vec along = Vec(mesh.vertices[weave.to(i)]) - Vec(mesh.vertices[weave.from[size_t(i)]]);
        if (dot(along, along) > *length2)
            *length2 = dot(along, along), longest = i;
    }
    return longest;
}

// Which faces are so narrow that their direction is only rounding.
std::vector<char> sliversOf(const PolyMesh &mesh, const Weave &weave, const std::vector<Vec> &areas) {
    std::vector<char> slivers(areas.size(), 0);
    for (int f = 0; f < weave.faces(); ++f) {
        double longest = 0;
        longestOf(mesh, weave, f, &longest);
        slivers[size_t(f)] = length(areas[size_t(f)]) < 1e-4 * longest;
    }
    return slivers;
}

// Values that change evenly across a face, worked out from three corners.
struct Even {
    Vec origin, along, across;
    std::vector<double> at, byAlong, byAcross;

    double of(size_t c, const Vec &point) const { return at[c] + dot(point - origin, along) * byAlong[c] + dot(point - origin, across) * byAcross[c]; }
};

// The bevel's work on one mesh.
class Beveller {
public:
    Beveller(const PolyMesh &mesh, const BevelOptions &options)
        : m_mesh(mesh), m_options(options), m_weave(mesh), m_extent(extentOf(mesh)), m_up(size_t(mesh.faces.size())),
          m_blocked(size_t(mesh.faces.size()), 0), m_flat(size_t(m_weave.count()), -1), m_chosen(size_t(m_weave.count()), 0) {
        for (int f = 0; f < m_weave.faces(); ++f)
            m_areas.push_back(areaOf(mesh, m_weave, f));
        m_slivers = sliversOf(mesh, m_weave, m_areas);
        for (int f = 0; f < m_weave.faces(); ++f)
            m_normals.push_back(m_slivers[size_t(f)] ? Vec() : unit(m_areas[size_t(f)]));
        for (const Attribute &attribute : mesh.attributes)
            if (attribute.on == AttributeOn::Edge)
                m_edges = meshEdges(mesh);
    }

    // The corners that got less than the width in what run() made, and how much
    // of the bevel is missing for it, as a length of edge with none at all.
    const QHash<int, float> &held() const { return m_held; }
    double lost() const { return lostBy(m_held); }
    const QHash<MeshEdge, float> &shares() const { return m_shares; }

    EdgeResult run() {
        EdgeResult result;
        result.mesh = m_mesh;
        if (!(m_options.width > 0) || m_mesh.isEmpty())
            return result;
        if (!m_options.marks.isEmpty()) {
            const Attribute *marks = attributeNamed(m_mesh, m_options.marks);
            if (!marks || marks->on != AttributeOn::Edge || marks->width() != 1) {
                result.came = EdgeResult::NoMarks;
                return result;
            }
        }
        // Undone and begun again when some faces turn out not to go together.
        for (int attempt = 0; attempt < 8; ++attempt) {
            choose();
            if (m_shares.isEmpty()) {
                result.came = EdgeResult::NoEdges;
                return result;
            }
            int segments = std::clamp(m_options.segments, 1, maxBevelSegments);
            while (segments > 0 && !within(segments))
                --segments;
            if (segments == 0) {
                result.came = EdgeResult::TooMany;
                return result;
            }
            takeAside();
            Try best;
            if (!attemptAt(segments, &best)) {
                if (!best.blockedMore)
                    break;
                continue;
            }
            // The flat splits near what has no room are taken away, further
            // off each time, and so are the points along an edge that lie
            // closer together than the bevel is wide, for as long as that
            // helps.
            for (double reach = 1.5; reach < 13 && !best.cut.held.isEmpty(); reach *= 2) {
                const std::vector<int> before = m_up;
                const std::vector<char> gone = m_gone;
                const QHash<MeshEdge, float> shares = m_shares;
                const bool joined = joinAround(best.cut.held, reach * double(m_options.width));
                if (!dropAlong(best) && !joined)
                    break;
                Try next;
                if (!attemptAt(segments, &next) || lostBy(next.cut.held) > lostBy(best.cut.held) * 0.98) {
                    m_up = before, m_gone = gone, m_shares = shares;
                    break;
                }
                best = std::move(next);
            }
            result.mesh = best.mesh;
            for (float held : std::as_const(best.cut.held))
                result.least = std::min(result.least, held);
            if (segments < m_options.segments)
                result.came = EdgeResult::TooMany;
            m_held = best.cut.held;
            return result;
        }
        result.came = EdgeResult::Failed;
        return result;
    }

private:
    struct Try {
        BevelCut cut;
        PolyMesh mesh, outlines;
        bool blockedMore = false;
    };

    double lostBy(const QHash<int, float> &held) const {
        double sum = 0;
        for (auto it = held.isEmpty() ? m_shares.cend() : m_shares.cbegin(); it != m_shares.cend(); ++it) {
            // One that a point dropped from it has taken the place of is gone.
            const auto [a, b] = it.key();
            if (m_gone[size_t(a)] || m_gone[size_t(b)])
                continue;
            const double less = 2 - double(held.value(a, 1)) - double(held.value(b, 1));
            sum += less * length(Vec(m_mesh.vertices[a]) - Vec(m_mesh.vertices[b])) / 2;
        }
        return sum;
    }

    Vec point(int side) const { return Vec(m_mesh.vertices[m_weave.from[size_t(side)]]); }
    int faceOf(int side) const { return m_weave.faceOf[size_t(side)]; }
    int twin(int side) const { return m_weave.twin[size_t(side)]; }

    int regionOf(int face) {
        while (m_up[size_t(face)] != face)
            face = m_up[size_t(face)] = m_up[size_t(m_up[size_t(face)])];
        return face;
    }
    bool join(int side) {
        const int a = faceOf(side), b = faceOf(twin(side));
        if (m_blocked[size_t(a)] || m_blocked[size_t(b)] || regionOf(a) == regionOf(b))
            return false;
        m_up[size_t(regionOf(a))] = regionOf(b);
        return true;
    }

    // Puts the faces with no width with what is beside them, and finds the
    // edges to bevel.
    void choose() {
        std::iota(m_up.begin(), m_up.end(), 0);
        m_gone.assign(size_t(m_mesh.vertices.size()), 0);
        for (int f = 0; f < m_weave.faces(); ++f) {
            double length2 = 0;
            const int longest = m_slivers[size_t(f)] ? longestOf(m_mesh, m_weave, f, &length2) : -1;
            if (longest >= 0 && twin(longest) >= 0)
                join(longest);
        }
        std::vector<Vec> sums(m_areas.size());
        for (int f = 0; f < m_weave.faces(); ++f)
            sums[size_t(regionOf(f))] = sums[size_t(regionOf(f))] + m_areas[size_t(f)];
        const Attribute *marks = m_options.marks.isEmpty() ? nullptr : attributeNamed(m_mesh, m_options.marks);
        const double limit = std::cos(double(std::clamp(m_options.angle, 0.0f, 180.0f)) * 3.14159265358979323846 / 180) - 1e-6;
        m_shares.clear();
        std::fill(m_chosen.begin(), m_chosen.end(), 0);
        for (int side = 0; side < m_weave.count(); ++side) {
            const int other = twin(side);
            if (other < side)
                continue;
            const MeshEdge edge = makeEdge(m_weave.from[size_t(side)], m_weave.to(side));
            float share = 1;
            if (marks) {
                share = std::max(0.0f, marks->values[edgeNumber(m_edges, edge)]);
            } else {
                const int a = regionOf(faceOf(side)), b = regionOf(faceOf(other));
                const Vec x = unit(sums[size_t(a)]), y = unit(sums[size_t(b)]);
                if (a == b || length(x) == 0 || length(y) == 0 || dot(x, y) >= limit)
                    share = 0;
            }
            if (share <= 0)
                continue;
            m_shares.insert(edge, share);
            m_chosen[size_t(side)] = m_chosen[size_t(other)] = 1;
        }
        // A marked edge has to have something on both sides of it.
        for (int side = 0; side < m_weave.count(); ++side)
            if (m_chosen[size_t(side)] && regionOf(faceOf(side)) == regionOf(faceOf(twin(side)))) {
                blockRegion(faceOf(side));
                return choose();
            }
    }

    void blockRegion(int face) {
        const int region = regionOf(face);
        for (int f = 0; f < m_weave.faces(); ++f)
            if (regionOf(f) == region)
                m_blocked[size_t(f)] = 1;
    }

    // Whether what so many segments make would stay within the limits, at most.
    bool within(int segments) const {
        QHash<int, int> ends;
        for (auto it = m_shares.cbegin(); it != m_shares.cend(); ++it)
            ++ends[it.key().a], ++ends[it.key().b];
        const qint64 s = segments;
        qint64 faces = m_mesh.faces.size() + m_shares.size() * s, vertices = m_mesh.vertices.size();
        for (int n : std::as_const(ends)) {
            const qint64 round = n > 2 && s > 1 ? n * (s + 2) * std::max<qint64>(1, s / 2) : 0;
            faces += (n > 2 ? 1 : s + 2) + round;
            vertices += n * (s + 2) + round;
        }
        return faces <= m_options.mostFaces && vertices <= m_options.mostVertices;
    }

    std::vector<double> valuesAt(int side) const {
        std::vector<double> values;
        for (const Attribute &attribute : m_mesh.attributes) {
            const int width = attribute.width();
            const qsizetype place = attribute.on == AttributeOn::Point ? m_weave.from[size_t(side)] : attribute.on == AttributeOn::Corner ? side : -1;
            for (int c = 0; place >= 0 && c < width; ++c)
                values.push_back(double(attribute.values[place * width + c]));
        }
        return values;
    }

    // Whether the two faces along a side are one flat face in all but name:
    // in one plane, with nothing said of them or of the edge that differs, and
    // with coordinates that run on from the one to the other.
    bool isFlat(int side) {
        signed char &known = m_flat[size_t(side)];
        if (known >= 0)
            return known;
        known = 0;
        const int other = twin(side);
        if (other < 0 || m_chosen[size_t(side)])
            return false;
        int f = faceOf(side), g = faceOf(other);
        if (length(m_areas[size_t(f)]) < length(m_areas[size_t(g)]))
            std::swap(f, g);
        if (m_slivers[size_t(f)] || (!m_slivers[size_t(g)] && dot(m_normals[size_t(f)], m_normals[size_t(g)]) < 0.9998))
            return false;
        const Vec normal = m_normals[size_t(f)];
        const int begin = m_weave.first[size_t(f)], end = m_weave.first[size_t(f) + 1];
        for (int face : {f, g})
            for (int s = m_weave.first[size_t(face)]; s < m_weave.first[size_t(face) + 1]; ++s)
                if (std::abs(dot(point(s) - point(begin), normal)) > 3e-6 * m_extent)
                    return false;
        for (const Attribute &attribute : m_mesh.attributes) {
            const int width = attribute.width();
            for (int c = 0; c < width; ++c) {
                if (attribute.on == AttributeOn::Face && attribute.values[qsizetype(f) * width + c] != attribute.values[qsizetype(g) * width + c])
                    return false;
                if (attribute.on == AttributeOn::Edge
                    && attribute.values[edgeNumber(m_edges, makeEdge(m_weave.from[size_t(side)], m_weave.to(side))) * width + c] != 0)
                    return false;
            }
        }
        Even even;
        even.at = valuesAt(begin);
        if (!even.at.empty()) {
            // The three corners furthest apart say how the values change.
            int second = begin + 1, third = -1;
            for (int s = begin; s < end; ++s)
                if (length(point(s) - point(begin)) > length(point(second) - point(begin)))
                    second = s;
            even.origin = point(begin);
            even.along = unit(point(second) - even.origin);
            even.across = cross(normal, even.along);
            double furthest = 0;
            for (int s = begin; s < end; ++s)
                if (const double off = std::abs(dot(point(s) - even.origin, even.across)); off > furthest)
                    furthest = off, third = s;
            if (third < 0)
                return false;
            const std::vector<double> b = valuesAt(second), c = valuesAt(third);
            const double x = dot(point(second) - even.origin, even.along), u = dot(point(third) - even.origin, even.along),
                         v = dot(point(third) - even.origin, even.across);
            double range = 0;
            for (size_t i = 0; i < even.at.size(); ++i) {
                even.byAlong.push_back((b[i] - even.at[i]) / x);
                even.byAcross.push_back((c[i] - even.at[i] - even.byAlong[i] * u) / v);
                range = std::max({range, std::abs(b[i] - even.at[i]), std::abs(c[i] - even.at[i])});
            }
            for (int face : {f, g})
                for (int s = m_weave.first[size_t(face)]; s < m_weave.first[size_t(face) + 1]; ++s) {
                    const std::vector<double> is = valuesAt(s);
                    for (size_t i = 0; i < is.size(); ++i)
                        if (std::abs(even.of(i, point(s)) - is[i]) > 2e-3 * range + 1e-5)
                            return false;
                }
        }
        m_flat[size_t(other)] = 1;
        known = 1;
        return true;
    }

    // Where flat splits end in a bevelled corner, the corner's own shape is
    // lost if they don't lie just as it would have them: a fan of them cuts it
    // off, and one leaning to a side has the bevel wider there. Those go.
    void takeAside() {
        for (int start = 0; start < m_weave.count(); ++start) {
            if (!m_chosen[size_t(start)])
                continue;
            // The sides across from each other from this edge round to the
            // next that is bevelled, all leaving one vertex.
            std::vector<int> run;
            int side = start;
            bool met = false;
            for (int steps = 0; steps < 1000; ++steps) {
                const int before = m_weave.previous(side);
                if (m_chosen[size_t(before)]) {
                    met = true;
                    break;
                }
                if (!isFlat(before))
                    break;
                run.push_back(before);
                side = twin(before);
            }
            if (run.empty())
                continue;
            bool away = run.size() > 1;
            if (!away) {
                const Vec here = point(start), normal = m_normals[size_t(faceOf(start))];
                const Vec split = unit(point(run[0]) - here), out = unit(Vec(m_mesh.vertices[m_weave.to(start)]) - here);
                const double one = std::abs(dot(cross(split, out), normal));
                const Vec back = unit(point(m_weave.previous(side)) - here);
                const double two = met ? std::abs(dot(cross(split, back), normal)) : one;
                away = std::min(one, two) < 0.25 || std::abs(one - two) > 0.02 * std::max(one, two);
            }
            if (away)
                for (int one : run)
                    join(one);
        }
    }

    // Joins the flat faces that come this near to the corners that have no
    // room. False when there were none.
    bool joinAround(const QHash<int, float> &held, double reach) {
        // The corner each face was come to from, as the way there is over flat
        // faces only.
        std::vector<int> from(size_t(m_weave.faces()), -1);
        std::vector<int> now;
        for (int side = 0; side < m_weave.count(); ++side)
            if (held.contains(m_weave.from[size_t(side)]) && from[size_t(faceOf(side))] < 0)
                from[size_t(faceOf(side))] = m_weave.from[size_t(side)], now.push_back(faceOf(side));
        bool joined = false;
        while (!now.empty()) {
            std::vector<int> then;
            for (int face : now) {
                const Vec corner(m_mesh.vertices[from[size_t(face)]]);
                for (int side = m_weave.first[size_t(face)]; side < m_weave.first[size_t(face) + 1]; ++side) {
                    const int next = m_weave.next(side);
                    if (std::min(length(point(side) - corner), length(point(next) - corner)) > reach || !isFlat(side))
                        continue;
                    joined |= join(side);
                    if (const int beside = faceOf(twin(side)); from[size_t(beside)] < 0)
                        from[size_t(beside)] = from[size_t(face)], then.push_back(beside);
                }
            }
            now = std::move(then);
        }
        return joined;
    }

    // Drops the points without room that only stand along a bevelled edge, a
    // straight one or one so nearly so that it doesn't show beside the bevel.
    // False when there were none.
    bool dropAlong(const Try &from) {
        struct Around {
            int corners = 0, shortest = 1 << 30;
            QVector<int> beside;
        };
        QHash<int, Around> around;
        QSet<MeshEdge> edges;
        for (const Face face : std::as_const(from.outlines.faces))
            for (qsizetype i = 0; i < face.size(); ++i) {
                const int next = face[(i + 1) % face.size()], last = face[(i + face.size() - 1) % face.size()];
                edges.insert(makeEdge(face[i], next));
                if (!from.cut.held.contains(face[i]))
                    continue;
                Around &one = around[face[i]];
                ++one.corners;
                one.shortest = std::min(one.shortest, int(face.size()));
                for (int other : {last, next})
                    if (!one.beside.contains(other))
                        one.beside << other;
            }
        const double most = std::max(3e-6 * m_extent, 0.02 * double(m_options.width));
        QList<int> points = around.keys();
        std::sort(points.begin(), points.end());
        QHash<MeshEdge, QVector<int>> dropped; // Those each new edge passes.
        bool any = false;
        for (bool more = true; more;) {
            more = false;
            QSet<int> touched;
            for (int point : std::as_const(points)) {
                const Around one = around.value(point);
                if (m_gone[size_t(point)] || one.corners != 2 || one.beside.size() != 2 || one.shortest < 5 || touched.contains(point))
                    continue;
                const int a = one.beside[0], b = one.beside[1];
                const MeshEdge before = makeEdge(a, point), after = makeEdge(point, b), whole = makeEdge(a, b);
                const float share = m_shares.value(before);
                if (share <= 0 || share != m_shares.value(after) || edges.contains(whole))
                    continue;
                const Vec start(m_mesh.vertices[a]), here(m_mesh.vertices[point]), chord = Vec(m_mesh.vertices[b]) - start;
                if (std::min(length(here - start), length(here - start - chord)) > 2.5 * double(m_options.width))
                    continue;
                QVector<int> passed = dropped.value(before) + dropped.value(after);
                passed << point;
                const bool straight = std::all_of(passed.cbegin(), passed.cend(), [&](int v) {
                    const Vec off = Vec(m_mesh.vertices[v]) - start;
                    const double along = dot(off, chord) / std::max(1e-300, dot(chord, chord));
                    return along > 0 && along < 1 && length(off - chord * along) <= most;
                });
                if (!straight)
                    continue;
                m_gone[size_t(point)] = 1;
                m_shares.insert(whole, share);
                edges.insert(whole);
                dropped.insert(whole, passed);
                for (const auto &[end, other] : {std::pair{a, b}, {b, a}})
                    if (const auto found = around.find(end); found != around.end()) {
                        const qsizetype at = found->beside.indexOf(point);
                        if (at >= 0)
                            found->beside[at] = other;
                        --found->shortest;
                    }
                touched << a << b << point;
                any = more = true;
            }
        }
        return any;
    }

    // The bevel with the faces joined as they now are.
    bool attemptAt(int segments, Try *out) {
        BevelAsk ask;
        ask.shares = m_shares;
        ask.width = m_options.width;
        ask.segments = segments;
        ask.locally = true;
        ask.mesh.vertices = m_mesh.vertices;

        std::vector<int> size(size_t(m_weave.faces()), 0);
        for (int f = 0; f < m_weave.faces(); ++f)
            ++size[size_t(regionOf(f))];
        std::vector<Vec> sums(size_t(m_weave.faces()));
        for (int f = 0; f < m_weave.faces(); ++f)
            sums[size_t(regionOf(f))] = sums[size_t(regionOf(f))] + m_areas[size_t(f)];
        const auto inner = [&](int side) {
            return twin(side) >= 0 && !m_chosen[size_t(side)] && size[size_t(regionOf(faceOf(side)))] > 1
                && regionOf(faceOf(side)) == regionOf(faceOf(twin(side)));
        };
        std::vector<char> walked(size_t(m_weave.count()), 0);
        std::vector<QVector<int>> outlines(size_t(m_weave.faces())); // Of each region, by their number.
        QVector<int> regions; // In the order of their first faces.
        for (int start = 0; start < m_weave.count(); ++start) {
            if (walked[size_t(start)] || inner(start))
                continue;
            const int region = regionOf(faceOf(start));
            QVector<int> outline;
            int side = start;
            do {
                walked[size_t(side)] = 1;
                if (!m_gone[size_t(m_weave.from[size_t(side)])])
                    outline << m_weave.from[size_t(side)];
                side = m_weave.next(side);
                while (inner(side))
                    side = m_weave.next(twin(side));
            } while (side != start && outline.size() <= m_weave.count());
            if (outline.isEmpty())
                continue;
            if (outlines[size_t(region)].isEmpty())
                regions << region;
            outlines[size_t(region)] << int(ask.mesh.faces.size());
            ask.mesh.faces << outline;
            ask.regions << region;
            ask.normals << unit(sums[size_t(region)]).point();
        }

        // The outside first of each, and only what makes one flat face.
        for (int region : std::as_const(regions)) {
            if (size[size_t(region)] == 1)
                continue;
            QVector<int> &own = outlines[size_t(region)];
            QSet<int> seen;
            int outside = -1, outsides = 0;
            bool twice = false;
            for (int o : std::as_const(own)) {
                const Face corners = std::as_const(ask.mesh.faces)[o];
                Vec area;
                for (qsizetype i = 0; i < corners.size(); ++i) {
                    twice |= seen.contains(corners[i]);
                    seen.insert(corners[i]);
                    if (i > 0 && i + 1 < corners.size())
                        area = area + cross(Vec(m_mesh.vertices[corners[i]]) - Vec(m_mesh.vertices[corners[0]]),
                                            Vec(m_mesh.vertices[corners[i + 1]]) - Vec(m_mesh.vertices[corners[0]]));
                }
                if (dot(area, sums[size_t(region)]) > 0)
                    ++outsides, outside = o;
                twice |= corners.size() < 3;
            }
            if (twice || outsides != 1) {
                blockRegion(region);
                out->blockedMore = true;
                return false;
            }
            std::swap(own[0], own[own.indexOf(outside)]);
        }

        out->outlines = ask.mesh;
        out->cut = bevelCut(ask);
        const ShapeResult &shape = out->cut.shape;
        if (!shape.ok()) {
            // Alone, the faces are at least as they were given.
            for (int region : std::as_const(regions))
                if (size[size_t(region)] > 1) {
                    blockRegion(region);
                    out->blockedMore = true;
                }
            return false;
        }
        out->mesh.vertices = shape.mesh.vertices;
        const FaceList &cut = shape.mesh.faces;
        for (int region : std::as_const(regions)) {
            const QVector<int> &own = outlines[size_t(region)];
            if (own.size() == 1) {
                out->mesh.faces << cut[own[0]];
                continue;
            }
            const QVector<QVector<int>> polygons = filled(shape.mesh, own, sums[size_t(region)]);
            if (polygons.isEmpty()) {
                blockRegion(region);
                out->blockedMore = true;
                return false;
            }
            for (const QVector<int> &polygon : polygons)
                out->mesh.faces << polygon;
        }
        for (qsizetype f = ask.mesh.faces.size(); f < cut.size(); ++f)
            out->mesh.faces << cut[f];
        return true;
    }

    // An outline with holes as faces, laid on the plane it most nearly lies in
    // on a grid fine enough to lose nothing, where every turn is exact.
    static QVector<QVector<int>> filled(const PolyMesh &mesh, const QVector<int> &outlines, const Vec &normal) {
        const int drop = std::abs(normal.x) > std::abs(normal.y) ? (std::abs(normal.x) > std::abs(normal.z) ? 0 : 2)
                                                                 : (std::abs(normal.y) > std::abs(normal.z) ? 1 : 2);
        const bool turned = (drop == 0 ? normal.x : drop == 1 ? normal.y : normal.z) < 0;
        const int across = (drop + (turned ? 2 : 1)) % 3, up = (drop + (turned ? 1 : 2)) % 3;
        QVector<QVector<int>> loops;
        double low[2] = {1e300, 1e300}, high[2] = {-1e300, -1e300};
        for (int o : outlines) {
            loops << QVector<int>(mesh.faces[o]);
            for (int corner : std::as_const(loops.last()))
                for (int i = 0; i < 2; ++i) {
                    const double at = double(mesh.vertices[corner][i ? up : across]);
                    low[i] = std::min(low[i], at), high[i] = std::max(high[i], at);
                }
        }
        const double step = std::max({high[0] - low[0], high[1] - low[1], 1e-30}) / double(1 << 29);
        QHash<int, std::array<qint64, 2>> grid;
        for (const QVector<int> &loop : std::as_const(loops))
            for (int corner : loop) {
                const QVector3D &v = mesh.vertices[corner];
                grid.insert(corner, {qint64(std::llround((double(v[across]) - low[0]) / step)), qint64(std::llround((double(v[up]) - low[1]) / step))});
            }
        const auto turn = [&](int a, int b, int c) {
            const auto p = grid.value(a), q = grid.value(b), r = grid.value(c);
            const qint64 t = (q[0] - p[0]) * (r[1] - p[1]) - (q[1] - p[1]) * (r[0] - p[0]);
            return t > 0 ? 1 : t < 0 ? -1 : 0;
        };
        const auto distance = [&](int a, int b) {
            const auto p = grid.value(a), q = grid.value(b);
            return std::hypot(double(p[0] - q[0]), double(p[1] - q[1]));
        };
        return polygonsWithin(loops, turn, distance);
    }

    const PolyMesh &m_mesh;
    const BevelOptions &m_options;
    Weave m_weave;
    double m_extent;
    QVector<MeshEdge> m_edges;
    std::vector<Vec> m_areas, m_normals;
    std::vector<char> m_slivers;
    std::vector<int> m_up;         // Which faces are taken as one.
    std::vector<char> m_blocked;   // Those that aren't to be.
    std::vector<signed char> m_flat; // For each side what isFlat() found, or -1.
    std::vector<char> m_chosen;
    std::vector<char> m_gone; // The vertices left out.
    QHash<MeshEdge, float> m_shares;
    QHash<int, float> m_held;
};

// The mesh with each of the short edges by these corners drawn together into
// one point, but for those whose faces would turn over or fall in on
// themselves. A cut leaves such crumbs wherever it passes near a corner, and
// a bevel that has to go round one has no room there. False when there are none.
bool withoutCrumbs(PolyMesh *mesh, const QHash<int, float> &by, double most, const BevelOptions &options) {
    const Weave weave(*mesh);
    const auto at = [&](int v) { return Vec(std::as_const(mesh->vertices)[v]); };
    QHash<int, QVector<int>> sidesOf; // Leaving each point, of those near enough to matter.
    QSet<int> near;
    for (int s = 0; s < weave.count(); ++s)
        if (by.contains(weave.from[size_t(s)]))
            for (int i = weave.first[size_t(weave.faceOf[size_t(s)])]; i < weave.first[size_t(weave.faceOf[size_t(s)]) + 1]; ++i)
                near.insert(weave.from[size_t(i)]);
    std::vector<int> shorts;
    for (int s = 0; s < weave.count(); ++s) {
        const int a = weave.from[size_t(s)], b = weave.to(s);
        if (near.contains(a))
            sidesOf[a] << s;
        if (weave.twin[size_t(s)] > s && (by.contains(a) || by.contains(b)) && length(at(b) - at(a)) < most)
            shorts.push_back(s);
    }
    std::sort(shorts.begin(), shorts.end(), [&](int a, int b) {
        const double x = length(at(weave.to(a)) - at(weave.from[size_t(a)])), y = length(at(weave.to(b)) - at(weave.from[size_t(b)]));
        return x != y ? x < y : a < b;
    });
    const std::vector<Vec> areas = [&] {
        std::vector<Vec> all;
        for (int f = 0; f < weave.faces(); ++f)
            all.push_back(areaOf(*mesh, weave, f));
        return all;
    }();
    // How much of a corner a point is: how many of its edges are sharp, and
    // how far from straight on two of them are.
    const double limit = std::cos(double(options.angle) * 3.14159265358979323846 / 180);
    const auto cornered = [&](int v) {
        double sharp = 0;
        Vec sum;
        for (int s : std::as_const(sidesOf)[v]) {
            const int t = weave.twin[size_t(s)];
            if (t < 0)
                return 1e9;
            if (dot(unit(areas[size_t(weave.faceOf[size_t(s)])]), unit(areas[size_t(weave.faceOf[size_t(t)])])) < limit)
                sharp += 1, sum = sum + unit(at(weave.to(s)) - at(v));
        }
        return sharp == 2 ? 2 + length(sum) / 2.1 : sharp;
    };
    QHash<int, int> into;
    QSet<int> locked;
    for (int s : shorts) {
        int gone = weave.from[size_t(s)], kept = weave.to(s);
        if (locked.contains(gone) || locked.contains(kept))
            continue;
        const auto beside = [&](int v) {
            QSet<int> all;
            for (int side : std::as_const(sidesOf)[v])
                all << weave.to(side) << weave.from[size_t(weave.previous(side))];
            return all;
        };
        const QSet<int> a = beside(gone), b = beside(kept);
        // What both are beside may only be the third corner of a triangle
        // between them, or two faces would be left lying on each other.
        int thirds = 0;
        for (int side : {s, weave.twin[size_t(s)]})
            thirds += weave.next(weave.next(weave.next(side))) == side;
        if (QSet<int>(a).intersect(b).size() != thirds)
            continue;
        // Two corners in their own right are what the shape is: drawn
        // together, a thin plate would be none.
        if (std::min(cornered(gone), cornered(kept)) >= 3)
            continue;
        if (cornered(gone) > cornered(kept))
            std::swap(gone, kept);
        const auto holds = [&](int gone, int kept) {
            for (int side : std::as_const(sidesOf)[gone]) {
                const int f = weave.faceOf[size_t(side)];
                QVector<Vec> corners;
                for (int i = weave.first[size_t(f)]; i < weave.first[size_t(f) + 1]; ++i) {
                    const int v = weave.from[size_t(i)];
                    if (v != gone)
                        corners << at(v);
                    else if (weave.to(i) != kept && weave.from[size_t(weave.previous(i))] != kept)
                        corners << at(kept);
                }
                if (corners.size() < 3)
                    continue;
                Vec area;
                for (qsizetype i = 1; i + 1 < corners.size(); ++i)
                    area = area + cross(corners[i] - corners[0], corners[i + 1] - corners[0]);
                double longest = 0;
                longestOf(*mesh, weave, f, &longest);
                if (length(areas[size_t(f)]) > 1e-3 * longest && dot(unit(area), unit(areas[size_t(f)])) < 0.8)
                    return false;
            }
            return true;
        };
        if (!holds(gone, kept)) {
            if (cornered(kept) >= 3 || !holds(kept, gone))
                continue;
            std::swap(gone, kept);
        }
        into.insert(gone, kept);
        locked += a;
        locked += b;
        locked << gone << kept;
    }
    if (into.isEmpty())
        return false;
    PolyMesh out;
    out.vertices = mesh->vertices;
    std::vector<int> corners, faces;
    for (int f = 0; f < weave.faces(); ++f) {
        QVector<int> face;
        std::vector<int> own;
        for (int i = weave.first[size_t(f)]; i < weave.first[size_t(f) + 1]; ++i) {
            const int v = weave.from[size_t(i)], now = into.value(v, v);
            if (!face.isEmpty() && face.last() == now)
                continue;
            face << now, own.push_back(i);
        }
        if (face.size() > 1 && face.first() == face.last())
            face.removeLast(), own.pop_back();
        if (face.size() < 3)
            continue;
        out.faces << face;
        faces.push_back(f);
        corners.insert(corners.end(), own.begin(), own.end());
    }
    if (out.isEmpty() || !isValidMesh(out))
        return false;
    // Each keeps what it had, and an edge the most of what became it. The
    // points that went stay in the list, where no face uses them.
    const QVector<MeshEdge> before = mesh->attributes.isEmpty() ? QVector<MeshEdge>() : meshEdges(*mesh),
                            after = mesh->attributes.isEmpty() ? QVector<MeshEdge>() : meshEdges(out);
    for (const Attribute &old : std::as_const(mesh->attributes)) {
        Attribute now{old.name, old.on, old.type, {}};
        const int width = old.width();
        const auto take = [&](const std::vector<int> &from) {
            for (int one : from)
                for (int c = 0; c < width; ++c)
                    now.values << old.values[qsizetype(one) * width + c];
        };
        if (old.on == AttributeOn::Point) {
            now.values = old.values;
        } else if (old.on == AttributeOn::Face) {
            take(faces);
        } else if (old.on == AttributeOn::Corner) {
            take(corners);
        } else {
            now.values.fill(0, after.size() * width);
            for (qsizetype e = 0; e < before.size(); ++e) {
                const qsizetype to = edgeNumber(after, makeEdge(into.value(before[e].a, before[e].a), into.value(before[e].b, before[e].b)));
                for (int c = 0; to >= 0 && c < width; ++c)
                    now.values[to * width + c] = std::max(now.values[to * width + c], old.values[e * width + c]);
            }
        }
        out.attributes << now;
    }
    *mesh = out;
    return true;
}

// The mesh with a point put in the middle of each long bevelled edge that has
// an end with no room, so that what is in the way of the one end narrows the
// bevel there and not all along it. False when there are none.
bool withHalves(PolyMesh *mesh, const QHash<int, float> &held, const QHash<MeshEdge, float> &shares, double least) {
    QVector<MeshEdge> edges;
    for (auto it = shares.cbegin(); it != shares.cend(); ++it)
        if ((held.value(it.key().a, 1) < 0.95f || held.value(it.key().b, 1) < 0.95f)
            && length(Vec(mesh->vertices.at(it.key().a)) - Vec(mesh->vertices.at(it.key().b))) > least)
            edges << it.key();
    if (edges.isEmpty())
        return false;
    std::sort(edges.begin(), edges.end(), [](const MeshEdge &x, const MeshEdge &y) { return x.a != y.a ? x.a < y.a : x.b < y.b; });
    const PolyMesh before = *mesh;
    Origins origins = Origins::same(before);
    QHash<MeshEdge, int> middle;
    for (const MeshEdge &edge : std::as_const(edges)) {
        middle.insert(edge, int(mesh->vertices.size()));
        mesh->vertices << (before.vertices[edge.a] + before.vertices[edge.b]) / 2;
        if (!before.attributes.isEmpty())
            origins.addVertexAmong({edge.a, edge.b});
    }
    FaceList faces;
    for (const Face face : before.faces) {
        QVector<int> corners;
        for (qsizetype i = 0; i < face.size(); ++i) {
            corners << face[i];
            if (const int point = middle.value(makeEdge(face[i], face[(i + 1) % face.size()]), -1); point >= 0)
                corners << point;
        }
        faces << corners;
    }
    mesh->faces = faces;
    carry(before, mesh, origins);
    return true;
}

} // namespace

EdgeResult bevelled(const PolyMesh &mesh, const BevelOptions &options) {
    Beveller first(mesh, options);
    EdgeResult result = first.run();
    if (result.came == EdgeResult::Failed || result.came == EdgeResult::NoEdges || result.came == EdgeResult::NoMarks)
        return result;
    // Where there was no room, what is tiny beside the width is put out of the
    // way, larger things each time, as long as that helps.
    QHash<int, float> held = first.held();
    QHash<MeshEdge, float> shares = first.shares();
    double lost = first.lost();
    PolyMesh tidy = mesh;
    // How often it may begin again, fewer times the longer each one takes.
    qint64 tries = std::clamp<qint64>(500000 / std::max<qint64>(1, mesh.faces.size()), 2, 24);
    const auto tryWith = [&](const PolyMesh &next, double enough) {
        --tries;
        Beveller again(next, options);
        const EdgeResult better = again.run();
        if ((better.came != EdgeResult::Made && better.came != result.came) || again.lost() > lost * enough || !isValidMesh(better.mesh)
            || (isClosedMesh(mesh) && !isClosedMesh(better.mesh)))
            return false;
        tidy = next, result = better, held = again.held(), shares = again.shares(), lost = again.lost();
        return true;
    };
    for (double share = 0.1; share < 1 && !held.isEmpty() && tries > 1;) {
        PolyMesh next = tidy;
        if (!withoutCrumbs(&next, held, share * double(options.width), options) || !tryWith(next, 0.999))
            share *= 2;
    }
    while (!held.isEmpty() && tries > 0) {
        PolyMesh next = tidy;
        if (!withHalves(&next, held, shares, 3 * double(options.width)) || !tryWith(next, 0.95))
            break;
    }
    if (result.came != EdgeResult::TooMany || result.mesh != mesh)
        carryByPlace({&mesh}, &result.mesh);
    if (!isValidMesh(result.mesh) || (isClosedMesh(mesh) && !isClosedMesh(result.mesh))) {
        result.mesh = mesh;
        result.least = 1;
        result.came = EdgeResult::Failed;
    }
    return result;
}

// Solidify.

namespace {

// Which way a corner goes to be a unit from each of the planes beside it,
// each a normal and a weight: as near as there is, and no further along the
// planes than it has to.
Vec cornerWay(const std::pair<Vec, double> *planes, int count) {
    double m[3][3] = {}, turn[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, right[3] = {}, whole = 0;
    for (int plane = 0; plane < count; ++plane) {
        const auto &[n, weight] = planes[plane];
        const double c[3] = {n.x, n.y, n.z};
        for (int i = 0; i < 3; ++i) {
            right[i] += weight * c[i];
            for (int j = 0; j < 3; ++j)
                m[i][j] += weight * c[i] * c[j];
        }
        whole += weight;
    }
    if (!(whole > 0))
        return {};
    // Turned to its own axes, two at a time.
    for (int round = 0; round < 30; ++round)
        for (int p = 0; p < 2; ++p)
            for (int q = p + 1; q < 3; ++q) {
                if (std::abs(m[p][q]) < 1e-15 * whole)
                    continue;
                const double angle = 0.5 * std::atan2(2 * m[p][q], m[q][q] - m[p][p]), c = std::cos(angle), s = std::sin(angle);
                for (int k = 0; k < 3; ++k) {
                    const double a = m[k][p], b = m[k][q];
                    m[k][p] = c * a - s * b, m[k][q] = s * a + c * b;
                }
                for (int k = 0; k < 3; ++k) {
                    const double a = m[p][k], b = m[q][k];
                    m[p][k] = c * a - s * b, m[q][k] = s * a + c * b;
                }
                for (int k = 0; k < 3; ++k) {
                    const double a = turn[k][p], b = turn[k][q];
                    turn[k][p] = c * a - s * b, turn[k][q] = s * a + c * b;
                }
            }
    Vec way;
    for (int i = 0; i < 3; ++i) {
        if (m[i][i] < 1e-3 * whole)
            continue;
        const Vec axis(turn[0][i], turn[1][i], turn[2][i]);
        way = way + axis * (dot(axis, Vec(right[0], right[1], right[2])) / m[i][i]);
    }
    return way;
}

// The furthest a corner goes for every unit of thickness: at a fold so sharp
// that it would take more, the wall is thinner instead of a spike.
constexpr double furthestCorner = 4;

} // namespace

EdgeResult solidified(const PolyMesh &mesh, const SolidifyOptions &options) {
    EdgeResult result;
    result.mesh = mesh;
    const double thickness = double(options.thickness), side = std::clamp(double(options.side), -1.0, 1.0);
    if (!(thickness > 0) || mesh.isEmpty())
        return result;
    const Weave weave(mesh);
    const int points = int(mesh.vertices.size()), faces = weave.faces();
    std::vector<Vec> areas;
    for (int f = 0; f < faces; ++f)
        areas.push_back(areaOf(mesh, weave, f));
    const std::vector<char> slivers = sliversOf(mesh, weave, areas);

    // The planes beside each corner, one after the other: those of corner v from
    // begin[v] on. Where each side's goes is told first, so that all can be worked
    // out at once.
    std::vector<int> begin(size_t(points) + 1, 0), placeOf(size_t(weave.count()), -1);
    for (int s = 0; s < weave.count(); ++s)
        if (!slivers[size_t(weave.faceOf[size_t(s)])])
            ++begin[size_t(weave.from[size_t(s)]) + 1];
    std::partial_sum(begin.begin(), begin.end(), begin.begin());
    std::vector<int> next(begin.begin(), begin.end() - 1);
    for (int s = 0; s < weave.count(); ++s)
        if (!slivers[size_t(weave.faceOf[size_t(s)])])
            placeOf[size_t(s)] = next[size_t(weave.from[size_t(s)])]++;
    std::vector<std::pair<Vec, double>> planes(static_cast<size_t>(begin.back()));
    inRuns(weave.count(), 8000, [&](qsizetype from, qsizetype to, int) {
        for (int s = int(from); s < int(to); ++s) {
            if (placeOf[size_t(s)] < 0)
                continue;
            const Vec here(mesh.vertices[weave.from[size_t(s)]]);
            const Vec out = Vec(mesh.vertices[weave.to(s)]) - here, in = Vec(mesh.vertices[weave.from[size_t(weave.previous(s))]]) - here;
            const Vec normal = unit(areas[size_t(weave.faceOf[size_t(s)])]);
            double angle = std::atan2(dot(cross(out, in), normal), dot(out, in));
            if (angle < 0)
                angle += 2 * 3.14159265358979323846;
            planes[size_t(placeOf[size_t(s)])] = {normal, angle};
        }
    });
    std::vector<Vec> ways(static_cast<size_t>(points));
    inRuns(points, 2000, [&](qsizetype from, qsizetype to, int) {
        for (int v = int(from); v < int(to); ++v) {
            const std::pair<Vec, double> *beside = planes.data() + begin[size_t(v)];
            const int count = begin[size_t(v) + 1] - begin[size_t(v)];
            Vec mean;
            for (int plane = 0; plane < count; ++plane)
                mean = mean + beside[plane].first * beside[plane].second;
            ways[size_t(v)] = unit(mean);
            if (!options.even)
                continue;
            Vec way = cornerWay(beside, count);
            if (const double l = length(way); l > furthestCorner)
                way = way * (furthestCorner / l);
            if (length(way) > 0)
                ways[size_t(v)] = way;
        }
    });

    // Nothing may move so far that a side of a face turns round, or the face
    // turns over. Where the two ends of a side go nearly the same way, as
    // round a curve with a facet narrower than the wall takes off it, or the
    // side is shorter than the wall is thick, as in a plate too thin to be
    // hollow, they meet halfway and stay together. Otherwise both move less.
    const double front = thickness * (1 + side) / 2, behind = -thickness * (1 - side) / 2;
    PolyMesh made;
    made.vertices.reserve(qsizetype(points) * 2);
    struct Wall {
        double far;
        std::vector<int> up;                   // Which corners are together,
        std::vector<std::vector<int>> members; // and all of each lot by one of them, or none where it is alone.
        std::vector<Vec> place;
        std::vector<char> moved;
        int of(int v) {
            while (up[size_t(v)] != v)
                v = up[size_t(v)] = up[size_t(up[size_t(v)])];
            return v;
        }
        const Vec &at(int v) { return place[size_t(of(v))]; }
    };
    for (double far : {front, behind}) {
        if (far == 0) {
            made.vertices += mesh.vertices;
            continue;
        }
        Wall wall{far, std::vector<int>(size_t(points)), {}, {}, {}};
        std::iota(wall.up.begin(), wall.up.end(), 0);
        wall.members.resize(size_t(points));
        wall.place.reserve(size_t(points));
        for (int v = 0; v < points; ++v)
            wall.place.push_back(Vec(mesh.vertices[v]) + ways[size_t(v)] * far);
        const auto giveWay = [&](int v, double by) {
            v = wall.of(v);
            Vec home = wall.members[size_t(v)].empty() ? Vec() + Vec(mesh.vertices[v]) : Vec();
            for (int one : wall.members[size_t(v)])
                home = home + Vec(mesh.vertices[one]) * (1.0 / double(wall.members[size_t(v)].size()));
            wall.place[size_t(v)] = home + (wall.place[size_t(v)] - home) * by;
            wall.moved[size_t(v)] = 1;
        };
        std::vector<char> active(size_t(faces), 1);
        for (int round = 0; round < 200; ++round) {
            wall.moved.assign(size_t(points), 0);
            for (int f = 0; f < faces; ++f) {
                if (!active[size_t(f)] || slivers[size_t(f)])
                    continue;
                const int begin = weave.first[size_t(f)], end = weave.first[size_t(f) + 1];
                bool turned = false;
                for (int s = begin; s < end; ++s) {
                    const int a = weave.from[size_t(s)], b = weave.to(s);
                    int x = wall.of(a), y = wall.of(b);
                    if (x == y)
                        continue;
                    const Vec along = Vec(mesh.vertices[b]) - Vec(mesh.vertices[a]);
                    const double l2 = dot(along, along), left = dot(wall.at(b) - wall.at(a), along);
                    if (left > 0.05 * l2 * 0.9999)
                        continue;
                    turned = true;
                    if (dot(unit(ways[size_t(a)]), unit(ways[size_t(b)])) > 0.8 || l2 < thickness * thickness) {
                        for (int one : {x, y})
                            if (wall.members[size_t(one)].empty())
                                wall.members[size_t(one)].push_back(one);
                        std::vector<int> &more = wall.members[size_t(x)], &less = wall.members[size_t(y)];
                        const double share = double(more.size()) / double(more.size() + less.size());
                        const Vec middle = wall.place[size_t(x)] * share + wall.place[size_t(y)] * (1 - share);
                        if (more.size() < less.size())
                            std::swap(x, y);
                        std::vector<int> &into = wall.members[size_t(x)], &from = wall.members[size_t(y)];
                        into.insert(into.end(), from.begin(), from.end());
                        from.clear();
                        wall.up[size_t(y)] = x;
                        wall.place[size_t(x)] = middle;
                        wall.moved[size_t(x)] = 1;
                        continue;
                    }
                    const double by = std::max(0.5, 0.95 / (1 - left / l2));
                    giveWay(a, by);
                    giveWay(b, by);
                }
                if (turned)
                    continue;
                Vec area;
                const Vec origin = wall.at(weave.from[size_t(begin)]);
                for (int s = begin + 1; s + 1 < end; ++s)
                    area = area + cross(wall.at(weave.from[size_t(s)]) - origin, wall.at(weave.from[size_t(s) + 1]) - origin);
                // One that is drawn together altogether faces no way at all.
                if (dot(area, areas[size_t(f)]) > -1e-6 * dot(areas[size_t(f)], areas[size_t(f)]))
                    continue;
                QSet<int> theirs;
                for (int s = begin; s < end; ++s)
                    theirs << wall.of(weave.from[size_t(s)]);
                for (int one : std::as_const(theirs))
                    giveWay(one, 0.85);
            }
            std::fill(active.begin(), active.end(), 0);
            bool any = false;
            for (int s = 0; s < weave.count(); ++s)
                if (wall.moved[size_t(wall.of(weave.from[size_t(s)]))])
                    active[size_t(weave.faceOf[size_t(s)])] = 1, any = true;
            if (!any)
                break;
        }
        for (int v = 0; v < points; ++v) {
            made.vertices << wall.at(v).point();
            // How far it went the way it was to go, of all there was to go.
            const Vec way = ways[size_t(v)] * far;
            if (const double whole = dot(way, way); whole > 0)
                result.least = std::min(result.least, std::max(0.0f, float(dot(wall.at(v) - Vec(mesh.vertices[v]), way) / whole)));
        }
    }

    Origins origins = Origins::same(mesh);
    const bool carries = !mesh.attributes.isEmpty();
    for (int v = 0; v < points; ++v)
        if (carries)
            origins.addVertex(v);
    made.faces = mesh.faces;
    for (int f = 0; f < faces; ++f) {
        QVector<int> face = mesh.faces[f];
        std::reverse(face.begin(), face.end());
        for (int &corner : face)
            corner += points;
        made.faces << face;
        if (carries)
            origins.addFace(f);
    }
    if (options.rims) {
        // A side is on the rim when nothing goes back along it; where more
        // than two faces meet, that is however many are left over.
        QHash<QPair<int, int>, int> ways;
        for (int s = 0; s < weave.count(); ++s)
            if (weave.twin[size_t(s)] < 0)
                ++ways[{weave.from[size_t(s)], weave.to(s)}];
        for (int s = 0; s < weave.count(); ++s) {
            if (weave.twin[size_t(s)] >= 0)
                continue;
            const int a = weave.from[size_t(s)], b = weave.to(s);
            if (ways.value({a, b}) <= 0)
                continue; // It went with one before.
            if (const auto back = ways.find({b, a}); back != ways.end() && *back > 0) {
                --*back;
                --ways[{a, b}];
                continue;
            }
            --ways[{a, b}];
            made.faces << QVector<int>{b, a, a + points, b + points};
            if (carries)
                origins.addFace(weave.faceOf[size_t(s)]);
        }
    }
    carry(mesh, &made, origins);
    result.mesh = made;
    return result;
}
