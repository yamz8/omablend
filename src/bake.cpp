#include "bake.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <map>
#include <thread>
#include <tuple>

#include "attributes.h"
#include "materialparts.h"
#include "meshedit.h"
#include "modifiers.h"
#include "parallel.h"
#include "pathbake.h"
#include "pathclean.h"
#include "pathscene.h"
#include "picking.h"
#include "surfaceopacity.h"
#include "texcoords.h"
#include "unwrap.h"

namespace Bake {
using namespace PathTrace::parts;

namespace {
struct Uv {
    float x = 0, y = 0;
};
Uv operator-(Uv a, Uv b) { return {a.x - b.x, a.y - b.y}; }
float crossed(Uv a, Uv b) { return a.x * b.y - a.y * b.x; }

// The triangles of all the objects that get the pictures, in the scene's space
// and with their places in the picture, in texels from its top left.
struct Surface {
    struct Corner {
        V3 point, normal, tangent, binormal;
        // The way rays leave from here: the mean of the faces round the point,
        // as long as moves each of those faces out by 1.
        V3 out;
        Uv at;
    };
    std::vector<Corner> corners;     // Three a triangle.
    std::vector<V3> flat;            // One each.
    std::vector<int> body;           // The body it is one of, among those of the objects themselves.
    std::vector<int> object;
    qsizetype count() const { return qsizetype(flat.size()); }
};

// By a texture laid once over the square by the mesh's own coordinates, as
// the pictures will be.
Mesh laidOut(const SceneObject &object, const PolyMesh &mesh) {
    TextureMapping mapping;
    mapping.kind = object.kind, mapping.scale = object.scale;
    return triangulateTextured(mesh, drawnShading(object), mapping);
}

void addOutward(Surface *surface, size_t first) {
    // Points at one place are one point here, whoever's they are of the object.
    std::map<std::tuple<float, float, float>, std::vector<std::pair<V3, float>>> around;
    const auto place = [](V3 p) { return std::make_tuple(p.x + 0.0f, p.y + 0.0f, p.z + 0.0f); };
    for (size_t i = first; i < surface->corners.size(); ++i) {
        const size_t start = i - i % 3;
        const V3 p = surface->corners[i].point, a = surface->corners[start + (i + 1) % 3].point - p, b = surface->corners[start + (i + 2) % 3].point - p;
        const float angle = std::atan2(length(cross(a, b)), dot(a, b));
        if (angle > 0)
            around[place(p)].push_back({surface->flat[i / 3], angle});
    }
    for (auto &[at, faces] : around) {
        V3 mean;
        for (const auto &[normal, angle] : faces)
            mean += normal * angle;
        mean = unit(mean);
        float least = 1;
        for (const auto &[normal, angle] : faces)
            least = std::min(least, dot(mean, normal));
        // At a point as sharp as a needle's it would go on for ever.
        faces = {{mean * (1 / std::max(1 / 3.0f, least)), 0.0f}};
    }
    for (size_t i = first; i < surface->corners.size(); ++i) {
        const auto found = around.find(place(surface->corners[i].point));
        surface->corners[i].out = found == around.end() ? surface->flat[i / 3] : found->second.front().first;
    }
}

Surface surfaceOf(const QVector<SceneObject> &objects, int size) {
    Surface surface;
    int body = 0;
    for (int o = 0; o < objects.size(); ++o) {
        const SceneObject &object = objects[o];
        const PolyMesh mesh = drawnMesh(object);
        const Mesh triangles = laidOut(object, mesh);
        const WornMaterials worn = wornMaterials(object);
        const QMatrix4x4 place = objectTransform(object);
        const QMatrix3x3 upright = place.normalMatrix();
        const auto turned = [&](const QVector3D &n) {
            return unit({upright(0, 0) * n.x() + upright(0, 1) * n.y() + upright(0, 2) * n.z(), upright(1, 0) * n.x() + upright(1, 1) * n.y() + upright(1, 2) * n.z(),
                         upright(2, 0) * n.x() + upright(2, 1) * n.y() + upright(2, 2) * n.z()});
        };
        const size_t first = surface.corners.size();
        for (qsizetype t = 0; t + 2 < triangles.indices.size(); t += 3) {
            Surface::Corner corner[3];
            for (int c = 0; c < 3; ++c) {
                const qsizetype i = triangles.indices[t + c];
                const QVector2D uv = triangles.texcoords.value(i);
                corner[c] = {from(place.map(triangles.positions[i])), turned(triangles.normals[i]), from(place.mapVector(triangles.tangents.value(i))),
                             from(place.mapVector(triangles.binormals.value(i))), {}, {uv.x() * size, (1 - uv.y()) * size}};
            }
            const V3 square = cross(corner[1].point - corner[0].point, corner[2].point - corner[0].point);
            // One with no size has no place on the surface; what lies round it is there.
            if (!(length(square) > 0))
                continue;
            V3 flat = unit(square);
            // An object that is turned inside out by its scale has its corners the other way round.
            if (dot(flat, corner[0].normal + corner[1].normal + corner[2].normal) < 0)
                flat = -flat;
            surface.corners.insert(surface.corners.end(), corner, corner + 3);
            surface.flat.push_back(flat);
            surface.object.push_back(o);
            const int part = worn.ofFaces.isEmpty() ? 0 : worn.ofFaces.value(triangles.faceOf[t / 3]);
            int mine = 0;
            for (int w = 0; w < worn.list.size(); ++w)
                if (worn.list[w].part == part)
                    mine = w;
            surface.body.push_back(body + mine);
        }
        body += int(worn.list.size());
        addOutward(&surface, first);
    }
    return surface;
}

// Which triangles touch each texel, however little.
struct Raster {
    std::vector<quint32> start; // One more than there are texels.
    std::vector<quint32> triangles;
};
template <typename Each>
void touched(const Surface &surface, qsizetype triangle, int size, const Each &each) {
    const Uv a = surface.corners[size_t(3 * triangle)].at, b = surface.corners[size_t(3 * triangle + 1)].at, c = surface.corners[size_t(3 * triangle + 2)].at;
    const float twice = crossed(b - a, c - a);
    if (!(std::abs(twice) > 1e-9f))
        return;
    const auto low = [&](float x, float y, float z) { return std::clamp(int(std::floor(std::clamp(std::min({x, y, z}), -1.0f, size + 1.0f))), 0, size - 1); };
    const auto high = [&](float x, float y, float z) { return std::clamp(int(std::ceil(std::clamp(std::max({x, y, z}), -1.0f, size + 1.0f))) - 1, 0, size - 1); };
    const int x0 = low(a.x, b.x, c.x), x1 = high(a.x, b.x, c.x), y0 = low(a.y, b.y, c.y), y1 = high(a.y, b.y, c.y);
    const float side = twice > 0 ? 1 : -1;
    const Uv from[3] = {a, b, c}, along[3] = {b - a, c - b, a - c};
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x) {
            bool in = true;
            for (int e = 0; in && e < 3; ++e) {
                // The corner of the texel that is farthest inside this edge.
                const float gx = -along[e].y * side, gy = along[e].x * side;
                const Uv best{x + (gx > 0 ? 1.0f : 0.0f), y + (gy > 0 ? 1.0f : 0.0f)};
                in = crossed(along[e], best - from[e]) * side > 0;
            }
            if (in)
                each(size_t(y) * size_t(size) + size_t(x));
        }
}
Raster rasterOf(const Surface &surface, int size) {
    Raster raster;
    raster.start.assign(size_t(size) * size_t(size) + 1, 0);
    for (qsizetype t = 0; t < surface.count(); ++t)
        touched(surface, t, size, [&](size_t texel) { ++raster.start[texel + 1]; });
    for (size_t i = 1; i < raster.start.size(); ++i)
        raster.start[i] += raster.start[i - 1];
    raster.triangles.resize(raster.start.back());
    std::vector<quint32> next(raster.start.begin(), raster.start.end() - 1);
    for (qsizetype t = 0; t < surface.count(); ++t)
        touched(surface, t, size, [&](size_t texel) { raster.triangles[next[texel]++] = quint32(t); });
    return raster;
}

// The shares of a triangle's second and third corner in a place of the picture.
bool sharesAt(const Surface &surface, quint32 triangle, Uv place, float *u, float *v) {
    const Surface::Corner *corner = &surface.corners[3 * size_t(triangle)];
    const Uv ab = corner[1].at - corner[0].at, ac = corner[2].at - corner[0].at, p = place - corner[0].at;
    const float twice = crossed(ab, ac);
    *u = crossed(p, ac) / twice, *v = crossed(ab, p) / twice;
    return *u >= 0 && *v >= 0 && *u + *v <= 1;
}
// The place in the triangle nearest to one outside it.
Uv nearestIn(const Surface &surface, quint32 triangle, Uv place, float *far) {
    const Surface::Corner *corner = &surface.corners[3 * size_t(triangle)];
    Uv best = corner[0].at;
    *far = std::numeric_limits<float>::infinity();
    for (int e = 0; e < 3; ++e) {
        const Uv a = corner[e].at, along = corner[(e + 1) % 3].at - a, to = place - a;
        const float whole = along.x * along.x + along.y * along.y;
        const float t = whole > 0 ? std::clamp((to.x * along.x + to.y * along.y) / whole, 0.0f, 1.0f) : 0;
        const Uv there{a.x + along.x * t, a.y + along.y * t}, off = place - there;
        if (const float d = off.x * off.x + off.y * off.y; d < *far)
            *far = d, best = there;
    }
    return best;
}

// A normal of the scene as a normal map has it: what the three ways of the
// surface there are to be multiplied by, so that they come to it. They needn't
// be square to one another, where the object's scale isn't even.
V3 inTangents(V3 t, V3 b, V3 n, V3 normal) {
    t = unit(t), b = unit(b);
    const float whole = dot(t, cross(b, n));
    if (std::abs(whole) < 1e-6f)
        return {0, 0, 1};
    return unit(V3{dot(normal, cross(b, n)), dot(t, cross(normal, n)), dot(t, cross(b, normal))} * (1 / whole));
}

// Three numbers for each texel, and whether they were found.
struct Plane {
    std::vector<V3> texels;
    void fill(const std::vector<char> &there, int size);
};

void Plane::fill(const std::vector<char> &there, int size) {
    std::vector<float> has(there.begin(), there.end());
    // The two texels next to what is there are the mean of those beside them:
    // a texture is read from between texels, so these are seen.
    for (int ring = 0; ring < 2; ++ring) {
        std::vector<std::pair<size_t, V3>> found;
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                if (has[at] > 0)
                    continue;
                V3 sum;
                float all = 0;
                for (int j = std::max(0, y - 1); j <= std::min(size - 1, y + 1); ++j)
                    for (int i = std::max(0, x - 1); i <= std::min(size - 1, x + 1); ++i)
                        if (const size_t beside = size_t(j) * size_t(size) + size_t(i); has[beside] > 0)
                            sum += texels[beside], all += 1;
                if (all > 0)
                    found.push_back({at, sum * (1 / all)});
            }
        for (const auto &[at, value] : found)
            texels[at] = value, has[at] = 1;
    }
    // The rest from ever coarser copies, each the mean of what is there.
    struct Level {
        int size;
        std::vector<V3> values;
        std::vector<float> has;
    };
    std::vector<Level> levels;
    const auto coarser = [](int size, const std::vector<V3> &values, const std::vector<float> &has) {
        Level level{(size + 1) / 2, {}, {}};
        level.values.resize(size_t(level.size) * size_t(level.size)), level.has.resize(level.values.size());
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                const size_t from = size_t(y) * size_t(size) + size_t(x), to = size_t(y / 2) * size_t(level.size) + size_t(x / 2);
                level.values[to] += values[from] * has[from], level.has[to] += has[from];
            }
        for (size_t i = 0; i < level.values.size(); ++i)
            if (level.has[i] > 0)
                level.values[i] = level.values[i] * (1 / level.has[i]), level.has[i] = 1;
        return level;
    };
    levels.push_back(coarser(size, texels, has));
    while (levels.back().size > 1)
        levels.push_back(coarser(levels.back().size, levels.back().values, levels.back().has));
    const auto fillFrom = [](const Level &level, int size, std::vector<V3> *values, const std::vector<float> &has) {
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x) {
                const size_t at = size_t(y) * size_t(size) + size_t(x);
                if (has[at] > 0)
                    continue;
                const float fx = std::clamp((x + 0.5f) / 2 - 0.5f, 0.0f, level.size - 1.0f), fy = std::clamp((y + 0.5f) / 2 - 0.5f, 0.0f, level.size - 1.0f);
                const int i = std::min(int(fx), std::max(0, level.size - 2)), j = std::min(int(fy), std::max(0, level.size - 2));
                const int ii = std::min(i + 1, level.size - 1), jj = std::min(j + 1, level.size - 1);
                const auto value = [&](int a, int b) { return level.values[size_t(b) * size_t(level.size) + size_t(a)]; };
                (*values)[at] = mix(mix(value(i, j), value(ii, j), fx - i), mix(value(i, jj), value(ii, jj), fx - i), fy - j);
            }
    };
    for (size_t i = levels.size() - 1; i > 0; --i)
        fillFrom(levels[i], levels[i - 1].size, &levels[i - 1].values, levels[i - 1].has);
    fillFrom(levels[0], size, &texels, has);
}

// The square of the distance from a point to a triangle, and whether the
// point lies on the side it faces.
float squareTo(V3 p, const Surface::Corner *corner, V3 flat) {
    const V3 a = corner[0].point, b = corner[1].point, c = corner[2].point;
    const V3 ab = b - a, bc = c - b, ca = a - c;
    const float side = dot(cross(ab, c - a), flat) < 0 ? -1 : 1;
    if (dot(cross(ab, p - a), flat) * side >= 0 && dot(cross(bc, p - b), flat) * side >= 0 && dot(cross(ca, p - c), flat) * side >= 0) {
        const float d = dot(p - a, flat);
        return d * d;
    }
    const auto toEdge = [&](V3 from, V3 along) {
        const float whole = dot(along, along);
        const V3 off = p - from - along * (whole > 0 ? std::clamp(dot(p - from, along) / whole, 0.0f, 1.0f) : 0);
        return dot(off, off);
    };
    return std::min({toEdge(a, ab), toEdge(b, bc), toEdge(c, ca)});
}

float acrossOf(const Surface &surface) {
    V3 low{infinite, infinite, infinite}, high = -low;
    for (const Surface::Corner &corner : surface.corners) {
        const V3 p = corner.point;
        low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
        high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
    }
    return surface.corners.empty() ? 0 : length(high - low);
}

int byteOf(float value) { return std::clamp(int(value * 255 + 0.5f), 0, 255); }
} // namespace

const QStringList &mapNames() {
    static const QStringList names{"color", "normal", "roughness", "metallic", "emission", "occlusion", "opacity", "light", "look"};
    return names;
}

int marginFor(int size) { return std::clamp(size / 128, 2, 32); }

bool layOut(const QVector<SceneObject> &objects, int size, int margin, QVector<QVector<QVector2D>> *coordinates, int *islands, QString *error) {
    PolyMesh all;
    QVector<float> seams;
    bool anySeams = false;
    for (const SceneObject &object : objects) {
        const int first = int(all.vertices.size());
        for (const QVector3D &vertex : object.mesh.vertices)
            all.vertices << vertex * object.scale;
        for (const Face face : object.mesh.faces) {
            QVector<int> moved;
            for (int vertex : face)
                moved << vertex + first;
            all.faces << moved;
        }
        // Edges go by their points' numbers, so one object's come after the
        // other's here as well.
        const Attribute *marks = attributeNamed(object.mesh, seamName);
        const bool marked = marks && marks->on == AttributeOn::Edge && marks->width() == 1;
        anySeams = anySeams || marked;
        seams << (marked ? marks->values : QVector<float>(meshEdges(object.mesh).size(), 0.0f));
    }
    if (anySeams)
        all.attributes << Attribute{seamName, AttributeOn::Edge, AttributeType::Flag, seams};
    UnwrapOptions options;
    // Half of it is each island's own, all round it.
    options.margin = std::min(0.05f, float(margin) / float(size));
    const Unwrapped laid = unwrapped(all, options);
    if (!laid.ok()) {
        *error = laid.error;
        return false;
    }
    *islands = laid.islands;
    const Attribute *uv = ownTextureCoordinates(laid.mesh);
    if (!uv) {
        *error = "it can't be laid out flat";
        return false;
    }
    coordinates->clear();
    const float *next = uv->values.constData();
    for (const SceneObject &object : objects) {
        QVector<QVector2D> own;
        own.reserve(object.mesh.faces.cornerCount());
        for (qsizetype i = 0; i < object.mesh.faces.cornerCount(); ++i, next += 2)
            own << QVector2D(next[0], next[1]);
        *coordinates << own;
    }
    return true;
}

bool Layout::good() const {
    return without < 0 && outside < 0 && std::all_of(over.cbegin(), over.cend(), [](double share) { return share <= mostOver; });
}

Layout layoutOf(const QVector<SceneObject> &objects) {
    constexpr int size = 1024;
    Layout layout;
    for (int o = 0; o < objects.size() && layout.without < 0; ++o)
        if (!ownTextureCoordinates(drawnMesh(objects[o])))
            layout.without = o;
    if (layout.without >= 0)
        return layout;
    const Surface surface = surfaceOf(objects, size);
    std::vector<quint8> times(size_t(size) * size_t(size), 0);
    // By the middles of the texels, as edges that only touch are no overlap.
    const auto middles = [&](const auto &each) {
        for (qsizetype t = 0; t < surface.count(); ++t)
            touched(surface, t, size, [&](size_t texel) {
                float u, v;
                if (sharesAt(surface, quint32(t), {float(texel % size) + 0.5f, float(texel / size) + 0.5f}, &u, &v) && std::min({u, v, 1 - u - v}) > 1e-3f)
                    each(size_t(surface.object[size_t(t)]), texel);
            });
    };
    middles([&](size_t, size_t texel) { times[texel] = quint8(std::min(255, times[texel] + 1)); });
    std::vector<double> covered(size_t(objects.size()), 0), over(covered);
    middles([&](size_t object, size_t texel) { covered[object] += 1, over[object] += times[texel] > 1; });
    for (size_t o = 0; o < covered.size(); ++o)
        layout.over << (covered[o] > 0 ? over[o] / covered[o] : 0);
    layout.coverage = double(std::count_if(times.begin(), times.end(), [](quint8 count) { return count > 0; })) / double(times.size());
    for (size_t i = 0; i < surface.corners.size() && layout.outside < 0; ++i) {
        const Uv at = surface.corners[i].at;
        if (std::min(at.x, at.y) < -0.001f * size || std::max(at.x, at.y) > 1.001f * size)
            layout.outside = surface.object[i / 3];
    }
    return layout;
}

void findReach(const QVector<SceneObject> &onto, const QVector<SceneObject> &of, double *out, double *in) {
    const Surface low = surfaceOf(onto, 1);
    std::vector<V3> points;
    for (const SceneObject &object : of) {
        const QMatrix4x4 place = objectTransform(object);
        const PolyMesh mesh = drawnMesh(object);
        for (const QVector3D &vertex : mesh.vertices)
            points.push_back(from(place.map(vertex)));
    }
    const float across = acrossOf(low);
    *out = *in = 0.01 * across;
    if (points.empty() || low.count() == 0)
        return;
    // Each against every triangle, so of very many points only some are asked.
    const size_t most = size_t(std::clamp(4e8 / double(low.count()), 500.0, 50000.0)), step = std::max<size_t>(1, points.size() / most);
    std::vector<V3> asked;
    for (size_t i = 0; i < points.size(); i += step)
        asked.push_back(points[i]);
    std::vector<std::array<float, 2>> farthest(size_t(mostRuns()), {0, 0});
    // Detail stands no farther off than this; what does is something else.
    const float limit = across / 4;
    inRuns(qsizetype(asked.size()), 64, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype i = begin; i < end; ++i) {
            const V3 p = asked[size_t(i)];
            float best = infinite, facing = 0;
            for (qsizetype t = 0; t < low.count(); ++t) {
                const Surface::Corner *corner = &low.corners[3 * size_t(t)];
                const float square = squareTo(p, corner, low.flat[size_t(t)]);
                const float height = dot(p - corner[0].point, low.flat[size_t(t)]);
                // At an edge both faces are as near, and the one it stands
                // most squarely over says which side it is on.
                if (square < best * 0.9999f || (square <= best * 1.0001f && std::abs(height) > std::abs(facing)))
                    best = std::min(best, square), facing = height;
            }
            const float distance = std::sqrt(best);
            if (distance <= limit)
                farthest[size_t(run)][facing >= 0 ? 0 : 1] = std::max(farthest[size_t(run)][facing >= 0 ? 0 : 1], distance);
        }
    });
    float outward = 0, inward = 0;
    for (const auto &[o, i] : farthest)
        outward = std::max(outward, o), inward = std::max(inward, i);
    // Where the simple one stands out past the detailed one, at a corner
    // that is round there, nothing of the detailed one is so far in.
    std::vector<float> behind(size_t(mostRuns()), 0);
    const size_t corners = std::max<size_t>(1, low.corners.size() / 2000);
    inRuns(qsizetype(low.corners.size() / corners), 16, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype i = begin; i < end; ++i) {
            const V3 p = low.corners[size_t(i) * corners].point;
            float best = infinite;
            for (const V3 &q : asked)
                best = std::min(best, dot(p - q, p - q));
            behind[size_t(run)] = std::max(behind[size_t(run)], std::sqrt(best));
        }
    });
    for (const float distance : behind)
        inward = std::max(inward, std::min(distance, limit));
    *out = std::max(0.002f * across, 1.1f * outward + 0.001f * across);
    *in = std::max(0.002f * across, 1.1f * inward + 0.001f * across);
}

Baked bake(const Job &job, const Progress &progress) {
    using PathTrace::Baker;
    using PathTrace::SceneCopy;
    Baked baked;
    const int size = job.size;
    const auto wants = [&](Map map) { return job.maps.contains(map); };
    const bool light = wants(Map::Light), look = wants(Map::Look), occlusion = wants(Map::Occlusion);
    const bool surfaces = std::any_of(job.maps.cbegin(), job.maps.cend(), [](Map map) { return map != Map::Light && map != Map::Look && map != Map::Occlusion; });

    std::atomic<bool> stop{false};
    const auto stopped = [&] { return stop.load(); };
    if (progress && !progress(0)) {
        baked.stopped = true;
        return baked;
    }

    const Surface surface = surfaceOf(job.onto, size);
    Raster raster = rasterOf(surface, size);
    SceneCopy own;
    for (int i = 0; i < job.of.size(); ++i)
        own.bodies << SceneCopy::bodiesOf(job.of[i], job.rows.value(i, -1));
    SceneCopy whole;
    if (light || look) {
        QVector<SceneObject> others = job.scene;
        for (int row : job.leftOut)
            others[row].visible = false;
        whole = SceneCopy::of(others, job.environment);
        // The rest of the scene after those that are baked, but for what
        // grows on those, which casts its shadow on them.
        QVector<SceneCopy::Body> rest;
        for (const SceneCopy::Body &body : std::as_const(whole.bodies))
            if (body.strands || body.grains || !job.rows.contains(body.row))
                rest << body;
        whole.bodies = own.bodies + rest;
    }
    const Baker baker(own, light || look ? &whole : nullptr, stopped);
    if (!baker.problem().isEmpty()) {
        baked.problem = baker.problem();
        return baked;
    }
    // The simple objects by themselves, for how far a ray may begin from one
    // before it is on the far side of another part of it.
    std::unique_ptr<Baker> simple;
    if (job.fromOthers) {
        SceneCopy copy;
        for (const SceneObject &object : job.onto)
            for (SceneCopy::Body body : SceneCopy::bodiesOf(object, 0)) {
                // What it wears is about to be something else.
                body.material = {}, body.mapping.reset();
                copy.bodies << body;
            }
        simple = std::make_unique<Baker>(copy, nullptr, stopped);
        if (job.reach > 0)
            baked.reachOut = baked.reachIn = job.reach;
        else
            findReach(job.onto, job.of, &baked.reachOut, &baked.reachIn);
    }
    const float out = float(baked.reachOut), in = float(baked.reachIn);
    // Occlusion is the thing's own: corners a hand's breadth across are dark,
    // and its far side is no matter.
    float shade = 0;
    {
        float across = acrossOf(surface);
        shade = 0.5f * across;
    }

    const size_t texels = size_t(size) * size_t(size);
    std::vector<char> there(texels, 0); // 1 where the surface was found, 2 where the object is and it wasn't.
    Plane color, normal, grey, glow, lit, looked;
    std::vector<float> solid;
    if (surfaces || look) {
        color.texels.resize(texels);
        normal.texels.resize(texels);
    } else {
        normal.texels.resize(texels); // The denoiser goes by it.
    }
    grey.texels.resize(texels); // Roughness, metal, and how open it is.
    if (wants(Map::Emission))
        glow.texels.resize(texels);
    if (light)
        lit.texels.resize(texels);
    if (look)
        looked.texels.resize(texels);
    if (wants(Map::Opacity))
        solid.resize(texels, 0);

    const bool gathers = light || look || occlusion;
    const int places = std::clamp(job.samples, 1, 16);

    const auto work = [&](size_t texel) {
        const quint32 begin = raster.start[texel], end = raster.start[texel + 1];
        if (begin == end)
            return;
        const int x = int(texel % size_t(size)), y = int(texel / size_t(size));
        const quint32 seed = hashed(quint32(x), quint32(y) + 0x3c6ef3u);
        V3 colors, normals, glows, light3, look3;
        float shares = 0, roughs = 0, metals = 0, opens = 0;
        int asked = 0;
        // Where the surface was found, for the rays that gather light there:
        // as many for a texel that an island only just covers as for any.
        std::array<Baker::Found, 16> spots;
        int gathered = 0;
        const auto ask = [&](quint32 triangle, float u, float v) {
            const Surface::Corner *corner = &surface.corners[3 * size_t(triangle)];
            const float w = 1 - u - v;
            const auto across = [&](V3 Surface::Corner::*what) { return corner[0].*what * w + corner[1].*what * u + corner[2].*what * v; };
            const V3 point = across(&Surface::Corner::point), flat = surface.flat[triangle];
            ++asked;
            Baker::Found found;
            if (job.fromOthers) {
                const V3 outward = across(&Surface::Corner::out);
                const float far = length(outward);
                const V3 way = far > 0 ? outward * (1 / far) : flat;
                float before = out * far;
                // Where another part of the object is in the way, no farther
                // than half way to it.
                if (const float room = simple->room(point, flat, way, before); room < before)
                    before = room / 2;
                found = baker.along(point + way * before, -way, before + in * far);
            } else {
                found = baker.at(surface.body[triangle], point, flat);
                if (!found.met) {
                    // On the very edge a ray may pass beside it: a little further in it won't.
                    const V3 middle = (corner[0].point + corner[1].point + corner[2].point) * (1 / 3.0f);
                    found = baker.at(surface.body[triangle], mix(point, middle, 0.001f), flat);
                }
            }
            if (found.share <= 0)
                return;
            shares += found.share;
            colors += found.color * found.share, glows += found.glow * found.share;
            roughs += found.roughness * found.share, metals += found.metallic * found.share;
            normals += inTangents(across(&Surface::Corner::tangent), across(&Surface::Corner::binormal), unit(across(&Surface::Corner::normal)), found.normal) * found.share;
            spots[size_t(gathered++)] = found;
        };
        for (int place = 0; place < places; ++place) {
            Sampler sampler{quint32(place), seed};
            const Sampler::Pair at = sampler.next();
            const Uv spot = places == 1 ? Uv{x + 0.5f, y + 0.5f} : Uv{x + at.x, y + at.y};
            float u, v;
            for (quint32 i = begin; i < end; ++i)
                if (sharesAt(surface, raster.triangles[i], spot, &u, &v)) {
                    ask(raster.triangles[i], u, v);
                    break;
                }
        }
        if (asked == 0) {
            // It is only touched, between the places asked.
            float nearest = infinite;
            quint32 which = raster.triangles[begin];
            Uv spot;
            for (quint32 i = begin; i < end; ++i) {
                float far = 0;
                const Uv there = nearestIn(surface, raster.triangles[i], {x + 0.5f, y + 0.5f}, &far);
                if (far < nearest)
                    nearest = far, which = raster.triangles[i], spot = there;
            }
            float u, v;
            sharesAt(surface, which, spot, &u, &v);
            u = std::clamp(u, 0.0f, 1.0f), v = std::clamp(v, 0.0f, 1 - u);
            ask(which, u, v);
        }
        there[texel] = shares > 0 ? 1 : 2;
        if (!solid.empty())
            solid[texel] = shares / float(asked);
        if (shares <= 0)
            return;
        const float each = 1 / shares;
        if (!color.texels.empty())
            color.texels[texel] = colors * each;
        normal.texels[texel] = unit(normals);
        const int rays = gathers ? job.samples : 0;
        for (int ray = 0; ray < rays; ++ray) {
            const Baker::Found &found = spots[size_t(ray % gathered)];
            if (occlusion) {
                Sampler sampler{quint32(ray), hashed(seed, 0x51u)};
                opens += baker.open(found, shade, sampler) ? 1 : 0;
            }
            if (light) {
                Sampler sampler{quint32(ray), hashed(seed, 0x52u)};
                light3 += baker.light(found, false, sampler);
            }
            if (look) {
                Sampler sampler{quint32(ray), hashed(seed, 0x53u)};
                look3 += baker.light(found, true, sampler);
            }
        }
        const float ray = 1.0f / float(job.samples);
        grey.texels[texel] = {roughs * each, metals * each, opens * ray};
        if (!glow.texels.empty())
            glow.texels[texel] = glows * each;
        if (light)
            lit.texels[texel] = light3 * ray;
        if (look)
            looked.texels[texel] = look3 * ray;
    };

    // Short runs of texels, so that a stop comes soon; what is done is
    // counted by those the object covers, which are all that take time.
    std::vector<quint32> covered;
    for (size_t i = 0; i < texels; ++i)
        if (raster.start[i] < raster.start[i + 1])
            covered.push_back(quint32(i));
    if (covered.empty()) {
        baked.problem = "The coordinates cover nothing of the picture.";
        return baked;
    }
    constexpr size_t run = 64;
    std::atomic<size_t> next{0};
    const auto take = [&](bool tells) {
        for (size_t at; !stop && (at = next.fetch_add(run)) < covered.size();) {
            for (size_t i = at; i < std::min(covered.size(), at + run); ++i)
                work(covered[i]);
            if (tells && progress && !progress(double(at) / double(covered.size())))
                stop = true;
        }
    };
    std::vector<std::thread> threads;
    for (int t = 1; t < mostRuns(); ++t)
        threads.emplace_back(take, false);
    take(true);
    for (std::thread &thread : threads)
        thread.join();
    if (stop || (progress && !progress(1))) {
        baked.stopped = true;
        return baked;
    }

    size_t missed = 0;
    for (const char is : there)
        missed += is == 2;
    baked.covered = double(covered.size()) / double(texels);
    baked.missed = double(missed) / double(covered.size());
    double area = 0, square = 0;
    for (qsizetype t = 0; t < surface.count(); ++t) {
        const Surface::Corner *corner = &surface.corners[3 * size_t(t)];
        area += length(cross(corner[1].point - corner[0].point, corner[2].point - corner[0].point)) / 2;
        square += std::abs(crossed(corner[1].at - corner[0].at, corner[2].at - corner[0].at)) / 2;
    }
    baked.texelsAUnit = area > 0 ? std::sqrt(square / area) : 0;
    if (missed == covered.size())
        return baked;
    // A large picture takes a lot of memory from here on, and needs these no more.
    raster = {};
    std::vector<quint32>().swap(covered);

    std::vector<char> found(texels, 0);
    for (size_t i = 0; i < texels; ++i)
        found[i] = there[i] == 1;

    // The largest any of the three is over what was found, and the least.
    const auto spread = [&](const Plane &plane, V3 *least, V3 *most) {
        *least = {infinite, infinite, infinite}, *most = -*least;
        for (size_t i = 0; i < texels; ++i)
            if (found[i]) {
                const V3 is = plane.texels[i];
                *least = {std::min(least->x, is.x), std::min(least->y, is.y), std::min(least->z, is.z)};
                *most = {std::max(most->x, is.x), std::max(most->y, is.y), std::max(most->z, is.z)};
            }
    };
    const auto drawn = [&](const std::vector<V3> &values, const auto &rgb) {
        QImage image(size, size, QImage::Format_RGB888);
        inRuns(size, 64, [&, bytes = image.bits(), line = image.bytesPerLine()](qsizetype begin, qsizetype end, int) {
            for (qsizetype y = begin; y < end; ++y)
                for (int x = 0; x < size; ++x) {
                    const V3 is = rgb(values[size_t(y) * size_t(size) + size_t(x)]);
                    uchar *to = bytes + y * line + 3 * x;
                    to[0] = uchar(byteOf(is.x)), to[1] = uchar(byteOf(is.y)), to[2] = uchar(byteOf(is.z));
                }
        });
        return image;
    };
    const auto srgb = [](V3 is) { return V3{toSrgb(std::max(0.0f, is.x)), toSrgb(std::max(0.0f, is.y)), toSrgb(std::max(0.0f, is.z))}; };
    const auto colorOf = [](V3 is) { return QColor(byteOf(is.x), byteOf(is.y), byteOf(is.z)); };
    // Less than two steps of a byte apart is the same.
    constexpr float same = 1.6f / 255;
    const auto keep = [&](Picture picture) { baked.pictures << std::move(picture); };

    normal.fill(found, size);
    for (V3 &is : normal.texels)
        is = unit(is);
    if (!color.texels.empty())
        color.fill(found, size);
    // What is out in the open all over has no shade to keep, nor any grain.
    const bool shaded = occlusion && [&] {
        for (size_t i = 0; i < texels; ++i)
            if (found[i] && grey.texels[i].z < 0.97f)
                return true;
        return false;
    }();
    if ((light || look || shaded) && Cleaner::available()) {
        constexpr int most = 400; // Megabytes, beside the pictures themselves.
        // Filled first, or the edges of islands would run out into the black.
        std::vector<V3> white;
        if (light || shaded)
            white.assign(texels, V3{1, 1, 1});
        bool all = true;
        if (light) {
            lit.fill(found, size);
            all = Cleaner::cleanWithin(most, lit.texels, white, normal.texels, {size, size}) && all;
        }
        if (look) {
            looked.fill(found, size);
            std::vector<V3> guide = color.texels;
            for (V3 &is : guide)
                is = {std::min(1.0f, is.x), std::min(1.0f, is.y), std::min(1.0f, is.z)};
            all = Cleaner::cleanWithin(most, looked.texels, guide, normal.texels, {size, size}) && all;
        }
        if (shaded) {
            std::vector<V3> open(texels);
            for (size_t i = 0; i < texels; ++i)
                open[i] = V3{1, 1, 1} * grey.texels[i].z;
            Plane plane{std::move(open)};
            plane.fill(found, size);
            all = Cleaner::cleanWithin(most, plane.texels, white, normal.texels, {size, size}) && all;
            for (size_t i = 0; i < texels; ++i)
                grey.texels[i].z = std::clamp(plane.texels[i].x, 0.0f, 1.0f);
        }
        baked.denoised = all;
        if (progress && !progress(1)) {
            baked.stopped = true;
            return baked;
        }
    }

    for (Map map : job.maps) {
        Picture picture;
        picture.map = map;
        V3 least, most;
        switch (map) {
        case Map::Color: {
            spread(color, &least, &most);
            const V3 a = srgb(least), b = srgb(most);
            if (largest(b - a) < same)
                picture.value = colorOf(mix(a, b, 0.5f));
            else
                picture.image = drawn(color.texels, srgb);
            break;
        }
        case Map::Normal: {
            float straight = 1;
            for (size_t i = 0; i < texels; ++i)
                if (found[i])
                    straight = std::min(straight, normal.texels[i].z);
            if (straight > 0.99995f)
                picture.value = QColor(128, 128, 255);
            else
                picture.image = drawn(normal.texels, [](V3 is) { return is * 0.5f + V3{0.5f, 0.5f, 0.5f}; });
            break;
        }
        case Map::Roughness:
        case Map::Metallic:
        case Map::Occlusion: {
            const auto one = map == Map::Roughness ? &V3::x : map == Map::Metallic ? &V3::y : &V3::z;
            Plane plane;
            plane.texels.resize(texels);
            for (size_t i = 0; i < texels; ++i)
                plane.texels[i] = V3{1, 1, 1} * (grey.texels[i].*one);
            spread(plane, &least, &most);
            if (map == Map::Occlusion ? !shaded : most.x - least.x < same) {
                const float value = map == Map::Occlusion ? 1 : (least.x + most.x) / 2;
                picture.value = QColor::fromRgbF(value, value, value);
            } else {
                plane.fill(found, size);
                picture.image = drawn(plane.texels, [](V3 is) { return is; }).convertToFormat(QImage::Format_Grayscale8);
            }
            break;
        }
        case Map::Opacity: {
            Plane plane;
            plane.texels.resize(texels);
            std::vector<char> on(texels, 0);
            bool clear = false;
            for (size_t i = 0; i < texels; ++i) {
                on[i] = there[i] != 0;
                plane.texels[i] = V3{1, 1, 1} * solid[i];
                clear = clear || (on[i] && solid[i] < 0.998f);
            }
            if (!clear) {
                picture.value = Qt::white;
            } else {
                plane.fill(on, size);
                picture.image = drawn(plane.texels, [](V3 is) { return is; }).convertToFormat(QImage::Format_Grayscale8);
            }
            break;
        }
        case Map::Emission:
        case Map::Light:
        case Map::Look: {
            Plane &plane = map == Map::Emission ? glow : map == Map::Light ? lit : looked;
            if (map == Map::Emission)
                plane.fill(found, size);
            spread(plane, &least, &most);
            float full = largest(most);
            if (map != Map::Emission && full > 1) {
                // A few specks, or a small glint, don't make all the rest dark
                // in the picture, which has only so many steps.
                std::vector<float> all;
                for (size_t i = 0; i < texels; ++i)
                    if (found[i])
                        all.push_back(largest(plane.texels[i]));
                const size_t at = std::min(all.size() - 1, size_t(double(all.size()) * 0.999));
                std::nth_element(all.begin(), all.begin() + std::ptrdiff_t(at), all.end());
                full = std::max(1.0f, all[at]);
            }
            if (full < 0.001f) {
                picture.value = Qt::black;
                picture.strength = 0;
            } else {
                picture.strength = full;
                picture.image = drawn(plane.texels, [&](V3 is) { return srgb(is * (1 / full)); });
            }
            break;
        }
        }
        keep(std::move(picture));
    }
    return baked;
}

} // namespace Bake
