#include "motionmeasure.h"

#include <QHash>
#include <QMatrix4x4>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_set>

#include "cuts.h"
#include "modifiers.h"
#include "parallel.h"
#include "picking.h"
#include "shownscene.h"
#include "skin.h"
#include "trianglecontact.h"

using describing::Box;

namespace motion {
namespace {

using V = QVector3D;
constexpr float inf = std::numeric_limits<float>::infinity();
const V up(0, 1, 0);

// A side steeper than this carries nothing, as describe has it.
constexpr float leastSlope = 0.17f;
// How far into what it stands on a sole is still looked for, as a share of the
// body: about the height of a foot.
constexpr float footShare = 0.05f;

// What is so of an object's surface wherever its points are.
struct Form {
    FaceList faces;
    qsizetype points = 0;
    struct Solid {
        TriangleTree::Order order;
        bool closed = false, inward = false;
        QVector<int> points;
    };
    std::vector<Solid> solids;
    // Those looked at for what they touch: all of them, or evenly some.
    QVector<int> touching;
    // Of one that has a skin: which part each point belongs to, the points that
    // are tried for being in another part, and in which solid they are.
    QVector<int> part;
    struct Tried {
        int point, solid;
    };
    std::vector<Tried> tried;
    QVector<V> rest;
    // The triangles round each joint, and the room there is between them and the
    // joint at rest.
    struct Round {
        int part = -1;
        QVector<int> corners;
        double room = 0;
        bool beside = false; // Whether the joint isn't in the midst of them.
    };
    std::vector<Round> joints;
    struct Edge {
        int a, b;
        float length;
    };
    std::vector<Edge> edges;
};

// An object's surface where a frame has it.
struct Put {
    std::shared_ptr<const Form> form;
    QVector<V> points;
    Box box;
    std::vector<Box> boxes; // One a solid.
    bool visible = false;
    V origin;
    QQuaternion turn;
    QMatrix4x4 place;

    // Sorted only when something is near enough to ask, by whichever thread is
    // first where it stands still and all of them share it.
    const TriangleTree &tree(size_t solid) const {
        std::call_once(m_once[solid], [&] {
            const Form::Solid &one = form->solids[solid];
            m_trees[solid] = std::make_unique<TriangleTree>(points, one.order, one.closed, one.inward != mirrored);
        });
        return *m_trees[solid];
    }
    void ready() {
        m_trees.resize(form->solids.size());
        m_once = std::make_unique<std::once_flag[]>(form->solids.size());
    }
    bool mirrored = false;

private:
    mutable std::vector<std::unique_ptr<TriangleTree>> m_trees;
    mutable std::unique_ptr<std::once_flag[]> m_once;
};

// Where a point touches what is under it.
struct Held {
    int part, on, point;
    int solid = -1, triangle = -1; // Of what it touches, but for the ground.
    float u = 0, v = 0;
};

struct Moment {
    int frame = 0;
    std::vector<std::shared_ptr<const Put>> puts; // By body.
    std::vector<std::vector<Held>> held;          // By place among the movers.
};

struct Setting {
    const QVector<SceneObject> &stored;
    const Measured &result;
    QVector<int> parents, family;
    QVector<bool> moves, told;
    // By body: its place among the movers, or -1.
    QVector<int> moverAt;
    // The part above each part of a body, or -1.
    std::vector<QVector<int>> above;
    std::vector<std::shared_ptr<const Put>> still;
    bool gaps = true;
};

float longest(const Box &box) {
    const V size = box.size();
    return box.valid() ? std::max({size.x(), size.y(), size.z()}) : 0;
}

float widthOnGround(const Box &box) { return box.valid() ? box.size().x() * box.size().z() : 0; }

bool shareGround(const Box &a, const Box &b, float reach) {
    return a.min.x() <= b.max.x() + reach && b.min.x() <= a.max.x() + reach && a.min.z() <= b.max.z() + reach && b.min.z() <= a.max.z() + reach;
}

// Where a way out from a point crosses the surface: how far on, by which
// triangle, and whether it goes out there or in.
struct Crossing {
    float distance;
    int triangle, out;
};

void crossingsOf(const TriangleTree &tree, const V &from, const V &way, bool inward, std::vector<Crossing> *list) {
    list->clear();
    const V over(1 / way.x(), 1 / way.y(), 1 / way.z());
    std::array<int, 64> stack;
    int waiting = 0;
    stack[size_t(waiting++)] = 0;
    while (waiting) {
        const int at = stack[size_t(--waiting)];
        const TriangleTree::Node &node = tree.nodes()[size_t(at)];
        float near = 0, far = inf;
        for (int i = 0; i < 3; ++i) {
            const float a = (node.low[i] - from[i]) * over[i], b = (node.high[i] - from[i]) * over[i];
            near = std::max(near, std::min(a, b));
            far = std::min(far, std::max(a, b));
        }
        if (near > far * (1 + 4e-6f) + 1e-9f)
            continue;
        if (!node.count) {
            stack[size_t(waiting++)] = node.next;
            stack[size_t(waiting++)] = at + 1;
            continue;
        }
        for (int i = node.first; i < node.first + node.count; ++i) {
            const V *t = tree.triangle(i);
            const V e1 = t[1] - t[0], e2 = t[2] - t[0], p = V::crossProduct(way, e2);
            const float det = V::dotProduct(e1, p);
            if (det == 0)
                continue;
            const V s = from - t[0];
            const float u = V::dotProduct(s, p) / det;
            if (u < 0 || u > 1)
                continue;
            const V q = V::crossProduct(s, e1);
            const float v = V::dotProduct(way, q) / det, distance = V::dotProduct(e2, q) / det;
            if (v < 0 || u + v > 1 || distance < 0)
                continue;
            // Below 0 where the triangle looks the way the ray goes.
            list->push_back({distance, i, (det < 0) != inward ? 1 : -1});
        }
    }
}

// How often the surface is left, less how often it is entered, on a way out from
// a point: 0 outside, 1 inside, 2 where two parts of it are in one another.
int timesAround(const std::vector<Crossing> &list) {
    int around = 0;
    for (const Crossing &one : list)
        around += one.out;
    return around;
}

// How far on a way out is out of all of it, and which triangle it goes out by. On
// the way there may be the point's own part, that is gone through and left again.
std::pair<float, int> wayOut(const TriangleTree &tree, const V &from, const V &way, bool inward) {
    std::vector<Crossing> crossings;
    crossingsOf(tree, from, way, inward, &crossings);
    std::sort(crossings.begin(), crossings.end(), [](const Crossing &a, const Crossing &b) { return std::tie(a.distance, a.triangle) < std::tie(b.distance, b.triangle); });
    int left = timesAround(crossings);
    for (const Crossing &one : crossings)
        if ((left -= one.out) <= 0)
            return {one.distance, one.triangle};
    return {inf, -1};
}

const Modifier *skinOn(const SceneObject &object) {
    if (object.hasMesh())
        for (const Modifier &modifier : object.modifiers)
            if (modifier.enabled && modifier.type == Modifier::Skin)
                return &modifier;
    return nullptr;
}

QVector<V> placedPoints(const QVector<V> &points, const QMatrix4x4 &place) {
    QVector<V> made;
    made.reserve(points.size());
    for (const V &p : points)
        made << place.map(p);
    return made;
}

// *round is how far these triangles are all round that middle: 1 when it sees each of them from within.
double roomIn(const QVector<int> &corners, const QVector<V> &points, const V &middle, double *round = nullptr) {
    double six = 0, all = 0;
    for (qsizetype i = 0; i + 2 < corners.size(); i += 3) {
        const double one = double(V::dotProduct(points[corners[i]] - middle, V::crossProduct(points[corners[i + 1]] - middle, points[corners[i + 2]] - middle)));
        six += one, all += std::abs(one);
    }
    if (round)
        *round = all > 0 ? six / all : 0;
    return six / 6;
}

V middleOf(const QVector<int> &corners, const QVector<V> &points) {
    V middle;
    for (const int corner : corners)
        middle += points[corner] / float(corners.size());
    return middle;
}

std::shared_ptr<const Form> formOf(const Setting &with, const Body &body, const SceneObject &object, const PolyMesh &mesh) {
    auto form = std::make_shared<Form>();
    form->faces = mesh.faces;
    form->points = mesh.vertices.size();
    const auto shape = describing::shapesOf({object}, {0}).first();
    if (!shape.cast)
        return form;
    const describing::Form &plain = *shape.cast->form;
    // Beyond this many pieces, as a heap of leaves in one mesh has, they are one.
    constexpr size_t mostPieces = 64;
    const bool together = plain.pieces.size() > mostPieces;
    QVector<int> corners, all;
    const auto finish = [&](bool closed, bool inward, const QVector<int> &points) {
        if (corners.isEmpty())
            return;
        form->solids.push_back({TriangleTree::sorted(mesh.vertices, corners), closed, inward, points});
        corners.clear();
    };
    bool closed = true;
    for (const describing::Piece &piece : plain.pieces) {
        if (piece.wall)
            continue;
        for (int f : piece.faces)
            for (const std::array<int, 3> &t : faceTriangles(mesh, f))
                corners << t[0] << t[1] << t[2];
        closed = closed && piece.closed;
        all << piece.points;
        if (!together)
            finish(piece.closed, piece.inward, piece.points);
    }
    if (together)
        finish(closed, false, all);

    constexpr qsizetype mostTouching = 8000;
    const qsizetype every = std::max<qsizetype>(1, (all.size() + mostTouching - 1) / mostTouching);
    for (qsizetype i = 0; i < all.size(); i += every)
        form->touching << all[i];
    if (!body.skinned)
        return form;

    const Modifier *skin = skinOn(object);
    const SkinWeights weights = skinWeights(mesh, skin->bones);
    form->part = QVector<int>(form->points, -1);
    if (weights.size() != form->points)
        return form;
    // The bones by their place in the body's list, which has only those there are.
    QVector<int> placeOf(skin->bones.size(), -1);
    for (qsizetype b = 0; b < skin->bones.size(); ++b)
        for (qsizetype i = 0; i < body.bones.size(); ++i)
            if (with.stored[body.bones[i]].key == skin->bones[b].bone)
                placeOf[b] = int(i);
    for (qsizetype p = 0; p < form->points; ++p)
        if (weights.weights[p][0] > 0)
            form->part[p] = placeOf[weights.bones[p][0]];
    const SceneObject &rest = with.stored[body.row];
    const PolyMesh still = unbentMesh(rest);
    if (still.vertices.size() != form->points || !(still.faces == mesh.faces))
        return form;
    form->rest = placedPoints(still.vertices, objectTransform(rest));

    constexpr qsizetype mostTried = 2500;
    const qsizetype step = std::max<qsizetype>(1, (all.size() + mostTried - 1) / mostTried);
    for (size_t s = 0; s < form->solids.size(); ++s)
        if (form->solids[s].closed)
            for (qsizetype i = 0; i < form->solids[s].points.size(); i += step)
                if (const int p = form->solids[s].points[i]; form->part[p] >= 0)
                    form->tried.push_back({p, int(s)});

    // Round a joint are the triangles with a point that both its bones hold.
    const QVector<int> &above = with.above[size_t(&body - with.result.bodies.data())];
    for (int part = 0; part < body.bones.size(); ++part) {
        if (above[part] < 0)
            continue;
        const auto weightOf = [&](int point, int wanted) {
            float sum = 0;
            for (size_t k = 0; k < mostInfluences; ++k)
                if (const float w = weights.weights[point][k]; w > 0 && placeOf[weights.bones[point][k]] == wanted)
                    sum += w;
            return sum;
        };
        QVector<bool> both(form->points, false);
        for (qsizetype p = 0; p < form->points; ++p)
            both[p] = weightOf(int(p), part) > 0.15f && weightOf(int(p), above[part]) > 0.15f;
        Form::Round round;
        round.part = part;
        for (const Form::Solid &solid : form->solids)
            if (solid.closed)
                for (qsizetype i = 0; i + 2 < solid.order.corners.size(); i += 3) {
                    const int a = solid.order.corners[i], b = solid.order.corners[i + 1], c = solid.order.corners[i + 2];
                    if (both[a] || both[b] || both[c])
                        round.corners << a << b << c;
                }
        // Fewer say nothing of a joint.
        if (round.corners.size() < 3 * 12)
            continue;
        // Where a leg goes over into a trunk they are all above the joint, and what is measured
        // from there is only what two sides differ by. Then it is from their own middle, and an
        // open patch, as where the trunk is wide, has no room to lose.
        constexpr double within = 0.7;
        double around = 0;
        round.room = roomIn(round.corners, form->rest, with.stored[body.bones[part]].position, &around);
        if (around < within) {
            round.beside = true;
            round.room = roomIn(round.corners, form->rest, middleOf(round.corners, form->rest), &around);
        }
        if (around >= within)
            form->joints.push_back(round);
    }

    std::unordered_set<quint64> seen;
    constexpr qsizetype mostEdges = 20000;
    const qsizetype skip = std::max<qsizetype>(1, mesh.faces.size() / (mostEdges / 2));
    for (qsizetype f = 0; f < mesh.faces.size(); f += skip) {
        const Face face = mesh.faces[f];
        for (qsizetype c = 0; c < face.size(); ++c) {
            const int a = std::min(face[c], face[(c + 1) % face.size()]), b = std::max(face[c], face[(c + 1) % face.size()]);
            const float length = (form->rest[a] - form->rest[b]).length();
            if (length > 1e-5f * body.size && seen.insert(quint64(a) << 32 | quint64(b)).second)
                form->edges.push_back({a, b, length});
        }
    }
    return form;
}

// known is what the object was at another frame, which mostly holds still.
std::shared_ptr<const Put> putOf(const Setting &with, const Body &body, const SceneObject &shown, const std::shared_ptr<const Form> &known) {
    auto put = std::make_shared<Put>();
    put->visible = shown.visible;
    put->origin = shown.position;
    put->turn = QQuaternion::fromEulerAngles(shown.rotation);
    put->form = known;
    if (!shown.visible)
        return put;
    const PolyMesh mesh = evaluatedMesh(shown);
    if (!known || known->points != mesh.vertices.size() || !(known->faces.isSameAs(mesh.faces) || known->faces == mesh.faces)) {
        if (body.tooFine) {
            auto bare = std::make_shared<Form>();
            bare->faces = mesh.faces;
            bare->points = mesh.vertices.size();
            put->form = bare;
        } else {
            put->form = formOf(with, body, shown, mesh);
        }
    }
    const QMatrix4x4 place = objectTransform(shown);
    put->place = place;
    put->mirrored = place.determinant() < 0;
    put->points = placedPoints(mesh.vertices, place);
    put->boxes.resize(put->form->solids.size());
    for (size_t s = 0; s < put->boxes.size(); ++s) {
        for (int p : put->form->solids[s].points)
            put->boxes[s].add(put->points[p]);
        put->box.add(put->boxes[s]);
    }
    if (body.tooFine)
        for (const V &p : std::as_const(put->points))
            put->box.add(p);
    put->ready();
    return put;
}

V onSurface(const Put &put, const Held &held) {
    const V *t = put.tree(size_t(held.solid)).triangle(held.triangle);
    return t[0] + (t[1] - t[0]) * held.u + (t[2] - t[0]) * held.v;
}

// How far a point is over a surface, straight down, looked for from a little
// above it: below 0 when it is that deep in it. False when there is none within reach.
bool heightOver(const Put &under, const V &point, float raised, float reach, float *height, Held *held) {
    bool found = false;
    for (size_t s = 0; s < under.boxes.size(); ++s) {
        const Box &box = under.boxes[s];
        if (point.x() < box.min.x() || point.x() > box.max.x() || point.z() < box.min.z() || point.z() > box.max.z()
            || point.y() - reach > box.max.y() || point.y() + raised < box.min.y())
            continue;
        const TriangleTree &tree = under.tree(s);
        const V from = point + up * raised;
        const TriangleTree::Hit hit = tree.first(from, -up, 1.001f * (raised + reach));
        if (!hit.hits() || tree.looksUp(hit.triangle) <= leastSlope || hit.distance - raised > reach || (found && hit.distance - raised >= *height))
            continue;
        found = true;
        *height = hit.distance - raised;
        held->solid = int(s);
        held->triangle = hit.triangle;
        const V *t = tree.triangle(hit.triangle);
        const V e1 = t[1] - t[0], e2 = t[2] - t[0], p = V::crossProduct(-up, e2), from0 = from - t[0], q = V::crossProduct(from0, e1);
        const float det = V::dotProduct(e1, p);
        held->u = det != 0 ? V::dotProduct(from0, p) / det : 0;
        held->v = det != 0 ? V::dotProduct(-up, q) / det : 0;
    }
    return found;
}

// Whether the one can be what the other stands on: what moves with it as one of
// its own can't, nor cloth, which lies on others.
bool carries(const Setting &with, int under, int body) {
    const Body &a = with.result.bodies[size_t(under)], &b = with.result.bodies[size_t(body)];
    return under != body && !a.tooFine && (!a.bends || a.skinned || a.remade) && !(a.moves && with.family[a.row] == with.family[b.row]);
}
// Whether a body is where the other could stand on it, by their boxes.
bool mayHold(const Setting &with, const Moment &moment, int under, int body) {
    const Put &put = *moment.puts[size_t(body)], &other = *moment.puts[size_t(under)];
    return other.visible && carries(with, under, body) && shareGround(put.box, other.box, 0)
        && put.box.min.y() - with.result.bodies[size_t(body)].reach <= other.box.max.y() && put.box.max.y() >= other.box.min.y();
}


std::vector<Held> heldBy(const Setting &with, const Moment &moment, int body) {
    std::vector<Held> list;
    const Body &own = with.result.bodies[size_t(body)];
    const Put &put = *moment.puts[size_t(body)];
    if (!put.visible || !put.box.valid() || own.tooFine || (own.bends && !own.skinned))
        return list;
    const float raised = footShare * own.size;
    for (int under = with.result.ground ? theGround : 0; under < int(moment.puts.size()); ++under) {
        const Put *other = under >= 0 ? moment.puts[size_t(under)].get() : nullptr;
        if (other && !mayHold(with, moment, under, body))
            continue;
        if (!other && put.box.min.y() > own.reach)
            continue;
        for (qsizetype at = 0; at < put.form->touching.size(); at += own.sparse) {
            const int p = put.form->touching[at];
            const V &point = put.points[p];
            Held held{put.form->part.isEmpty() ? -1 : put.form->part[p], under, p};
            float height = point.y();
            if (other ? !heightOver(*other, point, raised, own.reach, &height, &held) : height > own.reach || height < -raised)
                continue;
            list.push_back(held);
        }
    }
    // A floor that lies at y = 0 is what is stood on there, and not the ground as well.
    if (with.result.ground) {
        std::vector<bool> named(size_t(put.points.size()), false);
        for (const Held &held : list)
            if (held.on != theGround && std::abs(onSurface(*moment.puts[size_t(held.on)], held).y()) <= own.reach)
                named[size_t(held.point)] = true;
        list.erase(std::remove_if(list.begin(), list.end(), [&](const Held &held) { return held.on == theGround && named[size_t(held.point)]; }), list.end());
    }
    std::sort(list.begin(), list.end(), [](const Held &a, const Held &b) { return std::tie(a.part, a.on, a.point) < std::tie(b.part, b.on, b.point); });
    return list;
}

using Run = std::pair<const Held *, const Held *>;
// The stretch of the list that is of one part on one thing, from here on.
Run runFrom(const Held *at, const Held *end) {
    const Held *last = at;
    while (last != end && last->part == at->part && last->on == at->on)
        ++last;
    return {at, last};
}

void touchesOf(const Moment &moment, int body, const std::vector<Held> &held, FrameSeen *seen) {
    const Put &put = *moment.puts[size_t(body)];
    for (const Held *at = held.data(), *end = at + held.size(); at != end;) {
        const Run run = runFrom(at, end);
        Touch touch{body, at->part, at->on, {}};
        for (const Held *one = run.first; one != run.second; ++one)
            touch.place += put.points[one->point];
        touch.place /= float(run.second - run.first);
        seen->touches.push_back(touch);
        at = run.second;
    }
}

void slipsOf(const Setting &with, const Moment &now, const Moment &next, int body, const std::vector<Held> &before, const std::vector<Held> &after,
             FrameSeen *seen) {
    const Body &own = with.result.bodies[size_t(body)];
    const Put &from = *now.puts[size_t(body)], &to = *next.puts[size_t(body)];
    if (from.form != to.form)
        return;
    const Held *a = before.data(), *b = after.data(), *endA = a + before.size(), *endB = b + after.size();
    while (a != endA && b != endB) {
        const auto key = [](const Held *one) { return std::pair(one->part, one->on); };
        if (key(a) != key(b)) {
            (key(a) < key(b) ? a = runFrom(a, endA).second : b = runFrom(b, endB).second);
            continue;
        }
        const Run ofA = runFrom(a, endA), ofB = runFrom(b, endB);
        a = ofA.second, b = ofB.second;
        const int on = ofA.first->on;
        const Put *under = on >= 0 ? now.puts[size_t(on)].get() : nullptr, *later = on >= 0 ? next.puts[size_t(on)].get() : nullptr;
        if (under && under->form != later->form)
            continue;
        Slip slip;
        slip.body = body, slip.part = ofA.first->part, slip.on = on;
        slip.length = inf;
        const auto over = [&](const Held &held, const V &gone, const V &place) {
            V square = up;
            if (under) {
                const TriangleTree &tree = under->tree(size_t(held.solid));
                square = tree.normal(held.triangle);
            }
            const float rise = V::dotProduct(gone, square);
            const V along = gone - square * rise;
            if (along.length() < slip.length) {
                slip.length = along.length();
                slip.way = along;
                slip.rise = std::abs(rise);
                slip.place = place;
            }
        };
        const auto carried = [&](const Held &held) { return under && later != under ? onSurface(*later, held) - onSurface(*under, held) : V(); };
        const auto tryPoint = [&](const Held &held) {
            over(held, to.points[held.point] - from.points[held.point] - carried(held), (to.points[held.point] + from.points[held.point]) / 2);
        };
        // What touches at both frames; and where nothing does, as something
        // rolls, what touches at either.
        bool both = false;
        for (const Held *i = ofA.first, *j = ofB.first; i != ofA.second && j != ofB.second;) {
            if (i->point == j->point) {
                tryPoint(*i);
                both = true;
                ++i, ++j;
            } else {
                i->point < j->point ? ++i : ++j;
            }
        }
        if (!both)
            for (const Run &run : {ofA, ofB})
                for (const Held *one = run.first; one != run.second; ++one)
                    tryPoint(*one);
        // A solid thing turns and goes as one, so how fast it goes where it
        // touches can be told without following any of its points: a ball that
        // rolls stands still there, however far it rolls in a frame.
        if (!own.bends) {
            V place;
            for (const Run &run : {ofA, ofB}) {
                V middle;
                for (const Held *one = run.first; one != run.second; ++one)
                    middle += (run == ofA ? from : to).points[one->point];
                place += middle / float(run.second - run.first) / 2;
            }
            QQuaternion turned = (to.turn * from.turn.inverted()).normalized();
            if (turned.scalar() < 0)
                turned = -turned;
            const float half = std::acos(std::clamp(turned.scalar(), -1.0f, 1.0f));
            const V about = turned.vector().normalized(), arm = place - (from.origin + to.origin) / 2, gone = to.origin - from.origin - carried(*ofA.first);
            // A wheel that turns by more than half round a frame looks as if it
            // went the other way: it is taken to turn as it rolls best.
            for (const float spin : {2 * half, 2 * half - float(2 * M_PI)})
                over(*ofA.first, gone + V::crossProduct(about * spin, arm), place);
        }
        seen->slips.push_back(slip);
    }
}

int nearestPart(const Put &put, const V &place) {
    if (put.form->part.isEmpty())
        return -1;
    int part = -1;
    float least = inf;
    for (int p : put.form->touching)
        if (const float away = (put.points[p] - place).lengthSquared(); away < least) {
            least = away;
            part = put.form->part[p];
        }
    return part;
}

void intoOf(const Setting &with, const Moment &moment, int a, int b, std::vector<Into> *list) {
    const Put &one = *moment.puts[size_t(a)], &other = *moment.puts[size_t(b)];
    const Body &bodyA = with.result.bodies[size_t(a)], &bodyB = with.result.bodies[size_t(b)];
    const float reach = std::min(bodyA.tolerance, bodyB.tolerance);
    Into deepest{a, b, -1, -1, 0, {}, {}};
    for (size_t i = 0; i < one.boxes.size(); ++i) {
        if (describing::boxGap(one.boxes[i], other.box) > 0)
            continue;
        for (size_t j = 0; j < other.boxes.size(); ++j) {
            if (describing::boxGap(one.boxes[i], other.boxes[j]) > 0)
                continue;
            const SurfaceContact contact = contactOf(one.tree(i), other.tree(j), reach);
            if (contact.overlapping && contact.depth > deepest.depth) {
                deepest.depth = contact.depth;
                deepest.place = (contact.low + contact.high) / 2;
                deepest.out = contact.out.normalized() * contact.depth;
            }
        }
    }
    if (deepest.depth <= 0)
        return;
    deepest.partA = nearestPart(one, deepest.place);
    deepest.partB = nearestPart(other, deepest.place);
    list->push_back(deepest);
}

// The pairs of bodies whose boxes meet, one of them moving at least, each once and in order.
std::vector<std::pair<int, int>> nearPairs(const Setting &with, const std::vector<std::shared_ptr<const Put>> &puts) {
    std::vector<int> order, moving;
    for (int body = 0; body < int(puts.size()); ++body)
        if (puts[size_t(body)]->visible && puts[size_t(body)]->box.valid() && !with.result.bodies[size_t(body)].tooFine)
            order.push_back(body);
    const auto low = [&](int body) { return puts[size_t(body)]->box.min.x(); };
    std::sort(order.begin(), order.end(), [&](int a, int b) { return std::pair(low(a), a) < std::pair(low(b), b); });
    // By place in the order, so that what stands still looks only for what moves.
    std::vector<int> movingFrom(order.size() + 1, 0);
    for (size_t i = 0; i < order.size(); ++i) {
        movingFrom[i] = int(moving.size());
        if (with.result.bodies[size_t(order[i])].moves)
            moving.push_back(order[i]);
    }
    movingFrom[order.size()] = int(moving.size());
    std::vector<std::pair<int, int>> pairs;
    for (size_t i = 0; i < order.size(); ++i) {
        const int a = order[i];
        const Box &box = puts[size_t(a)]->box;
        const bool moves = with.result.bodies[size_t(a)].moves;
        const std::vector<int> &others = moves ? order : moving;
        for (size_t j = moves ? i + 1 : size_t(movingFrom[i]); j < others.size() && low(others[j]) <= box.max.x(); ++j) {
            const int b = others[j];
            if (b == a || describing::boxGap(box, puts[size_t(b)]->box) > 0)
                continue;
            const int rowA = with.result.bodies[size_t(a)].row, rowB = with.result.bodies[size_t(b)].row;
            if (with.told[rowA] || with.told[rowB])
                pairs.emplace_back(std::min(a, b), std::max(a, b));
        }
    }
    std::sort(pairs.begin(), pairs.end());
    return pairs;
}

// Two bodies that hold their shape, and how deep they were in each other where
// they stood so to each other. Parts that go along together are measured once.
struct Met {
    std::shared_ptr<const Form> formA, formB;
    QMatrix4x4 placeA, placeB;
    std::vector<Into> into; // One, or none.
};
using Mets = std::map<std::pair<int, int>, Met>;

// Whether they stand to each other as they did then.
bool standsSo(const Met &met, const Put &a, const Put &b) {
    if (met.formA != a.form || met.formB != b.form)
        return false;
    const QMatrix4x4 then = met.placeA.inverted() * met.placeB, now = a.place.inverted() * b.place;
    const auto far = [](const V &v) { return std::max({std::abs(v.x()), std::abs(v.y()), std::abs(v.z())}); };
    const float little = 2e-5f * std::max(longest(a.box), longest(b.box)) + 4e-6f * std::max(far(a.box.min), far(a.box.max));
    const QMatrix4x4 local = b.place.inverted();
    for (int corner = 0; corner < 8; ++corner) {
        const V at = local.map(V(corner & 1 ? b.box.max.x() : b.box.min.x(), corner & 2 ? b.box.max.y() : b.box.min.y(), corner & 4 ? b.box.max.z() : b.box.min.z()));
        if (a.place.mapVector(now.map(at) - then.map(at)).length() > little)
            return false;
    }
    for (int c = 0; c < 3; ++c)
        if (std::abs(met.placeA.column(c).length() - a.place.column(c).length()) > 1e-5f * a.place.column(c).length())
            return false;
    return true;
}

// The work it is to look at two bodies, in nanoseconds of one processor, by how
// many points either has where the other is. Those that are in each other take by
// far the longest.
double workFor(double points, bool inEachOther) { return inEachOther ? 200000 + 25000 * std::min(points, 3000.0) : 5000 + 2000 * points; }
double workOf(const Put &a, const Put &b, bool inEachOther) {
    qsizetype points = 0;
    for (const auto &[one, other] : {std::pair(&a, &b), std::pair(&b, &a)}) {
        const V low = other->box.min, high = other->box.max;
        for (const V &p : one->points)
            points += p.x() >= low.x() && p.x() <= high.x() && p.y() >= low.y() && p.y() <= high.y() && p.z() >= low.z() && p.z() <= high.z();
    }
    return workFor(double(points), inEachOther);
}

// Which of two pairs is looked at first where there is time for only some: what
// stands still or has bones before what else moves, as it is the floors and the
// characters that are looked at, and then those whose boxes are the deepest in
// each other for their size.
std::pair<int, float> urgency(const Setting &with, const Moment &moment, const std::pair<int, int> &pair) {
    const Body &a = with.result.bodies[size_t(pair.first)], &b = with.result.bodies[size_t(pair.second)];
    const Box &one = moment.puts[size_t(pair.first)]->box, &other = moment.puts[size_t(pair.second)]->box;
    float depth = inf;
    for (int axis = 0; axis < 3; ++axis)
        depth = std::min(depth, std::min(one.max[axis], other.max[axis]) - std::max(one.min[axis], other.min[axis]));
    const int rank = int(!a.moves || !b.moves) + int(a.skinned || b.skinned);
    return {rank, depth / std::max(1e-9f, std::min(longest(one), longest(other)))};
}

// rest is how they met at rest, and lately how they did in the frame before,
// which is kept for the next. No more pairs are looked at than there is work
// allowed for; those left out are counted, and named if left is given. The work is
// reckoned from what was found in batches of a fixed size, so that whichever and
// however many threads do it the same pairs are left out.
int intoAll(const Setting &with, const Moment &moment, std::vector<Into> *list, Mets *lately, const Mets &rest, double allowed, bool threads,
            std::set<std::pair<int, int>> *left = nullptr) {
    struct Look {
        std::pair<int, int> pair;
        std::vector<Into> into;
        bool looked = false;
        double work = 0;
    };
    std::vector<Look> looks;
    std::vector<size_t> todo;
    double most = 0;
    for (const auto &pair : nearPairs(with, moment.puts)) {
        const auto [a, b] = pair;
        const Body &bodyA = with.result.bodies[size_t(a)], &bodyB = with.result.bodies[size_t(b)];
        // What is made with the other, or cut its own place in it, fits it.
        if (describing::madeWith(with.stored[bodyA.row], with.stored[bodyB.row]))
            continue;
        const Put &one = *moment.puts[size_t(a)], &other = *moment.puts[size_t(b)];
        const Met *known = nullptr;
        if (!bodyA.bends && !bodyB.bends)
            for (const Mets *mets : {static_cast<const Mets *>(lately), &rest})
                if (const auto found = mets->find(pair); !known && found != mets->end() && standsSo(found->second, one, other))
                    known = &found->second;
        Look look{pair, {}, false, 0};
        if (known) {
            look.looked = true;
            look.into = known->into;
            for (Into &into : look.into) {
                into.place = one.place.map(known->placeA.inverted().map(into.place));
                into.out = one.place.mapVector(known->placeA.inverted().mapVector(into.out));
            }
        } else {
            todo.push_back(looks.size());
            most += workFor(double(one.points.size() + other.points.size()), true);
        }
        looks.push_back(std::move(look));
    }
    if (most > allowed) {
        std::vector<std::pair<int, float>> urgent(looks.size());
        for (size_t at : todo)
            urgent[at] = urgency(with, moment, looks[at].pair);
        std::sort(todo.begin(), todo.end(), [&](size_t a, size_t b) { return urgent[a] != urgent[b] ? urgent[a] > urgent[b] : a < b; });
    }
    constexpr size_t together = 32;
    size_t done = 0;
    for (double spent = 0; done < todo.size() && spent < allowed;) {
        const size_t from = done;
        done = std::min(todo.size(), from + together);
        const auto lookAt = [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                Look &look = looks[todo[from + size_t(i)]];
                intoOf(with, moment, look.pair.first, look.pair.second, &look.into);
                look.looked = true;
                look.work = workOf(*moment.puts[size_t(look.pair.first)], *moment.puts[size_t(look.pair.second)], !look.into.empty());
            }
        };
        if (threads)
            inRuns(qsizetype(done - from), 4, lookAt);
        else
            lookAt(0, qsizetype(done - from), 0);
        for (size_t i = from; i < done; ++i)
            spent += looks[todo[i]].work;
    }
    Mets now;
    for (Look &look : looks) {
        const auto [a, b] = look.pair;
        if (!look.looked) {
            if (left)
                left->insert(look.pair);
            continue;
        }
        list->insert(list->end(), look.into.begin(), look.into.end());
        if (with.result.bodies[size_t(a)].bends || with.result.bodies[size_t(b)].bends)
            continue;
        const Put &one = *moment.puts[size_t(a)], &other = *moment.puts[size_t(b)];
        now.insert({look.pair, Met{one.form, other.form, one.place, other.place, std::move(look.into)}});
    }
    *lately = std::move(now);
    return int(todo.size() - done);
}

bool linked(const QVector<int> &above, int a, int b) { return a == b || a < 0 || b < 0 || above[a] == b || above[b] == a; }

// Where the surface of a bending body has gone into another part of the body.
void foldsOf(const Setting &with, const Put &put, int body, std::vector<Fold> *list) {
    const Form &form = *put.form;
    if (form.tried.empty() || form.rest.isEmpty())
        return;
    const Body &own = with.result.bodies[size_t(body)];
    const QVector<int> &above = with.above[size_t(body)];
    std::vector<V> normals(size_t(put.points.size()));
    for (const Form::Solid &solid : form.solids)
        for (qsizetype i = 0; i + 2 < solid.order.corners.size(); i += 3) {
            const int *c = solid.order.corners.constData() + i;
            const V square = V::crossProduct(put.points[c[1]] - put.points[c[0]], put.points[c[2]] - put.points[c[0]]);
            for (int k = 0; k < 3; ++k)
                normals[size_t(c[k])] += square;
        }
    // Askew, so that no ray runs along an edge of anything typed by hand.
    static const V askew = V(0.5377f, 0.7721f, 0.3388f).normalized(), other = V(-0.7431f, 0.2917f, 0.6023f).normalized();
    static const std::vector<V> ways = [] {
        std::vector<V> all;
        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y)
                for (int z = -1; z <= 1; ++z)
                    if (x || y || z)
                        all.push_back(V(x + 0.013f, y + 0.007f, z - 0.011f).normalized());
        return all;
    }();
    struct Found {
        struct Point {
            V at;
            bool ofA;
            int solid;
            bool inward;
        };
        int count = 0;
        Fold deepest;
        std::vector<Point> points;
    };
    std::map<std::pair<int, int>, Found> found;
    const float off = 0.002f * own.size;
    std::vector<Crossing> crossings;
    for (const Form::Tried &tried : form.tried) {
        const Form::Solid &solid = form.solids[size_t(tried.solid)];
        const bool inward = solid.inward != put.mirrored;
        const V normal = normals[size_t(tried.point)].normalized() * (inward ? -1 : 1);
        if (normal.isNull())
            continue;
        const TriangleTree &tree = put.tree(size_t(tried.solid));
        const V from = put.points[tried.point] + normal * off;
        crossingsOf(tree, from, askew, inward, &crossings);
        if (timesAround(crossings) < 1)
            continue;
        crossingsOf(tree, from, other, inward, &crossings);
        if (timesAround(crossings) < 1)
            continue;
        // The nearest way out, and through which part of the body it goes.
        float least = inf;
        int through = -1;
        for (size_t w = 0; w <= ways.size(); ++w)
            if (const auto [far, triangle] = wayOut(tree, from, w < ways.size() ? ways[w] : normal, inward); far < least) {
                least = far;
                through = triangle;
            }
        if (through < 0)
            continue;
        const int *corner = solid.order.corners.constData() + 3 * qsizetype(through);
        const int mine = form.part[tried.point], its = form.part[corner[0]];
        // The inside of a bent knee folds into itself: that is skin that lies
        // side by side at rest, and is no part going into another.
        float apart = inf;
        for (int k = 0; k < 3; ++k)
            apart = std::min(apart, (form.rest[tried.point] - form.rest[corner[k]]).length());
        const float depth = least + off;

        if (linked(above, mine, its) || apart < std::max(3 * depth, 0.06f * own.size))
            continue;
        Found &one = found[{std::min(mine, its), std::max(mine, its)}];
        ++one.count;
        one.points.push_back({from, mine < its, tried.solid, inward});
        if (depth > one.deepest.depth)
            one.deepest = {body, std::min(mine, its), std::max(mine, its), depth, put.points[tried.point], {}};
    }
    for (auto &[parts, one] : found) {
        if (one.count < 2)
            continue;
        // What parts the two takes every point of the one out of the other, and
        // those of the other the other way. To the side, if that is about as
        // near, as what stands can't go down and shouldn't go up.
        constexpr size_t most = 60;
        const size_t every = (one.points.size() + most - 1) / most;
        float least = inf;
        for (const V &way : ways) {
            float far = 0;
            const float dearer = std::abs(way.y()) < 0.02f ? 1 : 2;
            for (size_t i = 0; i < one.points.size() && far * dearer < least; i += every) {
                const auto &point = one.points[i];
                const float out = wayOut(put.tree(size_t(point.solid)), point.at, point.ofA ? way : -way, point.inward).first;
                far = std::max(far, out < inf ? out : 0);
            }
            if (far * dearer < least) {
                least = far * dearer;
                one.deepest.out = way * (far + off);
            }
        }
        list->push_back(one.deepest);
    }
}

void bendsOf(const Setting &with, const Put &put, const QVector<PoseAt> &bones, int body, FrameSeen *seen) {
    const Form &form = *put.form;
    if (form.rest.isEmpty() || put.points == form.rest)
        return;
    const Body &own = with.result.bodies[size_t(body)];
    // Made larger all over it isn't stretched.
    std::vector<float> times;
    times.reserve(form.edges.size());
    for (const Form::Edge &edge : form.edges)
        times.push_back((put.points[edge.a] - put.points[edge.b]).length() / edge.length);
    float usual = 1;
    if (!times.empty()) {
        std::vector<float> sorted = times;
        std::nth_element(sorted.begin(), sorted.begin() + qsizetype(sorted.size() / 2), sorted.end());
        usual = std::max(1e-3f, sorted[sorted.size() / 2]);
    }
    Stretch most{body, -1, 0, 1, {}};
    for (size_t i = 0; i < times.size(); ++i) {
        const Form::Edge &edge = form.edges[i];
        const float by = times[i] / usual;
        // A tiny edge that is stretched is seen by nobody.
        if (by < 2 || by * edge.length < 0.03f * own.size)
            continue;
        ++most.count;
        if (by > most.times) {
            most.times = by;
            most.part = form.part[edge.a];
            most.place = (put.points[edge.a] + put.points[edge.b]) / 2;
        }
    }
    if (most.count)
        seen->stretches.push_back(most);
    for (const Form::Round &round : form.joints) {
        if (!(round.room > 0))
            continue;
        const V middle = bones[round.part].position;
        const float share = float(roomIn(round.corners, put.points, round.beside ? middleOf(round.corners, put.points) : middle) / round.room) / (usual * usual * usual);
        if (share < 0.8f)
            seen->joints.push_back({body, round.part, share, middle});
    }
}

void gapOf(const Setting &with, const Moment &moment, int body, FrameSeen *seen) {
    const Body &own = with.result.bodies[size_t(body)];
    const Put &put = *moment.puts[size_t(body)];
    QVector<int> lowest;
    for (int p : put.form->touching)
        if (put.points[p].y() <= put.box.min.y() + 0.02f * own.size)
            lowest << p;
    constexpr qsizetype most = 24;
    const qsizetype every = std::max<qsizetype>(1, lowest.size() / most);
    Gap gap{body, theGround, with.result.ground ? put.box.min.y() : inf};
    for (int under = 0; under < int(moment.puts.size()); ++under) {
        const Put &other = *moment.puts[size_t(under)];
        if (!other.visible || !carries(with, under, body) || !shareGround(put.box, other.box, 0) || other.box.min.y() > put.box.max.y()
            || put.box.min.y() - other.box.max.y() > gap.gap)
            continue;
        for (qsizetype i = 0; i < lowest.size(); i += every) {
            Held held;
            float height = 0;
            if (heightOver(other, put.points[lowest[i]], 0, std::max(0.0f, gap.gap), &height, &held) && height <= gap.gap)
                gap.gap = height, gap.over = under;
        }
    }
    if (gap.gap < inf && gap.gap > 0)
        seen->gaps.push_back(gap);
}

void look(const Setting &with, const Moment &now, const Moment *next, const QVector<SceneObject> &shown, Mets *lately, const Mets &rest, double allowed, FrameSeen *seen,
          std::set<std::pair<int, int>> *left) {
    const std::vector<Body> &bodies = with.result.bodies;
    seen->frame = now.frame;
    for (int at = 0; at < with.result.movers.size(); ++at) {
        const int body = with.result.movers[at];
        const Put &put = *now.puts[size_t(body)];
        BodyAt &entry = seen->bodies.emplace_back();
        entry.visible = put.visible;
        entry.box = put.box;
        if (!put.visible)
            continue;
        if (next && next->puts[size_t(body)]->form == put.form && next->puts[size_t(body)]->visible && !put.points.isEmpty()) {
            const QVector<V> &later = next->puts[size_t(body)]->points;
            double sum = 0;
            for (qsizetype p = 0; p < put.points.size(); ++p)
                sum += double((later[p] - put.points[p]).length());
            entry.stirred = float(sum / double(put.points.size()));
        }
        if (!with.told[bodies[size_t(body)].row])
            continue;
        touchesOf(now, body, now.held[size_t(at)], seen);
        if (next)
            slipsOf(with, now, *next, body, now.held[size_t(at)], next->held[size_t(at)], seen);
        if (bodies[size_t(body)].skinned && !bodies[size_t(body)].tooFine) {
            foldsOf(with, put, body, &seen->folds);
            QVector<PoseAt> bones;
            for (int row : bodies[size_t(body)].bones)
                bones << PoseAt{shown[row].position, shown[row].scale, QQuaternion(), true};
            bendsOf(with, put, bones, body, seen);
        }
    }
    seen->leftOut = intoAll(with, now, &seen->into, lately, rest, allowed, false, left);
    if (!with.gaps)
        return;
    std::unordered_set<int> met;
    for (const Touch &touch : seen->touches)
        met.insert(touch.body);
    for (const Into &into : seen->into)
        met.insert(into.a), met.insert(into.b);
    for (int body : with.result.movers) {
        const Put &put = *now.puts[size_t(body)];
        const bool cloth = bodies[size_t(body)].bends && !bodies[size_t(body)].skinned;
        if (put.visible && put.box.valid() && !bodies[size_t(body)].tooFine && !cloth && !met.count(body) && with.told[bodies[size_t(body)].row])
            gapOf(with, now, body, seen);
    }
}

// Everything where a frame has it, but not yet what stands on what.
Moment placesOf(const Setting &with, const QVector<SceneObject> &shown, int frame, const Moment *like) {
    Moment moment;
    moment.frame = frame;
    moment.puts = with.still;
    const std::vector<Body> &bodies = with.result.bodies;
    for (int body : with.result.movers)
        moment.puts[size_t(body)] = putOf(with, bodies[size_t(body)], shown[bodies[size_t(body)].row],
                                          like && like->puts[size_t(body)]->form ? like->puts[size_t(body)]->form : with.still[size_t(body)]->form);
    return moment;
}
Moment momentOf(const Setting &with, const QVector<SceneObject> &shown, int frame, const Moment *like) {
    Moment moment = placesOf(with, shown, frame, like);
    for (int body : with.result.movers)
        moment.held.push_back(with.told[with.result.bodies[size_t(body)].row] ? heldBy(with, moment, body) : std::vector<Held>());
    return moment;
}

// What one point takes to look for what is under it, and all that a frame takes
// but for what goes into what, in nanoseconds.
constexpr double workOfPoint = 250;
double steadyWork(const Setting &with, const Moment &moment, const QVector<int> &unders) {
    double work = 1500.0 * double(with.stored.size()) + 1500.0 * double(nearPairs(with, moment.puts).size());
    for (qsizetype i = 0; i < with.result.movers.size(); ++i) {
        const int body = with.result.movers[i];
        const Put &put = *moment.puts[size_t(body)];
        const Body &own = with.result.bodies[size_t(body)];
        work += double(put.points.size()) * (own.bends ? 400 : 60) + 50.0 * double(moment.puts.size());
        if (put.form)
            work += double(unders[i]) * double(put.form->touching.size() / own.sparse) * workOfPoint;
        if (own.skinned && put.form)
            work += double(put.form->tried.size()) * 2500;
        if (own.remade)
            work += double(put.points.size()) * 4000;
    }
    return work;
}
// What goes into what takes, by a few of the pairs, evenly taken.
double pairsWork(const Setting &with, const Moment &moment, const Mets &rest) {
    std::vector<std::pair<int, int>> pairs = nearPairs(with, moment.puts);
    pairs.erase(std::remove_if(pairs.begin(), pairs.end(), [&](const std::pair<int, int> &pair) {
        return describing::madeWith(with.stored[with.result.bodies[size_t(pair.first)].row], with.stored[with.result.bodies[size_t(pair.second)].row]);
    }), pairs.end());
    constexpr size_t most = 64;
    const size_t tried = std::min(most, pairs.size());
    double work = 0;
    for (size_t i = 0; i < tried; ++i) {
        const auto pair = pairs[i * pairs.size() / tried];
        const Body &one = with.result.bodies[size_t(pair.first)], &other = with.result.bodies[size_t(pair.second)];
        if (const auto met = rest.find(pair); met != rest.end() && !one.bends && !other.bends
            && standsSo(met->second, *moment.puts[size_t(pair.first)], *moment.puts[size_t(pair.second)]))
            continue;
        std::vector<Into> into;
        intoOf(with, moment, pair.first, pair.second, &into);
        work += workOf(*moment.puts[size_t(pair.first)], *moment.puts[size_t(pair.second)], !into.empty());
    }
    return tried ? work * double(pairs.size()) / double(tried) : 0;
}

} // namespace

QVector<int> families(const QVector<SceneObject> &stored) {
    QVector<int> with(stored.size());
    std::iota(with.begin(), with.end(), 0);
    const auto top = [&](int row) {
        while (with[row] != row)
            row = with[row] = with[with[row]];
        return row;
    };
    const auto join = [&](int a, int b) {
        a = top(a), b = top(b);
        with[std::max(a, b)] = std::min(a, b);
    };
    const QVector<int> parents = parentRows(stored);
    QHash<QString, int> rowOf;
    for (int row = 0; row < stored.size(); ++row)
        rowOf.insert(stored[row].key, row);
    for (int row = 0; row < stored.size(); ++row) {
        // Who stands on what carries him isn't a part of it.
        if (const int parent = parents[row]; parent >= 0 && !(stored[row].isBone() && !stored[parent].isBone()))
            join(row, parent);
        if (const Modifier *skin = skinOn(stored[row]))
            for (const SkinBone &one : skin->bones)
                if (const int bone = rowOf.value(one.bone, -1); bone >= 0)
                    join(row, bone);
        for (const QString &key : {stored[row].rig.reach.target, stored[row].rig.reach.pole})
            if (const int other = key.isEmpty() ? -1 : rowOf.value(key, -1); other >= 0 && !stored[other].hasMesh())
                join(row, other);
    }
    for (int row = 0; row < stored.size(); ++row)
        with[row] = top(row);
    return with;
}

bool hangsFrom(const QVector<int> &parents, int row, int above) {
    for (int steps = 0; row >= 0 && steps <= parents.size(); ++steps, row = parents[row])
        if (row == above)
            return true;
    return false;
}

Measured measured(const QVector<SceneObject> &stored, int first, int last, const QVector<bool> &told, double work) {
    Measured result;
    result.first = first;
    result.last = last;
    Setting with{stored, result, parentRows(stored), families(stored), animatedRows(stored), told, {}, {}, {}, true};
    const QVector<bool> bent = bentRows(stored, with.moves);
    const int count = int(stored.size()), frames = last - first + 1;

    // What moves. Of too many the first are looked at, those asked for before the rest.
    const qsizetype mostRows = std::max<qsizetype>(1, mostPlaces / frames);
    for (int row = 0; row < count; ++row)
        if ((with.moves[row] || bent[row]) && told[row]) {
            if (result.rows.size() < mostRows)
                result.rows << row;
            else
                ++result.leftOut, with.told[row] = false;
        }
    result.poses.assign(size_t(result.rows.size()), std::vector<PoseAt>(size_t(frames)));

    // Whether its faces may be others from frame to frame: by a recipe or a
    // cut that goes by something that moves.
    QHash<QString, int> rowOf;
    for (int row = 0; row < count; ++row)
        rowOf.insert(stored[row].key, row);
    QVector<bool> remade(count, false);
    for (bool more = true; more;) {
        more = false;
        for (int row = 0; row < count; ++row) {
            if (remade[row] || !stored[row].hasMesh())
                continue;
            for (const Modifier &modifier : stored[row].modifiers) {
                if (!modifier.enabled || modifier.type == Modifier::Skin)
                    continue;
                bool changes = modifier.type == Modifier::Recipe && !modifier.formulas.isEmpty();
                for (const QString &key : modifier.uses())
                    if (const int other = rowOf.value(key, -1); other >= 0)
                        changes = changes || with.moves[other] || with.moves[row] || remade[other] || bent[other];
                if (changes)
                    remade[row] = more = true;
            }
        }
    }

    // Still things are measured once. Those not seen in any frame are left out:
    // seen at all is told by the keys, as only those change it.
    const QVector<SceneObject> begun = shownScene(stored, first);
    for (int row = 0; row < count; ++row) {
        const SceneObject &object = stored[row];
        const bool moves = with.moves[row] || bent[row] || remade[row];
        if (!object.hasMesh() || (!moves && !begun[row].visible) || object.tool)
            continue;
        Body body;
        body.row = row;
        body.moves = moves;
        body.remade = remade[row];
        body.bends = bent[row] || remade[row];
        if (const Modifier *skin = skinOn(object)) {
            for (const SkinBone &one : skin->bones)
                if (const int bone = rowOf.value(one.bone, -1); bone >= 0)
                    body.bones << bone;
            body.skinned = !body.bones.isEmpty();
            body.bends = body.bends || body.skinned;
        }
        result.bodies.push_back(body);
    }
    // Which part of a body a part goes on from: the nearest bone above it that
    // the skin follows as well.
    for (const Body &body : result.bodies) {
        QVector<int> above(body.bones.size(), -1);
        for (qsizetype i = 0; i < body.bones.size(); ++i)
            for (int row = with.parents[body.bones[i]], steps = 0; row >= 0 && steps < count; row = with.parents[row], ++steps)
                if (const qsizetype at = body.bones.indexOf(row); at >= 0) {
                    above[i] = int(at);
                    break;
                }
        with.above.push_back(above);
    }
    Box all;
    int wide = -1;
    for (size_t at = 0; at < result.bodies.size(); ++at) {
        Body &body = result.bodies[at];
        SceneObject seen = begun[body.row];
        seen.visible = true;
        const PolyMesh mesh = evaluatedMesh(seen);
        // The list it came from keeps what was worked out.
        begun[body.row].evaluated = seen.evaluated;
        qsizetype triangles = 0;
        for (const Face face : mesh.faces)
            triangles += std::max<qsizetype>(0, face.size() - 2);
        body.triangles = int(std::min<qsizetype>(triangles, std::numeric_limits<int>::max()));
        body.tooFine = triangles > mostTriangles;
        Box box;
        const QMatrix4x4 place = objectTransform(seen);
        for (const V &p : mesh.vertices)
            box.add(place.map(p));
        body.size = longest(box);
        body.tolerance = std::clamp(describeToleranceShare * body.size, describeLeastTolerance, describeTolerance);
        // A sole that is smooth and gives lifts a little as it stands.
        body.reach = std::max(body.tolerance, (body.skinned ? 0.01f : 0.004f) * body.size);
        body.still = box;
        with.still.push_back(putOf(with, body, seen, nullptr));
        with.moverAt << (body.moves ? int(result.movers.size()) : -1);
        if (body.moves)
            result.movers << int(at);
        else if (wide < 0 || widthOnGround(box) > widthOnGround(with.still[size_t(wide)]->box))
            wide = int(at);
        all.add(box);
    }
    // What stands still on a thing that moves, and on nothing else, is left behind
    // by it: it is looked at as if it moved.
    if (!result.movers.isEmpty()) {
        Moment begins;
        begins.puts = with.still;
        for (size_t at = 0; at < result.bodies.size(); ++at) {
            Body &own = result.bodies[at];
            if (own.moves || !told[own.row])
                continue;
            const Box &box = with.still[at]->box;
            const bool near = box.valid() && std::any_of(result.movers.cbegin(), result.movers.cend(), [&](int other) {
                                  return result.bodies[size_t(other)].moves && describing::boxGap(box, with.still[size_t(other)]->box) <= own.reach;
                              });
            if (!near)
                continue;
            const std::vector<Held> held = heldBy(with, begins, int(at));
            // By its underside, and by more than a corner of it: a hub that sails
            // turn on touches them, and doesn't stand there.
            Box under;
            bool low = !held.empty();
            for (const Held &one : held) {
                const V &p = with.still[at]->points[one.point];
                under.add(p);
                low = low && one.on != theGround && result.bodies[size_t(one.on)].moves && p.y() < box.min.y() + 0.03f * own.size;
            }
            own.waits = low && widthOnGround(under) > 0.1f * widthOnGround(box);
        }
        for (size_t at = 0; at < result.bodies.size(); ++at)
            if (result.bodies[at].waits) {
                with.moverAt[qsizetype(at)] = int(result.movers.size());
                result.movers << int(at);
            }
    }
    with.gaps = double(result.movers.size()) * double(result.bodies.size()) <= 4e5;
    // The widest thing that stands still is the ground, if most of the scene is
    // over it: where that goes below y = 0, there is no other ground there. Nor
    // is there one where something stands still wholly under it.
    if (wide >= 0) {
        const Box &box = with.still[size_t(wide)]->box;
        if (widthOnGround(box) > 0.25f * widthOnGround(all) && box.min.y() < -result.bodies[size_t(wide)].tolerance
            && box.max.y() - box.min.y() < 0.5f * std::max(box.size().x(), box.size().z()) && std::abs(box.max.y()) > result.bodies[size_t(wide)].tolerance)
            result.ground = false;
    }
    for (size_t at = 0; at < result.bodies.size(); ++at)
        if (!result.bodies[at].moves && with.still[at]->box.valid() && with.still[at]->box.max.y() < -result.bodies[at].tolerance)
            result.ground = false;

    // A few of the frames, by which it is reckoned how much there is to do.
    constexpr int tries = 4;
    std::array<Moment, tries> tried;
    std::array<QVector<int>, tries> unders;
    if (!result.movers.isEmpty()) {
        inRuns(tries, 1, [&](qsizetype from, qsizetype to, int) {
            for (qsizetype i = from; i < to; ++i) {
                const int frame = first + int((frames - 1) * i / (tries - 1));
                tried[size_t(i)] = placesOf(with, shownScene(stored, frame), frame, nullptr);
                for (int body : result.movers) {
                    int count = result.ground ? 1 : 0;
                    const Put &put = *tried[size_t(i)].puts[size_t(body)];
                    if (put.visible && put.box.valid())
                        for (int under = 0; under < int(result.bodies.size()); ++under)
                            count += mayHold(with, tried[size_t(i)], under, body);
                    unders[size_t(i)] << count;
                }
            }
        });
        // A thing with many others under it, as in a heap, is felt for by fewer of
        // its points, so that this takes no more than a fixed share of the work.
        // What needs less than an equal part of that leaves the rest to the others:
        // a walker among boxes has far more points than they have.
        std::vector<double> needs(size_t(result.movers.size()), 0);
        std::vector<int> most(needs.size(), 1);
        for (size_t i = 0; i < needs.size(); ++i) {
            for (const QVector<int> &count : unders)
                most[i] = std::max(most[i], count[qsizetype(i)]);
            if (const auto &form = with.still[size_t(result.movers[qsizetype(i)])]->form)
                needs[i] = double(form->touching.size()) * most[i] * workOfPoint;
        }
        std::vector<double> sorted = needs;
        std::sort(sorted.begin(), sorted.end());
        double left = work / 3 / std::min(frames, leastLooked), share = std::numeric_limits<double>::max();
        for (size_t i = 0; i < sorted.size(); ++i) {
            const double equal = left / double(sorted.size() - i);
            if (sorted[i] > equal) {
                share = equal;
                break;
            }
            left -= sorted[i];
        }
        for (size_t i = 0; i < needs.size(); ++i)
            if (needs[i] > share) {
                const std::shared_ptr<const Form> &form = with.still[size_t(result.movers[qsizetype(i)])]->form;
                const double points = std::max(60.0, share / workOfPoint / most[i]);
                result.bodies[size_t(result.movers[qsizetype(i)])].sparse = std::max(1, int(std::ceil(double(form->touching.size()) / points)));
            }
    }

    Mets rested;
    // At rest: what overlaps there is made so, and a sole that hangs a little
    // over the ground stands on it.
    if (!result.movers.isEmpty()) {
        QVector<SceneObject> rest = stored;
        for (int body : result.movers)
            rest[result.bodies[size_t(body)].row].visible = true;
        const Moment moment = momentOf(with, rest, first, nullptr);
        result.restLeftOut = intoAll(with, moment, &result.restInto, &rested, {}, work / 6, true);
        FrameSeen seen;
        for (int body : result.movers) {
            Body &own = result.bodies[size_t(body)];
            if (own.tooFine || !told[own.row] || !moment.puts[size_t(body)]->box.valid())
                continue;
            if (own.skinned)
                foldsOf(with, *moment.puts[size_t(body)], body, &result.restFolds);
            if (with.gaps && moment.held[size_t(with.moverAt[body])].empty())
                gapOf(with, moment, body, &seen);
        }
        for (const Gap &gap : seen.gaps)
            if (Body &own = result.bodies[size_t(gap.body)]; own.skinned && gap.gap < 0.015f * own.size)
                own.reach += gap.gap;
    }

    // How much there is to do, by a few of the frames.
    double bytes = double(count) * 2000, allowed = work;
    for (int body : result.movers)
        bytes += double(result.bodies[size_t(body)].triangles) * 100;
    if (!result.movers.isEmpty()) {
        std::array<double, tries> steady{}, pairs{};
        inRuns(tries, 1, [&](qsizetype from, qsizetype to, int) {
            for (qsizetype i = from; i < to; ++i) {
                steady[size_t(i)] = steadyWork(with, tried[size_t(i)], unders[size_t(i)]);
                pairs[size_t(i)] = pairsWork(with, tried[size_t(i)], rested);
                tried[size_t(i)] = Moment();
            }
        });
        const double each = std::accumulate(steady.begin(), steady.end(), 0.0) / tries, into = std::accumulate(pairs.begin(), pairs.end(), 0.0) / tries;
        // Frames are left out first, down to some, and then pairs in each frame; and
        // yet more frames where all else in them is too much by itself.
        const double wanted = std::min(std::ceil((each + into) * frames / work), std::max(1.0, std::floor(double(frames) / leastLooked)));
        result.stride = int(std::clamp(std::max(wanted, std::ceil(each * frames / (0.6 * work))), 1.0, double(std::max(1, frames - 1))));
        const double looks = (frames - 1) / result.stride + 1;
        // What is reckoned from a few frames may be less than what others take, so
        // where it all fits they may take half as much again.
        const double full = (each + into) * looks <= work ? 1.5 * work : work;
        allowed = std::max(full / looks - each, 0.1 * work / looks);
    }
    const int looked = (frames - 1) / result.stride + 1;
    result.frames.resize(size_t(looked));

    // Always the same few frames together, whoever does them; fewer where there are
    // few, so that there is enough to go round.
    const int together = std::clamp(looked / 16, 1, 8);
    const int chunks = (looked + together - 1) / together;
    const int workers = int(std::clamp(700e6 / (2 * bytes), 1.0, double(std::min(chunks, mostRuns()))));
    std::atomic<int> nextChunk{0};
    // Between those looked at only the places are asked for, which no cut changes.
    QVector<SceneObject> uncut = stored;
    if (result.stride > 1 && hasCuts(stored))
        for (SceneObject &object : uncut)
            object.modifiers.clear();
    const auto poseAll = [&](const QVector<SceneObject> &shown, int frame) {
        for (qsizetype i = 0; i < result.rows.size(); ++i) {
            const SceneObject &object = shown[result.rows[i]];
            result.poses[size_t(i)][size_t(frame - first)] = {object.position, object.scale, QQuaternion::fromEulerAngles(object.rotation), object.visible};
        }
    };
    const auto lookAll = [&] {
        for (int chunk; (chunk = nextChunk++) < chunks;) {
            const int from = chunk * together, to = std::min(looked, from + together);
            Moment now;
            Mets lately;
            QVector<SceneObject> shown = shownScene(stored, first + from * result.stride);
            now = momentOf(with, shown, first + from * result.stride, nullptr);
            for (int at = from; at < to; ++at) {
                const int frame = first + at * result.stride;
                poseAll(shown, frame);
                for (int between = frame + 1; between < std::min(frame + result.stride, last + 1); ++between)
                    poseAll(shownScene(uncut, between), between);
                Moment next;
                QVector<SceneObject> later;
                if (at + 1 < looked) {
                    later = shownScene(stored, frame + result.stride);
                    next = momentOf(with, later, frame + result.stride, &now);
                }
                look(with, now, at + 1 < looked ? &next : nullptr, shown, &lately, rested, allowed, &result.frames[size_t(at)],
                     at == 0 ? &result.notBegun : nullptr);
                now = std::move(next);
                shown = std::move(later);
            }
        }
    };
    std::vector<std::thread> threads;
    for (int i = 1; i < workers; ++i)
        threads.emplace_back(lookAll);
    lookAll();
    for (std::thread &thread : threads)
        thread.join();
    return result;
}

} // namespace motion
