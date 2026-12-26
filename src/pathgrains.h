#pragma once

#include <QQuaternion>
#include <QVector3D>

#include <memory>
#include <vector>

#include "animation.h"

struct SceneObject;

// Particles (particles.h) as the traced render takes them: what each looks
// like and where it goes, with nothing left to work out. A body of a SceneCopy
// has them instead of one place (see pathscene.h).
namespace PathTrace {

struct SceneCopy;

struct Grains {
    enum Shape { Balls, Streaks, Flakes, Squares, Puffs, Copies };
    Shape shape = Balls;
    // All floats, so that two can be compared as they lie.
    struct One {
        QVector3D place;
        float size;       // From side to side; of a copy how many times its object.
        QVector3D speed;  // Units while the shutter is open.
        float length;     // Of a streak, behind it.
        float turn[4];    // As a quaternion: x, y, z and the scalar; of a streak the way it goes.
        QVector3D spin;   // Radians while the shutter is open, about an axis.
        float rgb[3];     // Linear.
        float glow, opacity;
    };
    static_assert(sizeof(One) == 20 * sizeof(float));
    std::vector<One> all;
    // Whether any goes anywhere while the shutter is open.
    bool moves = false;
    float transmission = 0;
    // Of copies: about which place of theirs they turn, their object's own
    // size, and whether they have a colour of their own.
    QVector3D middle, scale{1, 1, 1};
    bool tinted = false;

    bool operator==(const Grains &other) const;
};

// Writes the particles of a scene, as it is at the frame, into a copy of it:
// behind the bodies of the object that gives them off. The shutter is a share
// of a frame, as addMotion() has it.
void addParticles(SceneCopy *copy, const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, const Timing &timing, double frame, double shutter);

} // namespace PathTrace
