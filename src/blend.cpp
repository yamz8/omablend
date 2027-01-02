#include "blend.h"

#include <QJsonArray>
#include <QJsonObject>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <deque>
#include <memory>
#include <utility>
#include <vector>

#include "agentcommands.h"
#include "blendfield.h"
#include "curve.h"
#include "gridsurface.h"
#include "meshes.h"
#include "parallel.h"

namespace {
struct V3 {
    double x = 0, y = 0, z = 0;
    V3() = default;
    V3(double a, double b, double c) : x(a), y(b), z(c) {}
    explicit V3(const BlendVector &v) : x(v[0]), y(v[1]), z(v[2]) {}
    V3 operator+(const V3 &o) const { return {x + o.x, y + o.y, z + o.z}; }
    V3 operator-(const V3 &o) const { return {x - o.x, y - o.y, z - o.z}; }
    V3 operator*(double s) const { return {x * s, y * s, z * s}; }
    V3 operator-() const { return {-x, -y, -z}; }
    double operator[](int i) const { return i == 0 ? x : i == 1 ? y : z; }
    BlendVector array() const { return {x, y, z}; }
};
double dot(const V3 &a, const V3 &b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
double length(const V3 &a) { return std::sqrt(dot(a, a)); }
V3 times(const V3 &a, const V3 &b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
constexpr double nowhere = 1e300;

// Three axes, by which a place is turned into a part's own space.
struct Axes {
    V3 x{1, 0, 0}, y{0, 1, 0}, z{0, 0, 1};
    V3 into(const V3 &p) const { return {dot(x, p), dot(y, p), dot(z, p)}; }
    V3 from(const V3 &p) const { return x * p.x + y * p.y + z * p.z; }
};
// About Z, then X, then Y, as an object is turned.
Axes turned(const BlendVector &degrees) {
    const auto turn = [](double angle, double *sine, double *cosine) {
        *sine = std::sin(angle * M_PI / 180), *cosine = std::cos(angle * M_PI / 180);
    };
    double sx, cx, sy, cy, sz, cz;
    turn(degrees[0], &sx, &cx), turn(degrees[1], &sy, &cy), turn(degrees[2], &sz, &cz);
    Axes axes;
    axes.x = {cy * cz + sy * sx * sz, cx * sz, -sy * cz + cy * sx * sz};
    axes.y = {-cy * sz + sy * sx * cz, cx * cz, sy * sz + cy * sx * cz};
    axes.z = {sy * cx, -sx, cy * cx};
    return axes;
}

// A distance to a surface, below 0 inside, and the way it grows.
struct Away {
    double d = nowhere;
    V3 way;
};

// A shape whose distance is known.
struct Piece {
    enum Kind { Ball, Limb, Flat, Box };
    Kind kind = Ball;
    V3 at;         // The middle, or a limb's first end.
    Axes axes;     // Of a limb only x, the way along it.
    V3 half;       // A ball's radii; a box's halves, less its rounding.
    double length = 0, first = 0, last = 0; // A limb's, and its radii.
    double lean = 0, upright = 1;           // How a limb's side is turned towards its last end.
    double round = 0;
    // How far from an edge the way a box or a flat limb faces begins to turn.
    double turns = 0;

    // How long it takes to ask, as measured, a ball that is round being 10.
    int cost() const {
        switch (kind) {
        case Ball: return half.x == half.y && half.y == half.z ? 10 : 38;
        case Limb: return 13;
        case Flat: return 30;
        case Box: return 16;
        }
        return 10;
    }

    // The way the surface near a place faces, for the join that comes after.
    // That is the way out of it, but for an edge, where it goes from one side's
    // to the other's little by little: a fillet that runs over an edge would
    // else be another on either side of it, with a step between.
    V3 faces(const V3 &from, const V3 &way) const {
        if (!(turns > 0))
            return way;
        const V3 p = from - at;
        V3 sum;
        if (kind == Box) {
            const V3 own = axes.into(p);
            double n[3];
            for (int i = 0; i < 3; ++i)
                n[i] = std::copysign(std::max(0.0, std::abs(own[i]) - half[i] + turns), own[i]);
            sum = axes.from({n[0], n[1], n[2]});
        } else {
            double along;
            V3 out;
            const double far = across(p, &along, &out), middle = along - length / 2;
            // How thick it is there bounds it too, so that a cone's tip is let be.
            const double thick = first + (last - first) * std::clamp(along / length, 0.0, 1.0);
            const double end = std::max(0.0, std::abs(middle) - length / 2 + turns);
            const double side = std::max(0.0, along * lean + (far - first) * upright + std::min(turns, thick * upright));
            sum = axes.x * (std::copysign(end, middle) + side * lean) + out * (side * upright);
        }
        const double size = ::length(sum);
        return size > 0 ? sum * (1 / size) : way;
    }

    Away away(const V3 &p) const {
        switch (kind) {
        case Ball: return ball(p - at);
        case Limb: return limb(p - at);
        case Flat: return flat(p - at);
        case Box: return box(p - at);
        }
        return {};
    }

private:
    static Away sphere(const V3 &p, double radius) {
        const double far = ::length(p);
        return {far - radius, far > 0 ? p * (1 / far) : V3(0, 1, 0)};
    }
    // The nearest place q on it is where p - q is square to it: q = e y / (t + e)
    // along each axis, e being the squares of the radii, for the one t that
    // puts it on the surface. What that is about bends one way, and it is begun
    // at the side Newton's steps never leave.
    Away ball(const V3 &from) const {
        if (half.x == half.y && half.y == half.z)
            return sphere(from, half.x);
        const V3 p = axes.into(from);
        const double small = std::min({half.x, half.y, half.z}) * 1e-7;
        double e[3], y[3], t = -nowhere;
        for (int i = 0; i < 3; ++i) {
            e[i] = half[i] * half[i];
            y[i] = std::max(std::abs(p[i]), small);
            t = std::max(t, half[i] * y[i] - e[i]);
        }
        for (int step = 0; step < 40; ++step) {
            double sum = -1, slope = 0;
            for (int i = 0; i < 3; ++i) {
                const double part = half[i] * y[i] / (t + e[i]);
                sum += part * part, slope += part * part / (t + e[i]);
            }
            if (sum < 1e-13)
                break;
            t += sum / (2 * slope);
        }
        double q[3], n[3], norm = 0;
        for (int i = 0; i < 3; ++i) {
            q[i] = e[i] * y[i] / (t + e[i]);
            n[i] = q[i] / e[i];
            norm += n[i] * n[i];
        }
        norm = 1 / std::sqrt(norm);
        double d = 0;
        for (int i = 0; i < 3; ++i)
            n[i] *= norm, d += (y[i] - q[i]) * n[i];
        return {d, axes.from({std::copysign(n[0], p.x), std::copysign(n[1], p.y), std::copysign(n[2], p.z)})};
    }
    // How far along a limb a place is and how far from its middle line, and the
    // way out from that.
    double across(const V3 &p, double *along, V3 *out) const {
        *along = dot(p, axes.x);
        const V3 side = p - axes.x * *along;
        const double far = ::length(side);
        *out = far > 1e-12 * (first + last + length) ? side * (1 / far) : axes.y;
        return far;
    }
    Away limb(const V3 &p) const {
        if (length <= std::abs(first - last))
            return first >= last ? sphere(p, first) : sphere(p - axes.x * length, last);
        double along;
        V3 out;
        const double far = across(p, &along, &out), slid = along * upright - far * lean;
        if (slid <= 0)
            return sphere(p, first);
        if (slid >= length * upright)
            return sphere(p - axes.x * length, last);
        return {along * lean + far * upright - first, axes.x * lean + out * upright};
    }
    // The same with straight ends: the distance to its half section, less the
    // rounding.
    Away flat(const V3 &p) const {
        double along;
        V3 out;
        const double far = across(p, &along, &out);
        const double side = along * lean + (far - first) * upright;
        double a = 0, b = 0, d = nowhere; // The way, along and out.
        if (along >= 0 && along <= length && side <= 0) {
            d = side, a = lean, b = upright;
            if (-along > d)
                d = -along, a = -1, b = 0;
            if (along - length > d)
                d = along - length, a = 1, b = 0;
        } else {
            const auto nearest = [&](double x, double y) {
                const double away = std::hypot(along - x, far - y);
                if (away < d)
                    d = away, a = away > 0 ? (along - x) / away : lean, b = away > 0 ? (far - y) / away : upright;
            };
            nearest(0, std::min(far, first));
            nearest(length, std::min(far, last));
            const double wide = last - first, share = std::clamp((along * length + (far - first) * wide) / std::max(length * length + wide * wide, 1e-300), 0.0, 1.0);
            nearest(length * share, first + wide * share);
        }
        return {d - round, axes.x * a + out * b};
    }
    Away box(const V3 &from) const {
        const V3 p = axes.into(from);
        double q[3], n[3] = {0, 0, 0}, sum = 0;
        int most = 0;
        for (int i = 0; i < 3; ++i) {
            q[i] = std::abs(p[i]) - half[i];
            if (q[i] > q[most])
                most = i;
            sum += q[i] > 0 ? q[i] * q[i] : 0;
        }
        double d = q[most];
        if (sum > 0) {
            d = std::sqrt(sum);
            for (int i = 0; i < 3; ++i)
                n[i] = std::copysign(std::max(q[i], 0.0) / d, p[i]);
        } else {
            n[most] = std::copysign(1.0, p[most]);
        }
        return {d - round, axes.from({n[0], n[1], n[2]})};
    }
};

// What is known of a place while the parts are joined one after another: the
// distance, the way it grows, and the way the surface there faces, which
// changes from one part's to the other's over a while even where they are
// joined with no softness at all.
struct Joined {
    double d = nowhere;
    V3 way, faces;
    Joined turnedRound() const { return {-d, -way, -faces}; }
};
// Two solids as one, the corner between them filled by a ball of this radius
// rolled along it: its middle is where both are that far off. The ways the two
// face say how sharp the corner is, so surfaces that run on into one another
// aren't swollen where they meet.
Joined joined(const Joined &a, const Joined &b, double radius, double over) {
    Joined all = a.d <= b.d ? a : b;
    const double u = radius - a.d, v = radius - b.d;
    if (radius > 0 && u > 0 && v > 0) {
        const double turn = std::clamp(dot(a.faces, b.faces), 0.0, 1.0);
        if (turn < 1 - 1e-12 && v > turn * u && u > turn * v) {
            all.d = radius - std::sqrt(((u - v) * (u - v) + 2 * (1 - turn) * u * v) / ((1 - turn) * (1 + turn)));
            const V3 way = a.way * (u - turn * v) + b.way * (v - turn * u);
            const double size = length(way);
            if (size > 0)
                all.way = way * (1 / size);
        }
    }
    if (over > 0) {
        const double t = std::clamp((b.d - a.d) / over, -1.0, 1.0), share = 0.5 + 0.25 * t * (3 - t * t);
        all.faces = a.faces * share + b.faces * (1 - share);
    }
    return all;
}

// One piece of a part as it is or mirrored, which is what a place is asked about.
struct Entry {
    int copy, piece;
};

class Field {
public:
    struct Copy {
        int part;
        V3 flip;
        int first, count; // Its pieces.
    };
    struct Part {
        bool cut;
        double soft, over;
    };
    std::vector<Piece> pieces;
    std::vector<Copy> copies;
    std::vector<Part> parts;
    double soft = 0; // The largest there is.

    explicit Field(const Blend &blend) {
        for (const BlendPart &part : blend.parts)
            soft = std::max(soft, part.soft >= 0 ? part.soft : blend.soft);
        for (const BlendPart &part : blend.parts) {
            const double own = part.soft >= 0 ? part.soft : blend.soft;
            parts.push_back({part.cut, own, own});
            const int first = int(pieces.size());
            add(part);
            for (int sides = 0; sides < 8; ++sides)
                if (!(sides & ~part.mirror))
                    copies.push_back({int(parts.size()) - 1, {sides & 1 ? -1.0 : 1.0, sides & 2 ? -1.0 : 1.0, sides & 4 ? -1.0 : 1.0}, first, int(pieces.size()) - first});
        }
        // The way the whole faces turns as slowly as the softest join yet to
        // come is wide. Any quicker, and that join's fillet would grow from
        // nothing to all of itself within a small part of its own width, which
        // makes a cliff of it with a ragged rim.
        double later = 0;
        for (size_t i = parts.size(); i-- > 0;)
            later = parts[i].over = std::max(later, parts[i].soft);
        for (const Piece &piece : pieces) {
            // A hair more, for what is lost in rounding.
            Round round{piece.at, piece.kind == Piece::Ball ? std::max({piece.half.x, piece.half.y, piece.half.z}) : length(piece.half) + piece.round};
            if (piece.kind == Piece::Limb || piece.kind == Piece::Flat) {
                round.at = piece.at + piece.axes.x * (piece.length / 2);
                round.radius = piece.length / 2 + std::max(piece.first, piece.last) + piece.round;
            }
            round.radius *= 1 + 1e-9;
            rounds.push_back(round);
        }
        for (const Copy &copy : copies)
            for (int k = copy.first; k < copy.first + copy.count; ++k) {
                Piece &piece = pieces[size_t(k)];
                const double over = parts[size_t(copy.part)].over;
                // No farther than to its middle, where the other side's begins.
                if (piece.kind == Piece::Box)
                    piece.turns = std::min({over, piece.half.x, piece.half.y, piece.half.z});
                else if (piece.kind == Piece::Flat)
                    piece.turns = std::min(over, piece.length / 2);
            }
    }

    // Whether all of a ball is this far from a place or farther, which is
    // quicker to tell than how far what is in it is.
    struct Round {
        V3 at;
        double radius = 0;
        bool beyond(const V3 &p, double reach) const {
            const V3 to = p - at;
            const double least = reach + radius;
            return least <= 0 || dot(to, to) >= least * least;
        }
    };
    std::vector<Round> rounds; // About each piece.

    std::vector<Entry> all() const {
        std::vector<Entry> entries;
        for (int copy = 0; copy < int(copies.size()); ++copy)
            for (int i = 0; i < copies[size_t(copy)].count; ++i)
                entries.push_back({copy, copies[size_t(copy)].first + i});
        return entries;
    }

    // A place asked of these pieces, which are in order. `nearest` gets the
    // part whose own surface is nearest.
    Joined at(const std::vector<Entry> &entries, const V3 &p, int *nearest = nullptr) const {
        Joined whole;
        double least = nowhere;
        for (size_t i = 0; i < entries.size();) {
            const int number = copies[size_t(entries[i].copy)].part;
            const Part &part = parts[size_t(number)];
            Joined own;
            while (i < entries.size() && copies[size_t(entries[i].copy)].part == number) {
                const int side = entries[i].copy;
                const V3 &flip = copies[size_t(side)].flip;
                const V3 there = times(p, flip);
                Away near;
                const Piece *piece = nullptr;
                const size_t begin = i;
                while (i < entries.size() && entries[i].copy == side)
                    ++i;
                const auto ask = [&](size_t k) {
                    const Piece &other = pieces[size_t(entries[k].piece)];
                    if (const Away one = other.away(there); one.d < near.d)
                        near = one, piece = &other;
                };
                // The one whose middle is nearest first: few of a path's others
                // have to be asked then.
                size_t likely = begin;
                if (i - begin > 1) {
                    double close = nowhere;
                    for (size_t k = begin; k < i; ++k)
                        if (const V3 to = there - rounds[size_t(entries[k].piece)].at; dot(to, to) < close)
                            close = dot(to, to), likely = k;
                }
                ask(likely);
                for (size_t k = begin; k < i; ++k)
                    if (k != likely && !rounds[size_t(entries[k].piece)].beyond(there, near.d))
                        ask(k);
                if (nearest && std::abs(near.d) < least)
                    least = std::abs(near.d), *nearest = number;
                const Joined one{near.d, times(near.way, flip), piece ? times(piece->faces(there, near.way), flip) : V3()};
                own = own.d == nowhere ? one : joined(own, one, part.soft, part.over);
            }
            if (whole.d == nowhere)
                whole = part.cut ? whole : own;
            else
                whole = part.cut ? joined(whole.turnedRound(), own, part.soft, part.over).turnedRound() : joined(whole, own, part.soft, part.over);
        }
        return whole;
    }

    // The two ends of what is added, and how much farther a fillet may go.
    void bounds(V3 *low, V3 *high, double *beyond) const {
        double a[3] = {nowhere, nowhere, nowhere}, b[3] = {-nowhere, -nowhere, -nowhere};
        int adding = 0;
        for (const Copy &copy : copies) {
            if (parts[size_t(copy.part)].cut)
                continue;
            ++adding;
            for (int k = copy.first; k < copy.first + copy.count; ++k) {
                const Piece &piece = pieces[size_t(k)];
                for (int i = 0; i < 3; ++i) {
                    double from, to;
                    if (piece.kind == Piece::Ball || piece.kind == Piece::Box) {
                        const double x = piece.axes.x[i] * piece.half.x, y = piece.axes.y[i] * piece.half.y, z = piece.axes.z[i] * piece.half.z;
                        const double reach = piece.kind == Piece::Ball ? std::sqrt(x * x + y * y + z * z) : std::abs(x) + std::abs(y) + std::abs(z) + piece.round;
                        from = piece.at[i] - reach, to = piece.at[i] + reach;
                    } else {
                        const double end = piece.at[i] + piece.axes.x[i] * piece.length;
                        from = std::min(piece.at[i] - piece.first, end - piece.last) - piece.round;
                        to = std::max(piece.at[i] + piece.first, end + piece.last) + piece.round;
                    }
                    if (copy.flip[i] < 0)
                        from = -from, to = -to, std::swap(from, to);
                    a[i] = std::min(a[i], from), b[i] = std::max(b[i], to);
                }
            }
        }
        *low = {a[0], a[1], a[2]}, *high = {b[0], b[1], b[2]};
        *beyond = adding > 1 ? soft * (1 - 1 / std::sqrt(double(adding))) : 0;
    }

private:
    void limb(const V3 &from, const V3 &to, double first, double last, bool flat, double round) {
        Piece piece;
        piece.kind = flat ? Piece::Flat : Piece::Limb;
        const V3 along = to - from;
        piece.length = length(along);
        piece.axes.x = piece.length > 0 ? along * (1 / piece.length) : V3(0, 1, 0);
        // Any way square to it.
        const V3 x = piece.axes.x, other = std::abs(x.x) < 0.6 ? V3(1, 0, 0) : V3(0, 1, 0);
        const V3 side = other - x * dot(other, x);
        piece.axes.y = side * (1 / length(side));
        piece.at = from;
        if (flat) {
            // All of it drawn in by the rounding, which is put on again after.
            const double slope = piece.length > 0 ? (last - first) / piece.length : 0, steep = std::sqrt(1 + slope * slope);
            // No more than it has room for at either end.
            round = std::max(0.0, std::min({round, piece.length / 2, first / (steep - slope), last / (steep + slope)}));
            piece.at = from + x * round;
            piece.length = std::max(0.0, piece.length - 2 * round);
            piece.first = std::max(0.0, first + slope * round - round * steep);
            piece.last = std::max(0.0, last - slope * round - round * steep);
            piece.round = round;
            piece.upright = 1 / steep, piece.lean = -slope / steep;
        } else {
            piece.first = first, piece.last = last;
            if (piece.length > std::abs(first - last)) {
                piece.lean = (first - last) / piece.length;
                piece.upright = std::sqrt(1 - piece.lean * piece.lean);
            }
        }
        pieces.push_back(piece);
    }

    void add(const BlendPart &part) {
        const Axes axes = turned(part.rotation);
        const V3 at(part.at);
        const auto place = [&](const BlendVector &p) { return at + axes.from(V3(p)); };
        switch (part.shape) {
        case BlendPart::Ball: {
            Piece piece;
            piece.kind = Piece::Ball, piece.at = at, piece.axes = axes, piece.half = V3(part.size);
            pieces.push_back(piece);
            return;
        }
        case BlendPart::Box: {
            Piece piece;
            piece.kind = Piece::Box, piece.at = at, piece.axes = axes;
            const double shortest = *std::min_element(part.size.begin(), part.size.end());
            piece.round = std::min(part.round >= 0 ? part.round : shortest / 10, shortest / 2);
            piece.half = V3(part.size) * 0.5 - V3(1, 1, 1) * piece.round;
            pieces.push_back(piece);
            return;
        }
        case BlendPart::Limb: {
            const double first = part.radius(0), last = part.radius(1);
            const double shortest = std::min(length(V3(part.points[1]) - V3(part.points[0])), 2 * std::max(first, last));
            limb(place(part.points[0]), place(part.points[1]), first, last, part.flat, part.round >= 0 ? part.round : shortest / 10);
            return;
        }
        case BlendPart::Path: break;
        }
        // Smoothly through the points as a curve goes, and so that its width
        // changes smoothly too and is never more or less than at the two
        // points it is between.
        constexpr int steps = 8;
        const qsizetype count = part.points.size();
        Curve curve;
        for (const BlendVector &p : part.points) {
            curve.points << CurvePoint();
            curve.points.last().at = {float(p[0]), float(p[1]), float(p[2])};
        }
        const QVector<CurveHandles> handles = curveHandles(curve);
        std::vector<double> gap(static_cast<size_t>(count)), slope(static_cast<size_t>(count));
        for (qsizetype i = 0; i + 1 < count; ++i)
            gap[size_t(i)] = std::max(length(V3(part.points[i + 1]) - V3(part.points[i])), 1e-300);
        for (qsizetype i = 1; i + 1 < count; ++i) {
            const double before = (part.radius(i) - part.radius(i - 1)) / gap[size_t(i - 1)], after = (part.radius(i + 1) - part.radius(i)) / gap[size_t(i)];
            slope[size_t(i)] = before * after > 0 ? 2 * before * after / (before + after) : 0;
        }
        slope.front() = (part.radius(1) - part.radius(0)) / gap[0];
        slope[size_t(count - 1)] = (part.radius(count - 1) - part.radius(count - 2)) / gap[size_t(count - 2)];
        const auto vector = [](const QVector3D &v) { return V3(double(v.x()), double(v.y()), double(v.z())); };
        V3 last = V3(part.points[0]);
        double width = part.radius(0);
        for (qsizetype i = 0; i + 1 < count; ++i) {
            const V3 a(part.points[i]), d(part.points[i + 1]), b = a + vector(handles[i].out), c = d + vector(handles[i + 1].in);
            const double from = part.radius(i), to = part.radius(i + 1), long_ = gap[size_t(i)];
            const int pieces = count == 2 ? 1 : steps;
            for (int s = 1; s <= pieces; ++s) {
                const double t = double(s) / pieces, r = 1 - t;
                const V3 next = a * (r * r * r) + b * (3 * r * r * t) + c * (3 * r * t * t) + d * (t * t * t);
                const double wide = std::max(0.0, from * (1 + 2 * t) * r * r + to * t * t * (3 - 2 * t) + long_ * t * r * (slope[size_t(i)] * r - slope[size_t(i + 1)] * t));
                limb(place(last.array()), place(next.array()), width, wide, false, 0);
                last = next, width = wide;
            }
        }
    }
};

QString numberText(double value) { return QString::number(value, 'g', 3); }
// Rounded up to three figures, so that what is told is enough.
QString enough(double value) {
    const double unit = std::pow(10, std::floor(std::log10(value)) - 2);
    return QString::number(std::ceil(value / unit) * unit, 'g', 6);
}

// The most places of the grid, which is what the memory goes by, and blocks of
// it that may hold surface: with more there are more faces than may be. And the
// most work: what every block asks, by Piece::cost(), for that is what the time
// goes by. Many parts in one place, each with a say in the same fillet, reach
// it long before there are too many faces.
constexpr double mostNodes = 3e8;
constexpr qint64 mostBlocks = 40000, mostWork = 16000000;
constexpr int side = 8; // Of a block, in nodes.
// Searching asks a cube once, and a block that is found asks some this many times.
constexpr qint64 asksOfBlock = 500;

// Finds which nodes of the grid are inside, asking only near the surface.
class Mesher {
public:
    Mesher(const Field &field, double detail) : m_field(field), m_detail(detail) {}

    PolyMesh made(QVector<int> *seen, QString *why, bool quick = false) {
        double from, to;
        if (!lay(&from, &to)) {
            const double off = std::max(std::abs(from), std::abs(to));
            *why = QString("a detail of %1 is too fine %2 from the object's own origin, where the blend is: give at least %3, or put the parts near [0, 0, 0] and place the object with its position")
                       .arg(numberText(m_detail), numberText(off), enough(off / 9e6));
            return {};
        }
        if (m_total > mostNodes || !find()) {
            *why = QString("a detail of %1 is too fine for a blend %2 across with these parts: one has at most %3 faces, and fewer where many parts are in one place: give at least about %4")
                       .arg(numberText(m_detail), numberText(m_across)).arg(Blend::maxFaces).arg(enough(fitting(m_detail)));
            return {};
        }
        if (const qint64 faces = crossings(); faces > Blend::maxFaces) {
            *why = QString("a detail of %1 makes %2 faces, and a blend has at most %3: give at least about %4")
                       .arg(numberText(m_detail)).arg(faces).arg(Blend::maxFaces)
                       .arg(enough(fitting(m_detail * std::sqrt(double(faces) / Blend::maxFaces) * 1.02)));
            return {};
        }

        PolyMesh mesh = gridSurface(&m_nodes, [&](int axis, const std::array<int, 3> &node, bool) {
            std::array<int, 3> next = node;
            ++next[size_t(axis)];
            const float a = value(node), b = value(next);
            return float(node[size_t(axis)]) + ((a < 0) != (b < 0) ? std::clamp(a / (a - b), 0.001f, 0.999f) : 0.5f);
        });
        if (!mesh.isEmpty())
            settle(&mesh, seen, quick);
        return mesh;
    }

    // How many places the grid has, or 0 where it can't be laid.
    double places() {
        double from, to;
        return lay(&from, &to) ? m_total : 0;
    }

private:
    struct Block {
        std::array<int, 3> at; // In blocks.
        std::vector<Entry> asked;
        std::unique_ptr<std::array<float, side * side * side>> values;
    };

    // The grid about all of it. False where it is too far from the origin for
    // cells as small as these, with the two ends of the axis that is.
    bool lay(double *from, double *to) {
        V3 low, high;
        double beyond;
        m_field.bounds(&low, &high, &beyond);
        m_across = std::max({high.x - low.x, high.y - low.y, high.z - low.z});
        m_total = 1;
        std::array<double, 3> count;
        for (int i = 0; i < 3; ++i) {
            *from = low[i] - beyond, *to = high[i] + beyond;
            if (std::max(std::abs(*from), std::abs(*to)) / m_detail > 1e7)
                return false;
            // Whole blocks, so that the same places are asked wherever it ends.
            const double first = std::floor(std::floor(*from / m_detail - 3) / side) * side;
            count[size_t(i)] = (std::floor((*to / m_detail + 3) / side) + 1) * side - first;
            m_first[size_t(i)] = qint64(first);
            m_total *= count[size_t(i)];
        }
        if (m_total <= mostNodes)
            for (size_t i = 0; i < 3; ++i) {
                m_nodes.count[i] = int(count[i]);
                m_blocks[i] = int(count[i] / side);
            }
        return true;
    }

    // How many times wider the cells have to be for it to be no more than it
    // may, about: 1 or less when it is. Only searched for, which takes next to
    // nothing beside making it. 0 when it is so much that it wasn't counted.
    double over() {
        double from, to;
        if (!lay(&from, &to))
            return std::max(std::abs(from), std::abs(to)) / m_detail / 9e6;
        if (m_total > mostNodes)
            return std::cbrt(m_total / mostNodes);
        m_planned = true;
        find();
        return m_tooMany ? 0 : std::sqrt(std::max(double(m_blocksFound) / double(mostBlocks), double(m_work) / double(mostWork)));
    }

    // The least detail from this one on that isn't too much work, near enough, of
    // three figures as it is told. Each is tried, as what a block asks doesn't go
    // by its size alone.
    double workable(double detail) const {
        detail = enough(detail).toDouble();
        bool leapt = false;
        for (int i = 0; i < 60; ++i) {
            const double times = Mesher(m_field, detail).over();
            if (times > 0 && times <= 1) {
                const double less = enough(detail * times * 1.04).toDouble();
                if (const double then = leapt && less < detail ? Mesher(m_field, less).over() : 0; then > 0 && then <= 1)
                    detail = less;
                break;
            }
            leapt = times == 0;
            detail = enough(detail * (leapt ? 1.6 : std::max(1.02, times * 1.01))).toDouble();
        }
        return detail;
    }
    // The same, with no more faces than there may be.
    double fitting(double detail) const {
        detail = workable(detail);
        // The faces it makes then, told by those of a coarser one, though not of
        // one so coarse that it loses the thinnest part.
        double thin = nowhere;
        for (const Piece &piece : m_field.pieces)
            thin = std::min(thin, piece.kind == Piece::Limb || piece.kind == Piece::Flat ? std::max(piece.first, piece.last) + piece.round
                                                                                         : std::min({piece.half.x, piece.half.y, piece.half.z}) + piece.round);
        const double sampled = detail * std::clamp(thin / (2.5 * detail), 1.0, 3.0);
        Mesher sample(m_field, sampled);
        double from, to;
        if (sample.lay(&from, &to) && sample.m_total <= mostNodes && sample.find())
            if (const double wider = sampled * std::sqrt(double(sample.crossings()) / Blend::maxFaces) * 1.03; wider > detail)
                detail = workable(wider);
        return detail;
    }

    // The edges of the grid that go through the surface, each of which is a face.
    qint64 crossings() const {
        std::atomic<qint64> sum{0};
        share(m_found.size(), [&](size_t i, int) {
            const std::array<int, 3> &at = m_found[i].at;
            qint64 own = 0;
            for (int z = at[2] * side; z < (at[2] + 1) * side; ++z)
                for (int y = at[1] * side; y < (at[1] + 1) * side; ++y)
                    for (int x = at[0] * side; x < (at[0] + 1) * side; ++x) {
                        const bool in = m_nodes.isIn(m_nodes.at(x, y, z));
                        own += x + 1 < m_nodes.count[0] && in != m_nodes.isIn(m_nodes.at(x + 1, y, z));
                        own += y + 1 < m_nodes.count[1] && in != m_nodes.isIn(m_nodes.at(x, y + 1, z));
                        own += z + 1 < m_nodes.count[2] && in != m_nodes.isIn(m_nodes.at(x, y, z + 1));
                    }
            sum += own;
        });
        return sum;
    }

    V3 place(double x, double y, double z) const {
        return V3(double(m_first[0]) + x + 0.5, double(m_first[1]) + y + 0.5, double(m_first[2]) + z + 0.5) * m_detail;
    }
    size_t numberOf(const std::array<int, 3> &block) const { return size_t(block[0]) + size_t(m_blocks[0]) * (size_t(block[1]) + size_t(m_blocks[1]) * size_t(block[2])); }

    // The pieces that have a say anywhere within `reach` of a place. One left
    // out is farther than any softness goes, twice over, or has another of its
    // own part nearer all the way.
    std::vector<Entry> near(const std::vector<Entry> &from, const V3 &middle, double reach, std::vector<double> *far) const {
        std::vector<Entry> kept;
        std::vector<double> away(from.size());
        far->clear();
        const double heard = std::max(2 * m_field.soft, 2 * m_detail);
        for (size_t i = 0; i < from.size();) {
            size_t end = i;
            const Field::Copy &copy = m_field.copies[size_t(from[i].copy)];
            const V3 there = times(middle, copy.flip);
            double least = nowhere;
            for (; end < from.size() && from[end].copy == from[i].copy; ++end)
                least = std::min(least, away[end] = m_field.pieces[size_t(from[end].piece)].away(there).d);
            if (least - reach < heard) {
                for (size_t k = i; k < end; ++k)
                    if (away[k] <= least + 2 * reach)
                        kept.push_back(from[k]);
                far->resize(kept.size(), least);
            }
            i = end;
        }
        return kept;
    }

    void fill(const std::array<int, 3> &from, int size) {
        if (m_planned)
            return;
        for (int z = from[2]; z < std::min(from[2] + size, m_nodes.count[2]); ++z)
            for (int y = from[1]; y < std::min(from[1] + size, m_nodes.count[1]); ++y)
                for (int x = from[0]; x < std::min(from[0] + size, m_nodes.count[0]); x += side)
                    put(x, y, z, 0xff);
    }
    // Eight nodes along x. Several threads may have some of one word.
    void put(int x, int y, int z, quint64 bits) {
        const qint64 node = m_nodes.at(x, y, z);
        quint64 *word = &m_nodes.in[size_t(node >> 6)];
        __atomic_fetch_and(word, ~(quint64(0xff) << (node & 63)), __ATOMIC_RELAXED);
        __atomic_fetch_or(word, bits << (node & 63), __ATOMIC_RELAXED);
    }

    // Halves a cube of nodes until all of it is told to be inside or outside, or
    // it is a block the surface may go through.
    void halve(const std::array<int, 3> &from, int size, const std::vector<Entry> &asked, std::vector<Block> *found) {
        if (m_tooMany || from[0] >= m_nodes.count[0] || from[1] >= m_nodes.count[1] || from[2] >= m_nodes.count[2])
            return;
        const V3 middle = place(from[0] + size / 2.0, from[1] + size / 2.0, from[2] + size / 2.0);
        // To the nodes one beyond, as the cells there are between.
        const double half = size / 2.0 * std::sqrt(3.0) * m_detail * 1.0001;
        std::vector<double> far;
        std::vector<Entry> kept = near(asked, middle, half + 3.5 * m_detail, &far);
        if ((m_searched += costOf(asked) + costOf(kept)) > mostWork * asksOfBlock / 10)
            m_tooMany = true;
        const double soft = m_field.soft;
        double sum = 0;
        bool outside = true, inside = false, cut = false;
        for (size_t i = 0; i < kept.size(); ++i) {
            if (i && kept[i].copy == kept[i - 1].copy)
                continue;
            const double least = far[i] - half;
            if (m_field.parts[size_t(m_field.copies[size_t(kept[i].copy)].part)].cut) {
                cut |= least < soft || least <= 0;
                continue;
            }
            inside |= far[i] < -half;
            if (least < soft || least <= 0)
                sum += (soft - least) * (soft - least), outside &= least > 0;
        }
        // Fillets reach no farther out than this, however many parts meet.
        if (outside && (sum <= 0 || sum < soft * soft))
            return;
        if (inside && !cut)
            return fill(from, size);
        if (const double here = m_field.at(kept, middle).d; std::abs(here) > 1.6 * half) {
            // Nearly a distance, so this is all but sure; spread() sees to the rest.
            if (here < 0)
                fill(from, size);
            return;
        }
        if (size > side) {
            const int next = size / 2;
            for (int k = 0; k < 8; ++k)
                halve({from[0] + (k & 1 ? next : 0), from[1] + (k & 2 ? next : 0), from[2] + (k & 4 ? next : 0)}, next, kept, found);
            return;
        }
        count(kept);
        if (m_planned)
            return;
        found->push_back({{from[0] / side, from[1] / side, from[2] / side}, std::move(kept), nullptr});
    }
    // Of a path's many pieces few are asked in full, and the others are passed
    // over for some third of the time.
    int costOf(const std::vector<Entry> &asked) const {
        int sum = 0;
        for (size_t i = 0; i < asked.size(); ++i)
            sum += i && asked[i].copy == asked[i - 1].copy ? 4 : m_field.pieces[size_t(asked[i].piece)].cost();
        return sum;
    }
    void count(const std::vector<Entry> &asked) {
        // Many times too much is counted too when it is only to know by how much.
        // The few blocks that spread() finds are let go beyond, as what was
        // planned can't know of them.
        const double times = m_planned ? 16 : m_spreading ? 2 : 1;
        const qint64 blocks = ++m_blocksFound, work = m_work += costOf(asked);
        if (double(blocks) > double(mostBlocks) * times || double(work) > double(mostWork) * times)
            m_tooMany = true;
    }

    void ask(Block *block) {
        auto values = std::make_unique<std::array<float, side * side * side>>();
        bool in = false, out = false;
        float least = float(nowhere);
        for (int z = 0, i = 0; z < side; ++z)
            for (int y = 0; y < side; ++y) {
                quint64 bits = 0;
                for (int x = 0; x < side; ++x, ++i) {
                    const float d = float(std::clamp(m_field.at(block->asked, place(block->at[0] * side + x, block->at[1] * side + y, block->at[2] * side + z)).d, -1e30, 1e30));
                    (*values)[size_t(i)] = d;
                    bits |= quint64(d < 0) << x;
                    (d < 0 ? in : out) = true;
                    least = std::min(least, std::abs(d));
                }
                put(block->at[0] * side, block->at[1] * side + y, block->at[2] * side + z, bits);
            }
        if ((in && out) || double(least) < 3 * m_detail)
            block->values = std::move(values);
    }

    template <typename Work>
    static void share(size_t count, const Work &work) {
        std::atomic<size_t> next{0};
        inRuns(std::min<qsizetype>(mostRuns(), qsizetype(count)), 1, [&](qsizetype, qsizetype, int run) {
            for (size_t i = next++; i < count; i = next++)
                work(i, run);
        });
    }

    // False when it is too much.
    bool find() {
        constexpr int large = 64;
        if (!m_planned) {
            m_nodes.in.assign(size_t(m_nodes.total() / 64 + 1), 0);
            m_slots.assign(size_t(m_blocks[0]) * size_t(m_blocks[1]) * size_t(m_blocks[2]), -1);
        }
        std::vector<std::array<int, 3>> cubes;
        for (int z = 0; z < m_nodes.count[2]; z += large)
            for (int y = 0; y < m_nodes.count[1]; y += large)
                for (int x = 0; x < m_nodes.count[0]; x += large)
                    cubes.push_back({x, y, z});
        const std::vector<Entry> all = m_field.all();
        std::vector<std::vector<Block>> found(cubes.size());
        share(cubes.size(), [&](size_t i, int) { halve(cubes[i], large, all, &found[i]); });
        if (m_tooMany)
            return false;
        std::vector<Block> wave;
        for (auto &part : found)
            std::move(part.begin(), part.end(), std::back_inserter(wave));
        while (!wave.empty()) {
            share(wave.size(), [&](size_t i, int) { ask(&wave[i]); });
            const size_t begun = m_found.size();
            for (Block &block : wave) {
                m_slots[numberOf(block.at)] = int(m_found.size());
                m_found.push_back(std::move(block));
            }
            m_spreading = true;
            wave = spread(begun, all);
            if (m_tooMany)
                return false;
        }
        return true;
    }

    // The blocks beside these that the surface goes on into though they were
    // passed over: with them there is no way out of the mesh.
    std::vector<Block> spread(size_t begun, const std::vector<Entry> &all) {
        std::vector<size_t> beside;
        for (size_t i = begun; i < m_found.size(); ++i) {
            const std::array<int, 3> at = m_found[i].at;
            for (size_t axis = 0; axis < 3; ++axis)
                for (const int way : {-1, 1}) {
                    std::array<int, 3> next = at;
                    next[axis] += way;
                    if (next[axis] < 0 || next[axis] >= m_blocks[axis] || m_slots[numberOf(next)] >= 0)
                        continue;
                    bool goesOn = false;
                    std::array<int, 3> node{at[0] * side, at[1] * side, at[2] * side}, other = node;
                    node[axis] += way < 0 ? 0 : side - 1, other[axis] = node[axis] + way;
                    const size_t u = (axis + 1) % 3, v = (axis + 2) % 3;
                    for (int a = 0; a < side && !goesOn; ++a)
                        for (int b = 0; b < side && !goesOn; ++b) {
                            std::array<int, 3> p = node, q = other;
                            p[u] += a, q[u] += a, p[v] += b, q[v] += b;
                            goesOn = m_nodes.isIn(m_nodes.at(p[0], p[1], p[2])) != m_nodes.isIn(m_nodes.at(q[0], q[1], q[2]));
                        }
                    if (goesOn)
                        beside.push_back(numberOf(next));
                }
        }
        std::sort(beside.begin(), beside.end());
        beside.erase(std::unique(beside.begin(), beside.end()), beside.end());
        std::vector<Block> wave;
        for (const size_t number : beside) {
            const std::array<int, 3> at{int(number % size_t(m_blocks[0])), int(number / size_t(m_blocks[0]) % size_t(m_blocks[1])), int(number / size_t(m_blocks[0]) / size_t(m_blocks[1]))};
            std::vector<double> far;
            std::vector<Entry> kept = near(all, place((at[0] + 0.5) * side, (at[1] + 0.5) * side, (at[2] + 0.5) * side), (side / 2.0 * std::sqrt(3.0) + 3.5) * m_detail, &far);
            count(kept);
            wave.push_back({at, std::move(kept), nullptr});
        }
        return wave;
    }

    float value(const std::array<int, 3> &node) const {
        const int slot = m_slots[numberOf({node[0] / side, node[1] / side, node[2] / side})];
        const bool in = m_nodes.isIn(m_nodes.at(node[0], node[1], node[2]));
        if (slot < 0 || !m_found[size_t(slot)].values)
            return in ? -1 : 1;
        return (*m_found[size_t(slot)].values)[size_t(node[0] % side + side * (node[1] % side + side * (node[2] % side)))];
    }

    // The block that knows the parts about a point in the grid's cells.
    int blockOf(const QVector3D &point) const {
        const std::array<int, 3> at{int(point.x()) / side, int(point.y()) / side, int(point.z()) / side};
        for (int k = 0; k < 8; ++k) {
            const std::array<int, 3> next{at[0] + (k & 1), at[1] + (k >> 1 & 1), at[2] + (k >> 2 & 1)};
            if (next[0] < m_blocks[0] && next[1] < m_blocks[1] && next[2] < m_blocks[2])
                if (const int slot = m_slots[numberOf(next)]; slot >= 0)
                    return slot;
        }
        return -1;
    }

    // Puts the points on the surface itself, evenly spread, each asked only of
    // the parts that its block knows of, near which it stays.
    void settle(PolyMesh *mesh, QVector<int> *seen, bool quick) const {
        const qsizetype count = mesh->vertices.size();
        std::vector<int> block(static_cast<size_t>(count));
        QVector3D *points = mesh->vertices.data();
        inRuns(count, 5000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                block[size_t(i)] = blockOf(points[i]);
                points[i] = vector(place(double(points[i].x()), double(points[i].y()), double(points[i].z())));
            }
        });
        // Towards the surface, a cell's length at most at a time.
        const auto onto = [&](const std::vector<Entry> &asked, V3 p, int times) {
            for (int step = 0; step < times; ++step) {
                const Joined here = m_field.at(asked, p);
                if (!(std::abs(here.d) < 4 * m_detail))
                    break;
                p = p - here.way * std::clamp(here.d, -m_detail, m_detail);
                if (std::abs(here.d) < 1e-6 * m_detail)
                    break;
            }
            return p;
        };
        const auto from = [](const QVector3D &v) { return V3(double(v.x()), double(v.y()), double(v.z())); };
        for (int pass = quick ? 3 : 0; pass < 4; ++pass)
            easeQuads(mesh, 0.5f, [&](qsizetype i, const QVector3D &was, const QVector3D &to) {
                const int own = block[size_t(i)];
                if (own < 0)
                    return was;
                const V3 there = onto(m_found[size_t(own)].asked, from(to), pass == 3 ? 8 : 1);
                return length(there - from(was)) < m_detail ? vector(there) : vector(onto(m_found[size_t(own)].asked, from(was), 8));
            });
        if (quick)
            return;
        std::vector<std::vector<int>> on(static_cast<size_t>(mostRuns()), std::vector<int>(m_field.parts.size()));
        const PolyMesh &read = *mesh;
        inRuns(count, 200, [&](qsizetype begin, qsizetype end, int run) {
            for (qsizetype i = begin; i < end; ++i)
                if (block[size_t(i)] >= 0) {
                    int part = -1;
                    m_field.at(m_found[size_t(block[size_t(i)])].asked, from(read.vertices.at(i)), &part);
                    if (part >= 0)
                        ++on[size_t(run)][size_t(part)];
                }
        });
        seen->fill(0, qsizetype(m_field.parts.size()));
        for (const auto &one : on)
            for (size_t i = 0; i < one.size(); ++i)
                (*seen)[qsizetype(i)] += one[i];
    }
    static QVector3D vector(const V3 &v) { return {float(v.x), float(v.y), float(v.z)}; }

    const Field &m_field;
    const double m_detail;
    std::array<qint64, 3> m_first{};
    std::array<int, 3> m_blocks{};
    GridNodes m_nodes;
    std::vector<int> m_slots; // For each block of the grid its place in m_found, or -1.
    std::vector<Block> m_found;
    double m_total = 0, m_across = 0; // The nodes, and the longest side of the parts.
    bool m_spreading = false;         // The first blocks are asked, and those beside them looked at.
    bool m_planned = false;           // Only what there would be to do is counted.
    std::atomic<qint64> m_blocksFound{0}, m_work{0}, m_searched{0};
    std::atomic<bool> m_tooMany{false};
};

qint64 pieceCount(const BlendPart &part) {
    const int sides = (part.mirror & 1 ? 2 : 1) * (part.mirror & 2 ? 2 : 1) * (part.mirror & 4 ? 2 : 1);
    return sides * (part.shape == BlendPart::Path && part.points.size() > 2 ? 8 * (qint64(part.points.size()) - 1) : 1);
}

// How thin its thinnest part is, from its middle out.
double thinnest(const Blend &blend) {
    double thin = nowhere;
    for (const BlendPart &part : blend.parts) {
        double own = nowhere;
        if (part.shape == BlendPart::Ball || part.shape == BlendPart::Box)
            for (double size : part.size)
                own = std::min(own, part.shape == BlendPart::Ball ? size : size / 2);
        else
            own = *std::max_element(part.radii.begin(), part.radii.end());
        thin = std::min(thin, own);
    }
    return thin;
}

thread_local double roughness = 1; // See RoughBlends.

// The longest side of what the parts take up, before anything is cut away.
double acrossOf(const Field &field) {
    V3 low, high;
    double beyond;
    field.bounds(&low, &high, &beyond);
    return std::max({high.x - low.x, high.y - low.y, high.z - low.z});
}
} // namespace

int Blend::part(const QString &name) const {
    for (int i = 0; i < int(parts.size()); ++i)
        if (parts[i].name == name)
            return i;
    return -1;
}

double usualBlendDetail(const Blend &blend) {
    if (std::all_of(blend.parts.cbegin(), blend.parts.cend(), [](const BlendPart &part) { return part.cut; }))
        return Blend().detail;
    const double across = acrossOf(Field(blend));
    const double detail = std::max(std::min(across / 90, thinnest(blend) / 2.5), across / 300);
    if (!(detail > 0) || !std::isfinite(detail))
        return Blend().detail;
    // Two figures say it well enough.
    return QString::number(detail, 'g', 2).toDouble();
}

double usualBlendSoft(const Blend &blend) {
    if (std::all_of(blend.parts.cbegin(), blend.parts.cend(), [](const BlendPart &part) { return part.cut; }))
        return 0;
    return QString::number(acrossOf(Field(blend)) / 20, 'g', 2).toDouble();
}

bool blendRefused(const Blend &blend, QString *why) {
    if (std::none_of(blend.parts.cbegin(), blend.parts.cend(), [](const BlendPart &part) { return !part.cut; })) {
        *why = blend.parts.isEmpty() ? "a blend needs at least one part" : "every part of the blend is a cut, so there is nothing to cut from";
        return true;
    }
    qint64 pieces = 0;
    for (const BlendPart &part : blend.parts)
        pieces += pieceCount(part);
    if (pieces > Blend::maxPieces) {
        *why = QString("the parts come to %1 pieces, each stretch between two points being 8 and each mirror twice as many, and a blend has at most %2")
                   .arg(pieces).arg(Blend::maxPieces);
        return true;
    }
    const Field field(blend);
    if (const double across = acrossOf(field); field.soft > across) {
        *why = QString("a soft of %1 is more than all of the parts together are across, %2: give less").arg(numberText(field.soft), numberText(across));
        return true;
    }
    return false;
}

struct KeptSkins::Inside {
    struct Skin {
        Blend blend;
        double cell;
        PolyMesh mesh;
    };
    std::deque<Skin> skins; // The latest first.
    static constexpr size_t most = 6;
};
namespace {
thread_local KeptSkins *keptSkins = nullptr;
}
KeptSkins::KeptSkins() : m(std::make_unique<Inside>()), m_before(std::exchange(keptSkins, this)) {}
KeptSkins::~KeptSkins() { keptSkins = m_before; }

PolyMesh blendMesh(const Blend &blend, QString *why) {
    QString unheard;
    QString *said = why ? why : &unheard;
    if (blendRefused(blend, said))
        return {};
    const double rough = roughness > 1 ? std::max(blend.detail, std::min(blend.detail * roughness, thinnest(blend) / 1.5)) : blend.detail;
    std::deque<KeptSkins::Inside::Skin> *kept = keptSkins ? &keptSkins->m->skins : nullptr;
    if (kept)
        for (const auto &skin : *kept)
            if (skin.cell == rough && skin.blend == blend)
                return skin.mesh;
    const Field field(blend);
    auto own = std::make_shared<Blend>(blend);
    own->seen.clear();
    PolyMesh mesh;
    if (rough > blend.detail)
        mesh = Mesher(field, rough).made(&own->seen, said, kept);
    if (mesh.isEmpty())
        said->clear(), mesh = Mesher(field, blend.detail).made(&own->seen, said, kept);
    if (mesh.isEmpty()) {
        if (said->isEmpty())
            *said = std::any_of(blend.parts.cbegin(), blend.parts.cend(), [](const BlendPart &part) { return part.cut; })
                ? QString("nothing is left of it: its cuts take all of it away, or what they leave is thinner than the detail of %1").arg(numberText(blend.detail))
                : QString("all of it is thinner than the detail of %1: give a smaller detail").arg(numberText(blend.detail));
        return {};
    }
    mesh.blend = own;
    if (kept) {
        kept->push_front({blend, rough, mesh});
        if (kept->size() > KeptSkins::Inside::most)
            kept->pop_back();
    }
    return mesh;
}

std::vector<double *> blendNumbers(Blend *blend) {
    std::vector<double *> numbers{&blend->soft, &blend->detail};
    const auto all = [&](auto &list) {
        for (double &one : list)
            numbers.push_back(&one);
    };
    for (BlendPart &part : blend->parts) {
        all(part.size), all(part.at), all(part.rotation), all(part.radii);
        for (BlendVector &point : part.points)
            all(point);
        numbers.push_back(&part.round), numbers.push_back(&part.soft);
    }
    return numbers;
}

QString blendShape(const Blend &blend) {
    QString shape;
    for (const BlendPart &part : blend.parts)
        shape += QString("%1,%2,%3,%4,%5,%6;").arg(int(part.shape)).arg(part.points.size()).arg(part.radii.size()).arg(int(part.flat)).arg(int(part.cut)).arg(part.mirror);
    return shape;
}

qint64 blendAtMost(const Blend &blend) {
    if (QString why; blendRefused(blend, &why))
        return 0;
    // A place of the grid has a point at most, and three edges of it a face each.
    const Field field(blend);
    return qint64(std::min(4 * Mesher(field, blend.detail).places(), 2.0 * Blend::maxFaces));
}

double blendDistance(const Blend &blend, const BlendVector &place) {
    const Field field(blend);
    return field.at(field.all(), V3(place)).d;
}

RoughBlends::RoughBlends(double times) : m_before(std::exchange(roughness, times)) {}
RoughBlends::~RoughBlends() { roughness = m_before; }
bool RoughBlends::keepSkin() { return roughness == 0; }

struct BlendField::Inside {
    Field field;
    double heard; // How far off a part may be to have a say.
};
BlendField::BlendField(const Blend &blend) : m(std::make_unique<const Inside>(Inside{Field(blend), 0})) {
    m = std::make_unique<const Inside>(Inside{m->field, 2 * m->field.soft + 4 * blend.detail});
}
BlendField::~BlendField() = default;

BlendField::Pieces BlendField::near(const BlendVector &place) const {
    Pieces kept;
    const Field &field = m->field;
    std::vector<double> away;
    double nearest = nowhere;
    Pieces close;
    for (int copy = 0; copy < int(field.copies.size()); ++copy) {
        const Field::Copy &one = field.copies[size_t(copy)];
        const V3 there = times(V3(place), one.flip);
        double least = nowhere;
        away.clear();
        for (int k = 0; k < one.count; ++k)
            least = std::min(least, away.emplace_back(field.pieces[size_t(one.first + k)].away(there).d));
        // Whatever is far still says how far, where nothing is near.
        if (least < nearest)
            nearest = least, close = {{copy, one.first + int(std::min_element(away.begin(), away.end()) - away.begin())}};
        if (least < m->heard)
            for (int k = 0; k < one.count; ++k)
                if (away[size_t(k)] <= least + m->heard)
                    kept.emplace_back(copy, one.first + k);
    }
    return kept.empty() ? close : kept;
}

double BlendField::at(const BlendVector &place, const Pieces &pieces, BlendVector *way) const {
    std::vector<Entry> entries;
    entries.reserve(pieces.size());
    for (const auto &[copy, piece] : pieces)
        entries.push_back({copy, piece});
    const Joined here = m->field.at(entries, V3(place));
    if (way)
        *way = here.way.array();
    return here.d;
}

int BlendField::partOf(int copy) const { return m->field.copies[size_t(copy)].part; }

bool BlendField::isLike(const BlendField &other) const {
    const Field &a = m->field, &b = other.m->field;
    return a.pieces.size() == b.pieces.size() && a.copies.size() == b.copies.size() && a.parts.size() == b.parts.size()
        && std::equal(a.copies.cbegin(), a.copies.cend(), b.copies.cbegin(), [](const Field::Copy &x, const Field::Copy &y) { return x.part == y.part && x.first == y.first && x.count == y.count; });
}

BlendBox blendBox(const BlendPart &part) {
    const Axes axes = turned(part.rotation);
    BlendVector low{}, high{};
    if (part.shape == BlendPart::Ball || part.shape == BlendPart::Box)
        for (size_t i = 0; i < 3; ++i)
            high[i] = part.shape == BlendPart::Ball ? part.size[i] : part.size[i] / 2, low[i] = -high[i];
    else
        for (size_t i = 0; i < 3; ++i) {
            low[i] = nowhere, high[i] = -nowhere;
            for (qsizetype p = 0; p < part.points.size(); ++p)
                low[i] = std::min(low[i], part.points[p][i] - part.radius(p)), high[i] = std::max(high[i], part.points[p][i] + part.radius(p));
        }
    BlendBox box;
    box.middle = (V3(part.at) + axes.from((V3(low) + V3(high)) * 0.5)).array();
    const V3 half = (V3(high) - V3(low)) * 0.5;
    box.half = {(axes.x * half.x).array(), (axes.y * half.y).array(), (axes.z * half.z).array()};
    return box;
}

QStringList hiddenParts(const Blend &blend) {
    QStringList names;
    for (qsizetype i = 0; i < blend.parts.size() && i < blend.seen.size(); ++i)
        if (!blend.seen[i])
            names << blend.parts[i].name;
    return names;
}

namespace {
QJsonArray listOf(const BlendVector &v) { return {v[0], v[1], v[2]}; }
QJsonValue sizeOf(const BlendVector &v) { return v[0] == v[1] && v[1] == v[2] ? QJsonValue(v[0]) : QJsonValue(listOf(v)); }

bool readNumber(const QJsonValue &value, double low, double high, double *out) {
    const double number = value.toDouble();
    if (!value.isDouble() || !(number >= low && number <= high))
        return false;
    *out = number;
    return true;
}
bool readVector(const QJsonValue &value, double low, double high, BlendVector *out) {
    const QJsonArray list = value.toArray();
    if (list.size() != 3)
        return false;
    for (int i = 0; i < 3; ++i)
        if (!readNumber(list[i], low, high, &(*out)[size_t(i)]))
            return false;
    return true;
}

const QStringList partFields{"name", "ball", "box", "from", "to", "points", "radius", "flat", "round", "at", "rotation", "soft", "cut", "mirror"};

bool partFromJson(const QJsonValue &value, const QString &where, BlendPart *part, QString *why) {
    const auto fail = [&](const QString &what) {
        *why = where + ' ' + what;
        return false;
    };
    const auto within = [](double low) { return QString("from %1 to %2").arg(low).arg(Blend::most, 0, 'f', 0); };
    const QJsonObject json = value.toObject();
    if (!value.isObject())
        return fail("must be a part like {\"name\": \"body\", \"ball\": 0.5, \"at\": [0, 0.5, 0]}");
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!partFields.contains(it.key()))
            return fail(QString("has an unknown field \"%1\": a part takes %2.%3").arg(it.key(), partFields.join(", "), didYouMean(it.key(), partFields)));
    const bool limb = json.contains("from") || json.contains("to"), path = json.contains("points");
    const int shapes = json.contains("ball") + json.contains("box") + limb + path;
    if (shapes != 1)
        return fail(shapes ? "is given as several shapes: it is one of ball, box, from and to, or points"
                           : "has no shape: give ball (a radius or three), box (a size or three), from and to with a radius, or points with a radius");
    const auto size = [&](const char *field, const char *what) {
        double all;
        if (readNumber(json.value(field), Blend::least, Blend::most, &all))
            part->size = {all, all, all};
        else if (!readVector(json.value(field), Blend::least, Blend::most, &part->size))
            return fail(QString("has a %1 that isn't %2, one number or [x, y, z], each %3").arg(field, what, within(Blend::least)));
        return true;
    };
    if (json.contains("ball") && !size("ball", "its radius"))
        return false;
    if (json.contains("box")) {
        part->shape = BlendPart::Box;
        if (!size("box", "its size edge to edge"))
            return false;
    }
    if (limb || path) {
        if (limb) {
            part->shape = BlendPart::Limb;
            part->points.resize(2);
            for (const auto &[field, point] : {std::pair("from", 0), std::pair("to", 1)})
                if (!readVector(json.value(field), -Blend::most, Blend::most, &part->points[point]))
                    return fail(json.contains(field) ? QString("has a \"%1\" that isn't [x, y, z]").arg(field) : QString("goes from one place to another, and has no \"%1\"").arg(field));
        } else {
            part->shape = BlendPart::Path;
            const QJsonArray points = json.value("points").toArray();
            if (points.size() < 2 || points.size() > BlendPart::maxPoints)
                return fail(QString("needs 2 to %1 points [x, y, z], not %2").arg(BlendPart::maxPoints).arg(points.size()));
            part->points.resize(points.size());
            for (int i = 0; i < int(points.size()); ++i)
                if (!readVector(points[i], -Blend::most, Blend::most, &part->points[i]))
                    return fail(QString("has points[%1] that isn't [x, y, z]").arg(i));
        }
        const QJsonValue radius = json.value("radius");
        const QJsonArray radii = radius.isArray() ? radius.toArray() : QJsonArray{radius};
        if (radius.isUndefined())
            return fail(limb ? "needs a radius, one number or [first, last]" : "needs a radius, one number or one for each point");
        if (radius.isArray() && radii.size() != part->points.size())
            return fail(QString("has %1 points and %2 radii: give one number, or one for each point").arg(part->points.size()).arg(radii.size()));
        for (const QJsonValue &one : radii) {
            double read;
            if (!readNumber(one, 0, Blend::most, &read))
                return fail("has a radius that isn't a number " + within(0));
            part->radii << read;
        }
        if (*std::max_element(part->radii.cbegin(), part->radii.cend()) < Blend::least)
            return fail("has no thickness: a radius above 0 is needed somewhere along it");
    } else if (json.contains("radius")) {
        return fail(json.contains("ball") ? "is a ball, whose radius is ball itself" : "is a box, which has no radius: its rounding is round");
    }
    if (json.contains("flat")) {
        if (!limb || !json.value("flat").isBool())
            return fail(limb ? "has a flat that isn't true or false" : "can't be flat: that cuts the ends of a limb given by from and to");
        part->flat = json.value("flat").toBool();
        if (part->flat && part->points[0] == part->points[1])
            return fail("is flat and goes from a place to the same place, which holds nothing");
    }
    if (json.contains("round")) {
        if (part->shape != BlendPart::Box && !part->flat)
            return fail("has no edges to round: that is for a box, or a limb that is flat");
        if (!readNumber(json.value("round"), 0, Blend::most, &part->round))
            return fail("has a round that isn't a number " + within(0));
    }
    if (json.contains("at") && !readVector(json.value("at"), -Blend::most, Blend::most, &part->at))
        return fail("has an \"at\" that isn't [x, y, z]");
    if (json.contains("rotation") && !readVector(json.value("rotation"), -36000, 36000, &part->rotation))
        return fail("has a rotation that isn't three angles in degrees");
    if (json.contains("soft") && !readNumber(json.value("soft"), 0, Blend::most, &part->soft))
        return fail("has a soft that isn't a number " + within(0));
    if (json.contains("cut") && !json.value("cut").isBool())
        return fail("has a cut that isn't true or false");
    part->cut = json.value("cut").toBool();
    if (json.contains("mirror")) {
        const QString axes = json.value("mirror").toString();
        if (!json.value("mirror").isString() || std::any_of(axes.begin(), axes.end(), [](QChar axis) { return axis < 'x' || axis > 'z'; }))
            return fail("has a mirror that isn't \"x\", \"y\", \"z\", several of them like \"xz\", or \"\" for none");
        for (const QChar axis : axes)
            part->mirror |= 1 << (axis.unicode() - 'x');
    }
    return true;
}
} // namespace

QJsonObject blendPartToJson(const BlendPart &part) {
    QJsonObject json{{"name", part.name}};
    switch (part.shape) {
    case BlendPart::Ball: json.insert("ball", sizeOf(part.size)); break;
    case BlendPart::Box: json.insert("box", sizeOf(part.size)); break;
    case BlendPart::Limb:
        json.insert("from", listOf(part.points[0]));
        json.insert("to", listOf(part.points[1]));
        break;
    case BlendPart::Path: {
        QJsonArray points;
        for (const BlendVector &point : part.points)
            points << listOf(point);
        json.insert("points", points);
        break;
    }
    }
    if (part.radii.size() == 1) {
        json.insert("radius", part.radii[0]);
    } else if (!part.radii.isEmpty()) {
        QJsonArray radii;
        for (double radius : part.radii)
            radii << radius;
        json.insert("radius", radii);
    }
    if (part.flat)
        json.insert("flat", true);
    if (part.round >= 0)
        json.insert("round", part.round);
    if (part.at != BlendVector{})
        json.insert("at", listOf(part.at));
    if (part.rotation != BlendVector{})
        json.insert("rotation", listOf(part.rotation));
    if (part.soft >= 0)
        json.insert("soft", part.soft);
    if (part.cut)
        json.insert("cut", true);
    if (part.mirror)
        json.insert("mirror", QString(part.mirror & 1 ? "x" : "") + (part.mirror & 2 ? "y" : "") + (part.mirror & 4 ? "z" : ""));
    return json;
}

QJsonObject blendToJson(const Blend &blend) {
    QJsonArray parts;
    for (const BlendPart &part : blend.parts)
        parts << blendPartToJson(part);
    return {{"soft", blend.soft}, {"detail", blend.detail}, {"parts", parts}};
}

bool blendFromJson(const QJsonValue &value, Blend *blend, QString *why) {
    const auto fail = [&](const QString &what) {
        *why = what;
        return false;
    };
    const QJsonObject json = value.toObject();
    if (!value.isObject() || !json.value("parts").isArray())
        return fail("a blend needs parts, a list like [{\"name\": \"body\", \"ball\": 0.5}, ...]");
    const QStringList fields{"parts", "soft", "detail"};
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!fields.contains(it.key()))
            return fail(QString("a blend has no field \"%1\": it takes %2.%3").arg(it.key(), fields.join(", "), didYouMean(it.key(), fields)));
    const QJsonArray parts = json.value("parts").toArray();
    if (parts.isEmpty())
        return fail("a blend needs at least one part");
    if (parts.size() > Blend::maxParts)
        return fail(QString("a blend has at most %1 parts, not %2").arg(Blend::maxParts).arg(parts.size()));
    Blend read;
    if (json.contains("soft") && !readNumber(json.value("soft"), 0, Blend::most, &read.soft))
        return fail(QString("soft must be a number from 0 to %1").arg(Blend::most, 0, 'f', 0));
    if (json.contains("detail") && !readNumber(json.value("detail"), Blend::least, Blend::most, &read.detail))
        return fail(QString("detail must be a number from %1 to %2").arg(Blend::least).arg(Blend::most, 0, 'f', 0));
    for (int i = 0; i < int(parts.size()); ++i) {
        BlendPart part;
        const QJsonValue name = parts[i].toObject().value("name");
        part.name = name.toString().trimmed();
        if (!name.isUndefined() && (!name.isString() || part.name.isEmpty()))
            return fail(QString("parts[%1] has a name that isn't a word").arg(i));
        if (part.name.isEmpty())
            part.name = QString("part %1").arg(i + 1);
        if (read.part(part.name) >= 0)
            return fail(QString("parts[%1] has the name of another part, \"%2\"").arg(i).arg(part.name));
        if (!partFromJson(parts[i], QString("parts[%1] (\"%2\")").arg(i).arg(part.name), &part, why))
            return false;
        read.parts << part;
    }
    // What is left out is what suits the parts as they are, to be kept from then
    // on, so that the grid stays the same when one of them changes.
    if (!json.contains("soft"))
        read.soft = usualBlendSoft(read);
    if (!json.contains("detail"))
        read.detail = usualBlendDetail(read);
    *blend = read;
    return true;
}
