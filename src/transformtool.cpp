#include "transformtool.h"

#include <QLineF>
#include <QtMath>

#include <cmath>
#include <optional>

#include "backend.h"
#include "picking.h"

namespace {

const SceneObject *findObject(const Backend *backend, int id) {
    if (!backend)
        return nullptr;
    for (const SceneObject &object : backend->objects())
        if (object.id == id)
            return &object;
    return nullptr;
}

std::optional<QVector3D> hitPlane(const Ray &ray, const QVector3D &point, const QVector3D &normal) {
    const float facing = QVector3D::dotProduct(ray.direction, normal);
    if (std::abs(facing) < 1e-6f)
        return std::nullopt;
    const float t = QVector3D::dotProduct(point - ray.origin, normal) / facing;
    if (t < 0)
        return std::nullopt;
    return ray.origin + ray.direction * t;
}

float roundTo(float value, float step) { return std::round(value / step) * step; }

// Euler angles drift into float noise when they go through a quaternion;
// a thousandth of a degree is finer than anyone can see or type.
QVector3D tidyAngles(QVector3D angles) {
    for (int i = 0; i < 3; ++i) {
        float a = std::round(float(std::remainder(angles[i], 360.0f)) * 1000) / 1000;
        angles[i] = a == -180 ? 180 : (a == 0 ? 0 : a);
    }
    return angles;
}

} // namespace

TransformTool::TransformTool(QObject *parent) : QObject(parent) {}

void TransformTool::setCamera(OrbitCamera *camera) {
    if (camera == m_camera)
        return;
    m_camera = camera;
    emit cameraChanged();
}

QObject *TransformTool::scene() const { return m_backend; }
Backend *TransformTool::backend() const { return m_backend; }

void TransformTool::setScene(QObject *scene) {
    auto *backend = qobject_cast<Backend *>(scene);
    if (backend == m_backend)
        return;
    if (m_backend)
        disconnect(m_backend, nullptr, this, nullptr);
    finish();
    m_backend = backend;
    if (backend) {
        // A transform belongs to the object it began on. Selecting another
        // one puts it back; removing it (or opening another scene) just
        // ends the transform, as there is nothing left to put back.
        connect(backend, &Backend::selectionChanged, this, [this] {
            if (!m_mode.isEmpty() && m_backend->selectedId() != m_id)
                cancel();
        });
        connect(backend, &QAbstractItemModel::rowsRemoved, this, &TransformTool::sceneChangedUnderneath);
        // A whole new scene may reuse the id for another object, which must
        // not be given this one's old transform.
        connect(backend, &QAbstractItemModel::modelReset, this, &TransformTool::finish);
        // Another edit mid-transform (a swatch) makes the drag so far a step
        // of its own, so the transform ends there: carrying on would make a
        // second step that Escape could only take back to the first.
        connect(backend, &Backend::undoChanged, this, [this] {
            if (!m_mode.isEmpty())
                finish();
        });
    }
    emit sceneChanged();
}

void TransformTool::sceneChangedUnderneath() {
    if (!m_mode.isEmpty() && !findObject(m_backend, m_id))
        finish();
}

int TransformTool::pick(const QPointF &pixel) {
    if (!m_backend || !m_camera)
        return -1;
    const int id = pickObject(m_backend->objects(), m_camera->ray(pixel));
    m_backend->select(id);
    return id;
}

QVector3D TransformTool::dropPoint(const QPointF &pixel) const {
    if (!m_camera)
        return {0, 0.5f, 0};
    const QVector3D ground = m_camera->groundPoint(pixel);
    return {ground.x(), 0.5f, ground.z()};
}

void TransformTool::frameSelected() {
    if (!m_backend || !m_camera)
        return;
    auto sphere = [](const SceneObject &object) {
        const QVector3D s = object.scale;
        const float largest = qMax(qMax(std::abs(s.x()), std::abs(s.y())), std::abs(s.z()));
        return qMakePair(object.position, meshRadius(object.kind) * largest);
    };
    if (const SceneObject *object = findObject(m_backend, m_backend->selectedId())) {
        const auto [center, radius] = sphere(*object);
        m_camera->frame(center, radius);
        return;
    }
    const auto &objects = m_backend->objects();
    if (objects.isEmpty()) {
        m_camera->frame({0, 0.5f, 0}, 2.5);
        return;
    }
    // Every object's sphere, inside one around the middle of their box.
    QVector3D low = sphere(objects.first()).first, high = low;
    for (const SceneObject &object : objects) {
        const auto [center, radius] = sphere(object);
        const QVector3D r(radius, radius, radius);
        low = QVector3D(qMin(low.x(), center.x() - r.x()), qMin(low.y(), center.y() - r.y()), qMin(low.z(), center.z() - r.z()));
        high = QVector3D(qMax(high.x(), center.x() + r.x()), qMax(high.y(), center.y() + r.y()), qMax(high.z(), center.z() + r.z()));
    }
    const QVector3D middle = (low + high) / 2;
    float radius = 0;
    for (const SceneObject &object : objects) {
        const auto [center, r] = sphere(object);
        radius = qMax(radius, (center - middle).length() + r);
    }
    m_camera->frame(middle, radius);
}

bool TransformTool::begin(const QString &mode, const QPointF &pointer, bool pointerKnown) {
    if (mode != "grab" && mode != "rotate" && mode != "scale")
        return false;
    if (!m_backend || !m_camera)
        return false;
    const int id = m_backend->selectedId();
    const SceneObject *object = findObject(m_backend, id);
    if (!object)
        return false;

    if (!m_mode.isEmpty() && id == m_id) {
        // Switching mode starts over from where the object was.
        m_backend->previewTransform(m_id, m_startPosition, m_startRotation, m_startScale);
    } else {
        if (!m_mode.isEmpty())
            cancel();
        m_id = id;
        m_startPosition = object->position;
        m_startRotation = object->rotation;
        m_startScale = object->scale;
    }
    m_mode = mode;
    m_axis.clear();
    m_pointerKnown = false;
    m_turned = 0;
    m_snap = false;
    if (pointerKnown)
        move(pointer);
    emit modeChanged();
    return true;
}

void TransformTool::move(const QPointF &pointer, bool snap) {
    if (m_mode.isEmpty() || !m_camera)
        return;
    const QPointF center = m_camera->project(m_startPosition);
    auto angleAt = [center](const QPointF &p) { return qRadiansToDegrees(std::atan2(center.y() - p.y(), p.x() - center.x())); };
    if (!m_pointerKnown) {
        m_pointerKnown = true;
        m_startPointer = m_pointer = pointer;
        m_lastAngle = angleAt(pointer);
        return;
    }
    m_pointer = pointer;
    m_snap = snap;
    // Counted through whole turns, so circling the object twice turns it
    // twice rather than jumping back at the half turn.
    const double angle = angleAt(pointer);
    m_turned += std::remainder(angle - m_lastAngle, 360.0);
    m_lastAngle = angle;
    apply();
}

void TransformTool::toggleAxis(const QString &axis) {
    if (m_mode.isEmpty() || (axis != "x" && axis != "y" && axis != "z"))
        return;
    m_axis = m_axis == axis ? QString() : axis;
    emit modeChanged();
    if (m_pointerKnown)
        apply();
}

QVector3D TransformTool::axisVector() const {
    if (m_axis == "x")
        return {1, 0, 0};
    if (m_axis == "y")
        return {0, 1, 0};
    if (m_axis == "z")
        return {0, 0, 1};
    return {};
}

// Everything is worked out from where the transform began and where the
// pointer is now, never step by step, so locking an axis or snapping again
// gives the same answer as having done it from the start.
void TransformTool::apply() {
    if (!m_backend || !m_camera || m_mode.isEmpty())
        return;
    QVector3D position = m_startPosition, rotation = m_startRotation, scale = m_startScale;
    const QVector3D axis = axisVector();
    const bool locked = !m_axis.isEmpty();
    const QVector3D forward = m_camera->forward();

    if (m_mode == "grab") {
        // The pointer drags the object across a plane through it: facing
        // the camera when free, and holding the locked axis otherwise, as
        // square to the view as a plane holding that axis can be.
        QVector3D normal = forward;
        if (locked)
            normal = QVector3D::crossProduct(axis, QVector3D::crossProduct(forward, axis));
        QVector3D delta;
        if (normal.length() > 0.05f) {
            normal.normalize();
            const auto from = hitPlane(m_camera->ray(m_startPointer), m_startPosition, normal);
            const auto to = hitPlane(m_camera->ray(m_pointer), m_startPosition, normal);
            if (!from || !to)
                return;
            delta = *to - *from;
            if (locked)
                delta = axis * QVector3D::dotProduct(delta, axis);
        } else {
            // The axis points straight at the viewer, so no plane holds it
            // usefully: moving the pointer up brings the object nearer.
            const float depth = (m_startPosition - m_camera->position()).length();
            const double perPixel = 2 * depth * std::tan(qDegreesToRadians(m_camera->fieldOfView()) / 2) / m_camera->viewHeight();
            const float toward = QVector3D::dotProduct(axis, forward) > 0 ? -1 : 1;
            delta = axis * float((m_startPointer.y() - m_pointer.y()) * perPixel) * toward;
        }
        if (m_snap)
            delta = QVector3D(roundTo(delta.x(), gridStep), roundTo(delta.y(), gridStep), roundTo(delta.z(), gridStep));
        position = m_startPosition + delta;
    } else if (m_mode == "rotate") {
        float degrees = float(m_turned);
        if (m_snap)
            degrees = roundTo(degrees, angleStep);
        // Turning the pointer counterclockwise around the object turns the
        // object counterclockwise as seen from here, about whichever way the
        // axis points.
        const QVector3D toViewer = (m_camera->position() - m_startPosition).normalized();
        QVector3D around = locked ? axis : toViewer;
        if (locked && QVector3D::dotProduct(axis, toViewer) < 0)
            degrees = -degrees;
        if (degrees != 0) {
            // Node.eulerRotation turns about Z, then X, then Y, all in the
            // scene's axes. So a turn about Y is always just a change in the
            // Y angle, a turn about X is one when the object isn't turned
            // about Y, and a turn about Z when it is turned about Z alone.
            // Keeping to one angle then keeps the numbers the user sees as
            // they'd expect, rather than an equivalent but strange three.
            const QVector3D &r = m_startRotation;
            const int index = m_axis == "x" ? 0 : (m_axis == "y" ? 1 : 2);
            const bool simple = locked
                && (index == 1 || (index == 0 && r.y() == 0) || (index == 2 && r.x() == 0 && r.y() == 0));
            if (simple) {
                rotation[index] += degrees;
                rotation = tidyAngles(rotation);
            } else {
                const QQuaternion turned = QQuaternion::fromAxisAndAngle(around, degrees) * QQuaternion::fromEulerAngles(m_startRotation);
                rotation = tidyAngles(turned.toEulerAngles());
            }
        }
    } else if (m_mode == "scale") {
        // The pointer's distance from the object's center on screen,
        // against where it began. A pointer that began right on the center
        // would divide by nothing, so distances count from a few pixels out.
        const QPointF center = m_camera->project(m_startPosition);
        const double from = qMax(10.0, QLineF(center, m_startPointer).length());
        const double to = qMax(10.0, QLineF(center, m_pointer).length());
        float factor = float(to / from);
        if (m_snap)
            factor = qMax(scaleStep, roundTo(factor, scaleStep));
        if (locked) {
            const int index = m_axis == "x" ? 0 : (m_axis == "y" ? 1 : 2);
            scale[index] *= factor;
        } else {
            scale *= factor;
        }
    }
    m_backend->previewTransform(m_id, position, rotation, scale);
}

void TransformTool::confirm() {
    if (m_mode.isEmpty())
        return;
    const int id = m_id;
    finish();
    if (m_backend)
        m_backend->commitTransform(id);
}

void TransformTool::cancel() {
    if (m_mode.isEmpty())
        return;
    const int id = m_id;
    finish();
    // Put back by hand first: cancelTransform() does the same, and showing
    // the start again keeps the scene right whatever state its undo is in.
    if (m_backend && findObject(m_backend, id)) {
        m_backend->previewTransform(id, m_startPosition, m_startRotation, m_startScale);
        m_backend->cancelTransform(id);
    }
}

void TransformTool::finish() {
    const bool active = !m_mode.isEmpty();
    m_mode.clear();
    m_axis.clear();
    m_id = -1;
    m_pointerKnown = false;
    if (active)
        emit modeChanged();
}
