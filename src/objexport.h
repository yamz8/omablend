#pragma once

#include <QString>
#include <QVector>

#include "backend.h"

// Wavefront OBJ export: one `o` group per object, its mesh from makeMesh()
// with the object's transform applied, and a material per object in an .mtl
// file beside the .obj carrying its colour.

// scene.obj's materials go in scene.mtl.
QString mtlPathFor(const QString &objPath);

struct ObjCounts {
    int vertices = 0;
    int triangles = 0;
};
ObjCounts countObj(const QVector<SceneObject> &objects);

// Writes both files, each atomically, and returns true, or returns false with
// the system's reason in detail.
bool writeObj(const QVector<SceneObject> &objects, const QString &objPath, QString *detail);
