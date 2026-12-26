#include "matchfitter.h"

#include <QElapsedTimer>
#include <QFileInfo>
#include <QHash>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>

#include "parallel.h"
#include "picking.h"
#include "sceneops.h"
#include "sceneopsparts.h"

// The scene in one set of numbers, and the steps from there to a better one
// (see matchfitter.h).

namespace Match {
namespace {
constexpr double lost = 0.02; // What losing an edge costs, beside what it cost before.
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
        if (sight.side) {
            side.view = view;
            const double tall = 2 * view.halfHeight;
            const auto add = [&](const char *what, double least, double most) {
                m_numbers << OpenNumber{sight.file + ' ' + what, -1, least, most, 0};
                start->push_back(0);
                return int(m_numbers.size()) - 1;
            };
            if (!sight.middle)
                side.right = add("right", -tall / 3, tall / 3), side.up = add("up", -tall / 3, tall / 3);
            if (sight.height <= 0)
                side.height = add("height", -0.5, 0.5);
        }
        m_sides.push_back(side);
    }
    m_steps.assign(size_t(m_numbers.size()), 0);
    sort(*start, objects);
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
    Part part = everything();
    for (size_t k = 0; k < m_of.size(); ++k)
        part.open[k] = those.contains(m_of[k]);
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

double Fitter::pinsOff(const Values &values) {
    const std::vector<double> off = pins(values);
    std::vector<double> each;
    for (size_t i = 0; i < off.size(); i += 2)
        each.push_back(std::hypot(off[i], off[i + 1]));
    return middleOf(each);
}

Try Fitter::attempt(const Values &values) {
    Try made;
    QVector<SceneObject> objects;
    QString error;
    if (!apply(values, &objects, &error))
        return made;
    made.scene = std::make_shared<const Scene>(PathTrace::SceneCopy::of(objects, m_scratch.environment()), m_shapes);
    for (size_t v = 0; v < m_sights.size(); ++v) {
        View view;
        if (!eyeAt(objects, values, v, &view))
            return made;
        made.views.push_back(view);
    }
    made.good = true;
    return made;
}

Asked Fitter::ask(const Try &now, double reach, int coarsest, const Part &part) {
    Asked asked;
    for (size_t v = 0; v < m_sights.size(); ++v) {
        const View &view = now.views[v];
        const Picture &picture = m_sights[v].picture;
        const int grid = std::max(1, view.size.width() / (reach > 0 || coarsest > 1 ? 420 : 640));
        const int each = std::clamp(int(9000 / (std::max<qsizetype>(m_named.size(), 1) * qsizetype(m_sights.size()))), 40, 200);
        const Scene::Seen seen = now.scene->look(view, int(v), grid, each);
        QMap<QPair<int, bool>, QVector<int>> groups;
        QVector<int> every;
        for (int i = 0; i < int(seen.edges.size()); ++i) {
            const bool shadow = seen.edges[i].kind == Edge::Shadow;
            if ((shadow ? !part.shadows : !part.outlines) || part.without.contains(seen.edges[i].owner))
                continue;
            groups[{seen.edges[i].owner, shadow}] << i;
            every << i;
        }
        std::vector<Pull> pulls(size_t(seen.edges.size()));
        ObjectMatch all;
        if (reach > 0) {
            std::vector<Pull> ignored(pulls.size());
            place(picture, seen.edges, every, reach, &all, &ignored, nullptr, coarsest);
        }
        const QList<QVector<int>> lists = groups.values();
        std::vector<ObjectMatch> matches(size_t(lists.size()));
        std::atomic<int> next{0};
        inRuns(mostRuns(), 1, [&](qsizetype, qsizetype, int) {
            for (int k = next++; k < lists.size(); k = next++) {
                std::vector<Pull> found(pulls.size());
                place(picture, seen.edges, lists[k], reach, &matches[size_t(k)], &found, reach > 0 ? &all.laid : nullptr, coarsest);
                for (const int i : lists[k])
                    pulls[size_t(i)] = found[size_t(i)];
            }
        });
        std::vector<double> everyOff;
        const size_t first = asked.scale.size();
        for (int k = 0; k < lists.size(); ++k) {
            const ObjectMatch &match = matches[size_t(k)];
            double trust = lists[k].size() < 4 ? 0 : match.edges && match.verdict != ObjectMatch::Little
                                     ? std::clamp((match.found - match.byChance) / std::max(0.2, 1 - match.byChance) * 1.3, 0.03, 1.0) : 0.1;
            if (groups.keys()[k].second && !part.farShadows) {
                double chance = 0;
                const double share = shareFound(picture, seen.edges, lists[k], Laid{}, 4, &chance);
                trust *= isFound(share, chance) ? 0.5 : 0;
            }
            std::vector<double> off;
            for (const int i : lists[k])
                if (pulls[size_t(i)].found)
                    off.push_back(std::abs(pulls[size_t(i)].at));
            // One that is far off as a whole counts as a whole.
            const double scale = std::max(1.0, 2 * middleOf(off, 0.6));
            everyOff.insert(everyOff.end(), off.begin(), off.end());
            QHash<QPair<int, int>, int> squares;
            for (const int i : lists[k]) {
                const Edge &edge = seen.edges[i];
                const auto square = qMakePair(int(edge.x / 40), int(edge.y / 40));
                if (!squares.contains(square))
                    squares.insert(square, asked.clusters++);
                asked.edges << edge;
                asked.wanted.push_back(pulls[size_t(i)].at);
                asked.trusted.push_back(pulls[size_t(i)].found ? trust : 0);
                asked.cluster.push_back(squares.value(square));
                asked.scale.push_back(scale);
            }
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
    return asked;
}

std::vector<float> Fitter::slopes(const Values &values, const Asked &asked, bool bothWays, const Part &part) {
    const size_t count = size_t(asked.edges.size()), n = values.size();
    std::vector<float> rows(count * n, 0);
    const double wish = std::clamp(asked.typical / 3, 1.0, 5.0);
    std::vector<char> done(n, 0);
    for (size_t k = 0; k < n; ++k)
        done[k] = !part.open[k];
    for (int round = 0; round < 5; ++round) {
        struct Side {
            size_t number;
            double step;
            Try made;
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
                Try made = attempt(other);
                if (!made.good)
                    continue;
                sides.push_back({k, to - values[k], std::move(made)});
                if (!bothWays)
                    break;
            }
        }
        if (sides.empty())
            break;
        std::vector<float> moved(sides.size() * count, NAN);
        const double step = std::max(0.5, wish / 3);
        std::atomic<size_t> next{0};
        constexpr size_t atOnce = 64;
        inRuns(mostRuns(), 1, [&](qsizetype, qsizetype, int) {
            for (size_t job = next++; job * atOnce < moved.size(); job = next++)
                for (size_t j = job * atOnce; j < std::min(moved.size(), (job + 1) * atOnce); ++j) {
                    const size_t i = j % count;
                    if (asked.trusted[i] <= 0)
                        continue;
                    const Side &side = sides[j / count];
                    double at;
                    if (side.made.scene->follow(side.made.views[size_t(asked.edges[qsizetype(i)].view)], asked.edges[qsizetype(i)], 0, step, 8, &at))
                        moved[j] = float(at);
                }
        });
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
                    rows[i * n + k] = float((highAt - lowAt) / (high - low));
            }
            m_steps[k] = next;
        }
    }
    return rows;
}

std::vector<double> Fitter::follow(const Try &made, const Asked &asked, const std::vector<double> &expected, double step) const {
    std::vector<double> at(size_t(asked.edges.size()), NAN);
    inRuns(qsizetype(at.size()), 32, [&](qsizetype from, qsizetype to, int) {
        for (qsizetype i = from; i < to; ++i)
            if (double found; asked.trusted[size_t(i)] > 0
                && made.scene->follow(made.views[size_t(asked.edges[i].view)], asked.edges[i], expected[size_t(i)], step, 10, &found))
                at[size_t(i)] = found;
    });
    return at;
}

bool Fitter::improve(Values *values, const Asked &asked, const std::vector<float> &rows, double *moved) {
    const size_t count = size_t(asked.edges.size()), n = values->size();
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
        std::vector<double> expected(count, 0), far;
        for (size_t i = 0; i < count; ++i) {
            for (size_t a = 0; a < n; ++a)
                expected[i] += rows[i * n + a] * step[a];
            if (asked.trusted[i] > 0)
                far.push_back(std::abs(expected[i]));
        }
        const double shift = middleOf(far, 0.95);
        if (shift > most) {
            for (double &one : step)
                one *= most / shift;
            for (double &one : expected)
                one *= most / shift;
        }
        Values to = *values;
        for (size_t a = 0; a < n; ++a)
            to[a] += step[a];
        const Try made = attempt(to);
        if (!made.good)
            continue;
        const std::vector<double> at = follow(made, asked, expected, std::max(0.5, asked.typical / 6));
        // One that is lost, as where a thing changes its form, is taken to
        // be as far off as it was; but a step that loses most is no step.
        double after = 0;
        int used = 0, gone = 0;
        for (size_t i = 0; i < count; ++i)
            if (asked.trusted[i] > 0) {
                const bool away = std::isnan(at[i]);
                after += away ? asked.cost(i, asked.wanted[i]) + lost * asked.trusted[i] : asked.cost(i, asked.wanted[i] - at[i]);
                ++used, gone += away;
            }
        if (gone > used * 2 / 5)
            continue;
        if (after < before) {
            *values = to;
            *moved = std::min(shift, most);
            return true;
        }
    }
    return false;
}

int Fitter::settle(Values *values, const Part &part, double enough, double reach) {
    for (const Sight &sight : m_sights)
        reach = std::min(reach, std::min(sight.picture.size().width(), sight.picture.size().height()) / 5.0);
    const double farthest = reach;
    int round = 0, still = 0, settled = 0, coarsest = 8;
    bool fine = false;
    for (; round < 40; ++round) {
        const Try now = attempt(*values);
        if (!now.good)
            break;
        const Asked asked = ask(now, reach, coarsest, part);
        const std::vector<float> rows = slopes(*values, asked, fine, part);
        double moved = 0;
        const bool better = improve(values, asked, rows, &moved);
        talk("round %d reach %.0f coarsest %d edges %d typical %.2f far %.2f moved %.3f %s", round, reach, coarsest, int(asked.edges.size()), asked.typical,
                    asked.far, moved, better ? "" : "no better");
        if (fine) {
            still = better && moved > enough ? 0 : still + 1;
            if (still >= (enough > 0.1 ? 1 : 2) || ++settled >= 12)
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
    return round;
}

double Fitter::roughly(const Values &values, const Part &part) {
    const Try now = attempt(values);
    if (!now.good)
        return 1e9;
    double sum = 0;
    int count = 0;
    for (size_t v = 0; v < m_sights.size(); ++v) {
        const View &view = now.views[v];
        const Picture &picture = m_sights[v].picture;
        const int grid = std::max(1, view.size.width() / 240);
        const Scene::Seen seen = now.scene->look(view, int(v), grid, 60, false);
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
        const Scene::Seen seen = now.scene->look(now.views[v], int(v), std::max(1, now.views[v].size.width() / 640), 80, part.shadows);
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

QVector<ViewMatch> Fitter::compareAll(const Values &values) {
    QVector<ViewMatch> matches;
    const Try now = attempt(values);
    for (size_t v = 0; now.good && v < m_sights.size(); ++v) {
        matches << compare(*now.scene, now.views[v], m_sights[v].picture, m_named);
        matches.last().picture = m_sights[v].file;
    }
    return matches;
}

void Fitter::judge(const Values &values, const Values &was, const QVector<ViewMatch> &after, QVector<FittedNumber> *list) {
    const size_t n = values.size();
    const Try now = attempt(values);
    const Asked asked = ask(now, 0, 1, everything());
    const std::vector<float> rows = slopes(values, asked, true, everything());
    const size_t count = size_t(asked.edges.size());
    std::vector<double> normal(n * n, 0), scores(size_t(asked.clusters) * n, 0);
    double squares = 0, weights = 0;
    // A side of a thing can lie a little off all along it, as light and
    // blur have it, which its edges agree about and so don't tell.
    constexpr double aside = 0.25; // Pixels.
    std::map<std::array<int, 4>, std::vector<double>> sides;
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
    for (size_t i = 0; i < count; ++i) {
        const float *row = &rows[i * n];
        for (size_t a = 0; a < n; ++a) {
            all[a] += std::abs(row[a]);
            if (gone.contains(asked.edges[qsizetype(i)].owner))
                withGone[a] += std::abs(row[a]);
            if (hardly.contains(asked.edges[qsizetype(i)].owner))
                withHardly[a] += std::abs(row[a]);
        }
        if (asked.trusted[i] <= 0)
            continue;
        const double weight = asked.weight(i, asked.wanted[i]);
        squares += weight * asked.wanted[i] * asked.wanted[i], weights += weight;
        const Edge &edge = asked.edges[qsizetype(i)];
        std::vector<double> &side = sides[{edge.view, edge.owner, int(edge.kind), int(std::floor((std::atan2(edge.ny, edge.nx) / M_PI + 1) * 4 + 0.5)) % 8}];
        side.resize(n, 0);
        for (size_t a = 0; a < n; ++a) {
            side[a] += weight * row[a] * aside;
            scores[size_t(asked.cluster[i]) * n + a] += weight * row[a] * asked.wanted[i];
            for (size_t b = 0; b < n; ++b)
                normal[a * n + b] += weight * row[a] * row[b];
        }
    }
    const double noise = weights > 0 ? squares / weights + 0.01 : 1; // A tenth of a pixel at the least.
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
        const bool dead = blind[a] || size[a] <= 0 || size[a] * range < 0.5 * std::sqrt(std::max(weights, 1.0)) * 0.2;
        const double error = dead ? range : std::sqrt(std::max(squared, 3 * noise * inverse[a * n + a])) / size[a];
        fitted.giveOrTake = std::min(2 * error, range);
        const double toBound = std::min(values[a] - number.least, number.most - values[a]);
        // Where a quarter of its room is left open, the picture hardly tells.
        if (fitted.giveOrTake > 0.125 * range) {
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
        else if (m_of[a] != Lights && fitted.state != FittedNumber::Unsure && withGone[a] + withHardly[a] > 0.5 * all[a])
            fitted.state = FittedNumber::Doubtful;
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

std::array<double, 7> Fitter::eyeOf(const Values &values, size_t v) {
    std::array<double, 7> eye{};
    QVector<SceneObject> objects;
    QString error;
    int row = -1;
    if (apply(values, &objects, &error) && m_sights[v].camera(objects, &row, &error)) {
        const SceneObject &camera = objects[row];
        for (int axis = 0; axis < 3; ++axis)
            eye[size_t(axis)] = camera.position[axis], eye[size_t(axis) + 3] = camera.rotation[axis];
        eye[6] = camera.fieldOfView;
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

void Fitter::sort(const Values &start, const QVector<SceneObject> &objects) {
    for (size_t k = 0; k < start.size(); ++k) {
        const OpenNumber &number = m_numbers[qsizetype(k)];
        Of of = number.op < 0 ? Eyes : Things;
        QSet<int> moved;
        Values other = start;
        const double room = (number.most - number.least) * 0.1;
        other[k] += other[k] + room > number.most ? -room : room;
        QVector<SceneObject> then;
        QString error;
        if (number.op >= 0 && apply(other, &then, &error) && then.size() == objects.size()) {
            bool things = false, lights = false, eyes = false;
            for (qsizetype row = 0; row < then.size(); ++row) {
                const SceneObject &a = objects[row], &b = then[row];
                // Shapes made anew are never the same data, so one that is told apart by its points.
                const bool same = a.position == b.position && a.rotation == b.rotation && a.scale == b.scale && a.fieldOfView == b.fieldOfView && a.visible == b.visible
                               && (!a.hasMesh() || drawnMesh(a).vertices == drawnMesh(b).vertices);
                if (same)
                    continue;
                if (b.hasMesh())
                    things = true, moved.insert(int(row));
                else
                    (b.isCamera() ? eyes : lights) = true;
            }
            of = things ? Things : eyes ? Eyes : lights ? Lights : Things;
        }
        m_of.push_back(of);
        m_changing += moved;
        m_changes.push_back(moved);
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
