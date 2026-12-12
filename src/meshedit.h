#pragma once

#include <QSet>
#include <QVector3D>
#include <QVector>

#include "meshes.h"

// The edits edit mode makes to a PolyMesh, as functions from one mesh to
// the next, so each can be tested without a window and undone by keeping
// the mesh from before.

// An edge between two vertices, the lower index first.
struct MeshEdge {
    int a = 0;
    int b = 0;
    bool operator==(const MeshEdge &other) const { return a == other.a && b == other.b; }
};
inline MeshEdge makeEdge(int a, int b) { return a < b ? MeshEdge{a, b} : MeshEdge{b, a}; }
inline size_t qHash(const MeshEdge &edge, size_t seed = 0) { return ::qHash((quint64(quint32(edge.a)) << 32) | quint32(edge.b), seed); }

// Every edge of the mesh once, ordered by its vertices, so an edge's number
// in this list is the same for the same mesh.
QVector<MeshEdge> meshEdges(const PolyMesh &mesh);

// Whether every face has three or more corners, each a vertex that exists,
// none twice. A file is checked with this before it is believed.
bool isValidMesh(const PolyMesh &mesh);

// Drops the vertices no face uses, renumbering the rest in order. remap, if
// given, gets each old vertex's new number, or -1 for one dropped.
PolyMesh withoutUnusedVertices(const PolyMesh &mesh, QVector<int> *remap = nullptr);

// The faces, edges and vertices a selection of one kind covers: a face is
// covered when all its vertices are (or all its edges), an edge when both
// its ends are.
QSet<int> facesWithin(const PolyMesh &mesh, const QSet<int> &vertices);
QSet<int> facesWithin(const PolyMesh &mesh, const QSet<MeshEdge> &edges);
QSet<MeshEdge> edgesWithin(const PolyMesh &mesh, const QSet<int> &vertices);
QSet<int> verticesOf(const PolyMesh &mesh, const QSet<int> &faces);
QSet<int> verticesOf(const QSet<MeshEdge> &edges);
QSet<MeshEdge> edgesOf(const PolyMesh &mesh, const QSet<int> &faces);

// What an extrusion made: the mesh, the new faces or edges at the front
// (which take over the selection), the vertices that move, and the way the
// faces faced on average (zero for edges, which have no one direction).
struct Extrusion {
    PolyMesh mesh;
    QSet<int> faces;
    QSet<MeshEdge> edges;
    QSet<int> vertices;
    QVector3D normal;
};

// Lifts the faces off the mesh as regions: faces that share an edge move
// together, joined to what they left by a wall on each edge of the region's
// border, with no walls inside it. The faces keep their numbers; the walls
// come after the other faces. A vertex only the region used moves with it
// rather than being copied, so nothing is left behind. The extruded faces
// sit where they were until the vertices are moved.
Extrusion extrudeFaces(const PolyMesh &mesh, const QSet<int> &faces);

// Pulls a copy of each edge away as a new quad, joined at the copied
// vertices where the edges meet.
Extrusion extrudeEdges(const PolyMesh &mesh, const QSet<MeshEdge> &edges);

// Removes what was selected and every face that used it, then any vertex no
// face uses any more.
PolyMesh deleteVertices(const PolyMesh &mesh, const QSet<int> &vertices);
PolyMesh deleteEdges(const PolyMesh &mesh, const QSet<MeshEdge> &edges);
PolyMesh deleteFaces(const PolyMesh &mesh, const QSet<int> &faces);

// Cuts each face once: a triangle into four triangles, any other face into
// one quad per corner around its centre. An edge split for a cut face is
// split in its neighbours too, which gain a corner in the middle of it, so
// the mesh stays closed with no cracks. faces gets the new faces' numbers.
PolyMesh subdivideFaces(const PolyMesh &mesh, const QSet<int> &faces, QSet<int> *newFaces = nullptr);
