#include "matchfitter.h"

#include <algorithm>
#include <atomic>
#include <cmath>

#include "blend.h"
#include "parallel.h"
#include "sceneops.h"

// Where to begin a fit from (see matchfitter.h): the steps downhill only find
// the bottom nearest to them, so when that isn't the place, others are looked for.

namespace Match {

// Where the eye of one picture may be, when it is far off: by what doesn't
// move in the scene.
//
// A crowded picture has edges everywhere, so from far they tell little. But
// each side of each thing has about one colour all over, the more so seen
// coarsely, and only from the right place do the scene's sides part the picture
// into such: some thousands of eyes from all over what the numbers may be are
// tried by that, or, where there are pins, some hundreds near where they lead.
// Then the edges say more: they are points of space, and where those come in
// the picture for another eye takes no rays, so the best go downhill by them.
// Of the best few of those it is the scene itself that decides.
class EyeSearch {
public:
    EyeSearch(Fitter &fitter, const Values &values, const Part &part, size_t v)
        : m_fitter(fitter), m_values(values), m_part(part), m_view(v), m_picture(fitter.m_sights[v].picture), m_size(m_picture.size()) {}

    bool find(Values *values) {
        const Try now = m_fitter.attempt(m_values);
        if (!now.good || m_fitter.m_sights[m_view].side || !takeNumbers() || !takeEdges(now))
            return false;
        std::vector<Found> found = m_fitter.isPinned(m_view) ? byPins() : bySides();
        found.push_back({0, std::vector<double>(m_own.size(), 0)}); // And from where it is.
        each(found, [&](Found &one) {
            downhill(&one.shift);
            one.cost = -onIt(viewOf(one.shift));
        });
        std::stable_sort(found.begin(), found.end(), cheaper);

        const auto merit = [&](const Fitter::Share &share, const Values &those) {
            // Of two that lie as well on the picture, the one nearer to the pins.
            return share.more() - (m_fitter.isPinned(m_view) ? 4 * m_fitter.pinsOff(those) / m_size.width() : 0);
        };
        double most = merit(m_fitter.finely(m_values, m_part), m_values);
        talk("search: as given %.3f, by edges alone %.3f", most, onIt(viewOf(std::vector<double>(m_own.size(), 0))));
        bool moved = false;
        const std::vector<Values> best = apart(found, 8);
        // The things need the most of the work: what nothing found with a third of it, more
        // of the same hardly will.
        for (size_t k = 0; k < best.size() && !m_fitter.spent(0.35); ++k) {
            Values other = best[k];
            m_fitter.settle(&other, m_part, 0.5, 60);
            const Fitter::Share here = m_fitter.finely(other, m_part);
            talk("search: %.3f of %.3f in the scene, pins %.0f", here.on, here.byChance, m_fitter.pinsOff(other));
            if (merit(here, other) > most)
                most = merit(here, other), *values = other, moved = true;
            if (here.good() && here.more() > (m_fitter.isPinned(m_view) && k < 3 ? 0.75 : 0.5) && !m_fitter.isBelied(other))
                break;
        }
        return moved;
    }

private:
    struct Found {
        double cost = 1e9;
        std::vector<double> shift; // Of each of its numbers, from what it was.
    };
    static bool cheaper(const Found &a, const Found &b) { return a.cost < b.cost; }

    // Each on whichever thread is free, into its own place.
    template <typename Work>
    static void each(std::vector<Found> &list, const Work &work) {
        std::atomic<size_t> next{0};
        inRuns(mostRuns(), 1, [&](qsizetype, qsizetype, int) {
            for (size_t i = next++; i < list.size(); i = next++)
                work(list[i]);
        });
    }

    // The numbers of this eye, and what each does to it. False when there are
    // none, or when they don't go straight into the camera, as those of a
    // lookAt or a formula don't.
    bool takeNumbers() {
        m_base = m_fitter.eyeOf(m_values, m_view);
        for (size_t k = 0; k < m_values.size(); ++k) {
            if (m_fitter.m_of[k] != Fitter::Eyes)
                continue;
            const OpenNumber &number = m_fitter.m_numbers[qsizetype(k)];
            Values other = m_values;
            const double range = number.most - number.least, room = range * 0.2;
            other[k] += other[k] + room > number.most ? -room : room;
            std::array<double, 8> to = m_fitter.eyeOf(other, m_view);
            double size = 0;
            for (size_t c = 0; c < 8; ++c)
                to[c] = (to[c] - m_base[c]) / (other[k] - m_values[k]), size += std::abs(to[c]);
            if (size > 0) {
                m_own.push_back(k), m_does.push_back(to);
                m_low.push_back(number.least - m_values[k]), m_high.push_back(number.most - m_values[k]), m_unit.push_back(range / 400);
            }
        }
        const size_t n = m_own.size();
        if (n == 0 || n > 7)
            return false;
        Values other = m_values;
        std::vector<double> shift(n);
        for (size_t a = 0; a < n; ++a) {
            shift[a] = m_low[a] + (m_high[a] - m_low[a]) * halton(5, 2 + int(a) * 2 + 1);
            other[m_own[a]] += shift[a];
        }
        const std::array<double, 8> told = eyeFrom(shift), is = m_fitter.eyeOf(other, m_view);
        for (size_t c = 0; c < 8; ++c)
            if (std::abs(told[c] - is[c]) > 1e-3 * (1 + std::abs(is[c])))
                return false;
        return true;
    }

    // The edges of what stays put, as points of space that know which way they run.
    bool takeEdges(const Try &now) {
        const Scene::Seen seen = now.scene->look(now.views[m_view], int(m_view), now.views[m_view].every(640), 150, m_part.shadows);
        QHash<int, int> count;
        for (const Edge &edge : seen.edges)
            if (edge.owner >= 0 && !m_part.without.contains(edge.owner) && dot(edge.along, edge.along) > 0)
                m_edges << edge, ++count[edge.owner];
        // Longer edges are more to go by, but no thing drowns the others.
        for (const Edge &edge : std::as_const(m_edges))
            m_share.push_back(1 / std::sqrt(double(count.value(edge.owner)))), m_shares += m_share.back();
        return m_edges.size() >= 20;
    }

    std::array<double, 8> eyeFrom(const std::vector<double> &shift) const {
        std::array<double, 8> eye = m_base;
        for (size_t a = 0; a < shift.size(); ++a)
            for (size_t c = 0; c < 8; ++c)
                eye[c] += m_does[a][c] * shift[a];
        return eye;
    }

    View viewOf(const std::vector<double> &shift) const {
        const std::array<double, 8> e = eyeFrom(shift);
        PathTrace::Eye eye;
        eye.position = QVector3D(float(e[0]), float(e[1]), float(e[2]));
        eye.rotation = QQuaternion::fromEulerAngles(float(e[3]), float(e[4]), float(e[5]));
        eye.fieldOfView = float(std::clamp(e[6], 1.0, 170.0));
        eye.parallelHeight = m_base[7] > 0 ? parallelHeightFrom(std::max(e[7], minParallelHeight)) : 0;
        return View::through(eye, m_size);
    }

    std::vector<double> held(std::vector<double> shift) const {
        for (size_t a = 0; a < shift.size(); ++a)
            shift[a] = std::clamp(shift[a], m_low[a], m_high[a]);
        return shift;
    }

    // Where an edge is for another eye, and the way across it. False when it is
    // out of the picture.
    bool place(const View &view, const Edge &edge, double *x, double *y, double *nx, double *ny) const {
        double toX, toY;
        if (!view.project(edge.point, x, y) || *x < 0 || *y < 0 || *x >= m_size.width() || *y >= m_size.height() || !view.project(edge.point + edge.along, &toX, &toY))
            return false;
        const double dx = toX - *x, dy = toY - *y, run = std::hypot(dx, dy);
        if (run < 1e-6)
            return false;
        *nx = -dy / run, *ny = dx / run;
        return true;
    }
    const Relief &reliefFor(const Edge &edge) const { return m_picture.outline && edge.kind == Edge::Outline && edge.on < 0 ? *m_picture.outline : *m_picture.colours; }

    // How far each edge is off, as a share of `most` pixels, and all of them together.
    double measure(const View &view, int scale, float most, std::vector<double> *off) const {
        double sum = 0;
        for (size_t i = 0; i < off->size(); ++i) {
            const Edge &edge = m_edges[qsizetype(i)];
            double x, y, nx, ny;
            (*off)[i] = place(view, edge, &x, &y, &nx, &ny) ? double(reliefFor(edge).away(scale, x, y, nx, ny, most)) / most : 1;
            sum += m_share[i] * (*off)[i] * (*off)[i];
        }
        return sum / m_shares;
    }

    // How many of them lie on the picture's to a few pixels, more than do a
    // little to the side: in a crowded picture only that tells an eye that is
    // right from one that is near in a way.
    double onIt(const View &view) const {
        constexpr float close = 3;
        double on = 0;
        for (qsizetype i = 0; i < m_edges.size(); ++i) {
            double x, y, nx, ny;
            if (!place(view, m_edges[i], &x, &y, &nx, &ny))
                continue;
            const Relief &relief = reliefFor(m_edges[i]);
            const auto near = [&](double aside) { return relief.away(2, x + nx * aside, y + ny * aside, nx, ny, close) < close ? 1.0 : 0.0; };
            on += m_share[size_t(i)] * (near(0) - (near(-19) + near(-11) + near(11) + near(19)) / 4);
        }
        return on / m_shares;
    }

    // From there to the best by the edges alone, seen small at first.
    void downhill(std::vector<double> *shift) const {
        const size_t n = m_own.size();
        std::vector<double> off(size_t(m_edges.size())), other(off.size()), rows(off.size() * n);
        const double wide = m_size.width();
        for (const auto &[scale, share] : {std::pair{8, 8}, std::pair{4, 24}, std::pair{2, 80}}) {
            const float most = float(wide / share);
            double cost = measure(viewOf(*shift), scale, most, &off), damping = 0.1;
            for (int round = 0; round < 8; ++round) {
                for (size_t a = 0; a < n; ++a) {
                    std::vector<double> near = *shift;
                    const double step = m_unit[a] * scale / 2 * (near[a] + m_unit[a] * scale / 2 > m_high[a] ? -1 : 1);
                    near[a] += step;
                    measure(viewOf(near), scale, most, &other);
                    for (size_t k = 0; k < off.size(); ++k)
                        rows[k * n + a] = off[k] < 1 && other[k] < 1 ? (other[k] - off[k]) / step * m_unit[a] : 0;
                }
                std::vector<double> normal(n * n, 0), against(n, 0), to;
                for (size_t k = 0; k < off.size(); ++k)
                    for (size_t a = 0; a < n; ++a) {
                        against[a] -= m_share[k] * rows[k * n + a] * off[k];
                        for (size_t b = 0; b < n; ++b)
                            normal[a * n + b] += m_share[k] * rows[k * n + a] * rows[k * n + b];
                    }
                bool better = false;
                for (int tries = 0; tries < 3 && !better; ++tries) {
                    std::vector<double> matrix = normal;
                    for (size_t a = 0; a < n; ++a)
                        matrix[a * n + a] = matrix[a * n + a] * (1 + damping) + 1e-9;
                    if (!solve(matrix, against, n, &to))
                        break;
                    std::vector<double> trial = *shift;
                    for (size_t a = 0; a < n; ++a)
                        trial[a] += to[a] * m_unit[a];
                    trial = held(trial);
                    if (const double here = measure(viewOf(trial), scale, most, &other); here < cost) {
                        better = here < cost * 0.999;
                        cost = here, *shift = trial, off = other, damping = std::max(damping / 5, 1e-3);
                        if (!better)
                            break;
                    } else {
                        damping *= 8;
                    }
                }
                if (!better)
                    break;
            }
        }
    }

    // The eyes from which the sides of what stays put tell the most of the
    // picture's colours.
    std::vector<Found> bySides() {
        const Scene still = m_fitter.without(m_values, m_part.without);
        constexpr int across = 48;
        const int down = std::max(8, across * m_size.height() / m_size.width());
        const std::vector<float> patches = m_picture.patches(across, down);
        double mean[3] = {}, all = 0;
        for (size_t i = 0; i < patches.size(); ++i)
            mean[i % 3] += patches[i] * 3 / double(patches.size());
        for (size_t i = 0; i < patches.size(); ++i)
            all += std::pow(patches[i] - mean[i % 3], 2);
        // What they leave untold: the scatter within each side, as a share of
        // all of it.
        const auto untold = [&](const View &view) {
            struct Side {
                int key;
                double count = 0, sum[3] = {}, squares = 0;
            };
            std::vector<Side> sides;
            size_t last = 0;
            for (int y = 0; y < down; ++y)
                for (int x = 0; x < across; ++x) {
                    const Hit hit = still.hit(view, (x + 0.5) * m_size.width() / across, (y + 0.5) * m_size.height() / down);
                    int key = -1;
                    if (!hit.nothing()) {
                        const float n[3] = {hit.smooth.x, hit.smooth.y, hit.smooth.z};
                        int axis = std::abs(n[0]) > std::abs(n[1]) ? 0 : 1;
                        axis = std::abs(n[2]) >= std::abs(n[axis]) ? 2 : axis;
                        key = hit.row * 6 + axis * 2 + (n[axis] < 0);
                    }
                    if (last >= sides.size() || sides[last].key != key) {
                        for (last = 0; last < sides.size() && sides[last].key != key; ++last)
                            ;
                        if (last == sides.size())
                            sides.push_back({key});
                    }
                    const float *patch = &patches[size_t(y * across + x) * 3];
                    Side &side = sides[last];
                    ++side.count;
                    for (int c = 0; c < 3; ++c)
                        side.sum[c] += patch[c], side.squares += double(patch[c]) * patch[c];
                }
            double left = 0;
            for (const Side &side : sides)
                left += side.squares - (side.sum[0] * side.sum[0] + side.sum[1] * side.sum[1] + side.sum[2] * side.sum[2]) / side.count;
            // Each side more parts any picture a little better.
            return left / std::max(all, 1e-9) + 0.004 * double(sides.size());
        };

        const size_t n = m_own.size();
        static const int primes[] = {2, 3, 5, 7, 11, 13, 17};
        std::vector<Found> guessed(4000);
        for (size_t i = 0; i < guessed.size(); ++i) {
            // Half of them near what was given, as that was somebody's guess.
            const double room = i == 0 ? 0 : i % 2 ? 1 : 0.4;
            for (size_t a = 0; a < n; ++a)
                guessed[i].shift.push_back(room * (m_low[a] + (m_high[a] - m_low[a]) * halton(int(i) + 20, primes[a])));
        }
        each(guessed, [&](Found &one) { one.cost = untold(viewOf(one.shift)); });
        std::stable_sort(guessed.begin(), guessed.end(), cheaper);
        guessed.resize(48);
        const double first = guessed[0].cost;
        // Downhill by a simplex, after Nelder and Mead, as a count of patches
        // has no slope.
        each(guessed, [&](Found &one) {
            const auto priced = [&](const std::vector<double> &shift) {
                Found found{0, held(shift)};
                found.cost = untold(viewOf(found.shift));
                return found;
            };
            std::vector<Found> corners{one};
            for (size_t a = 0; a < n; ++a) {
                std::vector<double> shift = one.shift;
                shift[a] += m_unit[a] * 30 * (shift[a] + m_unit[a] * 30 > m_high[a] ? -1 : 1);
                corners.push_back(priced(shift));
            }
            for (int round = 0; round < 160; ++round) {
                std::stable_sort(corners.begin(), corners.end(), cheaper);
                std::vector<double> middle(n, 0);
                for (size_t k = 0; k < n; ++k)
                    for (size_t a = 0; a < n; ++a)
                        middle[a] += corners[k].shift[a] / double(n);
                const auto toward = [&](double by) {
                    std::vector<double> shift(n);
                    for (size_t a = 0; a < n; ++a)
                        shift[a] = middle[a] + by * (corners[n].shift[a] - middle[a]);
                    return priced(shift);
                };
                Found other = toward(-1);
                if (other.cost < corners[0].cost) {
                    if (Found farther = toward(-2); farther.cost < other.cost)
                        other = std::move(farther);
                } else if (other.cost >= corners[n - 1].cost) {
                    other = toward(other.cost < corners[n].cost ? -0.5 : 0.5);
                    if (other.cost >= corners[n].cost) {
                        for (size_t k = 1; k <= n; ++k) {
                            std::vector<double> shift = corners[k].shift;
                            for (size_t a = 0; a < n; ++a)
                                shift[a] = (shift[a] + corners[0].shift[a]) / 2;
                            corners[k] = priced(shift);
                        }
                        continue;
                    }
                }
                corners[n] = std::move(other);
            }
            one = *std::min_element(corners.begin(), corners.end(), cheaper);
        });
        talk("sides leave %.3f of it untold, then %.3f", first, std::min_element(guessed.begin(), guessed.end(), cheaper)->cost);
        return guessed;
    }

    // The eyes the pins would lead to with each of them seen a little
    // elsewhere, as people point roughly.
    std::vector<Found> byPins() {
        QVector<SceneObject> objects;
        QString error;
        m_fitter.apply(m_values, &objects, &error);
        struct Seen {
            V3 point;
            double x, y;
        };
        std::vector<Seen> places;
        for (qsizetype i = 0; i < m_fitter.m_pinned.size(); ++i)
            if (V3 point; size_t(m_fitter.m_pinned[i]) == m_view && Fitter::pinnedPoint(objects, m_fitter.m_open.pins()[i], &point))
                places.push_back({point, m_fitter.m_open.pins()[i].x * m_picture.smaller, m_fitter.m_open.pins()[i].y * m_picture.smaller});
        const size_t n = m_own.size();
        const double rough = m_size.width() / 50.0;
        std::vector<Found> guessed(240);
        for (size_t i = 0; i < guessed.size(); ++i)
            guessed[i].cost = double(i); // Which one it is, for now.
        each(guessed, [&](Found &one) {
            const int i = int(one.cost);
            std::vector<double> &shift = one.shift;
            shift.assign(n, 0);
            const auto offs = [&](const std::vector<double> &those) {
                const View view = viewOf(those);
                std::vector<double> off;
                for (size_t p = 0; p < places.size(); ++p) {
                    double x, y;
                    if (!view.project(places[p].point, &x, &y))
                        x = y = 1e4;
                    const int seed = 1 + (i * 37 + int(p) * 101) % 499;
                    const double most = i == 0 ? 0 : rough;
                    off.push_back(std::clamp(x - places[p].x - most * (2 * halton(seed, 2) - 1), -1e4, 1e4));
                    off.push_back(std::clamp(y - places[p].y - most * (2 * halton(seed, 3) - 1), -1e4, 1e4));
                }
                return off;
            };
            for (int round = 0; round < 12; ++round) {
                const std::vector<double> off = offs(shift);
                std::vector<double> normal(n * n, 0), against(n, 0), rows(off.size() * n), to;
                for (size_t a = 0; a < n; ++a) {
                    std::vector<double> near = shift;
                    near[a] += m_unit[a] * 0.1;
                    const std::vector<double> there = offs(near);
                    for (size_t p = 0; p < off.size(); ++p)
                        rows[p * n + a] = (there[p] - off[p]) / 0.1;
                }
                for (size_t p = 0; p < off.size(); ++p) {
                    const size_t q = p / 2 * 2;
                    const double weight = 1 / (1 + (off[q] * off[q] + off[q + 1] * off[q + 1]) / (9 * rough * rough));
                    for (size_t a = 0; a < n; ++a) {
                        against[a] -= weight * rows[p * n + a] * off[p];
                        for (size_t b = 0; b < n; ++b)
                            normal[a * n + b] += weight * rows[p * n + a] * rows[p * n + b];
                    }
                }
                // What the pins don't tell stays about as it is.
                for (size_t a = 0; a < n; ++a)
                    normal[a * n + a] += 0.1, against[a] -= 0.1 * shift[a] / m_unit[a];
                if (!solve(normal, against, n, &to))
                    break;
                for (size_t a = 0; a < n; ++a)
                    shift[a] += to[a] * m_unit[a];
                shift = held(shift);
            }
        });
        return guessed;
    }

    // The first few of them that aren't one and the same.
    std::vector<Values> apart(const std::vector<Found> &found, size_t most) const {
        std::vector<Values> best;
        for (const Found &one : found) {
            Values other = m_values;
            for (size_t a = 0; a < m_own.size(); ++a)
                other[m_own[a]] += one.shift[a];
            const bool same = std::any_of(best.cbegin(), best.cend(), [&](const Values &had) {
                for (size_t a = 0; a < m_own.size(); ++a)
                    if (std::abs(had[m_own[a]] - other[m_own[a]]) > 0.03 * (m_high[a] - m_low[a]))
                        return false;
                return true;
            });
            if (!same)
                best.push_back(other);
            if (best.size() >= most)
                break;
        }
        return best;
    }

    Fitter &m_fitter;
    const Values m_values;
    const Part &m_part;
    const size_t m_view;
    const Picture &m_picture;
    const QSize m_size;
    std::array<double, 8> m_base{};
    std::vector<size_t> m_own;                 // Its numbers, by their places among all.
    std::vector<std::array<double, 8>> m_does; // What one of each does to the eye.
    std::vector<double> m_low, m_high, m_unit; // How far each may go, and a four-hundredth of it all.
    QVector<Edge> m_edges;
    std::vector<double> m_share; // What each edge counts for.
    double m_shares = 0;
};

bool Fitter::searchEye(Values *values, const Part &part, size_t v) { return EyeSearch(*this, *values, part, v).find(values); }

void Fitter::pinned(Values *values) {
    // Nobody points to the pixel.
    const RoughBlends coarser(4);
    const size_t n = values->size();
    const Values start = *values;
    static const int primes[] = {2, 3, 5, 7, 11, 13, 17};
    double least = 1e300;
    constexpr int starts = 40;
    const double fair = m_sights[0].picture.size().width() / 100.0;
    for (int i = 0; i < starts; ++i) {
        say();
        Values at = start;
        for (size_t k = 0, d = 0; i > 0 && k < n; ++k)
            if (m_of[k] == Eyes && d < 7)
                at[k] = m_numbers[qsizetype(k)].least + (m_numbers[qsizetype(k)].most - m_numbers[qsizetype(k)].least) * halton(i, primes[d++]);
        const auto priced = [&](const std::vector<double> &off, const Values &those) {
            // One wrong pin shouldn't pull the others off.
            const double wide = 8 * fair;
            double sum = 0;
            for (size_t p = 0; p < off.size(); p += 2) {
                const double squared = off[p] * off[p] + off[p + 1] * off[p + 1];
                sum += wide * wide * std::log1p(squared / (wide * wide));
            }
            for (size_t k = 0; k < n; ++k)
                sum += std::pow((those[k] - start[k]) / (m_numbers[qsizetype(k)].most - m_numbers[qsizetype(k)].least), 2);
            return sum;
        };
        std::vector<double> off = pins(at);
        double cost = priced(off, at), damping = 1e-2;
        for (int round = 0; round < 40; ++round) {
            const double wide = 8 * fair;
            std::vector<double> normal(n * n, 0), against(n, 0), rows(off.size() * n, 0), to;
            Values range(n);
            for (size_t k = 0; k < n; ++k) {
                const OpenNumber &number = m_numbers[qsizetype(k)];
                range[k] = number.most - number.least;
                if (m_of[k] == Lens)
                    continue;
                Values other = at;
                const double step = range[k] * 1e-3 * (at[k] + range[k] * 1e-3 > number.most ? -1 : 1);
                other[k] += step;
                const std::vector<double> there = pins(other);
                for (size_t p = 0; p < off.size(); ++p)
                    rows[p * n + k] = (there[p] - off[p]) / step * range[k];
            }
            for (size_t p = 0; p < off.size(); ++p) {
                const size_t q = p / 2 * 2;
                const double weight = 1 / (1 + (off[q] * off[q] + off[q + 1] * off[q + 1]) / (wide * wide));
                for (size_t a = 0; a < n; ++a) {
                    against[a] -= weight * rows[p * n + a] * off[p];
                    for (size_t b = 0; b < n; ++b)
                        normal[a * n + b] += weight * rows[p * n + a] * rows[p * n + b];
                }
            }
            for (size_t a = 0; a < n; ++a)
                normal[a * n + a] += 1, against[a] -= (at[a] - start[a]) / range[a];
            bool better = false;
            double gained = 0;
            for (int tries = 0; tries < 6 && !better; ++tries, damping *= 8) {
                std::vector<double> matrix = normal;
                for (size_t a = 0; a < n; ++a)
                    matrix[a * n + a] *= 1 + damping;
                if (!solve(matrix, against, n, &to))
                    break;
                Values other = at;
                for (size_t a = 0; a < n; ++a)
                    other[a] = std::clamp(other[a] + to[a] * range[a], m_numbers[qsizetype(a)].least, m_numbers[qsizetype(a)].most);
                const std::vector<double> there = pins(other);
                if (const double here = priced(there, other); here < cost) {
                    better = true, gained = cost - here;
                    cost = here, at = other, off = there, damping = std::max(damping / 40, 1e-6);
                }
            }
            if (!better || gained < 1e-4 * cost)
                break;
        }
        if (cost < least)
            least = cost, *values = at;
        // Near enough, as nobody points to the pixel.
        if (pinsOff(*values) < fair)
            break;
    }
    talk("the pins are %.1f pixels off, and were %.1f", pinsOff(*values), pinsOff(start));
}

bool Fitter::searchLight(Values *values, const Part &part) {
    static const int primes[] = {2, 3, 5, 7, 11, 13};
    std::vector<size_t> own;
    for (size_t k = 0; k < values->size(); ++k)
        if (part.open[k])
            own.push_back(k);
    if (own.empty() || own.size() > 6)
        return false;
    const int tries = 100 * int(std::min<size_t>(own.size(), 3));
    std::vector<Values> those;
    for (int i = 1; i <= tries; ++i) {
        Values other = *values;
        for (size_t d = 0; d < own.size(); ++d) {
            const OpenNumber &number = m_numbers[qsizetype(own[d])];
            other[own[d]] = number.least + (number.most - number.least) * halton(i, primes[d]);
        }
        those.push_back(std::move(other));
    }
    const auto costOf = [&](const Try &now) {
        double on = 0, count = 0;
        for (size_t v = 0; v < m_sights.size(); ++v) {
            const Relief &relief = *m_sights[v].picture.colours;
            const Scene::Seen seen = now.scene->look(now.views[v], int(v), std::max(1, now.views[v].size.width() / 320), 60, true, true);
            const float close = std::max(4.0f, now.views[v].size.width() / 100.0f);
            for (const Edge &edge : seen.edges)
                if (edge.kind == Edge::Shadow) {
                    const auto near = [&](float aside) { return 1 - double(relief.away(2, edge.x + edge.nx * aside, edge.y + edge.ny * aside, edge.nx, edge.ny, close)) / close; };
                    on += near(0) - (near(-3 * close) + near(3 * close)) / 2, ++count;
                }
        }
        // A light that throws hardly any shadow says little for itself.
        return -on / (count + 40);
    };
    QVector<QPair<double, Values>> all;
    // Whether there is work left for more is asked after as many of them
    // however many threads there are, so that it ends at the same one.
    size_t made = 0;
    for (size_t begin = 0; begin < those.size() && (begin % together > 0 || !spent(0.7)); begin += made) {
        say();
        const std::vector<Try> batch = attempts(std::min(those.size() - begin, together - begin % together), [&](size_t i) { return those[begin + i]; }, 3);
        made = batch.size();
        std::vector<double> costs(batch.size(), 1e9);
        std::atomic<size_t> next{0};
        inRuns(qsizetype(batch.size()), 1, [&](qsizetype, qsizetype, int) {
            for (size_t i = next++; i < batch.size(); i = next++)
                if (batch[i].good)
                    costs[i] = costOf(batch[i]);
        });
        add(double(batch.size()) * double(m_sights.size()) * 320 * 240 * 0.3);
        for (size_t i = 0; i < batch.size(); ++i)
            if (batch[i].good)
                all << qMakePair(costs[i], those[begin + i]);
    }
    std::stable_sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    const Values was = *values;
    double most = finely(*values, part).more();
    QVector<Values> had;
    for (const auto &[cost, one] : std::as_const(all)) {
        if (had.size() >= 8 || spent(0.7))
            break;
        const bool same = std::any_of(had.cbegin(), had.cend(), [&](const Values &other) {
            return std::all_of(own.cbegin(), own.cend(), [&](size_t k) { return std::abs(other[k] - one[k]) < 0.06 * (m_numbers[qsizetype(k)].most - m_numbers[qsizetype(k)].least); });
        });
        if (same)
            continue;
        had << one;
        Values other = one;
        settle(&other, part, 0.5, 40);
        const Share here = finely(other, part);
        talk("light: %.3f from far, %.3f of %.3f of its shadows", -cost, here.on, here.byChance);
        if (here.more() > most)
            most = here.more(), *values = other;
    }
    return *values != was;
}

bool Fitter::wander(Values *values, int most) {
    static const int primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37};
    double best = roughly(*values, everything());
    const double first = best;
    QMap<int, QVector<int>> byOp;
    for (int k = 0; k < int(m_numbers.size()); ++k)
        if (m_of[size_t(k)] != Lens)
            byOp[m_numbers[k].op] << k;
    int left = most;
    for (const double room : {1.0, 0.35})
        for (const QVector<int> &those : std::as_const(byOp)) {
            if (those.size() > 12)
                continue;
            const int tries = std::min(left, 25 * int(those.size()));
            left -= tries;
            const Values about = *values;
            std::vector<Values> all;
            for (int i = 1; i <= tries; ++i) {
                Values other = about;
                for (int d = 0; d < int(those.size()); ++d) {
                    const OpenNumber &number = m_numbers[those[d]];
                    const double range = (number.most - number.least) * room;
                    const double low = room == 1 ? number.least : about[size_t(those[d])] - range / 2;
                    other[size_t(those[d])] = std::clamp(low + range * halton(i, primes[d]), number.least, number.most);
                }
                all.push_back(std::move(other));
            }
            const std::vector<double> costs = roughly(all, everything());
            for (size_t i = 0; i < all.size(); ++i)
                if (costs[i] < best - 0.005)
                    best = costs[i], *values = all[i];
        }
    talk("wander %.3f -> %.3f", first, best);
    return best < first - 0.01;
}

bool Fitter::shake(Values *values, const Values &first, const std::vector<char> &which, bool far, bool badly) {
    Part part = everything();
    std::vector<size_t> own;
    for (size_t k = 0; k < values->size(); ++k)
        if ((part.open[k] = which[k]))
            own.push_back(k);
    if (own.empty())
        return false;
    static const int primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41, 43, 47, 53, 59, 61, 67, 71};
    const Values was = *values;
    const auto merit = [&](const Share &share, const Values &those) {
        // Where somebody has seen its corners, that tells one hollow from another.
        const std::vector<double> off = pins(those);
        double sum = 0;
        for (size_t p = 0; p < off.size(); p += 2) {
            const double wide = m_sights[size_t(m_pinned[qsizetype(p / 2)])].picture.size().width();
            sum += std::min(std::hypot(off[p], off[p + 1]) / wide, 0.05);
        }
        return share.more() - (off.empty() ? 0 : 8 * sum / double(off.size()));
    };
    double most = merit(finely(*values, everything()), *values);
    // From all about where they were first, and then only some pixels from the
    // best of that, for the hollows right beside the right one: an edge lies
    // as well on the inner side of a board as on the outer.
    // What lies only half on the picture, and on no more of it from right beside,
    // may be in a hollow that is farther from its own, and is looked for from all about too.
    for (const bool wide : far ? std::vector<bool>{true, false} : badly ? std::vector<bool>{false, true} : std::vector<bool>{false}) {
        if (wide && !far && *values != was)
            break;
        const Values from = wide ? first : *values;
        std::vector<Values> those;
        for (int i = 0; i < (wide ? 30 : 24); ++i) {
            Values other = *values;
            for (size_t d = 0; d < own.size(); ++d) {
                const OpenNumber &number = m_numbers[qsizetype(own[d])];
                const double share = halton(20 + i + int(d / 20) * 7, primes[d % 20]) - 0.5;
                const double room = std::min(0.6 * (number.most - number.least), wide ? 1e9 : 24 * m_steps[own[d]]);
                other[own[d]] = std::clamp(from[own[d]] + share * room, number.least, number.most);
            }
            those.push_back(std::move(other));
        }
        const std::vector<double> costs = roughly(those, part);
        std::vector<QPair<double, Values>> all;
        for (size_t i = 0; i < those.size(); ++i)
            all.emplace_back(costs[i], those[i]);
        std::stable_sort(all.begin(), all.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        for (size_t i = 0; i < (wide ? 3 : 2) && !spent(0.7); ++i) {
            Values other = all[i].second;
            settle(&other, part, 0.3, wide ? 1e9 : 12);
            const Share here = finely(other, everything());
            talk("shaken: %.3f from far, %.3f of %.3f, was %.3f more", all[i].first, here.on, here.byChance, most);
            if (const double now = merit(here, other); now > most + 0.002)
                most = now, *values = other;
        }
    }
    return *values != was;
}

} // namespace Match
