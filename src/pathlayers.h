#pragma once

#include <cmath>
#include <memory>
#include <vector>

#include "pathparts.h"

// The layers of a surface (materiallayers.h) in the traced render: a clear
// coat on top, a sheen of fibres under it, and what light does on its way
// about under the skin.
//
// Each layer passes down what it doesn't send back itself, as much as it
// takes from light along that direction in all, so a white surface under any
// of them still sends on all it gets and none more.

namespace PathTrace::parts {

// The layers of one body, as the tracer uses them.
struct Layers {
    float coat = 0, coatRoughness = 0;
    V3 sheen; // Its amount times its colour.
    float sheenRoughness = 0.5f;
    float inner = 0; // The share of the matte colour that is light from within.
    V3 path;         // How far light goes in there between turns.
    bool any() const { return coat > 0 || largest(sheen) > 0 || inner > 0; }
};

// Cloth's sheen, Estevez and Kulla's "Production Friendly Microfacet Sheen
// BRDF" (2017), which glTF's sheen is too: fibres that stand up, so they are
// brightest where the surface turns away from the eye. Under a roughness of
// 0.2 they would be too thin a line to find by chance, so it stops there.
class SheenLobe {
public:
    explicit SheenLobe(float roughness) {
        const float held = std::clamp(roughness, 0.2f, 1.0f);
        m_alpha = held * held;
        const float t = (1 - m_alpha) * (1 - m_alpha);
        const auto between = [t](float rough, float smooth) { return rough + (smooth - rough) * t; };
        m_a = between(21.5473f, 25.3245f), m_b = between(3.82987f, 3.32435f), m_c = between(0.19823f, 0.16801f);
        m_d = between(-1.97760f, -1.27393f), m_e = between(-4.32054f, -4.85967f);
    }
    // How much the fibres hide of one another along a direction.
    float hidden(float cosine) const {
        return cosine < 0.5f ? std::exp(curve(cosine)) : std::exp(2 * curve(0.5f) - curve(1 - cosine));
    }
    // The share sent on, the cosine included.
    float value(float nv, float nl, float nh, float hiddenV, float hiddenL) const {
        const float sine = std::sqrt(std::max(0.0f, 1 - nh * nh));
        const float d = (2 + 1 / m_alpha) * std::pow(sine, 1 / m_alpha) / (2 * pi);
        return d / ((1 + hiddenV + hiddenL) * 4 * std::max(nv, 0.001f));
    }

private:
    float curve(float x) const { return m_a / (1 + m_b * std::pow(x, m_c)) + m_d * x + m_e; }
    float m_alpha, m_a, m_b, m_c, m_d, m_e;
};

// How much of the light along each direction the sheen sends on in all.
class SheenTable {
public:
    SheenTable() {
        constexpr int rings = 48, turns = 24;
        for (int r = 0; r < side; ++r) {
            const SheenLobe lobe(float(r) / (side - 1));
            float hiddenL[rings];
            for (int i = 0; i < rings; ++i)
                hiddenL[i] = lobe.hidden((i + 0.5f) / rings);
            for (int c = 0; c < side; ++c) {
                const float nv = cosineAt(c), hiddenV = lobe.hidden(nv);
                const V3 v{std::sqrt(1 - nv * nv), 0, nv};
                double sum = 0;
                for (int i = 0; i < rings; ++i) {
                    const float nl = (i + 0.5f) / rings, sine = std::sqrt(1 - nl * nl);
                    // The other half of the turn is the same again.
                    for (int j = 0; j < turns; ++j) {
                        const float a = pi * (j + 0.5f) / turns;
                        const V3 h = unit(v + V3{sine * std::cos(a), sine * std::sin(a), nl});
                        sum += lobe.value(nv, nl, h.z, hiddenV, hiddenL[i]);
                    }
                }
                m_values[r][c] = float(sum * 2 * pi / (rings * turns));
            }
        }
    }
    float at(float nv, float roughness) const {
        // Closer together where the surface turns away, as it changes fast there.
        const float x = std::sqrt(std::clamp(nv, 0.0f, 1.0f)) * (side - 1), y = std::clamp(roughness, 0.0f, 1.0f) * (side - 1);
        const int c = std::min(int(x), side - 2), r = std::min(int(y), side - 2);
        const float fx = x - c, fy = y - r;
        return (m_values[r][c] * (1 - fx) + m_values[r][c + 1] * fx) * (1 - fy)
             + (m_values[r + 1][c] * (1 - fx) + m_values[r + 1][c + 1] * fx) * fy;
    }

private:
    static constexpr int side = 32;
    static float cosineAt(int column) {
        const float x = float(column) / (side - 1);
        return std::max(0.001f, x * x);
    }
    float m_values[side][side];
};
inline const SheenTable &sheenTable() {
    static const SheenTable table;
    return table;
}

// Of the light that meets something inside, the share that goes on, for a
// body that is to look this bright from outside (Kulla and Conty, "Revisiting
// Physically Based Shading at Imageworks", 2017). White loses none.
inline float goesOn(float seen) {
    const float a = std::clamp(seen, 0.0f, 1.0f);
    const float s = 4.09712f + 4.20863f * a - std::sqrt(9.59217f + a * (41.6808f + 17.7126f * a));
    return std::clamp(1 - s * s, 0.0f, 1.0f);
}

} // namespace PathTrace::parts
