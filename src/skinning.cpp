#include "skinning.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "parallel.h"

namespace {
// Fewer points than this aren't worth a thread.
constexpr qsizetype leastPoints = 8000;

// Four numbers side by side, worked on together. The loops are of a fixed
// length and touch nothing else, which is what lets the compiler use the
// processor's own registers of four.
struct alignas(16) Four {
    float at[4];
};
inline Four operator*(const Four &a, float by) {
    Four out;
    for (int i = 0; i < 4; ++i)
        out.at[i] = a.at[i] * by;
    return out;
}
inline Four operator+(const Four &a, const Four &b) {
    Four out;
    for (int i = 0; i < 4; ++i)
        out.at[i] = a.at[i] + b.at[i];
    return out;
}

// A matrix by its columns. Its last column's last number is 1, so in a blend of
// several it comes to the weights' sum.
struct Columns {
    Four at[4];
};
inline Columns blended(const Columns *of, const quint16 *bones, const float *weights, int count) {
    // A bone there is no matrix for finds the identity kept after the last.
    const auto bone = [&](int k) -> const Columns & { return of[std::min<int>(bones[k], count)]; };
    const Columns &a = bone(0), &b = bone(1), &c = bone(2), &d = bone(3);
    Columns out;
    for (int i = 0; i < 4; ++i)
        out.at[i] = (a.at[i] * weights[0] + b.at[i] * weights[1]) + (c.at[i] * weights[2] + d.at[i] * weights[3]);
    return out;
}

Columns columnsOf(const QMatrix4x4 &matrix) {
    Columns out;
    for (int column = 0; column < 4; ++column)
        for (int row = 0; row < 4; ++row)
            out.at[column].at[row] = row < 3 ? matrix(row, column) : column == 3 ? 1 : 0;
    return out;
}

using Matrix3 = std::array<std::array<double, 3>, 3>; // By rows.

double determinant(const Matrix3 &m) {
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0])
        + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

// The turn nearest a matrix, by going halfway to its inverse turned over until
// that changes nothing (Higham 1986). One flattened to nothing along some axis
// has no such turn, and its columns are made upright one after another instead.
Matrix3 turnOf(Matrix3 m) {
    double size = 0;
    for (const auto &row : m)
        for (double each : row)
            size = std::max(size, std::abs(each));
    if (!(size > 0) || !std::isfinite(size))
        return {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    for (auto &row : m)
        for (double &each : row)
            each /= size;
    const double det = determinant(m);
    // A mirrored one is turned the right way round first; what is mirrored in it
    // is left to the scale.
    if (det < 0)
        for (auto &row : m)
            for (double &each : row)
                each = -each;
    if (std::abs(det) > 1e-9) {
        for (int round = 0; round < 60; ++round) {
            const double d = determinant(m);
            Matrix3 next;
            double change = 0;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j) {
                    const int i1 = (i + 1) % 3, i2 = (i + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
                    next[i][j] = (m[i][j] + (m[i1][j1] * m[i2][j2] - m[i1][j2] * m[i2][j1]) / d) / 2;
                    change = std::max(change, std::abs(next[i][j] - m[i][j]));
                }
            m = next;
            if (change < 1e-14)
                break;
        }
        return m;
    }
    std::array<std::array<double, 3>, 3> axes{};
    int found = 0;
    const auto take = [&](std::array<double, 3> way) {
        for (int k = 0; k < found; ++k) {
            const double along = way[0] * axes[k][0] + way[1] * axes[k][1] + way[2] * axes[k][2];
            for (int i = 0; i < 3; ++i)
                way[i] -= along * axes[k][i];
        }
        const double length = std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
        if (length < 1e-4)
            return false;
        for (int i = 0; i < 3; ++i)
            axes[found][i] = way[i] / length;
        ++found;
        return true;
    };
    // Which column each axis stands for, so that x stays x.
    std::array<int, 3> column{-1, -1, -1};
    for (int c = 0; c < 3; ++c)
        if (take({m[0][c], m[1][c], m[2][c]}))
            column[size_t(found) - 1] = c;
    for (int c = 0; c < 3; ++c)
        if (std::find(column.begin(), column.end(), c) == column.end())
            for (int e = 0; e < 3; ++e)
                if (take({double(e == c), double(e == (c + 1) % 3), double(e == (c + 2) % 3)})) {
                    column[size_t(found) - 1] = c;
                    break;
                }
    Matrix3 out{};
    for (int k = 0; k < 3; ++k)
        for (int i = 0; i < 3; ++i)
            out[i][column[k]] = axes[k][i];
    if (determinant(out) < 0)
        for (int i = 0; i < 3; ++i)
            out[i][column[2]] = -out[i][column[2]];
    return out;
}

// A bone's motion as a turn and a move in one, and what is left of its matrix:
// its scale.
struct Motion {
    Four turn, move; // x, y, z, w.
};

Motion motionOf(const QMatrix4x4 &matrix, Columns *scale, bool *scales) {
    Matrix3 m;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            m[i][j] = double(matrix(i, j));
    const Matrix3 r = turnOf(m);
    *scale = columnsOf(QMatrix4x4());
    double most = 0;
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) {
            const double s = r[0][i] * m[0][j] + r[1][i] * m[1][j] + r[2][i] * m[2][j];
            scale->at[j].at[i] = float(s);
            most = std::max(most, std::abs(s - (i == j)));
        }
    if (most > 1e-5)
        *scales = true;
    // The quaternion by whichever of its numbers is largest (Shepperd).
    std::array<double, 4> q{};
    const double trace = r[0][0] + r[1][1] + r[2][2];
    if (trace > std::max({r[0][0], r[1][1], r[2][2]})) {
        q = {r[2][1] - r[1][2], r[0][2] - r[2][0], r[1][0] - r[0][1], 1 + trace};
    } else {
        const int i = r[0][0] >= r[1][1] && r[0][0] >= r[2][2] ? 0 : r[1][1] >= r[2][2] ? 1 : 2, j = (i + 1) % 3, k = (i + 2) % 3;
        q[size_t(i)] = 1 + r[i][i] - r[j][j] - r[k][k];
        q[size_t(j)] = r[i][j] + r[j][i];
        q[size_t(k)] = r[i][k] + r[k][i];
        q[3] = r[k][j] - r[j][k];
    }
    const double length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (double &each : q)
        each /= length;
    const double x = double(matrix(0, 3)) / 2, y = double(matrix(1, 3)) / 2, z = double(matrix(2, 3)) / 2;
    Motion out;
    for (int i = 0; i < 4; ++i)
        out.turn.at[i] = float(q[size_t(i)]);
    out.move = {{float(x * q[3] + y * q[2] - z * q[1]), float(y * q[3] + z * q[0] - x * q[2]),
                 float(z * q[3] + x * q[1] - y * q[0]), float(-x * q[0] - y * q[1] - z * q[2])}};
    return out;
}
} // namespace

QVector<QVector3D> skinned(const QVector<QVector3D> &points, const SkinWeights &weights, const QVector<QMatrix4x4> &fromRest,
                           SkinMethod method, const QVector3D &size) {
    const bool even = qFuzzyCompare(size.x(), size.y()) && qFuzzyCompare(size.x(), size.z());
    if (method != SkinMethod::Linear && !even && size.x() != 0 && size.y() != 0 && size.z() != 0) {
        const QVector3D back(1 / size.x(), 1 / size.y(), 1 / size.z());
        QVector<QVector3D> drawn = points;
        for (QVector3D &point : drawn)
            point *= size;
        QVector<QMatrix4x4> motions = fromRest;
        for (QMatrix4x4 &motion : motions) {
            QMatrix4x4 there;
            there.scale(size);
            there *= motion;
            there.scale(back);
            motion = there;
        }
        drawn = skinned(drawn, weights, motions, method);
        for (QVector3D &point : drawn)
            point *= back;
        return drawn;
    }
    const qsizetype held = std::min({points.size(), weights.bones.size(), weights.weights.size()});
    if (held == 0 || fromRest.isEmpty())
        return points;
    const int count = int(std::min<qsizetype>(fromRest.size(), 65536));
    std::vector<Columns> matrices(size_t(count) + 1);
    std::vector<Motion> motions;
    bool scales = false;
    matrices.back() = columnsOf(QMatrix4x4());
    if (method == SkinMethod::Linear) {
        for (int bone = 0; bone < count; ++bone)
            matrices[size_t(bone)] = columnsOf(fromRest.at(bone));
    } else {
        motions.resize(size_t(count) + 1);
        motions.back() = {{{0, 0, 0, 1}}, {{0, 0, 0, 0}}};
        for (int bone = 0; bone < count; ++bone)
            motions[size_t(bone)] = motionOf(fromRest.at(bone), &matrices[size_t(bone)], &scales);
    }

    QVector<QVector3D> moved(points.size(), Qt::Uninitialized);
    QVector3D *to = moved.data();
    const QVector3D *from = points.constData();
    const std::array<quint16, mostInfluences> *bones = weights.bones.constData();
    const std::array<float, mostInfluences> *shares = weights.weights.constData();
    std::copy(from + held, from + points.size(), to + held);

    if (method == SkinMethod::Linear) {
        inRuns(held, leastPoints, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                const Columns m = blended(matrices.data(), bones[i].data(), shares[i].data(), count);
                const Four p = (m.at[0] * from[i].x() + m.at[1] * from[i].y()) + (m.at[2] * from[i].z() + m.at[3]);
                const float sum = m.at[3].at[3];
                to[i] = sum > 0 ? QVector3D(p.at[0] / sum, p.at[1] / sum, p.at[2] / sum) : from[i];
            }
        });
        return moved;
    }
    inRuns(held, leastPoints, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const Motion &first = motions[size_t(std::min<int>(bones[i][0], count))];
            Four turn = first.turn * shares[i][0], move = first.move * shares[i][0];
            for (int k = 1; k < mostInfluences; ++k) {
                const Motion &each = motions[size_t(std::min<int>(bones[i][size_t(k)], count))];
                // Two quaternions, one the other's opposite, are the same turn:
                // the one on the side of the bone that holds most is meant.
                const float side = (first.turn.at[0] * each.turn.at[0] + first.turn.at[1] * each.turn.at[1])
                    + (first.turn.at[2] * each.turn.at[2] + first.turn.at[3] * each.turn.at[3]);
                const float share = side < 0 ? -shares[i][size_t(k)] : shares[i][size_t(k)];
                turn = turn + each.turn * share;
                move = move + each.move * share;
            }
            const float length = turn.at[0] * turn.at[0] + turn.at[1] * turn.at[1] + turn.at[2] * turn.at[2] + turn.at[3] * turn.at[3];
            if (!(length > 0)) {
                to[i] = from[i];
                continue;
            }
            float x = from[i].x(), y = from[i].y(), z = from[i].z();
            if (scales) {
                const Columns m = blended(matrices.data(), bones[i].data(), shares[i].data(), count);
                const Four p = (m.at[0] * x + m.at[1] * y) + m.at[2] * z;
                const float sum = m.at[3].at[3];
                x = p.at[0] / sum, y = p.at[1] / sum, z = p.at[2] / sum;
            }
            const float two = 2 / length;
            const float a = turn.at[0], b = turn.at[1], c = turn.at[2], w = turn.at[3];
            const float d = move.at[0], e = move.at[1], f = move.at[2], g = move.at[3];
            const float u = b * z - c * y + w * x + d, v = c * x - a * z + w * y + e, t = a * y - b * x + w * z + f;
            // p + 2 (r x (r x p + w p + m) + w m - m.w r), over the length squared.
            to[i] = {x + two * (b * t - c * v + w * d - g * a), y + two * (c * u - a * t + w * e - g * b),
                     z + two * (a * v - b * u + w * f - g * c)};
        }
    });
    return moved;
}
