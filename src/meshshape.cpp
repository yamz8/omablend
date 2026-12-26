#include "meshshape.h"

#include "attributes.h"
#include "bevelcore.h"

#include <QHash>

#include <algorithm>
#include <cmath>
#include <numeric>

// Worked out in doubles, and rounded to the mesh's floats once at the end:
// a bevel's points come from several sums and quotients of small numbers.

namespace {

const double Pi = 3.14159265358979323846;

struct Vec {
    double x = 0, y = 0, z = 0;
    Vec() = default;
    Vec(double x, double y, double z) : x(x), y(y), z(z) {}
    explicit Vec(const QVector3D &v) : x(v.x()), y(v.y()), z(v.z()) {}
    QVector3D point() const { return {float(x), float(y), float(z)}; }
};
Vec operator+(const Vec &a, const Vec &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(const Vec &a, const Vec &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(const Vec &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec &a, const Vec &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(const Vec &a, const Vec &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec &a) { return std::sqrt(dot(a, a)); }
Vec unit(const Vec &a) {
    const double l = length(a);
    return l > 0 ? a * (1 / l) : Vec();
}

ShapeResult failed(const QString &why) {
    ShapeResult result;
    result.error = why;
    return result;
}

ShapeResult tooLarge(const QString &why) {
    ShapeResult result = failed(why);
    result.tooLarge = true;
    return result;
}

// Twice the area the polygon encloses, along its normal (Newell's method,
// from its first corner, which keeps the sum precise far from the origin).
Vec areaVector(const QVector<Vec> &points) {
    Vec sum;
    for (qsizetype i = 1; i + 1 < points.size(); ++i)
        sum = sum + cross(points[i] - points[0], points[i + 1] - points[0]);
    return sum;
}

QVector<Vec> cornersOf(const PolyMesh &mesh, int face) {
    QVector<Vec> points;
    for (int corner : mesh.faces[face])
        points << Vec(mesh.vertices[corner]);
    return points;
}

// Whether a polygon still faces along normal and doesn't cross or touch
// itself, seen along it.
bool keepsItsShape(const QVector<Vec> &points, const Vec &normal) {
    const qsizetype n = points.size();
    if (dot(areaVector(points), normal) <= 0)
        return false;
    if (n == 3)
        return true;
    const Vec w = unit(normal);
    const Vec u = unit(cross(w, std::abs(w.x) < 0.9 ? Vec(1, 0, 0) : Vec(0, 1, 0)));
    const Vec v = cross(w, u);
    QVector<QPointF> p;
    for (const Vec &point : points)
        p << QPointF(dot(point - points[0], u), dot(point - points[0], v));
    const auto side = [&](qsizetype a, qsizetype b, qsizetype c) {
        const double s = (p[b].x() - p[a].x()) * (p[c].y() - p[a].y()) - (p[b].y() - p[a].y()) * (p[c].x() - p[a].x());
        return s > 0 ? 1 : s < 0 ? -1 : 0;
    };
    for (qsizetype i = 0; i < n; ++i) {
        const qsizetype i2 = (i + 1) % n;
        for (qsizetype j = i + 2; j < n; ++j) {
            const qsizetype j2 = (j + 1) % n;
            if (j2 == i)
                continue;
            if (side(i, i2, j) * side(i, i2, j2) < 0 && side(j, j2, i) * side(j, j2, i2) < 0)
                return false;
        }
    }
    return true;
}

// The amount asked for, or when that isn't fit, just short of the most that
// is: what is fit is taken to stay so for anything less.
double fitting(double amount, const std::function<bool(double)> &fits) {
    if (fits(amount))
        return amount;
    double low = 0, high = amount;
    for (int i = 0; i < 40; ++i) {
        const double middle = (low + high) / 2;
        (fits(middle) ? low : high) = middle;
    }
    return low * 0.98;
}

// Sets of numbers that are joined two at a time.
struct Groups {
    QVector<int> up;
    explicit Groups(qsizetype count) : up(count) { std::iota(up.begin(), up.end(), 0); }
    int of(int i) {
        while (up[i] != i)
            i = up[i] = up[up[i]];
        return i;
    }
    void join(int a, int b) { up[of(a)] = of(b); }
};

// A face's side: the edge from its corner to the next, walked that way.
struct Side {
    int face = -1;
    int corner = -1;
    bool exists() const { return face >= 0; }
};

// The sides of a mesh, numbered, and which lies along which.
class Sides {
public:
    explicit Sides(const PolyMesh &mesh) : m_mesh(mesh) {
        for (int f = 0; f < mesh.faces.size(); ++f) {
            m_first << m_count;
            m_count += int(mesh.faces[f].size());
            for (int i = 0; i < mesh.faces[f].size(); ++i)
                m_along[makeEdge(from({f, i}), to({f, i}))] << Side{f, i};
        }
    }
    int count() const { return m_count; }
    int number(const Side &side) const { return m_first[side.face] + side.corner; }
    Side next(const Side &side) const { return {side.face, int((side.corner + 1) % m_mesh.faces[side.face].size())}; }
    Side previous(const Side &side) const {
        const int n = int(m_mesh.faces[side.face].size());
        return {side.face, (side.corner + n - 1) % n};
    }
    int from(const Side &side) const { return m_mesh.faces[side.face][side.corner]; }
    int to(const Side &side) const { return from(next(side)); }
    QVector<Side> along(const MeshEdge &edge) const { return m_along.value(edge); }
    // The side of the one other face along this side's edge, walked the
    // other way; none on a border, or where more than two faces meet.
    Side across(const Side &side) const {
        const QVector<Side> both = m_along.value(makeEdge(from(side), to(side)));
        if (both.size() != 2)
            return {};
        const Side &other = both[0].face == side.face && both[0].corner == side.corner ? both[1] : both[0];
        return from(other) == to(side) ? other : Side();
    }

private:
    const PolyMesh &m_mesh;
    QVector<int> m_first;
    QHash<MeshEdge, QVector<Side>> m_along;
    int m_count = 0;
};

// A face of these corners, those that repeat side by side taken once;
// nothing when fewer than three are left.
void addFace(PolyMesh *mesh, const QVector<int> &corners, QSet<int> *made = nullptr) {
    QVector<int> face;
    for (int corner : corners)
        if (face.isEmpty() || face.last() != corner)
            face << corner;
    while (face.size() > 1 && face.first() == face.last())
        face.removeLast();
    if (face.size() < 3)
        return;
    if (made)
        made->insert(int(mesh->faces.size()));
    mesh->faces << face;
}

QVector<int> reversed(QVector<int> list) {
    std::reverse(list.begin(), list.end());
    return list;
}

// A walk that comes back to a point it has passed, as walks that each pass
// a point once.
QVector<QVector<int>> withoutRepeats(const QVector<int> &walk) {
    QVector<QVector<int>> loops;
    QVector<int> open;
    for (int point : walk) {
        const qsizetype at = open.indexOf(point);
        if (at >= 0) {
            loops << open.mid(at);
            open.resize(at);
        }
        open << point;
    }
    loops << open;
    return loops;
}

} // namespace

bool isClosedMesh(const PolyMesh &mesh) {
    QHash<MeshEdge, int> balance;
    for (const Face face : mesh.faces) {
        for (qsizetype i = 0; i < face.size(); ++i) {
            const int a = face[i], b = face[(i + 1) % face.size()];
            balance[makeEdge(a, b)] += a < b ? 1 : -1;
        }
    }
    return !mesh.faces.isEmpty() && std::all_of(balance.cbegin(), balance.cend(), [](int sum) { return sum == 0; });
}

double meshVolume(const PolyMesh &mesh) {
    // By the triangles it is drawn with, which say where a face that isn't
    // flat goes between its corners.
    const Mesh drawn = triangulate(mesh, Shading::Flat);
    double sum = 0;
    for (qsizetype i = 0; i + 2 < drawn.indices.size(); i += 3) {
        const Vec origin(drawn.positions.first()), a(drawn.positions[drawn.indices[i]]);
        const Vec b(drawn.positions[drawn.indices[i + 1]]), c(drawn.positions[drawn.indices[i + 2]]);
        sum += dot(cross(b - a, c - a), a - origin);
    }
    return sum / 6;
}

// Inset.

static ShapeResult insetFacesBare(const PolyMesh &mesh, const QSet<int> &chosen, float amount) {
    if (!(amount > 0) || !std::isfinite(amount))
        return failed("An inset needs an amount above 0.");
    QVector<int> faces;
    for (int f : chosen)
        if (f >= 0 && f < mesh.faces.size())
            faces << f;
    if (faces.isEmpty())
        return failed("There are no faces to inset.");
    std::sort(faces.begin(), faces.end());
    const QSet<int> inside(faces.cbegin(), faces.cend());

    const Sides sides(mesh);
    const auto isBorder = [&](const Side &side) {
        const Side other = sides.across(side);
        return !other.exists() || !inside.contains(other.face);
    };
    // The corners at a vertex that the region runs through without a break
    // move together. Where it only touches itself at the vertex, each part
    // moves its own way.
    Groups fans(sides.count());
    for (int f : std::as_const(faces)) {
        for (int i = 0; i < mesh.faces[f].size(); ++i) {
            const Side side{f, i};
            if (isBorder(side))
                continue;
            const Side other = sides.across(side);
            fans.join(sides.number(side), sides.number(sides.next(other)));
            fans.join(sides.number(sides.next(side)), sides.number(other));
        }
    }
    // Each side of the border pushes the ends of its edge straight in,
    // across its own face; a corner goes where both its sides ask.
    QHash<int, QVector<Vec>> pushes;
    QHash<int, Vec> normals;
    for (int f : std::as_const(faces)) {
        const Vec normal = unit(areaVector(cornersOf(mesh, f)));
        normals.insert(f, normal);
        for (int i = 0; i < mesh.faces[f].size(); ++i) {
            const Side side{f, i};
            if (!isBorder(side))
                continue;
            const Vec along = unit(Vec(mesh.vertices[sides.to(side)]) - Vec(mesh.vertices[sides.from(side)]));
            const Vec in = unit(cross(normal, along));
            pushes[fans.of(sides.number(side))] << in;
            pushes[fans.of(sides.number(sides.next(side)))] << in;
        }
    }
    if (pushes.isEmpty())
        return failed("These faces have no border to inset from: they are a whole closed surface. Choose some of them.");

    ShapeResult result;
    result.mesh = mesh;
    QHash<int, int> moved;
    QHash<int, Vec> way;
    for (int f : std::as_const(faces)) {
        for (int i = 0; i < mesh.faces[f].size(); ++i) {
            const int fan = fans.of(sides.number({f, i}));
            if (!pushes.contains(fan) || moved.contains(fan))
                continue;
            const QVector<Vec> &push = pushes[fan];
            const Vec a = push.first(), b = push.last();
            moved.insert(fan, int(result.mesh.vertices.size()));
            way.insert(fan, (a + b) * (1 / std::max(0.05, 1 + dot(a, b))));
            result.mesh.vertices << mesh.vertices[sides.from({f, i})];
        }
    }
    const auto placed = [&](const Side &side, double by) {
        const Vec from(mesh.vertices[sides.from(side)]);
        const int fan = fans.of(sides.number(side));
        return way.contains(fan) ? from + way[fan] * by : from;
    };
    const auto fits = [&](double by) {
        for (int f : std::as_const(faces)) {
            QVector<Vec> points;
            const int n = int(mesh.faces[f].size());
            for (int i = 0; i < n; ++i)
                points << placed({f, i}, by);
            for (int i = 0; i < n; ++i) {
                const Vec was = Vec(mesh.vertices[sides.to({f, i})]) - Vec(mesh.vertices[sides.from({f, i})]);
                if (dot(points[(i + 1) % n] - points[i], was) <= 0)
                    return false;
            }
            if (!keepsItsShape(points, normals[f]))
                return false;
        }
        return true;
    };
    const double used = fitting(amount, fits);
    if (!(used > 0))
        return failed("These faces are too thin or bent to inset.");

    for (int f : std::as_const(faces)) {
        QVector<int> face;
        for (int i = 0; i < mesh.faces[f].size(); ++i) {
            const Side side{f, i};
            const int fan = fans.of(sides.number(side));
            if (moved.contains(fan)) {
                result.mesh.vertices[moved[fan]] = placed(side, used).point();
                face << moved[fan];
            } else {
                face << sides.from(side);
            }
            // The quad between the border and the face's new edge, facing
            // the way the face does.
            if (isBorder(side))
                result.mesh.faces << QVector<int>{sides.from(side), sides.to(side),
                                                  moved[fans.of(sides.number(sides.next(side)))], moved[fan]};
        }
        result.mesh.faces[f] = face;
        result.faces.insert(f);
    }
    result.used = float(used);
    result.mesh = withoutUnusedVertices(result.mesh);
    return result;
}

ShapeResult insetFaces(const PolyMesh &mesh, const QSet<int> &chosen, float amount) {
    ShapeResult result = insetFacesBare(withoutAttributes(mesh), chosen, amount);
    if (result.ok())
        carryByPlace({&mesh}, &result.mesh);
    return result;
}

// Bevel.

namespace {

// The faces round a vertex, one after another across the edges between
// them, clockwise seen from outside. Edge i lies between face i - 1 and
// face i; in a fan that closes, edge 0 is the last one again.
struct Fan {
    int vertex = -1;
    bool closed = false;
    QVector<Side> corners;  // Each face's side leaving the vertex.
    enum Kind { Plain, Slid, Bevelled };
    QVector<Kind> kinds;    // Of the edges: one more than corners.
    QVector<Vec> ways;      // Along each edge, away from the vertex.
    // Where the corner of face i goes as the width grows, and the end of
    // edge i when it is slid, as steps from the vertex per unit of width.
    QVector<Vec> cornerStep, slideStep;
    QVector<int> slideVertex; // Those made for the slid ends.
    // A bevelled edge's rounded end, from face i - 1's side to face i's.
    QVector<QVector<int>> arcs;
    // What takes the vertex's place in face i, in the face's order.
    QVector<QVector<int>> instead;
    // The share of the width there is room for here.
    double reach = 1;
};

// A side of a polygon on its way to being cut back, and the two corners of
// the mesh whose bevels move its ends.
struct MovedSide {
    double x1, y1, x2, y2;
    int from, to;
};

// Those of these sides that cross another. Sides that only touch don't cross.
QSet<int> crossing(const QVector<MovedSide> &sides) {
    QVector<int> order(sides.size());
    std::iota(order.begin(), order.end(), 0);
    const auto left = [&](int i) { return std::min(sides[i].x1, sides[i].x2); };
    std::sort(order.begin(), order.end(), [&](int a, int b) { return left(a) < left(b); });
    const auto turn = [](const MovedSide &s, double x, double y) {
        const double t = (s.x2 - s.x1) * (y - s.y1) - (s.y2 - s.y1) * (x - s.x1);
        return t > 0 ? 1 : t < 0 ? -1 : 0;
    };
    QSet<int> found;
    for (qsizetype i = 0; i < order.size(); ++i) {
        const MovedSide &a = sides[order[i]];
        const double right = std::max(a.x1, a.x2), low = std::min(a.y1, a.y2), high = std::max(a.y1, a.y2);
        for (qsizetype j = i + 1; j < order.size() && left(order[j]) <= right; ++j) {
            const MovedSide &b = sides[order[j]];
            if (std::min(b.y1, b.y2) > high || std::max(b.y1, b.y2) < low)
                continue;
            if (turn(a, b.x1, b.y1) * turn(a, b.x2, b.y2) < 0 && turn(b, a.x1, a.y1) * turn(b, a.x2, a.y2) < 0)
                found << order[i] << order[j];
        }
    }
    return found;
}

} // namespace

BevelCut bevelCut(const BevelAsk &ask) {
    const PolyMesh &mesh = ask.mesh;
    const float width = ask.width;
    const int segments = ask.segments;
    BevelCut cut;
    const auto failed = [&](const QString &why) {
        cut.shape = ::failed(why);
        return cut;
    };
    if (!(width > 0) || !std::isfinite(width))
        return failed("A bevel needs a width above 0.");
    if (segments < 1 || segments > maxBevelSegments)
        return failed(QString("A bevel has 1 to %1 segments, not %2.").arg(maxBevelSegments).arg(segments));
    const Sides sides(mesh);
    const auto bevelled = [&](const Side &side) {
        return ask.shares.contains(makeEdge(sides.from(side), sides.to(side))) && sides.across(side).exists();
    };
    QVector<Vec> normals;
    for (int f = 0; f < mesh.faces.size(); ++f)
        normals << (ask.normals.isEmpty() ? unit(areaVector(cornersOf(mesh, f))) : unit(Vec(ask.normals[f])));

    // Every fan a bevelled edge ends in, and which corner is where in one.
    QVector<Fan> fans;
    QVector<QPair<int, int>> placeOf(sides.count(), {-1, -1});
    for (int f = 0; f < mesh.faces.size(); ++f) {
        for (int i = 0; i < mesh.faces[f].size(); ++i) {
            const Side start{f, i};
            if (!bevelled(start))
                continue;
            for (const Side &at : {start, sides.next(start)}) {
                if (placeOf[sides.number(at)].first >= 0)
                    continue;
                Fan fan;
                fan.vertex = sides.from(at);
                // Back to where the fan begins, or all the way round.
                Side first = at;
                for (;;) {
                    const Side back = sides.across(sides.previous(first));
                    if (!back.exists())
                        break;
                    first = back;
                    if (first.face == at.face && first.corner == at.corner) {
                        fan.closed = true;
                        break;
                    }
                }
                Side corner = first;
                for (;;) {
                    placeOf[sides.number(corner)] = {int(fans.size()), int(fan.corners.size())};
                    fan.corners << corner;
                    const Side other = sides.across(corner);
                    if (!other.exists())
                        break;
                    corner = sides.next(other);
                    if (corner.face == first.face && corner.corner == first.corner)
                        break;
                }
                fans << fan;
            }
        }
    }
    if (fans.isEmpty())
        return failed("None of these edges can be bevelled: each needs a face on both sides.");

    ShapeResult result;
    result.mesh = mesh;
    const auto newVertex = [&](const Vec &at) {
        result.mesh.vertices << at.point();
        return int(result.mesh.vertices.size() - 1);
    };

    for (Fan &fan : fans) {
        const int n = int(fan.corners.size());
        const Vec vertex(mesh.vertices[fan.vertex]);
        for (int i = 0; i <= n; ++i) {
            const Side side = i < n ? sides.previous(fan.corners[i]) : fan.corners[n - 1];
            const int other = i < n ? sides.from(side) : sides.to(side);
            fan.ways << unit(Vec(mesh.vertices[other]) - vertex);
            fan.kinds << (bevelled(side) ? Fan::Bevelled : Fan::Plain);
        }
        const auto edgeAt = [&](int i) { return fan.closed ? (i + n) % n : i; };
        // The other edges are cut back too, so the bevel ends in a face with
        // some room in it, and nothing is left of the vertex. Only a border
        // keeps it, as cutting that back would cut the mesh's corner off.
        for (int i = 0; i <= n; ++i) {
            const bool beside = (i > 0 && fan.kinds[i - 1] == Fan::Bevelled) || (i < n && fan.kinds[i + 1] == Fan::Bevelled);
            if (fan.kinds[i] == Fan::Plain && (fan.closed || (i > 0 && i < n) || beside))
                fan.kinds[i] = Fan::Slid;
        }

        // Face i's corner between two bevelled edges is where lines a width
        // in from each meet; beside one, the other edge is followed to
        // where such a line crosses it.
        const auto shareOf = [&](int i) {
            const Side side = i < n ? sides.previous(fan.corners[i]) : fan.corners[n - 1];
            return double(ask.shares.value(makeEdge(sides.from(side), sides.to(side))));
        };
        fan.cornerStep.resize(n);
        fan.slideStep.resize(n + 1);
        QVector<int> asked(n + 1, 0);
        double widest = 0;
        for (int i = 0; i <= n; ++i)
            if (fan.kinds[i] == Fan::Bevelled)
                widest = std::max(widest, shareOf(i));
        for (int i = 0; i < n; ++i) {
            const Vec normal = normals[fan.corners[i].face];
            const Vec in = fan.ways[i], out = fan.ways[i + 1];
            const Vec a = unit(cross(normal, in * -1)), b = unit(cross(normal, out));
            const bool left = fan.kinds[i] == Fan::Bevelled, right = fan.kinds[i + 1] == Fan::Bevelled;
            fan.cornerStep[i] = (a + b) * (1 / std::max(0.05, 1 + dot(a, b)));
            if (left && right) {
                const double x = shareOf(i), y = shareOf(i + 1), along = dot(a, b), apart = 1 - along * along;
                // Two that run nearly straight on from each other have no
                // corner to speak of, so there one tapers into the other.
                if (x == y || apart < 0.06)
                    fan.cornerStep[i] = fan.cornerStep[i] * ((x + y) / 2);
                else
                    fan.cornerStep[i] = (a * (x - y * along) + b * (y - x * along)) * (1 / apart);
            }
            const double sine = dot(cross(out, in), normal);
            const double slide = sine > 0.17 ? 1 / sine : 1;
            const auto slideBy = [&](int edge, double share) {
                edge = edgeAt(edge);
                fan.slideStep[edge] = fan.slideStep[edge] + fan.ways[edge] * (slide * share);
                ++asked[edge];
            };
            if (left && !right)
                slideBy(i + 1, shareOf(i));
            if (right && !left)
                slideBy(i, shareOf(i + 1));
        }
        for (int i = 0; i <= n; ++i)
            fan.slideStep[i] = asked[i] ? fan.slideStep[i] * (1.0 / asked[i]) : fan.ways[i] * widest;
        if (fan.closed)
            fan.slideStep[n] = fan.slideStep[0];
    }

    // How a side's two ends move, to find the widest bevel that turns no
    // face over.
    const auto stepsAt = [&](const Side &corner) {
        const auto [f, i] = placeOf[sides.number(corner)];
        if (f < 0)
            return QVector<Vec>{Vec()};
        const Fan &fan = fans[f];
        const bool left = fan.kinds[i] == Fan::Bevelled, right = fan.kinds[i + 1] == Fan::Bevelled;
        if (left && right)
            return QVector<Vec>{fan.cornerStep[i] * fan.reach};
        QVector<Vec> steps;
        if (!left)
            steps << (fan.kinds[i] == Fan::Slid ? fan.slideStep[i] * fan.reach : Vec());
        if (!right)
            steps << (fan.kinds[i + 1] == Fan::Slid ? fan.slideStep[i + 1] * fan.reach : Vec());
        return steps;
    };
    QSet<int> touched;
    for (const Fan &fan : std::as_const(fans))
        for (const Side &corner : fan.corners)
            touched.insert(corner.face);
    double used = width;
    if (ask.locally) {
        // Whatever turns round or runs into another part of its face has the
        // corners that move it give way, until nothing does.
        QHash<int, QVector<int>> outlines; // Of each region touched.
        for (int f = 0; f < mesh.faces.size(); ++f)
            if (touched.contains(f))
                outlines[ask.regions.isEmpty() ? f : ask.regions[f]] << f;
        if (!ask.regions.isEmpty())
            for (int f = 0; f < mesh.faces.size(); ++f)
                if (!touched.contains(f) && outlines.contains(ask.regions[f]))
                    outlines[ask.regions[f]] << f;
        QHash<int, QVector<int>> regionsOfFan;
        for (int f : std::as_const(touched))
            for (int i = 0; i < mesh.faces[f].size(); ++i)
                if (const int fan = placeOf[sides.number({f, i})].first; fan >= 0)
                    regionsOfFan[fan] << (ask.regions.isEmpty() ? f : ask.regions[f]);
        QList<int> waiting = outlines.keys();
        std::sort(waiting.begin(), waiting.end());
        QSet<int> hopeless; // They cross themselves as they are.
        const auto fanAt = [&](const Side &side) { return placeOf[sides.number(side)].first; };
        for (int round = 0; round < 200 && !waiting.isEmpty(); ++round) {
            QSet<int> moved;
            const auto giveWay = [&](int fan, double by) {
                if (fan < 0)
                    return;
                fans[fan].reach *= by;
                moved.insert(fan);
            };
            for (int region : std::as_const(waiting)) {
                const QVector<int> &faces = outlines[region];
                const Vec normal = normals[faces.first()];
                bool turned = false;
                for (int f : faces) {
                    for (int i = 0; i < mesh.faces[f].size(); ++i) {
                        const Side side{f, i}, next = sides.next(side);
                        const Vec along = Vec(mesh.vertices[sides.to(side)]) - Vec(mesh.vertices[sides.from(side)]);
                        const double spent = dot(stepsAt(side).last() - stepsAt(next).first(), unit(along)) * width;
                        if (spent <= 0.98 * length(along) * 1.0001)
                            continue;
                        turned = true;
                        giveWay(fanAt(side), 0.98 * length(along) / spent);
                        if (fanAt(next) != fanAt(side))
                            giveWay(fanAt(next), 0.98 * length(along) / spent);
                    }
                }
                if (turned || hopeless.contains(region) || length(normal) == 0)
                    continue;
                const Vec u = unit(cross(normal, std::abs(normal.x) < 0.9 ? Vec(1, 0, 0) : Vec(0, 1, 0))), v = cross(normal, u);
                const Vec origin(mesh.vertices[mesh.faces[faces.first()][0]]);
                const auto sidesNow = [&](double by) {
                    QVector<MovedSide> all;
                    for (int f : faces) {
                        QVector<QPair<Vec, int>> points;
                        for (int i = 0; i < mesh.faces[f].size(); ++i)
                            for (const Vec &step : stepsAt({f, i}))
                                points.append({Vec(mesh.vertices[mesh.faces[f][i]]) + step * by - origin, fanAt({f, i})});
                        for (qsizetype i = 0; i < points.size(); ++i) {
                            const auto &[a, from] = points[i];
                            const auto &[b, to] = points[(i + 1) % points.size()];
                            all << MovedSide{dot(a, u), dot(a, v), dot(b, u), dot(b, v), from, to};
                        }
                    }
                    return all;
                };
                const QVector<MovedSide> now = sidesNow(width);
                const QSet<int> tangled = crossing(now);
                if (tangled.isEmpty())
                    continue;
                if (!crossing(sidesNow(0)).isEmpty()) {
                    hopeless.insert(region);
                    continue;
                }
                // Each by as much, once a round, so that a long side beside
                // many short ones doesn't do all the giving.
                QSet<int> theirs;
                for (int side : tangled)
                    theirs << now[side].from << now[side].to;
                for (int fan : std::as_const(theirs))
                    giveWay(fan, 0.93);
            }
            QSet<int> again;
            for (int fan : std::as_const(moved))
                for (int region : std::as_const(regionsOfFan[fan]))
                    again.insert(region);
            waiting = again.values();
            std::sort(waiting.begin(), waiting.end());
        }
        for (Fan &fan : fans) {
            for (Vec &step : fan.cornerStep)
                step = step * fan.reach;
            for (Vec &step : fan.slideStep)
                step = step * fan.reach;
            if (fan.reach < 0.999)
                cut.held.insert(fan.vertex, std::min(float(fan.reach), cut.held.value(fan.vertex, 1)));
        }
    } else {
        double most = width;
        for (int f : std::as_const(touched)) {
            for (int i = 0; i < mesh.faces[f].size(); ++i) {
                const Side side{f, i};
                const Vec along = Vec(mesh.vertices[sides.to(side)]) - Vec(mesh.vertices[sides.from(side)]);
                const double spent = dot(stepsAt(side).last() - stepsAt(sides.next(side)).first(), unit(along));
                if (spent > 0)
                    most = std::min(most, 0.98 * length(along) / spent);
            }
        }
        used = fitting(most, [&](double by) {
            for (int f : std::as_const(touched)) {
                QVector<Vec> points;
                for (int i = 0; i < mesh.faces[f].size(); ++i)
                    for (const Vec &step : stepsAt({f, i}))
                        points << Vec(mesh.vertices[mesh.faces[f][i]]) + step * by;
                if (normals[f].x == 0 && normals[f].y == 0 && normals[f].z == 0)
                    continue;
                if (!keepsItsShape(points, normals[f]))
                    return false;
            }
            return true;
        });
        if (!(used > 0))
            return failed("The faces beside these edges are too thin or bent to bevel.");
    }
    result.used = float(used);

    QSet<int> made;
    for (Fan &fan : fans) {
        const int n = int(fan.corners.size());
        const Vec vertex(mesh.vertices[fan.vertex]);
        fan.slideVertex.fill(-1, n + 1);
        fan.arcs.resize(n + 1);
        fan.instead.resize(n);
        const auto slideVertex = [&](int i) {
            if (fan.closed && i == n)
                i = 0;
            if (fan.slideVertex[i] < 0)
                fan.slideVertex[i] = newVertex(vertex + fan.slideStep[i] * used);
            return fan.slideVertex[i];
        };
        for (int i = 0; i < n; ++i) {
            const Fan::Kind left = fan.kinds[i], right = fan.kinds[i + 1];
            QVector<int> &points = fan.instead[i];
            if (left == Fan::Bevelled && right == Fan::Bevelled) {
                points << newVertex(vertex + fan.cornerStep[i] * used);
                continue;
            }
            if (left != Fan::Bevelled)
                points << (left == Fan::Slid ? slideVertex(i) : fan.vertex);
            if (right != Fan::Bevelled)
                points << (right == Fan::Slid ? slideVertex(i + 1) : fan.vertex);
        }

        // The bevelled edges in order, each once.
        QVector<int> ends;
        for (int i = fan.closed ? 0 : 1; i < n; ++i)
            if (fan.kinds[i] == Fan::Bevelled)
                ends << i;
        const int count = int(ends.size());
        const auto faceBefore = [&](int i) { return (i + n - 1) % n; };
        QHash<int, Vec> normalAt;
        for (int e = 0; e < count; ++e) {
            const int i = ends[e];
            const int a = fan.instead[faceBefore(i)].last(), b = fan.instead[i].first();
            // Two bevels that end in the same two points share the end.
            if (count == 2 && e == 1) {
                const QVector<int> &other = fan.arcs[ends[0]];
                if (other.first() == b && other.last() == a) {
                    fan.arcs[i] = reversed(other);
                    continue;
                }
            }
            const Vec from(result.mesh.vertices[a]), to(result.mesh.vertices[b]);
            // A quarter of an ellipse that leaves each face along it,
            // toward the edge as it was: at the vertex, or, where three or
            // more bevels meet, as far along the edge as they reach.
            Vec apex = vertex;
            if (count > 2)
                apex = apex + fan.ways[i] * std::max(0.0, dot((from + to) * 0.5 - vertex, fan.ways[i]));
            const Vec before = normals[fan.corners[faceBefore(i)].face], after = normals[fan.corners[i].face];
            QVector<int> &arc = fan.arcs[i];
            arc << a;
            for (int s = 1; s < segments; ++s) {
                const double angle = Pi / 2 * s / segments;
                if (a == b) {
                    arc << a;
                    continue;
                }
                arc << newVertex(apex + (from - apex) * (1 - std::sin(angle)) + (to - apex) * (1 - std::cos(angle)));
                normalAt.insert(arc.last(), unit(before * std::cos(angle) + after * std::sin(angle)));
            }
            arc << b;
            normalAt.insert(a, before);
            normalAt.insert(b, after);
        }
        // The corners the faces from one bevel to the next now have, which
        // the end of the bevels has to meet.
        const auto pointsAfter = [&](int e) {
            const int from = ends[e], to = ends[(e + 1) % count];
            QVector<int> points;
            int i = from;
            do {
                for (int point : std::as_const(fan.instead[i]))
                    if (points.isEmpty() || points.last() != point)
                        points << point;
                i = (i + 1) % n;
            } while (i != to);
            return points;
        };

        if (count == 1) {
            const QVector<int> &arc = fan.arcs[ends[0]], points = pointsAfter(0);
            if (points.size() > 2) {
                addFace(&result.mesh, reversed(points + arc), &made);
            } else if (fan.closed && arc.first() != arc.last()) {
                // One face is across from the bevel, and takes in its end.
                for (QVector<int> &corners : fan.instead)
                    if (corners == QVector<int>{arc.last(), arc.first()})
                        corners = reversed(arc);
            }
        } else if (count == 2) {
            const QVector<int> a = fan.arcs[ends[0]], b = reversed(fan.arcs[ends[1]]);
            for (int s = 0; s < segments; ++s)
                addFace(&result.mesh, {a[s + 1], a[s], b[s], b[s + 1]}, &made);
            for (int e = 0; e < 2; ++e)
                if (const QVector<int> points = pointsAfter(e); points.size() > 2)
                    addFace(&result.mesh, reversed(points), &made);
        } else {
            QVector<int> walk;
            for (int e = 0; e < count; ++e)
                walk << fan.arcs[ends[e]] << pointsAfter(e);
            walk.erase(std::unique(walk.begin(), walk.end()), walk.end());
            while (walk.size() > 1 && walk.first() == walk.last())
                walk.removeLast();
            Vec middle;
            for (const Side &corner : std::as_const(fan.corners))
                middle = middle + normals[corner.face];
            middle = unit(middle);
            normalAt.insert(fan.vertex, middle);
            const QVector<QVector<int>> loops = withoutRepeats(reversed(walk));
            for (const QVector<int> &loop : loops) {
                const int m = int(loop.size());
                if (segments == 1 || m < 5) {
                    addFace(&result.mesh, loop, &made);
                    continue;
                }
                // A rounded corner: rings of quads up to a point in the
                // middle, each on a curve that leaves the corner's rim and
                // reaches the middle square to the normals there, as a
                // ball's would.
                Vec centre;
                for (int point : loop)
                    centre = centre + Vec(result.mesh.vertices[point]) * (1.0 / m);
                double height = 0;
                for (int point : loop) {
                    Vec out = Vec(result.mesh.vertices[point]) - centre;
                    out = out - middle * dot(out, middle);
                    const Vec normal = normalAt.value(point, middle);
                    const double turn = std::atan2(dot(normal, unit(out)), dot(normal, middle));
                    height += length(out) * std::tan(std::clamp(turn, -1.4, 1.4) / 2) / m;
                    height += dot(Vec(result.mesh.vertices[point]) - centre, middle) / m;
                }
                // A corner that stands out all round, or goes in all round,
                // stays within the faces it joins. Where they meet at a sharp
                // angle the curves alone would rise above them.
                double out = 0, in = 0;
                for (int point : loop)
                    for (int other : loop) {
                        const double over = dot(Vec(result.mesh.vertices[other]) - Vec(result.mesh.vertices[point]), normalAt.value(point, middle));
                        out = std::max(out, over);
                        in = std::max(in, -over);
                    }
                const double hair = 1e-4 * double(ask.width);
                const double facing = out <= hair ? 1 : in <= hair ? -1 : 0;
                const auto within = [&](Vec at) {
                    for (int round = 0; facing != 0 && round < 8; ++round) {
                        bool moved = false;
                        for (int point : loop) {
                            const Vec normal = normalAt.value(point, middle) * facing;
                            const double over = dot(at - Vec(result.mesh.vertices[point]), normal);
                            if (over > hair)
                                at = at - normal * over, moved = true;
                        }
                        if (!moved)
                            break;
                    }
                    return at;
                };
                const Vec top = within(centre + middle * height);
                const int peak = newVertex(top);
                const int rings = std::max(1, segments / 2);
                QVector<int> outer = loop;
                for (int r = 1; r < rings; ++r) {
                    const double t = double(r) / rings;
                    QVector<int> inner;
                    for (int point : loop) {
                        const Vec from(result.mesh.vertices[point]);
                        const Vec normal = normalAt.value(point, middle);
                        const Vec near = (from * 2 + top) * (1.0 / 3) - normal * (dot(top - from, normal) / 3);
                        const Vec far = (from + top * 2) * (1.0 / 3) - middle * (dot(from - top, middle) / 3);
                        const double u = 1 - t;
                        inner << newVertex(within(from * (u * u * u) + near * (3 * u * u * t) + far * (3 * u * t * t) + top * (t * t * t)));
                    }
                    for (int j = 0; j < m; ++j)
                        addFace(&result.mesh, {outer[j], outer[(j + 1) % m], inner[(j + 1) % m], inner[j]}, &made);
                    outer = inner;
                }
                for (int j = 0; j < m; ++j)
                    addFace(&result.mesh, {outer[j], outer[(j + 1) % m], peak}, &made);
            }
        }
    }

    // The faces with their corners cut back, and the bevels between them.
    for (int f = 0; f < mesh.faces.size(); ++f) {
        if (!touched.contains(f))
            continue;
        QVector<int> face;
        for (int i = 0; i < mesh.faces[f].size(); ++i) {
            const auto [fan, place] = placeOf[sides.number({f, i})];
            if (fan < 0)
                face << mesh.faces[f][i];
            else
                face << fans[fan].instead[place];
        }
        result.mesh.faces[f] = face;
    }
    for (int f = 0; f < mesh.faces.size(); ++f) {
        for (int i = 0; i < mesh.faces[f].size(); ++i) {
            const Side side{f, i};
            if (!bevelled(side) || sides.from(side) > sides.to(side))
                continue;
            // Both ends run from one face's side to the other's, each seen
            // from its own vertex, so one is turned round to match.
            const auto arcAt = [&](const Side &corner) {
                const auto [fan, place] = placeOf[sides.number(corner)];
                const Fan &at = fans[fan];
                return at.arcs[at.closed ? (place + 1) % int(at.corners.size()) : place + 1];
            };
            const QVector<int> x = arcAt(side), y = reversed(arcAt(sides.across(side)));
            for (int s = 0; s < segments; ++s)
                addFace(&result.mesh, {y[s], x[s], x[s + 1], y[s + 1]}, &made);
        }
    }
    result.mesh = withoutUnusedVertices(result.mesh);
    result.faces = made;
    if (!isValidMesh(result.mesh) || (isClosedMesh(mesh) && !isClosedMesh(result.mesh)))
        return failed("These edges meet in a way that can't be bevelled together. Bevel fewer of them at a time.");
    cut.shape = result;
    return cut;
}

ShapeResult bevelEdges(const PolyMesh &mesh, const QSet<MeshEdge> &edges, float width, int segments) {
    BevelAsk ask;
    ask.mesh = withoutAttributes(mesh);
    for (const MeshEdge &edge : edges)
        ask.shares.insert(edge, 1);
    ask.width = width;
    ask.segments = segments;
    ShapeResult result = bevelCut(ask).shape;
    if (result.ok())
        carryByPlace({&mesh}, &result.mesh);
    return result;
}

// Loop cut.

static ShapeResult loopCutBare(const PolyMesh &mesh, const MeshEdge &edge, int cuts, float slide) {
    if (cuts < 1 || cuts > maxLoopCuts)
        return failed(QString("A loop cut makes 1 to %1 cuts, not %2.").arg(maxLoopCuts).arg(cuts));
    if (!std::isfinite(slide))
        return failed("A loop cut slides by a number from -1 to 1.");
    const Sides sides(mesh);
    const MeshEdge start = makeEdge(edge.a, edge.b);
    const QVector<Side> beside = sides.along(start);
    if (beside.isEmpty())
        return failed(QString("The mesh has no edge from vertex %1 to vertex %2.").arg(edge.a).arg(edge.b));

    ShapeResult result;
    result.mesh = mesh;
    result.used = std::clamp(slide, -0.98f, 0.98f);
    // The points cut into an edge, from the end that lines up with the
    // first edge's lower numbered one.
    struct Cut {
        int from = -1;
        QVector<int> points;
    };
    QHash<MeshEdge, Cut> cut;
    const auto cutEdge = [&](int from, int to) {
        Cut made;
        made.from = from;
        const Vec a(mesh.vertices[from]), b(mesh.vertices[to]);
        for (int i = 0; i < cuts; ++i) {
            made.points << int(result.mesh.vertices.size());
            result.mesh.vertices << (a + (b - a) * ((i + 1 + double(result.used)) / (cuts + 1))).point();
        }
        cut.insert(makeEdge(from, to), made);
    };
    const auto pointsFrom = [&](int from, int to) {
        const Cut made = cut.value(makeEdge(from, to));
        return made.from == from ? made.points : reversed(made.points);
    };

    cutEdge(start.a, start.b);
    // Each quad of the ring, and the corner its first cut side leaves.
    QHash<int, int> ring;
    for (const Side &first : beside) {
        Side side = first;
        // Where three faces share an edge the ring has no one way on.
        while (side.exists() && beside.size() <= 2 && mesh.faces[side.face].size() == 4 && !ring.contains(side.face)) {
            ring.insert(side.face, side.corner);
            const Side opposite = sides.next(sides.next(side));
            const int from = sides.from(side), to = sides.to(side);
            // The far edge starts at the corner beside this one's start.
            const bool forward = cut.value(makeEdge(from, to)).from == from;
            const MeshEdge far = makeEdge(sides.from(opposite), sides.to(opposite));
            if (cut.contains(far))
                break;
            if (forward)
                cutEdge(sides.to(opposite), sides.from(opposite));
            else
                cutEdge(sides.from(opposite), sides.to(opposite));
            side = sides.across(opposite);
        }
    }
    if (ring.isEmpty())
        return failed("A loop cut needs a quad beside the edge, and this one has none.");

    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        if (!ring.contains(f)) {
            QVector<int> kept;
            for (qsizetype i = 0; i < face.size(); ++i)
                kept << face[i] << pointsFrom(face[i], face[(i + 1) % face.size()]);
            result.mesh.faces[f] = kept;
            continue;
        }
        const int i = ring[f];
        const int a = face[i], b = face[(i + 1) % 4], c = face[(i + 2) % 4], d = face[(i + 3) % 4];
        const QVector<int> near = pointsFrom(a, b), far = pointsFrom(d, c);
        // A ring that crosses itself leaves points in the sides it didn't
        // cut across, for the strip along each to take in.
        result.mesh.faces[f] = QVector<int>{a, near.first(), far.first(), d} + pointsFrom(d, a);
        for (int s = 0; s + 1 < cuts; ++s)
            result.mesh.faces << QVector<int>{near[s], near[s + 1], far[s + 1], far[s]};
        result.mesh.faces << QVector<int>{near.last(), b} + pointsFrom(b, c) + QVector<int>{c, far.last()};
        for (int s = 0; s < cuts; ++s)
            result.edges.insert(makeEdge(near[s], far[s]));
    }
    return result;
}

ShapeResult loopCut(const PolyMesh &mesh, const MeshEdge &edge, int cuts, float slide) {
    ShapeResult result = loopCutBare(withoutAttributes(mesh), edge, cuts, slide);
    if (result.ok())
        carryByPlace({&mesh}, &result.mesh);
    return result;
}

// Flat regions.

namespace {

int signOf(qint64 value) { return value > 0 ? 1 : value < 0 ? -1 : 0; }

// Points given as numbers with a fraction, on a grid fine enough to be all
// a float can say, so that which side of a line one lies is exact.
class GridPoints {
public:
    explicit GridPoints(const QVector<QVector<QPointF>> &loops) {
        double extent = 0;
        for (const QVector<QPointF> &loop : loops)
            for (const QPointF &point : loop)
                extent = std::max({extent, std::abs(point.x()), std::abs(point.y())});
        // The products below stay within 64 bits.
        m_scale = extent > 0 ? std::ldexp(1.0, 27 - std::ilogb(extent) - 1) : 1;
        for (const QVector<QPointF> &loop : loops) {
            QVector<int> numbers;
            for (const QPointF &point : loop) {
                const qint64 x = std::llround(point.x() * m_scale), y = std::llround(point.y() * m_scale);
                if (!numbers.isEmpty() && same(numbers.last(), x, y))
                    continue;
                numbers << int(m_x.size());
                m_x << x, m_y << y;
                m_points << point;
            }
            m_loops << numbers;
        }
    }
    // The loops, by number, with points that repeat side by side taken once.
    const QVector<QVector<int>> &loops() const { return m_loops; }
    // Whether a loop ends on the point it began with; and that point dropped.
    bool comesRound(int loop) const {
        const QVector<int> &l = m_loops[loop];
        return l.size() > 1 && same(l.last(), m_x[l.first()], m_y[l.first()]);
    }
    void dropLast(int loop) { m_loops[loop].removeLast(); }
    QPointF point(int i) const { return m_points[i]; }
    bool onAxis(int i) const { return m_x[i] == 0; }
    qint64 y(int i) const { return m_y[i]; }
    int add(const QPointF &point) {
        m_x << std::llround(point.x() * m_scale), m_y << std::llround(point.y() * m_scale);
        m_points << point;
        return int(m_points.size() - 1);
    }

    int turn(int a, int b, int c) const {
        return signOf((m_x[b] - m_x[a]) * (m_y[c] - m_y[a]) - (m_y[b] - m_y[a]) * (m_x[c] - m_x[a]));
    }
    double distance(int a, int b) const { return std::hypot(double(m_x[a] - m_x[b]), double(m_y[a] - m_y[b])); }
    double area(const QVector<int> &loop) const {
        double sum = 0;
        for (qsizetype i = 1; i + 1 < loop.size(); ++i)
            sum += double(m_x[loop[i]] - m_x[loop[0]]) * double(m_y[loop[i + 1]] - m_y[loop[0]])
                 - double(m_y[loop[i]] - m_y[loop[0]]) * double(m_x[loop[i + 1]] - m_x[loop[0]]);
        return sum;
    }
    // Whether c, on the line through a and b, is between them or at one.
    bool within(int a, int b, int c) const {
        return std::min(m_x[a], m_x[b]) <= m_x[c] && m_x[c] <= std::max(m_x[a], m_x[b])
            && std::min(m_y[a], m_y[b]) <= m_y[c] && m_y[c] <= std::max(m_y[a], m_y[b]);
    }
    bool meet(int a, int b, int c, int d) const {
        const int t1 = turn(a, b, c), t2 = turn(a, b, d), t3 = turn(c, d, a), t4 = turn(c, d, b);
        if (t1 * t2 < 0 && t3 * t4 < 0)
            return true;
        return (t1 == 0 && within(a, b, c)) || (t2 == 0 && within(a, b, d)) || (t3 == 0 && within(c, d, a))
            || (t4 == 0 && within(c, d, b));
    }
    // Whether no two sides of these loops touch, but for each side and the
    // next at the point between them.
    bool separate(const QVector<QVector<int>> &loops) const {
        struct Line {
            int a, b;
            qsizetype loop, place, count;
        };
        QVector<Line> lines;
        for (qsizetype l = 0; l < loops.size(); ++l)
            for (qsizetype i = 0; i < loops[l].size(); ++i)
                lines << Line{loops[l][i], loops[l][(i + 1) % loops[l].size()], l, i, loops[l].size()};
        for (qsizetype i = 0; i < lines.size(); ++i) {
            for (qsizetype j = i + 1; j < lines.size(); ++j) {
                const Line &p = lines[i], &q = lines[j];
                const bool after = p.loop == q.loop && q.place == p.place + 1;
                const bool before = p.loop == q.loop && p.place == 0 && q.place == q.count - 1;
                if (after || before) {
                    // Next to each other: only folding back is wrong.
                    const int a = after ? p.a : q.a, b = after ? p.b : q.b, c = after ? q.b : p.b;
                    if (turn(a, b, c) == 0 && !within(a, c, b))
                        return false;
                } else if (meet(p.a, p.b, q.a, q.b)) {
                    return false;
                }
            }
        }
        return true;
    }
    // Whether a point that is on no side of the loop is inside it.
    bool inside(int point, const QVector<int> &loop) const {
        bool in = false;
        for (qsizetype i = 0; i < loop.size(); ++i) {
            int a = loop[i], b = loop[(i + 1) % loop.size()];
            if ((m_y[a] > m_y[point]) == (m_y[b] > m_y[point]))
                continue;
            if (m_y[a] > m_y[b])
                std::swap(a, b);
            in ^= turn(a, b, point) > 0;
        }
        return in;
    }

private:
    bool same(int i, qint64 x, qint64 y) const { return m_x[i] == x && m_y[i] == y; }
    double m_scale = 1;
    QVector<qint64> m_x, m_y;
    QVector<QPointF> m_points;
    QVector<QVector<int>> m_loops;
};

bool allFinite(const QVector<QPointF> &points) {
    return std::all_of(points.cbegin(), points.cend(),
                       [](const QPointF &p) { return std::isfinite(p.x()) && std::isfinite(p.y()); });
}

// The holes joined to the outline by cuts there and back, one walk round
// the whole region, or empty when a hole can't be reached. The walk passes
// a cut's ends twice.
QVector<int> singleWalk(const QVector<QVector<int>> &loops, const PointTurn &turn, const PointDistance &distance) {
    if (loops.isEmpty())
        return {};
    QVector<int> walk = loops[0];
    if (loops.size() == 1)
        return walk;
    QVector<QPair<int, int>> lines;
    for (const QVector<int> &loop : loops)
        for (qsizetype i = 0; i < loop.size(); ++i)
            lines.append({loop[i], loop[(i + 1) % loop.size()]});

    // Whether w lies strictly between the walk's sides at v, on its inside.
    const auto opensOn = [&](int before, int v, int after, int w) {
        const int bend = turn(before, v, after), a = turn(before, v, w), b = turn(v, after, w);
        if (bend > 0)
            return a > 0 && b > 0;
        return bend < 0 ? a > 0 || b > 0 : a > 0;
    };
    // Whether b lies between a and c, all three being on one line.
    const auto between = [&](int a, int b, int c) {
        const double whole = distance(a, c);
        return distance(a, b) < whole && distance(b, c) < whole;
    };
    const auto clear = [&](int p, int q) {
        for (const auto &[r, s] : std::as_const(lines)) {
            if (r == p || r == q || s == p || s == q) {
                const int end = r == p || r == q ? r : s, other = end == r ? s : r, far = end == p ? q : p;
                if (other == far)
                    return false;
                if (turn(p, q, other) == 0 && (between(end, other, far) || between(end, far, other)))
                    return false;
                continue;
            }
            const int t1 = turn(p, q, r), t2 = turn(p, q, s);
            if (t1 == 0 && t2 == 0) {
                if (between(p, r, q) || between(p, s, q))
                    return false;
                continue;
            }
            if (t1 * t2 <= 0 && turn(r, s, p) * turn(r, s, q) <= 0)
                return false;
        }
        return true;
    };

    struct Hole {
        QVector<int> loop;
        double nearest = 0;
        int from = -1, to = -1;
    };
    QVector<Hole> holes;
    for (qsizetype i = 1; i < loops.size(); ++i)
        holes << Hole{loops[i], std::numeric_limits<double>::max(), -1, -1};
    QVector<int> reached = loops[0];
    const auto measure = [&](const QVector<int> &fresh) {
        for (Hole &hole : holes)
            for (int p : std::as_const(hole.loop))
                for (int q : fresh)
                    if (const double d = distance(p, q); d < hole.nearest)
                        hole.nearest = d, hole.from = p, hole.to = q;
    };
    measure(reached);
    while (!holes.isEmpty()) {
        std::sort(holes.begin(), holes.end(), [](const Hole &a, const Hole &b) { return a.nearest < b.nearest; });
        bool joined = false;
        for (qsizetype h = 0; h < holes.size() && !joined; ++h) {
            const Hole hole = holes[h];
            const auto join = [&](int p, int q) {
                const qsizetype start = hole.loop.indexOf(p);
                QVector<int> round = hole.loop.mid(start) + hole.loop.mid(0, start);
                const qsizetype n = walk.size();
                for (qsizetype i = 0; i < n; ++i) {
                    if (walk[i] != q || !opensOn(walk[(i + n - 1) % n], q, walk[(i + 1) % n], p == q ? round[1] : p))
                        continue;
                    // Touching already, the hole is walked from the point
                    // both have; else from the far end of a cut.
                    round << p;
                    if (p == q)
                        round.removeFirst();
                    else
                        round << q;
                    walk = walk.mid(0, i + 1) + round + walk.mid(i + 1);
                    if (p != q)
                        lines.append({p, q});
                    return true;
                }
                return false;
            };
            int shared = -1;
            for (int p : hole.loop)
                if (reached.contains(p))
                    shared = p;
            if (shared >= 0) {
                joined = join(shared, shared);
            } else if (clear(hole.from, hole.to)) {
                joined = join(hole.from, hole.to);
            }
            if (!joined && shared < 0) {
                struct Pair {
                    double distance;
                    int p, q;
                };
                QVector<Pair> pairs;
                for (int p : hole.loop)
                    for (int q : std::as_const(reached))
                        pairs << Pair{distance(p, q), p, q};
                std::sort(pairs.begin(), pairs.end(), [](const Pair &a, const Pair &b) { return a.distance < b.distance; });
                for (const Pair &pair : std::as_const(pairs)) {
                    if (clear(pair.p, pair.q) && join(pair.p, pair.q)) {
                        joined = true;
                        break;
                    }
                }
            }
            if (joined) {
                holes.removeAt(h);
                reached += hole.loop;
                measure(hole.loop);
            }
        }
        if (!joined)
            return {};
    }
    return walk;
}

} // namespace

QVector<QVector<int>> trianglesWithin(const QVector<QVector<int>> &loops, const PointTurn &turn,
                                      const PointDistance &distance) {
    const QVector<int> walk = singleWalk(loops, turn, distance);
    const int n = int(walk.size());
    if (n < 3)
        return {};
    // Ears cut off one at a time, that with the shortest cut first. A corner
    // is one when it is convex and no other point is in its triangle or on
    // its sides, so no sliver is ever left with nowhere to go.
    QVector<int> before(n), after(n);
    QVector<char> gone(n, 0), ear(n, 0);
    for (int i = 0; i < n; ++i)
        before[i] = (i + n - 1) % n, after[i] = (i + 1) % n;
    const auto isEar = [&](int i) {
        const int a = walk[before[i]], b = walk[i], c = walk[after[i]];
        if (a == c || turn(a, b, c) <= 0)
            return false;
        for (int j = after[after[i]]; j != before[i]; j = after[j]) {
            const int q = walk[j];
            if (q != a && q != b && q != c && turn(a, b, q) >= 0 && turn(b, c, q) >= 0 && turn(c, a, q) >= 0)
                return false;
        }
        return true;
    };
    for (int i = 0; i < n; ++i)
        ear[i] = isEar(i);
    QVector<QVector<int>> triangles;
    int left = n;
    while (left > 3) {
        int best = -1;
        for (int round = 0; round < 2 && best < 0; ++round) {
            double shortest = 0;
            for (int i = 0; i < n; ++i) {
                if (gone[i])
                    continue;
                // Cutting one ear can free another further off.
                if (round == 1)
                    ear[i] = isEar(i);
                if (!ear[i])
                    continue;
                const double cut = distance(walk[before[i]], walk[after[i]]);
                if (best < 0 || cut < shortest)
                    best = i, shortest = cut;
            }
        }
        if (best < 0)
            return {};
        const int a = before[best], c = after[best];
        triangles << QVector<int>{walk[a], walk[best], walk[c]};
        gone[best] = 1;
        after[a] = c, before[c] = a;
        --left;
        ear[a] = isEar(a);
        ear[c] = isEar(c);
    }
    int last = 0;
    while (gone[last])
        ++last;
    const QVector<int> rest{walk[last], walk[after[last]], walk[before[last]]};
    if (rest[0] == rest[1] || rest[1] == rest[2] || rest[2] == rest[0] || turn(rest[0], rest[1], rest[2]) <= 0)
        return {};
    triangles << rest;
    return triangles;
}

QVector<QVector<int>> polygonsWithin(const QVector<QVector<int>> &loops, const PointTurn &turn,
                                     const PointDistance &distance) {
    if (loops.size() == 1)
        return loops;
    QVector<QVector<int>> pieces = trianglesWithin(loops, turn, distance);
    QHash<QPair<int, int>, int> pieceAt;
    for (int i = 0; i < pieces.size(); ++i)
        for (int c = 0; c < 3; ++c)
            pieceAt.insert({pieces[i][c], pieces[i][(c + 1) % 3]}, i);
    // The longest cuts go first, which leaves short ones across the narrow
    // places between holes. One goes when the two sides of it have no point
    // in common but its ends: joined over a second they would close a ring.
    QVector<QPair<int, int>> cuts;
    for (auto it = pieceAt.cbegin(); it != pieceAt.cend(); ++it)
        if (it.key().first < it.key().second && pieceAt.contains({it.key().second, it.key().first}))
            cuts << it.key();
    std::sort(cuts.begin(), cuts.end(), [&](const QPair<int, int> &a, const QPair<int, int> &b) {
        const double x = distance(a.first, a.second), y = distance(b.first, b.second);
        return x != y ? x > y : a < b;
    });
    Groups joined(pieces.size());
    for (const auto &[a, b] : std::as_const(cuts)) {
        const int p = joined.of(pieceAt.value({a, b})), q = joined.of(pieceAt.value({b, a}));
        if (p == q)
            continue;
        const QSet<int> points(pieces[p].cbegin(), pieces[p].cend());
        int common = 0;
        for (int point : std::as_const(pieces[q]))
            common += points.contains(point);
        if (common != 2)
            continue;
        // p runs a to b, so it is walked from b round to a, and then q,
        // which runs b to a, from a round to b, each end once.
        const qsizetype startP = pieces[p].indexOf(b), startQ = pieces[q].indexOf(a);
        const QVector<int> walkQ = pieces[q].mid(startQ) + pieces[q].mid(0, startQ);
        pieces[q] = pieces[p].mid(startP) + pieces[p].mid(0, startP) + walkQ.mid(1, walkQ.size() - 2);
        pieces[p].clear();
        joined.join(p, q);
    }
    pieces.removeIf([](const QVector<int> &piece) { return piece.isEmpty(); });
    return pieces;
}

// Solids from points.

namespace {

// The profile and, back along it, the same drawn `thickness` further in: the
// outline of a wall, ending where it begins. Empty with *error set when it
// can't be that thick.
QVector<QPointF> wallOutline(const QVector<QPointF> &profile, double thickness, QString *error) {
    QVector<QPointF> line;
    for (const QPointF &point : profile)
        if (line.isEmpty() || line.last() != point)
            line << point;
    if (line.size() < 2) {
        *error = "A lathe's profile needs at least two points at different places.";
        return {};
    }
    if (line.first() == line.last()) {
        *error = "A lathe's thickness is for an open profile, and this one comes round to where it began.";
        return {};
    }
    // The side the solid would be on, from the area between the line and the
    // axis; its sign says which way round the line goes.
    double area = 0;
    for (qsizetype i = 0; i + 1 < line.size(); ++i)
        area += (line[i].x() + line[i + 1].x()) * (line[i + 1].y() - line[i].y());
    const double side = area < 0 ? -1 : 1;
    const auto along = [&](qsizetype i) {
        const QPointF way = line[i + 1] - line[i];
        return way / std::hypot(way.x(), way.y());
    };
    const auto inward = [&](const QPointF &way) { return QPointF(-way.y(), way.x()) * side; };
    QVector<QPointF> outline = line;
    for (qsizetype i = line.size() - 1; i >= 0; --i) {
        const QPointF before = along(std::max<qsizetype>(0, i - 1)), after = along(std::min(i, line.size() - 2));
        const QPointF a = inward(before), b = inward(after);
        // As thick on both sides of a corner; a very sharp one is cut short.
        const double lean = std::max(0.2, 1 + a.x() * b.x() + a.y() * b.y());
        QPointF place = line[i] + (a + b) * (thickness / lean);
        if (line[i].x() == 0 && (i == 0 || i == line.size() - 1)) {
            // An end on the axis stays there, along the line it is on.
            const QPointF way = i == 0 ? after : before;
            if (std::abs(way.x()) > 1e-9)
                place -= way * (place.x() / way.x());
            place.setX(0);
        }
        if (place.x() < 0) {
            *error = QString("A lathe's wall of %1 is too thick at height %2, where the profile is %3 from the axis.")
                         .arg(thickness).arg(line[i].y()).arg(line[i].x());
            return {};
        }
        outline << place;
    }
    outline << line.first();
    return outline;
}

} // namespace

QVector<QPointF> closedEnds(const QVector<QPointF> &profile) {
    QVector<QPointF> ends;
    if (profile.size() < 2 || (profile.first() == profile.last() && profile.size() > 3))
        return ends;
    for (const QPointF &end : {profile.first(), profile.last()})
        if (end.x() > 0)
            ends << end;
    return ends;
}

ShapeResult lathe(const QVector<QPointF> &profile, int segments, float degrees, float thickness) {
    if (thickness > 0 && std::isfinite(thickness) && allFinite(profile)
        && std::all_of(profile.begin(), profile.end(), [](const QPointF &point) { return point.x() >= 0; })) {
        QString why;
        const QVector<QPointF> wall = wallOutline(profile, thickness, &why);
        if (wall.isEmpty())
            return failed(why);
        ShapeResult result = lathe(wall, segments, degrees);
        if (!result.ok())
            result.error = QString("A lathe's wall of %1 crosses itself: the profile bends or doubles back too sharply for one so thick.").arg(thickness);
        return result;
    }
    if (segments < 3 || segments > maxLatheSegments)
        return failed(QString("A lathe turns in 3 to %1 segments, not %2.").arg(maxLatheSegments).arg(segments));
    if (!(degrees > 0) || !std::isfinite(degrees) || degrees > 360.001f)
        return failed("A lathe turns by more than 0 and at most 360 degrees.");
    if (!allFinite(profile))
        return failed("A lathe's profile has a point that isn't two numbers.");
    for (const QPointF &point : profile)
        if (point.x() < 0)
            return failed("A lathe's profile has a point left of the axis: a radius can't be below 0.");
    const bool whole = degrees > 359.999f;

    GridPoints grid({profile});
    if (grid.comesRound(0) && grid.loops()[0].size() > 3)
        grid.dropLast(0);
    else if (grid.loops()[0].size() >= 2) {
        // The ends go straight across to the axis; down it there is nothing
        // to draw.
        const QVector<int> &loop = grid.loops()[0];
        const QPointF first = grid.point(loop.first()), last = grid.point(loop.last());
        QVector<QPointF> closed = profile;
        if (!grid.onAxis(loop.first()))
            closed.prepend({0, first.y()});
        if (!grid.onAxis(loop.last()))
            closed.append({0, last.y()});
        grid = GridPoints({closed});
        if (grid.comesRound(0))
            grid.dropLast(0);
    }
    QVector<int> loop = grid.loops()[0];
    if (loop.size() < 3)
        return failed("A lathe's profile needs at least two points at different places, not both on the axis.");
    if (const qint64 points = qint64(loop.size()) * segments; points > maxMadePoints)
        return tooLarge(QString("A lathe of %1 points and %2 segments would have %3 points, and can have %4: give fewer of either.")
                          .arg(loop.size()).arg(segments).arg(points).arg(maxMadePoints));
    const double area = grid.area(loop);
    if (area == 0)
        return failed("A lathe's profile holds no room between itself and the axis.");
    if (area < 0)
        loop = reversed(loop);

    // Where the profile touches the axis part way, the solid narrows to a
    // point: the stretch of axis beside it is broken there too, and each
    // part is turned on its own.
    QHash<qint64, int> onAxis;
    for (int &i : loop)
        if (grid.onAxis(i))
            i = *onAxis.insert(grid.y(i), onAxis.value(grid.y(i), i));
    QVector<int> walk;
    for (qsizetype i = 0; i < loop.size(); ++i) {
        const int a = loop[i], b = loop[(i + 1) % loop.size()];
        walk << a;
        if (!grid.onAxis(a) || !grid.onAxis(b))
            continue;
        QVector<int> passed;
        for (int c : std::as_const(onAxis))
            if (c != a && c != b && grid.within(a, b, c))
                passed << c;
        std::sort(passed.begin(), passed.end(), [&](int x, int y) {
            return grid.y(a) < grid.y(b) ? grid.y(x) < grid.y(y) : grid.y(x) > grid.y(y);
        });
        walk << passed;
    }
    QVector<QVector<int>> parts;
    for (const QVector<int> &part : withoutRepeats(walk))
        if (part.size() > 2)
            parts << part;
    // Each part on its own: touching another only at a shared point on the
    // axis is all right, and crossing it isn't.
    for (qsizetype p = 0; p < parts.size(); ++p) {
        bool fine = grid.area(parts[p]) > 0 && grid.separate({parts[p]});
        for (qsizetype q = 0; q < p && fine; ++q)
            for (qsizetype i = 0; i < parts[p].size() && fine; ++i)
                for (qsizetype j = 0; j < parts[q].size() && fine; ++j) {
                    const int a = parts[p][i], b = parts[p][(i + 1) % parts[p].size()];
                    const int c = parts[q][j], d = parts[q][(j + 1) % parts[q].size()];
                    fine = a == c || a == d || b == c || b == d || !grid.meet(a, b, c, d);
                }
        if (!fine)
            return failed("A lathe's profile crosses or touches itself.");
    }

    ShapeResult result;
    const int rings = whole ? segments : segments + 1;
    for (const QVector<int> &part : std::as_const(parts)) {
        QHash<int, QVector<int>> turned;
        for (int i : part) {
            const QPointF point = grid.point(i);
            QVector<int> &places = turned[i];
            for (int s = 0; s < rings; ++s) {
                if (s == 0 || !grid.onAxis(i)) {
                    const double angle = (whole ? 360.0 : double(degrees)) * s / segments * Pi / 180;
                    const double radius = grid.onAxis(i) ? 0 : point.x();
                    result.mesh.vertices << Vec(radius * std::cos(angle), point.y(), radius * std::sin(angle)).point();
                }
                places << int(result.mesh.vertices.size() - 1);
            }
        }
        for (qsizetype i = 0; i < part.size(); ++i) {
            const int a = part[i], b = part[(i + 1) % part.size()];
            const QVector<int> &from = turned[a], &to = turned[b];
            if (grid.onAxis(a) && grid.onAxis(b))
                continue;
            if ((grid.onAxis(a) || grid.onAxis(b)) && grid.y(a) == grid.y(b)) {
                // Flat across to the axis: one face, not a fan of them.
                QVector<int> disc = grid.onAxis(a) ? to : reversed(from);
                if (!whole)
                    disc << (grid.onAxis(a) ? from.first() : to.first());
                addFace(&result.mesh, disc);
                continue;
            }
            for (int s = 0; s < segments; ++s) {
                const int next = (s + 1) % rings;
                addFace(&result.mesh, {from[s], to[s], to[next], from[next]});
            }
        }
        if (!whole) {
            QVector<int> start, end;
            for (int i : part)
                start << turned[i].first(), end << turned[i].last();
            addFace(&result.mesh, reversed(start));
            addFace(&result.mesh, end);
        }
    }
    result.mesh = withoutUnusedVertices(result.mesh);
    for (int f = 0; f < result.mesh.faces.size(); ++f)
        result.faces.insert(f);
    return result;
}

ShapeResult extrudeProfile(const QVector<QPointF> &outline, const QVector<QVector<QPointF>> &holes, float depth) {
    if (!(depth > 0) || !std::isfinite(depth))
        return failed("An outline needs a depth above 0.");
    const auto name = [](qsizetype loop) { return loop == 0 ? QString("The outline") : QString("Hole %1").arg(loop); };
    const QVector<QVector<QPointF>> given = QVector<QVector<QPointF>>{outline} + holes;
    for (qsizetype l = 0; l < given.size(); ++l)
        if (!allFinite(given[l]))
            return failed(name(l) + " has a point that isn't two numbers.");
    GridPoints grid(given);
    for (int l = 0; l < given.size(); ++l)
        if (grid.comesRound(l))
            grid.dropLast(l);
    QVector<QVector<int>> loops = grid.loops();
    for (qsizetype l = 0; l < loops.size(); ++l) {
        if (loops[l].size() < 3)
            return failed(name(l) + " needs at least three points at different places.");
        if (!grid.separate({loops[l]}) || grid.area(loops[l]) == 0)
            return failed(name(l) + " crosses or touches itself.");
        if ((grid.area(loops[l]) > 0) != (l == 0))
            loops[l] = reversed(loops[l]);
    }
    for (qsizetype l = 1; l < loops.size(); ++l) {
        for (qsizetype m = 0; m < l; ++m) {
            // Each loop is fine alone, so together they are unless two meet.
            if (!grid.separate({loops[m], loops[l]}))
                return failed(QString("%1 crosses or touches %2.").arg(name(l), name(m).replace(0, 1, m == 0 ? "t" : "h")));
            if (m == 0 && !grid.inside(loops[l][0], loops[0]))
                return failed(name(l) + " is outside the outline.");
            if (m > 0 && (grid.inside(loops[l][0], loops[m]) || grid.inside(loops[m][0], loops[l])))
                return failed(QString("Hole %1 and hole %2 are one inside the other.").arg(m).arg(l));
        }
    }
    const QVector<QVector<int>> fronts =
        polygonsWithin(loops, [&](int a, int b, int c) { return grid.turn(a, b, c); },
                       [&](int a, int b) { return grid.distance(a, b); });
    if (fronts.isEmpty())
        return failed("The outline couldn't be filled in around its holes.");

    ShapeResult result;
    QHash<int, int> front;
    for (const QVector<int> &loop : std::as_const(loops)) {
        for (int i : loop) {
            const QPointF point = grid.point(i);
            front.insert(i, int(result.mesh.vertices.size()));
            result.mesh.vertices << QVector3D(float(point.x()), float(point.y()), depth / 2)
                                 << QVector3D(float(point.x()), float(point.y()), -depth / 2);
        }
    }
    // A point's back is the vertex after its front.
    for (const QVector<int> &piece : fronts) {
        QVector<int> face, back;
        for (int i : piece)
            face << front[i], back << front[i] + 1;
        result.faces.insert(int(result.mesh.faces.size()));
        result.mesh.faces << face << reversed(back);
    }
    for (const QVector<int> &loop : std::as_const(loops)) {
        for (qsizetype i = 0; i < loop.size(); ++i) {
            const int a = front[loop[i]], b = front[loop[(i + 1) % loop.size()]];
            result.mesh.faces << QVector<int>{a + 1, b + 1, b, a};
        }
    }
    return result;
}

ShapeResult sweep(const QVector<QPointF> &profile, const QVector<QVector3D> &path, bool closed, float twist,
                  const QVector<float> &scales) {
    SweepOptions options;
    options.closed = closed;
    options.twist = twist;
    options.scales = scales;
    return sweep(profile, path, options);
}

ShapeResult sweep(const QVector<QPointF> &profile, const QVector<QVector3D> &path, const SweepOptions &options) {
    const bool closed = options.closed;
    const float twist = options.twist;
    const QVector<float> &scales = options.scales, &tilts = options.tilts;
    const auto folds = [&](const QString &where) {
        if (options.folds && options.folds->isEmpty())
            *options.folds = where;
        return options.folds != nullptr;
    };
    if (!allFinite(profile))
        return failed("The profile has a point that isn't two numbers.");
    if (!std::isfinite(twist))
        return failed("The twist isn't a number.");
    for (const QVector3D &p : path)
        if (!std::isfinite(p.x()) || !std::isfinite(p.y()) || !std::isfinite(p.z()))
            return failed("The path has a point that isn't three numbers.");
    GridPoints grid({profile});
    if (grid.comesRound(0))
        grid.dropLast(0);
    QVector<int> outline = grid.loops()[0];
    if (outline.size() < 3)
        return failed("The profile needs at least three points at different places.");
    if (!grid.separate({outline}) || grid.area(outline) == 0)
        return failed("The profile crosses or touches itself.");
    if (grid.area(outline) < 0)
        outline = reversed(outline);
    if (closed && std::abs(std::remainder(double(twist), 360.0)) > 1e-3)
        return failed("A closed path can only twist by whole turns, a multiple of 360 degrees, or its ends wouldn't meet.");
    // One for each point is that even when there are only two points.
    const bool perPoint = scales.size() > 2 || (!scales.isEmpty() && tilts.size() == scales.size());
    if (!tilts.isEmpty() && tilts.size() != path.size())
        return failed("A path needs a tilt for each of its points, or none.");
    if (perPoint && scales.size() != path.size())
        return failed(QString("The path has %1 points and %2 scales: give none, one, two (start and end) or one each.")
                          .arg(path.size())
                          .arg(scales.size()));
    if (closed && scales.size() == 2 && scales[0] != scales[1])
        return failed("A closed path starts where it ends, so it has no start and end scale of its own.");
    for (float scale : scales)
        if (!(scale >= 0) || !std::isfinite(scale))
            return failed("A scale along the path can't be below 0.");

    // The path, with points in the same place taken once.
    struct Stop {
        Vec at;
        double along = 0; // How far from the start.
        double scale = 1;
        int point = 0;    // Its number in the path given, for messages.
        double tilt = 0;
    };
    double extent = 0;
    for (const QVector3D &p : path)
        extent = std::max(extent, length(Vec(p) - Vec(path.first())));
    QVector<Stop> stops;
    for (int i = 0; i < path.size(); ++i) {
        const Vec at(path[i]);
        if (stops.isEmpty() || length(at - stops.last().at) > 1e-6 * extent)
            stops << Stop{at, 0, perPoint ? double(scales[i]) : 1, i + 1, tilts.isEmpty() ? 0 : double(tilts[i])};
    }
    if (closed && stops.size() > 1 && length(stops.first().at - stops.last().at) <= 1e-6 * extent)
        stops.removeLast();
    if (stops.size() < (closed ? 3 : 2))
        return failed(closed ? QString("A closed path needs at least three points at different places.")
                             : QString("A path needs at least two points at different places."));
    if (closed) {
        stops << stops.first();
        stops.last().point = int(path.size());
    }
    for (qsizetype i = 1; i < stops.size(); ++i)
        stops[i].along = stops[i - 1].along + length(stops[i].at - stops[i - 1].at);
    const double whole = stops.last().along;
    if (!perPoint && !scales.isEmpty())
        for (Stop &stop : stops)
            stop.scale = scales.first() + (double(scales.last()) - scales.first()) * stop.along / whole;
    // A twist needs places to turn at: the straight parts are cut so none
    // turns more than an eighth of a right angle or so. A corner's mitre
    // reaches some way along the parts it joins, and there are no cuts there.
    if (twist != 0) {
        double radius = 0;
        for (int p : std::as_const(outline))
            radius = std::max(radius, std::hypot(grid.point(p).x(), grid.point(p).y()));
        const auto mitre = [&](qsizetype i) {
            const qsizetype last = stops.size() - 1;
            if (!closed && (i == 0 || i == last))
                return 0.0;
            const Vec in = unit(stops[i].at - stops[i == 0 ? last - 1 : i - 1].at);
            const Vec out = unit(stops[i == last ? 1 : i + 1].at - stops[i].at);
            return 1.05 * radius * stops[i].scale * length(cross(in, out)) / std::max(1e-6, 1 + dot(in, out));
        };
        QVector<Stop> cut{stops.first()};
        for (qsizetype i = 1; i < stops.size(); ++i) {
            const double from = mitre(i - 1), to = stops[i].along - stops[i - 1].along - mitre(i);
            const Stop &a = stops[i - 1], &b = stops[i];
            const int pieces = std::clamp(int(std::ceil(std::abs(twist) * (b.along - a.along) / whole / 11.25 - 1e-6)), 1, 4096);
            for (int p = 1; p < pieces; ++p) {
                const double t = double(p) / pieces, along = (b.along - a.along) * t;
                if (along <= from || along >= to)
                    continue;
                cut << Stop{a.at + (b.at - a.at) * t, a.along + (b.along - a.along) * t, a.scale + (b.scale - a.scale) * t, a.point,
                            a.tilt + (b.tilt - a.tilt) * t};
            }
            cut << b;
        }
        stops = cut;
    }
    if (const qint64 points = qint64(stops.size()) * outline.size(); points > maxMadePoints)
        return tooLarge(QString("It would have %1 points, and can have %2: %3 places along the path, each with an outline of %4. Give fewer of either.")
                          .arg(points).arg(maxMadePoints).arg(stops.size()).arg(outline.size()));
    const int parts = int(stops.size() - 1);
    for (int i = 0; i <= parts; ++i)
        if (stops[i].scale == 0 && (closed || (i > 0 && i < parts))) {
            if (!options.folds)
                return failed(QString("The scale is 0 at point %1: only the ends of an open path can come to a point.").arg(stops[i].point));
            stops[i].scale = 1e-3;
        }

    QVector<Vec> ways, right, up;
    for (int i = 0; i < parts; ++i)
        ways << unit(stops[i + 1].at - stops[i].at);
    // Up is up, or, for a path that starts straight up or down, away from
    // the viewer.
    const Vec upward = std::abs(ways[0].y) > 0.999 ? Vec(0, 0, -1) : Vec(0, 1, 0);
    up << unit(upward - ways[0] * dot(upward, ways[0]));
    right << cross(up[0], ways[0]);
    // The section is carried round each corner by the least turn that takes
    // one part's direction to the next's.
    const auto carried = [](const Vec &v, const Vec &from, const Vec &to) {
        const Vec axis = cross(from, to);
        const double cosine = dot(from, to);
        // Straight back: any way round is as good, and v is square to both.
        if (cosine < -0.9999)
            return v;
        return v * cosine + cross(axis, v) + axis * (dot(axis, v) / (1 + cosine));
    };
    for (int i = 0; i < parts; ++i) {
        const Vec &from = ways[i], &to = ways[(i + 1) % parts];
        if ((closed || i + 1 < parts) && dot(from, to) < -0.94
            && !folds(QString("it doubles back on itself")))
            return failed(QString("The path doubles back on itself at point %1.").arg(stops[i + 1].point));
        if (i + 1 < parts) {
            up << unit(carried(up[i], from, to));
            right << cross(up[i + 1], to);
        }
    }
    // Round a closed path the section can come back turned; that is spread
    // over the whole of it, so it meets itself.
    double turned = 0;
    if (closed) {
        const Vec back = carried(up[parts - 1], ways[parts - 1], ways[0]);
        turned = std::atan2(dot(cross(back, up[0]), ways[0]), dot(back, up[0]));
    }

    ShapeResult result;
    QVector<QVector<int>> rings;
    QVector<QVector<Vec>> places;
    const int count = int(outline.size());
    for (int i = 0; i <= parts; ++i) {
        // A corner's ring lies in the plane halfway between the two parts,
        // where the section drawn along either meets it.
        const int part = std::min(i, parts - 1);
        const Vec before = i > 0 ? ways[i - 1] : closed ? ways[parts - 1] : ways[0];
        const Vec after = i < parts ? ways[i] : closed ? ways[0] : ways[parts - 1];
        // One that doubles back has no plane halfway that isn't far out.
        const Vec square = dot(before, after) < -0.94 ? before : unit(before + after);
        const bool again = closed && i == parts;
        const Vec &way = ways[again ? 0 : part], &x = right[again ? 0 : part], &y = up[again ? 0 : part];
        const double angle = (again ? 0 : (twist * Pi / 180 + turned) * stops[i].along / whole) + stops[i].tilt * Pi / 180;
        QVector<Vec> ring;
        for (int p : std::as_const(outline)) {
            const QPointF point = grid.point(p) * stops[i].scale;
            const double px = point.x() * std::cos(angle) - point.y() * std::sin(angle);
            const double py = point.x() * std::sin(angle) + point.y() * std::cos(angle);
            const Vec out = x * px + y * py;
            ring << stops[i].at + out - way * (dot(out, square) / dot(way, square));
        }
        places << ring;
        if (again) {
            rings << rings.first();
            continue;
        }
        QVector<int> numbers;
        for (int p = 0; p < count; ++p) {
            if (p == 0 || stops[i].scale > 0)
                result.mesh.vertices << (stops[i].scale > 0 ? ring[p] : stops[i].at).point();
            numbers << int(result.mesh.vertices.size() - 1);
        }
        rings << numbers;
    }
    for (int i = 0; i < parts; ++i) {
        for (int p = 0; p < count; ++p) {
            if (dot(places[i + 1][p] - places[i][p], ways[i]) <= 0
                && !folds(QString("it bends too tightly for how thick it is")))
                return failed(QString("The path bends too tightly near point %1 for a profile this wide: "
                                      "ease the bend, space its points out, or make the profile smaller.")
                                  .arg(stops[i].point));
            const int q = (p + 1) % count;
            addFace(&result.mesh, {rings[i][p], rings[i][q], rings[i + 1][q], rings[i + 1][p]});
        }
    }
    if (!closed) {
        addFace(&result.mesh, reversed(rings.first()));
        addFace(&result.mesh, rings.last());
    }
    for (int f = 0; f < result.mesh.faces.size(); ++f)
        result.faces.insert(f);
    return result;
}
