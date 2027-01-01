#include "envprobe.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <atomic>
#include <memory>
#include <vector>
#include <thread>

namespace {
QVector3D mix(const QVector3D &a, const QVector3D &b, float t) { return a + (b - a) * t; }

float smoothstep(float low, float high, float x) {
    const float t = std::clamp((x - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// One level of a cube map: six faces of size squared texels, rows from the
// face's first.
struct CubeLevel {
    int size = 0;
    QVector<QVector3D> faces[6];

    explicit CubeLevel(int side = 0) : size(side) {
        for (QVector<QVector3D> &face : faces)
            face.resize(qsizetype(side) * side);
    }

    // Bilinear within the face the way falls on, clamped at its edges: the
    // seams are a texel wide, which no level here is coarse enough to show.
    QVector3D sample(const QVector3D &cube) const {
        int face;
        double u, v;
        faceOf(cube, &face, &u, &v);
        const double x = std::clamp((u + 1) / 2 * size - 0.5, 0.0, size - 1.0);
        const double y = std::clamp((v + 1) / 2 * size - 0.5, 0.0, size - 1.0);
        const int x0 = int(x), y0 = int(y);
        const int x1 = std::min(x0 + 1, size - 1), y1 = std::min(y0 + 1, size - 1);
        const float fx = float(x - x0), fy = float(y - y0);
        const QVector<QVector3D> &f = faces[face];
        const QVector3D top = mix(f[y0 * size + x0], f[y0 * size + x1], fx);
        const QVector3D bottom = mix(f[y1 * size + x0], f[y1 * size + x1], fx);
        return mix(top, bottom, fy);
    }

    CubeLevel halved() const {
        CubeLevel half(std::max(1, size / 2));
        const int step = size / half.size;
        for (int face = 0; face < 6; ++face) {
            for (int y = 0; y < half.size; ++y) {
                for (int x = 0; x < half.size; ++x) {
                    QVector3D sum;
                    for (int yy = 0; yy < step; ++yy)
                        for (int xx = 0; xx < step; ++xx)
                            sum += faces[face][(y * step + yy) * size + x * step + xx];
                    half.faces[face][y * half.size + x] = sum / float(step * step);
                }
            }
        }
        return half;
    }

    // The face a way falls on, and where on it from -1 to 1: the inverse of
    // ProbeBake::texelDirection.
    static void faceOf(const QVector3D &d, int *face, double *u, double *v) {
        const double ax = std::abs(d.x()), ay = std::abs(d.y()), az = std::abs(d.z());
        if (ax >= ay && ax >= az) {
            *face = d.x() > 0 ? 0 : 1;
            *u = (d.x() > 0 ? -d.z() : d.z()) / ax;
            *v = -d.y() / ax;
        } else if (ay >= az) {
            *face = d.y() > 0 ? 2 : 3;
            *u = d.x() / ay;
            *v = (d.y() > 0 ? d.z() : -d.z()) / ay;
        } else {
            *face = d.z() > 0 ? 4 : 5;
            *u = (d.z() > 0 ? d.x() : -d.x()) / az;
            *v = -d.y() / az;
        }
    }
};

// Runs work(row) for rows 0 to count - 1 over every core.
void parallel(int count, const std::function<void(int)> &work) {
    const int threads = std::clamp(int(std::thread::hardware_concurrency()), 1, 16);
    std::vector<std::thread> pool;
    std::atomic<int> next{0};
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            for (int row = next++; row < count; row = next++)
                work(row);
        });
    }
    for (std::thread &thread : pool)
        thread.join();
}

// The solid angle a texel of a face of side size covers, at u, v.
double texelSolidAngle(int size, double u, double v) {
    const double d = 1 + u * u + v * v;
    return 4.0 / (double(size) * size * d * std::sqrt(d));
}

QVector3D radicalPoint(int i, int count) {
    quint32 bits = quint32(i);
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return {float(i) / count, float(bits) * 2.3283064365386963e-10f, 0};
}

// One sample of a GGX lobe about the normal (0, 0, 1): the way the light
// comes from, its weight, and the pyramid's levels to read it from.
struct LobeSample {
    QVector3D way;
    float weight;
    int low, high;
    float between;
};

// The samples for a surface of roughness alpha (GGX, the roughness
// squared), importance sampled, each read from the level as coarse as its
// share of the lobe, so few samples give a smooth result. The same for
// every texel, turned to each one's normal.
QVector<LobeSample> lobeSamples(double alpha, int samples, int baseSize, int levels) {
    QVector<LobeSample> lobe;
    const double a2 = alpha * alpha;
    const double texel = 4 * M_PI / (6.0 * baseSize * baseSize);
    for (int i = 0; i < samples; ++i) {
        const QVector3D xi = radicalPoint(i, samples);
        const double phi = 2 * M_PI * xi.x();
        const double cosTheta = std::sqrt((1 - xi.y()) / (1 + (a2 - 1) * xi.y()));
        const double sinTheta = std::sqrt(std::max(0.0, 1 - cosTheta * cosTheta));
        const QVector3D half(float(sinTheta * std::cos(phi)), float(sinTheta * std::sin(phi)), float(cosTheta));
        const float nh = half.z();
        const QVector3D way = half * (2 * nh) - QVector3D(0, 0, 1);
        if (way.z() <= 0)
            continue;
        const double denominator = nh * nh * (a2 - 1) + 1;
        const double pdf = a2 / (M_PI * denominator * denominator) / 4;
        const double share = 1 / (samples * pdf + 1e-9);
        const double lod = std::clamp(0.5 * std::log2(share / texel) + 1, 0.0, double(levels - 1));
        const int low = int(lod);
        lobe << LobeSample{way, way.z(), low, std::min(low + 1, levels - 1), float(lod - low)};
    }
    return lobe;
}

// The light a surface reflects along its normal: the lobe's samples turned
// to it and read from pyramid, the soft light halved down to a texel.
QVector3D prefiltered(const QVector<CubeLevel> &pyramid, const QVector3D &normal, const QVector<LobeSample> &lobe) {
    const QVector3D up = std::abs(normal.z()) < 0.999f ? QVector3D(0, 0, 1) : QVector3D(1, 0, 0);
    const QVector3D tangentX = QVector3D::crossProduct(up, normal).normalized();
    const QVector3D tangentY = QVector3D::crossProduct(normal, tangentX);
    QVector3D sum;
    float weight = 0;
    for (const LobeSample &sample : lobe) {
        const QVector3D way = tangentX * sample.way.x() + tangentY * sample.way.y() + normal * sample.way.z();
        const QVector3D value = sample.between > 0
                                  ? mix(pyramid[sample.low].sample(way), pyramid[sample.high].sample(way), sample.between)
                                  : pyramid[sample.low].sample(way);
        sum += value * sample.weight;
        weight += sample.weight;
    }
    return weight > 0 ? sum / weight : QVector3D();
}

// A finite, non-negative value that fits a half float.
float halfSafe(float value) {
    if (!std::isfinite(value) || value < 0)
        return 0;
    return std::min(value, 65000.0f);
}

void putHalves(QByteArray *out, const QVector<QVector3D> &texels) {
    const qsizetype start = out->size();
    out->resize(start + texels.size() * 8);
    auto *to = reinterpret_cast<qfloat16 *>(out->data() + start);
    for (const QVector3D &texel : texels) {
        *to++ = qfloat16(halfSafe(texel.x()));
        *to++ = qfloat16(halfSafe(texel.y()));
        *to++ = qfloat16(halfSafe(texel.z()));
        *to++ = qfloat16(1.0f);
    }
}

// KTX 1, as Qt's baker writes it: its identifier, and its one key, which
// tells Qt Quick 3D the levels are prefiltered already.
const char ktxIdentifier[12] = {'\xAB', 'K', 'T', 'X', ' ', '1', '1', '\xBB', '\r', '\n', '\x1A', '\n'};
const QByteArray bakerKey = QByteArray("QT_IBL_BAKER_VERSION\0" "1\0", 23);

QByteArray keyValues() {
    QByteArray block;
    quint32 length = quint32(bakerKey.size());
    block.append(reinterpret_cast<const char *>(&length), 4);
    block.append(bakerKey);
    while (block.size() % 4)
        block.append('\0');
    return block;
}

quint32 word(const QByteArray &data, qsizetype at) {
    if (at < 0 || at + 4 > data.size())
        return 0;
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData()) + at;
    return quint32(bytes[0]) | quint32(bytes[1]) << 8 | quint32(bytes[2]) << 16 | quint32(bytes[3]) << 24;
}
} // namespace

namespace ProbeBake {

QVector3D texelDirection(int face, int size, double x, double y) {
    const float u = float(2 * x / size - 1), v = float(2 * y / size - 1);
    QVector3D d;
    switch (face) {
    case 0: d = {1, -v, -u}; break;
    case 1: d = {-1, -v, u}; break;
    case 2: d = {u, 1, v}; break;
    case 3: d = {u, -1, -v}; break;
    case 4: d = {u, -v, 1}; break;
    default: d = {-u, -v, -1}; break;
    }
    return d.normalized();
}

QByteArray bake(const Radiance &sharp, const Radiance &soft, int size) {
    // The first level: the light as it is, a sample a texel.
    CubeLevel first(size);
    parallel(6 * size, [&](int row) {
        const int face = row / size, y = row % size;
        for (int x = 0; x < size; ++x)
            first.faces[face][y * size + x] = sharp(texelDirection(face, size, x + 0.5, y + 0.5));
    });
    // The soft light at half the size, two samples a side to a texel, then
    // halved down to a texel for the prefilter to read from.
    const int softSize = size / 2;
    CubeLevel base(softSize);
    parallel(6 * softSize, [&](int row) {
        const int face = row / softSize, y = row % softSize;
        for (int x = 0; x < softSize; ++x) {
            QVector3D sum;
            for (double dy : {0.25, 0.75})
                for (double dx : {0.25, 0.75})
                    sum += soft(texelDirection(face, softSize, x + dx, y + dy));
            base.faces[face][y * softSize + x] = sum / 4;
        }
    });
    QVector<CubeLevel> pyramid{base};
    while (pyramid.last().size > 1)
        pyramid << pyramid.last().halved();

    QVector<CubeLevel> out{first};
    for (int level = 1; level < levels - 1; ++level) {
        const int side = std::max(1, size >> level);
        const double roughness = level / 4.0, alpha = roughness * roughness;
        const QVector<LobeSample> lobe = lobeSamples(alpha, 128, pyramid.first().size, int(pyramid.size()));
        // A lobe spans about four times atan(alpha) across; worked out at
        // about four texels to that and then spread over the level's size,
        // which is far finer than it needs at these roughnesses, it costs a
        // fraction and looks the same.
        const double span = 4 * std::atan(alpha);
        const int worked = std::min(side, std::max(8, int(std::pow(2, std::ceil(std::log2(2 * M_PI / span))))));
        CubeLevel filtered(worked);
        parallel(6 * worked, [&](int row) {
            const int face = row / worked, y = row % worked;
            for (int x = 0; x < worked; ++x) {
                const QVector3D normal = texelDirection(face, worked, x + 0.5, y + 0.5);
                filtered.faces[face][y * worked + x] = prefiltered(pyramid, normal, lobe);
            }
        });
        if (worked == side) {
            out << filtered;
            continue;
        }
        CubeLevel spread(side);
        parallel(6 * side, [&](int row) {
            const int face = row / side, y = row % side;
            for (int x = 0; x < side; ++x)
                spread.faces[face][y * side + x] = filtered.sample(texelDirection(face, side, x + 0.5, y + 0.5));
        });
        out << spread;
    }
    // The last: what a matte surface facing each way gets, the soft light
    // weighed by the cosine over the hemisphere, from a level of 16 a side.
    const int side = std::max(1, size >> (levels - 1));
    const CubeLevel *source = &pyramid.first();
    for (const CubeLevel &level : pyramid)
        if (level.size >= 16)
            source = &level;
    CubeLevel matte(side);
    parallel(6 * side, [&](int row) {
        const int face = row / side, y = row % side;
        for (int x = 0; x < side; ++x) {
            const QVector3D normal = texelDirection(face, side, x + 0.5, y + 0.5);
            QVector3D sum;
            for (int f = 0; f < 6; ++f) {
                for (int sy = 0; sy < source->size; ++sy) {
                    for (int sx = 0; sx < source->size; ++sx) {
                        const QVector3D way = texelDirection(f, source->size, sx + 0.5, sy + 0.5);
                        const float along = QVector3D::dotProduct(way, normal);
                        if (along <= 0)
                            continue;
                        const double u = 2 * (sx + 0.5) / source->size - 1, v = 2 * (sy + 0.5) / source->size - 1;
                        sum += source->faces[f][sy * source->size + sx]
                             * float(along * texelSolidAngle(source->size, u, v) / M_PI);
                    }
                }
            }
            matte.faces[face][y * side + x] = sum;
        }
    });
    out << matte;

    QByteArray data(ktxIdentifier, 12);
    const QByteArray values = keyValues();
    const quint32 header[13] = {0x04030201, 0x140B, 2, 0x1908, 0x881A, 0x1908, quint32(size), quint32(size), 0, 0, 6,
                                quint32(levels), quint32(values.size())};
    data.append(reinterpret_cast<const char *>(header), sizeof header);
    data.append(values);
    for (const CubeLevel &level : out) {
        const quint32 bytes = quint32(level.size * level.size * 8);
        data.append(reinterpret_cast<const char *>(&bytes), 4);
        for (const QVector<QVector3D> &face : level.faces)
            putHalves(&data, face);
    }
    return data;
}

bool isBaked(const QByteArray &data) {
    if (data.size() < 64 || std::memcmp(data.constData(), ktxIdentifier, 12) != 0)
        return false;
    const quint32 size = word(data, 36), faces = word(data, 52), count = word(data, 56), kv = word(data, 60);
    if (word(data, 12) != 0x04030201 || word(data, 16) != 0x140B || word(data, 28) != 0x881A || faces != 6
        || count != quint32(levels) || size < 32 || size > 4096 || (size & (size - 1)) || word(data, 40) != size
        || qsizetype(64 + kv) > data.size() || data.mid(68, bakerKey.size()) != bakerKey)
        return false;
    qsizetype at = 64 + kv;
    for (quint32 level = 0; level < count; ++level) {
        const quint32 side = std::max(1u, size >> level);
        if (at + 4 > data.size() || word(data, at) != side * side * 8)
            return false;
        at += 4 + qsizetype(side) * side * 8 * 6;
    }
    return at == data.size();
}

QByteArray times(QByteArray data, float by) {
    if (!isBaked(data))
        return {};
    const quint32 size = word(data, 36);
    qsizetype at = 64 + word(data, 60);
    std::vector<float> numbers;
    for (int level = 0; level < levels; ++level) {
        const qsizetype side = std::max(1u, size >> level), count = side * side * 4 * 6;
        at += 4;
        auto *halves = reinterpret_cast<qfloat16 *>(data.data() + at);
        numbers.resize(size_t(count));
        qFloatFromFloat16(numbers.data(), halves, count);
        for (qsizetype i = 0; i < count; ++i)
            if (i % 4 != 3)
                numbers[size_t(i)] = halfSafe(numbers[size_t(i)] * by);
        qFloatToFloat16(halves, numbers.data(), count);
        at += count * 2;
    }
    return data;
}

QVector<QVector<QVector<QVector3D>>> read(const QByteArray &data, int *size) {
    QVector<QVector<QVector<QVector3D>>> result;
    if (!isBaked(data))
        return result;
    const int side0 = int(word(data, 36));
    if (size)
        *size = side0;
    qsizetype at = 64 + word(data, 60);
    for (int level = 0; level < levels; ++level) {
        const int side = std::max(1, side0 >> level);
        at += 4;
        QVector<QVector<QVector3D>> faces;
        for (int face = 0; face < 6; ++face) {
            QVector<QVector3D> texels(qsizetype(side) * side);
            const auto *from = reinterpret_cast<const qfloat16 *>(data.constData() + at);
            for (QVector3D &texel : texels) {
                texel = {float(from[0]), float(from[1]), float(from[2])};
                from += 4;
            }
            at += qsizetype(side) * side * 8;
            faces << texels;
        }
        result << faces;
    }
    return result;
}
} // namespace ProbeBake

QVector3D Panorama::radiance(const QVector3D &direction) const {
    if (isNull())
        return {};
    // Laid over the cube as Qt Quick 3D lays an image probe, as the
    // studio's bake shows: the image's left edge faces -X, a quarter of the
    // way along -Z, the middle +X and three quarters +Z.
    const QVector3D cube = direction.normalized();
    const double around = std::atan2(-cube.z(), -cube.x());
    const double up = std::asin(std::clamp(double(cube.y()), -1.0, 1.0));
    double x = (around / (2 * M_PI) + (around < 0 ? 1 : 0)) * width - 0.5;
    const double y = std::clamp((0.5 - up / M_PI) * height - 0.5, 0.0, height - 1.0);
    if (x < 0)
        x += width;
    const int x0 = int(x) % width, x1 = (x0 + 1) % width;
    const int y0 = int(y), y1 = std::min(y0 + 1, height - 1);
    const float fx = float(x - std::floor(x)), fy = float(y - y0);
    const QVector3D top = mix(pixels[y0 * width + x0], pixels[y0 * width + x1], fx);
    const QVector3D bottom = mix(pixels[y1 * width + x0], pixels[y1 * width + x1], fx);
    return mix(top, bottom, fy);
}

namespace {
// Halves a panorama, each pixel the mean of four.
Panorama halvedPanorama(const Panorama &from) {
    Panorama half;
    half.width = std::max(1, from.width / 2);
    half.height = std::max(1, from.height / 2);
    half.pixels.resize(qsizetype(half.width) * half.height);
    for (int y = 0; y < half.height; ++y) {
        for (int x = 0; x < half.width; ++x) {
            const int x0 = std::min(2 * x, from.width - 1), x1 = std::min(2 * x + 1, from.width - 1);
            const int y0 = std::min(2 * y, from.height - 1), y1 = std::min(2 * y + 1, from.height - 1);
            half.pixels[y * half.width + x] = (from.pixels[y0 * from.width + x0] + from.pixels[y0 * from.width + x1]
                                               + from.pixels[y1 * from.width + x0] + from.pixels[y1 * from.width + x1])
                                            / 4;
        }
    }
    return half;
}

QVector3D fromRgbe(const uchar *rgbe) {
    if (rgbe[3] == 0)
        return {};
    const float scale = std::ldexp(1.0f, int(rgbe[3]) - 136);
    return {rgbe[0] * scale, rgbe[1] * scale, rgbe[2] * scale};
}

// One scanline of a Radiance file into line (width times four bytes), new
// run-length encoded or flat; at moves past it.
bool readScanline(const QByteArray &data, qsizetype *at, int width, uchar *line) {
    const auto *bytes = reinterpret_cast<const uchar *>(data.constData());
    const qsizetype end = data.size();
    qsizetype p = *at;
    if (width >= 8 && width < 32768 && p + 4 <= end && bytes[p] == 2 && bytes[p + 1] == 2 && !(bytes[p + 2] & 0x80)) {
        if (((bytes[p + 2] << 8) | bytes[p + 3]) != width)
            return false;
        p += 4;
        for (int channel = 0; channel < 4; ++channel) {
            int x = 0;
            while (x < width) {
                if (p >= end)
                    return false;
                int count = bytes[p++];
                if (count > 128) {
                    count -= 128;
                    if (p >= end || x + count > width)
                        return false;
                    const uchar value = bytes[p++];
                    for (int i = 0; i < count; ++i)
                        line[(x++) * 4 + channel] = value;
                } else {
                    if (count == 0 || x + count > width || p + count > end)
                        return false;
                    for (int i = 0; i < count; ++i)
                        line[(x++) * 4 + channel] = bytes[p++];
                }
            }
        }
    } else {
        // Flat, or the old run-length form of repeated pixels.
        int x = 0, shift = 0;
        while (x < width) {
            if (p + 4 > end)
                return false;
            const uchar *pixel = bytes + p;
            p += 4;
            if (pixel[0] == 1 && pixel[1] == 1 && pixel[2] == 1) {
                if (x == 0)
                    return false;
                // Each such run right after another counts 256 times as much,
                // and from the third on that is more than any row has.
                if (shift > 8 && pixel[3])
                    return false;
                const int count = shift > 8 ? 0 : pixel[3] << shift;
                if (x + count > width)
                    return false;
                for (int i = 0; i < count; ++i, ++x)
                    std::memcpy(line + x * 4, line + (x - 1) * 4, 4);
                shift += 8;
            } else {
                std::memcpy(line + x * 4, pixel, 4);
                ++x;
                shift = 0;
            }
        }
    }
    *at = p;
    return true;
}

float linearFromSrgb(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
} // namespace

namespace PanoramaFile {

Panorama readHdr(const QByteArray &data, QString *error, int widest) {
    Panorama result;
    if (!data.startsWith("#?RADIANCE") && !data.startsWith("#?RGBE")) {
        *error = "not a Radiance HDR file";
        return result;
    }
    // The header: lines up to a blank one, then the size line.
    qsizetype at = 0;
    bool rgbe = true;
    while (true) {
        const qsizetype end = data.indexOf('\n', at);
        if (end < 0) {
            *error = "its header has no end";
            return result;
        }
        const QByteArray line = data.mid(at, end - at).trimmed();
        at = end + 1;
        if (line.isEmpty())
            break;
        if (line.startsWith("FORMAT=") && line != "FORMAT=32-bit_rle_rgbe")
            rgbe = false;
    }
    if (!rgbe) {
        *error = "only RGBE Radiance files are read, not XYZE";
        return result;
    }
    const qsizetype end = data.indexOf('\n', at);
    const QList<QByteArray> size = data.mid(at, end - at).trimmed().split(' ');
    if (end < 0 || size.size() != 4 || size[0] != "-Y" || size[2] != "+X") {
        *error = "only top-down, left-to-right Radiance files (-Y h +X w) are read";
        return result;
    }
    at = end + 1;
    const int height = size[1].toInt(), width = size[3].toInt();
    if (width <= 0 || height <= 0 || width > maxSide || height > maxSide) {
        *error = QString("its size, %1 by %2, is out of range").arg(width).arg(height);
        return result;
    }
    // Read a row at a time, and halved in both directions as it goes until
    // it fits, so memory stays small whatever the file.
    int factor = 1;
    while (width / factor > widest || height / factor > widest)
        factor *= 2;
    result.width = std::max(1, width / factor);
    result.height = std::max(1, height / factor);
    // No row takes less than a pixel, and a size alone is no reason to set memory
    // aside: the whole is once a sixteenth of the rows is really there.
    if (data.size() - at < qsizetype(height) * 4) {
        *error = "its pixels are cut short";
        return {};
    }
    const int begun = result.height / 16 + 1;
    result.pixels.resize(qsizetype(result.width) * begun);
    QByteArray line(qsizetype(width) * 4, '\0');
    auto *bytes = reinterpret_cast<uchar *>(line.data());
    for (int y = 0; y < height; ++y) {
        if (!readScanline(data, &at, width, bytes)) {
            *error = QString("row %1 of its pixels is cut short or broken").arg(y + 1);
            return {};
        }
        const int row = std::min(y / factor, result.height - 1);
        if (row == begun && result.pixels.size() == qsizetype(result.width) * begun)
            result.pixels.resize(qsizetype(result.width) * result.height);
        for (int x = 0; x < width; ++x) {
            const int column = std::min(x / factor, result.width - 1);
            result.pixels[row * result.width + column] += fromRgbe(bytes + x * 4) / float(factor * factor);
        }
    }
    return result;
}

Panorama read(const QString &path, QString *error, int widest) {
    QFile file(path);
    if (!QFileInfo(path).isFile()) {
        *error = QFileInfo::exists(path) ? "not a file" : "missing";
        return {};
    }
    if (file.size() > maxBytes) {
        *error = QString("too large (over %1 MB)").arg(maxBytes / (1024 * 1024));
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        *error = "unreadable: " + file.errorString();
        return {};
    }
    const QString suffix = QFileInfo(path).suffix().toLower();
    if (suffix == "hdr" || suffix == "pic" || suffix == "rgbe") {
        Panorama panorama = readHdr(file.readAll(), error, widest);
        if (!panorama.isNull())
            error->clear();
        return panorama;
    }
    if (suffix == "exr") {
        *error = "OpenEXR, which isn't read; save it as a Radiance .hdr";
        return {};
    }
    QImageReader reader(&file);
    const QSize size = reader.size();
    if (!size.isValid() || size.width() > maxSide || size.height() > maxSide) {
        *error = size.isValid() ? QString("its size, %1 by %2, is out of range").arg(size.width()).arg(size.height())
                                : "not an image Omablend reads (.hdr, .png or .jpg)";
        return {};
    }
    if (size.width() > widest)
        reader.setScaledSize(QSize(widest, std::max(1, size.height() * widest / size.width())));
    QImage image = reader.read();
    if (image.isNull()) {
        *error = "unreadable: " + reader.errorString();
        return {};
    }
    image = image.convertToFormat(QImage::Format_RGB888);
    Panorama result;
    result.width = image.width();
    result.height = image.height();
    result.pixels.resize(qsizetype(result.width) * result.height);
    float table[256];
    for (int i = 0; i < 256; ++i)
        table[i] = linearFromSrgb(i / 255.0f);
    for (int y = 0; y < result.height; ++y) {
        const uchar *row = image.constScanLine(y);
        for (int x = 0; x < result.width; ++x)
            result.pixels[y * result.width + x] = {table[row[x * 3]], table[row[x * 3 + 1]], table[row[x * 3 + 2]]};
    }
    error->clear();
    return result;
}

float lightScale(const Panorama &panorama) {
    // The way it lights most, of straight up and the four sides, gives a matte
    // surface this much light: at strength 1 a light floor under it renders
    // bright but short of white. It is read from a small copy.
    constexpr double imageLight = 1.2;
    Panorama small = panorama;
    while (small.width > 64)
        small = halvedPanorama(small);
    const QVector3D ways[] = {{0, 1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
    double most = 0;
    for (const QVector3D &way : ways) {
        QVector3D sum;
        for (int y = 0; y < small.height; ++y) {
            const double up = (0.5 - (y + 0.5) / small.height) * M_PI;
            for (int x = 0; x < small.width; ++x) {
                const double around = (x + 0.5) / small.width * 2 * M_PI;
                const QVector3D d(float(-std::cos(up) * std::cos(around)), float(std::sin(up)),
                                  float(-std::cos(up) * std::sin(around)));
                const float along = QVector3D::dotProduct(d, way);
                if (along > 0)
                    sum += small.pixels[y * small.width + x] * float(along * std::cos(up));
            }
        }
        const QVector3D light = sum * float(2 * M_PI * M_PI / (small.width * small.height) / M_PI);
        most = std::max(most, 0.2126 * light.x() + 0.7152 * light.y() + 0.0722 * light.z());
    }
    return float(most > 1e-6 ? imageLight / most : 1);
}

} // namespace PanoramaFile

namespace SkyModel {
namespace {
// The sun's bearing at rotation 0, the studio key light's (StudioLight.qml).
constexpr double bearing = 20;
// How far up the sun is, 0 at the horizon to 1 at 60 degrees and over.
float elevation(double height) { return smoothstep(0, 60, float(height)); }
// 0 for a low sun, 1 for a high one: how far from sunset the colours are.
float daylight(double height) { return smoothstep(2, 40, float(height)); }
} // namespace

QVector3D sunDirection(double height) {
    const double up = qDegreesToRadians(std::clamp(height, 0.0, 90.0));
    const double around = qDegreesToRadians(bearing);
    return QVector3D(float(std::cos(up) * std::sin(around)), float(std::sin(up)), float(std::cos(up) * std::cos(around)));
}

QColor sunColor(double height) {
    // Low, the light has come through much more air, and its blue is gone.
    const QVector3D low(1.0f, 0.52f, 0.26f), high(1.0f, 0.96f, 0.9f);
    const QVector3D c = mix(low, high, daylight(height));
    return QColor::fromRgbF(c.x(), c.y(), c.z());
}

double sunBrightness(double height) { return 0.45 + 0.35 * elevation(height); }

Sky::Sky(double height) {
    sun = sunDirection(height);
    const float day = daylight(height);
    // How much of the sky's light there is: a low sun's sky is dimmer.
    level = 0.8f + 0.2f * elevation(height);
    // Blue overhead, paler to the horizon, and a low sun's horizon warm.
    const QVector3D zenithHigh(0.15f, 0.27f, 0.55f), zenithLow(0.22f, 0.24f, 0.32f);
    const QVector3D horizonHigh(0.52f, 0.60f, 0.72f), horizonLow(0.60f, 0.46f, 0.32f);
    const QVector3D glowLow(1.20f, 0.55f, 0.22f), glowHigh(0.95f, 0.92f, 0.85f);
    zenith = mix(zenithLow, zenithHigh, day);
    horizon = mix(horizonLow, horizonHigh, day);
    glow = mix(glowLow, glowHigh, day);
    daylightShare = day;
    const QColor c = sunColor(height);
    colour = QVector3D(float(c.redF()), float(c.greenF()), float(c.blueF()));
    // The ground below: the light the sun and the sky give a matte grey
    // ground, a little warm.
    const float sunOnGround = float(sunBrightness(height) * std::max(0.0, std::sin(qDegreesToRadians(height))));
    ground = QVector3D(0.22f, 0.20f, 0.17f) * ((colour * sunOnGround).length() / 1.7f + 0.35f * level)
           + QVector3D(0.02f, 0.02f, 0.02f);
    discInner = float(std::cos(qDegreesToRadians(1.1)));
    discOuter = float(std::cos(qDegreesToRadians(1.6)));
}

QVector3D Sky::radiance(const QVector3D &direction, bool withSun) const {
    const QVector3D d = direction.normalized();
    const float toward = QVector3D::dotProduct(d, sun);
    const float facing = std::max(0.0f, toward);
    const float up = std::max(0.0f, d.y());
    QVector3D sky = mix(horizon, zenith, std::pow(up, 0.45f));
    // The glow round the sun, wide, and lower near the horizon for a low
    // sun.
    const float facing2 = facing * facing, facing4 = facing2 * facing2, facing8 = facing4 * facing4;
    const float facing64 = std::pow(facing8, 8.0f);
    sky += glow * (0.6f * facing4 + 0.3f * facing64) * (1 - 0.5f * std::sqrt(up) * daylightShare);
    sky *= level;
    // Below the horizon the ground, fading into the haze at the horizon.
    QVector3D light = d.y() >= 0 ? sky : mix(horizon * level, ground, smoothstep(0, 0.08f, -d.y()));
    // The disc, a little larger than the real one so it shows at a probe's
    // size, with a soft edge.
    if (withSun && toward > discOuter)
        light += colour * (40.0f * smoothstep(discOuter, discInner, toward));
    return light;
}

Panorama Sky::panorama(int width) const {
    Panorama made{width, width / 2, {}};
    made.pixels.reserve(qsizetype(made.width) * made.height);
    for (int y = 0; y < made.height; ++y) {
        const double up = (0.5 - (y + 0.5) / made.height) * M_PI;
        for (int x = 0; x < made.width; ++x) {
            const double around = (x + 0.5) / made.width * 2 * M_PI;
            made.pixels << radiance({float(-std::cos(up) * std::cos(around)), float(std::sin(up)), float(-std::cos(up) * std::sin(around))}, true);
        }
    }
    return made;
}

QVector3D radiance(const QVector3D &direction, double height, bool withSun) {
    return Sky(height).radiance(direction, withSun);
}
} // namespace SkyModel

namespace ProbeCache {

QString folder() {
    QString base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (base.isEmpty())
        base = QDir::homePath() + "/.cache";
    return base + "/omablend/environment";
}

namespace {
// For the run, when the cache can't be written: a folder of its own,
// made the first time it is needed and removed at exit.
std::unique_ptr<QTemporaryDir> &temporary() {
    static std::unique_ptr<QTemporaryDir> folder;
    return folder;
}
QString temporaryFolder(bool make) {
    if (!temporary() && make)
        temporary() = std::make_unique<QTemporaryDir>(QDir::tempPath() + "/omablend-environment-XXXXXX");
    return temporary() && temporary()->isValid() ? temporary()->path() : QString();
}

bool readable(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) && ProbeBake::isBaked(file.readAll());
}

bool write(const QString &path, const QByteArray &data) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}
} // namespace

void trim(const QString &keep) {
    QDir dir(folder());
    QFileInfoList files = dir.entryInfoList({"*.ktx"}, QDir::Files, QDir::Time);
    qint64 total = 0;
    for (const QFileInfo &info : files)
        total += info.size();
    // Newest first: drop from the end.
    while (total > maxBytes && !files.isEmpty()) {
        const QFileInfo oldest = files.takeLast();
        if (oldest.absoluteFilePath() == QFileInfo(keep).absoluteFilePath())
            continue;
        if (QFile::remove(oldest.absoluteFilePath()))
            total -= oldest.size();
    }
}

QString file(const QByteArray &key, const std::function<QByteArray()> &make, bool *fromCache, QString *error) {
    const QString name = QString::fromLatin1(
        QCryptographicHash::hash(key + "/bake " + QByteArray::number(ProbeBake::version), QCryptographicHash::Sha256)
            .toHex()
            .left(32)) + ".ktx";
    *fromCache = false;
    for (const QString &where : {folder(), temporaryFolder(false)}) {
        if (where.isEmpty())
            continue;
        const QString path = where + "/" + name;
        if (QFileInfo::exists(path) && readable(path)) {
            // Touched, so trimming keeps what is in use.
            QFile(path).setFileTime(QDateTime::currentDateTime(), QFileDevice::FileModificationTime);
            *fromCache = true;
            return path;
        }
    }
    const QByteArray data = make();
    if (data.isEmpty()) {
        if (error->isEmpty())
            *error = "nothing to bake";
        return {};
    }
    const QString cached = folder() + "/" + name;
    if (write(cached, data)) {
        trim(cached);
        return cached;
    }
    if (const QString where = temporaryFolder(true); !where.isEmpty() && write(where + "/" + name, data))
        return where + "/" + name;
    *error = "could not write the baked light anywhere";
    return {};
}
} // namespace ProbeCache

namespace {
// The sky's first level: a probe of 128 a side shows its gradient as
// smoothly as any larger one, with the sun's disc a few texels across.
constexpr int skySize = 256;
// An image's: 256 a side, so a visible image behind a render is about as
// sharp as the panorama itself up to a width of about 1000 pixels around.
constexpr int imageSize = 256;
} // namespace

EnvironmentProbe::EnvironmentProbe(QObject *parent) : QObject(parent) {}

void EnvironmentProbe::componentComplete() {
    m_building = false;
    update();
}

void EnvironmentProbe::setKind(const QString &kind) {
    if (kind == m_kind)
        return;
    m_kind = kind;
    emit inputChanged();
    update();
}

void EnvironmentProbe::setImage(const QString &image) {
    if (image == m_image)
        return;
    m_image = image;
    emit inputChanged();
    if (m_kind == "image")
        update();
}

void EnvironmentProbe::setSunHeight(double height) {
    if (height == m_sunHeight)
        return;
    m_sunHeight = height;
    emit inputChanged();
    if (m_kind == "sky")
        update();
}

QString EnvironmentProbe::bakedFile(const QString &kind, const QString &image, double sunHeight, QString *error,
                                    bool *fromCache) {
    bool cached = false;
    QString path;
    error->clear();
    if (kind == "sky") {
        const double height = std::clamp(sunHeight, 0.0, 90.0);
        path = ProbeCache::file(
            "sky " + QByteArray::number(height, 'g', 17), [height] {
                const SkyModel::Sky sky(height);
                return ProbeBake::bake([&sky](const QVector3D &d) { return sky.radiance(d, true); },
                                       [&sky](const QVector3D &d) { return sky.radiance(d, false); }, skySize);
            },
            &cached, error);
    } else if (kind == "image") {
        QFile file(image);
        const QFileInfo info(image);
        if (!info.isFile()) {
            *error = info.exists() ? "not a file" : "missing";
            return {};
        }
        if (info.size() > PanoramaFile::maxBytes) {
            *error = QString("too large (over %1 MB)").arg(PanoramaFile::maxBytes / (1024 * 1024));
            return {};
        }
        if (!file.open(QIODevice::ReadOnly)) {
            *error = "unreadable: " + file.errorString();
            return {};
        }
        // Keyed by the file's bytes, not its name or time, so a file
        // changed in place is baked again and a copy of one is not.
        QCryptographicHash hash(QCryptographicHash::Sha256);
        hash.addData(&file);
        file.close();
        path = ProbeCache::file(
            "image " + info.suffix().toLower().toUtf8() + " " + hash.result().toHex(), [image, error] {
                const Panorama panorama = PanoramaFile::read(image, error);
                if (panorama.isNull())
                    return QByteArray();
                const float scale = PanoramaFile::lightScale(panorama);
                const Radiance light = [&panorama, scale](const QVector3D &d) { return panorama.radiance(d) * scale; };
                return ProbeBake::bake(light, light, imageSize);
            },
            &cached, error);
    } else {
        return {};
    }
    if (fromCache)
        *fromCache = cached;
    return path;
}

void EnvironmentProbe::update() {
    if (m_building)
        return;
    QString error;
    const QString path = m_kind == "image" && m_image.isEmpty() ? QString()
                                                                 : bakedFile(m_kind, m_image, m_sunHeight, &error);
    if (m_kind == "image" && m_image.isEmpty())
        error = "no image given";
    const QUrl source = path.isEmpty() ? QUrl() : QUrl::fromLocalFile(path);
    if (source == m_source && error == m_problem)
        return;
    m_source = source;
    m_problem = error;
    emit changed();
}

DimmedProbe::~DimmedProbe() {
    for (const QString &file : std::as_const(m_files))
        QFile::remove(file);
}

void DimmedProbe::componentComplete() {
    m_building = false;
    update();
}

void DimmedProbe::setFrom(const QUrl &from) {
    if (from == m_from)
        return;
    m_from = from;
    m_data.clear();
    emit inputChanged();
    update();
}

void DimmedProbe::setBy(double by) {
    if (by == m_by)
        return;
    m_by = by;
    emit inputChanged();
    update();
}

void DimmedProbe::update() {
    if (m_building)
        return;
    QUrl source;
    if (!m_from.isEmpty()) {
        if (m_data.isEmpty())
            if (QFile file(m_from.scheme() == "qrc" ? ":" + m_from.path() : m_from.toLocalFile()); file.open(QIODevice::ReadOnly))
                m_data = file.readAll();
        // A name of its own each time, as Quick 3D keeps what it has read by name.
        static int made = 0;
        const QString folder = ProbeCache::temporaryFolder(true), path = folder + QString("/dimmed-%1.ktx").arg(++made);
        if (const QByteArray data = ProbeBake::times(m_data, float(m_by)); !data.isEmpty() && !folder.isEmpty() && ProbeCache::write(path, data)) {
            source = QUrl::fromLocalFile(path);
            m_files << path;
            // The one before may not have been read yet.
            while (m_files.size() > 2)
                QFile::remove(m_files.takeFirst());
        }
    }
    if (source == m_source)
        return;
    m_source = source;
    emit sourceChanged();
}
