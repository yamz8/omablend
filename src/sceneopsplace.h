#pragma once

#include "sceneopsparts.h"

// "faces" and "edges" of an operation given by place: {"where": "y > 2",
// "inside": "Ball", "near": "Lamp", "within": 0.3, "space": "object"}, of which
// all that are given hold. The choosing itself is faceplace.h's.
namespace sceneops {

// What is wrong with one as it is written, or empty.
QString placeProblem(const QJsonObject &place);

// The operation with a place in its faces or edges made into those of this
// object: the numbers of faces, or the sharp edges round them. *note says how
// many it chose. *none is set, and *error says where the faces are, when the
// place has none of the object's.
bool withPlaceFound(const Run &run, int id, QJsonObject *op, QString *note, bool *none, QString *error);

} // namespace sceneops
