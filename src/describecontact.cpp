#include "describeparts.h"

#include <QHash>
#include <QMatrix4x4>
#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "modifiers.h"
#include "picking.h"

// What touches, overlaps and rests on what, part by part.

using namespace describing;

namespace {

// Whether two spans on one axis share more than a sliver: a point lying in
// the other span counts, two boxes standing flush side by side don't.
bool spansMeet(float a0, float a1, float b0, float b1, float tol) {
    const float overlap = std::min(a1, b1) - std::max(a0, b0);
    const float narrow = std::min(a1 - a0, b1 - b0);
    return overlap >= std::min(narrow * 0.5f, tol) - 1e-5f;
}

} // namespace

namespace describing {

bool patchesMeet(const Patch &a, const Patch &b, float tol) {
    return spansMeet(a.x0, a.x1, b.x0, b.x1, tol) && spansMeet(a.z0, a.z1, b.z0, b.z1, tol);
}

} // namespace describing

namespace {

// A direction with its sign put so that it and its opposite are one key,
// on a grid of about a twentieth of a degree.
quint64 directionKey(QVector3D d) {
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) > 1e-6f) {
            if (d[i] < 0)
                d = -d;
            break;
        }
    }
    auto q = [](float c) { return quint64(std::lround(c * 1024) + 2048); };
    return q(d.x()) << 24 | q(d.y()) << 12 | q(d.z());
}

// The edge directions a part keeps for the separating-axis test's cross
// products: a box has 3, a cylinder of 32 sides 17; a ball has hundreds,
// and then its face normals alone are tested.
constexpr int maxEdgeDirections = 64;

} // namespace

namespace describing {

float toleranceOf(const Shape &a, const Shape &b) { return std::min(a.tolerance, b.tolerance); }

} // namespace describing

namespace {

int findRoot(QVector<int> &up, int v) {
    while (up[v] != v) {
        up[v] = up[up[v]];
        v = up[v];
    }
    return v;
}

} // namespace

namespace describing {

Shape makeShape(const SceneObject &object) {
    Shape shape;
    shape.visible = object.visible;
    if (!object.hasMesh())
        return shape;
    shape.mesh = true;
    const PolyMesh evaluated = evaluatedMesh(object, &shape.cut);
    shape.vertices = int(evaluated.vertices.size());
    shape.faces = int(evaluated.faces.size());
    const QMatrix4x4 transform = objectTransform(object);
    shape.world.faces = evaluated.faces;
    shape.world.vertices.reserve(evaluated.vertices.size());
    for (const QVector3D &v : evaluated.vertices)
        shape.world.vertices << transform.map(v);
    const QVector<QVector3D> &points = shape.world.vertices;

    // The pieces: vertices joined by sharing a face.
    const int count = int(points.size());
    QVector<int> up(count);
    for (int v = 0; v < count; ++v)
        up[v] = v;
    QVector<bool> used(count, false);
    for (const Face face : evaluated.faces) {
        for (int corner : face) {
            used[corner] = true;
            const int a = findRoot(up, face.first()), b = findRoot(up, corner);
            if (a != b)
                up[b] = a;
        }
    }
    QHash<int, int> partOfRoot;
    QVector<int> partOf(count, -1);
    // Numbered in the order their first faces come, so the original of an
    // array is part 0 and its copies follow.
    for (const Face face : evaluated.faces) {
        const int root = findRoot(up, face.first());
        if (!partOfRoot.contains(root)) {
            partOfRoot.insert(root, int(shape.parts.size()));
            shape.parts.append(Part());
        }
    }
    for (int v = 0; v < count; ++v) {
        if (!used[v])
            continue;
        partOf[v] = partOfRoot.value(findRoot(up, v));
        Part &part = shape.parts[partOf[v]];
        part.points << points[v];
        part.box.add(points[v]);
        shape.box.add(points[v]);
    }
    QVector<std::unordered_set<quint64>> normalKeys(shape.parts.size()), edgeKeys(shape.parts.size());
    for (int f = 0; f < evaluated.faces.size(); ++f) {
        const Face face = evaluated.faces[f];
        const int p = partOf[face.first()];
        Part &part = shape.parts[p];
        const QVector3D normal = faceNormal(shape.world, f);
        if (normal.lengthSquared() > 1e-18f) {
            const QVector3D n = normal.normalized();
            if (normalKeys[p].insert(directionKey(n)).second)
                part.normals << n;
        }
        if (part.manyEdges)
            continue;
        for (int c = 0; c < face.size(); ++c) {
            const QVector3D d = points[face[(c + 1) % face.size()]] - points[face[c]];
            if (d.lengthSquared() <= 1e-18f)
                continue;
            const QVector3D e = unitVector(d);
            if (edgeKeys[p].insert(directionKey(e)).second)
                part.edges << e;
        }
        if (part.edges.size() > maxEdgeDirections) {
            part.manyEdges = true;
            part.edges.clear();
        }
    }
    if (shape.box.valid()) {
        const QVector3D size = shape.box.size();
        shape.tolerance = std::clamp(describeToleranceShare * std::max({size.x(), size.y(), size.z()}), describeLeastTolerance,
                                     describeTolerance);
    }
    const float tol = shape.tolerance;
    for (Part &part : shape.parts) {
        for (const QVector3D &p : std::as_const(part.points)) {
            if (p.y() <= part.box.min.y() + tol)
                part.bottom.add(p);
            if (p.y() >= part.box.max.y() - tol)
                part.top.add(p);
        }
    }
    for (int v = 0; v < count; ++v)
        if (used[v] && points[v].y() <= shape.box.min.y() + tol)
            shape.bottom.add(points[v]);
    for (int v = 0; v < count; ++v)
        if (used[v] && points[v].y() >= shape.box.max.y() - tol)
            shape.top.add(points[v]);
    return shape;
}

} // namespace describing

namespace {

// The directions every pair is tested along: the scene's axes, so the test
// is never looser than the parts' boxes, and the diagonals between them.
const QVector<QVector3D> &fixedAxes() {
    static const QVector<QVector3D> axes = [] {
        QVector<QVector3D> list{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, -1, 0}, {1, 0, 1}, {1, 0, -1},
                                {0, 1, 1}, {0, 1, -1}, {1, 1, 1}, {1, 1, -1}, {1, -1, 1}, {-1, 1, 1}};
        for (QVector3D &axis : list)
            axis.normalize();
        return list;
    }();
    return axes;
}

// The separating-axis test on the two parts' convex hulls: the overlap of
// their projections along the axis where it is least. Positive, it is how
// far one must move to come clear along that axis (the depth); negative,
// how far apart they are along the axis that parts them best.
// sampled, if given, is set when the normals had to be sampled.
float leastOverlap(const Part &a, const Part &b, float tol, double pairBudget, bool *sampled) {
    QVector<QVector3D> axes = fixedAxes();
    const double points = double(a.points.size() + b.points.size());
    const int normals = int(a.normals.size() + b.normals.size());
    const int room = int(std::max(0.0, pairBudget / std::max(1.0, points) - axes.size()));
    const int stride = normals <= room ? 1 : int(std::ceil(double(normals) / std::max(1, room)));
    if (stride > 1)
        *sampled = true;
    for (int i = 0; i < normals; i += stride)
        axes << (i < a.normals.size() ? a.normals[i] : b.normals[i - a.normals.size()]);
    if (!a.manyEdges && !b.manyEdges && double(a.edges.size()) * b.edges.size() * points <= pairBudget) {
        for (const QVector3D &ea : a.edges) {
            for (const QVector3D &eb : b.edges) {
                const QVector3D cross = QVector3D::crossProduct(ea, eb);
                if (cross.lengthSquared() > 1e-8f)
                    axes << cross.normalized();
            }
        }
    }
    float least = inf;
    for (const QVector3D &axis : std::as_const(axes)) {
        float a0 = inf, a1 = -inf, b0 = inf, b1 = -inf;
        for (const QVector3D &p : a.points) {
            const float d = QVector3D::dotProduct(p, axis);
            a0 = std::min(a0, d);
            a1 = std::max(a1, d);
        }
        for (const QVector3D &p : b.points) {
            const float d = QVector3D::dotProduct(p, axis);
            b0 = std::min(b0, d);
            b1 = std::max(b1, d);
        }
        least = std::min(least, std::min(a1 - b0, b1 - a0));
        if (least < -tol)
            break;
    }
    return least;
}

} // namespace

namespace describing {

// How many pairs of parts of the two lie within the tolerance by their boxes.
int candidatePairs(const Shape &a, const Shape &b) {
    const float tol = toleranceOf(a, b);
    int pairs = 0;
    if (!a.box.valid() || !b.box.valid() || boxGap(a.box, b.box) > tol)
        return 0;
    for (const Part &pa : a.parts) {
        if (boxGap(pa.box, b.box) > tol)
            continue;
        for (const Part &pb : b.parts)
            pairs += boxGap(pa.box, pb.box) <= tol;
    }
    return pairs;
}

PairResult compare(const Shape &a, const Shape &b, double pairBudget) {
    const float tol = toleranceOf(a, b);
    PairResult result;
    if (!a.box.valid() || !b.box.valid() || boxGap(a.box, b.box) > tol)
        return result;
    for (const Part &pa : a.parts) {
        if (boxGap(pa.box, b.box) > tol)
            continue;
        for (const Part &pb : b.parts) {
            if (boxGap(pa.box, pb.box) > tol)
                continue;
            const float least = leastOverlap(pa, pb, tol, pairBudget, &result.sampled);
            if (least < -tol)
                continue;
            Box where;
            for (int i = 0; i < 3; ++i) {
                where.min[i] = std::max(pa.box.min[i], pb.box.min[i]);
                where.max[i] = std::min(pa.box.max[i], pb.box.max[i]);
                // Parts a hair apart meet in a box turned inside out: its
                // middle is where they meet.
                if (where.min[i] > where.max[i])
                    where.min[i] = where.max[i] = (where.min[i] + where.max[i]) / 2;
            }
            if (least > tol) {
                if (result.contact != Contact::Overlapping || least > result.depth) {
                    result.depth = least;
                    result.where = where;
                }
                result.contact = Contact::Overlapping;
            } else if (result.contact == Contact::Apart) {
                result.contact = Contact::Touching;
                result.where = where;
            } else if (result.contact == Contact::Touching) {
                result.where.add(where);
            }
        }
    }
    return result;
}

// Whether some part of a sits on top of some part of b: its lowest point
// within the tolerance of b's highest, where the two are, seen from above.
bool restsOn(const Shape &a, const Shape &b) {
    const float tol = toleranceOf(a, b);
    for (const Part &pa : a.parts) {
        for (const Part &pb : b.parts) {
            if (std::abs(pa.box.min.y() - pb.box.max.y()) <= tol && patchesMeet(pa.bottom, pb.top, tol))
                return true;
        }
    }
    return false;
}

} // namespace describing
