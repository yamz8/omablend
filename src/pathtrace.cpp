#include "pathtrace.h"

#ifndef OMABLEND_EMBREE

namespace PathTrace {
bool available() { return false; }
bool canDenoise() { return false; }
Result render(const QVector<SceneObject> &, const SceneObject &, const Environment &, const Settings &,
              const std::function<bool(int, int)> &) {
    Result result;
    result.problem = "This Omablend was built without Embree, which traced renders need.";
    return result;
}
} // namespace PathTrace

#else

#include <embree4/rtcore.h>
#ifdef OMABLEND_OIDN
#include <OpenImageDenoise/oidn.h>
#endif

#include <QElapsedTimer>
#include <QHash>
#include <QMatrix4x4>
#include <QQuaternion>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <thread>
#include <vector>

#include "depthoffield.h"
#include "envprobe.h"
#include "likemeshes.h"
#include "picking.h"
#include "sceneimage.h"
#include "studioprobe.h"
#include "texcoords.h"

namespace PathTrace {
namespace {

constexpr float pi = 3.14159265358979f;
constexpr float infinite = std::numeric_limits<float>::infinity();

struct V3 {
    float x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator-(V3 a) { return {-a.x, -a.y, -a.z}; }
V3 operator*(V3 a, V3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
V3 &operator+=(V3 &a, V3 b) { return a = a + b; }
V3 &operator*=(V3 &a, V3 b) { return a = a * b; }
float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float length(V3 a) { return std::sqrt(dot(a, a)); }
V3 unit(V3 a) {
    const float l = length(a);
    return l > 0 ? a * (1 / l) : V3{0, 1, 0};
}
V3 mix(V3 a, V3 b, float t) { return a * (1 - t) + b * t; }
float largest(V3 a) { return std::max({a.x, a.y, a.z}); }
float luminance(V3 a) { return 0.2126f * a.x + 0.7152f * a.y + 0.0722f * a.z; }
V3 from(const QVector3D &v) { return {v.x(), v.y(), v.z()}; }

float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float toSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }
V3 linear(const QColor &c) { return {toLinear(c.redF()), toLinear(c.greenF()), toLinear(c.blueF())}; }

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
quint32 reversed(quint32 x) {
    x = (x >> 16) | (x << 16);
    x = ((x & 0xff00ff00u) >> 8) | ((x & 0x00ff00ffu) << 8);
    x = ((x & 0xf0f0f0f0u) >> 4) | ((x & 0x0f0f0f0fu) << 4);
    x = ((x & 0xccccccccu) >> 2) | ((x & 0x33333333u) << 2);
    return ((x & 0xaaaaaaaau) >> 1) | ((x & 0x55555555u) << 1);
}
quint32 scrambled(quint32 x, quint32 seed) {
    x = reversed(x);
    x += seed;
    x ^= x * 0x6c50b47cu;
    x ^= x * 0xb82f1e52u;
    x ^= x * 0xc7afe638u;
    x ^= x * 0x8d22f6e6u;
    return reversed(x);
}
quint32 hashed(quint32 a, quint32 b) {
    quint32 h = a * 0x9e3779b1u ^ (b + 0x7f4a7c15u) * 0x85ebca6bu;
    h ^= h >> 15, h *= 0x2c1b3c6du;
    h ^= h >> 12, h *= 0x297a2d39u;
    return h ^ (h >> 15);
}
const std::array<std::array<quint32, 256>, 4> &sobolTable() {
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

V3 onHemisphere(Sampler::Pair u) {
    const float r = std::sqrt(u.x), a = 2 * pi * u.y;
    return {r * std::cos(a), r * std::sin(a), std::sqrt(std::max(0.0f, 1 - u.x))};
}

// The GGX microfacet surface, in a frame whose Z is the normal.
float ggxD(float nh, float alpha) {
    const float a2 = alpha * alpha, d = nh * nh * (a2 - 1) + 1;
    return a2 / (pi * d * d);
}
float ggxG1(float cosine, float alpha) {
    const float a2 = alpha * alpha;
    return 2 * cosine / (cosine + std::sqrt(a2 + (1 - a2) * cosine * cosine));
}
float ggxG2(float nv, float nl, float alpha) {
    const float a2 = alpha * alpha;
    const float v = nl * std::sqrt(a2 + (1 - a2) * nv * nv), l = nv * std::sqrt(a2 + (1 - a2) * nl * nl);
    return 2 * nl * nv / (v + l);
}
// A microfacet's normal, from those seen along v (Heitz 2018).
V3 ggxNormal(V3 v, float alpha, Sampler::Pair u) {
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
const AlbedoTable &albedoTable() {
    static const AlbedoTable table;
    return table;
}

// An image on a surface, bilinear and repeating. Each pixel takes many
// samples, which is what smooths a floor seen far off.
class Map {
public:
    Map() = default;
    Map(const QString &path, bool srgb) : m_srgb(srgb) {
        if (!path.isEmpty())
            m_image = sceneimage::load(path).convertToFormat(QImage::Format_RGBA8888);
    }
    bool isSet() const { return !m_image.isNull(); }
    V3 at(float u, float v) const {
        const int w = m_image.width(), h = m_image.height();
        const float x = (u - std::floor(u)) * w - 0.5f, y = (1 - (v - std::floor(v))) * h - 0.5f;
        const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
        const float fx = x - x0, fy = y - y0;
        return mix(mix(texel(x0, y0), texel(x0 + 1, y0), fx), mix(texel(x0, y0 + 1), texel(x0 + 1, y0 + 1), fx), fy);
    }

private:
    V3 texel(int x, int y) const {
        static const auto light = [] {
            std::array<float, 256> t;
            for (int i = 0; i < 256; ++i)
                t[i] = toLinear(i / 255.0f);
            return t;
        }();
        const int w = m_image.width(), h = m_image.height();
        const uchar *p = m_image.constScanLine((y % h + h) % h) + 4 * ((x % w + w) % w);
        if (m_srgb)
            return {light[p[0]], light[p[1]], light[p[2]]};
        return V3{float(p[0]), float(p[1]), float(p[2])} * (1 / 255.0f);
    }
    QImage m_image;
    bool m_srgb = false;
};

// The triangles of one mesh. In the scene's own space for most bodies; one
// with many copies is held once in its object's space, with a tree of its
// own that every copy points to.
struct Form {
    std::vector<V3> points, normals, tangents, binormals;
    std::vector<QVector2D> texcoords;
    std::vector<quint32> indices;
    RTCScene tree = nullptr;
    // Whether it is open, so has no inside: -1 until it is asked.
    int open = -1;
    Form() = default;
    ~Form() {
        if (tree)
            rtcReleaseScene(tree);
    }
    Form(const Form &) = delete;
    Form &operator=(const Form &) = delete;
};

struct Body {
    std::shared_ptr<const Form> form;
    // A copy's place, for directions and for normals: columns.
    bool copy = false;
    V3 way[3], upright[3];
    V3 directed(V3 v) const { return copy ? way[0] * v.x + way[1] * v.y + way[2] * v.z : v; }
    V3 turned(V3 n) const { return copy ? unit(upright[0] * n.x + upright[1] * n.y + upright[2] * n.z) : n; }
    V3 color, glow;
    float metallic = 0, roughness = 0.6f, transmission = 0, ior = 1.5f;
    // An open sheet of glass has no inside, so it doesn't bend light.
    bool thin = false;
    Map image, normal, rough;
    // For what glows: the chance per unit of its area that the light picker
    // takes a point there.
    float glowDensity = 0;
};

struct GlowTriangle {
    V3 a, ab, ac, normal;
    int body;
};

// A sun, or a lamp with a place.
struct Lamp {
    bool sun = false, spot = false, shadow = true;
    V3 light; // The light a surface facing it gets, at no distance.
    V3 place, toward; // toward: the way to a sun, or the way a spot points.
    float cosInner = -1, cosOuter = -1;
};

// Half the width of a sun in the sky: soft enough to see, near a real one's.
constexpr float sunHalfAngle = 0.5f * pi / 180;
const float sunCos = std::cos(sunHalfAngle);
const float sunSolidAngle = 2 * pi * (1 - sunCos);

float smooth(float low, float high, float x) {
    const float t = std::clamp((x - low) / std::max(1e-6f, high - low), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// The chance-weighted choice of one of many.
struct Picker {
    std::vector<float> cumulative;
    float total = 0;
    void add(float weight) { cumulative.push_back(total += weight); }
    int pick(float u) const {
        const auto it = std::upper_bound(cumulative.begin(), cumulative.end(), u * total);
        return int(std::min<std::ptrdiff_t>(it - cumulative.begin(), std::ptrdiff_t(cumulative.size()) - 1));
    }
};

// The light from all around, as a table that is looked up by direction and
// picked from by brightness.
class Surroundings {
public:
    void make(const std::function<QVector3D(const QVector3D &)> &radiance, float strength, float turn) {
        m_cos = std::cos(turn), m_sin = std::sin(turn);
        m_pixels.resize(width * height);
        for (int y = 0; y < height; ++y) {
            const float up = pi * (y + 0.5f) / height;
            Picker row;
            for (int x = 0; x < width; ++x) {
                const float around = 2 * pi * (x + 0.5f) / width;
                const V3 light = from(radiance({std::sin(up) * std::cos(around), std::cos(up), std::sin(up) * std::sin(around)})) * strength;
                m_pixels[y * width + x] = light;
                row.add(luminance(light));
            }
            m_rows.add(row.total * std::sin(up));
            m_columns.push_back(std::move(row));
        }
    }
    bool dark() const { return m_rows.total <= 0; }
    V3 at(V3 way) const {
        const auto [x, y] = place(way);
        return m_pixels[y * width + x];
    }
    float density(V3 way) const {
        if (dark())
            return 0;
        const auto [x, y] = place(way);
        // The picking weight of this cell over its solid angle; the sine in
        // both cancels but for the difference across the cell.
        const float rowSine = std::sin(pi * (y + 0.5f) / height);
        const float sine = std::max(1e-4f, std::sqrt(std::max(0.0f, 1 - way.y * way.y)));
        return luminance(m_pixels[y * width + x]) * rowSine / m_rows.total * width * height / (2 * pi * pi * sine);
    }
    V3 pick(Sampler::Pair cell, Sampler::Pair inside) const {
        const int y = m_rows.pick(cell.x), x = m_columns[y].pick(cell.y);
        const float up = pi * (y + inside.y) / height, around = 2 * pi * (x + inside.x) / width;
        const V3 way{std::sin(up) * std::cos(around), std::cos(up), std::sin(up) * std::sin(around)};
        // Turned from the table's own way to the world's.
        return {way.x * m_cos + way.z * m_sin, way.y, -way.x * m_sin + way.z * m_cos};
    }
    // A world direction in the environment's own frame.
    QVector3D own(V3 way) const { return {way.x * m_cos - way.z * m_sin, way.y, way.x * m_sin + way.z * m_cos}; }

private:
    static constexpr int width = 512, height = 256;
    std::pair<int, int> place(V3 way) const {
        const QVector3D w = own(way);
        const float around = std::atan2(w.z(), w.x());
        const int x = int((around / (2 * pi) + (around < 0 ? 1 : 0)) * width);
        const int y = int(std::acos(std::clamp(w.y(), -1.0f, 1.0f)) / pi * height);
        return {std::clamp(x, 0, width - 1), std::clamp(y, 0, height - 1)};
    }
    float m_cos = 1, m_sin = 0;
    std::vector<V3> m_pixels;
    Picker m_rows;
    std::vector<Picker> m_columns;
};

// A surface where a ray met it.
struct Hit {
    float distance = infinite;
    int body = -1;
    unsigned triangle = 0;
    V3 point, flat, normal; // flat: the triangle's own normal; both toward the ray.
    V3 color, glow;
    float metallic = 0, roughness = 0, transmission = 0, ior = 1.5f;
    bool inside = false; // The ray met it from within.
};

// How a surface sends light on: a matte layer under a clear or metal coat.
struct Surface {
    V3 matte, f0;
    float alpha, coatShare; // coatShare: the chance a path takes the coat.
    V3 boost;
    Surface(const Hit &hit, float nv) {
        const float rough = std::clamp(hit.roughness, 0.0f, 1.0f);
        alpha = std::max(0.001f, rough * rough);
        const float clear = (hit.ior - 1) / (hit.ior + 1), plain = clear * clear;
        f0 = mix({plain, plain, plain}, hit.color, hit.metallic);
        const Albedo own = albedoTable().at(nv, rough);
        const float all = std::max(0.05f, own.scale + own.bias);
        boost = V3{1, 1, 1} + f0 * ((1 - all) / all);
        const V3 coat = (f0 * own.scale + V3{own.bias, own.bias, own.bias}) * boost;
        matte = hit.color * ((1 - hit.metallic) * std::max(0.0f, 1 - largest(coat)));
        const float c = luminance(coat), m = luminance(matte);
        coatShare = c + m > 0 ? std::clamp(c / (c + m), 0.1f, m > 0 ? 0.9f : 1.0f) : 1;
    }
    // The share of light from l sent along v, the cosine included, and the
    // chance per solid angle that sample() goes that way.
    V3 value(V3 v, V3 l, float *density) const {
        *density = 0;
        if (l.z <= 0 || v.z <= 0)
            return {};
        const V3 h = unit(v + l);
        const float vh = std::max(0.0f, dot(v, h)), d = ggxD(h.z, alpha);
        const V3 fresnel = f0 + (V3{1, 1, 1} - f0) * std::pow(1 - vh, 5.0f);
        *density = coatShare * d * ggxG1(v.z, alpha) / (4 * v.z) + (1 - coatShare) * l.z / pi;
        return matte * (l.z / pi) + fresnel * boost * (d * ggxG2(v.z, l.z, alpha) / (4 * v.z));
    }
    V3 sample(V3 v, float choice, Sampler::Pair u) const {
        if (choice >= coatShare)
            return onHemisphere(u);
        const V3 h = ggxNormal(v, alpha, u);
        return h * (2 * dot(v, h)) - v;
    }
};

// How much to trust one of two ways of finding the same light.
float trust(float own, float other) {
    const float a = own * own, b = other * other;
    return a + b > 0 ? a / (a + b) : 0;
}

// The share of light a clear surface reflects, its ray meeting it at this
// cosine, where bend is the ior on the ray's side over the other side's.
float reflected(float cosine, float bend) {
    const float s2 = bend * bend * (1 - cosine * cosine);
    if (s2 >= 1)
        return 1;
    const float t = std::sqrt(1 - s2);
    const float a = (bend * cosine - t) / (bend * cosine + t), b = (cosine - bend * t) / (cosine + bend * t);
    return (a * a + b * b) / 2;
}

// Whether every edge has a face on both sides, so the mesh has an inside.
bool closed(const PolyMesh &mesh) {
    QHash<quint64, int> sides;
    for (const Face face : mesh.faces)
        for (qsizetype i = 0; i < face.size(); ++i) {
            const quint64 a = quint64(face[i]), b = quint64(face[(i + 1) % face.size()]);
            ++sides[std::min(a, b) << 32 | std::max(a, b)];
        }
    return std::all_of(sides.cbegin(), sides.cend(), [](int count) { return count == 2; });
}

// A ray that has just gone through one triangle, which it must not meet again.
struct Passing {
    RTCRayQueryContext context;
    unsigned body, triangle;
};
void skipPassed(const RTCFilterFunctionNArguments *args) {
    const auto *passing = reinterpret_cast<const Passing *>(args->context);
    const unsigned copy = RTCHitN_instID(args->hit, args->N, 0, 0);
    const unsigned body = copy == RTC_INVALID_GEOMETRY_ID ? RTCHitN_geomID(args->hit, args->N, 0) : copy;
    if (body == passing->body && RTCHitN_primID(args->hit, args->N, 0) == passing->triangle)
        args->valid[0] = 0;
}

// The sheen on the outside of glass: what it reflects, from lights.
struct Sheen {
    float alpha, bend;
    V3 value(V3 v, V3 l, float *density) const {
        *density = 0;
        if (l.z <= 0 || v.z <= 0)
            return {};
        const V3 h = unit(v + l);
        const float share = reflected(std::clamp(dot(v, h), 0.0f, 1.0f), bend), d = ggxD(h.z, alpha);
        *density = share * d * ggxG1(v.z, alpha) / (4 * v.z);
        return V3{1, 1, 1} * (share * d * ggxG2(v.z, l.z, alpha) / (4 * v.z));
    }
};

struct EmbreeScene {
    RTCDevice device = nullptr;
    RTCScene scene = nullptr;
    EmbreeScene() : device(rtcNewDevice(nullptr)) {
        if (device)
            scene = rtcNewScene(device);
    }
    ~EmbreeScene() {
        if (scene)
            rtcReleaseScene(scene);
        if (device)
            rtcReleaseDevice(device);
    }
    EmbreeScene(const EmbreeScene &) = delete;
    EmbreeScene &operator=(const EmbreeScene &) = delete;
};

struct Pixel {
    V3 light;            // With alpha multiplied in.
    float alpha = 0;
    V3 albedo, normal;   // Of the first surface, for the denoiser.
    float glow = 0;      // The share of paths that met a glow or the backdrop first.
    double squares = 0;
};

class Tracer {
public:
    Tracer(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment,
           const Settings &settings)
        : m_settings(settings) {
        if (!m_embree.device || !m_embree.scene) {
            problem = "Embree could not start.";
            return;
        }
        countCopies(shown);
        bool sceneLit = false;
        for (const SceneObject &object : shown) {
            if (!object.visible)
                continue;
            if (object.isLight()) {
                addLamp(object);
                sceneLit = true;
            } else if (object.hasMesh()) {
                addBody(object);
            }
        }
        rtcSetSceneFlags(m_embree.scene, RTC_SCENE_FLAG_ROBUST);
        rtcCommitScene(m_embree.scene);
        RTCBounds bounds;
        rtcGetSceneBounds(m_embree.scene, &bounds);
        const V3 across = V3{bounds.upper_x, bounds.upper_y, bounds.upper_z} - V3{bounds.lower_x, bounds.lower_y, bounds.lower_z};
        // Five centimetres, a bulb's size, and less in a scene of small things.
        m_lampRadius = 0.05f * std::clamp(length(across) / 4, 0.0f, 1.0f);
        const float total = m_glowPicker.total;
        for (Body &body : m_bodies)
            body.glowDensity = total > 0 ? luminance(body.glow) / total : 0;
        surround(environment, sceneLit);
        aim(shown, camera);
    }

    QString problem;

    // One more path through the pixel.
    void trace(int x, int y, int sample, Pixel *pixel) const {
        Sampler sampler{quint32(sample), hashed(quint32(x), quint32(y) + 0x51ed27u)};
        // A tent two pixels wide, which leaves smooth edges.
        const auto tent = [](float u) { return u < 0.5f ? std::sqrt(2 * u) - 1 : 1 - std::sqrt(2 - 2 * u); };
        const Sampler::Pair at = sampler.next(), lens = sampler.next();
        const float px = (2 * (x + 0.5f + tent(at.x)) / m_settings.size.width() - 1) * m_halfWidth;
        const float py = (1 - 2 * (y + 0.5f + tent(at.y)) / m_settings.size.height()) * m_halfHeight;
        const V3 straight = m_right * px + m_up * py + m_ahead;
        V3 origin = m_eye, way = straight;
        if (m_lensRadius > 0) {
            const float r = m_lensRadius * std::sqrt(lens.x), a = 2 * pi * lens.y;
            const V3 shift = m_right * (r * std::cos(a)) + m_up * (r * std::sin(a));
            origin = m_eye + shift, way = straight * m_focus - shift;
        }
        follow(origin, unit(way), sampler, pixel);
    }

private:
    void addLamp(const SceneObject &object) {
        Lamp lamp;
        const QQuaternion turn = QQuaternion::fromEulerAngles(object.rotation);
        lamp.sun = object.kind == "sun";
        lamp.spot = object.kind == "spot";
        lamp.shadow = object.castsShadow;
        lamp.light = linear(object.color) * object.strength;
        lamp.place = from(object.position);
        lamp.toward = unit(from(turn.rotatedVector({0, 0, lamp.sun ? 1.0f : -1.0f})));
        // The cone is edge to edge, with a soft rim in its last quarter, as
        // SceneLights.qml has it.
        lamp.cosOuter = std::cos(object.spotAngle * pi / 360);
        lamp.cosInner = std::cos(object.spotAngle * 0.75f * pi / 360);
        if (largest(lamp.light) > 0)
            m_lamps.push_back(lamp);
    }

    static TextureMapping mappingOf(const SceneObject &object) {
        const SceneTexture &texture = object.material.texture;
        TextureMapping mapping;
        mapping.kind = object.kind;
        mapping.scale = object.scale;
        mapping.size = texture.tileSize();
        mapping.rotation = texture.rotation;
        mapping.upright = texture.upright();
        return mapping;
    }
    int likeOf(const SceneObject &object, const PolyMesh &mesh) {
        return m_like.numberOf(mesh, drawnShading(object),
                               object.material.texture.isSet() ? std::optional(mappingOf(object)) : std::nullopt);
    }

    // How many objects have each mesh, to know which is worth holding once.
    void countCopies(const QVector<SceneObject> &shown) {
        for (const SceneObject &object : shown) {
            if (!object.visible || !object.hasMesh())
                continue;
            const size_t like = size_t(likeOf(object, evaluatedMesh(object)));
            m_users.resize(std::max(m_users.size(), like + 1));
            ++m_users[like];
        }
        m_forms.resize(m_users.size());
    }

    // The mesh's triangles, moved to where place puts them, or where they
    // are in the object with none; null when it has none.
    std::shared_ptr<Form> formOf(const SceneObject &object, const PolyMesh &mesh, const QMatrix4x4 *place, const Body &body) {
        const Mesh triangles = object.material.texture.isSet() ? triangulateTextured(mesh, drawnShading(object), mappingOf(object))
                                                               : triangulate(mesh, drawnShading(object));
        if (triangles.indices.isEmpty())
            return nullptr;
        auto form = std::make_shared<Form>();
        const size_t count = size_t(triangles.positions.size());
        form->points.reserve(count);
        form->normals.reserve(count);
        for (qsizetype i = 0; i < qsizetype(count); ++i) {
            form->points.push_back(from(place ? place->map(triangles.positions[i]) : triangles.positions[i]));
            form->normals.push_back(place ? body.turned(from(triangles.normals[i])) : from(triangles.normals[i]));
        }
        form->indices.assign(triangles.indices.cbegin(), triangles.indices.cend());
        if (!triangles.texcoords.isEmpty()) {
            form->texcoords.assign(triangles.texcoords.cbegin(), triangles.texcoords.cend());
            for (qsizetype i = 0; i < qsizetype(count); ++i) {
                form->tangents.push_back(from(place ? place->mapVector(triangles.tangents[i]) : triangles.tangents[i]));
                form->binormals.push_back(from(place ? place->mapVector(triangles.binormals[i]) : triangles.binormals[i]));
            }
        }
        return form;
    }

    // The form's triangles for Embree, or null without the memory for them.
    RTCGeometry trianglesOf(const Form &form) {
        RTCGeometry geometry = rtcNewGeometry(m_embree.device, RTC_GEOMETRY_TYPE_TRIANGLE);
        auto *vertices = static_cast<float *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3,
                                                                      3 * sizeof(float), form.points.size()));
        auto *indices = static_cast<quint32 *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3,
                                                                       3 * sizeof(quint32), form.indices.size() / 3));
        if (!vertices || !indices) {
            rtcReleaseGeometry(geometry);
            problem = "There wasn't enough memory for the scene's meshes.";
            return nullptr;
        }
        for (size_t i = 0; i < form.points.size(); ++i)
            vertices[3 * i] = form.points[i].x, vertices[3 * i + 1] = form.points[i].y, vertices[3 * i + 2] = form.points[i].z;
        std::copy(form.indices.cbegin(), form.indices.cend(), indices);
        rtcCommitGeometry(geometry);
        return geometry;
    }

    void addBody(const SceneObject &object) {
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.isEmpty())
            return;
        const SceneTexture &texture = object.material.texture;
        const QMatrix4x4 place = objectTransform(object);
        const QMatrix3x3 upright = place.normalMatrix();
        Body body;
        body.copy = true;
        for (int axis = 0; axis < 3; ++axis) {
            body.way[axis] = {place(0, axis), place(1, axis), place(2, axis)};
            body.upright[axis] = {upright(0, axis), upright(1, axis), upright(2, axis)};
        }
        // Copies held once are found through a second tree, which takes the
        // ray a little longer, so it is for what would fill the memory: the
        // copies past the first adding a hundred thousand corners. One that
        // is flattened to nothing can't be turned back, and is held whole.
        constexpr qsizetype manyCorners = 100000;
        const size_t like = size_t(likeOf(object, mesh));
        const float size = std::abs(dot(cross(body.way[0], body.way[1]), body.way[2]));
        const float full = length(body.way[0]) * length(body.way[1]) * length(body.way[2]);
        const bool once = (m_users[like] - 1) * mesh.vertices.size() >= manyCorners && full > 0 && size > 1e-6f * full;
        std::shared_ptr<Form> form = once && m_forms[like] ? m_forms[like] : formOf(object, mesh, once ? nullptr : &place, body);
        if (!form)
            return;
        RTCGeometry geometry = nullptr;
        if (once) {
            if (!form->tree) {
                RTCGeometry triangles = trianglesOf(*form);
                if (!triangles)
                    return;
                form->tree = rtcNewScene(m_embree.device);
                rtcAttachGeometry(form->tree, triangles);
                rtcReleaseGeometry(triangles);
                rtcSetSceneFlags(form->tree, RTC_SCENE_FLAG_ROBUST);
                rtcCommitScene(form->tree);
                m_forms[like] = form;
            }
            geometry = rtcNewGeometry(m_embree.device, RTC_GEOMETRY_TYPE_INSTANCE);
            rtcSetGeometryInstancedScene(geometry, form->tree);
            rtcSetGeometryTimeStepCount(geometry, 1);
            rtcSetGeometryTransform(geometry, 0, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, place.constData());
            rtcCommitGeometry(geometry);
        } else if (!(geometry = trianglesOf(*form))) {
            return;
        }
        body.copy = once;
        body.color = linear(object.color);
        body.glow = body.color * object.material.emission;
        body.metallic = std::clamp(object.material.metallic, 0.0f, 1.0f);
        body.roughness = std::clamp(object.material.roughness, 0.0f, 1.0f);
        body.transmission = std::clamp(object.material.transmission, 0.0f, 1.0f) * (1 - body.metallic);
        body.ior = std::clamp(object.material.ior, SurfaceMaterial::minIor, SurfaceMaterial::maxIor);
        if (body.transmission > 0) {
            if (form->open < 0)
                form->open = !closed(mesh);
            body.thin = form->open;
            m_glass = true;
        }
        if (texture.isSet()) {
            body.image = Map(texture.image, true);
            body.normal = Map(texture.normalMap(), false);
            body.rough = Map(texture.roughnessMap(), false);
        }
        rtcAttachGeometryByID(m_embree.scene, geometry, unsigned(m_bodies.size()));
        rtcReleaseGeometry(geometry);
        if (largest(body.glow) > 0) {
            const auto point = [&](size_t corner) {
                const V3 p = form->points[form->indices[corner]];
                return once ? from(place.map(QVector3D(p.x, p.y, p.z))) : p;
            };
            for (size_t i = 0; i + 2 < form->indices.size(); i += 3) {
                const V3 a = point(i);
                GlowTriangle triangle{a, point(i + 1) - a, point(i + 2) - a, {}, int(m_bodies.size())};
                const V3 square = cross(triangle.ab, triangle.ac);
                const float area = length(square) / 2;
                if (area <= 0)
                    continue;
                triangle.normal = square * (0.5f / area);
                m_glows.push_back(triangle);
                m_glowPicker.add(area * luminance(body.glow));
            }
        }
        // Embree has the points of one held where it is, and nothing else
        // asks for them.
        if (!once)
            std::vector<V3>().swap(form->points);
        body.form = std::move(form);
        m_bodies.push_back(std::move(body));
    }

    void surround(const Environment &environment, bool sceneLit) {
        const float turn = float(environment.rotation) * pi / 180, strength = float(environment.strength);
        const QQuaternion turned = QQuaternion::fromEulerAngles(0, float(environment.rotation), 0);
        const V3 back = m_settings.transparent ? V3{} : linear(m_settings.background);
        m_background = back;
        m_backdropShown = environment.visible && !m_settings.transparent;
        const auto addSun = [&](const QVector3D &toward, V3 light) {
            Lamp sun;
            sun.sun = true;
            sun.light = light;
            sun.toward = unit(from(turned.rotatedVector(toward)));
            if (largest(light) > 0)
                m_lamps.push_back(sun);
        };
        QString error;
        if (environment.isImage()) {
            m_panorama = PanoramaFile::read(environment.image, &error);
            if (!m_panorama.isNull()) {
                m_sharp = [this](const QVector3D &way) { return m_panorama.radiance(way); };
                m_around.make(m_sharp, strength, turn);
                m_backdropStrength = strength;
                return;
            }
        }
        if (environment.isSky()) {
            const auto sky = std::make_shared<SkyModel::Sky>(environment.sunHeight);
            m_sharp = [sky](const QVector3D &way) { return sky->radiance(way, true); };
            m_around.make([sky](const QVector3D &way) { return sky->radiance(way, false); }, strength, turn);
            m_backdropStrength = strength;
            addSun(SkyModel::sunDirection(environment.sunHeight),
                   linear(SkyModel::sunColor(environment.sunHeight)) * float(SkyModel::sunBrightness(environment.sunHeight) * strength));
            return;
        }
        // The studio, dimmer beside the scene's own lights, with its key light
        // when it has none: StudioEnvironment.qml and StudioLight.qml.
        m_sharp = [](const QVector3D &way) { return StudioProbe::radiance(way); };
        m_backdropStrength = (sceneLit ? 0.35f : 0.55f) * strength;
        m_around.make(m_sharp, m_backdropStrength, turn);
        if (!sceneLit)
            addSun(SkyModel::sunDirection(studioKeyHeight), V3{1, 1, 1} * (studioKeyStrength * strength));
    }

    void aim(const QVector<SceneObject> &shown, const SceneObject &camera) {
        const QQuaternion turn = QQuaternion::fromEulerAngles(camera.rotation);
        m_eye = from(camera.position);
        m_right = from(turn.rotatedVector({1, 0, 0}));
        m_up = from(turn.rotatedVector({0, 1, 0}));
        m_ahead = from(turn.rotatedVector({0, 0, -1}));
        m_halfHeight = std::tan(camera.fieldOfView * pi / 360);
        m_halfWidth = m_halfHeight * m_settings.size.width() / m_settings.size.height();
        m_lensRadius = camera.blur / 2;
        m_focus = m_lensRadius > 0 ? float(focusOf(shown, camera)) : 1;
    }

    // Far enough off a surface not to meet it again, and no farther than the
    // numbers' own coarseness there asks for, so small scenes keep contact.
    static V3 lifted(V3 point, V3 flat, V3 way) {
        const float step = 2e-5f * std::max({std::abs(point.x), std::abs(point.y), std::abs(point.z)}) + 1e-7f;
        return point + flat * (dot(flat, way) >= 0 ? step : -step);
    }

    // What the ray meets first, but for the triangle of past it went through.
    Hit meet(V3 origin, V3 way, const Hit *past = nullptr) const {
        RTCRayHit ray{};
        ray.ray.org_x = origin.x, ray.ray.org_y = origin.y, ray.ray.org_z = origin.z;
        ray.ray.dir_x = way.x, ray.ray.dir_y = way.y, ray.ray.dir_z = way.z;
        ray.ray.tnear = 0, ray.ray.tfar = infinite, ray.ray.mask = unsigned(-1);
        ray.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        ray.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
        if (past) {
            Passing passing;
            rtcInitRayQueryContext(&passing.context);
            passing.body = unsigned(past->body), passing.triangle = past->triangle;
            RTCIntersectArguments arguments;
            rtcInitIntersectArguments(&arguments);
            arguments.context = &passing.context;
            arguments.filter = skipPassed;
            arguments.flags = RTCRayQueryFlags(arguments.flags | RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER);
            rtcIntersect1(m_embree.scene, &ray, &arguments);
        } else {
            rtcIntersect1(m_embree.scene, &ray);
        }
        Hit hit;
        if (ray.hit.geomID == RTC_INVALID_GEOMETRY_ID)
            return hit;
        const unsigned number = ray.hit.instID[0] == RTC_INVALID_GEOMETRY_ID ? ray.hit.geomID : ray.hit.instID[0];
        const Body &body = m_bodies[number];
        const Form &form = *body.form;
        hit.body = int(number);
        hit.triangle = ray.hit.primID;
        hit.distance = ray.ray.tfar;
        hit.point = origin + way * ray.ray.tfar;
        const quint32 *corner = &form.indices[3 * size_t(ray.hit.primID)];
        const float u = ray.hit.u, v = ray.hit.v, w = 1 - u - v;
        // A copy's is in its object's space.
        hit.flat = unit(body.turned({ray.hit.Ng_x, ray.hit.Ng_y, ray.hit.Ng_z}));
        if (dot(hit.flat, way) > 0)
            hit.flat = -hit.flat;
        hit.normal = unit(body.turned(form.normals[corner[0]]) * w + body.turned(form.normals[corner[1]]) * u + body.turned(form.normals[corner[2]]) * v);
        // Seen from behind, a surface faces the ray all the same.
        const bool behind = dot(hit.normal, hit.flat) < 0;
        hit.color = body.color, hit.glow = body.glow;
        hit.metallic = body.metallic, hit.roughness = body.roughness;
        hit.transmission = body.transmission, hit.ior = body.ior;
        hit.inside = behind;
        if (!form.texcoords.empty()) {
            const QVector2D at = form.texcoords[corner[0]] * w + form.texcoords[corner[1]] * u + form.texcoords[corner[2]] * v;
            if (body.image.isSet())
                hit.color *= body.image.at(at.x(), at.y());
            if (body.rough.isSet())
                hit.roughness *= body.rough.at(at.x(), at.y()).x;
            if (body.normal.isSet()) {
                const V3 bump = body.normal.at(at.x(), at.y()) * 2 - V3{1, 1, 1};
                const V3 t = body.directed(form.tangents[corner[0]] * w + form.tangents[corner[1]] * u + form.tangents[corner[2]] * v);
                const V3 b = body.directed(form.binormals[corner[0]] * w + form.binormals[corner[1]] * u + form.binormals[corner[2]] * v);
                if (dot(t, t) > 0 && dot(b, b) > 0)
                    hit.normal = unit(unit(t) * bump.x + unit(b) * bump.y + hit.normal * std::max(0.05f, bump.z));
            }
        }
        if (behind)
            hit.normal = -hit.normal;
        // A smoothed or bumped normal may lean away from the eye; it is eased
        // back until the surface can be seen at all.
        const float facing = -dot(hit.normal, way);
        if (facing < 0.01f)
            hit.normal = unit(hit.normal - way * (0.01f - facing));
        return hit;
    }

    bool blocked(V3 origin, V3 way, float distance) const {
        RTCRay ray{};
        ray.org_x = origin.x, ray.org_y = origin.y, ray.org_z = origin.z;
        ray.dir_x = way.x, ray.dir_y = way.y, ray.dir_z = way.z;
        ray.tnear = 0, ray.tfar = distance, ray.mask = unsigned(-1);
        rtcOccluded1(m_embree.scene, &ray);
        return ray.tfar < 0;
    }

    // The colour glass gives light that crosses its surface: a sheet's all at
    // once, a solid's half on the way in and half on the way out.
    V3 tint(const Hit &hit) const {
        if (m_bodies[size_t(hit.body)].thin)
            return hit.color;
        return {std::sqrt(hit.color.x), std::sqrt(hit.color.y), std::sqrt(hit.color.z)};
    }
    // What goes on through glass, for light that isn't followed as it bends.
    V3 passed(const Hit &hit, V3 way) const {
        return tint(hit) * (1 - reflected(std::min(1.0f, -dot(hit.normal, way)), 1 / hit.ior));
    }

    // How much light comes along here from so far away. Glass lets it through
    // tinted and unbent, where the surface lit says so: bent, it could only
    // be found by chance, and glass would cast a shadow as black as wood's.
    V3 clear(V3 origin, V3 way, float distance, bool throughGlass) const {
        if (!m_glass || !throughGlass)
            return blocked(origin, way, distance) ? V3{} : V3{1, 1, 1};
        V3 left{1, 1, 1};
        Hit hit;
        for (int i = 0; i < 32; ++i) {
            const Hit past = hit;
            hit = meet(origin, way, i ? &past : nullptr);
            if (hit.body < 0 || hit.distance >= distance)
                return left;
            if (hit.transmission <= 0)
                return {};
            left *= passed(hit, way) * hit.transmission;
            distance -= hit.distance;
            origin = hit.point;
        }
        return {};
    }

    // Light straight from one lamp.
    template <typename Kind>
    V3 lampLight(const Lamp &lamp, const Hit &hit, const Frame &frame, const Kind &surface, V3 v, bool throughGlass,
                 Sampler::Pair u) const {
        V3 way;
        float distance = infinite, weight = 1;
        V3 light = lamp.light;
        if (lamp.sun) {
            const float cosine = 1 - u.x * (1 - sunCos), sine = std::sqrt(std::max(0.0f, 1 - cosine * cosine));
            way = Frame(lamp.toward).out({sine * std::cos(2 * pi * u.y), sine * std::sin(2 * pi * u.y), cosine});
        } else {
            const V3 middle = lamp.place - hit.point;
            const float d2 = dot(middle, middle);
            if (d2 <= 0)
                return {};
            const V3 straight = middle * (1 / std::sqrt(d2));
            const float r = m_lampRadius * std::sqrt(u.x), a = 2 * pi * u.y;
            const V3 target = lamp.place + Frame(straight).out({r * std::cos(a), r * std::sin(a), 0}) - hit.point;
            distance = length(target);
            way = target * (1 / distance);
            light = light * (1 / (1 + d2 / 10));
            if (lamp.spot)
                light = light * smooth(lamp.cosOuter, lamp.cosInner, -dot(straight, lamp.toward));
        }
        if (largest(light) <= 0 || dot(way, hit.flat) <= 0)
            return {};
        float density = 0;
        const V3 sent = surface.value(v, frame.in(way), &density);
        // A mirror finds the sun by chance too; the two share it.
        if (lamp.sun)
            weight = trust(1 / sunSolidAngle, density);
        const V3 result = sent * light * (pi * weight);
        if (largest(result) <= 0 || !lamp.shadow)
            return result;
        return result * clear(lifted(hit.point, hit.flat, way), way, distance * 0.9999f, throughGlass);
    }

    template <typename Kind>
    V3 direct(const Hit &hit, const Frame &frame, const Kind &surface, V3 v, bool first, bool throughGlass, Sampler &sampler) const {
        V3 sum;
        // Every lamp where the eye looks, one by chance where light only
        // bounces.
        if (first && m_lamps.size() <= 8) {
            for (const Lamp &lamp : m_lamps)
                sum += lampLight(lamp, hit, frame, surface, v, throughGlass, sampler.next());
        } else if (!m_lamps.empty()) {
            const size_t count = m_lamps.size();
            const size_t which = std::min(size_t(sampler.next().x * count), count - 1);
            sum += lampLight(m_lamps[which], hit, frame, surface, v, throughGlass, sampler.next()) * float(count);
        }
        if (!m_around.dark()) {
            const Sampler::Pair cell = sampler.next(), inside = sampler.next();
            const V3 way = m_around.pick(cell, inside);
            const float chance = m_around.density(way);
            float density = 0;
            if (chance > 0 && dot(way, hit.flat) > 0) {
                // Its own statement: the density must be known before it is weighed.
                const V3 sent = surface.value(v, frame.in(way), &density);
                const V3 light = sent * m_around.at(way) * (trust(chance, density) / chance);
                if (largest(light) > 0)
                    sum += light * clear(lifted(hit.point, hit.flat, way), way, infinite, throughGlass);
            }
        }
        if (!m_glows.empty()) {
            const Sampler::Pair which = sampler.next(), at = sampler.next();
            const GlowTriangle &triangle = m_glows[size_t(m_glowPicker.pick(which.x))];
            const Body &body = m_bodies[size_t(triangle.body)];
            const float s = std::sqrt(at.x);
            const V3 target = triangle.a + triangle.ab * (s * (1 - at.y)) + triangle.ac * (s * at.y) - hit.point;
            const float d2 = dot(target, target), distance = std::sqrt(d2);
            if (distance > 0) {
                const V3 way = target * (1 / distance);
                const float leaning = std::abs(dot(way, triangle.normal));
                float density = 0;
                if (leaning > 1e-4f && dot(way, hit.flat) > 0) {
                    const float chance = body.glowDensity * d2 / leaning;
                    const V3 sent = surface.value(v, frame.in(way), &density);
                    const V3 light = sent * body.glow * (trust(chance, density) / chance);
                    if (largest(light) > 0)
                        sum += light * clear(lifted(hit.point, hit.flat, way), way, distance * 0.9999f, throughGlass);
                }
            }
        }
        return sum;
    }

    // How far light met by chance counts, when direct() could have found it
    // too: all of it where density is unfound, as only chance could.
    static constexpr float unfound = -1;
    static float byChance(float density, float other) { return density < 0 ? 1 : trust(density, other); }

    // Light that a path met by chance, once it left the scene.
    V3 beyond(V3 way, float density) const {
        V3 sum = m_around.dark() ? V3{} : m_around.at(way) * byChance(density, m_around.density(way));
        // Bent through glass, a sun is so small it would only leave specks.
        if (density >= 0)
            for (const Lamp &lamp : m_lamps)
                if (lamp.sun && dot(way, lamp.toward) >= sunCos)
                    sum += lamp.light * (pi / sunSolidAngle * trust(density, 1 / sunSolidAngle));
        return sum;
    }

    void follow(V3 origin, V3 way, Sampler &sampler, Pixel *pixel) const {
        V3 sum, carried{1, 1, 1};
        float density = unfound;
        // The surface scattered from, for as long as the path only goes
        // straight on through glass, was this far back.
        float travelled = 0;
        // Glass ahead is gone straight through, as clear() has it for the
        // same surface, so the light found the two ways is the same light.
        bool throughGlass = false;
        // Nothing but glass so far: the eye still sees along this path.
        bool seeing = true;
        Hit hit;
        bool passing = false;
        int scattered = 0;
        for (int step = 0; step < 64; ++step) {
            const Hit past = hit;
            hit = meet(origin, way, passing ? &past : nullptr);
            passing = false;
            // The eye's own sight of a light is kept within what a pixel can
            // show, so the edge of a lamp stays smooth; light found by a rare
            // path is kept from leaving a bright speck.
            const auto add = [&](V3 light, bool seen) {
                const V3 part = carried * light;
                const float limit = seen ? 4.0f : 12.0f, most = largest(part);
                if (std::isfinite(most))
                    sum += most > limit ? part * (limit / most) : part;
            };
            if (hit.body < 0) {
                if (step > 0) {
                    add(beyond(way, density), false);
                } else if (m_backdropShown) {
                    add(from(m_sharp(m_around.own(way))) * m_backdropStrength, true);
                    pixel->alpha += 1;
                    pixel->glow += 1;
                }
                break;
            }
            const V3 back = -way;
            const bool glows = largest(hit.glow) > 0;
            if (step == 0) {
                pixel->alpha += 1;
                pixel->normal += hit.normal;
                pixel->glow += glows ? 1 : 0;
                const V3 seen = hit.transmission > 0.5f ? V3{1, 1, 1} : hit.color + hit.glow;
                pixel->albedo += {std::min(seen.x, 1.0f), std::min(seen.y, 1.0f), std::min(seen.z, 1.0f)};
            }
            if (glows) {
                const float leaning = std::max(1e-4f, std::abs(dot(hit.flat, way))), far = travelled + hit.distance;
                add(hit.glow * byChance(density, m_bodies[size_t(hit.body)].glowDensity * far * far / leaning), seeing);
            }
            const Frame frame(hit.normal);
            const V3 v = frame.in(back);
            if (v.z <= 0)
                break;
            const bool glass = hit.transmission > 0 && (hit.transmission >= 1 || sampler.next().x < hit.transmission);
            if (glass && throughGlass) {
                carried *= passed(hit, way);
                travelled += hit.distance;
                origin = hit.point;
                passing = true;
            } else if (glass) {
                const bool thin = m_bodies[size_t(hit.body)].thin, inside = hit.inside && !thin;
                const float rough = std::clamp(hit.roughness, 0.0f, 1.0f), alpha = std::max(0.001f, rough * rough);
                const float bend = inside ? hit.ior : 1 / hit.ior;
                if (!inside)
                    add(direct(hit, frame, Sheen{alpha, bend}, v, scattered == 0, false, sampler), false);
                const V3 h = ggxNormal(v, alpha, sampler.next());
                const float vh = std::clamp(dot(v, h), 0.0f, 1.0f), share = reflected(vh, bend);
                travelled = 0;
                if (sampler.next().x < share) {
                    const V3 l = h * (2 * vh) - v;
                    const V3 next = frame.out(l);
                    if (l.z <= 0 || dot(next, hit.flat) <= 0)
                        break;
                    density = inside ? unfound : share * ggxD(h.z, alpha) * ggxG1(v.z, alpha) / (4 * v.z);
                    carried = carried * (ggxG2(v.z, l.z, alpha) / ggxG1(v.z, alpha));
                    origin = lifted(hit.point, hit.flat, next);
                    way = unit(next);
                    seeing = false;
                } else {
                    V3 next = way;
                    if (!thin) {
                        const float t = std::sqrt(std::max(0.0f, 1 - bend * bend * (1 - vh * vh)));
                        const V3 l = v * -bend + h * (bend * vh - t);
                        if (l.z >= 0)
                            break;
                        carried = carried * ggxG1(-l.z, alpha);
                        next = unit(frame.out(l));
                        if (dot(next, hit.flat) >= 0)
                            break;
                    }
                    carried *= tint(hit);
                    density = unfound;
                    // From this side of the surface, so that a floor the
                    // glass stands on is still ahead.
                    origin = lifted(hit.point, hit.flat, back);
                    way = next;
                    passing = true;
                }
            } else {
                if (scattered >= m_settings.bounces)
                    break;
                const Surface surface(hit, v.z);
                // A mirror shows glass as it is; anything duller sees
                // straight through it.
                throughGlass = !(hit.metallic > 0.5f && hit.roughness < 0.25f);
                add(direct(hit, frame, surface, v, scattered == 0, throughGlass, sampler), false);
                const float choice = sampler.next().x;
                const V3 l = surface.sample(v, choice, sampler.next());
                const V3 sent = surface.value(v, l, &density);
                const V3 next = frame.out(l);
                if (density <= 0 || largest(sent) <= 0 || dot(next, hit.flat) <= 0)
                    break;
                carried *= sent * (1 / density);
                ++scattered;
                seeing = false;
                travelled = 0;
                origin = lifted(hit.point, hit.flat, next);
                way = unit(next);
            }
            // A path that carries little is ended by chance, the ones that go
            // on standing in for it.
            if (scattered > 2 || step > 8) {
                const float stay = std::min(0.95f, largest(carried));
                if (sampler.next().x >= stay)
                    break;
                carried = carried * (1 / stay);
            }
        }
        pixel->light += sum;
        const double l = std::min(1.0f, luminance(sum));
        pixel->squares += l * l;
    }

public:
    V3 background() const { return m_background; }

private:
    // StudioLight.qml's preview key: its height and brightness.
    static constexpr double studioKeyHeight = 50;
    static constexpr float studioKeyStrength = 0.9f;

    Settings m_settings;
    EmbreeScene m_embree;
    std::vector<Body> m_bodies;
    LikeMeshes m_like;
    std::vector<int> m_users;
    std::vector<std::shared_ptr<Form>> m_forms;
    std::vector<Lamp> m_lamps;
    std::vector<GlowTriangle> m_glows;
    Picker m_glowPicker;
    Surroundings m_around;
    Panorama m_panorama;
    std::function<QVector3D(const QVector3D &)> m_sharp;
    float m_backdropStrength = 1;
    bool m_backdropShown = false;
    V3 m_background;
    bool m_glass = false;
    float m_lampRadius = 0.05f;
    V3 m_eye, m_right, m_up, m_ahead;
    float m_halfWidth = 1, m_halfHeight = 1, m_lensRadius = 0, m_focus = 1;
};

// Light as the picture shows it: as it is up to 0.6, and above that eased
// toward white, so a bright spot keeps its shape rather than clipping.
float shown(float light) {
    constexpr float knee = 0.6f;
    return light <= knee ? std::max(0.0f, light) : knee + (1 - knee) * (1 - std::exp((knee - light) / (1 - knee)));
}

bool denoise(std::vector<V3> &light, std::vector<V3> &albedo, std::vector<V3> &normal, const QSize &size) {
#ifdef OMABLEND_OIDN
    static_assert(sizeof(V3) == 3 * sizeof(float));
    OIDNDevice device = oidnNewDevice(OIDN_DEVICE_TYPE_CPU);
    if (!device)
        return false;
    oidnCommitDevice(device);
    OIDNFilter filter = oidnNewFilter(device, "RT");
    std::vector<V3> clean(light.size());
    const size_t w = size_t(size.width()), h = size_t(size.height());
    const auto image = [&](const char *name, std::vector<V3> &pixels) {
        oidnSetSharedFilterImage(filter, name, pixels.data(), OIDN_FORMAT_FLOAT3, w, h, 0, 0, 0);
    };
    image("color", light);
    image("albedo", albedo);
    image("normal", normal);
    image("output", clean);
    oidnSetFilterBool(filter, "hdr", true);
    oidnCommitFilter(filter);
    oidnExecuteFilter(filter);
    const char *message = nullptr;
    const bool ok = oidnGetDeviceError(device, &message) == OIDN_ERROR_NONE;
    oidnReleaseFilter(filter);
    oidnReleaseDevice(device);
    if (ok)
        light.swap(clean);
    return ok;
#else
    Q_UNUSED(light) Q_UNUSED(albedo) Q_UNUSED(normal) Q_UNUSED(size)
    return false;
#endif
}

} // namespace

bool available() { return true; }
bool canDenoise() {
#ifdef OMABLEND_OIDN
    return true;
#else
    return false;
#endif
}

Result render(const QVector<SceneObject> &shownObjects, const SceneObject &camera, const Environment &environment,
              const Settings &settings, const std::function<bool(int, int)> &progress) {
    Result result;
    QElapsedTimer timer;
    timer.start();
    const int w = settings.size.width(), h = settings.size.height();
    if (w <= 0 || h <= 0 || settings.samples <= 0) {
        result.problem = "A traced render needs a size and at least one sample.";
        return result;
    }
    const Tracer tracer(shownObjects, camera, environment, settings);
    if (!tracer.problem.isEmpty()) {
        result.problem = tracer.problem;
        return result;
    }
    albedoTable(); // Made before the threads all want it.
    const size_t count = size_t(w) * size_t(h);
    std::vector<Pixel> pixels(count);
    const int threads = std::max(1u, std::thread::hardware_concurrency());
    int done = 0;
    while (done < settings.samples) {
        if (progress && !progress(done, settings.samples))
            return result;
        // One path first, then more at a time, so a time limit is kept to
        // within a pass and a quick render isn't spent starting threads.
        int pass = std::min({std::max(1, done), 16, settings.samples - done});
        if (settings.seconds > 0 && done > 0) {
            const double each = timer.elapsed() / 1000.0 / done, left = settings.seconds - timer.elapsed() / 1000.0;
            if (left < each)
                break;
            pass = std::clamp(int(left / each), 1, pass);
        }
        std::atomic<int> row{0};
        std::vector<std::thread> workers;
        for (int t = 0; t < threads; ++t)
            workers.emplace_back([&] {
                for (int y; (y = row++) < h;)
                    for (int x = 0; x < w; ++x)
                        for (int s = done; s < done + pass; ++s)
                            tracer.trace(x, y, s, &pixels[size_t(y) * size_t(w) + size_t(x)]);
            });
        for (std::thread &worker : workers)
            worker.join();
        done += pass;
    }

    std::vector<V3> light(count), albedo(count), normal(count);
    double noise = 0;
    qint64 counted = 0;
    const float share = 1.0f / done;
    for (size_t i = 0; i < count; ++i) {
        const Pixel &pixel = pixels[i];
        light[i] = pixel.light * share, albedo[i] = pixel.albedo * share, normal[i] = pixel.normal * share;
        if (pixel.alpha > 0 && done > 1) {
            const double mean = std::min(1.0f, luminance(light[i]));
            noise += std::sqrt(std::max(0.0, pixel.squares / done - mean * mean) / (done - 1));
            ++counted;
        }
    }
    result.noise = counted ? noise / counted : 0;
    result.denoised = settings.denoise && denoise(light, albedo, normal, settings.size);

    result.image = QImage(w, h, QImage::Format_RGBA8888);
    const QColor back = settings.background;
    QImage plain(w, h, QImage::Format_RGBA8888);
    const auto byte = [](float c) { return uchar(std::clamp(c, 0.0f, 1.0f) * 255 + 0.5f); };
    for (int y = 0; y < h; ++y) {
        uchar *out = result.image.scanLine(y), *bare = plain.scanLine(y);
        for (int x = 0; x < w; ++x, out += 4, bare += 4) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const float alpha = std::min(1.0f, pixels[i].alpha * share);
            const uchar clear[4] = {uchar(back.red()), uchar(back.green()), uchar(back.blue()), uchar(settings.transparent ? 0 : 255)};
            if (alpha <= 0) {
                std::copy(clear, clear + 4, out);
                std::copy(clear, clear + 4, bare);
                continue;
            }
            const V3 straight = light[i] * (1 / alpha);
            V3 seen{shown(straight.x), shown(straight.y), shown(straight.z)};
            if (!settings.transparent)
                seen = mix(tracer.background(), seen, alpha);
            out[0] = byte(toSrgb(seen.x)), out[1] = byte(toSrgb(seen.y)), out[2] = byte(toSrgb(seen.z));
            out[3] = settings.transparent ? byte(alpha) : 255;
            if (pixels[i].glow > 0)
                std::copy(clear, clear + 4, bare);
            else
                std::copy(out, out + 4, bare);
        }
    }
    result.withoutGlow = plain;
    result.samples = done;
    result.seconds = timer.elapsed() / 1000.0;
    return result;
}

} // namespace PathTrace

#endif
