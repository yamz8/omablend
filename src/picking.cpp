#include "picking.h"

#include <QLineF>
#include <QVarLengthArray>

#include <algorithm>
#include <cmath>
#include <vector>

#include "curve.h"
#include "meshedit.h"
#include "parallel.h"
#include "surfaceopacity.h"
#include "textureexport.h"

QMatrix4x4 objectTransform(const SceneObject &object) {
    QMatrix4x4 matrix;
    matrix.translate(object.position);
    matrix.rotate(QQuaternion::fromEulerAngles(object.rotation));
    matrix.scale(object.scale);
    return matrix;
}

QVector3D tidyAngles(QVector3D angles) {
    for (int i = 0; i < 3; ++i) {
        float a = std::round(float(std::remainder(angles[i], 360.0f)) * 1000) / 1000;
        angles[i] = a == -180 ? 180 : (a == 0 ? 0 : a);
    }
    return angles;
}

namespace {
// A number that is a whole ten-thousandth but for float noise from a
// matrix (cos 90° as 6e-8, 1 as 0.99999994) is put on it; any other is
// left exactly as it is, so nothing typed loses a digit.
float tidyNumber(float value) {
    const double snapped = std::round(double(value) * 1e4) / 1e4;
    return std::abs(snapped - value) <= 2e-6 * std::max(1.0, std::abs(snapped)) ? float(snapped) + 0.0f : value;
}

QVector3D tidyVector(const QVector3D &v) { return {tidyNumber(v.x()), tidyNumber(v.y()), tidyNumber(v.z())}; }

// How far apart two sets of angles are, each angle the short way round.
float angleDistance(const QVector3D &a, const QVector3D &b) {
    float sum = 0;
    for (int i = 0; i < 3; ++i)
        sum += std::abs(float(std::remainder(a[i] - b[i], 360.0f)));
    return sum;
}
} // namespace

// Position goes through the matrix, so it is exact whatever the ancestor
// did. Rotation and scale are exact for any mix of moving, turning and
// even scaling by a positive factor of the ancestor, which is all G, R and
// S without an axis do, and for uneven positive scaling along the
// descendant's own axes. An ancestor's scale changing sign moves the
// descendant through the mirror but doesn't mirror its shape, as a turn
// and a positive scale can't.
//
// The one case they can't hold: scaling an ancestor unevenly (S then an
// axis, or a typed scale) while a descendant is turned against it truly
// shears the descendant, D * M with D a stretch along axes M's columns
// don't follow, and position, rotation and scale have no shear. Then the
// rotation is still composed (the ancestor's turn, if any, times the
// descendant's own), and each of the descendant's axes is scaled by the
// length D gives that axis: its own scale times |D * (R * e_i)|, which is
// the length of column i of D * M over that of M. The descendant stays its
// own shape, stretched along its own axes, rather than skewed.
SceneObject carried(const SceneObject &start, const SceneObject &before, const SceneObject &after) {
    SceneObject object = start;
    const bool turned = before.rotation != after.rotation;
    const bool scaled = before.scale != after.scale;
    if (before.position == after.position && !turned && !scaled)
        return object;
    bool invertible = false;
    const QMatrix4x4 back = objectTransform(before).inverted(&invertible);
    // An ancestor scaled to nothing along an axis has squashed where its
    // descendants were relative to it, so they can only follow its move.
    if (!invertible) {
        object.position = tidyVector(start.position + after.position - before.position);
        return object;
    }
    const QMatrix4x4 change = objectTransform(after) * back;
    object.position = tidyVector(change.map(start.position));

    const QQuaternion own = QQuaternion::fromEulerAngles(start.rotation);
    if (turned) {
        const QVector3D a = before.rotation, b = after.rotation;
        if (a.x() == b.x() && a.z() == b.z()) {
            // Node.eulerRotation turns about Z, X, then Y, all in the scene's
            // axes: a change in the Y angle alone is a turn about the
            // scene's Y, which is only a change in the descendant's Y angle.
            object.rotation = tidyAngles(start.rotation + QVector3D(0, b.y() - a.y(), 0));
        } else {
            const QQuaternion turn = QQuaternion::fromEulerAngles(b) * QQuaternion::fromEulerAngles(a).inverted();
            // The quaternion gives one of the two triples for each turning
            // (pitch within ±90°); the other, (180 - x, y + 180, z + 180), is
            // taken when it is nearer what the descendant had, so its
            // numbers change as little as the turn lets them.
            const QVector3D first = tidyAngles((turn * own).normalized().toEulerAngles());
            const QVector3D other = tidyAngles({180 - first.x(), first.y() + 180, first.z() + 180});
            object.rotation = angleDistance(other, start.rotation) < angleDistance(first, start.rotation) ? other : first;
        }
    }
    // Moving and turning keep every length, so the scale stays as it was
    // unless the ancestor's own scale changed. A light or a camera keeps its
    // own scale whatever happens.
    if (scaled && start.hasScale()) {
        QVector3D stretched = start.scale;
        for (int i = 0; i < 3; ++i) {
            QVector3D axis;
            axis[i] = 1;
            // Multiplying keeps the sign of a mirrored axis, which a column's
            // length alone would lose.
            stretched[i] *= change.mapVector(own.rotatedVector(axis)).length();
        }
        object.scale = tidyVector(stretched);
    }
    return object;
}

QPair<QVector3D, float> boundingSphere(const SceneObject &object) {
    const PolyMesh mesh = evaluatedMesh(object);
    if (mesh.vertices.isEmpty())
        return {object.position, 0};
    const QMatrix4x4 transform = objectTransform(object);
    QVector<QVector3D> points;
    points.reserve(mesh.vertices.size());
    for (const QVector3D &vertex : mesh.vertices)
        points << transform.map(vertex);
    QVector3D low = points.first(), high = low;
    for (const QVector3D &p : std::as_const(points)) {
        low = QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z()));
        high = QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z()));
    }
    const QVector3D center = (low + high) / 2;
    float radius = 0;
    for (const QVector3D &p : std::as_const(points))
        radius = qMax(radius, (p - center).length());
    return {center, radius};
}

float rayHitsMesh(const Ray &ray, const Mesh &mesh, const QMatrix4x4 &transform, int *triangle, float past, QPair<float, float> *where) {
    if (triangle)
        *triangle = -1;
    bool invertible = false;
    const QMatrix4x4 inverse = transform.inverted(&invertible);
    if (!invertible || mesh.positions.isEmpty())
        return -1;
    // The ray moved into the mesh's own space keeps its parameter: a point t
    // along it there is the point t along it in the scene.
    const QVector3D origin = inverse.map(ray.origin);
    const QVector3D direction = inverse.mapVector(ray.direction);

    // Most rays miss most objects; a bounding sphere turns them away cheaply.
    float radius = 0;
    for (const QVector3D &p : mesh.positions)
        radius = qMax(radius, p.lengthSquared());
    radius = std::sqrt(radius) * 1.001f;
    const float a = QVector3D::dotProduct(direction, direction);
    const float b = QVector3D::dotProduct(origin, direction);
    const float c = QVector3D::dotProduct(origin, origin) - radius * radius;
    if (b * b - a * c < 0 || (c > 0 && b > 0))
        return -1;

    // Möller and Trumbore's ray-triangle test. A large mesh is shared out
    // between threads, each finding its own nearest; of two as near, the
    // first in the mesh is taken, however many looked.
    struct Hit {
        float t = -1;
        qsizetype triangle = -1;
        float u = 0, v = 0;
    };
    QVarLengthArray<Hit, 32> hits(mostRuns());
    const auto &p = mesh.positions;
    inRuns(mesh.indices.size() / 3, 50000, [&](qsizetype begin, qsizetype end, int run) {
        Hit nearest;
        for (qsizetype i = begin * 3; i < end * 3; i += 3) {
            const QVector3D &v0 = p[mesh.indices[i]], &v1 = p[mesh.indices[i + 1]], &v2 = p[mesh.indices[i + 2]];
            const QVector3D e1 = v1 - v0, e2 = v2 - v0;
            const QVector3D h = QVector3D::crossProduct(direction, e2);
            const float det = QVector3D::dotProduct(e1, h);
            if (std::abs(det) < 1e-12f)
                continue;
            const float f = 1 / det;
            const QVector3D s = origin - v0;
            const float u = f * QVector3D::dotProduct(s, h);
            if (u < 0 || u > 1)
                continue;
            const QVector3D q = QVector3D::crossProduct(s, e1);
            const float v = f * QVector3D::dotProduct(direction, q);
            if (v < 0 || u + v > 1)
                continue;
            const float t = f * QVector3D::dotProduct(e2, q);
            if (t > past && (nearest.t < 0 || t < nearest.t))
                nearest = {t, i / 3, u, v};
        }
        hits[run] = nearest;
    });
    Hit nearest;
    for (const Hit &hit : hits)
        if (hit.t >= 0 && (nearest.t < 0 || hit.t < nearest.t))
            nearest = hit;
    if (triangle)
        *triangle = int(nearest.triangle);
    if (where)
        *where = {nearest.u, nearest.v};
    return nearest.t;
}

float rayHitsObject(const Ray &ray, const SceneObject &object) {
    const QMatrix4x4 transform = objectTransform(object);
    const PolyMesh mesh = evaluatedMesh(object);
    const QVector<MaterialPart> parts = shownParts(object);
    if (!object.material.texture.isClear()
        && std::none_of(parts.cbegin(), parts.cend(), [](const MaterialPart &part) { return part.material.texture.isClear(); }))
        return rayHitsMesh(ray, triangulate(mesh), transform);
    // Less of a surface than this isn't there to be clicked at.
    constexpr float least = 0.05f;
    float nearest = -1;
    const WornMaterials worn = wornMaterials(object);
    for (const WornMaterial &one : worn.list) {
        const SurfaceOpacity opacity(one.material.texture);
        const Mesh drawn = trianglesOfPart(opacity.isSet() ? triangulateTextured(mesh, object.material.shading, textureMapping(object.kind, object.scale, one.material.texture))
                                                           : triangulate(mesh), worn.ofFaces, one.part);
        float past = 1e-5f;
        // As many holes one behind the other as anyone sees through.
        for (int holes = 0; holes < 64; ++holes) {
            int triangle = -1;
            QPair<float, float> where;
            const float t = rayHitsMesh(ray, drawn, transform, &triangle, past, &where);
            if (t < 0 || (nearest >= 0 && t >= nearest))
                break;
            if (opacity.at(drawn, triangle, where.first, where.second) >= least) {
                nearest = t;
                break;
            }
            past = t * (1 + 1e-6f) + 1e-6f;
        }
    }
    return nearest;
}

int pickObject(const QVector<SceneObject> &objects, const Ray &ray) {
    int picked = -1;
    float nearest = -1;
    for (const SceneObject &object : objects) {
        if (object.mesh.isEmpty() || !object.inWindow())
            continue;
        const float t = rayHitsObject(ray, object);
        if (t >= 0 && (nearest < 0 || t < nearest)) {
            nearest = t;
            picked = object.id;
        }
    }
    return picked;
}

QMatrix4x4 gizmoTransform(const SceneObject &object, const OrbitCamera &camera) {
    QMatrix4x4 matrix;
    matrix.translate(object.position);
    matrix.rotate(QQuaternion::fromEulerAngles(object.rotation));
    if (object.isBone())
        matrix.scale(object.scale * object.length); // As large as it is.
    else
        matrix.scale(float(gizmoScale(object.kind, camera.unitsPerPixel(object.position))));
    return matrix;
}

namespace {
// As SceneGizmos.qml draws them: this much of the way to the eye.
constexpr float boneLift = 0.5f;
double distanceToSegment(const QPointF &p, const QPointF &a, const QPointF &b);
bool segmentCrossesRect(const QPointF &a, const QPointF &b, const QRectF &rect);

// The gizmo's lines on screen, those wholly in front of the camera.
QVector<QLineF> gizmoOnScreen(const SceneObject &object, const OrbitCamera &camera, float aspect) {
    const QMatrix4x4 transform = gizmoTransform(object, camera);
    const QVector<QVector3D> lines = gizmoLines(object.kind, object.spotAngle, object.fieldOfView, aspect, object.panel, object.parallelHeight > 0);
    QVector<QLineF> projected;
    for (qsizetype i = 0; i + 1 < lines.size(); i += 2) {
        bool a = false, b = false;
        const QPointF from = camera.project(transform.map(lines[i]), &a);
        const QPointF to = camera.project(transform.map(lines[i + 1]), &b);
        if (a && b)
            projected << QLineF(from, to);
    }
    return projected;
}
} // namespace

bool gizmoUnder(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel, float aspect) {
    if (object.hasMesh() || !object.visible)
        return false;
    bool inFront = false;
    const QPointF middle = camera.project(object.position, &inFront);
    if (!inFront)
        return false;
    if (QLineF(middle, pixel).length() <= gizmoCenterTolerance)
        return true;
    const QVector<QLineF> lines = gizmoOnScreen(object, camera, aspect);
    return std::any_of(lines.cbegin(), lines.cend(), [&](const QLineF &line) {
        return distanceToSegment(pixel, line.p1(), line.p2()) <= gizmoLineTolerance;
    });
}

int pickObject(const QVector<SceneObject> &objects, const OrbitCamera &camera, const QPointF &pixel, float aspect) {
    const Ray ray = camera.ray(pixel);
    const int mesh = pickObject(objects, ray);
    float meshDistance = -1;
    for (const SceneObject &object : objects)
        if (object.id == mesh)
            meshDistance = rayHitsObject(ray, object);
    int picked = -1;
    float nearest = -1;
    for (const SceneObject &object : objects) {
        if (!gizmoUnder(object, camera, pixel, aspect))
            continue;
        // A bone is inside what it shapes, and drawn in front of it.
        const float distance = camera.distanceTo(object.position) * (object.isBone() ? 1 - boneLift : 1);
        if (nearest < 0 || distance < nearest)
            nearest = distance, picked = object.id;
    }
    if (picked >= 0 && (meshDistance < 0 || nearest < meshDistance))
        return picked;
    return mesh;
}

namespace {

// Whether nothing of the mesh lies between the camera and a point on it.
// The point's own faces meet the ray right at it, so only a hit clearly
// nearer hides it.
bool unhidden(const QVector3D &point, const Mesh &mesh, const QMatrix4x4 &transform, const OrbitCamera &camera) {
    const float distance = camera.distanceTo(point);
    if (distance < 1e-6f)
        return true;
    const float hit = rayHitsMesh(camera.rayTo(point), mesh, transform);
    return hit < 0 || hit >= distance * (1 - 1e-3f) - 1e-4f;
}

// The nearest point of segment a-b to the ray.
QVector3D nearestOnSegment(const Ray &ray, const QVector3D &a, const QVector3D &b) {
    const QVector3D along = b - a;
    const float length2 = along.lengthSquared();
    if (length2 < 1e-12f)
        return a;
    const QVector3D w = a - ray.origin;
    const float dd = QVector3D::dotProduct(ray.direction, along);
    const float denominator = length2 - dd * dd; // The ray's direction is unit length.
    float s = 0;
    if (std::abs(denominator) > 1e-12f)
        s = (dd * QVector3D::dotProduct(ray.direction, w) - QVector3D::dotProduct(along, w)) / denominator;
    return a + along * qBound(0.0f, s, 1.0f);
}

double distanceToSegment(const QPointF &p, const QPointF &a, const QPointF &b) {
    const QPointF along = b - a;
    const double length2 = QPointF::dotProduct(along, along);
    const double t = length2 > 0 ? qBound(0.0, QPointF::dotProduct(p - a, along) / length2, 1.0) : 0;
    return QLineF(p, a + along * t).length();
}

} // namespace

int pickVertex(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel) {
    const QMatrix4x4 transform = objectTransform(object);
    struct Candidate {
        double distance;
        int vertex;
        QVector3D point;
    };
    std::vector<QVector<Candidate>> found;
    found.resize(size_t(mostRuns()));
    inRuns(object.mesh.vertices.size(), 5000, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype v = begin; v < end; ++v) {
            const QVector3D point = transform.map(object.mesh.vertices[v]);
            bool inFront = false;
            const double distance = QLineF(camera.project(point, &inFront), pixel).length();
            if (inFront && distance <= elementTolerance)
                found[size_t(run)] << Candidate{distance, int(v), point};
        }
    });
    QVector<Candidate> near;
    for (const QVector<Candidate> &some : found)
        near += some;
    std::sort(near.begin(), near.end(), [](const Candidate &a, const Candidate &b) { return a.distance < b.distance; });
    if (near.isEmpty())
        return -1;
    const Mesh mesh = triangulate(object.mesh);
    for (const Candidate &candidate : std::as_const(near))
        if (unhidden(candidate.point, mesh, transform, camera))
            return candidate.vertex;
    return -1;
}

int pickCurveControl(const SceneObject &object, const Curve &curve, const QSet<int> &chosen, const OrbitCamera &camera, const QPointF &pixel) {
    const QMatrix4x4 transform = objectTransform(object);
    const QVector<QVector3D> places = curveControls(curve);
    double nearest = elementTolerance;
    int found = -1;
    for (int control : shownCurveControls(curve, chosen)) {
        bool inFront = false;
        const double distance = QLineF(camera.project(transform.map(places[control]), &inFront), pixel).length();
        // The first of two in one place, so a point before its own handles.
        if (inFront && (distance < nearest || (found < 0 && distance <= nearest))) {
            nearest = distance;
            found = control;
        }
    }
    return found;
}

int pickCurvePiece(const SceneObject &object, const Curve &curve, const OrbitCamera &camera, const QPointF &pixel, float *along) {
    const QMatrix4x4 transform = objectTransform(object);
    CurvePath path = curvePath(curve);
    if (curve.closed && !path.places.isEmpty()) {
        path.places << path.places.first();
        path.from << int(curve.points.size());
    }
    double nearest = elementTolerance;
    int found = -1;
    qsizetype start = 0; // Where the piece begins in the path.
    for (qsizetype i = 0; i + 1 < path.places.size(); ++i) {
        if (path.from[i] != path.from[start])
            start = i;
        bool aSeen = false, bSeen = false;
        const QPointF a = camera.project(transform.map(path.places[i]), &aSeen), b = camera.project(transform.map(path.places[i + 1]), &bSeen);
        if (!aSeen || !bSeen)
            continue;
        const QPointF line = b - a;
        const double length = QPointF::dotProduct(line, line);
        const double t = length > 0 ? std::clamp(QPointF::dotProduct(pixel - a, line) / length, 0.0, 1.0) : 0;
        const double distance = QLineF(a + line * t, pixel).length();
        if (distance > nearest)
            continue;
        nearest = distance;
        found = path.from[i];
        qsizetype steps = 1;
        while (start + steps < path.from.size() && path.from[start + steps] == path.from[start])
            ++steps;
        *along = float((double(i - start) + t) / double(steps));
    }
    return found;
}

int pickEdge(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel) {
    const QMatrix4x4 transform = objectTransform(object);
    const QVector<MeshEdge> edges = meshEdges(object.mesh);
    struct Placed {
        QVector3D point;
        QPointF pixel;
        bool inFront = false;
    };
    std::vector<Placed> placed;
    placed.resize(size_t(object.mesh.vertices.size()));
    inRuns(object.mesh.vertices.size(), 5000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype v = begin; v < end; ++v) {
            Placed &one = placed[size_t(v)];
            one.point = transform.map(object.mesh.vertices[v]);
            one.pixel = camera.project(one.point, &one.inFront);
        }
    });
    struct Candidate {
        double distance;
        int edge;
    };
    std::vector<QVector<Candidate>> found;
    found.resize(size_t(mostRuns()));
    inRuns(edges.size(), 5000, [&](qsizetype begin, qsizetype end, int run) {
        for (qsizetype e = begin; e < end; ++e) {
            const Placed &a = placed[size_t(edges[e].a)], &b = placed[size_t(edges[e].b)];
            if (!a.inFront || !b.inFront)
                continue;
            const double distance = distanceToSegment(pixel, a.pixel, b.pixel);
            if (distance <= elementTolerance)
                found[size_t(run)] << Candidate{distance, int(e)};
        }
    });
    QVector<Candidate> near;
    for (const QVector<Candidate> &some : found)
        near += some;
    std::sort(near.begin(), near.end(), [](const Candidate &a, const Candidate &b) { return a.distance < b.distance; });
    if (near.isEmpty())
        return -1;
    const Mesh mesh = triangulate(object.mesh);
    const Ray ray = camera.ray(pixel);
    for (const Candidate &candidate : std::as_const(near)) {
        const MeshEdge &edge = edges[candidate.edge];
        if (unhidden(nearestOnSegment(ray, placed[size_t(edge.a)].point, placed[size_t(edge.b)].point), mesh, transform, camera))
            return candidate.edge;
    }
    return -1;
}

int pickFace(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel) {
    const Mesh mesh = triangulate(object.mesh);
    int triangle = -1;
    rayHitsMesh(camera.ray(pixel), mesh, objectTransform(object), &triangle);
    return triangle < 0 ? -1 : mesh.faceOf[triangle];
}

namespace {

// Whether the segment a-b crosses the rectangle, by clipping it to each of
// the rectangle's sides in turn (Liang and Barsky).
bool segmentCrossesRect(const QPointF &a, const QPointF &b, const QRectF &rect) {
    double from = 0, to = 1;
    const double dx = b.x() - a.x(), dy = b.y() - a.y();
    const double p[4] = {-dx, dx, -dy, dy};
    const double q[4] = {a.x() - rect.left(), rect.right() - a.x(), a.y() - rect.top(), rect.bottom() - a.y()};
    for (int i = 0; i < 4; ++i) {
        if (p[i] == 0) {
            if (q[i] < 0)
                return false;
            continue;
        }
        const double t = q[i] / p[i];
        if (p[i] < 0)
            from = qMax(from, t);
        else
            to = qMin(to, t);
        if (from > to)
            return false;
    }
    return true;
}

} // namespace

QList<int> objectsInRect(const QVector<SceneObject> &objects, const OrbitCamera &camera, const QRectF &rect,
                         float aspect) {
    QList<int> inside;
    const QRectF box = rect.normalized();
    if (box.isEmpty())
        return inside;
    const Ray middle = camera.ray(box.center());
    for (const SceneObject &object : objects) {
        if (object.visible && !object.hasMesh()) {
            bool inFront = false;
            const QPointF center = camera.project(object.position, &inFront);
            const QVector<QLineF> lines = gizmoOnScreen(object, camera, aspect);
            if ((inFront && box.contains(center)) || std::any_of(lines.cbegin(), lines.cend(), [&](const QLineF &line) {
                    return segmentCrossesRect(line.p1(), line.p2(), box);
                }))
                inside << object.id;
            continue;
        }
        if (!object.inWindow() || object.mesh.isEmpty())
            continue;
        // What is drawn, copies and all.
        const PolyMesh mesh = evaluatedMesh(object);
        const QMatrix4x4 transform = objectTransform(object);
        QVector<QPointF> projected;
        QVector<bool> inFront;
        bool hit = false;
        for (const QVector3D &vertex : mesh.vertices) {
            bool ok = false;
            projected << camera.project(transform.map(vertex), &ok);
            inFront << ok;
            if (ok && box.contains(projected.last())) {
                hit = true;
                break;
            }
        }
        if (!hit) {
            for (const MeshEdge &edge : meshEdges(mesh)) {
                if (inFront[edge.a] && inFront[edge.b] && segmentCrossesRect(projected[edge.a], projected[edge.b], box)) {
                    hit = true;
                    break;
                }
            }
        }
        if (!hit)
            hit = rayHitsObject(middle, object) >= 0;
        if (hit)
            inside << object.id;
    }
    return inside;
}
