#include "ground.h"

#include <QtMath>
#include <algorithm>
#include <cmath>

#include "cuts.h"
#include "meshes.h"
#include "modifiers.h"
#include "particles.h"
#include "picking.h"
#include "shownscene.h"

using V = QVector3D;

Ground::Ground(const QVector<SceneObject> &shown, const QVector<int> &rows) {
    for (int row : rows)
        if (shown[row].hasMesh())
            if (const auto tree = treeOf(shown[row], objectTransform(shown[row])))
                add({row, tree, false, {}, {}});
}

std::shared_ptr<const TriangleTree> Ground::treeOf(const SceneObject &object, const QMatrix4x4 &place, const std::vector<Area> &areas) {
    const PolyMesh mesh = evaluatedMesh(object);
    QVector<V> points;
    points.reserve(mesh.vertices.size());
    for (const V &p : mesh.vertices)
        points << place.map(p);
    QVector<int> corners;
    corners.reserve(6 * mesh.faces.size());
    for (int f = 0; f < int(mesh.faces.size()); ++f) {
        const Face face = mesh.faces[f];
        if (face.size() == 3)
            corners << face[0] << face[1] << face[2];
        else
            for (const std::array<int, 3> &t : faceTriangles(mesh, f))
                corners << t[0] << t[1] << t[2];
    }
    // Mirrored, its triangles go round the other way, and its top would be an underside.
    if (place.determinant() < 0)
        for (qsizetype t = 0; t < corners.size(); t += 3)
            std::swap(corners[t + 1], corners[t + 2]);
    if (!areas.empty()) {
        QVector<int> near;
        for (qsizetype t = 0; t < corners.size(); t += 3) {
            const V &a = points[corners[t]], &b = points[corners[t + 1]], &c = points[corners[t + 2]];
            const float x0 = std::min({a.x(), b.x(), c.x()}), x1 = std::max({a.x(), b.x(), c.x()}), z0 = std::min({a.z(), b.z(), c.z()}), z1 = std::max({a.z(), b.z(), c.z()});
            if (std::any_of(areas.cbegin(), areas.cend(), [&](const Area &one) { return x1 >= one.x0 && x0 <= one.x1 && z1 >= one.z0 && z0 <= one.z1; }))
                near << corners[t] << corners[t + 1] << corners[t + 2];
        }
        corners = near;
    }
    if (corners.isEmpty())
        return {};
    return std::make_shared<TriangleTree>(points, TriangleTree::sorted(points, corners), false);
}

namespace {
// The box round a box that is put somewhere else.
void putBox(const QMatrix4x4 &place, V *low, V *high) {
    const V middle = place.map((*low + *high) / 2), half = (*high - *low) / 2;
    V wide;
    for (int i = 0; i < 3; ++i)
        wide[i] = std::abs(place(i, 0)) * half.x() + std::abs(place(i, 1)) * half.y() + std::abs(place(i, 2)) * half.z();
    *low = middle - wide, *high = middle + wide;
}
} // namespace

void Ground::add(const Surface &surface) {
    V low = surface.tree->nodes().front().low, high = surface.tree->nodes().front().high;
    if (surface.carried)
        putBox(surface.place, &low, &high);
    m_top = std::max(m_top, high.y());
    m_size = std::max({m_size, high.x() - low.x(), high.z() - low.z()});
    m_surfaces.push_back(surface);
}

double Ground::over() const {
    // By its own size over it, as a ray that starts on a surface may miss it.
    return double((m_still ? std::max(m_top, m_still->m_top) : m_top) + 0.01f * (m_still ? std::max(m_size, m_still->m_size) : m_size));
}

Ground::Spot Ground::at(double x, double z, double below) const {
    if (!isKnown(float(x), float(x), float(z), float(z)))
        return m_whole()->at(x, z, below);
    if (isEmpty())
        return {};
    const double top = over();
    if (below < top)
        if (const Spot spot = lookDown(x, z, below); !spot.under)
            return spot;
    return lookDown(x, z, top);
}

std::vector<double> Ground::floors(double x, double z, double room) const {
    if (!isKnown(float(x), float(x), float(z), float(z)))
        return m_whole()->floors(x, z, room);
    std::vector<double> all;
    if (isEmpty())
        return all;
    // Far up a float has no steps as small as that, and the same would be met for ever.
    const double size = double(m_still ? std::max(m_size, m_still->m_size) : m_size), hair = std::max(2e-5 * size, 5e-7 * (std::abs(over()) + size));
    std::vector<Spot> met;
    double from = over();
    for (Spot spot = lookDown(x, z, from); spot.found(); spot = lookDown(x, z, from)) {
        from = std::min(from, spot.height) - std::max(hair, 5e-7 * std::abs(spot.height));
        met.push_back(spot);
    }
    // A sheet has no underside, and is its own: a top with none of the same object next
    // below it.
    const auto sheet = [&](size_t i) {
        const auto next = std::find_if(met.cbegin() + std::ptrdiff_t(i) + 1, met.cend(), [&](const Spot &one) { return one.row == met[i].row; });
        return !met[i].under && (next == met.cend() || !next->under);
    };
    for (size_t i = 0; i < met.size(); ++i)
        if (i == 0 || (!met[i].under && met[i - 1].height - met[i].height >= room && (met[i - 1].under || sheet(i - 1))))
            all.push_back(met[i].height);
    return all;
}

Ground::Spot Ground::lookDown(double x, double z, double height) const {
    const float size = m_still ? std::max(m_size, m_still->m_size) : m_size;
    const auto look = [&](double px, double pz) {
        Spot spot;
        float nearest = std::numeric_limits<float>::infinity();
        const V from{float(px), float(height), float(pz)}, down(0, -1, 0);
        each([&](const Surface &one) {
            V start = from, way = down;
            float longer = 1;
            if (one.carried) {
                start = one.back.map(from), way = one.back.mapVector(down);
                longer = way.length();
                way /= longer;
            }
            const TriangleTree::Hit hit = one.tree->first(start, way, nearest * longer);
            if (!hit.hits())
                return;
            nearest = hit.distance / longer;
            spot.row = one.row;
            const V corner = one.corner(hit.triangle, 0);
            const V normal = one.carried ? V::normal(one.corner(hit.triangle, 1) - corner, one.corner(hit.triangle, 2) - corner) : one.tree->normal(hit.triangle);
            spot.under = (normal.y() < 0) != (one.carried && one.place.determinant() < 0);
            spot.normal = normal.y() < 0 ? -normal : normal;
            // By the triangle's plane rather than the ray, which is far off and rounded.
            spot.height = spot.normal.y() > 1e-4f ? double(corner.y()) - (double(spot.normal.x()) * (px - double(corner.x())) + double(spot.normal.z()) * (pz - double(corner.z()))) / double(spot.normal.y())
                                                  : double(from.y() - nearest);
        });
        return spot;
    };
    Spot spot = look(x, z);
    // Just on the line between two triangles, and at the rim, rounding can have a
    // ray miss both, so it is tried a hair to each side.
    const double hair = 2e-6 * std::max(double(size), std::max(std::abs(x), std::abs(z)));
    for (const auto &[dx, dz] : {std::pair(hair, hair * 0.7), std::pair(-hair, -hair * 0.7), std::pair(hair, -hair * 0.7), std::pair(-hair, hair * 0.7)})
        if (!spot.found())
            spot = look(x + dx, z + dz);
    return spot;
}

double Ground::topOver(float x0, float x1, float z0, float z1) const {
    if (!isKnown(x0, x1, z0, z1))
        return m_whole()->topOver(x0, x1, z0, z1);
    float top = -std::numeric_limits<float>::infinity();
    const float hair = 1e-5f * (m_still ? std::max(m_size, m_still->m_size) : m_size);
    each([&](const Surface &one) {
        const std::vector<TriangleTree::Node> &nodes = one.tree->nodes();
        std::vector<int> left{0};
        while (!left.empty()) {
            const int at = left.back();
            const TriangleTree::Node &node = nodes[size_t(at)];
            left.pop_back();
            V low = node.low, high = node.high;
            if (one.carried)
                putBox(one.place, &low, &high);
            if (high.y() <= top || low.x() > x1 + hair || high.x() < x0 - hair || low.z() > z1 + hair || high.z() < z0 - hair)
                continue;
            if (node.count > 0) {
                // A box that was turned has room to spare over what is in it.
                float highest = one.carried ? -std::numeric_limits<float>::infinity() : high.y();
                for (int t = node.first; one.carried && t < node.first + node.count; ++t)
                    for (int which = 0; which < 3; ++which)
                        highest = std::max(highest, one.corner(t, which).y());
                top = std::max(top, highest);
                continue;
            }
            left.push_back(node.next);
            left.push_back(at + 1);
        }
    });
    return double(top);
}

MovingGround::MovingGround(const QVector<SceneObject> &stored, const QVector<int> &rows, const QSet<int> &always, int first)
    : m_stored(stored), m_shown(shownScene(stored, first)), m_first(first) {
    const QVector<bool> moves = animatedRows(stored), bends = reshapedRows(stored, moves);
    QVector<int> still;
    for (int row : rows) {
        if (!stored[row].hasMesh())
            continue;
        if (moves[row] || bends[row])
            m_moving.push_back({row, always.contains(row), bool(bends[row]), {}, {}});
        else if (always.contains(row) || m_shown[row].visible)
            still << row;
    }
    m_still = std::make_shared<Ground>(m_shown, still);
}

void MovingGround::addFrame(const QVector<Pose> &poses, const std::vector<Ground::Area> &areas) {
    for (Moving &one : m_moving) {
        const SceneObject &object = m_stored[one.row];
        const Pose &pose = poses[one.row];
        // Shown as shownScene() shows it.
        const bool there = one.always || (pose.visible && !object.withheld && !object.tool && !onlyEmits(object));
        one.places.push_back({pose.position, pose.rotation, pose.scale, there});
        // How modifiers shape it goes by how large it is.
        one.bends = one.bends || (!object.modifiers.isEmpty() && pose.scale != one.places.front().scale);
    }
    m_made.push_back({});
    m_areas.push_back(areas);
}

bool MovingGround::isThere() const {
    return !m_still->isEmpty() || std::any_of(m_moving.cbegin(), m_moving.cend(), [](const Moving &one) {
        return std::any_of(one.places.cbegin(), one.places.cend(), [](const Moving::Place &place) { return place.there; });
    });
}

qsizetype MovingGround::held() const {
    qsizetype count = m_triangles;
    for (const Ground::Surface &one : m_still->m_surfaces)
        count += one.tree->count();
    for (const Moving &one : m_moving)
        count += one.tree ? one.tree->count() : 0;
    return count;
}

std::shared_ptr<const Ground> MovingGround::at(size_t frame) const {
    if (m_moving.empty())
        return m_still;
    if (!m_made[frame])
        keep(frame, made(frame, m_areas[frame]));
    return m_made[frame];
}

std::shared_ptr<const Ground> MovingGround::made(size_t frame, const std::vector<Ground::Area> &areas) const {
    const auto made = std::shared_ptr<Ground>(new Ground);
    made->m_still = m_still;
    QVector<SceneObject> shown;
    bool part = false;
    for (Moving &one : m_moving) {
        const Moving::Place &at = one.places[frame];
        if (!at.there)
            continue;
        if (one.bends) {
            if (shown.isEmpty())
                shown = shownScene(m_stored, m_first + int(frame));
            if (const auto tree = Ground::treeOf(shown[one.row], objectTransform(shown[one.row]), areas))
                made->add({one.row, tree, false, {}, {}});
            part = !areas.empty();
            continue;
        }
        if (!one.tree)
            one.tree = Ground::treeOf(m_shown[one.row], {});
        SceneObject placed;
        placed.position = at.position, placed.rotation = at.rotation, placed.scale = at.scale;
        const QMatrix4x4 place = objectTransform(placed);
        bool turnsBack = false;
        const QMatrix4x4 back = place.inverted(&turnsBack);
        // One scaled to nothing is no ground.
        if (one.tree && turnsBack)
            made->add({one.row, one.tree, true, place, back});
    }
    if (part) {
        made->m_areas = areas;
        made->m_whole = [this, frame] {
            if (!m_whole || m_wholeAt != frame)
                m_whole = this->made(frame, {}), m_wholeAt = frame;
            return m_whole;
        };
    }
    return made;
}

void MovingGround::keep(size_t frame, const std::shared_ptr<const Ground> &made) const {
    m_made[frame] = made;
    const auto bent = [](const Ground &ground) {
        qsizetype triangles = 0;
        for (const Ground::Surface &one : ground.m_surfaces)
            triangles += one.carried ? 0 : one.tree->count();
        return triangles;
    };
    const qsizetype triangles = bent(*made);
    if (triangles == 0)
        return;
    constexpr qsizetype most = 1000000;
    m_bent.push_back(frame);
    m_triangles += triangles;
    while (m_triangles > most && m_bent.size() > 3) {
        m_triangles -= bent(*m_made[m_bent.front()]);
        m_made[m_bent.front()].reset();
        m_bent.pop_front();
    }
}

QQuaternion GroundSlope::turn(double most) const {
    const double steep = std::hypot(x, z);
    if (steep < 1e-6)
        return {};
    // About the level line across the slope.
    const double angle = std::min(qRadiansToDegrees(std::atan(steep)), most);
    return QQuaternion::fromAxisAndAngle(V::crossProduct(V(0, 1, 0), V(float(-x), 0, float(-z)).normalized()), float(angle));
}

GroundSlope slopeUnder(const Ground &ground, const QVector<V> &places, double below) {
    GroundSlope slope;
    std::vector<std::pair<V, Ground::Spot>> spots;
    double x = 0, y = 0, z = 0;
    for (const V &p : places)
        if (const Ground::Spot spot = ground.at(p.x(), p.z(), below); spot.found()) {
            spots.emplace_back(p, spot);
            x += double(p.x()), y += spot.height, z += double(p.z());
        }
    slope.found = int(spots.size());
    if (spots.empty())
        return slope;
    const double count = double(spots.size());
    x /= count, y /= count, z /= count;
    // How the faces there lie, and how the plane that goes nearest to them all does.
    double facesX = 0, facesZ = 0, xx = 0, xz = 0, zz = 0, xy = 0, zy = 0, top = -std::numeric_limits<double>::infinity(), low = -top;
    for (const auto &[p, spot] : spots) {
        const double up = std::max(0.05, double(spot.normal.y()));
        facesX -= double(spot.normal.x()) / up / count;
        facesZ -= double(spot.normal.z()) / up / count;
        const double dx = double(p.x()) - x, dz = double(p.z()) - z, dy = spot.height - y;
        xx += dx * dx, xz += dx * dz, zz += dz * dz, xy += dx * dy, zy += dz * dy;
        top = std::max(top, spot.height), low = std::min(low, spot.height);
    }
    slope.x = facesX, slope.z = facesZ;
    const double wide = xx + zz, det = xx * zz - xz * xz;
    if (count < 3 || wide < 1e-12)
        return slope;
    // Places in a row say nothing of the slope across it: there the faces do.
    if (det > 1e-4 * wide * wide) {
        slope.x = (xy * zz - zy * xz) / det;
        slope.z = (zy * xx - xy * xz) / det;
    }
    if (std::hypot(slope.x - facesX, slope.z - facesZ) < 0.18)
        return slope;
    // What is under them rises otherwise than its faces do: a step is there. It is
    // the upper level that is stood on, and that is as steep as its own faces.
    slope.edge = true;
    slope.x = slope.z = 0;
    double held = 0;
    for (const auto &[p, spot] : spots)
        if (spot.height > top - 0.15 * (top - low)) {
            const double up = std::max(0.05, double(spot.normal.y()));
            slope.x -= double(spot.normal.x()) / up;
            slope.z -= double(spot.normal.z()) / up;
            ++held;
        }
    slope.x /= held, slope.z /= held;
    return slope;
}

QString groundForgotten(const QStringList &names) {
    const qsizetype more = names.size() - 20;
    return QString("What %1%2 did before being put on the ground is no longer remembered, as the keys are others now: ground can't undo it, "
                   "and would raise those keys once more")
        .arg(names.mid(0, 20).join(", "), more > 0 ? QString(" and %1 more").arg(more) : QString());
}

QString hiddenGround(const QString &name) {
    return QString("%1 is hidden, and is the ground all the same, as it was named by itself").arg(name);
}

QVector<V> pointsOver(const SceneObject &object, int most) {
    QVector<V> points;
    if (!object.hasMesh())
        return points;
    const PolyMesh mesh = evaluatedMesh(object);
    const QMatrix4x4 place = objectTransform(object);
    const qsizetype every = std::max<qsizetype>(1, (mesh.vertices.size() + most - 1) / most);
    for (qsizetype i = 0; i < mesh.vertices.size(); i += every)
        points << place.map(mesh.vertices[i]);
    if (every > 1 || points.isEmpty())
        return points;
    V low = points.first(), high = low;
    for (const V &p : std::as_const(points))
        for (int i = 0; i < 3; ++i)
            low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
    const float step = std::max({high.x() - low.x(), high.y() - low.y(), high.z() - low.z()}) / 8;
    for (int f = 0; f < int(mesh.faces.size()) && step > 0; ++f)
        for (const std::array<int, 3> &t : faceTriangles(mesh, f)) {
            const V a = place.map(mesh.vertices[t[0]]), b = place.map(mesh.vertices[t[1]]) - a, c = place.map(mesh.vertices[t[2]]) - a;
            const int parts = std::min(8, int(std::ceil(std::max({b.length(), c.length(), (b - c).length()}) / step)));
            for (int i = 0; i <= parts; ++i)
                for (int k = 0; k <= parts - i && parts > 1; ++k)
                    if (points.size() < 2 * most)
                        points << a + b * (float(i) / float(parts)) + c * (float(k) / float(parts));
        }
    return points;
}
