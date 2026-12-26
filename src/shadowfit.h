#pragma once

#include <QHash>
#include <QSet>
#include <QVector3D>
#include <QVector>

struct SceneObject;

// How the shadows are drawn to suit the size of a scene.
//
// Qt Quick 3D takes a unit for a centimetre, and some of its shadows' lengths
// can't be set: a point light casts nothing from what is within one unit of
// it, and a spot from what is within two. The rest (how far a surface must be
// behind another to be in its shadow, and how soft the edge is) are set in
// SceneLights.qml to suit a scene a few units across. A lamp or a grinder
// modelled in metres is a few tenths across, and at those settings it would
// cast no shadow and seem to float.
//
// So a small scene is drawn larger, camera and all, which changes nothing in
// the picture but its shadows, and those lengths are taken down with it. A
// scene whose lights reach four units or more is drawn at its own size with
// the settings as they are.
struct ShadowFit {
    // How many of Qt Quick 3D's units a scene unit is drawn as.
    double scale = 1;
    // What share of the full lengths a sun's shadows take, and each point or
    // spot light's, by the object's id.
    double sun = 1;
    QHash<int, double> lamps;
    // How many times farther behind another a surface must be to be in its
    // sun shadow than in a scene of 30 units or less. One picture covers
    // whatever the camera sees, so in a larger scene each of its dots does
    // too, and a floor would shadow itself in stripes.
    double sunMargin = 1;
    // A ball round every visible mesh, for an eye that can stand anywhere to
    // know how far it must see (see ParallelCamera.qml).
    QVector3D middle;
    double radius = 0;

    bool operator==(const ShadowFit &other) const {
        return scale == other.scale && sun == other.sun && sunMargin == other.sunMargin && lamps == other.lamps
            && middle == other.middle && radius == other.radius;
    }
};

// The share for lengths over this many units: all of it from 4 up, falling
// smoothly below, and in proportion to the length from 1 down.
double shadowShare(double reach);

// What fitShadows() found, kept for the next time: a drag asks at every step,
// and most of the scene hasn't moved.
struct MeshBoxes {
    // An object's box in the scene, kept by its row until it is moved or has
    // another mesh, and its mesh's own, kept while it has that.
    struct Placed {
        // Shares the mesh's own list, so an unchanged one is told by its address.
        QVector<QVector3D> vertices;
        QVector3D position, rotation, scale;
        QVector3D meshLow, meshHigh;
        QVector3D low, high, middle;
    };
    QVector<Placed> placed;
};

// The margin for a scene this many units across: no more past 240, as by then
// the shadow of a small thing would start well away from it.
double shadowMargin(double reach);

// How the scene's shadows fit it, for the objects as shown. A sun's reach is
// the longest side of the box round every visible mesh, as its one shadow
// picture covers them all; a lamp's is how far off the middle of the
// farthest of them is, as its shadows coarsen with the distance from it.
ShadowFit fitShadows(const QVector<SceneObject> &shown, MeshBoxes *boxes);
