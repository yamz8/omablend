#pragma once

#include <QQuick3DGeometry>
#include <QVariant>
#include <QVariantMap>
#include <QVector3D>

#include "livesurface.h"
#include "meshes.h"

// An object's mesh as Qt Quick 3D geometry, cut into triangles with its
// smooth and sharp normals:
//   Model { geometry: MeshGeometry { mesh: itemMesh } }
// mesh is the PolyMesh the scene's itemMesh role holds. Setting the same
// mesh again, as every change to its object does, costs nothing. shading is
// the object's itemShading: "auto", "flat" or "smooth".
//
// A textured object also gives its itemTexture as texture, its kind and its
// scale (objectScale), and gets texture coordinates, tangents and binormals
// (see texcoords.h), made for its size in the scene. With no texture the
// geometry is exactly what it was before there were textures, and the kind
// and scale change nothing.
class MeshGeometry : public QQuick3DGeometry {
    Q_OBJECT
    Q_PROPERTY(QVariant mesh READ mesh WRITE setMesh NOTIFY meshChanged)
    Q_PROPERTY(QString shading READ shading WRITE setShading NOTIFY shadingChanged)
    Q_PROPERTY(QVariantMap texture READ texture WRITE setTexture NOTIFY textureChanged)
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY kindChanged)
    Q_PROPERTY(QVector3D objectScale READ objectScale WRITE setObjectScale NOTIFY objectScaleChanged)

public:
    explicit MeshGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QVariant mesh() const { return QVariant::fromValue(m_mesh); }
    void setMesh(const QVariant &mesh);
    QString shading() const { return shadingName(m_shading); }
    void setShading(const QString &shading);
    QVariantMap texture() const { return m_texture; }
    void setTexture(const QVariantMap &texture);
    QString kind() const { return m_kind; }
    void setKind(const QString &kind);
    QVector3D objectScale() const { return m_scale; }
    void setObjectScale(const QVector3D &scale);

signals:
    void meshChanged();
    void shadingChanged();
    void textureChanged();
    void kindChanged();
    void objectScaleChanged();

private:
    bool textured() const { return !m_texture.isEmpty(); }
    void rebuild();
    bool follow();
    void draw(const Mesh &triangles);
    // Its own texture coordinates as they are drawn, a corner after another,
    // when it has a texture laid by them.
    QVector<QVector2D> m_uvs;

    PolyMesh m_mesh;
    Shading m_shading = Shading::Auto;
    QVariantMap m_texture;
    QString m_kind;
    QVector3D m_scale{1, 1, 1};
    bool m_built = false;
    // Made once a large mesh starts to change shape.
    LiveSurface m_live;
    // Whether what is drawn is m_live's.
    bool m_isLive = false;
};
