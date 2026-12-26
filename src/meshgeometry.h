#pragma once

#include <QPointer>
#include <QQuick3DGeometry>
#include <QQuick3DTextureData>
#include <QVariant>
#include <QVariantMap>
#include <QVector3D>

#include "livesurface.h"
#include "meshes.h"
#include "vary.h"

class SculptTool;
class VaryPoints;

// Puts a surface's triangles in the geometry, in place of what it had.
void putSurface(QQuick3DGeometry *geometry, const Mesh &surface);
// A mesh's triangles, with coordinates for the texture its itemTexture tells
// of, for an object of that kind and scale; without for an empty one. laid,
// when given, gets the coordinates of each corner of each face.
Mesh drawnSurface(const PolyMesh &mesh, Shading shading, const QVariantMap &texture, const QString &kind, const QVector3D &scale,
                  QVector<QVector<QVector2D>> *laid = nullptr);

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
    // Only the faces that wear this material of partCount (see
    // materialparts.h), 0 for the object's own; -1, the default, for all.
    Q_PROPERTY(int part READ part WRITE setPart NOTIFY partChanged)
    Q_PROPERTY(int partCount READ partCount WRITE setPartCount NOTIFY partChanged)
    Q_PROPERTY(QString kind READ kind WRITE setKind NOTIFY kindChanged)
    // For a view it is dragged in: a very large mesh is drawn by blocks, a
    // geometry for each part of it, so that a change sends the graphics card
    // only the parts it touches. This geometry itself is empty then.
    Q_PROPERTY(bool inBlocks READ inBlocks WRITE setInBlocks NOTIFY inBlocksChanged)
    // The brushes that work on this mesh, or null (a SculptTool): what a stroke
    // moves is followed as it goes, before the scene has it, and what is masked
    // is darkened.
    Q_PROPERTY(QObject *brushes READ brushes WRITE setBrushes NOTIFY brushesChanged)
    // The object's itemVary, for a material that varies by itself (vary.h). Where
    // the triangles don't say all it goes by, as for what is bent or painted, the
    // rest is in points, by the number each corner has as its second texture
    // coordinate; null otherwise.
    Q_PROPERTY(QVariantMap vary READ vary WRITE setVary NOTIFY varyChanged)
    Q_PROPERTY(QQuick3DTextureData *points READ points NOTIFY pointsChanged)
    Q_PROPERTY(QList<QObject *> blocks READ blocks NOTIFY blocksChanged)
    Q_PROPERTY(QVector3D objectScale READ objectScale WRITE setObjectScale NOTIFY objectScaleChanged)

public:
    explicit MeshGeometry(QQuick3DObject *parent = nullptr) : QQuick3DGeometry(parent) {}

    QVariant mesh() const { return QVariant::fromValue(m_mesh); }
    void setMesh(const QVariant &mesh);
    QString shading() const { return shadingName(m_shading); }
    void setShading(const QString &shading);
    QVariantMap texture() const { return m_texture; }
    void setTexture(const QVariantMap &texture);
    int part() const { return m_part; }
    void setPart(int part);
    int partCount() const { return m_partCount; }
    void setPartCount(int count);
    QString kind() const { return m_kind; }
    void setKind(const QString &kind);
    QVector3D objectScale() const { return m_scale; }
    void setObjectScale(const QVector3D &scale);
    bool inBlocks() const { return m_inBlocks; }
    void setInBlocks(bool inBlocks);
    QList<QObject *> blocks() const;
    QObject *brushes() const;
    void setBrushes(QObject *brushes);

    QVariantMap vary() const { return m_vary; }
    void setVary(const QVariantMap &vary);
    QQuick3DTextureData *points() const;

    // As many triangles as this are drawn by blocks.
    static constexpr qsizetype manyTriangles = 200000;
    // And under a brush, where each step of the mouse sends what it changes.
    static constexpr qsizetype manyToSculpt = 60000;

signals:
    void meshChanged();
    void shadingChanged();
    void textureChanged();
    void kindChanged();
    void partChanged();
    void objectScaleChanged();
    void inBlocksChanged();
    void blocksChanged();
    void brushesChanged();
    void varyChanged();
    void pointsChanged();

private slots:
    void followBrush(const std::vector<int> &vertices);

private:
    bool textured() const { return !m_texture.isEmpty(); }
    void rebuild();
    bool follow();
    bool needsPoints() const;
    void drawWithPoints(const Mesh &triangles);
    void draw(const Mesh &triangles);
    void drawBlocks(const Mesh &surface);
    void followBlocks(const Mesh &surface);
    void dropBlocks();

    struct Block {
        QQuick3DGeometry *geometry = nullptr;
        QVector<int> triangles;
        QVector<int> positions; // Those its triangles use, in order.
    };
    void fill(int number, const Mesh &surface);
    void place(const Block &block, const Mesh &surface);
    void mend(const Block &block, const std::vector<int> &places, const Mesh &surface);
    void showChanges(const Mesh &surface, qsizetype before);
    int floatsIn(const Mesh &surface) const;
    float *write(float *out, const Mesh &surface, qsizetype i) const;
    void layOut(QQuick3DGeometry *geometry, const Mesh &surface) const;
    bool m_inBlocks = false;
    std::vector<Block> m_blocks;
    std::vector<int> m_blockOf; // Each triangle's.
    // Each position's, or one of these.
    static constexpr int noBlock = -1, someBlocks = -2;
    std::vector<int> m_blockOfPosition;
    std::vector<int> m_seen; // For fill(), all 0 between.
    QPointer<SculptTool> m_brushes;
    // Its own texture coordinates as they are drawn, a corner after another,
    // when it has a texture laid by them.
    QVector<QVector2D> m_uvs;

    QVariantMap m_vary;
    MaterialVary::Made m_painted; // Of it, only what it has painted.
    VaryPoints *m_points = nullptr;
    bool m_pointed = false;

    PolyMesh m_mesh;
    Shading m_shading = Shading::Auto;
    QVariantMap m_texture;
    QString m_kind;
    int m_part = -1, m_partCount = 0;
    QVector3D m_scale{1, 1, 1};
    bool m_built = false;
    // Made once a large mesh starts to change shape.
    LiveSurface m_live;
    // Whether what is drawn is m_live's.
    bool m_isLive = false;
};
