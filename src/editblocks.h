#pragma once

#include <QObject>
#include <QPointer>
#include <QQuick3DGeometry>
#include <QVector>

#include "meshes.h"
#include "orbitcamera.h"

class Backend;

// One block of a very large edited mesh: the edges that lie together in one
// part of it, and the vertices on them.
class EditBlock : public QObject {
    Q_OBJECT
    Q_PROPERTY(QQuick3DGeometry *edges READ edges CONSTANT)
    Q_PROPERTY(QQuick3DGeometry *points READ points CONSTANT)
    Q_PROPERTY(bool edgesShown READ edgesShown NOTIFY shownChanged)
    Q_PROPERTY(bool pointsShown READ pointsShown NOTIFY shownChanged)
    // How long its edges are on average, in the mesh's own space.
    Q_PROPERTY(float spacing READ spacing CONSTANT)

public:
    explicit EditBlock(QObject *parent);

    QQuick3DGeometry *edges() const { return m_edges; }
    QQuick3DGeometry *points() const { return m_points; }
    float spacing() const { return m_length; }
    bool edgesShown() const { return m_edgesShown; }
    bool pointsShown() const { return m_pointsShown; }

signals:
    void shownChanged();

private:
    friend class EditBlocks;
    void place(const PolyMesh &mesh);
    void show(bool edges, bool points);

    QQuick3DGeometry *m_edges, *m_points;
    QVector<int> m_vertices; // The mesh's vertices it draws, in order.
    QVector3D m_low, m_high;
    float m_length = 0; // Its edges' mean length.
    bool m_edgesShown = false, m_pointsShown = false;
};

// Edit mode's edges and vertices for a mesh with a great many of them, in
// blocks, so that a drag sends the graphics card only the block it changed, a
// block out of sight isn't drawn, and neither is one whose edges are so close
// together on screen that they would only hide the surface. What is selected
// is drawn apart (EditOverlayGeometry), and never left out. There are no
// blocks for a smaller mesh, which EditOverlayGeometry draws whole.
class EditBlocks : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *scene READ scene WRITE setScene NOTIFY sceneChanged)
    Q_PROPERTY(OrbitCamera *camera READ camera WRITE setCamera NOTIFY cameraChanged)
    // Draws the edges however close together they are, for the wireframe,
    // where there is no surface to see instead.
    Q_PROPERTY(bool always READ always WRITE setAlways NOTIFY alwaysChanged)
    Q_PROPERTY(QList<QObject *> blocks READ blocks NOTIFY blocksChanged)
    Q_PROPERTY(float edgesFrom READ edgesApart CONSTANT)
    Q_PROPERTY(float pointsFrom READ pointsApart CONSTANT)
    Q_PROPERTY(float meshScale READ meshScale NOTIFY meshScaleChanged)

public:
    // Logical pixels between the vertices, below which each is left out. They
    // come in little by little up to twice as many: see editblock.vert.
    static constexpr float edgesFrom = 4, pointsFrom = 8;
    float edgesApart() const { return edgesFrom; }
    float pointsApart() const { return pointsFrom; }
    // How much larger than in its own space the edited mesh is in the scene.
    float meshScale() const { return m_scale; }

    explicit EditBlocks(QObject *parent = nullptr) : QObject(parent) {}

    QObject *scene() const;
    void setScene(QObject *scene);
    OrbitCamera *camera() const { return m_camera; }
    void setCamera(OrbitCamera *camera);
    bool always() const { return m_always; }
    void setAlways(bool always);
    QList<QObject *> blocks() const { return m_blocks; }

    // Whether a mesh is drawn in blocks: whether it has so many edges, and
    // vertices when those are drawn too.
    static bool wantedFor(const PolyMesh &mesh, bool vertices);

signals:
    void sceneChanged();
    void cameraChanged();
    void alwaysChanged();
    void blocksChanged();
    void meshScaleChanged();

private:
    void follow();
    void build(const PolyMesh &mesh);
    void look();

    QPointer<Backend> m_backend;
    QPointer<OrbitCamera> m_camera;
    bool m_always = false;
    float m_scale = 1;
    PolyMesh m_mesh; // What the blocks were made from, or nothing.
    QList<QObject *> m_blocks;
};
