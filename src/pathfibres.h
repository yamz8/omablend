#pragma once

#include <algorithm>
#include <cmath>

#include "pathparts.h"

// How a strand of hair (hair.h) sends light on in the traced render: the model
// of Chiang, Bitterli, Tappan and Burley, "A Practical and Controllable Hair
// and Fur Model for Production Path Tracing" (2016), which follows Marschner
// and others, "Light Scattering from Human Hair Fibers" (2003), and as Pharr's
// "The Implementation of a Hair Scattering Model" (2016) works it out. Its
// numbers and some of its steps are those of pbrt-v3's src/materials/hair.cpp,
// Copyright (c) 1998-2016 Matt Pharr, Greg Humphreys and Wenzel Jakob, under
// the BSD licence in third_party/pbrt/LICENSE.
//
// A strand is a coloured glass fibre covered in small scales. Some light is
// turned back at its surface, which is the white highlight across a head of
// hair; some goes through it, which lights hair from behind; and some is
// turned back inside, a second highlight in the hair's own colour. The rest
// goes on turning inside and comes out any way round.

namespace PathTrace::parts {

class Fibre {
public:
    // The frame it works in has the strand along x, from root to tip, and the
    // eye above it, along z and x: v.y is 0. aside is how far along y from the
    // strand's middle the ray met it, from -1 to 1.
    Fibre(V3 color, float roughness, float aside, V3 v) {
        const float rough = 0.12f + 0.8f * std::clamp(roughness, 0.0f, 1.0f);
        m_aside = std::clamp(aside, -0.999f, 0.999f);
        const float first = 0.726f * rough + 0.812f * rough * rough + 3.7f * std::pow(rough, 20.0f);
        m_spread[0] = first * first;
        m_spread[1] = 0.25f * m_spread[0];
        m_spread[2] = m_spread[3] = 4 * m_spread[0];
        m_width = 0.626657069f * (0.265f * rough + 1.194f * rough * rough + 5.372f * std::pow(rough, 22.0f));

        m_sine = std::clamp(v.x, -1.0f, 1.0f);
        m_cosine = root(1 - m_sine * m_sine);
        const float inside = m_sine / glass, straight = root(1 - inside * inside);
        const float bend = root(glass * glass - m_sine * m_sine) / std::max(m_cosine, 1e-4f);
        const float turned = std::clamp(m_aside / bend, -1.0f, 1.0f);
        m_in = std::asin(m_aside), m_through = std::asin(turned);
        // How much of its colour light takes on one way through, so that a
        // head of hair, where it goes through many, comes out in this colour.
        const float r2 = rough * rough;
        const float deep = 5.969f - 0.215f * rough + 2.532f * r2 - 10.73f * r2 * rough + 5.574f * r2 * r2 + 0.245f * r2 * r2 * rough;
        const float way = 2 * root(1 - turned * turned) / std::max(straight, 1e-4f);
        const auto left = [&](float c) {
            const float taken = std::log(std::clamp(c, 0.002f, 0.995f)) / deep;
            return std::exp(-taken * taken * way);
        };
        const V3 passed{left(color.x), left(color.y), left(color.z)};
        const float back = fresnel(m_cosine * root(1 - m_aside * m_aside));
        m_share[0] = V3{back, back, back};
        m_share[1] = passed * ((1 - back) * (1 - back));
        m_share[2] = m_share[1] * passed * back;
        const auto rest = [&](float all, float t) { return all * t * back / (1 - t * back); };
        m_share[3] = {rest(m_share[2].x, passed.x), rest(m_share[2].y, passed.y), rest(m_share[2].z, passed.z)};
        float sum = 0;
        for (int p = 0; p < lobes; ++p)
            sum += m_chance[p] = luminance(m_share[p]);
        for (float &chance : m_chance)
            chance /= std::max(sum, 1e-9f);

        // The scales lean towards the tip, by two degrees, which parts the
        // two highlights.
        constexpr float s1 = 0.0348994967f, c1 = 0.999390827f, s2 = 2 * s1 * c1, c2 = c1 * c1 - s1 * s1, s4 = 2 * s2 * c2, c4 = c2 * c2 - s2 * s2;
        const auto lean = [&](int p, float s, float c) {
            m_leaning[p][0] = m_sine * c + m_cosine * s, m_leaning[p][1] = std::abs(m_cosine * c - m_sine * s);
        };
        lean(0, -s2, c2);
        lean(1, s1, c1);
        lean(2, s4, c4);
        lean(3, 0, 1);
    }

    // As Surface's (pathtrace.cpp): the share of the light from l sent along
    // v, as much as the strand's own width sees of it, and the chance per
    // solid angle that sample() goes that way.
    V3 value(V3, V3 l, float *density) const {
        const float sine = std::clamp(l.x, -1.0f, 1.0f), cosine = root(1 - sine * sine), around = std::atan2(-l.y, l.z);
        V3 sum;
        *density = 0;
        for (int p = 0; p < lobes; ++p) {
            const float along = lengthwise(cosine, m_leaning[p][1], sine, m_leaning[p][0], m_spread[p]);
            const float across = p < 3 ? trimmed(wrapped(around - turning(p))) : 1 / (2 * pi);
            sum += m_share[p] * (along * across);
            *density += m_chance[p] * along * across;
        }
        return sum;
    }

    V3 sample(V3, float choice, Sampler::Pair u) const {
        int p = 0;
        while (p < lobes - 1 && choice >= m_chance[p])
            choice -= m_chance[p++];
        const float again = std::clamp(choice / std::max(m_chance[p], 1e-9f), 0.0f, 0x1.fffffep-1f);
        const float spread = m_spread[p], first = std::max(u.x, 1e-5f);
        const float c = 1 + spread * std::log(first + (1 - first) * std::exp(-2 / spread));
        const float s = root(1 - c * c);
        const float sine = std::clamp(-c * m_leaning[p][0] + s * std::cos(2 * pi * u.y) * m_leaning[p][1], -1.0f, 1.0f);
        const float cosine = root(1 - sine * sine);
        float around = 2 * pi * again;
        if (p < 3) {
            const float low = logistic(-pi), high = logistic(pi);
            const float x = -m_width * std::log(1 / (again * (high - low) + low) - 1);
            around = turning(p) + std::clamp(x, -pi, pi);
        }
        return {sine, -cosine * std::sin(around), cosine * std::cos(around)};
    }

private:
    static constexpr int lobes = 4;
    static constexpr float glass = 1.55f; // How strongly hair bends light.

    static float root(float x) { return std::sqrt(std::max(0.0f, x)); }
    static float fresnel(float cosine) {
        const float bend = 1 / glass, t = root(1 - bend * bend * (1 - cosine * cosine));
        const float a = (bend * cosine - t) / (bend * cosine + t), b = (cosine - bend * t) / (cosine + bend * t);
        return std::clamp((a * a + b * b) / 2, 0.0f, 1.0f);
    }
    // The ways round that light takes straight through and back.
    float turning(int p) const { return 2 * float(p) * m_through - 2 * m_in + float(p) * pi; }
    static float wrapped(float x) { return std::remainder(x, 2 * pi); }
    float logistic(float x) const { return 1 / (1 + std::exp(-x / m_width)); }
    float trimmed(float x) const {
        const float e = std::exp(-std::abs(x) / m_width);
        return e / (m_width * (1 + e) * (1 + e)) / (logistic(pi) - logistic(-pi));
    }
    static float bessel(float x) {
        float sum = 0, power = 1, factor = 1;
        for (int i = 0; i < 10; ++i) {
            if (i > 1)
                factor *= float(i);
            sum += power / (factor * factor);
            power *= x * x / 4;
        }
        return sum;
    }
    static float lengthwise(float cosA, float cosB, float sinA, float sinB, float spread) {
        const float a = cosA * cosB / spread, b = sinA * sinB / spread;
        if (spread <= 0.1f) {
            const float log = a > 12 ? a + 0.5f * (-std::log(2 * pi) + std::log(1 / a) + 1 / (8 * a)) : std::log(bessel(a));
            return std::exp(log - b - 1 / spread + 0.6931f + std::log(1 / (2 * spread)));
        }
        return std::exp(-b) * bessel(a) / (std::sinh(1 / spread) * 2 * spread);
    }

    float m_aside, m_sine, m_cosine, m_in, m_through, m_width;
    float m_spread[lobes], m_chance[lobes], m_leaning[lobes][2];
    V3 m_share[lobes];
};

} // namespace PathTrace::parts
