#include "matchfitter.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <optional>
#include <utility>

#include "blend.h"
#include "parallel.h"
#include "picking.h"
#include "sceneops.h"
#include "sceneopsparts.h"

// The scene in one set of numbers, and the steps from there to a better one
// (see matchfitter.h).

namespace Match {
namespace {
constexpr double lost = 0.02; // What losing an edge costs, beside what it cost before.
constexpr double roughest = 6; // How much coarser a blend's skin is where it is only about as large.
} // namespace

double talkedFor() {
    static const QElapsedTimer since = [] {
        QElapsedTimer timer;
        timer.start();
        return timer;
    }();
    return since.elapsed() / 1000.0;
}

double middleOf(std::vector<double> values, double share) {
    if (values.empty())
        return 0;
    const auto at = values.begin() + qsizetype(double(values.size() - 1) * share);
    std::nth_element(values.begin(), at, values.end());
    return *at;
}

bool solve(std::vector<double> a, std::vector<double> b, size_t n, std::vector<double> *x) {
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = 0; j <= i; ++j) {
            double sum = a[i * n + j];
            for (size_t k = 0; k < j; ++k)
                sum -= a[i * n + k] * a[j * n + k];
            if (i == j) {
                if (!(sum > 1e-14))
                    return false;
                a[i * n + i] = std::sqrt(sum);
            } else {
                a[i * n + j] = sum / a[j * n + j];
            }
        }
        for (size_t k = 0; k < i; ++k)
            b[i] -= a[i * n + k] * b[k];
        b[i] /= a[i * n + i];
    }
    x->resize(n);
    for (size_t i = n; i-- > 0;) {
        double sum = b[i];
        for (size_t k = i + 1; k < n; ++k)
            sum -= a[k * n + i] * (*x)[k];
        (*x)[i] = sum / a[i * n + i];
    }
    return true;
}

double halton(int i, int base) {
    double share = 0, step = 1;
    for (; i > 0; i /= base)
        step /= base, share += step * (i % base);
    return share;
}

bool Fitter::begin(Values *start, QString *error) {
    for (const OpenNumber &number : std::as_const(m_numbers))
        start->push_back(number.start);
    QVector<SceneObject> objects;
    if (!apply(*start, &objects, error))
        return false;
    m_named = Match::named(objects);
    for (const SceneObject &object : std::as_const(objects))
        if (object.hasMesh())
            m_held << drawnMesh(object), m_there.insert(m_held.last().vertices.constData());
    const Scene scene(PathTrace::SceneCopy::of(objects, m_scratch.environment()), m_shapes);
    if (!scene.problem().isEmpty()) {
        *error = scene.problem();
        return false;
    }
    for (size_t v = 0; v < m_sights.size(); ++v) {
        Sight &sight = m_sights[v];
        View view;
        if (!sight.resolve(objects, scene, &view, error))
            return false;
        sight.fillWhenCovered(scene, view);
        Side side;
        const auto add = [&](const char *what, double least, double most) {
            m_numbers << OpenNumber{sight.file + ' ' + what, -1, least, most, 0};
            start->push_back(0);
            return int(m_numbers.size()) - 1;
        };
        if (!sight.side && !view.parallel)
            side.lens = add("lens", -0.05, 0.05);
        if (sight.side) {
            side.view = view;
            const double tall = 2 * view.halfHeight;
            if (!sight.middle)
                side.right = add("right", -tall / 3, tall / 3), side.up = add("up", -tall / 3, tall / 3);
            if (sight.height <= 0)
                side.height = add("height", -0.5, 0.5);
        }
        m_sides.push_back(side);
    }
    m_steps.assign(size_t(m_numbers.size()), 0);
    sort(*start);
    m_home = *start;
    for (const Pin &pin : m_open.pins()) {
        int which = -1;
        for (size_t v = 0; v < m_sights.size(); ++v)
            if (pin.view.isEmpty() ? m_sights.size() == 1 : m_sights[v].file == pin.view || QFileInfo(m_sights[v].file).fileName() == pin.view)
                which = int(v);
        if (which < 0) {
            *error = pin.view.isEmpty() ? QString("The pin %1 needs a \"view\" with the name of its picture, as there are several.").arg(pin.text)
                                        : QString("The pin %1 is in the view \"%2\", and no picture given has that name.").arg(pin.text, pin.view);
            return false;
        }
        m_pinned << which;
    }
    return true;
}

Part Fitter::only(const QVector<Of> &those) const {
    Part part;
    part.open.assign(m_of.size(), 0);
    for (size_t k = 0; k < m_of.size(); ++k)
        part.open[k] = m_of[k] == Lens ? m_bends && those.contains(Eyes) : those.contains(m_of[k]);
    return part;
}

bool Fitter::hasFixed() const {
    for (int row = 0; row < int(m_named.size()); ++row)
        if (!m_named[row].name.isNull() && !m_changing.contains(row))
            return true;
    return false;
}

bool Fitter::pinnedPoint(const QVector<SceneObject> &objects, const Pin &pin, V3 *at) {
    QVector3D point = pin.point;
    if (!pin.object.isUndefined()) {
        QString error;
        const int row = resolveObject(objects, pin.object, &error);
        if (row < 0)
            return false;
        if (!pin.part.isEmpty()) {
            const Blend *blend = objects[row].mesh.blend.get();
            const int part = blend ? blend->part(pin.part) : -1;
            if (part < 0)
                return false;
            const BlendBox box = blendBox(blend->parts[part]);
            for (int axis = 0; axis < 3; ++axis) {
                double sum = box.middle[size_t(axis)];
                for (int side = 0; side < 3; ++side)
                    sum += box.half[size_t(side)][size_t(axis)] * double(pin.point[side]);
                point[axis] = float(sum);
            }
            point = objectTransform(objects[row]).map(point);
            *at = {point.x(), point.y(), point.z()};
            return true;
        }
        const PolyMesh mesh = drawnMesh(objects[row]);
        if (mesh.vertices.isEmpty())
            return false;
        QVector3D low(1e30f, 1e30f, 1e30f), high = -low;
        for (const QVector3D &vertex : mesh.vertices)
            for (int axis = 0; axis < 3; ++axis)
                low[axis] = std::min(low[axis], vertex[axis]), high[axis] = std::max(high[axis], vertex[axis]);
        point = objectTransform(objects[row]).map((low + high) / 2 + pin.point * (high - low) / 2);
    }
    *at = {point.x(), point.y(), point.z()};
    return true;
}

std::vector<double> Fitter::pins(const Values &values) {
    std::vector<double> off;
    QVector<SceneObject> objects;
    QString error;
    const bool good = apply(values, &objects, &error);
    for (qsizetype i = 0; i < m_pinned.size(); ++i) {
        const Pin &pin = m_open.pins()[i];
        const size_t v = size_t(m_pinned[i]);
        const double nowhere = 4.0 * m_sights[v].picture.size().width();
        double x = NAN, y = NAN;
        View view;
        V3 point;
        if (!good || !eyeAt(objects, values, v, &view) || !pinnedPoint(objects, pin, &point) || !view.project(point, &x, &y))
            x = y = NAN;
        off.push_back(std::isnan(x) ? nowhere : std::clamp(x - pin.x * m_sights[v].picture.smaller, -nowhere, nowhere));
        off.push_back(std::isnan(y) ? nowhere : std::clamp(y - pin.y * m_sights[v].picture.smaller, -nowhere, nowhere));
    }
    return off;
}

std::vector<double> Fitter::pinsAgainst(const std::vector<double> &off, double most, std::vector<double> *counts, std::vector<double> *weights) const {
    std::vector<double> costs;
    for (size_t p = 0; p < off.size(); p += 2) {
        const double free = m_sights[size_t(m_pinned[qsizetype(p / 2)])].picture.size().width() / 100.0, wide = 4 * free;
        const double far = std::hypot(off[p], off[p + 1]), over = std::max(0.0, far - free), grown = std::sqrt(1 + over * over / (wide * wide));
        const double each = 2 * most / double(off.size());
        costs.push_back(2 * each * (grown - 1));
        for (size_t q = p; q < p + 2; ++q) {
            if (counts)
                counts->push_back(far > 0 ? off[q] * over / far : 0);
            if (weights)
                weights->push_back(over > 0 ? each / (wide * wide * grown) : 0);
        }
    }
    return costs;
}

double Fitter::pinsOff(const Values &values) {
    const std::vector<double> off = pins(values);
    std::vector<double> each;
    for (size_t i = 0; i < off.size(); i += 2)
        each.push_back(std::hypot(off[i], off[i + 1]));
    return middleOf(each);
}

void Fitter::addMade(const PathTrace::SceneCopy &copy) {
    // A blend that keeps its skin is only told what it is made of now. The more
    // that is made of, the longer each face of its skin takes.
    double work = 8000;
    for (const PathTrace::SceneCopy::Body &body : copy.bodies)
        if (!RoughBlends::keepSkin() && body.part <= 0 && !m_there.contains(body.mesh.vertices.constData())) {
            double each = 5;
            if (body.mesh.blend)
                for (const BlendPart &part : body.mesh.blend->parts)
                    each += 0.12 * double(std::max<qsizetype>(1, part.points.size()));
            work += each * double(body.mesh.faces.size());
        }
    add(work);
}

void Fitter::say(double on) {
    if (on >= 0)
        m_on = on, m_onFirst = m_onFirst < 0 ? on : m_onFirst;
    const double since = double(m_since.elapsed()) / 1000;
    if (!tell || since < quiet || (m_said >= 0 && since < m_said + between))
        return;
    m_said = since;
    QString line = QString("%1 s: fitting %2 numbers").arg(since, 0, 'f', 0).arg(own());
    if (m_on >= 0)
        line += QString(", %1% of the edges in place (%2% at first)").arg(m_on * 100, 0, 'f', 0).arg(m_onFirst * 100, 0, 'f', 0);
    if (const double left = since * (mostWork / std::max(m_work, 1.0) - 1); m_work > 0.02 * mostWork)
        line += QString(", at most about %1 s more").arg(std::ceil(std::max(left, 1.0) / 5) * 5, 0, 'f', 0);
    tell(line);
}

Try Fitter::attempt(const Values &values, double rough) {
    const RoughBlends coarser(rough);
    Try made;
    QVector<SceneObject> objects;
    QString error;
    if (!apply(values, &objects, &error))
        return made;
    const PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(objects, m_scratch.environment());
    addMade(copy);
    made.scene = std::make_shared<const Scene>(copy, m_shapes);
    for (size_t v = 0; v < m_sights.size(); ++v) {
        View view;
        if (!eyeAt(objects, values, v, &view))
            return made;
        made.views.push_back(view);
    }
    if (m_shades)
        made.surfaces = std::make_shared<const Surfaces>(made.scene, Laying(objects, copy, made.views));
    made.good = true;
    return made;
}

std::vector<Try> Fitter::attempts(size_t most, const std::function<Values(size_t)> &which, double rough) {
    std::vector<Try> made(std::min(most, size_t(mostRuns())));
    std::vector<PathTrace::SceneCopy> copies(made.size());
    std::vector<Laying> layings(made.size());
    {
        const RoughBlends coarser(rough);
        for (size_t i = 0; i < made.size(); ++i) {
            const Values values = which(i);
            QVector<SceneObject> objects;
            QString error;
            if (!apply(values, &objects, &error))
                continue;
            made[i].views.resize(m_sights.size());
            made[i].good = true;
            for (size_t v = 0; v < m_sights.size(); ++v)
                made[i].good = made[i].good && eyeAt(objects, values, v, &made[i].views[v]);
            copies[i] = PathTrace::SceneCopy::of(objects, m_scratch.environment());
            addMade(copies[i]);
            if (m_shades)
                layings[i] = Laying(objects, copies[i], made[i].views);
        }
    }
    std::atomic<size_t> next{0};
    inRuns(qsizetype(made.size()), 1, [&](qsizetype, qsizetype, int) {
        for (size_t i = next++; i < made.size(); i = next++)
            if (made[i].good) {
                made[i].scene = std::make_shared<const Scene>(copies[i], m_shapes);
                if (m_shades)
                    made[i].surfaces = std::make_shared<const Surfaces>(made[i].scene, std::move(layings[i]));
            }
    });
    return made;
}

bool Fitter::lay(const Values &values, Laying *laying) {
    QVector<SceneObject> objects;
    QString error;
    if (!apply(values, &objects, &error))
        return false;
    std::vector<View> views(m_sights.size());
    for (size_t v = 0; v < m_sights.size(); ++v)
        if (!eyeAt(objects, values, v, &views[v]))
            return false;
    *laying = Laying(objects, PathTrace::SceneCopy::of(objects, m_scratch.environment()), std::move(views));
    addMade(laying->copy);
    return true;
}

double Asked::left() const {
    const auto mean = [&](size_t from, size_t to, double size) {
        double sum = 0, count = 0;
        for (size_t i = from; i < to; ++i) {
            // An edge that is lost is all to be mended; a surface no light tells of is nothing.
            if (trusted[i] <= 0 && i >= size_t(edges.size()))
                continue;
            const double squared = wanted[i] * wanted[i];
            sum += trusted[i] > 0 ? squared / (squared + size * size) : 1, ++count;
        }
        return sum / std::max(count, 1.0);
    };
    const size_t own = size_t(edges.size());
    return mean(0, own, 1) + mean(own, wanted.size(), 3);
}

Asked Fitter::ask(const Try &now, double reach, int coarsest, const Part &part, bool forgiving) {
    // The edges of each view, and which are of one object: where the picture has
    // those is looked for together.
    struct Group {
        size_t view;
        bool shadow;
        QVector<int> places;
        ObjectMatch match;
        std::vector<Pull> pulls;
        QVector<OwnSide> sides;
    };
    std::vector<Scene::Seen> seen;
    std::vector<QVector<int>> every(m_sights.size());
    std::vector<Group> groups;
    for (size_t v = 0; v < m_sights.size(); ++v) {
        const View &view = now.views[v];
        const int grid = view.every(reach > 0 || coarsest > 1 ? 420 : 640);
        const int each = std::clamp(int(9000 / (std::max<qsizetype>(m_named.size(), 1) * qsizetype(m_sights.size()))), 40, 200);
        seen.push_back(now.scene->look(view, int(v), grid, each));
        const QVector<Edge> &edges = std::as_const(seen.back().edges);
        QMap<QPair<int, bool>, QVector<int>> own;
        for (int i = 0; i < int(edges.size()); ++i) {
            const bool shadow = edges[i].kind == Edge::Shadow;
            // Shadows that aren't heeded are looked for too, as they say which of the
            // picture's lines are theirs.
            const bool heeded = (shadow ? part.shadows : part.outlines) && !part.without.contains(edges[i].owner);
            if (!heeded && !(shadow && part.outlines))
                continue;
            own[{edges[i].owner, shadow}] << i;
            if (heeded)
                every[v] << i;
        }
        for (auto it = own.cbegin(); it != own.cend(); ++it)
            groups.push_back({v, it.key().second, it.value(), {}, {}, {}});
        add(double(seen.back().hits.size()) * 0.15 + double(edges.size()) * (reach > 0 ? 130 : 5));
    }
    const auto share = [](size_t count, const auto &work) {
        std::atomic<size_t> next{0};
        inRuns(qsizetype(count), 1, [&](qsizetype, qsizetype, int) {
            for (size_t i = next++; i < count; i = next++)
                work(i);
        });
    };
    // Where all of a view goes together says where to look for each of its things.
    std::vector<ObjectMatch> all(m_sights.size());
    if (reach > 0)
        share(m_sights.size(), [&](size_t v) {
            if (std::count_if(groups.cbegin(), groups.cend(), [&](const Group &group) { return group.view == v; }) < 2)
                return;
            std::vector<Pull> ignored(size_t(seen[v].edges.size()));
            place(m_sights[v].picture, std::as_const(seen)[v].edges, every[v], reach, &all[v], &ignored, nullptr, coarsest);
        });
    share(groups.size(), [&](size_t k) {
        Group &group = groups[k];
        group.pulls.resize(size_t(seen[group.view].edges.size()));
        place(m_sights[group.view].picture, std::as_const(seen)[group.view].edges, group.places, reach, &group.match, &group.pulls, reach > 0 ? &all[group.view].laid : nullptr, coarsest);
        // A side can be elsewhere by itself.
        group.sides = sidesOf(std::as_const(seen)[group.view].edges, group.places);
        const double within = group.shadow ? 0 : reach > 0 ? std::clamp(reach, 32.0, 96.0) : 32;
        for (OwnSide &side : group.sides)
            judgeSide(m_sights[group.view].picture, std::as_const(seen)[group.view].edges, within, &group.pulls, &side);
        for (OwnSide &curve : curvesOf(std::as_const(seen)[group.view].edges, group.sides)) {
            judgeSide(m_sights[group.view].picture, std::as_const(seen)[group.view].edges, within, &group.pulls, &curve);
            if (!curve.led)
                continue;
            // It takes the place of what it is made of.
            const QSet<int> its(curve.places.cbegin(), curve.places.cend());
            for (OwnSide &side : group.sides)
                side.places.removeIf([&](int i) { return its.contains(i); });
            group.sides.removeIf([](const OwnSide &side) { return side.places.isEmpty(); });
            group.sides << curve;
        }
    });
    Asked asked;
    for (size_t v = 0; v < m_sights.size(); ++v) {
        // All of a view in one list, and each side's pulls back to where they were.
        QVector<OwnSide *> sides;
        std::vector<Pull> pulls(size_t(seen[v].edges.size()));
        for (Group &group : groups)
            if (group.view == v)
                for (OwnSide &side : group.sides) {
                    sides << &side;
                    for (const int i : std::as_const(side.places))
                        pulls[size_t(i)] = group.pulls[size_t(i)];
                }
        asked.slipped += settleClaims(std::as_const(seen)[v].edges, sides, &pulls, part.slips ? &m_sights[v].picture : nullptr, m_changing);
        for (Group &group : groups)
            if (group.view == v)
                for (const OwnSide &side : std::as_const(group.sides))
                    for (const int i : side.places)
                        group.pulls[size_t(i)] = pulls[size_t(i)];
    }

    size_t next = 0;
    for (size_t v = 0; v < m_sights.size(); ++v) {
        const Picture &picture = m_sights[v].picture;
        const QVector<Edge> &edges = std::as_const(seen)[v].edges;
        std::vector<double> everyOff;
        const size_t first = asked.scale.size();
        for (; next < groups.size() && groups[next].view == v; ++next) {
            const Group &group = groups[next];
            const ObjectMatch &match = group.match;
            if (group.shadow && (!part.shadows || part.without.contains(edges[group.places.first()].owner)))
                continue;
            double trust = group.places.size() < 4 ? 0 : match.edges && match.verdict != ObjectMatch::Little
                                     ? std::clamp((match.found - match.byChance) / std::max(0.2, 1 - match.byChance) * 1.3, 0.03, 1.0) : 0.1;
            if (group.shadow && !part.farShadows) {
                double chance = 0;
                const double share = shareFound(picture, edges, group.places, Laid{}, 4, &chance);
                trust *= isFound(share, chance) ? 0.5 : 0;
            }
            std::vector<double> off;
            for (const int i : group.places)
                if (group.pulls[size_t(i)].found)
                    off.push_back(std::abs(group.pulls[size_t(i)].at));
            // One that is far off as a whole counts as a whole.
            const double scale = std::max(1.0, 2 * middleOf(off, 0.6));
            QHash<int, double> led;
            QSet<int> lost, astray;
            for (const OwnSide &side : group.sides)
                for (const int i : side.places) {
                    // What is off all along is no noise, so it counts in full on
                    // the way there; at the end it may be what the scene hasn't.
                    if (side.led || (side.isAstray() && !forgiving))
                        led.insert(i, std::max(scale, 2 * std::abs(side.off)));
                    if (side.isAstray(3))
                        astray.insert(i);
                    if (side.lost)
                        lost.insert(i);
                }
            everyOff.insert(everyOff.end(), off.begin(), off.end());
            QHash<QPair<int, int>, int> squares;
            for (const int i : group.places) {
                const Edge &edge = edges[i];
                const auto square = qMakePair(int(edge.x / 40), int(edge.y / 40));
                if (!squares.contains(square))
                    squares.insert(square, asked.clusters++);
                asked.edges << edge;
                asked.wanted.push_back(group.pulls[size_t(i)].at);
                asked.trusted.push_back(!group.pulls[size_t(i)].found ? 0 : led.contains(i) ? std::max(trust, 0.5) : trust);
                asked.astray.push_back(astray.contains(i));
                asked.cluster.push_back(squares.value(square));
                asked.scale.push_back(led.value(i, scale));
                asked.lost.push_back(lost.contains(i));
            }
        }
        // And where things end, which few edges tell.
        if (part.outlines) {
            const size_t mine = asked.scale.size();
            double rays = 0;
            // What nothing moves has enough to say with its other edges.
            QVector<Scene::End> ends = now.scene->ends(now.views[v], int(v), std::as_const(seen)[v], m_changing - part.without, &rays);
            std::vector<EndPull> sought(size_t(ends.size()));
            share(sought.size(), [&](size_t i) { sought[i] = seekEnd(picture, ends.at(qsizetype(i)), now.views[v].size.width() / 16.0); });
            for (qsizetype which = 0; which < ends.size(); ++which) {
                const Scene::End &end = ends.at(which);
                const EndPull &pull = sought[size_t(which)];
                rays += 2000;
                // A wide one has edges of its own among those above, which are as good unless
                // it is elsewhere.
                int had = 0;
                for (size_t i = first; i < mine; ++i) {
                    const Edge &edge = asked.edges[qsizetype(i)];
                    const double x = double(edge.x) - end.x, y = double(edge.y) - end.y;
                    if (edge.kind != Edge::Outline || edge.owner != end.row || double(edge.nx) * end.outX + double(edge.ny) * end.outY < 0.7
                        || std::abs(x * end.outY - y * end.outX) > end.wide / 2 || std::abs(x * end.outX + y * end.outY) > 3 + 0.35 * end.wide)
                        continue;
                    ++had;
                    if (pull.found && std::abs(pull.off) > 3)
                        asked.trusted[i] = 0, asked.lost[i] = 1;
                }
                if (had >= 3 && std::abs(pull.off) <= 3)
                    continue;
                const int cluster = asked.clusters++;
                talk("end: of %d at %.0f %.0f, %.0f wide, %s %.1f", end.row, end.x, end.y, end.wide, pull.found ? "found" : "lost", pull.off);
                for (size_t i = 0; i < pull.pulls.size(); ++i) {
                    asked.edges << end.edges[qsizetype(i)];
                    asked.wanted.push_back(pull.pulls[i].at);
                    asked.trusted.push_back(pull.pulls[i].found ? 1 : 0);
                    asked.astray.push_back(pull.found && std::abs(pull.off) > 3);
                    asked.cluster.push_back(cluster);
                    asked.scale.push_back(std::max(1.0, 2 * std::abs(pull.off)));
                    asked.lost.push_back(!pull.found);
                }
            }
            add((rays + 2000 * double(ends.size())) * 0.15);
        }
        // Where the picture tells what is nothing, few edges can be taken
        // for others, so those far off have the most to say: what lies well
        // already mustn't hold them.
        if (picture.outline)
            std::fill(asked.scale.begin() + qsizetype(first), asked.scale.end(), std::max(1.0, 2 * middleOf(everyOff, 0.95)));
    }
    std::vector<double> off;
    for (size_t i = 0; i < asked.wanted.size(); ++i)
        if (asked.trusted[i] > 0.2)
            off.push_back(std::abs(asked.wanted[i]));
    asked.typical = middleOf(off), asked.far = middleOf(off, 0.85);
    if (tell) {
        double on = 0, count = 0;
        for (size_t v = 0; v < m_sights.size(); ++v)
            on += shareFound(m_sights[v].picture, std::as_const(seen)[v].edges, every[v], Laid{}, onPixels, nullptr) * double(every[v].size()), count += double(every[v].size());
        asked.on = on / std::max(count, 1.0);
    }
    if (part.shade && now.surfaces)
        askShade(now, seen, part, &asked);
    return asked;
}

void Fitter::askShade(const Try &now, const std::vector<Scene::Seen> &seen, const Part &part, Asked *asked) {
    auto shaded = std::make_shared<Shaded>();
    const QSet<int> wanted = m_changing - part.without;
    for (size_t v = 0; v < m_sights.size(); ++v)
        shaded->shade.take(m_sights[v].picture, now.views[v], int(v), seen[v], &wanted, std::clamp(int(6000 / m_sights.size()), 600, 2000));
    shaded->surfaces = now.surfaces;
    const std::vector<Shade::Point> &points = shaded->shade.points;
    shaded->spots = spotsOf(now, shaded->shade);
    shaded->off = shaded->shade.off(shaded->spots, true);
    size_t used = 0;
    for (const Shade::Group &group : shaded->shade.groups)
        used += group.tells() ? group.count : 0;
    if (used == 0)
        return;
    double edges = 0;
    for (const double one : asked->trusted)
        edges += one;
    QHash<QPair<int, int>, int> squares;
    for (const Shade::Group &group : shaded->shade.groups) {
        std::vector<double> far;
        for (size_t i = group.first; i < group.first + group.count; ++i) {
            shaded->off[i] /= Shade::unit;
            if (!std::isnan(shaded->off[i]))
                far.push_back(std::abs(shaded->off[i]));
        }
        const double scale = std::max(1.0, 2 * middleOf(far, 0.8));
        for (size_t i = group.first; i < group.first + group.count; ++i) {
            const double off = shaded->off[i];
            const auto square = qMakePair(points[i].group, int(points[i].y / 40) * 1000 + int(points[i].x / 40));
            if (!squares.contains(square))
                squares.insert(square, asked->clusters++);
            asked->wanted.push_back(std::isnan(off) ? 0 : off);
            asked->trusted.push_back(std::isnan(off) || !group.tells() ? 0 : 0.3 * edges / double(used));
            asked->scale.push_back(scale);
            asked->cluster.push_back(squares.value(square));
            asked->lost.push_back(0), asked->astray.push_back(0);
        }
    }
    asked->shaded = shaded;
}

std::vector<Surfaces::Spot> Fitter::spotsOf(const Try &made, const Shade &shade) {
    std::vector<Surfaces::Spot> spots(shade.points.size());
    add(double(spots.size()) * 3);
    inRuns(qsizetype(spots.size()), 32, [&](qsizetype from, qsizetype to, int) {
        for (size_t i = size_t(from); i < size_t(to); ++i) {
            const Shade::Point &point = shade.points[i];
            spots[i] = made.surfaces->at(point.view, double(point.x), double(point.y), shade.groups[size_t(point.group)].row);
        }
    });
    return spots;
}

void Fitter::shadeSlopes(const Try &now, const Values &values, const Asked &asked, const Part &part, std::vector<float> *rows) {
    constexpr size_t terms = size_t(Shade::terms);
    const Shaded &shaded = *asked.shaded;
    const size_t edges = size_t(asked.edges.size()), count = shaded.spots.size(), n = values.size();
    rows->resize((edges + count) * n, 0);
    float *own = rows->data() + edges * n;
    // How much brighter a point comes to be when it faces another way.
    const auto brighter = [&](size_t i, const double way[3]) {
        const Shade::Group &group = shaded.shade.groups[size_t(shaded.shade.points[i].group)];
        return shaded.shade.points[i].steep * (group.at(group.basisOf(way)) - group.at(group.basisOf(shaded.spots[i].way))) / Shade::unit;
    };
    std::vector<size_t> skins, others;
    for (size_t k = 0; k < n; ++k)
        if (part.open[k] && m_of[k] != Lights)
            (m_does[k].empty() ? others : skins).push_back(k);
    const Laying &laying = now.surfaces->laying();
    std::atomic<size_t> next{0};
    inRuns(qsizetype(skins.size()), 1, [&](qsizetype, qsizetype, int) {
        for (size_t s = next++; s < skins.size(); s = next++) {
            const size_t k = skins[s];
            const double step = (m_steps[k] > 0 ? m_steps[k] : (m_numbers.at(qsizetype(k)).most - m_numbers.at(qsizetype(k)).least) / 400) * 0.1;
            for (size_t b = 0; b < laying.blends.size(); ++b) {
                if (!laying.blends[b] || !m_changes[k].contains(laying.copy.bodies.at(qsizetype(b)).row))
                    continue;
                Blend blend = *laying.blends[b];
                const std::vector<double *> numbers = blendNumbers(&blend);
                for (const auto &[place, by] : m_does[k])
                    *numbers[size_t(place)] += by * step;
                const std::vector<char> parts = partsChanged(*laying.blends[b], blend);
                const BlendField field(blend);
                for (size_t i = 0; i < count; ++i)
                    if (double way[3]; asked.trusted[edges + i] > 0 && shaded.spots[i].body == int(b) && now.surfaces->turned(shaded.spots[i], field, parts, way))
                        own[i * n + k] = float(brighter(i, way) / step);
            }
        }
    });
    add(double(skins.size() * count) * 0.4);
    // The others by making the scene again.
    for (size_t begin = 0; begin < others.size();) {
        std::vector<double> steps;
        const std::vector<Try> made = attempts(others.size() - begin, [&](size_t i) {
            const size_t k = others[begin + i];
            const OpenNumber &number = m_numbers[qsizetype(k)];
            const double step = m_steps[k] > 0 ? m_steps[k] : (number.most - number.least) / 400;
            Values other = values;
            other[k] += values[k] + step > number.most ? -step : step;
            steps.push_back(other[k] - values[k]);
            return other;
        }, roughest);
        for (size_t m = 0; m < made.size(); ++m) {
            if (!made[m].good)
                continue;
            const std::vector<Surfaces::Spot> spots = spotsOf(made[m], shaded.shade);
            for (size_t i = 0; i < count; ++i)
                if (asked.trusted[edges + i] > 0 && spots[i].body >= 0)
                    if (const double by = brighter(i, spots[i].way); std::abs(by) < 20)
                        own[i * n + others[begin + m]] = float(by / steps[m]);
        }
        begin += made.size();
    }
    // The light is found anew for every form. What it would make up for is no
    // reason to change a form, and so is taken out of what each number does.
    for (const Shade::Group &group : shaded.shade.groups) {
        if (!group.tells())
            continue;
        std::vector<double> normal(terms * terms, 0), against(terms * n, 0);
        std::vector<Shade::Basis> bases(group.count);
        for (size_t i = 0; i < group.count; ++i) {
            const size_t at = group.first + i;
            if (asked.trusted[edges + at] <= 0)
                continue;
            bases[i] = group.basisOf(shaded.spots[at].way);
            for (double &one : bases[i])
                one *= shaded.shade.points[at].steep;
            const double weight = asked.weight(edges + at, asked.wanted[edges + at]);
            for (size_t a = 0; a < terms; ++a) {
                for (size_t b = 0; b < terms; ++b)
                    normal[a * terms + b] += weight * bases[i][a] * bases[i][b];
                for (size_t k = 0; k < n; ++k)
                    against[a * n + k] += weight * bases[i][a] * double(own[at * n + k]);
            }
        }
        for (size_t a = 0; a < terms; ++a)
            normal[a * terms + a] += 1e-4 * normal[0] + 1e-9;
        for (size_t k = 0; k < n; ++k) {
            std::vector<double> right(terms), light;
            for (size_t a = 0; a < terms; ++a)
                right[a] = against[a * n + k];
            if (std::all_of(right.cbegin(), right.cend(), [](double one) { return one == 0; }) || !solve(normal, right, terms, &light))
                continue;
            for (size_t i = 0; i < group.count; ++i)
                if (const size_t at = group.first + i; asked.trusted[edges + at] > 0) {
                    double sum = 0;
                    for (size_t a = 0; a < terms; ++a)
                        sum += light[a] * bases[i][a];
                    own[at * n + k] -= float(sum);
                }
        }
    }
}

std::vector<float> Fitter::slopes(const Try &now, const Values &values, const Asked &asked, bool bothWays, const Part &part) {
    const size_t count = size_t(asked.edges.size()), n = values.size();
    std::vector<float> rows(count * n, 0);
    std::vector<char> done(n, 0); // Those not asked, and those told.
    for (size_t k = 0; k < n; ++k)
        done[k] = !part.open[k];
    // Skins are only made where something else may go by them: a dish that
    // stands on one. A number that changes nothing but a skin does without.
    Laying at, kept;
    bool good;
    {
        const RoughBlends coarser(roughest);
        good = lay(values, &at);
    }
    bool keeps = false; // Whether any skin has to be changed by the operations.
    for (size_t k = 0; k < n; ++k)
        keeps = keeps || (!done[k] && m_skins[k] && m_does[k].empty());
    if (keeps) {
        const RoughBlends none(0);
        good = good && lay(values, &kept);
    }
    if (good) {
        const Moves moves(*now.scene, now.views, at, asked.edges, asked.trusted);
        add(double(count) * 2);
        const double wish = std::clamp(asked.typical / 3, 1.0, 5.0);
        struct Job {
            size_t number;
            double step = 0;
            Laying other;
            std::vector<float> off;
            bool told = false;
        };
        // Each is changed by so little that things go half a pixel, which takes
        // another go for one of which that isn't known yet.
        std::vector<size_t> left;
        for (size_t k = 0; k < n; ++k)
            if (!done[k])
                left.push_back(k);
        for (int round = 0; round < 4 && !left.empty(); ++round) {
            std::vector<size_t> again;
            for (size_t begin = 0; begin < left.size(); begin += size_t(mostRuns())) {
                std::vector<Job> jobs;
                for (size_t i = begin; i < std::min(left.size(), begin + size_t(mostRuns())); ++i) {
                    const size_t k = left[i];
                    const OpenNumber &number = m_numbers[qsizetype(k)];
                    const double range = number.most - number.least;
                    if (m_steps[k] <= 0)
                        m_steps[k] = range / 400 * wish;
                    Job job;
                    job.number = k;
                    const double step = std::clamp(m_steps[k] / wish / 2, range * 1e-7, range / 20);
                    Values other = values;
                    other[k] += values[k] + step > number.most ? -step : step;
                    job.step = other[k] - values[k];
                    if (!m_does[k].empty()) {
                        job.other = at;
                        for (qsizetype b = 0; b < at.copy.bodies.size(); ++b)
                            if (at.blends[size_t(b)] && m_changes[k].contains(at.copy.bodies[b].row)) {
                                auto blend = std::make_shared<Blend>(*at.blends[size_t(b)]);
                                const std::vector<double *> own = blendNumbers(blend.get());
                                for (const auto &[place, by] : m_does[k])
                                    *own[size_t(place)] += by * job.step;
                                job.other.blends[size_t(b)] = blend;
                            }
                        jobs.push_back(std::move(job));
                        continue;
                    }
                    const RoughBlends coarser(m_skins[k] ? 0 : roughest);
                    if (lay(other, &job.other))
                        jobs.push_back(std::move(job));
                }
                std::atomic<size_t> next{0};
                inRuns(qsizetype(jobs.size()), 1, [&](qsizetype, qsizetype, int) {
                    for (size_t j = next++; j < jobs.size(); j = next++) {
                        jobs[j].off.resize(count);
                        jobs[j].told = moves.to(m_skins[jobs[j].number] && m_does[jobs[j].number].empty() ? kept : at, jobs[j].other, jobs[j].off.data());
                    }
                });
                for (const Job &job : jobs) {
                    add(double(count) * 0.5);
                    if (!job.told)
                        continue;
                    const size_t k = job.number;
                    std::vector<double> far;
                    for (const float off : job.off)
                        if (std::abs(off) > 1e-4f)
                            far.push_back(double(std::abs(off)));
                    const double typical = middleOf(far, 0.8), range = m_numbers[qsizetype(k)].most - m_numbers[qsizetype(k)].least;
                    const double was = m_steps[k];
                    m_steps[k] = std::clamp(typical > 0 ? was * std::clamp(0.5 / typical, 0.01, 100.0) : was * 20, range * 1e-6, range / 5);
                    if (round < 3 && (typical > 2.5 || typical < 0.05) && std::abs(m_steps[k] / was - 1) > 0.2) {
                        again.push_back(k);
                        continue;
                    }
                    done[k] = 1;
                    for (size_t i = 0; i < count; ++i)
                        rows[i * n + k] = float(double(job.off[i]) / job.step);
                }
            }
            left = std::move(again);
        }
    }
    if (std::find(done.cbegin(), done.cend(), 0) != done.cend())
        madeSlopes(values, asked, bothWays, std::move(done), &rows);
    return rows;
}

void Fitter::madeSlopes(const Values &values, const Asked &asked, bool bothWays, std::vector<char> done, std::vector<float> *rows) {
    const size_t count = size_t(asked.edges.size()), n = values.size();
    const double wish = std::clamp(asked.typical / 3, 1.0, 5.0);
    for (int round = 0; round < 5; ++round) {
        struct Side {
            size_t number;
            double step;
            Values values;
        };
        std::vector<Side> sides;
        for (size_t k = 0; k < n; ++k) {
            if (done[k])
                continue;
            const OpenNumber &number = m_numbers[qsizetype(k)];
            const double range = number.most - number.least;
            if (m_steps[k] <= 0)
                m_steps[k] = range / 400;
            // To the side where there is room, and to both when asked to.
            for (const int way : {1, -1}) {
                const double to = std::clamp(values[k] + way * m_steps[k], number.least, number.most);
                if (std::abs(to - values[k]) < 0.3 * m_steps[k])
                    continue;
                Values other = values;
                other[k] = to;
                sides.push_back({k, to - values[k], std::move(other)});
                if (!bothWays)
                    break;
            }
        }
        if (sides.empty())
            break;
        std::vector<float> moved(sides.size() * count, NAN);
        const double step = std::max(0.5, wish / 3);
        // As many scenes side by side as there are threads and no more, for
        // each holds all of its shapes.
        for (size_t begin = 0; begin < sides.size(); begin += size_t(mostRuns())) {
            const std::vector<Try> made = attempts(sides.size() - begin, [&](size_t i) { return sides[begin + i].values; });
            std::atomic<size_t> next{0};
            constexpr size_t atOnce = 64;
            add(double(made.size() * count) * 2);
            const size_t first = begin * count, last = first + made.size() * count;
            inRuns(mostRuns(), 1, [&](qsizetype, qsizetype, int) {
                for (size_t job = next++; first + job * atOnce < last; job = next++)
                    for (size_t j = first + job * atOnce; j < std::min(last, first + (job + 1) * atOnce); ++j) {
                        const size_t i = j % count;
                        const Try &one = made[j / count - begin];
                        if (asked.trusted[i] <= 0 || !one.good)
                            continue;
                        double at;
                        if (one.scene->follow(one.views[size_t(asked.edges[qsizetype(i)].view)], asked.edges[qsizetype(i)], 0, step, 8, &at))
                            moved[j] = float(at);
                    }
            });
        }
        for (size_t k = 0; k < n; ++k) {
            if (done[k])
                continue;
            std::vector<double> far;
            int gone = 0;
            std::vector<size_t> mine;
            for (size_t s = 0; s < sides.size(); ++s)
                if (sides[s].number == k)
                    mine.push_back(s);
            for (const size_t s : mine)
                for (size_t i = 0; i < count; ++i) {
                    if (asked.trusted[i] <= 0)
                        continue;
                    const float at = moved[s * count + i];
                    if (std::isnan(at))
                        ++gone;
                    else if (std::abs(at) > 0.02)
                        far.push_back(std::abs(at));
                }
            const double typical = middleOf(far, 0.8);
            const OpenNumber &number = m_numbers[qsizetype(k)];
            const double range = number.most - number.least;
            double next = m_steps[k];
            if (typical > 0)
                next = m_steps[k] * std::clamp(wish / typical, 0.02, 30.0);
            else
                next = m_steps[k] * (gone > int(far.size()) + 4 ? 0.1 : 20);
            next = std::clamp(next, range * 1e-6, range / 5);
            const bool far1 = typical > 3 * wish || (typical < 0.3 * wish && m_steps[k] < range / 5 * 0.99) || gone > 2 * int(far.size()) + 8;
            if (far1 && round < 4 && std::abs(next / m_steps[k] - 1) > 0.2) {
                m_steps[k] = next;
                continue;
            }
            done[k] = 1;
            for (size_t i = 0; i < count; ++i) {
                double low = 0, lowAt = 0, high = 0, highAt = 0;
                for (const size_t s : mine)
                    if (const float at = moved[s * count + i]; !std::isnan(at))
                        (sides[s].step > 0 ? high : low) = sides[s].step, (sides[s].step > 0 ? highAt : lowAt) = at;
                if (high > low)
                    (*rows)[i * n + k] = float((highAt - lowAt) / (high - low));
            }
            m_steps[k] = next;
        }
    }
}

std::vector<double> Fitter::follow(const Try &made, const Asked &asked, const std::vector<double> &expected, double step) {
    std::vector<double> at(size_t(asked.edges.size()), NAN);
    m_work += double(at.size()) * 10;
    inRuns(qsizetype(at.size()), 32, [&](qsizetype from, qsizetype to, int) {
        for (qsizetype i = from; i < to; ++i)
            if (double found; asked.trusted[size_t(i)] > 0
                && made.scene->follow(made.views[size_t(asked.edges[i].view)], asked.edges[i], expected[size_t(i)], step, 10, &found))
                at[size_t(i)] = found;
    });
    return at;
}

bool Fitter::improve(Values *values, const Asked &asked, const std::vector<float> &rows, const std::vector<char> &open, double *moved, double rough, Try *there) {
    const size_t edges = size_t(asked.edges.size());
    const size_t count = asked.wanted.size(), n = values->size();
    std::vector<double> normal(n * n, 0), against(n, 0);
    double before = 0;
    for (size_t i = 0; i < count; ++i) {
        if (asked.trusted[i] <= 0)
            continue;
        before += asked.cost(i, asked.wanted[i]);
        const double weight = asked.weight(i, asked.wanted[i]);
        const float *row = &rows[i * n];
        for (size_t a = 0; a < n; ++a) {
            if (row[a] == 0)
                continue;
            against[a] += weight * row[a] * asked.wanted[i];
            for (size_t b = 0; b <= a; ++b)
                normal[a * n + b] += weight * row[a] * row[b];
        }
    }
    // Somebody has seen where the pins are, so edges that lie as well on something
    // else don't lead away from there.
    double held = 0;
    std::vector<double> pinned;
    const auto pinsHold = [&](const std::vector<double> &off) {
        double sum = 0;
        for (const double one : pinsAgainst(off, held))
            sum += one;
        return sum;
    };
    if (!m_pinned.isEmpty()) {
        for (size_t i = 0; i < count; ++i)
            held += asked.trusted[i] * asked.scale[i];
        pinned = pins(*values);
        before += pinsHold(pinned);
        std::vector<double> counts, weights;
        pinsAgainst(pinned, held, &counts, &weights);
        if (std::any_of(weights.cbegin(), weights.cend(), [](double one) { return one > 0; })) {
            std::vector<double> goes(pinned.size() * n, 0);
            for (size_t a = 0; a < n; ++a) {
                if (!open[a])
                    continue;
                const OpenNumber &number = m_numbers[qsizetype(a)];
                const double step = (number.most - number.least) * 1e-4 * ((*values)[a] > (number.least + number.most) / 2 ? -1 : 1);
                Values other = *values;
                other[a] += step;
                const std::vector<double> there = pins(other);
                for (size_t p = 0; p < pinned.size(); ++p)
                    goes[p * n + a] = (there[p] - pinned[p]) / step;
            }
            for (size_t p = 0; p < pinned.size(); ++p)
                for (size_t a = 0; a < n; ++a) {
                    against[a] -= weights[p] * goes[p * n + a] * counts[p];
                    for (size_t b = 0; b <= a; ++b)
                        normal[a * n + b] += weights[p] * goes[p * n + a] * goes[p * n + b];
                }
        }
    }
    // Several numbers of a blend often say much the same. Between forms that suit the
    // pictures as well, the one nearest to what was written down is likeliest, and a
    // number that no edge tells of stays instead of wandering off.
    double trust = 0;
    for (size_t i = 0; i < count; ++i)
        trust += asked.trusted[i];
    // Light and dark tell more of them.
    const double tie = asked.shaded ? 0.001 : 0.01;
    const auto strays = [&](const Values &those, size_t a) { return m_does[a].empty() || !open[a] ? 0 : (those[a] - m_home[a]) / (m_numbers[qsizetype(a)].most - m_numbers[qsizetype(a)].least); };
    for (size_t a = 0; a < n; ++a)
        if (const double off = strays(*values, a); !m_does[a].empty() && open[a]) {
            const double room = m_numbers[qsizetype(a)].most - m_numbers[qsizetype(a)].least;
            before += tie * trust * off * off;
            against[a] -= tie * trust * off / room;
            normal[a * n + a] += tie * trust / (room * room);
        }
    Values size(n);
    for (size_t a = 0; a < n; ++a) {
        for (size_t b = 0; b < a; ++b)
            normal[b * n + a] = normal[a * n + b];
        size[a] = std::sqrt(normal[a * n + a]);
    }
    const double most = std::max(12.0, 2.5 * asked.far); // Pixels, for one step.
    double weights = 0;
    for (size_t i = 0; i < count; ++i)
        weights += asked.weight(i, asked.wanted[i]);
    const double typical = std::sqrt(std::max(weights, 1e-9));
    for (const double damping : {1e-4, 1e-2, 0.1, 1.0, 10.0}) {
        // A number that would pass its bound stays there, and the others
        // are found anew without it.
        std::vector<char> held(n, 0);
        Values step(n, 0);
        for (size_t a = 0; a < n; ++a)
            held[a] = size[a] < 1e-9 || size[a] * (m_numbers[qsizetype(a)].most - m_numbers[qsizetype(a)].least) < 0.05 * typical;
        for (size_t round = 0; round <= n; ++round) {
            std::vector<size_t> free;
            for (size_t a = 0; a < n; ++a)
                if (!held[a])
                    free.push_back(a);
            std::vector<double> matrix(free.size() * free.size()), right(free.size()), found;
            for (size_t a = 0; a < free.size(); ++a) {
                right[a] = against[free[a]];
                for (size_t h = 0; h < n; ++h)
                    if (held[h])
                        right[a] -= normal[free[a] * n + h] * step[h];
                right[a] /= size[free[a]];
                for (size_t b = 0; b < free.size(); ++b)
                    matrix[a * free.size() + b] = normal[free[a] * n + free[b]] / (size[free[a]] * size[free[b]]) + (a == b ? damping : 0);
            }
            if (free.empty() || !solve(matrix, right, free.size(), &found))
                break;
            bool again = false;
            for (size_t a = 0; a < free.size(); ++a) {
                const OpenNumber &number = m_numbers[qsizetype(free[a])];
                const double to = (*values)[free[a]] + found[a] / size[free[a]];
                step[free[a]] = std::clamp(to, number.least, number.most) - (*values)[free[a]];
                if (to < number.least || to > number.most)
                    held[free[a]] = 1, again = true;
            }
            if (!again)
                break;
        }
        std::vector<double> expected(count, 0), far, shades;
        for (size_t i = 0; i < count; ++i) {
            for (size_t a = 0; a < n; ++a)
                expected[i] += rows[i * n + a] * step[a];
            if (asked.trusted[i] > 0)
                (i < edges ? far : shades).push_back(std::abs(expected[i]));
        }
        const double shift = middleOf(far, 0.95);
        if (shift > most) {
            for (double &one : step)
                one *= most / shift;
            for (double &one : expected)
                one *= most / shift;
        }
        // What it costs so many such steps on, or nothing when that is no step at all.
        const auto costs = [&](double times, Values *to, Try *made) -> std::optional<double> {
            *to = *values;
            for (size_t a = 0; a < n; ++a)
                (*to)[a] = std::clamp((*to)[a] + times * step[a], std::min(m_numbers[qsizetype(a)].least, (*values)[a]), std::max(m_numbers[qsizetype(a)].most, (*values)[a]));
            *made = attempt(*to, rough);
            if (!made->good)
                return {};
            std::vector<double> goes = expected;
            for (double &one : goes)
                one *= times;
            std::vector<double> at = follow(*made, asked, goes, std::max(0.5, asked.typical / 6));
            if (asked.shaded) {
                Shade shade = asked.shaded->shade;
                const std::vector<double> off = shade.off(spotsOf(*made, shade), false);
                for (size_t i = 0; i < off.size(); ++i)
                    at.push_back(asked.shaded->off[i] - off[i] / Shade::unit);
            }
            // One that is lost, as where a thing changes its form, is taken to
            // be as far off as it was; but a step that loses most is no step.
            double after = 0;
            int used = 0, gone = 0;
            for (size_t i = 0; i < count; ++i)
                if (asked.trusted[i] > 0) {
                    const bool away = std::isnan(at[i]);
                    after += away ? asked.cost(i, asked.wanted[i]) + lost * asked.trusted[i] : asked.cost(i, asked.wanted[i] - at[i]);
                    used += i < edges, gone += away && i < edges;
                }
            if (gone > used * 2 / 5)
                return {};
            if (!m_pinned.isEmpty())
                after += pinsHold(pins(*to));
            for (size_t a = 0; a < n; ++a)
                after += tie * trust * strays(*to, a) * strays(*to, a);
            return after;
        };
        Values to;
        Try made;
        std::optional<double> after = costs(1, &to, &made);
        if (!after || *after >= before)
            continue;
        // A bump that moves over a surface is told of by its rim alone at each step, and so
        // comes only part of the way.
        double times = 1;
        for (double more = 3; asked.shaded && more < 10; more *= 3) {
            Values further;
            Try there;
            const std::optional<double> then = costs(more, &further, &there);
            if (!then || *then >= *after)
                break;
            times = more, after = then, to = further, made = std::move(there);
        }
        *values = to;
        // A form may still go a long way with no edge moving.
        *moved = std::max(std::min(shift, most), middleOf(shades, 0.95)) * times;
        *there = std::move(made);
        return true;
    }
    return false;
}

int Fitter::settle(Values *values, const Part &part, double enough, double reach) {
    for (const Sight &sight : m_sights)
        reach = std::min(reach, std::min(sight.picture.size().width(), sight.picture.size().height()) / 5.0);
    const double farthest = reach;
    int round = 0, still = 0, settled = 0, coarsest = 8;
    bool fine = false;
    // The best of the fine rounds, and how many of them have hardly been better since.
    Values best;
    double least = 1e300;
    int since = 0;
    const bool shades = std::exchange(m_shades, part.shade);
    Try now;
    double roughly = 0;
    for (; round < 40 && !spent(); ++round) {
        // The scene the last step led to, but for one that is too coarse by now.
        if (const double rough = reach >= 16 ? 2 : 1; rough != std::exchange(roughly, rough) || !now.good)
            now = attempt(*values, rough);
        if (!now.good)
            break;
        // Light and dark only tell once about the same surface is in the same place.
        Part heeded = part;
        heeded.shade = part.shade && reach == 0;
        const Asked asked = ask(now, reach, coarsest, heeded, fine && settled >= 2);
        say(asked.on);
        if (const double left = asked.left(); fine) {
            since = left < 0.99 * least ? 0 : since + 1;
            if (left < least)
                least = left, best = *values;
            if (since >= 3) {
                *values = best;
                break;
            }
        }
        std::vector<float> rows = slopes(now, *values, asked, fine, part);
        if (asked.shaded)
            shadeSlopes(now, *values, asked, part, &rows);
        double moved = 0;
        const bool better = improve(values, asked, rows, part.open, &moved, roughly, &now);
        talk("%.0f M done, round %d reach %.0f coarsest %d edges %d typical %.2f far %.2f on %.3f left %.4f moved %.3f %s", m_work / 1e6, round, reach, coarsest, int(asked.edges.size()), asked.typical,
                    asked.far, asked.on, asked.left(), moved, better ? "" : "no better");
        if (asked.shaded)
            for (const Shade::Group &group : asked.shaded->shade.groups)
                talk("shade: of %d in %d, %d points, %.3f told of %.3f, %.4f off", group.row, group.view, int(group.count), group.told, group.spread, group.off);
        if (fine) {
            still = better && moved > enough ? 0 : still + 1;
            if (still >= (enough > 0.1 ? 1 : 2) || ++settled >= (asked.shaded ? 20 : 12))
                break;
            continue;
        }
        // What is left to go says how far off to look next.
        reach = std::min({4 * asked.far, reach * 0.75, farthest});
        if (!better)
            reach /= 2;
        if (reach < 8) {
            reach = 0;
            coarsest = coarsest > 2 ? 2 : 1;
            fine = coarsest == 1;
        }
    }
    m_shades = shades;
    return round;
}

bool Fitter::findBends(Values *values) {
    if (!has(Eyes) || !has(Lens) || spent())
        return false;
    const auto off = [&](const Values &those) {
        const Try now = attempt(those);
        if (!now.good)
            return 1e9;
        const Part part = only({Eyes, Things});
        const Asked asked = ask(now, 0, 1, part);
        double sum = 0;
        for (size_t i = 0; i < asked.wanted.size(); ++i) {
            const double squared = asked.wanted[i] * asked.wanted[i];
            sum += asked.trusted[i] > 0 ? squared / (squared + 1) : 1;
        }
        return sum / double(std::max<size_t>(asked.wanted.size(), 1));
    };
    const double straight = off(*values);
    Values other = *values;
    m_bends = true;
    settle(&other, only({Eyes, Things}), 0.04, 12);
    const double bent = off(other);
    talk("bends: %.4f off straight, %.4f bent by %.4f", straight, bent, bendOf(other, 0));
    // One number more always finds a little to mend.
    if (bent > 0.96 * straight) {
        m_bends = false;
        return false;
    }
    *values = other;
    return true;
}

std::vector<double> Fitter::roughly(const std::vector<Values> &all, const Part &part) {
    std::vector<double> costs(all.size(), 1e9);
    // Whether there is work left for more is asked after as many of them
    // however many threads there are, so that it ends at the same one.
    size_t made = 0;
    for (size_t begin = 0; begin < all.size() && (begin % together > 0 || begin == 0 || !spent(0.7)); begin += made) {
        say();
        const std::vector<Try> batch = attempts(std::min(all.size() - begin, together - begin % together), [&](size_t i) { return all[begin + i]; }, 3);
        made = batch.size();
        std::atomic<size_t> next{0};
        inRuns(qsizetype(batch.size()), 1, [&](qsizetype, qsizetype, int) {
            for (size_t i = next++; i < batch.size(); i = next++)
                if (batch[i].good)
                    costs[begin + i] = roughlyOf(batch[i], part);
        });
        for (const Sight &sight : m_sights) {
            const QSize size = sight.picture.size();
            add(double(batch.size()) * (240.0 * 240 * size.height() / size.width() * 0.15 + 60 * 60));
        }
    }
    return costs;
}

double Fitter::roughlyOf(const Try &now, const Part &part) const {
    double sum = 0;
    int count = 0;
    for (size_t v = 0; v < m_sights.size(); ++v) {
        const View &view = now.views[v];
        const Picture &picture = m_sights[v].picture;
        const int grid = view.every(240);
        const Scene::Seen seen = now.scene->look(view, int(v), grid, 60, false, true);
        const int scale = std::max(2, 4 * view.size.width() / 1280);
        const float most = view.size.width() / 50.0f;
        QHash<int, QPair<double, int>> each;
        for (const Edge &edge : seen.edges) {
            const Relief &relief = picture.outline && edge.kind == Edge::Outline && edge.on < 0 ? *picture.outline : *picture.colours;
            auto &one = each[edge.owner];
            one.first += double(relief.away(scale, edge.x, edge.y, edge.nx, edge.ny, most)) / most, ++one.second;
        }
        for (int row = 0; row < int(m_named.size()); ++row)
            if (!m_named[row].name.isNull() && !part.without.contains(row)) {
                const auto one = each.value(row);
                // One that shows nothing is no better for it.
                sum += one.second < 5 ? 0.8 : one.first / one.second, ++count;
            }
        if (!picture.cover.empty()) {
            qint64 both = 0, either = 0;
            for (int y = 0; y < seen.size.height(); ++y)
                for (int x = 0; x < seen.size.width(); ++x) {
                    const size_t px = size_t((x + 0.5) * view.size.width() / seen.size.width()), py = size_t((y + 0.5) * view.size.height() / seen.size.height());
                    const bool shown = picture.cover[py * size_t(view.size.width()) + px] >= 0.5f, mine = seen.rows[qsizetype(y) * seen.size.width() + x] >= 0;
                    both += shown && mine, either += shown || mine;
                }
            sum += 3 * (1 - double(both) / double(std::max<qint64>(either, 1))), count += 3;
        }
    }
    return sum / std::max(count, 1);
}

Fitter::Share Fitter::finely(const Values &values, const Part &part) {
    const Try now = attempt(values);
    if (!now.good)
        return {};
    Share sum{0, 0};
    int count = 0;
    for (size_t v = 0; v < m_sights.size(); ++v) {
        const Scene::Seen seen = now.scene->look(now.views[v], int(v), now.views[v].every(640), 80, part.shadows);
        QMap<int, QVector<int>> each;
        for (int i = 0; i < int(seen.edges.size()); ++i)
            if (!part.without.contains(seen.edges[i].owner) && (seen.edges[i].kind == Edge::Shadow ? part.shadows : part.outlines))
                each[seen.edges[i].owner] << i;
        for (const QVector<int> &places : std::as_const(each)) {
            if (places.size() < 10)
                continue;
            for (const double within : {1.0, 3.0}) {
                double chance = 0;
                sum.on += shareFound(m_sights[v].picture, seen.edges, places, Laid{}, within, &chance) / 2;
                sum.byChance += chance / 2;
            }
            ++count;
        }
    }
    if (count == 0)
        return {};
    return {sum.on / count, sum.byChance / count};
}

bool Fitter::isBelied(const Values &values, bool shadows) {
    Part still = only({Eyes});
    still.shadows = still.farShadows = shadows || !has(Lights), still.without = m_changing;
    const Try now = attempt(values);
    if (!now.good || !has(Eyes))
        return false;
    const Asked asked = ask(now, 0, 1, still);
    QHash<int, QPair<int, int>> each;
    for (qsizetype i = 0; i < asked.edges.size(); ++i) {
        auto &[led, all] = each[asked.edges[i].owner];
        led += asked.astray[size_t(i)], ++all;
    }
    // One edge of one thing may be taken for something else; where it is seen from
    // moves more than that.
    int led = 0, all = 0;
    bool any = false;
    for (const auto &one : std::as_const(each))
        led += one.first, all += one.second, any |= one.first >= 8 && one.first * 3 > one.second;
    talk("belied: %d of %d that stay are astray%s", led, all, any ? ", most of one thing" : "");
    return any && led * 8 > all;
}

bool Fitter::isBetterUnshadowed(Values *values, const Values &with, Part *eyes, double enough, double reach) {
    Part thrown = *eyes, bare = *eyes;
    thrown.outlines = false, bare.shadows = bare.farShadows = false;
    if (finely(with, thrown).good())
        return false;
    settle(values, bare, enough, reach);
    const Share was = finely(with, bare), is = finely(*values, bare);
    talk("its shadows aren't found: %.3f more than by chance with them, %.3f without", was.more(), is.more());
    if (!is.good() || is.more() <= was.more())
        return false;
    *eyes = bare;
    return true;
}

bool Fitter::slip(Values *values) {
    if (spent(0.7))
        return false;
    Part part = only({Eyes, Things});
    part.slips = true;
    Values other = *values;
    Try now = attempt(other);
    if (!now.good)
        return false;
    Asked asked = ask(now, 0, 1, part);
    if (asked.slipped == 0)
        return false;
    // All the way at once: from half of it, either line is as near.
    asked.far = std::max(asked.far, 64.0);
    double moved = 0;
    if (!improve(&other, asked, slopes(now, other, asked, false, part), part.open, &moved, 1, &now))
        return false;
    part.slips = false;
    settle(&other, part, 0.1, 16);
    const Share was = finely(*values, everything()), is = finely(other, everything());
    talk("slipped: %d, moved %.1f, %.3f of %.3f, was %.3f of %.3f", asked.slipped, moved, is.on, is.byChance, was.on, was.byChance);
    if (is.more() <= was.more() + 0.002)
        return false;
    *values = other;
    return true;
}

QVector<ViewMatch> Fitter::compareAll(const Values &values) {
    QVector<ViewMatch> matches;
    const Try now = attempt(values);
    if (!now.good)
        return matches;
    matches.resize(qsizetype(m_sights.size()));
    ViewMatch *all = matches.data();
    std::atomic<size_t> next{0};
    inRuns(matches.size(), 1, [&](qsizetype, qsizetype, int) {
        for (size_t v = next++; v < m_sights.size(); v = next++) {
            all[v] = compare(*now.scene, now.views[v], m_sights[v].picture, m_named);
            all[v].picture = m_sights[v].file;
        }
    });
    return matches;
}

void Fitter::judge(const Values &values, const Values &was, const QVector<ViewMatch> &after, QVector<FittedNumber> *list) {
    const size_t n = values.size();
    const bool shades = std::exchange(m_shades, true);
    const Try now = attempt(values);
    // A lens may bend by less than could be told, and where it is seen from is then
    // as much less sure.
    Part part = everything();
    for (size_t k = 0; k < n; ++k)
        part.open[k] |= m_of[k] == Lens && has(Eyes);
    part.shade = true;
    const Asked asked = ask(now, 0, 1, part);
    std::vector<float> rows = slopes(now, values, asked, true, part);
    if (asked.shaded)
        shadeSlopes(now, values, asked, part, &rows);
    m_shades = shades;
    const size_t count = size_t(asked.edges.size());
    std::vector<double> normal(n * n, 0), scores(size_t(asked.clusters) * n, 0);
    double squares = 0, weights = 0;
    // A side of a thing can lie a little off all along it, as light and
    // blur have it, which its edges agree about and so don't tell. Where they are
    // seen to lie farther off than that, all to one side, it is as much as they do.
    constexpr double aside = 0.25; // Pixels.
    std::map<std::array<int, 4>, std::vector<double>> sides;
    std::map<std::array<int, 4>, std::pair<double, double>> off; // What they want, and by what weight.
    // Which objects the picture hasn't, and how much of what each number does is with them.
    QSet<int> gone, hardly;
    for (const ViewMatch &match : after)
        for (const ObjectMatch &object : match.objects)
            if (object.verdict == ObjectMatch::Doubtful)
                hardly.insert(object.row);
            else if (object.verdict == ObjectMatch::Missing)
                gone.insert(object.row);
    bool shadowed = true;
    if (has(Lights)) {
        Part lights = everything();
        lights.outlines = false;
        shadowed = finely(values, lights).good();
    }
    std::vector<double> all(n, 0), withGone(n, 0), withHardly(n, 0);
    // How many edges of sides found farther off want more of each number, and less.
    std::vector<int> more(n, 0), less(n, 0);
    for (size_t i = 0; i < count; ++i) {
        const float *row = &rows[i * n];
        for (size_t a = 0; a < n; ++a) {
            all[a] += std::abs(row[a]);
            if (gone.contains(asked.edges[qsizetype(i)].owner))
                withGone[a] += std::abs(row[a]);
            if (hardly.contains(asked.edges[qsizetype(i)].owner))
                withHardly[a] += std::abs(row[a]);
        }
        if (asked.trusted[i] > 0 && asked.astray[i])
            for (size_t a = 0; a < n; ++a)
                if (const double way = double(row[a]) * asked.wanted[i]; way != 0)
                    ++(way > 0 ? more : less)[a];
        // What few of a side found is as well something else.
        if (asked.trusted[i] <= 0 || asked.lost[i])
            continue;
        const double weight = asked.weight(i, asked.wanted[i]);
        squares += weight * asked.wanted[i] * asked.wanted[i], weights += weight;
        const Edge &edge = asked.edges[qsizetype(i)];
        const std::array<int, 4> which{edge.view, edge.owner, int(edge.kind), int(std::floor((std::atan2(edge.ny, edge.nx) / M_PI + 1) * 4 + 0.5)) % 8};
        off[which].first += weight * asked.wanted[i], off[which].second += weight;
        std::vector<double> &side = sides[which];
        side.resize(n, 0);
        for (size_t a = 0; a < n; ++a) {
            side[a] += weight * row[a] * aside;
            scores[size_t(asked.cluster[i]) * n + a] += weight * row[a] * asked.wanted[i];
            for (size_t b = 0; b < n; ++b)
                normal[a * n + b] += weight * row[a] * row[b];
        }
    }
    // What is found by light and dark is as sure as that is explained (see `dim` below).
    for (size_t i = count; i < asked.wanted.size(); ++i) {
        if (asked.trusted[i] <= 0)
            continue;
        const float *row = &rows[i * n];
        const double weight = asked.weight(i, asked.wanted[i]);
        for (size_t a = 0; a < n; ++a) {
            if (row[a] == 0)
                continue;
            scores[size_t(asked.cluster[i]) * n + a] += weight * row[a] * asked.wanted[i];
            for (size_t b = 0; b < n; ++b)
                normal[a * n + b] += weight * row[a] * row[b];
        }
    }
    for (const auto &[which, wanted] : off)
        for (double &one : sides[which])
            one *= std::max(1.0, std::abs(wanted.first) / std::max(wanted.second, 1e-9) / aside);
    const double noise = weights > 0 ? squares / weights + 0.01 : 1; // A tenth of a pixel at the least.
    constexpr double usual = 0.01; // How much a lens bends, of what is half the picture's height from its middle.
    for (size_t a = 0; a < n; ++a)
        if (part.open[a] && m_of[a] == Lens) {
            normal[a * n + a] += noise / (usual * usual);
            std::vector<double> &lens = sides[{-1, int(a), 0, 0}];
            lens.assign(n, 0), lens[a] = noise / usual;
        }
    Values size(n);
    for (size_t a = 0; a < n; ++a)
        size[a] = std::sqrt(normal[a * n + a]);
    std::vector<double> scaled(n * n, 0), eigenvalues, vectors;
    for (size_t a = 0; a < n; ++a)
        for (size_t b = 0; b < n; ++b)
            scaled[a * n + b] = size[a] > 0 && size[b] > 0 ? normal[a * n + b] / (size[a] * size[b]) : 0;
    eigen(scaled, n, &eigenvalues, &vectors);
    // The inverse, and from it what the edges' own scatter comes to: those
    // near one another err together, so each lot of them counts as one.
    std::vector<double> inverse(n * n, 0);
    std::vector<char> blind(n, 0);
    for (size_t j = 0; j < n; ++j) {
        if (eigenvalues[j] < 1e-7) {
            for (size_t a = 0; a < n; ++a)
                blind[a] |= std::abs(vectors[a * n + j]) > 0.05;
            continue;
        }
        for (size_t a = 0; a < n; ++a)
            for (size_t b = 0; b < n; ++b)
                inverse[a * n + b] += vectors[a * n + j] * vectors[b * n + j] / eigenvalues[j];
    }
    // All else is measured from where it is seen from.
    const bool belied = isBelied(values, true);
    // How much of what would tell each number apart from the others is found: how long
    // a pipe is only its end tells, however well its sides lie.
    std::vector<double> told(n, 1);
    {
        // Those not found as well, which the slopes else leave out.
        Asked whether = asked;
        std::fill(whether.trusted.begin(), whether.trusted.end(), 1);
        const std::vector<float> every = slopes(now, values, whether, true, part);
        std::vector<double> whole(n * n, 0), wide(n, 0), strengths, ways;
        for (size_t i = 0; i < count; ++i)
            for (size_t a = 0; a < n; ++a)
                for (size_t b = 0; b < n; ++b)
                    whole[a * n + b] += double(every[i * n + a]) * every[i * n + b];
        for (size_t a = 0; a < n; ++a)
            wide[a] = std::sqrt(whole[a * n + a]);
        for (size_t a = 0; a < n; ++a)
            for (size_t b = 0; b < n; ++b)
                whole[a * n + b] = wide[a] > 0 && wide[b] > 0 ? whole[a * n + b] / (wide[a] * wide[b]) : 0;
        eigen(whole, n, &strengths, &ways);
        std::vector<double> apart(n * n, 0);
        for (size_t j = 0; j < n; ++j)
            for (size_t a = 0; a < n && strengths[j] > 1e-7; ++a)
                for (size_t b = 0; b < n; ++b)
                    apart[a * n + b] += ways[a * n + j] * ways[b * n + j] / strengths[j];
        for (size_t a = 0; a < n; ++a) {
            double found = 0, both = 0;
            for (size_t i = 0; i < count; ++i) {
                double one = 0;
                for (size_t b = 0; b < n; ++b)
                    if (wide[b] > 0)
                        one += apart[a * n + b] * every[i * n + b] / wide[b];
                both += one * one;
                if (asked.trusted[i] > 0 && !asked.lost[i])
                    found += one * one;
            }
            if (both > 0)
                told[a] = found / both;
        }
    }
    for (int k = 0; k < int(own()); ++k) {
        const size_t a = size_t(k);
        const OpenNumber &number = m_numbers[k];
        const double range = number.most - number.least;
        FittedNumber fitted;
        fitted.name = number.name, fitted.was = was[a], fitted.now = values[a];
        double squared = 0;
        for (int c = 0; c < asked.clusters; ++c) {
            double along = 0;
            for (size_t b = 0; b < n; ++b)
                if (size[b] > 0)
                    along += inverse[a * n + b] * scores[size_t(c) * n + b] / size[b];
            squared += along * along;
        }
        for (const auto &[key, side] : sides) {
            double along = 0;
            for (size_t b = 0; b < n; ++b)
                if (size[b] > 0)
                    along += inverse[a * n + b] * side[b] / size[b];
            squared += along * along;
        }
        // Light that comes off other things goes by more than the way a surface faces, so
        // a form that is made up of a brightness hardly to be seen is none: what would
        // come of so much all over, the one way or the other as it does most.
        constexpr double dim = 0.25; // In Shade::unit.
        double lit = 0;
        for (size_t i = count; i < asked.wanted.size(); ++i) {
            if (asked.trusted[i] <= 0)
                continue;
            double along = 0;
            for (size_t b = 0; b < n; ++b)
                if (size[b] > 0)
                    along += inverse[a * n + b] * double(rows[i * n + b]) / size[b];
            lit += std::abs(along) * asked.weight(i, asked.wanted[i]) * dim;
        }
        squared += lit * lit;
        const bool dead = blind[a] || size[a] <= 0 || size[a] * range < 0.5 * std::sqrt(std::max(weights, 1.0)) * 0.2;
        const double error = dead ? range : std::sqrt(std::max(squared, 3 * noise * inverse[a * n + a])) / size[a];
        // Where some of what tells it isn't found, what is may as well be something else's:
        // over many scenes the error grew about so with what was missing.
        fitted.giveOrTake = std::min(2 * error * (1 + 4 * (1 - told[a])), range);
        const double toBound = std::min(values[a] - number.least, number.most - values[a]);
        // What it changes lies farther off, past where it may go.
        const int past = values[a] - number.least < number.most - values[a] ? less[a] : more[a];
        const bool held = toBound < 1e-6 * range && past >= 8 && past * 4 > (more[a] + less[a]) * 3;
        // Where a quarter of its room is left open, the picture hardly tells.
        if (held) {
            fitted.state = FittedNumber::AtBound;
        } else if (fitted.giveOrTake > 0.125 * range) {
            fitted.state = FittedNumber::Unsure;
            // Those it goes together with, along the ways the edges tell least.
            for (size_t j = 0; j < n; ++j)
                if (eigenvalues[j] < 0.03 && std::abs(vectors[a * n + j]) > 0.2)
                    for (size_t b = 0; b < size_t(own()); ++b)
                        if (b != a && std::abs(vectors[b * n + j]) > 0.2 && !fitted.with.contains(m_numbers[qsizetype(b)].name))
                            fitted.with << m_numbers[qsizetype(b)].name;
        } else if (toBound < 1e-6 * range) {
            fitted.state = FittedNumber::AtBound;
        }
        if (m_of[a] == Lights ? !shadowed : all[a] > 0 && withGone[a] > 0.5 * all[a])
            fitted.state = FittedNumber::Unmatched;
        else if (belied && (fitted.state == FittedNumber::Found || fitted.state == FittedNumber::AtBound))
            fitted.state = FittedNumber::Doubtful;
        else if (m_of[a] != Lights && fitted.state != FittedNumber::Unsure && withGone[a] + withHardly[a] > 0.5 * all[a])
            fitted.state = FittedNumber::Doubtful;
        else if (fitted.state == FittedNumber::Found && told[a] < 0.7)
            fitted.state = FittedNumber::Doubtful;
        talk("told: %s %.2f", qPrintable(number.name), told[a]);
        *list << fitted;
    }
}

bool Fitter::eyeAt(const QVector<SceneObject> &objects, const Values &values, size_t v, View *view) const {
    QString error;
    int row = -1;
    if (!m_sights[v].side) {
        if (!m_sights[v].camera(objects, &row, &error))
            return false;
        *view = View::through(PathTrace::Eye::of(objects[row], objects), m_sights[v].picture.size());
        view->name = objects[row].name;
        view->bend = bendOf(values, v);
        return true;
    }
    const Side &side = m_sides[v];
    *view = side.view;
    if (side.right >= 0)
        view->place += view->right * float(values[size_t(side.right)]) + view->up * float(values[size_t(side.up)]);
    if (side.height >= 0)
        view->halfHeight *= std::exp(values[size_t(side.height)]);
    return true;
}

std::array<double, 8> Fitter::eyeOf(const Values &values, size_t v) {
    std::array<double, 8> eye{};
    QVector<SceneObject> objects;
    QString error;
    int row = -1;
    if (apply(values, &objects, &error) && m_sights[v].camera(objects, &row, &error)) {
        const SceneObject &camera = objects[row];
        for (int axis = 0; axis < 3; ++axis)
            eye[size_t(axis)] = camera.position[axis], eye[size_t(axis) + 3] = camera.rotation[axis];
        eye[6] = camera.fieldOfView, eye[7] = camera.parallelHeight;
    }
    return eye;
}

Scene Fitter::without(const Values &values, const QSet<int> &rows) {
    QVector<SceneObject> objects;
    QString error;
    apply(values, &objects, &error);
    for (const int row : rows)
        objects[row].visible = false;
    return Scene(PathTrace::SceneCopy::of(objects, m_scratch.environment()), m_shapes);
}

void Fitter::sort(const Values &start) {
    const RoughBlends coarser(roughest);
    const size_t n = start.size();
    QVector<SceneObject> objects;
    QString why;
    apply(start, &objects, &why);
    m_of.assign(n, Things), m_skins.assign(n, 0), m_changes.assign(n, {});
    const auto changed = [&](size_t k) {
        const OpenNumber &number = m_numbers[qsizetype(k)];
        const double room = (number.most - number.least) * 0.1;
        return start[k] + room > number.most ? start[k] - room : start[k] + room;
    };
    // What another scene differs in. Shapes made anew are never the same data,
    // so one that is told apart by its points.
    struct Differs {
        QSet<int> things;
        bool lights = false, eyes = false, moves = false;
    };
    const auto differs = [&](const QVector<SceneObject> &then) {
        Differs found;
        for (qsizetype row = 0; row < then.size(); ++row) {
            const SceneObject &a = objects[row], &b = then[row];
            const bool still = a.position == b.position && a.rotation == b.rotation && a.scale == b.scale && a.visible == b.visible;
            if (still && a.fieldOfView == b.fieldOfView && a.parallelHeight == b.parallelHeight && (!a.hasMesh() || drawnMesh(a).vertices == drawnMesh(b).vertices))
                continue;
            if (b.hasMesh())
                found.things.insert(int(row)), found.moves |= !still;
            else
                (b.isCamera() ? found.eyes : found.lights) = true;
        }
        return found;
    };
    // The numbers of a blend's parts, all of one blend changed together: where
    // nothing else goes by its skin, each of them changes that and no more, and
    // needn't be tried.
    const QJsonArray ops = m_open.with(ownOf(start));
    QMap<QString, QVector<size_t>> blends;
    for (size_t k = 0; k < n; ++k)
        if (const QJsonObject op = ops.at(m_numbers[qsizetype(k)].op).toObject(); m_numbers[qsizetype(k)].op >= 0 && op.value("op").toString() == "blend" && op.contains("part"))
            blends[op.value("object").toVariant().toString()] << k;
    std::vector<char> known(n, 0);
    for (const QVector<size_t> &those : std::as_const(blends)) {
        Values other = start;
        for (const size_t k : those)
            other[k] = changed(k);
        QVector<SceneObject> then;
        if (!apply(other, &then, &why) || then.size() != objects.size())
            continue;
        const Differs all = differs(then);
        if (all.things.size() != 1 || all.moves || all.eyes || all.lights)
            continue;
        const SceneObject &object = then[*all.things.cbegin()];
        if (!object.mesh.blend || !object.modifiers.isEmpty())
            continue;
        for (const size_t k : those)
            known[k] = 1, m_skins[k] = 1, m_changes[k] = all.things;
    }
    for (size_t k = 0; k < n; ++k) {
        const OpenNumber &number = m_numbers[qsizetype(k)];
        if (number.op < 0)
            m_of[k] = std::any_of(m_sides.cbegin(), m_sides.cend(), [&](const Side &side) { return side.lens == int(k); }) ? Lens : Eyes;
        if (known[k] || number.op < 0)
            continue;
        Values other = start;
        other[k] = changed(k);
        QVector<SceneObject> then;
        if (!apply(other, &then, &why) || then.size() != objects.size())
            continue;
        const Differs found = differs(then);
        m_changes[k] = found.things;
        m_of[k] = !found.things.isEmpty() ? Things : found.eyes ? Eyes : found.lights ? Lights : Things;
    }
    for (const QSet<int> &rows : m_changes)
        m_changing += rows;
    sortSkins(start);
}

void Fitter::sortSkins(const Values &start) {
    const RoughBlends none(0);
    const size_t n = start.size();
    m_does.assign(n, {});
    QMap<int, QVector<size_t>> blends;
    for (size_t k = 0; k < n; ++k)
        if (m_skins[k] && m_changes[k].size() == 1)
            blends[*m_changes[k].cbegin()] << k;
    for (auto it = blends.cbegin(); it != blends.cend(); ++it) {
        QString shape;
        const auto numbersAt = [&](const Values &values) {
            std::vector<double> numbers;
            QVector<SceneObject> objects;
            QString why;
            if (!apply(values, &objects, &why) || it.key() >= objects.size() || !objects[it.key()].mesh.blend)
                return numbers;
            Blend blend = *objects[it.key()].mesh.blend;
            if (const QString is = blendShape(blend); shape.isNull())
                shape = is;
            else if (is != shape)
                return numbers;
            for (const double *one : blendNumbers(&blend))
                numbers.push_back(*one);
            return numbers;
        };
        const auto stepOf = [&](size_t k) {
            const OpenNumber &number = m_numbers[qsizetype(k)];
            const double step = (number.most - number.least) / 16;
            return start[k] + step > number.most ? -step : step;
        };
        const std::vector<double> from = numbersAt(start);
        std::vector<double> expected = from;
        std::vector<std::vector<std::pair<int, double>>> does;
        Values all = start;
        bool known = !from.empty();
        for (const size_t k : it.value()) {
            Values other = start;
            other[k] += stepOf(k), all[k] += stepOf(k) / 2;
            const std::vector<double> there = known ? numbersAt(other) : std::vector<double>();
            known = known && there.size() == from.size();
            does.emplace_back();
            for (size_t i = 0; known && i < from.size(); ++i)
                if (there[i] != from[i]) {
                    does.back().emplace_back(int(i), (there[i] - from[i]) / (other[k] - start[k]));
                    expected[i] += does.back().back().second * (all[k] - start[k]);
                }
        }
        // All of them changed at once say whether it goes evenly with each.
        const std::vector<double> together = known ? numbersAt(all) : std::vector<double>();
        known = known && together.size() == from.size();
        for (size_t i = 0; known && i < from.size(); ++i)
            known = std::abs(together[i] - expected[i]) <= 1e-9 * std::max(1.0, std::abs(expected[i]));
        for (qsizetype i = 0; known && i < it.value().size(); ++i)
            m_does[it.value()[i]] = does[size_t(i)];
    }
}

bool Fitter::apply(const Values &values, QVector<SceneObject> *objects, QString *error) {
    m_scratch.startFrom(m_base);
    QJsonArray results;
    int failedAt = -1;
    if (!applyOps(m_scratch, m_open.with(ownOf(values)), &results, error, &failedAt))
        return false;
    *objects = m_scratch.shownAt(m_frame);
    return true;
}

} // namespace Match
