#pragma once

#include "meshes.h"

// The surface with fewer triangles, for drawing it from afar: edges are
// drawn together, the ones that change the shape least first, as long as it
// stays within a distance of what it was, given as a share of its longest
// side. Flat and gently curved parts go first, and what is thin keeps its
// thickness. (The way of Garland and Heckbert, 1997.) A surface that gains
// too little by it is given back as it is.
Mesh coarseMesh(const Mesh &surface, float within);
// The surface as it is at a scale, which isn't zero any way, and back from it:
// what is near on one that is stretched is told by how it is seen.
Mesh scaledMesh(Mesh surface, const QVector3D &scale);
