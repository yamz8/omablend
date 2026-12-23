#pragma once

#include <memory>
#include <vector>

#include "meshes.h"

// Which faces meet at each vertex, so that what a small change touches is
// found without walking the whole mesh.
class VertexFaces {
public:
    struct Corner {
        int face;
        int corner; // Which of the face's corners is at the vertex.
    };
    struct Corners {
        const Corner *first, *last;
        const Corner *begin() const { return first; }
        const Corner *end() const { return last; }
        qsizetype size() const { return last - first; }
    };

    explicit VertexFaces(const FaceList &faces);
    // The corners at a vertex, by face; none for one no face uses.
    Corners at(int vertex) const;

private:
    std::vector<int> m_firstAt;
    std::vector<Corner> m_corners;
};

// Worked out once for as long as the faces stay the same: moving vertices
// changes nothing here.
std::shared_ptr<const VertexFaces> vertexFaces(const PolyMesh &mesh);
