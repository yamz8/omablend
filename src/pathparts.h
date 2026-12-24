#pragma once

#include <QColor>
#include <QVector3D>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

// What the files of the traced render (pathtrace.h) share, and nothing else
// should: directions and light as three numbers, evenly spread chance, and
// the GGX surface.

namespace PathTrace::parts {

constexpr float pi = 3.14159265358979f;
constexpr float infinite = std::numeric_limits<float>::infinity();

struct V3 {
    float x = 0, y = 0, z = 0;
};
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator-(V3 a) { return {-a.x, -a.y, -a.z}; }
inline V3 operator*(V3 a, V3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline V3 &operator+=(V3 &a, V3 b) { return a = a + b; }
inline V3 &operator*=(V3 &a, V3 b) { return a = a * b; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float length(V3 a) { return std::sqrt(dot(a, a)); }
inline V3 unit(V3 a) {
    const float l = length(a);
    return l > 0 ? a * (1 / l) : V3{0, 1, 0};
}
inline V3 mix(V3 a, V3 b, float t) { return a * (1 - t) + b * t; }
inline float largest(V3 a) { return std::max({a.x, a.y, a.z}); }
inline float luminance(V3 a) { return 0.2126f * a.x + 0.7152f * a.y + 0.0722f * a.z; }
inline V3 from(const QVector3D &v) { return {v.x(), v.y(), v.z()}; }

inline float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
inline float toSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }
inline V3 linear(const QColor &c) { return {toLinear(c.redF()), toLinear(c.greenF()), toLinear(c.blueF())}; }

// Two directions square to n and to each other.
struct Frame {
    V3 t, b, n;
    explicit Frame(V3 normal) : n(normal) {
        const float sign = std::copysign(1.0f, n.z);
        const float a = -1 / (sign + n.z), c = n.x * n.y * a;
        t = {1 + sign * n.x * n.x * a, sign * c, -sign * n.x};
        b = {c, sign + n.y * n.y * a, -n.y};
    }
    V3 in(V3 v) const { return {dot(v, t), dot(v, b), dot(v, n)}; }
    V3 out(V3 v) const { return t * v.x + b * v.y + n * v.z; }
};

// Sobol points in pairs, each pair shuffled and scrambled on its own (Burley,
// "Practical Hash-based Owen Scrambling", 2020): the paths of a pixel cover
// every choice evenly, so the grain falls faster than with plain chance.
inline quint32 reversed(quint32 x) {
    x = (x >> 16) | (x << 16);
    x = ((x & 0xff00ff00u) >> 8) | ((x & 0x00ff00ffu) << 8);
    x = ((x & 0xf0f0f0f0u) >> 4) | ((x & 0x0f0f0f0fu) << 4);
    x = ((x & 0xccccccccu) >> 2) | ((x & 0x33333333u) << 2);
    return ((x & 0xaaaaaaaau) >> 1) | ((x & 0x55555555u) << 1);
}
inline quint32 scrambled(quint32 x, quint32 seed) {
    x = reversed(x);
    x += seed;
    x ^= x * 0x6c50b47cu;
    x ^= x * 0xb82f1e52u;
    x ^= x * 0xc7afe638u;
    x ^= x * 0x8d22f6e6u;
    return reversed(x);
}
inline quint32 hashed(quint32 a, quint32 b) {
    quint32 h = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u) * 0x85ebca6bu;
    h ^= h >> 15, h *= 0x2c1b3c6du;
    h ^= h >> 12, h *= 0x297a2d39u;
    return h ^ (h >> 15);
}
inline const std::array<std::array<quint32, 256>, 4> &sobolTable() {
    static const auto table = [] {
        std::array<std::array<quint32, 256>, 4> t{};
        quint32 ways[32];
        ways[0] = 1u << 31;
        for (int i = 1; i < 32; ++i)
            ways[i] = ways[i - 1] ^ (ways[i - 1] >> 1);
        for (int byte = 0; byte < 4; ++byte)
            for (int value = 0; value < 256; ++value)
                for (int bit = 0; bit < 8; ++bit)
                    if (value >> bit & 1)
                        t[byte][value] ^= ways[byte * 8 + bit];
        return t;
    }();
    return table;
}
struct Sampler {
    quint32 index, seed, dimension = 0;
    struct Pair {
        float x, y;
    };
    Pair next() {
        static const auto &table = sobolTable();
        const quint32 own = hashed(seed, dimension++);
        const quint32 i = scrambled(index, own);
        const quint32 second = table[0][i & 255] ^ table[1][i >> 8 & 255] ^ table[2][i >> 16 & 255] ^ table[3][i >> 24];
        const auto unitFloat = [](quint32 v) { return std::min(v * 0x1p-32f, 0x1.fffffep-1f); };
        return {unitFloat(scrambled(reversed(i), hashed(own, 1))), unitFloat(scrambled(second, hashed(own, 2)))};
    }
};

inline V3 onHemisphere(Sampler::Pair u) {
    const float r = std::sqrt(u.x), a = 2 * pi * u.y;
    return {r * std::cos(a), r * std::sin(a), std::sqrt(std::max(0.0f, 1 - u.x))};
}

// The GGX microfacet surface, in a frame whose Z is the normal.
inline float ggxD(float nh, float alpha) {
    const float a2 = alpha * alpha, d = nh * nh * (a2 - 1) + 1;
    return a2 / (pi * d * d);
}
inline float ggxG1(float cosine, float alpha) {
    const float a2 = alpha * alpha;
    return 2 * cosine / (cosine + std::sqrt(a2 + (1 - a2) * cosine * cosine));
}
inline float ggxG2(float nv, float nl, float alpha) {
    const float a2 = alpha * alpha;
    const float v = nl * std::sqrt(a2 + (1 - a2) * nv * nv), l = nv * std::sqrt(a2 + (1 - a2) * nl * nl);
    return 2 * nl * nv / (v + l);
}
// A microfacet's normal, from those seen along v (Heitz 2018).
inline V3 ggxNormal(V3 v, float alpha, Sampler::Pair u) {
    const V3 stretched = unit({alpha * v.x, alpha * v.y, v.z});
    const float flat = stretched.x * stretched.x + stretched.y * stretched.y;
    const V3 t1 = flat > 0 ? V3{-stretched.y, stretched.x, 0} * (1 / std::sqrt(flat)) : V3{1, 0, 0};
    const V3 t2 = cross(stretched, t1);
    const float r = std::sqrt(u.x), a = 2 * pi * u.y;
    const float p1 = r * std::cos(a), s = 0.5f * (1 + stretched.z);
    const float p2 = (1 - s) * std::sqrt(std::max(0.0f, 1 - p1 * p1)) + s * r * std::sin(a);
    const V3 n = t1 * p1 + t2 * p2 + stretched * std::sqrt(std::max(0.0f, 1 - p1 * p1 - p2 * p2));
    return unit({alpha * n.x, alpha * n.y, std::max(1e-6f, n.z)});
}

// How much of the light along v a GGX surface sends on in all, for a
// reflectance f: f * scale + bias. It says what is left for the matte layer
// under it, and what the light lost between the facets must be made up by, so
// a white surface sends on all it gets, however rough.
struct Albedo {
    float scale, bias;
};
class AlbedoTable {
public:
    AlbedoTable() {
        constexpr int count = 512;
        for (int r = 0; r < side; ++r)
            for (int c = 0; c < side; ++c) {
                const float nv = std::max(0.01f, float(c) / (side - 1)), rough = float(r) / (side - 1);
                const float alpha = std::max(0.001f, rough * rough);
                const V3 v{std::sqrt(1 - nv * nv), 0, nv};
                Sampler sampler{0, 7};
                double scale = 0, bias = 0;
                for (int i = 0; i < count; ++i) {
                    sampler.index = quint32(i), sampler.dimension = 0;
                    const V3 h = ggxNormal(v, alpha, sampler.next());
                    const float vh = std::max(0.0f, dot(v, h));
                    const float nl = 2 * vh * h.z - v.z;
                    if (nl <= 0)
                        continue;
                    const float weight = ggxG2(nv, nl, alpha) / ggxG1(nv, alpha), grazing = std::pow(1 - vh, 5.0f);
                    scale += weight * (1 - grazing), bias += weight * grazing;
                }
                m_values[r][c] = {float(scale / count), float(bias / count)};
            }
    }
    Albedo at(float nv, float rough) const {
        const float x = std::clamp(nv, 0.0f, 1.0f) * (side - 1), y = std::clamp(rough, 0.0f, 1.0f) * (side - 1);
        const int c = std::min(int(x), side - 2), r = std::min(int(y), side - 2);
        const float fx = x - c, fy = y - r;
        const auto blend = [&](float Albedo::*field) {
            return (m_values[r][c].*field * (1 - fx) + m_values[r][c + 1].*field * fx) * (1 - fy)
                 + (m_values[r + 1][c].*field * (1 - fx) + m_values[r + 1][c + 1].*field * fx) * fy;
        };
        return {blend(&Albedo::scale), blend(&Albedo::bias)};
    }

private:
    static constexpr int side = 32;
    Albedo m_values[side][side];
};
inline const AlbedoTable &albedoTable() {
    static const AlbedoTable table;
    return table;
}

} // namespace PathTrace::parts
