#include "meshgeometry.h"

#include "texcoords.h"

void MeshGeometry::setMesh(const QVariant &value) {
    const PolyMesh mesh = value.value<PolyMesh>();
    if (m_built && mesh == m_mesh)
        return;
    // The same faces with vertices moved, as dragging them gives: large ones
    // are followed rather than made anew. A small one is as quick to remake.
    // A texture laid by the mesh's shape shifts as that does, all over; one
    // laid by its own coordinates goes with it.
    const bool stays = !textured()
        || (ownTextureCoordinates(mesh) && ownTextureCoordinates(m_mesh) && *ownTextureCoordinates(mesh) == *ownTextureCoordinates(m_mesh));
    const bool dragged = m_built && stays && mesh.faces.size() >= 1000 && mesh.vertices.size() == m_mesh.vertices.size()
        && mesh.faces == m_mesh.faces;
    m_mesh = mesh;
    m_built = true;
    if (!dragged || !follow())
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

// Brings the live surface, and what is drawn, to the mesh. Only what moved is
// written, unless there are more positions than there were.
bool MeshGeometry::follow() {
    const qsizetype before = m_live.drawn().positions.size();
    const bool partly = m_live.update(m_mesh, m_shading, m_uvs) && m_isLive;
    const Mesh &surface = m_live.drawn();
    if (!partly || surface.positions.size() != before) {
        draw(surface);
        m_isLive = true;
        return true;
    }
    QByteArray vertices = vertexData();
    // Given back below: holding the only copy saves making another.
    setVertexData(QByteArray());
    auto *all = reinterpret_cast<float *>(vertices.data());
    QVector3D low = boundsMin(), high = boundsMax();
    for (int i : m_live.changedPositions()) {
        const QVector3D &p = surface.positions[i], &n = surface.normals[i];
        float *out = all + qsizetype(i) * (m_uvs.isEmpty() ? 6 : 14);
        *out++ = p.x(), *out++ = p.y(), *out++ = p.z();
        *out++ = n.x(), *out++ = n.y(), *out++ = n.z();
        if (!m_uvs.isEmpty()) {
            const QVector2D &t = surface.texcoords[i];
            const QVector3D &tangent = surface.tangents[i], &binormal = surface.binormals[i];
            *out++ = t.x(), *out++ = t.y();
            *out++ = tangent.x(), *out++ = tangent.y(), *out++ = tangent.z();
            *out++ = binormal.x(), *out++ = binormal.y(), *out++ = binormal.z();
        }
        low = QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z()));
        high = QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z()));
    }
    setVertexData(vertices);
    if (m_live.indicesChanged())
        setIndexData(QByteArray(reinterpret_cast<const char *>(surface.indices.constData()),
                                surface.indices.size() * qsizetype(sizeof(quint32))));
    // Never drawn in: a little too large does no harm.
    setBounds(low, high);
    update();
    return true;
}

void MeshGeometry::rebuild() {
    m_isLive = false;
    m_uvs.clear();
    Mesh triangles;
    if (textured()) {
        TextureMapping mapping;
        mapping.kind = m_kind;
        mapping.scale = m_scale;
        mapping.size = m_texture.value("size").toFloat();
        mapping.rotation = m_texture.value("rotation").toFloat();
        mapping.upright = m_texture.value("upright").toBool();
        const QVector<QVector<QVector2D>> laid = textureCoordinates(m_mesh, mapping);
        triangles = triangulate(m_mesh, m_shading, laid);
        // Kept for a drag to go on from.
        if (ownTextureCoordinates(m_mesh)) {
            m_uvs.reserve(m_mesh.faces.cornerCount());
            for (const QVector<QVector2D> &face : laid)
                m_uvs += face;
        }
    } else {
        triangles = triangulate(m_mesh, m_shading);
    }
    draw(triangles);
}

void MeshGeometry::draw(const Mesh &triangles) {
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
