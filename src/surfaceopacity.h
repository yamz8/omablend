#pragma once

#include <QImage>
#include <QVector2D>

#include "texture.h"

struct Mesh;

// Where a surface is and where it isn't, as the clear parts of its texture say
// (see SceneTexture::alpha). Whatever meets a surface with rays asks this: the
// traced render, a match's outlines, a click in the window. So a hole in a leaf
// is a hole to all of them, and in the same place the window draws it.
class SurfaceOpacity {
public:
    SurfaceOpacity() = default;
    explicit SurfaceOpacity(const SceneTexture &texture);

    bool isSet() const { return !m_image.isNull(); }
    // How much of the surface there is, from 0 to 1: one or the other where
    // the clear parts are cut out.
    float at(QVector2D place) const;
    // The same for a place in a triangle of a mesh with texture coordinates.
    float at(const Mesh &mesh, qsizetype triangle, float u, float v) const;

private:
    QImage m_image; // Shared with every other that has it.
    int m_channel = 3;
    bool m_once = false, m_cut = false;
    float m_cutoff = 0.5f;
};
