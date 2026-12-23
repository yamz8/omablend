#pragma once

#include <QColor>
#include <QPointer>
#include <QQuick3DGeometry>
#include <QVariant>
#include <QVector3D>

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
    explicit SelectionBoxGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QVariant mesh() const { return QVariant::fromValue(m_mesh); }
    void setMesh(const QVariant &mesh);
    QVector3D objectScale() const { return m_scale; }
    void setObjectScale(const QVector3D &scale);

signals:
    void meshChanged();
    void objectScaleChanged();

private:
    void rebuild();

    PolyMesh m_mesh;
    QVector3D m_scale{1, 1, 1};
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

// Edit mode drawn over the edited object, in the scene's own space: its
// edges and, in vertex mode, its vertices as "wire", or the selected faces
// as "faces" for a see-through tint. Edges and vertices keep a width on
// screen however far away they are, and everything is lifted a hair toward
// the camera so it sits on the faces rather than in them. Selected elements
// take selectedColor, the rest color. It follows the scene and the camera
// by itself.
class EditOverlayGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QObject *scene READ scene WRITE setScene NOTIFY changed)
    Q_PROPERTY(OrbitCamera *camera READ camera WRITE setCamera NOTIFY changed)
    Q_PROPERTY(QString part READ part WRITE setPart NOTIFY changed)
    Q_PROPERTY(QColor color READ color WRITE setColor NOTIFY changed)
    Q_PROPERTY(QColor selectedColor READ selectedColor WRITE setSelectedColor NOTIFY changed)
    // How many triangles it holds, for tests that can't see it drawn.
    Q_PROPERTY(int triangleCount READ triangleCount NOTIFY changed)

public:
    // Widths on screen in logical pixels.
    static constexpr double edgeWidth = 1.5;
    static constexpr double selectedEdgeWidth = 2.5;
    static constexpr double vertexSize = 5;
    static constexpr double selectedVertexSize = 7;

    explicit EditOverlayGeometry(QQuick3DObject *parent = nullptr);

    QObject *scene() const;
    void setScene(QObject *scene);
    OrbitCamera *camera() const { return m_camera; }
    void setCamera(OrbitCamera *camera);
    QString part() const { return m_part; }
    void setPart(const QString &part);
    QColor color() const { return m_color; }
    void setColor(const QColor &color);
    QColor selectedColor() const { return m_selectedColor; }
    void setSelectedColor(const QColor &color);
    int triangleCount() const { return m_triangles; }

signals:
    void changed();

private:
    void rebuild();

    QPointer<Backend> m_backend;
    QPointer<OrbitCamera> m_camera;
    QString m_part = "wire";
    QColor m_color{"#101014"}, m_selectedColor{"#FFD60A"};
    int m_triangles = 0;
};

// A light's or camera's gizmo, the lines gizmoLines() gives (see lights.h),
// in its own space at one unit a gizmoPixels; the viewport scales it to
// keep that size on screen.
class GizmoGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY changed)
    Q_PROPERTY(double spotAngle READ spotAngle WRITE setSpotAngle NOTIFY changed)
    Q_PROPERTY(double fieldOfView READ fieldOfView WRITE setFieldOfView NOTIFY changed)
    Q_PROPERTY(double aspect READ aspect WRITE setAspect NOTIFY changed)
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
    double aspect() const { return m_aspect; }
    void setAspect(double aspect);
    int lineCount() const { return m_lines; }

signals:
    void changed();

private:
    void rebuild();

    QString m_kind;
    double m_spotAngle = 45, m_fieldOfView = 50, m_aspect = 16.0 / 9;
    int m_lines = 0;
};
