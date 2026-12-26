#include "clothmeet.h"

#include <algorithm>
#include <atomic>
#include <numeric>

#include "parallel.h"
#include "physicsparts.h"

// Cloths that meet (see clothmeet.h).
//
// Two cloths are held apart by their points over each other's triangles and by their
// threads across each other. A cloth has no inside: the side something is on is the one it
// was on at the start of the step, unless it has gone round the edge since. When all has been
// moved, what went through on the way is looked for once more and put back, if it must be to
// where it was, so that what isn't in each other at first doesn't come to be.
//
// Where they are in each other from the start, or were pulled into each other by what holds
// them, the sides there mean nothing and are left out. What a cloth's crossings cut off from
// the rest of it is drawn back through as a whole ("Untangling Cloth", Baraff, Witkin and Kass
// 2003); where they cut nothing off, as at a slit's end, each crossing thread goes the way that
// shortens the line along which the two cross (Volino and Magnenat-Thalmann, "Resolving Surface
// Collisions through Intersection Contour Minimization", 2006).

namespace physics {

namespace {
constexpr size_t mostClose = 3000000; // As for one cloth, in cloth.cpp.
constexpr double mostWork = 3e9;      // Pairs tried and followed in all: two to ten minutes of work, and half as many again as a cape over a wide skirt takes in five seconds.
constexpr int searchEvery = 10;       // Steps from one search for crossings to the next, and four times as many while there are none.
constexpr double leastRoom = 0.08;    // How far a point may go before all is looked at again: spacings, or more where it goes fast.
constexpr long patience = 480;        // Steps without getting better before it is left as it is.
constexpr double tendedFar = 10;      // Spacings round a crossing within which a cloth is kept from itself.
constexpr double leastLever = 0.2;    // Beside a pinned point a push would throw the free end of a thread far: it is then only pushed a part of the way.
constexpr double drawnBack = 20;      // How fast what is tangled is drawn out: spacings a second.
}

Meeting::Meeting(const std::vector<Sheet> &sheets) : m_sheets(sheets) {
    for (size_t s = 0; s < sheets.size(); ++s) {
        const Sheet &sheet = sheets[s];
        const int from = int(light.size());
        m_from.push_back(from), m_edgeFrom.push_back(int(edges.size())), m_triangleFrom.push_back(int(triangles.size()));
        m_of.insert(m_of.end(), sheet.light->size(), int(s));
        light.insert(light.end(), sheet.light->begin(), sheet.light->end());
        std::map<std::pair<int, int>, int> number;
        for (const auto &e : *sheet.edges) {
            number.insert({{std::min(e[0], e[1]), std::max(e[0], e[1])}, int(edges.size())});
            edges.push_back({e[0] + from, e[1] + from});
        }
        sidesOf.resize(edges.size(), {-1, -1});
        Vec sum;
        for (const auto &t : *sheet.triangles) {
            triangles.push_back({t[0] + from, t[1] + from, t[2] + from});
            const std::vector<Vec> &at = *sheet.x;
            sum += cross(at[size_t(t[1])] - at[size_t(t[0])], at[size_t(t[2])] - at[size_t(t[0])]);
            for (size_t i = 0; i < 3; ++i) {
                const auto found = number.find({std::min(t[i], t[(i + 1) % 3]), std::max(t[i], t[(i + 1) % 3])});
                if (found == number.end())
                    continue;
                auto &sides = sidesOf[size_t(found->second)];
                sides[sides[0] < 0 ? 0 : 1] = t[(i + 2) % 3] + from;
            }
        }
        facing.push_back(sum.y < 0 ? -1 : 1);
    }
    facesOf.resize(light.size());
    for (size_t t = 0; t < triangles.size(); ++t)
        for (int p : triangles[t])
            facesOf[size_t(p)].push_back(int(t));
    const size_t count = light.size(), pairs = sheets.size() * sheets.size();
    x.resize(count), before.resize(count), m_between.resize(count), m_backed.resize(count);
    m_wrong.assign(count, -1);
    m_triangleCrossed.assign(triangles.size(), 0), m_edgeCrossed.assign(edges.size(), 0);
    m_near.assign(pairs, 0), m_efforts.resize(pairs);
    m_careful.assign(sheets.size(), 0), m_clearSince.assign(sheets.size(), 0), m_tendedAt.assign(count, -2 * patience), m_freed.resize(sheets.size());
    begin();
    for (const Sheet &sheet : sheets)
        m_rest.insert(m_rest.end(), sheet.rest->begin(), sheet.rest->end());
}

void Meeting::begin() {
    gather();
    m_start = x;
}

bool Meeting::untangle(int sheet) {
    if (m_careful[size_t(sheet)] || m_careless)
        return false;
    m_careful[size_t(sheet)] = 1, m_clearSince[size_t(sheet)] = m_step;
    m_looked = false, m_searched = -1000;
    begin();
    return true;
}

void Meeting::gather() {
    for (size_t s = 0; s < m_sheets.size(); ++s) {
        std::copy(m_sheets[s].x->begin(), m_sheets[s].x->end(), x.begin() + m_from[s]);
        std::copy(m_sheets[s].before->begin(), m_sheets[s].before->end(), before.begin() + m_from[s]);
    }
}

bool Meeting::usedUp() const {
    for (size_t i = 0; i < x.size(); ++i)
        if (const Vec d = x[i] - m_lookedAt[i] - m_drift * m_used; dot(d, d) > m_rooms[i] * m_rooms[i])
            return true;
    return false;
}

// Finds what may touch while no point goes farther than the room it is given, beside the
// cloths as a whole.
void Meeting::look(double h) {
    m_drift = {};
    for (size_t i = 0; i < x.size(); ++i)
        m_drift += (x[i] - m_start[i]) * (1 / (h * double(x.size())));
    double fastest = 0, usual = 0, narrow = 1e300;
    for (size_t i = 0; i < x.size(); ++i) {
        const double fast = length(x[i] - m_start[i] - m_drift * h) / h;
        fastest = std::max(fastest, fast), usual += fast * fast / double(x.size());
    }
    usual = std::sqrt(usual);
    for (const Sheet &sheet : m_sheets)
        narrow = std::min(narrow, sheet.spacing);
    // It is done as seldom as that saves more than following what isn't near yet costs.
    m_lasts = std::clamp(std::min(0.25 * narrow / std::max(usual, 1e-9), 4 * narrow / std::max(fastest, 1e-9)), h, 0.05);
    m_rooms.resize(x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        const double fast = length(x[i] - m_start[i] - m_drift * h);
        m_rooms[i] = std::max(leastRoom * m_sheets[size_t(m_of[i])].spacing, 1.2 * fast * std::max(1.0, m_lasts / h));
    }
    m_lookedAt = m_start;
    m_used = h;

    m_close.clear();
    std::vector<Box> whole(m_sheets.size());
    for (size_t i = 0; i < x.size(); ++i) {
        Box box;
        box.add(m_start[i]);
        box.grow(m_rooms[i] + m_sheets[size_t(m_of[i])].thickness / 2);
        whole[size_t(m_of[i])].add(box);
    }
    bool any = false;
    for (size_t a = 0; a < whole.size(); ++a)
        for (size_t b = a + 1; b < whole.size(); ++b)
            any = any || whole[a].meets(whole[b]);
    const bool careful = std::any_of(m_careful.begin(), m_careful.end(), [](char one) { return one != 0; });
    if (!any && !careful)
        return;
    m_tended.resize(x.size());
    for (size_t i = 0; i < x.size(); ++i)
        m_tended[i] = m_careful[size_t(m_of[i])] && m_step - m_tendedAt[i] <= patience;

    std::vector<std::vector<Close>> found{size_t(mostRuns())};
    std::atomic<size_t> kept{0}, tried{0};
    // One that is crumpled into a ball would take too long and too much memory to keep from itself.
    const size_t most = careful ? std::min(mostClose, 200 * x.size()) : mostClose;
    const auto collect = [&] {
        for (auto &some : found)
            m_close.insert(m_close.end(), some.begin(), some.end()), some.clear();
    };
    const auto roomy = [&](const int *points, int count) {
        Box box;
        double room = 0;
        for (int i = 0; i < count; ++i)
            box.add(m_start[size_t(points[i])]), room = std::max(room, m_rooms[size_t(points[i])]);
        box.grow(room + m_sheets[size_t(m_of[size_t(points[0])])].thickness / 2);
        return box;
    };
    const auto roomOf = [&](const int *points, int count) {
        double room = 0;
        for (int i = 0; i < count; ++i)
            room = std::max(room, m_rooms[size_t(points[i])]);
        return room;
    };
    // One tree a cloth, as what is near its own doesn't count, and only what is where another cloth
    // may come to is looked at.
    const size_t sheets = m_sheets.size();
    const auto reached = [&](const Box &box, size_t own, size_t from) {
        for (size_t o = from; o < sheets; ++o)
            if (o != own && whole[o].meets(box))
                return true;
        return false;
    };
    // Cloth that has folded since lies otherwise than the boxes were sorted.
    const bool fresh = m_looks++ % 40 == 0;
    m_faceTrees.resize(sheets), m_edgeTrees.resize(sheets);
    std::vector<Box> boxes;
    for (size_t s = 0; s < sheets; ++s) {
        boxes.clear();
        for (size_t t = 0; t < m_sheets[s].triangles->size(); ++t)
            boxes.push_back(roomy(triangles[size_t(m_triangleFrom[s]) + t].data(), 3));
        fresh ? m_faceTrees[s].build(boxes) : m_faceTrees[s].refit(boxes);
        boxes.clear();
        for (size_t e = 0; e < m_sheets[s].edges->size(); ++e)
            boxes.push_back(roomy(edges[size_t(m_edgeFrom[s]) + e].data(), 2));
        fresh ? m_edgeTrees[s].build(boxes) : m_edgeTrees[s].refit(boxes);
    }
    inRuns(qsizetype(x.size()), 500, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<int> some;
        for (qsizetype i = begin; i < end && kept <= most; ++i) {
            const size_t had = found[size_t(run)].size();
            const int p = int(i);
            const size_t mine = size_t(m_of[size_t(p)]);
            const Box box = roomy(&p, 1);
            const bool tended = m_tended[size_t(p)];
            if (!tended && !reached(box, mine, 0))
                continue;
            some.clear();
            for (size_t o = 0; o < sheets; ++o)
                if (o != mine || tended)
                    m_faceTrees[o].near(box, [&](int t) { some.push_back(m_triangleFrom[o] + t); });
            std::sort(some.begin(), some.end());
            tried += some.size();
            for (int t : some) {
                const auto &three = triangles[size_t(t)];
                if (std::find(three.begin(), three.end(), p) != three.end())
                    continue;
                double w[3];
                double gap = gapOf(p, three[0]);
                const Vec d = m_start[size_t(p)] - nearestOn(m_start[size_t(p)], m_start[size_t(three[0])], m_start[size_t(three[1])], m_start[size_t(three[2])], w);
                const double far = length(d);
                if (far > gap + m_rooms[size_t(p)] + roomOf(three.data(), 3))
                    continue;
                // Parts of one cloth aren't held farther apart than they were made.
                if (m_of[size_t(three[0])] == int(mine))
                    gap = std::min(gap, 0.5 * length(m_rest[size_t(p)] - nearestOn(m_rest[size_t(p)], m_rest[size_t(three[0])], m_rest[size_t(three[1])], m_rest[size_t(three[2])], w)));
                found[size_t(run)].push_back({p, t, false, gap, far});
            }
            kept += found[size_t(run)].size() - had;
        }
    });
    collect();
    inRuns(qsizetype(edges.size()), 500, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<int> some;
        for (qsizetype i = begin; i < end && kept <= most; ++i) {
            const size_t had = found[size_t(run)].size();
            const auto &e = edges[size_t(i)];
            const size_t mine = size_t(m_of[size_t(e[0])]);
            const Vec p = m_start[size_t(e[0])], q = m_start[size_t(e[1])];
            const Box box = roomy(e.data(), 2);
            // Of its own cloth, it is tried with those after it, and those before it that don't try it.
            const auto isTended = [&](const std::array<int, 2> &one) { return m_tended[size_t(one[0])] || m_tended[size_t(one[1])]; };
            const bool tended = isTended(e);
            if (!tended && !reached(box, mine, mine + 1))
                continue;
            some.clear();
            for (size_t o = tended ? mine : mine + 1; o < sheets; ++o)
                m_edgeTrees[o].near(box, [&](int f) {
                    if (const int number = m_edgeFrom[o] + f; number > int(i) || (o == mine && number < int(i) && !isTended(edges[size_t(number)])))
                        some.push_back(number);
                });
            std::sort(some.begin(), some.end());
            tried += some.size();
            for (int o : some) {
                const auto &f = edges[size_t(o)];
                const Vec a = m_start[size_t(f[0])], b = m_start[size_t(f[1])];
                if (e[0] == f[0] || e[0] == f[1] || e[1] == f[0] || e[1] == f[1])
                    continue;
                double s, t, gap = gapOf(e[0], f[0]);
                const double reach = gap + roomOf(e.data(), 2) + roomOf(f.data(), 2);
                // Most are too far by their middles and lengths alone.
                const Vec between = (p + q - a - b) * 0.5;
                if (const double most = reach + 0.5 * (length(q - p) + length(b - a)); dot(between, between) > most * most)
                    continue;
                nearestParts(p, q, a, b, &s, &t);
                const double far = length(p + (q - p) * s - a - (b - a) * t);
                if (far > reach)
                    continue;
                if (m_of[size_t(f[0])] == int(mine)) {
                    const Vec rp = m_rest[size_t(e[0])], rq = m_rest[size_t(e[1])], ra = m_rest[size_t(f[0])], rb = m_rest[size_t(f[1])];
                    nearestParts(rp, rq, ra, rb, &s, &t);
                    gap = std::min(gap, 0.5 * length(rp + (rq - rp) * s - ra - (rb - ra) * t));
                }
                found[size_t(run)].push_back({int(i), o, true, gap, far});
            }
            kept += found[size_t(run)].size() - had;
        }
    });
    collect();
    if (kept <= most) {
        m_work += double(tried);
        std::vector<size_t> many(sheets);
        for (const Close &one : m_close)
            ++many[size_t(m_of[size_t(one.thread ? edges[size_t(one.a)][0] : one.a)])], ++many[size_t(m_of[size_t(one.thread ? edges[size_t(one.b)][0] : triangles[size_t(one.b)][0])])];
        m_busiest = int(std::max_element(many.begin(), many.end()) - many.begin());
        return;
    }
    // Then no cloth is kept from itself any more, nor will be: all else goes on as if none had been.
    if (careful) {
        std::fill(m_careful.begin(), m_careful.end(), 0);
        for (auto &one : m_freed)
            one.clear();
        m_careless = true;
        look(h);
    } else {
        m_tooMany = true;
        m_close.clear();
    }
}

// The parts of those pushed are added up to nothing: one cloth's are above nought, the other's
// below. Nothing gains speed from being put right where it was in already. Gives how much was
// held back of what slid.
double Meeting::push(const int *points, const double *parts, int count, const Vec &way, double by, double friction, bool still) {
    double whole = 0, lightest = 0;
    Vec slid;
    // One that lies on something doesn't yield to what is pushed onto it from the other side.
    const bool under = isBacked(points, parts, count, false, way), above = isBacked(points, parts, count, true, way);
    const auto lightOf = [&](int i) { return under != above && (parts[i] > 0 ? above : under) ? 0 : light[size_t(points[i])]; };
    for (int i = 0; i < count; ++i) {
        const size_t p = size_t(points[i]);
        whole += parts[i] * parts[i] * lightOf(i), lightest = std::max(lightest, lightOf(i));
        slid += (x[p] - before[p]) * parts[i];
    }
    if (!(whole > 0))
        return 0;
    whole = std::max(whole, leastLever * lightest);
    const double came = still ? 0 : std::max(0.0, -dot(slid, way));
    slid -= way * dot(slid, way);
    const double far = length(slid), most = friction * by;
    const Vec move = way * by - slid * (still ? 0.0 : far > most ? most / far : 1.0), held = way * std::max(0.0, by - came);
    for (int i = 0; i < count; ++i) {
        const double part = parts[i] * lightOf(i) / whole;
        x[size_t(points[i])] += move * part;
        before[size_t(points[i])] += held * part;
    }
    m_changed = true;
    return still ? 0 : std::min(far, most);
}

// Two that are in the very same place have no side: the later cloth goes on top of the
// earlier one, or before it where that hangs. This is the way from that one to it.
Vec Meeting::awayFromFirst(int point, int other) const {
    const int first = m_of[size_t(point)] < m_of[size_t(other)] ? point : other;
    Vec sum;
    for (int t : facesOf[size_t(first)]) {
        const auto &three = triangles[size_t(t)];
        sum += cross(m_start[size_t(three[1])] - m_start[size_t(three[0])], m_start[size_t(three[2])] - m_start[size_t(three[0])]);
    }
    return sum * (facing[size_t(m_of[size_t(first)])] * (first == point ? -1 : 1));
}

// Where the two of a pair are to each other.
struct Meeting::Lie {
    int points[4];
    double parts[4]; // One's above nought, the other's below; all nought when they aren't over each other.
    Vec n;           // Square to both.
    double off = 0;  // How far one is from the other that way.
    bool over = false, flat = false, aslant = false; // Flat: the two have no way square to both.
};

Meeting::Lie Meeting::lieOf(const Close &one, const std::vector<Vec> &at) const {
    Lie is;
    if (!one.thread) {
        const auto &t = triangles[size_t(one.b)];
        const Vec a = at[size_t(t[0])], ab = at[size_t(t[1])] - a, ac = at[size_t(t[2])] - a, d = at[size_t(one.a)] - a, n = cross(ab, ac);
        const double twice = dot(n, n);
        if (!(twice > 0)) {
            is.flat = true;
            return is;
        }
        const double v = dot(cross(d, ac), n) / twice, w = dot(cross(ab, d), n) / twice, u = 1 - v - w;
        is.over = u >= -1e-9 && v >= -1e-9 && w >= -1e-9;
        is.points[0] = one.a, is.points[1] = t[0], is.points[2] = t[1], is.points[3] = t[2];
        is.parts[0] = 1, is.parts[1] = -u, is.parts[2] = -v, is.parts[3] = -w;
        is.n = n * (1 / std::sqrt(twice));
        is.off = dot(d, is.n);
        return is;
    }
    const auto &e = edges[size_t(one.a)], &f = edges[size_t(one.b)];
    const Vec p = at[size_t(e[0])], along = at[size_t(e[1])] - p, a = at[size_t(f[0])], across = at[size_t(f[1])] - a;
    const Vec n = cross(along, across), r = p - a;
    const double nn = dot(n, n), ee = dot(along, along), ff = dot(across, across);
    if (!(nn > 1e-12 * ee * ff)) {
        is.flat = true;
        return is;
    }
    // Two that run side by side can cross, but which way they are off says little.
    is.aslant = nn < 0.0025 * ee * ff;
    const double er = dot(along, r), fr = dot(across, r), ef = dot(along, across);
    const double s = (ef * fr - ff * er) / nn, t = (ee * fr - ef * er) / nn;
    is.over = s > 0 && s < 1 && t > 0 && t < 1;
    is.points[0] = e[0], is.points[1] = e[1], is.points[2] = f[0], is.points[3] = f[1];
    is.parts[0] = 1 - s, is.parts[1] = s, is.parts[2] = t - 1, is.parts[3] = -t;
    is.n = n * (1 / std::sqrt(nn));
    is.off = dot(r, is.n);
    return is;
}

// So near that no side can be told.
bool Meeting::inOnePlace(const Close &one, const Lie &is) const { return std::abs(is.off) <= 1e-6 * one.gap; }

// Whether the two went through each other in this step, from how they lay at its start.
bool Meeting::wentThrough(const Close &one, const Lie &then, const Lie &now) {
    if (then.flat || now.flat || (then.off >= 0) == (now.off >= 0) || inOnePlace(one, then))
        return false;
    if (then.over && now.over)
        return true;
    // Where they were when they were level.
    const double part = then.off / (then.off - now.off);
    for (int i = 0; i < 4; ++i)
        m_between[size_t(now.points[i])] = m_start[size_t(now.points[i])] + (x[size_t(now.points[i])] - m_start[size_t(now.points[i])]) * part;
    return lieOf(one, m_between).over;
}

bool Meeting::leftOut(const Close &one) const {
    if (m_crossings.empty())
        return false;
    if (!one.thread) {
        const auto &t = triangles[size_t(one.b)];
        const int its = m_of[size_t(t[0])], mine = m_of[size_t(one.a)];
        return m_triangleCrossed[size_t(one.b)] || wrongFor(one.a, its) || wrongFor(t[0], mine) || wrongFor(t[1], mine) || wrongFor(t[2], mine);
    }
    const auto &e = edges[size_t(one.a)], &f = edges[size_t(one.b)];
    const int its = m_of[size_t(f[0])], mine = m_of[size_t(e[0])];
    return m_edgeCrossed[size_t(one.a)] || m_edgeCrossed[size_t(one.b)] || wrongFor(e[0], its) || wrongFor(e[1], its) || wrongFor(f[0], mine) || wrongFor(f[1], mine);
}

// How far each point is from where it was when last looked, beside the cloths as a whole: now,
// or as the step began if that is farther, as it goes from there to here.
void Meeting::travel(double h) {
    m_went.resize(x.size());
    m_farthest = 0;
    for (size_t i = 0; i < x.size(); ++i)
        m_went[i] = std::max(length(x[i] - m_lookedAt[i] - m_drift * m_used), length(m_start[i] - m_lookedAt[i] - m_drift * (m_used - h))), m_farthest = std::max(m_farthest, m_went[i]);
}

// How near the two of a pair can be by now, from that.
double Meeting::leastOf(const Close &one) const {
    if (!one.thread) {
        const auto &t = triangles[size_t(one.b)];
        return one.far - m_went[size_t(one.a)] - std::max({m_went[size_t(t[0])], m_went[size_t(t[1])], m_went[size_t(t[2])]});
    }
    const auto &e = edges[size_t(one.a)], &f = edges[size_t(one.b)];
    return one.far - std::max(m_went[size_t(e[0])], m_went[size_t(e[1])]) - std::max(m_went[size_t(f[0])], m_went[size_t(f[1])]);
}

void Meeting::hold(const Close &one) {
    if (one.far > one.gap + m_quick + 2 * m_farthest)
        return;
    const double least = leastOf(one);
    if (least > one.gap + m_quick)
        return;
    const Lie now = lieOf(one, x);
    // One that can't have come so far as to go through is on the side it is seen on.
    const bool may = least <= m_quick;
    if (!now.over || now.aslant || (!may && std::abs(now.off) >= one.gap))
        return;
    const size_t mine = size_t(m_of[size_t(now.points[0])]), its = size_t(m_of[size_t(now.points[3])]);
    if (leftOut(one))
        return;
    double side = now.off >= 0 ? 1 : -1;
    if (may) {
        const Lie then = lieOf(one, m_start);
        if (wentThrough(one, then, now))
            side = -side;
        // In the very same place.
        if (!then.flat && mine != its && inOnePlace(one, then))
            side = dot(awayFromFirst(now.points[0], now.points[3]), now.n) >= 0 ? 1 : -1;
    }
    const double off = now.off * side;
    if (off >= one.gap)
        return;
    if (mine != its)
        m_near[mine * m_sheets.size() + its] = m_near[its * m_sheets.size() + mine] = 1;
    // Where it lies on itself its own points rub already (see cloth.cpp): twice would make it jerk.
    const double friction = mine == its ? 0 : (m_sheets[mine].friction + m_sheets[its].friction) / 2, by = one.gap - off;
    const double rubbed = push(now.points, now.parts, 4, now.n * side, by, friction, false);
    m_touching.push_back({{now.points[0], now.points[1], now.points[2], now.points[3]}, {now.parts[0], now.parts[1], now.parts[2], now.parts[3]}, now.n * side, friction * by - rubbed});
}

// Finds where threads go through triangles, and what to do about it: as all lay when
// the step began, since what has only been moved a part of the way may yet be put back.
void Meeting::findTangles() {
    m_searched = m_step;
    std::vector<Box> boxes;
    for (const auto &t : triangles) {
        Box box;
        for (int p : t)
            box.add(m_start[size_t(p)]);
        boxes.push_back(box);
    }
    Tree tree;
    tree.build(boxes);
    std::vector<std::vector<Crossing>> found{size_t(mostRuns())};
    inRuns(qsizetype(edges.size()), 500, [&](qsizetype begin, qsizetype end, int run) {
        std::vector<int> some;
        for (qsizetype i = begin; i < end; ++i) {
            const auto &e = edges[size_t(i)];
            const int sheet = m_of[size_t(e[0])];
            Box box;
            box.add(m_start[size_t(e[0])]), box.add(m_start[size_t(e[1])]);
            some.clear();
            tree.near(box, [&](int f) { some.push_back(f); });
            std::sort(some.begin(), some.end());
            for (int f : some) {
                const auto &t = triangles[size_t(f)];
                if (m_of[size_t(t[0])] == sheet && (!m_careful[size_t(sheet)] || std::find(t.begin(), t.end(), e[0]) != t.end() || std::find(t.begin(), t.end(), e[1]) != t.end()))
                    continue;
                if (goesThrough(m_start[size_t(e[0])], m_start[size_t(e[1])], m_start[size_t(t[0])], m_start[size_t(t[1])], m_start[size_t(t[2])]))
                    found[size_t(run)].push_back({int(i), f});
            }
        }
    });
    const bool had = !m_crossings.empty();
    m_crossings.clear();
    m_astray.clear();
    for (const auto &some : found)
        m_crossings.insert(m_crossings.end(), some.begin(), some.end());
    if (had) {
        std::fill(m_wrong.begin(), m_wrong.end(), -1);
        std::fill(m_triangleCrossed.begin(), m_triangleCrossed.end(), 0);
        std::fill(m_edgeCrossed.begin(), m_edgeCrossed.end(), 0);
        for (auto &one : m_freed)
            one.clear();
    }
    const size_t sheets = m_sheets.size();
    std::vector<std::vector<int>> of(sheets * sheets); // The crossings of one cloth's threads with another's triangles.
    std::vector<int> count(sheets * sheets);
    for (size_t i = 0; i < m_crossings.size(); ++i) {
        const size_t s = size_t(m_of[size_t(edges[size_t(m_crossings[i].edge)][0])]), o = size_t(m_of[size_t(triangles[size_t(m_crossings[i].triangle)][0])]);
        of[s * sheets + o].push_back(int(i));
        ++count[std::min(s, o) * sheets + std::max(s, o)];
    }
    // Its own care is for what lies near where it goes through itself, and for a while after.
    for (const Crossing &one : m_crossings) {
        const auto &e = edges[size_t(one.edge)];
        const int s = m_of[size_t(e[0])];
        if (s != m_of[size_t(triangles[size_t(one.triangle)][0])])
            continue;
        Box box;
        box.add((m_start[size_t(e[0])] + m_start[size_t(e[1])]) * 0.5);
        box.grow(tendedFar * m_sheets[size_t(s)].spacing);
        tree.near(box, [&](int f) {
            for (int p : triangles[size_t(f)])
                if (m_of[size_t(p)] == s) {
                    m_looked = m_looked && m_step - m_tendedAt[size_t(p)] <= patience;
                    m_tendedAt[size_t(p)] = m_step;
                }
        });
    }
    // One that has long been clear, and touches no other, needs no care until it is found tangled again.
    for (size_t s = 0; s < sheets; ++s) {
        if (count[s * sheets + s] || touches(int(s)))
            m_clearSince[s] = m_step;
        else if (m_step - m_clearSince[s] > patience)
            m_careful[s] = 0;
    }
    for (size_t i = 0; i < count.size(); ++i) {
        Effort &one = m_efforts[i];
        if (!count[i])
            one = {};
        else if (!one.fewest || count[i] < 0.9 * one.fewest || (one.left && count[i] > 2 * one.fewest + 10))
            one = {count[i], m_step, false};
        else if (m_step - one.since > patience)
            one.left = true;
    }
    if (m_crossings.empty())
        return;

    for (size_t s = 0; s < sheets; ++s)
        for (size_t o = 0; o < sheets; ++o) {
            const std::vector<int> &here = of[s * sheets + o];
            if (here.empty())
                continue;
            // The parts the crossings cut the cloth into, and how often one goes through to the next:
            // what has gone through twice is on the right side again.
            const int from = m_from[s], points = int(m_sheets[s].x->size());
            std::vector<int> root(static_cast<size_t>(points)), size(size_t(points), 1);
            std::iota(root.begin(), root.end(), 0);
            const auto rootOf = [&](int p) {
                while (root[size_t(p)] != p)
                    p = root[size_t(p)] = root[size_t(root[size_t(p)])];
                return p;
            };
            const size_t firstEdge = size_t(m_edgeFrom[s]), manyEdges = m_sheets[s].edges->size();
            std::vector<int> times(manyEdges);
            for (int i : here)
                ++times[size_t(m_crossings[size_t(i)].edge) - firstEdge];
            for (size_t e = 0; e < manyEdges; ++e)
                if (!times[e]) {
                    int a = rootOf(edges[firstEdge + e][0] - from), b = rootOf(edges[firstEdge + e][1] - from);
                    if (a == b)
                        continue;
                    if (size[size_t(a)] < size[size_t(b)] || (size[size_t(a)] == size[size_t(b)] && b < a))
                        std::swap(a, b);
                    root[size_t(b)] = a, size[size_t(a)] += size[size_t(b)];
                }
            std::map<int, std::vector<std::pair<int, int>>> next;
            for (size_t e = 0; e < manyEdges; ++e)
                if (times[e]) {
                    const int a = rootOf(edges[firstEdge + e][0] - from), b = rootOf(edges[firstEdge + e][1] - from);
                    next[a].push_back({b, times[e] % 2}), next[b].push_back({a, times[e] % 2});
                }
            std::vector<int> parts;
            for (const auto &one : next)
                parts.push_back(one.first);
            std::stable_sort(parts.begin(), parts.end(), [&](int a, int b) { return size[size_t(a)] > size[size_t(b)]; });
            std::map<int, int> through;
            for (int part : parts) {
                if (!through.insert({part, 0}).second)
                    continue;
                std::vector<int> open{part};
                for (size_t i = 0; i < open.size(); ++i)
                    for (const auto &[to, times2] : next[open[i]])
                        if (through.insert({to, through[open[i]] ^ times2}).second)
                            open.push_back(to);
            }
            for (int p = 0; p < points; ++p)
                if (const auto one = through.find(rootOf(p)); one != through.end() && one->second)
                    m_wrong[size_t(from + p)] = m_wrong[size_t(from + p)] == -1 || m_wrong[size_t(from + p)] == int(o) ? int(o) : -2;
            // One with a point that is held is where the scene wants it.
            std::map<int, bool> held;
            for (int p = 0; p < points; ++p)
                if (light[size_t(from + p)] <= 0)
                    held[rootOf(p)] = true;
            if (m_efforts[std::min(s, o) * sheets + std::max(s, o)].left)
                continue;
            for (int p = 0; p < points; ++p) {
                const int part = rootOf(p);
                const auto one = through.find(part);
                if (one == through.end() || !one->second || held.count(part))
                    continue;
                const Vec at = m_start[size_t(from + p)];
                int nearest = -1;
                double least = 1e300, side = 1;
                for (double far = 2 * m_sheets[o].spacing; nearest < 0 && far < 40 * m_sheets[o].spacing; far *= 2) {
                    Box box;
                    box.add(at);
                    box.grow(far);
                    tree.near(box, [&](int t) {
                        const auto &three = triangles[size_t(t)];
                        if (m_of[size_t(three[0])] != int(o))
                            return;
                        if (s == o && (rootOf(three[0] - from) == part || rootOf(three[1] - from) == part || rootOf(three[2] - from) == part))
                            return;
                        double w[3];
                        const Vec a = m_start[size_t(three[0])], b = m_start[size_t(three[1])], c = m_start[size_t(three[2])];
                        const Vec d = at - nearestOn(at, a, b, c, w);
                        const double l = length(d);
                        if (l > far || l > least || (l == least && t > nearest))
                            return;
                        least = l, nearest = t;
                        side = dot(d, cross(b - a, c - a)) >= 0 ? -1 : 1;
                    });
                }
                if (nearest >= 0)
                    m_astray.push_back({from + p, nearest, side});
            }
        }
    // A thread that goes in on one side of a fold and out on the other needs only to pass the edge
    // between. The line along which the two cross is as long however deep it is, and says nothing.
    for (size_t i = 0; i + 1 < m_crossings.size(); ++i) {
        Crossing &one = m_crossings[i], &two = m_crossings[i + 1];
        if (one.edge != two.edge || (i > 0 && m_crossings[i - 1].edge == one.edge) || (i + 2 < m_crossings.size() && m_crossings[i + 2].edge == one.edge))
            continue;
        std::vector<int> shared;
        for (int p : triangles[size_t(one.triangle)])
            if (const auto &t = triangles[size_t(two.triangle)]; std::find(t.begin(), t.end(), p) != t.end())
                shared.push_back(p);
        if (shared.size() == 2)
            one.past = two.past = {shared[0], shared[1]};
    }
    for (Crossing &one : m_crossings) {
        const auto &e = edges[size_t(one.edge)];
        const auto &t = triangles[size_t(one.triangle)];
        const int s = m_of[size_t(e[0])], o = m_of[size_t(t[0])];
        one.pulled = wrongFor(e[0], o) || wrongFor(e[1], o) || wrongFor(t[0], s) || wrongFor(t[1], s) || wrongFor(t[2], s);
        m_edgeCrossed[size_t(one.edge)] = m_triangleCrossed[size_t(one.triangle)] = 1;
        if (s == o) {
            std::vector<char> &freed = m_freed[size_t(s)];
            freed.resize(m_sheets[size_t(s)].x->size());
            for (int p : {e[0], e[1], t[0], t[1], t[2]})
                freed[size_t(p - m_from[size_t(s)])] = 1;
        }
    }
    for (size_t p = 0; p < x.size(); ++p)
        if (const int s = m_of[p]; !m_freed[size_t(s)].empty() && wrongFor(int(p), s))
            m_freed[size_t(s)][p - size_t(m_from[size_t(s)])] = 1;
}

void Meeting::drawOut(double h) {
    for (const Astray &one : m_astray) {
        const auto &t = triangles[size_t(one.triangle)];
        const Vec a = x[size_t(t[0])], b = x[size_t(t[1])], c = x[size_t(t[2])], n = cross(b - a, c - a), at = x[size_t(one.point)];
        const double size = length(n);
        if (!(size > 0))
            continue;
        double w[3];
        nearestOn(at, a, b, c, w);
        const double need = gapOf(one.point, t[0]) - dot(at - a, n) / size * one.side;
        const double spacing = std::min(m_sheets[size_t(m_of[size_t(one.point)])].spacing, m_sheets[size_t(m_of[size_t(t[0])])].spacing);
        if (need <= 0)
            continue;
        const int points[4] = {one.point, t[0], t[1], t[2]};
        const double parts[4] = {1, -w[0], -w[1], -w[2]};
        push(points, parts, 4, n * (one.side / size), std::min(need, drawnBack * spacing * h), 0, true);
    }
    for (const Crossing &one : m_crossings) {
        const auto &e = edges[size_t(one.edge)];
        const auto &t = triangles[size_t(one.triangle)];
        const size_t s = size_t(m_of[size_t(e[0])]), o = size_t(m_of[size_t(t[0])]);
        if (one.pulled || m_efforts[std::min(s, o) * m_sheets.size() + std::max(s, o)].left)
            continue;
        const Vec p = x[size_t(e[0])], q = x[size_t(e[1])], a = x[size_t(t[0])], b = x[size_t(t[1])], c = x[size_t(t[2])];
        if (!goesThrough(p, q, a, b, c))
            continue;
        if (one.past[0] >= 0) {
            double along, across;
            const Vec from = x[size_t(one.past[0])], to = x[size_t(one.past[1])];
            nearestParts(p, q, from, to, &along, &across);
            const Vec way = from + (to - from) * across - p - (q - p) * along;
            const int four[4] = {e[0], e[1], one.past[0], one.past[1]};
            const double shares[4] = {1 - along, along, across - 1, -across};
            push(four, shares, 4, unit(way, unit(cross(b - a, c - a))), std::min(length(way) + 0.1 * gapOf(e[0], t[0]), drawnBack * std::min(m_sheets[size_t(m_of[size_t(e[0])])].spacing, m_sheets[o].spacing) * h), 0, true);
            continue;
        }
        const Vec n = unit(cross(b - a, c - a), {}), along = unit(q - p, {});
        const double square = dot(along, n);
        if (std::abs(square) < 0.05)
            continue;
        Vec sum;
        for (int across : sidesOf[size_t(one.edge)]) {
            if (across < 0)
                continue;
            Vec into = x[size_t(across)] - p;
            into -= along * dot(into, along);
            Vec line = unit(cross(n, cross(along, into)), {});
            if (dot(line, into) < 0)
                line = -line;
            sum += line - n * (dot(along, line) / square);
        }
        const double much = std::sqrt(dot(sum, sum) + 0.1), part = std::clamp(dot(a - p, n) / dot(q - p, n), 0.0, 1.0);
        double w[3];
        nearestOn(p + (q - p) * part, a, b, c, w);
        const int points[5] = {e[0], e[1], t[0], t[1], t[2]};
        const double parts[5] = {1 - part, part, -w[0], -w[1], -w[2]};
        const double fast = drawnBack * std::min(m_sheets[s].spacing, m_sheets[o].spacing) * h * length(sum) / much;
        if (fast > 0)
            push(points, parts, 5, unit(sum), fast, 0, true);
    }
}

void Meeting::scatter() {
    if (!m_changed)
        return;
    for (size_t s = 0; s < m_sheets.size(); ++s) {
        std::copy(x.begin() + m_from[s], x.begin() + m_from[s] + std::ptrdiff_t(m_sheets[s].x->size()), m_sheets[s].x->begin());
        std::copy(before.begin() + m_from[s], before.begin() + m_from[s] + std::ptrdiff_t(m_sheets[s].before->size()), m_sheets[s].before->begin());
    }
    m_changed = false;
}

bool Meeting::idle() const {
    return m_sheets.size() < 2 && std::none_of(m_careful.begin(), m_careful.end(), [](char one) { return one != 0; });
}

// Whether the first or the second of a pair, given by whether their parts are above nought, lies
// on something that doesn't yield that way.
bool Meeting::isBacked(const int *points, const double *parts, int count, bool first, const Vec &way) const {
    double held = 0, all = 0;
    for (int i = 0; i < count; ++i)
        if ((parts[i] > 0) == first) {
            const Vec &back = m_backed[size_t(points[i])];
            all += std::abs(parts[i]);
            held += dot(back, way) * (first ? -1 : 1) > 0.5 ? std::abs(parts[i]) : 0;
        }
    return held > 0.5 * all;
}

// What lies on another cloth is held up by what that lies on, which pushes only later. Until then
// both have sunk a little, and what is above would keep the speed of that: it never gets
// anywhere, but the air would push against it, and carry a napkin over the table. So from what
// lies on something upward the speed towards it is taken, from one cloth to the next.
void Meeting::calm() {
    for (size_t s = 0; s < m_sheets.size(); ++s)
        std::copy(m_sheets[s].backed->begin(), m_sheets[s].backed->end(), m_backed.begin() + m_from[s]);
    // In a tangle those pushed may lie on each other in a ring, and take their speed from each
    // other for ever: none gets faster by it than the fastest was.
    const auto fast = [&](int p) { return length(x[size_t(p)] - before[size_t(p)]); };
    double fastest = 0;
    for (const Touching &one : m_touching)
        for (int p : one.points)
            fastest = std::max(fastest, fast(p));
    bool more = true;
    for (int again = 0; again < 2 * int(m_sheets.size()) && more; ++again) {
        more = false;
        for (size_t i = 0; i < m_touching.size(); ++i) {
            const Touching &one = m_touching[again % 2 ? m_touching.size() - 1 - i : i];
            const bool under = isBacked(one.points, one.parts, 4, false, one.way), above = isBacked(one.points, one.parts, 4, true, one.way);
            double whole = 0, coming = 0, lightest = 0;
            for (int k = 0; k < 4; ++k) {
                const size_t p = size_t(one.points[k]);
                if (!(one.parts[k] > 0 ? above : under))
                    whole += one.parts[k] * one.parts[k] * light[p], lightest = std::max(lightest, light[p]);
                coming += dot(x[p] - before[p], one.way) * one.parts[k];
            }
            if (under != above)
                for (int k = 0; k < 4; ++k)
                    if ((one.parts[k] > 0) == under && std::abs(one.parts[k]) > 0.2)
                        m_backed[size_t(one.points[k])] = one.way * (under ? 1 : -1);
            if (coming >= 0 || !(whole > 0))
                continue;
            more = more || coming < -1e-3 * m_quick;
            whole = std::max(whole, leastLever * lightest);
            for (int k = 0; k < 4; ++k)
                if (!(one.parts[k] > 0 ? above : under)) {
                    const size_t p = size_t(one.points[k]);
                    before[p] += one.way * (coming * one.parts[k] * light[p] / whole);
                }
            m_changed = true;
        }
    }
    for (const Touching &one : m_touching)
        for (int p : one.points)
            if (const double now = fast(p); now > fastest && light[size_t(p)] > 0)
                before[size_t(p)] = x[size_t(p)] - (x[size_t(p)] - before[size_t(p)]) * (fastest / now);
}

// The first that is held takes the weight of those beside it, and they have less left to rub with
// than they need, while it has more. So what each didn't use is used once all are held.
void Meeting::rub() {
    for (int again = 0; again < 2; ++again)
        for (size_t i = m_touching.size(); i-- > 0;) {
            Touching &one = m_touching[i];
            Vec slid;
            for (int k = 0; k < 4; ++k)
                slid += (x[size_t(one.points[k])] - before[size_t(one.points[k])]) * one.parts[k];
            slid -= one.way * dot(slid, one.way);
            const double far = length(slid), by = std::min(far, one.rubs);
            if (!(by > 0))
                continue;
            one.rubs -= by;
            push(one.points, one.parts, 4, slid * (-1 / far), by, 0, false);
        }
}

void Meeting::keepApart(double h) {
    if (idle())
        return;
    ++m_step;
    m_changed = false;
    gather();
    m_used += h;
    if ((!m_close.empty() || !m_crossings.empty() || std::any_of(m_careful.begin(), m_careful.end(), [](char one) { return one != 0; })) && m_step - m_searched >= (m_crossings.empty() ? 4 : 1) * searchEvery)
        findTangles();
    if (!m_looked || usedUp())
        look(h);
    m_looked = true;
    drawOut(h);
    std::fill(m_near.begin(), m_near.end(), 0);
    // What is pushed in this step goes a little farther than it had come before.
    m_quick = 0;
    m_touching.clear();
    m_work += double(m_close.size());
    m_tooMany = m_tooMany || m_work > mostWork;
    travel(h);
    for (const Sheet &sheet : m_sheets)
        m_quick = std::max(m_quick, 0.1 * sheet.thickness);
    for (const Close &one : m_close)
        hold(one);
    rub();
    // One that another pushes is folded by it, and must not be pushed through itself there.
    for (const Touching &one : m_touching) {
        if (m_of[size_t(one.points[0])] == m_of[size_t(one.points[3])])
            continue;
        for (int p : one.points)
            for (int f : facesOf[size_t(p)])
                for (int q : triangles[size_t(f)])
                    m_tendedAt[size_t(q)] = m_step;
    }
    scatter();
}

// Each point of a zone goes as far as they do in the mean by their weights, or as those of them do that are held.
void Meeting::goTogether(const std::map<int, int> &zone, const std::function<int(int)> &zoneOf) {
    struct Sum {
        Vec far, quick, heldFar, heldQuick;
        double weight = 0, held = 0;
    };
    std::map<int, Sum> sums;
    for (const auto &one : zone) {
        const size_t p = size_t(one.first);
        Sum &sum = sums[zoneOf(one.first)];
        const Vec far = x[p] - m_start[p], quick = x[p] - before[p];
        if (light[p] > 0)
            sum.far += far * (1 / light[p]), sum.quick += quick * (1 / light[p]), sum.weight += 1 / light[p];
        else
            sum.heldFar += far, sum.heldQuick += quick, ++sum.held;
    }
    for (const auto &one : zone) {
        const size_t p = size_t(one.first);
        if (light[p] <= 0)
            continue;
        const Sum &sum = sums[zoneOf(one.first)];
        const double part = sum.held > 0 ? 1 / sum.held : 1 / sum.weight;
        x[p] = m_start[p] + (sum.held > 0 ? sum.heldFar : sum.far) * part;
        before[p] = x[p] - (sum.held > 0 ? sum.heldQuick : sum.quick) * part;
    }
    m_changed = true;
}

void Meeting::check(double h) {
    if (idle())
        return;
    gather();
    if (!m_close.empty()) {
        if (usedUp())
            look(h);
        // First by pushing, a few times. What that doesn't bring about goes on together, all those
        // points as one, and so does what would go through them then: they weren't through each
        // other when the step began, and so aren't after it (Bridson, Fedkiw and Anderson 2002). Were they
        // to stay where they were, all else would go on and tear at them. Few of all pairs can
        // have gone so far, and when some were moved here, others may have.
        std::map<int, int> zone; // Of a point, another that it goes with.
        const auto zoneOf = [&](int p) {
            for (auto at = zone.find(p); at != zone.end() && at->second != p; at = zone.find(p))
                p = at->second;
            return p;
        };
        for (int again = 0; again < 20; ++again) {
            travel(h);
            m_work += double(m_close.size());
            std::vector<int> may;
            for (size_t i = 0; i < m_close.size(); ++i)
                if (m_close[i].far <= 2 * m_farthest && leastOf(m_close[i]) <= 0)
                    may.push_back(int(i));
            bool moved = false, any = !may.empty();
            for (int inner = 0; inner < 8 && any; ++inner) {
                any = false;
                for (int i : may) {
                    const Close &one = m_close[size_t(i)];
                    const Lie now = lieOf(one, x);
                    if (now.flat)
                        continue;
                    const Lie then = lieOf(one, m_start);
                    if (!wentThrough(one, then, now) || leftOut(one))
                        continue;
                    any = moved = true;
                    if (again == 0 && inner < 6 && now.over) {
                        push(now.points, now.parts, 4, now.n * (then.off >= 0 ? 1.0 : -1.0), std::abs(now.off) + 0.1 * one.gap, 0, false);
                        continue;
                    }
                    for (int p : now.points)
                        zone.insert({p, p});
                    for (int k = 1; k < 4; ++k)
                        zone[zoneOf(now.points[k])] = zoneOf(now.points[0]);
                    if (again < 15)
                        continue;
                    // They are caught between some that are held.
                    for (int p : now.points)
                        if (light[size_t(p)] > 0)
                            x[size_t(p)] = before[size_t(p)] = m_start[size_t(p)];
                    m_changed = true;
                }
                if (any && !zone.empty() && again < 15)
                    goTogether(zone, zoneOf);
            }
            if (!moved)
                break;
        }
    }
    calm();
    scatter();
    m_start = x;
    // That is looked for from then on.
    for (size_t a = 0; a < m_sheets.size(); ++a)
        for (size_t b = 0; b < m_sheets.size(); ++b)
            if (m_near[a * m_sheets.size() + b] && !m_careful[a] && !m_careless)
                m_careful[a] = 1, m_clearSince[a] = m_step, m_looked = false;
}

bool Meeting::touches(int sheet) const {
    const auto row = m_near.begin() + std::ptrdiff_t(size_t(sheet) * m_sheets.size());
    return std::any_of(row, row + std::ptrdiff_t(m_sheets.size()), [](char one) { return one != 0; });
}

int Meeting::crossings(int a, int b) const {
    int count = 0;
    for (const auto &[one, other] : {std::pair<int, int>{a, b}, std::pair<int, int>{b, a}}) {
        const std::vector<Vec> &mine = *m_sheets[size_t(one)].x, &its = *m_sheets[size_t(other)].x;
        const auto &faces = *m_sheets[size_t(other)].triangles;
        std::vector<Box> boxes;
        for (const auto &t : faces) {
            Box box;
            for (int p : t)
                box.add(its[size_t(p)]);
            boxes.push_back(box);
        }
        Tree tree;
        tree.build(boxes);
        for (const auto &e : *m_sheets[size_t(one)].edges) {
            Box box;
            box.add(mine[size_t(e[0])]), box.add(mine[size_t(e[1])]);
            bool through = false;
            tree.near(box, [&](int f) {
                const auto &t = faces[size_t(f)];
                through = through || goesThrough(mine[size_t(e[0])], mine[size_t(e[1])], its[size_t(t[0])], its[size_t(t[1])], its[size_t(t[2])]);
            });
            count += through;
        }
        if (a == b)
            break;
    }
    return count;
}

} // namespace physics
