#pragma once

#include <QByteArray>
#include <QMatrix4x4>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QVector3D>

struct Modifier;
struct PolyMesh;
struct SceneObject;

// A shape a mesh can take: how far each of its points goes from where the mesh
// has it. A mesh holds any number, by name, and an object adds each to its
// mesh as much as its weight says (Rig::shapes): 0 not at all, 1 all the way.
// They come before the modifiers and the skin.
//
// Only what moves is kept. A smile moves a tenth of a head, so it is a list of
// points and how far each goes, 16 bytes to a point; a shape that moves nearly
// all of them, as each frame of a cloth does, is every point's move and no
// list, 12 bytes to a point. What is shared is shared as all arrays here are.
//
// Moves are rounded to a millionth or so of the shape's longest, which nobody
// can see, so that a file can hold them in few bytes and give back the very
// same ones.
struct ShapeKey {
    QString name;
    QVector<int> points; // In rising order, or none where it has a move for every point.
    QVector<QVector3D> moves;
    bool operator==(const ShapeKey &other) const { return name == other.name && points == other.points && moves == other.moves; }
    bool operator!=(const ShapeKey &other) const { return !(*this == other); }
};

// A cloth may well want one for every frame.
inline constexpr int maxShapeKeys = 2000;
inline constexpr int maxShapeName = 200;
// A weight can go past what was drawn, but not without end.
inline constexpr double maxShapeWeight = 10;
bool isShapeName(const QString &name);
// What the shape of a mesh that has one for each frame is called, as cloth
// leaves them, and whether a name is such a one.
QString frameShapeName(int frame);
bool isFrameShape(const QString &name);

// The shape with this move for every point of the mesh, and the other way round.
ShapeKey shapeKeyOf(const QString &name, QVector<QVector3D> moves);
QVector<QVector3D> movesOf(const ShapeKey &shape, qsizetype count);
// How many points it moves.
qsizetype movedBy(const ShapeKey &shape);
const ShapeKey *shapeNamed(const PolyMesh &mesh, const QString &name);
// In the place of the one with its name, or after the rest.
void putShape(PolyMesh *mesh, const ShapeKey &shape);
// Whether each has a name of its own, and only moves points there are.
bool shapesFit(const PolyMesh &mesh);
PolyMesh withoutShapes(const PolyMesh &mesh);
// Its points' moves put through a turn or a scale, as its points are.
void transformShapes(PolyMesh *mesh, const QMatrix4x4 &matrix);

// What carries attributes from one mesh to another carries shapes as well,
// lent to it as attributes on the points and taken back after.
PolyMesh withShapesLent(const PolyMesh &mesh);
void takeShapesBack(PolyMesh *mesh);

// How much of each of its mesh's shapes the object shows, in their order, or
// nothing where it shows none.
QVector<float> shapeWeights(const SceneObject &object);
// The mesh with its shapes added by these weights, and holding none itself.
PolyMesh shapedBy(const PolyMesh &mesh, const QVector<float> &weights);

// The shapes as they come through the object's modifiers up to the one before
// `count`, for the mesh those make with no shape shown, which goes in made. What
// has other points or faces with a shape than without can't be told so; then
// false, and why in English.
bool shapesThrough(const SceneObject &object, qsizetype count, PolyMesh *made, QVector<ShapeKey> *shapes, QString *why);

// Takes away the weights and keys of shapes the mesh doesn't have.
bool dropLostShapes(SceneObject *object);

// A shape as text for a file: which points, and how far they go. The numbers
// are whole steps of 2^step, each as its difference from the last, in as few
// bits as a run of them needs. What comes from a file is checked: it has just so
// many points of a mesh with count of them, whatever it says.
struct PackedShape {
    qsizetype moved = 0;
    int step = 0;
    QByteArray points, moves; // points is empty where it moves every one.
};
PackedShape packed(const ShapeKey &shape);
bool unpacked(const PackedShape &packed, qsizetype count, ShapeKey *shape);
