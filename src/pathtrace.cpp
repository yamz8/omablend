#include "pathtrace.h"
#include "halo.h"
#include "pathbake.h"
#include "pathsession.h"

#ifndef OMABLEND_EMBREE

namespace PathTrace {
bool available() { return false; }
bool canDenoise() { return false; }
RoomLight roomLight(const SceneCopy &, const Eye &, double) { return {}; }
Result render(const SceneCopy &, const Eye &, const Settings &, const std::function<bool(int, int)> &) {
    Result result;
    result.problem = "This Omablend was built without Embree, which traced renders need.";
    return result;
}
Result render(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment,
              const Settings &settings, const std::function<bool(int, int)> &progress) {
    return render(SceneCopy::of(shown, environment), Eye::of(camera, shown), settings, progress);
}
struct Session::Inside {};
Session::Session(int) {}
Session::~Session() = default;
bool Session::setScene(const SceneCopy &, const Stopped &) { return false; }
bool Session::takeScene(SceneCopy *, const Stopped &) { return false; }
bool Session::holdsBends(const SceneCopy &) const { return false; }
void Session::look(const Eye &, const QSize &, const QColor &, const PictureView &, bool, double) {}
bool Session::add(int, const Stopped &) { return false; }
int Session::samples() const { return 0; }
QImage Session::picture(bool, const Stopped &) const { return {}; }
void Session::rest() {}
struct Baker::Inside {};
Baker::Baker(const SceneCopy &, const SceneCopy *, const std::function<bool()> &) {}
Baker::~Baker() = default;
QString Baker::problem() const { return "This Omablend was built without Embree, which baking needs."; }
bool Baker::stopped() const { return false; }
Baker::Found Baker::at(int, parts::V3, parts::V3) const { return {}; }
Baker::Found Baker::along(parts::V3, parts::V3, float) const { return {}; }
float Baker::room(parts::V3, parts::V3, parts::V3, float distance) const { return distance; }
bool Baker::open(const Found &, float, parts::Sampler &) const { return true; }
parts::V3 Baker::light(const Found &, bool, parts::Sampler &) const { return {}; }
QString Session::problem() const { return "This Omablend was built without Embree, which traced renders need."; }
} // namespace PathTrace

#else

#include <embree4/rtcore.h>

#ifdef __GLIBC__
#include <malloc.h>
#endif

#include <QElapsedTimer>
#include <QHash>
#include <QMatrix4x4>
#include <QQuaternion>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <thread>
#include <vector>

#include "depthoffield.h"
#include "envprobe.h"
#include "likemeshes.h"
#include "pathbend.h"
#include "pathclean.h"
#include "pathfibres.h"
#include "pathlayers.h"
#include "pathparts.h"
#include "picking.h"
#include "exposure.h"
#include "lightlevel.h"
#include "sceneimage.h"
#include "text.h"
#include "studioprobe.h"
#include "surfaceopacity.h"
#include "texcoords.h"

namespace PathTrace {
namespace {

using namespace parts;

// An image on a surface, bilinear, repeating unless it lies there once. Each pixel takes many
// samples, which is what smooths a floor seen far off.
class Map {
public:
    Map() = default;
    Map(const QString &path, bool srgb, bool once) : m_srgb(srgb), m_once(once) {
        if (!path.isEmpty())
            m_image = sceneimage::load(path).convertToFormat(QImage::Format_RGBA8888);
    }
    Map(const QImage &image, bool srgb, bool once) : m_image(image.convertToFormat(QImage::Format_RGBA8888)), m_srgb(srgb), m_once(once) {}
    bool isSet() const { return !m_image.isNull(); }
    V3 at(float u, float v) const {
        const int w = m_image.width(), h = m_image.height();
        const auto within = [this](float t) { return m_once ? std::clamp(t, 0.0f, 1.0f) : t - std::floor(t); };
        const float x = within(u) * w - 0.5f, y = (1 - within(v)) * h - 0.5f;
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
        x = m_once ? std::clamp(x, 0, w - 1) : (x % w + w) % w;
        y = m_once ? std::clamp(y, 0, h - 1) : (y % h + h) % h;
        const uchar *p = m_image.constScanLine(y) + 4 * x;
        if (m_srgb)
            return {light[p[0]], light[p[1]], light[p[2]]};
        return V3{float(p[0]), float(p[1]), float(p[2])} * (1 / 255.0f);
    }
    QImage m_image;
    bool m_srgb = false, m_once = false;
};

// Where in so many steps a time is: the step before it, and how far on from
// there to the next. Embree does the same with what it is given.
struct Between {
    size_t step;
    float on;
    Between(float time, size_t steps) {
        const float at = time * float(steps - 1);
        step = std::min(size_t(at), steps - 2);
        on = at - float(step);
    }
};

// The triangles of one mesh. In the scene's own space for most bodies; one
// with many copies is held once in its object's space, with a tree of its
// own that every copy points to.
struct Form {
    std::vector<V3> points, normals, tangents, binormals;
    std::vector<QVector2D> texcoords;
    std::vector<quint32> indices;
    RTCScene tree = nullptr;
    // The points again, three numbers each, as Embree holds them.
    const float *held = nullptr;
    // Whether it is open, so has no inside: -1 until it is asked.
    int open = -1;
    // Of strands of hair instead: each one's points, x, y, z and half its
    // width, with one more past either end for the curve to go by, and how
    // many that is. `held` is them.
    int fibre = 0;
    std::shared_ptr<const HairStrands> strands;
    // One that bends while the shutter is open has its points and normals at
    // evenly spread times as well (see pathmotion.h), which Embree goes between
    // as is done here. The rest of it is as at the frame.
    struct Bend {
        const float *held = nullptr;
        std::vector<V3> points, normals, tangents, binormals;
    };
    std::vector<Bend> bends;
    V3 pointAt(quint32 corner, float time) const {
        const auto there = [corner](const float *held) { return V3{held[3 * size_t(corner)], held[3 * size_t(corner) + 1], held[3 * size_t(corner) + 2]}; };
        if (bends.empty())
            return there(held);
        const Between now(time, bends.size());
        return mix(there(bends[now.step].held), there(bends[now.step + 1].held), now.on);
    }
    V3 normalAt(quint32 corner, float time) const { return bends.empty() ? normals[corner] : between(&Bend::normals, corner, time); }
    V3 tangentAt(quint32 corner, float time) const { return bends.empty() ? tangents[corner] : between(&Bend::tangents, corner, time); }
    V3 binormalAt(quint32 corner, float time) const { return bends.empty() ? binormals[corner] : between(&Bend::binormals, corner, time); }
    V3 between(std::vector<V3> Bend::*all, quint32 corner, float time) const {
        const Between now(time, bends.size());
        return mix((bends[now.step].*all)[corner], (bends[now.step + 1].*all)[corner], now.on);
    }
    Form() = default;
    ~Form() {
        if (tree)
            rtcReleaseScene(tree);
    }
    Form(const Form &) = delete;
    Form &operator=(const Form &) = delete;
};

// A copy's place, for directions and for normals: columns.
struct Stance {
    bool copy = false;
    V3 way[3], upright[3];
    V3 directed(V3 v) const { return copy ? way[0] * v.x + way[1] * v.y + way[2] * v.z : v; }
    V3 turned(V3 n) const { return copy ? unit(upright[0] * n.x + upright[1] * n.y + upright[2] * n.z) : n; }
};

// A copy that moves, at one time while the shutter is open.
struct MovedStance : Stance {
    V3 place;
    // How much larger the surface is that has this normal in the mesh, which
    // is one long, than it is in the mesh.
    float grown(V3 normal) const { return length(upright[0] * normal.x + upright[1] * normal.y + upright[2] * normal.z); }
};

struct Body : Stance {
    std::shared_ptr<const Form> form;
    // Many at once (pathgrains.h), each told apart by a number; of copies the
    // form is that of what they are copies of, and there is none of the rest.
    std::shared_ptr<const Grains> grains;
    qsizetype firstGlow = -1; // Where those of it that give light begin, among all that do.
    float emission = 0; // Of copies' own material, by which glow is worked out.
    // Where one that moves is, at evenly spread times: its columns and its
    // place. It is always a copy.
    struct Step {
        V3 way[3], place;
    };
    std::vector<Step> during;
    bool moves() const { return !during.empty(); }
    MovedStance at(float time) const {
        const Between now(time, during.size());
        const Step &a = during[now.step], &b = during[now.step + 1];
        MovedStance stance;
        stance.copy = true;
        for (int axis = 0; axis < 3; ++axis)
            stance.way[axis] = mix(a.way[axis], b.way[axis], now.on);
        stance.place = mix(a.place, b.place, now.on);
        // What turns normals, times how much larger the whole becomes, which
        // makes it what turns and stretches surfaces.
        for (int axis = 0; axis < 3; ++axis)
            stance.upright[axis] = cross(stance.way[(axis + 1) % 3], stance.way[(axis + 2) % 3]);
        if (dot(stance.way[0], stance.upright[0]) < 0)
            for (V3 &column : stance.upright)
                column = -column;
        return stance;
    }
    V3 color, glow;
    V3 tip, other, otherTip; // The colour at the tips, of strands, and those some of them have instead.
    float otherShare = 0, low = 0, range = 0; // As HairColors has them.
    float metallic = 0, roughness = 0.6f, transmission = 0, ior = 1.5f;
    // An open sheet of glass has no inside, so it doesn't bend light.
    bool thin = false;
    Layers layers;
    Map image, normal, rough, metal;
    Map glowing; // What glows in place of the image, where it has a picture of that.
    SurfaceOpacity opacity;
    // What a glow is multiplied by at a place of the texture.
    bool glowVaries() const { return image.isSet() || glowing.isSet() || opacity.isSet(); }
    V3 glowShare(QVector2D at) const {
        const Map &map = glowing.isSet() ? glowing : image;
        const V3 share = map.isSet() ? map.at(at.x(), at.y()) : V3{1, 1, 1};
        return opacity.isSet() ? share * opacity.at(at) : share;
    }
    // Its place in the list of what is shown, and its material's number,
    // from 1, for the passes.
    int row = -1, material = 0;
    qsizetype from = 0; // Its place in the copy of the scene.
    // What its material changes over the surface by itself (vary.h), and what is
    // known of its corners where the form doesn't say it.
    std::shared_ptr<const MaterialVary::Made> vary;
    std::shared_ptr<const VaryCorners> corners;
    VaryStance rest;
    // Its glow at a corner, before the layers: what they start from.
    float ownEmission = 0;
    // For what glows: the chance per unit of its area that the light picker
    // takes a point there. Of its mesh's area for one that moves, as its own
    // may change on the way.
    float glowDensity = 0;
    // One that glows with an image is brighter in some places than in others,
    // so its triangles are parted into cells, glowSteps to a side, each with
    // a chance of its own: those of the first triangle, then the second's.
    // One that moves has a cell for each triangle at least.
    bool pictured = false;
    int glowSteps = 0;
    std::vector<float> glowDensities;
    float glowDensityAt(unsigned triangle, float u, float v) const {
        if (glowSteps == 0)
            return glowDensity;
        const size_t cells = size_t(glowSteps) * size_t(glowSteps);
        return glowDensities[size_t(triangle) * cells + size_t(glowCell(glowSteps, u, v))];
    }
    // The cells in rows along the triangle's second side, each row of them
    // standing on its base and on its tip by turns.
    static int glowCell(int steps, float u, float v) {
        const int row = std::clamp(int(v * steps), 0, steps - 1);
        const int along = std::clamp(int(u * steps), 0, steps - 1 - row);
        const bool tip = (u * steps - along) + (v * steps - row) > 1 && along + row < steps - 1;
        return row * (2 * steps - row) + 2 * along + (tip ? 1 : 0);
    }
};

// A triangle that gives light, or a cell of one. In the mesh's own space where
// its body moves. Of a body that bends it is told by shares of the triangle's
// sides, x along the first and y along the second, and by where its corners are
// in the form.
struct GlowTriangle {
    V3 a, ab, ac, normal;
    int body;
    size_t first = 0;
    float density = 0;
    QVector2D at, along, up; // The image at a, and how it changes along ab and ac.
    // Of one whose glow varies: which triangle of its form it is of, where in that
    // it begins, and how much of its sides it has.
    unsigned own = 0;
    float u = 0, v = 0, side = 1;
};

// A sun, or a lamp with a place.
struct Lamp {
    bool sun = false, spot = false, shadow = true;
    V3 light; // The light a surface facing it gets, at no distance.
    V3 place, toward; // toward: the way to a sun, or the way a spot points.
    // An area light: from its middle to its side and to its top, and how large
    // it is. Its light is then how bright it is to look at.
    bool panel = false, disc = false;
    V3 across, upward;
    float area = 0;
    float cosInner = -1, cosOuter = -1;
    // Where one that moves is, at evenly spread times: its steps among those of
    // all lamps, and how many.
    size_t firstStep = 0, steps = 0;
    struct Step {
        V3 place, toward, across, upward;
    };
};

// Half the width of a sun in the sky: soft enough to see, near a real one's.
constexpr float sunHalfAngle = 0.5f * pi / 180;
const float sunCos = std::cos(sunHalfAngle);
const float sunSolidAngle = 2 * pi * (1 - sunCos);

float smooth(float low, float high, float x) {
    const float t = std::clamp((x - low) / std::max(1e-6f, high - low), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// How many triangles a flat particle has.
constexpr unsigned trianglesOfFlat(Grains::Shape shape) { return shape == Grains::Squares ? 2 : 4; }

// Where a particle is at a time while the shutter is open.
V3 placeOf(const Grains::One &one, float time) { return from(one.place) + from(one.speed) * (time - 0.5f); }

// The way a streak lies, which its turn holds, as its speed is nothing where
// the shutter stands still.
V3 streakWay(const Grains::One &one) { return {one.turn[0], one.turn[1], one.turn[2]}; }

// How a flat one or a copy is turned then, as columns of its size.
void turnedAt(const Grains::One &one, QVector3D scale, float time, V3 (&way)[3]) {
    QQuaternion turn(one.turn[3], one.turn[0], one.turn[1], one.turn[2]);
    if (const float spin = one.spin.length(); spin > 0)
        turn = QQuaternion::fromAxisAndAngle(one.spin / spin, spin * (time - 0.5f) * 180 / pi) * turn;
    way[0] = from(turn.rotatedVector({one.size * scale.x(), 0, 0}));
    way[1] = from(turn.rotatedVector({0, one.size * scale.y(), 0}));
    way[2] = from(turn.rotatedVector({0, 0, one.size * scale.z()}));
}

// A copy at a time, as Embree has it: straight from how it is as the shutter
// opens to how it is as that closes.
MovedStance copyAt(const Grains &grains, size_t number, float time) {
    const Grains::One &one = grains.all[number];
    V3 a[3], b[3];
    turnedAt(one, grains.scale, 0, a);
    if (grains.moves)
        turnedAt(one, grains.scale, 1, b);
    MovedStance stance;
    stance.copy = true;
    for (int axis = 0; axis < 3; ++axis)
        stance.way[axis] = grains.moves ? mix(a[axis], b[axis], time) : a[axis];
    const V3 middle = from(grains.middle);
    stance.place = placeOf(one, grains.moves ? time : 0.5f) - stance.directed(middle);
    for (int axis = 0; axis < 3; ++axis)
        stance.upright[axis] = cross(stance.way[(axis + 1) % 3], stance.way[(axis + 2) % 3]);
    if (dot(stance.way[0], stance.upright[0]) < 0)
        for (V3 &column : stance.upright)
            column = -column;
    return stance;
}

// A ball or a streak that gives light, as it is seen from a place: how to pick
// a way to it, and the chance per solid angle that one is picked. A streak is
// taken for the flat strip that is turned to there, as wide as it is and as
// long as makes it as large as it looks.
struct SeenGlow {
    V3 origin, middle, along, aside, facing;
    float half = 0, length = 0, solid = 0, cosine = 1, distance = 0;
    SeenGlow(const Grains &grains, const Grains::One &one, float time, V3 seenFrom) : origin(seenFrom) {
        half = one.size / 2;
        const V3 head = placeOf(one, time);
        if (grains.shape == Grains::Balls) {
            middle = head;
            facing = middle - origin;
            distance = parts::length(facing);
            if (distance <= half * 1.0001f)
                return;
            facing = facing * (1 / distance);
            // Of a small one the cosine is 1 as near as can be told.
            const float sine2 = half * half / (distance * distance);
            cosine = std::sqrt(1 - sine2);
            solid = 2 * pi * sine2 / (1 + cosine);
            return;
        }
        along = streakWay(one);
        middle = head - along * (one.length / 2);
        length = one.length + half * pi / 2;
        facing = middle - origin;
        distance = parts::length(facing);
        if (distance <= half * 1.01f)
            return;
        aside = cross(facing * (1 / distance), along);
        if (dot(aside, aside) < 1e-8f)
            aside = Frame(along).t;
        aside = unit(aside);
        facing = unit(cross(along, aside));
        solid = 1;
    }
    bool seen() const { return solid > 0; }
    // The way to a place on it, and how far that is, short of the thing itself.
    V3 pick(Sampler::Pair u, float *far, float *density) const {
        if (length <= 0) {
            const float z = 1 - u.x * (solid / (2 * pi)), r = std::sqrt(std::max(0.0f, 1 - z * z));
            const V3 way = Frame(facing).out({r * std::cos(2 * pi * u.y), r * std::sin(2 * pi * u.y), z});
            *density = 1 / solid;
            *far = distance - half;
            return way;
        }
        const V3 target = middle + along * ((u.x - 0.5f) * length) + aside * ((2 * u.y - 1) * half) - origin;
        const float far2 = dot(target, target);
        *far = std::sqrt(far2);
        const V3 way = target * (1 / *far);
        *density = far2 / (std::max(1e-4f, std::abs(dot(way, facing))) * length * 2 * half);
        // Up to its skin, which is the farther before its middle the more the
        // way there goes along it.
        const float slant = dot(way, along);
        *far -= 1.05f * half / std::sqrt(std::max(1e-4f, 1 - slant * slant));
        return way;
    }
    // The chance of having picked this way, which does meet it.
    float densityOf(V3 way, float far) const {
        return length <= 0 ? 1 / solid : far * far / (std::max(1e-4f, std::abs(dot(way, facing))) * length * 2 * half);
    }
};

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
    float time = 0; // The ray's.
    int body = -1;
    unsigned triangle = 0;
    unsigned geom = RTC_INVALID_GEOMETRY_ID; // Which run of letters, when the body is drawn as letters.
    unsigned grain = 0;     // Which copy: a grain, or a letter of a run.
    // In a puff of smoke rather than on a surface: light goes every way from there.
    bool adrift = false;
    V3 point, flat, normal; // flat: the triangle's own normal; both toward the ray.
    V3 smooth;              // The normal without a map's bumps, which a clear coat lies flat over.
    V3 color, glow;
    float metallic = 0, roughness = 0, transmission = 0, ior = 1.5f;
    bool inside = false; // The ray met it from within.
    float u = 0, v = 0;  // Where in the triangle.
    float grown = 1;     // How much larger the surface is than its mesh's, where its body moves.
    // Where light leaves from: the point itself, or, over a triangle that
    // stands in for something round, a little above it (Tracer::raise).
    V3 start;
    bool round = false;
    // On a strand of hair: half its width there, above 0, the way it goes,
    // and how far beside its middle it was met, from -1 to 1. Light goes on
    // from it every way round.
    float fibre = 0, aside = 0;
    V3 along;
    // Whether light going this way leaves the surface or goes into it. A
    // round one is asked as it looks, not by the flat triangle, whose edges
    // would show where light ends and shade begins.
    bool opensTo(V3 way) const { return fibre > 0 || adrift || dot(way, round ? smooth : flat) > 0; }
};

// How a surface sends light on: a matte layer under a clear or metal coat.
struct Surface {
    V3 matte, f0;
    float alpha, coatShare; // coatShare: the chance a path takes the coat.
    float seen;             // How bright the coat is in all along v.
    float left;             // What the metal and the coat leave the matte layer.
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
        left = (1 - hit.metallic) * std::max(0.0f, 1 - largest(coat));
        matte = hit.color * left;
        seen = luminance(coat);
        share();
    }
    void share() {
        const float c = seen, m = luminance(matte);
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

// The same under the layers it has (pathlayers.h): a clear coat, then a
// sheen, then the surface itself, some of whose matte colour is light that
// went in and comes out elsewhere, which Tracer::wander() finds.
struct Layered {
    // One of each per hit: where the light a path follows is sent on.
    Surface base;
    const Layers &layers;
    SheenLobe lobe;
    Frame coat; // The coat's own way up, in the surface's frame.
    V3 viewed;  // The way to the eye in that.
    V3 coatF0{0.04f, 0.04f, 0.04f};
    float coatAlpha, coatBoost = 0;
    V3 sheen; // What the sheen is times by, once it is let under the coat.
    float hiddenV = 0;
    float under = 1;                      // What the layers let through to the base.
    float inner = 0;                      // What of that goes in.
    float coatPick = 0, sheenPick = 0, innerPick = 0, basePick = 1; // The chances of each.

    Layered(const Hit &hit, const Layers &l, const Frame &frame, V3 v)
        : base(hit, v.z), layers(l), lobe(l.sheenRoughness), coat(unit(frame.in(hit.smooth))), viewed(coat.in(v)),
          coatAlpha(std::max(0.001f, l.coatRoughness * l.coatRoughness)) {
        float coatSeen = 0, sheenSeen = 0;
        if (layers.coat > 0 && viewed.z > 0) {
            const Albedo own = albedoTable().at(viewed.z, layers.coatRoughness);
            const float all = std::max(0.05f, own.scale + own.bias);
            coatBoost = layers.coat * (1 + coatF0.x * ((1 - all) / all));
            coatSeen = std::min(1.0f, (coatF0.x * own.scale + own.bias) * coatBoost);
            under = 1 - coatSeen;
        }
        if (largest(layers.sheen) > 0) {
            const float all = sheenTable().at(v.z, layers.sheenRoughness), held = 1 / std::max(1.0f, all);
            hiddenV = lobe.hidden(v.z);
            sheen = layers.sheen * (held * under);
            sheenSeen = luminance(sheen) * all;
            under *= 1 - largest(layers.sheen) * all * held;
        }
        if (layers.inner > 0) {
            inner = under * base.left * layers.inner;
            base.matte = base.matte * (1 - layers.inner);
            base.share();
        }
        const float innerSeen = inner * luminance(hit.color), baseSeen = under * (base.seen + luminance(base.matte));
        if (const float total = coatSeen + sheenSeen + innerSeen + baseSeen; total > 0) {
            coatPick = coatSeen / total, sheenPick = sheenSeen / total, innerPick = innerSeen / total;
            basePick = baseSeen / total;
        }
    }
    // Every layer but the light that goes in.
    V3 value(V3 v, V3 l, float *density) const {
        V3 sum = base.value(v, l, density) * under;
        *density *= basePick;
        if (coatBoost > 0) {
            const V3 way = coat.in(l);
            if (way.z > 0) {
                const V3 h = unit(viewed + way);
                const float vh = std::max(0.0f, dot(viewed, h)), d = ggxD(h.z, coatAlpha);
                const float fresnel = coatF0.x + (1 - coatF0.x) * std::pow(1 - vh, 5.0f);
                const float sent = coatBoost * fresnel * d * ggxG2(viewed.z, way.z, coatAlpha) / (4 * viewed.z);
                sum += V3{sent, sent, sent};
                *density += coatPick * d * ggxG1(viewed.z, coatAlpha) / (4 * viewed.z);
            }
        }
        if (sheenPick > 0 && l.z > 0) {
            sum += sheen * lobe.value(v.z, l.z, unit(v + l).z, hiddenV, lobe.hidden(l.z));
            *density += sheenPick / (2 * pi);
        }
        return sum;
    }
    V3 sample(V3 v, float choice, Sampler::Pair u) const {
        // innerPick comes first and is the caller's.
        choice -= innerPick;
        if (choice < coatPick) {
            const V3 h = ggxNormal(viewed, coatAlpha, u);
            return coat.out(h * (2 * dot(viewed, h)) - viewed);
        }
        choice -= coatPick;
        if (choice < sheenPick) {
            const float r = std::sqrt(std::max(0.0f, 1 - u.x * u.x)), a = 2 * pi * u.y;
            return {r * std::cos(a), r * std::sin(a), u.x};
        }
        return base.sample(v, basePick > 0 ? std::min((choice - sheenPick) / basePick, 0x1.fffffep-1f) : 0, u);
    }
};

// Where light that wandered inside comes out: evenly every way.
struct WayOut {
    V3 value(V3, V3 l, float *density) const {
        *density = std::max(0.0f, l.z) / pi;
        return V3{*density, *density, *density};
    }
};

// How a mote of smoke sends light on: evenly every way.
struct Adrift {
    V3 value(V3, V3, float *density) const {
        *density = 1 / (4 * pi);
        return V3{*density, *density, *density};
    }
    static V3 sample(Sampler::Pair u) {
        const float z = 1 - 2 * u.x, r = std::sqrt(std::max(0.0f, 1 - z * z));
        return {r * std::cos(2 * pi * u.y), r * std::sin(2 * pi * u.y), z};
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

// A ray that has just gone through one triangle, which it must not meet again,
// or that goes through the clear parts of textures.
struct Passing {
    RTCRayQueryContext context;
    unsigned body = RTC_INVALID_GEOMETRY_ID, triangle = 0, grain = 0, geom = RTC_INVALID_GEOMETRY_ID;
    // Nothing but this body counts, for light inside it.
    bool within = false;
    // Every body, where some have clear parts. Of a surface that is half there
    // half of the rays meet it, by a number of the ray's own; or, for a ray that
    // says how much has to be there, all of them or none.
    const std::vector<Body> *bodies = nullptr;
    // Letters are not bodies: the instance id is looked up here, never used as an index.
    const QHash<unsigned, int> *letters = nullptr;
    quint32 number = 0;
    float least = byChance;
    static constexpr float byChance = -1;
};
// On the triangles of a letter. A hit's user pointer is that inner geometry, whose
// id is 0, so without this a letter would be taken for the first body.
const char glyphSentinel = 1;
// How much of a surface is there at a place of it.
float thereAt(const Body &body, unsigned triangle, float u, float v) {
    if (!body.opacity.isSet() || !body.form || body.form->texcoords.empty())
        return 1;
    const quint32 *corner = &body.form->indices[3 * size_t(triangle)];
    const std::vector<QVector2D> &at = body.form->texcoords;
    return body.opacity.at(at[corner[0]] * (1 - u - v) + at[corner[1]] * u + at[corner[2]] * v);
}
// Whether there is nothing at this place of a surface for the ray to meet.
bool isGone(const Passing &passing, unsigned body, unsigned grain, unsigned triangle, float u, float v) {
    const float there = thereAt((*passing.bodies)[body], triangle, u, v);
    if (there <= 0 || there >= 1)
        return there <= 0;
    // Embree may ask of one triangle more than once, so the answer goes by
    // which it is and not by when it is asked.
    return passing.least >= 0 ? there < passing.least : float(hashed(hashed(passing.number, body * 0x9e3779b9u + grain), triangle) >> 8) * 0x1p-24f >= there;
}
// The body a letter hit belongs to, or -1. A letter's geometry id is never a
// body index: the filter may see the inner triangles (their user pointer, and
// the instance id on the hit or the query) or the run itself (its own id).
int letterBodyOf(const Passing *passing, unsigned inst, unsigned geom) {
    if (!passing->letters)
        return -1;
    const auto look = [&](unsigned id) {
        if (id == RTC_INVALID_GEOMETRY_ID)
            return -1;
        const auto found = passing->letters->constFind(id);
        return found == passing->letters->constEnd() ? -1 : *found;
    };
    if (const int body = look(inst); body >= 0)
        return body;
    if (const int body = look(passing->context.instID[0]); body >= 0)
        return body;
    return look(geom);
}
void skipPassed(const RTCFilterFunctionNArguments *args) {
    const auto *passing = reinterpret_cast<const Passing *>(args->context);
    const unsigned inst = RTCHitN_instID(args->hit, args->N, 0, 0);
    const unsigned prim = RTCHitN_primID(args->hit, args->N, 0);
    const unsigned instPrim = RTCHitN_instPrimID(args->hit, args->N, 0, 0);
    const unsigned geom = RTCHitN_geomID(args->hit, args->N, 0);
    // A letter. The hit names the inner triangle, not the text, so the body is
    // the run's id in the map. Any letter of that text is the text. The one
    // just left is this run, this copy and this triangle, and a letter has no
    // picture that leaves some of it out. Without the map a letter id would be
    // read as a body index: a shadow through glass, or light inside it, would
    // miss the exit or step off the end of the bodies.
    const int letterBody = letterBodyOf(passing, inst, geom);
    if (letterBody >= 0 || args->geometryUserPtr == &glyphSentinel) {
        if (letterBody < 0) {
            args->valid[0] = 0;
            return;
        }
        if (passing->within) {
            if (unsigned(letterBody) != passing->body)
                args->valid[0] = 0;
            return;
        }
        const unsigned run = inst != RTC_INVALID_GEOMETRY_ID ? inst : geom;
        if (run == passing->geom && instPrim == passing->grain && prim == passing->triangle)
            args->valid[0] = 0;
        return;
    }
    const unsigned raw = inst == RTC_INVALID_GEOMETRY_ID ? geom : inst;
    // Of what is there many times over it is one alone.
    const unsigned number = inst == RTC_INVALID_GEOMETRY_ID ? 0 : instPrim;
    const bool same = raw == passing->body && (number == 0 || number == RTC_INVALID_GEOMETRY_ID || number == passing->grain)
        && (passing->grain == 0 || number == passing->grain);
    if (passing->within) {
        if (!same)
            args->valid[0] = 0;
        return;
    }
    if ((same && prim == passing->triangle)
        || (passing->bodies && isGone(*passing, raw, inst == RTC_INVALID_GEOMETRY_ID ? 0 : instPrim, prim, RTCHitN_u(args->hit, args->N, 0),
                                      RTCHitN_v(args->hit, args->N, 0))))
        args->valid[0] = 0;
}
// A number for a ray, which no other of the picture is likely to have.
quint32 numberOf(V3 origin, V3 way, float time) {
    quint32 number = 0x6d2b79f5u;
    for (const float part : {origin.x, origin.y, origin.z, way.x, way.y, way.z, time}) {
        quint32 bits;
        std::memcpy(&bits, &part, sizeof bits);
        number = hashed(number, bits);
    }
    return number;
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

// What a ray through smoke has to know of a puff: no more than that, as it
// goes through hundreds, and where there are very many of them each is fetched
// from far off.
struct Puff {
    V3 place, speed;
    float radius;
    float thick; // Times what each length through it counts.
};
static_assert(sizeof(Puff) == 8 * sizeof(float));

// The puffs a ray goes through, noted as Embree finds them and let pass: which
// cloud each is of and, below that, its number there.
struct Gathering {
    RTCRayQueryContext context;
    std::vector<quint64> *found;
};
void gather(const RTCFilterFunctionNArguments *args) {
    std::vector<quint64> &found = *reinterpret_cast<const Gathering *>(args->context)->found;
    const quint64 one = quint64(RTCHitN_geomID(args->hit, args->N, 0)) << 32 | RTCHitN_primID(args->hit, args->N, 0);
    // One is met going in and coming out, mostly right after each other.
    if (found.empty() || found.back() != one)
        found.push_back(one);
    args->valid[0] = 0;
}

struct EmbreeScene {
    RTCDevice device;
    RTCScene scene;
    // Shares the device, which outlives this for as long as a tree is of it.
    explicit EmbreeScene(RTCDevice shared) : device(shared), scene(shared ? rtcNewScene(shared) : nullptr) {}
    ~EmbreeScene() {
        if (scene)
            rtcReleaseScene(scene);
    }
    EmbreeScene(const EmbreeScene &) = delete;
    EmbreeScene &operator=(const EmbreeScene &) = delete;
};
std::shared_ptr<RTCDeviceTy> newDevice(const char *config) {
    return {rtcNewDevice(config), [](RTCDevice device) {
                if (device)
                    rtcReleaseDevice(device);
            }};
}

using Stopped = std::function<bool()>;
// Whether stopped says to stop, where there may be nobody to ask.
bool isStopped(const Stopped &stopped) { return stopped && stopped(); }

// Makes a scene's tree. False when it was stopped, and the scene is then no
// good for anything.
bool commit(RTCDevice device, RTCScene scene, const Stopped &stopped) {
    rtcSetSceneFlags(scene, RTC_SCENE_FLAG_ROBUST | RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS);
    if (stopped)
        rtcSetSceneProgressMonitorFunction(
            scene, [](void *asked, double) { return !(*static_cast<const Stopped *>(asked))(); }, const_cast<Stopped *>(&stopped));
    rtcCommitScene(scene);
    rtcSetSceneProgressMonitorFunction(scene, nullptr, nullptr);
    return rtcGetDeviceError(device) != RTC_ERROR_CANCELLED && !isStopped(stopped);
}

// The light from all around a scene, worked out once for as long as its
// environment stays the same.
struct Around {
    Surroundings table;
    Panorama panorama;
    std::function<QVector3D(const QVector3D &)> sharp;
    float strength = 1;
    std::optional<Lamp> sun; // That of a sky, or the studio's key light.

    Around(const Environment &environment, bool studioKey) {
        const float turn = float(environment.rotation) * pi / 180;
        strength = float(environment.strength);
        const QQuaternion turned = QQuaternion::fromEulerAngles(0, float(environment.rotation), 0);
        const auto addSun = [&](const QVector3D &toward, V3 light) {
            Lamp added;
            added.sun = true;
            added.light = light;
            added.toward = unit(from(turned.rotatedVector(toward)));
            if (largest(light) > 0)
                sun = added;
        };
        QString error;
        if (environment.isImage()) {
            panorama = PanoramaFile::read(environment.image, &error, environment.visible ? PanoramaFile::maxSeenWidth : PanoramaFile::maxWidth);
            if (!panorama.isNull()) {
                sharp = [this](const QVector3D &way) { return panorama.radiance(way); };
                table.make(sharp, strength, turn);
                return;
            }
        }
        if (environment.isSky()) {
            const auto sky = std::make_shared<SkyModel::Sky>(environment.sunHeight);
            sharp = [sky](const QVector3D &way) { return sky->radiance(way, true); };
            table.make([sky](const QVector3D &way) { return sky->radiance(way, false); }, strength, turn);
            addSun(SkyModel::sunDirection(environment.sunHeight),
                   linear(SkyModel::sunColor(environment.sunHeight)) * float(SkyModel::sunBrightness(environment.sunHeight) * strength));
            return;
        }
        // The studio, with its key light, and dimmer without (see studiokey.h): StudioEnvironment.qml and StudioLight.qml.
        sharp = [](const QVector3D &way) { return StudioProbe::radiance(way); };
        const float key = strength;
        strength *= studioKey ? 0.55f : 0.35f;
        table.make(sharp, strength, turn);
        if (studioKey)
            addSun(SkyModel::sunDirection(studioKeyHeight), V3{1, 1, 1} * (studioKeyStrength * key));
    }
    Around(const Around &) = delete;
    Around &operator=(const Around &) = delete;

private:
    // StudioLight.qml's preview key: its height and brightness.
    static constexpr double studioKeyHeight = 50;
    static constexpr float studioKeyStrength = 0.9f;
};

// What one scene leaves for the next, where one follows another (see
// pathsession.h): the shapes, each with its tree, and the light around.
// Numbers what is made from one mesh, a part of it by itself.
class LikeBodies {
public:
    int numberOf(const SceneCopy::Body &body) {
        if (body.grains && body.grains->shape != Grains::Copies)
            return 0; // These share nothing, so any number does.
        const Of of = body.isBending() ? bentOf(body) : body.strands ? Of{strandsOf(body), -2} : Of{m_meshes.numberOf(body.mesh, body.shading, body.mapping), partOf(body)};
        const auto found = m_numbers.constFind(of);
        return found != m_numbers.constEnd() ? *found : *m_numbers.insert(of, int(m_numbers.size()));
    }
    bool anyBent() const { return !m_bent.empty(); }
    int find(const SceneCopy::Body &body) const {
        if (body.grains && body.grains->shape != Grains::Copies)
            return -1;
        if (body.isBending()) {
            const auto found = std::find_if(m_bent.cbegin(), m_bent.cend(), [&](const Bent &one) { return one == Bent(body); });
            return found == m_bent.cend() ? -1 : m_numbers.value({int(found - m_bent.cbegin()), -3}, -1);
        }
        if (body.strands) {
            const qsizetype hair = m_hair.indexOf(body.strands);
            return hair < 0 ? -1 : m_numbers.value({int(hair), -2}, -1);
        }
        const int mesh = m_meshes.find(body.mesh, body.shading, body.mapping);
        return mesh < 0 ? -1 : m_numbers.value({mesh, partOf(body)}, -1);
    }

private:
    using Of = QPair<int, int>;
    // How many parts there are decides which numbers of the mesh name one.
    static int partOf(const SceneCopy::Body &body) { return body.part < 0 ? -1 : body.partCount * 100000 + body.part; }
    // One that bends is told by the number of its bend, which says what its mesh is
    // as well, and by what else its triangles go by.
    struct Bent {
        quint64 bend;
        int part;
        Shading shading;
        std::optional<TextureMapping> mapping;
        explicit Bent(const SceneCopy::Body &body) : bend(body.bend), part(partOf(body)), shading(body.shading), mapping(body.mapping) {}
        bool operator==(const Bent &other) const { return bend == other.bend && part == other.part && shading == other.shading && mapping == other.mapping; }
    };
    Of bentOf(const SceneCopy::Body &body) {
        const Bent bent(body);
        auto found = std::find(m_bent.begin(), m_bent.end(), bent);
        if (found == m_bent.end())
            found = m_bent.insert(found, bent);
        return {int(found - m_bent.begin()), -3};
    }
    // Alike strands are one list (see hairStrands()).
    int strandsOf(const SceneCopy::Body &body) {
        if (!m_hair.contains(body.strands))
            m_hair << body.strands;
        return int(m_hair.indexOf(body.strands));
    }
    LikeMeshes m_meshes;
    QVector<std::shared_ptr<const HairStrands>> m_hair;
    std::vector<Bent> m_bent;
    QHash<Of, int> m_numbers;
};

struct Kept {
    std::shared_ptr<RTCDeviceTy> device;
    LikeBodies like;
    std::vector<std::shared_ptr<Form>> forms;
    Environment environment;
    bool studioKey = false;
    std::shared_ptr<const Around> around;
};

struct Pixel {
    V3 light;            // With alpha multiplied in.
    float alpha = 0;
    V3 albedo, normal;   // Of the first surface, for the denoiser.
    V3 own;              // Its own colour as it is, for the passes.
    float glow = 0;      // The share of paths that met a glow or the backdrop first.
    double squares = 0;
    // What the eye sees shine by itself, also through glass, and the share of
    // that which shines with an image (see halo.h).
    V3 shining;
    float pictured = 0;
    // Whether something brighter than white went by here while the shutter was
    // open, seen straight.
    bool streaked = false;
};

// Where a path begins that no eye sends out (see Tracer::lightAt()): on a
// surface as it is, or on one that is matte and white.
struct Start {
    Hit hit;
    bool white = false;
};

// Which letter's triangles are already a tree: the points, and how they are shaded.
struct GlyphFormKey {
    const void *points = nullptr;
    int shading = 0;
    bool operator==(const GlyphFormKey &other) const { return points == other.points && shading == other.shading; }
};
size_t qHash(const GlyphFormKey &key, size_t seed = 0) {
    return qHashMulti(seed, reinterpret_cast<quintptr>(key.points), key.shading);
}

class Tracer {
public:
    // With kept, every shape is held once with a tree of its own, those of
    // the scene before are taken from there, and this one's put in their
    // place. A ray then takes a little longer to find what it meets. With spent,
    // which is the scene itself, its points at the times while the shutter is open
    // are let go of as they are used: there are as many as the tree is made in.
    Tracer(const SceneCopy &scene, const Settings &settings, Kept *kept = nullptr, SceneCopy *spent = nullptr)
        : m_settings(settings), m_device(kept ? kept->device : newDevice(nullptr)), m_embree(m_device.get()), m_live(kept), m_spent(spent) {
        if (!m_embree.device || !m_embree.scene) {
            problem = "Embree could not start.";
            return;
        }
        countCopies(scene, kept);
        // Letter runs are not bodies. Their ids start just past every body
        // this scene can have, so a hit's id is never a body index, and Embree
        // is not given a million empty slots to hold them.
        m_nextLetter = unsigned(scene.bodies.size());
        for (const SceneCopy::Lamp &lamp : scene.lamps)
            addLamp(lamp);
        for (qsizetype i = 0; i < scene.bodies.size() && !stopped; ++i) {
            stopped = isStopped(settings.stopped);
            if (!stopped)
                addBody(scene.bodies[i], i);
        }
        // What was finished is of use even to one that comes after a stop.
        // But what bends comes after the same scene standing still, which the next
        // may begin with as well: until all of it is there that one's shapes stay.
        if (kept && (!m_like.anyBent() || (!stopped && problem.isEmpty())))
            kept->like = m_like, kept->forms = m_forms;
        if (stopped || (m_air && !commit(m_embree.device, m_air->scene, settings.stopped)) || !commit(m_embree.device, m_embree.scene, settings.stopped)) {
            stopped = true;
            return;
        }
        RTCBounds bounds;
        rtcGetSceneBounds(m_embree.scene, &bounds);
        const V3 across = V3{bounds.upper_x, bounds.upper_y, bounds.upper_z} - V3{bounds.lower_x, bounds.lower_y, bounds.lower_z};
        // Five centimetres, a bulb's size, and less in a scene of small things.
        m_lampRadius = 0.05f * std::clamp(length(across) / 4, 0.0f, 1.0f);
        const float total = m_glowPicker.total;
        for (Body &body : m_bodies) {
            // What many give is found by its own picker, or by chance alone.
            body.glowDensity = total > 0 && !body.grains ? luminance(body.glow) / total : 0;
            for (float &density : body.glowDensities)
                density = total > 0 ? density / total : 0;
        }
        for (GlowTriangle &triangle : m_glows)
            triangle.density = total > 0 ? triangle.density / total : 0;
        if (kept && kept->around && kept->studioKey == scene.studioKey && kept->environment == scene.environment)
            m_around = kept->around;
        else
            m_around = std::make_shared<const Around>(scene.environment, scene.studioKey);
        if (kept)
            kept->around = m_around, kept->environment = scene.environment, kept->studioKey = scene.studioKey;
        if (m_around->sun)
            m_lamps.push_back(*m_around->sun);
        m_visible = scene.environment.visible;
    }

    // Where the picture is taken from, before any path is traced.
    void look(const Eye &eye, const QSize &size, const QColor &background, bool transparent, const PictureView &view) {
        m_gain = float(std::exp2(view.exposure));
        // Filmic shows light up to 16 times white, which is then not a speck.
        m_most = (view.filmic ? 4 : 1) / m_gain;
        m_settings.size = size, m_settings.background = background, m_settings.transparent = transparent;
        m_background = transparent ? V3{} : linear(background);
        m_backdropShown = m_visible && !transparent;
        aim(eye);
    }

    QString problem;
    bool stopped = false; // Before it was finished: it can't be used.

    // One more path through the pixel.
    void trace(int x, int y, int sample, Pixel *pixel) const {
        Sampler sampler{quint32(sample), hashed(quint32(x), quint32(y) + 0x51ed27u)};
        // A tent two pixels wide, which leaves smooth edges.
        const auto tent = [](float u) { return u < 0.5f ? std::sqrt(2 * u) - 1 : 1 - std::sqrt(2 - 2 * u); };
        const Sampler::Pair at = sampler.next(), lens = sampler.next();
        // Where nothing moves no path asks for a time, so that the picture is
        // the same to the last bit as with no shutter.
        const float time = m_moving ? sampler.next().x : 0;
        if (m_sights.empty())
            see(m_sight, x + 0.5f + tent(at.x), y + 0.5f + tent(at.y), lens, time, sampler, pixel);
        else
            see(sightAt(time), x + 0.5f + tent(at.x), y + 0.5f + tent(at.y), lens, time, sampler, pixel);
    }

    // See PathTrace::roomLight(). Matte light is all that is followed, as
    // it is the walls' light that is asked for.
    RoomLight roomLight() const {
        constexpr int across = 20, down = 12, paths = 16;
        double wanted = 0, came = 0, bounced = 0;
        for (int y = 0; y < down; ++y)
            for (int x = 0; x < across; ++x) {
                const Sight &eye = m_sight;
                V3 start, way;
                eye.ray((2 * (x + 0.5f) / across - 1) * eye.halfWidth, (1 - 2 * (y + 0.5f) / down) * eye.halfHeight, &start, &way);
                V3 tinted{1, 1, 1};
                const Hit seen = throughGlass(start, way, theFrame, &tinted);
                if (seen.body < 0)
                    continue;
                for (int path = 0; path < paths; ++path) {
                    Sampler sampler{quint32(path), hashed(quint32(y * across + x), 0x2f6e2b1u)};
                    way = Frame(seen.normal).out(onHemisphere(sampler.next()));
                    wanted += luminance(m_around->table.at(way));
                    if (seen.opensTo(way))
                        followMatte(leaving(seen, way), way, sampler, &came, &bounced);
                }
            }
        RoomLight found;
        if (wanted <= 0)
            return found;
        found.reaches = std::min(1.0, came / wanted);
        if (!found.indoors())
            return found;
        // The plain render makes an image as bright as any other, a dusk as a
        // noon, so there the lamps' light is so much less beside it.
        const double plainly = m_around->panorama.isNull() ? 1 : PanoramaFile::lightScale(m_around->panorama);
        // From out in the open to inside it goes over by degrees, so that a
        // film through a door has no jump in it.
        found.share = std::min(4.0, 1 + found.shutIn() * ((came + bounced / plainly) / wanted - 1));
        return found;
    }

    // What the middle of a pixel shows, with no lens blur and at the frame
    // itself: the parts of the passes that can't be blended.
    void name(int x, int y, RenderPasses *passes) const {
        const Sight eye = m_sights.empty() ? m_sight : sightAt(theFrame);
        V3 start, way;
        eye.ray(across(eye, x + 0.5f), upwards(eye, y + 0.5f), &start, &way);
        const Hit hit = meet(start, way, theFrame, nullptr, -1, infinite, 0, 0.5f);
        if (hit.body < 0)
            return;
        const Body &body = m_bodies[size_t(hit.body)];
        const qsizetype at = qsizetype(y) * m_settings.size.width() + x;
        passes->object[at] = body.row + 1;
        passes->material[at] = body.material;
        passes->depth[at] = eye.clear + hit.distance * dot(way, eye.ahead);
        passes->position[3 * at] = hit.point.x, passes->position[3 * at + 1] = hit.point.y, passes->position[3 * at + 2] = hit.point.z;
    }

    // For Baker (pathbake.h), which looks from no eye. No bright speck is let
    // through, but far more than a picture shows is, as this may be shown darker.
    void readyToBake() { m_most = 16, m_backdropShown = false; }
    // The number a body of the scene has here, where some that are empty may
    // be left out, or -1.
    int numberOfBody(qsizetype from) const {
        for (size_t i = 0; i < m_bodies.size(); ++i)
            if (m_bodies[i].from == from)
                return int(i);
        return -1;
    }
    // The place in the scene of a body, by its number here.
    qsizetype placeOfBody(int number) const { return m_bodies[size_t(number)].from; }
    // What is at a place of a body, seen from a hair's breadth over it.
    Hit at(int body, V3 point, V3 flat) const {
        const float over = 8 * length(lifted(point, flat, flat) - point);
        return meet(point + flat * over, -flat, theFrame, nullptr, body, 2 * over);
    }
    float shareOf(const Hit &hit) const { return thereAt(m_bodies[size_t(hit.body)], hit.triangle, hit.u, hit.v); }
    // The next surface on the way that isn't wholly clear.
    Hit next(V3 origin, V3 way, const Hit *past, float distance) const {
        return meet(origin, way, theFrame, past, -1, distance, 0, 0);
    }
    // What a ray that leaves a surface there meets first.
    Hit off(V3 point, V3 flat, V3 way, float distance) const { return next(lifted(point, flat, way), way, nullptr, distance); }
    bool openFrom(V3 point, V3 flat, V3 way, float distance) const { return !blocked(lifted(point, flat, way), way, theFrame, distance); }
    V3 lightAt(int body, V3 point, V3 flat, bool whole, Sampler &sampler) const {
        Start start{at(body, point, flat), !whole};
        if (start.hit.body < 0)
            return {};
        // Seen straight on, as the surface's rounded form has it, so that no
        // triangle shows by what it mirrors.
        const V3 way = -start.hit.smooth;
        Pixel pixel;
        follow(point - way, way, theFrame, sampler, &pixel, &start);
        return pixel.light;
    }

    // Who the numbers are. Materials are numbered as the list first has them.
    void nameAll(const SceneCopy &scene, RenderPasses *passes) {
        QHash<QString, int> materials;
        for (Body &body : m_bodies) {
            const SceneCopy::Body &object = scene.bodies[body.from];
            // One that says nothing of sharing has its own.
            const QString key = object.materialId.isEmpty() ? QString("row %1/%2").arg(body.row).arg(object.partName) : object.materialId;
            if (!materials.contains(key)) {
                materials.insert(key, int(materials.size()) + 1);
                passes->materials << RenderPasses::SeenMaterial{int(materials.size()), object.materialId, object.color, {}, object.partName};
            }
            body.material = materials.value(key);
            // One of several materials is a body for each, one after the other.
            if (passes->objects.isEmpty() || passes->objects.last().number != body.row + 1)
                passes->objects << RenderPasses::SeenObject{body.row + 1, body.material, object.name, object.key, 0, {}};
        }
    }

private:
    // The time of the frame the shutter opens around.
    static constexpr float theFrame = 0.5f;

    // From where the picture is taken at one time.
    struct Sight {
        V3 place, right, up, ahead;
        // Of the picture a step ahead of the eye; or, without perspective, anywhere.
        float halfWidth = 1, halfHeight = 1, lensRadius = 0, focus = 1;
        bool parallel = false;
        // How far ahead of it all there is begins. An eye without perspective may
        // stand any way off and see as much, and from very far a ray no longer
        // knows closely where it ends, so it starts there.
        float clear = 0;
        // The ray through a place so far to the right of the middle and above it.
        void ray(float px, float py, V3 *start, V3 *way) const {
            const V3 aside = right * px + up * py;
            *start = parallel ? place + aside + ahead * clear : place;
            *way = parallel ? ahead : unit(aside + ahead);
        }
    };
    Sight sightAt(float time) const {
        const Between now(time, m_sights.size());
        const Sight &a = m_sights[now.step], &b = m_sights[now.step + 1];
        const auto between = [&](float from, float to) { return from + (to - from) * now.on; };
        // The steps are so close that this is a turn at an even speed.
        return {mix(a.place, b.place, now.on), unit(mix(a.right, b.right, now.on)), unit(mix(a.up, b.up, now.on)), unit(mix(a.ahead, b.ahead, now.on)),
                between(a.halfWidth, b.halfWidth), between(a.halfHeight, b.halfHeight), between(a.lensRadius, b.lensRadius), between(a.focus, b.focus), a.parallel,
                std::min(a.clear, b.clear)};
    }
    void see(const Sight &eye, float x, float y, Sampler::Pair lens, float time, Sampler &sampler, Pixel *pixel) const {
        const V3 aside = eye.right * across(eye, x) + eye.up * upwards(eye, y);
        const V3 place = eye.parallel ? eye.place + aside : eye.place, straight = eye.parallel ? eye.ahead : aside + eye.ahead;
        V3 origin = place, way = straight;
        if (eye.lensRadius > 0) {
            const float r = eye.lensRadius * std::sqrt(lens.x), a = 2 * pi * lens.y;
            const V3 shift = eye.right * (r * std::cos(a)) + eye.up * (r * std::sin(a));
            origin = place + shift, way = straight * eye.focus - shift;
        }
        way = unit(way);
        if (eye.clear > 0)
            origin += way * (eye.clear / dot(way, eye.ahead));
        follow(origin, way, time, sampler, pixel);
    }

    void addLamp(const SceneCopy::Lamp &object) {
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
        if (object.kind == "area") {
            const float wide = object.panel.width / 2, high = object.panel.tall() / 2;
            lamp.panel = true;
            lamp.disc = object.panel.disc;
            lamp.across = from(turn.rotatedVector({1, 0, 0})) * wide;
            lamp.upward = from(turn.rotatedVector({0, 1, 0})) * high;
            lamp.area = object.panel.area();
            lamp.light = lamp.light * float(LightLevel::panelBrightness(object.panel));
            m_panels = true;
        }
        if (largest(lamp.light) <= 0)
            return;
        lamp.firstStep = m_lampSteps.size(), lamp.steps = size_t(object.during.size());
        for (const SceneCopy::Lamp::Step &step : object.during) {
            const V3 back = from(step.rotation.rotatedVector({0, 0, 1}));
            m_lampSteps.push_back({from(step.position), unit(lamp.sun ? back : -back), from(step.rotation.rotatedVector({1, 0, 0})) * length(lamp.across),
                                   from(step.rotation.rotatedVector({0, 1, 0})) * length(lamp.upward)});
            m_moving = true;
        }
        m_lamps.push_back(lamp);
    }

    // The lamp as it is at a time: itself where it stands still, or put in
    // moved.
    const Lamp &lampAt(const Lamp &lamp, float time, std::optional<Lamp> *moved) const {
        return lamp.steps == 0 ? lamp : moved->emplace(movedLamp(lamp, time));
    }
    Lamp movedLamp(const Lamp &lamp, float time) const {
        const Between now(time, lamp.steps);
        const Lamp::Step &a = m_lampSteps[lamp.firstStep + now.step], &b = m_lampSteps[lamp.firstStep + now.step + 1];
        Lamp moved = lamp;
        moved.place = mix(a.place, b.place, now.on);
        moved.toward = unit(mix(a.toward, b.toward, now.on));
        if (lamp.panel) {
            // As large as ever, so that its light is.
            moved.across = unit(mix(a.across, b.across, now.on)) * length(a.across);
            moved.upward = unit(mix(a.upward, b.upward, now.on)) * length(a.upward);
        }
        return moved;
    }

    // Each takes some 150 bytes with its place in the tree, so this many take
    // under two gigabytes.
    static constexpr qint64 mostHairSegments = 12000000;

    int likeOf(const SceneCopy::Body &object) { return m_like.numberOf(object); }

    // How many objects have each mesh, to know which is worth holding once.
    void countCopies(const SceneCopy &scene, const Kept *kept) {
        for (const SceneCopy::Body &object : scene.bodies) {
            if (object.grains && object.grains->shape != Grains::Copies)
                continue;
            const size_t like = size_t(likeOf(object));
            m_users.resize(std::max(m_users.size(), like + 1));
            ++m_users[like];
        }
        m_forms.resize(m_users.size());
        if (kept)
            for (const SceneCopy::Body &object : scene.bodies)
                if (const int before = kept->like.find(object); before >= 0)
                    m_forms[size_t(likeOf(object))] = kept->forms[size_t(before)];
    }

    // The same body where it may be changed, or null where the scene is another's.
    SceneCopy::Body *spentOf(const SceneCopy::Body &object) {
        for (qsizetype i = 0; m_spent && i < m_spent->bodies.size(); ++i)
            if (&std::as_const(m_spent->bodies)[i] == &object)
                return &m_spent->bodies[i];
        return nullptr;
    }

    // The mesh's triangles, moved to where place puts them, or where they
    // are in the object with none; null when it has none.
    std::shared_ptr<Form> formOf(const SceneCopy::Body &object, const QMatrix4x4 *place, const Body &body) {
        Mesh triangles = object.mapping ? triangulateTextured(object.mesh, object.shading, *object.mapping)
                                        : triangulate(object.mesh, object.shading);
        if (object.part >= 0)
            triangles = trianglesOfPart(triangles, partOfFaces(object.mesh, object.partCount), object.part);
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
        if (!object.bends.isEmpty()) {
            const QVector<int> points = pointsDrawn(object.mesh, triangles);
            for (const QVector<QVector3D> &places : object.bends) {
                // Each time of a large mesh takes a while.
                if ((stopped = stopped || isStopped(m_settings.stopped)))
                    return nullptr;
                const Mesh bent = bentTo(triangles, points, places);
                Form::Bend &then = form->bends.emplace_back();
                for (const QVector3D &point : bent.positions)
                    then.points.push_back(from(place ? place->map(point) : point));
                for (const QVector3D &normal : bent.normals)
                    then.normals.push_back(place ? body.turned(from(normal)) : from(normal));
                for (const QVector3D &way : bent.tangents)
                    then.tangents.push_back(from(place ? place->mapVector(way) : way));
                for (const QVector3D &way : bent.binormals)
                    then.binormals.push_back(from(place ? place->mapVector(way) : way));
            }
            if (SceneCopy::Body *own = spentOf(object))
                own->bends.clear();
        }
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
    RTCGeometry trianglesOf(Form &form) {
        RTCGeometry geometry = rtcNewGeometry(m_embree.device, RTC_GEOMETRY_TYPE_TRIANGLE);
        const size_t steps = std::max<size_t>(1, form.bends.size());
        if (steps > 1)
            rtcSetGeometryTimeStepCount(geometry, unsigned(steps));
        float *vertices = nullptr;
        for (size_t step = 0; step < steps && (step == 0 || vertices); ++step) {
            if (steps > 1 && (stopped = stopped || isStopped(m_settings.stopped))) {
                rtcReleaseGeometry(geometry);
                return nullptr;
            }
            std::vector<V3> &points = form.bends.empty() ? form.points : form.bends[step].points;
            vertices = static_cast<float *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, unsigned(step), RTC_FORMAT_FLOAT3, 3 * sizeof(float), points.size()));
            for (size_t i = 0; vertices && i < points.size(); ++i)
                vertices[3 * i] = points[i].x, vertices[3 * i + 1] = points[i].y, vertices[3 * i + 2] = points[i].z;
            if (step == 0)
                form.held = vertices;
            if (!form.bends.empty())
                form.bends[step].held = vertices, std::vector<V3>().swap(points);
        }
        auto *indices = static_cast<quint32 *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3,
                                                                       3 * sizeof(quint32), form.indices.size() / 3));
        if (!vertices || !indices) {
            rtcReleaseGeometry(geometry);
            problem = "There wasn't enough memory for the scene's meshes.";
            return nullptr;
        }
        std::copy(form.indices.cbegin(), form.indices.cend(), indices);
        rtcCommitGeometry(geometry);
        return geometry;
    }

    // The strands as curves for Embree, moved to where place puts them, or
    // null without the memory for them. Flat ones that turn to the ray: a
    // strand is so thin that the light it sends on is worked out from where
    // across it the ray went, and a round one takes longer to meet.
    RTCGeometry curvesOf(const SceneCopy::Body &object, const QMatrix4x4 *place, Form &form) {
        const HairStrands &strands = *object.strands;
        const size_t each = size_t(strands.each), held = each + 2, count = size_t(strands.count);
        const size_t steps = std::max<size_t>(1, size_t(object.sways.size()));
        RTCGeometry geometry = rtcNewGeometry(m_embree.device, RTC_GEOMETRY_TYPE_FLAT_CATMULL_ROM_CURVE);
        if (geometry && steps > 1)
            rtcSetGeometryTimeStepCount(geometry, unsigned(steps));
        quint32 *firsts = geometry ? static_cast<quint32 *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT, sizeof(quint32), (each - 1) * count)) : nullptr;
        for (size_t step = 0; step < steps && firsts; ++step) {
            if (steps > 1 && (stopped = stopped || isStopped(m_settings.stopped))) {
                rtcReleaseGeometry(geometry);
                return nullptr;
            }
            auto *points = static_cast<float *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, unsigned(step), RTC_FORMAT_FLOAT4, 4 * sizeof(float), held * count));
            if (!points) {
                firsts = nullptr;
                break;
            }
            putStrands(steps > 1 ? *object.sways[qsizetype(step)] : strands, place, points);
            if (step == 0)
                form.held = points;
            if (steps > 1)
                form.bends.emplace_back().held = points;
        }
        if (!firsts) {
            if (geometry)
                rtcReleaseGeometry(geometry);
            problem = "There wasn't enough memory for the scene's hair.";
            return nullptr;
        }
        if (SceneCopy::Body *own = spentOf(object))
            own->sways.clear();
        for (size_t i = 0; i < count; ++i)
            for (size_t k = 0; k + 1 < each; ++k)
                *firsts++ = quint32(i * held + k);
        form.fibre = int(held);
        rtcCommitGeometry(geometry);
        return geometry;
    }
    static void putStrands(const HairStrands &strands, const QMatrix4x4 *place, float *points) {
        const size_t each = size_t(strands.each), held = each + 2;
        for (size_t i = 0; i < size_t(strands.count); ++i) {
            const float *from = strands.strand(int(i));
            float *to = points + i * held * 4;
            for (size_t k = 0; k < each; ++k) {
                QVector3D p(from[4 * k], from[4 * k + 1], from[4 * k + 2]);
                if (place)
                    p = place->map(p);
                float *out = to + 4 * (k + 1);
                out[0] = p.x(), out[1] = p.y(), out[2] = p.z(), out[3] = from[4 * k + 3];
            }
            for (int a = 0; a < 4; ++a) {
                const float *first = to + 4, *last = to + 4 * each;
                to[a] = a < 3 ? 2 * first[a] - first[a + 4] : first[3];
                to[4 * (each + 1) + size_t(a)] = a < 3 ? 2 * last[a] - last[a - 4] : last[3];
            }
        }
    }

    void addHair(const SceneCopy::Body &object, qsizetype at) {
        const HairStrands &strands = *object.strands;
        m_segments += qint64(strands.count) * (strands.each - 1);
        if (m_segments > mostHairSegments) {
            if (problem.isEmpty())
                problem = QString("There is more hair than can be traced at once, over %1 million pieces of strands: grow fewer strands, or with fewer turns.").arg(mostHairSegments / 1000000);
            return;
        }
        const QMatrix4x4 &place = object.place;
        Body body;
        const QMatrix3x3 upright = place.normalMatrix();
        for (int axis = 0; axis < 3; ++axis) {
            body.way[axis] = {place(0, axis), place(1, axis), place(2, axis)};
            body.upright[axis] = {upright(0, axis), upright(1, axis), upright(2, axis)};
        }
        const auto whole = [](V3 v) { return std::abs(length(v) - 1) < 1e-4f; };
        const bool moves = !object.during.isEmpty();
        const size_t like = size_t(likeOf(object));
        const bool once = moves || m_live || m_users[like] > 1 || !whole(body.way[0]) || !whole(body.way[1]) || !whole(body.way[2]);
        std::shared_ptr<Form> form = once ? m_forms[like] : nullptr;
        RTCGeometry geometry = nullptr;
        if (!form) {
            form = std::make_shared<Form>();
            geometry = curvesOf(object, once ? nullptr : &place, *form);
            if (!geometry)
                return;
            form->strands = object.strands;
        }
        if (once) {
            if (geometry) {
                form->tree = rtcNewScene(m_embree.device);
                rtcAttachGeometry(form->tree, geometry);
                rtcReleaseGeometry(geometry);
                if (!commit(m_embree.device, form->tree, m_settings.stopped)) {
                    stopped = true;
                    return;
                }
                m_forms[like] = form;
            }
            geometry = instanceOf(*form, object, &body);
        }
        m_moving = m_moving || !form->bends.empty();
        body.copy = once;
        body.row = object.row;
        body.from = at;
        body.color = linear(object.color);
        if (object.strands)
            body.tip = linear(object.hairColors.tip), body.other = linear(object.hairColors.otherRoot), body.otherTip = linear(object.hairColors.otherTip),
            body.otherShare = object.hairColors.otherShare, body.low = object.hairColors.low, body.range = object.hairColors.range;
        body.roughness = object.material.roughness;
        body.form = std::move(form);
        rtcAttachGeometryByID(m_embree.scene, geometry, unsigned(m_bodies.size()));
        rtcReleaseGeometry(geometry);
        m_bodies.push_back(std::move(body));
        m_places.push_back(object.place);
    }

    // What is held once, put where one of those that have it is, and the
    // steps it takes there given to the body.
    RTCGeometry instanceOf(const Form &form, const SceneCopy::Body &object, Body *body) {
        const bool moves = !object.during.isEmpty();
        RTCGeometry geometry = rtcNewGeometry(m_embree.device, RTC_GEOMETRY_TYPE_INSTANCE);
        rtcSetGeometryInstancedScene(geometry, form.tree);
        rtcSetGeometryTimeStepCount(geometry, moves ? unsigned(object.during.size()) : 1);
        if (!moves)
            rtcSetGeometryTransform(geometry, 0, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, object.place.constData());
        for (qsizetype i = 0; i < object.during.size(); ++i) {
            const QMatrix4x4 &then = object.during[i];
            rtcSetGeometryTransform(geometry, unsigned(i), RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, then.constData());
            const auto column = [&](int at) { return V3{then(0, at), then(1, at), then(2, at)}; };
            body->during.push_back({{column(0), column(1), column(2)}, column(3)});
            m_moving = true;
        }
        rtcCommitGeometry(geometry);
        return geometry;
    }

    // The geometry of particles other than copies: balls and puffs as points
    // with a size, streaks as straight pieces of a round line, flat ones as
    // triangles. Null without the memory for them.
    RTCGeometry pointsOf(const Grains &grains) {
        const size_t count = grains.all.size();
        const unsigned steps = grains.moves ? 2 : 1;
        const bool flat = grains.shape == Grains::Flakes || grains.shape == Grains::Squares, streaks = grains.shape == Grains::Streaks;
        const size_t corners = !flat ? 1 : grains.shape == Grains::Squares ? 4 : 6;
        RTCGeometry geometry = rtcNewGeometry(m_embree.device, flat ? RTC_GEOMETRY_TYPE_TRIANGLE : streaks ? RTC_GEOMETRY_TYPE_ROUND_LINEAR_CURVE : RTC_GEOMETRY_TYPE_SPHERE_POINT);
        const auto none = [&] {
            if (geometry)
                rtcReleaseGeometry(geometry);
            problem = "There wasn't enough memory for the scene's particles.";
            return nullptr;
        };
        if (!geometry)
            return none();
        rtcSetGeometryTimeStepCount(geometry, steps);
        for (unsigned step = 0; step < steps; ++step) {
            const float time = steps == 1 ? 0.5f : float(step);
            auto *to = static_cast<float *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, step, flat ? RTC_FORMAT_FLOAT3 : RTC_FORMAT_FLOAT4,
                                                                    (flat ? 3 : 4) * sizeof(float), count * (streaks ? 2 : corners)));
            if (!to)
                return none();
            for (const Grains::One &one : grains.all) {
                const V3 at = placeOf(one, time);
                if (!flat) {
                    if (streaks) {
                        const V3 tail = at - streakWay(one) * one.length;
                        *to++ = tail.x, *to++ = tail.y, *to++ = tail.z, *to++ = one.size / 2;
                    }
                    *to++ = at.x, *to++ = at.y, *to++ = at.z, *to++ = one.size / 2;
                    continue;
                }
                V3 way[3];
                turnedAt(one, {1, 1, 1}, time, way);
                for (size_t i = 0; i < corners; ++i) {
                    // A square, or a flake with six sides.
                    const float a = corners == 4 ? (float(i) + 0.5f) * pi / 2 : float(i) * pi / 3, r = corners == 4 ? std::sqrt(0.5f) : 0.5f;
                    const V3 p = at + way[0] * (r * std::cos(a)) + way[2] * (r * std::sin(a));
                    *to++ = p.x, *to++ = p.y, *to++ = p.z;
                }
            }
        }
        if (flat || streaks) {
            const size_t pieces = flat ? trianglesOfFlat(grains.shape) : 1;
            auto *index = static_cast<quint32 *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, flat ? RTC_FORMAT_UINT3 : RTC_FORMAT_UINT,
                                                                         (flat ? 3 : 1) * sizeof(quint32), count * pieces));
            if (!index)
                return none();
            for (size_t i = 0; i < count; ++i)
                for (size_t k = 0; k < pieces; ++k) {
                    if (!flat) {
                        *index++ = quint32(2 * i);
                        continue;
                    }
                    const quint32 first = quint32(i * corners);
                    *index++ = first, *index++ = first + quint32(k) + 2, *index++ = first + quint32(k) + 1;
                }
        }
        rtcCommitGeometry(geometry);
        return geometry;
    }

    void addGrains(const SceneCopy::Body &object, qsizetype at) {
        const Grains &grains = *object.grains;
        Body body;
        body.grains = object.grains;
        body.row = object.row, body.from = at;
        m_moving = m_moving || grains.moves;
        if (grains.shape == Grains::Puffs) {
            if (!m_air) {
                m_air = std::make_unique<EmbreeScene>(m_embree.device);
                rtcSetSceneFlags(m_air->scene, RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS);
            }
            if (RTCGeometry geometry = pointsOf(grains)) {
                rtcAttachGeometryByID(m_air->scene, geometry, unsigned(m_puffs.size()));
                rtcReleaseGeometry(geometry);
                m_puffs.push_back(object.grains);
                std::vector<Puff> puffs;
                puffs.reserve(grains.all.size());
                for (const Grains::One &one : grains.all) {
                    // Through the middle it takes as much as its opacity says.
                    const float radius = one.size / 2;
                    puffs.push_back({from(one.place), from(one.speed), radius, -0.75f * std::log(1 - one.opacity) / (radius * radius * radius)});
                }
                m_puffPlaces.push_back(std::move(puffs));
            }
            return;
        }
        RTCGeometry geometry = nullptr;
        if (grains.shape == Grains::Copies) {
            const size_t like = size_t(likeOf(object));
            std::shared_ptr<Form> form = m_forms[like] ? m_forms[like] : formOf(object, nullptr, body);
            if (!form || (!form->tree && !plant(form, like)))
                return;
            geometry = rtcNewGeometry(m_embree.device, RTC_GEOMETRY_TYPE_INSTANCE_ARRAY);
            rtcSetGeometryInstancedScene(geometry, form->tree);
            const unsigned steps = grains.moves ? 2 : 1;
            rtcSetGeometryTimeStepCount(geometry, steps);
            for (unsigned step = 0; step < steps; ++step) {
                auto *to = static_cast<float *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_TRANSFORM, step, RTC_FORMAT_FLOAT3X4_COLUMN_MAJOR, 12 * sizeof(float), grains.all.size()));
                if (!to) {
                    rtcReleaseGeometry(geometry);
                    problem = "There wasn't enough memory for the scene's particles.";
                    return;
                }
                for (size_t i = 0; i < grains.all.size(); ++i) {
                    const MovedStance stance = copyAt(grains, i, steps == 1 ? 0.5f : float(step));
                    for (const V3 &column : {stance.way[0], stance.way[1], stance.way[2], stance.place})
                        *to++ = column.x, *to++ = column.y, *to++ = column.z;
                }
            }
            rtcCommitGeometry(geometry);
            body.copy = true;
            dress(object, *form, &body);
            body.emission = object.material.emission;
            letVary(object, like, true, &body);
            body.form = std::move(form);
        } else {
            if (!(geometry = pointsOf(grains)))
                return;
            body.metallic = object.material.metallic, body.roughness = object.material.roughness;
            body.transmission = grains.transmission * (1 - body.metallic);
            body.ior = 1.33f;
            // Too small to see light bend in, it goes straight through.
            body.thin = true;
            m_glass = m_glass || body.transmission > 0;
            if (grains.shape == Grains::Balls || grains.shape == Grains::Streaks)
                for (size_t i = 0; i < grains.all.size(); ++i) {
                    const Grains::One &one = grains.all[i];
                    const float bright = one.glow * luminance({one.rgb[0], one.rgb[1], one.rgb[2]}), half = one.size / 2;
                    if (!(bright > 0))
                        continue;
                    if (body.firstGlow < 0)
                        body.firstGlow = qsizetype(m_grainGlows.size());
                    // As often as it gives light, seen from the side.
                    m_grainPicker.add(bright * (pi * half * half + 2 * half * one.length));
                    m_grainGlows.push_back({unsigned(m_bodies.size()), unsigned(i)});
                }
        }
        rtcAttachGeometryByID(m_embree.scene, geometry, unsigned(m_bodies.size()));
        rtcReleaseGeometry(geometry);
        m_bodies.push_back(std::move(body));
        m_places.push_back({});
    }

    // Gives a body what its object is made of.
    void dress(const SceneCopy::Body &object, Form &form, Body *body) {
        const SceneTexture &texture = object.material.texture;
        const bool once = liesOnce(texture.fit);
        if (texture.isSet()) {
            // The colour under what is clear isn't seen, but for the rim round it.
            body->image = texture.isClear() && texture.opacity.isEmpty() && !texture.image.isEmpty() ? Map(sceneimage::spread(texture.image), true, once)
                                                                                                    : Map(texture.image, true, once);
            body->normal = Map(texture.normalMap(), false, once);
            body->rough = Map(texture.roughnessMap(), false, once);
            body->metal = Map(texture.metallic, false, once);
            body->glowing = Map(texture.emission, true, once);
            body->opacity = SurfaceOpacity(texture);
            m_clearParts = m_clearParts || body->opacity.isSet();
            m_softParts = m_softParts || (body->opacity.isSet() && texture.alpha == TextureAlpha::Soft);
        }
        body->color = linear(object.color);
        // A picture of what glows has its own colours.
        body->glow = (body->glowing.isSet() ? V3{1, 1, 1} : body->color) * object.material.emission;
        body->metallic = std::clamp(object.material.metallic, 0.0f, 1.0f);
        body->roughness = std::clamp(object.material.roughness, 0.0f, 1.0f);
        // Where a picture says what is metal, it is told at each place (see meet()).
        body->transmission = std::clamp(object.material.transmission, 0.0f, 1.0f) * (body->metal.isSet() ? 1 : 1 - body->metallic);
        body->ior = std::clamp(object.material.ior, SurfaceMaterial::minIor, SurfaceMaterial::maxIor);
        const MaterialLayers &layers = object.material.layers;
        body->layers.coat = std::clamp(layers.clearcoat, 0.0f, 1.0f);
        body->layers.coatRoughness = std::clamp(layers.clearcoatRoughness, 0.0f, 1.0f);
        body->layers.sheen = linear(layers.sheenColor) * std::clamp(layers.sheen, 0.0f, 1.0f);
        body->layers.sheenRoughness = std::clamp(layers.sheenRoughness, 0.0f, 1.0f);
        const float radius = layers.subsurfaceRadius;
        const bool wanders = layers.subsurface > 0 && radius > 0 && (body->metallic < 1 || body->metal.isSet()) && body->transmission < 1;
        if ((body->transmission > 0 || wanders) && form.open < 0)
            form.open = !closed(object.mesh);
        if (wanders && !form.open) {
            // A colour that goes no way at all would take forever to get
            // anywhere; a hundredth of the others' can't be told from it.
            const V3 far = linear(layers.subsurfaceColor) * radius;
            const float least = 0.01f * radius;
            body->layers.inner = std::clamp(layers.subsurface, 0.0f, 1.0f);
            body->layers.path = {std::max(far.x, least), std::max(far.y, least), std::max(far.z, least)};
        }
        if (body->transmission > 0) {
            body->thin = form.open;
            m_glass = true;
        }
    }

    // Gives a body what its material changes by itself. held is whether the form
    // has the mesh as it is in the object.
    void letVary(const SceneCopy::Body &object, size_t like, bool held, Body *body) {
        if (!object.material.vary.isSet())
            return;
        body->vary = object.material.vary.shared();
        body->rest = object.stance;
        body->ownEmission = object.material.emission;
        body->glow = body->vary->glows || object.material.emission > 0 ? V3{1, 1, 1} : V3{};
        // How much of the light it lets through is told at each place.
        body->transmission = std::clamp(object.material.transmission, 0.0f, 1.0f);
        if (held && !VaryCorners::needed(object.mesh, *body->vary))
            return;
        // Of two that are alike but for their size, edges reach as far on either.
        const QVector3D scale = body->vary->measures ? object.stance.scale : QVector3D(1, 1, 1);
        std::shared_ptr<const VaryCorners> &corners = m_corners[{like, body->vary.get(), {scale.x(), scale.y(), scale.z()}}];
        if (!corners) {
            Mesh triangles = triangulate(object.mesh, object.shading);
            if (object.part >= 0)
                triangles = trianglesOfPart(triangles, partOfFaces(object.mesh, object.partCount), object.part);
            corners = std::make_shared<const VaryCorners>(VaryCorners::of(object.mesh, triangles, object.shading, *body->vary, object.stance));
        }
        body->corners = corners;
    }
    std::map<std::tuple<size_t, const void *, std::array<float, 3>>, std::shared_ptr<const VaryCorners>> m_corners;

    // Gives a form that is held once a tree of its own.
    bool plant(const std::shared_ptr<Form> &form, size_t like) {
        RTCGeometry triangles = trianglesOf(*form);
        if (!triangles)
            return false;
        form->tree = rtcNewScene(m_embree.device);
        rtcAttachGeometry(form->tree, triangles);
        rtcReleaseGeometry(triangles);
        if (!commit(m_embree.device, form->tree, m_settings.stopped)) {
            stopped = true;
            return false;
        }
        m_forms[like] = form;
        return true;
    }

    // One letter's triangles, held once however many texts draw that letter.
    // The points stay in the letter's own space; the object's place is the
    // instance's. Two shadings of the same points are not the same form.
    std::shared_ptr<Form> glyphForm(const PolyMesh &glyph, Shading shading, const Body &body) {
        const GlyphFormKey key{glyph.vertices.constData(), int(shading)};
        if (const auto found = m_glyphs.constFind(key); found != m_glyphs.constEnd())
            return *found;
        SceneCopy::Body bare;
        bare.mesh = glyph;
        bare.shading = shading;
        std::shared_ptr<Form> form = formOf(bare, nullptr, body);
        if (!form)
            return nullptr;
        RTCGeometry triangles = trianglesOf(*form);
        if (!triangles)
            return nullptr;
        rtcSetGeometryUserData(triangles, const_cast<char *>(&glyphSentinel));
        form->tree = rtcNewScene(m_embree.device);
        if (!form->tree) {
            rtcReleaseGeometry(triangles);
            return nullptr;
        }
        rtcSetSceneFlags(form->tree, RTC_SCENE_FLAG_ROBUST | RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS);
        rtcAttachGeometry(form->tree, triangles);
        rtcReleaseGeometry(triangles);
        if (m_settings.stopped)
            rtcSetSceneProgressMonitorFunction(
                form->tree, [](void *asked, double) { return !(*static_cast<const Stopped *>(asked))(); }, const_cast<Stopped *>(&m_settings.stopped));
        rtcCommitScene(form->tree);
        rtcSetSceneProgressMonitorFunction(form->tree, nullptr, nullptr);
        if (rtcGetDeviceError(m_embree.device) == RTC_ERROR_CANCELLED || isStopped(m_settings.stopped)) {
            stopped = true;
            return nullptr;
        }
        m_glyphs.insert(key, form);
        return form;
    }

    // A long text as its letters, each run one array of copies of one shape.
    // The picture is the mesh's: a letter stands where its points were put, and
    // its normals are turned with the object as any other copy's are. Nothing
    // is attached until the body will be kept, or a run that failed would be
    // taken for the next object.
    void addLetters(const SceneCopy::Body &object, qsizetype at, const QVector<LetterRun> &runs) {
        const QMatrix4x4 &place = object.place;
        const QMatrix3x3 upright = place.normalMatrix();
        Body body;
        body.copy = true;
        for (int axis = 0; axis < 3; ++axis) {
            body.way[axis] = {place(0, axis), place(1, axis), place(2, axis)};
            body.upright[axis] = {upright(0, axis), upright(1, axis), upright(2, axis)};
        }
        struct Pending {
            RTCGeometry geometry = nullptr;
            std::shared_ptr<Form> form;
        };
        std::vector<Pending> pending;
        const auto drop = [&] {
            for (Pending &one : pending)
                if (one.geometry)
                    rtcReleaseGeometry(one.geometry);
            pending.clear();
        };
        std::shared_ptr<Form> first;
        for (const LetterRun &run : runs) {
            if (stopped) {
                drop();
                return;
            }
            if (run.places.isEmpty() || run.glyph.vertices.isEmpty())
                continue;
            std::shared_ptr<Form> form = glyphForm(run.glyph, object.shading, body);
            if (!form) {
                if (stopped || !problem.isEmpty()) {
                    drop();
                    return;
                }
                continue;
            }
            if (!first)
                first = form;
            RTCGeometry geometry = rtcNewGeometry(m_embree.device, RTC_GEOMETRY_TYPE_INSTANCE_ARRAY);
            if (!geometry) {
                drop();
                problem = "There wasn't enough memory for the scene's meshes.";
                return;
            }
            // The filter may see this run or the triangles inside it. Either
            // way the user pointer says it is a letter, not a body.
            rtcSetGeometryUserData(geometry, const_cast<char *>(&glyphSentinel));
            rtcSetGeometryInstancedScene(geometry, form->tree);
            rtcSetGeometryTimeStepCount(geometry, 1);
            auto *to = static_cast<float *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_TRANSFORM, 0, RTC_FORMAT_FLOAT3X4_COLUMN_MAJOR,
                                                                     12 * sizeof(float), size_t(run.places.size())));
            if (!to) {
                rtcReleaseGeometry(geometry);
                drop();
                problem = "There wasn't enough memory for the scene's meshes.";
                return;
            }
            for (const QVector3D &atLetter : run.places) {
                for (int axis = 0; axis < 3; ++axis) {
                    *to++ = place(0, axis);
                    *to++ = place(1, axis);
                    *to++ = place(2, axis);
                }
                const QVector3D moved = place.map(atLetter);
                *to++ = moved.x();
                *to++ = moved.y();
                *to++ = moved.z();
            }
            rtcCommitGeometry(geometry);
            pending.push_back({geometry, form});
        }
        if (!first || pending.empty()) {
            drop();
            return;
        }
        // The glyph's form is shared, and dress would mark it open or shut from
        // this whole text. The body takes that from the text; the form is put back.
        const int savedOpen = first->open;
        dress(object, *first, &body);
        if (body.transmission > 0)
            body.thin = !closed(object.mesh);
        first->open = savedOpen;
        body.form = first;
        body.row = object.row;
        body.from = at;
        const int index = int(m_bodies.size());
        for (Pending &one : pending) {
            const unsigned id = m_nextLetter++;
            rtcAttachGeometryByID(m_embree.scene, one.geometry, id);
            rtcReleaseGeometry(one.geometry);
            one.geometry = nullptr;
            m_letterBody.insert(id, index);
            m_letterForm.insert(id, one.form);
        }
        m_bodies.push_back(std::move(body));
        m_places.push_back(object.place);
    }

    void addBody(const SceneCopy::Body &object, qsizetype at) {
        // Whoever gives a bend by its number alone has asked Session::holdsBends().
        if (const int like = object.isSpent() ? likeOf(object) : -1; like >= 0 && !m_forms[size_t(like)]) {
            problem = "How something bends was let go of.";
            return;
        }
        if (object.strands) {
            addHair(object, at);
            return;
        }
        if (object.grains) {
            addGrains(object, at);
            return;
        }
        // What moves is held whole: each letter would need a place at every
        // time, and the shutter's blur is the object's, not the letters'.
        if (object.during.isEmpty() && !object.isBending() && object.material.emission <= 0 && !object.material.texture.isSet() && !object.material.vary.isSet())
            if (const QVector<LetterRun> runs = letterRuns(object.mesh); !runs.isEmpty()) {
                addLetters(object, at, runs);
                return;
            }
        const PolyMesh &mesh = object.mesh;
        const QMatrix4x4 &place = object.place;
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
        const size_t like = size_t(likeOf(object));
        const float size = std::abs(dot(cross(body.way[0], body.way[1]), body.way[2]));
        const float full = length(body.way[0]) * length(body.way[1]) * length(body.way[2]);
        // One that moves is held once whatever its size, as it is the place
        // that has steps then and not every corner.
        const bool moves = !object.during.isEmpty();
        // One whose material varies as well: that goes by the mesh as it is in the
        // object.
        const bool varies = object.material.vary.isSet();
        const bool once = moves || ((m_live || varies || (m_users[like] - 1) * mesh.vertices.size() >= manyCorners) && full > 0 && size > 1e-6f * full);
        std::shared_ptr<Form> form = once && m_forms[like] ? m_forms[like] : formOf(object, once ? nullptr : &place, body);
        if (!form)
            return;
        RTCGeometry geometry = nullptr;
        if (once) {
            if (!form->tree && !plant(form, like))
                return;
            geometry = instanceOf(*form, object, &body);
        } else if (!(geometry = trianglesOf(*form))) {
            return;
        }
        body.copy = once;
        body.row = object.row;
        body.from = at;
        dress(object, *form, &body);
        const bool bends = !form->bends.empty();
        m_moving = m_moving || bends;
        if (varies)
            letVary(object, like, once, &body);
        rtcAttachGeometryByID(m_embree.scene, geometry, unsigned(m_bodies.size()));
        rtcReleaseGeometry(geometry);
        if (largest(body.glow) > 0) {
            const auto point = [&](size_t corner) {
                const V3 p = form->points[form->indices[corner]];
                return once && !moves ? from(place.map(QVector3D(p.x, p.y, p.z))) : p;
            };
            const bool pictured = body.pictured = body.vary || (body.glowVaries() && !form->texcoords.empty());
            if (moves || bends)
                body.glowSteps = 1;
            if (pictured) {
                constexpr double mostCells = 8192;
                const double each = std::sqrt(mostCells / std::max<size_t>(1, form->indices.size() / 3));
                body.glowSteps = std::clamp(int(each), 1, 32);
                body.glowDensities.reserve(form->indices.size() / 3 * size_t(body.glowSteps * body.glowSteps));
            }
            for (size_t i = 0; i + 2 < form->indices.size(); i += 3) {
                const V3 a = point(i);
                GlowTriangle triangle{a, point(i + 1) - a, point(i + 2) - a, {}, int(m_bodies.size()), i};
                const V3 square = bends ? squareOf(body, place, *form, i, theFrame) : cross(triangle.ab, triangle.ac);
                const float area = length(square) / 2;
                if (area > 0)
                    triangle.normal = square * (0.5f / area);
                // One that grows on the way is picked by its size over all of
                // it, so that there is always some chance of it. What the
                // chance is per unit of its area is known for each time.
                float share = moves ? meanGrown(body, triangle.normal) : 1;
                if (bends) {
                    triangle.a = {}, triangle.ab = {1, 0, 0}, triangle.ac = {0, 1, 0};
                    share = 0;
                    for (int look = 0; look < 8 && area > 0; ++look)
                        share += length(squareOf(body, place, *form, i, (look + 0.5f) / 8)) / (16 * area);
                }
                if (pictured) {
                    if (!form->texcoords.empty()) {
                        triangle.at = form->texcoords[form->indices[i]];
                        triangle.along = form->texcoords[form->indices[i + 1]] - triangle.at;
                        triangle.up = form->texcoords[form->indices[i + 2]] - triangle.at;
                    }
                    triangle.own = unsigned(i / 3);
                    addGlowCells(triangle, *form, area, share, &body);
                } else {
                    if (area > 0)
                        addGlow(triangle, area, luminance(body.glow) * share);
                    if (moves || bends)
                        body.glowDensities.push_back(luminance(body.glow) * share);
                }
            }
        }
        // Embree has the points of one held where it is, and nothing else
        // asks for them.
        if (!once)
            std::vector<V3>().swap(form->points);
        body.form = std::move(form);
        m_bodies.push_back(std::move(body));
        m_places.push_back(object.place);
    }

    // How much larger than its mesh's a surface of one that moves is, on
    // average.
    static float meanGrown(const Body &body, V3 normal) {
        constexpr int looks = 8;
        float sum = 0;
        for (int i = 0; i < looks; ++i)
            sum += body.at((i + 0.5f) / looks).grown(normal);
        return sum / looks;
    }

    // The corners of a triangle of one that bends, where they are in the scene at
    // a time; and what stands square on it, twice as long as it is large.
    static void cornersOf(const Body &body, const QMatrix4x4 &place, const Form &form, size_t first, float time, V3 (&corners)[3]) {
        for (size_t i = 0; i < 3; ++i) {
            const V3 p = form.pointAt(form.indices[first + i], time);
            corners[i] = body.copy && !body.moves() ? from(place.map(QVector3D(p.x, p.y, p.z))) : p;
        }
        if (body.moves()) {
            const MovedStance now = body.at(time);
            for (V3 &corner : corners)
                corner = now.place + now.directed(corner);
        }
    }
    static V3 squareOf(const Body &body, const QMatrix4x4 &place, const Form &form, size_t first, float time) {
        V3 corners[3];
        cornersOf(body, place, form, first, time, corners);
        return cross(corners[1] - corners[0], corners[2] - corners[0]);
    }

    // The light picker takes one as often as it gives light.
    void addGlow(GlowTriangle triangle, float area, float brightness) {
        triangle.density = brightness;
        m_glows.push_back(triangle);
        m_glowPicker.add(area * brightness);
    }

    // The same for each cell of a triangle that glows with an image, by how
    // bright the image is there. A cell that is black where it is looked at
    // is never picked, and what light it has is found by chance.
    void addGlowCells(const GlowTriangle &whole, const Form &form, float area, float share, Body *body) {
        const int steps = body->glowSteps;
        const float step = 1.0f / steps;
        for (int row = 0; row < steps; ++row)
            for (int cell = 0; cell < 2 * (steps - row) - 1; ++cell) {
                const bool tip = cell % 2;
                const float u = (cell / 2 + (tip ? 1 : 0)) * step, v = (row + (tip ? 1 : 0)) * step, side = tip ? -step : step;
                GlowTriangle part = whole;
                part.a = whole.a + whole.ab * u + whole.ac * v, part.ab = whole.ab * side, part.ac = whole.ac * side;
                part.at = whole.at + whole.along * u + whole.up * v, part.along = whole.along * side, part.up = whole.up * side;
                part.u = u, part.v = v, part.side = side;
                constexpr int looks = 4;
                V3 sum;
                for (int i = 0; i < looks; ++i)
                    for (int j = 0; j < looks - i; ++j) {
                        const float along = (i + 1 / 3.0f) / looks, up = (j + 1 / 3.0f) / looks;
                        sum += glowIn(*body, form, part, along, up);
                    }
                const float brightness = area > 0 ? luminance(body->glow * sum) * (2.0f / (looks * (looks + 1))) * share : 0;
                body->glowDensities.push_back(brightness);
                if (brightness > 0)
                    addGlow(part, area * step * step, brightness);
            }
    }
    // What the body's glow is multiplied by, so far along the sides of a triangle
    // that gives light.
    V3 glowIn(const Body &body, const Form &form, const GlowTriangle &triangle, float along, float up) const {
        const QVector2D at = triangle.at + triangle.along * along + triangle.up * up;
        if (!body.vary)
            return body.glowShare(at);
        const bool pictured = !form.texcoords.empty();
        vary::Look look;
        look.emission = body.ownEmission;
        const V3 color = pictured && body.image.isSet() ? body.color * body.image.at(at.x(), at.y()) : body.color;
        look.color[0] = color.x, look.color[1] = color.y, look.color[2] = color.z;
        vary::run(body.vary->steps, inputsAt(body, form, triangle.own, triangle.u + triangle.side * along, triangle.v + triangle.side * up), &look);
        const V3 glow = pictured && body.glowing.isSet() ? body.glowing.at(at.x(), at.y()) : V3{look.color[0], look.color[1], look.color[2]};
        return glow * look.emission * (pictured && body.opacity.isSet() ? body.opacity.at(at) : 1.0f);
    }

    // What is known of a place on a body that varies.
    static vary::Inputs inputsAt(const Body &body, const Form &form, unsigned triangle, float u, float v) {
        if (body.corners)
            return varyInputs(*body.corners, triangle, u, v, body.rest);
        float corners[3][6];
        for (int k = 0; k < 3; ++k) {
            const quint32 index = form.indices[3 * size_t(triangle) + size_t(k)];
            const float *place = form.held + 3 * size_t(index);
            const V3 &normal = form.normals[index];
            corners[k][0] = place[0], corners[k][1] = place[1], corners[k][2] = place[2];
            corners[k][3] = normal.x, corners[k][4] = normal.y, corners[k][5] = normal.z;
        }
        return varyInputs(corners[0], corners[1], corners[2], 0, u, v, body.rest);
    }

    // What a material that varies makes of the hit, over its pictures.
    void varied(const Body &body, const Form &form, const Stance &stance, V3 glowing, float emission, Hit *hit) const {
        const vary::Inputs inputs = inputsAt(body, form, hit->triangle, hit->u, hit->v);
        vary::Look look;
        look.color[0] = hit->color.x, look.color[1] = hit->color.y, look.color[2] = hit->color.z;
        look.roughness = hit->roughness, look.metallic = hit->metallic, look.emission = emission;
        vary::run(body.vary->steps, inputs, &look);
        hit->color = {look.color[0], look.color[1], look.color[2]};
        hit->roughness = look.roughness, hit->metallic = look.metallic;
        hit->transmission = body.transmission * (1 - look.metallic);
        hit->glow = (body.glowing.isSet() ? glowing : hit->color) * look.emission;
        if (!body.vary->bumps)
            return;
        const quint32 *corner = &form.indices[3 * size_t(hit->triangle)];
        const auto point = [&](int k) { const float *p = form.held + 3 * size_t(corner[k]); return V3{p[0], p[1], p[2]}; };
        const V3 a = point(0), across = stance.directed(point(1) - a), along = stance.directed(point(2) - a);
        const auto vector = [](V3 v) { return QVector3D(v.x, v.y, v.z); };
        hit->normal = from(bumped(vector(hit->normal), vector(across), vector(along), look.height));
    }

    // Where a place in the picture is on the window a step ahead of the eye.
    float across(const Sight &eye, float x) const { return (2 * (float(m_part.x()) + x / m_settings.size.width() * float(m_part.width())) - 1) * eye.halfWidth; }
    float upwards(const Sight &eye, float y) const { return (1 - 2 * (float(m_part.y()) + y / m_settings.size.height() * float(m_part.height()))) * eye.halfHeight; }

    void aim(const Eye &camera) {
        m_part = camera.region;
        m_sight = sightOf(camera);
        m_sights.clear();
        for (const Eye &then : camera.during)
            m_sights.push_back(sightOf(then));
        m_moving = m_moving || !m_sights.empty();
        // Focused on what is in the middle at the frame, all the while.
        float focus = 0;
        const auto focused = [&](Sight *eye) {
            if (eye->lensRadius <= 0 || eye->focus > 0)
                return;
            if (focus <= 0) {
                const Hit middle = meet(m_sight.place, m_sight.ahead, theFrame, nullptr, -1, infinite, 0, 0.5f);
                focus = middle.body >= 0 ? std::max(float(minFocus), middle.distance) : 5;
            }
            eye->focus = focus;
        };
        focused(&m_sight);
        for (Sight &eye : m_sights)
            focused(&eye);
    }
    Sight sightOf(const Eye &camera) const {
        const QQuaternion turn = camera.rotation;
        Sight eye;
        eye.place = from(camera.position);
        eye.right = from(turn.rotatedVector({1, 0, 0}));
        eye.up = from(turn.rotatedVector({0, 1, 0}));
        eye.ahead = from(turn.rotatedVector({0, 0, -1}));
        eye.parallel = camera.parallelHeight > 0;
        eye.halfHeight = eye.parallel ? camera.parallelHeight / 2 : std::tan(camera.fieldOfView * pi / 360);
        eye.halfWidth = float(eye.halfHeight * m_settings.size.width() / m_settings.size.height() * m_part.height() / m_part.width());
        eye.lensRadius = camera.blur / 2;
        eye.focus = camera.focus;
        if (eye.parallel) {
            float nearest = std::numeric_limits<float>::infinity();
            for (RTCScene scene : {m_embree.scene, m_air ? m_air->scene : nullptr}) {
                if (!scene)
                    continue;
                RTCBounds bounds;
                rtcGetSceneBounds(scene, &bounds);
                for (int corner = 0; corner < 8; ++corner)
                    nearest = std::min(nearest, dot(V3{corner & 1 ? bounds.upper_x : bounds.lower_x, corner & 2 ? bounds.upper_y : bounds.lower_y,
                                                       corner & 4 ? bounds.upper_z : bounds.lower_z} - eye.place, eye.ahead));
            }
            // Nothing at all has no bounds to speak of.
            eye.clear = std::isfinite(nearest) && std::abs(nearest) < 1e9f ? std::max(0.0f, nearest * 0.999f - 0.01f) : 0;
        }
        return eye;
    }

    // Far enough off a surface not to meet it again, and no farther than the
    // numbers' own coarseness there asks for, so small scenes keep contact.
    static V3 lifted(V3 point, V3 flat, V3 way) {
        const float step = 2e-5f * std::max({std::abs(point.x), std::abs(point.y), std::abs(point.z)}) + 1e-7f;
        return point + flat * (dot(flat, way) >= 0 ? step : -step);
    }

    // Where a ray that leaves the surface this way starts.
    static V3 leaving(const Hit &hit, V3 way) {
        if (hit.adrift)
            return hit.start;
        if (hit.fibre > 0) {
            // Off the strand's far side, as it goes through it.
            const V3 across = way - hit.along * dot(way, hit.along);
            const float far = length(across);
            const V3 out = far > 1e-5f ? across * (1 / far) : hit.normal;
            return lifted(hit.start + out * (1.05f * hit.fibre), out, out);
        }
        return lifted(hit.start, hit.flat, hit.round ? hit.flat : way);
    }

    // Moves where light leaves from off the flat triangle and onto the round
    // surface its corners' normals describe (Hanika, "Hacking the Shadow
    // Terminator", Ray Tracing Gems II, 2021). Without it a coarse ball
    // shades itself triangle by triangle, in steps along the edge of its
    // shade. A flat face, or one that is hollow from this side, stays as it is.
    void raise(Hit *hit) const {
        const Body &shape = m_bodies[size_t(hit->body)];
        std::optional<MovedStance> moved;
        const Stance &body = stanceOf(shape, hit->time, hit->grain, &moved);
        const auto glyph = m_letterForm.constFind(hit->geom);
        const Form &form = glyph == m_letterForm.constEnd() ? *shape.form : **glyph;
        const quint32 *corner = &form.indices[3 * size_t(hit->triangle)];
        const float share[3] = {1 - hit->u - hit->v, hit->u, hit->v};
        V3 place[3], normal[3];
        for (int i = 0; i < 3; ++i) {
            place[i] = body.directed(form.pointAt(corner[i], hit->time) - form.pointAt(corner[0], hit->time));
            normal[i] = unit(body.turned(form.normalAt(corner[i], hit->time))) * (hit->inside ? -1.0f : 1.0f);
        }
        // Round where another corner lies under the surface as one has it.
        // It is asked of the whole triangle, so all of it is lit by one rule.
        bool round = false;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                const V3 edge = place[j] - place[i];
                round = round || dot(edge, normal[i]) < -1e-3f * length(edge);
            }
        if (!round)
            return;
        const V3 at = place[1] * share[1] + place[2] * share[2];
        V3 shift;
        for (int i = 0; i < 3; ++i)
            shift += normal[i] * (share[i] * std::max(0.0f, -dot(at - place[i], normal[i])));
        hit->round = true;
        const float far = length(shift);
        if (far <= 0 || dot(shift, hit->flat) <= 0)
            return;
        // Not through whatever touches the surface or lies close over it,
        // or light would come in from its far side.
        const V3 way = shift * (1 / far);
        const Hit over = meet(lifted(hit->point, hit->flat, way), way, hit->time, nullptr, -1, far);
        hit->start = hit->point + way * (over.body < 0 ? far : 0.5f * over.distance);
    }

    // How a body stands at a time: as itself, or as put in moved.
    static const Stance &stanceOf(const Body &body, float time, unsigned grain, std::optional<MovedStance> *moved) {
        if (body.grains && body.grains->shape == Grains::Copies)
            return moved->emplace(copyAt(*body.grains, grain, time));
        return body.moves() ? moved->emplace(body.at(time)) : static_cast<const Stance &>(body);
    }

    // What the ray meets first at that time, but for the triangle of past it went through,
    // or, within a body, where it comes to its surface, no farther than reach.
    Hit meet(V3 origin, V3 way, float time, const Hit *past = nullptr, int within = -1, float reach = infinite, unsigned withinGrain = 0,
             float least = Passing::byChance) const {
        RTCRayHit ray{};
        ray.ray.org_x = origin.x, ray.ray.org_y = origin.y, ray.ray.org_z = origin.z;
        ray.ray.dir_x = way.x, ray.ray.dir_y = way.y, ray.ray.dir_z = way.z;
        ray.ray.tnear = 0, ray.ray.tfar = reach, ray.ray.time = time, ray.ray.mask = unsigned(-1);
        ray.hit.geomID = RTC_INVALID_GEOMETRY_ID;
        ray.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
        if (past || within >= 0 || m_clearParts) {
            Passing passing;
            rtcInitRayQueryContext(&passing.context);
            passing.within = within >= 0;
            if (past || within >= 0) {
                passing.body = unsigned(past ? past->body : within), passing.triangle = past ? past->triangle : 0;
                passing.geom = past ? past->geom : RTC_INVALID_GEOMETRY_ID;
                passing.grain = past ? past->grain : withinGrain;
            }
            if (m_clearParts)
                passing.bodies = &m_bodies, passing.number = numberOf(origin, way, time), passing.least = least;
            passing.letters = &m_letterBody;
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
        hit.time = time;
        if (ray.hit.geomID == RTC_INVALID_GEOMETRY_ID)
            return hit;
        const unsigned raw = ray.hit.instID[0] == RTC_INVALID_GEOMETRY_ID ? ray.hit.geomID : ray.hit.instID[0];
        const auto letter = m_letterBody.constFind(raw);
        const unsigned number = letter == m_letterBody.constEnd() ? raw : unsigned(*letter);
        // A letter id that was not in the map is not a body. Reading it as one
        // would shade the wrong object, or step off the end.
        if (number >= m_bodies.size())
            return hit;
        const Body &body = m_bodies[number];
        if (body.grains && body.grains->shape == Grains::Copies)
            hit.grain = ray.hit.instPrimID[0];
        else if (letter != m_letterBody.constEnd())
            hit.grain = ray.hit.instPrimID[0];
        std::optional<MovedStance> moved;
        const Stance &stance = stanceOf(body, time, hit.grain, &moved);
        hit.body = int(number);
        hit.geom = raw;
        hit.triangle = ray.hit.primID;
        if (body.grains && body.grains->shape != Grains::Copies) {
            meetGrain(body, origin, ray, way, &hit);
            return hit;
        }
        const auto glyph = m_letterForm.constFind(raw);
        const Form &form = glyph == m_letterForm.constEnd() ? *body.form : **glyph;
        hit.distance = ray.ray.tfar;
        hit.point = hit.start = origin + way * ray.ray.tfar;
        if (form.fibre > 0) {
            meetFibre(body, stance, moved ? &*moved : nullptr, ray, way, &hit);
            return hit;
        }
        const quint32 *corner = &form.indices[3 * size_t(ray.hit.primID)];
        const float u = ray.hit.u, v = ray.hit.v, w = 1 - u - v;
        hit.u = u, hit.v = v;
        // A copy's is in its object's space.
        const V3 own{ray.hit.Ng_x, ray.hit.Ng_y, ray.hit.Ng_z};
        hit.flat = unit(stance.turned(own));
        if (moved)
            hit.grown = moved->grown(unit(own));
        if (!form.bends.empty() && largest(body.glow) > 0) {
            const QMatrix4x4 &place = m_places[number];
            const size_t first = 3 * size_t(ray.hit.primID);
            hit.grown = length(squareOf(body, place, form, first, time)) / std::max(1e-30f, length(squareOf(body, place, form, first, theFrame)));
        }
        if (dot(hit.flat, way) > 0)
            hit.flat = -hit.flat;
        hit.normal = unit(stance.turned(form.normalAt(corner[0], time)) * w + stance.turned(form.normalAt(corner[1], time)) * u + stance.turned(form.normalAt(corner[2], time)) * v);
        hit.smooth = hit.normal;
        // Seen from behind, a surface faces the ray all the same.
        const bool behind = dot(hit.normal, hit.flat) < 0;
        hit.color = body.color, hit.glow = body.glow;
        if (body.grains) {
            const Grains::One &one = body.grains->all[hit.grain];
            if (body.grains->tinted)
                hit.color = {one.rgb[0], one.rgb[1], one.rgb[2]};
            hit.glow = body.glowing.isSet() ? V3{1, 1, 1} * body.emission + hit.color * one.glow : hit.color * (body.emission + one.glow);
        }
        hit.metallic = body.metallic, hit.roughness = body.roughness;
        hit.transmission = body.transmission, hit.ior = body.ior;
        hit.inside = behind;
        V3 glowing{1, 1, 1};
        if (!form.texcoords.empty()) {
            const QVector2D at = form.texcoords[corner[0]] * w + form.texcoords[corner[1]] * u + form.texcoords[corner[2]] * v;
            if (body.image.isSet()) {
                const V3 image = body.image.at(at.x(), at.y());
                hit.color *= image;
                if (!body.glowing.isSet())
                    hit.glow *= image;
            }
            if (body.glowing.isSet())
                hit.glow *= glowing = body.glowing.at(at.x(), at.y());
            if (body.metal.isSet()) {
                hit.metallic *= body.metal.at(at.x(), at.y()).x;
                hit.transmission *= 1 - hit.metallic;
            }
            if (body.rough.isSet())
                hit.roughness *= body.rough.at(at.x(), at.y()).x;
            if (body.normal.isSet()) {
                const V3 bump = body.normal.at(at.x(), at.y()) * 2 - V3{1, 1, 1};
                const V3 t = stance.directed(form.tangentAt(corner[0], time) * w + form.tangentAt(corner[1], time) * u + form.tangentAt(corner[2], time) * v);
                const V3 b = stance.directed(form.binormalAt(corner[0], time) * w + form.binormalAt(corner[1], time) * u + form.binormalAt(corner[2], time) * v);
                if (dot(t, t) > 0 && dot(b, b) > 0)
                    hit.normal = unit(unit(t) * bump.x + unit(b) * bump.y + hit.normal * std::max(0.05f, bump.z));
            }
        }
        if (body.vary)
            varied(body, form, stance, glowing, body.ownEmission + (body.grains ? body.grains->all[hit.grain].glow : 0), &hit);
        if (behind)
            hit.normal = -hit.normal, hit.smooth = -hit.smooth;
        // A smoothed or bumped normal may lean away from the eye; it is eased
        // back until the surface can be seen at all.
        const auto eased = [&](V3 normal) {
            const float facing = -dot(normal, way);
            return facing < 0.01f ? unit(normal - way * (0.01f - facing)) : normal;
        };
        hit.normal = eased(hit.normal), hit.smooth = eased(hit.smooth);
        return hit;
    }

    // The particle a ray met, one that isn't a copy.
    void meetGrain(const Body &body, V3 origin, const RTCRayHit &ray, V3 way, Hit *hit) const {
        const Grains &grains = *body.grains;
        const bool flat = grains.shape == Grains::Flakes || grains.shape == Grains::Squares;
        hit->grain = flat ? ray.hit.primID / trianglesOfFlat(grains.shape) : ray.hit.primID;
        const Grains::One &one = grains.all[hit->grain];
        hit->distance = ray.ray.tfar;
        hit->point = hit->start = origin + way * ray.ray.tfar;
        hit->flat = unit({ray.hit.Ng_x, ray.hit.Ng_y, ray.hit.Ng_z});
        if (dot(hit->flat, way) > 0)
            hit->flat = -hit->flat;
        hit->normal = hit->smooth = hit->flat;
        if (const float facing = -dot(hit->normal, way); facing < 0.01f)
            hit->normal = hit->smooth = unit(hit->normal - way * (0.01f - facing));
        hit->color = {one.rgb[0], one.rgb[1], one.rgb[2]};
        hit->glow = hit->color * one.glow;
        hit->metallic = body.metallic, hit->roughness = body.roughness;
        hit->transmission = body.transmission, hit->ior = body.ior;
    }

    // The strand a ray met, and how it lies there.
    void meetFibre(const Body &body, const Stance &stance, const MovedStance *moved, const RTCRayHit &ray, V3 way, Hit *hit) const {
        const Form &form = *body.form;
        const int pieces = form.fibre - 3, strand = int(ray.hit.primID) / pieces, piece = int(ray.hit.primID) % pieces;
        const size_t before = 4 * (size_t(strand) * size_t(form.fibre) + size_t(piece));
        const float *p = form.held + before;
        float bent[16];
        if (!form.bends.empty()) {
            const Between now(hit->time, form.bends.size());
            const float *a = form.bends[now.step].held + before, *b = form.bends[now.step + 1].held + before;
            for (int i = 0; i < 16; ++i)
                bent[i] = a[i] + (b[i] - a[i]) * now.on;
            p = bent;
        }
        const float u = ray.hit.u, u2 = u * u, u3 = u2 * u;
        const float at[4] = {0.5f * (-u3 + 2 * u2 - u), 0.5f * (3 * u3 - 5 * u2 + 2), 0.5f * (-3 * u3 + 4 * u2 + u), 0.5f * (u3 - u2)};
        const float on[4] = {0.5f * (-3 * u2 + 4 * u - 1), 0.5f * (9 * u2 - 10 * u), 0.5f * (-9 * u2 + 8 * u + 1), 0.5f * (3 * u2 - 2 * u)};
        V3 middle, along;
        float half = 0;
        for (int i = 0; i < 4; ++i) {
            const V3 q{p[4 * i], p[4 * i + 1], p[4 * i + 2]};
            middle += q * at[i], along += q * on[i], half += p[4 * i + 3] * at[i];
        }
        if (moved) {
            middle = moved->directed(middle) + moved->place;
        } else if (body.copy) {
            const QMatrix4x4 &place = m_places[size_t(hit->body)];
            middle = from(place.map(QVector3D(middle.x, middle.y, middle.z)));
        }
        if (stance.copy)
            half *= std::cbrt(std::abs(dot(cross(stance.way[0], stance.way[1]), stance.way[2])));
        along = unit(stance.directed(along));
        // Across the strand and towards the eye. Looked at along its length,
        // any way across will do.
        V3 facing = -way + along * dot(along, way);
        facing = dot(facing, facing) > 1e-10f ? unit(facing) : Frame(along).t;
        const V3 off = hit->point - middle;
        hit->fibre = std::max(half, 1e-9f);
        hit->aside = std::clamp(dot(off, cross(facing, along)) / hit->fibre, -1.0f, 1.0f);
        hit->along = along;
        hit->start = hit->point - cross(facing, along) * dot(off, cross(facing, along));
        hit->flat = hit->normal = hit->smooth = facing;
        const float t = (float(piece) + u) / float(pieces), own = form.strands->shade(strand), shade = body.low + body.range * own;
        hit->color = (HairColors::isOther(own, body.otherShare) ? mix(body.other, body.otherTip, t) : mix(body.color, body.tip, t)) * shade;
        hit->color = {std::min(hit->color.x, 1.0f), std::min(hit->color.y, 1.0f), std::min(hit->color.z, 1.0f)};
        hit->roughness = body.roughness;
    }

    bool blocked(V3 origin, V3 way, float time, float distance) const {
        RTCRay ray{};
        ray.org_x = origin.x, ray.org_y = origin.y, ray.org_z = origin.z;
        ray.dir_x = way.x, ray.dir_y = way.y, ray.dir_z = way.z;
        ray.tnear = 0, ray.tfar = distance, ray.time = time, ray.mask = unsigned(-1);
        if (m_clearParts) {
            Passing passing;
            rtcInitRayQueryContext(&passing.context);
            passing.bodies = &m_bodies, passing.number = numberOf(origin, way, time), passing.letters = &m_letterBody;
            RTCOccludedArguments arguments;
            rtcInitOccludedArguments(&arguments);
            arguments.context = &passing.context;
            arguments.filter = skipPassed;
            arguments.flags = RTCRayQueryFlags(arguments.flags | RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER);
            rtcOccluded1(m_embree.scene, &ray, &arguments);
            return ray.tfar < 0;
        }
        rtcOccluded1(m_embree.scene, &ray);
        return ray.tfar < 0;
    }

    // Smoke is thickest in the middle of a puff and gone at its edge, by the
    // square of how far out a place is, so what a ray has gone through is
    // known without steps, and puffs that lie over each other add up.
    struct Stretch {
        const Grains::One *one;
        float from, half; // Where on the ray its middle is, and how far it reaches either way.
        float thick;      // How thick it is there, times what each length counts.
        float whole;      // The all of it.
        float behind;     // What of it lies behind where the ray begins.
        // How much lies behind so far along the ray.
        float before(float t) const {
            const float x = std::clamp(t - from, -half, half);
            return thick * (half * half * (x + half) - (x * x * x + half * half * half) / 3);
        }
        float at(float t) const { return std::max(0.0f, thick * (half * half - (t - from) * (t - from))); }
    };
    void puffsAlong(V3 origin, V3 way, float time, float distance, std::vector<Stretch> *stretches) const {
        thread_local std::vector<quint64> found;
        found.clear();
        stretches->clear();
        Gathering gathering;
        rtcInitRayQueryContext(&gathering.context);
        gathering.found = &found;
        RTCOccludedArguments arguments;
        rtcInitOccludedArguments(&arguments);
        arguments.context = &gathering.context;
        arguments.filter = gather;
        arguments.flags = RTCRayQueryFlags(arguments.flags | RTC_RAY_QUERY_FLAG_INVOKE_ARGUMENT_FILTER);
        // On past where it ends, or one that it ends in would not be met.
        RTCRay ray{};
        ray.org_x = origin.x, ray.org_y = origin.y, ray.org_z = origin.z;
        ray.dir_x = way.x, ray.dir_y = way.y, ray.dir_z = way.z;
        ray.tnear = 0, ray.tfar = infinite, ray.time = time, ray.mask = unsigned(-1);
        rtcOccluded1(m_air->scene, &ray, &arguments);
        // In the order of their numbers, whichever way Embree came by them.
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        for (size_t i = 0; i < found.size(); ++i) {
            constexpr size_t soon = 8;
            if (i + soon < found.size())
                __builtin_prefetch(&m_puffPlaces[size_t(found[i + soon] >> 32)][quint32(found[i + soon])]);
            const size_t which = size_t(found[i] >> 32), number = quint32(found[i]);
            const Puff &puff = m_puffPlaces[which][number];
            const V3 to = puff.place + puff.speed * ((m_puffs[which]->moves ? time : 0.5f) - 0.5f) - origin;
            const float from = dot(to, way), inside = puff.radius * puff.radius - (dot(to, to) - from * from);
            if (inside <= 0)
                continue;
            const float half = std::sqrt(inside);
            if (from + half <= 0 || from - half >= distance)
                continue;
            Stretch stretch{&m_puffs[which]->all[number], from, half, puff.thick, 0, 0};
            stretch.behind = stretch.before(0);
            stretch.whole = stretch.before(distance) - stretch.behind;
            stretches->push_back(stretch);
        }
    }
    float thinned(V3 origin, V3 way, float time, float distance) const {
        thread_local std::vector<Stretch> stretches;
        puffsAlong(origin, way, time, distance, &stretches);
        float sum = 0;
        for (const Stretch &one : stretches)
            sum += one.whole;
        return std::exp(-sum);
    }
    // How much of what comes along a ray the smoke before so far keeps, and its
    // colour there: each puff's by how much of it the ray goes through.
    float smokeBefore(V3 origin, V3 way, float time, float distance, V3 *color) const {
        thread_local std::vector<Stretch> stretches;
        puffsAlong(origin, way, time, distance, &stretches);
        float sum = 0;
        V3 all;
        for (const Stretch &one : stretches) {
            const V3 own{std::min(one.one->rgb[0], 1.0f), std::min(one.one->rgb[1], 1.0f), std::min(one.one->rgb[2], 1.0f)};
            all += own * one.whole, sum += one.whole;
        }
        *color = sum > 0 ? all * (1 / sum) : V3{};
        return -std::expm1(-sum);
    }
    // Where in smoke a ray going so far is first sent another way, by chance,
    // or an adrift hit that isn't. With a weight, every ray that goes through any
    // smoke is, and the weight is the share that would have been by chance: where
    // smoke is thin those are few, and its edge would be specks.
    bool drift(V3 origin, V3 way, float time, float distance, float chance, Hit *hit, float *weight = nullptr) const {
        thread_local std::vector<Stretch> stretches;
        puffsAlong(origin, way, time, distance, &stretches);
        float sum = 0, low = infinite, high = 0;
        for (const Stretch &one : stretches) {
            sum += one.whole;
            low = std::min(low, std::max(0.0f, one.from - one.half)), high = std::max(high, std::min(distance, one.from + one.half));
        }
        float wanted = -std::log(1 - std::min(chance, 0x1.fffffep-1f));
        if (weight && sum > 0) {
            *weight = -std::expm1(-sum);
            wanted = std::min(-std::log1p(-std::min(chance * *weight, 0x1.fffffep-1f)), std::nextafter(sum, 0.0f));
        }
        if (stretches.empty() || wanted >= sum)
            return false;
        const auto before = [&](float t) {
            float all = 0;
            for (const Stretch &one : stretches)
                all += one.before(t) - one.behind;
            return all;
        };
        for (int halved = 0; halved < 24; ++halved) {
            const float middle = (low + high) / 2;
            (before(middle) < wanted ? low : high) = middle;
        }
        const float t = (low + high) / 2;
        V3 color, glow;
        float all = 0;
        for (const Stretch &one : stretches) {
            const float share = one.at(t);
            const V3 own{one.one->rgb[0], one.one->rgb[1], one.one->rgb[2]};
            color += own * share, glow += own * (share * one.one->glow), all += share;
        }
        if (!(all > 0))
            return false;
        *hit = Hit();
        hit->time = time, hit->distance = t, hit->adrift = true;
        hit->point = hit->start = origin + way * t;
        hit->flat = hit->normal = hit->smooth = -way;
        hit->color = color * (1 / all), hit->glow = glow * (1 / all);
        return true;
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
    V3 clear(V3 origin, V3 way, float time, float distance, bool throughGlass) const {
        const V3 left = clearOfThings(origin, way, time, distance, throughGlass);
        return !m_air || largest(left) <= 0 ? left : left * thinned(origin, way, time, distance);
    }
    V3 clearOfThings(V3 origin, V3 way, float time, float distance, bool throughGlass) const {
        if (!m_glass || !throughGlass)
            return blocked(origin, way, time, distance) ? V3{} : V3{1, 1, 1};
        V3 left{1, 1, 1};
        Hit hit;
        for (int i = 0; i < 32; ++i) {
            const Hit past = hit;
            hit = meet(origin, way, time, i ? &past : nullptr);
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

    // The first thing this way that isn't glass.
    Hit throughGlass(V3 origin, V3 way, float time, V3 *carried) const {
        Hit hit;
        for (int i = 0; i < 16; ++i) {
            const Hit past = hit;
            hit = meet(origin, way, time, i ? &past : nullptr);
            if (hit.body < 0 || hit.transmission < 0.5f)
                break;
            *carried *= tint(hit);
            origin = hit.point;
        }
        return hit;
    }

    // Adds the light that comes along here from matte surfaces and from all
    // around: what the environment sent, and what lamps and glowing things did.
    void followMatte(V3 origin, V3 way, Sampler &sampler, double *around, double *bounced) const {
        V3 carried{1, 1, 1};
        for (int bounce = 0; bounce < 5; ++bounce) {
            const Hit hit = throughGlass(origin, way, theFrame, &carried);
            if (hit.body < 0) {
                *around += luminance(carried * m_around->table.at(way));
                return;
            }
            *bounced += luminance(carried * hit.glow);
            carried *= hit.color;
            const Frame frame(hit.normal);
            if (!m_lamps.empty()) {
                const size_t which = std::min(size_t(sampler.next().x * m_lamps.size()), m_lamps.size() - 1);
                *bounced += luminance(carried * lampLight(m_lamps[which], hit, frame, WayOut{}, {0, 0, 1}, true, sampler.next())) * double(m_lamps.size());
            }
            way = frame.out(onHemisphere(sampler.next()));
            if (!hit.opensTo(way))
                return;
            origin = leaving(hit, way);
        }
    }

    // Light straight from an area light, from one point of it by chance. It
    // is found by chance as well (see panelsAlong()), and the two share it.
    template <typename Kind>
    V3 panelLight(const Lamp &lamp, const Hit &hit, const Frame &frame, const Kind &surface, V3 v, bool throughGlass, Sampler::Pair u) const {
        float x = 2 * u.x - 1, y = 2 * u.y - 1;
        if (lamp.disc) {
            const float r = std::sqrt(u.x), a = 2 * pi * u.y;
            x = r * std::cos(a), y = r * std::sin(a);
        }
        const V3 target = lamp.place + lamp.across * x + lamp.upward * y - hit.start;
        const float d2 = dot(target, target), distance = std::sqrt(d2);
        if (distance <= 0)
            return {};
        const V3 way = target * (1 / distance);
        const float leaning = -dot(way, lamp.toward);
        if (leaning <= 1e-4f || !hit.opensTo(way))
            return {};
        float density = 0;
        const float chance = d2 / (leaning * lamp.area);
        const V3 sent = surface.value(v, frame.in(way), &density);
        const V3 result = sent * lamp.light * (trust(chance, density) / chance);
        if (largest(result) <= 0 || !lamp.shadow)
            return result;
        return result * clear(leaving(hit, way), way, hit.time, distance * 0.9999f, throughGlass);
    }

    // The area lights a path meets before it has gone so far. They are only
    // light, so it goes on through them; one with no shadow shines through
    // what is in front of it too, as direct() has it.
    V3 panelsAlong(V3 origin, V3 way, float time, float distance, float travelled, float density) const {
        V3 sum;
        std::optional<Lamp> moved;
        for (const Lamp &one : m_lamps) {
            const Lamp &lamp = lampAt(one, time, &moved);
            const float leaning = lamp.panel ? -dot(way, lamp.toward) : 0;
            if (leaning <= 1e-4f)
                continue;
            const float ahead = dot(origin - lamp.place, lamp.toward) / leaning;
            if (ahead <= 0 || (lamp.shadow && ahead >= distance))
                continue;
            const V3 at = origin + way * ahead - lamp.place;
            const float x = dot(at, lamp.across) / dot(lamp.across, lamp.across), y = dot(at, lamp.upward) / dot(lamp.upward, lamp.upward);
            if (lamp.disc ? x * x + y * y > 1 : std::max(std::abs(x), std::abs(y)) > 1)
                continue;
            const float far = travelled + ahead;
            sum += lamp.light * byChance(density, far * far / (leaning * lamp.area));
        }
        return sum;
    }

    // Light straight from one lamp.
    template <typename Kind>
    V3 lampLight(const Lamp &one, const Hit &hit, const Frame &frame, const Kind &surface, V3 v, bool throughGlass,
                 Sampler::Pair u) const {
        std::optional<Lamp> moved;
        const Lamp &lamp = lampAt(one, hit.time, &moved);
        if (lamp.panel)
            return panelLight(lamp, hit, frame, surface, v, throughGlass, u);
        V3 way;
        float distance = infinite, weight = 1;
        V3 light = lamp.light;
        if (lamp.sun) {
            const float cosine = 1 - u.x * (1 - sunCos), sine = std::sqrt(std::max(0.0f, 1 - cosine * cosine));
            way = Frame(lamp.toward).out({sine * std::cos(2 * pi * u.y), sine * std::sin(2 * pi * u.y), cosine});
        } else {
            const V3 middle = lamp.place - hit.start;
            const float d2 = dot(middle, middle);
            if (d2 <= 0)
                return {};
            const V3 straight = middle * (1 / std::sqrt(d2));
            const float r = m_lampRadius * std::sqrt(u.x), a = 2 * pi * u.y;
            const V3 target = lamp.place + Frame(straight).out({r * std::cos(a), r * std::sin(a), 0}) - hit.start;
            distance = length(target);
            way = target * (1 / distance);
            light = light * (1 / (1 + d2 / 10));
            if (lamp.spot)
                light = light * smooth(lamp.cosOuter, lamp.cosInner, -dot(straight, lamp.toward));
        }
        if (largest(light) <= 0 || !hit.opensTo(way))
            return {};
        float density = 0;
        const V3 sent = surface.value(v, frame.in(way), &density);
        // A mirror finds the sun by chance too; the two share it.
        if (lamp.sun)
            weight = trust(1 / sunSolidAngle, density);
        const V3 result = sent * light * (pi * weight);
        if (largest(result) <= 0 || !lamp.shadow)
            return result;
        return result * clear(leaving(hit, way), way, hit.time, distance * 0.9999f, throughGlass);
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
        if (!m_around->table.dark()) {
            const Sampler::Pair cell = sampler.next(), inside = sampler.next();
            const V3 way = m_around->table.pick(cell, inside);
            const float chance = m_around->table.density(way);
            float density = 0;
            if (chance > 0 && hit.opensTo(way)) {
                // Its own statement: the density must be known before it is weighed.
                const V3 sent = surface.value(v, frame.in(way), &density);
                const V3 light = sent * m_around->table.at(way) * (trust(chance, density) / chance);
                if (largest(light) > 0)
                    sum += light * clear(leaving(hit, way), way, hit.time, infinite, throughGlass);
            }
        }
        if (!m_glows.empty()) {
            const Sampler::Pair which = sampler.next(), at = sampler.next();
            const GlowTriangle &triangle = m_glows[size_t(m_glowPicker.pick(which.x))];
            const Body &body = m_bodies[size_t(triangle.body)];
            const float s = std::sqrt(at.x);
            V3 point = triangle.a + triangle.ab * (s * (1 - at.y)) + triangle.ac * (s * at.y), normal = triangle.normal;
            float density = triangle.density;
            if (!body.form->bends.empty()) {
                const QMatrix4x4 &place = m_places[size_t(triangle.body)];
                V3 corners[3];
                cornersOf(body, place, *body.form, triangle.first, hit.time, corners);
                const V3 square = cross(corners[1] - corners[0], corners[2] - corners[0]);
                density *= length(squareOf(body, place, *body.form, triangle.first, theFrame)) / std::max(1e-30f, length(square));
                point = corners[0] + (corners[1] - corners[0]) * point.x + (corners[2] - corners[0]) * point.y;
                normal = dot(square, square) > 0 ? unit(square) : V3{};
            } else if (body.moves()) {
                // Put where it is when the light gets here. The chance of the
                // triangle is the same at every time, and is spread over as
                // large a surface as it has then.
                const MovedStance now = body.at(hit.time);
                point = now.place + now.directed(point);
                density /= std::max(1e-20f, now.grown(normal));
                normal = now.turned(normal);
            }
            const V3 target = point - hit.start;
            const float d2 = dot(target, target), distance = std::sqrt(d2);
            if (distance > 0) {
                const V3 way = target * (1 / distance);
                const float leaning = std::abs(dot(way, normal));
                float sentOn = 0;
                if (leaning > 1e-4f && hit.opensTo(way)) {
                    const float chance = density * d2 / leaning;
                    const V3 sent = surface.value(v, frame.in(way), &sentOn);
                    V3 glow = body.glow;
                    if (body.pictured) {
                        glow *= glowIn(body, *body.form, triangle, s * (1 - at.y), s * at.y);
                    }
                    const V3 light = sent * glow * (trust(chance, sentOn) / chance);
                    if (largest(light) > 0)
                        sum += light * clear(leaving(hit, way), way, hit.time, distance * 0.9999f, throughGlass);
                }
            }
        }
        if (!m_grainGlows.empty()) {
            const Sampler::Pair which = sampler.next(), at = sampler.next();
            const int number = m_grainPicker.pick(which.x);
            const auto &[whose, grain] = m_grainGlows[size_t(number)];
            const Grains &grains = *m_bodies[whose].grains;
            const Grains::One &one = grains.all[grain];
            const SeenGlow seen(grains, one, hit.time, hit.start);
            if (seen.seen()) {
                float far = 0, chance = 0, sentOn = 0;
                const V3 way = seen.pick(at, &far, &chance);
                chance *= grainShare(number);
                if (far > 0 && chance > 0 && hit.opensTo(way)) {
                    const V3 sent = surface.value(v, frame.in(way), &sentOn);
                    const V3 light = sent * V3{one.rgb[0], one.rgb[1], one.rgb[2]} * (one.glow * trust(chance, sentOn) / chance);
                    if (largest(light) > 0)
                        sum += light * clear(leaving(hit, way), way, hit.time, far * 0.9999f, throughGlass);
                }
            }
        }
        return sum;
    }
    // The chance that the picker takes this one.
    float grainShare(int number) const {
        const std::vector<float> &until = m_grainPicker.cumulative;
        return (until[size_t(number)] - (number > 0 ? until[size_t(number) - 1] : 0)) / m_grainPicker.total;
    }
    // The chance per solid angle that direct() went this way from so far back,
    // to the glowing particle that was met.
    float grainPicked(const Hit &hit, V3 way, float far) const {
        const Body &body = m_bodies[size_t(hit.body)];
        if (body.firstGlow < 0)
            return 0;
        // All of a set glow or, dimmed to nothing, some don't.
        const auto first = m_grainGlows.begin() + body.firstGlow;
        const auto at = std::lower_bound(first, m_grainGlows.end(), std::pair<unsigned, unsigned>(unsigned(hit.body), hit.grain));
        if (at == m_grainGlows.end() || at->first != unsigned(hit.body) || at->second != hit.grain)
            return 0;
        const SeenGlow seen(*body.grains, body.grains->all[hit.grain], hit.time, hit.point - way * far);
        return seen.seen() ? seen.densityOf(way, far) * grainShare(int(at - m_grainGlows.begin())) : 0;
    }

    // How far light met by chance counts, when direct() could have found it
    // too: all of it where density is unfound, as only chance could.
    static constexpr float unfound = -1;
    static float byChance(float density, float other) { return density < 0 ? 1 : trust(density, other); }

    // Light that a path met by chance, once it left the scene.
    V3 beyond(V3 way, float time, float density) const {
        V3 sum = m_around->table.dark() ? V3{} : m_around->table.at(way) * byChance(density, m_around->table.density(way));
        // Bent through glass, a sun is so small it would only leave specks.
        if (density >= 0) {
            std::optional<Lamp> moved;
            for (const Lamp &lamp : m_lamps)
                if (lamp.sun && dot(way, lampAt(lamp, time, &moved).toward) >= sunCos)
                    sum += lamp.light * (pi / sunSolidAngle * trust(density, 1 / sunSolidAngle));
        }
        return sum;
    }

    // Light that goes in at a hit and is turned about inside until it comes
    // out, in the open air again at the hit this gives, facing outward (Chiang
    // and others, "Practical and Controllable Subsurface Scattering for
    // Production Path Tracing", 2016). What each colour carries is its own, as
    // red goes farther than blue in skin, while all three follow one path.
    // Only the body itself is met, not what is stuck in it.
    Hit wander(const Hit &in, const Layers &layers, Sampler &sampler, V3 *carried) const {
        const V3 on{goesOn(in.color.x), goesOn(in.color.y), goesOn(in.color.z)};
        V3 way = Frame(-in.flat).out(onHemisphere(sampler.next()));
        V3 origin = lifted(in.point, in.flat, way);
        V3 weight{1, 1, 1};
        const auto out = [&](Hit hit) {
            hit.flat = -hit.flat, hit.normal = -hit.normal, hit.smooth = -hit.smooth;
            hit.inside = !hit.inside;
            raise(&hit);
            *carried *= weight;
            return hit;
        };
        // Some paths in white wax would go on past this. Dropped, their light
        // would be missing, so they leave the way they are heading.
        constexpr int turns = 128;
        for (int turn = 0; turn < turns; ++turn) {
            // How far, for one of the colours, each as likely as it carries.
            const float all = weight.x + weight.y + weight.z;
            const V3 chance = weight * (1 / all);
            const Sampler::Pair u = sampler.next();
            const float path = u.x < chance.x ? layers.path.x : u.x < chance.x + chance.y ? layers.path.y : layers.path.z;
            const float far = -std::log(1 - u.y) * path;
            const Hit end = meet(origin, way, in.time, nullptr, in.body, far, in.grain);
            const bool leaves = end.body >= 0;
            const float gone = leaves ? end.distance : far;
            V3 share{std::exp(-gone / layers.path.x), std::exp(-gone / layers.path.y), std::exp(-gone / layers.path.z)};
            if (!leaves)
                share *= V3{1 / layers.path.x, 1 / layers.path.y, 1 / layers.path.z};
            const float density = dot(chance, share);
            if (!(density > 0))
                break;
            weight *= share * (1 / density);
            if (leaves)
                return out(end);
            weight *= on;
            const float most = largest(weight);
            if (most < 0.1f) {
                const float stay = most / 0.1f;
                if (sampler.next().x >= stay) {
                    *carried = {};
                    return in;
                }
                weight *= V3{1, 1, 1} * (1 / stay);
            }
            origin += way * far;
            const Sampler::Pair turned = sampler.next();
            const float up = 1 - 2 * turned.x, round = std::sqrt(std::max(0.0f, 1 - up * up)), a = 2 * pi * turned.y;
            way = {round * std::cos(a), round * std::sin(a), up};
        }
        if (const Hit end = meet(origin, way, in.time, nullptr, in.body, infinite, in.grain); end.body >= 0)
            return out(end);
        // It slipped out through a crack: it comes out where it went in.
        *carried *= weight;
        return in;
    }

    // A surface's colour as the denoiser is told of it.
    static V3 shownBy(const Hit &hit) {
        const V3 seen = hit.transmission > 0.5f ? V3{1, 1, 1} : hit.color + hit.glow;
        return {std::min(seen.x, 1.0f), std::min(seen.y, 1.0f), std::min(seen.z, 1.0f)};
    }
    // What the denoiser is told of where soft surfaces or smoke lie before others: each
    // by the share of it that is there. Were it told of the one a path happened
    // to meet, that would be as grainy as the light, and it would take the grain
    // for something in the picture and keep it. So is how solid the picture is.
    void tellOfSoft(V3 origin, V3 way, float time, Pixel *pixel) const {
        float left = 1;
        Hit hit;
        for (int layer = 0; layer < 16 && left > 0.01f; ++layer) {
            const Hit past = hit;
            hit = meet(origin, way, time, layer > 0 ? &past : nullptr, -1, infinite, 0, 0);
            if (m_air) {
                V3 color;
                const float share = left * smokeBefore(origin, way, time, hit.body < 0 ? infinite : hit.distance, &color);
                pixel->albedo += color * share, pixel->normal += way * -share;
                left -= share;
            }
            if (hit.body < 0) {
                pixel->alpha += m_backdropShown ? 1 : 1 - left;
                return;
            }
            const float share = left * thereAt(m_bodies[size_t(hit.body)], hit.triangle, hit.u, hit.v);
            pixel->albedo += shownBy(hit) * share, pixel->normal += hit.normal * share;
            left -= share;
            origin = hit.point;
        }
        pixel->alpha += 1;
    }

    // Whether a body is seen in one place and then in another while the shutter
    // is open.
    bool goesBy(const Body &body) const {
        return !m_sights.empty() || body.moves() || (body.form && !body.form->bends.empty()) || (body.grains && body.grains->moves);
    }

    // All of a path is at one time: light is quicker than any shutter.
    // One with a start begins at that surface, whatever lies before it.
    void follow(V3 origin, V3 way, float time, Sampler &sampler, Pixel *pixel, const Start *start = nullptr) const {
        const bool told = (m_softParts || m_air) && !start;
        if (told)
            tellOfSoft(origin, way, time, pixel);
        V3 sum, carried{1, 1, 1};
        float density = unfound;
        // The surface scattered from, for as long as the path only goes
        // straight on through glass, was this far back.
        float travelled = 0;
        // Glass ahead is gone straight through, as clear() has it for the
        // same surface, so the light found the two ways is the same light.
        bool throughGlass = false;
        // Nothing but glass so far: the eye still sees along this path.
        bool seeing = true, bent = false;
        Hit hit;
        bool passing = false;
        int scattered = 0;
        for (int step = 0; step < 64; ++step) {
            const Hit past = hit;
            hit = start && step == 0 ? start->hit : meet(origin, way, time, passing ? &past : nullptr);
            passing = false;
            const bool white = start && start->white && step == 0;
            if (white)
                hit.glow = {}, hit.transmission = 0;
            // Of smoke with nothing behind it all is known but the light in it, so
            // every path the eye sends there finds some of that.
            float weight = 1;
            if (m_air && !(start && step == 0))
                drift(origin, way, time, hit.body < 0 ? infinite : hit.distance, sampler.next().x, &hit, step == 0 && hit.body < 0 ? &weight : nullptr);
            // The eye's own sight of a light is kept within what a pixel can
            // show, so the edge of a lamp stays smooth; light found by a rare
            // path is kept from leaving a bright speck. What goes by while the
            // shutter is open is seen for a part of that alone, and keeps its
            // brightness for its streak to be as bright as so much light is.
            const auto add = [&](V3 light, bool seen, bool goes = false) {
                const V3 part = carried * light;
                const float limit = (seen ? goes ? 64.0f : 4.0f : 12.0f) * m_most, most = largest(part);
                if (std::isfinite(most))
                    sum += most > limit ? part * (limit / most) : part;
            };
            if (weight < 1) {
                if (m_backdropShown) {
                    add(from(m_around->sharp(m_around->table.own(way))) * (m_around->strength * (1 - weight)), true);
                    pixel->glow += 1;
                }
                carried = carried * weight;
            }
            // The eye doesn't see an area light itself, not through a window
            // either; what shines or bends shows it.
            if (m_panels && (!seeing || bent))
                add(panelsAlong(origin, way, time, hit.body < 0 && !hit.adrift ? infinite : hit.distance, travelled, density), false);
            if (hit.adrift) {
                // Smoke sends light on again and again before it is out.
                if (step == 0) {
                    pixel->own += hit.color * weight;
                    pixel->glow += largest(hit.glow) > 0 ? 1 : 0;
                }
                add(hit.glow, seeing);
                if (scattered >= 4 * m_settings.bounces)
                    break;
                carried *= hit.color;
                throughGlass = true;
                const Frame any(hit.normal);
                add(direct(hit, any, Adrift{}, {0, 0, 1}, scattered == 0, true, sampler), false);
                way = Adrift::sample(sampler.next());
                density = 1 / (4 * pi);
                ++scattered;
                seeing = false;
                travelled = 0;
                origin = hit.point;
                if (step == 0 && weight < 0.5f) {
                    // What it counts for so little is mostly the light it found
                    // here, so few need go on to find the rest.
                    const float stay = 2 * weight;
                    if (sampler.next().x >= stay)
                        break;
                    carried = carried * (1 / stay);
                }
                if (scattered > 2) {
                    const float stay = std::min(0.95f, largest(carried));
                    if (sampler.next().x >= stay)
                        break;
                    carried = carried * (1 / stay);
                }
                continue;
            }
            if (hit.body < 0) {
                if (step > 0) {
                    add(beyond(way, time, density), false);
                } else if (m_backdropShown) {
                    add(from(m_around->sharp(m_around->table.own(way))) * m_around->strength, true);
                    pixel->alpha += told ? 0 : 1;
                    pixel->glow += 1;
                }
                break;
            }
            const V3 back = -way;
            const bool glows = largest(hit.glow) > 0;
            if (step == 0) {
                if (!told)
                    pixel->alpha += 1, pixel->normal += hit.normal;
                pixel->own += hit.color;
                pixel->glow += glows ? 1 : 0;
                if (!told)
                    pixel->albedo += shownBy(hit);
            }
            if (glows) {
                const float leaning = std::max(1e-4f, std::abs(dot(hit.flat, way))), far = travelled + hit.distance;
                const Body &body = m_bodies[size_t(hit.body)];
                const float picked = body.grains ? 0 : body.glowDensityAt(hit.triangle, hit.u, hit.v) / hit.grown;
                const bool goes = seeing && goesBy(body);
                pixel->streaked = pixel->streaked || (goes && largest(carried * hit.glow) * m_gain > 1);
                add(hit.glow * byChance(density, body.grains ? grainPicked(hit, way, far) : picked * far * far / leaning), seeing, goes);
            }
            // Sparks and their like have no halo, here as there: only copies do.
            if (const Body &shines = m_bodies[size_t(hit.body)];
                seeing && (glows || largest(shines.glow) > 0) && (!shines.grains || shines.grains->shape == Grains::Copies)) {
                // Where a picture says what glows, only what is brighter than
                // a lit surface has a halo, as in glow.frag.
                const float over = std::clamp((largest(hit.glow) - 0.9f) / 0.6f, 0.0f, 1.0f);
                pixel->shining += carried * hit.glow * (shines.glowing.isSet() ? over * over * (3 - 2 * over) : 1);
                // An object that glows with its image is one where that is dark too.
                pixel->pictured += shines.image.isSet() && !shines.glowing.isSet() ? 1 : 0;
            }
            Frame frame(hit.normal);
            // A strand's goes along it, as pathfibres.h has it.
            if (hit.fibre > 0)
                frame.t = hit.along, frame.b = cross(frame.n, frame.t);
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
                        bent = true;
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
                // Light goes through strand after strand of pale hair, which
                // would be too dark if it were let go of as soon as that
                // between walls.
                if (scattered >= (hit.fibre > 0 ? 4 : 1) * m_settings.bounces)
                    break;
                if (hit.fibre <= 0 && m_bodies[size_t(hit.body)].form)
                    raise(&hit);
                // A mirror shows glass as it is; anything duller sees
                // straight through it.
                throughGlass = !(hit.metallic > 0.5f && hit.roughness < 0.25f);
                V3 next;
                const auto sentOn = [&](const auto &surface, float choice) {
                    const V3 l = surface.sample(v, choice, sampler.next());
                    const V3 sent = surface.value(v, l, &density);
                    next = frame.out(l);
                    if (density <= 0 || largest(sent) <= 0 || !hit.opensTo(next))
                        return false;
                    carried *= sent * (1 / density);
                    return true;
                };
                const Layers &layers = m_bodies[size_t(hit.body)].layers;
                if (white) {
                    // Every way alike, and all of it: what falls here, not
                    // what this surface would do with it.
                    throughGlass = true;
                    add(direct(hit, frame, WayOut{}, {0, 0, 1}, true, true, sampler), false);
                    const V3 l = onHemisphere(sampler.next());
                    next = frame.out(l);
                    density = l.z / pi;
                    if (density <= 0 || !hit.opensTo(next))
                        break;
                } else if (hit.fibre > 0) {
                    const Fibre fibre(hit.color, hit.roughness, hit.aside, v);
                    add(direct(hit, frame, fibre, v, scattered == 0, throughGlass, sampler), false);
                    if (!sentOn(fibre, sampler.next().x))
                        break;
                } else if (!layers.any()) {
                    const Surface surface(hit, v.z);
                    add(direct(hit, frame, surface, v, scattered == 0, throughGlass, sampler), false);
                    if (!sentOn(surface, sampler.next().x))
                        break;
                } else {
                    const Layered surface(hit, layers, frame, v);
                    add(direct(hit, frame, surface, v, scattered == 0, throughGlass, sampler), false);
                    const float choice = sampler.next().x;
                    if (choice < surface.innerPick) {
                        carried = carried * (surface.inner / surface.innerPick);
                        hit = wander(hit, layers, sampler, &carried);
                        if (largest(carried) <= 0)
                            break;
                        throughGlass = true;
                        const Frame outward(hit.normal);
                        add(direct(hit, outward, WayOut{}, {0, 0, 1}, scattered == 0, true, sampler), false);
                        const V3 l = onHemisphere(sampler.next());
                        next = outward.out(l);
                        density = l.z / pi;
                        if (density <= 0 || !hit.opensTo(next))
                            break;
                    } else if (!sentOn(surface, choice)) {
                        break;
                    }
                }
                ++scattered;
                seeing = false;
                travelled = 0;
                origin = leaving(hit, next);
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
        const double l = std::min(1.0f, luminance(sum) * m_gain);
        pixel->squares += l * l;
    }

public:
    V3 background() const { return m_background; }
    bool hasSheen() const {
        return std::any_of(m_bodies.cbegin(), m_bodies.cend(), [](const Body &body) { return largest(body.layers.sheen) > 0; });
    }

private:
    Settings m_settings;
    std::shared_ptr<RTCDeviceTy> m_device;
    EmbreeScene m_embree;
    bool m_live = false;
    SceneCopy *m_spent = nullptr;
    std::unique_ptr<EmbreeScene> m_air; // Puffs of smoke, or none.
    std::vector<std::shared_ptr<const Grains>> m_puffs;
    std::vector<std::vector<Puff>> m_puffPlaces; // Of the same.
    // The balls and streaks that give light: which body, and which of it.
    std::vector<std::pair<unsigned, unsigned>> m_grainGlows;
    Picker m_grainPicker;
    std::vector<Body> m_bodies;
    LikeBodies m_like;
    std::vector<int> m_users;
    std::vector<std::shared_ptr<Form>> m_forms;
    std::vector<QMatrix4x4> m_places; // Each body's, for the strands of copies.
    // A long text's letters, one array of copies per shape. The id Embree gives
    // the array says which object, and which letter's points the hit is in.
    QHash<unsigned, int> m_letterBody;
    QHash<unsigned, std::shared_ptr<Form>> m_letterForm;
    QHash<GlyphFormKey, std::shared_ptr<Form>> m_glyphs;
    unsigned m_nextLetter = 0;
    qint64 m_segments = 0;            // Of strands, in all.
    std::vector<Lamp> m_lamps;
    std::vector<Lamp::Step> m_lampSteps;
    std::vector<GlowTriangle> m_glows;
    Picker m_glowPicker;
    std::shared_ptr<const Around> m_around;
    bool m_visible = false, m_backdropShown = false;
    V3 m_background;
    bool m_glass = false;
    bool m_clearParts = false, m_softParts = false; // Whether a texture leaves some of a surface out.
    float m_lampRadius = 0.05f;
    bool m_panels = false; // Whether there are area lights.
    // What the picture's exposure multiplies light by, and how much brighter
    // or darker than usual the light is that it can show.
    float m_gain = 1, m_most = 1;
    bool m_moving = false; // Whether anything moves while the shutter is open.
    Sight m_sight;
    std::vector<Sight> m_sights; // At evenly spread times, where the eye moves.
    QRectF m_part{0, 0, 1, 1}; // Of the whole picture, what is drawn.
};

// Light as the picture shows it: as it is up to 0.6, and above that eased
// toward white, so a bright spot keeps its shape rather than clipping.
float shown(float light) {
    constexpr float knee = 0.6f;
    return light <= knee ? std::max(0.0f, light) : knee + (1 - knee) * (1 - std::exp((knee - light) / (1 - knee)));
}

// And back, for what isn't quite white.
float unshown(float seen) {
    constexpr float knee = 0.6f;
    return seen <= knee ? seen : knee - (1 - knee) * std::log(1 - (std::min(seen, 0.999f) - knee) / (1 - knee));
}

// Does work(y) for every row, on so many threads.
template <typename Work>
void inRows(int rows, int threads, const Work &work) {
    std::atomic<int> row{0};
    std::vector<std::thread> workers;
    for (int t = 0; t < threads; ++t)
        workers.emplace_back([&] {
            for (int y; (y = row++) < rows;)
                work(y);
        });
    for (std::thread &worker : workers)
        worker.join();
}

// The paths of a picture so far.
class Canvas {
public:
    Canvas() = default;
    explicit Canvas(const QSize &size) : m_size(size), m_pixels(size_t(size.width()) * size_t(size.height())) {}
    const std::vector<Pixel> &pixels() const { return m_pixels; }
    int done() const { return m_done; }

    // Adds a pass of so many paths a pixel, in short runs of pixels. A thread
    // that has begun a run ends it, so a stop comes after one at most, and
    // the runs after the last begun are all there is left to do: the next
    // call does those, whatever number it asks for. False when stopped.
    bool add(const Tracer &tracer, int paths, int threads, const Stopped &stopped) {
        if (m_next == 0)
            m_pass = paths;
        const size_t run = size_t(std::max(1, runPaths / m_pass)), runs = (m_pixels.size() + run - 1) / run;
        std::atomic<size_t> next{m_next};
        std::vector<std::thread> workers;
        for (int t = 0; t < threads; ++t)
            workers.emplace_back([&] {
                while (!isStopped(stopped)) {
                    const size_t mine = next++;
                    if (mine >= runs)
                        return;
                    for (size_t i = mine * run; i < std::min(m_pixels.size(), (mine + 1) * run); ++i)
                        for (int s = m_done; s < m_done + m_pass; ++s)
                            tracer.trace(int(i % size_t(m_size.width())), int(i / size_t(m_size.width())), s, &m_pixels[i]);
                }
            });
        for (std::thread &worker : workers)
            worker.join();
        m_next = next;
        if (m_next < runs)
            return false;
        m_next = 0;
        m_done += m_pass;
        return true;
    }

private:
    // As many as take well under a millisecond, but in the heaviest scenes.
    static constexpr int runPaths = 64;
    QSize m_size;
    std::vector<Pixel> m_pixels;
    int m_done = 0, m_pass = 0;
    size_t m_next = 0; // The first run of the pass that isn't done.
};

// The light a canvas has, for each pixel, and what the cleaner goes by.
struct Light {
    std::vector<V3> light, albedo, normal;
    double noise = 0; // As Result has it.
    // How much of each pixel is covered, where the halo covers more of it than
    // what is there does; else empty.
    std::vector<float> cover;
    Light(const Canvas &canvas, const PictureView &view) {
        const float gain = float(std::exp2(view.exposure));
        const std::vector<Pixel> &pixels = canvas.pixels();
        const int done = canvas.done();
        light.resize(pixels.size()), albedo.resize(pixels.size()), normal.resize(pixels.size());
        qint64 counted = 0;
        const float share = 1.0f / done;
        for (size_t i = 0; i < pixels.size(); ++i) {
            const Pixel &pixel = pixels[i];
            light[i] = pixel.light * share, albedo[i] = pixel.albedo * share, normal[i] = pixel.normal * share;
            if (pixel.alpha > 0 && done > 1) {
                const double mean = std::min(1.0f, luminance(light[i]) * gain);
                noise += std::sqrt(std::max(0.0, pixel.squares / done - mean * mean) / (done - 1));
                ++counted;
            }
        }
        noise = counted ? noise / counted : 0;
    }
    // Lays the halo of what glows over it.
    void addHalo(const Canvas &canvas, const QSize &size, double times) {
        const std::vector<Pixel> &pixels = canvas.pixels();
        const float share = 1.0f / canvas.done();
        std::vector<QVector4D> shining(pixels.size());
        for (size_t i = 0; i < pixels.size(); ++i)
            shining[i] = QVector4D(pixels[i].shining.x, pixels[i].shining.y, pixels[i].shining.z, pixels[i].pictured) * share;
        const std::vector<QVector4D> halo = Halo::of(size, shining, times);
        if (halo.empty())
            return;
        cover.resize(pixels.size());
        for (size_t i = 0; i < pixels.size(); ++i) {
            float over[3] = {light[i].x, light[i].y, light[i].z};
            cover[i] = std::min(1.0f, pixels[i].alpha * share);
            Halo::lay(halo[i], over, &cover[i]);
            light[i] = {over[0], over[1], over[2]};
        }
    }
};

// The light by the scene's view (see pictureview.h). Without the filmic curve
// it is eased as above.
class Shown {
public:
    explicit Shown(const PictureView &view) : m_filmic(view.filmic), m_changes(view.exposure != 0 || view.whiteBalance != PictureView::neutral) {
        const QMatrix3x3 balance = view.balance();
        for (int i = 0; i < 3; ++i)
            m_rows[i] = {balance(i, 0), balance(i, 1), balance(i, 2)};
    }
    V3 operator()(V3 light) const {
        if (m_changes)
            light = {dot(m_rows[0], light), dot(m_rows[1], light), dot(m_rows[2], light)};
        return m_filmic ? from(PictureView::filmicOf({light.x, light.y, light.z})) : V3{shown(light.x), shown(light.y), shown(light.z)};
    }

private:
    bool m_filmic, m_changes;
    V3 m_rows[3];
};

// The exposure that suits the light, but for what glows and the background.
double exposureFor(const Canvas &canvas, const Light &light, const PictureView &view) {
    QVector<QVector3D> seen;
    const size_t step = std::max<size_t>(1, canvas.pixels().size() / 20000);
    for (size_t i = 0; i < canvas.pixels().size(); i += step) {
        const Pixel &pixel = canvas.pixels()[i];
        const float alpha = pixel.alpha / canvas.done();
        if (alpha > 0.5f && pixel.glow <= 0)
            seen << QVector3D(light.light[i].x, light.light[i].y, light.light[i].z) / alpha;
    }
    return bestExposure(seen, view);
}

// The light as a picture, and where plain is given, that with what glows and
// the visible environment replaced by the background.
QImage develop(const Canvas &canvas, const Light &light, const Settings &settings, int threads, QImage *plain) {
    const int w = settings.size.width(), h = settings.size.height();
    const float share = 1.0f / canvas.done();
    const V3 background = linear(settings.background);
    const float gain = float(std::exp2(settings.view.exposure));
    const Shown show(settings.view);
    // The light that shows as the background.
    V3 lit = background;
    if (!settings.view.filmic)
        lit = {unshown(lit.x), unshown(lit.y), unshown(lit.z)};
    lit = from(settings.view.lightOf({lit.x, lit.y, lit.z}));
    QImage image(w, h, QImage::Format_RGBA8888);
    if (plain)
        *plain = QImage(w, h, QImage::Format_RGBA8888);
    // Taken here, as asking for a line to write isn't for several threads.
    uchar *const outs = image.bits(), *const bares = plain ? plain->bits() : nullptr;
    const qsizetype line = image.bytesPerLine();
    const QColor back = settings.background;
    const auto byte = [](float c) { return uchar(std::clamp(c, 0.0f, 1.0f) * 255 + 0.5f); };
    const uchar clear[4] = {uchar(back.red()), uchar(back.green()), uchar(back.blue()), uchar(settings.transparent ? 0 : 255)};
    inRows(h, threads, [&](int y) {
        uchar *out = outs + y * line, *bare = bares ? bares + y * line : nullptr;
        for (int x = 0; x < w; ++x, out += 4) {
            const size_t i = size_t(y) * size_t(w) + size_t(x);
            const Pixel &pixel = canvas.pixels()[i];
            const float alpha = light.cover.empty() ? std::min(1.0f, pixel.alpha * share) : light.cover[i];
            if (alpha <= 0) {
                std::copy(clear, clear + 4, out);
            } else {
                V3 seen;
                float covered = alpha;
                if (!pixel.streaked) {
                    seen = show(light.light[i] * (1 / alpha));
                    if (!settings.transparent)
                        seen = mix(background, seen, alpha);
                } else if (!settings.transparent) {
                    // What is brighter than white and was here for a part of the
                    // time adds its light to what is behind it, as in a plain
                    // render, rather than cover it as white paint would.
                    seen = show(light.light[i] + lit * (1 - alpha));
                } else {
                    covered = std::clamp(largest(light.light[i]) * gain, alpha, 1.0f);
                    seen = show(light.light[i] * (1 / covered));
                }
                // A soft gradient has too few of these levels to go through
                // without steps, so each pixel is rounded up as often as it is
                // near the next. A colour that is a level stays that.
                const quint32 speck = hashed(quint32(x), quint32(y) + 0x7f4a7c15u);
                const auto dithered = [&](float c, int channel) {
                    const float up = float(hashed(speck, quint32(channel)) >> 8) * 0x1p-24f;
                    return byte(toSrgb(c) + (up - 0.5f) * 0.98f / 255);
                };
                out[0] = dithered(seen.x, 0), out[1] = dithered(seen.y, 1), out[2] = dithered(seen.z, 2);
                out[3] = settings.transparent ? byte(covered) : 255;
            }
            if (bare) {
                if (pixel.glow > 0)
                    std::copy(clear, clear + 4, bare + 4 * x);
                else
                    std::copy(out, out + 4, bare + 4 * x);
            }
        }
    });
    return image;
}

int threadsFor(const Settings &settings) {
    return settings.threads > 0 ? settings.threads : int(std::max(1u, std::thread::hardware_concurrency()));
}

} // namespace

bool available() { return true; }
bool canDenoise() { return Cleaner::available(); }

Result render(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment,
              const Settings &settings, const std::function<bool(int, int)> &progress) {
    return render(SceneCopy::of(shown, environment), Eye::of(camera, shown), settings, progress);
}

RoomLight roomLight(const SceneCopy &scene, const Eye &eye, double aspect) {
    Settings settings;
    settings.size = QSize(std::max(1, int(1000 * aspect)), 1000);
    Tracer tracer(scene, settings);
    if (!tracer.problem.isEmpty() || tracer.stopped)
        return {};
    tracer.look(eye, settings.size, settings.background, false, settings.view);
    return tracer.roomLight();
}

Result render(const SceneCopy &scene, const Eye &eye, const Settings &settings, const std::function<bool(int, int)> &progress) {
    Result result;
    QElapsedTimer timer;
    timer.start();
    const int w = settings.size.width(), h = settings.size.height();
    if (w <= 0 || h <= 0 || settings.samples <= 0) {
        result.problem = "A traced render needs a size and at least one sample.";
        return result;
    }
    Tracer tracer(scene, settings);
    if (!tracer.problem.isEmpty() || tracer.stopped) {
        result.problem = tracer.problem;
        return result;
    }
    tracer.look(eye, settings.size, settings.background, settings.transparent, settings.view);
    albedoTable(); // Made before the threads all want it.
    if (tracer.hasSheen())
        sheenTable();
    const int threads = threadsFor(settings);
    Canvas canvas(settings.size);
    while (canvas.done() < settings.samples) {
        const int done = canvas.done();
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
        if (!canvas.add(tracer, pass, threads, settings.stopped))
            return result;
    }

    Light light(canvas, settings.view);
    result.noise = light.noise;
    if (settings.denoise)
        result.denoised = Cleaner().clean(light.light, light.albedo, light.normal, settings.size, false, settings.stopped);

    if (settings.passes) {
        RenderPasses &passes = result.passes;
        passes.size = settings.size;
        tracer.nameAll(scene, &passes);
        const float share = 1.0f / canvas.done();
        const qsizetype all = qsizetype(canvas.pixels().size());
        passes.light.resize(all * 4), passes.albedo.resize(all * 3), passes.normal.resize(all * 3), passes.position.resize(all * 3);
        passes.depth.fill(RenderPasses::nothing, all);
        passes.object.resize(all), passes.material.resize(all);
        const auto set = [](QVector<float> &values, qsizetype at, V3 value) {
            values[at] = value.x, values[at + 1] = value.y, values[at + 2] = value.z;
        };
        for (qsizetype i = 0; i < all; ++i) {
            const Pixel &pixel = canvas.pixels()[size_t(i)];
            set(passes.light, i * 4, light.light[size_t(i)]);
            passes.light[i * 4 + 3] = std::min(1.0f, pixel.alpha * share);
            set(passes.albedo, i * 3, pixel.own * share);
            set(passes.normal, i * 3, pixel.normal * share);
        }
        inRows(h, threads, [&](int y) {
            for (int x = 0; x < w; ++x)
                tracer.name(x, y, &passes);
        });
        passes.count();
    }

    result.bestExposure = exposureFor(canvas, light, settings.view);
    Settings developed = settings;
    if (settings.autoExposure)
        developed.view.exposure = result.bestExposure;
    result.exposure = developed.view.exposure;
    if (settings.halo)
        light.addHalo(canvas, settings.size, settings.haloTimes);
    result.image = develop(canvas, light, developed, threads, &result.withoutGlow);
    result.samples = canvas.done();
    result.seconds = timer.elapsed() / 1000.0;
    return result;
}

struct Session::Inside {
    explicit Inside(int threads) : cleaner(threads) {
        settings.threads = threads;
        kept.device = newDevice(("threads=" + std::to_string(threads)).c_str());
    }
    Settings settings;
    Kept kept;
    std::unique_ptr<Tracer> tracer;
    Canvas canvas;
    Cleaner cleaner;
    QString problem;
    // With spent, the same scene, see Tracer.
    bool set(const SceneCopy &scene, SceneCopy *spent, const Stopped &stopped);
};

namespace {
void giveBack() {
#ifdef __GLIBC__
    malloc_trim(0);
#endif
}
} // namespace

Session::Session(int threads) : m(std::make_unique<Inside>(threads)) {}
Session::~Session() = default;

bool Session::setScene(const SceneCopy &scene, const Stopped &stopped) { return m->set(scene, nullptr, stopped); }

bool Session::takeScene(SceneCopy *scene, const Stopped &stopped) {
    const bool points = std::any_of(scene->bodies.cbegin(), scene->bodies.cend(), [](const SceneCopy::Body &body) { return !body.bends.isEmpty() || !body.sways.isEmpty(); });
    if (!points)
        return m->set(*scene, nullptr, stopped);
    // The trees of what bends take far more than anything else while they are made.
    // So what only making a picture needs goes first, and what was freed in small
    // parts is given back: the C library would hold on to it.
    m->tracer.reset();
    m->canvas = Canvas();
    m->cleaner.rest();
    giveBack();
    scene->bodies.detach(); // Or to change a body would move them all.
    const bool set = m->set(*scene, scene, stopped);
    giveBack();
    return set;
}

bool Session::holdsBends(const SceneCopy &scene) const {
    return std::all_of(scene.bodies.cbegin(), scene.bodies.cend(), [&](const SceneCopy::Body &body) {
        if (!body.isSpent())
            return true;
        const int like = m->kept.like.find(body);
        return like >= 0 && m->kept.forms[size_t(like)] && m->kept.forms[size_t(like)]->tree;
    });
}

bool Session::Inside::set(const SceneCopy &scene, SceneCopy *spent, const Stopped &stopped) {
    // The one before goes first, so that only what both need is held twice.
    tracer.reset();
    problem.clear();
    settings.stopped = stopped;
    auto next = std::make_unique<Tracer>(scene, settings, &kept, spent);
    settings.stopped = {};
    problem = next->problem;
    if (next->stopped || !problem.isEmpty())
        return false;
    albedoTable();
    if (next->hasSheen())
        sheenTable();
    tracer = std::move(next);
    return true;
}

void Session::look(const Eye &eye, const QSize &size, const QColor &background, const PictureView &view, bool halo, double haloTimes) {
    m->settings.view = view, m->settings.halo = halo, m->settings.haloTimes = haloTimes;
    m->settings.size = size, m->settings.background = background, m->settings.transparent = background.alpha() < 255;
    m->tracer->look(eye, size, background, m->settings.transparent, view);
    m->canvas = Canvas(size);
}

bool Session::add(int paths, const Stopped &stopped) { return m->canvas.add(*m->tracer, paths, m->settings.threads, stopped); }
int Session::samples() const { return m->canvas.done(); }

QImage Session::picture(bool quick, const Stopped &stopped) const {
    Light light(m->canvas, m->settings.view);
    m->cleaner.clean(light.light, light.albedo, light.normal, m->settings.size, quick, stopped);
    if (isStopped(stopped))
        return {};
    if (m->settings.halo)
        light.addHalo(m->canvas, m->settings.size, m->settings.haloTimes);
    return develop(m->canvas, light, m->settings, m->settings.threads, nullptr).convertToFormat(QImage::Format_RGBA8888_Premultiplied);
}

void Session::rest() { m->cleaner.rest(); }
QString Session::problem() const { return m->problem; }

struct Baker::Inside {
    std::unique_ptr<Tracer> surfaces, around;
    // The number each body of the surfaces has in either.
    std::vector<int> here, there;
};

Baker::Baker(const SceneCopy &surfaces, const SceneCopy *around, const std::function<bool()> &stopped) : m(std::make_unique<Inside>()) {
    Settings settings;
    settings.stopped = stopped;
    m->surfaces = std::make_unique<Tracer>(surfaces, settings);
    m->surfaces->readyToBake();
    for (qsizetype i = 0; i < surfaces.bodies.size(); ++i)
        m->here.push_back(m->surfaces->numberOfBody(i));
    if (!around || !m->surfaces->problem.isEmpty() || m->surfaces->stopped)
        return;
    m->around = std::make_unique<Tracer>(*around, settings);
    m->around->readyToBake();
    // Made before the threads all want them.
    albedoTable();
    if (m->around->hasSheen())
        sheenTable();
    for (qsizetype i = 0; i < surfaces.bodies.size(); ++i)
        m->there.push_back(m->around->numberOfBody(i));
}
Baker::~Baker() = default;

QString Baker::problem() const { return !m->surfaces->problem.isEmpty() ? m->surfaces->problem : m->around ? m->around->problem : QString(); }
bool Baker::stopped() const { return m->surfaces->stopped || (m->around && m->around->stopped); }

namespace {
// Adds what a ray met by its share, and keeps who it was where there is most of it.
void addTo(Baker::Found *found, const Tracer &tracer, const Hit &hit, float share, float *most) {
    found->met = true;
    found->share += share;
    found->color += hit.color * share, found->glow += hit.glow * share, found->normal += hit.normal * share;
    found->metallic += hit.metallic * share, found->roughness += hit.roughness * share;
    if (share > *most) {
        *most = share;
        found->body = int(tracer.placeOfBody(hit.body));
        found->point = hit.point, found->flat = hit.flat, found->smooth = hit.smooth;
    }
}
void settle(Baker::Found *found) {
    if (found->share <= 0)
        return;
    const float whole = 1 / found->share;
    found->color = found->color * whole, found->glow = found->glow * whole, found->normal = unit(found->normal);
    found->metallic *= whole, found->roughness *= whole;
}
} // namespace

Baker::Found Baker::at(int body, V3 point, V3 flat) const {
    Found found;
    const int number = m->here[size_t(body)];
    const Hit hit = number < 0 ? Hit{} : m->surfaces->at(number, point, flat);
    if (hit.body < 0)
        return found;
    float most = 0;
    found.met = true;
    if (const float share = m->surfaces->shareOf(hit); share > 0)
        addTo(&found, *m->surfaces, hit, share, &most);
    settle(&found);
    return found;
}

Baker::Found Baker::along(V3 origin, V3 way, float distance) const {
    Found found;
    Hit past, back;
    float left = 1, most = 0;
    for (int layer = 0; layer < 64 && left > 0.004f; ++layer) {
        const Hit hit = m->surfaces->next(origin, way, layer > 0 ? &past : nullptr, distance);
        if (hit.body < 0)
            break;
        if (hit.inside) {
            if (back.body < 0)
                back = hit;
        } else {
            const float share = left * m->surfaces->shareOf(hit);
            if (share > 0)
                addTo(&found, *m->surfaces, hit, share, &most);
            left -= share;
        }
        distance -= hit.distance;
        origin = hit.point;
        past = hit;
        if (distance <= 0)
            break;
    }
    if (!found.met && back.body >= 0) {
        const float share = m->surfaces->shareOf(back);
        if (share > 0)
            addTo(&found, *m->surfaces, back, share, &most);
    }
    settle(&found);
    return found;
}

float Baker::room(V3 point, V3 flat, V3 way, float distance) const {
    const Hit hit = m->surfaces->off(point, flat, way, distance);
    return hit.body < 0 ? distance : hit.distance;
}

bool Baker::open(const Found &found, float distance, Sampler &sampler) const {
    const V3 way = Frame(found.smooth).out(onHemisphere(sampler.next()));
    // One that goes into the flat triangle under a rounded form isn't shut in
    // by it: the form has no such corner.
    return m->surfaces->openFrom(found.point, found.flat, dot(way, found.flat) > 0 ? way : unit(way - found.flat * (1.02f * dot(way, found.flat))), distance);
}

V3 Baker::light(const Found &found, bool whole, Sampler &sampler) const {
    const int number = !m->around || found.body < 0 ? -1 : m->there[size_t(found.body)];
    return number < 0 ? V3{} : m->around->lightAt(number, found.point, found.flat, whole, sampler);
}

} // namespace PathTrace

#endif
