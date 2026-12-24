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

    bool operator==(const ShadowFit &other) const {
        return scale == other.scale && sun == other.sun && lamps == other.lamps;
    }
};

// The share for lengths over this many units: all of it from 4 up, falling
// smoothly below, and in proportion to the length from 1 down.
double shadowShare(double reach);

// What fitShadows() found, kept for the next time: a drag asks at every step,
// and most of the scene hasn't moved.
class MeshBoxes {
public:
    struct Box {
        QVector3D low, high;
    };
    // The box round a mesh, worked out once for all that share it.
    Box of(const QVector<QVector3D> &vertices);
    // An object's box in the scene, kept by its row until it is moved or has
    // another mesh.
    struct Placed {
        QVector<QVector3D> vertices;
        QVector3D position, rotation, scale;
        QVector3D low, high, middle;
    };
    QVector<Placed> placed;

private:
    struct Kept {
        // Shares the mesh's own list, so an unchanged one is told by its address.
        QVector<QVector3D> vertices;
        Box box;
    };
    QHash<const void *, Kept> m_kept;
};

// How the scene's shadows fit it, for the objects as shown. A sun's reach is
// the longest side of the box round every visible mesh, as its one shadow
// picture covers them all; a lamp's is how far off the middle of the
// farthest of them is, as its shadows coarsen with the distance from it.
ShadowFit fitShadows(const QVector<SceneObject> &shown, MeshBoxes *boxes);
