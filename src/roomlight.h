#pragma once

#include <QVector>

struct Environment;
struct SceneObject;

// The light from all around as it is where the camera is, for the plain
// render. Quick 3D lights every surface by the whole environment, walls or
// not, so a room with its door shut would be as bright inside as a field.
// Here rays are cast from what the camera sees, as the traced render casts
// them, to find how much of that light comes in, and how much of the lamps'
// light comes back from the walls in its place; the environment is then
// dimmed, or raised, to give as much. It is one number for the picture: the
// corner by the window is not brighter than the far one, as it is when traced.
struct RoomLight {
    // The share of the environment's light that reaches what the camera sees.
    double reaches = 1;
    // What the environment's light is multiplied by, 1 when out in the open.
    double share = 1;

    // From this share on, what the camera sees is in the open: crowded things
    // on a floor shade one another so much.
    static constexpr double open = 0.7;
    bool indoors() const { return reaches < open; }
    // How far from the open it is: 1 where nothing comes in.
    double shutIn() const { return indoors() ? 1 - reaches / open : 0; }
};

// Costs next to nothing unless something is right over the camera, or it is
// inside something, as it is in a room.
RoomLight roomLightAt(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment, double aspect);
