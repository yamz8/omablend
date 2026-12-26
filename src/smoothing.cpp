#include "smoothing.h"

#include <QVarLengthArray>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numeric>

#include "meshedit.h"
#include "parallel.h"

const QVector<float> *sharpMarks(const PolyMesh &mesh) {
    for (const Attribute &attribute : mesh.attributes)
        if (attribute.name == sharpName && attribute.on == AttributeOn::Edge && attribute.type == AttributeType::Flag)
            return std::any_of(attribute.values.cbegin(), attribute.values.cend(), [](float value) { return value != 0; }) ? &attribute.values : nullptr;
    return nullptr;
}

bool saidByNormals(const PolyMesh &mesh, const Attribute &attribute, Shading shading) {
    return shading != Shading::Flat && &attribute.values == sharpMarks(mesh);
}

std::vector<int> cornerStarts(const PolyMesh &mesh) {
    std::vector<int> starts;
    starts.reserve(size_t(mesh.faces.size()) + 1);
    int corners = 0;
    for (const Face face : mesh.faces) {
        starts.push_back(corners);
        corners += int(face.size());
    }
    starts.push_back(corners);
    return starts;
}

namespace {
float cornerAngle(const QVector3D &previous, const QVector3D &at, const QVector3D &next) {
    const QVector3D a = unitVector(previous - at), b = unitVector(next - at);
    const float along = QVector3D::dotProduct(a, b);
    // So near to 1 a float has only a few steps left, and a corner thinner than a
    // twelfth of a degree would come out as none or as several times itself. How
    // far apart the two are is as good as their angle there.
    if (along > 0.999999f)
        return (a - b).length();
    return std::acos(qBound(-1.0f, along, 1.0f));
}
} // namespace

FanCorner cornerOf(const PolyMesh &mesh, int f, qsizetype c) {
    const Face face = mesh.faces[f];
    const qsizetype n = face.size();
    const QVector3D &previous = mesh.vertices[face[(c + n - 1) % n]];
    const QVector3D &next = mesh.vertices[face[(c + 1) % n]];
    const QVector3D &here = mesh.vertices[face[c]];
    return {f, cornerAngle(previous, here, next), std::min((previous - here).length(), (next - here).length())};
}

std::vector<int> cornerFans(const PolyMesh &mesh, const std::vector<int> &starts) {
    const QVector<float> *marks = sharpMarks(mesh);
    if (!marks)
        return {};
    const QVector<MeshEdge> edges = meshEdges(mesh);
    if (edges.size() != marks->size())
        return {};
    const size_t vertices = size_t(mesh.vertices.size());
    // The other ends of the marked edges at each vertex, which come in order as
    // the edges do.
    std::vector<int> firstMark(vertices + 1, 0);
    for (qsizetype e = 0; e < edges.size(); ++e)
        if (marks->at(e) != 0)
            ++firstMark[size_t(edges.at(e).a) + 1], ++firstMark[size_t(edges.at(e).b) + 1];
    std::partial_sum(firstMark.begin(), firstMark.end(), firstMark.begin());
    std::vector<int> marked(size_t(firstMark.back()));
    {
        std::vector<int> next(firstMark.begin(), firstMark.end() - 1);
        for (qsizetype e = 0; e < edges.size(); ++e)
            if (marks->at(e) != 0) {
                const MeshEdge &edge = edges.at(e);
                marked[size_t(next[size_t(edge.a)]++)] = edge.b;
                marked[size_t(next[size_t(edge.b)]++)] = edge.a;
            }
    }
    const auto isMarked = [&](size_t vertex) { return firstMark[vertex + 1] > firstMark[vertex]; };

    // The corners at those vertices, with the vertices next to them.
    struct Sides {
        int corner, previous, next;
    };
    std::vector<int> fans(size_t(starts.back())), firstAt(vertices + 1, 0);
    size_t at = 0;
    for (const Face face : mesh.faces)
        for (const int vertex : face) {
            fans[at++] = vertex;
            if (isMarked(size_t(vertex)))
                ++firstAt[size_t(vertex) + 1];
        }
    std::partial_sum(firstAt.begin(), firstAt.end(), firstAt.begin());
    std::vector<Sides> sides(size_t(firstAt.back()));
    {
        std::vector<int> next(firstAt.begin(), firstAt.end() - 1);
        int corner = 0;
        for (const Face face : mesh.faces) {
            const qsizetype n = face.size();
            for (qsizetype c = 0; c < n; ++c, ++corner)
                if (isMarked(size_t(face[c])))
                    sides[size_t(next[size_t(face[c])]++)] = {corner, face[(c + n - 1) % n], face[(c + 1) % n]};
        }
    }

    // Each vertex's fans counted from 0 in the order its corners come, and then
    // all of them numbered.
    std::vector<int> more(vertices + 1, 0);
    inRuns(qsizetype(vertices), 4000, [&](qsizetype begin, qsizetype end, int) {
        std::vector<int> joined, number;
        std::vector<std::pair<int, int>> met; // A vertex next to this one, and which corner has it.
        for (size_t v = size_t(begin); v < size_t(end); ++v) {
            const int first = firstAt[v], count = firstAt[v + 1] - first;
            if (count < 2)
                continue;
            met.clear();
            for (int i = 0; i < count; ++i) {
                met.push_back({sides[size_t(first + i)].previous, i});
                met.push_back({sides[size_t(first + i)].next, i});
            }
            std::sort(met.begin(), met.end());
            joined.resize(size_t(count));
            std::iota(joined.begin(), joined.end(), 0);
            const auto root = [&](int i) {
                while (joined[size_t(i)] != i)
                    i = joined[size_t(i)] = joined[size_t(joined[size_t(i)])];
                return i;
            };
            for (size_t i = 1; i < met.size(); ++i) {
                if (met[i].first != met[i - 1].first
                    || std::binary_search(marked.begin() + firstMark[v], marked.begin() + firstMark[v + 1], met[i].first))
                    continue;
                // The lower stays the root, so that the first corner's fan is the first.
                const int a = root(met[i - 1].second), b = root(met[i].second);
                joined[size_t(std::max(a, b))] = std::min(a, b);
            }
            number.assign(size_t(count), 0);
            int fansHere = 0;
            for (int i = 0; i < count; ++i) {
                const int own = root(i);
                if (own == i)
                    number[size_t(i)] = fansHere++;
                fans[size_t(sides[size_t(first + i)].corner)] = number[size_t(own)];
            }
            more[v + 1] = fansHere - 1;
        }
    });
    std::partial_sum(more.begin(), more.end(), more.begin());
    if (more.back() == 0)
        return {};
    inRuns(qsizetype(vertices), 4000, [&](qsizetype begin, qsizetype end, int) {
        for (size_t v = size_t(begin); v < size_t(end); ++v)
            for (int i = firstAt[v]; i < firstAt[v + 1]; ++i) {
                int &fan = fans[size_t(sides[size_t(i)].corner)];
                fan = fan == 0 || firstAt[v + 1] - firstAt[v] < 2 ? int(v) : int(vertices) + more[v] + fan - 1;
            }
    });
    return fans;
}

namespace {
constexpr float Pi = 3.14159265358979323846f;
// Faces this alike lie flat together.
constexpr float flatLimit = 0.99999f;
// As many corners as this at one point are looked up rather than held each
// against every other.
constexpr int many = 256;
// And beyond this, which no one draws on purpose, those that face nearly the same
// way are given one answer between them, in about so many groups.
constexpr int tooMany = 16384, fewGroups = 8192;

// How alike two faces' directions must be to share a normal: exactly alike
// for flat, anything at all for smooth.
float sharingLimit(Shading shading) {
    return shading == Shading::Flat ? 2.0f : shading == Shading::Smooth ? -2.0f
        : std::cos((shading == Shading::Rounded ? roundedAngle : smoothAngle) * Pi / 180);
}

// How much a corner's face has to say in a normal it shares. One much shorter
// than the longest it meets has no say in it. Without this the narrow strips of
// a rounded edge tip the normals of the wide faces beside them, and a flat side
// looks dished. A sphere's faces, and any even mesh's, are near enough of a
// length that all have their full say.
float say(const FanCorner &corner, float longest) {
    return corner.angle * std::clamp(corner.reach / std::max(longest, 1e-12f) * 4 - 1, 0.0f, 1.0f);
}

// Faces that lie flat together are one surface, however it was cut up, so of
// the corners at a vertex each reaches as far as the farthest of them.
void joinFlat(FanCorner *corners, int count, const std::vector<QVector3D> &ways) {
    QVarLengthArray<float, 32> reaches;
    for (int i = 0; i < count; ++i)
        reaches << corners[i].reach;
    for (int i = 0; i < count; ++i)
        for (int j = 0; j < count; ++j)
            if (reaches[j] > corners[i].reach
                && QVector3D::dotProduct(ways[size_t(corners[i].face)], ways[size_t(corners[j].face)]) > flatLimit)
                corners[i].reach = reaches[j];
}

// The normal face f shares with those of these corners that are near enough its
// way, or null where they have none between them.
QVector3D normalAmong(int f, const FanCorner *first, const FanCorner *last, const std::vector<QVector3D> &ways, float limit) {
    const QVector3D &way = ways[size_t(f)];
    const auto shares = [&](const FanCorner &corner) {
        return corner.face == f || QVector3D::dotProduct(way, ways[size_t(corner.face)]) >= limit;
    };
    float longest = 0;
    for (const FanCorner *corner = first; corner != last; ++corner)
        if (shares(*corner))
            longest = std::max(longest, corner->reach);
    QVector3D sum;
    for (const FanCorner *corner = first; corner != last; ++corner)
        if (shares(*corner))
            sum += ways[size_t(corner->face)] * say(*corner, longest);
    return unitVector(sum);
}

bool isDirection(const QVector3D &way) {
    // Not so for one that isn't a number either.
    return std::abs(way.x()) <= 2 && std::abs(way.y()) <= 2 && std::abs(way.z()) <= 2;
}

// The corners that meet at one point in a tree by their faces' directions and
// their reach, for when they are very many. A branch that is all near enough a
// direction, or all too far from it, is dealt with at once.
class Directions {
public:
    Directions(const FanCorner *corners, int count, const std::vector<QVector3D> &ways) : m_corners(corners), m_ways(ways) {
        for (int i = 0; i < count; ++i)
            if (isDirection(wayOf(i)) && !wayOf(i).isNull())
                m_order.push_back(i);
        if (!m_order.empty())
            build(0, int(m_order.size()));
    }

    // The farthest reach among those at least this alike.
    float longest(const QVector3D &way, float limit) const {
        float most = 0;
        visit(way, limit, [&](const Node &node) { return node.most <= most; }, [&](const Node &node) { return most = node.most, true; },
              [&](int i) { most = std::max(most, m_corners[i].reach); });
        return most;
    }
    // What they say together, as normalAmong() has it.
    QVector3D sum(const QVector3D &way, float limit, float longest) const {
        longest = std::max(longest, 1e-12f);
        std::array<double, 3> all{};
        visit(way, limit, [&](const Node &node) { return node.most <= longest / 4; },
              [&](const Node &node) {
                  if (node.least >= longest / 2) {
                      for (size_t a = 0; a < 3; ++a)
                          all[a] += node.way[a];
                      return true;
                  }
                  // Their say grows with their reach between the two.
                  if (node.least < longest / 4 || node.most > longest / 2)
                      return false;
                  for (size_t a = 0; a < 3; ++a)
                      all[a] += node.reaching[a] * 4 / double(longest) - node.way[a];
                  return true;
              },
              [&](int i) {
                  const QVector3D one = wayOf(i) * say(m_corners[i], longest);
                  for (int a = 0; a < 3; ++a)
                      all[size_t(a)] += double(one[a]);
              });
        const double most = std::max({std::abs(all[0]), std::abs(all[1]), std::abs(all[2]), 1e-300});
        return {float(all[0] / most), float(all[1] / most), float(all[2] / most)};
    }

    // Goes through all in groups that face much the same way, of at most this many
    // or of what the smallest part of the tree has.
    template <typename Work>
    void eachGroup(int most, const Work &work) const {
        inRuns(qsizetype(m_nodes.size()), 2000, [&](qsizetype begin, qsizetype end, int) {
            for (size_t n = size_t(begin); n < size_t(end); ++n)
                if (isGroup(m_nodes[n], most) && (m_nodes[n].above < 0 || !isGroup(m_nodes[size_t(m_nodes[n].above)], most))) {
                    const int *first = m_order.data() + m_nodes[n].begin, *last = m_order.data() + m_nodes[n].end;
                    if (isNarrow(m_nodes[n]))
                        work(first, last);
                    else
                        for (; first != last; ++first)
                            work(first, first + 1);
                }
        });
    }

private:
    struct Node {
        std::array<float, 3> low, high;           // Of the directions.
        float least, most;                        // Of the reaches.
        std::array<double, 3> way{}, reaching{}; // The directions by their angles, and by their reach too.
        int begin, end;
        int right = -1; // The left one comes next; -1 for a leaf.
        int above = -1;
    };
    static bool isNarrow(const Node &node) {
        for (size_t a = 0; a < 3; ++a)
            if (node.high[a] - node.low[a] > 0.05f)
                return false;
        return true;
    }
    // Every part of a group is one too, so the highest are told by what is above.
    // The smallest parts always are, or what is in them would be left out.
    static bool isGroup(const Node &node, int most) { return node.right < 0 || (node.end - node.begin <= most && isNarrow(node)); }
    const QVector3D &wayOf(int i) const { return m_ways[size_t(m_corners[i].face)]; }
    float placeOf(int i, int axis) const { return axis < 3 ? wayOf(i)[axis] : std::log2(std::max(m_corners[i].reach, 1e-30f)) / 4; }

    int build(int begin, int end) {
        const int index = int(m_nodes.size());
        Node node;
        node.begin = begin, node.end = end;
        node.low.fill(2), node.high.fill(-2);
        node.least = std::numeric_limits<float>::infinity(), node.most = 0;
        for (int at = begin; at < end; ++at) {
            const int i = m_order[size_t(at)];
            const FanCorner &corner = m_corners[i];
            node.least = std::min(node.least, corner.reach), node.most = std::max(node.most, corner.reach);
            for (int a = 0; a < 3; ++a) {
                const float along = wayOf(i)[a];
                node.low[size_t(a)] = std::min(node.low[size_t(a)], along), node.high[size_t(a)] = std::max(node.high[size_t(a)], along);
                node.way[size_t(a)] += double(along) * double(corner.angle);
                node.reaching[size_t(a)] += double(along) * double(corner.angle) * double(corner.reach);
            }
        }
        m_nodes.push_back(node);
        if (end - begin <= 8)
            return index;
        int axis = 3;
        float widest = (std::log2(std::max(node.most, 1e-30f)) - std::log2(std::max(node.least, 1e-30f))) / 4;
        for (int a = 0; a < 3; ++a)
            if (const float width = node.high[size_t(a)] - node.low[size_t(a)]; width > widest)
                widest = width, axis = a;
        const int middle = (begin + end) / 2;
        std::nth_element(m_order.begin() + begin, m_order.begin() + middle, m_order.begin() + end, [&](int x, int y) {
            const float a = placeOf(x, axis), b = placeOf(y, axis);
            return a != b ? a < b : x < y;
        });
        const int left = build(begin, middle), right = build(middle, end);
        m_nodes[size_t(left)].above = m_nodes[size_t(right)].above = index;
        m_nodes[size_t(index)].right = right;
        return index;
    }

    // Goes through those at least this alike: skipped by the branch when it can
    // be, taken by the branch when all are and it can be, and else one by one.
    template <typename Skips, typename Takes, typename One>
    void visit(const QVector3D &way, float limit, const Skips &skips, const Takes &takes, const One &one) const {
        // Between directions this alike.
        const float within = 2 - 2 * limit;
        QVarLengthArray<int, 64> left;
        if (!m_nodes.empty())
            left << 0;
        while (!left.isEmpty()) {
            const int index = left.last();
            left.removeLast();
            const Node &node = m_nodes[size_t(index)];
            float nearest = 0, farthest = 0; // As squares.
            for (int a = 0; a < 3; ++a) {
                const float below = node.low[size_t(a)] - way[a], above = way[a] - node.high[size_t(a)];
                const float in = std::max({below, above, 0.0f}), out = std::max(-below, -above);
                nearest += in * in, farthest += out * out;
            }
            // By more than rounding could be off.
            if (nearest > within + 2e-6f || skips(node) || (farthest < within - 2e-6f && takes(node)))
                continue;
            if (node.right >= 0) {
                left << node.right << index + 1;
                continue;
            }
            for (int at = node.begin; at < node.end; ++at)
                if (const int i = m_order[size_t(at)]; QVector3D::dotProduct(way, wayOf(i)) >= limit)
                    one(i);
        }
    }

    const FanCorner *m_corners;
    const std::vector<QVector3D> &m_ways;
    std::vector<int> m_order;
    std::vector<Node> m_nodes;
};

// joinFlat() for very many.
void joinFlatAmong(FanCorner *corners, int count, const std::vector<QVector3D> &ways) {
    std::vector<float> reaches(static_cast<size_t>(count));
    const Directions near(corners, count, ways);
    inRuns(count, 8000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const QVector3D &way = ways[size_t(corners[i].face)];
            reaches[size_t(i)] = isDirection(way) ? std::max(corners[i].reach, near.longest(way, std::nextafter(flatLimit, 2.0f))) : corners[i].reach;
        }
    });
    for (int i = 0; i < count; ++i)
        corners[i].reach = reaches[size_t(i)];
}
} // namespace

void fanNormals(FanCorner *corners, int count, const std::vector<QVector3D> &ways, Shading shading, QVector3D *out) {
    const float limit = sharingLimit(shading);
    // A face with no area has no direction of its own to share.
    const auto put = [&](qsizetype i, const QVector3D &shared) { out[i] = shared.isNull() ? ways[size_t(corners[i].face)] : shared; };
    if (shading == Shading::Flat) {
        for (int i = 0; i < count; ++i)
            put(i, normalAmong(corners[i].face, corners + i, corners + i + 1, ways, limit));
        return;
    }
    if (count > many)
        joinFlatAmong(corners, count, ways);
    else
        joinFlat(corners, count, ways);
    if (shading == Shading::Smooth && std::all_of(corners, corners + count, [&](const FanCorner &corner) { return isDirection(ways[size_t(corner.face)]); })) {
        const QVector3D shared = normalAmong(corners[0].face, corners, corners + count, ways, limit);
        for (int i = 0; i < count; ++i)
            put(i, shared);
        return;
    }
    if (count <= many) {
        for (int i = 0; i < count; ++i)
            put(i, normalAmong(corners[i].face, corners, corners + count, ways, limit));
        return;
    }
    const Directions near(corners, count, ways);
    if (count > tooMany) {
        for (int i = 0; i < count; ++i)
            out[i] = ways[size_t(corners[i].face)];
        near.eachGroup(count / fewGroups, [&](const int *first, const int *last) {
            const QVector3D &way = ways[size_t(corners[*first].face)];
            const QVector3D shared = unitVector(near.sum(way, limit, near.longest(way, limit)));
            for (const int *i = first; i != last; ++i)
                put(*i, shared);
        });
        return;
    }
    inRuns(count, 8000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const QVector3D &way = ways[size_t(corners[i].face)];
            put(i, isDirection(way) ? unitVector(near.sum(way, limit, std::max(corners[i].reach, near.longest(way, limit)))) : way);
        }
    });
}
