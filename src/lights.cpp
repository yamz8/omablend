#include "lights.h"

#include "bones.h"

#include <QtMath>
#include <algorithm>

#include <cmath>

QStringList lightKinds() { return {"sun", "point", "spot", "area"}; }

QStringList lightAndCameraKinds() { return lightKinds() << cameraKind; }

// Asked of every object after every change, so it makes no list to look in.
bool isLightKind(const QString &kind) {
    return kind == QLatin1String("sun") || kind == QLatin1String("point") || kind == QLatin1String("spot")
        || kind == QLatin1String("area");
}

bool isCameraKind(const QString &kind) { return kind == cameraKind; }

void initialPlacement(const QString &kind, const QVector3D &dropPoint, QVector3D *position, QVector3D *rotation) {
    const QVector3D ground(dropPoint.x(), 0, dropPoint.z());
    *position = dropPoint;
    *rotation = {};
    if (kind == "sun") {
        // From above and in front of the first view, as the built-in key
        // light shines, so adding a sun keeps the scene lit the same way.
        *position = ground + QVector3D(0, 4, 0);
        *rotation = {-50, 20, 0};
    } else if (kind == "point") {
        *position = ground + QVector3D(0, 2.5f, 0);
    } else if (kind == "spot" || kind == "area") {
        *position = ground + QVector3D(0, 3, 0);
        *rotation = {-90, 0, 0};
    } else if (kind == cameraKind) {
        // Five units back along +Z and a little up, looking at the point.
        const QVector3D offset(0, 1.5f, 5);
        *position = dropPoint + offset;
        *rotation = {float(-qRadiansToDegrees(std::atan2(offset.y(), offset.z()))), 0, 0};
    }
}

// Only a point or spot light's start has changed; everything else reads as
// it is made.
float initialStrength(const QString &kind) { return kind == "point" || kind == "spot" ? 4 : fileStrength(kind); }

float parallelHeightFrom(double height) {
    return height > 0 ? float(std::clamp(height, minParallelHeight, maxParallelHeight)) : 0;
}

float fileStrength(const QString &kind) { return kind == "sun" ? 1 : kind == "area" ? 4 : 10; }

double gizmoScale(const QString &kind, double unitsPerPixel) { return kind == "area" ? 1 : unitsPerPixel * gizmoPixels; }

namespace {

// A circle of line segments in the plane of two axes.
void circle(QVector<QVector3D> &lines, const QVector3D &center, const QVector3D &u, const QVector3D &v, float radius,
            int segments = 24) {
    for (int i = 0; i < segments; ++i) {
        const double a = 2 * M_PI * i / segments, b = 2 * M_PI * (i + 1) / segments;
        lines << center + (u * float(std::cos(a)) + v * float(std::sin(a))) * radius
              << center + (u * float(std::cos(b)) + v * float(std::sin(b))) * radius;
    }
}

// Three circles about the middle, a wire ball that reads from any side.
void ball(QVector<QVector3D> &lines, float radius) {
    const QVector3D x(1, 0, 0), y(0, 1, 0), z(0, 0, 1);
    circle(lines, {}, x, y, radius);
    circle(lines, {}, x, z, radius);
    circle(lines, {}, y, z, radius);
}

// Short rays out from the ball along the six axes.
void rays(QVector<QVector3D> &lines, float from, float to) {
    for (const QVector3D &axis : {QVector3D(1, 0, 0), QVector3D(-1, 0, 0), QVector3D(0, 1, 0), QVector3D(0, -1, 0),
                                  QVector3D(0, 0, 1), QVector3D(0, 0, -1)})
        lines << axis * from << axis * to;
}

} // namespace

QVector<QVector3D> gizmoLines(const QString &kind, float spotAngle, float fieldOfView, float aspect, const LightPanel &panel, bool parallel) {
    QVector<QVector3D> lines;
    if (kind == "point") {
        ball(lines, 0.35f);
        rays(lines, 0.5f, 0.8f);
    } else if (kind == "sun") {
        // The ball and its rays, and the way the light goes, a long line.
        ball(lines, 0.35f);
        rays(lines, 0.5f, 0.8f);
        lines << QVector3D(0, 0, -0.8f) << QVector3D(0, 0, -4);
    } else if (kind == "spot") {
        // The cone, its sides two units long however wide it opens.
        ball(lines, 0.25f);
        const double half = qDegreesToRadians(double(qBound(minSpotAngle, spotAngle, maxSpotAngle))) / 2;
        const float length = float(2 * std::cos(half)), radius = float(2 * std::sin(half));
        const QVector3D base(0, 0, -length);
        circle(lines, base, {1, 0, 0}, {0, 1, 0}, radius, 32);
        for (const QVector3D &side : {QVector3D(1, 0, 0), QVector3D(-1, 0, 0), QVector3D(0, 1, 0), QVector3D(0, -1, 0)})
            lines << QVector3D() << base + side * radius;
    } else if (kind == "area") {
        // Its outline, and the way it shines.
        const QVector3D x(panel.width / 2, 0, 0), y(0, panel.tall() / 2, 0);
        if (panel.disc) {
            circle(lines, {}, x, y, 1, 48);
        } else {
            const QVector3D corners[4] = {-x - y, x - y, x + y, y - x};
            for (int i = 0; i < 4; ++i)
                lines << corners[i] << corners[(i + 1) % 4];
        }
        lines << QVector3D() << QVector3D(0, 0, -std::max(panel.width, panel.tall()) / 2);
    } else if (kind == boneKind) {
        // Two pyramids back to back, the short one at the head, so that it
        // shows which way it goes, and its front corner drawn to the middle,
        // so that it shows how it is turned.
        const float wide = 0.1f, at = 0.1f;
        const QVector3D head, tail(0, 1, 0);
        const QVector3D waist[4] = {{wide, at, 0}, {0, at, wide}, {-wide, at, 0}, {0, at, -wide}};
        for (int i = 0; i < 4; ++i)
            lines << head << waist[i] << waist[i] << waist[(i + 1) % 4] << waist[i] << tail;
        lines << QVector3D(0, at, 0) << waist[1];
    } else if (kind == cameraKind) {
        // A pyramid from the eye to the frame, as wide as the render, no
        // more than two units across; a triangle on top marks which way
        // is up. Without perspective it is a box, as what it sees is.
        const double half = qDegreesToRadians(double(qBound(minFieldOfView, fieldOfView, maxFieldOfView))) / 2;
        float depth = 1.5f;
        float h = parallel ? 0.5f : float(depth * std::tan(half)), w = h * qMax(0.1f, aspect);
        if (const float widest = qMax(w, h); widest > 1) {
            depth /= widest, h /= widest, w /= widest;
        }
        const QVector3D corners[4] = {{-w, -h, -depth}, {w, -h, -depth}, {w, h, -depth}, {-w, h, -depth}};
        for (int i = 0; i < 4; ++i)
            lines << (parallel ? QVector3D(corners[i].x(), corners[i].y(), 0) : QVector3D()) << corners[i] << corners[i] << corners[(i + 1) % 4];
        const QVector3D left(-w * 0.6f, h * 1.15f, -depth), right(w * 0.6f, h * 1.15f, -depth),
            top(0, h * 1.15f + w * 0.5f, -depth);
        lines << left << right << right << top << top << left;
    }
    return lines;
}
