#pragma once

#include <QQuick3DGeometry>
#include <QVariant>

#include "meshes.h"

// An object's mesh as Qt Quick 3D geometry, cut into triangles with its
// smooth and sharp normals:
//   Model { geometry: MeshGeometry { mesh: itemMesh } }
// mesh is the PolyMesh the scene's itemMesh role holds. Setting the same
// mesh again, as every change to its object does, costs nothing. shading is
// the object's itemShading: "auto", "flat" or "smooth".
class MeshGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QVariant mesh READ mesh WRITE setMesh NOTIFY meshChanged)
    Q_PROPERTY(QString shading READ shading WRITE setShading NOTIFY shadingChanged)

public:
    explicit MeshGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QVariant mesh() const { return QVariant::fromValue(m_mesh); }
    void setMesh(const QVariant &mesh);
    QString shading() const { return shadingName(m_shading); }
    void setShading(const QString &shading);

signals:
    void meshChanged();
    void shadingChanged();

private:
    void rebuild();

    PolyMesh m_mesh;
    Shading m_shading = Shading::Auto;
    bool m_built = false;
};
