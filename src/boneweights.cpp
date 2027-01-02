#include "boneweights.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <numeric>
#include <utility>
#include <vector>

#include "parallel.h"
#include "trianglecontact.h"

namespace {
using V = QVector3D;
using Corners = std::array<int, 3>;

float dot(const V &a, const V &b) { return V::dotProduct(a, b); }
V cross(const V &a, const V &b) { return V::crossProduct(a, b); }
bool isFinite(const V &p) { return std::isfinite(p.x()) && std::isfinite(p.y()) && std::isfinite(p.z()); }

// Does work(i) for each from 0 to count, a thread taking the next as it is done
// with one, for pieces that take very unlike long. What each does must not
// depend on the others.
template <typename Work>
void eachInTurn(int count, const Work &work) {
    std::atomic<int> next{0};
    inRuns(count, 1, [&](qsizetype, qsizetype, int) {
        for (int i = next++; i < count; i = next++)
            work(i);
    });
}

// ---- A point's bones added up -----------------------------------------------

class Mix {
public:
    void clear() { m_all.clear(); }
    void add(int bone, double weight) {
        if (!(weight > 0) || !std::isfinite(weight) || bone < 0 || bone > 65535)
            return;
        for (auto &each : m_all)
            if (each.first == bone) {
                each.second += weight;
                return;
            }
        m_all.push_back({bone, weight});
    }
    void add(const SkinWeights &weights, int point, double share) {
        for (size_t k = 0; k < mostInfluences; ++k)
            add(weights.bones.at(point)[k], share * double(weights.weights.at(point)[k]));
    }
    // The largest four, 1 in all, or false when there is nothing.
    bool write(std::array<quint16, mostInfluences> *bones, std::array<float, mostInfluences> *weights) {
        std::sort(m_all.begin(), m_all.end(), [](const auto &a, const auto &b) {
            return a.second != b.second ? a.second > b.second : a.first < b.first;
        });
        const size_t count = std::min<size_t>(m_all.size(), mostInfluences);
        double sum = 0;
        for (size_t k = 0; k < count; ++k)
            sum += m_all[k].second;
        *bones = {};
        *weights = {};
        for (size_t k = 0; k < count; ++k) {
            const float weight = float(m_all[k].second / sum);
            // One too small to be written is none.
            if (weight > 0) {
                (*bones)[k] = quint16(m_all[k].first);
                (*weights)[k] = weight;
            }
        }
        return count > 0;
    }

private:
    std::vector<std::pair<int, double>> m_all;
};

SkinWeights emptyWeights(qsizetype count) {
    SkinWeights weights;
    weights.bones.resize(count);
    weights.weights.resize(count);
    return weights;
}

// ---- Triangles, and the edges between them ----------------------------------

std::vector<Corners> trianglesOf(const PolyMesh &mesh) {
    std::vector<std::vector<Corners>> parts{size_t(mostRuns())};
    inRuns(mesh.faces.size(), 4000, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<Corners> &own = parts[size_t(run)];
        own.reserve(size_t(end - begin) * 2);
        for (qsizetype f = begin; f < end; ++f) {
            const Face face = mesh.faces.at(f);
            if (face.size() == 3)
                own.push_back({face[0], face[1], face[2]});
            else if (face.size() > 3)
                for (const Corners &corners : faceTriangles(mesh, int(f)))
                    own.push_back(corners);
        }
    });
    std::vector<Corners> all;
    size_t count = 0;
    for (const auto &part : parts)
        count += part.size();
    all.reserve(count);
    for (const auto &part : parts)
        for (const Corners &t : part)
            // One with a corner twice has no area and joins nothing that its own
            // edge doesn't.
            if (t[0] != t[1] && t[1] != t[2] && t[2] != t[0])
                all.push_back(t);
    return all;
}

// The sides of the triangles by the edge they lie on. Side s is that from corner
// s % 3 of triangle s / 3 to the next.
struct Edges {
    struct Side {
        int to, side; // The edge's higher point.
    };
    std::vector<int> firstAt; // By the edge's lower point.
    std::vector<Side> sides;

    Edges(const std::vector<Corners> &triangles, int points) : firstAt(size_t(points) + 1, 0) {
        const auto ends = [&](size_t t, size_t c) { return std::minmax(triangles[t][c], triangles[t][(c + 1) % 3]); };
        for (size_t t = 0; t < triangles.size(); ++t)
            for (size_t c = 0; c < 3; ++c)
                ++firstAt[size_t(std::min(triangles[t][c], triangles[t][(c + 1) % 3])) + 1];
        std::partial_sum(firstAt.begin(), firstAt.end(), firstAt.begin());
        std::vector<int> next(firstAt.begin(), firstAt.end() - 1);
        sides.resize(triangles.size() * 3);
        for (size_t t = 0; t < triangles.size(); ++t)
            for (size_t c = 0; c < 3; ++c) {
                const auto edge = ends(t, c);
                sides[size_t(next[size_t(edge.first)]++)] = {edge.second, int(3 * t + c)};
            }
        inRuns(points, 8000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype v = begin; v < end; ++v)
                std::sort(sides.begin() + firstAt[size_t(v)], sides.begin() + firstAt[size_t(v) + 1],
                          [](const Side &a, const Side &b) { return a.to != b.to ? a.to < b.to : a.side < b.side; });
        });
    }
    // each(from, to, first side, how many) for every edge.
    template <typename Each>
    void forEach(const Each &each) const {
        for (size_t v = 0; v + 1 < firstAt.size(); ++v)
            for (int i = firstAt[v]; i < firstAt[v + 1];) {
                int end = i + 1;
                while (end < firstAt[v + 1] && sides[size_t(end)].to == sides[size_t(i)].to)
                    ++end;
                each(int(v), sides[size_t(i)].to, sides.data() + i, end - i);
                i = end;
            }
    }
};

// For each point the first at the very same place, where both are on an open
// border: a seam that was never joined, as many files have them, isn't a gap the
// warmth should stop at. Points within a surface that only touch, as lips do, are
// left apart. Returns whether there were any.
bool joinSeams(const Edges &edges, const V *points, std::vector<int> *joined) {
    std::vector<int> border;
    edges.forEach([&](int from, int to, const Edges::Side *, int count) {
        if (count == 1) {
            border.push_back(from);
            border.push_back(to);
        }
    });
    std::sort(border.begin(), border.end());
    border.erase(std::unique(border.begin(), border.end()), border.end());
    std::sort(border.begin(), border.end(), [&](int a, int b) {
        const V &p = points[a], &q = points[b];
        if (p.x() != q.x())
            return p.x() < q.x();
        if (p.y() != q.y())
            return p.y() < q.y();
        return p.z() != q.z() ? p.z() < q.z() : a < b;
    });
    bool any = false;
    for (size_t i = 1; i < border.size(); ++i)
        if (points[border[i]] == points[border[i - 1]]) {
            (*joined)[size_t(border[i])] = (*joined)[size_t(border[i - 1])];
            any = true;
        }
    return any;
}

// ---- How warmth spreads along the surface -----------------------------------

struct Link {
    int a, b;
    double weight;
};

// The surface as nothing but triangles' lengths, which can be cut into other
// triangles without moving anything: across an edge whose two triangles are too
// blunt, the other diagonal is taken, until none are (an intrinsic Delaunay
// triangulation). Every edge then conducts warmth and none draws it backwards,
// which is what keeps weights between 0 and 1 on any triangles whatever.
//
// Where the surface is open, or three or more faces meet at an edge, it is taken
// as two sheets lying on each other, sewn together there so that every edge has
// just two sides (Sharp and Crane 2020, A Laplacian for Nonmanifold Triangle
// Meshes).
class Surface {
public:
    Surface(const std::vector<Corners> &triangles, const Edges &edges, const V *points) {
        const size_t count = triangles.size();
        bool simple = true;
        edges.forEach([&](int from, int, const Edges::Side *sides, int many) {
            simple = simple && many == 2 && startsAt(triangles, sides[0].side, from) != startsAt(triangles, sides[1].side, from);
        });
        m_share = simple ? 1 : 0.5;
        m_from.resize(count * (simple ? 3 : 6));
        m_other.resize(m_from.size());
        m_length.resize(m_from.size());
        inRuns(qsizetype(count), 8000, [&](qsizetype begin, qsizetype end, int) {
            for (size_t t = size_t(begin); t < size_t(end); ++t)
                for (size_t c = 0; c < 3; ++c) {
                    const V &p = points[triangles[t][c]], &q = points[triangles[t][(c + 1) % 3]];
                    const double x = double(p.x()) - double(q.x()), y = double(p.y()) - double(q.y()), z = double(p.z()) - double(q.z());
                    m_from[3 * t + c] = triangles[t][c];
                    m_length[3 * t + c] = std::sqrt(x * x + y * y + z * z);
                    if (!simple) {
                        const size_t back = size_t(backOf(int(3 * t + c)));
                        m_from[back] = triangles[t][(c + 1) % 3];
                        m_length[back] = m_length[3 * t + c];
                    }
                }
        });
        edges.forEach([&](int from, int, const Edges::Side *sides, int many) {
            if (simple) {
                sew(sides[0].side, sides[1].side);
                return;
            }
            // One side of each sheet is sewn to the far side of the next round.
            for (int i = 0; i < many; ++i) {
                const int one = sides[i].side, next = sides[(i + 1) % many].side;
                sew(startsAt(triangles, one, from) ? one : backOf(one), startsAt(triangles, next, from) ? backOf(next) : next);
            }
        });
        soften();
        flip();
    }

    // What joins each two points, and each point's share of the area.
    std::vector<Link> links(std::vector<double> *area) const {
        std::vector<std::vector<Link>> parts{size_t(mostRuns())};
        inRuns(qsizetype(m_from.size()), 30000, [&](qsizetype begin, qsizetype end, int run) {
            for (int s = int(begin); s < int(end); ++s) {
                const int other = m_other[size_t(s)], a = m_from[size_t(s)], b = m_from[size_t(other)];
                if (s > other || a == b)
                    continue;
                const double weight = m_share * (cotangent(s) + cotangent(other)) / 2;
                // Those across a square's corners conduct nothing, and leaving
                // them out leaves less to solve.
                if (weight > 1e-9)
                    parts[size_t(run)].push_back({a, b, weight});
            }
        });
        std::vector<Link> all;
        for (const auto &part : parts)
            all.insert(all.end(), part.begin(), part.end());
        for (size_t s = 0; s < m_from.size(); s += 3) {
            const double third = m_share * areaOf(int(s)) / 3;
            for (size_t c = 0; c < 3; ++c)
                (*area)[size_t(m_from[s + c])] += third;
        }
        return all;
    }

private:
    static bool startsAt(const std::vector<Corners> &triangles, int side, int point) {
        return triangles[size_t(side) / 3][size_t(side) % 3] == point;
    }
    // The same side on the sheet behind, where each triangle goes the other way
    // round.
    int backOf(int side) const { return int(m_from.size() / 2) + side / 3 * 3 + 2 - side % 3; }
    static int after(int side) { return side % 3 == 2 ? side - 2 : side + 1; }
    static int before(int side) { return side % 3 == 0 ? side + 2 : side - 1; }
    void sew(int a, int b) {
        m_other[size_t(a)] = b;
        m_other[size_t(b)] = a;
    }

    double areaOf(int side) const {
        double a = m_length[size_t(side)], b = m_length[size_t(after(side))], c = m_length[size_t(before(side))];
        // Heron's, in the order that loses nothing on thin ones (Kahan).
        if (a < b)
            std::swap(a, b);
        if (a < c)
            std::swap(a, c);
        if (b < c)
            std::swap(b, c);
        return std::sqrt(std::max(0.0, (a + (b + c)) * (c - (a - b)) * (c + (a - b)) * (a + (b - c)))) / 4;
    }
    // Of the corner across from a side.
    double cotangent(int side) const {
        const double a = m_length[size_t(side)], b = m_length[size_t(after(side))], c = m_length[size_t(before(side))];
        return (b * b + c * c - a * a) / std::max(4 * areaOf(side), 1e-300);
    }
    // The cosine of the corner a side starts from.
    double cosineAt(int side) const {
        const double a = m_length[size_t(side)], b = m_length[size_t(before(side))], c = m_length[size_t(after(side))];
        return std::clamp((a * a + b * b - c * c) / (2 * a * b), -1.0, 1.0);
    }

    // Triangles with no area have no angles. Every length is made longer by the
    // same tiny bit, enough that none is as long as the two others together.
    void soften() {
        double sum = 0, missing = 0;
        for (double length : m_length)
            sum += length;
        const double least = std::max(1e-6 * sum / double(std::max<size_t>(m_length.size(), 1)), 1e-12);
        for (size_t s = 0; s < m_length.size(); ++s) {
            const double over = m_length[size_t(after(int(s)))] + m_length[size_t(before(int(s)))] - m_length[s];
            missing = std::max(missing, least - over);
        }
        if (missing > 0)
            for (double &length : m_length)
                length += missing;
    }

    bool isBlunt(int side) const {
        const int other = m_other[size_t(side)];
        return side / 3 != other / 3 && cotangent(side) + cotangent(other) < -1e-9;
    }

    void flip() {
        std::vector<std::vector<int>> parts{size_t(mostRuns())};
        inRuns(qsizetype(m_from.size()), 30000, [&](qsizetype begin, qsizetype end, int run) {
            for (int s = int(begin); s < int(end); ++s)
                if (s < m_other[size_t(s)] && isBlunt(s))
                    parts[size_t(run)].push_back(s);
        });
        std::vector<int> waiting;
        for (const auto &part : parts)
            waiting.insert(waiting.end(), part.begin(), part.end());
        // It always ends, but on numbers rounded off that is no promise.
        size_t left = 50 * m_from.size() + 1000;
        while (!waiting.empty() && left--) {
            const int side = waiting.back();
            waiting.pop_back();
            if (!isBlunt(side))
                continue;
            for (int around : flipped(side))
                waiting.push_back(around);
        }
    }

    // Takes the other diagonal of the two triangles at a side, and returns the
    // four sides round them.
    std::array<int, 4> flipped(int side) {
        const int other = m_other[size_t(side)];
        // The four sides round, beginning where this one ends.
        const std::array<int, 4> old{after(side), before(side), after(other), before(other)};
        const double angle = std::acos(cosineAt(side)) + std::acos(cosineAt(after(other)));
        const double b = m_length[size_t(before(side))], c = m_length[size_t(after(other))];
        const double across = std::sqrt(std::max(b * b + c * c - 2 * b * c * std::cos(angle), 1e-300));
        std::array<int, 4> from, to;
        std::array<double, 4> length;
        for (size_t i = 0; i < 4; ++i) {
            from[i] = m_from[size_t(old[i])];
            to[i] = m_other[size_t(old[i])];
            length[i] = m_length[size_t(old[i])];
        }
        const int one = side / 3 * 3, two = other / 3 * 3;
        const std::array<int, 4> now{one + 1, two, two + 1, one};
        for (size_t i = 0; i < 4; ++i) {
            m_from[size_t(now[i])] = from[i];
            m_length[size_t(now[i])] = length[i];
        }
        // Afterwards, as two of the four can be sewn to each other.
        for (size_t i = 0; i < 4; ++i) {
            const auto own = std::find(old.begin(), old.end(), to[i]);
            sew(now[i], own == old.end() ? to[i] : now[size_t(own - old.begin())]);
        }
        // One is the far side of the second triangle, side one's start, on to
        // the third and back; the other the rest.
        m_from[size_t(one) + 2] = from[1];
        m_from[size_t(two) + 2] = from[3];
        m_length[size_t(one) + 2] = m_length[size_t(two) + 2] = across;
        sew(one + 2, two + 2);
        return now;
    }

    double m_share = 1;
    std::vector<int> m_from, m_other; // Where each side starts, and that it is sewn to.
    std::vector<double> m_length;
};

// ---- Solving for the warmth -------------------------------------------------

// The factors of a matrix that is a sum of links between points of a surface and
// a hold on some of them, found once for all bones (Cholesky). The surface is cut
// in two by the few points along a plane, each half again, and so on; the points
// of each cut are solved after all of what they part (nested dissection), which
// keeps the factors small, and each cut is a small full matrix (the multifrontal
// method), which is quick work.
//
// The matrix has nothing above 0 off its diagonal, so the factors haven't either,
// and solving only ever adds numbers of one sign: single precision loses nothing.
class Factors {
public:
    static constexpr int lanes = 8; // Bones solved side by side.

    // hold is what is added to each point's own; every connected piece must have
    // some.
    Factors(const std::vector<V> &places, const std::vector<Link> &links, const std::vector<double> &hold)
        : m_count(int(places.size())), m_order(places.size()), m_place(places.size()), m_half(places.size()) {
        std::vector<int> firstAt(places.size() + 1, 0);
        for (const Link &link : links) {
            ++firstAt[size_t(link.a) + 1];
            ++firstAt[size_t(link.b) + 1];
        }
        std::partial_sum(firstAt.begin(), firstAt.end(), firstAt.begin());
        std::vector<Entry> entries(size_t(firstAt.back()));
        std::vector<int> next(firstAt.begin(), firstAt.end() - 1);
        for (const Link &link : links) {
            entries[size_t(next[size_t(link.a)]++)] = {link.b, link.weight};
            entries[size_t(next[size_t(link.b)]++)] = {link.a, link.weight};
        }
        std::iota(m_order.begin(), m_order.end(), 0);
        for (auto &half : m_half)
            half.store(0, std::memory_order_relaxed);

        // The first cuts one after another, and what they leave side by side.
        const Matrix matrix{places, firstAt, entries, hold};
        std::vector<Piece> pieces;
        std::vector<Block> top;
        cut(matrix, 0, m_count, 0, &top, &pieces);
        std::vector<std::vector<Block>> under(pieces.size());
        eachInTurn(int(pieces.size()), [&](int i) {
            cut(matrix, pieces[size_t(i)].begin, pieces[size_t(i)].end, topLevels, &under[size_t(i)], nullptr);
        });
        for (int i = 0; i < m_count; ++i)
            m_place[size_t(m_order[size_t(i)])] = i;
        eachInTurn(int(pieces.size()), [&](int i) {
            std::vector<int> local(size_t(m_count), -1);
            for (Block &block : under[size_t(i)])
                factor(matrix, &block, &under[size_t(i)], &local);
        });

        // All in one list, each after those it parts.
        std::vector<int> lastOf;
        for (auto &blocks : under) {
            const int by = int(m_blocks.size());
            for (Block &block : blocks) {
                for (int &part : block.parts)
                    part += part >= 0 ? by : 0;
                m_blocks.push_back(std::move(block));
            }
            lastOf.push_back(int(m_blocks.size()) - 1);
        }
        const int by = int(m_blocks.size());
        for (Block &block : top) {
            // A part of these is a piece, written as -2 and below, or one of them.
            for (int &part : block.parts)
                part = part <= -2 ? lastOf[size_t(-2 - part)] : part >= 0 ? part + by : -1;
            m_blocks.push_back(std::move(block));
        }
        // Those of a level need nothing of each other.
        for (int level = topLevels; level-- > 0;) {
            std::vector<int> at;
            for (int i = by; i < int(m_blocks.size()); ++i)
                if (m_blocks[size_t(i)].level == level)
                    at.push_back(i);
            eachInTurn(int(at.size()), [&](int i) {
                std::vector<int> local(size_t(m_count), -1);
                factor(matrix, &m_blocks[size_t(at[size_t(i)])], &m_blocks, &local);
            });
        }
    }

    // Where a point's numbers are in what solve() works on.
    int placeOf(int point) const { return m_place[size_t(point)]; }

    // Solves for as many right sides as there are lanes, laid side by side for
    // each point, in place.
    void solve(float *x) const {
        std::vector<float> below;
        for (const Block &block : m_blocks) {
            const int own = block.count, all = own + int(block.below.size());
            float *mine = x + qsizetype(block.first) * lanes;
            for (int i = 0; i < all; ++i) {
                const float *row = block.lower.data() + qsizetype(i) * own;
                float sum[lanes] = {};
                const int until = std::min(i, own);
                for (int k = 0; k < until; ++k)
                    for (int l = 0; l < lanes; ++l)
                        sum[l] += row[k] * mine[k * lanes + l];
                if (i < own) {
                    for (int l = 0; l < lanes; ++l)
                        mine[i * lanes + l] = (mine[i * lanes + l] - sum[l]) * row[i];
                } else {
                    float *to = x + qsizetype(block.below[size_t(i - own)]) * lanes;
                    for (int l = 0; l < lanes; ++l)
                        to[l] -= sum[l];
                }
            }
        }
        for (size_t b = m_blocks.size(); b-- > 0;) {
            const Block &block = m_blocks[b];
            const int own = block.count, all = own + int(block.below.size());
            float *mine = x + qsizetype(block.first) * lanes;
            for (int i = all; i-- > 0;) {
                const float *row = block.lower.data() + qsizetype(i) * own;
                float by[lanes];
                if (i < own) {
                    for (int l = 0; l < lanes; ++l)
                        by[l] = mine[i * lanes + l] *= row[i];
                } else {
                    std::copy_n(x + qsizetype(block.below[size_t(i - own)]) * lanes, lanes, by);
                }
                const int until = std::min(i, own);
                for (int k = 0; k < until; ++k)
                    for (int l = 0; l < lanes; ++l)
                        mine[k * lanes + l] -= row[k] * by[l];
            }
        }
    }

private:
    static constexpr int leaf = 24;     // So few points aren't cut further.
    static constexpr int topLevels = 6; // How many cuts deep the pieces begin.

    struct Entry {
        int to;
        double weight;
    };
    struct Matrix {
        const std::vector<V> &places;
        const std::vector<int> &firstAt;
        const std::vector<Entry> &entries;
        const std::vector<double> &hold;
    };
    struct Piece {
        int begin, end;
    };
    // The points of one cut, or of a piece not cut further.
    struct Block {
        int first = 0, count = 0, level = 0;
        std::array<int, 2> parts{-1, -1}; // What it parts.
        std::vector<int> below;           // The later points it is tied to, in order.
        // Its rows of the factor, its own points' and then those of below, each
        // of as many numbers as it has points; one over them on the diagonal.
        std::vector<float> lower;
        std::vector<double> rest; // What it leaves for below, until that is used.
    };

    // Puts the points from begin to end in order and adds their blocks. With
    // pieces, stops topLevels down and leaves those there.
    int cut(const Matrix &matrix, int begin, int end, int level, std::vector<Block> *blocks, std::vector<Piece> *pieces) {
        if (pieces && level == topLevels) {
            pieces->push_back({begin, end});
            return -1 - int(pieces->size());
        }
        Block block;
        block.level = level;
        if (end - begin <= leaf) {
            // Levels of the top are all there, though they may be empty.
            if (pieces) {
                block.parts = {cut(matrix, begin, begin, level + 1, blocks, pieces), cut(matrix, begin, end, level + 1, blocks, pieces)};
                begin = end;
            }
            block.first = begin;
            block.count = end - begin;
            blocks->push_back(std::move(block));
            return int(blocks->size()) - 1;
        }
        V low = matrix.places[size_t(m_order[size_t(begin)])], high = low;
        for (int i = begin; i < end; ++i)
            for (int c = 0; c < 3; ++c) {
                const float at = matrix.places[size_t(m_order[size_t(i)])][c];
                low[c] = std::min(low[c], at);
                high[c] = std::max(high[c], at);
            }
        const V size = high - low;
        const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
        const int middle = begin + (end - begin) / 2;
        const auto from = m_order.begin();
        std::nth_element(from + begin, from + middle, from + end, [&](int a, int b) {
            const float p = matrix.places[size_t(a)][axis], q = matrix.places[size_t(b)][axis];
            return p != q ? p < q : a < b;
        });
        // Each half has a number no other has, so a neighbour's tells whether it
        // is across the cut, whatever other threads are writing for theirs.
        const int one = 2 * middle + 1, two = one + 1;
        for (int i = begin; i < end; ++i)
            m_half[size_t(m_order[size_t(i)])].store(i < middle ? one : two, std::memory_order_relaxed);
        const auto isAt = [&](int point, int half) { return m_half[size_t(point)].load(std::memory_order_relaxed) == half; };
        const auto across = [&](int point, int half) {
            int count = 0;
            for (int e = matrix.firstAt[size_t(point)]; e < matrix.firstAt[size_t(point) + 1]; ++e)
                count += isAt(matrix.entries[size_t(e)].to, half);
            return count;
        };
        // A point tied to very many, as the middle of a fan is, goes in the cut
        // itself rather than all of those.
        for (int i = begin; i < end; ++i) {
            const int point = m_order[size_t(i)];
            if (matrix.firstAt[size_t(point) + 1] - matrix.firstAt[size_t(point)] > 24 && across(point, i < middle ? two : one) > 12)
                m_half[size_t(point)].store(-one, std::memory_order_relaxed);
        }
        std::vector<int> edgeOne, edgeTwo;
        for (int i = begin; i < end; ++i) {
            const int point = m_order[size_t(i)];
            if (!isAt(point, -one) && across(point, i < middle ? two : one))
                (i < middle ? edgeOne : edgeTwo).push_back(point);
        }
        for (int point : edgeOne.size() <= edgeTwo.size() ? edgeOne : edgeTwo)
            m_half[size_t(point)].store(-one, std::memory_order_relaxed);
        const int afterOne = int(std::stable_partition(from + begin, from + end, [&](int p) { return isAt(p, one); }) - from);
        const int afterTwo = int(std::stable_partition(from + afterOne, from + end, [&](int p) { return isAt(p, two); }) - from);
        block.parts[0] = cut(matrix, begin, afterOne, level + 1, blocks, pieces);
        block.parts[1] = cut(matrix, afterOne, afterTwo, level + 1, blocks, pieces);
        block.first = afterTwo;
        block.count = end - afterTwo;
        blocks->push_back(std::move(block));
        return int(blocks->size()) - 1;
    }

    // local has -1 for every place, and is left so.
    void factor(const Matrix &matrix, Block *block, std::vector<Block> *blocks, std::vector<int> *local) const {
        const int own = block->count, end = block->first + own;
        std::vector<int> &below = block->below;
        const auto meet = [&](int place) {
            if (place >= end && (*local)[size_t(place)] < 0) {
                (*local)[size_t(place)] = 0;
                below.push_back(place);
            }
        };
        for (int place = block->first; place < end; ++place) {
            const size_t point = size_t(m_order[size_t(place)]);
            for (int e = matrix.firstAt[point]; e < matrix.firstAt[point + 1]; ++e)
                meet(m_place[size_t(matrix.entries[size_t(e)].to)]);
        }
        for (int part : block->parts)
            if (part >= 0)
                for (int place : (*blocks)[size_t(part)].below)
                    meet(place);
        std::sort(below.begin(), below.end());
        for (int i = 0; i < own; ++i)
            (*local)[size_t(block->first + i)] = i;
        for (size_t i = 0; i < below.size(); ++i)
            (*local)[size_t(below[i])] = own + int(i);

        const int all = own + int(below.size());
        // By columns, only what is on and under the diagonal.
        std::vector<double> front(size_t(all) * size_t(all), 0.0);
        const auto column = [&](int j) { return front.data() + qsizetype(j) * all; };
        for (int i = 0; i < own; ++i) {
            const size_t point = size_t(m_order[size_t(block->first + i)]);
            double *to = column(i);
            to[i] += matrix.hold[point];
            for (int e = matrix.firstAt[point]; e < matrix.firstAt[point + 1]; ++e) {
                const Entry &entry = matrix.entries[size_t(e)];
                to[i] += entry.weight;
                // Those before are in what the parts left.
                if (const int row = (*local)[size_t(m_place[size_t(entry.to)])]; row > i)
                    to[row] -= entry.weight;
            }
        }
        for (int part : block->parts) {
            if (part < 0)
                continue;
            Block &done = (*blocks)[size_t(part)];
            const size_t size = done.below.size();
            for (size_t j = 0; j < size; ++j) {
                double *to = column((*local)[size_t(done.below[j])]);
                const double *from = done.rest.data() + j * size;
                for (size_t i = j; i < size; ++i)
                    to[(*local)[size_t(done.below[i])]] += from[i];
            }
            std::vector<double>().swap(done.rest);
        }
        for (int i = 0; i < own; ++i)
            (*local)[size_t(block->first + i)] = -1;
        for (int place : below)
            (*local)[size_t(place)] = -1;

        // Some columns at a time, so that what they change stays near at hand.
        constexpr int width = 32;
        const auto take = [&](int j, int from, int to) {
            double *into = column(j);
            int k = from;
            for (; k + 4 <= to; k += 4) {
                const double *a = column(k), *b = column(k + 1), *c = column(k + 2), *d = column(k + 3);
                const double p = a[j], q = b[j], r = c[j], s = d[j];
                for (int i = j; i < all; ++i)
                    into[i] -= (a[i] * p + b[i] * q) + (c[i] * r + d[i] * s);
            }
            for (; k < to; ++k) {
                const double *a = column(k);
                const double p = a[j];
                for (int i = j; i < all; ++i)
                    into[i] -= a[i] * p;
            }
        };
        for (int from = 0; from < own; from += width) {
            const int to = std::min(from + width, own);
            for (int j = from; j < to; ++j) {
                take(j, from, j);
                double *mine = column(j);
                // Something holds every piece, so this is above 0 but for what
                // rounding took; then the point is left without warmth.
                const double pivot = mine[j] > 1e-280 ? 1 / std::sqrt(mine[j]) : 0;
                for (int i = j; i < all; ++i)
                    mine[i] *= pivot;
            }
            // Only the largest cuts have so much left that threads help.
            const qsizetype left = all - to;
            if (left * left * (to - from) > 4000000) {
                const int strips = int((left + 15) / 16);
                eachInTurn(strips, [&](int strip) {
                    for (int j = to + 16 * strip; j < std::min(all, to + 16 * (strip + 1)); ++j)
                        take(j, from, to);
                });
            } else {
                for (int j = to; j < all; ++j)
                    take(j, from, to);
            }
        }

        block->lower.resize(size_t(all) * size_t(own));
        for (int j = 0; j < own; ++j) {
            const double *mine = column(j);
            block->lower[size_t(j) * size_t(own) + size_t(j)] = mine[j] > 0 ? float(1 / mine[j]) : 0;
            for (int i = j + 1; i < all; ++i)
                block->lower[size_t(i) * size_t(own) + size_t(j)] = float(mine[i]);
        }
        const size_t size = below.size();
        block->rest.resize(size * size);
        for (size_t j = 0; j < size; ++j)
            std::copy(column(own + int(j)) + own + j, column(own + int(j)) + all, block->rest.data() + j * size + j);
    }

    int m_count;
    std::vector<int> m_order, m_place; // The point at each place, and the place of each point.
    std::vector<std::atomic<int>> m_half;
    std::vector<Block> m_blocks;
};

// ---- What a bone sees -------------------------------------------------------

// The boxes a line from one point to another goes through.
class Sight {
public:
    Sight(const QVector<V> &points, const std::vector<Corners> &triangles)
        : m_order(TriangleTree::sorted(points, flat(triangles))), m_tree(points, m_order, false) {}

    // Whether nothing is between a point of the mesh and a place. Something is
    // when the line goes into a surface from the open air: the inside of a body
    // is where its own bones are, and coming out of it is no hindrance, but
    // what is behind another skin is another limb. So parts that overlap don't
    // hide the bones in them from each other. within says that the line sets
    // out inwards.
    bool isClear(int point, const V &from, const V &to, bool within, std::vector<std::pair<float, bool>> *met) const {
        met->clear();
        const V way = to - from;
        const auto over = [](float c) { return std::abs(c) > 1e-20f ? 1 / c : std::copysign(1e20f, c); };
        const V inverse(over(way.x()), over(way.y()), over(way.z()));
        const auto &nodes = m_tree.nodes();
        std::array<int, 64> stack;
        int waiting = 0;
        // A tree of nothing still has a box, which leads nowhere.
        if (m_tree.count() > 0)
            stack[size_t(waiting++)] = 0;
        while (waiting) {
            const int at = stack[size_t(--waiting)];
            const TriangleTree::Node &node = nodes[size_t(at)];
            float near = 0, far = 1;
            for (int i = 0; i < 3; ++i) {
                const float a = (node.low[i] - slack - from[i]) * inverse[i], b = (node.high[i] + slack - from[i]) * inverse[i];
                near = std::max(near, std::min(a, b));
                far = std::min(far, std::max(a, b));
            }
            if (near > far)
                continue;
            if (!node.count) {
                stack[size_t(waiting++)] = node.next;
                stack[size_t(waiting++)] = at + 1;
                continue;
            }
            for (int i = node.first; i < node.first + node.count; ++i) {
                const int *corners = m_order.corners.constData() + 3 * i;
                // The point's own triangles meet the line where it starts.
                if (corners[0] == point || corners[1] == point || corners[2] == point)
                    continue;
                meet(m_tree.triangle(i), from, way, met);
            }
        }
        std::sort(met->begin(), met->end());
        int depth = within;
        for (size_t i = 0; i < met->size(); ++i) {
            // Through an edge it meets both triangles, which is once.
            if (i && (*met)[i].second == (*met)[i - 1].second && (*met)[i].first - (*met)[i - 1].first < 1e-5f)
                continue;
            if (!(*met)[i].second)
                depth = std::max(0, depth - 1);
            else if (depth++ == 0)
                return false;
        }
        return true;
    }

private:
    static constexpr float slack = 1e-6f; // The mesh is about 1 across.

    static QVector<int> flat(const std::vector<Corners> &triangles) {
        QVector<int> all;
        all.reserve(qsizetype(triangles.size()) * 3);
        for (const Corners &t : triangles)
            all << t[0] << t[1] << t[2];
        return all;
    }
    static void meet(const V *t, const V &from, const V &way, std::vector<std::pair<float, bool>> *met) {
        const V e1 = t[1] - t[0], e2 = t[2] - t[0], p = cross(way, e2);
        const float det = dot(e1, p);
        if (det == 0)
            return;
        // A hair wider than it is, so that no line slips through between two.
        constexpr float edge = 1e-5f;
        const V s = from - t[0], q = cross(s, e1);
        const float u = dot(s, p) / det, v = dot(way, q) / det, at = dot(e2, q) / det;
        if (u >= -edge && v >= -edge && u + v <= 1 + edge && at > 1e-4f && at < 1 - 1e-4f)
            met->push_back({at, det > 0});
    }

    TriangleTree::Order m_order;
    TriangleTree m_tree;
};

V nearestOnBone(const BoneSegment &bone, const V &p) {
    const V along = bone.tail - bone.head;
    const float size = along.lengthSquared();
    return size > 0 ? bone.head + along * std::clamp(dot(p - bone.head, along) / size, 0.0f, 1.0f) : bone.head;
}

// ---- Weights taken from the nearest surface ---------------------------------

// How much each corner has of the place on a triangle nearest a point.
std::array<float, 3> sharesNear(const V *t, const V &p) {
    const V ab = t[1] - t[0], ac = t[2] - t[0], ap = p - t[0];
    const float d1 = dot(ab, ap), d2 = dot(ac, ap);
    if (d1 <= 0 && d2 <= 0)
        return {1, 0, 0};
    const V bp = p - t[1];
    const float d3 = dot(ab, bp), d4 = dot(ac, bp);
    if (d3 >= 0 && d4 <= d3)
        return {0, 1, 0};
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0 && d1 >= 0 && d3 <= 0)
        return {1 - d1 / (d1 - d3), d1 / (d1 - d3), 0};
    const V cp = p - t[2];
    const float d5 = dot(ab, cp), d6 = dot(ac, cp);
    if (d6 >= 0 && d5 <= d6)
        return {0, 0, 1};
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0 && d2 >= 0 && d6 <= 0)
        return {1 - d2 / (d2 - d6), 0, d2 / (d2 - d6)};
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0 && d4 - d3 >= 0 && d5 - d6 >= 0) {
        const float s = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return {0, 1 - s, s};
    }
    const float whole = va + vb + vc;
    return whole > 0 ? std::array<float, 3>{va / whole, vb / whole, vc / whole} : std::array<float, 3>{1, 0, 0};
}

class NearestSurface {
public:
    // A triangle may be three times the same point, for one with no faces.
    NearestSurface(const QVector<V> &points, const QVector<int> &corners)
        : m_order(TriangleTree::sorted(points, corners)), m_tree(points, m_order, false) {}
    // use(corner, share) for the corners of the triangle nearest a point.
    template <typename Use>
    void at(const V &point, const Use &use) const {
        int triangle = -1;
        m_tree.distance(point, std::numeric_limits<float>::infinity(), &triangle);
        if (triangle < 0)
            return;
        const std::array<float, 3> shares = sharesNear(m_tree.triangle(triangle), point);
        // One that rounding alone gave a share would leave a trace of its bones.
        for (int c = 0; c < 3; ++c)
            if (shares[size_t(c)] > 1e-5f)
                use(m_order.corners.at(3 * triangle + c), shares[size_t(c)]);
    }

private:
    TriangleTree::Order m_order;
    TriangleTree m_tree;
};

// Whether every corner is a point there is.
bool facesHold(const PolyMesh &mesh) {
    for (const Face face : mesh.faces)
        for (int corner : face)
            if (corner < 0 || corner >= mesh.vertices.size())
                return false;
    return true;
}

// The first of those joined to a point.
int rootOf(std::vector<int> *of, int i) {
    while ((*of)[size_t(i)] != i)
        i = (*of)[size_t(i)] = (*of)[size_t((*of)[size_t(i)])];
    return i;
}
} // namespace

// ---- Automatic weights ------------------------------------------------------

WeightResult automaticWeights(const PolyMesh &mesh, const QVector<BoneSegment> &bones, const WeightOptions &options) {
    WeightResult result;
    const auto failed = [&](const QString &why) {
        result.error = why;
        return result;
    };
    if (bones.isEmpty())
        return failed(QStringLiteral("there are no bones"));
    if (bones.size() > 65536)
        return failed(QStringLiteral("there are %1 bones, and 65536 is the most").arg(bones.size()));
    for (qsizetype b = 0; b < bones.size(); ++b)
        if (!isFinite(bones.at(b).head) || !isFinite(bones.at(b).tail) || !std::isfinite(bones.at(b).radius))
            return failed(QStringLiteral("bone %1 isn't at any place").arg(b));
    for (qsizetype v = 0; v < mesh.vertices.size(); ++v)
        if (!isFinite(mesh.vertices.at(v)))
            return failed(QStringLiteral("point %1 isn't at any place").arg(v));
    if (!facesHold(mesh))
        return failed(QStringLiteral("a face has a corner that isn't a point of the mesh"));
    const int count = int(mesh.vertices.size());
    const size_t all = size_t(count);
    if (count == 0)
        return result;

    // Everything as if the mesh were 1 across and in the middle, so that its size
    // and place make no difference.
    V low = mesh.vertices.first(), high = low;
    const auto take = [&](const V &p) {
        for (int c = 0; c < 3; ++c) {
            low[c] = std::min(low[c], p[c]);
            high[c] = std::max(high[c], p[c]);
        }
    };
    for (const V &p : mesh.vertices)
        take(p);
    const V middle = low / 2 + high / 2;
    // One that is all in one place is measured by its bones.
    if (!((high - low).length() > 0))
        for (const BoneSegment &bone : bones) {
            take(bone.head);
            take(bone.tail);
        }
    const float size = (high - low).length() > 0 ? (high - low).length() : 1;
    const auto placed = [&](const V &p) { return (p - middle) / size; };
    QVector<V> points(count);
    std::transform(mesh.vertices.cbegin(), mesh.vertices.cend(), points.begin(), placed);
    std::vector<BoneSegment> segments;
    for (const BoneSegment &bone : bones)
        segments.push_back({placed(bone.head), placed(bone.tail), std::max(0.0f, bone.radius / size)});

    // The surface, with open seams joined. From here on a point is the first of
    // those joined at its place.
    std::vector<Corners> triangles = trianglesOf(mesh);
    std::vector<int> joined(all);
    std::iota(joined.begin(), joined.end(), 0);
    Edges edges(triangles, count);
    if (joinSeams(edges, points.constData(), &joined)) {
        for (Corners &t : triangles)
            for (int &corner : t)
                corner = joined[size_t(corner)];
        triangles.erase(std::remove_if(triangles.begin(), triangles.end(),
                                       [](const Corners &t) { return t[0] == t[1] || t[1] == t[2] || t[2] == t[0]; }),
                        triangles.end());
        edges = Edges(triangles, count);
    }
    std::vector<double> area(size_t(count), 0.0);
    std::vector<Link> links;
    if (!triangles.empty())
        links = Surface(triangles, edges, points.constData()).links(&area);

    // Which part each is of.
    std::vector<int> part(all);
    std::iota(part.begin(), part.end(), 0);
    for (const Corners &t : triangles)
        for (size_t c = 1; c < 3; ++c) {
            const int a = rootOf(&part, t[0]), b = rootOf(&part, t[c]);
            part[size_t(std::max(a, b))] = std::min(a, b);
        }
    for (int v = 0; v < count; ++v)
        part[size_t(v)] = rootOf(&part, v);
    // One no face has is a part by itself, with nothing to measure it by.
    for (double &each : area)
        each = each > 0 ? each : 1e-12;

    // The nearest bones of each point, several when they are as near, and
    // whether it sees them.
    struct Near {
        int point, bone;
        bool seen;
    };
    std::vector<float> distance(size_t(count), 0.0f);
    std::vector<Near> near;
    {
        // The normals of a point's triangles say whether a line sets out inwards.
        std::vector<int> firstAt(size_t(count) + 1, 0), around(triangles.size() * 3);
        std::vector<V> normals(triangles.size());
        for (size_t t = 0; t < triangles.size(); ++t) {
            normals[t] = cross(points.at(triangles[t][1]) - points.at(triangles[t][0]), points.at(triangles[t][2]) - points.at(triangles[t][0]));
            for (int corner : triangles[t])
                ++firstAt[size_t(corner) + 1];
        }
        std::partial_sum(firstAt.begin(), firstAt.end(), firstAt.begin());
        std::vector<int> next(firstAt.begin(), firstAt.end() - 1);
        for (size_t t = 0; t < triangles.size(); ++t)
            for (int corner : triangles[t])
                around[size_t(next[size_t(corner)]++)] = int(t);
        // A heel is as near to where the shin ends as to where the foot begins, which is one
        // place. It is past the shin, and goes with the foot: where the next bone turns off,
        // what lies beyond the one before is the next one's alone.
        std::vector<std::vector<size_t>> turnsInto(segments.size());
        for (size_t b = 0; b < segments.size(); ++b)
            for (size_t on = 0; on < segments.size(); ++on) {
                const V way = segments[b].tail - segments[b].head, next = segments[on].tail - segments[on].head;
                if (on != b && (segments[on].head - segments[b].tail).length() <= 1e-4f * way.length() && dot(way, next) < 0.7f * way.length() * next.length() && next.length() > 0)
                    turnsInto[b].push_back(on);
            }
        const Sight sight(points, triangles);
        const V *place = points.constData();
        std::vector<std::vector<Near>> parts{size_t(mostRuns())};
        inRuns(count, 500, [&](qsizetype begin, qsizetype end, int run) {
            std::vector<float> away(segments.size());
            std::vector<std::pair<float, bool>> met;
            for (int v = int(begin); v < int(end); ++v) {
                if (joined[size_t(v)] != v)
                    continue;
                float least = std::numeric_limits<float>::infinity();
                for (size_t b = 0; b < segments.size(); ++b) {
                    away[b] = (nearestOnBone(segments[b], place[v]) - place[v]).length() - segments[b].radius;
                    least = std::min(least, away[b]);
                }
                distance[size_t(v)] = std::max(least, 1e-4f);
                const float within = least + 1e-4f * std::abs(least) + 1e-6f;
                for (size_t b = 0; b < segments.size(); ++b) {
                    if (away[b] > within || std::any_of(turnsInto[b].begin(), turnsInto[b].end(), [&](size_t on) {
                            return away[on] <= within && dot(place[v] - segments[b].tail, segments[b].tail - segments[b].head) > 0;
                        }))
                        continue;
                    const V to = nearestOnBone(segments[b], place[v]);
                    bool inwards = firstAt[size_t(v)] < firstAt[size_t(v) + 1];
                    for (int i = firstAt[size_t(v)]; i < firstAt[size_t(v) + 1] && inwards; ++i)
                        inwards = dot(normals[size_t(around[size_t(i)])], to - place[v]) < 0;
                    parts[size_t(run)].push_back({v, int(b), sight.isClear(v, place[v], to, inwards, &met)});
                }
            }
        });
        for (const auto &each : parts)
            near.insert(near.end(), each.begin(), each.end());
    }

    // How each part is to get its weights: by its own warmth, when bones see
    // enough of it. A shirt is lit through its sleeves at most, and is better off
    // with what the body under it has; but not a body with what a small thing in
    // it has.
    enum How : char { ByHeat, FromSurface, ByDistance };
    std::vector<double> whole(size_t(count), 0.0), seen(size_t(count), 0.0);
    std::vector<int> seenBones(size_t(count), 0);
    for (const Near &each : near)
        seenBones[size_t(each.point)] += each.seen;
    for (int v = 0; v < count; ++v)
        if (joined[size_t(v)] == v) {
            whole[size_t(part[size_t(v)])] += area[size_t(v)];
            seen[size_t(part[size_t(v)])] += seenBones[size_t(v)] ? area[size_t(v)] : 0;
        }
    double lit = 0, dim = 0;
    for (size_t p = 0; p < size_t(count); ++p)
        (seen[p] >= 0.2 * whole[p] ? lit : dim) += seen[p] > 0 ? whole[p] : 0;
    std::vector<char> how(size_t(count), ByHeat);
    for (size_t p = 0; p < size_t(count); ++p) {
        if (!(whole[p] > 0) || seen[p] >= 0.2 * whole[p])
            continue;
        if (lit >= whole[p] / 4)
            how[p] = FromSurface;
        else if (!(seen[p] > 0))
            how[p] = lit + dim >= whole[p] / 4 ? FromSurface : ByDistance;
    }
    const auto howOf = [&](int point) { return How(how[size_t(part[size_t(point)])]); };

    // Those that are solved for, and what warms them.
    std::vector<int> row(size_t(count), -1), solved;
    for (int v = 0; v < count; ++v)
        if (joined[size_t(v)] == v && howOf(v) != FromSurface) {
            row[size_t(v)] = int(solved.size());
            solved.push_back(v);
        }
    SkinWeights weights = emptyWeights(count);
    auto *bonesTo = weights.bones.data();
    auto *weightsTo = weights.weights.data();
    // The nearest bone alone, for a point that got nothing.
    std::vector<int> nearest(size_t(count), 0);
    for (size_t i = near.size(); i-- > 0;)
        nearest[size_t(near[i].point)] = near[i].bone;
    {
        std::vector<double> hold(solved.size(), 0.0);
        struct Warmed {
            int row;
            float by;
        };
        std::vector<std::vector<Warmed>> warmed(segments.size());
        const double heat = std::isfinite(options.heat) ? std::max(1e-6, double(options.heat)) : 1;
        for (const Near &each : near) {
            const int at = row[size_t(each.point)];
            if (at < 0 || !(each.seen || howOf(each.point) == ByDistance))
                continue;
            const double away = double(distance[size_t(each.point)]);
            // Four times what the paper has, which is what Blender's comes to.
            const double by = 4 * heat * area[size_t(each.point)] / (away * away);
            hold[size_t(at)] += by;
            warmed[size_t(each.bone)].push_back({at, float(by)});
        }
        std::vector<int> warm;
        for (size_t b = 0; b < warmed.size(); ++b)
            if (!warmed[b].empty())
                warm.push_back(int(b));
        std::vector<V> places;
        places.reserve(solved.size());
        for (int v : solved)
            places.push_back(points.at(v));
        std::vector<Link> between;
        between.reserve(links.size());
        for (const Link &link : links)
            if (row[size_t(link.a)] >= 0 && row[size_t(link.b)] >= 0)
                between.push_back({row[size_t(link.a)], row[size_t(link.b)], link.weight});
        const Factors factors(places, between, hold);

        // A few bones for each thread at a time, and of those only the largest
        // four at each point are kept, so that a large mesh with many bones needs
        // no more memory than with few.
        struct Best {
            std::array<float, mostInfluences> weight{};
            std::array<int, mostInfluences> bone{};
        };
        std::vector<Best> best(solved.size());
        constexpr int lanes = Factors::lanes;
        const int blocks = (int(warm.size()) + lanes - 1) / lanes, atOnce = mostRuns();
        std::vector<std::vector<float>> sides{size_t(std::min(blocks, atOnce))};
        for (int block = 0; block < blocks; block += atOnce) {
            const int now = std::min(atOnce, blocks - block);
            eachInTurn(now, [&](int i) {
                std::vector<float> &x = sides[size_t(i)];
                x.assign(solved.size() * lanes, 0.0f);
                for (int l = 0; l < lanes && (block + i) * lanes + l < int(warm.size()); ++l)
                    for (const Warmed &each : warmed[size_t(warm[size_t((block + i) * lanes + l)])])
                        x[size_t(factors.placeOf(each.row)) * lanes + size_t(l)] = each.by;
                factors.solve(x.data());
            });
            inRuns(qsizetype(solved.size()), 4000, [&](qsizetype begin, qsizetype end, int) {
                for (size_t r = size_t(begin); r < size_t(end); ++r) {
                    Best &mine = best[r];
                    const size_t from = size_t(factors.placeOf(int(r))) * lanes;
                    for (int i = 0; i < now; ++i)
                        for (int l = 0; l < lanes && (block + i) * lanes + l < int(warm.size()); ++l) {
                            const float weight = sides[size_t(i)][from + size_t(l)];
                            if (!(weight > mine.weight[mostInfluences - 1]))
                                continue;
                            int k = mostInfluences - 1;
                            for (; k > 0 && weight > mine.weight[size_t(k) - 1]; --k) {
                                mine.weight[size_t(k)] = mine.weight[size_t(k) - 1];
                                mine.bone[size_t(k)] = mine.bone[size_t(k) - 1];
                            }
                            mine.weight[size_t(k)] = weight;
                            mine.bone[size_t(k)] = warm[size_t((block + i) * lanes + l)];
                        }
                }
            });
        }

        const float least = std::isfinite(options.least) ? std::max(0.0f, options.least) : 0;
        inRuns(qsizetype(solved.size()), 4000, [&](qsizetype begin, qsizetype end, int) {
            Mix mix;
            for (size_t r = size_t(begin); r < size_t(end); ++r) {
                mix.clear();
                const Best &mine = best[r];
                // The warmth of all bones is 1 together at every point; one far
                // from it is what rounding made of nothing.
                if (std::isfinite(mine.weight[0]) && mine.weight[0] > 1e-6f)
                    for (size_t k = 0; k < mostInfluences; ++k) {
                        const float w = mine.weight[k];
                        // The one that holds most always stays.
                        const float kept = k == 0 || w >= 2 * least ? w : w <= least ? 0 : (w - least) / least * 2 * least;
                        mix.add(mine.bone[k], double(kept));
                    }
                const int v = solved[r];
                if (!mix.write(&bonesTo[v], &weightsTo[v])) {
                    bonesTo[v] = {quint16(nearest[size_t(v)])};
                    weightsTo[v] = {1};
                }
            }
        });
    }

    // The parts that take after the surface nearest to them.
    if (int(solved.size()) < count) {
        QVector<int> corners;
        std::vector<char> inFace(size_t(count), 0);
        for (const Corners &t : triangles)
            if (row[size_t(t[0])] >= 0)
                for (int corner : t) {
                    corners << corner;
                    inFace[size_t(corner)] = 1;
                }
        for (int v : solved)
            if (!inFace[size_t(v)])
                corners << v << v << v;
        std::vector<int> others;
        for (int v = 0; v < count; ++v)
            if (joined[size_t(v)] == v && row[size_t(v)] < 0)
                others.push_back(v);
        if (!others.empty()) {
            const NearestSurface surface(points, corners);
            const SkinWeights known = weights;
            const V *place = points.constData();
            inRuns(qsizetype(others.size()), 500, [&](qsizetype begin, qsizetype end, int) {
                Mix mix;
                for (size_t i = size_t(begin); i < size_t(end); ++i) {
                    const int v = others[i];
                    mix.clear();
                    surface.at(place[v], [&](int corner, float share) { mix.add(known, corner, double(share)); });
                    if (!mix.write(&bonesTo[v], &weightsTo[v])) {
                        bonesTo[v] = {quint16(nearest[size_t(v)])};
                        weightsTo[v] = {1};
                    }
                }
            });
        }
    }
    for (int v = 0; v < count; ++v) {
        const int first = joined[size_t(v)];
        bonesTo[v] = bonesTo[first];
        weightsTo[v] = weightsTo[first];
        if (howOf(first) != ByHeat)
            result.unreached << v;
    }
    result.weights = std::move(weights);
    return result;
}

// ---- Changing weights -------------------------------------------------------

SkinWeights limited(const QVector<QVector<Influence>> &influences) {
    SkinWeights weights = emptyWeights(influences.size());
    Mix mix;
    for (qsizetype i = 0; i < influences.size(); ++i) {
        mix.clear();
        for (const Influence &each : influences.at(i))
            mix.add(each.bone, double(each.weight));
        mix.write(&weights.bones[i], &weights.weights[i]);
    }
    return weights;
}

SkinWeights normalised(const SkinWeights &weights) {
    SkinWeights result = emptyWeights(std::min(weights.bones.size(), weights.weights.size()));
    Mix mix;
    for (int i = 0; i < int(result.size()); ++i) {
        mix.clear();
        mix.add(weights, i, 1);
        mix.write(&result.bones[i], &result.weights[i]);
    }
    return result;
}

SkinWeights smoothed(const PolyMesh &mesh, const SkinWeights &weights, float amount, int rounds, const QVector<int> &points) {
    const int count = int(mesh.vertices.size());
    if (weights.bones.size() != count || weights.weights.size() != count || !(amount > 0) || !facesHold(mesh))
        return weights;
    const double by = std::min(1.0, double(amount));
    // Each point's neighbours along the faces' sides, each once.
    std::vector<int> firstAt(size_t(count) + 1, 0);
    for (const Face face : mesh.faces)
        for (int corner : face)
            firstAt[size_t(corner) + 1] += 2;
    std::partial_sum(firstAt.begin(), firstAt.end(), firstAt.begin());
    std::vector<int> beside(size_t(firstAt.back())), next(firstAt.begin(), firstAt.end() - 1);
    for (const Face face : mesh.faces)
        for (qsizetype c = 0; c < face.size(); ++c) {
            const int a = face[c], b = face[(c + 1) % face.size()];
            beside[size_t(next[size_t(a)]++)] = b;
            beside[size_t(next[size_t(b)]++)] = a;
        }
    std::vector<int> until(firstAt.size() - 1);
    for (int v = 0; v < count; ++v) {
        const auto from = beside.begin() + firstAt[size_t(v)], to = beside.begin() + firstAt[size_t(v) + 1];
        std::sort(from, to);
        until[size_t(v)] = int(std::remove(from, std::unique(from, to), v) - beside.begin());
    }
    std::vector<int> changing;
    if (points.isEmpty()) {
        changing.resize(size_t(count));
        std::iota(changing.begin(), changing.end(), 0);
    } else {
        for (int v : points)
            if (v >= 0 && v < count)
                changing.push_back(v);
        std::sort(changing.begin(), changing.end());
        changing.erase(std::unique(changing.begin(), changing.end()), changing.end());
    }
    SkinWeights now = weights;
    for (int round = 0; round < rounds; ++round) {
        // All from how they were before the round, so that no order shows.
        const SkinWeights before = now;
        auto *bonesTo = now.bones.data();
        auto *weightsTo = now.weights.data();
        inRuns(qsizetype(changing.size()), 2000, [&](qsizetype begin, qsizetype end, int) {
            Mix mix;
            for (size_t i = size_t(begin); i < size_t(end); ++i) {
                const int v = changing[i], first = firstAt[size_t(v)], last = until[size_t(v)];
                if (first == last)
                    continue;
                mix.clear();
                mix.add(before, v, 1 - by);
                for (int e = first; e < last; ++e)
                    mix.add(before, beside[size_t(e)], by / (last - first));
                mix.write(&bonesTo[v], &weightsTo[v]);
            }
        });
    }
    return now;
}

SkinWeights mirrored(const PolyMesh &mesh, const SkinWeights &weights, int axis, const QVector<int> &otherBone, bool fromPositive) {
    const int count = int(mesh.vertices.size());
    if (weights.bones.size() != count || weights.weights.size() != count || axis < 0 || axis > 2 || count == 0 || !facesHold(mesh))
        return weights;
    const auto other = [&](int bone) { return bone < otherBone.size() ? otherBone.at(bone) : bone; };
    float reach = 0;
    for (const V &p : mesh.vertices)
        reach = std::max(reach, std::abs(p[axis]));
    // How far from the plane still is on it.
    const float on = 1e-5f * reach;
    // 1 on the side taken from, -1 on the other, 0 on the plane.
    const auto sideOf = [&](int v) {
        const float at = fromPositive ? mesh.vertices.at(v)[axis] : -mesh.vertices.at(v)[axis];
        return at > on ? 1 : at < -on ? -1 : 0;
    };
    SkinWeights result = weights;
    auto *bonesTo = result.bones.data();
    auto *weightsTo = result.weights.data();
    Mix mix;
    std::vector<char> known(size_t(count), 0);
    for (int v = 0; v < count; ++v) {
        known[size_t(v)] = sideOf(v) >= 0;
        if (sideOf(v) != 0)
            continue;
        mix.clear();
        mix.add(weights, v, 0.5);
        for (size_t k = 0; k < mostInfluences; ++k)
            mix.add(other(weights.bones.at(v)[k]), 0.5 * double(weights.weights.at(v)[k]));
        mix.write(&bonesTo[v], &weightsTo[v]);
    }
    QVector<int> corners;
    std::vector<char> inFace(size_t(count), 0);
    for (const Corners &t : trianglesOf(mesh)) {
        if (!known[size_t(t[0])] && !known[size_t(t[1])] && !known[size_t(t[2])])
            continue;
        for (int corner : t) {
            corners << corner;
            inFace[size_t(corner)] = 1;
        }
    }
    for (int v = 0; v < count; ++v)
        if (known[size_t(v)] && !inFace[size_t(v)])
            corners << v << v << v;
    if (corners.isEmpty())
        return result;
    const NearestSurface surface(mesh.vertices, corners);
    const SkinWeights even = result;
    const V *place = mesh.vertices.constData();
    inRuns(count, 500, [&](qsizetype begin, qsizetype end, int) {
        Mix own;
        for (int v = int(begin); v < int(end); ++v) {
            if (known[size_t(v)])
                continue;
            V across = place[v];
            across[axis] = -across[axis];
            own.clear();
            // A triangle that lies across the plane has corners on the side
            // being written, which say nothing.
            surface.at(across, [&](int corner, float share) {
                if (known[size_t(corner)])
                    for (size_t k = 0; k < mostInfluences; ++k)
                        own.add(other(even.bones.at(corner)[k]), double(share) * double(even.weights.at(corner)[k]));
            });
            own.write(&bonesTo[v], &weightsTo[v]);
        }
    });
    return result;
}
