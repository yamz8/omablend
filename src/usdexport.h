#pragma once

#include <QString>
#include <QStringList>
#include <QVector>

#include "backend.h"

// USD export, as the readable .usda: Y up and in metres, as the scene is.
//
// Every object with a mesh is an Xform under /Scene, or under its parent's,
// with its mesh as a child of the same name:
//
//   /Scene/Table_k3f9x2ab/Table_k3f9x2ab         the table's mesh
//   /Scene/Table_k3f9x2ab/Cup_h2m4q8ws/...       a cup parented to it
//
// A name is the object's in plain letters and its lasting id, so what else is
// in the scene never moves it; renaming the object or giving it another parent
// does. The name and the id as they are go along as displayName and as
// userProperties:omablend:name and :id. An object's place is relative to its
// parent, as USD has it, where the scene's own are in the world. A parent's
// scale would stretch its children in USD but not here, so an object with
// children has its scale on its mesh, where it reaches nothing else, and one
// without has it on its Xform. A parent that isn't exported itself (a light,
// a camera, one outside the collection asked for) is there as a bare Xform,
// holding the place.
//
// Hiding an object doesn't hide its children here but does in USD, so
// it is the mesh that is made invisible and never the Xform.
//
// A mesh is what the window draws, modifiers applied and every polygon kept,
// with the normals it is drawn with. One that several objects use is written
// once, in a class outside /Scene that they refer to. Its attributes are
// primvars: "uv" is st, and a "crease" on edges is USD's own, 1 being as
// sharp as can be. A material is a UsdPreviewSurface in /Scene/Materials.
//
// The scene is written at rest, and what the file can't hold is said.

// Hands the file's bytes to sink a piece at a time, given the whole scene as
// stored: what isExported() is written. False as soon as sink is. leftOut gets
// a sentence, in English, for each kind of thing that isn't in the file as it
// is in the scene.
bool sendUsda(const SceneSink &sink, const QVector<SceneObject> &objects, QStringList *leftOut = nullptr);

// Writes the file atomically and returns true, or returns false with the
// system's reason in detail.
bool writeUsda(const QVector<SceneObject> &objects, const QString &path, QString *detail, QStringList *leftOut = nullptr);
