#include "meshgeometry.h"

#include "texcoords.h"

void MeshGeometry::setMesh(const QVariant &value) {
    const PolyMesh mesh = value.value<PolyMesh>();
    if (m_built && mesh == m_mesh)
        return;
    m_mesh = mesh;
    m_built = true;
    rebuild();
    emit meshChanged();
}

void MeshGeometry::setShading(const QString &name) {
    Shading shading = Shading::Auto;
    if (!shadingFromName(name, &shading) || shading == m_shading)
        return;
    m_shading = shading;
    // Before the mesh arrives there is nothing to shade yet.
    if (m_built)
        rebuild();
    emit shadingChanged();
}

void MeshGeometry::setTexture(const QVariantMap &texture) {
    // Only what the coordinates are made from counts; the images are the
    // material's.
    auto shape = [](const QVariantMap &map) {
        return map.isEmpty() ? QVariantList()
                             : QVariantList{map.value("size"), map.value("rotation"), map.value("upright")};
    };
    const bool same = shape(texture) == shape(m_texture);
    m_texture = texture;
    if (same)
        return;
    if (m_built)
        rebuild();
    emit textureChanged();
}

void MeshGeometry::setKind(const QString &kind) {
    if (kind == m_kind)
        return;
    m_kind = kind;
    if (m_built && textured())
        rebuild();
    emit kindChanged();
}

void MeshGeometry::setObjectScale(const QVector3D &scale) {
    if (scale == m_scale)
        return;
    m_scale = scale;
    // An untextured object's geometry doesn't depend on its scale.
    if (m_built && textured())
        rebuild();
    emit objectScaleChanged();
}

void MeshGeometry::rebuild() {
    Mesh triangles;
    if (textured()) {
        TextureMapping mapping;
        mapping.kind = m_kind;
        mapping.scale = m_scale;
        mapping.size = m_texture.value("size").toFloat();
        mapping.rotation = m_texture.value("rotation").toFloat();
        mapping.upright = m_texture.value("upright").toBool();
        triangles = triangulateTextured(m_mesh, m_shading, mapping);
    } else {
        triangles = triangulate(m_mesh, m_shading);
    }
    clear();

    // Position then normal, three floats each, for every vertex; a textured
    // one adds its coordinate (two), tangent and binormal (three each).
    const bool uv = !triangles.texcoords.isEmpty();
    const int floats = uv ? 14 : 6;
    QByteArray vertices(triangles.positions.size() * floats * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(vertices.data());
    QVector3D low, high;
    for (qsizetype i = 0; i < triangles.positions.size(); ++i) {
        const QVector3D &p = triangles.positions[i], &n = triangles.normals[i];
        *out++ = p.x(), *out++ = p.y(), *out++ = p.z();
        *out++ = n.x(), *out++ = n.y(), *out++ = n.z();
        if (uv) {
            const QVector2D &t = triangles.texcoords[i];
            const QVector3D &tangent = triangles.tangents[i], &binormal = triangles.binormals[i];
            *out++ = t.x(), *out++ = t.y();
            *out++ = tangent.x(), *out++ = tangent.y(), *out++ = tangent.z();
            *out++ = binormal.x(), *out++ = binormal.y(), *out++ = binormal.z();
        }
        low = i ? QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z())) : p;
        high = i ? QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z())) : p;
    }
    const QByteArray indices(reinterpret_cast<const char *>(triangles.indices.constData()),
                             triangles.indices.size() * qsizetype(sizeof(quint32)));

    setVertexData(vertices);
    setIndexData(indices);
    setStride(floats * sizeof(float));
    setBounds(low, high);
    setPrimitiveType(PrimitiveType::Triangles);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
    if (uv) {
        addAttribute(Attribute::TexCoord0Semantic, 6 * sizeof(float), Attribute::F32Type);
        addAttribute(Attribute::TangentSemantic, 8 * sizeof(float), Attribute::F32Type);
        addAttribute(Attribute::BinormalSemantic, 11 * sizeof(float), Attribute::F32Type);
    }
    addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
    update();
}
