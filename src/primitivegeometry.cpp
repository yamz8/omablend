#include "primitivegeometry.h"

#include "meshes.h"

void PrimitiveGeometry::setKind(const QString &kind) {
    if (kind == m_kind)
        return;
    m_kind = kind;

    const Mesh mesh = makeMesh(kind);
    clear();

    // Position then normal, three floats each, for every vertex.
    QByteArray vertices(mesh.positions.size() * 6 * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(vertices.data());
    QVector3D low, high;
    for (qsizetype i = 0; i < mesh.positions.size(); ++i) {
        const QVector3D &p = mesh.positions[i], &n = mesh.normals[i];
        *out++ = p.x(), *out++ = p.y(), *out++ = p.z();
        *out++ = n.x(), *out++ = n.y(), *out++ = n.z();
        low = i ? QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z())) : p;
        high = i ? QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z())) : p;
    }
    const QByteArray indices(reinterpret_cast<const char *>(mesh.indices.constData()),
                             mesh.indices.size() * qsizetype(sizeof(quint32)));

    setVertexData(vertices);
    setIndexData(indices);
    setStride(6 * sizeof(float));
    setBounds(low, high);
    setPrimitiveType(PrimitiveType::Triangles);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
    addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
    update();
    emit kindChanged();
}
