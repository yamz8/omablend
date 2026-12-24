#pragma once

#include <QHash>
#include <QVector>
#include <optional>

#include "meshes.h"
#include "texcoords.h"

// Numbers the different geometries of a scene from 0, so what is made from
// one (a list of triangles, a place in a file) is made once however many
// objects have it. Two objects have the same when their meshes hold the same
// data, are shaded the same and, for a textured one, lay the texture the
// same. Copies share their data until they are edited, so telling costs next
// to nothing; meshes that are alike by chance count as different.
class LikeMeshes {
public:
    // The number of this one, which is count() - 1 when it is new.
    int numberOf(const PolyMesh &mesh, Shading shading, const std::optional<TextureMapping> &mapping) {
        QVector<int> &near = m_byData[mesh.vertices.constData()];
        for (int number : std::as_const(near))
            if (same(m_kinds[number], mesh, shading, mapping))
                return number;
        near << int(m_kinds.size());
        m_kinds << Kind{mesh, shading, mapping};
        return int(m_kinds.size()) - 1;
    }
    // Its number when it has one, or -1.
    int find(const PolyMesh &mesh, Shading shading, const std::optional<TextureMapping> &mapping) const {
        for (int number : m_byData.value(mesh.vertices.constData()))
            if (same(m_kinds[number], mesh, shading, mapping))
                return number;
        return -1;
    }
    int count() const { return int(m_kinds.size()); }

private:
    // Holding the mesh keeps its data, and so its address, its own.
    struct Kind {
        PolyMesh mesh;
        Shading shading;
        std::optional<TextureMapping> mapping;
    };
    static bool same(const Kind &kind, const PolyMesh &mesh, Shading shading, const std::optional<TextureMapping> &mapping) {
        return kind.shading == shading && sameMapping(kind.mapping, mapping) && kind.mesh.vertices.constData() == mesh.vertices.constData()
            && kind.mesh.faces == mesh.faces && kind.mesh.attributes == mesh.attributes;
    }
    static bool sameMapping(const std::optional<TextureMapping> &a, const std::optional<TextureMapping> &b) {
        if (!a || !b)
            return !a && !b;
        return a->kind == b->kind && a->scale == b->scale && a->size == b->size && a->rotation == b->rotation && a->upright == b->upright;
    }
    QVector<Kind> m_kinds;
    QHash<const void *, QVector<int>> m_byData;
};
