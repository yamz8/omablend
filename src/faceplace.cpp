#include "faceplace.h"

#include <QStringList>
#include <algorithm>
#include <cmath>
#include <limits>

#include "meshshape.h"
#include "trianglecontact.h"

const QStringList &FaceSpot::names() {
    static const QStringList names{"x", "y", "z", "height", "up", "nx", "ny", "nz", "index", "total"};
    return names;
}

bool FaceSpot::named(const QString &name, double *value) const {
    const double all[] = {at.x(), at.y(), at.z(), height, up, normal.x(), normal.y(), normal.z(), index, total};
    const qsizetype which = names().indexOf(name);
    if (which < 0)
        return false;
    *value = all[which];
    return true;
}

ShapeNear::ShapeNear(const PolyMesh &mesh, const QMatrix4x4 &into) {
    QVector<QVector3D> points;
    points.reserve(mesh.vertices.size());
    for (const QVector3D &vertex : mesh.vertices)
        points << into.map(vertex);
    QVector<int> corners;
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (const auto &triangle : faceTriangles(mesh, f))
            corners << triangle[0] << triangle[1] << triangle[2];
    // A tree of nothing has no box to look in.
    if (!corners.isEmpty())
        m_tree = std::make_unique<TriangleTree>(points, TriangleTree::sorted(points, corners), isClosedMesh(mesh), into.determinant() < 0);
}
ShapeNear::~ShapeNear() = default;
ShapeNear::ShapeNear(ShapeNear &&) noexcept = default;

bool ShapeNear::closed() const { return m_tree && m_tree->closed(); }
bool ShapeNear::holds(const QVector3D &point) const { return m_tree && m_tree->holds(point); }
bool ShapeNear::within(const QVector3D &point, float distance) const {
    // What the tree gives back when nothing is nearer is the distance itself.
    const float past = std::nextafter(distance, std::numeric_limits<float>::infinity());
    return m_tree && (m_tree->distance(point, past) <= distance || m_tree->holds(point));
}

QVector<FaceSpot> faceSpots(const PolyMesh &mesh, const QMatrix4x4 &into, const QVector3D &up) {
    PolyMesh seen;
    seen.faces = mesh.faces;
    seen.vertices.reserve(mesh.vertices.size());
    float low = std::numeric_limits<float>::infinity(), high = -low;
    for (const QVector3D &vertex : mesh.vertices) {
        seen.vertices << into.map(vertex);
        low = std::min(low, vertex.y()), high = std::max(high, vertex.y());
    }
    // What is mirrored has its faces the other way round.
    const float side = into.determinant() < 0 ? -1.0f : 1.0f;
    QVector<FaceSpot> spots(mesh.faces.size());
    for (int f = 0; f < mesh.faces.size(); ++f) {
        FaceSpot &spot = spots[f];
        spot.index = f, spot.total = double(mesh.faces.size());
        spot.at = faceCenter(seen, f);
        spot.normal = faceNormal(seen, f) * side;
        // A wall is where up is 0, and not where it is a millionth off.
        spot.up = std::round(1e5 * double(QVector3D::dotProduct(spot.normal, up))) / 1e5;
        spot.height = high > low ? double((faceCenter(mesh, f).y() - low) / (high - low)) : 0;
    }
    return spots;
}

QSet<int> facesWhere(const QVector<FaceSpot> &spots, const FaceRule &rule) {
    QSet<int> chosen;
    for (int f = 0; f < spots.size(); ++f)
        if ((!rule.where || rule.where(spots[f])) && (!rule.inside || rule.inside->holds(spots[f].at))
            && (!rule.near || rule.near->within(spots[f].at, rule.distance)))
            chosen.insert(f);
    return chosen;
}
