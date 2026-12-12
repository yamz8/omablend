#pragma once

#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>

// The primitives a scene is built from. Each is one unit across, centered on
// the origin, Y up, with counter-clockwise front faces, and is the one mesh
// both the viewport and the OBJ export use, so they can't drift apart.
struct Mesh {
    QVector<QVector3D> positions;
    QVector<QVector3D> normals; // One per position.
    QVector<quint32> indices;   // Three per triangle.
};

// "cube", "sphere", "cylinder", "cone", "torus", "plane", in the order the
// app offers them.
QStringList meshKinds();

// An empty mesh for a kind that isn't one of meshKinds().
Mesh makeMesh(const QString &kind);
