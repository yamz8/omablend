#pragma once

#include <QVector3D>
#include <QVector>
#include <vector>

// Where two surfaces touch or pass into each other, by their own triangles:
// what `omablend describe` measures hollow, bent and round shapes with, as the
// hull of a bowl or of an L is full where the shape itself is open.

// The triangles of one connected surface, sorted into boxes inside boxes so
// that those near a point or a ray are found without trying them all.
class TriangleTree {
public:
    // Three corners a triangle, counter-clockwise as seen from outside.
    // closed says that the surface has an inside.
    TriangleTree(QVector<QVector3D> corners, bool closed);

    bool closed() const { return m_closed; }
    int count() const { return int(m_corners.size() / 3); }
    const QVector3D *triangle(int which) const { return m_corners.constData() + 3 * which; }
    QVector3D normal(int which) const;

    struct Hit {
        float distance = -1; // Below 0 when it misses.
        int triangle = -1;
        bool hits() const { return triangle >= 0; }
    };
    // The first triangle a ray meets, from either side; way is of length 1.
    Hit first(const QVector3D &from, const QVector3D &way) const;
    // Whether the point is in the solid; never, when the surface is open.
    bool holds(const QVector3D &point) const;
    // How far the point is from the surface, or within when it is farther.
    float distance(const QVector3D &point, float within, int *triangle = nullptr) const;

    struct Node {
        QVector3D low, high;
        int first = 0, count = 0; // Of its triangles, when it is a leaf.
        int next = 0;             // Its second child; the first follows it.
    };
    const std::vector<Node> &nodes() const { return m_nodes; }

private:
    int crossings(const QVector3D &from, const QVector3D &way) const;

    QVector<QVector3D> m_corners;
    std::vector<Node> m_nodes;
    bool m_closed;
};

struct SurfaceContact {
    bool touching = false, overlapping = false;
    // How far one would have to move to come clear, in the way it is least.
    float depth = 0;
    // The box round where they meet.
    QVector3D low, high;
};

// Two surfaces touch when some part of them is within reach, and overlap when
// some part of one is deeper than reach inside the other, or, for a surface
// with no inside, when it passes through by more than that.
SurfaceContact contactOf(const TriangleTree &a, const TriangleTree &b, float reach);

// How far the mover can fall straight down, or rise, before it meets the
// other: about 0 when it stands on it, below 0 by how deep its foremost points
// are sunk into it. Only those count, the ones within reach of its lowest (or
// highest). False when none of the other is in its way.
bool dropOnto(const TriangleTree &mover, const TriangleTree &still, float reach, float *drop, bool upwards = false);
