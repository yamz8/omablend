#pragma once

#include <QAbstractListModel>
#include <QPointer>
#include <QQuick3DGeometry>
#include <QQuick3DTextureData>
#include <QVariant>
#include <QVariantMap>
#include <QVarLengthArray>
#include <QVector3D>

#include "livesurface.h"
#include "meshes.h"

class InstanceTable;

class SculptTool;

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
// changes nothing. Of the scale only a mirroring one does: its triangles are
// wound the other way, so that their fronts still face out.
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
    // Coordinates a picture was laid out on, one face after another (see
    // varypictures.h). Empty, and the geometry is exactly what it was.
    Q_PROPERTY(QByteArray layout READ layout WRITE setLayout NOTIFY layoutChanged)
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

    QByteArray layout() const { return m_layout; }
    void setLayout(const QByteArray &layout);

    // As many triangles as this are drawn by blocks.
    static constexpr qsizetype manyTriangles = 200000;
    // And under a brush, where each step of the mouse sends what it changes.
    static constexpr qsizetype manyToSculpt = 60000;
    // How many blocks have been searched for a position that changed. A test counts these.
    qint64 blocksSearched() const { return m_searched; }
    // And how many blocks have been put together from all their triangles.
    qint64 blocksFilled() const { return m_filled; }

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
    void layoutChanged();

private slots:
    void followBrush(const std::vector<int> &vertices);

private:
    bool textured() const { return !m_texture.isEmpty(); }
    void rebuild();
    bool follow();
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
    void isIn(int number, int position, int place);
    int placeIn(int number, int position) const;
    bool recut(int number, const std::vector<int> &triangles, const Mesh &surface);
    void place(const Block &block, const Mesh &surface);
    void mend(int number, const std::vector<int> &places, const Mesh &surface);
    void showChanges(const Mesh &surface, qsizetype before);
    int floatsIn(const Mesh &surface) const;
    float *write(float *out, const Mesh &surface, qsizetype i) const;
    void layOut(QQuick3DGeometry *geometry, const Mesh &surface) const;
    bool m_inBlocks = false;
    std::vector<Block> m_blocks;
    std::vector<int> m_blockOf; // Each triangle's.
    // Each position's, or noBlock; from someBlocks down, which of m_shared says
    // the blocks it is in.
    static constexpr int noBlock = -1, someBlocks = -2;
    std::vector<int> m_blockOfPosition;
    std::vector<int> m_placeInBlock; // Each position's in it, when it is in one alone.
    std::vector<QVarLengthArray<int, 4>> m_shared;
    std::vector<int> m_seen; // For fill(), all 0 between.
    qint64 m_searched = 0, m_filled = 0;
    QPointer<SculptTool> m_brushes;
    // Its own texture coordinates as they are drawn, a corner after another,
    // when it has a texture laid by them.
    QVector<QVector2D> m_uvs;
    QByteArray m_layout;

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

// The letters of a long text, one row per shape, each with where its copies
// stand. A Model for each, instanced, draws the same picture as the mesh and
// holds the letter once however long the words. Empty, and not active, when
// the mesh isn't such a text: it is drawn whole, as ever.
class GlyphList : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(QVariant mesh READ mesh WRITE setMesh)
    Q_PROPERTY(bool active READ active NOTIFY activeChanged)

public:
    explicit GlyphList(QObject *parent = nullptr);
    QVariant mesh() const { return {}; }
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    bool active() const { return m_active; }
    void setMesh(const QVariant &mesh);

signals:
    void activeChanged();

private:
    struct Run {
        PolyMesh glyph;
        InstanceTable *places = nullptr;
    };
    QVector<Run> m_runs;
    bool m_active = false;
};
