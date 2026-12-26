#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include <array>

#include "formula.h"

// The formulas of a material that varies (see vary.h) as short steps, which one
// small machine works through at each place of a surface: the graphics card's, in
// vary.frag, and the processor's, here, for the traced render, baking and
// exports. The steps are the one source of both, so what they agree on is a list
// of numbers and not two readings of a formula. They reach the graphics card as a
// picture of numbers: no word of a scene's file is ever part of a shader, and
// another number, or another formula, needs none compiled anew.
//
// The machine has one number it works on, four it can keep, and what is known of
// the place. Each number goes with how fast it changes in two directions, across
// the picture on the graphics card and along two sides of the triangle here:
// from those come the slopes of bumps, and which noise is finer than a pixel.
namespace vary {

// What is known of a place, by number.
enum Input {
    X, Y, Z,  // Scene units from the object's origin, on the object at rest.
    Height,   // 0 at its lowest point to 1 at its highest, along its own Y.
    Up,       // How far the surface faces up: 1 up, 0 a wall, -1 down.
    Object,   // A whole number of the object's own.
    firstPainted = 8, // Numbers painted on the mesh.
    inputCount = 16
};
constexpr int mostPainted = inputCount - firstPainted;

// Each step is four numbers: which it is, and a, b and c. v is the number that is
// worked on. Where a step takes a second number, w, that is b itself for a c
// below 0, what is kept in the place c, or the input c - 4, times b.
enum Op {
    // Those that may end in "times b plus c".
    Load,      // v = input a
    Line,      // v = v
    NoiseSame, // v = noise(x * a, y * a, z * a)
    NoiseRows, // v = noise() of three sums of x, y, z and 1; the next three steps are their shares
    NoiseOf,   // v = noise() of a % 4 numbers, the last of them v and the others kept in a / 4 % 8 and a / 32
    RandomOf,  // v = random() of the same
    Keep,      // kept a = v
    // Two numbers.
    Times, Plus, Minus, From, Over, Under, Least, Most,
    ToThe, Of, Rest, RestOf, Angle, AngleOf,
    Below, BelowOrAt, Above, AboveOrAt, Same, Other, Both, Either,
    // One.
    None, Sine, Cosine, Tangent, ArcSine, ArcCosine, ArcTangent, Root, Size, Sign, Floor, Ceiling, Round, Exponent, Logarithm,
    Within,     // v held between b and c
    Smooth,     // smooth(b, c, v)
    SmoothKept, // smooth(kept b, kept c, v)
    Choose,     // v = kept c where kept b isn't 0
    // What a layer does with it.
    Share,   // The layer counts as much as v, from 0 to 1.
    Whole,   // It counts whole.
    Color,   // The colour a, b, c, linear.
    Ramp,    // The colour v has on the ramp of the next a steps, each where it is and its colour.
    Painted, // The colour in inputs a, a + 1 and a + 2.
    Rough, Metal, Glow, // As much as v.
    Bump,    // The surface is higher by v, in scene units.
    opCount
};

// A Load, a NoiseSame or a NoiseRows may do two things more, by what is added to
// its number: keep v first, in the place this counts from 1, and put what is kept
// in a place to what it made, plus it by 1 to 4 and times it by 5 to 8.
constexpr int keepsBefore = 64, joinsAfter = 512;
static_assert(opCount <= keepsBefore);

struct Step {
    float op = 0, a = 0, b = 0, c = 0;
};
static_assert(sizeof(Step) == 16);

constexpr int kept = 4;

// A number, and how fast it changes in two directions.
struct Changing {
    float v = 0, s = 0, t = 0;
};
using Inputs = std::array<Changing, inputCount>;

// What a surface is at a place. The colours are linear; `height` is how far it
// stands out.
struct Look {
    float color[3] = {0, 0, 0};
    float roughness = 0, metallic = 0, emission = 0;
    Changing height;
};

// Works a list of steps out at a place. shares, when given, gets how much each
// layer counts, in order, and missing is set where a formula has no number.
void run(const QVector<Step> &steps, const Inputs &inputs, Look *look, float *shares = nullptr, bool *missing = nullptr);
// The number a formula's steps come to.
Changing number(const QVector<Step> &steps, const Inputs &inputs, bool *missing = nullptr);

// Adds the steps of a formula, whose name numbered i is the input inputs[i].
// False when it holds on to more numbers at once than can be kept.
bool addSteps(const Formula &formula, const QVector<int> &inputs, QVector<Step> *steps);

// About how long steps take the graphics card for each pixel, in steps' time:
// some take longer than others. As measured, see vary.h.
float costOf(const QVector<Step> &steps);

} // namespace vary
