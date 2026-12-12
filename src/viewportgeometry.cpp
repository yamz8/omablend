#include "viewportgeometry.h"

#include <QVector3D>
#include <QVector>

#include <cmath>

#include "picking.h"

namespace {

// Vertex colors reach the shader as they are, while a material's baseColor
// is taken as sRGB and made linear first; baking the same conversion in
// keeps the grid's axes the very colors the theme names.
float linear(double channel) {
    return float(channel <= 0.04045 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4));
}

QColor mix(const QColor &from, const QColor &to, double amount) {
    return QColor::fromRgbF(float(from.redF() + (to.redF() - from.redF()) * amount),
                            float(from.greenF() + (to.greenF() - from.greenF()) * amount),
                            float(from.blueF() + (to.blueF() - from.blueF()) * amount));
}

void setLines(QQuick3DGeometry *geometry, const QVector<QVector3D> &points) {
    QByteArray vertices(points.size() * 3 * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(vertices.data());
    QVector3D low = points.value(0), high = low;
    for (const QVector3D &p : points) {
        *out++ = p.x(), *out++ = p.y(), *out++ = p.z();
        low = QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z()));
        high = QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z()));
    }
    geometry->clear();
    geometry->setVertexData(vertices);
    geometry->setStride(3 * sizeof(float));
    geometry->setBounds(low, high);
    geometry->setPrimitiveType(QQuick3DGeometry::PrimitiveType::Lines);
    geometry->addAttribute(QQuick3DGeometry::Attribute::PositionSemantic, 0, QQuick3DGeometry::Attribute::F32Type);
    geometry->update();
}

} // namespace

GroundGridGeometry::GroundGridGeometry(QQuick3DObject *parent) : QQuick3DGeometry(parent) { rebuild(); }

void GroundGridGeometry::setForeground(const QColor &color) {
    if (color == m_foreground)
        return;
    m_foreground = color;
    rebuild();
    emit changed();
}

void GroundGridGeometry::setBackground(const QColor &color) {
    if (color == m_background)
        return;
    m_background = color;
    rebuild();
    emit changed();
}

void GroundGridGeometry::setXColor(const QColor &color) {
    if (color == m_xColor)
        return;
    m_xColor = color;
    rebuild();
    emit changed();
}

void GroundGridGeometry::setZColor(const QColor &color) {
    if (color == m_zColor)
        return;
    m_zColor = color;
    rebuild();
    emit changed();
}

void GroundGridGeometry::rebuild() {
    // Position then color, three floats and four, for every vertex. Each
    // line is cut at every crossing so its color can fade along it.
    QVector<float> data;
    data.reserve((2 * extent + 1) * 2 * extent * 2 * 2 * 7);
    auto vertex = [&](float x, float z, const QColor &color, double weight) {
        const double r = std::sqrt(x * x + z * z) / extent;
        const double fade = std::pow(qBound(0.0, 1 - r, 1.0), 1.6);
        const QColor c = mix(m_background, color, weight * fade);
        data << x << 0 << z << linear(c.redF()) << linear(c.greenF()) << linear(c.blueF()) << 1;
    };
    for (int i = -extent; i <= extent; ++i) {
        // Fifth lines are stronger so distances can be read at a glance.
        const double weight = i == 0 ? 0.9 : (i % 5 == 0 ? 0.3 : 0.15);
        const QColor alongX = i == 0 ? m_xColor : m_foreground;
        const QColor alongZ = i == 0 ? m_zColor : m_foreground;
        for (int j = -extent; j < extent; ++j) {
            vertex(j, i, alongX, weight), vertex(j + 1, i, alongX, weight);
            vertex(i, j, alongZ, weight), vertex(i, j + 1, alongZ, weight);
        }
    }

    clear();
    setVertexData(QByteArray(reinterpret_cast<const char *>(data.constData()), data.size() * qsizetype(sizeof(float))));
    setStride(7 * sizeof(float));
    setBounds(QVector3D(-extent, 0, -extent), QVector3D(extent, 0, extent));
    setPrimitiveType(PrimitiveType::Lines);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::ColorSemantic, 3 * sizeof(float), Attribute::F32Type);
    update();
}

AxisLineGeometry::AxisLineGeometry(QQuick3DObject *parent) : QQuick3DGeometry(parent) { rebuild(); }

void AxisLineGeometry::setAxis(const QString &axis) {
    if (axis == m_axis)
        return;
    m_axis = axis;
    rebuild();
    emit axisChanged();
}

void AxisLineGeometry::rebuild() {
    const float reach = 500;
    const QVector3D direction = m_axis == "y" ? QVector3D(0, 1, 0) : (m_axis == "z" ? QVector3D(0, 0, 1) : QVector3D(1, 0, 0));
    setLines(this, {direction * -reach, direction * reach});
}

void SelectionBoxGeometry::setKind(const QString &kind) {
    if (kind == m_kind)
        return;
    m_kind = kind;
    const Mesh &mesh = cachedMesh(kind);
    if (mesh.positions.isEmpty()) {
        setLines(this, {});
    } else {
        QVector3D low = mesh.positions.first(), high = low;
        for (const QVector3D &p : mesh.positions) {
            low = QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z()));
            high = QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z()));
        }
        // A little outside the faces, so the box never sinks into them.
        const QVector3D pad(0.04f, 0.04f, 0.04f);
        low -= pad, high += pad;
        auto corner = [&](int i) { return QVector3D(i & 1 ? high.x() : low.x(), i & 2 ? high.y() : low.y(), i & 4 ? high.z() : low.z()); };
        QVector<QVector3D> points;
        // Each pair of corners that differ in one coordinate is an edge.
        for (int a = 0; a < 8; ++a)
            for (int bit = 1; bit < 8; bit <<= 1)
                if (!(a & bit))
                    points << corner(a) << corner(a | bit);
        setLines(this, points);
    }
    emit kindChanged();
}
