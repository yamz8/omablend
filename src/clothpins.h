#pragma once

#include <QJsonArray>

struct SceneObject;

// Where the window has a cloth held, as the pins of the cloth and drape
// operations (see sceneopsphysics.cpp), in the scene's space.
//
// Along its highest edge, or for one that lies flat the edge farthest from the
// front (the least z). As lines, since the cloth is cut finer before it falls and what
// lies between two points is held too.
QJsonArray edgePins(const SceneObject &object);
// At its corners: the four of one that lies flat, and the upper two of one that hangs.
QJsonArray cornerPins(const SceneObject &object);
