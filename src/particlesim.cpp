#include "particlesim.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#define OMABLEND_FOUR_AT_ONCE
#endif

#include "parallel.h"

namespace particlesim {

using physics::Box;
using physics::Mat;
using physics::Quat;

namespace {
constexpr double Pi = 3.14159265358979323846;

// What a particle's own number is told by, besides those a look asks for.
enum Own_ : std::uint32_t { ForBirth, ForLife, ForSpeed, ForCone, ForRound, ForTriangle, ForU, ForW, ForPlace, ForBetween, ForTrail, ForPaint };

std::uint64_t mixed(std::uint64_t x) {
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

Vec lerp(const Vec &a, const Vec &b, double t) { return a + (b - a) * t; }
Vec vec(const float (&f)[3]) { return {double(f[0]), double(f[1]), double(f[2])}; }
void put(const Vec &v, float (&into)[3]) { into[0] = float(v.x), into[1] = float(v.y), into[2] = float(v.z); }

Vec anyAcross(const Vec &n) { return unit(cross(std::abs(n.x) < 0.7 ? Vec{1, 0, 0} : Vec{0, 1, 0}, n), {0, 0, 1}); }

// Where a thing is between two frames: straight from one to the next.
physics::Place between(const physics::Place &a, const physics::Place &b, double t) {
    Quat to = b.turn;
    if (a.turn.w * to.w + a.turn.x * to.x + a.turn.y * to.y + a.turn.z * to.z < 0)
        to = {-to.w, -to.x, -to.y, -to.z};
    const auto mix = [t](double from, double too) { return from + (too - from) * t; };
    return {lerp(a.at, b.at, t), unit(Quat{mix(a.turn.w, to.w), mix(a.turn.x, to.x), mix(a.turn.y, to.y), mix(a.turn.z, to.z)})};
}
Vec placed(const physics::Place &place, const Vec &p) { return place.at + matrix(place.turn) * p; }
Vec unplaced(const physics::Place &place, const Vec &p) { return matrix(place.turn).back(p - place.at); }

// Whether a point of a triangle's plane lies in it, by its shares of the
// second and third corner. A trace more than in it, so that nothing slips
// through between two triangles.
bool within(const Vec &p, const Vec &a, const Vec &b, const Vec &c, double *u, double *w) {
    const Vec ab = b - a, ac = c - a, ap = p - a;
    const double bb = dot(ab, ab), bc = dot(ab, ac), cc = dot(ac, ac), pb = dot(ap, ab), pc = dot(ap, ac);
    const double all = bb * cc - bc * bc;
    if (!(all > 0))
        return false;
    *u = (cc * pb - bc * pc) / all, *w = (bb * pc - bc * pb) / all;
    constexpr double trace = 1e-6;
    return *u >= -trace && *w >= -trace && *u + *w <= 1 + trace;
}
} // namespace

double chance(std::uint64_t seed, std::uint32_t id, std::uint32_t what) {
    return double(mixed(seed * 0x9e3779b97f4a7c15ull + (std::uint64_t(id) << 20 ^ what) * 0xd6e8feb86659fd93ull + 0x2545f4914f6cdd1dull) >> 11) * 0x1p-53;
}

namespace {
// Perlin's gradient noise, three of them at once, and how each changes along x,
// y and z. Each lattice point has one of 16 gradients for each.
void noiseSlopes(const Vec &at, double (&slopes)[3][3]) {
    const double fx = std::floor(at.x), fy = std::floor(at.y), fz = std::floor(at.z);
    const auto cell = [](double f) { return std::uint64_t(std::int64_t(std::clamp(f, -1e15, 1e15))); };
    const std::uint64_t cx = cell(fx), cy = cell(fy), cz = cell(fz);
    const double t[3] = {at.x - fx, at.y - fy, at.z - fz};
    double fade[3], slope[3];
    for (int a = 0; a < 3; ++a) {
        fade[a] = t[a] * t[a] * t[a] * (t[a] * (t[a] * 6 - 15) + 10);
        slope[a] = 30 * t[a] * t[a] * (t[a] * (t[a] - 2) + 1);
    }
    for (auto &row : slopes)
        for (double &one : row)
            one = 0;
    static constexpr double ways[16][3] = {{1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1}, {-1, 0, 1}, {1, 0, -1}, {-1, 0, -1},
                                           {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}, {1, 1, 0}, {0, -1, 1}, {-1, 1, 0}, {0, -1, -1}};
    for (int corner = 0; corner < 8; ++corner) {
        const int i[3] = {corner & 1, corner >> 1 & 1, corner >> 2 & 1};
        const std::uint64_t hash = mixed((cx + std::uint64_t(i[0])) * 0x9e3779b97f4a7c15ull ^ (cy + std::uint64_t(i[1])) * 0xc2b2ae3d27d4eb4full
                                         ^ (cz + std::uint64_t(i[2])) * 0x165667b19e3779f9ull);
        double share[3], bend[3], off[3];
        for (int a = 0; a < 3; ++a) {
            share[a] = i[a] ? fade[a] : 1 - fade[a];
            bend[a] = i[a] ? slope[a] : -slope[a];
            off[a] = t[a] - i[a];
        }
        const double whole = share[0] * share[1] * share[2];
        const double changes[3] = {bend[0] * share[1] * share[2], share[0] * bend[1] * share[2], share[0] * share[1] * bend[2]};
        for (int n = 0; n < 3; ++n) {
            const double *g = ways[hash >> (n * 4) & 15];
            const double value = g[0] * off[0] + g[1] * off[1] + g[2] * off[2];
            for (int a = 0; a < 3; ++a)
                slopes[n][a] += changes[a] * value + whole * g[a];
        }
    }
}

// The curl of three noises, which nothing can flow out of, by what makes it 1
// on the whole.
Vec curl(const double (&d)[3][3]) {
    constexpr double even = 0.66;
    return Vec{d[2][1] - d[1][2], d[0][2] - d[2][0], d[1][0] - d[0][1]} * even;
}

#ifdef OMABLEND_FOUR_AT_ONCE
// The same noise with four of a cell's corners worked out at once, on the
// processors that can: most of the time of a swirling cloud goes here. Every
// sum is taken in the order noiseSlopes() takes it, and nothing is fused, so
// both give the same to the bit and a scene goes alike on every machine.
__attribute__((target("avx2"))) void noiseSlopesByFour(const Vec &at, double (&slopes)[3][3]) {
    const double fx = std::floor(at.x), fy = std::floor(at.y), fz = std::floor(at.z);
    const auto cell = [](double f) { return std::uint64_t(std::int64_t(std::clamp(f, -1e15, 1e15))); };
    const std::uint64_t cx = cell(fx), cy = cell(fy), cz = cell(fz);
    const double t[3] = {at.x - fx, at.y - fy, at.z - fz};
    double fade[3], slope[3];
    for (int a = 0; a < 3; ++a) {
        fade[a] = t[a] * t[a] * t[a] * (t[a] * (t[a] * 6 - 15) + 10);
        slope[a] = 30 * t[a] * t[a] * (t[a] * (t[a] - 2) + 1);
    }
    const std::uint64_t hx[2] = {cx * 0x9e3779b97f4a7c15ull, (cx + 1) * 0x9e3779b97f4a7c15ull};
    const std::uint64_t hy[2] = {cy * 0xc2b2ae3d27d4eb4full, (cy + 1) * 0xc2b2ae3d27d4eb4full};
    const std::uint64_t hz[2] = {cz * 0x165667b19e3779f9ull, (cz + 1) * 0x165667b19e3779f9ull};
    // What each of the 16 gradients of noiseSlopes() is along x, y and z.
    const __m128i ways[3] = {_mm_setr_epi8(1, -1, 1, -1, 1, -1, 1, -1, 0, 0, 0, 0, 1, 0, -1, 0), _mm_setr_epi8(1, 1, -1, -1, 0, 0, 0, 0, 1, -1, 1, -1, 1, -1, 1, -1),
                             _mm_setr_epi8(0, 0, 0, 0, 1, 1, -1, -1, 1, 1, -1, -1, 0, 1, 0, -1)};
    // Along x every other of the four is the far side, along y the last two.
    const __m256d shareX = _mm256_setr_pd(1 - fade[0], fade[0], 1 - fade[0], fade[0]), bendX = _mm256_setr_pd(-slope[0], slope[0], -slope[0], slope[0]);
    const __m256d shareY = _mm256_setr_pd(1 - fade[1], 1 - fade[1], fade[1], fade[1]), bendY = _mm256_setr_pd(-slope[1], -slope[1], slope[1], slope[1]);
    const __m256d offX = _mm256_setr_pd(t[0], t[0] - 1, t[0], t[0] - 1), offY = _mm256_setr_pd(t[1], t[1], t[1] - 1, t[1] - 1);
    const __m256d bendXY = _mm256_mul_pd(bendX, shareY), shareBendXY = _mm256_mul_pd(shareX, bendY), shareXY = _mm256_mul_pd(shareX, shareY);
    __m256d sums[3] = {_mm256_setzero_pd(), _mm256_setzero_pd(), _mm256_setzero_pd()};
    for (int far = 0; far < 2; ++far) {
        const __m256d shareZ = _mm256_set1_pd(far ? fade[2] : 1 - fade[2]), bendZ = _mm256_set1_pd(far ? slope[2] : -slope[2]), offZ = _mm256_set1_pd(t[2] - far);
        const __m256d whole = _mm256_mul_pd(shareXY, shareZ);
        const __m256d changeX = _mm256_mul_pd(bendXY, shareZ), changeY = _mm256_mul_pd(shareBendXY, shareZ), changeZ = _mm256_mul_pd(shareXY, bendZ);
        const auto hash = [&](int i, int j) { return int(mixed(hx[i] ^ hy[j] ^ hz[far])); };
        const __m128i hashes = _mm_setr_epi32(hash(0, 0), hash(1, 0), hash(0, 1), hash(1, 1));
        for (int n = 0; n < 3; ++n) {
            // Which gradient each has, as the lowest byte of its number; the
            // other three are told to give nothing.
            const __m128i which = _mm_or_si128(_mm_and_si128(_mm_srl_epi32(hashes, _mm_cvtsi32_si128(n * 4)), _mm_set1_epi32(15)), _mm_set1_epi32(int(0x80808000u)));
            __m256d g[3];
            for (int a = 0; a < 3; ++a)
                g[a] = _mm256_cvtepi32_pd(_mm_srai_epi32(_mm_slli_epi32(_mm_shuffle_epi8(ways[a], which), 24), 24));
            const __m256d value = _mm256_add_pd(_mm256_add_pd(_mm256_mul_pd(g[0], offX), _mm256_mul_pd(g[1], offY)), _mm256_mul_pd(g[2], offZ));
            const __m256d x = _mm256_add_pd(_mm256_mul_pd(changeX, value), _mm256_mul_pd(whole, g[0]));
            const __m256d y = _mm256_add_pd(_mm256_mul_pd(changeY, value), _mm256_mul_pd(whole, g[1]));
            const __m256d z = _mm256_add_pd(_mm256_mul_pd(changeZ, value), _mm256_mul_pd(whole, g[2]));
            // Corner by corner, as x, y and z of each.
            const __m256d xy02 = _mm256_unpacklo_pd(x, y), xy13 = _mm256_unpackhi_pd(x, y), z02 = _mm256_unpacklo_pd(z, z), z13 = _mm256_unpackhi_pd(z, z);
            sums[n] = _mm256_add_pd(sums[n], _mm256_permute2f128_pd(xy02, z02, 0x20));
            sums[n] = _mm256_add_pd(sums[n], _mm256_permute2f128_pd(xy13, z13, 0x20));
            sums[n] = _mm256_add_pd(sums[n], _mm256_permute2f128_pd(xy02, z02, 0x31));
            sums[n] = _mm256_add_pd(sums[n], _mm256_permute2f128_pd(xy13, z13, 0x31));
        }
    }
    for (int n = 0; n < 3; ++n) {
        double four[4];
        _mm256_storeu_pd(four, sums[n]);
        for (int a = 0; a < 3; ++a)
            slopes[n][a] = four[a];
    }
}
#endif
} // namespace

Vec swirlOneByOne(const Vec &at) {
    double d[3][3];
    noiseSlopes(at, d);
    return curl(d);
}

Vec swirl(const Vec &at) {
#ifdef OMABLEND_FOUR_AT_ONCE
    static const bool four = __builtin_cpu_supports("avx2");
    if (four) {
        double d[3][3];
        noiseSlopesByFour(at, d);
        return curl(d);
    }
#endif
    return swirlOneByOne(at);
}

std::size_t State::bytes() const {
    std::size_t sum = sizeof(State);
    for (const std::vector<Grain> &kind : grains)
        sum += kind.size() * sizeof(Grain);
    return sum;
}

std::int64_t State::alive() const {
    std::int64_t sum = 0;
    for (const std::vector<Grain> &kind : grains)
        sum += std::int64_t(kind.size());
    return sum;
}

// Where one is born: the place, the way up from there, how fast that goes, and
// when.
struct Sim::Leaving {
    Vec place, normal{0, 1, 0}, goes;
    Quat turn; // The axes a direction is told in.
    double time = 0;
};

// What they hit, made ready for the way from one frame to the next.
struct Sim::Walls {
    struct Wall {
        const Thing *thing = nullptr;
        int number = 0;
        // Of one that is still these are in the scene, of one that moves in
        // its own space, and of one that bends as they are at this frame and
        // at the next.
        std::vector<Vec> now, next, normals;
        physics::Tree tree;
        std::vector<Box> boxes;
        physics::Place from, to;
        Box round; // All of it, all the way.
        bool built = false;
    };
    std::vector<Wall> walls;

    struct Contact {
        double share = 2; // Of the way from p to q.
        int wall = -1, triangle = 0;
        double u = 0, w = 0;
        Vec place, normal, goes;
    };

    void prepare(const Setup &setup, const Stances &now, const Stances &next) {
        for (Wall &wall : walls) {
            const Thing &thing = *wall.thing;
            const auto &stance = now[size_t(wall.number)], &then = next[size_t(wall.number)];
            const size_t count = thing.triangles.size();
            if (thing.goes != Thing::Bends && !wall.built) {
                wall.now = thing.points;
                if (thing.goes == Thing::Still)
                    for (Vec &p : wall.now)
                        p = placed(stance.place, p);
                wall.boxes.assign(count, {});
                wall.normals.resize(count);
                for (size_t i = 0; i < count; ++i) {
                    const auto &t = thing.triangles[i];
                    const Vec &a = wall.now[size_t(t[0])], &b = wall.now[size_t(t[1])], &c = wall.now[size_t(t[2])];
                    wall.normals[i] = unit(cross(b - a, c - a));
                    for (const Vec &p : {a, b, c})
                        wall.boxes[i].add(p);
                    wall.round.add(wall.boxes[i]);
                }
                wall.tree.build(wall.boxes);
                wall.built = true;
            }
            if (thing.goes == Thing::Moves) {
                wall.from = stance.place, wall.to = then.place;
                // As far as its farthest point goes about its origin.
                double reach = 0;
                for (const Vec &p : thing.points)
                    reach = std::max(reach, dot(p, p));
                wall.round = Box();
                for (const Vec &at : {wall.from.at, wall.to.at})
                    wall.round.add(at);
                wall.round.grow(std::sqrt(reach));
            } else if (thing.goes == Thing::Bends) {
                wall.now = *stance.points, wall.next = *then.points;
                wall.boxes.assign(count, {});
                wall.round = Box();
                for (size_t i = 0; i < count; ++i) {
                    for (const int corner : thing.triangles[i]) {
                        wall.boxes[i].add(wall.now[size_t(corner)]);
                        wall.boxes[i].add(wall.next[size_t(corner)]);
                    }
                    wall.round.add(wall.boxes[i]);
                }
                if (wall.built)
                    wall.tree.refit(wall.boxes);
                else
                    wall.tree.build(wall.boxes);
                wall.built = true;
            }
        }
        frameSeconds = setup.frameSeconds;
    }
    double frameSeconds = 1;

    // The way a point of one goes at a time, in units a second.
    Vec pace(const Wall &wall, int triangle, double u, double w, const Vec &own, double when) const {
        if (wall.thing->goes == Thing::Still)
            return {};
        if (wall.thing->goes == Thing::Moves) {
            const double a = std::max(0.0, when - 0.02), b = std::min(1.0, when + 0.02);
            return (placed(between(wall.from, wall.to, b), own) - placed(between(wall.from, wall.to, a), own)) * (1 / ((b - a) * frameSeconds));
        }
        const auto &t = wall.thing->triangles[size_t(triangle)];
        const auto moved = [&](int corner) { return wall.next[size_t(corner)] - wall.now[size_t(corner)]; };
        return (moved(t[0]) * (1 - u - w) + moved(t[1]) * u + moved(t[2]) * w) * (1 / frameSeconds);
    }

    // What one so large meets first from p to q, between two times that are
    // shares of the frame.
    //
    // Its middle never goes through a triangle: what isn't stopped where it is
    // as near as its radius, as over an edge, is where its middle would go
    // through. A wall that moves is stood still for this by looking from it,
    // and so can't be passed however fast it goes.
    Contact first(const Vec &p, const Vec &q, double from, double to, double radius) const {
        Contact best;
        Box way;
        way.add(p), way.add(q);
        way.grow(radius);
        for (size_t k = 0; k < walls.size(); ++k) {
            const Wall &wall = walls[k];
            if (!wall.round.meets(way))
                continue;
            if (wall.thing->goes == Thing::Bends)
                bending(wall, int(k), p, q, from, to, radius, way, &best);
            else
                stiff(wall, int(k), p, q, from, to, radius, way, &best);
        }
        return best;
    }

private:
    static constexpr double slack = 0.02;

    void stiff(const Wall &wall, int number, const Vec &p, const Vec &q, double from, double to, double radius, Box way, Contact *best) const {
        const bool moves = wall.thing->goes == Thing::Moves;
        Vec a = p, b = q;
        if (moves) {
            a = unplaced(between(wall.from, wall.to, from), p), b = unplaced(between(wall.from, wall.to, to), q);
            way = Box();
            way.add(a), way.add(b);
            way.grow(radius);
        }
        const Vec go = b - a;
        double found = best->share;
        int triangle = -1;
        double u = 0, w = 0;
        Vec normal;
        wall.tree.near(way, [&](int i) {
            const auto &t = wall.thing->triangles[size_t(i)];
            const Vec &c0 = wall.now[size_t(t[0])], &c1 = wall.now[size_t(t[1])], &c2 = wall.now[size_t(t[2])];
            Vec n = wall.normals[size_t(i)];
            double begins = dot(a - c0, n), nears = -dot(go, n);
            if (begins < 0 || (begins == 0 && nears < 0))
                n = -n, begins = -begins, nears = -nears;
            if (!(nears > 0) || begins - nears >= radius * (1 - slack))
                return;
            const double share = std::max(0.0, (begins - radius) / nears);
            // Of two met at once the first in the list, in whatever order the tree has them.
            if (share > found || (share == found && triangle >= 0 && i > triangle))
                return;
            double tu = 0, tw = 0;
            if (!within(a + go * share - n * dot(a + go * share - c0, n), c0, c1, c2, &tu, &tw)
                && !(begins <= nears && within(a + go * (begins / nears), c0, c1, c2, &tu, &tw)))
                return;
            found = share, triangle = i, u = tu, w = tw, normal = n;
        });
        if (triangle < 0)
            return;
        best->share = found, best->wall = number, best->triangle = triangle, best->u = u, best->w = w;
        const Vec own = a + go * found;
        best->normal = normal, best->place = own, best->goes = {};
        if (moves) {
            const double when = from + (to - from) * found;
            const physics::Place place = between(wall.from, wall.to, when);
            best->place = placed(place, own);
            best->normal = matrix(place.turn) * normal;
            best->goes = pace(wall, triangle, u, w, own - normal * radius, when);
        }
    }

    void bending(const Wall &wall, int number, const Vec &p, const Vec &q, double from, double to, double radius, const Box &way, Contact *best) const {
        wall.tree.near(way, [&](int i) {
            const auto &t = wall.thing->triangles[size_t(i)];
            const auto corner = [&](int c, double share) {
                return lerp(wall.now[size_t(t[size_t(c)])], wall.next[size_t(t[size_t(c)])], from + (to - from) * share);
            };
            // How far off its plane at a share of the way, on the side it
            // began on.
            double side = 1;
            Vec n;
            const auto off = [&](double share) {
                const Vec c0 = corner(0, share);
                n = unit(cross(corner(1, share) - c0, corner(2, share) - c0)) * side;
                return dot(lerp(p, q, share) - c0, n);
            };
            const auto inside = [&](double share, double *u, double *w) {
                const Vec c0 = corner(0, share), at = lerp(p, q, share);
                return within(at - n * dot(at - c0, n), c0, corner(1, share), corner(2, share), u, w);
            };
            if (off(0) < 0)
                side = -1;
            constexpr int looks = 4;
            double before = off(0), begin = 0;
            const double start = before;
            for (int k = 1; k <= looks; ++k) {
                const double end = double(k) / looks, after = off(end);
                if (after < before && after < radius * (1 - slack)) {
                    const auto comes = [&](double depth) {
                        double low = begin, high = end;
                        if (off(low) <= depth)
                            return low;
                        for (int halved = 0; halved < 30; ++halved) {
                            const double middle = (low + high) / 2;
                            (off(middle) > depth ? low : high) = middle;
                        }
                        return low;
                    };
                    double u = 0, w = 0;
                    const double share = start < radius && begin == 0 ? 0 : comes(radius);
                    off(share);
                    bool met = inside(share, &u, &w);
                    if (!met && after <= 0) {
                        off(comes(0));
                        met = inside(comes(0), &u, &w);
                        off(share);
                    }
                    if (met) {
                        if (share < best->share || (share == best->share && best->wall == number && i < best->triangle)) {
                            best->share = share, best->wall = number, best->triangle = i, best->u = u, best->w = w;
                            best->place = lerp(p, q, share), best->normal = n;
                            best->goes = pace(wall, i, u, w, {}, 0);
                        }
                        return;
                    }
                }
                // Gone past the plane beside the triangle, it is on the other side.
                if (after < 0)
                    side = -side, before = off(end);
                else
                    before = after;
                begin = end;
            }
        });
    }
};

namespace {
Setup madeReady(Setup setup) {
    for (Way &way : setup.ways)
        way.direction = unit(way.direction);
    return setup;
}
} // namespace

Sim::Sim(Setup setup, std::size_t mostBytes) : m_setup(madeReady(std::move(setup))), m_mostBytes(mostBytes), m_walls(std::make_shared<Walls>()) {
    const Way &own = m_setup.ways[Own];
    m_direct = m_setup.over.empty() && own.turbulence <= 0 && !m_setup.ways[Splash].used && !m_setup.ways[Burst].used && !m_setup.ways[Trail].used;
    // Short enough steps that a fall is as good as the curve it is, where it
    // meets things, and that a swirl isn't stepped over.
    double step = m_setup.over.empty() ? 1.0 / 48 : 1.0 / 96;
    for (const Way &way : m_setup.ways)
        if (way.used && way.turbulence > 0)
            step = std::min(step, std::max(0.25 * way.turbulenceSize / way.turbulence, 1.0 / 480));
    m_parts = std::clamp(int(std::ceil(m_setup.frameSeconds / step - 1e-6)), 1, 20);
    for (int number : m_setup.over) {
        Walls::Wall wall;
        wall.number = number;
        m_walls->walls.push_back(std::move(wall));
    }
    for (Walls::Wall &wall : m_walls->walls)
        wall.thing = &m_setup.things[size_t(wall.number)];

    if (m_setup.things.empty())
        return;
    // By area where they are at first, and by how thickly each is given.
    const Thing &emitter = m_setup.things[size_t(m_setup.emitter)];
    std::shared_ptr<const Stances> first = stances(0);
    const std::vector<Vec> &points = emitter.goes == Thing::Bends ? *(*first)[size_t(m_setup.emitter)].points : emitter.points;
    double until = 0;
    m_until.reserve(emitter.triangles.size());
    for (size_t i = 0; i < emitter.triangles.size(); ++i) {
        const auto &t = emitter.triangles[i];
        const Vec &a = points[size_t(t[0])], &b = points[size_t(t[1])], &c = points[size_t(t[2])];
        const double area = length(cross(b - a, c - a)) / 2;
        until += std::isfinite(area) ? area * (i < m_setup.thick.size() ? m_setup.thick[i] : 1) : 0;
        m_until.push_back(until);
    }
    if (m_setup.emitFrom != Emit::Volume || emitter.goes == Thing::Bends)
        return;
    // Places inside it, by trying many in its box: inside is where a line out
    // to the side goes through the surface an odd number of times.
    std::vector<Box> boxes(emitter.triangles.size());
    Box all;
    for (size_t i = 0; i < boxes.size(); ++i)
        for (int corner : emitter.triangles[i])
            boxes[i].add(points[size_t(corner)]), all.add(points[size_t(corner)]);
    physics::Tree tree;
    tree.build(boxes);
    constexpr int wanted = 1 << 16, batch = 1 << 16, most = 40;
    for (int tried = 0; tried < most && int(m_inside.size()) < wanted && !boxes.empty(); ++tried) {
        std::vector<Vec> places(batch);
        std::vector<char> inside(batch, 0);
        inRuns(batch, 4000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                const auto id = std::uint32_t(tried * batch + int(i));
                Vec &p = places[size_t(i)];
                for (int axis = 0; axis < 3; ++axis)
                    p[axis] = all.low[axis] + (all.high[axis] - all.low[axis]) * chance(m_setup.seed ^ 0x51ed27, id, std::uint32_t(axis));
                Box line;
                line.add(p), line.add(Vec{all.high.x, p.y, p.z});
                int crossed = 0;
                tree.near(line, [&](int t) {
                    const auto &corners = emitter.triangles[size_t(t)];
                    const Vec *c[3] = {&points[size_t(corners[0])], &points[size_t(corners[1])], &points[size_t(corners[2])]};
                    // Seen from the side: whether p lies in it there, each
                    // edge belonging to one of the two that share it.
                    bool in = false;
                    for (int k = 0; k < 3; ++k) {
                        const Vec &a = *c[k], &b = *c[(k + 1) % 3];
                        if ((a.z > p.z) != (b.z > p.z) && p.y < (b.y - a.y) * (p.z - a.z) / (b.z - a.z) + a.y)
                            in = !in;
                    }
                    if (!in)
                        return;
                    const Vec n = cross(*c[1] - *c[0], *c[2] - *c[0]);
                    if (n.x != 0 && c[0]->x + (n.y * (c[0]->y - p.y) + n.z * (c[0]->z - p.z)) / n.x > p.x)
                        ++crossed;
                });
                inside[size_t(i)] = crossed % 2;
            }
        });
        for (int i = 0; i < batch && int(m_inside.size()) < wanted; ++i)
            if (inside[size_t(i)])
                m_inside.push_back(places[size_t(i)]);
    }
}

std::shared_ptr<const Stances> Sim::stances(int frame) {
    if (!m_setup.moves)
        frame = 0;
    const auto at = std::lower_bound(m_stances.begin(), m_stances.end(), frame, [](const auto &one, int f) { return one.first < f; });
    if (at != m_stances.end() && at->first == frame)
        return at->second;
    auto made = m_setup.at ? m_setup.at(frame) : std::make_shared<const Stances>(m_setup.things.size());
    m_stances.insert(at, {frame, made});
    return made;
}

// How many of its own are born before a time, near enough: none after it is
// left out, and at most one too many counted.
std::int64_t Sim::bornBefore(double time) const {
    if (time < 0)
        return 0;
    const double rate = m_setup.count > 0 ? (m_setup.lasting > 0 ? double(m_setup.count) / m_setup.lasting : 0) : m_setup.rate;
    const std::int64_t last = m_setup.count > 0 ? m_setup.count : m_setup.lasting >= 0 ? std::int64_t(m_setup.lasting * rate + 1e-6) : std::numeric_limits<std::int64_t>::max();
    if (m_setup.count > 0 && !(rate > 0))
        return last;
    return std::min(last, std::int64_t(time * rate) + 1);
}

double Sim::bornAt(std::int64_t index) const {
    const double rate = m_setup.count > 0 ? (m_setup.lasting > 0 ? double(m_setup.count) / m_setup.lasting : 0) : m_setup.rate;
    // Each at a time of its own within its turn, so a stream has no beat.
    return rate > 0 ? (double(index) + 0.999 * chance(m_setup.seed, std::uint32_t(index), ForBirth)) / rate : 0;
}

namespace {
// Off a way by up to so much, every direction within that as likely.
Vec spread(const Vec &way, double cone, double u, double v) {
    if (cone <= 0)
        return way;
    const double up = 1 - u * (1 - std::cos(cone)), side = std::sqrt(std::max(0.0, 1 - up * up));
    const Vec a = anyAcross(way), b = cross(way, a);
    return way * up + a * (side * std::cos(2 * Pi * v)) + b * (side * std::sin(2 * Pi * v));
}

double lifeOf(const Way &way, std::uint64_t seed, std::uint32_t id) {
    return std::max(1e-3, way.life * (1 + way.lifeSpread * (2 * chance(seed, id, ForLife) - 1)));
}

// Sets one off on its way.
void begin(const Way &way, std::uint64_t seed, const Vec &place, const Vec &normal, const Vec &goes, const Quat &turn, double time, Grain *grain) {
    const std::uint32_t id = grain->id;
    const Vec along = way.normal ? normal : matrix(turn) * way.direction;
    const double speed = way.speed * (1 + way.speedSpread * (2 * chance(seed, id, ForSpeed) - 1));
    put(place, grain->place);
    put(spread(along, way.cone, chance(seed, id, ForCone), chance(seed, id, ForRound)) * speed + goes * way.inherit, grain->speed);
    grain->born = time;
    grain->life = float(lifeOf(way, seed, id));
}

// How much of its speed through the air one has left after a while. Nearly all
// of them go the same while, a step, so that one is kept.
struct Slowing {
    double h = -1, left = 1;
    double after(double k, double time) {
        if (time != h)
            h = time, left = std::exp(-k * time);
        return left;
    }
};

// Where one that nothing stops comes to in a while, where the air goes so.
void fly(const Way &way, const Vec &air, double h, const Vec &p, const Vec &v, Vec *q, Vec *w, Slowing *slowing) {
    const double k = way.drag;
    if (k * h < 1e-6) {
        // Air as good as none: as in a vacuum, less the little it takes.
        const Vec pull = way.gravity + (air - v) * k;
        *w = v + pull * h;
        *q = p + v * h + pull * (h * h / 2);
        return;
    }
    const Vec last = air + way.gravity * (1 / k), over = v - last;
    const double left = slowing->after(k, h);
    *w = last + over * left;
    *q = p + last * h + over * ((1 - left) / k);
}
} // namespace

// Where its own of that number is born, and all it is born with.
void Sim::make(std::int64_t index, const Leaving &from, Grain *grain) const {
    grain->id = std::uint32_t(index);
    begin(m_setup.ways[Own], m_setup.seed, from.place, from.normal, from.goes, from.turn, from.time, grain);
}

std::shared_ptr<const State> Sim::directly(int frame, const std::function<bool()> &enough) {
    const Way &way = m_setup.ways[Own];
    const double now = frame * m_setup.frameSeconds, longest = way.life * (1 + way.lifeSpread);
    // Where the emitter was as each of them was born.
    int first = 0;
    std::vector<std::shared_ptr<const Stances>> places;
    if (m_setup.moves) {
        first = std::max(0, int(std::floor((now - longest) / m_setup.frameSeconds)));
        if (m_setup.lasting >= 0 && m_setup.lasting < now)
            first = std::min(first, int(m_setup.lasting / m_setup.frameSeconds));
        const int last = m_setup.lasting >= 0 ? std::min(frame, int(m_setup.lasting / m_setup.frameSeconds) + 1) : frame;
        for (int f = first; f <= std::max(first, last) + 1; ++f) {
            places.push_back(stances(f));
            if (enough && f % 4 == 3 && enough())
                return nullptr;
        }
    } else {
        places = {stances(0)};
    }
    auto state = std::make_shared<State>();
    state->frame = frame;
    const std::int64_t end = bornBefore(now), begins = std::clamp<std::int64_t>(bornBefore(now - longest) - 2, 0, end);
    state->born = end;
    // What each is born with is the same at every frame, and takes most of the
    // time, so it is kept where there is room: each in the place its number has
    // going round and round, as those of a stream are ever others.
    const auto range = size_t(end - begins);
    if (m_births.size() < range && (range + range / 4) * sizeof(Birth) <= m_mostBytes)
        m_births.assign(range + range / 4, {});
    const bool keeps = range > 0 && m_births.size() >= range;
    const auto birth = [&](std::int64_t index) {
        Birth *kept = keeps ? &m_births[size_t(index) % m_births.size()] : nullptr;
        if (kept && kept->index == index)
            return *kept;
        Leaving leaving;
        leaving.time = bornAt(index);
        const double at = leaving.time / m_setup.frameSeconds - first;
        const size_t step = places.size() < 2 ? 0 : std::min(size_t(std::max(0.0, at)), places.size() - 2);
        leave(*places[step], *places[places.size() < 2 ? 0 : step + 1], places.size() < 2 ? 0 : std::clamp(at - double(step), 0.0, 1.0), std::uint32_t(index), &leaving);
        Grain grain;
        make(index, leaving, &grain);
        const Birth made{index, grain.born, {grain.place[0], grain.place[1], grain.place[2]}, {grain.speed[0], grain.speed[1], grain.speed[2]}, grain.life};
        if (kept)
            *kept = made;
        return made;
    };
    // Those not born yet or gone are passed over without asking for more.
    const auto isThere = [&](std::int64_t index) {
        const double age = now - bornAt(index);
        return !(age < 0 || age >= lifeOf(way, m_setup.seed, std::uint32_t(index)));
    };
    std::vector<std::int64_t> there(size_t(mostRuns()) + 1, 0);
    inRuns(qsizetype(range), 2000, [&](qsizetype from, qsizetype to, int run) {
        std::int64_t count = 0;
        for (qsizetype i = from; i < to; ++i)
            count += isThere(begins + i);
        there[size_t(run) + 1] = count;
    });
    for (size_t run = 1; run < there.size(); ++run)
        there[run] += there[run - 1];
    std::vector<Grain> &all = state->grains[Own];
    all.resize(size_t(there.back()));
    inRuns(qsizetype(range), 2000, [&](qsizetype from, qsizetype to, int run) {
        Grain *out = all.data() + there[size_t(run)];
        Slowing slowing;
        for (qsizetype i = from; i < to; ++i) {
            const std::int64_t index = begins + i;
            if (!isThere(index))
                continue;
            const Birth one = birth(index);
            const double age = now - one.born;
            Grain &grain = *out++;
            grain.id = std::uint32_t(index);
            grain.born = one.born, grain.life = one.life;
            Vec p, v;
            fly(way, way.wind, age, vec(one.place), vec(one.speed), &p, &v, &slowing);
            put(p, grain.place), put(v, grain.speed);
            grain.turned = float(way.spin * age);
        }
    });
    if (std::int64_t(all.size()) > m_setup.most)
        all.resize(size_t(m_setup.most)), state->crowded = true;
    return state;
}

// Where on the emitter one of its own leaves from, between two frames.
void Sim::leave(const Stances &now, const Stances &next, double share, std::uint32_t id, Leaving *leaving) const {
    if (m_setup.things.empty())
        return;
    const Thing &thing = m_setup.things[size_t(m_setup.emitter)];
    const Stance &a = now[size_t(m_setup.emitter)], &b = next[size_t(m_setup.emitter)];
    const physics::Place place = thing.goes == Thing::Still ? a.place : between(a.place, b.place, share);
    leaving->turn = place.turn;
    const double second = 1 / m_setup.frameSeconds;
    // A point of its surface, in its own space or, where it bends, in the
    // scene, at this frame and the next.
    Vec here, there, normal;
    const auto onSurface = [&](std::uint32_t use) {
        size_t i = 0;
        double u = 0, w = 0;
        // Again where the paint is thinner than elsewhere on the triangle.
        for (std::uint32_t tried = 0; tried < 16; ++tried, use += 100) {
            const double picked = chance(m_setup.seed, id, ForTriangle + use) * (m_until.empty() ? 0 : m_until.back());
            i = std::min(size_t(std::upper_bound(m_until.begin(), m_until.end(), picked) - m_until.begin()), m_until.size() - 1);
            const double r = std::sqrt(chance(m_setup.seed, id, ForU + use)), s = chance(m_setup.seed, id, ForW + use);
            u = r * (1 - s), w = r * s;
            if (i >= m_setup.cornersThick.size())
                break;
            const auto &thick = m_setup.cornersThick[i];
            const double here = double(thick[0]) * (1 - u - w) + double(thick[1]) * u + double(thick[2]) * w;
            if (chance(m_setup.seed, id, ForPaint + use) * double(std::max({thick[0], thick[1], thick[2]})) < here)
                break;
        }
        const auto &t = thing.triangles[i];
        const auto of = [&](const std::vector<Vec> &points) {
            return points[size_t(t[0])] * (1 - u - w) + points[size_t(t[1])] * u + points[size_t(t[2])] * w;
        };
        const auto up = [&](const std::vector<Vec> &points) {
            return unit(cross(points[size_t(t[1])] - points[size_t(t[0])], points[size_t(t[2])] - points[size_t(t[0])]));
        };
        if (thing.goes == Thing::Bends) {
            here = of(*a.points), there = of(*b.points);
            normal = unit(lerp(up(*a.points), up(*b.points), share));
        } else {
            here = there = of(thing.points);
            normal = up(thing.points);
        }
    };
    if (m_setup.emitFrom == Emit::Point || (m_until.empty() && m_inside.empty())) {
        if (thing.goes == Thing::Bends)
            here = a.place.at, there = b.place.at;
    } else if (m_setup.emitFrom == Emit::Volume && thing.goes != Thing::Bends) {
        if (!m_inside.empty())
            here = there = m_inside[std::min(size_t(chance(m_setup.seed, id, ForPlace) * double(m_inside.size())), m_inside.size() - 1)];
    } else {
        onSurface(0);
        // Inside one that bends is somewhere between two places on its skin.
        if (m_setup.emitFrom == Emit::Volume) {
            const Vec one = here, other = there;
            const double way = chance(m_setup.seed, id, ForBetween);
            onSurface(10000);
            here = lerp(one, here, way), there = lerp(other, there, way);
            normal = {0, 1, 0};
        }
    }
    if (thing.goes == Thing::Bends) {
        leaving->place = lerp(here, there, share), leaving->normal = normal;
        leaving->goes = (there - here) * second;
    } else {
        leaving->place = placed(place, here);
        leaving->normal = m_setup.emitFrom == Emit::Surface ? matrix(place.turn) * normal : Vec{0, 1, 0};
        if (thing.goes == Thing::Moves && m_setup.ways[Own].inherit != 0)
            leaving->goes = (placed(b.place, here) - placed(a.place, here)) * second;
    }
    // Clear of the surface, where that is one of those they hit.
    if (m_setup.emitFrom == Emit::Surface && std::find(m_setup.over.begin(), m_setup.over.end(), m_setup.emitter) != m_setup.over.end())
        leaving->place += leaving->normal * (1.05 * std::max(m_setup.ways[Own].radius, 1e-4));
}

namespace {
// Something that has others born: a hit, an end, or a place on the way.
struct Event {
    Kind kind;
    std::uint32_t id;
    Vec place, normal, goes;
    double time;
};

// Takes out those that have ended, and leaves the others in their order.
void dropEnded(std::vector<Grain> *grains) {
    std::vector<std::pair<size_t, size_t>> kept(size_t(mostRuns()), {0, 0});
    Grain *all = grains->data();
    inRuns(qsizetype(grains->size()), 20000, [&](qsizetype begin, qsizetype end, int run) {
        const Grain *last = std::remove_if(all + begin, all + end, [](const Grain &grain) { return grain.life <= 0; });
        kept[size_t(run)] = {size_t(begin), size_t(last - all)};
    });
    Grain *to = all;
    for (const auto &[begin, end] : kept)
        to = all + begin == to ? all + end : std::copy(all + begin, all + end, to);
    grains->resize(size_t(to - all));
}
} // namespace

void Sim::advance(State *state) {
    const std::shared_ptr<const Stances> now = stances(state->frame), next = stances(state->frame + 1);
    if (!m_walls->walls.empty())
        m_walls->prepare(m_setup, *now, *next);
    const Walls &walls = *m_walls;
    const double frameBegins = state->frame * m_setup.frameSeconds, h = m_setup.frameSeconds / m_parts;

    // Takes one from a time to another within this frame, or to its end, which
    // it tells by a life of 0.
    const auto move = [&](Kind kind, Grain *grain, double from, double to, std::vector<Event> *events, std::int64_t *hits, Slowing *slowing) {
        const Way &way = m_setup.ways[kind];
        const double ends = grain->born + double(grain->life);
        const bool dies = ends <= to;
        const double until = dies ? ends : to, whole = until - from;
        const auto shareAt = [&](double time) { return std::clamp((time - frameBegins) / m_setup.frameSeconds, 0.0, 1.0); };
        const auto tell = [&](Kind what, const Vec &place, const Vec &normal, const Vec &goes, double time, std::uint32_t which) {
            if (kind == Own && m_setup.ways[what].used)
                events->push_back({what, std::uint32_t(mixed((std::uint64_t(grain->id) << 24) ^ (std::uint64_t(which) << 3) ^ std::uint64_t(what))), place, normal, goes, time});
        };
        Vec p = vec(grain->place), v = vec(grain->speed);
        // Stuck, it goes where what it is on goes.
        const auto ride = [&] {
            const Walls::Wall &wall = walls.walls[size_t(grain->on - 1)];
            const double share = shareAt(until);
            const auto &t = wall.thing->triangles[grain->triangle];
            const double u = double(grain->u), w = double(grain->w);
            const auto at = [&](const std::vector<Vec> &points) { return points[size_t(t[0])] * (1 - u - w) + points[size_t(t[1])] * u + points[size_t(t[2])] * w; };
            const double radius = radiusOf(way, grain->id);
            if (wall.thing->goes == Thing::Moves) {
                const physics::Place place = between(wall.from, wall.to, share);
                const Vec up = wall.normals[grain->triangle] * (grain->hits & 0x8000 ? -1.0 : 1.0);
                v = walls.pace(wall, int(grain->triangle), u, w, at(wall.now), share);
                p = placed(place, at(wall.now) + up * radius);
                put(matrix(place.turn) * up, grain->up);
            } else if (wall.thing->goes == Thing::Bends) {
                const auto corner = [&](int c) { return lerp(wall.now[size_t(t[size_t(c)])], wall.next[size_t(t[size_t(c)])], share); };
                const Vec up = unit(cross(corner(1) - corner(0), corner(2) - corner(0))) * (grain->hits & 0x8000 ? -1.0 : 1.0);
                v = walls.pace(wall, int(grain->triangle), u, w, {}, share);
                p = lerp(at(wall.now), at(wall.next), share) + up * radius;
                put(up, grain->up);
            }
        };
        if (grain->on) {
            ride();
            grain->lies = float(std::min(1.0, double(grain->lies) + 8 * whole));
        } else {
            const double radius = walls.walls.empty() ? 0 : radiusOf(way, grain->id);
            // Never nearer than numbers this large can tell.
            const double near = std::max({radius, 1e-4, 1e-5 * std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)})});
            const double rest = 1.5 * length(way.gravity) * h + 0.01;
            double time = from;
            bool held = false;
            Vec up, goes;
            int last = -1;
            const auto trailed = [&](const Vec &a, const Vec &b, double begin, double end) {
                const double many = m_setup.ways[Trail].many;
                if (kind != Own || !m_setup.ways[Trail].used || !(end > begin) || !(many > 0))
                    return;
                const double phase = chance(m_setup.seed, grain->id, ForTrail);
                for (double k = std::ceil((begin - grain->born) * many - phase); (k + phase) / many < end - grain->born; k += 1)
                    if (const double at = grain->born + (k + phase) / many; at >= begin)
                        tell(Trail, lerp(a, b, (at - begin) / (end - begin)), {0, 1, 0}, (b - a) * (1 / (end - begin)), at, std::uint32_t(k));
            };
            constexpr int most = 8;
            bool gone = false;
            for (int turn = 0; until - time > 1e-12; ++turn) {
                const double left = until - time;
                Vec air = way.wind;
                if (way.turbulence > 0) {
                    // The swirls go along with the wind, and change as they do
                    // where there is none.
                    const double middle = time + left / 2;
                    const Vec drift = way.wind * middle + Vec{0.31, 0.47, 0.29} * (way.turbulence * middle);
                    air += swirl((p + v * (left / 2) - drift) * (1 / way.turbulenceSize)) * way.turbulence;
                }
                Vec q, w;
                fly(way, air, left, p, v, &q, &w, slowing);
                if (held) {
                    // On something it goes along it, slowed as hard as it is
                    // pressed on it.
                    Vec along = q - p - goes * left, pace = w - goes;
                    const double into = dot(along, up), presses = dot(pace, up);
                    if (into < 0)
                        along -= up * into;
                    if (presses < 0) {
                        pace -= up * presses;
                        const double speed = length(pace), after = speed > 1e-12 ? std::max(0.0, 1 + way.friction * presses / speed) : 0;
                        pace = pace * after;
                        if (after > 0) {
                            along = along * ((1 + after) / 2);
                        } else {
                            // It stops on the way, or never set off: only as
                            // far as what it had takes it.
                            const Vec had = v - goes, slid = had - up * dot(had, up);
                            along = slid * (left / 2 * std::min(1.0, length(slid) / std::max(1e-12, -way.friction * presses)));
                        }
                    }
                    q = p + goes * left + along, w = goes + pace;
                }
                if (walls.walls.empty()) {
                    trailed(p, q, time, until);
                    p = q, v = w;
                    break;
                }
                const Walls::Contact met = walls.first(p, q, shareAt(time), shareAt(until), near);
                if (met.wall < 0) {
                    trailed(p, q, time, until);
                    p = q, v = w;
                    break;
                }
                const double share = std::clamp(met.share, 0.0, 1.0), at = time + left * share;
                trailed(p, met.place, time, at);
                const Vec came = lerp(v, w, share) - met.goes;
                const double onto = -dot(came, met.normal);
                p = met.place, time = at;
                const auto struck = [&] {
                    ++*hits;
                    const std::uint32_t which = grain->hits & 0x7fff;
                    if (which < 0x7fff)
                        ++grain->hits;
                    tell(Splash, p, met.normal, met.goes + came + met.normal * onto, at, which + 1);
                };
                if (way.onHit != Hit::Bounce) {
                    struck();
                    v = met.goes;
                    put(met.normal, grain->up);
                    if (way.onHit == Hit::Die) {
                        gone = true;
                    } else {
                        const Walls::Wall &wall = walls.walls[size_t(met.wall)];
                        grain->on = std::uint16_t(met.wall + 1), grain->triangle = std::uint32_t(met.triangle);
                        grain->u = float(met.u), grain->w = float(met.w);
                        // On the back of it.
                        const physics::Place place = between(wall.from, wall.to, shareAt(at));
                        Vec front;
                        if (wall.thing->goes == Thing::Bends) {
                            const auto &t = wall.thing->triangles[size_t(met.triangle)];
                            front = cross(wall.now[size_t(t[1])] - wall.now[size_t(t[0])], wall.now[size_t(t[2])] - wall.now[size_t(t[0])]);
                        } else {
                            front = wall.thing->goes == Thing::Moves ? matrix(place.turn) * wall.normals[size_t(met.triangle)] : wall.normals[size_t(met.triangle)];
                        }
                        if (dot(front, met.normal) < 0)
                            grain->hits |= 0x8000;
                        // And along with it for what is left of the step.
                        ride();
                    }
                    break;
                }
                double back = 0;
                Vec slides = came + met.normal * onto;
                if (onto > 0) {
                    back = way.bounce * onto;
                    if (onto > rest)
                        struck();
                    const double speed = length(slides), lost = way.friction * (onto + back);
                    slides = speed > lost ? slides * (1 - lost / speed) : Vec{};
                }
                held = back < rest;
                if (held)
                    back = 0;
                up = met.normal, goes = met.goes, last = met.wall;
                v = met.goes + slides + met.normal * back;
                put(up, grain->up);
                if (turn >= most) {
                    // Caught between several, it goes along with the last.
                    const Walls::Wall &wall = walls.walls[size_t(last)];
                    if (wall.thing->goes == Thing::Moves)
                        p = placed(between(wall.from, wall.to, shareAt(until)), unplaced(between(wall.from, wall.to, shareAt(time)), p));
                    else
                        p += goes * (until - time);
                    v = goes;
                    break;
                }
            }
            const double was = double(grain->lies);
            grain->lies = float(held || way.onHit == Hit::Stick ? std::min(1.0, was + (last >= 0 ? 8 * whole : 0)) : std::max(0.0, was - 8 * whole));
            grain->turned += float(way.spin * whole * (1 - was));
            if (gone) {
                tell(Burst, p, vec(grain->up), v, time, 0);
                put(p, grain->place), put(v, grain->speed);
                grain->life = 0;
                return;
            }
        }
        put(p, grain->place), put(v, grain->speed);
        if (dies) {
            tell(Burst, p, vec(grain->up), v, until, 0);
            grain->life = 0;
        }
    };

    std::vector<std::vector<Event>> told{size_t(mostRuns())};
    std::vector<std::int64_t> hits(size_t(mostRuns()), 0);
    std::vector<char> ended(size_t(mostRuns()), 0);
    bool someEnded[kinds] = {};
    std::vector<Event> events;
    const auto moveAll = [&](Kind kind, std::vector<Grain> *grains, size_t begin, const std::function<double(const Grain &)> &from, double to) {
        const auto one = [&](qsizetype first, qsizetype last, int run) {
            Slowing slowing;
            std::int64_t hit = 0;
            bool gone = false;
            for (qsizetype i = first; i < last; ++i) {
                Grain &grain = (*grains)[begin + size_t(i)];
                move(kind, &grain, from(grain), to, &told[size_t(run)], &hit, &slowing);
                gone = gone || grain.life <= 0;
            }
            hits[size_t(run)] = hit, ended[size_t(run)] = gone;
        };
        inRuns(qsizetype(grains->size() - begin), 1000, one);
        for (size_t run = 0; run < told.size(); ++run) {
            events.insert(events.end(), told[run].begin(), told[run].end());
            told[run].clear();
            state->hit += hits[run], hits[run] = 0;
            someEnded[kind] = someEnded[kind] || ended[run], ended[run] = 0;
        }
    };
    for (int part = 0; part < m_parts; ++part) {
        const double begins = frameBegins + part * h, ends = part + 1 == m_parts ? (state->frame + 1) * m_setup.frameSeconds : begins + h;
        events.clear();
        for (int kind = Own; kind < kinds; ++kind)
            moveAll(Kind(kind), &state->grains[kind], 0, [&](const Grain &) { return begins; }, ends);
        // Those born in this step go what is left of it.
        std::vector<Grain> &own = state->grains[Own];
        const size_t before = own.size();
        std::int64_t room = std::max<std::int64_t>(0, m_setup.most - state->alive());
        const auto born = [&](Grain grain, std::vector<Grain> *into) {
            if (room <= 0) {
                state->crowded = true;
                return;
            }
            --room;
            into->push_back(grain);
        };
        const std::int64_t last = bornBefore(ends);
        for (std::int64_t i = std::max<std::int64_t>(0, bornBefore(begins) - 1); i < last; ++i) {
            const double at = bornAt(i);
            if (at <= begins || at > ends)
                continue;
            Leaving leaving;
            leaving.time = at;
            Grain grain;
            grain.id = std::uint32_t(i);
            leave(*now, *next, std::clamp((at - frameBegins) / m_setup.frameSeconds, 0.0, 1.0), grain.id, &leaving);
            make(i, leaving, &grain);
            born(grain, &own);
            ++state->born;
        }
        const auto atBirth = [](const Grain &grain) { return grain.born; };
        moveAll(Own, &own, before, atBirth, ends);
        // And so do those born of others.
        size_t already[kinds];
        for (int kind = 0; kind < kinds; ++kind)
            already[kind] = state->grains[kind].size();
        for (const Event &event : events) {
            const Way &way = m_setup.ways[event.kind];
            const int many = event.kind == Trail ? 1 : int(way.many);
            // Once there are as many as may be, the rest needn't be tried: the
            // first that finds no room says that some were left out.
            for (int k = 0; k < many && !(room <= 0 && state->crowded); ++k) {
                Grain grain;
                grain.id = std::uint32_t(mixed(std::uint64_t(event.id) << 16 ^ std::uint64_t(k)));
                begin(way, m_setup.seed, event.place, event.normal, event.goes, {}, event.time, &grain);
                born(grain, &state->grains[event.kind]);
            }
        }
        for (int kind = Splash; kind < kinds; ++kind)
            moveAll(Kind(kind), &state->grains[kind], already[kind], atBirth, ends);
        // To look at each of very many takes as long as to move them does, so
        // that is left out where none has ended.
        for (int kind = Own; kind < kinds; ++kind)
            if (std::exchange(someEnded[kind], false))
                dropEnded(&state->grains[kind]);
        ++m_steps;
    }
    ++state->frame;
}

double Sim::radiusOf(const Way &way, std::uint32_t id) const {
    return way.radius * (1 + way.radiusSpread * (2 * chance(m_setup.seed, id, ForSize) - 1));
}

std::shared_ptr<const State> Sim::at(int frame, const std::function<bool()> &enough) {
    if (frame < 0) {
        auto none = std::make_shared<State>();
        none->frame = frame;
        return none;
    }
    if (m_last && m_last->frame == frame)
        return m_last;
    if (m_direct) {
        auto made = directly(frame, enough);
        if (made) {
            m_last = made;
            forget(frame);
        }
        return made;
    }
    // From the nearest that is known before it.
    std::shared_ptr<const State> from = m_last && m_last->frame <= frame ? m_last : nullptr;
    for (const auto &kept : m_kept)
        if (kept->frame <= frame && (!from || kept->frame > from->frame))
            from = kept;
    if (from && from->frame == frame)
        return m_last = from;
    auto state = std::make_shared<State>();
    if (from) {
        *state = *from;
    } else {
        // Those born at the very beginning.
        const std::int64_t last = bornBefore(0);
        const std::shared_ptr<const Stances> first = stances(0);
        std::int64_t many = 0;
        while (many < last && many < m_setup.most && !(bornAt(many) > 0))
            ++many;
        std::vector<Grain> &own = state->grains[Own];
        own.resize(size_t(many));
        inRuns(qsizetype(many), 2000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                Leaving leaving;
                Grain &grain = own[size_t(i)];
                grain.id = std::uint32_t(i);
                leave(*first, *first, 0, grain.id, &leaving);
                make(i, leaving, &grain);
            }
        });
        state->born += many;
    }
    from.reset();
    while (state->frame < frame) {
        advance(state.get());
        if (state->frame % m_every == 0
            && std::none_of(m_kept.begin(), m_kept.end(), [&](const auto &kept) { return kept->frame == state->frame; })) {
            m_kept.push_back(std::make_shared<const State>(*state));
            thin();
        }
        forget(state->frame);
        if (enough && state->frame < frame && enough()) {
            m_last = state;
            return nullptr;
        }
    }
    return m_last = state;
}

// Lets go of where things were at the earliest frames, which are only of use
// again to one that goes back, once they take much.
void Sim::forget(int frame) {
    std::size_t sum = 0;
    size_t keep = m_stances.size();
    while (keep > 0) {
        for (const Stance &stance : *m_stances[keep - 1].second)
            sum += sizeof(Stance) + (stance.points ? stance.points->size() * sizeof(Vec) : 0);
        if (sum > std::size_t(32) << 20 && m_stances[keep - 1].first < frame)
            break;
        --keep;
    }
    m_stances.erase(m_stances.begin(), m_stances.begin() + std::ptrdiff_t(keep));
}

std::size_t Sim::bytes() const {
    std::size_t sum = (m_last ? m_last->bytes() : 0) + m_births.size() * sizeof(Birth);
    for (const auto &kept : m_kept)
        sum += kept->bytes();
    for (const auto &[frame, stances] : m_stances)
        for (const Stance &stance : *stances)
            sum += sizeof(Stance) + (stance.points ? stance.points->size() * sizeof(Vec) : 0);
    return sum;
}

void Sim::allow(std::size_t mostBytes) {
    m_mostBytes = mostBytes;
    if (m_births.size() * sizeof(Birth) > mostBytes)
        m_births = {};
    thin();
}

// Keeps fewer of them, evenly spread, until they fit.
void Sim::thin() {
    const auto taken = [&] {
        std::size_t sum = 0;
        for (const auto &kept : m_kept)
            sum += kept->bytes();
        return sum;
    };
    while (!m_kept.empty() && taken() > m_mostBytes) {
        m_every *= 2;
        m_kept.erase(std::remove_if(m_kept.begin(), m_kept.end(), [&](const auto &kept) { return kept->frame % m_every != 0; }), m_kept.end());
        if (m_every > 1 << 20)
            m_kept.clear();
    }
}

} // namespace particlesim
