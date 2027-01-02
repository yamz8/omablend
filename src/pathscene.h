#pragma once

#include <QMatrix4x4>
#include <QQuaternion>
#include <QRectF>
#include <QVector>
#include <memory>
#include <optional>

#include "backend.h"
#include "environment.h"
#include "hair.h"
#include "pathgrains.h"
#include "texcoords.h"

// A scene as the traced render takes it: finished shapes with where they are
// and what they are made of, and nothing that goes on changing. A
// SceneObject keeps the mesh its modifiers make and works it out again when
// asked, with no lock, so it mustn't be read by two threads at once; this can
// be. The shapes share their data with the scene's own until one is edited,
// so making it copies no points.
namespace PathTrace {

struct SceneCopy {
    struct Body {
        PolyMesh mesh; // With its modifiers done.
        Shading shading = Shading::Auto;
        std::optional<TextureMapping> mapping; // Only for a textured one.
        QMatrix4x4 place;
        QColor color;
        SurfaceMaterial material;
        VaryStance stance; // How it stands at rest, for a material that varies.
        // An object of several materials is a body for each, with the same
        // mesh: the faces of this one, of how many parts (see
        // materialparts.h), or -1 for all of them.
        int part = -1, partCount = 0;
        QString partName; // Empty for the object's own material.
        // Its place in the list it came from, and who it is.
        int row = -1;
        QString name, key, materialId;
        // Where it is at evenly spread times while the shutter is open, for
        // what moves then (see pathmotion.h), and empty for what doesn't.
        QVector<QMatrix4x4> during;
        // Where the mesh's points are in it at evenly spread times, each time
        // all of them, for what bends then; and the strands, as long, for hair.
        QVector<QVector<QVector3D>> bends;
        QVector<std::shared_ptr<const HairStrands>> sways;
        // Which bend that is, a number nothing else ever has, or 0 for none. A
        // tracer that has its trees already needs no more of it than this (see
        // Session::holdsBends()).
        quint64 bend = 0;
        bool isBending() const { return bend || !bends.isEmpty() || !sways.isEmpty(); }
        bool isSpent() const { return bend && bends.isEmpty() && sways.isEmpty(); }
        // What grows on the object (hair.h) is a body of its own after the
        // object's, with these strands instead of a mesh, and `color` at their
        // roots. They have the scale the object rests at in them already, so
        // the scale it has while it moves is times what undoes that.
        std::shared_ptr<const HairStrands> strands;
        HairColors hairColors;
        QVector3D unscaled{1, 1, 1};
        int hair = -1; // Which of the object's.
        // What an object gives off (particles.h) is a body of its own as well,
        // in many places at once: of copies the mesh of what they are copies of,
        // and else none.
        std::shared_ptr<const Grains> grains;
    };
    struct Lamp {
        QString kind;
        QColor color;
        QVector3D position, rotation;
        float strength = 1, spotAngle = 45;
        bool castsShadow = true;
        LightPanel panel;
        int row = -1;
        struct Step {
            QVector3D position;
            QQuaternion rotation;
            bool operator==(const Step &other) const { return position == other.position && rotation == other.rotation; }
        };
        QVector<Step> during; // As a body's.
    };
    QVector<Body> bodies;
    QVector<Lamp> lamps;
    Environment environment;
    bool studioKey = true; // Whether the studio's key light shines.
    // Whether what bends has fewer times than it should, as they would fill the
    // memory (see pathmotion.h).
    bool coarseBends = false;

    // Whether they look the same: what the objects are called doesn't count.
    // Shapes that share their data are told alike without looking into them.
    bool looksLike(const SceneCopy &other) const;

    // What can be seen of the objects as shown (see shownscene.h). A curve, a
    // text and an object with booleans are meshes here like any other. On
    // the thread that owns the objects.
    static QVector<Body> bodiesOf(const SceneObject &object, int row); // Its surface alone, a body for each material.
    static SceneCopy of(const QVector<SceneObject> &shown, const Environment &environment);
};

// Where the picture is taken from.
struct Eye {
    QVector3D position;
    QQuaternion rotation;
    float fieldOfView = 50; // Vertical, in degrees.
    // The scene units from the picture's top to its bottom, for one without
    // perspective: its rays all go the same way, each from its own place on
    // the plane the eye is in. 0 for one with perspective.
    float parallelHeight = 0;
    // The lens's width, 0 for none, and the distance that is sharp, 0 for
    // that of what is in the middle of the picture.
    float blur = 0, focus = 0;
    // The part of the picture that is drawn, as shares of it (see
    // pictureregion.h).
    QRectF region{0, 0, 1, 1};
    // The eye at evenly spread times while the shutter is open, where it moves
    // or its lens changes (see pathmotion.h). Their regions don't count.
    QVector<Eye> during = {};

    static Eye of(const SceneObject &camera, const QVector<SceneObject> &shown);
};

} // namespace PathTrace
