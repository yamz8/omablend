#pragma once

#include <QColor>
#include <QMatrix4x4>
#include <QPointer>
#include <QQuick3DGeometry>
#include <QSet>
#include <QVariant>
#include <QVector3D>

#include "meshedit.h"
#include "meshes.h"
#include "orbitcamera.h"

class Backend;

// Line drawings for the viewport, each a small Qt Quick 3D geometry drawn
// with an unlit material.

// The ground: a grid on the XZ plane, one line a unit, stronger every fifth,
// with the X and Z axes in their own colors. It fades into the background
// toward its edge, so it reads as a floor rather than a board. Its colors
// are baked into the vertices and opaque, so nothing has to be sorted.
class GroundGridGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QColor foreground READ foreground WRITE setForeground NOTIFY changed)
    Q_PROPERTY(QColor background READ background WRITE setBackground NOTIFY changed)
    Q_PROPERTY(QColor xColor READ xColor WRITE setXColor NOTIFY changed)
    Q_PROPERTY(QColor zColor READ zColor WRITE setZColor NOTIFY changed)

public:
    static constexpr int extent = 24;

    explicit GroundGridGeometry(QQuick3DObject *parent = nullptr);

    QColor foreground() const { return m_foreground; }
    void setForeground(const QColor &color);
    QColor background() const { return m_background; }
    void setBackground(const QColor &color);
    QColor xColor() const { return m_xColor; }
    void setXColor(const QColor &color);
    QColor zColor() const { return m_zColor; }
    void setZColor(const QColor &color);

signals:
    void changed();

private:
    void rebuild();

    QColor m_foreground{"#e6e6e9"}, m_background{"#0e0e10"}, m_xColor{"#f7768e"}, m_zColor{"#7aa2f7"};
};

// A line along one of the scene's axes ("x", "y" or "z") through the local
// origin, long enough to cross the whole view. A direction, when it isn't
// zero, takes the axis's place, for a line along any way at all.
class AxisLineGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QString axis READ axis WRITE setAxis NOTIFY axisChanged)
    Q_PROPERTY(QVector3D direction READ direction WRITE setDirection NOTIFY axisChanged)

public:
    explicit AxisLineGeometry(QQuick3DObject *parent = nullptr);

    QString axis() const { return m_axis; }
    void setAxis(const QString &axis);
    QVector3D direction() const { return m_direction; }
    void setDirection(const QVector3D &direction);

signals:
    void axisChanged();

private:
    void rebuild();

    QString m_axis = "x";
    QVector3D m_direction;
};

// The edges of a box just outside a mesh, marking its object as selected.
// mesh is the PolyMesh the scene's itemMesh role holds. The box is drawn in
// the mesh's own space, under the object's scale, so it is given that scale
// to stay just outside whatever the scale is.
class SelectionBoxGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QVariant mesh READ mesh WRITE setMesh NOTIFY meshChanged)
    Q_PROPERTY(QVector3D objectScale READ objectScale WRITE setObjectScale NOTIFY objectScaleChanged)

public:
    // A box one unit across round the origin, whatever the mesh.
    Q_PROPERTY(bool unit READ unit WRITE setUnit NOTIFY unitChanged)
    bool unit() const { return m_unit; }
    void setUnit(bool unit);
    explicit SelectionBoxGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QVariant mesh() const { return QVariant::fromValue(m_mesh); }
    void setMesh(const QVariant &mesh);
    QVector3D objectScale() const { return m_scale; }
    void setObjectScale(const QVector3D &scale);

signals:
    void meshChanged();
    void objectScaleChanged();
    void unitChanged();

private:
    void rebuild();

    PolyMesh m_mesh;
    QVector3D m_scale{1, 1, 1};
    bool m_unit = false;
    bool m_built = false;
};

// Every edge of a mesh as a line, for the wireframe view: a quad's four
// sides and no diagonal, as the mesh has them. mesh is the PolyMesh the
// scene's itemMesh role holds.
class MeshWireGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QVariant mesh READ mesh WRITE setMesh NOTIFY meshChanged)
    // How many lines it holds, for tests that can't see it drawn.
    Q_PROPERTY(int lineCount READ lineCount NOTIFY meshChanged)

public:
    explicit MeshWireGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QVariant mesh() const { return QVariant::fromValue(m_mesh); }
    void setMesh(const QVariant &mesh);
    int lineCount() const { return m_lines; }

signals:
    void meshChanged();

private:
    PolyMesh m_mesh;
    bool m_built = false;
    int m_lines = 0;
};

// Edit mode's drawing of the edited mesh, one part of it: "wire" is every edge
// (and every vertex, when choosing vertices), "chosen" the selected ones over
// it, "seams" and "sharp" the edges marked as those, and "faces" the selected faces' triangles. A part with a great many
// pieces is compact: its edges are plain lines over the mesh's own vertices, a
// pixel wide, which take a tenth of the memory, and its vertices are left to
// "wirePoints" and "chosenPoints", which are empty otherwise. "wire" itself is
// then empty too, and EditBlocks draws it. Of a curve, "wire" is its path, its
// points and the ends of the handles on show, and "chosen" the lines to those
// and what is chosen; see curve.h. Everything is in the mesh's
// own space and says nothing of the view, so turning the view or moving the
// object rebuilds nothing: editoverlay.vert gives each piece its width on
// screen, from toScene and perPixel.
class EditOverlayGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QObject *scene READ scene WRITE setScene NOTIFY changed)
    Q_PROPERTY(QString part READ part WRITE setPart NOTIFY changed)
    // Where the edited object puts its mesh in the scene.
    Q_PROPERTY(QMatrix4x4 toScene READ toScene NOTIFY changed)
    Q_PROPERTY(bool compact READ compact NOTIFY changed)
    // How many triangles it holds, for tests that can't see it drawn.
    Q_PROPERTY(int triangleCount READ triangleCount NOTIFY changed)

public:
    explicit EditOverlayGeometry(QQuick3DObject *parent = nullptr);

    QObject *scene() const;
    void setScene(QObject *scene);
    QString part() const { return m_part; }
    void setPart(const QString &part);
    QMatrix4x4 toScene() const { return m_toScene; }
    // As many pieces as this are drawn compact.
    static constexpr qsizetype manyPieces = 500000;
    bool compact() const { return m_compact; }
    int triangleCount() const { return m_triangles; }

signals:
    void changed();

private:
    void rebuild();
    void place();
    void drawCurve(const Curve &curve);
    void putPieces(const QVector<QVector3D> &places, const QVector<MeshEdge> &edges, const QVector<int> &squares, QByteArray *corners,
                   QByteArray *indices, const QVector<float> &rooms = {}) const;

    QPointer<Backend> m_backend;
    QString m_part = "wire";
    QMatrix4x4 m_toScene;
    int m_triangles = 0;
    // What it was last built from, to know when nothing it draws has changed.
    PolyMesh m_mesh;
    int m_mode = -1;
    QSet<int> m_vertices, m_faces;
    QSet<MeshEdge> m_edges;
    bool m_empty = true;
    bool m_compact = false;
    // How far each vertex of m_roomsOf is from its nearest neighbour.
    PolyMesh m_roomsOf;
    QVector<float> m_rooms;
};

// A light's or camera's gizmo, the lines gizmoLines() gives (see lights.h),
// in its own space at one unit a gizmoPixels; the viewport scales it to
// keep that size on screen.
class GizmoGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY changed)
    Q_PROPERTY(double spotAngle READ spotAngle WRITE setSpotAngle NOTIFY changed)
    Q_PROPERTY(double fieldOfView READ fieldOfView WRITE setFieldOfView NOTIFY changed)
    // A camera without perspective.
    Q_PROPERTY(bool parallel MEMBER m_parallel WRITE setParallel NOTIFY changed)
    Q_PROPERTY(double aspect READ aspect WRITE setAspect NOTIFY changed)
    // What an area light shines from.
    Q_PROPERTY(double panelWidth MEMBER m_panelWidth WRITE setPanelWidth NOTIFY changed)
    Q_PROPERTY(double panelHeight MEMBER m_panelHeight WRITE setPanelHeight NOTIFY changed)
    Q_PROPERTY(bool panelDisc MEMBER m_panelDisc WRITE setPanelDisc NOTIFY changed)
    // How many lines it holds, for tests that can't see it drawn.
    Q_PROPERTY(int lineCount READ lineCount NOTIFY changed)

public:
    explicit GizmoGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QString kind() const { return m_kind; }
    void setKind(const QString &kind);
    double spotAngle() const { return m_spotAngle; }
    void setSpotAngle(double degrees);
    double fieldOfView() const { return m_fieldOfView; }
    void setFieldOfView(double degrees);
    void setParallel(bool parallel);
    double aspect() const { return m_aspect; }
    void setAspect(double aspect);
    void setPanelWidth(double width);
    void setPanelHeight(double height);
    void setPanelDisc(bool disc);
    int lineCount() const { return m_lines; }

signals:
    void changed();

private:
    void rebuild();

    QString m_kind;
    double m_spotAngle = 45, m_fieldOfView = 50, m_aspect = 16.0 / 9;
    double m_panelWidth = 1, m_panelHeight = 1;
    bool m_panelDisc = false, m_parallel = false;
    int m_lines = 0;
};
