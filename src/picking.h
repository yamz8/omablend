#pragma once

#include <QMatrix4x4>
#include <QVector>

#include "backend.h"
#include "meshes.h"
#include "orbitcamera.h"

// Picking in the scene's own geometry, the meshes from makeMesh() placed by
// each object's transform, so it agrees with what is drawn and works the
// same with or without a GPU.

// The mesh for a kind, built once and kept.
const Mesh &cachedMesh(const QString &kind);
// The largest distance from a kind's center to any of its vertices.
float meshRadius(const QString &kind);

// Scale, then rotation, then position, as Qt Quick 3D places a Node.
QMatrix4x4 objectTransform(const SceneObject &object);

// How far along the ray it first meets the mesh placed by the transform, in
// the ray's own units, or -1 when it misses. Faces count from both sides,
// since a plane is seen from below as well.
float rayHitsMesh(const Ray &ray, const Mesh &mesh, const QMatrix4x4 &transform);

// The id of the nearest object the ray meets, or -1.
int pickObject(const QVector<SceneObject> &objects, const Ray &ray);
