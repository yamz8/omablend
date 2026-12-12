#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include "backend.h"

// glTF 2.0 export as one self-contained binary .glb: a node per object
// carrying its translation, rotation and scale as they are (not baked into
// the mesh), and a mesh per object with its positions, the normals the
// viewport draws with (smooth or flat as the object's shading chooses), and
// its triangles. Each distinct colour and material together is one glTF
// material, with its metallic and roughness factors and its emission; a
// glow stronger than 1 uses KHR_materials_emissive_strength. glTF is Y up
// and in metres, as the scene is, so nothing is converted.

struct GltfCounts {
    int objects = 0;
    int vertices = 0;  // As written: a vertex is split where its normals differ.
    int triangles = 0;
    int materials = 0;
};

// The file's bytes for these objects, and what they hold.
QByteArray glbBytes(const QVector<SceneObject> &objects, GltfCounts *counts = nullptr);

// Writes the file atomically and returns true, or returns false with the
// system's reason in detail.
bool writeGlb(const QVector<SceneObject> &objects, const QString &path, QString *detail);
