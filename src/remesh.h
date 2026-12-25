#pragma once

#include <QString>
#include <QStringList>

#include "meshes.h"

// Making a mesh's faces anew over the same surface: even ones, to sculpt, or
// fewer. Both are pure functions, take the mesh at the size it is shown, and
// say in `error` why one can't be done.

struct Remeshed {
    PolyMesh mesh;
    QString error;
    // The same in a word, for the window to say in its own language: "open" for
    // a sheet, "fine" for a size that makes too many faces, "coarse" for one the
    // shape would be lost in, "few" where it has no more faces than asked for.
    QString why;
    // The attributes that didn't come along, as they are on edges.
    QStringList lost;
    bool ok() const { return error.isEmpty(); }
};

// The most faces a remesh makes, and the most places it looks at to do so.
constexpr int maxRemeshedFaces = 1000000;
constexpr double maxRemeshGrid = 5e8;

// The surface of the solid in quads whose sides are about `size` long, all of
// them joined up with no border and no edge that more than two faces share.
// Parts that pass into one another become one, and what is thinner than the
// size may be lost. Small holes in the mesh are closed; one that holds no space,
// like a plane, is refused. Edges come out rounded over about one size.
//
// Materials and values on points, faces and corners are those of the nearest
// place on the surface before.
Remeshed remeshed(const PolyMesh &mesh, float size);
// A size that suits a mesh when none is said: its longest side in 80.
float usualRemeshSize(const PolyMesh &mesh);

// The mesh in triangles, no more than `faces` of them where that can be done
// without tearing it or folding it over, those taken away that say the least
// about its shape. Its borders, and the seams between materials and in texture
// coordinates, stay where they are.
Remeshed simplified(const PolyMesh &mesh, int faces);
