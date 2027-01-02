#pragma once

#include <QQuaternion>
#include <QStringList>
#include <QVector3D>
#include <QVector>

#include <array>
#include <functional>
#include <memory>
#include <vector>

#include "animation.h"
#include "particles.h"
#include "particlesim.h"

struct SceneObject;

// Where the particles (particles.h) of a scene are at a frame: what their
// settings and the objects they leave, hit and are copies of come to in the
// simulation (particlesim.h).
//
// What has been worked out is kept for the whole program, so the window, a
// render and `describe` share it, and forgotten when what it goes by is
// another. All of this is for the main thread alone; it uses the others
// itself.

// Those of one kind that one set gives off.
struct ParticleCloud {
    int row = 0;           // The object's,
    int set = 0;           // and which of its sets.
    Particles look;        // What they look like: the set, or what is born of it.
    int seed = 1;
    std::shared_ptr<const particlesim::State> state;
    double time = 0;       // In the simulation's seconds.
    float ahead = 0;       // Seconds past the state, between two frames.
    // Of the object they are copies of: its row, or -1, and its middle in its
    // own space, about which they turn.
    int copied = -1;
    QVector3D middle;
    // That object's own size and turn, which a copy starts from.
    QVector3D scale{1, 1, 1};
    // The colours of the look, linear: those over its life, those each has one
    // of, or the one. Worked out here once, as it takes longer than all the
    // rest of what one of a million looks like.
    std::vector<std::array<float, 3>> colors;
    const std::vector<particlesim::Grain> &grains() const { return state->grains[int(look.born)]; }
};

// What one of them looks like now.
struct GrainLook {
    QVector3D place, speed;
    float size = 0;
    float rgb[3] = {1, 1, 1}; // Linear.
    float glow = 0, opacity = 1;
};
GrainLook lookOf(const ParticleCloud &cloud, const particlesim::Grain &grain);
// How it is turned: its own +Y off what it lies on, its +Z ahead.
QQuaternion turnOf(const ParticleCloud &cloud, const particlesim::Grain &grain);
// How it goes on turning, as an axis as long as the radians a second.
QVector3D spinOf(const ParticleCloud &cloud, const particlesim::Grain &grain);
// How long a streak is behind it.
float streakOf(const ParticleCloud &cloud, const particlesim::Grain &grain, const GrainLook &look);

// The clouds of a scene at a frame, of the objects whose particles are seen:
// those with none left out. shown is stored as it is shown there. With
// enough(), which is asked now and then, false once it has said true: what was
// worked out is kept, and asking again goes on from there.
bool particleClouds(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, const Timing &timing, double frame,
                    std::vector<ParticleCloud> *clouds, const std::function<bool()> &enough = {});
bool hasParticles(const QVector<SceneObject> &objects);
// Where nearly all of a cloud is: the few farthest on each side are left out,
// so that a view that is to show it isn't made for one that flew off.
void mostOf(const ParticleCloud &cloud, QVector3D *low, QVector3D *high);

// What is wrong with a set or odd about it, a sentence each without a full
// stop, or none.
QStringList particleTroubles(const QVector<SceneObject> &stored, int row, int set, const Timing &timing);

// One set at a frame in numbers, for `describe` and the operation.
struct ParticleReport {
    qint64 alive = 0;          // Its own and those born of them,
    qint64 of[4] = {0, 0, 0, 0}; // by kind.
    qint64 born = 0, hits = 0;
    qint64 resting = 0;        // Lying on something or stuck to it.
    bool crowded = false;
    QVector3D low, high;       // Where their middles are.
    double speed = 0, fastest = 0;
};
ParticleReport particleReport(const QVector<SceneObject> &stored, int row, int set, const Timing &timing, double frame);
QJsonObject reportToJson(const ParticleReport &report);
// The same in a line: "1240 alive at frame 30, ...".
QString reportWords(const ParticleReport &report, double frame);

// The most memory that is kept for all of them together, in bytes, and what is
// taken now.
constexpr std::size_t particleMemory = std::size_t(512) << 20;
std::size_t particleMemoryTaken();
// Forgets what was worked out, for tests.
void forgetParticles();
