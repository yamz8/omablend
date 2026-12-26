#pragma once

#include <QQuaternion>
#include <QVector3D>
#include <QVector>
#include <limits>
#include <memory>
#include <vector>

#include "backend.h"
#include "trianglecontact.h"

// How high the ground is: the surfaces of some objects as they are drawn, asked
// from above at one place or thousands. What is stood on it and what walks over
// it goes by this, and so does `omablend describe --at`.
class Ground {
public:
    struct Spot {
        double height = 0;
        QVector3D normal{0, 1, 0}; // Up, whichever way its face looks.
        int row = -1;              // Of the object, or -1 where there is nothing.
        bool found() const { return row >= 0; }
    };

    // shown is the scene as a frame has it, and rows those of it that are the ground.
    Ground(const QVector<SceneObject> &shown, const QVector<int> &rows);
    bool isEmpty() const { return m_surfaces.empty(); }
    // The highest surface at a place. A bridge hides what goes under it.
    Spot at(double x, double z) const;
    // No lower than all of it over a rectangle, and seldom by more than a triangle or two;
    // below every height where there is nothing.
    double topOver(float x0, float x1, float z0, float z1) const;

private:
    struct Surface {
        int row;
        std::unique_ptr<TriangleTree> tree;
    };
    std::vector<Surface> m_surfaces;
    float m_top = 0, m_size = 1;
};

// The way the ground lies under some places: how much it rises along X and along Z.
struct GroundSlope {
    double x = 0, z = 0;
    // Whether the places are on both sides of an edge, as on the nose of a stair,
    // where no one slope is that of the ground.
    bool edge = false;
    // How many of the places have ground under them.
    int found = 0;
    // The turn from upright to square on it, of most degrees at most.
    QQuaternion turn(double most) const;
};
GroundSlope slopeUnder(const Ground &ground, const QVector<QVector3D> &places);

// The points of an object as drawn, where they are in the scene. Not all of a fine
// one, but some evenly over it, and between those of a coarse one as well, so that
// a rock under the middle of a crate is felt.
QVector<QVector3D> pointsOver(const SceneObject &object, int most = 1500);
