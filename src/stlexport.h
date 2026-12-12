#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include "backend.h"

// Binary STL export: the whole scene as one solid of triangles, each
// object's transform baked in, every facet with its own normal and wound
// counter-clockwise seen from outside.
//
// STL is Z up, and slicers lay a model on their bed that way, so the scene's
// Y up is turned into Z up by a quarter turn about X, (x, y, z) → (x, −z, y):
// what faces the front in the scene faces the front (−Y) in the file. A turn,
// not a swap of Y and Z, which would mirror the model and turn every facet
// inside out. STL has no units: one scene unit is one unit in the file,
// which slicers read as a millimetre.

// The file's bytes, and its triangle count.
QByteArray stlBytes(const QVector<SceneObject> &objects, int *triangles = nullptr);

// Writes the file atomically and returns true, or returns false with the
// system's reason in detail.
bool writeStl(const QVector<SceneObject> &objects, const QString &path, QString *detail);
