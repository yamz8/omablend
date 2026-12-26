#pragma once

#include <vector>

#include "meshes.h"

// Which faces share a normal where they meet, and what it is. Everything that
// draws, traces, bakes or writes a surface has its normals from here.

// The flag attribute on edges that marks those to be sharp. With Shading::Smooth
// they are the only sharp ones, with Auto they are sharp as well as those that
// turn by more than smoothAngle, and with Flat every edge is sharp already.
inline const QString sharpName = QStringLiteral("sharp");
// Its values, one for each of meshEdges(), or null when no edge is marked.
const QVector<float> *sharpMarks(const PolyMesh &mesh);
// Whether an attribute is those marks, and normals shaded so have all it says.
bool saidByNormals(const PolyMesh &mesh, const Attribute &attribute, Shading shading);

// A face's corner at a vertex.
struct FanCorner {
    int face;
    float angle;
    // How far the face runs from here: the shorter of its two edges.
    float reach;
};
FanCorner cornerOf(const PolyMesh &mesh, int f, qsizetype c);

// Where each face's corners begin when all are numbered one after another,
// and how many there are at the end.
std::vector<int> cornerStarts(const PolyMesh &mesh);

// The marked edges at a vertex part the faces round it into fans: two are in
// one when there is a way from the one to the other across edges that aren't
// marked. So a mark that ends at a vertex with no other parts nothing there.
// This is each corner's fan, by a number that corners share only at the same
// vertex and in the same fan: the vertex's own for its first, and past the last
// vertex for others. Empty when marks part nothing, and then every corner's is
// its vertex.
std::vector<int> cornerFans(const PolyMesh &mesh, const std::vector<int> &starts);

// The normal at each of the corners that meet in one fan, out getting as many.
// ways is every face's own direction. The corners' reach is changed: faces that
// lie flat together get that of the farthest.
void fanNormals(FanCorner *corners, int count, const std::vector<QVector3D> &ways, Shading shading, QVector3D *out);
