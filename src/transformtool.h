#pragma once

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QVector3D>

#include "orbitcamera.h"

class Backend;

// What the viewport does to the scene: picking objects, the point a new one
// lands on, framing, and the modal grab, rotate and scale. QML hands it
// pointer positions in the view's logical pixels and it answers through
// the scene's own calls (select, previewTransform, commitTransform,
// cancelTransform).
class TransformTool : public QObject {
    Q_OBJECT
    Q_PROPERTY(OrbitCamera *camera READ camera WRITE setCamera NOTIFY cameraChanged)
    // The Backend, typed loosely so QML can hand over its context property.
    Q_PROPERTY(QObject *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // "", "grab", "rotate" or "scale", and "", "x", "y" or "z".
    Q_PROPERTY(QString mode READ mode NOTIFY modeChanged)
    Q_PROPERTY(QString axis READ axis NOTIFY modeChanged)
    // Where the object was when the transform began: the line of a locked
    // axis runs through it.
    Q_PROPERTY(QVector3D origin READ origin NOTIFY modeChanged)

public:
    static constexpr float gridStep = 0.25f;
    static constexpr float angleStep = 15;
    static constexpr float scaleStep = 0.1f;

    explicit TransformTool(QObject *parent = nullptr);

    OrbitCamera *camera() const { return m_camera; }
    void setCamera(OrbitCamera *camera);
    QObject *scene() const;
    void setScene(QObject *scene);
    QString mode() const { return m_mode; }
    QString axis() const { return m_axis; }
    QVector3D origin() const { return m_startPosition; }

    // Selects the object under a pixel, or clears the selection when there
    // is none. Returns the id selected, or -1.
    Q_INVOKABLE int pick(const QPointF &pixel);
    // Where a new object lands for a pixel: on the ground under it, raised
    // half a unit so a primitive one unit across stands on the ground.
    Q_INVOKABLE QVector3D dropPoint(const QPointF &pixel) const;
    // Brings the selected object into view, or every object when none is.
    Q_INVOKABLE void frameSelected();

    // Starts transforming the selected object, or switches an active
    // transform to another mode from where it began. The pointer is where
    // the movement is measured from; when it isn't known (the pointer is
    // outside the view), the first move() sets it. Returns false, and does
    // nothing, with nothing selected.
    Q_INVOKABLE bool begin(const QString &mode, const QPointF &pointer, bool pointerKnown = true);
    // The pointer moved: shows the object transformed that far. Snap rounds
    // to the grid, to 15 degrees, or to tenths of the scale.
    Q_INVOKABLE void move(const QPointF &pointer, bool snap = false);
    // Locks to an axis; the axis already locked unlocks.
    Q_INVOKABLE void toggleAxis(const QString &axis);
    Q_INVOKABLE void confirm();
    Q_INVOKABLE void cancel();

signals:
    void cameraChanged();
    void sceneChanged();
    void modeChanged();

private:
    Backend *backend() const;
    void apply();
    void finish();
    void sceneChangedUnderneath();
    QVector3D axisVector() const;

    QPointer<OrbitCamera> m_camera;
    QPointer<Backend> m_backend;
    QString m_mode;
    QString m_axis;
    int m_id = -1;
    QVector3D m_startPosition, m_startRotation, m_startScale;
    QPointF m_startPointer, m_pointer;
    bool m_pointerKnown = false;
    bool m_snap = false;
    // The rotate mode's angle about the object's center on screen, counted
    // through whole turns, and the last angle it was measured at.
    double m_turned = 0;
    double m_lastAngle = 0;
};
