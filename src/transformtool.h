#pragma once

#include <QObject>
#include <QPointF>
#include <QPointer>
#include <QMatrix4x4>
#include <QVector3D>
#include <QVector>
#include <optional>

#include "backend.h"
#include "meshedit.h"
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
    // "", "grab", "rotate" or "scale", or for a curve's points "size", how
    // thick it is there, or "tilt"; and "", "x", "y", "z", or "normal"
    // for the way extruded faces face.
    Q_PROPERTY(QString mode READ mode NOTIFY modeChanged)
    Q_PROPERTY(QString axis READ axis NOTIFY modeChanged)
    // Where the selected objects' centre (the middle of their positions),
    // or the selected elements' centre, was when the transform began: the
    // line of a locked axis runs through it, along axisDirection (zero when
    // no axis is locked).
    Q_PROPERTY(QVector3D origin READ origin NOTIFY modeChanged)
    Q_PROPERTY(QVector3D axisDirection READ axisVector NOTIFY modeChanged)
    // The exact amount typed so far ("-1.5"): units for a grab, degrees for
    // a rotation, times for a scale. Empty while the pointer decides.
    Q_PROPERTY(QString typed READ typed NOTIFY typedChanged)
    // How wide the inset or bevel is, in scene units, and how many segments
    // the bevel has or loops the cut makes; typing in a cut sets that.
    Q_PROPERTY(double amount READ amount NOTIFY typedChanged)
    Q_PROPERTY(int pieces READ pieces NOTIFY typedChanged)

public:
    static constexpr float gridStep = 0.25f;
    static constexpr float angleStep = 15;
    static constexpr float scaleStep = 0.1f;
    static constexpr float shapeStep = 0.05f;

    explicit TransformTool(QObject *parent = nullptr);

    OrbitCamera *camera() const { return m_camera; }
    void setCamera(OrbitCamera *camera);
    QObject *scene() const;
    void setScene(QObject *scene);
    QString mode() const { return m_mode; }
    QString axis() const { return m_axis; }
    QVector3D origin() const { return m_startPosition; }
    QVector3D axisVector() const;
    QString typed() const { return m_typed; }
    double amount() const { return m_amount; }
    int pieces() const { return m_pieces; }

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
    // Whether the curve's control under the pixel is chosen already.
    Q_INVOKABLE bool isChosen(const QPointF &pixel) const;
    // Edit mode, on a curve: puts a point on the path where it runs under the
    // pixel, or after its end where nothing does, as far from the eye as that
    // end is, and chooses it. False when there is no curve, or no such place.
    Q_INVOKABLE bool addCurvePoint(const QPointF &pixel);
    // Edit mode: extrudes the selection and starts moving it, locked along
    // the way the faces face (free for edges), all one step. Returns false,
    // with nothing done, when there is nothing to extrude.
    Q_INVOKABLE bool extrude(const QPointF &pointer, bool pointerKnown = true);

    // Edit mode's shaping tools, each driven by the pointer and typed amounts
    // as a transform is: "inset" draws a border inside the selected faces,
    // wider as the pointer nears their middle; "bevel" cuts the selected
    // edges back, wider as it leaves theirs; and "cut" cuts across the ring
    // of quads at the one selected edge, or else the edge under the pointer,
    // sliding along it. Returns false, with nothing done, where there is
    // nothing that can be shaped so.
    Q_INVOKABLE bool shape(const QString &mode, const QPointF &pointer, bool pointerKnown = true);
    // More (or, below 0, fewer) of a bevel's segments or a cut's loops.
    Q_INVOKABLE void adjust(int steps);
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
    // A key of a typed amount: a digit, "." (or ","), "-" to turn it the
    // other way at any time, or "back". From the first digit the amount is
    // the one typed, wherever the pointer goes. A grab with no axis locked
    // goes along X, as a number needs one; edit mode's scale may be 0, which
    // flattens, but objects keep a size, and nothing scales by less than 0.
    Q_INVOKABLE void type(const QString &key);
    Q_INVOKABLE void confirm();
    Q_INVOKABLE void cancel();

signals:
    void cameraChanged();
    void sceneChanged();
    void modeChanged();
    void typedChanged();

private:
    void frameObjects(const QVector<SceneObject> &objects);
    Backend *backend() const;
    void apply();
    std::optional<float> typedAmount() const;
    bool shaping() const { return m_mode == "inset" || m_mode == "bevel" || m_mode == "cut"; }
    bool applyShape();
    void setTyped(const QString &typed);
    void finish();
    void sceneChangedUnderneath();
    void showStart();
    void applyToSection(float factor, float degrees);
    void applyToMesh(const QVector3D &delta, const QQuaternion &turn, float factor);
    QList<int> transformedIds() const;

    QPointer<OrbitCamera> m_camera;
    QPointer<Backend> m_backend;
    QString m_mode;
    QString m_axis;
    QString m_typed;
    // A shaping tool's own: what it works on, and what it last gave.
    QSet<int> m_shapeFaces;
    QSet<MeshEdge> m_shapeEdges;
    MeshEdge m_cutEdge;
    float m_amount = 0;
    int m_pieces = 1;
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
