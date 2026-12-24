#include "describeparts.h"

#include <QHash>
#include <QMatrix4x4>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <unordered_set>

#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "modifiers.h"
#include "parallel.h"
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

const TriangleTree *surfaceOf(const Shape &shape, const Part &part) {
    std::call_once(part.surface->once, [&] {
        qsizetype count = 0;
        for (int f : part.faces)
            count += shape.world.faces[f].size() - 2;
        if (count > mostTriangles || count < 1)
            return;
        QVector<QVector3D> corners;
        corners.reserve(3 * count);
        const QVector<QVector3D> &points = shape.world.vertices;
        for (int f : part.faces) {
            const Face face = shape.world.faces[f];
            if (face.size() == 3) {
                corners << points[face[0]] << points[face[1]] << points[face[2]];
                continue;
            }
            for (const std::array<int, 3> &cut : faceTriangles(shape.world, f))
                corners << points[cut[0]] << points[cut[1]] << points[cut[2]];
        }
        if (!corners.isEmpty())
            part.surface->tree.emplace(corners, part.closed);
    });
    return part.surface->tree ? &*part.surface->tree : nullptr;
}

} // namespace describing

namespace {

// A closed part that faces inwards is the wall of a hollow, a room's or a
// bottle's, which no face joins to the outside. It becomes part of the surface
// it is hollowed out of, so what is in the hollow isn't in the solid.
void joinHollows(Shape &shape) {
    QVector<int> hollows, solids;
    for (int p = 0; shape.parts.size() > 1 && p < shape.parts.size(); ++p) {
        const Part &part = shape.parts[p];
        if (!part.closed)
            continue;
        const QVector3D middle = part.box.center();
        double volume = 0;
        for (int f : part.faces) {
            const Face face = shape.world.faces[f];
            for (int c = 1; c + 1 < face.size(); ++c)
                volume += QVector3D::dotProduct(shape.world.vertices[face[0]] - middle,
                                                QVector3D::crossProduct(shape.world.vertices[face[c]] - middle, shape.world.vertices[face[c + 1]] - middle));
        }
        (volume < 0 ? hollows : solids) << p;
    }
    // A mirrored object faces inwards all over, and has no hollows for that.
    if (solids.isEmpty())
        return;
    for (int hollow : std::as_const(hollows)) {
        Part &wall = shape.parts[hollow];
        int around = -1;
        for (int p : std::as_const(solids)) {
            const Box &box = shape.parts[p].box;
            bool holds = true;
            for (int i = 0; i < 3; ++i)
                holds = holds && box.min[i] <= wall.box.min[i] && box.max[i] >= wall.box.max[i];
            if (holds && (around < 0 || box.size().length() < shape.parts[around].box.size().length()))
                around = p;
        }
        if (around < 0)
            continue;
        shape.parts[around].faces << wall.faces;
        shape.parts[around].convex = false;
        // By itself it is only a surface, with nothing in it.
        wall.closed = wall.convex = false;
    }
}

// Finds which parts have an inside and which are their own hulls, by their
// edges: one that is shared by two faces that lean away from each other all
// the way round, in one piece with no hole through it, bends nowhere inwards.
void judgeParts(Shape &shape, const QVector<int> &partOf) {
    struct Side {
        quint64 edge;
        int face;
        bool forward;
    };
    const PolyMesh &world = shape.world;
    std::vector<Side> sides;
    sides.reserve(size_t(world.faces.size()) * 4);
    for (int f = 0; f < world.faces.size(); ++f) {
        const Face face = world.faces[f];
        for (int c = 0; c < face.size(); ++c) {
            const quint64 a = quint32(face[c]), b = quint32(face[(c + 1) % face.size()]);
            sides.push_back({a < b ? a << 32 | b : b << 32 | a, f, a < b});
        }
    }
    std::sort(sides.begin(), sides.end(), [](const Side &a, const Side &b) { return a.edge < b.edge; });
    const qsizetype count = shape.parts.size();
    std::vector<bool> closed(count, true), convex(count, true);
    std::vector<int> edges(count, 0);
    std::vector<QVector<std::pair<int, int>>> rims(count);
    for (size_t i = 0; i < sides.size();) {
        size_t j = i;
        int balance = 0;
        for (; j < sides.size() && sides[j].edge == sides[i].edge; ++j)
            balance += sides[j].forward ? 1 : -1;
        const int part = partOf[world.faces[sides[i].face].first()];
        ++edges[part];
        if (balance != 0) {
            closed[part] = false;
            rims[part] << std::pair(int(sides[i].edge >> 32), int(sides[i].edge & 0xffffffff));
        } else if (j - i != 2) {
            convex[part] = false;
        } else if (convex[part]) {
            const QVector3D size = shape.parts[part].box.size();
            const float slack = 1e-4f * std::max({size.x(), size.y(), size.z()});
            const int f = sides[i].face, g = sides[i + 1].face;
            const QVector3D lean = faceNormal(world, f).normalized(), back = faceNormal(world, g).normalized();
            const QVector3D along = faceCenter(world, g) - faceCenter(world, f);
            convex[part] = QVector3D::dotProduct(lean, along) <= slack && QVector3D::dotProduct(back, along) >= -slack;
        }
        i = j;
    }
    for (int p = 0; p < count; ++p) {
        Part &part = shape.parts[p];
        part.closed = closed[p];
        if (part.closed) {
            part.convex = convex[p] && part.points.size() - edges[p] + part.faces.size() == 2;
            continue;
        }
        // An open one is its own hull only when it is flat and its rim bends
        // one way: every point on one side of each stretch of it.
        constexpr qsizetype most = 256;
        part.convex = part.normals.size() == 1 && rims[p].size() <= most;
        const QVector3D size = part.box.size();
        const float slack = 1e-4f * std::max({size.x(), size.y(), size.z()});
        for (const auto &[a, b] : std::as_const(rims[p])) {
            if (!part.convex)
                break;
            const QVector3D from = world.vertices[a];
            const QVector3D across = QVector3D::crossProduct(part.normals.first(), world.vertices[b] - from).normalized();
            float least = 0, farthest = 0;
            for (const auto &[c, d] : std::as_const(rims[p])) {
                const float side = QVector3D::dotProduct(across, world.vertices[c] - from);
                least = std::min(least, side);
                farthest = std::max(farthest, side);
                Q_UNUSED(d)
            }
            part.convex = least >= -slack || farthest <= slack;
        }
    }
    joinHollows(shape);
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
        part.faces << f;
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
    judgeParts(shape, partOf);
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

namespace {

// How one part meets another, told as the whole pair is.
PairResult compareParts(const Shape &a, const Part &pa, const Shape &b, const Part &pb, float tol, double pairBudget) {
    PairResult result;
    const auto fromBoxes = [&] {
        Box where;
        for (int i = 0; i < 3; ++i) {
            where.min[i] = std::max(pa.box.min[i], pb.box.min[i]);
            where.max[i] = std::min(pa.box.max[i], pb.box.max[i]);
            // Parts a hair apart meet in a box turned inside out: its
            // middle is where they meet.
            if (where.min[i] > where.max[i])
                where.min[i] = where.max[i] = (where.min[i] + where.max[i]) / 2;
        }
        return where;
    };
    const auto byHulls = [&] {
        const float least = leastOverlap(pa, pb, tol, pairBudget, &result.sampled);
        result.contact = least < -tol ? Contact::Apart : least > tol ? Contact::Overlapping : Contact::Touching;
        result.depth = std::max(0.0f, least);
        result.where = fromBoxes();
    };
    const bool hulls = pa.convex && pb.convex;
    if (hulls) {
        byHulls();
        // The hulls apart are the parts apart; and flat sides with few edges
        // leave nothing to miss.
        if (result.contact == Contact::Apart || (!pa.manyEdges && !pb.manyEdges && !result.sampled))
            return result;
        // Round ones have so many sides that no way between them is far from
        // one that was tried: what that hides is only a small overlap.
        const QVector3D one = pa.box.size(), other = pb.box.size();
        const float thin = std::min({one.x(), one.y(), one.z(), other.x(), other.y(), other.z()});
        if (!result.sampled && result.depth > std::max(2 * tol, 0.1f * thin))
            return result;
    }
    const TriangleTree *ta = surfaceOf(a, pa), *tb = surfaceOf(b, pb);
    if (!ta || !tb) {
        if (!hulls)
            byHulls();
        result.byHull = !hulls;
        return result;
    }
    const SurfaceContact found = contactOf(*ta, *tb, tol);
    result.sampled = false;
    const Contact true_ = found.overlapping ? Contact::Overlapping : found.touching ? Contact::Touching : Contact::Apart;
    // Two that are their own hulls are measured best by them.
    if (!hulls || true_ != result.contact) {
        result.contact = true_;
        result.depth = hulls ? std::min(result.depth, found.depth) : found.depth;
        result.where = {found.low, found.high};
    }
    return result;
}

} // namespace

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
            const PairResult one = compareParts(a, pa, b, pb, tol, pairBudget);
            result.sampled = result.sampled || one.sampled;
            result.byHull = result.byHull || one.byHull;
            if (one.contact == Contact::Overlapping) {
                if (result.contact != Contact::Overlapping || one.depth > result.depth) {
                    result.depth = one.depth;
                    result.where = one.where;
                }
                result.contact = Contact::Overlapping;
            } else if (one.contact == Contact::Touching && result.contact == Contact::Apart) {
                result.contact = Contact::Touching;
                result.where = one.where;
            } else if (one.contact == Contact::Touching && result.contact == Contact::Touching) {
                result.where.add(one.where);
            }
        }
    }
    return result;
}

bool restsOn(const Shape &a, const Shape &b, Contact contact) {
    const float tol = toleranceOf(a, b);
    for (const Part &pa : a.parts) {
        for (const Part &pb : b.parts) {
            // By their levels, where neither is hollow.
            const bool level = std::abs(pa.box.min.y() - pb.box.max.y()) <= tol && patchesMeet(pa.bottom, pb.top, tol);
            const TriangleTree *ta = nullptr, *tb = nullptr;
            if (!(pa.convex && pb.convex) && contact != Contact::Apart && boxGap(pa.box, pb.box) <= tol) {
                ta = surfaceOf(a, pa);
                tb = surfaceOf(b, pb);
            }
            if (!ta || !tb) {
                if (level && ((pa.convex && pb.convex) || contact != Contact::Apart))
                    return true;
                continue;
            }
            float drop = 0;
            if (dropOnto(*ta, *tb, tol, &drop) && std::abs(drop) <= tol * 1.01f)
                return true;
            // Two rims that cross meet at points no ray goes through.
            if (level && contact == Contact::Touching && contactOf(*ta, *tb, tol).touching)
                return true;
        }
    }
    return false;
}

Support supportOf(const QVector<Shape> &shapes, const QVector<int> &others, int row) {
    const Shape &shape = shapes[row];
    const float bottom = shape.box.min.y(), top = shape.box.max.y(), half = (top - bottom) / 2;
    Support support;
    support.belowGap = bottom;
    // The parts that reach its lowest or highest level, and whether their
    // levels say all there is to say of them.
    const auto reaching = [&](bool upwards) {
        QVector<const Part *> parts;
        for (const Part &part : shape.parts)
            if (upwards ? part.box.max.y() >= top - shape.tolerance : part.box.min.y() <= bottom + shape.tolerance)
                parts << &part;
        return parts;
    };
    for (const bool upwards : {false, true}) {
        const QVector<const Part *> mine = reaching(upwards);
        const bool plain = std::all_of(mine.cbegin(), mine.cend(), [](const Part *part) { return part->convex; });
        const Patch &patch = upwards ? shape.top : shape.bottom;
        struct Candidate {
            float least;
            int row;
            const Part *part;
        };
        std::vector<Candidate> candidates;
        for (int other : others) {
            if (other == row)
                continue;
            const float tol = toleranceOf(shape, shapes[other]);
            for (const Part &part : shapes[other].parts) {
                const Patch ground{part.box.min.x(), part.box.max.x(), part.box.min.z(), part.box.max.z()};
                if (!patchesMeet(patch, ground, tol))
                    continue;
                // No part of it is nearer than its box.
                const float away = upwards ? part.box.min.y() - top : bottom - part.box.max.y();
                candidates.push_back({std::max(0.0f, away), other, &part});
            }
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) { return a.least < b.least; });
        float &gap = upwards ? support.aboveGap : support.belowGap;
        int &found = upwards ? support.above : support.below;
        for (const Candidate &one : candidates) {
            if (one.least > std::abs(gap) + 1e-5f)
                break;
            const Shape &other = shapes[one.row];
            const Part &part = *one.part;
            const float tol = toleranceOf(shape, other);
            // How far the part's surface is from the level, below 0 inside it.
            const auto consider = [&](float away) {
                // Sunk counts while most of it stands out above: a shelf run
                // through the legs isn't sunk into them.
                const bool sunk = away < -tol && -away < half && (upwards ? part.box.max.y() > bottom : part.box.min.y() < top);
                if (away < -tol && !sunk)
                    return;
                // An object level with the floor (a floor plane) is named
                // rather than the floor itself.
                const bool nearer = std::abs(away) < std::abs(gap) - (upwards ? 0 : 1e-5f);
                if (nearer || (!upwards && found < 0 && std::abs(away) <= std::abs(gap) + 1e-5f)) {
                    gap = away;
                    found = one.row;
                }
            };
            const TriangleTree *its = part.convex && plain ? nullptr : surfaceOf(other, part);
            if (!its) {
                if (patchesMeet(patch, upwards ? part.bottom : part.top, tol))
                    consider(upwards ? part.box.min.y() - top : bottom - part.box.max.y());
                continue;
            }
            for (const Part *own : mine) {
                float drop = 0;
                if (const TriangleTree *tree = surfaceOf(shape, *own); tree && dropOnto(*tree, *its, tol, &drop, upwards))
                    consider(drop);
            }
        }
    }
    return support;
}

QVector<Support> supportsOf(const QVector<Shape> &shapes, const QVector<int> &rows, const QVector<bool> &listed) {
    std::vector<int> asked;
    for (int row = 0; row < shapes.size(); ++row)
        if (listed[row] && shapes[row].box.valid())
            asked.push_back(row);
    QVector<Support> supports(shapes.size());
    Support *result = supports.data();
    std::atomic<int> next{0};
    inRuns(qsizetype(asked.size()), 8, [&](qsizetype, qsizetype, int) {
        // Taken one by one, as one may take as long as a hundred others.
        for (int i; (i = next++) < int(asked.size());)
            result[asked[i]] = supportOf(shapes, rows, asked[i]);
    });
    return supports;
}

QVector<QPair<int, int>> nearPairs(const QVector<Shape> &shapes, const QVector<int> &rows) {
    // Along X, one that begins after another ends is near neither it nor any
    // that ended before.
    QVector<int> order = rows;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return shapes[a].box.min.x() < shapes[b].box.min.x(); });
    QVector<QPair<int, int>> pairs;
    for (int i = 0; i < order.size(); ++i) {
        const Shape &a = shapes[order[i]];
        for (int j = i + 1; j < order.size(); ++j) {
            const Shape &b = shapes[order[j]];
            if (b.box.min.x() > a.box.max.x() + a.tolerance)
                break;
            if (boxGap(a.box, b.box) <= toleranceOf(a, b))
                pairs << qMakePair(std::min(order[i], order[j]), std::max(order[i], order[j]));
        }
    }
    std::sort(pairs.begin(), pairs.end());
    return pairs;
}

QVector<PairContact> contactsAmong(const QVector<Shape> &shapes, const QVector<QPair<int, int>> &pairs, const QVector<bool> &listed, bool resting) {
    // Counted whether listed or not, so a pair gets the same answer with
    // --object as without.
    double candidates = 0;
    for (const auto &[a, b] : pairs)
        candidates += candidatePairs(shapes[a], shapes[b]);
    const double budget = std::clamp(sceneBudget / std::max(1.0, candidates), minPairBudget, maxPairBudget);
    QVector<PairContact> contacts(pairs.size());
    PairContact *result = contacts.data();
    std::atomic<int> next{0};
    inRuns(pairs.size(), 8, [&](qsizetype, qsizetype, int) {
        for (int i; (i = next++) < pairs.size();) {
            const auto [a, b] = pairs[i];
            if (!listed[a] && !listed[b])
                continue;
            PairContact &one = result[i];
            one.result = compare(shapes[a], shapes[b], budget);
            if (!resting)
                continue;
            one.aOnB = restsOn(shapes[a], shapes[b], one.result.contact);
            one.bOnA = restsOn(shapes[b], shapes[a], one.result.contact);
        }
    });
    return contacts;
}

QVector<PairResult> contactsOfPairs(const QVector<SceneObject> &shown, const QVector<QPair<int, int>> &pairs) {
    std::vector<int> named;
    for (const auto &[a, b] : pairs) {
        named.push_back(a);
        named.push_back(b);
    }
    std::sort(named.begin(), named.end());
    named.erase(std::unique(named.begin(), named.end()), named.end());
    QVector<Shape> shapes(shown.size());
    Shape *made = shapes.data();
    std::atomic<int> next{0};
    inRuns(qsizetype(named.size()), 8, [&](qsizetype, qsizetype, int) {
        for (int i; (i = next++) < int(named.size());)
            made[named[i]] = makeShape(shown[named[i]]);
    });
    const QVector<PairContact> contacts = contactsAmong(shapes, pairs, QVector<bool>(shown.size(), true), false);
    QVector<PairResult> results;
    results.reserve(pairs.size());
    for (int i = 0; i < pairs.size(); ++i) {
        const auto [a, b] = pairs[i];
        PairResult one = contacts[i].result;
        if (one.contact == Contact::Overlapping && (hasCutOut(shown, shown[a], b) || hasCutOut(shown, shown[b], a)))
            one.contact = Contact::Touching;
        results << one;
    }
    return results;
}

} // namespace describing
