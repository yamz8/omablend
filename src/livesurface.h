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
    // Makes what the first move would otherwise have to wait for.
    void ready() {
        m_mesh.vertices.detach();
        m_drawn.indices.detach();
        // With room for the positions that are made where a surface is creased.
        const qsizetype room = m_drawn.positions.size() + m_drawn.positions.size() / 16 + 1000;
        for (QVector<QVector3D> *each : {&m_drawn.positions, &m_drawn.normals, &m_drawn.tangents, &m_drawn.binormals})
            if (!each->isEmpty())
                each->reserve(room);
        if (!m_drawn.texcoords.isEmpty())
            m_drawn.texcoords.reserve(room);
        m_nextOf.reserve(size_t(room));
        m_vertexOf.reserve(size_t(room));
        m_faceSeen.resize(size_t(m_mesh.faces.size()));
        m_vertexSeen.resize(size_t(m_mesh.vertices.size()));
    }
    // The same for a stroke of a brush, which says which vertices have moved, to
    // where place(vertex) is, so that the rest are never looked at.
    template <typename Place>
    void move(const std::vector<int> &vertices, const Place &place) {
        QVector3D *all = m_mesh.vertices.data();
        for (int vertex : vertices)
            all[vertex] = place(vertex);
        advance(vertices);
    }
    // Says that these positions are to be drawn anew though nothing has moved.
    void note(const std::vector<int> &positions) {
        m_changed = positions;
        m_changedTriangles.clear();
    }
    // The mesh it is brought to, and the vertex each position is of.
    const PolyMesh &mesh() const { return m_mesh; }
    int vertexOf(int position) const { return m_vertexOf[size_t(position)]; }
    // The vertex's positions, one after another: the first, or -1, and the next.
    int firstOf(int vertex) const { return m_firstOf[size_t(vertex)]; }
    int nextOf(int position) const { return m_nextOf[size_t(position)]; }

    // What the last update changed, when it returned true: the positions
    // (new ones, at the end, not among them), and whether any triangle has
    // other corners than before.
    const std::vector<int> &changedPositions() const { return m_changed; }
    bool indicesChanged() const { return !m_changedTriangles.empty(); }
    const std::vector<int> &changedTriangles() const { return m_changedTriangles; }

private:
    void build(const PolyMesh &mesh, Shading shading, const QVector<QVector2D> &uvs);
    void advance(const std::vector<int> &moved);
    void setTangent(int vertex, int position, const VertexFaces &around, QVector3D *tangent, QVector3D *binormal) const;

    PolyMesh m_mesh;
    Shading m_shading = Shading::Auto;
    QVector<QVector2D> m_uvs;
    bool m_built = false;
    Mesh m_drawn;
    std::vector<QVector3D> m_ways;          // Each face's normal.
    std::vector<int> m_starts;              // Each face's first corner, all numbered in a row.
    std::vector<int> m_fans;                // Each corner's fan, empty where no marks part any.
    std::vector<int> m_firstTriangle;       // Each face's first triangle.
    std::vector<std::array<int, 3>> m_cuts; // Each triangle's corners in its face.
    std::vector<int> m_positionOf;          // Each corner's position in m_drawn.
    std::vector<int> m_firstOf, m_nextOf;   // Each vertex's positions, one after another.
    std::vector<int> m_vertexOf;            // Each position's vertex.
    std::vector<int> m_changed;
    std::vector<int> m_changedTriangles;
    // For advance(), a mark for each face and vertex, all 0 between.
    std::vector<char> m_faceSeen, m_vertexSeen;
};
