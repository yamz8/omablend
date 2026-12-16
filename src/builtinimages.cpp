#include "builtinimages.h"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QImageReader>
#include <QMutex>
#include <QSaveFile>
#include <QStandardPaths>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <functional>
#include <thread>

// Each pattern is drawn once, as a height and a colour and a roughness for
// every pixel of one tile, from noise that repeats exactly at the tile's
// edge, so the tiles meet without a seam. Its normal map is the height's
// slope, taken across the edge where it wraps.

namespace builtinimages {

namespace {
const float Pi = 3.14159265358979323846f;

struct Pattern {
    QString name;
    QString summary;
    float size;    // Scene units per tile.
    bool upright;
    bool normal;
    bool roughness;
    int pixels;    // On a side.
};

const QVector<Pattern> &patterns() {
    static const QVector<Pattern> list{
        {"wood", "light oak, the grain along the image's horizontal; for tables, shelves, boards", 1.0f, false, true, true, 1024},
        {"planks", "a floor of oak planks 0.2 wide, joints staggered; for floors and decks", 2.0f, false, true, true, 1024},
        {"brick", "red brick in running bond, 0.225 by 0.075 with mortar; for walls", 0.9f, true, true, true, 1024},
        {"tile", "pale ceramic tiles 0.3 square with grey grout; for floors, kitchens, bathrooms", 0.6f, true, true, true, 1024},
        {"concrete", "grey cast concrete with pores and stains; for floors, walls, plinths", 2.0f, true, true, true, 1024},
        {"fabric", "a woven cloth, white so the object's colour dyes it; for sofas, cushions, curtains", 0.1f, true, true, true, 512},
        {"checker", "black and white squares 0.5 across; for testing and floors", 1.0f, true, false, false, 512},
    };
    return list;
}

const Pattern *find(const QString &name) {
    for (const Pattern &pattern : patterns())
        if (pattern.name == name)
            return &pattern;
    return nullptr;
}

// A hash of a lattice point to [0, 1).
float hash(int x, int y, quint32 seed) {
    quint32 h = quint32(x) * 0x8da6b343u ^ quint32(y) * 0xd8163841u ^ seed * 0xcb1ab31fu;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return float(h & 0xffffff) / float(0x1000000);
}

int wrap(int i, int period) { return ((i % period) + period) % period; }

float fade(float t) { return t * t * t * (t * (t * 6 - 15) + 10); }

// Value noise from 0 to 1 that repeats every px lattice cells across and py
// down: x and y in cells.
float noise(float x, float y, int px, int py, quint32 seed) {
    const float fx = std::floor(x), fy = std::floor(y);
    const int ix = int(fx), iy = int(fy);
    const float tx = fade(x - fx), ty = fade(y - fy);
    const float a = hash(wrap(ix, px), wrap(iy, py), seed), b = hash(wrap(ix + 1, px), wrap(iy, py), seed);
    const float c = hash(wrap(ix, px), wrap(iy + 1, py), seed), d = hash(wrap(ix + 1, px), wrap(iy + 1, py), seed);
    return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
}

// Octaves of it, each twice as fine and half as strong, from about 0 to 1:
// s and t across the tile from 0 to 1, px and py the cells of the coarsest.
float fbm(float s, float t, int px, int py, int octaves, quint32 seed) {
    float sum = 0, amplitude = 0.5f, total = 0;
    for (int o = 0; o < octaves; ++o) {
        sum += amplitude * noise(s * px, t * py, px, py, seed + quint32(o) * 101u);
        total += amplitude;
        amplitude *= 0.5f;
        px *= 2;
        py *= 2;
    }
    return sum / total;
}

// Round pits scattered over the tile: one at most in each of cells by
// cells squares, at a random place in it with the chance given, from 0 to
// 1 at its middle, radius up to `radius` of a cell.
float pits(float s, float t, int cells, float chance, float radius, quint32 seed) {
    const float x = s * cells, y = t * cells;
    const int cx = int(std::floor(x)), cy = int(std::floor(y));
    float deepest = 0;
    // A pit near a cell's edge reaches into its neighbours.
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            const int nx = wrap(cx + dx, cells), ny = wrap(cy + dy, cells);
            if (hash(nx, ny, seed) > chance)
                continue;
            const float px = cx + dx + 0.2f + 0.6f * hash(nx, ny, seed + 1);
            const float py = cy + dy + 0.2f + 0.6f * hash(nx, ny, seed + 2);
            const float r = radius * (0.4f + 0.6f * hash(nx, ny, seed + 3));
            const float d = std::hypot(x - px, y - py) / r;
            deepest = std::max(deepest, 1 - std::clamp(d, 0.0f, 1.0f));
        }
    }
    return deepest;
}

float smoothstep(float a, float b, float x) {
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

float mix(float a, float b, float t) { return a + (b - a) * t; }

struct Rgb {
    float r, g, b;
};
Rgb mix(const Rgb &a, const Rgb &b, float t) { return {mix(a.r, b.r, t), mix(a.g, b.g, t), mix(a.b, b.b, t)}; }
Rgb operator*(const Rgb &a, float k) { return {a.r * k, a.g * k, a.b * k}; }
Rgb hex(const char *name) {
    const QColor c(name);
    return {float(c.redF()), float(c.greenF()), float(c.blueF())};
}

// What a pattern gives at each pixel.
struct Sample {
    Rgb color;
    float height;    // In pixels of the tile, roughly: how far the surface stands out.
    float roughness; // 0 to 1.
};

struct Maps {
    QImage color, normal, roughness;
};

// Oak's grain at (s, t), running along s, as 0 (early wood, light) to 1
// (late wood and pores, dark). The growth rings are long lines across t,
// bowed in a slow sweep along the board and wavering a little, crossed by
// fine fibres and pores far longer than they are wide. lengthCells is how
// many times the sweep turns along the tile; seed tells boards apart.
float oakGrain(float s, float t, quint32 seed, int rings, int lengthCells) {
    const float sweep = fbm(s, t, lengthCells, 1, 2, seed) - 0.5f;
    const float waver = fbm(s, t, lengthCells * 4, 3, 2, seed + 7) - 0.5f;
    // The rings aren't evenly spaced: some years grew more.
    const float spacing = fbm(s, t, 1, 5, 2, seed + 29) - 0.5f;
    const float figure = rings * t + 1.4f * sweep + 0.3f * waver + 1.2f * spacing;
    const float ring = figure - std::floor(figure);
    // A ring is a quick step to dark late wood and a slower fade back.
    const float late = smoothstep(0.6f, 0.78f, ring) * (1 - smoothstep(0.82f, 0.99f, ring));
    const float fibre = noise(s * lengthCells * 3, t * 220, lengthCells * 3, 220, seed + 13);
    const float fine = noise(s * lengthCells * 8, t * 640, lengthCells * 8, 640, seed + 19);
    const float pores = smoothstep(0.78f, 0.92f, noise(s * lengthCells * 60, t * 520, lengthCells * 60, 520, seed + 17));
    return std::clamp(0.55f * late + 0.22f * fibre + 0.12f * fine + 0.3f * pores * (0.4f + late), 0.0f, 1.0f);
}

Rgb oakColor(float grain, float tint) {
    const Rgb light = hex("#c9a06c"), dark = hex("#8a5a32");
    return mix(light, dark, grain) * tint;
}

Sample wood(float s, float t) {
    const float grain = oakGrain(s, t, 11, 14, 1);
    const float tint = 0.95f + 0.1f * fbm(s, t, 2, 2, 2, 41);
    return {oakColor(grain, tint), -0.6f * grain, 0.42f + 0.2f * grain};
}

Sample planks(float s, float t) {
    // Ten rows of planks 0.2 across down the tile, each row two planks of
    // one tile's half, their joints at a different place on each row.
    const int rows = 10;
    const float row = t * rows;
    const int r = int(std::floor(row));
    const float across = row - r;
    const float offset = hash(r, 0, 5);
    float along = s * 2 + offset;
    const int piece = int(std::floor(along));
    along -= piece;
    const quint32 board = quint32(wrap(r, rows) * 7 + wrap(piece, 2) * 131 + 1);
    // Each board its own grain and shade, the grain along its length.
    const float grain = oakGrain(along, (r + across) / rows + hash(int(board), 3, 9), board, 30, 1);
    const float tint = 0.82f + 0.3f * hash(int(board), 1, 23);
    // A narrow groove between rows and at the joints, its edges eased.
    const float pixelAcross = 1.0f / (1024.0f / rows);
    const float pixelAlong = 1.0f / 512.0f;
    const float edgeAcross = std::min(across, 1 - across) / pixelAcross;
    const float edgeAlong = std::min(along, 1 - along) / pixelAlong;
    const float groove = 1 - smoothstep(0.5f, 2.5f, std::min(edgeAcross, edgeAlong));
    Rgb color = oakColor(grain, tint);
    color = mix(color, hex("#3a2616"), 0.85f * groove);
    return {color, -0.5f * grain - 4.0f * groove, mix(0.42f + 0.2f * grain, 0.9f, groove)};
}

Sample brick(float s, float t) {
    // Four bricks across and twelve courses down; every other course is
    // moved on by half a brick. A brick is 0.215 by 0.065 in mortar 0.01
    // thick, so 0.225 by 0.075 in all, and 0.9 is four and twelve of them.
    const int across = 4, courses = 12;
    const float y = t * courses;
    const int course = int(std::floor(y));
    float x = s * across + (course % 2 ? 0.5f : 0.0f);
    const int column = int(std::floor(x));
    const float bx = x - column, by = y - course;
    const int which = wrap(column, across) + course * across;
    // How far into the brick, in metres, from its nearest edge.
    const float brickW = 0.225f, brickH = 0.075f, mortar = 0.005f;
    const float edge = std::min(std::min(bx, 1 - bx) * brickW, std::min(by, 1 - by) * brickH);
    // Mortar edges are a little ragged.
    const float ragged = 0.0025f * (fbm(s, t, 64, 64, 2, 77) - 0.5f);
    const float inBrick = smoothstep(mortar - 0.0012f, mortar + 0.0018f, edge + ragged);
    const Rgb shades[] = {hex("#9c4a32"), hex("#a8563a"), hex("#8a3f2c"), hex("#b0613f"), hex("#7f3a29"), hex("#a14e38")};
    const Rgb base = shades[int(hash(which, 2, 31) * 6) % 6];
    const float speckle = fbm(s, t, 96, 96, 3, 91);
    const float burnt = smoothstep(0.55f, 0.9f, fbm(s * across + which, t, 2, 2, 2, quint32(which) + 3));
    Rgb face = base * (0.82f + 0.36f * speckle);
    face = mix(face, hex("#4e2a1f"), 0.35f * burnt);
    const Rgb mortarColor = hex("#b5ada0") * (0.85f + 0.25f * fbm(s, t, 128, 128, 2, 55));
    const Rgb color = mix(mortarColor, face, inBrick);
    // The brick's face rounds over at its arrises, and is pitted a little.
    const float bulge = smoothstep(0.0f, 0.012f, edge - mortar);
    const float height = inBrick * (6.0f + 2.0f * bulge) + 1.5f * speckle - 0.8f * fbm(s, t, 48, 48, 2, 13);
    return {color, height, mix(0.95f, 0.8f + 0.12f * speckle, inBrick)};
}

Sample tile(float s, float t) {
    // Two by two tiles 0.3 across, in grout 0.004 wide.
    const int across = 2;
    const float x = s * across, y = t * across;
    const int cx = int(std::floor(x)), cy = int(std::floor(y));
    const float fx = x - cx, fy = y - cy;
    const float size = 0.3f, grout = 0.002f;
    const float edge = std::min(std::min(fx, 1 - fx), std::min(fy, 1 - fy)) * size;
    const float inTile = smoothstep(grout - 0.0006f, grout + 0.0008f, edge);
    const int which = cx + cy * across;
    const float shade = 0.94f + 0.06f * hash(which, 4, 61);
    const float cloud = fbm(s, t, 6, 6, 4, 29);
    Rgb face = mix(hex("#e7e3dc"), hex("#d5d0c6"), cloud) * shade;
    const Rgb groutColor = hex("#8d8a84") * (0.9f + 0.2f * fbm(s, t, 64, 64, 2, 33));
    // A slight cushion to each tile, its edge eased off.
    const float cushion = smoothstep(0.0f, 0.006f, edge - grout);
    return {mix(groutColor, face, inTile), inTile * (4.0f + 1.5f * cushion) + 0.3f * cloud,
            mix(0.9f, 0.18f + 0.1f * cloud, inTile)};
}

Sample concrete(float s, float t) {
    const float broad = fbm(s, t, 3, 3, 5, 201);
    const float fine = fbm(s, t, 160, 160, 2, 202);
    // Pores a few millimetres across, here and there, where a noise of
    // cells about that size dips lowest.
    const float pore = std::sqrt(pits(s, t, 160, 0.12f, 0.45f, 203));
    const float stain = smoothstep(0.55f, 0.85f, fbm(s, t, 4, 4, 3, 204));
    Rgb color = mix(hex("#a5a39e"), hex("#8c8a85"), broad) * (0.92f + 0.16f * fine);
    color = mix(color, hex("#76736d"), 0.35f * stain);
    color = mix(color, hex("#64625e"), 0.5f * pore);
    return {color, 0.8f * fine + 0.6f * broad - 2.0f * pore, std::clamp(0.78f + 0.12f * fine - 0.12f * stain, 0.0f, 1.0f)};
}

Sample fabric(float s, float t) {
    // A plain weave of 32 threads each way: warp over weft, then under.
    const int threads = 32;
    const float x = s * threads, y = t * threads;
    const int ix = int(std::floor(x)), iy = int(std::floor(y));
    const float fx = x - ix, fy = y - iy;
    const bool warpOver = (ix + iy) % 2 == 0;
    // Each thread is round across and swells along between crossings.
    const float warp = std::sin(Pi * fx) * (0.6f + 0.4f * std::sin(Pi * fy));
    const float weft = std::sin(Pi * fy) * (0.6f + 0.4f * std::sin(Pi * fx));
    const float top = warpOver ? warp : weft;
    const float slub = fbm(s, t, 8, 8, 3, 301);
    const float fibre = warpOver ? noise(s * 16, t * 512, 16, 512, 302) : noise(s * 512, t * 16, 512, 16, 303);
    const float shade = 0.72f + 0.2f * top + 0.08f * fibre + 0.06f * (slub - 0.5f);
    return {Rgb{0.96f, 0.95f, 0.93f} * std::min(shade, 1.0f), 3.0f * top + 0.4f * fibre, 0.92f - 0.05f * top};
}

Sample checker(float s, float t) {
    const bool white = (int(std::floor(s * 2)) + int(std::floor(t * 2))) % 2 == 0;
    return {white ? hex("#e6e6e6") : hex("#262626"), 0, 0.5f};
}

std::function<Sample(float, float)> sampler(const QString &name) {
    if (name == "wood") return wood;
    if (name == "planks") return planks;
    if (name == "brick") return brick;
    if (name == "tile") return tile;
    if (name == "concrete") return concrete;
    if (name == "fabric") return fabric;
    return checker;
}

uchar byte(float value) { return uchar(std::clamp(int(std::lround(value * 255)), 0, 255)); }

Maps draw(const Pattern &pattern) {
    const int n = pattern.pixels;
    const auto sample = sampler(pattern.name);
    Maps maps{QImage(n, n, QImage::Format_RGBA8888), QImage(), QImage()};
    QVector<float> height(n * n), rough(n * n);
    // The rows in bands, one to a core: a pattern is a few million noise
    // samples, which one core takes a second or more over.
    // Taken once here: scanLine() may detach, which isn't for threads.
    uchar *const bits = maps.color.bits();
    const qsizetype stride = maps.color.bytesPerLine();
    auto band = [&](int from, int to) {
        for (int y = from; y < to; ++y) {
            uchar *line = bits + y * stride;
            for (int x = 0; x < n; ++x) {
                // At the pixel's centre; t runs down the image.
                const Sample at = sample((x + 0.5f) / n, (y + 0.5f) / n);
                line[4 * x] = byte(at.color.r);
                line[4 * x + 1] = byte(at.color.g);
                line[4 * x + 2] = byte(at.color.b);
                line[4 * x + 3] = 255;
                height[y * n + x] = at.height;
                rough[y * n + x] = at.roughness;
            }
        }
    };
    const int cores = std::clamp(int(std::thread::hardware_concurrency()), 1, 16);
    std::vector<std::thread> threads;
    for (int i = 1; i < cores; ++i)
        threads.emplace_back(band, n * i / cores, n * (i + 1) / cores);
    band(0, n / cores);
    for (std::thread &thread : threads)
        thread.join();
    if (pattern.normal) {
        maps.normal = QImage(n, n, QImage::Format_RGBA8888);
        // The slope across the wrap, so the tile's edge has one too. Up the
        // image is +Y, as OpenGL and glTF have it.
        auto h = [&](int x, int y) { return height[wrap(y, n) * n + wrap(x, n)]; };
        for (int y = 0; y < n; ++y) {
            uchar *line = maps.normal.scanLine(y);
            for (int x = 0; x < n; ++x) {
                const float dx = (h(x + 1, y) - h(x - 1, y)) / 2;
                const float dy = (h(x, y - 1) - h(x, y + 1)) / 2;
                const float len = std::sqrt(dx * dx + dy * dy + 1);
                line[4 * x] = byte((-dx / len) * 0.5f + 0.5f);
                line[4 * x + 1] = byte((-dy / len) * 0.5f + 0.5f);
                line[4 * x + 2] = byte((1 / len) * 0.5f + 0.5f);
                line[4 * x + 3] = 255;
            }
        }
    }
    if (pattern.roughness) {
        maps.roughness = QImage(n, n, QImage::Format_RGBA8888);
        for (int y = 0; y < n; ++y) {
            uchar *line = maps.roughness.scanLine(y);
            for (int x = 0; x < n; ++x) {
                const uchar r = byte(rough[y * n + x]);
                line[4 * x] = line[4 * x + 1] = line[4 * x + 2] = r;
                line[4 * x + 3] = 255;
            }
        }
    }
    return maps;
}

// Drawing the seven patterns' maps takes about half a second each on a
// laptop, which every render that uses one would pay, so once drawn they
// are kept as PNGs in the user's cache folder and read back from there
// (about 30 ms a map). Bump the version with any change to a pattern, so
// a cache drawn by an older one isn't used.
constexpr int cacheVersion = 1;

// What setCacheFolder set, and whether it was.
QString &cacheOverride() {
    static QString folder;
    return folder;
}
bool &cacheOverridden() {
    static bool set = false;
    return set;
}

QString cachePath(const QString &name, const QString &map) {
    const QString root = cacheOverridden() ? cacheOverride()
                                           : QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (root.isEmpty())
        return {};
    return QDir(root).filePath(QString("builtins-%1/%2%3.png").arg(cacheVersion).arg(name,
                                                                          map.isEmpty() ? QString() : "-" + map));
}

// The maps cached, or nothing if any of the pattern's is missing or
// doesn't read whole at the size drawn.
Maps readCache(const Pattern &pattern) {
    Maps maps;
    auto read = [&](const QString &map, QImage &into) {
        const QString path = cachePath(pattern.name, map);
        if (path.isEmpty())
            return false;
        QImageReader reader(path, "png");
        QImage image = reader.read();
        if (image.isNull() || image.width() != pattern.pixels || image.height() != pattern.pixels)
            return false;
        into = image.convertToFormat(QImage::Format_RGBA8888);
        return true;
    };
    if (!read(QString(), maps.color) || (pattern.normal && !read("normal", maps.normal))
        || (pattern.roughness && !read("roughness", maps.roughness)))
        return {};
    return maps;
}

// Best effort: a cache that can't be written is drawn again next time.
// QSaveFile so another omablend reading meanwhile never sees half a file.
void writeCache(const Pattern &pattern, const Maps &maps) {
    auto write = [&](const QString &map, const QImage &image) {
        const QString path = cachePath(pattern.name, map);
        if (path.isEmpty() || image.isNull() || !QDir().mkpath(QFileInfo(path).absolutePath()))
            return;
        QSaveFile file(path);
        // Quality 80 is light compression, a quick write.
        if (file.open(QIODevice::WriteOnly) && image.save(&file, "png", 80))
            file.commit();
    };
    write(QString(), maps.color);
    write("normal", maps.normal);
    write("roughness", maps.roughness);
}
} // namespace

QStringList names() {
    QStringList list;
    for (const Pattern &pattern : patterns())
        list << pattern.name;
    return list;
}

QString summary(const QString &name) {
    const Pattern *pattern = find(name);
    return pattern ? pattern->summary : QString();
}

float naturalSize(const QString &name) {
    const Pattern *pattern = find(name);
    return pattern ? pattern->size : 1.0f;
}

bool upright(const QString &name) {
    const Pattern *pattern = find(name);
    return pattern && pattern->upright;
}

bool hasNormal(const QString &name) {
    const Pattern *pattern = find(name);
    return pattern && pattern->normal;
}

bool hasRoughness(const QString &name) {
    const Pattern *pattern = find(name);
    return pattern && pattern->roughness;
}

namespace {
// The three maps are drawn (or read from the cache) together, so asking for
// the second costs nothing; kept for the run.
QHash<QString, Maps> drawn;
QMutex lock;
} // namespace

void setCacheFolder(const QString &folder) {
    QMutexLocker locker(&lock);
    cacheOverride() = folder;
    cacheOverridden() = true;
    drawn.clear();
}

QImage make(const QString &name, const QString &map) {
    const Pattern *pattern = find(name);
    if (!pattern || (!map.isEmpty() && map != "normal" && map != "roughness"))
        return {};
    QMutexLocker locker(&lock);
    auto found = drawn.find(name);
    if (found == drawn.end()) {
        Maps maps = readCache(*pattern);
        if (maps.color.isNull()) {
            maps = draw(*pattern);
            writeCache(*pattern, maps);
        }
        found = drawn.insert(name, maps);
    }
    return map == "normal" ? found->normal : map == "roughness" ? found->roughness : found->color;
}

} // namespace builtinimages
