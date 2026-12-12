#pragma once

#include <QColor>
#include <QQuick3DGeometry>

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
// origin, long enough to cross the whole view.
class AxisLineGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QString axis READ axis WRITE setAxis NOTIFY axisChanged)

public:
    explicit AxisLineGeometry(QQuick3DObject *parent = nullptr);

    QString axis() const { return m_axis; }
    void setAxis(const QString &axis);

signals:
    void axisChanged();

private:
    void rebuild();

    QString m_axis = "x";
};

// The edges of a box just outside a primitive, marking it as selected.
class SelectionBoxGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY kindChanged)

public:
    explicit SelectionBoxGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QString kind() const { return m_kind; }
    void setKind(const QString &kind);

signals:
    void kindChanged();

private:
    QString m_kind;
};
