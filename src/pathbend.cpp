#include "pathbend.h"

#include <QQuaternion>

#include <vector>

namespace PathTrace {
namespace {

// The way each corner's triangles face in all, the larger ones the more.
std::vector<QVector3D> facings(const Mesh &drawn) {
    const QVector<QVector3D> &positions = drawn.positions;
    std::vector<QVector3D> sums(size_t(positions.size()));
    for (qsizetype t = 0; t + 2 < drawn.indices.size(); t += 3) {
        const quint32 *corner = drawn.indices.constData() + t;
        const QVector3D &a = positions[corner[0]];
        const QVector3D square = QVector3D::crossProduct(positions[corner[1]] - a, positions[corner[2]] - a);
        for (int i = 0; i < 3; ++i)
            sums[corner[i]] += square;
    }
    for (QVector3D &sum : sums)
        sum = unitVector(sum);
    return sums;
}

} // namespace

QVector<int> pointsDrawn(const PolyMesh &mesh, const Mesh &drawn) {
    QVector<int> points(drawn.positions.size(), 0);
    // A face's triangles follow each other as they were cut.
    for (qsizetype t = 0; t < drawn.faceOf.size();) {
        const int face = drawn.faceOf[t];
        const QVector<std::array<int, 3>> cuts = faceTriangles(mesh, face);
        for (qsizetype cut = 0; t < drawn.faceOf.size() && drawn.faceOf[t] == face; ++t, ++cut)
            for (int i = 0; i < 3; ++i) {
                const quint32 corner = drawn.indices[3 * t + i];
                const QVector3D &place = drawn.positions[corner];
                int point = cut < cuts.size() ? cuts[cut][size_t(i)] : -1;
                if (point < 0 || mesh.vertices[point] != place)
                    for (const int one : mesh.faces[face])
                        if (mesh.vertices[one] == place)
                            point = one;
                points[corner] = std::max(0, point);
            }
    }
    return points;
}

Mesh bentTo(const Mesh &drawn, const QVector<int> &points, const QVector<QVector3D> &places) {
    Mesh bent = drawn;
    for (qsizetype i = 0; i < points.size(); ++i)
        bent.positions[i] = places[points[i]];
    const std::vector<QVector3D> before = facings(drawn), after = facings(bent);
    for (qsizetype i = 0; i < points.size(); ++i)
        if (const QVector3D &from = before[size_t(i)], &to = after[size_t(i)]; from != to && !from.isNull() && !to.isNull())
            bent.normals[i] = QQuaternion::rotationTo(from, to).rotatedVector(drawn.normals[i]);
    if (!drawn.texcoords.isEmpty())
        layTangents(&bent);
    return bent;
}

} // namespace PathTrace
