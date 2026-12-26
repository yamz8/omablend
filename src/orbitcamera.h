#pragma once

#include <QObject>
#include <QPointF>
#include <QQuaternion>
#include <QRectF>
#include <QVector3D>

// A half-line in scene coordinates: origin + t * direction for t >= 0.
struct Ray {
    QVector3D origin;
    QVector3D direction; // Unit length.
};

// The viewport's camera as numbers: it circles a target at a distance, turned
// by yaw about the scene's Y axis and tilted by pitch. The Qt Quick 3D camera
// binds its position, rotation and field of view to it, so the ray through a
// pixel computed here is the one Qt Quick 3D draws along, with or without a
// GPU, and picking and transforms can be tested without rendering anything.
class OrbitCamera : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVector3D target READ target WRITE setTarget NOTIFY changed)
    // Degrees. Yaw 0 looks along -Z; pitch -90 looks straight down.
    Q_PROPERTY(double yaw READ yaw WRITE setYaw NOTIFY changed)
    Q_PROPERTY(double pitch READ pitch WRITE setPitch NOTIFY changed)
    Q_PROPERTY(double distance READ distance WRITE setDistance NOTIFY changed)
    // The vertical field of view in degrees, as PerspectiveCamera takes it.
    // Looking through a scene camera it is wider than the camera's own, so
    // the render's frame fits in the view with a margin.
    Q_PROPERTY(double fieldOfView READ fieldOfView NOTIFY changed)
    // Looking through a scene camera without perspective: how many scene units
    // the view shows from top to bottom, as much more than the camera's own as
    // the margin is. 0 in any view with perspective.
    Q_PROPERTY(double parallelHeight READ parallelHeight NOTIFY changed)
    // The size of the view in logical pixels, which rays and panning need.
    Q_PROPERTY(double viewWidth READ viewWidth WRITE setViewWidth NOTIFY viewSizeChanged)
    Q_PROPERTY(double viewHeight READ viewHeight WRITE setViewHeight NOTIFY viewSizeChanged)
    Q_PROPERTY(QVector3D position READ position NOTIFY changed)
    Q_PROPERTY(QQuaternion rotation READ rotation NOTIFY changed)
    // Looking through a scene camera: the view is the camera's, and frameRect
    // is the render's rectangle in the view's pixels (empty otherwise).
    Q_PROPERTY(bool lookingThrough READ lookingThrough NOTIFY changed)
    Q_PROPERTY(QRectF frameRect READ frameRect NOTIFY changed)

public:
    static constexpr double minDistance = 0.5;
    static constexpr double maxDistance = 200;
    static constexpr double freeFieldOfView = 50;
    // How much of the view the render's frame fills, at most, looking
    // through a camera, so its edges show.
    static constexpr double frameFill = 0.9;

    explicit OrbitCamera(QObject *parent = nullptr);

    QVector3D target() const { return m_target; }
    void setTarget(const QVector3D &target);
    double yaw() const { return m_yaw; }
    void setYaw(double yaw);
    double pitch() const { return m_pitch; }
    void setPitch(double pitch);
    double distance() const { return m_distance; }
    void setDistance(double distance);
    double fieldOfView() const;
    double parallelHeight() const;
    double viewWidth() const { return m_width; }
    void setViewWidth(double width);
    double viewHeight() const { return m_height; }
    void setViewHeight(double height);

    QVector3D position() const;
    QQuaternion rotation() const;
    // The camera's own axes in the scene.
    QVector3D forward() const { return rotation().rotatedVector({0, 0, -1}); }
    QVector3D right() const { return rotation().rotatedVector({1, 0, 0}); }
    QVector3D up() const { return rotation().rotatedVector({0, 1, 0}); }

    // How far off a point is along the line of sight to it, and the ray that
    // goes along that: from the eye, or without perspective from the plane it
    // is in, square to it.
    float distanceTo(const QVector3D &point) const;
    Ray rayTo(const QVector3D &point) const;

    // The ray from the camera through a point of the view, in logical pixels
    // from its top left corner.
    Ray ray(const QPointF &pixel) const;
    // Where a scene point lands in the view, in logical pixels; ok is false
    // for a point behind the camera.
    QPointF project(const QVector3D &point, bool *ok = nullptr) const;
    // Where the ray through a pixel meets the ground (y = 0). A ray that
    // misses it, or meets it very far away, gives the point that far out in
    // the ray's direction instead, so the answer is always somewhere sane.
    QVector3D groundPoint(const QPointF &pixel) const;

    // Mouse gestures, in pixels moved and wheel notches.
    Q_INVOKABLE void orbit(double dx, double dy);
    Q_INVOKABLE void pan(double dx, double dy);
    Q_INVOKABLE void zoom(double notches);
    // The first view: from the front right, a little above, looking at the
    // origin. view() takes "front", "right" or "top" and keeps the target.
    Q_INVOKABLE void reset();
    Q_INVOKABLE void view(const QString &name);
    // Looks at a sphere so all of it is in view, keeping the direction.
    Q_INVOKABLE void frame(const QVector3D &center, double radius);

    // Looks through a camera at a place and turning (Euler degrees, as a
    // Node's), with its vertical field of view, rendering at an aspect of
    // width over height. Called again as the camera moves. Anything that
    // moves the view (orbit, pan, zoom, the views, framing) leaves it, and
    // the free view carries on from where the camera was, looking the same
    // way at a point as far off as the free view's target was. The free view
    // always has perspective: after a camera without it, it stands as far from
    // what the free view last looked at as shows as much of it.
    // parallelHeight is the scene units such a camera shows from top to
    // bottom, or 0.
    Q_INVOKABLE void lookThrough(const QVector3D &position, const QVector3D &rotation, double fieldOfView, double aspect,
                                 double parallelHeight = 0);
    Q_INVOKABLE void leave();
    bool lookingThrough() const { return m_looking; }
    QRectF frameRect() const;
    // How long a scene unit at a point is on screen, in pixels' worth of
    // scene units: what a thing of a constant size on screen is scaled by.
    Q_INVOKABLE double unitsPerPixel(const QVector3D &point) const;

signals:
    void changed();
    void viewSizeChanged();

private:
    QVector3D m_target;
    double m_yaw = 0;
    double m_pitch = 0;
    double m_distance = 10;
    double m_width = 800;
    double m_height = 600;

    // The camera looked through.
    bool m_looking = false;
    QVector3D m_lookPosition;
    QQuaternion m_lookRotation;
    double m_lookFieldOfView = freeFieldOfView;
    double m_lookAspect = 16.0 / 9;
    double m_lookHeight = 0; // Without perspective.
    // How much larger the view is than the camera's frame, up and down.
    double viewOverFrame() const;
    // Half as high as the view is at that depth, in scene units.
    double halfHeightAt(double depth) const;
    // The tangent of half the camera's own vertical field of view, and of
    // the view's, which is wider when the frame needs room.
    double lookHalfTangent() const;
    double viewHalfTangent() const;
};
