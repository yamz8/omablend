#pragma once

#include <QVector3D>
#include <QVector>
#include <limits>
#include <vector>

// Where two surfaces touch or pass into each other, by their own triangles:
// what `omablend describe` measures hollow, bent and round shapes with, as the
// hull of a bowl or of an L is full where the shape itself is open.

// The triangles of one connected surface, sorted into boxes inside boxes so
// that those near a point or a ray are found without trying them all.
class TriangleTree {
public:
    struct Node {
        QVector3D low, high;
        int first = 0, count = 0; // Of its triangles, when it is a leaf.
        int next = 0;             // Its second child; the first follows it.
    };
    // The triangles sorted, which does for the surface wherever it is put: three
    // points a triangle, by their place in a list, and the boxes, whose extents
    // are left for whoever puts it somewhere.
    struct Order {
        QVector<int> corners;
        std::vector<Node> nodes;
    };
    // The triangles are counter-clockwise as seen from outside.
    static Order sorted(const QVector<QVector3D> &points, const QVector<int> &corners);

    // closed says that the surface has an inside, and inward that it is turned
    // inside out, as a mirrored one is.
    TriangleTree(const QVector<QVector3D> &points, const Order &order, bool closed, bool inward = false);

    bool closed() const { return m_closed; }
    int count() const { return int(m_corners.size() / 3); }
    const QVector3D *triangle(int which) const { return m_corners.constData() + 3 * which; }
    QVector3D normal(int which) const;
    // How much a triangle looks up: 1 is level, 0 upright, below 0 looks down. An
    // open surface has no outside, and looks both ways.
    float looksUp(int which) const;
    float looksDown(int which) const;

    struct Hit {
        float distance = -1; // Below 0 when it misses.
        int triangle = -1;
        bool hits() const { return triangle >= 0; }
    };
    // The first triangle a ray meets within most, from either side; way is of length 1.
    Hit first(const QVector3D &from, const QVector3D &way, float most = std::numeric_limits<float>::infinity()) const;
    // Whether the point is in the solid; never, when the surface is open.
    bool holds(const QVector3D &point) const;
    // How far the point is from the surface, or within when it is farther.
    float distance(const QVector3D &point, float within, int *triangle = nullptr) const;

    const std::vector<Node> &nodes() const { return m_nodes; }

private:
    int crossings(const QVector3D &from, const QVector3D &way) const;

    QVector<QVector3D> m_corners;
    std::vector<Node> m_nodes;
    bool m_closed, m_inward;
};

struct SurfaceContact {
    bool touching = false, overlapping = false;
    // How far one would have to move to come clear, in the way it is least.
    float depth = 0;
    // That way for the first of them, or none where it isn't known.
    QVector3D out;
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

// Whether the one stands or leans on the other from above: somewhere they are
// within reach of each other, the one's underside over a side of the other's
// that is no wall. Only for two that touch and don't overlap.
bool carriedBy(const TriangleTree &one, const TriangleTree &other, float reach);

// How far the mover can fall before any of its underside, not only its lowest
// points, meets the other: infinite when it never does, or not within most.
// Only for two that don't overlap.
float fallOnto(const TriangleTree &mover, const TriangleTree &still, float reach, float most);

// How far one that overlaps the other would have to be raised for all of its
// underside to be over it: infinite when that is most or more, or when the other
// goes right through it.
float riseClear(const TriangleTree &mover, const TriangleTree &still, float reach, float most);
