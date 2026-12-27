#pragma once

#include <QMatrix4x4>
#include <QSet>
#include <QString>
#include <QVector3D>

#include <functional>
#include <memory>

#include "meshes.h"

class TriangleTree;

// Faces chosen by where they are rather than by their numbers: above a height,
// near something, inside something, turned up. The edit operations' "faces" and
// the recipes' nodes with a "where" both go by this, so a rule that works in the
// one works in the other. A face counts by its middle.

// What a formula can ask of a face, or of a place or a point in a recipe.
struct FaceSpot {
    double index = 0, total = 0;
    QVector3D at, normal;
    // From 0 at the lowest point of the mesh along its own Y to 1 at the highest,
    // and 1 facing up, 0 as a wall, -1 facing down: what these words mean in a
    // material that varies (vary.h) too.
    double height = 0, up = 0;

    // False when that is no name of a spot.
    bool named(const QString &name, double *value) const;
    static const QStringList &names();
};

// Another shape that faces are chosen by.
class ShapeNear {
public:
    // In the space the faces are looked at in.
    ShapeNear(const PolyMesh &mesh, const QMatrix4x4 &into);
    ~ShapeNear();
    ShapeNear(ShapeNear &&) noexcept;

    bool isEmpty() const { return !m_tree; }
    // Whether it has an inside at all.
    bool closed() const;
    bool holds(const QVector3D &point) const;
    // Whether the point is in it or this near its surface.
    bool within(const QVector3D &point, float distance) const;

private:
    std::unique_ptr<TriangleTree> m_tree;
};

struct FaceRule {
    // Whether a spot is chosen. Null for all.
    std::function<bool(const FaceSpot &)> where;
    const ShapeNear *inside = nullptr, *near = nullptr;
    float distance = 0; // How near.
};
// Each face as it is seen from the space `into` puts the mesh in; up is that
// way, in the same space.
QVector<FaceSpot> faceSpots(const PolyMesh &mesh, const QMatrix4x4 &into = {}, const QVector3D &up = {0, 1, 0});
QSet<int> facesWhere(const QVector<FaceSpot> &spots, const FaceRule &rule);
