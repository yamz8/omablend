#pragma once

#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QPointer>
#include <QQuickItem>
#include <QQuickWindow>
#include <QVariantList>
#include <memory>
#include <vector>

#include "backend.h"
#include "orbitcamera.h"
#include "sculpt.h"

// The brushes of the window's sculpt mode. QML hands it the pointer in the
// view's logical pixels, and it draws strokes with the Sculptor, the very one
// that the operation `sculpt` works with: lastStroke() is that operation's
// stroke, which gives the same shape.
//
// While a stroke is drawn nothing is stored. shifted() says which points to show
// elsewhere, and MeshGeometry shows them. When it ends the scene gets the new
// mesh, as one step.
//
// It is an Item so that its work is done once before each frame, however many
// times the pointer has moved since the last: all the places it went through
// are taken in, but the surface is worked out once.
class SculptTool : public QQuickItem {
    Q_OBJECT
    Q_PROPERTY(OrbitCamera *camera READ camera WRITE setCamera NOTIFY cameraChanged)
    Q_PROPERTY(QObject *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // The brush chosen, and the one at work, which is smooth while Shift is held.
    Q_PROPERTY(QString brush READ brush WRITE setBrush NOTIFY brushChanged)
    Q_PROPERTY(QString working READ working NOTIFY brushChanged)
    Q_PROPERTY(QStringList brushes READ brushes CONSTANT)
    // How far it reaches, in pixels, and how strongly it works, 0 to 1, which
    // each brush has for itself.
    Q_PROPERTY(double size READ size WRITE setSize NOTIFY brushChanged)
    Q_PROPERTY(double strength READ strength WRITE setStrength NOTIFY brushChanged)
    // The axes of the object it works across: "", "x", "xy" and so on.
    Q_PROPERTY(QString mirror READ mirror WRITE setMirror NOTIFY brushChanged)
    // Whether a stroke is being drawn, and whether "size" or "strength" is being
    // dragged out, or "".
    Q_PROPERTY(bool stroking READ stroking NOTIFY stateChanged)
    Q_PROPERTY(QString adjusting READ adjusting NOTIFY stateChanged)
    // The brush's edge as it lies on the surface, in the view's pixels, and
    // whether it does lie there. With nothing under it it is a plain circle.
    Q_PROPERTY(QVariantList ring READ ring NOTIFY ringChanged)
    Q_PROPERTY(QPointF ringMiddle READ ringMiddle NOTIFY ringChanged)
    Q_PROPERTY(bool onSurface READ onSurface NOTIFY ringChanged)
    // The mesh worked on: its faces and points, whether some are held by a
    // mask, and the size a remesh of it has when none is said.
    Q_PROPERTY(int faceCount READ faceCount NOTIFY meshChanged)
    Q_PROPERTY(int pointCount READ pointCount NOTIFY meshChanged)
    Q_PROPERTY(bool masked READ masked NOTIFY meshChanged)
    Q_PROPERTY(double usualSize READ usualSize NOTIFY meshChanged)
    // What a person should know of this object before sculpting it: "modifiers",
    // "skin", "curve", "text", "blend", "parts", "texture", "shapes"; or "flat", when its
    // scale is 0 along an axis and there is nothing to sculpt.
    Q_PROPERTY(QStringList notes READ notes NOTIFY meshChanged)

public:
    static constexpr double leastSize = 4, mostSize = 500;

    explicit SculptTool(QQuickItem *parent = nullptr);
    ~SculptTool() override;

    OrbitCamera *camera() const { return m_camera; }
    void setCamera(OrbitCamera *camera);
    QObject *scene() const { return m_backend; }
    void setScene(QObject *scene);
    QString brush() const { return brushName(m_brush); }
    void setBrush(const QString &name);
    QString working() const { return brushName(m_shift ? Brush::Smooth : m_brush); }
    QStringList brushes() const { return brushNames(); }
    double size() const { return m_size; }
    void setSize(double size);
    double strength() const { return strengthOf(m_shift ? Brush::Smooth : m_brush); }
    void setStrength(double strength);
    QString mirror() const;
    void setMirror(const QString &axes);
    bool stroking() const { return m_stroking; }
    QString adjusting() const { return m_adjusting; }
    QVariantList ring() const { return m_ring; }
    QPointF ringMiddle() const { return m_ringMiddle; }
    bool onSurface() const { return m_onSurface; }
    int faceCount() const { return m_sculptor ? int(m_from.faces.size()) : 0; }
    int pointCount() const { return m_sculptor ? int(m_from.vertices.size()) : 0; }
    bool masked() const;
    double usualSize() const { return m_usualSize; }
    QStringList notes() const { return m_notes; }

    // How hard a pen is pressed, 0 to 1, and 1 for a mouse. Read off the window's
    // own events: a pointer handler would take the pen's moves for itself, and
    // the mouse's that Qt makes of them would never come.
    Q_INVOKABLE double pressure() const { return m_pressure; }
    // Where the pointer is, with no button held; and that it has left.
    Q_INVOKABLE void hover(const QPointF &pixel, bool shift = false);
    Q_INVOKABLE void leave();
    // A stroke. press() is false, with nothing begun, where there is no surface
    // under the pointer, or where it is too coarse for the brush, which
    // refused() says. Ctrl turns the brush round and Shift smooths, as they are
    // when it is pressed. pressure is a pen's, and 1 for a mouse.
    Q_INVOKABLE bool press(const QPointF &pixel, bool invert = false, bool shift = false, double pressure = 1);
    Q_INVOKABLE void move(const QPointF &pixel, double pressure = 1);
    Q_INVOKABLE void release();
    // Puts back what the stroke, or the dragging of a size, has done.
    Q_INVOKABLE void cancel();
    // Drags out "size" or "strength" with no button held, from where the pointer
    // is, until confirm() or cancel().
    Q_INVOKABLE void adjust(const QString &what, const QPointF &pixel);
    Q_INVOKABLE void adjustTo(const QPointF &pixel);
    Q_INVOKABLE void confirm();
    // Does now what waits for the next frame.
    Q_INVOKABLE void bringUpToDate();

    // The mesh made anew, each one step. They answer "" or why not: "open",
    // "fine" (too many faces), "coarse", "few" (it has no more than that),
    // "flat" (its scale leaves it no shape).
    Q_INVOKABLE QString remesh(double size);
    Q_INVOKABLE QString simplify(int faces);
    Q_INVOKABLE void clearMask();

    // For MeshGeometry: where a point shows and how much it is held, and whether
    // the points shifted() tells of are where they were and only held otherwise.
    QVector3D placeOf(int vertex) const;
    float heldAt(int vertex) const;
    bool masking() const { return m_masking; }
    // The last stroke as the operation `sculpt` takes it, and its mirror.
    QJsonObject lastStroke() const { return m_lastStroke; }

signals:
    void cameraChanged();
    void sceneChanged();
    void brushChanged();
    void stateChanged();
    void ringChanged();
    void meshChanged();
    // "coarse": the points are farther apart than the brush is wide. "flat": the
    // object's scale leaves it no shape.
    void refused(const QString &why);
    void shifted(const std::vector<int> &vertices);

protected:
    void updatePolish() override { bringUpToDate(); }
    void itemChange(ItemChange change, const ItemChangeData &data) override;
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    struct Place {
        QPointF pixel;
        float pressure;
    };
    double strengthOf(Brush brush) const;
    void later();
    void sync();
    void drop();
    void drawWaiting();
    void place(const QPointF &pixel, float pressure);
    void drawRing();
    void tell(const std::vector<int> &vertices);
    Sculptor::Hit under(const QPointF &pixel) const;
    QString remade(const struct Remeshed &made, const PolyMesh &mesh);

    QPointer<OrbitCamera> m_camera;
    QPointer<Backend> m_backend;
    QPointer<QQuickWindow> m_window;
    double m_pressure = 1;
    Brush m_brush = Brush::Draw;
    double m_size = 50;
    QMap<Brush, double> m_strengths;
    int m_mirror = 0;
    bool m_shift = false;

    // What the sculptor was made from: the stored mesh and the scale it shows at.
    std::unique_ptr<Sculptor> m_sculptor;
    int m_id = -1;
    PolyMesh m_from;
    QVector3D m_scale{1, 1, 1};
    double m_usualSize = 0.02;
    QStringList m_notes;
    bool m_stale = true;
    bool m_masking = false;

    // The stroke: the places settled so far, about evenly apart, then where the
    // pointer is.
    bool m_stroking = false, m_ending = false;
    Stroke m_stroke;
    std::vector<Place> m_waiting;
    Place m_settled{};
    QVector<QVector3D> m_places;
    QVector<float> m_pressures;
    bool m_tail = false; // Whether the last of them is only where the pointer is.
    QVector3D m_grabbed; // In the scene, and how much a pixel is there.
    float m_perPixel = 0;
    bool m_pen = false;
    QJsonObject m_lastStroke;

    QString m_adjusting;
    double m_adjustedFrom = 0;
    QPointF m_adjustMiddle, m_adjustStart;

    QPointF m_pointer;
    bool m_pointerKnown = false;
    QVariantList m_ring;
    QPointF m_ringMiddle;
    bool m_onSurface = false;
};
