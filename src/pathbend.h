#pragma once

#include <QVector>

#include "meshes.h"

// A mesh that bends while the shutter is open, for the traced render: what it
// is drawn as at the frame, with its points put where they are at another time.
// Its triangles, which corners share a normal and where the texture lies stay
// the frame's, so that every time has the same corners and the tracer can go
// from one to the next.
namespace PathTrace {

// The point of the mesh that each corner drawn is.
QVector<int> pointsDrawn(const PolyMesh &mesh, const Mesh &drawn);

// drawn as it is with the mesh's points at these places. A normal turns as the
// triangles round its corner do, so that it is the frame's own at the frame.
Mesh bentTo(const Mesh &drawn, const QVector<int> &points, const QVector<QVector3D> &places);

} // namespace PathTrace
