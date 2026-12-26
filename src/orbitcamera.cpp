#include "orbitcamera.h"

#include <QVector2D>
#include <QtMath>

#include <cmath>

OrbitCamera::OrbitCamera(QObject *parent) : QObject(parent) { reset(); }

void OrbitCamera::setTarget(const QVector3D &target) {
    leave();
    if (target == m_target)
        return;
    m_target = target;
    emit changed();
}

void OrbitCamera::setYaw(double yaw) {
    // Kept within one turn so it never grows without bound while orbiting.
    yaw = std::remainder(yaw, 360.0);
    leave();
    if (qFuzzyCompare(yaw, m_yaw))
        return;
    m_yaw = yaw;
    emit changed();
}

void OrbitCamera::setPitch(double pitch) {
    // Straight up or down at most: past the pole the view would turn upside
    // down and orbiting would feel reversed.
    pitch = qBound(-90.0, pitch, 90.0);
    leave();
    if (qFuzzyCompare(pitch, m_pitch))
        return;
    m_pitch = pitch;
    emit changed();
}

void OrbitCamera::setDistance(double distance) {
    // Never through the target, and never so far the scene is a speck.
    distance = qBound(minDistance, distance, maxDistance);
    leave();
    if (qFuzzyCompare(distance, m_distance))
        return;
    m_distance = distance;
    emit changed();
}

void OrbitCamera::setViewWidth(double width) {
    width = qMax(1.0, width);
    if (qFuzzyCompare(width, m_width))
        return;
    m_width = width;
    emit viewSizeChanged();
    // The frame, and the view's angle around it, follow the view's shape.
    if (m_looking)
        emit changed();
}

void OrbitCamera::setViewHeight(double height) {
    height = qMax(1.0, height);
    if (qFuzzyCompare(height, m_height))
        return;
    m_height = height;
    emit viewSizeChanged();
    if (m_looking)
        emit changed();
}

// Built from yaw and pitch alone, the way Node.eulerRotation would apply
// (pitch, yaw, 0), so looking straight down is as well defined as any view.
QQuaternion OrbitCamera::rotation() const {
    return m_looking ? m_lookRotation : QQuaternion::fromEulerAngles(float(m_pitch), float(m_yaw), 0);
}

QVector3D OrbitCamera::position() const { return m_looking ? m_lookPosition : m_target - forward() * float(m_distance); }

double OrbitCamera::fieldOfView() const {
    return m_looking ? qRadiansToDegrees(2 * std::atan(viewHalfTangent())) : freeFieldOfView;
}

double OrbitCamera::parallelHeight() const { return m_looking ? m_lookHeight * viewOverFrame() : 0; }

double OrbitCamera::halfHeightAt(double depth) const {
    const double height = parallelHeight();
    return height > 0 ? height / 2 : depth * std::tan(qDegreesToRadians(fieldOfView()) / 2);
}

float OrbitCamera::distanceTo(const QVector3D &point) const {
    const QVector3D to = point - position();
    return parallelHeight() > 0 ? QVector3D::dotProduct(to, forward()) : to.length();
}

Ray OrbitCamera::rayTo(const QVector3D &point) const {
    if (parallelHeight() > 0)
        return {point - forward() * distanceTo(point), forward()};
    return {position(), (point - position()).normalized()};
}

Ray OrbitCamera::ray(const QPointF &pixel) const {
    // PerspectiveCamera's field of view is vertical and its aspect is the
    // view's, with y up in the scene and down on screen.
    const double half = halfHeightAt(1);
    const double x = (2 * pixel.x() / m_width - 1) * half * m_width / m_height;
    const double y = (1 - 2 * pixel.y() / m_height) * half;
    if (parallelHeight() > 0)
        return {position() + right() * float(x) + up() * float(y), forward()};
    const QVector3D direction = rotation().rotatedVector(QVector3D(float(x), float(y), -1)).normalized();
    return {position(), direction};
}

QPointF OrbitCamera::project(const QVector3D &point, bool *ok) const {
    const QVector3D local = rotation().inverted().rotatedVector(point - position());
    const bool front = local.z() < -1e-6f;
    if (ok)
        *ok = front;
    if (!front)
        return {m_width / 2, m_height / 2};
    const double half = halfHeightAt(-local.z());
    const double x = local.x() / (half * m_width / m_height);
    const double y = local.y() / half;
    return {(x + 1) / 2 * m_width, (1 - y) / 2 * m_height};
}

QVector3D OrbitCamera::groundPoint(const QPointF &pixel) const {
    const Ray r = ray(pixel);
    // Far enough for any ground the view shows, near enough that a ray
    // grazing the horizon doesn't place an object out of sight.
    const float limit = float(qMax(5.0, 1.5 * m_distance));
    const QVector3D center(m_target.x(), 0, m_target.z());
    if (r.direction.y() < -1e-4f) {
        const float t = -r.origin.y() / r.direction.y();
        const QVector3D hit = r.origin + r.direction * t;
        if (t >= 0 && (hit - center).length() <= limit)
            return hit;
    }
    QVector3D flat(r.direction.x(), 0, r.direction.z());
    if (flat.lengthSquared() < 1e-8f)
        return center;
    return center + flat.normalized() * limit;
}

void OrbitCamera::orbit(double dx, double dy) {
    leave();
    // Dragging right swings the scene right; dragging down tips it toward
    // the viewer, as in Blender.
    setYaw(m_yaw - dx * 0.4);
    setPitch(m_pitch - dy * 0.4);
}

void OrbitCamera::pan(double dx, double dy) {
    leave();
    // The point at the target's depth stays under the pointer.
    const double perPixel = 2 * m_distance * std::tan(qDegreesToRadians(fieldOfView()) / 2) / m_height;
    setTarget(m_target - right() * float(dx * perPixel) + up() * float(dy * perPixel));
}

void OrbitCamera::zoom(double notches) {
    leave(); // Which may set the distance.
    setDistance(m_distance * std::pow(0.85, notches));
}

void OrbitCamera::reset() {
    m_looking = false;
    m_target = QVector3D(0, 0.5f, 0);
    m_yaw = 35;
    m_pitch = -25;
    m_distance = 9;
    emit changed();
}

void OrbitCamera::view(const QString &name) {
    if (name == "front" || name == "right" || name == "top")
        leave();
    if (name == "front") {
        m_yaw = 0;
        m_pitch = 0;
    } else if (name == "right") {
        m_yaw = 90;
        m_pitch = 0;
    } else if (name == "top") {
        m_yaw = 0;
        m_pitch = -90;
    } else {
        return;
    }
    emit changed();
}

void OrbitCamera::frame(const QVector3D &center, double radius) {
    leave();
    // The sphere fits the narrower of the view's two angles, with a margin.
    const double half = qDegreesToRadians(fieldOfView()) / 2;
    const double narrowest = qMin(half, std::atan(std::tan(half) * m_width / m_height));
    m_target = center;
    m_distance = qBound(minDistance, qMax(radius, 0.1) * 1.25 / std::sin(narrowest), maxDistance);
    emit changed();
}

// Looking through a camera.

void OrbitCamera::lookThrough(const QVector3D &position, const QVector3D &rotation, double fieldOfView, double aspect,
                              double parallelHeight) {
    const QQuaternion turn = QQuaternion::fromEulerAngles(rotation);
    fieldOfView = qBound(1.0, fieldOfView, 179.0);
    aspect = qBound(0.01, aspect, 100.0);
    parallelHeight = parallelHeight > 0 ? parallelHeight : 0; // No number at all is none.
    if (m_looking && m_lookPosition == position && m_lookRotation == turn && m_lookFieldOfView == fieldOfView
        && m_lookAspect == aspect && m_lookHeight == parallelHeight)
        return;
    m_looking = true;
    m_lookPosition = position;
    m_lookRotation = turn;
    m_lookFieldOfView = fieldOfView;
    m_lookAspect = aspect;
    m_lookHeight = parallelHeight;
    emit changed();
}

void OrbitCamera::leave() {
    if (!m_looking)
        return;
    // The free view takes over looking the same way from the same place:
    // its yaw and pitch are the camera's way, any roll dropped, and its
    // target that far ahead.
    const QVector3D ahead = m_lookRotation.rotatedVector({0, 0, -1}).normalized();
    double depth = m_distance;
    if (const double height = parallelHeight(); height > 0) {
        depth = qMax(minDistance, double(QVector3D::dotProduct(m_target - m_lookPosition, ahead)));
        m_distance = qBound(minDistance, height / 2 / std::tan(qDegreesToRadians(freeFieldOfView) / 2), maxDistance);
    }
    m_looking = false;
    m_pitch = qBound(-90.0, qRadiansToDegrees(std::asin(qBound(-1.0f, ahead.y(), 1.0f))), 90.0);
    if (QVector2D(ahead.x(), ahead.z()).length() > 1e-5f)
        m_yaw = qRadiansToDegrees(std::atan2(-ahead.x(), -ahead.z()));
    m_target = m_lookPosition + ahead * float(depth);
    emit changed();
}

double OrbitCamera::lookHalfTangent() const { return std::tan(qDegreesToRadians(m_lookFieldOfView) / 2); }

// The camera's frame, as wide as the render is, fills frameFill of the
// view's height or width, whichever it reaches first.
double OrbitCamera::viewHalfTangent() const {
    return lookHalfTangent() * viewOverFrame();
}

double OrbitCamera::viewOverFrame() const { return qMax(1.0, m_lookAspect * m_height / m_width) / frameFill; }

QRectF OrbitCamera::frameRect() const {
    if (!m_looking)
        return {};
    const double height = m_height / viewOverFrame();
    const double width = height * m_lookAspect;
    return {(m_width - width) / 2, (m_height - height) / 2, width, height};
}

double OrbitCamera::unitsPerPixel(const QVector3D &point) const {
    const float depth = qMax(1e-3f, QVector3D::dotProduct(point - position(), forward()));
    return 2 * halfHeightAt(depth) / m_height;
}
