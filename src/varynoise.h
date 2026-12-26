#pragma once

#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <cstring>

// Chance and the limits of numbers in materials that vary (see varysteps.h).
// vary.frag has the very same for the graphics card, line for line, so what is
// changed here is changed there. It is all of 32 bits, which is what a graphics
// card has: a recipe's noise() and random() (formula.cpp) are of 64 and give
// other numbers for the same place.
namespace vary {

// Nothing is larger than the first, nothing is divided by what is smaller than
// the second, and beyond the third an angle, or a place of the noise, is held
// there, as too little of a number of 32 bits is left for the part of a turn.
constexpr double most = 1e15, least = 1e-20, farthest = 1e6;

inline quint32 stirred(quint32 h, quint32 k) {
    k *= 0xcc9e2d51u;
    k = (k << 15) | (k >> 17);
    h ^= k * 0x1b873593u;
    h = (h << 13) | (h >> 19);
    return h * 5u + 0xe6546b64u;
}
// The end of the mixing, as a number from 0 to 1.
inline float settled(quint32 h) {
    h ^= h >> 16;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    h *= 0xc2b2ae35u;
    h ^= h >> 16;
    return float(h >> 8) * (1.0f / 16777216.0f);
}

// The same for a corner of the noise, of which there are eight: a graphics card
// takes three times as long for a product of two numbers of 32 bits as for one
// with a number of 16, so each corner has only such. As even as chance, and no
// two corners within ten of each other are alike more often than by chance.
constexpr quint32 alongX = 0x9e3779b1u, alongY = 0x85ebca77u, alongZ = 0xc2b2ae3du;
inline float mixed(quint32 h) {
    h ^= h >> 15;
    h *= 0xd36du;
    h ^= h >> 13;
    h *= 0xb4b5u;
    h ^= h >> 14;
    h *= 0xca4du;
    h ^= h >> 16;
    return float(h >> 8) * (1.0f / 16777216.0f);
}

// How the noise is at a place, and how fast it changes along x, y and z.
struct Noise {
    float value, slope[3];
};
inline Noise noise(const float *at) {
    quint32 low[3];
    float w[3], d[3];
    for (int i = 0; i < 3; ++i) {
        const float held = std::clamp(at[i], -float(farthest), float(farthest)), whole = std::floor(held), t = held - whole;
        low[i] = quint32(int(whole));
        w[i] = t * t * t * (t * (t * 6 - 15) + 10);
        d[i] = 30 * t * t * (t - 1) * (t - 1);
    }
    float c[8];
    const quint32 here = low[0] * alongX + low[1] * alongY + low[2] * alongZ + 0x2f0b4c47u;
    for (int i = 0; i < 8; ++i)
        c[i] = mixed(here + (i & 1 ? alongX : 0) + (i & 2 ? alongY : 0) + (i & 4 ? alongZ : 0));
    float m[4], up[4];
    for (int i = 0; i < 4; ++i)
        up[i] = c[i + 4] - c[i], m[i] = c[i] + up[i] * w[2];
    const float r0 = m[0] + (m[2] - m[0]) * w[1], r1 = m[1] + (m[3] - m[1]) * w[1];
    const float u0 = up[0] + (up[2] - up[0]) * w[1], u1 = up[1] + (up[3] - up[1]) * w[1];
    const float y0 = m[2] - m[0], y1 = m[3] - m[1];
    return {(r0 + (r1 - r0) * w[0]) * 2 - 1, {(r1 - r0) * d[0] * 2, (y0 + (y1 - y0) * w[0]) * d[1] * 2, (u0 + (u1 - u0) * w[0]) * d[2] * 2}};
}

// From 0 to 1 by up to three numbers, the ones not given being 0. By the nearest
// 1024th of each, as the last digits of a number worked out differ between a
// graphics card and a processor.
inline float random(const float *at) {
    quint32 h = 0x71c3a9d5u;
    for (int i = 0; i < 3; ++i) {
        float near = std::floor(at[i] * 1024 + 0.5f) / 1024;
        if (near == 0)
            near = 0; // And not -0.
        quint32 bits;
        std::memcpy(&bits, &near, sizeof bits);
        h = stirred(h, bits);
    }
    return settled(h);
}

// a^b, 0 where there is none: a root of a negative number, or 0 to a negative
// power. By logarithms, held short of what is too large.
template <typename Number>
Number power(Number a, Number b, bool *missing) {
    if (b == 0)
        return 1;
    if (std::abs(a) < Number(least)) {
        if (b < 0)
            *missing = true;
        return 0;
    }
    const Number whole = std::floor(b);
    if (a < 0 && whole != b) {
        *missing = true;
        return 0;
    }
    const Number size = std::exp2(std::clamp(b * std::log2(std::abs(a)), Number(-60), Number(60)));
    return a < 0 && whole - 2 * std::floor(whole / 2) == 1 ? -size : size;
}

} // namespace vary
