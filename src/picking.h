#pragma once

#include <QMatrix4x4>
#include <QRectF>
#include <QVector>

#include "backend.h"
#include "lights.h"
#include "meshes.h"
#include "orbitcamera.h"

// Picking in the scene's own geometry, each object's mesh placed by its
// transform, so it agrees with what is drawn and works the same with or
// without a GPU.

// Scale, then rotation, then position, as Qt Quick 3D places a Node.
QMatrix4x4 objectTransform(const SceneObject &object);

// Euler angles drift into float noise when they go through a quaternion;
// a thousandth of a degree is finer than anyone can see or type. Each comes
// back in (-180, 180].
QVector3D tidyAngles(QVector3D angles);

// A descendant carried by its ancestor's move: the ancestor went from
// `before` to `after`, and the descendant began as `start`. The result has
// the descendant's world matrix times after * before⁻¹, as position,
// rotation and scale. See picking.cpp for what that can't hold.
SceneObject carried(const SceneObject &start, const SceneObject &before, const SceneObject &after);

// The smallest sphere around the object's centre of its box that holds the
// whole placed mesh, as a centre and a radius; the object's position and
// no radius for an empty mesh.
QPair<QVector3D, float> boundingSphere(const SceneObject &object);

// How far along the ray it first meets the mesh placed by the transform, in
// the ray's own units, or -1 when it misses. Faces count from both sides,
// since a plane is seen from below as well. triangle, if given, gets the
// triangle it met, or -1, and where, if given, how far from its first corner
// toward its second and its third. What is no farther than `past` is passed by.
float rayHitsMesh(const Ray &ray, const Mesh &mesh, const QMatrix4x4 &transform, int *triangle = nullptr, float past = 1e-5f,
                  QPair<float, float> *where = nullptr);
// The same for an object as it is drawn, with its modifiers, through what the
// clear parts of its textures leave out (see surfaceopacity.h).
float rayHitsObject(const Ray &ray, const SceneObject &object);

// The id of the nearest visible object the ray meets, or -1.
int pickObject(const QVector<SceneObject> &objects, const Ray &ray);

// Lights and cameras are picked by their gizmos, which keep their size on
// screen: placed at the object, turned with it, and scaled by the camera's
// unitsPerPixel() there times gizmoPixels. aspect is the render's, which a
// camera's frustum takes.
QMatrix4x4 gizmoTransform(const SceneObject &object, const OrbitCamera &camera);
// Whether a visible light's or camera's gizmo is under a pixel: its middle
// within gizmoCenterTolerance pixels, or a line within gizmoLineTolerance.
bool gizmoUnder(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel, float aspect);
// The id of the visible object under a pixel, a mesh or a gizmo, or -1. A
// gizmo is taken over a mesh when it is nearer the camera than where the
// pixel's ray meets the mesh, as it is then drawn in front of it.
int pickObject(const QVector<SceneObject> &objects, const OrbitCamera &camera, const QPointF &pixel, float aspect);

// The ids of the visible objects any part of which is drawn inside the
// rectangle, in the camera's view's pixels, in list order: a vertex in it, an
// edge crossing it, or a face behind its middle, so a box drawn inside a
// large object takes it too. Only what is in front of the camera counts.
// A gizmo is taken in when its middle or one of its lines is.
QList<int> objectsInRect(const QVector<SceneObject> &objects, const OrbitCamera &camera, const QRectF &rect,
                         float aspect = 16.0f / 9);

// Picking the parts of a mesh in edit mode. Pixels are the camera's view's;
// a vertex or an edge is picked when it is drawn within tolerance pixels of
// the pointer and the mesh doesn't hide it, the nearest first; a face when
// the ray meets it. Each answers the element's number (a vertex, an edge in
// meshEdges() order, a face), or -1.
constexpr double elementTolerance = 12;
int pickVertex(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel);
// The control of a curve in edit mode within reach of a pixel, of those on show
// (see curve.h), or -1. The surface never hides one.
int pickCurveControl(const SceneObject &object, const Curve &curve, const QSet<int> &chosen, const OrbitCamera &camera, const QPointF &pixel);
// The piece of its path, by the point it starts from, within reach of a pixel,
// and how far along the piece it is, or -1.
int pickCurvePiece(const SceneObject &object, const Curve &curve, const OrbitCamera &camera, const QPointF &pixel, float *along);
int pickEdge(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel);
int pickFace(const SceneObject &object, const OrbitCamera &camera, const QPointF &pixel);
