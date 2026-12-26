#include "remesh.h"

#include <QHash>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <numeric>
#include <queue>

#include "attributes.h"
#include "gridsurface.h"
#include "meshshape.h"
#include "parallel.h"
#include "topology.h"
#include "trianglecontact.h"

namespace {
using V = QVector3D;
constexpr float inf = std::numeric_limits<float>::infinity();

float dot(const V &a, const V &b) { return V::dotProduct(a, b); }
V cross(const V &a, const V &b) { return V::crossProduct(a, b); }

QString numberText(double value) { return QString::number(value, 'g', 3); }

struct Extent {
    V low{inf, inf, inf}, high{-inf, -inf, -inf};
    explicit Extent(const PolyMesh &mesh) {
        for (const V &p : mesh.vertices)
            for (int i = 0; i < 3; ++i) {
                low[i] = std::min(low[i], p[i]);
                high[i] = std::max(high[i], p[i]);
            }
    }
    V size() const { return high - low; }
    float longest() const { return std::max({size().x(), size().y(), size().z()}); }
};

// The mesh cut into triangles, and what each was cut from.
struct Cut {
    std::vector<std::array<int, 3>> triangles; // The mesh's vertices.
    std::vector<int> face;
};
Cut cutUp(const PolyMesh &mesh) {
    std::vector<Cut> parts(static_cast<size_t>(mostRuns()));
    inRuns(mesh.faces.size(), 20000, [&](qsizetype begin, qsizetype end, int run) {
        Cut &part = parts[size_t(run)];
        for (qsizetype f = begin; f < end; ++f) {
            const Face face = mesh.faces.at(f);
            if (face.size() == 3) {
                part.triangles.push_back({face[0], face[1], face[2]});
                part.face.push_back(int(f));
                continue;
            }
            for (const auto &triangle : faceTriangles(mesh, int(f))) {
                part.triangles.push_back(triangle);
                part.face.push_back(int(f));
            }
        }
    });
    Cut all;
    for (const Cut &part : parts) {
        all.triangles.insert(all.triangles.end(), part.triangles.begin(), part.triangles.end());
        all.face.insert(all.face.end(), part.face.begin(), part.face.end());
    }
    return all;
}

// How much each corner of a triangle counts at a point in its plane: below 0
// for one the point is beyond.
std::array<float, 3> sharesAt(const V &a, const V &b, const V &c, const V &p) {
    const V n = cross(b - a, c - a);
    const float whole = n.lengthSquared();
    if (whole < 1e-30f)
        return {1, 0, 0};
    const float v = dot(cross(c - p, a - p), n) / whole, w = dot(cross(a - p, b - p), n) / whole;
    return {1 - v - w, v, w};
}

// Gives a mesh the values of the one it was made from, by the nearest place on
// its surface.
class Values {
public:
    // Without finding, it can only tell which edges part the values.
    Values(const PolyMesh &before, const Cut &cut, bool finding) : m_before(before), m_cut(cut) {
        m_starts.reserve(size_t(before.faces.size()));
        int corner = 0;
        for (const Face face : before.faces) {
            m_starts.push_back(corner);
            corner += int(face.size());
        }
        if (!finding)
            return;
        // Three points of its own for every triangle, so that one found in the
        // tree tells which it was.
        for (const auto &triangle : cut.triangles)
            for (int vertex : triangle) {
                m_corners << int(m_points.size());
                m_points << before.vertices.at(vertex);
            }
        m_order = TriangleTree::sorted(m_points, m_corners);
        m_tree = std::make_unique<TriangleTree>(m_points, m_order, false);
    }

    // The triangle nearest to a point, or -1 when none is within reach.
    int nearest(const V &point, float within, V *on = nullptr) const {
        int found = -1;
        m_tree->distance(point, within, &found);
        if (found < 0)
            return -1;
        if (on) {
            const V *t = m_tree->triangle(found);
            *on = closest(t[0], t[1], t[2], point);
        }
        return m_order.corners.at(3 * found) / 3;
    }

    QStringList carryTo(PolyMesh *after) const {
        QStringList lost;
        after->attributes.clear();
        QVector<const Attribute *> from;
        bool corners = false;
        for (const Attribute &old : m_before.attributes) {
            if (old.on == AttributeOn::Edge) {
                lost << old.name;
                continue;
            }
            from << &old;
            after->attributes << Attribute{old.name, old.on, old.type, {}};
            corners |= old.on == AttributeOn::Corner;
        }
        if (from.isEmpty())
            return lost;
        const PolyMesh &read = *after;
        std::vector<float *> to;
        for (Attribute &attribute : after->attributes) {
            attribute.values.fill(0, countOn(read, attribute.on) * attribute.width());
            to.push_back(attribute.values.data());
        }
        const auto put = [&](qsizetype a, const std::array<qsizetype, 3> &places, std::array<float, 3> shares, float *out) {
            const Attribute &old = *from[a];
            const float *values = old.values.constData();
            const int width = old.width();
            if (!old.blends()) {
                const size_t most = size_t(std::max_element(shares.begin(), shares.end()) - shares.begin());
                std::copy_n(values + places[most] * width, width, out);
                return;
            }
            for (int w = 0; w < width; ++w)
                out[w] = values[places[0] * width + w] * shares[0] + values[places[1] * width + w] * shares[1] + values[places[2] * width + w] * shares[2];
        };
        const auto inside = [](std::array<float, 3> shares) {
            float sum = 0;
            for (float &share : shares)
                sum += share = std::max(share, 0.0f);
            for (float &share : shares)
                share /= std::max(sum, 1e-20f);
            return shares;
        };
        inRuns(after->vertices.size(), 5000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype v = begin; v < end; ++v) {
                const V at = read.vertices.at(v);
                const int triangle = nearest(at, inf);
                if (triangle < 0)
                    continue;
                const auto &points = m_cut.triangles[size_t(triangle)];
                const auto shares = inside(sharesAt(m_before.vertices.at(points[0]), m_before.vertices.at(points[1]), m_before.vertices.at(points[2]), at));
                for (qsizetype a = 0; a < from.size(); ++a)
                    if (from[a]->on == AttributeOn::Point)
                        put(a, {points[0], points[1], points[2]}, shares, to[size_t(a)] + v * from[a]->width());
            }
        });
        const std::vector<int> islands = corners ? islandsOf(from) : std::vector<int>();
        std::vector<int> starts;
        int corner = 0;
        for (const Face face : read.faces) {
            starts.push_back(corner);
            corner += int(face.size());
        }
        inRuns(after->faces.size(), 5000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype f = begin; f < end; ++f) {
                const V middle = faceCenter(read, int(f));
                const int home = nearest(middle, inf);
                if (home < 0)
                    continue;
                for (qsizetype a = 0; a < from.size(); ++a)
                    if (from[a]->on == AttributeOn::Face)
                        std::copy_n(from[a]->values.constData() + qsizetype(m_cut.face[size_t(home)]) * from[a]->width(), from[a]->width(),
                                    to[size_t(a)] + f * from[a]->width());
                if (!corners)
                    continue;
                const Face face = read.faces.at(f);
                for (qsizetype c = 0; c < face.size(); ++c) {
                    const V at = read.vertices.at(face[c]);
                    // A face over a seam goes on from the side its middle is
                    // on, past the edge, rather than across the whole picture.
                    int triangle = nearest(at + (middle - at) * 0.02f, inf);
                    const bool over = triangle < 0 || islands[size_t(triangle)] != islands[size_t(home)];
                    if (over)
                        triangle = home;
                    const auto &points = m_cut.triangles[size_t(triangle)];
                    auto shares = sharesAt(m_before.vertices.at(points[0]), m_before.vertices.at(points[1]), m_before.vertices.at(points[2]), at);
                    if (!over || std::any_of(shares.begin(), shares.end(), [](float share) { return std::abs(share) > 4; }))
                        shares = inside(shares);
                    const Face old = m_before.faces.at(m_cut.face[size_t(triangle)]);
                    std::array<qsizetype, 3> places;
                    for (size_t k = 0; k < 3; ++k)
                        places[k] = m_starts[size_t(m_cut.face[size_t(triangle)])] + old.indexOf(points[k]);
                    for (qsizetype a = 0; a < from.size(); ++a)
                        if (from[a]->on == AttributeOn::Corner)
                            put(a, places, shares, to[size_t(a)] + (starts[size_t(f)] + c) * from[a]->width());
                }
            }
        });
        return lost;
    }

    // Whether the values on corners differ on the two sides of an edge.
    bool parted(const QVector<const Attribute *> &attributes, int faceA, int faceB, int p, int q) const {
        for (const Attribute *attribute : attributes) {
            if (attribute->on != AttributeOn::Corner)
                continue;
            const int width = attribute->width();
            for (int vertex : {p, q}) {
                const float *a = attribute->values.constData() + (m_starts[size_t(faceA)] + m_before.faces.at(faceA).indexOf(vertex)) * width;
                const float *b = attribute->values.constData() + (m_starts[size_t(faceB)] + m_before.faces.at(faceB).indexOf(vertex)) * width;
                for (int w = 0; w < width; ++w)
                    if (std::abs(a[w] - b[w]) > 1e-5f)
                        return true;
            }
        }
        return false;
    }

private:
    static V closest(const V &a, const V &b, const V &c, const V &p) {
        const auto shares = sharesAt(a, b, c, p);
        if (shares[0] >= 0 && shares[1] >= 0 && shares[2] >= 0)
            return a * shares[0] + b * shares[1] + c * shares[2];
        V best = a;
        float least = inf;
        for (const auto &[from, to] : {std::pair{a, b}, std::pair{b, c}, std::pair{c, a}}) {
            const V along = to - from;
            const V on = from + along * std::clamp(dot(p - from, along) / std::max(along.lengthSquared(), 1e-30f), 0.0f, 1.0f);
            if (const float away = (on - p).lengthSquared(); away < least)
                least = away, best = on;
        }
        return best;
    }

    // Which triangles hang together by their corners' values, by a number.
    std::vector<int> islandsOf(const QVector<const Attribute *> &attributes) const {
        std::vector<int> root(static_cast<size_t>(m_before.faces.size()));
        std::iota(root.begin(), root.end(), 0);
        const auto find = [&](int f) {
            while (root[size_t(f)] != f)
                f = root[size_t(f)] = root[size_t(root[size_t(f)])];
            return f;
        };
        QHash<quint64, int> beside;
        beside.reserve(m_before.faces.cornerCount());
        for (int f = 0; f < m_before.faces.size(); ++f) {
            const Face face = m_before.faces.at(f);
            for (qsizetype c = 0; c < face.size(); ++c) {
                const int p = face[c], q = face[(c + 1) % face.size()];
                const quint64 key = quint64(quint32(std::min(p, q))) << 32 | quint32(std::max(p, q));
                const auto other = beside.constFind(key);
                if (other == beside.constEnd())
                    beside.insert(key, f);
                else if (!parted(attributes, *other, f, p, q))
                    root[size_t(find(f))] = find(*other);
            }
        }
        std::vector<int> islands;
        islands.reserve(m_cut.face.size());
        for (int f : m_cut.face)
            islands.push_back(find(f));
        return islands;
    }

    const PolyMesh &m_before;
    const Cut &m_cut;
    QVector<V> m_points;
    QVector<int> m_corners;
    TriangleTree::Order m_order;
    std::unique_ptr<TriangleTree> m_tree;
    std::vector<int> m_starts;
};

// Where the lines of a grid along one axis pass through the surface.
struct Crossings {
    struct Crossing {
        float at;    // Along the line, in cells.
        qint8 turns; // 1 where the line goes in, -1 where it comes out.
    };
    std::vector<qint64> firstOf;
    std::vector<Crossing> list;
};

struct Grid {
    V origin;
    double size;
    std::array<int, 3> count; // Of nodes, along x, y and z.
    qint64 nodes() const { return qint64(count[0]) * count[1] * count[2]; }
    qint64 at(int x, int y, int z) const { return x + qint64(count[0]) * (y + qint64(count[1]) * z); }
};

// Goes over the triangles as a printer of pictures would, looking along the
// axis: each line that isn't outside any of its three sides passes through it.
// A side two triangles share is worked out the same way for both, so a line
// close to it goes through the one or the other and never both or neither.
Crossings crossingsAlong(int axis, const Grid &grid, const PolyMesh &mesh, const Cut &cut) {
    const int u = (axis + 1) % 3, v = (axis + 2) % 3;
    struct Found {
        qint64 line;
        float at;
        qint8 turns;
    };
    const auto place = [&](int vertex, int along) { return (double(mesh.vertices.at(vertex)[along]) - double(grid.origin[along])) / grid.size; };
    std::vector<std::vector<Found>> parts(static_cast<size_t>(mostRuns()));
    inRuns(qsizetype(cut.triangles.size()), 2000, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype t = begin; t < end; ++t) {
            const auto &corners = cut.triangles[size_t(t)];
            double x[3], y[3], z[3];
            for (int k = 0; k < 3; ++k)
                x[k] = place(corners[size_t(k)], u), y[k] = place(corners[size_t(k)], v), z[k] = place(corners[size_t(k)], axis);
            const double area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
            if (area == 0)
                continue;
            const double turn = area > 0 ? 1 : -1;
            const int lowX = std::max(0, int(std::ceil(std::min({x[0], x[1], x[2]})))), highX = std::min(grid.count[size_t(u)] - 1, int(std::floor(std::max({x[0], x[1], x[2]}))));
            const int lowY = std::max(0, int(std::ceil(std::min({y[0], y[1], y[2]})))), highY = std::min(grid.count[size_t(v)] - 1, int(std::floor(std::max({y[0], y[1], y[2]}))));
            for (int j = lowY; j <= highY; ++j)
                for (int i = lowX; i <= highX; ++i) {
                    double side[3];
                    bool within = true;
                    for (int k = 0; k < 3 && within; ++k) {
                        // The side across from corner k, from its lower vertex
                        // to its higher whichever triangle asks.
                        int a = (k + 1) % 3, b = (k + 2) % 3;
                        double sign = turn;
                        if (corners[size_t(a)] > corners[size_t(b)])
                            std::swap(a, b), sign = -sign;
                        const double way = (x[b] - x[a]) * (j - y[a]) - (y[b] - y[a]) * (i - x[a]);
                        side[k] = sign * way;
                        within = side[k] > 0 || (way == 0 && sign > 0);
                    }
                    if (!within)
                        continue;
                    const double at = (side[0] * z[0] + side[1] * z[1] + side[2] * z[2]) / std::abs(area);
                    // One facing back along the line is where it goes in.
                    parts[size_t(run)].push_back({i + qint64(grid.count[size_t(u)]) * j, float(at), qint8(area > 0 ? -1 : 1)});
                }
        }
    });
    Crossings all;
    const qint64 lines = qint64(grid.count[size_t(u)]) * grid.count[size_t(v)];
    all.firstOf.assign(size_t(lines) + 1, 0);
    for (const auto &part : parts)
        for (const Found &found : part)
            ++all.firstOf[size_t(found.line) + 1];
    for (size_t line = 1; line <= size_t(lines); ++line)
        all.firstOf[line] += all.firstOf[line - 1];
    all.list.resize(size_t(all.firstOf.back()));
    std::vector<qint64> next(all.firstOf.begin(), all.firstOf.end() - 1);
    for (const auto &part : parts)
        for (const Found &found : part)
            all.list[size_t(next[size_t(found.line)]++)] = {found.at, found.turns};
    inRuns(lines, 4000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype line = begin; line < end; ++line)
            std::sort(all.list.begin() + all.firstOf[size_t(line)], all.list.begin() + all.firstOf[size_t(line) + 1],
                      [](const auto &a, const auto &b) { return a.at != b.at ? a.at < b.at : a.turns > b.turns; });
    });
    return all;
}

using Bits = std::vector<quint64>;
} // namespace

float usualRemeshSize(const PolyMesh &mesh) { return Extent(mesh).longest() / 80; }

Remeshed remeshed(const PolyMesh &mesh, float size) {
    if (!mesh.shapes.isEmpty()) {
        Remeshed made = remeshed(withShapesLent(mesh), size);
        takeShapesBack(&made.mesh);
        return made;
    }
    Remeshed result;
    const Extent extent(mesh);
    if (mesh.isEmpty() || !(extent.longest() > 0)) {
        result.why = "open";
        result.error = "it has no shape to make anew";
        return result;
    }
    if (!(size > 0) || !std::isfinite(size)) {
        result.why = "fine";
        result.error = "the size of a face must be above 0";
        return result;
    }
    const Cut cut = cutUp(mesh);
    double area = 0;
    for (const auto &t : cut.triangles)
        area += double(cross(mesh.vertices.at(t[1]) - mesh.vertices.at(t[0]), mesh.vertices.at(t[2]) - mesh.vertices.at(t[0])).length()) / 2;
    // About one and a half faces to a square of the size, as the faces lie
    // across the grid at every angle.
    const double faces = 1.5 * area / double(size) / double(size);
    const V box = extent.size();
    double nodes = 1;
    for (int i = 0; i < 3; ++i)
        nodes *= double(box[i]) / double(size) + 4;
    if (faces > maxRemeshedFaces || nodes > maxRemeshGrid) {
        const double least = double(size) * std::max(std::sqrt(faces / maxRemeshedFaces), std::cbrt(nodes / maxRemeshGrid)) * 1.02;
        result.why = "fine";
        result.error = QString("a size of %1 would make about %2 faces, and a remesh makes at most %3: the least size for it is %4")
                           .arg(numberText(size), QString::number(qint64(faces)), QString::number(maxRemeshedFaces), numberText(least));
        return result;
    }
    if (size > extent.longest() / 2) {
        result.why = "coarse";
        result.error = QString("a size of %1 is too coarse for something %2 across: give at most %3")
                           .arg(numberText(size), numberText(extent.longest()), numberText(extent.longest() / 8));
        return result;
    }

    // No node may lie on a flat side of the mesh, so the grid begins at an odd
    // place, a different one along each axis.
    Grid grid;
    grid.size = size;
    const std::array<double, 3> odd{0.4371, 0.5613, 0.4817};
    for (int i = 0; i < 3; ++i) {
        const double steps = double(box[i]) / grid.size;
        grid.count[size_t(i)] = int(std::ceil(steps)) + 4;
        // The same space left over on both sides, so that what is symmetric
        // stays nearly so.
        grid.origin[i] = float(double(extent.low[i]) - (1 + odd[size_t(i)] * 0.5 + (std::ceil(steps) - steps) / 2) * grid.size);
    }
    std::array<Crossings, 3> crossings;
    for (int axis = 0; axis < 3; ++axis)
        crossings[size_t(axis)] = crossingsAlong(axis, grid, mesh, cut);

    // Which nodes are inside: those the surface goes round. A closed one says so
    // the same along every line; one with holes is asked from six sides, and the
    // most have it.
    const bool closed = isClosedMesh(mesh);
    GridNodes marked{grid.count, Bits(size_t(grid.nodes() / 64 + 1), 0)};
    Bits &in = marked.in;
    const auto lineOf = [&](int axis, int a, int b) { return size_t(a + qint64(grid.count[size_t((axis + 1) % 3)]) * b); };
    const int nx = grid.count[0], ny = grid.count[1], nz = grid.count[2];
    if (closed) {
        const Crossings &along = crossings[0];
        std::vector<Bits> parts(static_cast<size_t>(mostRuns()));
        // Runs of whole layers share the words where they meet, so each run
        // has its own and they are put together after.
        std::vector<qint64> firstWord(static_cast<size_t>(mostRuns()));
        const int runs = inRuns(nz, 4, [&](qsizetype begin, qsizetype end, int run) {
            const qint64 first = grid.at(0, 0, int(begin)) >> 6, last = grid.at(0, 0, int(end)) >> 6;
            firstWord[size_t(run)] = first;
            Bits &bits = parts[size_t(run)];
            bits.assign(size_t(last - first + 1), 0);
            for (int z = int(begin); z < int(end); ++z)
                for (int y = 0; y < ny; ++y) {
                    const size_t line = lineOf(0, y, z);
                    int turns = 0;
                    for (qint64 c = along.firstOf[line]; c < along.firstOf[line + 1]; ++c) {
                        turns += along.list[size_t(c)].turns;
                        if (!turns || c + 1 == along.firstOf[line + 1])
                            continue;
                        const int from = std::max(0, int(std::ceil(along.list[size_t(c)].at))), to = std::min(nx - 1, int(std::ceil(along.list[size_t(c) + 1].at)) - 1);
                        for (int x = from; x <= to; ++x) {
                            const qint64 node = grid.at(x, y, z) - (first << 6);
                            bits[size_t(node >> 6)] |= quint64(1) << (node & 63);
                        }
                    }
                }
        });
        for (int run = 0; run < runs; ++run)
            for (size_t w = 0; w < parts[size_t(run)].size(); ++w)
                if (parts[size_t(run)][w])
                    in[size_t(firstWord[size_t(run)]) + w] |= parts[size_t(run)][w];
    } else {
        std::vector<qint8> votes(static_cast<size_t>(grid.nodes()));
        for (int axis = 0; axis < 3; ++axis) {
            const Crossings &along = crossings[size_t(axis)];
            const int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (int b = 0; b < grid.count[size_t(v)]; ++b)
                for (int a = 0; a < grid.count[size_t(u)]; ++a) {
                    const size_t line = lineOf(axis, a, b);
                    qint64 c = along.firstOf[line];
                    const qint64 last = along.firstOf[line + 1];
                    int all = 0, turns = 0;
                    for (qint64 k = c; k < last; ++k)
                        all += along.list[size_t(k)].turns;
                    for (int n = 0; n < grid.count[size_t(axis)] && c < last; ++n) {
                        while (c < last && along.list[size_t(c)].at <= float(n))
                            turns += along.list[size_t(c++)].turns;
                        std::array<int, 3> node{};
                        node[size_t(axis)] = n, node[size_t(u)] = a, node[size_t(v)] = b;
                        votes[size_t(grid.at(node[0], node[1], node[2]))] += qint8((turns > 0) + (turns - all > 0));
                    }
                }
        }
        for (qint64 node = 0; node < grid.nodes(); ++node)
            if (votes[size_t(node)] >= 4)
                in[size_t(node >> 6)] |= quint64(1) << (node & 63);
    }

    // Where the solid begins or ends between a node and the next along an axis.
    const auto passes = [&](int axis, const std::array<int, 3> &node, bool goesIn) {
        const Crossings &along = crossings[size_t(axis)];
        const size_t line = lineOf(axis, node[size_t((axis + 1) % 3)], node[size_t((axis + 2) % 3)]);
        const int from = node[size_t(axis)];
        int turns = 0;
        float found = from + 0.5f;
        for (qint64 c = along.firstOf[line]; c < along.firstOf[line + 1]; ++c) {
            const Crossings::Crossing &crossing = along.list[size_t(c)];
            if (crossing.at > float(from + 1))
                break;
            const bool was = turns != 0;
            turns += crossing.turns;
            if (crossing.at >= float(from) && was != (turns != 0) && (turns != 0) == goesIn)
                found = crossing.at;
        }
        return found;
    };
    PolyMesh made = gridSurface(&marked, passes);
    if (made.isEmpty()) {
        result.why = closed ? "coarse" : "open";
        result.error = closed ? QString("everything in it is thinner than a size of %1: give a smaller one").arg(numberText(size))
                              : QString("it is an open sheet with nothing inside, and a remesh needs a solid: close it, or give it a thickness first");
        return result;
    }

    for (V &point : made.vertices)
        point = grid.origin + point * float(grid.size);

    // The middles lie a little inside a round surface, and unevenly: each point
    // is eased towards its neighbours and put back on the surface it was near.
    const Values values(mesh, cut, true);
    const float reach = size * 0.75f;
    for (int pass = 0; pass < 2; ++pass)
        easeQuads(&made, 0.4f, [&](qsizetype, const V &was, const V &to) {
            V on;
            if (values.nearest(to, reach, &on) >= 0 && (on - was).length() < reach)
                return on;
            return values.nearest(was, reach, &on) >= 0 ? on : was;
        });
    result.lost = values.carryTo(&made);
    result.mesh = made;
    return result;
}

namespace {
// How far a point is from a set of planes, squared and added up.
struct Quadric {
    double xx = 0, xy = 0, xz = 0, xw = 0, yy = 0, yz = 0, yw = 0, zz = 0, zw = 0, ww = 0;
    void add(const V &n, const V &on, double weight) {
        const double x = n.x(), y = n.y(), z = n.z(), w = -(x * on.x() + y * on.y() + z * on.z());
        xx += weight * x * x, xy += weight * x * y, xz += weight * x * z, xw += weight * x * w;
        yy += weight * y * y, yz += weight * y * z, yw += weight * y * w;
        zz += weight * z * z, zw += weight * z * w, ww += weight * w * w;
    }
    Quadric operator+(const Quadric &o) const {
        return {xx + o.xx, xy + o.xy, xz + o.xz, xw + o.xw, yy + o.yy, yz + o.yz, yw + o.yw, zz + o.zz, zw + o.zw, ww + o.ww};
    }
    double at(const V &p) const {
        const double x = p.x(), y = p.y(), z = p.z();
        return std::max(0.0, xx * x * x + yy * y * y + zz * z * z + 2 * (xy * x * y + xz * x * z + yz * y * z + xw * x + yw * y + zw * z) + ww);
    }
    // The point it is the least at, when there is one.
    bool least(V *p) const {
        const double a = yy * zz - yz * yz, b = xz * yz - xy * zz, c = xy * yz - xz * yy;
        const double det = xx * a + xy * b + xz * c, scale = xx + yy + zz;
        if (std::abs(det) < 1e-5 * scale * scale * scale)
            return false;
        *p = V(float(-(a * xw + b * yw + c * zw) / det), float(-(b * xw + (xx * zz - xz * xz) * yw + (xy * xz - xx * yz) * zw) / det),
               float(-(c * xw + (xy * xz - xx * yz) * yw + (xx * yy - xy * xy) * zw) / det));
        return std::isfinite(p->x()) && std::isfinite(p->y()) && std::isfinite(p->z());
    }
};

double volumeOf(const std::array<int, 3> &t, const std::vector<V> &at) {
    return double(dot(at[size_t(t[0])], cross(at[size_t(t[1])], at[size_t(t[2])]))) / 6;
}

// With few faces left, what is small and stands across the surface, as the sides of a
// groove do, has drawn the corners inward: a crate comes out smaller than it was. So
// every closed part that lost or gained much is moved out or in all over, square to its
// faces, until it holds as much as before.
void fillAgain(const std::vector<std::array<int, 3>> &triangles, const std::vector<char> &gone, const std::vector<std::array<int, 3>> &first,
               const PolyMesh &mesh, const V &middle, float longest, std::vector<V> *at) {
    std::vector<V> was(at->size());
    for (size_t v = 0; v < was.size(); ++v)
        was[v] = (mesh.vertices.at(qsizetype(v)) - middle) / longest;
    // Points that became one are the same part, and parts never join otherwise.
    std::vector<int> root(at->size());
    std::iota(root.begin(), root.end(), 0);
    const auto rootOf = [&](int v) {
        while (root[size_t(v)] != v)
            v = root[size_t(v)] = root[size_t(root[size_t(v)])];
        return v;
    };
    for (const auto &t : first)
        root[size_t(rootOf(t[1]))] = rootOf(t[0]), root[size_t(rootOf(t[2]))] = rootOf(t[0]);
    struct Part {
        double before = 0, now = 0, area = 0;
        bool open = false;
    };
    std::map<int, Part> parts;
    for (const auto &t : first)
        parts[rootOf(t[0])].before += volumeOf(t, was);
    std::vector<std::pair<int, int>> edges;
    for (size_t t = 0; t < triangles.size(); ++t)
        for (size_t k = 0; k < 3 && !gone[t]; ++k)
            edges.push_back(std::minmax(triangles[t][k], triangles[t][(k + 1) % 3]));
    std::sort(edges.begin(), edges.end());
    for (size_t from = 0, to = 0; from < edges.size(); from = to) {
        while (to < edges.size() && edges[to] == edges[from])
            ++to;
        if (to - from != 2)
            parts[rootOf(edges[from].first)].open = true;
    }
    // Moved by one, each face of a point is moved by as much, or as near to that as can be.
    for (int pass = 0; pass < 3; ++pass) {
        for (auto &part : parts)
            part.second.now = part.second.area = 0;
        std::vector<Quadric> faces(at->size());
        for (size_t t = 0; t < triangles.size(); ++t) {
            if (gone[t])
                continue;
            const auto &corners = triangles[t];
            const V way = cross((*at)[size_t(corners[1])] - (*at)[size_t(corners[0])], (*at)[size_t(corners[2])] - (*at)[size_t(corners[0])]), n = unitVector(way);
            Part &part = parts[rootOf(corners[0])];
            part.now += volumeOf(corners, *at), part.area += double(way.length()) / 2;
            for (int v : corners) {
                Quadric &still = faces[size_t(v)];
                still.add(n, n, double(way.length()));
                // Held a little where it is, so that a point in the flat goes straight out.
                const double hold = 0.01 * double(way.length());
                still.xx += hold, still.yy += hold, still.zz += hold;
            }
        }
        bool more = false;
        for (size_t v = 0; v < at->size(); ++v) {
            const auto found = parts.find(rootOf(int(v)));
            if (found == parts.end() || found->second.open || !(found->second.area > 0))
                continue;
            const Part &part = found->second;
            const double lack = part.before - part.now;
            // Little is as it should be, and very much was no solid to begin with.
            if (!(part.before > 0) || std::abs(lack) < 0.005 * part.before || std::abs(lack) > 0.5 * part.before)
                continue;
            if (V out; faces[v].least(&out)) {
                const float length = out.length();
                (*at)[v] += out * float(lack / part.area) * std::min(1.0f, 2 / std::max(length, 1e-6f));
                more = true;
            }
        }
        if (!more)
            break;
    }
}
} // namespace

Remeshed simplified(const PolyMesh &mesh, int faces) {
    if (!mesh.shapes.isEmpty()) {
        Remeshed made = simplified(withShapesLent(mesh), faces);
        takeShapesBack(&made.mesh);
        return made;
    }
    Remeshed result;
    const Cut cut = cutUp(mesh);
    if (faces < 4) {
        result.why = "few";
        result.error = "a mesh takes at least 4 faces";
        return result;
    }
    if (faces >= int(cut.triangles.size())) {
        result.why = "few";
        result.error = QString("it is made of %1 triangles, which is no more than the %2 asked for").arg(cut.triangles.size()).arg(faces);
        return result;
    }
    const Extent extent(mesh);
    const V middle = (extent.low + extent.high) / 2;
    const float longest = std::max(extent.longest(), 1e-20f);
    const Values values(mesh, cut, !mesh.attributes.isEmpty());

    const size_t count = size_t(mesh.vertices.size());
    std::vector<std::array<int, 3>> triangles = cut.triangles;
    std::vector<char> gone(triangles.size());
    // Near 0 and about 1 across, as the sums are of fourth powers.
    std::vector<V> at(count);
    for (size_t v = 0; v < count; ++v)
        at[v] = (mesh.vertices.at(qsizetype(v)) - middle) / longest;
    std::vector<std::vector<int>> around(count);
    std::vector<Quadric> planes(count);
    for (size_t t = 0; t < triangles.size(); ++t) {
        const auto &corners = triangles[t];
        const V way = cross(at[size_t(corners[1])] - at[size_t(corners[0])], at[size_t(corners[2])] - at[size_t(corners[0])]);
        for (int v : corners) {
            around[size_t(v)].push_back(int(t));
            planes[size_t(v)].add(unitVector(way), at[size_t(corners[0])], double(way.length()));
        }
    }

    // What must keep its line: borders, and seams between materials or in the
    // corners' values. A plane stands upright along each, and weighs a lot.
    QVector<const Attribute *> attributes;
    for (const Attribute &attribute : mesh.attributes)
        attributes << &attribute;
    const auto differs = [&](int a, int b) {
        for (const Attribute *attribute : std::as_const(attributes))
            if (attribute->on == AttributeOn::Face && !attribute->blends() && attribute->values.at(a) != attribute->values.at(b))
                return true;
        return false;
    };
    struct Edge {
        int a, b, t;
    };
    std::vector<Edge> edges;
    edges.reserve(triangles.size() * 3);
    for (size_t t = 0; t < triangles.size(); ++t)
        for (size_t k = 0; k < 3; ++k) {
            const int a = triangles[t][k], b = triangles[t][(k + 1) % 3];
            edges.push_back({std::min(a, b), std::max(a, b), int(t)});
        }
    std::sort(edges.begin(), edges.end(), [](const Edge &p, const Edge &q) { return p.a != q.a ? p.a < q.a : p.b != q.b ? p.b < q.b : p.t < q.t; });
    std::vector<std::pair<int, int>> pairs;
    for (size_t first = 0, next = 0; first < edges.size(); first = next) {
        for (next = first; next < edges.size() && edges[next].a == edges[first].a && edges[next].b == edges[first].b;)
            ++next;
        const int a = edges[first].a, b = edges[first].b;
        pairs.push_back({a, b});
        const int faceA = cut.face[size_t(edges[first].t)], faceB = next - first == 2 ? cut.face[size_t(edges[first + 1].t)] : -1;
        if (next - first == 2 && (faceA == faceB || (!differs(faceA, faceB) && !values.parted(attributes, faceA, faceB, a, b))))
            continue;
        for (size_t e = first; e < next; ++e) {
            const auto &corners = triangles[size_t(edges[e].t)];
            const V way = unitVector(cross(at[size_t(corners[1])] - at[size_t(corners[0])], at[size_t(corners[2])] - at[size_t(corners[0])]));
            const V along = at[size_t(b)] - at[size_t(a)], upright = unitVector(cross(along, way));
            const double weight = 30 * double(along.lengthSquared());
            planes[size_t(a)].add(upright, at[size_t(a)], weight);
            planes[size_t(b)].add(upright, at[size_t(a)], weight);
        }
    }

    // Small, as there are three for every triangle and the queue is where the
    // time goes. The stamps only ever rise, so their sum tells whether either
    // point has changed since.
    struct Wish {
        float cost;
        int a, b;
        unsigned stamps;
        bool operator<(const Wish &other) const {
            return cost != other.cost ? cost > other.cost : a != other.a ? a > other.a : b > other.b;
        }
    };
    std::vector<unsigned> stamp(count);
    // Where the two would best become one.
    const auto meeting = [&](int a, int b, const Quadric &both) {
        const V p = at[size_t(a)], q = at[size_t(b)];
        V best;
        // Far from both ends the sums say little, and it would be a spike.
        if (!both.least(&best) || (best - (p + q) / 2).length() > (p - q).length() * 1.5f) {
            best = p;
            for (const V &other : {q, (p + q) / 2})
                if (both.at(other) < both.at(best))
                    best = other;
        }
        return best;
    };
    const auto wish = [&](int a, int b) {
        if (a > b)
            std::swap(a, b);
        const Quadric both = planes[size_t(a)] + planes[size_t(b)];
        // A hair for its length, so that what is flat is thinned evenly.
        const double cost = both.at(meeting(a, b, both)) + 1e-9 * double((at[size_t(a)] - at[size_t(b)]).lengthSquared());
        return Wish{float(cost), a, b, stamp[size_t(a)] + stamp[size_t(b)]};
    };
    int left = int(triangles.size());
    std::vector<int> ringA, ringB;
    const auto neighbours = [&](int v, std::vector<int> *ring) {
        ring->clear();
        for (int t : around[size_t(v)])
            if (!gone[size_t(t)])
                for (int other : triangles[size_t(t)])
                    if (other != v)
                        ring->push_back(other);
        std::sort(ring->begin(), ring->end());
        ring->erase(std::unique(ring->begin(), ring->end()), ring->end());
    };
    // On an open border some neighbour is in one triangle with it, not two.
    std::vector<int> beside;
    const auto onBorder = [&](int v) {
        beside.clear();
        for (int t : around[size_t(v)])
            if (!gone[size_t(t)])
                for (int other : triangles[size_t(t)])
                    if (other != v)
                        beside.push_back(other);
        std::sort(beside.begin(), beside.end());
        for (size_t i = 0; i < beside.size(); i += 2)
            if (i + 1 == beside.size() || beside[i] != beside[i + 1])
                return true;
        return false;
    };
    std::vector<int> common;
    // Makes the two one if that can be done, and nothing about them has changed
    // since it was wished for.
    const auto join = [&](const Wish &next) {
        const int a = next.a, b = next.b;
        if (stamp[size_t(a)] + stamp[size_t(b)] != next.stamps)
            return false;
        neighbours(a, &ringA);
        neighbours(b, &ringB);
        // Only what the two have in common are the far corners of the triangles
        // between them, or the surface would be pinched together.
        int between = 0;
        for (int t : around[size_t(a)])
            if (!gone[size_t(t)] && std::find(triangles[size_t(t)].begin(), triangles[size_t(t)].end(), b) != triangles[size_t(t)].end())
                ++between;
        common.clear();
        std::set_intersection(ringA.begin(), ringA.end(), ringB.begin(), ringB.end(), std::back_inserter(common));
        if (int(common.size()) != between || between == 0 || (between == 2 && onBorder(a) && onBorder(b)))
            return false;
        // Nor may a triangle be turned over, or come to lie on edge.
        const V to = meeting(a, b, planes[size_t(a)] + planes[size_t(b)]);
        const auto turns = [&](int v, int other) {
            for (int t : around[size_t(v)]) {
                const auto &corners = triangles[size_t(t)];
                if (gone[size_t(t)] || std::find(corners.begin(), corners.end(), other) != corners.end())
                    continue;
                std::array<V, 3> now, then;
                for (size_t k = 0; k < 3; ++k) {
                    now[k] = at[size_t(corners[k])];
                    then[k] = corners[k] == v ? to : now[k];
                }
                const V before = cross(now[1] - now[0], now[2] - now[0]), after = cross(then[1] - then[0], then[2] - then[0]);
                if (dot(before, after) < 0.2f * before.length() * after.length() || (after.length() < 1e-12f && before.length() >= 1e-12f))
                    return true;
            }
            return false;
        };
        if (turns(a, b) || turns(b, a))
            return false;
        at[size_t(a)] = to;
        planes[size_t(a)] = planes[size_t(a)] + planes[size_t(b)];
        ++stamp[size_t(a)];
        ++stamp[size_t(b)];
        std::vector<int> &mine = around[size_t(a)];
        mine.erase(std::remove_if(mine.begin(), mine.end(), [&](int t) { return gone[size_t(t)]; }), mine.end());
        for (int t : around[size_t(b)]) {
            auto &corners = triangles[size_t(t)];
            if (gone[size_t(t)])
                continue;
            if (std::find(corners.begin(), corners.end(), a) != corners.end()) {
                gone[size_t(t)] = 1;
                --left;
                continue;
            }
            std::replace(corners.begin(), corners.end(), b, a);
            mine.push_back(t);
        }
        std::vector<int>().swap(around[size_t(b)]);
        return true;
    };

    // While there is much to take away it goes by rounds: every edge is
    // weighed, and the cheapest twentieth taken in order. A queue of them all
    // would spend its time fetching from memory.
    std::vector<Wish> wishes;
    const auto weigh = [&] {
        wishes.resize(pairs.size());
        inRuns(qsizetype(pairs.size()), 5000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i)
                wishes[size_t(i)] = wish(pairs[size_t(i)].first, pairs[size_t(i)].second);
        });
    };
    const auto cheaper = [](const Wish &p, const Wish &q) { return q < p; };
    constexpr int fewLeft = 20000;
    while (left - faces > fewLeft) {
        weigh();
        const size_t most = std::min(wishes.size(), std::max<size_t>(wishes.size() / 20, 1000));
        std::nth_element(wishes.begin(), wishes.begin() + qsizetype(most) - 1, wishes.end(), cheaper);
        std::sort(wishes.begin(), wishes.begin() + qsizetype(most), cheaper);
        size_t done = 0;
        for (size_t i = 0; i < most && left - faces > fewLeft; ++i)
            done += join(wishes[i]);
        pairs.clear();
        for (size_t t = 0; t < triangles.size(); ++t)
            for (size_t k = 0; k < 3 && !gone[t]; ++k)
                if (const int a = triangles[t][k], b = triangles[t][(k + 1) % 3]; a < b)
                    pairs.push_back({a, b});
        if (done < most / 50)
            break;
    }
    // The rest one by one, each time the cheapest there is.
    if (left < int(triangles.size())) {
        pairs.clear();
        for (size_t t = 0; t < triangles.size(); ++t)
            for (size_t k = 0; k < 3 && !gone[t]; ++k)
                pairs.push_back(std::minmax(triangles[t][k], triangles[t][(k + 1) % 3]));
        std::sort(pairs.begin(), pairs.end());
        pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
    }
    weigh();
    std::priority_queue<Wish> queue(std::less<Wish>(), std::move(wishes));
    while (left > faces && !queue.empty()) {
        const Wish next = queue.top();
        queue.pop();
        if (!join(next))
            continue;
        neighbours(next.a, &ringA);
        for (int other : ringA)
            queue.push(wish(next.a, other));
    }

    fillAgain(triangles, gone, cut.triangles, mesh, middle, longest, &at);

    PolyMesh made;
    for (const V &p : at)
        made.vertices << p * longest + middle;
    made.faces.reserve(left, qsizetype(left) * 3);
    for (size_t t = 0; t < triangles.size(); ++t)
        if (!gone[t])
            made.faces << Face(triangles[t].data(), 3);
    made = withoutUnusedVertices(made);
    result.lost = values.carryTo(&made);
    result.mesh = made;
    return result;
}
