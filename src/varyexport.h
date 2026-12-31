#pragma once

#include <QVector>

#include "backend.h"

class QTemporaryDir;

// A file for another program can't hold a vary's formulas (see vary.h), but it
// can hold pictures. These are the objects with every vary worked out into
// pictures, as the quick render has it (see varypictures.h), and the material
// that shows them in its place. The pictures are written in the folder, which
// has to be there until the file is written.
//
// A vary stays on the material, for the exporter to say that it is left out,
// where there is no room for its pictures. So it does where colour, roughness,
// metallic or glow change over time and the file has those changes
// (hasChanges): in pictures they would stand still.
QVector<SceneObject> withVaryAsPictures(const QVector<SceneObject> &objects, const QTemporaryDir &folder, bool hasChanges);
