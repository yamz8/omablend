#include "shuttermoments.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "backendparts.h"
#include "cuts.h"
#include "hair.h"
#include "modifiers.h"
#include "particlescene.h"
#include "picking.h"
#include "shownscene.h"
#include "skin.h"

using namespace Shutter;

namespace {
// Pixels between two copies of an edge, and how far something must go for it to
// be told from a still.
constexpr double apart = 1.5, unseen = 0.25;

// Whether what is made of an object may go in leaps: a recipe may do anything
// at a frame, and a key may hold. Bones are held where they jump themselves.
bool mayLeap(const SceneObject &object) {
    return !object.rig.shapes.isEmpty()
        || std::any_of(object.tracks.cbegin(), object.tracks.cend(), [](const Track &track) { return track.channel == Channel::Shape || track.channel == Channel::Number; })
        || std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &one) { return !one.formulas.isEmpty() || !one.uses().isEmpty(); });
}

// The farthest any point of a mesh goes to where it is in another, or -1 where
// the points of the two aren't the same ones.
double between(const PolyMesh &a, const PolyMesh &b) {
    if (a.vertices.size() != b.vertices.size() || a.faces.size() != b.faces.size())
        return -1;
    float most = 0;
    for (qsizetype i = 0; i < a.vertices.size(); ++i)
        most = std::max(most, (a.vertices[i] - b.vertices[i]).lengthSquared());
    return std::sqrt(double(most));
}

double reachOf(const PolyMesh &mesh, const QVector3D &size) {
    float reach = 0;
    for (const QVector3D &point : mesh.vertices)
        reach = std::max(reach, (point * size).lengthSquared());
    return std::sqrt(double(reach));
}

// Where a camera has things in its picture.
struct Sight {
    QVector3D place, right, up, ahead;
    double height = 1; // Of what is seen a step ahead, or all of it without perspective.
    bool level = false;
    QSize size;

    Sight(const SceneObject &camera, const QSize &size) : place(camera.position), level(camera.parallelHeight > 0), size(size) {
        const QQuaternion turn = QQuaternion::fromEulerAngles(camera.rotation);
        right = turn.rotatedVector({1, 0, 0}), up = turn.rotatedVector({0, 1, 0}), ahead = turn.rotatedVector({0, 0, -1});
        height = level ? camera.parallelHeight : 2 * std::tan(camera.fieldOfView * M_PI / 360);
    }
    // In pixels from the middle, or false for what is behind.
    bool see(const QVector3D &point, QPointF *seen) const {
        const QVector3D way = point - place;
        const double deep = level ? 1 : double(QVector3D::dotProduct(way, ahead));
        if (deep < 0.01)
            return false;
        const double scale = size.height() / (height * deep);
        *seen = {QVector3D::dotProduct(way, right) * scale, -QVector3D::dotProduct(way, up) * scale};
        return true;
    }
    // Through a place in the picture, a step ahead.
    void ray(const QPointF &at, QVector3D *from, QVector3D *way) const {
        const double scale = height / size.height();
        const QVector3D aside = right * float(at.x() * scale) - up * float(at.y() * scale);
        *from = level ? place + aside : place;
        *way = level ? ahead : ahead + aside;
    }
};

// How much of the way from a to b lies in the picture.
double within(const QPointF &a, const QPointF &b, const QRectF &picture) {
    double from = 0, to = 1;
    const QPointF way = b - a;
    const auto cut = [&](double start, double step, double low, double high) {
        if (std::abs(step) < 1e-9) {
            if (start < low || start > high)
                to = -1;
            return;
        }
        const double one = (low - start) / step, other = (high - start) / step;
        from = std::max(from, std::min(one, other)), to = std::min(to, std::max(one, other));
    };
    cut(a.x(), way.x(), picture.left(), picture.right());
    cut(a.y(), way.y(), picture.top(), picture.bottom());
    return to > from ? (to - from) * std::hypot(way.x(), way.y()) : 0;
}

// How far along a ray a box is met: its far side from within it.
bool meets(const QVector3D &from, const QVector3D &way, const QVector3D &low, const QVector3D &high, double *far) {
    double enter = 0, leave = std::numeric_limits<double>::infinity();
    for (int k = 0; k < 3; ++k) {
        if (std::abs(way[k]) < 1e-9f) {
            if (from[k] < low[k] || from[k] > high[k])
                return false;
            continue;
        }
        const double one = (double(low[k]) - from[k]) / way[k], other = (double(high[k]) - from[k]) / way[k];
        enter = std::max(enter, std::min(one, other)), leave = std::min(leave, std::max(one, other));
    }
    if (leave < enter)
        return false;
    *far = enter > 0 ? enter : leave;
    return *far > 0 && std::isfinite(*far);
}
} // namespace

int momentsFor(double pixels) {
    if (!(pixels > unseen))
        return 0;
    return std::clamp(int(std::ceil(std::min(pixels, 1e6) / apart)), fewestMoments, mostMoments);
}

bool momentsLimited(double pixels) { return pixels / apart > mostMoments; }

ShutterMoments::ShutterMoments(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, double frame, double shutter,
                               const std::function<bool()> &stopped, Leaps leaps)
    : m_stored(stored), m_shown(shown), m_frame(frame), m_shutter(shutter), m_times(stored, frame, shutter), m_reshaped(stored.size(), false) {
    const QVector<bool> animated = animatedRows(m_stored);
    for (int row = 0; row < m_stored.size(); ++row) {
        if (!animated[row])
            continue;
        if (stopped && stopped())
            return;
        const SceneObject &object = std::as_const(m_shown)[row];
        // What has no size of its own is judged by how far it goes.
        const double reach = object.hasMesh() ? reachOf(drawnMesh(object), object.scale) : 0.01;
        Course course(m_times, row, reach);
        if (course.moves())
            m_courses.emplace(row, course);
    }
    // Which shapes change.
    const QVector<SceneObject> early = unheld(0), late = unheld(1), middle = unheld(0.27);
    for (int row = 0; row < m_stored.size(); ++row) {
        const SceneObject &now = std::as_const(m_shown)[row];
        if (!now.hasMesh() || !now.visible)
            continue;
        const auto same = [&](const QVector<SceneObject> &other) { return backendparts::sameMade(now, other[row]); };
        m_reshaped[row] = !same(early) || !same(late) || !same(middle);
        if (m_reshaped[row] && mayLeap(m_stored[row]))
            m_mayLeap << row;
        // Hair in the wind sways whatever its skin does.
        m_reshaped[row] = m_reshaped[row] || hairSways(now);
    }
    if (leaps == Found)
        findLeaps(stopped);
}

QVector<SceneObject> ShutterMoments::unheld(double time) {
    HeldPoses held;
    held.frame = m_frame;
    held.poses = [&](QVector<Pose> *poses) {
        const QVector<Pose> &still = m_times.all(0.5);
        for (int row = 0; row < poses->size(); ++row) {
            const auto course = m_courses.find(row);
            (*poses)[row] = course == m_courses.end() ? still[row] : course->second.posed(time, still[row]);
        }
    };
    QVector<SceneObject> scene = shownScene(m_stored, m_frame + (time - 0.5) * m_shutter, held);
    // What is made of an object takes a while to work out, so one that is as it
    // is at the frame is that.
    for (qsizetype row = 0; row < scene.size() && row < m_shown.size(); ++row)
        if (const auto &was = std::as_const(m_shown)[row].evaluated; was && was != std::as_const(scene)[row].evaluated && was->holdsFor(std::as_const(scene)[row]))
            scene[row].evaluated = was;
    return scene;
}

QVector<SceneObject> ShutterMoments::at(double time) {
    QVector<SceneObject> scene;
    if (auto made = m_made.extract(time)) {
        scene = std::move(made.mapped());
    } else {
        scene = unheld(time);
        if (told)
            told(time, scene);
    }
    std::map<double, QVector<SceneObject>> others;
    for (const auto &[row, span] : m_spans) {
        const double held = std::clamp(time, span.from, span.to);
        if (held == time)
            continue;
        // That was told of when the leap was found.
        if (!others.count(held))
            others.emplace(held, unheld(held));
        const SceneObject &from = std::as_const(others.at(held))[row];
        SceneObject &to = scene[row];
        to.rig = from.rig, to.modifiers = from.modifiers, to.pieces = from.pieces, to.posed = from.posed, to.evaluated = from.evaluated;
    }
    return scene;
}

// Where a shape leaps rather than goes: into one with other points, or as far
// within a very short while as it does in a long one.
void ShutterMoments::findLeaps(const std::function<bool()> &stopped) {
    constexpr int coarse = 8;
    std::map<double, QVector<SceneObject>> scenes;
    const auto meshAt = [&](int row, double time) {
        if (time == 0.5)
            return drawnMesh(std::as_const(m_shown)[row]);
        auto found = scenes.find(time);
        if (found == scenes.end()) {
            found = scenes.emplace(time, unheld(time)).first;
            if (told)
                told(time, found->second);
        }
        return drawnMesh(std::as_const(found->second)[row]);
    };
    for (const int row : std::as_const(m_mayLeap)) {
        if (stopped && stopped())
            return;
        PolyMesh meshes[coarse + 1];
        double ways[coarse];
        for (int i = 0; i <= coarse; ++i)
            meshes[i] = meshAt(row, double(i) / coarse);
        for (int i = 0; i < coarse; ++i)
            ways[i] = between(meshes[i], meshes[i + 1]);
        const double least = 1e-3 * reachOf(meshes[coarse / 2], {1, 1, 1});
        // The last time on the frame's side of the leap within a stretch, or its
        // far end where there is none.
        const auto ends = [&](int near, int far) {
            const double way = ways[std::min(near, far)];
            double here = double(near) / coarse, there = double(far) / coarse;
            if (way >= 0 && way <= least)
                return there;
            PolyMesh shape = meshes[near], beyond = meshes[far];
            for (int halved = 0; halved < 4; ++halved) {
                const double between_ = (here + there) / 2;
                const PolyMesh now = meshAt(row, between_);
                const double first = between(shape, now), second = between(now, beyond);
                // What goes on evenly is about half way.
                if (first >= 0 && second >= 0 && std::max(first, second) < 0.8 * (first + second))
                    return double(far) / coarse;
                if (first < 0 || (second >= 0 && first > second))
                    there = between_, beyond = now;
                else
                    here = between_, shape = now;
            }
            const double left = between(shape, beyond);
            return left < 0 || left > 0.5 * way ? here : double(far) / coarse;
        };
        Span span;
        for (int i = coarse / 2; i < coarse; ++i)
            if (const double to = ends(i, i + 1); to != double(i + 1) / coarse) {
                span.to = to;
                break;
            }
        for (int i = coarse / 2; i > 0; --i)
            if (const double from = ends(i, i - 1); from != double(i - 1) / coarse) {
                span.from = from;
                break;
            }
        if (span.from > 0 || span.to < 1)
            m_spans.emplace(row, span);
    }
    for (auto &[time, scene] : scenes)
        if (time * coarse == std::floor(time * coarse))
            m_made.emplace(time, std::move(scene));
}

double ShutterMoments::farthest(const Timing &timing, int camera, const QSize &size, const QRectF &region) {
    const double open = m_shutter / timing.fps;
    const bool looks = m_courses.count(camera) > 0;
    const bool still = m_courses.empty() && !m_reshaped.contains(true);
    if (camera < 0 || camera >= m_shown.size() || (still && !hasParticles(m_stored)))
        return 0;
    const QRectF picture((region.x() - 0.5) * size.width(), (region.y() - 0.5) * size.height(), region.width() * size.width(), region.height() * size.height());
    // A turn of a wheel is a way of its own, so it is looked at this often.
    constexpr int steps = 16;
    std::vector<QVector<SceneObject>> scenes;
    std::vector<Sight> sights;
    for (int i = 0; i <= steps; ++i) {
        scenes.push_back(still ? m_shown : at(double(i) / steps));
        sights.emplace_back(std::as_const(scenes.back())[camera], size);
    }
    const Sight now(std::as_const(m_shown)[camera], size);
    double most = 0;
    // One thing's way through the picture, given where it is at each step.
    const auto follow = [&](const auto &placeAt) {
        double way = 0;
        QPointF before, at;
        bool seen = false;
        for (int i = 0; i <= steps; ++i) {
            const bool sees = sights[size_t(i)].see(placeAt(i), &at);
            if (sees && seen)
                way += within(before, at, picture);
            before = at, seen = sees;
        }
        most = std::max(most, way);
    };
    // Points spread over the picture, for what is larger than it.
    constexpr int across = 9;
    const auto spread = [&](int k) {
        return QPointF(picture.left() + (k % across + 0.5) / across * picture.width(), picture.top() + (k / across + 0.5) / across * picture.height());
    };
    // Enough of a mesh's points to have one near its edge on every side.
    const qsizetype points = m_courses.size() > 2000 ? 8 : 64;
    // And those that lie the farthest out, one of which goes the farthest as a
    // whole thing turns, however few of its points are out there.
    const auto outermost = [](const PolyMesh &mesh) {
        QVector<qsizetype> found;
        for (int x = -1; x <= 1; ++x)
            for (int y = -1; y <= 1; ++y)
                for (int z = -1; z <= 1; ++z) {
                    if (x == 0 && y == 0 && z == 0)
                        continue;
                    const QVector3D way(x, y, z);
                    qsizetype best = 0;
                    float far = -std::numeric_limits<float>::infinity();
                    for (qsizetype i = 0; i < mesh.vertices.size(); ++i)
                        if (const float here = QVector3D::dotProduct(mesh.vertices[i], way); here > far)
                            far = here, best = i;
                    if (!found.contains(best))
                        found << best;
                }
        return found;
    };
    float reach = 0;
    QVector3D low(1e9f, 1e9f, 1e9f), high = -low;
    struct Box {
        QVector3D low, high;
    };
    QVector<Box> boxes;
    for (int row = 0; row < m_shown.size(); ++row) {
        const SceneObject &object = std::as_const(m_shown)[row];
        if (!object.hasMesh() || !object.visible)
            continue;
        const PolyMesh mesh = drawnMesh(object);
        if (mesh.vertices.isEmpty())
            continue;
        const QMatrix4x4 place = objectTransform(object);
        const bool moves = m_courses.count(row) || m_reshaped[row];
        QVector3D least = place.map(mesh.vertices.first()), largest = least;
        for (const QVector3D &vertex : mesh.vertices) {
            const QVector3D point = place.map(vertex);
            for (int k = 0; k < 3; ++k)
                least[k] = std::min(least[k], point[k]), largest[k] = std::max(largest[k], point[k]);
        }
        for (int k = 0; k < 3; ++k)
            low[k] = std::min(low[k], least[k]), high[k] = std::max(high[k], largest[k]);
        if (!moves) {
            boxes << Box{least, largest};
            continue;
        }
        QVector<PolyMesh> meshes;
        std::vector<QMatrix4x4> places;
        for (int i = 0; i <= steps; ++i) {
            const SceneObject &then = std::as_const(scenes[size_t(i)])[row];
            places.push_back(objectTransform(then));
            meshes << (m_reshaped[row] ? drawnMesh(then) : mesh);
            // One with other points can't be followed point by point.
            if (meshes.last().vertices.size() != mesh.vertices.size())
                meshes.last() = mesh;
        }
        // Of one that changes its shape any few may go far, a hand or the tip of
        // a sword, so every point is followed.
        // The tips of some of its strands, which wind takes the farthest. One set of
        // strands at a time, as they may be many.
        for (int which = 0; which < object.hairs.size(); ++which) {
            if (!object.hairs[which].sways())
                continue;
            constexpr int tips = 200;
            QVector<QVector<QVector3D>> ends(steps + 1);
            for (int i = 0; i <= steps; ++i) {
                const SceneObject &then = std::as_const(scenes[size_t(i)])[row];
                const QMatrix4x4 stands = hairPlace(then);
                if (const auto strands = hairStrands(then, which))
                    for (int k = 0; k < std::min(tips, strands->count); ++k) {
                        const float *tip = strands->strand(k) + 4 * (strands->each - 1);
                        ends[i] << stands.map(QVector3D(tip[0], tip[1], tip[2]));
                    }
            }
            const auto fewest = std::min_element(ends.cbegin(), ends.cend(), [](const auto &a, const auto &b) { return a.size() < b.size(); });
            for (qsizetype k = 0; k < fewest->size(); ++k)
                follow([&](int i) { return ends[i][k]; });
        }
        const qsizetype count = mesh.vertices.size(), take = m_reshaped[row] ? count : std::min(count, points);
        const QVector<qsizetype> outer = take < count ? outermost(mesh) : QVector<qsizetype>();
        bool beyond = false;
        for (qsizetype k = 0; k < take + outer.size(); ++k) {
            const auto placeAt = [&, at = k < take ? k * count / take : outer[k - take]](int i) { return places[size_t(i)].map(std::as_const(meshes)[i].vertices[at]); };
            follow(placeAt);
            for (const int i : {0, steps / 2, steps}) {
                QPointF at;
                beyond = beyond || !sights[size_t(i)].see(placeAt(i), &at) || !picture.contains(at);
            }
        }
        if (!beyond)
            continue;
        // A post taller than the picture has every corner outside it, so what
        // is seen of such a thing is followed as well: where its box is met, and
        // from there with the corner nearest to it.
        for (const int seen : {0, steps / 2, steps}) {
            const QVector<QVector3D> &corners = std::as_const(meshes)[seen].vertices;
            QVector3D least = corners.first(), largest = least;
            for (const QVector3D &corner : corners)
                for (int k = 0; k < 3; ++k)
                    least[k] = std::min(least[k], corner[k]), largest[k] = std::max(largest[k], corner[k]);
            bool turnsBack = false;
            const QMatrix4x4 back = places[size_t(seen)].inverted(&turnsBack);
            if (!turnsBack)
                continue;
            for (int k = 0; k < across * across; ++k) {
                QVector3D from, way;
                sights[size_t(seen)].ray(spread(k), &from, &way);
                from = back.map(from), way = back.mapVector(way);
                double far = 0;
                if (!meets(from, way, least, largest, &far))
                    continue;
                const QVector3D point = from + way * float(far);
                qsizetype nearest = 0;
                if (m_reshaped[row])
                    for (qsizetype one = 1; one < corners.size(); ++one)
                        if ((corners[one] - point).lengthSquared() < (corners[nearest] - point).lengthSquared())
                            nearest = one;
                const QVector3D aside = point - corners[nearest];
                follow([&](int i) { return places[size_t(i)].map(std::as_const(meshes)[i].vertices[nearest] + aside); });
            }
        }
    }
    if (high.x() >= low.x())
        reach = (high - low).length() / 2;
    // What stands still goes through the picture as the camera moves: what is
    // seen through places spread over it, by the boxes things are in, and what
    // is all round, as far off as can be.
    if (looks) {
        for (int k = 0; k < across * across; ++k) {
            QVector3D from, way;
            now.ray(spread(k), &from, &way);
            double nearest = 1e5;
            for (const Box &box : std::as_const(boxes))
                if (double far = 0; meets(from, way, box.low, box.high, &far))
                    nearest = std::min(nearest, far);
            follow([&, point = from + way * float(nearest)](int) { return point; });
        }
    }
    // A light that moves takes its shadows with it, about as far as it goes
    // itself, or as it turns, over as much of the scene as there is.
    for (int row = 0; row < m_shown.size(); ++row) {
        const SceneObject &object = std::as_const(m_shown)[row];
        if (!object.isLight() || !object.visible || !m_courses.count(row))
            continue;
        const QVector3D middle = (low + high) / 2;
        follow([&](int i) {
            const SceneObject &then = std::as_const(scenes[size_t(i)])[row];
            const QVector3D ahead = QQuaternion::fromEulerAngles(then.rotation).rotatedVector({0, 0, -1});
            return middle + (object.kind == "sun" ? QVector3D() : then.position - object.position) + ahead * std::min(reach, 10.0f);
        });
    }
    if (hasParticles(m_stored)) {
        std::vector<ParticleCloud> clouds;
        particleClouds(m_stored, m_shown, timing, m_frame, &clouds);
        for (const ParticleCloud &cloud : clouds)
            for (const particlesim::Grain &grain : cloud.grains()) {
                const GrainLook look = lookOf(cloud, grain);
                QPointF from, to;
                const QVector3D way = look.speed * float(open / 2);
                if (look.size > 0 && sights.front().see(look.place - way, &from) && sights.back().see(look.place + way, &to))
                    most = std::max(most, within(from, to, picture));
            }
    }
    return most;
}
