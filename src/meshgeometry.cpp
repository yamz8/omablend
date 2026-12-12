#include "meshgeometry.h"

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

void MeshGeometry::rebuild() {
    const Mesh triangles = triangulate(m_mesh, m_shading);
    clear();

    // Position then normal, three floats each, for every vertex.
    QByteArray vertices(triangles.positions.size() * 6 * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(vertices.data());
    QVector3D low, high;
    for (qsizetype i = 0; i < triangles.positions.size(); ++i) {
        const QVector3D &p = triangles.positions[i], &n = triangles.normals[i];
        *out++ = p.x(), *out++ = p.y(), *out++ = p.z();
        *out++ = n.x(), *out++ = n.y(), *out++ = n.z();
        low = i ? QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z())) : p;
        high = i ? QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z())) : p;
    }
    const QByteArray indices(reinterpret_cast<const char *>(triangles.indices.constData()),
                             triangles.indices.size() * qsizetype(sizeof(quint32)));

    setVertexData(vertices);
    setIndexData(indices);
    setStride(6 * sizeof(float));
    setBounds(low, high);
    setPrimitiveType(PrimitiveType::Triangles);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
    addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
    update();
}
