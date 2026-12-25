#include "meshboolean.h"

#include "attributes.h"
#include "materialparts.h"

#include <QHash>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <vector>

// How it works. Both solids' faces are cut into triangles, and every
// triangle is cut along the lines where the others meet it, which leaves
// pieces that no other triangle passes through. Each piece is then kept or
// dropped by what is in front of it and behind it: a piece of the result's
// surface has the result on one side only. That much is exact, so the pieces
// kept always close up.
//
// What follows tidies them. Points too close to tell apart become one, and
// pieces on the same plane are added up: an edge walked both ways goes, and
// so do two faces back to back with nothing between them. What is left is
// the outline of each flat region, which is made into polygons. Adding up
// edges can't open the surface either, whatever the numbers.
//
// Where faces of several materials (see materialparts.h) lie on one plane, the
// pieces are added up for each material by itself, so that the seam between
// them stays. However they are shared out, the surface closes up.

namespace {

__extension__ typedef __int128 Wide;
__extension__ typedef unsigned __int128 WideUnsigned;

// The grid: the largest coordinate is below 2^26, as fine as a float has.
constexpr int GridBits = 26;
// How near is touching, in steps of the grid. Solids can have detail of
// just that size, some of it joined and some not, which may not go together;
// then the next is tried, and the one after.
constexpr double Nears[] = {128, 32, 512, 8, 2048};
// How far from flat a face may be and still count as flat, so that it can be
// put together again as one when it is cut. One less flat than that is the
// triangles it is drawn with.
constexpr double Bent = 128;

// A whole number of 640 bits. The largest made here, from the corners where
// three planes meet, take fewer than 570.
struct Int {
    static constexpr int Size = 10;
    std::array<quint64, Size> part;

    Int(Wide value = 0) {
        part.fill(value < 0 ? ~quint64(0) : 0);
        part[0] = quint64(value);
        part[1] = quint64(value >> 64);
    }
    int sign() const {
        if (part[Size - 1] >> 63)
            return -1;
        for (quint64 p : part)
            if (p)
                return 1;
        return 0;
    }
    double value() const;
};

Int operator+(const Int &a, const Int &b) {
    Int sum;
    WideUnsigned carry = 0;
    for (int i = 0; i < Int::Size; ++i) {
        carry += WideUnsigned(a.part[i]) + b.part[i];
        sum.part[i] = quint64(carry);
        carry >>= 64;
    }
    return sum;
}

Int operator-(const Int &a) {
    Int negative;
    WideUnsigned carry = 1;
    for (int i = 0; i < Int::Size; ++i) {
        carry += ~a.part[i];
        negative.part[i] = quint64(carry);
        carry >>= 64;
    }
    return negative;
}

Int operator-(const Int &a, const Int &b) { return a + -b; }

Int operator*(const Int &a, const Int &b) {
    Int product;
    for (int i = 0; i < Int::Size; ++i) {
        if (!a.part[i])
            continue;
        WideUnsigned carry = 0;
        for (int j = 0; i + j < Int::Size; ++j) {
            carry += WideUnsigned(a.part[i]) * b.part[j] + product.part[i + j];
            product.part[i + j] = quint64(carry);
            carry >>= 64;
        }
    }
    return product;
}

double Int::value() const {
    if (sign() < 0)
        return -(-*this).value();
    int top = Size - 1;
    while (top > 0 && !part[top])
        --top;
    const double high = double(part[top]);
    return top == 0 ? high : std::ldexp(high * 18446744073709551616.0 + double(part[top - 1]), 64 * (top - 1));
}

int signOf(Wide value) { return value > 0 ? 1 : value < 0 ? -1 : 0; }
int signOf(double value) { return value > 0 ? 1 : value < 0 ? -1 : 0; }

struct Vec {
    double x = 0, y = 0, z = 0;
    double operator[](int axis) const { return axis == 0 ? x : axis == 1 ? y : z; }
};
Vec operator+(const Vec &a, const Vec &b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec operator-(const Vec &a, const Vec &b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec operator*(const Vec &a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec &a, const Vec &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec cross(const Vec &a, const Vec &b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(const Vec &a) { return std::sqrt(dot(a, a)); }

struct Box {
    double low[3] = {1e300, 1e300, 1e300};
    double high[3] = {-1e300, -1e300, -1e300};
    void add(const Vec &p, double margin = 0) {
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], p[i] - margin);
            high[i] = std::max(high[i], p[i] + margin);
        }
    }
    void add(const Box &box) {
        for (int i = 0; i < 3; ++i) {
            low[i] = std::min(low[i], box.low[i]);
            high[i] = std::max(high[i], box.high[i]);
        }
    }
    bool touches(const Box &box) const {
        for (int i = 0; i < 3; ++i)
            if (low[i] > box.high[i] || box.low[i] > high[i])
                return false;
        return true;
    }
};

// Boxes halved over and over into smaller lots, so that a question about
// all of them only looks into the lots it touches.
class BoxTree {
public:
    BoxTree() = default;
    explicit BoxTree(const std::vector<Box> &boxes) : m_boxes(boxes), m_order(boxes.size()) {
        std::iota(m_order.begin(), m_order.end(), 0);
        if (!boxes.empty())
            m_nodes.push_back({{}, 0, int(boxes.size())});
        for (size_t n = 0; n < m_nodes.size(); ++n) {
            const int begin = m_nodes[n].begin, end = m_nodes[n].end;
            for (int i = begin; i < end; ++i)
                m_nodes[n].box.add(boxes[m_order[i]]);
            if (end - begin <= 8)
                continue;
            const Box box = m_nodes[n].box;
            int axis = 0;
            for (int i = 1; i < 3; ++i)
                if (box.high[i] - box.low[i] > box.high[axis] - box.low[axis])
                    axis = i;
            const int middle = (begin + end) / 2;
            std::nth_element(m_order.begin() + begin, m_order.begin() + middle, m_order.begin() + end, [&](int a, int b) {
                const double x = boxes[a].low[axis] + boxes[a].high[axis], y = boxes[b].low[axis] + boxes[b].high[axis];
                return x != y ? x < y : a < b;
            });
            m_nodes[n].left = int(m_nodes.size());
            m_nodes.push_back({{}, begin, middle});
            m_nodes.push_back({{}, middle, end});
        }
    }

    // Every two that touch, once.
    template <typename Visit>
    void eachPair(const Visit &visit) const {
        std::vector<std::pair<int, int>> pending;
        if (!m_nodes.empty())
            pending.push_back({0, 0});
        while (!pending.empty()) {
            const auto [m, n] = pending.back();
            pending.pop_back();
            const Node &a = m_nodes[m], &b = m_nodes[n];
            if (m == n && a.left >= 0) {
                pending.insert(pending.end(), {{a.left, a.left}, {a.left + 1, a.left + 1}, {a.left, a.left + 1}});
            } else if (m == n) {
                for (int i = a.begin; i < a.end; ++i)
                    for (int j = i + 1; j < a.end; ++j)
                        visitTouching(i, j, visit);
            } else if (a.box.touches(b.box)) {
                if (a.left >= 0 && (b.left < 0 || a.end - a.begin >= b.end - b.begin)) {
                    pending.insert(pending.end(), {{a.left, n}, {a.left + 1, n}});
                } else if (b.left >= 0) {
                    pending.insert(pending.end(), {{m, b.left}, {m, b.left + 1}});
                } else {
                    for (int i = a.begin; i < a.end; ++i)
                        for (int j = b.begin; j < b.end; ++j)
                            visitTouching(i, j, visit);
                }
            }
        }
    }

    // Every one that touches a box.
    template <typename Visit>
    void eachTouching(const Box &box, const Visit &visit) const {
        std::vector<int> pending;
        if (!m_nodes.empty())
            pending.push_back(0);
        while (!pending.empty()) {
            const Node &node = m_nodes[pending.back()];
            pending.pop_back();
            if (!node.box.touches(box))
                continue;
            if (node.left >= 0) {
                pending.insert(pending.end(), {node.left, node.left + 1});
                continue;
            }
            for (int i = node.begin; i < node.end; ++i)
                if (m_boxes[m_order[i]].touches(box))
                    visit(m_order[i]);
        }
    }

private:
    struct Node {
        Box box;
        int begin, end;
        int left = -1; // Its first half, with the second after it.
    };
    template <typename Visit>
    void visitTouching(int i, int j, const Visit &visit) const {
        if (m_boxes[m_order[i]].touches(m_boxes[m_order[j]]))
            visit(m_order[i], m_order[j]);
    }
    std::vector<Box> m_boxes;
    std::vector<int> m_order;
    std::vector<Node> m_nodes;
};

struct Groups {
    std::vector<int> up;
    explicit Groups(size_t count) : up(count) { std::iota(up.begin(), up.end(), 0); }
    int of(int i) {
        while (up[i] != i)
            i = up[i] = up[up[i]];
        return i;
    }
    // The lower number stands for both.
    bool join(int a, int b) {
        a = of(a), b = of(b);
        up[std::max(a, b)] = std::min(a, b);
        return a != b;
    }
};

// A point as whole numbers over a whole number above 0.
struct Exact {
    std::array<Int, 3> x;
    Int w;
};

// Where a point is, near enough, and its exact form, which only a point
// that isn't on the grid needs.
struct Point {
    Vec at;
    bool onGrid = true;
    Exact form;
    Exact exact() const {
        return onGrid ? Exact{{Int(Wide(at.x)), Int(Wide(at.y)), Int(Wide(at.z))}, Int(1)} : form;
    }
};

Point pointAt(Exact form) {
    Point point;
    if (form.w.sign() < 0) {
        for (Int &x : form.x)
            x = -x;
        form.w = -form.w;
    }
    const double w = form.w.value();
    point.at = {form.x[0].value() / w, form.x[1].value() / w, form.x[2].value() / w};
    point.onGrid = false;
    point.form = form;
    return point;
}

// Which of two points is further along an axis: 1, 0 or -1.
int compare(const Point &a, const Point &b, int axis) {
    const double apart = a.at[axis] - b.at[axis];
    if (std::abs(apart) > 1e-6 || (a.onGrid && b.onGrid))
        return signOf(apart);
    const Exact p = a.exact(), q = b.exact();
    return (p.x[axis] * q.w - q.x[axis] * p.w).sign();
}

bool same(const Point &a, const Point &b) {
    return compare(a, b, 0) == 0 && compare(a, b, 1) == 0 && compare(a, b, 2) == 0;
}

// The points where normal . point = offset; in front of it is the side the
// normal points to.
struct Plane {
    std::array<Wide, 3> normal{};
    Wide offset = 0;
    bool exists() const { return normal[0] || normal[1] || normal[2]; }
    Wide side(const Vec &gridPoint) const {
        return normal[0] * Wide(gridPoint.x) + normal[1] * Wide(gridPoint.y) + normal[2] * Wide(gridPoint.z) - offset;
    }
};

std::array<Wide, 3> cross(const std::array<Wide, 3> &a, const std::array<Wide, 3> &b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

Plane planeAlong(const Vec &at, const Vec &u, const Vec &v) {
    Plane plane;
    plane.normal = cross(std::array<Wide, 3>{Wide(u.x), Wide(u.y), Wide(u.z)},
                         std::array<Wide, 3>{Wide(v.x), Wide(v.y), Wide(v.z)});
    plane.offset = plane.side(at);
    return plane;
}

int longestAxis(const std::array<Wide, 3> &v) {
    int axis = 0;
    for (int i = 1; i < 3; ++i)
        if ((v[i] < 0 ? -v[i] : v[i]) > (v[axis] < 0 ? -v[axis] : v[axis]))
            axis = i;
    return axis;
}

// Where the line from a to b, both on the grid and on different sides of a
// plane or one of them on it, meets it.
Point crossing(const Vec &a, const Vec &b, Wide sideA, Wide sideB) {
    Exact form;
    for (int i = 0; i < 3; ++i)
        form.x[i] = Int(Wide(b[i]) * sideA - Wide(a[i]) * sideB);
    form.w = Int(sideA - sideB);
    return pointAt(form);
}

// Where three planes meet.
Point crossing(const Plane &a, const Plane &b, const Plane &c) {
    const std::array<Wide, 3> bc = cross(b.normal, c.normal), ca = cross(c.normal, a.normal), ab = cross(a.normal, b.normal);
    Exact form;
    form.w = Int(0);
    for (int i = 0; i < 3; ++i) {
        form.x[i] = Int(a.offset) * Int(bc[i]) + Int(b.offset) * Int(ca[i]) + Int(c.offset) * Int(ab[i]);
        form.w = form.w + Int(a.normal[i]) * Int(bc[i]);
    }
    return pointAt(form);
}

// Seen along an axis, with the other two as right and up.
struct View {
    int right, up;
    // The view a plane faces.
    explicit View(const std::array<Wide, 3> &normal) {
        const int axis = longestAxis(normal);
        right = (axis + 1) % 3, up = (axis + 2) % 3;
        if (normal[axis] < 0)
            std::swap(right, up);
    }
};

// 1 when a to b to c turns left, -1 right, 0 straight on.
int turn(const Point &a, const Point &b, const Point &c, const View &view) {
    const double bx = b.at[view.right] - a.at[view.right], by = b.at[view.up] - a.at[view.up];
    const double cx = c.at[view.right] - a.at[view.right], cy = c.at[view.up] - a.at[view.up];
    const double area = bx * cy - by * cx;
    if (std::abs(area) > 64)
        return signOf(area);
    if (a.onGrid && b.onGrid && c.onGrid)
        return signOf(Wide(bx) * Wide(cy) - Wide(by) * Wide(cx));
    const Exact p = a.exact(), q = b.exact(), r = c.exact();
    const int x = view.right, y = view.up;
    return (p.x[x] * (q.x[y] * r.w - r.x[y] * q.w) - p.x[y] * (q.x[x] * r.w - r.x[x] * q.w)
            + p.w * (q.x[x] * r.x[y] - r.x[x] * q.x[y]))
        .sign();
}

// The points in play, each place once, so that two triangles which come to
// the same point by different ways know it is the same.
class Points {
public:
    int add(const Point &point) {
        // Points on the grid are in the middle of a cell, and one that is
        // near the side of its cell is looked for on both.
        std::array<std::array<qint64, 2>, 3> cells;
        for (int i = 0; i < 3; ++i)
            cells[i] = {qint64(std::floor(point.at[i] + 0.5 - 1e-6)), qint64(std::floor(point.at[i] + 0.5 + 1e-6))};
        for (int x = 0; x <= (cells[0][0] != cells[0][1]); ++x)
            for (int y = 0; y <= (cells[1][0] != cells[1][1]); ++y)
                for (int z = 0; z <= (cells[2][0] != cells[2][1]); ++z)
                    for (int i : m_cells.value({cells[0][x], {cells[1][y], cells[2][z]}}))
                        if (same(m_points[i], point))
                            return i;
        const int number = int(m_points.size());
        m_points.push_back(point);
        const auto cell = [&](int i) { return qint64(std::floor(point.at[i] + 0.5)); };
        m_cells[{cell(0), {cell(1), cell(2)}}] << number;
        return number;
    }
    const Point &operator[](int i) const { return m_points[i]; }
    int size() const { return int(m_points.size()); }

private:
    std::vector<Point> m_points;
    QHash<QPair<qint64, QPair<qint64, qint64>>, QVector<int>> m_cells;
};

// A line across a triangle, and the plane that cuts it there.
struct Cut {
    int from, to;
    Plane plane;
};

struct Triangle {
    std::array<int, 3> corners;
    int face; // Of a's and then b's.
    int solid; // 0 for a, 1 for b.
    Plane plane;
    View view;
    Box box;
    std::vector<Cut> cuts;
    std::vector<int> touches; // Points another triangle only touches it at.
};

// The outline of a piece of a triangle, with the piece on its left; a piece
// with holes has one for each.
struct Loop {
    int triangle;
    std::vector<int> points;
};

class Arrangement {
public:
    Points points;
    std::vector<Triangle> triangles;
    std::vector<Loop> loops;

    void addTriangle(int a, int b, int c, int face, int solid) {
        const Vec &p = points[a].at;
        const Plane plane = planeAlong(p, points[b].at - p, points[c].at - p);
        if (!plane.exists())
            return;
        Triangle triangle{{a, b, c}, face, solid, plane, View(plane.normal), {}, {}, {}};
        for (int corner : triangle.corners)
            triangle.box.add(points[corner].at, 0.25);
        triangles.push_back(triangle);
    }

    void meet() {
        std::vector<Box> boxes;
        for (const Triangle &triangle : triangles)
            boxes.push_back(triangle.box);
        m_tree = BoxTree(boxes);
        m_tree.eachPair([this](int t, int u) { meet(triangles[t], triangles[u]); });
    }

    void split() {
        for (int t = 0; t < int(triangles.size()); ++t)
            split(t);
    }

    // What is in front of a loop's piece and behind it: how many times over
    // each solid is there, and the first of the triangles that lie on one
    // another where it is.
    struct Sides {
        std::array<int, 2> front{}, back{};
        int first = 0;
    };
    Sides sidesOf(const Loop &loop) const;

private:
    BoxTree m_tree;
    void meet(Triangle &t, Triangle &u);
    void clipOnto(Triangle &t, const Triangle &u);
    void split(int t);

    // The plane through an edge that stands on the triangle's view, with
    // its left side in front.
    static Plane standing(const Vec &a, const Vec &b, const View &view) {
        Plane plane;
        plane.normal[view.right] = Wide(a[view.up]) - Wide(b[view.up]);
        plane.normal[view.up] = Wide(b[view.right]) - Wide(a[view.right]);
        plane.offset = plane.side(a);
        return plane;
    }
};

void Arrangement::meet(Triangle &t, Triangle &u) {
    // Which side of one's plane the other's corners are on.
    const auto sidesOn = [this](const Triangle &of, const Triangle &corners) {
        std::array<Wide, 3> sides;
        for (int i = 0; i < 3; ++i) {
            const int corner = corners.corners[i];
            const bool shared = std::find(of.corners.begin(), of.corners.end(), corner) != of.corners.end();
            sides[i] = shared ? 0 : of.plane.side(points[corner].at);
        }
        return sides;
    };
    const auto oneSide = [](const std::array<Wide, 3> &s) {
        return (s[0] > 0 && s[1] > 0 && s[2] > 0) || (s[0] < 0 && s[1] < 0 && s[2] < 0);
    };
    const std::array<Wide, 3> ofU = sidesOn(t, u);
    if (oneSide(ofU))
        return;
    int shared = 0;
    for (int corner : u.corners)
        shared += std::find(t.corners.begin(), t.corners.end(), corner) != t.corners.end();
    if (!ofU[0] && !ofU[1] && !ofU[2]) {
        if (shared == 2) {
            // Beside each other on one plane, unless one is folded over
            // onto the other.
            const auto apex = [&](const Triangle &of, const Triangle &other) {
                for (int i = 0; i < 3; ++i)
                    if (std::find(other.corners.begin(), other.corners.end(), of.corners[i]) == other.corners.end())
                        return i;
                return 0;
            };
            const int i = apex(t, u);
            const Point &c = points[t.corners[(i + 1) % 3]], &d = points[t.corners[(i + 2) % 3]];
            if (turn(c, d, points[u.corners[apex(u, t)]], t.view) < 0)
                return;
        }
        clipOnto(t, u);
        clipOnto(u, t);
        return;
    }
    if (shared == 2)
        return;
    // Neighbours round a corner mostly meet there and nowhere else, which is
    // no news to either.
    const auto onlyThere = [](const std::array<Wide, 3> &s) {
        const int below = (s[0] < 0) + (s[1] < 0) + (s[2] < 0), above = (s[0] > 0) + (s[1] > 0) + (s[2] > 0);
        return below == 2 || above == 2;
    };
    if (shared == 1 && !(ofU[0] && ofU[1] && ofU[2]) && onlyThere(ofU))
        return;
    const std::array<Wide, 3> ofT = sidesOn(u, t);
    if (oneSide(ofT) || (shared == 1 && !(ofT[0] && ofT[1] && ofT[2]) && onlyThere(ofT)))
        return;

    // Each crosses the line both planes share between two points, or one.
    const int axis = longestAxis(cross(t.plane.normal, u.plane.normal));
    const auto span = [&](const Triangle &of, const std::array<Wide, 3> &sides, Point *low, Point *high) {
        int found = 0;
        const auto take = [&](const Point &point) {
            if (found == 0)
                *low = *high = point;
            else if (compare(point, *low, axis) < 0)
                *low = point;
            else if (compare(point, *high, axis) > 0)
                *high = point;
            ++found;
        };
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3;
            if (sides[i] == 0)
                take(points[of.corners[i]]);
            if ((sides[i] < 0 && sides[j] > 0) || (sides[i] > 0 && sides[j] < 0)) {
                // The same way round whichever triangle asks.
                const int a = std::min(of.corners[i], of.corners[j]);
                const bool swap = a != of.corners[i];
                take(crossing(points[of.corners[swap ? j : i]].at, points[of.corners[swap ? i : j]].at,
                              sides[swap ? j : i], sides[swap ? i : j]));
            }
        }
    };
    Point low, high, otherLow, otherHigh;
    span(u, ofU, &low, &high);
    span(t, ofT, &otherLow, &otherHigh);
    if (compare(otherLow, low, axis) > 0)
        low = otherLow;
    if (compare(otherHigh, high, axis) < 0)
        high = otherHigh;
    const int length = compare(high, low, axis);
    if (length < 0)
        return;
    const int from = points.add(low);
    if (length == 0) {
        t.touches.push_back(from);
        u.touches.push_back(from);
        return;
    }
    const int to = points.add(high);
    t.cuts.push_back({from, to, u.plane});
    u.cuts.push_back({from, to, t.plane});
}

// Draws the edges of one triangle on another on the same plane.
void Arrangement::clipOnto(Triangle &t, const Triangle &u) {
    for (int i = 0; i < 3; ++i) {
        const Point &a = points[u.corners[i]], &b = points[u.corners[(i + 1) % 3]];
        const Vec way = b.at - a.at;
        const int axis = longestAxis({Wide(way.x), Wide(way.y), Wide(way.z)});
        const int along = signOf(way[axis]);
        Point low = a, high = b;
        bool outside = false;
        for (int j = 0; j < 3 && !outside; ++j) {
            const Plane edge = standing(points[t.corners[j]].at, points[t.corners[(j + 1) % 3]].at, t.view);
            const Wide sideA = edge.side(a.at), sideB = edge.side(b.at);
            outside = sideA < 0 && sideB < 0;
            if (sideA < 0 && sideB >= 0) {
                const Point in = sideB == 0 ? b : crossing(a.at, b.at, sideA, sideB);
                if (compare(in, low, axis) * along > 0)
                    low = in;
            } else if (sideA >= 0 && sideB < 0) {
                const Point out = sideA == 0 ? a : crossing(a.at, b.at, sideA, sideB);
                if (compare(out, high, axis) * along < 0)
                    high = out;
            }
        }
        const int length = compare(high, low, axis) * along;
        if (outside || length < 0)
            continue;
        const Plane plane = standing(a.at, b.at, t.view);
        const int from = points.add(low);
        if (length == 0)
            t.touches.push_back(from);
        else
            t.cuts.push_back({from, points.add(high), plane});
    }
}

void Arrangement::split(int index) {
    Triangle &t = triangles[index];
    if (t.cuts.empty() && t.touches.empty()) {
        loops.push_back({index, {t.corners[0], t.corners[1], t.corners[2]}});
        return;
    }
    std::vector<Cut> lines;
    for (int i = 0; i < 3; ++i) {
        const int a = t.corners[i], b = t.corners[(i + 1) % 3];
        lines.push_back({a, b, standing(points[a].at, points[b].at, t.view)});
    }
    // The same line comes from both of the triangles beside an edge.
    QSet<QPair<int, int>> known;
    for (const Cut &line : std::as_const(lines))
        known.insert({std::min(line.from, line.to), std::max(line.from, line.to)});
    for (const Cut &cut : t.cuts) {
        const QPair<int, int> ends(std::min(cut.from, cut.to), std::max(cut.from, cut.to));
        if (known.contains(ends))
            continue;
        known.insert(ends);
        lines.push_back(cut);
    }
    std::sort(t.touches.begin(), t.touches.end());
    t.touches.erase(std::unique(t.touches.begin(), t.touches.end()), t.touches.end());

    // Every line broken where another meets it.
    const int count = int(lines.size());
    std::vector<std::vector<int>> on(count);
    std::vector<int> axes(count);
    std::vector<Box> boxes(count);
    for (int i = 0; i < count; ++i) {
        const Vec way = points[lines[i].to].at - points[lines[i].from].at;
        axes[i] = std::abs(way[t.view.right]) > std::abs(way[t.view.up]) ? t.view.right : t.view.up;
        boxes[i].add(points[lines[i].from].at, 0.25);
        boxes[i].add(points[lines[i].to].at, 0.25);
    }
    const auto within = [&](int i, int point) {
        const int a = compare(points[point], points[lines[i].from], axes[i]);
        const int b = compare(points[point], points[lines[i].to], axes[i]);
        return a * b < 0;
    };
    const auto side = [&](int i, int point) {
        if (point == lines[i].from || point == lines[i].to)
            return 0;
        return turn(points[lines[i].from], points[lines[i].to], points[point], t.view);
    };
    const auto place = [&](int i, int point) {
        if (point != lines[i].from && point != lines[i].to && side(i, point) == 0 && within(i, point))
            on[i].push_back(point);
    };
    for (int point : t.touches)
        for (int i = 0; i < 3; ++i)
            place(i, point);
    if (count > 3) {
        BoxTree(boxes).eachPair([&](int i, int j) {
            if (i < 3 && j < 3)
                return;
            const int a = side(i, lines[j].from), b = side(i, lines[j].to);
            const int c = side(j, lines[i].from), d = side(j, lines[i].to);
            if (a * b < 0 && c * d < 0) {
                const int point = points.add(crossing(t.plane, lines[i].plane, lines[j].plane));
                on[i].push_back(point);
                on[j].push_back(point);
                return;
            }
            if (a == 0)
                place(i, lines[j].from);
            if (b == 0)
                place(i, lines[j].to);
            if (c == 0)
                place(j, lines[i].from);
            if (d == 0)
                place(j, lines[i].to);
        });
    }
    QHash<int, QVector<int>> around;
    QSet<QPair<int, int>> border;
    QSet<QPair<int, int>> pieces;
    std::vector<int> outline;
    for (int i = 0; i < count; ++i) {
        const bool up = compare(points[lines[i].to], points[lines[i].from], axes[i]) > 0;
        std::sort(on[i].begin(), on[i].end(), [&](int a, int b) {
            return a != b && (compare(points[a], points[b], axes[i]) < 0) == up;
        });
        on[i].erase(std::unique(on[i].begin(), on[i].end()), on[i].end());
        on[i].insert(on[i].begin(), lines[i].from);
        on[i].push_back(lines[i].to);
        for (size_t p = 0; p + 1 < on[i].size(); ++p) {
            const int a = on[i][p], b = on[i][p + 1];
            if (i < 3) {
                outline.push_back(a);
                border.insert({a, b});
            }
            const QPair<int, int> ends(std::min(a, b), std::max(a, b));
            if (pieces.contains(ends))
                continue;
            pieces.insert(ends);
            around[a] << b;
            around[b] << a;
        }
    }
    if (pieces.size() == border.size()) {
        loops.push_back({index, outline});
        return;
    }

    // The lines out of each point in order, anticlockwise from the right;
    // then each piece's outline is walked by turning as far left as goes.
    for (auto it = around.begin(); it != around.end(); ++it) {
        const Point &centre = points[it.key()];
        const auto upper = [&](int point) {
            const int y = compare(points[point], centre, t.view.up);
            return y > 0 || (y == 0 && compare(points[point], centre, t.view.right) > 0);
        };
        std::sort(it->begin(), it->end(), [&](int a, int b) {
            if (a == b)
                return false;
            const bool first = upper(a), second = upper(b);
            return first != second ? first : turn(centre, points[a], points[b], t.view) > 0;
        });
    }
    std::vector<int> starts;
    for (auto it = around.cbegin(); it != around.cend(); ++it)
        starts.push_back(it.key());
    std::sort(starts.begin(), starts.end());
    QSet<QPair<int, int>> walked;
    for (int start : starts) {
        for (int second : around.value(start)) {
            Loop loop{index, {}};
            bool outer = false;
            int a = start, b = second;
            while (!walked.contains({a, b})) {
                walked.insert({a, b});
                loop.points.push_back(a);
                // The walk round the outside is no piece.
                outer |= border.contains({b, a});
                const QVector<int> &ways = around[b];
                const qsizetype back = ways.indexOf(a);
                a = b;
                b = ways[(back + ways.size() - 1) % ways.size()];
            }
            if (!loop.points.empty() && !outer)
                loops.push_back(loop);
        }
    }
}

// Looks along the axis the triangle faces most from a point on the piece,
// and counts the surfaces passed on the way out: the way in through one is
// the way out of its solid. The point is the middle of one of the piece's
// edges, moved left into the piece by next to nothing, and then on along the
// edge by next to nothing beside that, so that it is never on any edge.
Arrangement::Sides Arrangement::sidesOf(const Loop &loop) const {
    const Triangle &t = triangles[loop.triangle];
    double longest = -1;
    int from = 0, to = 0;
    for (size_t i = 0; i < loop.points.size(); ++i) {
        const int a = loop.points[i], b = loop.points[(i + 1) % loop.points.size()];
        const double l = length(points[b].at - points[a].at);
        if (l > longest)
            longest = l, from = a, to = b;
    }
    const Vec middle = (points[from].at + points[to].at) * 0.5;
    struct Place {
        Exact middle;
        std::array<Int, 3> left, along;
    };
    Place place;
    bool worked = false;
    const auto exactly = [&]() -> const Place & {
        if (worked)
            return place;
        worked = true;
        const Exact a = points[from].exact(), b = points[to].exact();
        for (int i = 0; i < 3; ++i) {
            place.middle.x[i] = a.x[i] * b.w + b.x[i] * a.w;
            place.along[i] = b.x[i] * a.w - a.x[i] * b.w;
        }
        place.middle.w = a.w * b.w * Int(2);
        const std::array<Int, 3> n{Int(t.plane.normal[0]), Int(t.plane.normal[1]), Int(t.plane.normal[2])};
        for (int i = 0; i < 3; ++i) {
            const int j = (i + 1) % 3, k = (i + 2) % 3;
            place.left[i] = n[j] * place.along[k] - n[k] * place.along[j];
        }
        return place;
    };
    // The side of a plane the point is on, 0 only when the plane is the
    // triangle's own.
    const auto side = [&](const Plane &plane) {
        // The middle is out by a rounding of the largest coordinate there
        // can be, however small its own are.
        double sum = -double(plane.offset), size = std::abs(sum);
        for (int i = 0; i < 3; ++i) {
            sum += double(plane.normal[i]) * middle[i];
            size += std::abs(double(plane.normal[i])) * (1 << GridBits);
        }
        if (std::abs(sum) > size * 1e-14)
            return signOf(sum);
        const Place &at = exactly();
        const std::array<Int, 3> n{Int(plane.normal[0]), Int(plane.normal[1]), Int(plane.normal[2])};
        const auto times = [&](const std::array<Int, 3> &v) { return n[0] * v[0] + n[1] * v[1] + n[2] * v[2]; };
        int sign = (times(at.middle.x) - Int(plane.offset) * at.middle.w).sign();
        if (sign == 0)
            sign = times(at.left).sign();
        return sign == 0 ? times(at.along).sign() : sign;
    };

    const int axis = 3 - t.view.right - t.view.up;
    const int facing = signOf(t.plane.normal[axis]);
    Sides sides;
    sides.first = loop.triangle;
    Box line;
    line.add(middle);
    line.low[axis] = -1e300, line.high[axis] = 1e300;
    m_tree.eachTouching(line, [&](int i) {
        const Triangle &u = triangles[i];
        const int facingU = signOf(u.plane.normal[axis]);
        if (facingU == 0)
            return;
        int inside = 0;
        for (int e = 0; e < 3; ++e)
            inside += side(standing(points[u.corners[e]].at, points[u.corners[(e + 1) % 3]].at, t.view));
        if (std::abs(inside) != 3)
            return;
        const int above = side(u.plane);
        const int way = facingU * facing;
        if (above == 0) {
            sides.back[u.solid] += way;
            sides.first = std::min(sides.first, i);
        } else if (above * way < 0) {
            sides.front[u.solid] += way;
            sides.back[u.solid] += way;
        }
    });
    return sides;
}

// The tidying.

// A flat part of the result's surface, or a face left as it was.
struct Region {
    std::vector<std::vector<int>> loops; // Its outline, and its holes.
    bool ofB = false;
    bool flipped = false;                // Seen from behind its plane.
    int plane = -1;
    int wears = 0;                       // The number of its material.
};

using Edge = QPair<int, int>;
Edge edgeOf(int a, int b) { return {std::min(a, b), std::max(a, b)}; }

// Splits a walk that comes back to a point into walks that don't, and drops
// there-and-backs.
std::vector<std::vector<int>> simpleLoops(const std::vector<int> &walk) {
    std::vector<std::vector<int>> loops;
    std::vector<int> open;
    const auto close = [&](size_t at) {
        if (open.size() - at > 2)
            loops.emplace_back(open.begin() + at, open.end());
        open.resize(at);
    };
    for (int point : walk) {
        const auto at = std::find(open.begin(), open.end(), point);
        if (at != open.end())
            close(at - open.begin());
        open.push_back(point);
    }
    close(0);
    return loops;
}

// Joins points that are too close to tell apart, and breaks edges at points
// that lie on them and where two cross, in every loop alike. `now` is the
// point each has become.
bool tidy(std::vector<std::vector<int>> *loops, std::vector<Vec> *places, std::vector<int> *now, double near) {
    now->resize(places->size());
    std::iota(now->begin(), now->end(), 0);
    // Edges that run close side by side can keep on crossing as they are
    // broken and bent to meet. That is given up on.
    const size_t most = 2 * places->size() + 64;
    for (int round = 0; round < 24 && places->size() < most; ++round) {
        QSet<Edge> known;
        std::vector<Edge> edges;
        for (const std::vector<int> &loop : *loops) {
            for (size_t i = 0; i < loop.size(); ++i) {
                const Edge edge = edgeOf(loop[i], loop[(i + 1) % loop.size()]);
                if (!known.contains(edge)) {
                    known.insert(edge);
                    edges.push_back(edge);
                }
            }
        }
        std::vector<Box> boxes(edges.size());
        for (size_t i = 0; i < edges.size(); ++i) {
            boxes[i].add((*places)[edges[i].first], near / 2);
            boxes[i].add((*places)[edges[i].second], near / 2);
        }
        Groups joined(places->size());
        bool joins = false;
        QHash<Edge, QVector<QPair<double, int>>> breaks;
        for (const Edge &edge : edges)
            if (length((*places)[edge.first] - (*places)[edge.second]) < near)
                joins |= joined.join(edge.first, edge.second);
        BoxTree(boxes).eachPair([&](int i, int j) {
            const Edge &e = edges[i], &f = edges[j];
            bool met = false;
            const auto check = [&](int point, const Edge &edge) {
                if (point == edge.first || point == edge.second) {
                    met = true;
                    return;
                }
                const Vec at = (*places)[point], a = (*places)[edge.first], b = (*places)[edge.second];
                for (int end : {edge.first, edge.second}) {
                    if (length((*places)[end] - at) < near) {
                        joins |= joined.join(end, point);
                        met = true;
                        return;
                    }
                }
                // Only into shorter edges, or the three of a triangle this
                // small would go on breaking each other.
                const double t = dot(at - a, b - a) / std::max(1e-300, dot(b - a, b - a)), whole = length(b - a);
                if (t > 0 && t < 1 && length(at - a) < whole && length(at - b) < whole
                    && length(a + (b - a) * t - at) < near) {
                    breaks[edge].append({t, point});
                    met = true;
                }
            };
            check(e.first, f);
            check(e.second, f);
            check(f.first, e);
            check(f.second, e);
            if (met || joins)
                return;
            const Vec a = (*places)[e.first], u = (*places)[e.second] - a;
            const Vec b = (*places)[f.first], v = (*places)[f.second] - b;
            const Vec w = b - a, normal = cross(u, v);
            const double size = dot(normal, normal);
            if (size < 1e-9 * dot(u, u) * dot(v, v))
                return;
            const double s = dot(cross(w, v), normal) / size, t = dot(cross(w, u), normal) / size;
            const Vec p = a + u * s, q = b + v * t;
            if (s <= 0 || s >= 1 || t <= 0 || t >= 1 || length(p - q) >= near)
                return;
            const int point = int(places->size());
            places->push_back((p + q) * 0.5);
            breaks[e].append({s, point});
            breaks[f].append({t, point});
        });
        if (!joins && breaks.isEmpty())
            return true;
        for (int &point : *now)
            point = joined.of(point);
        for (auto it = breaks.begin(); it != breaks.end(); ++it)
            std::sort(it->begin(), it->end());
        for (std::vector<int> &loop : *loops) {
            std::vector<int> walk;
            const auto put = [&](int point) {
                if (walk.empty() || walk.back() != point)
                    walk.push_back(point);
            };
            for (size_t i = 0; i < loop.size(); ++i) {
                const int a = loop[i], b = loop[(i + 1) % loop.size()];
                if (joins) {
                    put(joined.of(a));
                    continue;
                }
                put(a);
                const QVector<QPair<double, int>> points = breaks.value(edgeOf(a, b));
                for (qsizetype p = 0; p < points.size(); ++p)
                    put(points[a < b ? p : points.size() - 1 - p].second);
            }
            while (walk.size() > 1 && walk.front() == walk.back())
                walk.pop_back();
            if (walk.size() < 2)
                walk.clear();
            loop = walk;
        }
    }
    return false;
}

// Points on a plane, as whole numbers, for deciding what is left of what.
struct Drawing {
    QHash<int, std::array<qint64, 2>> at;
    int turn(int a, int b, int c) const {
        const auto p = at[a], q = at[b], r = at[c];
        return signOf(Wide(q[0] - p[0]) * (r[1] - p[1]) - Wide(q[1] - p[1]) * (r[0] - p[0]));
    }
    double distance(int a, int b) const {
        const auto p = at[a], q = at[b];
        return std::hypot(double(p[0] - q[0]), double(p[1] - q[1]));
    }
    double area(const std::vector<int> &loop) const {
        double sum = 0;
        const auto o = at[loop[0]];
        for (size_t i = 1; i + 1 < loop.size(); ++i) {
            const auto p = at[loop[i]], q = at[loop[i + 1]];
            sum += double(p[0] - o[0]) * double(q[1] - o[1]) - double(p[1] - o[1]) * double(q[0] - o[0]);
        }
        return sum;
    }
    // How many times over edges walked round the middle of one of them do
    // so, just to the left of it and just to the right.
    std::pair<int, int> windings(const std::vector<std::pair<Edge, int>> &edges, size_t own) const {
        const auto p = at[edges[own].first.first], q = at[edges[own].first.second];
        // Along right, or up for an edge that lies more nearly level.
        const int x = std::abs(q[0] - p[0]) > std::abs(q[1] - p[1]) ? 1 : 0, y = 1 - x;
        const qint64 mx = p[x] + q[x], my = p[y] + q[y];
        int sum = 0;
        for (size_t i = 0; i < edges.size(); ++i) {
            if (i == own)
                continue;
            const auto a = at[edges[i].first.first], b = at[edges[i].first.second];
            const bool upward = 2 * a[y] <= my && my < 2 * b[y], downward = 2 * b[y] <= my && my < 2 * a[y];
            if (!upward && !downward)
                continue;
            const Wide cross = Wide(b[x] - a[x]) * (my - 2 * a[y]) - Wide(b[y] - a[y]) * (mx - 2 * a[x]);
            if (upward ? cross > 0 : cross < 0)
                sum += upward ? edges[i].second : -edges[i].second;
        }
        // Swapping right and up turns every winding round.
        const int turned = x == 0 ? 1 : -1;
        const int beyond = sum * turned;
        const bool upward = q[y] > p[y];
        const int net = edges[own].second;
        // Beyond the edge is its right when it runs up, seen the right way.
        const bool isRight = upward == (turned > 0);
        return isRight ? std::make_pair(beyond + net, beyond) : std::make_pair(beyond, beyond - net);
    }
};

// Where the result touches itself along an edge, as two boxes corner to
// corner do, four faces meet there. Each part gets an edge of its own, so
// that every edge has two faces and the parts can be moved apart.
void separateTouchingEdges(PolyMesh *mesh) {
    struct Side {
        int face, corner;
    };
    QHash<Edge, QVector<Side>> along;
    std::vector<int> first;
    int corners = 0;
    for (int f = 0; f < mesh->faces.size(); ++f) {
        const Face face = std::as_const(mesh->faces)[f];
        first.push_back(corners);
        corners += int(face.size());
        for (int i = 0; i < face.size(); ++i)
            along[edgeOf(face[i], face[(i + 1) % face.size()])].append({f, i});
    }
    std::vector<Edge> crowded;
    for (auto it = along.cbegin(); it != along.cend(); ++it)
        if (it->size() > 2)
            crowded.push_back(it.key());
    if (crowded.empty())
        return;
    std::sort(crowded.begin(), crowded.end());

    const PolyMesh before = *mesh;
    const auto number = [&](const Side &side, int after) {
        return first[side.face] + int((side.corner + after) % before.faces[side.face].size());
    };
    const auto goesUp = [&](const Side &side) {
        const Face face = before.faces[side.face];
        return face[side.corner] < face[(side.corner + 1) % face.size()];
    };
    Groups parts(corners);
    QHash<Edge, QVector<QPair<Side, Side>>> pairs;
    for (auto it = along.cbegin(); it != along.cend(); ++it) {
        QVector<Side> down;
        for (const Side &side : *it)
            if (!goesUp(side))
                down << side;
        const auto at = [&](int vertex) {
            const QVector3D v = before.vertices[vertex];
            return Vec{v.x(), v.y(), v.z()};
        };
        const auto normalOf = [&](const Side &side) {
            const Face face = before.faces[side.face];
            Vec sum;
            for (qsizetype i = 1; i + 1 < face.size(); ++i)
                sum = sum + cross(at(face[i]) - at(face[0]), at(face[i + 1]) - at(face[0]));
            return sum * (1 / std::max(1e-300, length(sum)));
        };
        const Vec way = at(it.key().second) - at(it.key().first);
        for (const Side &side : *it) {
            if (!goesUp(side) || down.isEmpty())
                continue;
            // Its partner is the first face met turning from it through the
            // solid, which is behind it.
            int partner = 0;
            if (it->size() > 2) {
                const Vec normal = normalOf(side), into = cross(normal, way);
                double least = 10;
                for (int i = 0; i < down.size(); ++i) {
                    const Vec other = cross(way, normalOf(down[i]));
                    // Both are as long as the edge.
                    double angle = std::atan2(-dot(other, normal) * length(way), dot(other, into));
                    if (angle <= 0)
                        angle += 6.283185307179586;
                    if (angle < least)
                        least = angle, partner = i;
                }
            }
            const Side other = down.takeAt(partner);
            parts.join(number(side, 0), number(other, 1));
            parts.join(number(side, 1), number(other, 0));
            if (it->size() > 2)
                pairs[it.key()].append({side, other});
        }
    }
    QSet<int> shared;
    for (const Edge &edge : crowded)
        shared << edge.first << edge.second;
    QHash<int, int> partAt; // A vertex's first part keeps it.
    QHash<int, int> vertexOf;
    for (int f = 0; f < before.faces.size(); ++f) {
        for (int i = 0; i < before.faces[f].size(); ++i) {
            const int vertex = before.faces[f][i], part = parts.of(first[f] + i);
            if (!shared.contains(vertex))
                continue;
            if (!partAt.contains(vertex))
                partAt.insert(vertex, part);
            if (partAt[vertex] == part)
                continue;
            if (!vertexOf.contains(part)) {
                vertexOf.insert(part, int(mesh->vertices.size()));
                mesh->vertices << before.vertices[vertex];
            }
            mesh->faces.setCorner(f, i, vertexOf[part]);
        }
    }
    // Two parts that are one again at both ends of the edge are kept apart
    // by a vertex in the middle of it.
    for (const Edge &edge : crowded) {
        QSet<Edge> taken;
        for (const auto &[up, down] : pairs.value(edge)) {
            const auto nowAt = [&](const Side &side, int after) {
                const int vertex = before.faces[side.face][(side.corner + after) % before.faces[side.face].size()];
                const int part = parts.of(number(side, after));
                return partAt[vertex] == part ? vertex : vertexOf[part];
            };
            const int a = nowAt(up, 0), b = nowAt(up, 1);
            if (!taken.contains({a, b})) {
                taken.insert({a, b});
                continue;
            }
            const int middle = int(mesh->vertices.size());
            mesh->vertices << (mesh->vertices[a] + mesh->vertices[b]) / 2;
            for (const Side &side : {up, down}) {
                QVector<int> face = mesh->faces[side.face];
                const int from = side.face == up.face ? a : b;
                face.insert(face.indexOf(from) + 1, middle);
                mesh->faces[side.face] = face;
            }
        }
    }
}

// The triangles each face is drawn with, by its vertices.
std::vector<QVector<QVector<int>>> drawnTriangles(const PolyMesh &mesh) {
    std::vector<QVector<QVector<int>>> triangles(mesh.faces.size());
    const Mesh drawn = triangulate(mesh, Shading::Flat);
    for (qsizetype i = 0; i + 2 < drawn.indices.size(); i += 3) {
        const int face = drawn.faceOf[i / 3];
        QVector<int> triangle;
        for (int c = 0; c < 3; ++c)
            for (int corner : mesh.faces[face])
                if (triangle.size() == c && mesh.vertices[corner] == drawn.positions[drawn.indices[i + c]])
                    triangle << corner;
        triangles[face] << triangle;
    }
    return triangles;
}

struct Sheet {
    int solid = 0;
    int wears = 0; // The number of its material.
    int way = 1;   // -1 for one whose pieces are kept turned over.
    std::vector<int> corners; // The whole face's, or a bent one's triangle's.
    Vec normal;        // One long.
    double offset = 0;
    double area = 0;
    std::vector<int> loops;
    bool whole = true; // A face nothing cut.
};

// What is kept of two solids once every piece has been judged.
struct Pieces {
    Arrangement cut;
    std::vector<QVector<int>> faces; // Both's, facing outward, by points.
    int facesOfA = 0;
    std::vector<int> trianglesOf;    // How many each face is cut into.
    std::vector<bool> isBent;
    std::vector<QVector3D> given;    // Where points that are vertices were.
    // 1 for a loop kept as it is, -1 for one turned over, 0 for one dropped.
    std::vector<int> kept;
    std::vector<QVector<int>> loopsOf; // Each face's loops.
    std::vector<int> wears;            // Each face's material, empty when there is only one.
    double scale = 1;

    bool assemble(double near, bool parted, ShapeResult *result, QVector<int> *worn) const;
};

// The parts of a mesh thinner than what counts as touching, such as the
// skin between two surfaces that nearly meet, taken out of it.
void dropSkins(PolyMesh *mesh, QSet<int> *faces, QVector<int> *worn, double near) {
    Groups parts(mesh->vertices.size());
    for (const Face face : std::as_const(mesh->faces))
        for (int corner : face)
            parts.join(face[0], corner);
    struct Part {
        double volume = 0, area = 0;
    };
    QHash<int, Part> known;
    const auto at = [&](int vertex) {
        const QVector3D v = mesh->vertices[vertex] - mesh->vertices[0];
        return Vec{v.x(), v.y(), v.z()};
    };
    for (const Face face : std::as_const(mesh->faces)) {
        Vec sum;
        for (qsizetype i = 1; i + 1 < face.size(); ++i)
            sum = sum + cross(at(face[i]) - at(face[0]), at(face[i + 1]) - at(face[0]));
        Part &part = known[parts.of(face[0])];
        part.volume += dot(sum, at(face[0])) / 6;
        part.area += length(sum) / 2;
    }
    PolyMesh left;
    left.vertices = mesh->vertices;
    QSet<int> chosen;
    QVector<int> wornLeft;
    for (int f = 0; f < mesh->faces.size(); ++f) {
        const Part part = known.value(parts.of(mesh->faces[f][0]));
        if (std::abs(part.volume) <= near * part.area / 2)
            continue;
        if (faces->contains(f))
            chosen.insert(int(left.faces.size()));
        left.faces << mesh->faces[f];
        wornLeft << worn->at(f);
    }
    if (left.faces.size() == mesh->faces.size())
        return;
    *mesh = withoutUnusedVertices(left);
    *faces = chosen;
    *worn = wornLeft;
}

// The pieces kept, tidied and made into polygons, taking points this near
// to touch, and keeping materials apart on a plane or not. False when they
// don't go together so. `worn` is the material of each face made.
bool Pieces::assemble(double near, bool parted, ShapeResult *result, QVector<int> *worn) const {
    // How far from a plane is still on it: less, so that points which stay
    // apart do so on the plane too.
    const double flat = near / 4;
    const std::vector<Loop> &loops = cut.loops;
    std::vector<Vec> places;
    for (int i = 0; i < cut.points.size(); ++i)
        places.push_back(cut.points[i].at);
    std::vector<std::vector<int>> walks;
    std::vector<Sheet> sheets;
    const auto addSheet = [&](int face, std::vector<int> corners) {
        Sheet sheet;
        sheet.solid = face < facesOfA ? 0 : 1;
        sheet.wears = wears.empty() ? 0 : wears[size_t(face)];
        sheet.corners = std::move(corners);
        sheets.push_back(sheet);
    };
    const auto addWalk = [&](std::vector<int> walk, int way) {
        sheets.back().way = way;
        if (way < 0)
            std::reverse(walk.begin() + 1, walk.end());
        sheets.back().loops.push_back(int(walks.size()));
        walks.push_back(walk);
    };
    for (int f = 0; f < int(faces.size()); ++f) {
        const QVector<int> &of = loopsOf[f];
        if (std::none_of(of.cbegin(), of.cend(), [&](int l) { return kept[l] != 0; }))
            continue;
        // A corner more in its outline would have a bent face drawn with
        // other triangles, so it has to have none.
        const bool whole = of.size() == trianglesOf[f] && std::all_of(of.cbegin(), of.cend(), [&](int l) {
            return kept[l] == kept[of[0]] && (!isBent[f] || loops[l].points.size() == 3);
        });
        addSheet(f, std::vector<int>(faces[f].cbegin(), faces[f].cend()));
        if (whole) {
            addWalk(sheets.back().corners, kept[of[0]]);
            continue;
        }
        sheets.back().whole = false;
        // One too bent to be put together again stays in triangles.
        if (isBent[f])
            sheets.pop_back();
        int last = -1;
        for (int l : of) {
            if (kept[l] == 0)
                continue;
            const int triangle = loops[l].triangle;
            if (isBent[f] && triangle != last) {
                const std::array<int, 3> &c = cut.triangles[triangle].corners;
                addSheet(f, {c[0], c[1], c[2]});
                sheets.back().whole = false;
                last = triangle;
            }
            addWalk(loops[l].points, kept[l]);
        }
    }
    std::vector<int> now;
    if (!tidy(&walks, &places, &now, near))
        return false;
    for (Sheet &sheet : sheets) {
        const std::vector<int> &corners = sheet.corners;
        Vec sum, centre;
        for (int &corner : sheet.corners) {
            corner = now[corner];
            centre = centre + places[corner] * (1.0 / corners.size());
        }
        for (size_t i = 1; i + 1 < corners.size(); ++i)
            sum = sum + cross(places[corners[i]] - places[corners[0]], places[corners[i + 1]] - places[corners[0]]);
        sheet.area = length(sum);
        sheet.normal = sum * (1 / std::max(sheet.area, 1e-300));
        sheet.offset = dot(sheet.normal, centre);
    }

    // Faces on the same plane that touch are worked out together, when they
    // are of different solids or back to back.
    std::vector<Box> boxes(sheets.size());
    for (size_t s = 0; s < sheets.size(); ++s)
        for (int walk : sheets[s].loops)
            for (int point : walks[walk])
                boxes[s].add(places[point], flat);
    Groups flats(sheets.size());
    const auto liesOn = [&](const Sheet &small, const Sheet &large) {
        return std::all_of(small.corners.begin(), small.corners.end(), [&](int corner) {
            return std::abs(dot(large.normal, places[corner]) - large.offset) <= flat;
        });
    };
    BoxTree(boxes).eachPair([&](int s, int t) {
        const Sheet &p = sheets[s], &q = sheets[t];
        const double facing = dot(p.normal, q.normal);
        if (std::abs(facing) < 0.99 || (p.solid == q.solid && facing > 0))
            return;
        if (p.area < q.area ? liesOn(p, q) : liesOn(q, p))
            flats.join(s, t);
    });
    std::vector<std::vector<int>> members(sheets.size());
    for (int s = 0; s < int(sheets.size()); ++s)
        members[flats.of(s)].push_back(s);

    std::vector<Region> regions;
    std::vector<Drawing> drawings;
    // The regions that some of the faces on one plane come to, added to `made`.
    const auto outline = [&](const std::vector<int> &together, const Sheet &plane, bool asTheyAre, std::vector<Region> *made) {
        const bool ofB = std::all_of(together.begin(), together.end(), [&](int s) { return sheets[s].solid == 1; });
        if (asTheyAre && together.size() == 1 && plane.whole) {
            const std::vector<int> &walk = walks[plane.loops[0]];
            if (walk.size() < 3)
                return true;
            if (QSet<int>(walk.begin(), walk.end()).size() == qsizetype(walk.size())) {
                made->push_back({{walk}, ofB, false, -1});
                return true;
            }
        }
        // The edges left when those walked both ways are taken away.
        QHash<Edge, int> sums;
        for (int s : together)
            for (int walk : sheets[s].loops)
                for (size_t i = 0; i < walks[walk].size(); ++i) {
                    const int from = walks[walk][i], to = walks[walk][(i + 1) % walks[walk].size()];
                    sums[edgeOf(from, to)] += from < to ? 1 : -1;
                }
        std::vector<std::pair<Edge, int>> edges;
        for (auto it = sums.cbegin(); it != sums.cend(); ++it)
            if (it.value() != 0)
                edges.push_back({it.key(), it.value()});
        if (edges.empty())
            return true;
        std::sort(edges.begin(), edges.end());
        const Vec n = plane.normal;
        const View view({Wide(n.x * 1048576), Wide(n.y * 1048576), Wide(n.z * 1048576)});
        Drawing drawing;
        for (const auto &[edge, sum] : edges) {
            for (int point : {edge.first, edge.second}) {
                const Vec at = places[point] - n * (dot(n, places[point]) - plane.offset);
                drawing.at.insert(point, {std::llround(at[view.right]), std::llround(at[view.up])});
            }
        }
        // The edges of the parts that face with the plane, then of those
        // that face against it, each with its part on the left.
        QHash<int, QVector<int>> outward, inward;
        for (size_t e = 0; e < edges.size(); ++e) {
            const auto [from, to] = edges[e].first;
            const auto [left, right] = drawing.windings(edges, e);
            if (left > 0 && right <= 0)
                outward[from] << to;
            if (right > 0 && left <= 0)
                outward[to] << from;
            if (left < 0 && right >= 0)
                inward[from] << to;
            if (right < 0 && left >= 0)
                inward[to] << from;
        }
        for (QHash<int, QVector<int>> *ways : {&outward, &inward}) {
            QVector<int> starts = ways->keys();
            std::sort(starts.begin(), starts.end());
            std::vector<std::vector<int>> outlines, holes;
            for (int start : std::as_const(starts)) {
                while (!(*ways)[start].isEmpty()) {
                    std::vector<int> walk;
                    int before = start, at = (*ways)[start].takeFirst();
                    walk.push_back(start);
                    while (at != start) {
                        QVector<int> &on = (*ways)[at];
                        if (on.isEmpty())
                            return false;
                        // The first way clockwise from where it came.
                        int best = 0;
                        for (int i = 1; i < on.size(); ++i) {
                            const auto clockwise = [&](int x, int y) {
                                // Whether x comes before y, from before.
                                const int sx = drawing.turn(at, before, x), sy = drawing.turn(at, before, y);
                                const auto half = [&](int s, int point) {
                                    if (s != 0)
                                        return s < 0 ? 0 : 2;
                                    const auto c = drawing.at[at], p = drawing.at[before], q = drawing.at[point];
                                    const bool back = Wide(p[0] - c[0]) * (q[0] - c[0]) + Wide(p[1] - c[1]) * (q[1] - c[1]) > 0;
                                    return back ? 3 : 1;
                                };
                                const int hx = half(sx, x), hy = half(sy, y);
                                return hx != hy ? hx < hy : drawing.turn(at, x, y) < 0;
                            };
                            if (clockwise(on[i], on[best]))
                                best = i;
                        }
                        walk.push_back(at);
                        before = at;
                        at = on.takeAt(best);
                    }
                    for (const std::vector<int> &loop : simpleLoops(walk)) {
                        const double area = drawing.area(loop);
                        if (area != 0)
                            (area > 0 ? outlines : holes).push_back(loop);
                    }
                }
            }
            const size_t first = made->size();
            for (const std::vector<int> &outline : outlines)
                made->push_back({{outline}, ofB, ways == &inward, int(drawings.size())});
            for (const std::vector<int> &hole : holes) {
                // Within the smallest outline round it: tried by an edge's
                // middle, as corners may touch.
                int home = -1;
                double smallest = 0;
                for (size_t r = first; r < made->size(); ++r) {
                    const std::vector<int> &outline = (*made)[r].loops[0];
                    std::vector<std::pair<Edge, int>> round{{{hole[0], hole[1]}, 0}};
                    for (size_t i = 0; i < outline.size(); ++i)
                        round.push_back({{outline[i], outline[(i + 1) % outline.size()]}, 1});
                    const double area = drawing.area(outline);
                    if (drawing.windings(round, 0).first > 0 && (home < 0 || area < smallest))
                        home = int(r), smallest = area;
                }
                if (home < 0)
                    return false;
                (*made)[size_t(home)].loops.push_back(hole);
            }
        }
        drawings.push_back(drawing);
        return true;
    };
    const auto byArea = [&](int s, int t) { return sheets[s].area < sheets[t].area; };
    for (const std::vector<int> &together : members) {
        if (together.empty())
            continue;
        const Sheet &plane = sheets[*std::max_element(together.begin(), together.end(), byArea)];
        std::vector<Region> joined;
        if (!outline(together, plane, true, &joined))
            return false;
        // By which way they face in the result, and their materials.
        std::map<int, std::vector<int>> up, down;
        for (int s : together)
            (dot(sheets[s].normal, plane.normal) * sheets[s].way > 0 ? up : down)[sheets[s].wears].push_back(s);
        // A region is made of what the largest of those that face its way is.
        const auto dress = [&](const std::vector<int> &of, std::vector<Region> *made) {
            for (Region &region : *made) {
                int from = -1;
                for (int s : of)
                    if ((dot(sheets[s].normal, plane.normal) * sheets[s].way < 0) == region.flipped && (from < 0 || byArea(from, s)))
                        from = s;
                region.wears = sheets[from < 0 ? *std::max_element(of.begin(), of.end(), byArea) : from].wears;
            }
        };
        dress(together, &joined);
        // A face as it was has no plane drawn for it: seen from behind or
        // not, it is its own.
        if (together.size() == 1)
            for (Region &region : joined)
                region.wears = plane.wears;
        if (parted && (up.size() > 1 || down.size() > 1)) {
            // Twice the area some of them come to, or less than 0.
            const auto areaOf = [&](const std::vector<int> &some, std::vector<Region> *made) {
                double area = 0;
                if (!outline(some, plane, false, made))
                    return -1.0;
                for (const Region &region : *made)
                    for (const std::vector<int> &loop : region.loops)
                        area += drawings[size_t(region.plane)].area(loop);
                return area;
            };
            double round = 0;
            for (int s : together)
                for (int walk : sheets[s].loops)
                    for (size_t i = 0; i < walks[walk].size(); ++i)
                        round += length(places[walks[walk][i]] - places[walks[walk][(i + 1) % walks[walk].size()]]);
            const double close = 2 * near * round;
            std::vector<std::vector<int>> groups;
            for (const auto &[number, some] : up)
                groups.push_back(some);
            const size_t ups = groups.size();
            // Two back to back take each other away, so one that faces the
            // other way goes with what it lies on, if with anything.
            for (const auto &[number, some] : down) {
                std::vector<int> alone;
                for (int s : some) {
                    size_t on = ups;
                    std::vector<Region> made;
                    const double own = ups > 0 ? areaOf({s}, &made) : 0;
                    for (size_t g = 0; g < ups && on == ups; ++g) {
                        std::vector<int> both = groups[g];
                        std::vector<Region> before, after;
                        const double was = areaOf(both, &before);
                        both.push_back(s);
                        if (areaOf(both, &after) < was + own - close)
                            on = g;
                    }
                    (on < ups ? groups[on] : alone).push_back(s);
                }
                if (!alone.empty())
                    groups.push_back(alone);
            }
            // One that lies on several materials would be left in part. Then
            // they come to more than all of them together do, and are
            // better kept as one.
            std::vector<Region> whole, apart;
            const double all = areaOf(together, &whole);
            double sum = 0;
            bool worked = all >= 0;
            for (const std::vector<int> &group : groups) {
                std::vector<Region> made;
                const double area = worked ? areaOf(group, &made) : -1;
                worked = worked && area >= 0;
                sum += area;
                dress(group, &made);
                apart.insert(apart.end(), made.begin(), made.end());
            }
            if (worked && std::abs(sum - all) <= close)
                joined = apart;
        }
        regions.insert(regions.end(), joined.begin(), joined.end());
    }

    // Points left in the middle of a straight edge, with nothing else there,
    // go.
    QHash<int, QSet<int>> neighbours;
    QHash<int, QVector<QPair<int, int>>> uses;
    for (int r = 0; r < int(regions.size()); ++r) {
        for (int l = 0; l < int(regions[r].loops.size()); ++l) {
            const std::vector<int> &loop = regions[r].loops[l];
            for (size_t i = 0; i < loop.size(); ++i) {
                const int from = loop[i], to = loop[(i + 1) % loop.size()];
                neighbours[from].insert(to);
                neighbours[to].insert(from);
                uses[from].append({r, l});
            }
        }
    }
    QVector<int> used = neighbours.keys();
    std::sort(used.begin(), used.end());
    for (int point : std::as_const(used)) {
        if (neighbours[point].size() != 2)
            continue;
        const int p = *neighbours[point].cbegin(), q = *std::next(neighbours[point].cbegin());
        const Vec along = places[q] - places[p], to = places[point] - places[p];
        const double t = dot(to, along) / std::max(1e-300, dot(along, along));
        if (t <= 0 || t >= 1 || length(along * t - to) > near || neighbours[p].contains(q))
            continue;
        const QVector<QPair<int, int>> &in = uses[point];
        if (std::any_of(in.cbegin(), in.cend(), [&](const QPair<int, int> &use) {
                return regions[use.first].loops[use.second].size() < 4;
            }))
            continue;
        for (const auto &[r, l] : in) {
            std::vector<int> &loop = regions[r].loops[l];
            loop.erase(std::find(loop.begin(), loop.end(), point));
        }
        neighbours[p].remove(point), neighbours[q].remove(point);
        neighbours[p].insert(q), neighbours[q].insert(p);
        neighbours.remove(point);
    }

    PolyMesh mesh;
    QSet<int> facesOfB;
    QVector<int> wearing;
    QHash<int, int> vertexOf;
    const auto vertex = [&](int point) {
        const auto known = vertexOf.constFind(point);
        if (known != vertexOf.constEnd())
            return *known;
        const Vec at = places[point] * (1 / scale);
        vertexOf.insert(point, int(mesh.vertices.size()));
        mesh.vertices << (point < int(given.size()) ? given[point] : QVector3D(float(at.x), float(at.y), float(at.z)));
        return int(mesh.vertices.size() - 1);
    };
    for (const Region &region : regions) {
        QVector<QVector<int>> outlines;
        for (const std::vector<int> &loop : region.loops)
            outlines << QVector<int>(loop.begin(), loop.end());
        QVector<QVector<int>> polygons = outlines;
        if (outlines.size() > 1) {
            const Drawing &drawing = drawings[region.plane];
            polygons = polygonsWithin(
                outlines, [&](int p, int q, int r) { return drawing.turn(p, q, r); },
                [&](int p, int q) { return drawing.distance(p, q); });
            if (polygons.isEmpty())
                return false;
        }
        for (QVector<int> &polygon : polygons) {
            if (region.flipped)
                std::reverse(polygon.begin(), polygon.end());
            for (int &corner : polygon)
                corner = vertex(corner);
            if (region.ofB)
                facesOfB.insert(int(mesh.faces.size()));
            mesh.faces << polygon;
            wearing << region.wears;
        }
    }
    separateTouchingEdges(&mesh);
    dropSkins(&mesh, &facesOfB, &wearing, near / scale);
    if (!isValidMesh(mesh) || (!mesh.faces.isEmpty() && !isClosedMesh(mesh)))
        return false;
    // No surface has moved by more than what counts as touching, nor been
    // turned inside out by it, or the tidying has lost something.
    double volume = 0, area = 0;
    for (size_t l = 0; l < loops.size(); ++l) {
        const std::vector<int> &p = loops[l].points;
        const Vec o = cut.points[p[0]].at;
        Vec sum;
        for (size_t i = 1; i + 1 < p.size(); ++i)
            sum = sum + cross(cut.points[p[i]].at - o, cut.points[p[i + 1]].at - o);
        volume += kept[l] * dot(sum, o) / 6;
        area += std::abs(kept[l]) * length(sum) / 2;
    }
    const double made = meshVolume(mesh) * scale * scale * scale;
    if (std::abs(made - volume) > near * area || (made <= 0 && !mesh.faces.isEmpty()))
        return false;
    result->mesh = mesh;
    result->faces = facesOfB;
    *worn = wearing;
    return true;
}

} // namespace

ShapeResult meshBoolean(const PolyMesh &a, const PolyMesh &b, BooleanKind kind) {
    const auto failed = [](const QString &why) {
        ShapeResult result;
        result.error = why;
        return result;
    };
    const std::array<const PolyMesh *, 2> solids{&a, &b};
    double extent = 0;
    for (int s = 0; s < 2; ++s) {
        const QString name = s == 0 ? "The first solid" : "The second solid";
        if (solids[s]->faces.isEmpty())
            return failed(name + " has no faces.");
        if (!isValidMesh(*solids[s]))
            return failed(name + " has a face that isn't a polygon of its vertices.");
        if (!isClosedMesh(*solids[s]))
            return failed(name + " is open: some of its edges have a face on one side only, so it has no inside. "
                                 "Close it first, such as by extruding a plane.");
        for (const QVector3D &v : solids[s]->vertices) {
            for (int i = 0; i < 3; ++i) {
                if (!std::isfinite(v[i]))
                    return failed(name + " has a vertex that isn't three numbers.");
                extent = std::max(extent, double(std::abs(v[i])));
            }
        }
    }
    if (extent == 0)
        return failed("The solids have no size.");
    Pieces pieces;
    const double scale = pieces.scale = std::ldexp(1.0, GridBits - 1 - std::ilogb(extent));

    // The solids' triangles.
    Arrangement &cut = pieces.cut;
    pieces.facesOfA = int(a.faces.size());
    constexpr int anyPart = std::numeric_limits<int>::max();
    const QVector<int> wornByA = partOfFaces(a, anyPart), wornByB = partOfFaces(b, anyPart);
    if (!wornByA.isEmpty() || !wornByB.isEmpty()) {
        for (int f = 0; f < a.faces.size(); ++f)
            pieces.wears.push_back(wornByA.value(f));
        for (int f = 0; f < b.faces.size(); ++f)
            pieces.wears.push_back(wornByB.value(f));
    }
    for (int s = 0; s < 2; ++s) {
        const PolyMesh &mesh = *solids[s];
        const double volume = meshVolume(mesh);
        std::vector<int> number;
        for (const QVector3D &v : mesh.vertices) {
            Point point;
            point.at = {std::round(v.x() * scale), std::round(v.y() * scale), std::round(v.z() * scale)};
            number.push_back(cut.points.add(point));
            if (number.back() == int(pieces.given.size()))
                pieces.given.push_back(v);
        }
        std::vector<QVector<QVector<int>>> drawn;
        for (int f = 0; f < mesh.faces.size(); ++f) {
            const Face corners = mesh.faces[f];
            QVector<int> face;
            for (int corner : corners)
                if (face.isEmpty() || face.last() != number[corner])
                    face << number[corner];
            while (face.size() > 1 && face.first() == face.last())
                face.removeLast();
            // The first corner stays first, and so the triangles the same.
            if (volume < 0 && !face.isEmpty())
                std::reverse(face.begin() + 1, face.end());
            const int index = int(pieces.faces.size());
            const size_t before = cut.triangles.size();
            Vec normal;
            for (qsizetype i = 1; i + 1 < face.size(); ++i)
                normal = normal + cross(cut.points[face[i]].at - cut.points[face[0]].at,
                                        cut.points[face[i + 1]].at - cut.points[face[0]].at);
            const double size = std::max(length(normal), 1e-300);
            pieces.isBent.push_back(std::any_of(face.cbegin(), face.cend(), [&](int point) {
                return std::abs(dot(normal, cut.points[point].at - cut.points[face[0]].at)) > Bent * size;
            }));
            QVector<QVector<int>> triangles;
            if (face.size() == 3) {
                triangles << face;
            } else if (pieces.isBent.back()) {
                if (drawn.empty())
                    drawn = drawnTriangles(mesh);
                for (const QVector<int> &corner : std::as_const(drawn[f])) {
                    QVector<int> triangle{number[corner[0]], number[corner[1]], number[corner[2]]};
                    if (volume < 0)
                        std::reverse(triangle.begin(), triangle.end());
                    triangles << triangle;
                }
            } else if (face.size() > 3 && length(normal) > 0) {
                const double largest = std::max({std::abs(normal.x), std::abs(normal.y), std::abs(normal.z)});
                const View view({Wide(normal.x / largest * 1024), Wide(normal.y / largest * 1024),
                                 Wide(normal.z / largest * 1024)});
                triangles = trianglesWithin(
                    {face},
                    [&](int p, int q, int r) { return turn(cut.points[p], cut.points[q], cut.points[r], view); },
                    [&](int p, int q) { return length(cut.points[p].at - cut.points[q].at); });
            }
            // A face too thin for that is a fan, whatever it covers:
            // where that is twice, once each way, it comes to nothing.
            if (triangles.isEmpty())
                for (qsizetype i = 1; i + 1 < face.size(); ++i)
                    triangles << QVector<int>{face[0], face[i], face[i + 1]};
            for (const QVector<int> &triangle : std::as_const(triangles))
                cut.addTriangle(triangle[0], triangle[1], triangle[2], index, s);
            pieces.trianglesOf.push_back(int(cut.triangles.size() - before));
            pieces.faces.push_back(face);
        }
    }
    cut.meet();
    cut.split();

    // Pieces beside each other along an edge nothing else reaches have the
    // same in front and behind, so one of them answers for all.
    const std::vector<Loop> &loops = cut.loops;
    QHash<Edge, QVector<QPair<int, bool>>> beside;
    for (int l = 0; l < int(loops.size()); ++l) {
        const std::vector<int> &p = loops[l].points;
        for (size_t i = 0; i < p.size(); ++i) {
            const int from = p[i], to = p[(i + 1) % p.size()];
            beside[edgeOf(from, to)].append({l, from < to});
        }
    }
    Groups patches(loops.size());
    for (const QVector<QPair<int, bool>> &sides : std::as_const(beside))
        if (sides.size() == 2 && sides[0].second != sides[1].second)
            patches.join(sides[0].first, sides[1].first);
    const auto combined = [kind](const std::array<int, 2> &count) {
        const bool inA = count[0] > 0, inB = count[1] > 0;
        return kind == BooleanKind::Union ? inA || inB : kind == BooleanKind::Difference ? inA && !inB : inA && inB;
    };
    std::vector<int> &kept = pieces.kept;
    kept.assign(loops.size(), 0);
    for (int l = 0; l < int(loops.size()); ++l) {
        const int patch = patches.of(l);
        if (patch < l) {
            kept[l] = kept[patch];
            continue;
        }
        const Arrangement::Sides sides = cut.sidesOf(loops[l]);
        if (sides.first == loops[l].triangle)
            kept[l] = int(combined(sides.back)) - int(combined(sides.front));
    }

    pieces.loopsOf.resize(pieces.faces.size());
    for (int l = 0; l < int(loops.size()); ++l)
        pieces.loopsOf[cut.triangles[loops[l].triangle].face] << l;

    ShapeResult result;
    QVector<int> worn;
    const bool done = std::any_of(std::begin(Nears), std::end(Nears), [&](double near) {
        return (!pieces.wears.empty() && pieces.assemble(near, true, &result, &worn)) || pieces.assemble(near, false, &result, &worn);
    });
    if (!done)
        return failed("These solids meet in a way that couldn't be worked out. Move one a little.");
    if (result.mesh.faces.isEmpty()) {
        result = failed(kind == BooleanKind::Intersection ? "The solids don't overlap, so they have nothing in common."
                                                          : "Nothing is left: the second solid covers the whole of the first.");
        result.nothing = true;
        return result;
    }
    carryByPlace({&a, &b}, &result.mesh);
    // Which face each came from is known here, where by place it can only be
    // guessed for those of the two solids that lie flush.
    if (!pieces.wears.empty())
        wearParts(&result.mesh, worn);
    return result;
}
