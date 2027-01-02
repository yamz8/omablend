#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "physics.h"

// How particles move, on their own: no scene, no window, no Qt. What of a
// scene they need is handed in as Things (particlescene.h does that).
//
// They don't push each other, so each goes its own way whatever the others do,
// and any number of threads give the same to the bit. Where nothing is hit,
// the air doesn't swirl and nothing is born of them, the place of each at a
// time is worked out at once from when it was born. Else they go step by step
// on one fixed grid of time from the first frame on, and a State is all there
// is to know at a frame: going on from it gives what going on from the start
// does.
//
// Air slows them in proportion to how fast they go through it, so with a drag
// k they fall no faster than gravity / k. A step solves that whole rather than
// a little at a time, so it is exact however long the step.
namespace particlesim {

using physics::Vec;

enum class Hit { Bounce, Stick, Die };
enum class Emit { Surface, Volume, Point };
enum Kind { Own, Splash, Burst, Trail, kinds };

// How those of one kind move.
struct Way {
    bool used = false;
    double life = 1, lifeSpread = 0;
    double speed = 0, speedSpread = 0;
    bool normal = true;   // Along the surface's normal, or else:
    Vec direction;        // One long: of the object's own, in its axes.
    double cone = 0;      // In radians.
    double inherit = 0;
    Vec gravity, wind;
    double drag = 0, turbulence = 0, turbulenceSize = 1;
    Hit onHit = Hit::Bounce;
    double bounce = 0, friction = 0;
    double radius = 0;       // How near they come to what they hit,
    double radiusSpread = 0; // and by how much that differs.
    double spin = 0;         // Turns a second.
    // How many at each hit or end; of a trail, how many a second.
    double many = 0;
};

// Something with a surface, that particles leave or hit: its triangles, and
// how it goes. Points are in its own space, its size in them, where it only
// moves, and in the scene where it bends.
struct Thing {
    enum Goes { Still, Moves, Bends };
    Goes goes = Still;
    std::vector<Vec> points;
    std::vector<std::array<int, 3>> triangles;
};
// Where a Thing is at one frame.
struct Stance {
    physics::Place place;
    std::shared_ptr<const std::vector<Vec>> points; // Of one that bends.
};
// All of them at one frame, in the order of Setup::things.
using Stances = std::vector<Stance>;

struct Setup {
    Way ways[kinds];
    Emit emitFrom = Emit::Surface;
    std::vector<Thing> things;
    // Which of those they leave, always there, and which they hit.
    int emitter = 0;
    std::vector<int> over;
    // How thickly each triangle of the emitter gives them off, by area.
    std::vector<double> thick;
    // The same at each of its corners, or none where all are alike: thick has
    // the middle of the three.
    std::vector<std::array<float, 3>> cornersThick;
    double rate = 0;    // So many a second, for so many seconds, below 0 for ever;
    double lasting = -1;
    std::int64_t count = 0;  // or so many in all over those seconds.
    double frameSeconds = 1.0 / 24;
    std::uint64_t seed = 1;
    std::int64_t most = 1000000; // Alive at once, of all kinds together.
    // Where the things are so many frames after the first. Asked for from one
    // thread, and only of what moves.
    std::function<std::shared_ptr<const Stances>(int frame)> at;
    bool moves = false; // Whether any of them does.
};

struct Grain {
    float place[3], speed[3];
    double born = 0;         // Seconds from the first frame.
    std::uint32_t id = 0;    // What its chances are told by.
    float life = 0;
    float turned = 0;        // How many turns it has made.
    // One that is stuck: the thing, plus 1, and where on it.
    std::uint16_t on = 0;
    std::uint16_t hits = 0;
    std::uint32_t triangle = 0;
    float u = 0, w = 0;
    // One that lies on something: the way up from that, and how nearly it has
    // come to lie flat.
    float up[3] = {0, 1, 0};
    float lies = 0;
};

struct State {
    int frame = 0;
    std::vector<Grain> grains[kinds];
    std::int64_t born = 0, hit = 0; // So far, and how many hits.
    bool crowded = false;    // Whether some weren't born, as there were too many.
    std::size_t bytes() const;
    std::int64_t alive() const;
};

// The number from 0 up to 1 that a particle has for one use of it.
double chance(std::uint64_t seed, std::uint32_t id, std::uint32_t what);
// What chance() is asked for by those that draw them.
enum Use : std::uint32_t { ForSize = 50000, ForColor, ForAxis, ForAxis2, ForPhase, ForShade };

// The speed of air that swirls: how fast it goes is about 1 on the whole, the
// swirls are about 1 across, and as much air comes to every place as leaves it.
Vec swirl(const Vec &at);
// The same without what only some processors can, for tests: to the bit.
Vec swirlOneByOne(const Vec &at);

class Sim {
public:
    explicit Sim(Setup setup, std::size_t mostBytes = std::size_t(256) << 20);

    // Whether each frame can be had without the ones before.
    bool direct() const { return m_direct; }
    // The state so many frames after the first. enough(), when given, is asked
    // now and then: once it says true, what is done so far is kept and null
    // given, and asking again goes on from there.
    std::shared_ptr<const State> at(int frame, const std::function<bool()> &enough = {});
    const Setup &setup() const { return m_setup; }
    // What the kept states and the things' places take.
    std::size_t bytes() const;
    void allow(std::size_t mostBytes);
    // How many steps have been made in all, for tests.
    std::int64_t steps() const { return m_steps; }
    int stepsAFrame() const { return m_parts; }

private:
    struct Walls;
    struct Leaving;
    // What one is born with, of those that go their way undisturbed.
    struct Birth {
        std::int64_t index = -1;
        double born = 0;
        float place[3] = {}, speed[3] = {};
        float life = 0;
    };
    std::shared_ptr<const Stances> stances(int frame);
    std::shared_ptr<const State> directly(int frame, const std::function<bool()> &enough);
    void advance(State *state);
    void thin();
    void forget(int frame);
    std::int64_t bornBefore(double time) const;
    double bornAt(std::int64_t index) const;
    void make(std::int64_t index, const Leaving &from, Grain *grain) const;
    void leave(const Stances &now, const Stances &next, double share, std::uint32_t id, Leaving *leaving) const;
    double radiusOf(const Way &way, std::uint32_t id) const;

    Setup m_setup;
    bool m_direct = false;
    int m_parts = 1;
    std::size_t m_mostBytes;
    std::int64_t m_steps = 0;
    std::vector<double> m_until;   // The emitter's triangles by chance.
    std::vector<Vec> m_inside;     // Points inside it.
    std::shared_ptr<Walls> m_walls;
    std::shared_ptr<const State> m_last;
    std::vector<std::shared_ptr<const State>> m_kept; // By frame.
    std::vector<Birth> m_births;
    int m_every = 4;
    std::vector<std::pair<int, std::shared_ptr<const Stances>>> m_stances;
};

} // namespace particlesim
