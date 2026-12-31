#pragma once

#include <QString>
#include <QVector>

#include "backend.h"

// Wavefront OBJ export: one `o` group per object, its own mesh with the
// object's transform applied, its faces as the polygons they are (a quad
// stays a quad), the normals the viewport draws with, and `s` smoothing
// groups for that same split, so a file read without the normals keeps it
// (`s off` where every internal edge is sharp, one group where none is, and
// more than one number on a face where a sharp edge sits inside a smooth run),
// and a material per
// object in an .mtl file beside the .obj carrying its colour, its roughness
// and metallic (as Pr and Pm), its glow (as Ke), and its glass, coat and sheen
// (as Ni, Tf, Pc, Pcr and Ps). What it can't have, objLeftOut() says. A textured object
// also gets its texture coordinates (vt), as the window draws them, and its
// images, copied beside the .mtl (see placeImage()) and named there as
// map_Kd, map_Bump and map_Pr. An object of several materials (see
// materialparts.h) is one group still, with a `usemtl` before each run of
// faces that wear the same. Its own material is named as the group is, which
// readObj() knows it by, and a part's after the part, with a number where the
// name is taken; objects that have the same part share its material.

// scene.obj's materials go in scene.mtl.
QString mtlPathFor(const QString &objPath);

struct ObjCounts {
    int vertices = 0;
    int faces = 0;     // Polygons, as written.
    int triangles = 0; // What they make once cut into triangles.
};
ObjCounts countObj(const QVector<SceneObject> &objects);

// Writes both files, each atomically, and returns true, or returns false with
// the system's reason in detail.
bool writeObj(const QVector<SceneObject> &objects, const QString &objPath, QString *detail);
