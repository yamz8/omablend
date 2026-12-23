#include "topology.h"

#include <algorithm>

#include "recent.h"

VertexFaces::VertexFaces(const FaceList &faces) {
    int most = -1;
    for (const Face face : faces)
        for (int vertex : face)
            most = std::max(most, vertex);
    m_firstAt.assign(size_t(most) + 2, 0);
    for (const Face face : faces)
        for (int vertex : face)
            ++m_firstAt[size_t(vertex) + 1];
    for (size_t v = 1; v < m_firstAt.size(); ++v)
        m_firstAt[v] += m_firstAt[v - 1];
    m_corners.resize(size_t(m_firstAt.back()));
    std::vector<int> next(m_firstAt.begin(), m_firstAt.end() - 1);
    for (int f = 0; f < faces.size(); ++f) {
        const Face face = faces.at(f);
        for (int c = 0; c < face.size(); ++c)
            m_corners[size_t(next[size_t(face[c])]++)] = {f, c};
    }
}

VertexFaces::Corners VertexFaces::at(int vertex) const {
    if (vertex < 0 || size_t(vertex) + 1 >= m_firstAt.size())
        return {nullptr, nullptr};
    return {m_corners.data() + m_firstAt[size_t(vertex)], m_corners.data() + m_firstAt[size_t(vertex) + 1]};
}

std::shared_ptr<const VertexFaces> vertexFaces(const PolyMesh &mesh) {
    static Recent<FaceList, std::shared_ptr<const VertexFaces>> recent;
    return recent.get(mesh.faces, mesh.faces.size(), [&] { return std::make_shared<const VertexFaces>(mesh.faces); });
}
