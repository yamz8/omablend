#include "matchmoves.h"

#include <algorithm>
#include <cmath>

#include "parallel.h"

using namespace PathTrace::parts;

namespace Match {
namespace {
// Twice as many figures as V3 has: what is asked for is the small difference
// between two places.
struct Far {
    double x = 0, y = 0, z = 0;
    Far() = default;
    Far(double a, double b, double c) : x(a), y(b), z(c) {}
    Far(V3 v) : x(double(v.x)), y(double(v.y)), z(double(v.z)) {}
    explicit Far(const double v[3]) : x(v[0]), y(v[1]), z(v[2]) {}
    void into(double v[3]) const { v[0] = x, v[1] = y, v[2] = z; }
    Far operator+(Far o) const { return {x + o.x, y + o.y, z + o.z}; }
    Far operator-(Far o) const { return {x - o.x, y - o.y, z - o.z}; }
    Far operator*(double s) const { return {x * s, y * s, z * s}; }
};
double dot(Far a, Far b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Far cross(Far a, Far b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
double length(Far a) { return std::sqrt(dot(a, a)); }

Far put(const QMatrix4x4 &m, Far p, double w = 1) {
    const auto row = [&](int r) { return double(m(r, 0)) * p.x + double(m(r, 1)) * p.y + double(m(r, 2)) * p.z + double(m(r, 3)) * w; };
    return {row(0), row(1), row(2)};
}

// The way out of a rim, square to the ray that passes it. One of a few long
// faces that are only shaded round has the way of those.
Far outward(const Hit &rim, V3 straight) {
    const auto square = [&](V3 normal) { return unit(normal - straight * PathTrace::parts::dot(normal, straight)); };
    const V3 round = square(rim.smooth), flat = square(rim.flat);
    return PathTrace::parts::dot(round, flat) > 0.99f ? round : flat;
}

// Where a place comes along a way across, in pixels. False behind the eye.
bool along(const View &view, const double way[2], Far place, double *at) {
    const Far away = place - Far(view.place);
    const double depth = dot(away, view.ahead);
    if (depth <= 1e-9)
        return false;
    const double by = view.halfHeight * (view.parallel ? 1 : depth) * 2 / view.size.height();
    if (view.bend != 0) {
        const double half = view.size.height() / 2.0;
        double right = dot(away, view.right) / (by * half), up = dot(away, view.up) / (by * half);
        view.bent(&right, &up);
        *at = (right * way[0] - up * way[1]) * half;
        return true;
    }
    *at = (dot(away, view.right) * way[0] - dot(away, view.up) * way[1]) / by;
    return true;
}
bool sameView(const View &a, const View &b) {
    const auto same = [](V3 p, V3 q) { return p.x == q.x && p.y == q.y && p.z == q.z; };
    return same(a.place, b.place) && same(a.right, b.right) && same(a.up, b.up) && same(a.ahead, b.ahead) && a.halfHeight == b.halfHeight && a.bend == b.bend;
}
} // namespace

Laying::Laying(const QVector<SceneObject> &objects, PathTrace::SceneCopy from, std::vector<View> seen) : copy(std::move(from)), views(std::move(seen)), lights(lightsOf(copy)) {
    for (const PathTrace::SceneCopy::Body &body : std::as_const(copy.bodies)) {
        const PolyMesh *own = body.row >= 0 && body.row < objects.size() ? &objects[body.row].mesh : nullptr;
        blends.push_back(own && own->blend && own->vertices.constData() == body.mesh.vertices.constData() ? own->blend : nullptr);
    }
}

std::vector<char> partsChanged(const Blend &before, const Blend &after) {
    std::vector<char> parts(size_t(after.parts.size()));
    // How soft a part is joined also says how those before it are.
    bool softer = before.soft != after.soft;
    for (qsizetype i = after.parts.size(); i-- > 0;) {
        softer = softer || before.parts[i].soft != after.parts[i].soft;
        parts[size_t(i)] = softer || !(before.parts[i] == after.parts[i]);
    }
    return parts;
}

// What another laying does to each body.
struct Moves::Change {
    enum How { Still, Points, Skin };
    struct Body {
        How how = Still;
        bool placed = false; // Whether it is somewhere else.
        std::unique_ptr<const BlendField> field;
        std::vector<char> parts; // Which of the blend's are others than they were.
    };
    const Laying &from, &to;
    std::vector<Body> bodies;
};

Moves::Moves(const Scene &scene, const std::vector<View> &views, Laying at, const QVector<Edge> &edges, const std::vector<double> &trusted)
    : m_edges(edges), m_views(views), m_at(std::move(at)) {
    for (qsizetype b = 0; b < m_at.copy.bodies.size(); ++b) {
        m_fields.push_back(m_at.blends[size_t(b)] ? std::make_unique<const BlendField>(*m_at.blends[size_t(b)]) : nullptr);
        m_alike.push_back(!m_fields.back() && scene.hasFaces(int(b), m_at.copy.bodies[b].mesh));
    }
    for (int i = 0; i < int(m_edges.size()); ++i)
        if (trusted[size_t(i)] > 0) {
            m_holds.emplace_back();
            m_holds.back().edge = i;
        }
    inRuns(qsizetype(m_holds.size()), 64, [&](qsizetype from, qsizetype to, int) {
        for (qsizetype i = from; i < to; ++i) {
            Hold &one = m_holds[size_t(i)];
            hold(scene, m_edges.at(one.edge), &one);
            turn(&one);
        }
    });
}
Moves::~Moves() = default;

Moves::Side Moves::sideOf(const Scene &scene, const Hit &hit) const {
    const Scene::Spot spot = scene.spot(hit);
    Side side;
    side.body = spot.body, side.place = spot.place;
    for (int k = 0; k < 3; ++k)
        side.points[k] = spot.points[k], side.shares[k] = spot.shares[k];
    if (side.body >= 0 && m_fields[size_t(side.body)])
        skin(&side, nullptr);
    return side;
}

// Of a blend: what its distance is at the place, given in the scene or its own,
// and how that grows.
bool Moves::skin(Side *side, const double place[3]) const {
    const BlendField &field = *m_fields[size_t(side->body)];
    if (place) {
        const Far own = put(m_at.copy.bodies[side->body].place.inverted(), Far(place));
        side->place = {float(own.x), float(own.y), float(own.z)};
    }
    const BlendVector at{double(side->place.x), double(side->place.y), double(side->place.z)};
    BlendVector way;
    side->near = field.near(at);
    side->field = field.at(at, side->near, &way);
    const double little = m_at.blends[size_t(side->body)]->detail * 0.05;
    BlendVector out = at, in = at;
    for (size_t k = 0; k < 3; ++k)
        out[k] += way[k] * little, in[k] -= way[k] * little;
    // Within a fillet it grows less than a distance would.
    const double steep = (field.at(out, side->near) - field.at(in, side->near)) / (2 * little);
    for (size_t k = 0; k < 3; ++k)
        side->way[k] = steep > 0.1 ? way[k] / steep : 0;
    return steep > 0.1;
}

void Moves::hold(const Scene &scene, const Edge &edge, Hold *hold) const {
    const View &view = m_views[size_t(edge.view)];
    const int shadows = edge.kind == Edge::Shadow ? 1 << edge.light : 0;
    const auto look = [&](double aside) { return scene.hit(view, double(edge.x) + double(edge.nx) * aside, double(edge.y) + double(edge.ny) * aside, shadows); };
    // A hair to the side of it, or more where that misses.
    const auto beside = [&](double way, const auto &fits) {
        for (const double aside : {0.05, 0.3, 1.0})
            if (const Hit hit = look(aside * way); !hit.nothing() && fits(hit))
                return hit;
        return Hit();
    };
    const auto skinned = [&](const Side &side) { return side.body >= 0 && m_fields[size_t(side.body)]; };
    // The place nearest to a blend on a ray that passes close by it, which begins
    // at `start` and is nearest to it about so far along. Out there the distance
    // grows straight away from the rim, a sharp one's too.
    const auto passing = [&](Side *side, Far start, Far way, double about, double pixel) {
        const BlendField &field = *m_fields[size_t(side->body)];
        const QMatrix4x4 inward = m_at.copy.bodies[side->body].place.inverted();
        const Far from = put(inward, start), goes = put(inward, way, 0);
        const Far close = from + goes * about;
        const BlendField::Pieces pieces = field.near({close.x, close.y, close.z});
        const auto nears = [&](double t) {
            const Far p = from + goes * t;
            BlendVector grows;
            field.at({p.x, p.y, p.z}, pieces, &grows);
            return dot(goes, {grows[0], grows[1], grows[2]}) < 0;
        };
        double step = pixel, low = about, high = about;
        if (nears(about)) {
            for (int i = 0; i < 9 && nears(high); ++i)
                low = high, high += step, step *= 2;
        } else {
            for (int i = 0; i < 9 && !nears(low); ++i)
                high = low, low -= step, step *= 2;
        }
        for (int i = 0; i < 9; ++i)
            (nears((low + high) / 2) ? low : high) = (low + high) / 2;
        double place[3];
        (start + way * ((low + high) / 2)).into(place);
        return skin(side, place);
    };

    if (edge.kind == Edge::Shadow) {
        const Hit dark = beside(-1, [&](const Hit &hit) { return hit.row == edge.on && !(hit.lit >> edge.light & 1); });
        if (dark.nothing())
            return;
        const Light &light = scene.lights()[edge.light];
        const auto toward = [&](V3 place) { return light.sun ? light.toward : light.place - place; };
        const V3 way = toward(dark.point);
        const float lift = 2e-4f * std::max({std::abs(dark.point.x), std::abs(dark.point.y), std::abs(dark.point.z), 0.05f});
        const Hit block = scene.meets(dark.point + dark.flat * lift, way, 0, light.sun ? 1e30f : 0.9999f);
        if (block.nothing())
            return;
        hold->side = sideOf(scene, block), hold->other = sideOf(scene, dark);
        Far passes = block.point;
        if (skinned(hold->side)) {
            const Hit lit = beside(1, [&](const Hit &hit) { return hit.row == edge.on && (hit.lit >> edge.light & 1); });
            const V3 past = toward(lit.point);
            const double size = double(PathTrace::parts::length(past));
            if (lit.nothing() || !passing(&hold->side, lit.point, past, double(block.depth), view.pixel(double(dark.depth)) / size))
                return;
            passes = put(m_at.copy.bodies[hold->side.body].place, hold->side.place);
        } else if (const V3 straight = unit(way); std::abs(PathTrace::parts::dot(block.smooth, straight)) < 0.15f) {
            outward(block, straight).into(hold->out);
        }
        passes.into(hold->from);
        Far(dark.point).into(hold->place);
        Far(dark.flat).into(hold->across);
        hold->how = Hold::Cast;
        return;
    }

    const Hit own = beside(-1, [&](const Hit &hit) { return hit.row == edge.owner; });
    if (own.nothing())
        return;
    hold->side = sideOf(scene, own);
    Far(own.point).into(hold->place);
    V3 start, way;
    const double aside = 0.3;
    view.ray(double(edge.x) + double(edge.nx) * aside, double(edge.y) + double(edge.ny) * aside, &start, &way);
    const double pixel = view.pixel(double(own.depth));
    const auto both = [&](const Hit &next) {
        const double alike = double(PathTrace::parts::dot(own.smooth, next.smooth));
        if (1 - alike * alike < 0.02)
            return false;
        hold->other = sideOf(scene, next);
        Far(own.smooth).into(hold->out), Far(next.smooth).into(hold->across);
        hold->how = Hold::Both;
        return true;
    };
    if (edge.kind == Edge::Outline && edge.meets) {
        // One that goes on beneath the other's surface ends where that does;
        // one that only stands on it has its own end.
        const Hit next = beside(1, [&](const Hit &hit) { return hit.row == edge.on; });
        if (!next.nothing() && scene.meets(start, way, next.depth + float(0.02 * pixel), next.depth + float(12 * pixel)).row == edge.owner && both(next))
            return;
    }
    if (edge.kind == Edge::Crease && skinned(hold->side)) {
        const Hit next = beside(1, [&](const Hit &hit) { return hit.row == edge.owner; });
        if (!next.nothing() && both(next))
            return;
    }
    hold->how = Hold::All;
    if (edge.kind != Edge::Outline && edge.kind != Edge::Fold)
        return;
    if (skinned(hold->side)) {
        if (!passing(&hold->side, start, way, double(own.depth), pixel))
            hold->how = Hold::Nothing;
        put(m_at.copy.bodies[hold->side.body].place, hold->side.place).into(hold->place);
        return;
    }
    // A smooth rim only goes as its surface does outward; along it, that slides.
    if (const V3 straight = unit(way); std::abs(PathTrace::parts::dot(own.smooth, straight)) < 0.15f) {
        outward(own, straight).into(hold->out);
        hold->how = Hold::Outward;
    }
}

// Which way the edge runs, by what it is of, and so what is square to it.
void Moves::turn(Hold *hold) const {
    const Edge &edge = m_edges.at(hold->edge);
    hold->square[0] = double(edge.nx), hold->square[1] = double(edge.ny);
    if (hold->how == Hold::Nothing)
        return;
    const View &view = m_views[size_t(edge.view)];
    const Far ray = view.parallel ? Far(view.ahead) : Far(hold->place) - Far(view.place);
    const PathTrace::SceneCopy::Body &body = m_at.copy.bodies[hold->side.body];
    const Far out(hold->out), across(hold->across);
    // The side of its triangle that the place is on.
    const auto side = [&] {
        const Side &at = hold->side;
        const int far = int(std::min_element(at.shares, at.shares + 3) - at.shares);
        const auto corner = [&](int k) {
            const QVector3D &p = body.mesh.vertices.at(at.points[k % 3]);
            return Far(double(p.x()), double(p.y()), double(p.z()));
        };
        return put(body.place, corner(far + 1) - corner(far + 2), 0);
    };
    const bool skinned = m_fields[size_t(hold->side.body)] != nullptr;
    Far face; // Of the plane through the eye and the edge.
    if (hold->how == Hold::Both || (hold->how == Hold::Cast && dot(out, out) > 0)) {
        face = cross(cross(out, across), ray);
    } else if (hold->how == Hold::Outward) {
        // The rim of what has few faces is a side of one of them, and that of what
        // has many as good as round. A pipe that is bent slides far along itself,
        // so it is worth knowing which: the one that runs as the edge is seen to.
        const Far run = cross(side(), ray);
        const double size = length(run);
        const auto alike = [&](const Far &way) {
            const double right = dot(way, view.right), down = -dot(way, view.up);
            return std::abs(right * double(edge.nx) + down * double(edge.ny)) / std::hypot(right, down);
        };
        const Far way = size > 0 ? run * ((dot(run, out) < 0 ? -1 : 1) / size) : out;
        if (dot(way, out) > 0.7 && alike(way) > alike(out))
            way.into(hold->out);
        face = Far(hold->out);
    } else if (skinned) {
        const Far way(hold->side.way);
        const QMatrix4x4 inward = body.place.inverted();
        const auto column = [&](int c) { return double(inward(0, c)) * way.x + double(inward(1, c)) * way.y + double(inward(2, c)) * way.z; };
        face = {column(0), column(1), column(2)};
        if (hold->how == Hold::Cast) {
            const Light &light = m_at.lights[edge.light];
            const Far beam = light.sun ? Far(light.toward) : Far(light.place) - Far(hold->from);
            face = cross(cross(face - beam * (dot(face, beam) / dot(beam, beam)), across), ray);
        }
    } else if (hold->how == Hold::Cast) {
        const Light &light = m_at.lights[edge.light];
        const Far beam = light.sun ? Far(light.toward) : Far(light.place) - Far(hold->from);
        const Far run = side();
        face = cross(run - beam * (dot(run, across) / dot(beam, across)), ray);
    } else {
        face = cross(side(), ray);
    }
    face = face - ray * (dot(face, ray) / dot(ray, ray));
    const double right = dot(face, view.right), down = -dot(face, view.up), size = std::hypot(right, down);
    // What is far from how it looks is of another side, or of a corner.
    if (const double alike = (right * double(edge.nx) + down * double(edge.ny)) / size; std::isfinite(alike) && std::abs(alike) > 0.9)
        hold->square[0] = right / size * (alike < 0 ? -1 : 1), hold->square[1] = down / size * (alike < 0 ? -1 : 1);
}

bool Moves::goes(const Side &side, const Change &change, double by[3]) const {
    const Change::Body &body = change.bodies[size_t(side.body)];
    by[0] = by[1] = by[2] = 0;
    if (body.how == Change::Still && !body.placed)
        return false;
    const Far was = side.place;
    Far is = was;
    if (body.how == Change::Skin) {
        if (std::any_of(side.near.cbegin(), side.near.cend(), [&](const auto &piece) { return body.parts[size_t(body.field->partOf(piece.first))]; }))
            is = is + Far(side.way) * (side.field - body.field->at({was.x, was.y, was.z}, side.near));
        else if (!body.placed)
            return false;
    } else if (body.how == Change::Points) {
        const QVector3D *before = change.from.copy.bodies[side.body].mesh.vertices.constData(), *after = change.to.copy.bodies[side.body].mesh.vertices.constData();
        for (int k = 0; k < 3; ++k) {
            const QVector3D &a = before[side.points[k]], &b = after[side.points[k]];
            is = is + (Far(double(b.x()), double(b.y()), double(b.z())) - Far(double(a.x()), double(a.y()), double(a.z()))) * double(side.shares[k]);
        }
    }
    (put(change.to.copy.bodies[side.body].place, is) - put(change.from.copy.bodies[side.body].place, was)).into(by);
    return true;
}

bool Moves::to(const Laying &from, const Laying &other, float *off) const {
    if (from.copy.bodies.size() != m_at.copy.bodies.size())
        return false;
    if (other.copy.bodies.size() != from.copy.bodies.size() || other.lights.size() != from.lights.size())
        return false;
    for (qsizetype i = 0; i < from.lights.size(); ++i)
        if (other.lights[i].row != from.lights[i].row || other.lights[i].sun != from.lights[i].sun)
            return false;
    Change change{from, other, std::vector<Change::Body>(size_t(other.copy.bodies.size()))};
    for (qsizetype b = 0; b < other.copy.bodies.size(); ++b) {
        const PathTrace::SceneCopy::Body &was = from.copy.bodies[b], &is = other.copy.bodies[b];
        Change::Body &body = change.bodies[size_t(b)];
        if (was.row != is.row || was.part != is.part || was.partCount != is.partCount)
            return false;
        body.placed = !(was.place == is.place);
        const std::shared_ptr<const Blend> &before = from.blends[size_t(b)], &after = other.blends[size_t(b)];
        if (before && after) {
            if (before == after || *before == *after)
                continue;
            body.how = Change::Skin;
            body.field = std::make_unique<const BlendField>(*after);
            if (!body.field->isLike(*m_fields[size_t(b)]))
                return false;
            body.parts = partsChanged(*before, *after);
        } else if (was.mesh.vertices.constData() != is.mesh.vertices.constData() && was.mesh.vertices != is.mesh.vertices) {
            if (!m_alike[size_t(b)] || was.mesh.vertices.size() != is.mesh.vertices.size() || !(was.mesh.faces == is.mesh.faces))
                return false;
            body.how = Change::Points;
        }
    }
    std::vector<char> moved;
    for (size_t v = 0; v < m_views.size(); ++v)
        moved.push_back(!sameView(from.views[v], other.views[v]));

    std::fill(off, off + m_edges.size(), 0.0f);
    for (const Hold &hold : m_holds) {
        float *here = off + hold.edge;
        if (hold.how == Hold::Nothing)
            continue;
        const Edge &edge = m_edges.at(hold.edge);
        double by[3], more[3] = {};
        bool goes = this->goes(hold.side, change, by);
        if (hold.how == Hold::Both || hold.how == Hold::Cast)
            goes = this->goes(hold.other, change, more) || goes;
        const Far out(hold.out), across(hold.across), place(hold.place);
        Far to(by);
        if (hold.how == Hold::Both) {
            // The shortest way to where both surfaces now are.
            const double alike = dot(out, across), a = dot(out, to), b = dot(across, Far(more)), room = 1 - alike * alike;
            to = out * ((a - alike * b) / room) + across * ((b - alike * a) / room);
        } else if (dot(out, out) > 0) {
            to = out * dot(out, to);
        }
        if (hold.how == Hold::Cast) {
            const Light &was = from.lights[edge.light], &is = other.lights[edge.light];
            const Far passed(hold.from), passes = passed + to;
            const Far before = was.sun ? Far(was.toward) : Far(was.place) - passed, after = is.sun ? Far(is.toward) : Far(is.place) - passes;
            if (!goes && length(before - after) == 0 && !moved[size_t(edge.view)])
                continue;
            if (std::abs(dot(before, across)) < 1e-6 * length(before) || std::abs(dot(after, across)) < 1e-6 * length(after))
                continue;
            const Far fell = passed + before * (dot(place - passed, across) / dot(before, across));
            to = passes + after * (dot(place + Far(more) - passes, across) / dot(after, across)) - fell;
        } else if (!goes && !moved[size_t(edge.view)]) {
            continue;
        }
        const auto seen = [&](const View &view, Far there) {
            double at = 0;
            return along(view, hold.square, there, &at) ? at : NAN;
        };
        const double before = seen(from.views[size_t(edge.view)], place), after = seen(other.views[size_t(edge.view)], place + to);
        if (const double far = after - before; std::isfinite(far))
            *here = float(far / (hold.square[0] * double(edge.nx) + hold.square[1] * double(edge.ny)));
    }
    return true;
}

} // namespace Match
