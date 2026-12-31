#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include "backend.h"
#include "importimages.h"

// Wavefront OBJ import: what Omablend can hold of a file another tool wrote.
//
// Read: `v` positions, `f` faces in every index form (`1`, `1/2`, `1/2/3`,
// `1//3`, and negative indices counting back from the last vertex),
// polygons of any size, `vt` texture coordinates, `o` and `g` names, `s`
// smoothing groups, and
// `usemtl` with the material in the file's `mtllib`, or in the .mtl of the same
// name beside it: colour, opacity, glow, roughness, metal, glass, coat and
// sheen, and the images of its colour, normals and roughness, found beside the
// .mtl or below it. Blender writes colours as linear light and others as they
// are shown; the file's first line says which.
//
// Left out, and said in leftOut: points, lines, curves and surfaces, vertex
// colours, and images of anything else or that can't be read. Its normals, `vn`,
// choose how it is shaded (see shadingBy()). With none, `s` groups do: faces
// that share a group are smooth across the edge between them, several numbers
// on one line are a set (a number is not a mask of bits), `s off` and `s 0`
// share with none, and a file that never says `s` stays auto. Ignored: every
// other statement. A face that folds back on itself (fewer than
// three distinct corners, or a corner twice) can't be a polygon and is
// dropped. An object that uses several materials is one object with a part
// for each (see materialparts.h and wearMaterials()), in the .mtl's order. Its
// own material is the one named as it is, which is how writeObj() has it, or
// else the first its faces use.
//
// Each `o`, and each `g` after faces, starts an object named after it; a
// file with neither is one object named after the file. An object's mesh
// is in its own space, centred on its bounding box, with that centre as its
// position, so it moves, rotates and scales about its middle.
//
// Refused, with nothing read: a file that can't be read, one larger than
// maxObjBytes, a `v` whose coordinates aren't three finite numbers, a face
// naming a vertex that doesn't exist, and a file with no faces at all.

// 64 MiB. A grid written with texture coordinates and normals, as most
// tools write, holds about a million triangles in that. Measured, importing
// such a file and saving the scene took about 3 s and peaked near 900 MB,
// and opening that scene again under a second. Larger files would make every
// save of the scene, which runs on the window's thread, stall for longer.
constexpr qint64 maxObjBytes = 64ll * 1024 * 1024;

struct ObjImport {
    // Ids left at 0 for the scene to give, and a parent is the place of one of
    // these in the list, counted from 1.
    QVector<SceneObject> objects;
    int droppedFaces = 0;         // Faces that folded back on themselves.
    QVector<ImportedImage> images; // What its textures name by mark, until placeImages().
    QStringList leftOut;          // What else didn't come in, a sentence each, in English.
    QString file;                 // The file's name, for saying so.
    // Whether some have keys, and the range and speed of the file's animation,
    // for a scene that has none of its own.
    bool keyed = false;
    Timing timing;
    SceneError error;             // The file's name first, then the details.
    bool ok() const { return error.kind == SceneError::None; }
};

// Reads the file. Touches nothing but the file, its .mtl and its images, so it may run
// on any thread.
ObjImport readObj(const QString &path, qint64 limit = maxObjBytes);
// Any file Omablend imports, by its name: glTF (see gltfimport.h), FBX (see
// fbximport.h), USD (see usdimport.h), or else OBJ. One named as something else that turns out not to be an OBJ is refused
// as a format Omablend doesn't read.
ObjImport readModel(const QString &path);
