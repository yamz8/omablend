#include "unwrap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>
#include <queue>
#include <unordered_map>
#include <vector>

#include "attributes.h"
#include "meshedit.h"
#include "parallel.h"
#include "texcoords.h"

namespace {
constexpr double Pi = 3.14159265358979323846;
// A cube is 6 faces and a cylinder 34. At or below this the careful unwrap is
// already quick and leaves fewer seams, so a picture keeps it. A sphere is
// already 512, which is past the point of flattening rounded islands.
constexpr int carefulFaces = 256;
// Projection shortens one direction by the cosine. At 60 degrees a face still
// gets half the texels per length of one looking straight along.
constexpr double halfScale = 0.5;
thread_local qint64 g_work = 0;

struct Flat {
    double x = 0, y = 0;
    Flat operator+(const Flat &o) const { return {x + o.x, y + o.y}; }
    Flat operator-(const Flat &o) const { return {x - o.x, y - o.y}; }
    Flat operator*(double k) const { return {x * k, y * k}; }
};
double dot(const Flat &a, const Flat &b) { return a.x * b.x + a.y * b.y; }
double cross(const Flat &a, const Flat &b) { return a.x * b.y - a.y * b.x; }

// The mesh as islands see it: which corner lies across each edge, and each
// face's direction and size.
struct Surface {
    explicit Surface(const PolyMesh &mesh) : mesh(mesh) {
        const int faceCount = int(mesh.faces.size());
        starts.push_back(0);
        for (const Face face : mesh.faces)
            starts.push_back(starts.back() + int(face.size()));
        faceOf.resize(size_t(starts.back()));
        vertexOf.resize(faceOf.size());
        normals.resize(size_t(faceCount));
        areas.resize(size_t(faceCount));
        double all = 0;
        for (int f = 0; f < faceCount; ++f) {
            const Face face = mesh.faces[f];
            const QVector3D center = faceCenter(mesh, f);
            QVector3D sum;
            for (qsizetype c = 0; c < face.size(); ++c) {
                faceOf[size_t(starts[size_t(f)] + c)] = f;
                vertexOf[size_t(starts[size_t(f)] + c)] = face[c];
                sum += QVector3D::crossProduct(mesh.vertices[face[c]] - center, mesh.vertices[face[(c + 1) % face.size()]] - center);
            }
            areas[size_t(f)] = double(sum.length()) / 2;
            normals[size_t(f)] = faceNormal(mesh, f);
            all += areas[size_t(f)];
        }
        // Too thin to have a direction; these go along with a neighbour.
        nothing = all / std::max(faceCount, 1) * 1e-7;

        // Each edge's corners together: joined when exactly two faces have
        // it, one running each way, and it isn't a seam.
        struct Side {
            int a, b, corner;
            bool forward;
        };
        std::vector<Side> sides;
        sides.reserve(faceOf.size());
        for (int corner = 0; corner < starts.back(); ++corner) {
            const int u = vertexOf[size_t(corner)], v = vertexOf[size_t(next(corner))];
            sides.push_back({std::min(u, v), std::max(u, v), corner, u < v});
        }
        std::sort(sides.begin(), sides.end(), [](const Side &x, const Side &y) {
            return x.a != y.a ? x.a < y.a : x.b != y.b ? x.b < y.b : x.corner < y.corner;
        });
        const Attribute *marks = attributeNamed(mesh, seamName);
        if (marks && (marks->on != AttributeOn::Edge || marks->width() != 1))
            marks = nullptr;
        across.assign(faceOf.size(), -1);
        qsizetype edge = 0;
        for (size_t i = 0, end; i < sides.size(); i = end, ++edge) {
            for (end = i + 1; end < sides.size() && sides[end].a == sides[i].a && sides[end].b == sides[i].b;)
                ++end;
            // The edges come in the order of meshEdges(), as values do.
            if (end - i != 2 || sides[i].forward == sides[i + 1].forward || (marks && marks->values.value(edge) != 0))
                continue;
            across[size_t(sides[i].corner)] = sides[i + 1].corner;
            across[size_t(sides[i + 1].corner)] = sides[i].corner;
        }
    }

    int next(int corner) const {
        const int f = faceOf[size_t(corner)];
        return corner + 1 < starts[size_t(f) + 1] ? corner + 1 : starts[size_t(f)];
    }
    const QVector3D &at(int corner) const { return mesh.vertices[vertexOf[size_t(corner)]]; }

    const PolyMesh &mesh;
    std::vector<int> starts, faceOf, vertexOf;
    std::vector<int> across; // The corner the same edge starts at on the face beside, or -1.
    std::vector<QVector3D> normals;
    std::vector<double> areas;
    double nothing = 0;
};

struct Island {
    std::vector<int> faces;
    bool whole = false; // Bounded by seams alone, however its faces lean.
    // Once flat: a place for each corner of its faces, in their order, and
    // its outline as pairs of places.
    std::vector<Flat> corners;
    std::vector<std::array<Flat, 2>> outline;
    double stretched = 0; // Summed over its area.
    double longest = 0;   // Its box's longer side.
};

// Parts a set of faces into connected pieces that each look one way.
// islandOf is somewhere to work, -1 for every face before and after.
std::vector<std::vector<int>> partByDirection(const Surface &surface, const std::vector<int> &faces, double limit, std::vector<int> *islandOf) {
    std::vector<int> &of = *islandOf;
    constexpr int outside = -1, open = -2;
    std::vector<int> bySize = faces;
    std::sort(bySize.begin(), bySize.end(), [&](int a, int b) {
        return surface.areas[size_t(a)] != surface.areas[size_t(b)] ? surface.areas[size_t(a)] > surface.areas[size_t(b)] : a < b;
    });
    struct Reach {
        double lean;
        int face, island;
        bool operator<(const Reach &other) const { return lean != other.lean ? lean > other.lean : face > other.face; }
    };
    std::vector<QVector3D> ways;
    std::vector<int> seeds;
    // Across an edge folded further than an island may lean the texture would
    // bend round a corner: a box is six islands, not two of three sides.
    const auto joined = [&](int corner) {
        const int other = surface.across[size_t(corner)];
        if (other < 0)
            return -1;
        const int f = surface.faceOf[size_t(corner)], beside = surface.faceOf[size_t(other)];
        return double(QVector3D::dotProduct(surface.normals[size_t(f)], surface.normals[size_t(beside)])) >= limit ? beside : -1;
    };
    const auto spread = [&](std::priority_queue<Reach> *queue) {
        while (!queue->empty()) {
            const Reach here = queue->top();
            queue->pop();
            if (of[size_t(here.face)] != open)
                continue;
            of[size_t(here.face)] = here.island;
            for (int c = surface.starts[size_t(here.face)]; c < surface.starts[size_t(here.face) + 1]; ++c) {
                const int beside = joined(c);
                if (beside < 0 || of[size_t(beside)] != open || surface.areas[size_t(beside)] <= surface.nothing)
                    continue;
                const double alike = double(QVector3D::dotProduct(surface.normals[size_t(beside)], ways[size_t(here.island)]));
                if (alike >= limit)
                    queue->push({1 - alike, beside, here.island});
            }
        }
    };
    // Grown from the largest faces, then a few times again from the middle
    // of what each became, which evens them out.
    for (int round = 0; round < 4; ++round) {
        for (int f : faces)
            of[size_t(f)] = open;
        std::priority_queue<Reach> queue;
        for (size_t i = 0; i < seeds.size(); ++i)
            queue.push({-1, seeds[i], int(i)});
        spread(&queue);
        for (int f : bySize) {
            if (of[size_t(f)] != open || surface.areas[size_t(f)] <= surface.nothing)
                continue;
            ways.push_back(surface.normals[size_t(f)]);
            queue.push({-1, f, int(ways.size()) - 1});
            spread(&queue);
        }
        if (round == 3)
            break;
        std::vector<QVector3D> sums(ways.size());
        for (int f : faces)
            if (of[size_t(f)] >= 0)
                sums[size_t(of[size_t(f)])] += surface.normals[size_t(f)] * float(surface.areas[size_t(f)]);
        std::vector<double> best(ways.size(), -2);
        std::vector<int> middle(ways.size(), -1);
        for (size_t i = 0; i < ways.size(); ++i)
            sums[i] = unitVector(sums[i]);
        for (int f : faces) {
            const int i = of[size_t(f)];
            if (i < 0)
                continue;
            const double alike = double(QVector3D::dotProduct(surface.normals[size_t(f)], sums[size_t(i)]));
            if (alike > best[size_t(i)])
                best[size_t(i)] = alike, middle[size_t(i)] = f;
        }
        ways.clear();
        seeds.clear();
        for (size_t i = 0; i < middle.size(); ++i)
            if (middle[i] >= 0)
                ways.push_back(sums[i]), seeds.push_back(middle[i]);
    }

    std::vector<std::vector<int>> pieces(ways.size());
    for (int f : faces)
        if (of[size_t(f)] >= 0)
            pieces[size_t(of[size_t(f)])].push_back(f);
    // The small ones join a neighbour, the one they border most, when all of
    // both still look one way.
    std::vector<int> order(pieces.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        return pieces[size_t(a)].size() != pieces[size_t(b)].size() ? pieces[size_t(a)].size() < pieces[size_t(b)].size() : a < b;
    });
    for (int piece : order) {
        std::unordered_map<int, double> borders;
        for (int f : pieces[size_t(piece)])
            for (int c = surface.starts[size_t(f)]; c < surface.starts[size_t(f) + 1]; ++c) {
                const int other = joined(c) < 0 ? outside : of[size_t(joined(c))];
                if (other >= 0 && other != piece)
                    borders[other] += double((surface.at(c) - surface.at(surface.next(c))).length());
            }
        std::vector<std::pair<double, int>> beside;
        for (const auto &[other, length] : borders)
            beside.push_back({-length, other});
        std::sort(beside.begin(), beside.end());
        for (const auto &[length, other] : beside) {
            QVector3D sum;
            for (int which : {piece, other})
                for (int f : pieces[size_t(which)])
                    sum += surface.normals[size_t(f)] * float(surface.areas[size_t(f)]);
            const QVector3D way = unitVector(sum);
            bool fits = !way.isNull();
            for (int which : {piece, other})
                for (size_t i = 0; fits && i < pieces[size_t(which)].size(); ++i)
                    fits = double(QVector3D::dotProduct(surface.normals[size_t(pieces[size_t(which)][i])], way)) >= limit;
            if (!fits)
                continue;
            for (int f : pieces[size_t(piece)]) {
                of[size_t(f)] = other;
                pieces[size_t(other)].push_back(f);
            }
            pieces[size_t(piece)].clear();
            break;
        }
    }
    // Faces of no size go with whichever neighbour has a place.
    std::vector<int> left;
    for (int f : faces)
        if (of[size_t(f)] == open)
            left.push_back(f);
    for (bool more = true; more && !left.empty();) {
        more = false;
        std::vector<int> still;
        for (int f : left) {
            int to = -1;
            for (int c = surface.starts[size_t(f)]; c < surface.starts[size_t(f) + 1] && to < 0; ++c)
                if (surface.across[size_t(c)] >= 0)
                    to = of[size_t(surface.faceOf[size_t(surface.across[size_t(c)])])];
            if (to >= 0) {
                of[size_t(f)] = to;
                pieces[size_t(to)].push_back(f);
                more = true;
            } else {
                still.push_back(f);
            }
        }
        left = still;
    }
    for (int f : left)
        pieces.push_back({f});
    pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [](const auto &piece) { return piece.empty(); }), pieces.end());
    for (int f : faces)
        of[size_t(f)] = outside;
    return pieces;
}

// The faces of a set that hang together, by the edges that join them.
std::vector<std::vector<int>> connected(const Surface &surface, const std::vector<int> &faces, std::vector<int> *islandOf) {
    std::vector<int> &of = *islandOf;
    for (int f : faces)
        of[size_t(f)] = -2;
    std::vector<std::vector<int>> pieces;
    for (int first : faces) {
        if (of[size_t(first)] != -2)
            continue;
        std::vector<int> piece{first};
        of[size_t(first)] = -1;
        for (size_t i = 0; i < piece.size(); ++i)
            for (int c = surface.starts[size_t(piece[i])]; c < surface.starts[size_t(piece[i]) + 1]; ++c) {
                const int beside = surface.across[size_t(c)] < 0 ? -1 : surface.faceOf[size_t(surface.across[size_t(c)])];
                if (beside >= 0 && of[size_t(beside)] == -2) {
                    of[size_t(beside)] = -1;
                    piece.push_back(beside);
                }
            }
        std::sort(piece.begin(), piece.end());
        pieces.push_back(piece);
    }
    return pieces;
}

// One island as triangles with vertices of its own: a vertex of the mesh is
// several here when a seam ends at it or the island only touches itself
// there.
class Sheet {
public:
    Sheet(const Surface &surface, const Island &island, const std::vector<int> &islandOf, int number) : m_surface(surface) {
        for (int f : island.faces) {
            m_first.push_back(int(m_corners.size()));
            for (int c = surface.starts[size_t(f)]; c < surface.starts[size_t(f) + 1]; ++c)
                m_corners.push_back(c);
        }
        std::unordered_map<int, int> firstOf;
        for (size_t i = 0; i < island.faces.size(); ++i)
            firstOf.emplace(island.faces[i], m_first[i]);
        const auto local = [&](int corner) {
            const int f = surface.faceOf[size_t(corner)];
            return firstOf[f] + corner - surface.starts[size_t(f)];
        };
        const auto inside = [&](int corner) { return corner >= 0 && islandOf[size_t(surface.faceOf[size_t(corner)])] == number; };
        std::vector<int> root(m_corners.size());
        std::iota(root.begin(), root.end(), 0);
        const auto find = [&](int i) {
            while (root[size_t(i)] != i)
                i = root[size_t(i)] = root[size_t(root[size_t(i)])];
            return i;
        };
        int joined = 0;
        for (int c : m_corners) {
            const int other = surface.across[size_t(c)];
            if (!inside(other))
                continue;
            ++joined;
            root[size_t(find(local(c)))] = find(local(surface.next(other)));
            root[size_t(find(local(surface.next(c))))] = find(local(other));
        }
        m_vertexOf.assign(m_corners.size(), -1);
        for (size_t i = 0; i < m_corners.size(); ++i) {
            int &made = m_vertexOf[size_t(find(int(i)))];
            if (made < 0) {
                made = int(m_points.size());
                m_points.push_back(surface.at(m_corners[i]));
            }
        }
        for (size_t i = 0; i < m_corners.size(); ++i)
            m_vertexOf[i] = m_vertexOf[size_t(find(int(i)))];
        for (int c : m_corners)
            if (!inside(surface.across[size_t(c)]))
                m_outline.push_back({m_vertexOf[size_t(local(c))], m_vertexOf[size_t(local(surface.next(c)))]});
        // One piece without holes or handles.
        m_isDisk = int(m_points.size()) - (joined / 2 + int(m_outline.size())) + int(island.faces.size()) == 1;

        QVector3D sum;
        for (size_t i = 0; i < island.faces.size(); ++i) {
            const int f = island.faces[i];
            sum += surface.normals[size_t(f)] * float(surface.areas[size_t(f)]);
            const Face face = surface.mesh.faces[f];
            for (const auto &cut : faceTriangles(surface.mesh, f)) {
                Triangle triangle;
                for (size_t k = 0; k < 3; ++k)
                    triangle.at[k] = m_vertexOf[size_t(m_first[i] + face.indexOf(cut[k]))];
                const QVector3D e1 = m_points[size_t(triangle.at[1])] - m_points[size_t(triangle.at[0])];
                const QVector3D e2 = m_points[size_t(triangle.at[2])] - m_points[size_t(triangle.at[0])];
                const double length = double(e1.length());
                triangle.area = double(QVector3D::crossProduct(e1, e2).length()) / 2;
                if (triangle.area <= surface.nothing || length <= 0)
                    continue;
                triangle.rest = {Flat{0, 0}, Flat{length, 0},
                                 Flat{double(QVector3D::dotProduct(e1, e2)) / length, 2 * triangle.area / length}};
                m_area += triangle.area;
                m_triangles.push_back(triangle);
            }
        }
        m_way = unitVector(sum);
        m_leansTo = 1;
        for (int f : island.faces)
            if (surface.areas[size_t(f)] > surface.nothing)
                m_leansTo = std::min(m_leansTo, double(QVector3D::dotProduct(surface.normals[size_t(f)], m_way)));
    }

    // Lays the island flat, or returns false when it can't be without
    // folding over or overlapping itself.
    bool flatten(Island *island) {
        if (m_triangles.empty()) {
            island->corners.assign(m_corners.size(), {});
            return true;
        }
        std::vector<std::vector<Flat>> starts;
        // Seen from its own direction nothing is folded.
        if (m_leansTo > 0.15)
            starts.push_back(projected());
        if (m_isDisk && m_leansTo < 0.5) {
            starts.push_back(unrolled());
            starts.push_back(stretchedOnCircle());
        }
        for (std::vector<Flat> &start : starts) {
            if (start.empty())
                continue;
            std::vector<Flat> relaxed = start;
            relax(&relaxed);
            if (isFine(relaxed)) {
                take(relaxed, island);
                return true;
            }
        }
        // Stretched, but flat.
        for (std::vector<Flat> &start : starts) {
            if (!start.empty() && isFine(start)) {
                take(start, island);
                return true;
            }
        }
        // There is nothing left to part in a single face.
        if (island->faces.size() == 1) {
            take(projected(), island);
            return true;
        }
        return false;
    }

private:
    struct Triangle {
        std::array<int, 3> at;
        std::array<Flat, 3> rest; // Its shape, laid flat by itself.
        double area;
    };

    std::vector<Flat> projected() const {
        const QVector3D way = m_way.isNull() ? QVector3D(0, 1, 0) : m_way;
        // Up the image is up in the mesh, where there is an up.
        const QVector3D up = std::abs(way.y()) < 0.9f ? QVector3D(0, 1, 0) : QVector3D(0, 0, way.y() > 0 ? -1.0f : 1.0f);
        const QVector3D u = QVector3D::crossProduct(up, way).normalized(), v = QVector3D::crossProduct(way, u);
        std::vector<Flat> out;
        for (const QVector3D &p : m_points)
            out.push_back({double(QVector3D::dotProduct(p, u)), double(QVector3D::dotProduct(p, v))});
        return out;
    }

    // Triangle after triangle laid beside the last, as paper is unrolled:
    // exact for anything rolled or folded from a flat sheet.
    std::vector<Flat> unrolled() const {
        std::unordered_map<quint64, std::vector<std::pair<int, int>>> sides;
        const auto key = [](int a, int b) { return quint64(quint32(std::min(a, b))) << 32 | quint32(std::max(a, b)); };
        for (size_t t = 0; t < m_triangles.size(); ++t)
            for (int k = 0; k < 3; ++k)
                sides[key(m_triangles[t].at[size_t(k)], m_triangles[t].at[size_t((k + 1) % 3)])].push_back({int(t), k});
        std::vector<Flat> out(m_points.size());
        std::vector<char> placed(m_points.size(), 0), seen(m_triangles.size(), 0);
        for (size_t k = 0; k < 3; ++k) {
            out[size_t(m_triangles[0].at[k])] = m_triangles[0].rest[k];
            placed[size_t(m_triangles[0].at[k])] = 1;
        }
        std::vector<int> queue{0};
        seen[0] = 1;
        for (size_t i = 0; i < queue.size(); ++i) {
            const Triangle &here = m_triangles[size_t(queue[i])];
            for (size_t k = 0; k < 3; ++k)
                for (const auto &[t, side] : sides[key(here.at[k], here.at[(k + 1) % 3])]) {
                    if (seen[size_t(t)])
                        continue;
                    seen[size_t(t)] = 1;
                    queue.push_back(t);
                    const Triangle &beside = m_triangles[size_t(t)];
                    const size_t a = size_t(side), b = (a + 1) % 3, c = (a + 2) % 3;
                    if (placed[size_t(beside.at[c])])
                        continue;
                    // Its third corner, as it lies from the side they share.
                    const Flat along = beside.rest[b] - beside.rest[a], to = beside.rest[c] - beside.rest[a];
                    const double length = dot(along, along);
                    const double s = dot(to, along) / length, h = cross(along, to) / length;
                    const Flat from = out[size_t(beside.at[a])], now = out[size_t(beside.at[b])] - from;
                    out[size_t(beside.at[c])] = from + now * s + Flat{-now.y, now.x} * h;
                    placed[size_t(beside.at[c])] = 1;
                }
        }
        return std::all_of(placed.begin(), placed.end(), [](char each) { return each; }) ? out : std::vector<Flat>();
    }

    // Its outline laid round a circle and every vertex within put amid its
    // neighbours, which never folds (Tutte).
    std::vector<Flat> stretchedOnCircle() {
        std::vector<int> after(m_points.size(), -1);
        for (const auto &side : m_outline)
            after[size_t(side[0])] = side[1];
        std::vector<int> loop{m_outline.front()[0]};
        while (after[size_t(loop.back())] >= 0 && after[size_t(loop.back())] != loop.front() && loop.size() <= m_outline.size())
            loop.push_back(after[size_t(loop.back())]);
        if (loop.size() != m_outline.size())
            return {};
        std::vector<double> until{0};
        for (size_t i = 0; i < loop.size(); ++i)
            until.push_back(until.back() + double((m_points[size_t(loop[(i + 1) % loop.size()])] - m_points[size_t(loop[i])]).length()));
        const double radius = std::sqrt(m_area / Pi);
        std::vector<Flat> out(m_points.size());
        std::vector<char> fixed(m_points.size(), 0);
        for (size_t i = 0; i < loop.size(); ++i) {
            const double angle = 2 * Pi * until[i] / until.back();
            out[size_t(loop[i])] = {radius * std::cos(angle), radius * std::sin(angle)};
            fixed[size_t(loop[i])] = 1;
        }
        std::vector<std::array<double, 3>> even(m_triangles.size(), {1, 1, 1});
        const Matrix matrix(m_triangles, even, m_points.size());
        matrix.solve(std::vector<Flat>(m_points.size()), &out, 2000, 1e-9, &fixed);
        return out;
    }

    // How each vertex hangs on its neighbours: the sums of weights along
    // the triangles' sides.
    class Matrix {
    public:
        Matrix(const std::vector<Triangle> &triangles, const std::vector<std::array<double, 3>> &weights, size_t size)
            : m_diagonal(size, 0), m_firstAt(size + 1, 0) {
            for (const Triangle &triangle : triangles)
                for (int v : triangle.at)
                    m_firstAt[size_t(v) + 1] += 2;
            for (size_t v = 0; v < size; ++v)
                m_firstAt[v + 1] += m_firstAt[v];
            m_entries.resize(size_t(m_firstAt.back()));
            std::vector<int> next(m_firstAt.begin(), m_firstAt.end() - 1);
            for (size_t t = 0; t < triangles.size(); ++t)
                for (size_t k = 0; k < 3; ++k) {
                    // The side across from corner k.
                    const int a = triangles[t].at[(k + 1) % 3], b = triangles[t].at[(k + 2) % 3];
                    const double w = weights[t][k];
                    m_entries[size_t(next[size_t(a)]++)] = {b, w};
                    m_entries[size_t(next[size_t(b)]++)] = {a, w};
                    m_diagonal[size_t(a)] += w;
                    m_diagonal[size_t(b)] += w;
                }
        }

        // Conjugate gradients from where the answer already is.
        void solve(const std::vector<Flat> &wanted, std::vector<Flat> *answer, int most, double near, const std::vector<char> *fixed = nullptr) const {
            const size_t n = m_diagonal.size();
            std::vector<Flat> rest(n), step(n), turned(n), scaled(n);
            const auto apply = [&](const std::vector<Flat> &x, std::vector<Flat> *out) {
                for (size_t v = 0; v < n; ++v) {
                    if (fixed && (*fixed)[v]) {
                        (*out)[v] = {};
                        continue;
                    }
                    Flat sum = x[v] * m_diagonal[v];
                    for (int e = m_firstAt[v]; e < m_firstAt[v + 1]; ++e)
                        sum = sum - x[size_t(m_entries[size_t(e)].to)] * m_entries[size_t(e)].weight;
                    (*out)[v] = sum;
                }
            };
            const auto both = [&](const std::vector<Flat> &a, const std::vector<Flat> &b) {
                double sum = 0;
                for (size_t v = 0; v < n; ++v)
                    sum += dot(a[v], b[v]);
                return sum;
            };
            apply(*answer, &turned);
            for (size_t v = 0; v < n; ++v) {
                rest[v] = fixed && (*fixed)[v] ? Flat() : wanted[v] - turned[v];
                scaled[v] = m_diagonal[v] > 0 ? rest[v] * (1 / m_diagonal[v]) : Flat();
            }
            step = scaled;
            double size = both(rest, scaled);
            const double enough = size * near * near;
            for (int i = 0; i < most && size > enough && size > 1e-300; ++i) {
                apply(step, &turned);
                const double steep = both(step, turned);
                if (!(steep > 0))
                    break;
                const double far = size / steep;
                for (size_t v = 0; v < n; ++v) {
                    (*answer)[v] = (*answer)[v] + step[v] * far;
                    rest[v] = rest[v] - turned[v] * far;
                    scaled[v] = m_diagonal[v] > 0 ? rest[v] * (1 / m_diagonal[v]) : Flat();
                }
                const double now = both(rest, scaled);
                for (size_t v = 0; v < n; ++v)
                    step[v] = scaled[v] + step[v] * (now / size);
                size = now;
            }
        }

    private:
        struct Entry {
            int to = 0;
            double weight = 0;
        };
        std::vector<double> m_diagonal;
        std::vector<int> m_firstAt;
        std::vector<Entry> m_entries;
    };

    // Lets every triangle turn back towards its own shape and all of them
    // settle together, over and over (Liu et al., A Local/Global Approach to
    // Mesh Parameterization). Lengths come out as they are on the surface.
    void relax(std::vector<Flat> *places) const {
        std::vector<std::array<double, 3>> weights(m_triangles.size());
        for (size_t t = 0; t < m_triangles.size(); ++t)
            for (size_t k = 0; k < 3; ++k) {
                const Flat a = m_triangles[t].rest[(k + 1) % 3] - m_triangles[t].rest[k], b = m_triangles[t].rest[(k + 2) % 3] - m_triangles[t].rest[k];
                // Never below nothing, which a wide corner would give and
                // which could pull the sheet through itself.
                weights[t][k] = std::clamp(dot(a, b) / std::max(std::abs(cross(a, b)), 1e-300), 0.02, 50.0);
            }
        const Matrix matrix(m_triangles, weights, m_points.size());
        // Fewer times over for a sheet so large that each takes long.
        const int rounds = m_triangles.size() > 200000 ? 6 : m_triangles.size() > 20000 ? 15 : 60;
        const bool large = m_triangles.size() > 20000;
        const double length = std::sqrt(m_area);
        std::vector<Flat> wanted(m_points.size());
        for (int round = 0; round < rounds; ++round) {
            std::fill(wanted.begin(), wanted.end(), Flat());
            for (size_t t = 0; t < m_triangles.size(); ++t) {
                const Triangle &triangle = m_triangles[t];
                double cosine = 0, sine = 0;
                for (size_t k = 0; k < 3; ++k) {
                    const size_t a = (k + 1) % 3, b = (k + 2) % 3;
                    const Flat was = triangle.rest[a] - triangle.rest[b];
                    const Flat is = (*places)[size_t(triangle.at[a])] - (*places)[size_t(triangle.at[b])];
                    cosine += weights[t][k] * dot(was, is);
                    sine += weights[t][k] * cross(was, is);
                }
                const double size = std::hypot(cosine, sine);
                if (size > 0)
                    cosine /= size, sine /= size;
                else
                    cosine = 1;
                for (size_t k = 0; k < 3; ++k) {
                    const size_t a = (k + 1) % 3, b = (k + 2) % 3;
                    const Flat was = triangle.rest[a] - triangle.rest[b];
                    const Flat pull = Flat{cosine * was.x - sine * was.y, sine * was.x + cosine * was.y} * weights[t][k];
                    wanted[size_t(triangle.at[a])] = wanted[size_t(triangle.at[a])] + pull;
                    wanted[size_t(triangle.at[b])] = wanted[size_t(triangle.at[b])] - pull;
                }
            }
            const std::vector<Flat> before = *places;
            matrix.solve(wanted, places, large ? 40 : 200, large ? 1e-2 : 1e-4);
            double most = 0;
            const Flat shift = (*places)[0] - before[0];
            for (size_t v = 0; v < before.size(); ++v) {
                const Flat by = (*places)[v] - before[v] - shift;
                most = std::max(most, dot(by, by));
            }
            if (std::sqrt(most) < length * 1e-4)
                break;
        }
    }

    // Whether no triangle is turned over and the outline doesn't cross
    // itself, which together leave no two parts in one place.
    bool isFine(const std::vector<Flat> &places) const {
        for (const Flat &p : places)
            if (!std::isfinite(p.x) || !std::isfinite(p.y))
                return false;
        for (const Triangle &triangle : m_triangles) {
            const Flat a = places[size_t(triangle.at[0])];
            if (cross(places[size_t(triangle.at[1])] - a, places[size_t(triangle.at[2])] - a) / 2 < triangle.area * 1e-3)
                return false;
        }
        double all = 0;
        for (const auto &side : m_outline) {
            const Flat by = places[size_t(side[1])] - places[size_t(side[0])];
            all += std::sqrt(dot(by, by));
        }
        if (m_outline.empty() || !(all > 0))
            return false;
        // Only sides near one another can cross: those in the same squares.
        const double square = all / double(m_outline.size()) * 1.5;
        std::unordered_map<quint64, std::vector<int>> near;
        const auto turn = [](const Flat &a, const Flat &b, const Flat &c) { return cross(b - a, c - a); };
        const double little = square * square * 1e-9;
        for (size_t i = 0; i < m_outline.size(); ++i) {
            const Flat a = places[size_t(m_outline[i][0])], b = places[size_t(m_outline[i][1])];
            const auto cell = [&](double at) { return qint64(std::floor(at / square)); };
            for (qint64 x = cell(std::min(a.x, b.x)); x <= cell(std::max(a.x, b.x)); ++x)
                for (qint64 y = cell(std::min(a.y, b.y)); y <= cell(std::max(a.y, b.y)); ++y) {
                    std::vector<int> &here = near[quint64(quint32(qint32(x))) << 32 | quint32(qint32(y))];
                    for (int j : here) {
                        const auto &other = m_outline[size_t(j)];
                        if (other[0] == m_outline[i][0] || other[0] == m_outline[i][1] || other[1] == m_outline[i][0] || other[1] == m_outline[i][1])
                            continue;
                        const Flat c = places[size_t(other[0])], d = places[size_t(other[1])];
                        const double t1 = turn(a, b, c), t2 = turn(a, b, d), t3 = turn(c, d, a), t4 = turn(c, d, b);
                        if (((t1 > little && t2 < -little) || (t1 < -little && t2 > little))
                            && ((t3 > little && t4 < -little) || (t3 < -little && t4 > little)))
                            return false;
                    }
                    here.push_back(int(i));
                }
        }
        return true;
    }

    void take(std::vector<Flat> places, Island *island) const {
        // As large as the surface is, so all islands are at one scale.
        double area = 0;
        for (const Triangle &triangle : m_triangles) {
            const Flat a = places[size_t(triangle.at[0])];
            area += cross(places[size_t(triangle.at[1])] - a, places[size_t(triangle.at[2])] - a) / 2;
        }
        const double scale = area > 0 ? std::sqrt(m_area / area) : 1;
        for (Flat &p : places)
            p = p * scale;
        island->longest = turnUpright(&places);
        island->stretched = 0;
        for (const Triangle &triangle : m_triangles) {
            // How the flat triangle is stretched from its own shape: the
            // longest it makes a unit length over the shortest.
            const Flat u = places[size_t(triangle.at[1])] - places[size_t(triangle.at[0])], v = places[size_t(triangle.at[2])] - places[size_t(triangle.at[0])];
            const Flat x = u * (1 / triangle.rest[1].x), y = (v - x * triangle.rest[2].x) * (1 / triangle.rest[2].y);
            const double sum = dot(x, x) + dot(y, y), product = std::abs(cross(x, y));
            const double apart = std::sqrt(std::max(sum * sum / 4 - product * product, 0.0));
            const double longest = std::sqrt(sum / 2 + apart), shortest = std::sqrt(std::max(sum / 2 - apart, 0.0));
            island->stretched += triangle.area * std::min(longest / std::max(shortest, 1e-9), 100.0);
        }
        island->corners.clear();
        for (int vertex : m_vertexOf)
            island->corners.push_back(places[size_t(vertex)]);
        island->outline.clear();
        for (const auto &side : m_outline)
            island->outline.push_back({places[size_t(side[0])], places[size_t(side[1])]});
    }

    // Turned so the box round it is smallest, by one of the sides of the
    // hull, as the smallest always is. Returns the box's longer side.
    double turnUpright(std::vector<Flat> *places) const {
        std::vector<Flat> points;
        for (const auto &side : m_outline)
            points.push_back((*places)[size_t(side[0])]);
        std::sort(points.begin(), points.end(), [](const Flat &a, const Flat &b) { return a.x != b.x ? a.x < b.x : a.y < b.y; });
        std::vector<Flat> hull;
        for (int half = 0; half < 2; ++half) {
            const size_t from = hull.size();
            for (const Flat &p : points) {
                while (hull.size() >= from + 2 && cross(hull.back() - hull[hull.size() - 2], p - hull.back()) <= 0)
                    hull.pop_back();
                hull.push_back(p);
            }
            hull.pop_back();
            std::reverse(points.begin(), points.end());
        }
        double best = std::numeric_limits<double>::infinity();
        Flat way{1, 0};
        // As it lies, unless turning gains something: up stays up.
        const auto measure = [&](const Flat &along, double favour) {
            double low = 1e300, high = -1e300, near = 1e300, far = -1e300;
            for (const Flat &p : hull) {
                low = std::min(low, dot(p, along)), high = std::max(high, dot(p, along));
                near = std::min(near, cross(along, p)), far = std::max(far, cross(along, p));
            }
            const double box = (high - low) * (far - near) * favour;
            if (box < best)
                best = box, way = along;
        };
        measure({1, 0}, 0.98);
        const size_t every = std::max<size_t>(1, hull.size() / 200);
        for (size_t i = 0; i < hull.size(); i += every) {
            const Flat side = hull[(i + 1) % hull.size()] - hull[i];
            const double length = std::sqrt(dot(side, side));
            if (length > 0)
                measure(side * (1 / length), 1);
        }
        double low[2] = {1e300, 1e300}, high[2] = {-1e300, -1e300};
        for (Flat &p : *places) {
            p = {dot(p, way), cross(way, p)};
            low[0] = std::min(low[0], p.x), high[0] = std::max(high[0], p.x);
            low[1] = std::min(low[1], p.y), high[1] = std::max(high[1], p.y);
        }
        return std::max(high[0] - low[0], high[1] - low[1]);
    }

    const Surface &m_surface;
    std::vector<int> m_corners, m_first; // The mesh's corners, face by face, and where each face's begin.
    std::vector<int> m_vertexOf;         // Each corner's vertex here.
    std::vector<QVector3D> m_points;
    std::vector<std::array<int, 2>> m_outline;
    std::vector<Triangle> m_triangles;
    double m_area = 0, m_leansTo = 1;
    bool m_isDisk = false;
    QVector3D m_way;
};

// An island as columns of squares: how low and how high it reaches in each.
struct Shape {
    std::vector<int> low, high;
    int height = 0;
    Flat corner; // Its own lowest place, turned.
};

Flat quarterTurned(const Flat &p, int turns) {
    return turns == 0 ? p : turns == 1 ? Flat{-p.y, p.x} : turns == 2 ? Flat{-p.x, -p.y} : Flat{p.y, -p.x};
}

Shape shapeOf(const Island &island, int turns, double square) {
    double left = 1e300, right = -1e300, bottom = 1e300, top = -1e300;
    for (const auto &side : island.outline)
        for (const Flat &end : side) {
            const Flat p = quarterTurned(end, turns);
            left = std::min(left, p.x), right = std::max(right, p.x);
            bottom = std::min(bottom, p.y), top = std::max(top, p.y);
        }
    Shape shape;
    shape.corner = {left, bottom};
    const int columns = int(std::floor((right - left) / square)) + 1;
    shape.low.assign(size_t(columns), std::numeric_limits<int>::max());
    shape.high.assign(size_t(columns), 0);
    shape.height = int(std::floor((top - bottom) / square)) + 1;
    for (const auto &side : island.outline) {
        Flat a = quarterTurned(side[0], turns) - shape.corner, b = quarterTurned(side[1], turns) - shape.corner;
        if (a.x > b.x)
            std::swap(a, b);
        const int from = int(a.x / square), to = std::min(int(b.x / square), columns - 1);
        for (int x = from; x <= to; ++x) {
            // The part of the side within this column.
            const double run = b.x - a.x;
            const double t1 = run > 0 ? std::clamp((x * square - a.x) / run, 0.0, 1.0) : 0;
            const double t2 = run > 0 ? std::clamp(((x + 1) * square - a.x) / run, 0.0, 1.0) : 1;
            const double y1 = a.y + (b.y - a.y) * t1, y2 = a.y + (b.y - a.y) * t2;
            shape.low[size_t(x)] = std::min(shape.low[size_t(x)], int(std::min(y1, y2) / square));
            shape.high[size_t(x)] = std::max(shape.high[size_t(x)], int(std::max(y1, y2) / square) + 1);
        }
    }
    return shape;
}

struct Placed {
    int turns = 0, x = 0, y = 0;
};

// Drops the islands, the tallest first, each where it comes to lie lowest,
// in a box this many squares wide. Returns the side of the square they fill.
int pack(const std::vector<std::array<Shape, 4>> &shapes, const std::vector<int> &order, int width, int apart, std::vector<Placed> *placed) {
    std::vector<int> pile(size_t(width), 0);
    int highest = 0, widest = 0;
    const int turnings = order.size() > 2000 ? 1 : 4;
    for (int number : order) {
        long best = std::numeric_limits<long>::max();
        Placed chosen;
        for (int turns = 0; turns < turnings; ++turns) {
            const Shape &shape = shapes[size_t(number)][size_t(turns)];
            const int columns = int(shape.low.size());
            for (int x = 0; x + columns <= width; ++x) {
                int y = 0;
                // Kept apart sideways too, by minding the columns beside.
                for (int c = 0; c < columns; ++c) {
                    if (shape.high[size_t(c)] == 0)
                        continue;
                    y = std::max(y, pile[size_t(x + c)] - shape.low[size_t(c)]);
                    if (long(std::max(highest, y + shape.height)) * width > best)
                        break;
                }
                // As low as can be, and then as far left.
                const long cost = long(std::max(highest, y + shape.height)) * width + (y + shape.height);
                if (cost < best)
                    best = cost, chosen = {turns, x, y};
            }
        }
        if (best == std::numeric_limits<long>::max())
            return std::numeric_limits<int>::max();
        const Shape &shape = shapes[size_t(number)][size_t(chosen.turns)];
        for (int c = 0; c < int(shape.low.size()); ++c)
            for (int beside = std::max(0, chosen.x + c - apart); beside <= std::min(width - 1, chosen.x + c + apart); ++beside)
                if (shape.high[size_t(c)] > 0)
                    pile[size_t(beside)] = std::max(pile[size_t(beside)], chosen.y + shape.high[size_t(c)] + apart);
        highest = std::max(highest, chosen.y + shape.height);
        widest = std::max(widest, chosen.x + int(shape.low.size()));
        (*placed)[size_t(number)] = chosen;
    }
    return std::max(highest, widest);
}

// The same packing unwrapped() uses, so a picture does not grow a second one.
void writePacked(const Surface &surface, std::vector<Island> done, double area, double margin, Unwrapped *result) {
    // Faces with no size have no outline, and all go in the corner.
    std::vector<Island> islands;
    for (Island &island : done)
        if (!island.outline.empty())
            islands.push_back(std::move(island));
    std::sort(islands.begin(), islands.end(), [](const Island &a, const Island &b) { return a.faces.front() < b.faces.front(); });

    // Packed on a grid some hundreds of squares across, in boxes of a few
    // widths, of which the one nearest square wins.
    margin = std::clamp(margin, 0.0, 0.2);
    const int across = islands.size() > 2000 ? 1024 : 512;
    const int apart = margin > 0 ? int(std::ceil(margin * across)) : 0;
    double side = std::sqrt(area);
    std::vector<Placed> placed, best;
    double square = 0, bestSide = std::numeric_limits<double>::infinity();
    for (int attempt = 0; attempt < 2; ++attempt) {
        // Again at the size it came to, so the margin is what was asked.
        const double unit = side / across;
        std::vector<std::array<Shape, 4>> shapes(islands.size());
        for (size_t i = 0; i < islands.size(); ++i)
            for (int turns = 0; turns < 4; ++turns)
                shapes[i][size_t(turns)] = shapeOf(islands[i], turns, unit);
        std::vector<int> order(islands.size());
        std::iota(order.begin(), order.end(), 0);
        const auto longest = [&](int i) { return std::max(shapes[size_t(i)][0].height, int(shapes[size_t(i)][0].low.size())); };
        std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return longest(a) > longest(b); });
        bestSide = std::numeric_limits<double>::infinity();
        for (double wide : {0.85, 0.95, 1.0, 1.05, 1.1, 1.2, 1.3, 1.45, 1.6, 2.0, 3.0, 6.0, 20.0, 100.0}) {
            const int width = int(across * wide) + 1;
            if (across * wide * unit * 0.8 >= bestSide)
                break;
            placed.assign(islands.size(), {});
            const int filled = pack(shapes, order, width, apart, &placed);
            if (filled == std::numeric_limits<int>::max())
                continue;
            const double now = filled * unit;
            if (now < bestSide)
                bestSide = now, best = placed, square = unit;
        }
        side = bestSide;
    }

    Attribute uv{uvName, AttributeOn::Corner, AttributeType::Vector2, QVector<float>(surface.mesh.faces.cornerCount() * 2, 0)};
    double stretched = 0;
    if (std::isfinite(bestSide) && best.size() == islands.size()) {
        for (size_t i = 0; i < islands.size(); ++i) {
            const Shape shape = shapeOf(islands[i], best[i].turns, square);
            const Flat shift = Flat{best[i].x * square, best[i].y * square} - shape.corner;
            size_t corner = 0;
            for (int f : islands[i].faces)
                for (int c = surface.starts[size_t(f)]; c < surface.starts[size_t(f) + 1]; ++c) {
                    const Flat p = quarterTurned(islands[i].corners[corner++], best[i].turns) + shift;
                    uv.values[qsizetype(c) * 2] = float(std::clamp(p.x / bestSide, 0.0, 1.0));
                    uv.values[qsizetype(c) * 2 + 1] = float(std::clamp(p.y / bestSide, 0.0, 1.0));
                }
            stretched += islands[i].stretched;
        }
    }
    result->mesh.attributes.removeIf([](const Attribute &old) { return old.name == uvName; });
    result->mesh.attributes << uv;
    result->islands = int(islands.size());
    result->coverage = float(area / (bestSide * bestSide));
    result->stretch = float(stretched / area);
}

// The way a chart is projected, and the plane's axes, so a face looking
// straight along keeps its size in the scene.
struct Basis {
    QVector3D way, u, v;
};

Basis basisOf(const Surface &surface, const std::vector<int> &faces) {
    QVector3D sum;
    for (int f : faces)
        sum += surface.normals[size_t(f)] * float(surface.areas[size_t(f)]);
    Basis basis;
    basis.way = unitVector(sum);
    if (basis.way.isNull()) {
        for (int f : faces)
            if (!surface.normals[size_t(f)].isNull()) {
                basis.way = surface.normals[size_t(f)];
                break;
            }
    }
    if (basis.way.isNull())
        basis.way = QVector3D(0, 1, 0);
    // Up the image is up in the mesh, where there is an up. The same choice
    // the careful unwrap makes, so a chart does not spin with the threads.
    const QVector3D up = std::abs(basis.way.y()) < 0.9f ? QVector3D(0, 1, 0) : QVector3D(0, 0, basis.way.y() > 0 ? -1.0f : 1.0f);
    basis.u = QVector3D::crossProduct(up, basis.way).normalized();
    basis.v = QVector3D::crossProduct(basis.way, basis.u);
    if (basis.u.isNull())
        basis.u = QVector3D(1, 0, 0), basis.v = QVector3D::crossProduct(basis.way, basis.u).normalized();
    return basis;
}

bool facesLean(const Surface &surface, const std::vector<int> &faces, const QVector3D &way) {
    for (int f : faces) {
        if (surface.areas[size_t(f)] <= surface.nothing)
            continue;
        if (double(QVector3D::dotProduct(surface.normals[size_t(f)], way)) < halfScale - 1e-4)
            return true;
    }
    return false;
}

// True when two triangles of the chart cover the same place. Shared edges do
// not: only a crossing or a point strictly inside, which a fold or a helix
// has and a smooth cap does not. Raster cells only choose which pairs to try.
bool chartsOverlap(const Surface &surface, const std::vector<int> &faces, const Basis &basis) {
    struct Tri {
        int face;
        Flat p[3];
        double minX, maxX, minY, maxY;
    };
    std::vector<Tri> tris;
    tris.reserve(faces.size() * 2);
    double minX = 1e300, maxX = -1e300, minY = 1e300, maxY = -1e300;
    const auto place = [&](const QVector3D &point) {
        return Flat{double(QVector3D::dotProduct(point, basis.u)), double(QVector3D::dotProduct(point, basis.v))};
    };
    for (int f : faces) {
        for (const auto &cut : faceTriangles(surface.mesh, f)) {
            Tri tri;
            tri.face = f;
            bool live = true;
            for (int k = 0; k < 3; ++k) {
                if (cut[size_t(k)] < 0 || cut[size_t(k)] >= surface.mesh.vertices.size()) {
                    live = false;
                    break;
                }
                tri.p[k] = place(surface.mesh.vertices[cut[size_t(k)]]);
            }
            if (!live)
                continue;
            const double area = std::abs(cross(tri.p[1] - tri.p[0], tri.p[2] - tri.p[0]));
            if (!(area > 0))
                continue;
            tri.minX = std::min({tri.p[0].x, tri.p[1].x, tri.p[2].x});
            tri.maxX = std::max({tri.p[0].x, tri.p[1].x, tri.p[2].x});
            tri.minY = std::min({tri.p[0].y, tri.p[1].y, tri.p[2].y});
            tri.maxY = std::max({tri.p[0].y, tri.p[1].y, tri.p[2].y});
            minX = std::min(minX, tri.minX);
            maxX = std::max(maxX, tri.maxX);
            minY = std::min(minY, tri.minY);
            maxY = std::max(maxY, tri.maxY);
            tris.push_back(tri);
        }
    }
    if (tris.size() < 2)
        return false;
    const double span = std::max(maxX - minX, maxY - minY);
    if (!(span > 0))
        return false;
    // Some few triangles to a cell however many there are, or the pairs to try
    // would grow with the square of them.
    const double cell = span / std::clamp(std::sqrt(double(tris.size())) / 2, 16.0, 2048.0);
    const auto bucket = [&](double at, double origin) { return int(std::floor((at - origin) / cell)); };
    std::unordered_map<quint64, std::vector<int>> grid;
    const auto cellKey = [](int x, int y) { return quint64(quint32(x)) << 32 | quint32(y); };
    for (int i = 0; i < int(tris.size()); ++i) {
        const Tri &tri = tris[size_t(i)];
        for (int y = bucket(tri.minY, minY); y <= bucket(tri.maxY, minY); ++y)
            for (int x = bucket(tri.minX, minX); x <= bucket(tri.maxX, minX); ++x)
                grid[cellKey(x, y)].push_back(i);
    }
    const auto turn = [](const Flat &a, const Flat &b, const Flat &c) { return cross(b - a, c - a); };
    std::unordered_map<quint64, char> tried;
    const auto pairKey = [](int a, int b) {
        if (a > b)
            std::swap(a, b);
        return quint64(quint32(a)) << 32 | quint32(b);
    };
    for (const auto &entry : grid) {
        const std::vector<int> &here = entry.second;
        for (size_t i = 0; i < here.size(); ++i) {
            for (size_t j = i + 1; j < here.size(); ++j) {
                const int ia = here[i], ib = here[j];
                if (tris[size_t(ia)].face == tris[size_t(ib)].face)
                    continue;
                if (!tried.emplace(pairKey(ia, ib), 1).second)
                    continue;
                ++g_work;
                const Tri &a = tris[size_t(ia)];
                const Tri &b = tris[size_t(ib)];
                const double scale = std::max({a.maxX - a.minX, a.maxY - a.minY, b.maxX - b.minX, b.maxY - b.minY, span * 1e-6});
                const double eps = scale * scale * 1e-4;
                const auto crosses = [&](const Flat &p, const Flat &q, const Flat &r, const Flat &s) {
                    const double t1 = turn(p, q, r), t2 = turn(p, q, s), t3 = turn(r, s, p), t4 = turn(r, s, q);
                    return t1 * t2 < -eps && t3 * t4 < -eps;
                };
                const auto inside = [&](const Flat &p, const Tri &tri) {
                    return turn(tri.p[0], tri.p[1], p) > eps && turn(tri.p[1], tri.p[2], p) > eps && turn(tri.p[2], tri.p[0], p) > eps;
                };
                bool over = inside((a.p[0] + a.p[1] + a.p[2]) * (1.0 / 3.0), b) || inside((b.p[0] + b.p[1] + b.p[2]) * (1.0 / 3.0), a);
                for (int k = 0; !over && k < 3; ++k)
                    over = inside(a.p[k], b) || inside(b.p[k], a);
                for (int k = 0; !over && k < 3; ++k)
                    for (int m = 0; !over && m < 3; ++m)
                        over = crosses(a.p[k], a.p[(k + 1) % 3], b.p[m], b.p[(m + 1) % 3]);
                if (over)
                    return true;
            }
        }
    }
    return false;
}

void fillIsland(const Surface &surface, const std::vector<int> &faces, const Basis &basis, const std::vector<int> &mark, int stamp, Island *island) {
    island->faces = faces;
    island->corners.clear();
    island->outline.clear();
    island->stretched = 0;
    const auto place = [&](const QVector3D &point) {
        return Flat{double(QVector3D::dotProduct(point, basis.u)), double(QVector3D::dotProduct(point, basis.v))};
    };
    for (int f : faces) {
        const double cosine = double(QVector3D::dotProduct(surface.normals[size_t(f)], basis.way));
        if (surface.areas[size_t(f)] > surface.nothing)
            island->stretched += surface.areas[size_t(f)] * std::min(1.0 / std::max(cosine, 1e-6), 100.0);
        for (int c = surface.starts[size_t(f)]; c < surface.starts[size_t(f) + 1]; ++c) {
            island->corners.push_back(place(surface.at(c)));
            const int other = surface.across[size_t(c)];
            if (other < 0 || mark[size_t(surface.faceOf[size_t(other)])] != stamp)
                island->outline.push_back({place(surface.at(c)), place(surface.at(surface.next(c)))});
        }
    }
}

// Projects the faces, or parts them when that would pile two up or stretch a
// face past half. Halving is the same cut the careful unwrap uses when a
// sheet will not lie flat, so a helix or a fold comes apart instead of being
// hoped clear.
void layChart(const Surface &surface, const std::vector<int> &faces, std::vector<int> *scratch, std::vector<int> *mark, int *stamp, std::vector<Island> *out) {
    g_work += qint64(faces.size());
    if (faces.empty())
        return;
    const Basis basis = basisOf(surface, faces);
    const bool one = faces.size() == 1;
    if (one || (!facesLean(surface, faces, basis.way) && !chartsOverlap(surface, faces, basis))) {
        if (++*stamp == 0) {
            std::fill(mark->begin(), mark->end(), 0);
            *stamp = 1;
        }
        for (int f : faces)
            (*mark)[size_t(f)] = *stamp;
        Island island;
        fillIsland(surface, faces, basis, *mark, *stamp, &island);
        if (!island.outline.empty())
            out->push_back(std::move(island));
        return;
    }
    std::vector<int> bad;
    for (int f : faces)
        if (surface.areas[size_t(f)] > surface.nothing && double(QVector3D::dotProduct(surface.normals[size_t(f)], basis.way)) < halfScale - 1e-4)
            bad.push_back(f);
    if (!bad.empty() && bad.size() < faces.size()) {
        std::sort(bad.begin(), bad.end());
        std::vector<int> good;
        good.reserve(faces.size() - bad.size());
        for (int f : faces)
            if (!std::binary_search(bad.begin(), bad.end(), f))
                good.push_back(f);
        for (std::vector<int> &part : connected(surface, good, scratch))
            layChart(surface, part, scratch, mark, stamp, out);
        for (std::vector<int> &part : connected(surface, bad, scratch))
            layChart(surface, part, scratch, mark, stamp, out);
        return;
    }
    QVector3D low = faceCenter(surface.mesh, faces.front()), high = low;
    for (int f : faces) {
        const QVector3D c = faceCenter(surface.mesh, f);
        for (int axis = 0; axis < 3; ++axis)
            low[axis] = std::min(low[axis], c[axis]), high[axis] = std::max(high[axis], c[axis]);
    }
    const QVector3D size = high - low;
    const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
    std::vector<int> sorted = faces;
    std::sort(sorted.begin(), sorted.end(), [&](int a, int b) {
        const float x = faceCenter(surface.mesh, a)[axis], y = faceCenter(surface.mesh, b)[axis];
        return x != y ? x < y : a < b;
    });
    const auto middle = sorted.begin() + qsizetype(sorted.size() / 2);
    for (const std::vector<int> &half : {std::vector<int>(sorted.begin(), middle), std::vector<int>(middle, sorted.end())})
        for (std::vector<int> &part : connected(surface, half, scratch))
            layChart(surface, part, scratch, mark, stamp, out);
}
} // namespace

Unwrapped unwrapped(const PolyMesh &mesh, const UnwrapOptions &options) {
    Unwrapped result;
    result.mesh = mesh;
    if (mesh.faces.isEmpty()) {
        result.error = "it has no faces to lay flat";
        return result;
    }
    const Surface surface(mesh);
    double area = 0;
    for (double each : surface.areas)
        area += each;
    if (!(area > 0) || !std::isfinite(area)) {
        result.error = "its faces have no size, so there is nothing to lay flat";
        return result;
    }

    const double limit = std::cos(std::clamp(double(options.angle), 1.0, 80.0) * Pi / 180);
    std::vector<int> islandOf(size_t(mesh.faces.size()), -1);
    std::vector<int> all(islandOf.size());
    std::iota(all.begin(), all.end(), 0);
    const bool marked = std::any_of(surface.across.begin(), surface.across.end(), [](int other) { return other < 0; });
    std::vector<Island> waiting, done;
    for (std::vector<int> &piece : connected(surface, all, &islandOf)) {
        // A closed surface can't lie flat, so isn't worth trying whole.
        bool open = false;
        for (size_t i = 0; marked && !open && i < piece.size(); ++i)
            for (int c = surface.starts[size_t(piece[i])]; c < surface.starts[size_t(piece[i]) + 1]; ++c)
                open = open || surface.across[size_t(c)] < 0;
        const bool seams = open && attributeNamed(mesh, seamName);
        if (seams) {
            waiting.push_back({std::move(piece), true, {}, {}, 0, 0});
            continue;
        }
        for (std::vector<int> &part : partByDirection(surface, piece, limit, &islandOf))
            waiting.push_back({std::move(part), false, {}, {}, 0, 0});
    }
    while (!waiting.empty()) {
        // Those that are done are in none of these.
        std::fill(islandOf.begin(), islandOf.end(), -1);
        for (size_t i = 0; i < waiting.size(); ++i)
            for (int f : waiting[i].faces)
                islandOf[size_t(f)] = int(i);
        std::vector<char> flat(waiting.size(), 0);
        inRuns(qsizetype(waiting.size()), 1, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i)
                flat[size_t(i)] = Sheet(surface, waiting[size_t(i)], islandOf, int(i)).flatten(&waiting[size_t(i)]);
        });
        std::fill(islandOf.begin(), islandOf.end(), -1);
        std::vector<Island> again;
        for (size_t i = 0; i < waiting.size(); ++i) {
            // One much longer than the whole would be as a square makes all the
            // rest small, unless seams ask for it.
            const bool overlong = !waiting[i].whole && waiting[i].faces.size() > 1 && waiting[i].longest > 2 * std::sqrt(area);
            if (flat[i] && !overlong) {
                done.push_back(std::move(waiting[i]));
                continue;
            }
            const std::vector<int> &faces = waiting[i].faces;
            std::vector<std::vector<int>> parts;
            if (waiting[i].whole)
                parts = partByDirection(surface, faces, limit, &islandOf);
            if (parts.size() < 2) {
                // Halved across its longest way.
                parts.clear();
                QVector3D low = faceCenter(mesh, faces.front()), high = low;
                for (int f : faces) {
                    const QVector3D c = faceCenter(mesh, f);
                    for (int axis = 0; axis < 3; ++axis)
                        low[axis] = std::min(low[axis], c[axis]), high[axis] = std::max(high[axis], c[axis]);
                }
                const QVector3D size = high - low;
                const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
                std::vector<int> sorted = faces;
                std::sort(sorted.begin(), sorted.end(), [&](int a, int b) {
                    const float x = faceCenter(mesh, a)[axis], y = faceCenter(mesh, b)[axis];
                    return x != y ? x < y : a < b;
                });
                const auto middle = sorted.begin() + qsizetype(sorted.size() / 2);
                for (const std::vector<int> &half : {std::vector<int>(sorted.begin(), middle), std::vector<int>(middle, sorted.end())})
                    for (std::vector<int> &part : connected(surface, half, &islandOf))
                        parts.push_back(std::move(part));
            }
            for (std::vector<int> &part : parts)
                again.push_back({std::move(part), false, {}, {}, 0, 0});
        }
        waiting = std::move(again);
    }

    writePacked(surface, std::move(done), area, double(options.margin), &result);
    return result;
}

qint64 chartWork() { return g_work; }

Unwrapped charted(const PolyMesh &mesh, const UnwrapOptions &options) {
    g_work = 0;
    // Few faces: the careful unwrap is already quick, and it leaves fewer seams
    // on a cube or a cylinder than parting every chart at 60 degrees.
    if (int(mesh.faces.size()) <= carefulFaces)
        return unwrapped(mesh, options);
    Unwrapped result;
    result.mesh = mesh;
    if (mesh.faces.isEmpty()) {
        result.error = "it has no faces to lay flat";
        return result;
    }
    const Surface surface(mesh);
    double area = 0;
    for (double each : surface.areas)
        area += each;
    if (!(area > 0) || !std::isfinite(area)) {
        result.error = "its faces have no size, so there is nothing to lay flat";
        return result;
    }
    std::vector<int> scratch(size_t(mesh.faces.size()), -1);
    std::vector<int> all(scratch.size());
    std::iota(all.begin(), all.end(), 0);
    std::vector<int> mark(scratch.size(), 0);
    int stamp = 0;
    std::vector<Island> done;
    for (std::vector<int> &piece : connected(surface, all, &scratch))
        for (std::vector<int> &part : partByDirection(surface, piece, halfScale, &scratch))
            layChart(surface, part, &scratch, &mark, &stamp, &done);
    writePacked(surface, std::move(done), area, double(options.margin), &result);
    return result;
}
