#include "matchscene.h"

#include <QHash>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <optional>

#include "envprobe.h"
#include "environment.h"
#include "materialparts.h"
#include "parallel.h"
#include "surfaceopacity.h"
#include "texcoords.h"

#ifdef OMABLEND_EMBREE
#include <embree4/rtcore.h>
#endif

using namespace PathTrace::parts;

namespace Match {

View View::through(const PathTrace::Eye &eye, const QSize &size) {
    View view;
    view.size = size;
    view.place = from(eye.position);
    view.right = from(eye.rotation.rotatedVector({1, 0, 0}));
    view.up = from(eye.rotation.rotatedVector({0, 1, 0}));
    view.ahead = from(eye.rotation.rotatedVector({0, 0, -1}));
    view.parallel = eye.parallelHeight > 0;
    view.halfHeight = view.parallel ? double(eye.parallelHeight) / 2 : std::tan(double(eye.fieldOfView) * M_PI / 360);
    return view;
}

View View::along(const QVector3D &ahead, const QVector3D &up, const QVector3D &middle, double height, double far, const QSize &size) {
    View view;
    view.size = size;
    view.parallel = true;
    view.halfHeight = height / 2;
    view.ahead = unit(from(ahead));
    view.right = unit(cross(view.ahead, from(up)));
    view.up = cross(view.right, view.ahead);
    view.place = from(middle) - view.ahead * float(far);
    return view;
}

void View::ray(double x, double y, V3 *start, V3 *way) const {
    float across = float((2 * x / size.width() - 1) * halfHeight * size.width() / size.height());
    float along = float((1 - 2 * y / size.height()) * halfHeight);
    if (bend != 0) {
        // Back to where a straight picture has it, by Newton's steps.
        const double far = std::hypot((2 * x - size.width()) / size.height(), 1 - 2 * y / size.height());
        double straight = far;
        for (int i = 0; i < 4; ++i)
            straight -= (straight * (1 + bend * (straight * straight - 1)) - far) / (1 + bend * (3 * straight * straight - 1));
        const float by = far > 0 ? float(straight / far) : 1;
        across *= by, along *= by;
    }
    const V3 aside = right * across + up * along;
    *start = parallel ? place + aside : place;
    *way = parallel ? ahead : ahead + aside;
}

bool View::project(V3 point, double *x, double *y) const {
    const V3 away = point - place;
    const double depth = dot(away, ahead);
    if (depth <= 1e-9)
        return false;
    const double by = halfHeight * (parallel ? 1 : depth);
    if (bend != 0) {
        double across = dot(away, right) / by, along = dot(away, up) / by;
        bent(&across, &along);
        *x = (size.width() + across * size.height()) / 2;
        *y = (1 - along) * size.height() / 2;
        return true;
    }
    *x = (1 + dot(away, right) / (by * size.width() / size.height())) * size.width() / 2;
    *y = (1 - dot(away, up) / by) * size.height() / 2;
    return true;
}

namespace {
constexpr int mostLights = 3;
}

QVector<Light> lightsOf(const PathTrace::SceneCopy &copy) {
    QVector<Light> lights;
    QVector<QPair<double, Light>> found;
    for (const PathTrace::SceneCopy::Lamp &lamp : copy.lamps) {
        if (!lamp.castsShadow || lamp.strength <= 0)
            continue;
        Light light;
        light.row = lamp.row;
        light.sun = lamp.kind == "sun";
        light.toward = unit(from(QQuaternion::fromEulerAngles(lamp.rotation).rotatedVector({0, 0, 1})));
        light.place = from(lamp.position);
        // A wide panel's shadow has no edge to speak of.
        if (lamp.kind != "area")
            found << qMakePair(light.sun ? double(lamp.strength) : lamp.strength / 4.0, light);
    }
    const Environment &around = copy.environment;
    const bool sky = around.isSky();
    if (sky || (!around.isImage() && copy.studioKey)) {
        Light light;
        light.sun = true;
        light.toward = unit(from(QQuaternion::fromEulerAngles(0, float(around.rotation), 0).rotatedVector(SkyModel::sunDirection(sky ? around.sunHeight : 50))));
        found << qMakePair(around.strength * 0.9, light);
    }
    std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
    for (qsizetype i = 0; i < std::min<qsizetype>(found.size(), mostLights); ++i)
        lights << found[i].second;
    return lights;
}

#ifdef OMABLEND_EMBREE

namespace {
// Below this the light only grazes a surface, where a shadow has no clean edge.
constexpr float faced = 0.17f;
constexpr float turned = 0.82f; // A crease turns by more than some 35 degrees.

struct Form {
    PolyMesh mesh; // Held, so that its data keeps its address.
    Shading shading = Shading::Auto;
    int part = -1, partCount = 0;
    std::vector<V3> points, normals;
    std::vector<quint32> indices;
    std::vector<int> faceOf; // The mesh's, for each triangle.
    // Where the texture of one with clear parts lies, and only of such a one.
    std::optional<TextureMapping> mapping;
    std::vector<QVector2D> texcoords;
    RTCScene tree = nullptr;
    Form() = default;
    Form(const Form &) = delete;
    Form &operator=(const Form &) = delete;
    ~Form() {
        if (tree)
            rtcReleaseScene(tree);
    }
    static std::optional<TextureMapping> clearMapping(const PathTrace::SceneCopy::Body &body) {
        return body.material.texture.isClear() ? body.mapping : std::nullopt;
    }
    bool isOf(const PathTrace::SceneCopy::Body &body) const {
        return mesh.vertices.constData() == body.mesh.vertices.constData() && shading == body.shading && part == body.part
            && partCount == body.partCount && mapping == clearMapping(body) && mesh.faces == body.mesh.faces && mesh.attributes == body.mesh.attributes;
    }
};

struct Placed {
    std::shared_ptr<const Form> form;
    int row = -1, number = -1; // The object's, and its own in the copy.
    SurfaceOpacity opacity;
    V3 upright[3], columns[3], place;
    V3 put(V3 p) const { return columns[0] * p.x + columns[1] * p.y + columns[2] * p.z + place; }
    // `upright` is what turns its normals.
    V3 turn(V3 n) const { return unit(upright[0] * n.x + upright[1] * n.y + upright[2] * n.z); }
};
} // namespace

struct Shapes::Inside {
    RTCDevice device = nullptr;
    std::mutex mutex; // Scenes are made on several threads.
    QHash<const void *, QVector<std::shared_ptr<Form>>> forms;
    size_t held = 0, most = 0; // The triangles of all of them, and how many there may be until the next clearing.

    std::shared_ptr<const Form> formOf(const PathTrace::SceneCopy::Body &body) {
        {
            const std::lock_guard lock(mutex);
            for (const std::shared_ptr<Form> &form : std::as_const(forms)[body.mesh.vertices.constData()])
                if (form->isOf(body))
                    return form;
        }
        auto form = std::make_shared<Form>();
        form->mesh = body.mesh, form->shading = body.shading, form->part = body.part, form->partCount = body.partCount;
        form->mapping = Form::clearMapping(body);
        Mesh triangles = form->mapping ? triangulateTextured(body.mesh, body.shading, *form->mapping) : triangulate(body.mesh, body.shading);
        if (body.part >= 0)
            triangles = trianglesOfPart(triangles, partOfFaces(body.mesh, body.partCount), body.part);
        for (const QVector3D &point : std::as_const(triangles.positions))
            form->points.push_back(from(point));
        for (const QVector3D &normal : std::as_const(triangles.normals))
            form->normals.push_back(from(normal));
        form->texcoords.assign(triangles.texcoords.cbegin(), triangles.texcoords.cend());
        form->indices.assign(triangles.indices.cbegin(), triangles.indices.cend());
        form->faceOf.assign(triangles.faceOf.cbegin(), triangles.faceOf.cend());
        if (!form->indices.empty()) {
            RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);
            auto *vertices = static_cast<float *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3, 3 * sizeof(float), form->points.size()));
            auto *corners = static_cast<quint32 *>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, 3 * sizeof(quint32), form->indices.size() / 3));
            if (vertices && corners) {
                for (size_t i = 0; i < form->points.size(); ++i)
                    vertices[3 * i] = form->points[i].x, vertices[3 * i + 1] = form->points[i].y, vertices[3 * i + 2] = form->points[i].z;
                std::copy(form->indices.cbegin(), form->indices.cend(), corners);
                rtcCommitGeometry(geometry);
                form->tree = rtcNewScene(device);
                rtcSetSceneFlags(form->tree, RTC_SCENE_FLAG_ROBUST);
                rtcAttachGeometry(form->tree, geometry);
                rtcCommitScene(form->tree);
            }
            rtcReleaseGeometry(geometry);
        }
        const std::lock_guard lock(mutex);
        // Fitting a shape makes one after another, and those no scene has any
        // longer go once they are many: some 200 bytes for each triangle.
        if ((held += form->faceOf.size()) > std::max<size_t>(most, 500000)) {
            held = form->faceOf.size();
            for (auto it = forms.begin(); it != forms.end();) {
                it->removeIf([](const std::shared_ptr<Form> &had) { return had.use_count() == 1; });
                for (const std::shared_ptr<Form> &had : std::as_const(*it))
                    held += had->faceOf.size();
                it = it->isEmpty() ? forms.erase(it) : std::next(it);
            }
            most = held + 500000;
        }
        forms[body.mesh.vertices.constData()] << form;
        return form;
    }
};

// One thread builds the trees, as threads would build them a little
// differently each time, and where two surfaces are in one place it would then
// be chance which is met. The rays have threads of their own.
Shapes::Shapes() : m(std::make_unique<Inside>()) { m->device = rtcNewDevice("threads=1"); }
Shapes::~Shapes() {
    m->forms.clear();
    if (m->device)
        rtcReleaseDevice(m->device);
}

struct Scene::Inside {
    RTCScene scene = nullptr;
    std::vector<Placed> bodies;
    QVector<Light> lights;
    QString problem;
    ~Inside() {
        if (scene)
            rtcReleaseScene(scene);
    }

    // What the ray meets first, but for what clear parts of a texture leave out:
    // what is mostly not there is nothing an outline goes round.
    bool cast(V3 start, V3 way, float nearest, float farthest, RTCRayHit *ray) const {
        for (int holes = 0; holes < 64; ++holes) {
            if (!castOnce(start, way, nearest, farthest, ray))
                return false;
            const Placed &body = bodies[ray->hit.instID[0]];
            if (!body.opacity.isSet() || body.form->texcoords.empty())
                return true;
            const quint32 *corner = &body.form->indices[3 * size_t(ray->hit.primID)];
            const auto &at = body.form->texcoords;
            const float u = ray->hit.u, v = ray->hit.v;
            if (body.opacity.at(at[corner[0]] * (1 - u - v) + at[corner[1]] * u + at[corner[2]] * v) >= 0.5f)
                return true;
            nearest = ray->ray.tfar * (1 + 1e-5f) + 1e-6f;
        }
        return false;
    }
    bool castOnce(V3 start, V3 way, float nearest, float farthest, RTCRayHit *ray) const {
        ray->ray.org_x = start.x, ray->ray.org_y = start.y, ray->ray.org_z = start.z;
        ray->ray.dir_x = way.x, ray->ray.dir_y = way.y, ray->ray.dir_z = way.z;
        ray->ray.tnear = nearest, ray->ray.tfar = farthest;
        ray->ray.time = 0, ray->ray.mask = ~0u, ray->ray.flags = 0, ray->ray.id = 0;
        ray->hit.geomID = RTC_INVALID_GEOMETRY_ID;
        ray->hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
        rtcIntersect1(scene, ray);
        return ray->hit.geomID != RTC_INVALID_GEOMETRY_ID;
    }

    Hit hit(const View &view, double x, double y, int shadows) const {
        V3 start, way;
        view.ray(x, y, &start, &way);
        return hit(start, way, 1e-4f, infinite, shadows);
    }

    Hit hit(V3 start, V3 way, float nearest, float farthest, int shadows) const {
        Hit hit;
        RTCRayHit ray;
        if (!cast(start, way, nearest, farthest, &ray))
            return hit;
        hit.body = int(ray.hit.instID[0]);
        const Placed &body = bodies[size_t(hit.body)];
        hit.row = body.row;
        hit.depth = ray.ray.tfar;
        hit.point = start + way * hit.depth;
        hit.flat = body.turn({ray.hit.Ng_x, ray.hit.Ng_y, ray.hit.Ng_z});
        if (dot(hit.flat, way) > 0)
            hit.flat = -hit.flat;
        hit.triangle = int(ray.hit.primID), hit.u = ray.hit.u, hit.v = ray.hit.v;
        const quint32 *corner = &body.form->indices[3 * size_t(ray.hit.primID)];
        const auto &normals = body.form->normals;
        hit.smooth = body.turn(normals[corner[0]] * (1 - ray.hit.u - ray.hit.v) + normals[corner[1]] * ray.hit.u + normals[corner[2]] * ray.hit.v);
        if (dot(hit.smooth, hit.flat) < 0)
            hit.smooth = -hit.smooth;
        for (int i = 0; i < int(lights.size()); ++i) {
            if (!(shadows >> i & 1))
                continue;
            const Light &light = lights[i];
            const V3 apart = light.place - hit.point;
            const float away = light.sun ? infinite : length(apart);
            const V3 toward = light.sun ? light.toward : apart * (1 / std::max(away, 1e-9f));
            if (dot(hit.flat, toward) < faced)
                continue;
            hit.faces |= quint8(1 << i);
            const float lift = 2e-4f * std::max({std::abs(hit.point.x), std::abs(hit.point.y), std::abs(hit.point.z), 0.05f});
            if (RTCRayHit block; cast(hit.point + hit.flat * lift, toward, 0, away * 0.9999f, &block))
                hit.shade[i] = bodies[block.hit.instID[0]].row;
            else
                hit.lit |= quint8(1 << i);
        }
        return hit;
    }
};

bool Scene::available() { return true; }

Scene::Scene(const PathTrace::SceneCopy &copy, Shapes &shapes) : m(std::make_unique<Inside>()) {
    RTCDevice device = shapes.m->device;
    m->scene = device ? rtcNewScene(device) : nullptr;
    if (!m->scene) {
        m->problem = "Embree could not start.";
        return;
    }
    rtcSetSceneFlags(m->scene, RTC_SCENE_FLAG_ROBUST);
    for (const PathTrace::SceneCopy::Body &body : copy.bodies) {
        // Hair has no outline a picture would share.
        if (body.strands)
            continue;
        Placed placed;
        placed.form = shapes.m->formOf(body);
        if (!placed.form->tree)
            continue;
        if (placed.form->mapping)
            placed.opacity = SurfaceOpacity(body.material.texture);
        placed.row = body.row, placed.number = int(&body - copy.bodies.constData());
        const QMatrix3x3 upright = body.place.normalMatrix();
        for (int axis = 0; axis < 3; ++axis) {
            placed.upright[axis] = {upright(0, axis), upright(1, axis), upright(2, axis)};
            placed.columns[axis] = {body.place(0, axis), body.place(1, axis), body.place(2, axis)};
        }
        placed.place = {body.place(0, 3), body.place(1, 3), body.place(2, 3)};
        RTCGeometry geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_INSTANCE);
        rtcSetGeometryInstancedScene(geometry, placed.form->tree);
        rtcSetGeometryTimeStepCount(geometry, 1);
        rtcSetGeometryTransform(geometry, 0, RTC_FORMAT_FLOAT4X4_COLUMN_MAJOR, body.place.constData());
        rtcCommitGeometry(geometry);
        rtcAttachGeometryByID(m->scene, geometry, unsigned(m->bodies.size()));
        rtcReleaseGeometry(geometry);
        m->bodies.push_back(std::move(placed));
    }
    rtcCommitScene(m->scene);
    m->lights = lightsOf(copy);
}

bool Scene::bounds(V3 *low, V3 *high) const {
    if (m->bodies.empty())
        return false;
    RTCBounds box;
    rtcGetSceneBounds(m->scene, &box);
    *low = {box.lower_x, box.lower_y, box.lower_z}, *high = {box.upper_x, box.upper_y, box.upper_z};
    return true;
}

bool Scene::within(const View &view, int row) const {
    for (const Placed &body : m->bodies)
        if (body.row == row)
            for (const V3 &point : body.form->points)
                if (double x, y; view.project(body.put(point), &x, &y) && x >= 0 && y >= 0 && x < view.size.width() && y < view.size.height())
                    return true;
    return false;
}

Hit Scene::hit(const View &view, double x, double y, int shadows) const { return m->hit(view, x, y, shadows); }

Hit Scene::meets(V3 start, V3 way, float nearest, float farthest) const { return m->hit(start, way, nearest, farthest, 0); }

Scene::Spot Scene::spot(const Hit &hit) const {
    Spot spot;
    if (hit.nothing())
        return spot;
    const Placed &body = m->bodies[size_t(hit.body)];
    spot.body = body.number;
    const Form &form = *body.form;
    const float shares[3] = {1 - hit.u - hit.v, hit.u, hit.v};
    const Face face = form.mesh.faces[form.faceOf[size_t(hit.triangle)]];
    for (int k = 0; k < 3; ++k) {
        const V3 corner = form.points[form.indices[3 * size_t(hit.triangle) + size_t(k)]];
        spot.place = spot.place + corner * shares[k];
        spot.shares[k] = shares[k];
        // A corner of a triangle is one of its face's points, just where that is.
        spot.points[k] = face[0];
        for (const int point : face)
            if (const QVector3D &there = form.mesh.vertices.at(point); there.x() == corner.x && there.y() == corner.y && there.z() == corner.z)
                spot.points[k] = point;
    }
    return spot;
}

bool Scene::hasFaces(int number, const PolyMesh &mesh) const {
    for (const Placed &body : m->bodies)
        if (body.number == number)
            return body.form->mesh.vertices.size() == mesh.vertices.size() && body.form->mesh.faces == mesh.faces;
    return false;
}

namespace {
// How far b is off the plane a's surface goes on in, and a off b's, whichever
// is less, in depth: next to nothing where the one surface goes on to the other.
double apart(const Hit &a, V3 startA, V3 wayA, const Hit &b, V3 startB, V3 wayB) {
    const auto off = [](const Hit &plane, const Hit &other, V3 start, V3 way) {
        const float slope = dot(way, plane.flat);
        if (std::abs(slope) < 1e-6f)
            return 1e30;
        return std::abs(double(dot(plane.point - start, plane.flat) / slope) - other.depth);
    };
    return std::min(off(a, b, startB, wayB), off(b, a, startA, wayA));
}

struct Step {
    bool found = false;
    Edge::Kind kind = Edge::Outline;
    bool firstOwns = true;
    bool meets = false;
    int light = -1;
};

// What lies between two points of the picture `across` pixels apart, if anything.
Step between(const View &view, const Hit &a, double ax, double ay, const Hit &b, double bx, double by, double across) {
    Step step;
    if (a.nothing() && b.nothing())
        return step;
    if (a.nothing() || b.nothing()) {
        step.found = true;
        step.firstOwns = b.nothing();
        return step;
    }
    V3 startA, wayA, startB, wayB;
    view.ray(ax, ay, &startA, &wayA);
    view.ray(bx, by, &startB, &wayB);
    const double size = view.pixel(std::min(a.depth, b.depth)) * std::max(across, 1.0);
    const bool broken = apart(a, startA, wayA, b, startB, wayB) > 3 * size;
    if (a.row != b.row) {
        step.found = true;
        step.firstOwns = a.depth <= b.depth;
        step.meets = !broken;
        return step;
    }
    if (broken) {
        step.found = true, step.kind = Edge::Fold, step.firstOwns = a.depth <= b.depth;
        return step;
    }
    // As it is shaded: a corner that is smoothed over can't be seen.
    if (dot(a.smooth, b.smooth) < turned) {
        step.found = true, step.kind = Edge::Crease;
        return step;
    }
    if (a.body != b.body) {
        step.found = true, step.kind = Edge::Paint;
        return step;
    }
    if (const int differs = (a.lit ^ b.lit) & a.faces & b.faces; differs) {
        step.light = differs & 1 ? 0 : differs & 2 ? 1 : 2;
        step.found = true, step.kind = Edge::Shadow;
        step.firstOwns = !(a.lit >> step.light & 1);
    }
    return step;
}

// Whether the edge lies between these two, in that order.
bool holds(const Edge &edge, const Hit &a, const Hit &b, const View &view, double ax, double ay, double bx, double by, double across) {
    switch (edge.kind) {
    case Edge::Outline:
        return a.row == edge.owner && b.row != edge.owner;
    case Edge::Paint:
        return a.body == edge.body && b.row == edge.owner && b.body != edge.body;
    case Edge::Shadow: {
        const int bit = 1 << edge.light;
        return a.row == edge.on && b.row == edge.on && (a.faces & b.faces & bit) && !(a.lit & bit) && (b.lit & bit);
    }
    case Edge::Fold:
    case Edge::Crease:
        break;
    }
    if (a.row != edge.owner || b.row != edge.owner)
        return false;
    const Step step = between(view, a, ax, ay, b, bx, by, across);
    if (!step.found || (step.kind != Edge::Fold && step.kind != Edge::Crease))
        return false;
    if (edge.kind == Edge::Fold)
        return step.kind == Edge::Fold && step.firstOwns;
    return dot(a.smooth, edge.smoothA) > 0.7f && dot(b.smooth, edge.smoothB) > 0.7f;
}
} // namespace

bool Scene::follow(const View &view, const Edge &edge, double expected, double step, int reach, double *at) const {
    const int shadows = edge.kind == Edge::Shadow ? 1 << edge.light : 0;
    const auto sample = [&](double t, double *x, double *y) {
        *x = edge.x + edge.nx * t, *y = edge.y + edge.ny * t;
        return m->hit(view, *x, *y, shadows);
    };
    constexpr int most = 24;
    reach = std::min(reach, most);
    Hit hits[2 * most + 1];
    double xs[2 * most + 1], ys[2 * most + 1];
    bool have[2 * most + 1] = {};
    const auto need = [&](int i) {
        if (!have[i])
            hits[i] = sample(expected + (i - reach) * step, &xs[i], &ys[i]), have[i] = true;
    };
    // From the middle out, so that an edge that is where it is expected costs
    // only the few rays round it.
    for (int out = 0; out < reach; ++out) {
        int found = -1;
        for (const int i : {reach + out, reach - 1 - out}) {
            need(i), need(i + 1);
            if (found < 0 && holds(edge, hits[i], hits[i + 1], view, xs[i], ys[i], xs[i + 1], ys[i + 1], step))
                found = i;
        }
        if (found < 0)
            continue;
        double low = expected + (found - reach) * step, high = low + step;
        Hit a = hits[found], b = hits[found + 1];
        double ax = xs[found], ay = ys[found], bx = xs[found + 1], by = ys[found + 1];
        for (int halving = 0; halving < 7; ++halving) {
            const double middle = (low + high) / 2;
            double x, y;
            const Hit between = sample(middle, &x, &y);
            if (holds(edge, a, between, view, ax, ay, x, y, step))
                high = middle, b = between, bx = x, by = y;
            else if (holds(edge, between, b, view, x, y, bx, by, step))
                low = middle, a = between, ax = x, ay = y;
            else
                return false;
        }
        *at = (low + high) / 2;
        return true;
    }
    return false;
}

Scene::Seen Scene::look(const View &view, int number, int coarse, int each, bool shadows, bool alone) const {
    const auto inRuns = [alone](qsizetype count, qsizetype least, const auto &work) { return ::inRuns(count, alone ? count : least, work); };
    Seen seen;
    const int wide = std::max(1, view.size.width() / coarse), high = std::max(1, view.size.height() / coarse);
    // The grid covers the whole picture even where it doesn't divide it.
    const double stepX = double(view.size.width()) / wide, stepY = double(view.size.height()) / high;
    seen.size = {wide, high};
    seen.hits.resize(qsizetype(wide) * high);
    seen.rows.resize(seen.hits.size());
    seen.depths.resize(seen.hits.size());
    Hit *hits = seen.hits.data();
    int *rows = seen.rows.data();
    float *depths = seen.depths.data();
    const int every = shadows ? (1 << m->lights.size()) - 1 : 0;
    inRuns(high, 4, [&](qsizetype from, qsizetype to, int) {
        for (qsizetype y = from; y < to; ++y)
            for (int x = 0; x < wide; ++x) {
                const qsizetype i = y * wide + x;
                hits[i] = m->hit(view, (x + 0.5) * stepX, (double(y) + 0.5) * stepY, every);
                rows[i] = hits[i].row, depths[i] = hits[i].depth;
            }
    });
    for (const int row : std::as_const(seen.rows))
        if (row >= 0)
            ++seen.counts[row];

    // Between which points there is an edge, and whose it is.
    struct Found {
        int x, y;
        bool down;
        Step step;
        int owner;
    };
    std::vector<std::vector<Found>> inRun;
    inRun.resize(size_t(mostRuns()));
    inRuns(high, 8, [&](qsizetype from, qsizetype to, int run) {
        for (int y = int(from); y < int(to); ++y)
            for (int x = 0; x < wide; ++x)
                for (const bool down : {false, true}) {
                    if (down ? y + 1 >= high : x + 1 >= wide)
                        continue;
                    const Hit &a = hits[qsizetype(y) * wide + x], &b = hits[qsizetype(y + down) * wide + x + !down];
                    Step step = between(view, a, (x + 0.5) * stepX, (y + 0.5) * stepY, b, (x + !down + 0.5) * stepX, (y + down + 0.5) * stepY, coarse);
                    if (!step.found)
                        continue;
                    int owner = step.firstOwns ? a.row : b.row;
                    if (step.kind == Edge::Shadow)
                        owner = (step.firstOwns ? a : b).shade[step.light];
                    // Where two things meet, the edge says more of the smaller.
                    if (step.kind == Edge::Outline && step.meets && seen.counts.value(a.row) != seen.counts.value(b.row)) {
                        step.firstOwns = seen.counts.value(a.row) < seen.counts.value(b.row);
                        owner = step.firstOwns ? a.row : b.row;
                    }
                    inRun[size_t(run)].push_back({x, y, down, step, owner});
                }
    });
    std::vector<Found> found;
    for (const auto &list : inRun)
        found.insert(found.end(), list.begin(), list.end());

    // As many as asked for of each object, one from each square of a net just
    // so wide, which spreads them however the edges run. At least half of them
    // are for its outline: a shelf full of books would drown its own otherwise.
    enum Sort { Outer, Inner, Dark };
    const auto groupOf = [](const Found &one) {
        return qMakePair(one.owner, one.step.kind == Edge::Shadow ? Dark : one.step.kind == Edge::Outline ? Outer : Inner);
    };
    QHash<QPair<int, Sort>, int> lengths;
    for (const Found &one : found)
        ++lengths[groupOf(one)];
    const auto share = [&](const QPair<int, Sort> &group) {
        if (group.second == Dark)
            return each;
        const int outer = lengths.value({group.first, Outer}), inner = lengths.value({group.first, Inner});
        const int forOuter = std::min(outer, std::max(each / 2, int(qint64(each) * outer / std::max(outer + inner, 1))));
        return group.second == Outer ? forOuter : each - forOuter;
    };
    QSet<QPair<QPair<int, Sort>, QPair<int, int>>> taken;
    std::vector<Found> kept;
    for (const Found &one : found) {
        const auto group = groupOf(one);
        const int net = std::max(1, int(std::ceil(lengths.value(group) / double(std::max(share(group), 1)))));
        const auto square = qMakePair(group, qMakePair(one.x / net, one.y / net));
        if (net > 1 && taken.contains(square))
            continue;
        taken.insert(square);
        kept.push_back(one);
    }

    // Each to a fraction of a pixel, with the way across it.
    std::vector<Edge> edges(kept.size());
    std::vector<char> good(kept.size(), 0);
    inRuns(qsizetype(kept.size()), 16, [&](qsizetype from, qsizetype to, int) {
        for (qsizetype i = from; i < to; ++i) {
            const Found &one = kept[size_t(i)];
            const int otherX = one.x + !one.down, otherY = one.y + one.down;
            const Hit &first = hits[qsizetype(one.y) * wide + one.x], &second = hits[qsizetype(otherY) * wide + otherX];
            const Hit &own = one.step.firstOwns ? first : second, &other = one.step.firstOwns ? second : first;
            Edge edge;
            edge.kind = one.step.kind, edge.view = number;
            edge.owner = one.owner, edge.body = own.body, edge.light = one.step.light, edge.meets = one.step.meets;
            edge.on = edge.kind == Edge::Shadow ? own.row : edge.kind == Edge::Outline ? other.row : -1;
            edge.smoothA = own.smooth, edge.smoothB = other.smooth;
            // Which side of the edge the points round it are on gives the way
            // across. Where they don't lie as a straight edge has them there is
            // a corner, or something too thin, and nothing to go by.
            const double middleX = (one.x + otherX) / 2.0, middleY = (one.y + otherY) / 2.0;
            double sumX = 0, sumY = 0, whole = 0;
            constexpr int around = 3;
            for (int y = one.y - around; y <= otherY + around; ++y)
                for (int x = one.x - around; x <= otherX + around; ++x) {
                    const double dx = x - middleX, dy = y - middleY, squared = dx * dx + dy * dy;
                    if (x < 0 || y < 0 || x >= wide || y >= high || squared > 12.5)
                        continue;
                    const Hit &there = hits[qsizetype(y) * wide + x];
                    bool inside = false;
                    switch (edge.kind) {
                    case Edge::Outline: inside = there.row == edge.owner; break;
                    case Edge::Paint: inside = there.body == edge.body; break;
                    case Edge::Shadow: inside = there.row == edge.on && !(there.lit >> edge.light & 1); break;
                    case Edge::Fold:
                    case Edge::Crease: {
                        const float toOwn = std::abs(dot(there.point - own.point, own.flat)) + 0.3f * length(there.point - own.point) * (1 - dot(there.flat, own.flat));
                        const float toOther = std::abs(dot(there.point - other.point, other.flat)) + 0.3f * length(there.point - other.point) * (1 - dot(there.flat, other.flat));
                        inside = there.row == edge.owner && toOwn < toOther;
                        break;
                    }
                    }
                    const double weight = std::exp(-squared / 6);
                    const double side = inside ? -1 : 1;
                    sumX += weight * side * dx * stepX, sumY += weight * side * dy * stepY;
                    whole += weight * std::sqrt(squared) * std::min(stepX, stepY);
                }
            const double size = std::hypot(sumX, sumY);
            if (size < 0.5 * whole) // A straight edge has 2/π.
                continue;
            edge.nx = float(sumX / size), edge.ny = float(sumY / size);
            edge.x = float((middleX + 0.5) * stepX), edge.y = float((middleY + 0.5) * stepY);
            double at = 0;
            if (!follow(view, edge, 0, 0.5 * coarse, 4, &at))
                continue;
            edge.x += float(at) * edge.nx, edge.y += float(at) * edge.ny;
            const double inside = 0.05 * coarse;
            const Hit beside = m->hit(view, edge.x - edge.nx * inside, edge.y - edge.ny * inside, 0);
            if (beside.nothing())
                continue;
            edge.point = beside.point, edge.depth = beside.depth;
            // A little farther along the edge, on the same surface.
            const double on = 1.5 * coarse;
            const Hit next = m->hit(view, edge.x - edge.nx * inside - edge.ny * on, edge.y - edge.ny * inside + edge.nx * on, 0);
            if (next.row == beside.row && length(next.point - beside.point) < 12 * on * view.pixel(beside.depth))
                edge.along = next.point - beside.point;
            edges[size_t(i)] = edge;
            good[size_t(i)] = 1;
        }
    });
    for (size_t i = 0; i < edges.size(); ++i)
        if (good[i])
            seen.edges << edges[i];
    return seen;
}

#else

struct Shapes::Inside {};
Shapes::Shapes() = default;
Shapes::~Shapes() = default;
struct Scene::Inside {
    QVector<Light> lights;
};
bool Scene::available() { return false; }
Scene::Scene(const PathTrace::SceneCopy &, Shapes &) : m(std::make_unique<Inside>()) {}
bool Scene::bounds(V3 *, V3 *) const { return false; }
bool Scene::within(const View &, int) const { return false; }
Hit Scene::hit(const View &, double, double, int) const { return {}; }
Hit Scene::meets(V3, V3, float, float) const { return {}; }
Scene::Spot Scene::spot(const Hit &) const { return {}; }
bool Scene::hasFaces(int, const PolyMesh &) const { return false; }
bool Scene::follow(const View &, const Edge &, double, double, int, double *) const { return false; }
Scene::Seen Scene::look(const View &, int, int, int, bool, bool) const { return {}; }

#endif

Scene::~Scene() = default;
Scene::Scene(Scene &&other) noexcept = default;
Scene &Scene::operator=(Scene &&other) noexcept = default;
QString Scene::problem() const {
#ifdef OMABLEND_EMBREE
    return m->problem;
#else
    return "This Omablend was built without Embree, which a match needs.";
#endif
}
const QVector<Light> &Scene::lights() const { return m->lights; }

} // namespace Match
