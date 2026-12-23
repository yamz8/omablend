#pragma once

#include <array>
#include <vector>

#include "meshes.h"
#include "topology.h"

// A mesh as triangles, kept up to date while its vertices are dragged: only
// the faces around those that moved are worked out again. It is the same
// surface triangulate() gives, triangle for triangle, but its positions may
// lie in another order, with some that no triangle uses any more.
class LiveSurface {
public:
    // Brings it to this mesh. False when there was nothing to go on, or too
    // much moved, so that all of it was made anew.
    // uvs, for a textured one, are its texture coordinates, a corner after
    // another; they stay with the corners as those move.
    bool update(const PolyMesh &mesh, Shading shading, const QVector<QVector2D> &uvs = {});
    const Mesh &drawn() const { return m_drawn; }

    // What the last update changed, when it returned true: the positions
    // (new ones, at the end, not among them), and whether any triangle has
    // other corners than before.
    const std::vector<int> &changedPositions() const { return m_changed; }
    bool indicesChanged() const { return !m_changedTriangles.empty(); }
    const std::vector<int> &changedTriangles() const { return m_changedTriangles; }

private:
    void build(const PolyMesh &mesh, Shading shading, const QVector<QVector2D> &uvs);
    void setTangent(int vertex, int position, const VertexFaces &around);

    PolyMesh m_mesh;
    Shading m_shading = Shading::Auto;
    QVector<QVector2D> m_uvs;
    bool m_built = false;
    Mesh m_drawn;
    std::vector<QVector3D> m_ways;          // Each face's normal.
    std::vector<int> m_starts;              // Each face's first corner, all numbered in a row.
    std::vector<int> m_firstTriangle;       // Each face's first triangle.
    std::vector<std::array<int, 3>> m_cuts; // Each triangle's corners in its face.
    std::vector<int> m_positionOf;          // Each corner's position in m_drawn.
    std::vector<int> m_firstOf, m_nextOf;   // Each vertex's positions, one after another.
    std::vector<int> m_changed;
    std::vector<int> m_changedTriangles;
};
