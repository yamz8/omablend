#include "gridsurface.h"

#include <algorithm>
#include <numeric>

#include "parallel.h"
#include "topology.h"

namespace {
using V = QVector3D;

// The corners of a cell are numbered by bits, x 1, y 2 and z 4; its edges by
// their axis and their lower corner.
struct CellEdge {
    int axis, a, b;
};
constexpr std::array<CellEdge, 12> cellEdges{{{0, 0, 1}, {0, 2, 3}, {0, 4, 5}, {0, 6, 7}, {1, 0, 2}, {1, 1, 3}, {1, 4, 6}, {1, 5, 7}, {2, 0, 4}, {2, 1, 5}, {2, 2, 6}, {2, 3, 7}}};
int edgeBetween(int a, int b) {
    for (size_t e = 0; e < cellEdges.size(); ++e)
        if ((cellEdges[e].a == a && cellEdges[e].b == b) || (cellEdges[e].a == b && cellEdges[e].b == a))
            return int(e);
    return -1;
}

// For each way the corners of a cell can be in or out, which separate sheet of
// surface passes through each edge, or -1 for an edge none does. Where a side
// of the cell has its opposite corners alike the solid is taken as parted
// there, by the cells on both of its sides, so that they agree.
struct Sheets {
    std::array<std::array<qint8, 12>, 256> of;
    std::array<qint8, 256> count;
    Sheets() {
        constexpr std::array<std::array<int, 4>, 6> sides{{{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}}};
        for (int cell = 0; cell < 256; ++cell) {
            std::array<int, 12> root;
            std::iota(root.begin(), root.end(), 0);
            const auto find = [&](int e) {
                while (root[size_t(e)] != e)
                    e = root[size_t(e)];
                return e;
            };
            const auto in = [&](int corner) { return bool(cell >> corner & 1); };
            for (const auto &side : sides) {
                std::vector<int> crossed;
                for (size_t k = 0; k < 4; ++k)
                    if (in(side[k]) != in(side[(k + 1) % 4]))
                        crossed.push_back(edgeBetween(side[k], side[(k + 1) % 4]));
                if (crossed.size() == 2)
                    root[size_t(find(crossed[0]))] = find(crossed[1]);
                else if (crossed.size() == 4)
                    for (size_t k = 0; k < 4; ++k)
                        if (in(side[k]))
                            root[size_t(find(edgeBetween(side[k], side[(k + 1) % 4])))] = find(edgeBetween(side[k], side[(k + 3) % 4]));
            }
            std::array<int, 12> number;
            number.fill(-1);
            int sheets = 0;
            for (int e = 0; e < 12; ++e) {
                const bool crossed = in(cellEdges[size_t(e)].a) != in(cellEdges[size_t(e)].b);
                if (crossed && number[size_t(find(e))] < 0)
                    number[size_t(find(e))] = sheets++;
                of[size_t(cell)][size_t(e)] = qint8(crossed ? number[size_t(find(e))] : -1);
            }
            count[size_t(cell)] = qint8(sheets);
        }
    }
};
const Sheets &sheets() {
    static const Sheets all;
    return all;
}
} // namespace

PolyMesh gridSurface(GridNodes *nodes, const GridCrossing &crossing) {
    auto &in = nodes->in;
    const GridNodes &grid = *nodes;
    const int nx = grid.count[0], ny = grid.count[1], nz = grid.count[2];
    // The cells the surface passes through, layer by layer.
    const auto cellOf = [&](qint64 node) {
        int cell = 0;
        const qint64 up = nx, over = qint64(nx) * ny;
        for (int corner = 0; corner < 8; ++corner)
            cell |= int(grid.isIn(node + (corner & 1) + (corner & 2 ? up : 0) + (corner & 4 ? over : 0))) << corner;
        return cell;
    };
    std::vector<qint64> cells;
    const auto findCells = [&] {
        std::vector<std::vector<qint64>> parts(static_cast<size_t>(mostRuns()));
        inRuns(nz - 1, 4, [&](qsizetype begin, qsizetype end, int run) {
            // The next 64 nodes of a line from any place in the bits.
            const auto word = [&](qint64 node) {
                const size_t w = size_t(node >> 6);
                const int shift = int(node & 63);
                return shift ? in[w] >> shift | (w + 1 < in.size() ? in[w + 1] << (64 - shift) : 0) : in[w];
            };
            for (int z = int(begin); z < int(end); ++z)
                for (int y = 0; y + 1 < ny; ++y)
                    for (int x = 0; x + 1 < nx; x += 63) {
                        const qint64 node = grid.at(x, y, z), over = qint64(nx) * ny;
                        const quint64 a = word(node), b = word(node + nx), c = word(node + over), d = word(node + over + nx);
                        const quint64 any = a | b | c | d, all = a & b & c & d;
                        quint64 mixed = (any | any >> 1) & ~(all & all >> 1);
                        const int most = std::min(63, nx - 1 - x);
                        mixed &= (quint64(1) << most) - 1;
                        for (; mixed; mixed &= mixed - 1)
                            parts[size_t(run)].push_back(node + qCountTrailingZeroBits(mixed));
                    }
        });
        cells.clear();
        for (const auto &part : parts)
            cells.insert(cells.end(), part.begin(), part.end());
    };
    findCells();

    // Where opposite corners of a side are inside and the same two sheets meet
    // across it twice, four faces would share one edge. Taking the one corner
    // out parts them; each time there is less inside, so it comes to an end.
    const std::array<qint64, 3> step{1, nx, qint64(nx) * ny};
    for (bool again = true; again;) {
        again = false;
        for (const qint64 node : cells) {
            const int cell = cellOf(node);
            for (int axis = 0; axis < 3; ++axis) {
                const int u = 1 << (axis + 1) % 3, v = 1 << (axis + 2) % 3, up = 1 << axis;
                const auto has = [&](int corner) { return bool(cell >> corner & 1); };
                const bool one = has(up) && has(up | u | v) && !has(up | u) && !has(up | v), other = !has(up) && !has(up | u | v) && has(up | u) && has(up | v);
                if (!one && !other)
                    continue;
                const int next = cellOf(node + step[size_t(axis)]);
                const int p = one ? 0 : u, q = one ? u | v : v;
                const auto twice = [&](int which, int lift) {
                    return sheets().of[size_t(which)][size_t(edgeBetween(lift | p, lift | (p ^ u)))] == sheets().of[size_t(which)][size_t(edgeBetween(lift | q, lift | (q ^ u)))];
                };
                if (!twice(cell, up) || !twice(next, 0))
                    continue;
                const int corner = up | p;
                const qint64 out = node + (corner & 1 ? step[0] : 0) + (corner & 2 ? step[1] : 0) + (corner & 4 ? step[2] : 0);
                in[size_t(out >> 6)] &= ~(quint64(1) << (out & 63));
                again = true;
                break;
            }
        }
        if (again)
            findCells();
    }
    PolyMesh made;
    if (cells.empty())
        return made;

    // A point for every sheet in every cell, at the middle of where the edges of
    // the cell pass through the surface.
    std::vector<int> firstPoint(cells.size() + 1);
    for (size_t c = 0; c < cells.size(); ++c)
        firstPoint[c + 1] = firstPoint[c] + sheets().count[size_t(cellOf(cells[c]))];
    made.vertices.resize(firstPoint.back());
    V *points = made.vertices.data();
    inRuns(qsizetype(cells.size()), 2000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype c = begin; c < end; ++c) {
            const qint64 node = cells[size_t(c)];
            const std::array<int, 3> at{int(node % nx), int(node / nx % ny), int(node / nx / ny)};
            const int cell = cellOf(node);
            std::array<V, 4> sum{};
            std::array<int, 4> count{};
            for (size_t e = 0; e < cellEdges.size(); ++e) {
                const int sheet = sheets().of[size_t(cell)][e];
                if (sheet < 0)
                    continue;
                std::array<int, 3> corner = at;
                for (int i = 0; i < 3; ++i)
                    corner[size_t(i)] += cellEdges[e].a >> i & 1;
                V where{float(corner[0]), float(corner[1]), float(corner[2])};
                where[cellEdges[e].axis] = crossing(cellEdges[e].axis, corner, !(cell >> cellEdges[e].a & 1));
                sum[size_t(sheet)] += where;
                ++count[size_t(sheet)];
            }
            for (int s = 0; s < sheets().count[size_t(cell)]; ++s)
                points[firstPoint[size_t(c)] + s] = sum[size_t(s)] / float(count[size_t(s)]);
        }
    });

    // A face round every edge of the grid that the surface passes through, of
    // the points of the four cells there.
    const auto placeOf = [&](qint64 node) { return size_t(std::lower_bound(cells.begin(), cells.end(), node) - cells.begin()); };
    std::vector<std::vector<std::array<int, 4>>> quads(static_cast<size_t>(mostRuns()));
    inRuns(qsizetype(cells.size()), 2000, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype c = begin; c < end; ++c) {
            const qint64 node = cells[size_t(c)];
            const bool from = grid.isIn(node);
            for (int axis = 0; axis < 3; ++axis) {
                if (grid.isIn(node + step[size_t(axis)]) == from)
                    continue;
                const int u = (axis + 1) % 3, v = (axis + 2) % 3;
                std::array<int, 4> quad;
                // Round the edge, and in each cell the same edge by its place there.
                const std::array<std::array<int, 2>, 4> round{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
                for (size_t k = 0; k < 4; ++k) {
                    const qint64 beside = node - round[k][0] * step[size_t(u)] - round[k][1] * step[size_t(v)];
                    const size_t place = placeOf(beside);
                    const int corner = round[k][0] << u | round[k][1] << v;
                    quad[k] = firstPoint[place] + sheets().of[size_t(cellOf(beside))][size_t(edgeBetween(corner, corner | 1 << axis))];
                }
                if (!from)
                    std::reverse(quad.begin(), quad.end());
                quads[size_t(run)].push_back(quad);
            }
        }
    });
    qsizetype total = 0;
    for (const auto &part : quads)
        total += qsizetype(part.size());
    made.faces.reserve(total);
    for (const auto &part : quads)
        for (const auto &quad : part)
            made.faces << Face(quad.data(), 4);
    return made;
}

void easeQuads(PolyMesh *mesh, float share, const std::function<QVector3D(qsizetype, const QVector3D &, const QVector3D &)> &settled) {
    const auto around = vertexFaces(*mesh);
    const PolyMesh &read = *mesh;
    QVector<V> eased = mesh->vertices;
    V *to = eased.data();
    // Few to a thread, as one may take long to settle: of many parts, say.
    inRuns(read.vertices.size(), 200, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const V at = read.vertices.at(i);
            V sum;
            int count = 0;
            for (const auto &corner : around->at(int(i))) {
                sum += read.vertices.at(read.faces.at(corner.face)[(corner.corner + 1) % 4]);
                ++count;
            }
            to[i] = settled(i, at, count ? at + (sum / float(count) - at) * share : at);
        }
    });
    mesh->vertices = eased;
}
