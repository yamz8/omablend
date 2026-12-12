#pragma once

#include <QQuick3DGeometry>
#include <QVariant>

#include "meshes.h"

// An object's mesh as Qt Quick 3D geometry, cut into triangles with its
// smooth and sharp normals:
//   Model { geometry: MeshGeometry { mesh: itemMesh } }
// mesh is the PolyMesh the scene's itemMesh role holds. Setting the same
// mesh again, as every change to its object does, costs nothing.
class MeshGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QVariant mesh READ mesh WRITE setMesh NOTIFY meshChanged)

public:
    explicit MeshGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QVariant mesh() const { return QVariant::fromValue(m_mesh); }
    void setMesh(const QVariant &mesh);

signals:
    void meshChanged();

private:
    PolyMesh m_mesh;
    bool m_built = false;
};
