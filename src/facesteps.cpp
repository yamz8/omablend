#include "facesteps.h"

#include <QHash>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include "attributes.h"

namespace {

// The way inward from a corner that leaves both edges there by one.
QVector3D inwardAt(const PolyMesh &mesh, const QVector<int> &face, const QVector3D &normal, qsizetype i) {
    const qsizetype count = face.size();
    const auto corner = [&](qsizetype k) { return mesh.vertices[face[(k + count) % count]]; };
    // Inward from each of the two edges that meet here by as much.
    const QVector3D a = QVector3D::crossProduct(normal, unitVector(corner(i) - corner(i - 1)));
    const QVector3D b = QVector3D::crossProduct(normal, unitVector(corner(i + 1) - corner(i)));
    const float both = 1 + QVector3D::dotProduct(a, b);
    return both < 1e-3f ? a : (a + b) / both;
}

// How far a face can be drawn in before one of its edges is gone.
float roomIn(const PolyMesh &mesh, const QVector<int> &face, const QVector3D &normal) {
    const qsizetype count = face.size();
    double room = std::numeric_limits<double>::infinity();
    for (qsizetype i = 0; i < count; ++i) {
        const QVector3D edge = mesh.vertices[face[(i + 1) % count]] - mesh.vertices[face[i]];
        const double lost = double(QVector3D::dotProduct(inwardAt(mesh, face, normal, i) - inwardAt(mesh, face, normal, i + 1), edge));
        if (lost > 0)
            room = std::min(room, double(edge.lengthSquared()) / lost);
    }
    return float(room);
}

QVector<int> inOrder(const QSet<int> &faces, qsizetype count) {
    QVector<int> ordered;
    for (int f : faces)
        if (f >= 0 && f < count)
            ordered << f;
    std::sort(ordered.begin(), ordered.end());
    return ordered;
}

} // namespace

ShapeResult raiseEach(const PolyMesh &mesh, const QSet<int> &faces, float inset, float amount, bool straight) {
    ShapeResult result;
    if (!(inset >= 0) || !std::isfinite(inset) || !std::isfinite(amount)) {
        result.error = "inset is 0 or more";
        return result;
    }
    result.mesh = mesh;
    result.faces = faces;
    if (inset == 0 && amount == 0)
        return result;
    if (straight && inset > 0 && amount != 0) {
        // They keep their numbers, so the same faces are then moved.
        result = raiseEach(mesh, faces, inset, 0);
        return result.ok() ? raiseEach(result.mesh, faces, 0, amount) : result;
    }
    PolyMesh &after = result.mesh;
    Origins origins = Origins::same(mesh);
    for (int f : inOrder(faces, mesh.faces.size())) {
        const QVector<int> face = mesh.faces.at(f);
        const qsizetype count = face.size();
        const QVector3D normal = faceNormal(mesh, f);
        const int first = int(after.vertices.size());
        QVector<int> top;
        const auto corner = [&](qsizetype i) { return mesh.vertices[face[(i + count) % count]]; };
        for (qsizetype i = 0; i < count; ++i) {
            after.vertices << corner(i) + inwardAt(mesh, face, normal, i) * inset + normal * amount;
            origins.addVertex(face[i]);
            top << first + int(i);
        }
        for (qsizetype i = 0; i < count && inset > 0; ++i)
            if (QVector3D::dotProduct(std::as_const(after.vertices)[top[(i + 1) % count]] - std::as_const(after.vertices)[top[i]], corner(i + 1) - corner(i)) <= 0) {
                const float room = roomIn(mesh, face, normal);
                result.error = QString("an inset of %1 is more than face %2 has room for%3").arg(inset).arg(f)
                                   .arg(std::isfinite(room) && room > 0 ? QString(": just under %1 is the most").arg(double(room), 0, 'g', 3) : QString());
                result.mesh = {};
                return result;
            }
        for (qsizetype i = 0; i < count; ++i) {
            const qsizetype next = (i + 1) % count;
            after.faces << QVector<int>{face[i], face[next], top[next], top[i]};
            origins.addFace(f);
        }
        after.faces[f] = top;
    }
    carry(mesh, &after, origins);
    after.makePlain();
    return result;
}

namespace {

// A face as four straight sides, each from one corner to the next by way of the
// points that lie along it.
struct FourSided {
    std::array<QVector<int>, 4> sides; // Each with both its ends.
    int corner(int which) const { return sides[size_t(which)].first(); }
};

bool fourSided(const PolyMesh &mesh, int f, FourSided *found) {
    const QVector<int> face = mesh.faces.at(f);
    const qsizetype count = face.size();
    const QVector3D normal = faceNormal(mesh, f);
    if (count < 4 || normal.isNull())
        return false;
    QVector<qsizetype> corners;
    for (qsizetype i = 0; i < count; ++i) {
        const QVector3D in = unitVector(mesh.vertices[face[i]] - mesh.vertices[face[(i + count - 1) % count]]);
        const QVector3D out = unitVector(mesh.vertices[face[(i + 1) % count]] - mesh.vertices[face[i]]);
        const float turn = QVector3D::dotProduct(QVector3D::crossProduct(in, out), normal);
        // Half a degree is straight on.
        if (QVector3D::dotProduct(in, out) > 0 && QVector3D::crossProduct(in, out).length() < 0.009f)
            continue;
        if (turn <= 0)
            return false; // It turns back in, and rows across it would leave it.
        corners << i;
    }
    if (corners.size() != 4)
        return false;
    for (int s = 0; s < 4; ++s) {
        QVector<int> &side = found->sides[size_t(s)];
        side.clear();
        for (qsizetype i = corners[s];; i = (i + 1) % count) {
            side << face[i];
            if (i == corners[(s + 1) % 4])
                break;
        }
    }
    return true;
}

// Points put on the edges of a mesh, each once however many faces ask for it.
class OnEdges {
public:
    OnEdges(const PolyMesh &before, PolyMesh *after, Origins *origins) : m_before(before), m_after(after), m_origins(origins) {}

    // The vertex at a share of the way from u to v.
    int at(int u, int v, double share) {
        if (share <= near)
            return u;
        if (share >= 1 - near)
            return v;
        const MeshEdge edge = makeEdge(u, v);
        const double along = edge.a == u ? share : 1 - share;
        QVector<std::pair<double, int>> &points = m_points[edge];
        const auto place = std::lower_bound(points.begin(), points.end(), along - near, [](const auto &one, double value) { return one.first < value; });
        if (place != points.end() && std::abs(place->first - along) <= near)
            return place->second;
        const int made = int(m_after->vertices.size());
        const QVector3D a = m_before.vertices[edge.a], b = m_before.vertices[edge.b];
        m_after->vertices << a + (b - a) * float(along);
        m_origins->addVertexShared({{edge.a, float(1 - along)}, {edge.b, float(along)}});
        points.insert(place, std::pair<double, int>(along, made));
        return made;
    }
    // Those from u on to v, neither of them among them.
    QVector<std::pair<double, int>> between(int u, int v) const {
        QVector<std::pair<double, int>> points = m_points.value(makeEdge(u, v));
        if (u > v) {
            std::reverse(points.begin(), points.end());
            for (auto &point : points)
                point.first = 1 - point.first;
        }
        return points;
    }

private:
    static constexpr double near = 1e-4;
    const PolyMesh &m_before;
    PolyMesh *m_after;
    Origins *m_origins;
    QHash<MeshEdge, QVector<std::pair<double, int>>> m_points;
};

} // namespace

ShapeResult divideFaces(const PolyMesh &mesh, const QSet<int> &faces, const FaceGrid &grid, const QMatrix4x4 &into, qint64 limit, int *left) {
    ShapeResult result;
    struct Cut {
        int face;
        FourSided shape;
        int along, over; // How many from corner 0 to 1, and from 1 to 2.
    };
    std::vector<Cut> cuts;
    *left = 0;
    qint64 total = mesh.faces.size();
    const auto pieces = [&](double length) { return grid.size > 0 ? std::max(1.0, std::round(length / double(grid.size))) : 1.0; };
    for (int f : inOrder(faces, mesh.faces.size())) {
        Cut cut{f, {}, 1, 1};
        if (!fourSided(mesh, f, &cut.shape)) {
            ++*left;
            continue;
        }
        std::array<QVector3D, 4> at;
        for (int c = 0; c < 4; ++c)
            at[size_t(c)] = into.map(mesh.vertices[cut.shape.corner(c)]);
        const QVector3D first = (at[1] - at[0]) + (at[2] - at[3]), second = (at[2] - at[1]) + (at[3] - at[0]);
        const QVector3D normal = unitVector(QVector3D::crossProduct(first, second)), a = unitVector(first), b = unitVector(second);
        const int upright = std::abs(normal.y()) > 0.7072f ? 2 : 1;
        // On a tie, as on a square standing on its corner, the first is across.
        const bool firstIsUp = std::abs(a[upright]) > std::abs(b[upright]) + 1e-4f;
        double along = grid.across, over = grid.up;
        if (grid.size > 0)
            along = pieces(double(first.length()) / 2), over = pieces(double(second.length()) / 2);
        else if (firstIsUp)
            std::swap(along, over);
        if (along > FaceGrid::most || over > FaceGrid::most) {
            result.error = QString("face %1 would be cut into %2 by %3, and %4 is the most either way").arg(f).arg(along).arg(over).arg(FaceGrid::most);
            return result;
        }
        cut.along = int(along), cut.over = int(over);
        total += qint64(cut.along) * cut.over - 1;
        if (total > limit) {
            result.error = QString("it would have more than %1 faces, the most there can be: divide fewer of them, or into fewer pieces").arg(limit);
            return result;
        }
        cuts.push_back(cut);
    }

    PolyMesh &after = result.mesh;
    after.vertices = mesh.vertices;
    Origins origins;
    for (int v = 0; v < mesh.vertices.size(); ++v)
        origins.addVertex(v);
    OnEdges edges(mesh, &after, &origins);
    // All the points on edges first, so that each face knows those its
    // neighbours need. A side of several edges is walked by its length.
    const auto lengths = [&](const QVector<int> &side) {
        std::vector<double> to{0};
        for (qsizetype i = 0; i + 1 < side.size(); ++i)
            to.push_back(to.back() + double((mesh.vertices[side[i + 1]] - mesh.vertices[side[i]]).length()));
        return to;
    };
    const auto onSide = [&](const QVector<int> &side, const std::vector<double> &to, double share) {
        const double way = share * to.back();
        size_t piece = 0;
        while (piece + 2 < to.size() && to[piece + 1] < way)
            ++piece;
        const double length = to[piece + 1] - to[piece];
        return edges.at(side[qsizetype(piece)], side[qsizetype(piece) + 1], length > 0 ? (way - to[piece]) / length : 0);
    };
    for (const Cut &cut : cuts)
        for (int s = 0; s < 4; ++s) {
            const QVector<int> &side = cut.shape.sides[size_t(s)];
            const std::vector<double> to = lengths(side);
            const int count = s % 2 ? cut.over : cut.along;
            for (int i = 1; i < count; ++i)
                onSide(side, to, double(i) / count);
        }

    // Faces that aren't cut only gain corners.
    std::vector<const Cut *> cutOf(size_t(mesh.faces.size()), nullptr);
    for (const Cut &cut : cuts)
        cutOf[size_t(cut.face)] = &cut;
    QVector<QVector<int>> more;
    QVector<int> moreFrom;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        origins.addFace(f);
        const Cut *cut = cutOf[size_t(f)];
        if (!cut) {
            const Face face = mesh.faces[f];
            QVector<int> grown;
            for (qsizetype i = 0; i < face.size(); ++i) {
                grown << face[i];
                for (const auto &[share, vertex] : edges.between(face[i], face[(i + 1) % face.size()]))
                    grown << vertex;
            }
            after.faces << grown;
            continue;
        }
        const int m = cut->along, n = cut->over;
        // The points between the lines on each side: from one to the next, the
        // first of them left out and the last among them.
        std::array<std::vector<QVector<int>>, 4> runs;
        for (int s = 0; s < 4; ++s) {
            const QVector<int> &side = cut->shape.sides[size_t(s)];
            const std::vector<double> to = lengths(side);
            const int count = s % 2 ? n : m;
            QVector<int> all{side.first()};
            for (qsizetype i = 0; i + 1 < side.size(); ++i) {
                for (const auto &[share, vertex] : edges.between(side[i], side[i + 1]))
                    all << vertex;
                all << side[i + 1];
            }
            qsizetype next = 1;
            for (int i = 1; i <= count; ++i) {
                const int stop = i == count ? side.last() : onSide(side, to, double(i) / count);
                QVector<int> run;
                while (next < all.size()) {
                    run << all[next++];
                    if (run.last() == stop)
                        break;
                }
                runs[size_t(s)].push_back(run);
            }
        }
        // And those within, by the four corners.
        std::array<int, 4> corner;
        for (int c = 0; c < 4; ++c)
            corner[size_t(c)] = cut->shape.corner(c);
        const int inner = int(after.vertices.size());
        for (int j = 1; j < n; ++j)
            for (int i = 1; i < m; ++i) {
                const float u = float(i) / float(m), v = float(j) / float(n);
                const std::array<float, 4> weights{(1 - u) * (1 - v), u * (1 - v), u * v, (1 - u) * v};
                QVector3D at;
                for (size_t c = 0; c < 4; ++c)
                    at += mesh.vertices[corner[c]] * weights[c];
                after.vertices << at;
                origins.addVertexShared({{corner[0], weights[0]}, {corner[1], weights[1]}, {corner[2], weights[2]}, {corner[3], weights[3]}});
            }
        const auto point = [&](int i, int j) {
            if (j == 0)
                return i == 0 ? corner[0] : runs[0][size_t(i) - 1].last();
            if (i == m)
                return runs[1][size_t(j) - 1].last();
            if (j == n)
                return i == 0 ? corner[3] : runs[2][size_t(m - i) - 1].last();
            if (i == 0)
                return runs[3][size_t(n - j) - 1].last();
            return inner + (j - 1) * (m - 1) + i - 1;
        };
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < m; ++i) {
                QVector<int> piece{point(i, j)};
                const auto go = [&](int side, int run, int toI, int toJ, bool outer) {
                    if (outer)
                        piece += runs[size_t(side)][size_t(run)];
                    else
                        piece << point(toI, toJ);
                };
                go(0, i, i + 1, j, j == 0);
                go(1, j, i + 1, j + 1, i == m - 1);
                go(2, m - 1 - i, i, j + 1, j == n - 1);
                go(3, n - 1 - j, i, j, i == 0);
                piece.removeLast(); // It is back where it began.
                if (i == 0 && j == 0) {
                    after.faces << piece;
                } else {
                    more << piece;
                    moreFrom << f;
                }
            }
        result.faces.insert(f);
    }
    for (qsizetype i = 0; i < more.size(); ++i) {
        result.faces.insert(int(after.faces.size()));
        after.faces << more[i];
        origins.addFace(moreFrom[i]);
    }
    carry(mesh, &after, origins);
    return result;
}
