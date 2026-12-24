#pragma once

#include <QByteArray>
#include <QString>
#include <QVector>

#include "animation.h"
#include "backend.h"

// glTF 2.0 export as one self-contained binary .glb: a node per object
// carrying its translation, rotation and scale as they are (not baked into
// the mesh), and a mesh per object with its positions, the normals the
// viewport draws with (smooth or flat as the object's shading chooses), and
// its triangles. Each distinct colour and material together is one glTF
// material, with its metallic and roughness factors and its emission; a
// glow stronger than 1 uses KHR_materials_emissive_strength, glass the
// transmission extension, and a clear coat or a sheen theirs (gltflayers.h). A
// texture's images are embedded, each once and under its own name, with the
// coordinates they are drawn by: the colour image and the normal map as they
// are, the roughness map in green, as glTF wants it. One that can't be read is
// left out (missingImages() names it). glTF is Y up
// and in metres, as the scene is, so nothing is converted.

struct GltfCounts {
    int objects = 0;
    int vertices = 0;  // As written: a vertex is split where its normals differ.
    int triangles = 0;
    int materials = 0;
    // Of an animated scene's file: the nodes that move, and the frames
    // baked for each. Both 0 when nothing moves.
    int animated = 0;
    int frames = 0;
};

// The file's bytes for these objects, and what they hold.
QByteArray glbBytes(const QVector<SceneObject> &objects, GltfCounts *counts = nullptr);

// The file for a whole scene as stored (lights, cameras and parents
// included) and its timing: its objects with a mesh at rest, as
// glbBytes(meshObjects(objects)) writes them, byte for byte, and when
// anything moves over the range one animation baked per frame by
// appendAnimation() (see gltfanim.h). The motion comes from every object,
// so a mesh carried by a keyed light, camera or parent moves with it; only
// meshes, the nodes, get channels. A scene with no track, or whose tracks
// move no mesh, is the file glbBytes() writes.
QByteArray sceneGlbBytes(const QVector<SceneObject> &objects, const Timing &timing, GltfCounts *counts = nullptr);

// Writes the file atomically and returns true, or returns false with the
// system's reason in detail.
bool writeGlb(const QVector<SceneObject> &objects, const QString &path, QString *detail);
bool writeGlbBytes(const QByteArray &data, const QString &path, QString *detail);
