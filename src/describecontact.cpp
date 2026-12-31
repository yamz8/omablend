#include "describeparts.h"

#include <QHash>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <unordered_map>

#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "parallel.h"

// What touches, overlaps and rests on what, part by part.

using namespace describing;

namespace {
std::atomic<qint64> comparisons{0};
std::atomic<qint64> supportChecks{0};
}

qint64 describing::describeComparisons() { return comparisons.load(); }
void describing::resetDescribeComparisons() { comparisons.store(0); }
qint64 describing::describeSupportChecks() { return supportChecks.load(); }
void describing::resetDescribeSupportChecks() { supportChecks.store(0); }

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

float toleranceOf(const Shape &a, const Shape &b) { return std::min(a.tolerance, b.tolerance); }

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
float leastOverlap(const Placed::Piece &a, const Placed::Piece &b, float tol, double pairBudget, bool *sampled) {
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

// The parts of a shape that may be within that of the box, in their order.
static void partsNear(const Shape &shape, const Box &box, float within, std::vector<int> *found) {
    if (shape.byPlace)
        return shape.byPlace->near(box, within, found);
    found->resize(size_t(shape.parts.size()));
    std::iota(found->begin(), found->end(), 0);
}

// How many pairs of parts of the two lie within the tolerance by their boxes.
double candidatePairs(const Shape &a, const Shape &b, double most) {
    const float tol = toleranceOf(a, b);
    double pairs = 0;
    std::vector<int> close;
    if (!a.box.valid() || !b.box.valid() || boxGap(a.box, b.box) > tol)
        return 0;
    for (const Part &pa : a.parts) {
        if (pairs >= most)
            break;
        if (pa.wall || boxGap(pa.box, b.box) > tol)
            continue;
        partsNear(b, pa.box, tol, &close);
        for (const int j : close)
            pairs += !b.parts[j].wall && boxGap(pa.box, b.parts[j].box) <= tol;
    }
    return pairs;
}

namespace {

// How one part meets another, told as the whole pair is.
PairResult compareParts(const Shape &a, int i, const Shape &b, int j, float tol, double pairBudget) {
    const Part &pa = a.parts[i], &pb = b.parts[j];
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
    bool manyEdges = false;
    const auto byHulls = [&] {
        const Placed::Piece one = placedPiece(a, i), other = placedPiece(b, j);
        const float least = leastOverlap(one, other, tol, pairBudget, &result.sampled);
        manyEdges = one.manyEdges || other.manyEdges;
        result.contact = least < -tol ? Contact::Apart : least > tol ? Contact::Overlapping : Contact::Touching;
        result.depth = std::max(0.0f, least);
        result.where = fromBoxes();
    };
    const bool hulls = pa.convex && pb.convex;
    if (hulls) {
        byHulls();
        // The hulls apart are the parts apart; and flat sides with few edges
        // leave nothing to miss.
        if (result.contact == Contact::Apart || (!manyEdges && !result.sampled))
            return result;
        // Round ones have so many sides that no way between them is far from
        // one that was tried: what that hides is only a small overlap.
        const QVector3D one = pa.box.size(), other = pb.box.size();
        const float thin = std::min({one.x(), one.y(), one.z(), other.x(), other.y(), other.z()});
        if (!result.sampled && result.depth > std::max(2 * tol, 0.1f * thin))
            return result;
    }
    const auto ta = surfaceOf(a, i), tb = surfaceOf(b, j);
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

PairResult compare(const Shape &a, const Shape &b, double pairBudget, double mostParts) {
    comparisons.fetch_add(1);
    const float tol = toleranceOf(a, b);
    PairResult result;
    if (!a.box.valid() || !b.box.valid() || boxGap(a.box, b.box) > tol)
        return result;
    std::vector<int> close;
    for (int i = 0; i < a.parts.size(); ++i) {
        const Part &pa = a.parts[i];
        if (pa.wall || boxGap(pa.box, b.box) > tol)
            continue;
        partsNear(b, pa.box, tol, &close);
        for (const int j : close) {
            if (b.parts[j].wall || boxGap(pa.box, b.parts[j].box) > tol)
                continue;
            if (--mostParts < 0) {
                result.sampled = true;
                return result;
            }
            const PairResult one = compareParts(a, i, b, j, tol, pairBudget);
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

Stand restsOn(const Shape &a, const Shape &b, Contact contact, double mostParts) {
    const float tol = toleranceOf(a, b);
    Stand stand = Stand::None;
    std::vector<int> close;
    for (int i = 0; i < a.parts.size(); ++i) {
        const Part &pa = a.parts[i];
        // A hair more than what counts as near, which patchesMeet() allows.
        partsNear(b, pa.box, tol + 2e-5f, &close);
        for (const int j : close) {
            const Part &pb = b.parts[j];
            if (pa.wall || pb.wall)
                continue;
            if (--mostParts < 0)
                return stand;
            // By their levels, where neither is hollow.
            const bool hulls = pa.convex && pb.convex;
            const bool level = std::abs(pa.box.min.y() - pb.box.max.y()) <= tol && patchesMeet(pa.bottom, pb.top, tol);
            if (level && hulls)
                return Stand::Stands;
            // And between two that are level all over they say all there is.
            if (contact == Contact::Apart || (pa.levelUnder && pb.levelOver) || boxGap(pa.box, pb.box) > tol)
                continue;
            const auto ta = surfaceOf(a, i), tb = surfaceOf(b, j);
            if (!ta || !tb) {
                if (level)
                    return Stand::Stands;
                continue;
            }
            float drop = 0;
            if (!hulls && dropOnto(*ta, *tb, tol, &drop) && std::abs(drop) <= tol * 1.01f)
                return Stand::Stands;
            // Two rims that cross meet at points no ray goes through.
            if (level && contact == Contact::Touching && contactOf(*ta, *tb, tol).touching)
                return Stand::Stands;
            if (contact == Contact::Touching && stand == Stand::None && carriedBy(*ta, *tb, tol))
                stand = Stand::Leans;
        }
    }
    return stand;
}

namespace {

// All that is over and under the box, too.
Box upright(Box box) {
    box.min.setY(-1e30f);
    box.max.setY(1e30f);
    return box;
}

// See fallsOnto().
void fallOf(const QVector<Shape> &shapes, const QVector<int> &others, int row, Support *support) {
    const Shape &shape = shapes[row];
    const float half = shape.box.size().y() / 2;
    const Patch mine{shape.box.min.x(), shape.box.max.x(), shape.box.min.z(), shape.box.max.z()};
    const auto groundOf = [](const Box &box) { return Patch{box.min.x(), box.max.x(), box.min.z(), box.max.z()}; };
    struct Candidate {
        float least;
        int row, part;
    };
    std::vector<Candidate> candidates;
    std::vector<int> close;
    for (int other : others) {
        if (other == row)
            continue;
        const float tol = toleranceOf(shape, shapes[other]);
        // What is within it would come along.
        if (isIn(shapes[other].box, shape.box, tol) || shapes[other].box.min.y() > shape.box.max.y() || !patchesMeet(mine, groundOf(shapes[other].box), tol))
            continue;
        partsNear(shapes[other], upright(shape.box), 2e-5f, &close);
        for (const int p : close) {
            const Part &part = shapes[other].parts[p];
            const float away = std::max(0.0f, shape.box.min.y() - part.box.max.y());
            if (!part.wall && away < support->belowGap && part.box.min.y() <= shape.box.max.y() && patchesMeet(mine, groundOf(part.box), tol))
                candidates.push_back({away, other, p});
        }
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) { return a.least < b.least; });
    for (const Candidate &one : candidates) {
        if (one.least >= std::abs(support->belowGap))
            break;
        const Shape &other = shapes[one.row];
        const Part &part = other.parts[one.part];
        const float tol = toleranceOf(shape, other);
        const auto consider = [&](float away) {
            if (std::abs(away) < std::abs(support->belowGap)) {
                support->belowGap = away;
                support->below = one.row;
            }
        };
        partsNear(shape, upright(part.box), 2e-5f, &close);
        for (const int p : close) {
            const Part &own = shape.parts[p];
            const float away = own.box.min.y() - part.box.max.y(), nearest = std::abs(support->belowGap);
            if (own.wall || away >= nearest || own.box.max.y() < part.box.min.y() || !patchesMeet(groundOf(own.box), groundOf(part.box), tol))
                continue;
            if (own.levelUnder && part.levelOver) {
                if (away > tol)
                    consider(away);
                continue;
            }
            const auto its = surfaceOf(other, one.part), tree = surfaceOf(shape, p);
            if (!its || !tree)
                continue;
            if (boxGap(own.box, part.box) <= tol && compareParts(shape, p, other, one.part, tol, minPairBudget).contact == Contact::Overlapping) {
                // Sunk counts while most of it stands out above.
                if (const float in = riseClear(*tree, *its, tol, std::min(half, nearest)); in > tol && in < half)
                    consider(-in);
                continue;
            }
            consider(fallOnto(*tree, *its, tol, nearest));
        }
    }
}

} // namespace

Support supportOf(const QVector<Shape> &shapes, const QVector<int> &others, int row) {
    const Shape &shape = shapes[row];
    const float bottom = shape.box.min.y(), top = shape.box.max.y(), half = (top - bottom) / 2;
    Support support;
    support.belowGap = bottom;
    // The parts that reach its lowest or highest level, and whether their
    // levels say all there is to say of them.
    const auto reaching = [&](bool upwards) {
        QVector<int> parts;
        for (int p = 0; p < shape.parts.size(); ++p)
            if (shape.parts[p].wall)
                continue;
            else if (upwards ? shape.parts[p].box.max.y() >= top - shape.tolerance : shape.parts[p].box.min.y() <= bottom + shape.tolerance)
                parts << p;
        return parts;
    };
    for (const bool upwards : {false, true}) {
        const QVector<int> mine = reaching(upwards);
        const bool plain = std::all_of(mine.cbegin(), mine.cend(), [&](int part) { return shape.parts[part].convex; });
        const Patch &patch = upwards ? shape.top : shape.bottom;
        struct Candidate {
            float least;
            int row, part;
        };
        std::vector<Candidate> candidates;
        std::vector<int> close;
        for (int other : others) {
            if (other == row)
                continue;
            const float tol = toleranceOf(shape, shapes[other]);
            const Box column{{patch.x0, -1e30f, patch.z0}, {patch.x1, 1e30f, patch.z1}};
            if (boxGap(shapes[other].box, column) > 2e-5f)
                continue;
            partsNear(shapes[other], column, 2e-5f, &close);
            for (const int p : close) {
                const Part &part = shapes[other].parts[p];
                if (part.wall)
                    continue;
                const Patch ground{part.box.min.x(), part.box.max.x(), part.box.min.z(), part.box.max.z()};
                if (!patchesMeet(patch, ground, tol))
                    continue;
                // Wholly above the object, it is not under the lowest points, and
                // wholly below it is not over the highest. The fall from those
                // points never meets it, and a box reading of how far it is sunk
                // comes out the same. A text standing clear of another would
                // otherwise measure every letter.
                if (!upwards && part.box.min.y() > shape.box.max.y())
                    continue;
                if (upwards && part.box.max.y() < shape.box.min.y())
                    continue;
                // No part of it is nearer than its box.
                const float away = upwards ? part.box.min.y() - top : bottom - part.box.max.y();
                candidates.push_back({std::max(0.0f, away), other, p});
            }
        }
        std::stable_sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) { return a.least < b.least; });
        float &gap = upwards ? support.aboveGap : support.belowGap;
        int &found = upwards ? support.above : support.below;
        for (const Candidate &one : candidates) {
            if (one.least > std::abs(gap) + 1e-5f)
                break;
            supportChecks.fetch_add(1);
            const Shape &other = shapes[one.row];
            const Part &part = other.parts[one.part];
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
            const auto its = part.convex && plain ? nullptr : surfaceOf(other, one.part);
            if (!its) {
                if (patchesMeet(patch, upwards ? part.bottom : part.top, tol))
                    consider(upwards ? part.box.min.y() - top : bottom - part.box.max.y());
                continue;
            }
            // Only what is over it can come down on it, and there may be thousands of each.
            partsNear(shape, upright(part.box), 2e-5f, &close);
            for (int own : mine) {
                if (!std::binary_search(close.cbegin(), close.cend(), own))
                    continue;
                float drop = 0;
                if (const auto tree = surfaceOf(shape, own); tree && dropOnto(*tree, *its, tol, &drop, upwards))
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

void fallsOnto(const QVector<Shape> &shapes, const QVector<int> &rows, const QVector<int> &floating, QVector<Support> *supports) {
    Support *result = supports->data();
    std::atomic<qsizetype> next{0};
    inRuns(floating.size(), 8, [&](qsizetype, qsizetype, int) {
        for (qsizetype i; (i = next++) < floating.size();)
            fallOf(shapes, rows, floating[i], &result[floating[i]]);
    });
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

namespace {

// For each shape the first of those that are the same mesh in the same place,
// itself where there is no other.
std::vector<int> firstInPlace(const QVector<Shape> &shapes) {
    std::vector<int> first(size_t(shapes.size()));
    std::map<std::pair<const Cast *, std::array<float, 16>>, int> seen;
    for (int row = 0; row < shapes.size(); ++row) {
        first[size_t(row)] = row;
        if (!shapes[row].cast)
            continue;
        std::array<float, 16> place;
        std::copy_n(shapes[row].transform.constData(), 16, place.begin());
        first[size_t(row)] = seen.try_emplace({shapes[row].cast.get(), place}, row).first->second;
    }
    return first;
}

} // namespace

namespace {

// Copies of one shape that differ only by where they stand meet in the same
// way, so a row of them is compared once per distance, not once per pair. The
// where-box is moved with them; the depth is not, it is how far. The turn is
// the nine numbers of each 3x3, not a hash of them, so two that are not the
// same way are never taken for one. The slide is left as it is: pairs come
// with the lower index first, and swapping them would be a different meeting.
struct SlideKey {
    const Cast *a = nullptr;
    const Cast *b = nullptr;
    std::array<quint32, 9> turnA{}, turnB{};
    quint32 dx = 0, dy = 0, dz = 0;
    bool operator==(const SlideKey &other) const {
        return a == other.a && b == other.b && turnA == other.turnA && turnB == other.turnB && dx == other.dx && dy == other.dy && dz == other.dz;
    }
};
quint32 bitsOf(float value) {
    quint32 bits = 0;
    std::memcpy(&bits, &value, sizeof bits);
    return bits;
}
std::array<quint32, 9> turnBits(const QMatrix4x4 &place) {
    std::array<quint32, 9> bits{};
    int n = 0;
    for (int column = 0; column < 3; ++column)
        for (int row = 0; row < 3; ++row)
            bits[size_t(n++)] = bitsOf(place(row, column));
    return bits;
}
SlideKey slideKey(const Shape &a, const Shape &b) {
    SlideKey key;
    key.a = a.cast.get();
    key.b = b.cast.get();
    key.turnA = turnBits(a.transform);
    key.turnB = turnBits(b.transform);
    key.dx = bitsOf(b.transform(0, 3) - a.transform(0, 3));
    key.dy = bitsOf(b.transform(1, 3) - a.transform(1, 3));
    key.dz = bitsOf(b.transform(2, 3) - a.transform(2, 3));
    return key;
}
size_t qHash(const SlideKey &key, size_t seed = 0) {
    seed = qHashMulti(seed, quint64(reinterpret_cast<uintptr_t>(key.a)), quint64(reinterpret_cast<uintptr_t>(key.b)), key.dx, key.dy, key.dz);
    for (quint32 bits : key.turnA)
        seed = qHashMulti(seed, bits);
    for (quint32 bits : key.turnB)
        seed = qHashMulti(seed, bits);
    return seed;
}
QVector3D originOf(const Shape &shape) { return QVector3D(shape.transform(0, 3), shape.transform(1, 3), shape.transform(2, 3)); }
struct SlideHeld {
    PairContact contact;
    QVector3D origin;
};
PairContact moved(PairContact contact, const QVector3D &by) {
    contact.result.where.min += by;
    contact.result.where.max += by;
    return contact;
}

} // namespace

void meetings(const QVector<Shape> &shapes, const QVector<QPair<int, int>> &pairs, const QVector<bool> &listed,
              const std::function<void(int a, int b, const PairContact &)> &tell, bool resting) {
    // Counted whether listed or not, so a pair gets the same answer with
    // --object as without.
    double candidates = 0;
    for (const auto &[a, b] : pairs)
        if (candidates += candidatePairs(shapes[a], shapes[b], mostPartPairs - candidates); candidates >= mostPartPairs)
            break;
    const double mostParts = candidates < mostPartPairs ? inf : std::max(fewestPartPairs, mostPartPairs / double(pairs.size()));
    const double budget = std::clamp(sceneBudget / std::max(1.0, candidates), minPairBudget, maxPairBudget);
    constexpr qsizetype stretch = 1 << 16;
    std::vector<PairContact> contacts(size_t(std::min(stretch, pairs.size())));
    // Copies left in one place meet each other, and all else, in the same way, so
    // a thousand of them are compared once and not half a million times. Two
    // casts slid apart, as a row of the same array, meet as the first of that
    // slide does: the where-box moves with them and nothing else does. A pair
    // with no cast, or only one, is the first of those in one place, as before.
    const std::vector<int> first = firstInPlace(shapes);
    std::vector<qsizetype> alike(contacts.size()), distinct;
    std::vector<QVector3D> origin(contacts.size());
    std::vector<char> haveOrigin(contacts.size(), 0);
    std::unordered_map<quint64, qsizetype> compared;
    QHash<SlideKey, SlideHeld> known;
    for (qsizetype from = 0; from < pairs.size(); from += stretch) {
        const qsizetype count = std::min(stretch, pairs.size() - from);
        std::fill(contacts.begin(), contacts.end(), PairContact());
        std::fill(haveOrigin.begin(), haveOrigin.begin() + count, char(0));
        compared.clear();
        distinct.clear();
        QHash<SlideKey, qsizetype> fresh;
        for (qsizetype i = 0; i < count; ++i) {
            const auto [a, b] = pairs[from + i];
            alike[size_t(i)] = i;
            if (!listed[a] && !listed[b])
                continue;
            if (shapes[a].cast && shapes[b].cast) {
                const SlideKey key = slideKey(shapes[a], shapes[b]);
                if (known.contains(key))
                    continue;
                const auto had = fresh.constFind(key);
                if (had == fresh.constEnd()) {
                    fresh.insert(key, i);
                    haveOrigin[size_t(i)] = 1;
                    origin[size_t(i)] = originOf(shapes[a]);
                    distinct.push_back(i);
                } else {
                    alike[size_t(i)] = *had;
                }
                continue;
            }
            const quint64 key = quint64(first[size_t(a)]) << 32 | quint64(first[size_t(b)]);
            alike[size_t(i)] = compared.try_emplace(key, i).first->second;
            if (alike[size_t(i)] == i)
                distinct.push_back(i);
        }
        std::atomic<qsizetype> next{0};
        inRuns(qsizetype(distinct.size()), 8, [&](qsizetype, qsizetype, int) {
            for (qsizetype at; (at = next++) < qsizetype(distinct.size());) {
                const qsizetype i = distinct[size_t(at)];
                const auto [a, b] = pairs[from + i];
                PairContact &one = contacts[size_t(i)];
                one.result = compare(shapes[a], shapes[b], budget, mostParts);
                if (!resting)
                    continue;
                one.aOnB = restsOn(shapes[a], shapes[b], one.result.contact, mostParts);
                one.bOnA = restsOn(shapes[b], shapes[a], one.result.contact, mostParts);
            }
        });
        for (auto it = fresh.cbegin(); it != fresh.cend(); ++it) {
            const qsizetype i = it.value();
            if (haveOrigin[size_t(i)])
                known.insert(it.key(), SlideHeld{contacts[size_t(i)], origin[size_t(i)]});
        }
        for (qsizetype i = 0; i < count; ++i) {
            const auto [a, b] = pairs[from + i];
            if (!listed[a] && !listed[b]) {
                tell(a, b, contacts[size_t(i)]);
                continue;
            }
            if (shapes[a].cast && shapes[b].cast) {
                const auto found = known.constFind(slideKey(shapes[a], shapes[b]));
                if (found != known.constEnd()) {
                    tell(a, b, moved(found->contact, originOf(shapes[a]) - found->origin));
                    continue;
                }
            }
            tell(a, b, contacts[size_t(alike[size_t(i)])]);
        }
    }
}

QVector<PairResult> contactsOfPairs(const QVector<SceneObject> &shown, const QVector<QPair<int, int>> &pairs) {
    std::vector<int> named;
    for (const auto &[a, b] : pairs) {
        named.push_back(a);
        named.push_back(b);
    }
    std::sort(named.begin(), named.end());
    named.erase(std::unique(named.begin(), named.end()), named.end());
    const QVector<Shape> shapes = shapesOf(shown, QVector<int>(named.cbegin(), named.cend()));
    QVector<PairResult> results;
    results.reserve(pairs.size());
    meetings(shapes, pairs, QVector<bool>(shown.size(), true), [&](int a, int b, const PairContact &contact) {
        PairResult one = contact.result;
        if (one.contact == Contact::Overlapping && (hasCutOut(shown, shown[a], b) || hasCutOut(shown, shown[b], a)))
            one.contact = Contact::Touching;
        results << one;
    }, false);
    return results;
}

} // namespace describing
