#pragma once

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QMatrix4x4>
#include <QVector3D>
#include <QVector>

#include "backend.h"
#include "meshes.h"
#include "orbitcamera.h"

class Backend;

// What the viewport does to the scene: picking objects, alone, toggled, or
// in a box, the point a new one lands on, framing, and the modal grab,
// rotate and scale of every selected object together, about their shared
// centre. QML hands it pointer positions in the view's logical pixels and
// it answers through the scene's own calls (select, previewTransforms,
// commitTransforms, cancelTransforms).
//
// In edit mode the same grab, rotate and scale move the selected elements
// of the edited mesh instead, about their centre and along the scene's
// axes, through previewMesh(); and it picks elements and extrudes.
class TransformTool : public QObject {
    Q_OBJECT
    Q_PROPERTY(OrbitCamera *camera READ camera WRITE setCamera NOTIFY cameraChanged)
    // The Backend, typed loosely so QML can hand over its context property.
    Q_PROPERTY(QObject *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // "", "grab", "rotate" or "scale", and "", "x", "y", "z", or "normal"
    // for the way extruded faces face.
    Q_PROPERTY(QString mode READ mode NOTIFY modeChanged)
    Q_PROPERTY(QString axis READ axis NOTIFY modeChanged)
    // Where the selected objects' centre (the middle of their positions),
    // or the selected elements' centre, was when the transform began: the
    // line of a locked axis runs through it, along axisDirection (zero when
    // no axis is locked).
    Q_PROPERTY(QVector3D origin READ origin NOTIFY modeChanged)
    Q_PROPERTY(QVector3D axisDirection READ axisVector NOTIFY modeChanged)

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
    QVector3D axisVector() const;

    // Selects the object under a pixel alone, or clears the selection when
    // there is none; with toggle, adds it to the selection or takes it out,
    // and a click on nothing changes nothing. Returns the object's id, or -1.
    Q_INVOKABLE int pick(const QPointF &pixel, bool toggle = false);
    // The visible object under a pixel, or -1, selecting nothing.
    Q_INVOKABLE int objectAt(const QPointF &pixel) const;
    // Selects what a box dragged between two pixels takes in (see
    // objectsInRect()), alone or, with extend, added to the selection.
    // Returns how many it took in.
    Q_INVOKABLE int boxSelect(const QPointF &from, const QPointF &to, bool extend = false);
    // Where a new object lands for a pixel: on the ground under it, raised
    // half a unit so a primitive one unit across stands on the ground.
    Q_INVOKABLE QVector3D dropPoint(const QPointF &pixel) const;
    // Brings the selected objects into view, or every visible object when
    // none is; in edit mode the selected elements, or the whole mesh.
    Q_INVOKABLE void frameSelected();
    Q_INVOKABLE void frameAll();
    // Edit mode: selects the element under a pixel in the element mode, or,
    // with toggle, adds or removes it. A click on nothing clears the
    // selection unless toggling. Returns the element's number or -1.
    Q_INVOKABLE int pickElement(const QPointF &pixel, bool toggle = false);
    // Edit mode: extrudes the selection and starts moving it, locked along
    // the way the faces face (free for edges), all one step. Returns false,
    // with nothing done, when there is nothing to extrude.
    Q_INVOKABLE bool extrude(const QPointF &pointer, bool pointerKnown = true);

    // Starts transforming the selected objects (in edit mode, the selected
    // elements), or switches an active transform to another mode from where
    // it began. The pointer is where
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
    void frameObjects(const QVector<SceneObject> &objects);
    Backend *backend() const;
    void apply();
    void finish();
    void sceneChangedUnderneath();
    void applyToMesh(const QVector3D &delta, const QQuaternion &turn, float factor);
    QList<int> transformedIds() const;

    QPointer<OrbitCamera> m_camera;
    QPointer<Backend> m_backend;
    QString m_mode;
    QString m_axis;
    // The object in edit mode, or the objects transformed together, in
    // list order, each with where it began; and their centre.
    int m_id = -1;
    QVector<ObjectPlacement> m_starts;
    QVector3D m_startPosition;
    // An edit-mode transform: the mesh as it began, the vertices it moves,
    // and the object's placement, which can't change meanwhile.
    bool m_edit = false;
    PolyMesh m_startMesh;
    QVector<int> m_vertices;
    QMatrix4x4 m_placement;
    // The direction of the "normal" axis, in the scene.
    QVector3D m_normal;
    QPointF m_startPointer, m_pointer;
    bool m_pointerKnown = false;
    bool m_snap = false;
    // The rotate mode's angle about the object's center on screen, counted
    // through whole turns, and the last angle it was measured at.
    double m_turned = 0;
    double m_lastAngle = 0;
};
