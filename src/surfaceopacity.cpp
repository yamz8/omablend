#include "surfaceopacity.h"

#include <algorithm>
#include <cmath>

#include "meshes.h"
#include "sceneimage.h"

SurfaceOpacity::SurfaceOpacity(const SceneTexture &texture) {
    if (!texture.isClear())
        return;
    const bool own = texture.opacity.isEmpty();
    // A builtin has no alpha, and an image that can't be read hides nothing.
    m_image = sceneimage::load(own ? texture.image : texture.opacity);
    m_channel = own ? 3 : 0;
    m_once = liesOnce(texture.fit);
    m_cut = texture.alpha == TextureAlpha::Cut;
    m_cutoff = texture.cutoff;
}

float SurfaceOpacity::at(QVector2D place) const {
    // Bilinear, as the graphics card has it and Map in pathtrace.cpp.
    const int w = m_image.width(), h = m_image.height();
    const auto within = [this](float t) { return m_once ? std::clamp(t, 0.0f, 1.0f) : t - std::floor(t); };
    const float x = within(place.x()) * float(w) - 0.5f, y = (1 - within(place.y())) * float(h) - 0.5f;
    const int x0 = int(std::floor(x)), y0 = int(std::floor(y));
    const float fx = x - float(x0), fy = y - float(y0);
    const auto texel = [&](int i, int j) {
        i = m_once ? std::clamp(i, 0, w - 1) : (i % w + w) % w;
        j = m_once ? std::clamp(j, 0, h - 1) : (j % h + h) % h;
        return float(m_image.constScanLine(j)[4 * i + m_channel]);
    };
    const float top = texel(x0, y0) * (1 - fx) + texel(x0 + 1, y0) * fx, bottom = texel(x0, y0 + 1) * (1 - fx) + texel(x0 + 1, y0 + 1) * fx;
    const float there = (top * (1 - fy) + bottom * fy) / 255;
    return m_cut ? (there >= m_cutoff ? 1.0f : 0.0f) : there;
}

float SurfaceOpacity::at(const Mesh &mesh, qsizetype triangle, float u, float v) const {
    if (!isSet() || mesh.texcoords.isEmpty())
        return 1;
    const quint32 *corner = &mesh.indices[3 * triangle];
    return at(mesh.texcoords[corner[0]] * (1 - u - v) + mesh.texcoords[corner[1]] * u + mesh.texcoords[corner[2]] * v);
}
