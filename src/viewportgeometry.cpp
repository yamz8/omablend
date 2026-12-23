#include "viewportgeometry.h"

#include <QVector3D>
#include <QVector>
#include <QtMath>

#include <cmath>

#include "backend.h"
#include "lights.h"
#include "meshedit.h"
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

void AxisLineGeometry::setDirection(const QVector3D &direction) {
    if (direction == m_direction)
        return;
    m_direction = direction;
    rebuild();
    emit axisChanged();
}

void AxisLineGeometry::rebuild() {
    const float reach = 500;
    const QVector3D direction = !m_direction.isNull() ? m_direction.normalized()
        : m_axis == "y" ? QVector3D(0, 1, 0) : (m_axis == "z" ? QVector3D(0, 0, 1) : QVector3D(1, 0, 0));
    setLines(this, {direction * -reach, direction * reach});
}

void SelectionBoxGeometry::setMesh(const QVariant &value) {
    const PolyMesh mesh = value.value<PolyMesh>();
    if (m_built && mesh == m_mesh)
        return;
    m_mesh = mesh;
    m_built = true;
    rebuild();
    emit meshChanged();
}

void SelectionBoxGeometry::setObjectScale(const QVector3D &scale) {
    if (scale == m_scale)
        return;
    m_scale = scale;
    if (m_built)
        rebuild();
    emit objectScaleChanged();
}

void SelectionBoxGeometry::rebuild() {
    if (m_mesh.vertices.isEmpty()) {
        setLines(this, {});
        return;
    }
    QVector3D low = m_mesh.vertices.first(), high = low;
    for (const QVector3D &p : std::as_const(m_mesh.vertices)) {
        low = QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z()));
        high = QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z()));
    }
    // A little outside the faces, so the box never sinks into them: in the
    // scene the same all round, less on a small object, and more on a very
    // large one, which is seen from so far that a hair couldn't be told apart.
    const QVector3D size = (high - low) * m_scale;
    const float longest = qMax(qMax(qAbs(size.x()), qAbs(size.y())), qAbs(size.z()));
    const float gap = qMax(0.04f * qMin(1.0f, longest), 0.003f * longest);
    for (int i = 0; i < 3; ++i) {
        const float pad = gap / qMax(qAbs(m_scale[i]), 1e-6f);
        low[i] -= pad;
        high[i] += pad;
    }
    auto corner = [&](int i) { return QVector3D(i & 1 ? high.x() : low.x(), i & 2 ? high.y() : low.y(), i & 4 ? high.z() : low.z()); };
    QVector<QVector3D> points;
    // Each pair of corners that differ in one coordinate is an edge.
    for (int a = 0; a < 8; ++a)
        for (int bit = 1; bit < 8; bit <<= 1)
            if (!(a & bit))
                points << corner(a) << corner(a | bit);
    setLines(this, points);
}

void MeshWireGeometry::setMesh(const QVariant &value) {
    const PolyMesh mesh = value.value<PolyMesh>();
    if (m_built && mesh == m_mesh)
        return;
    m_mesh = mesh;
    m_built = true;
    QVector<QVector3D> points;
    for (const MeshEdge &edge : meshEdges(mesh))
        points << mesh.vertices[edge.a] << mesh.vertices[edge.b];
    m_lines = int(points.size() / 2);
    setLines(this, points);
    emit meshChanged();
}

EditOverlayGeometry::EditOverlayGeometry(QQuick3DObject *parent) : QQuick3DGeometry(parent) { rebuild(); }

QObject *EditOverlayGeometry::scene() const { return m_backend; }

void EditOverlayGeometry::setScene(QObject *scene) {
    auto *backend = qobject_cast<Backend *>(scene);
    if (backend == m_backend)
        return;
    if (m_backend)
        disconnect(m_backend, nullptr, this, nullptr);
    m_backend = backend;
    if (backend) {
        // Anything in the scene may move the edited mesh; the rebuild is
        // cheap, and nothing is built outside edit mode.
        for (auto signal : {&Backend::editingChanged, &Backend::elementModeChanged, &Backend::elementsChanged})
            connect(backend, signal, this, &EditOverlayGeometry::rebuild);
        connect(backend, &QAbstractItemModel::dataChanged, this, &EditOverlayGeometry::rebuild);
        connect(backend, &QAbstractItemModel::modelReset, this, &EditOverlayGeometry::rebuild);
        connect(backend, &QAbstractItemModel::rowsRemoved, this, &EditOverlayGeometry::rebuild);
    }
    rebuild();
    emit changed();
}

void EditOverlayGeometry::setCamera(OrbitCamera *camera) {
    if (camera == m_camera)
        return;
    if (m_camera)
        disconnect(m_camera, nullptr, this, nullptr);
    m_camera = camera;
    if (camera) {
        connect(camera, &OrbitCamera::changed, this, &EditOverlayGeometry::rebuild);
        connect(camera, &OrbitCamera::viewSizeChanged, this, &EditOverlayGeometry::rebuild);
    }
    rebuild();
    emit changed();
}

void EditOverlayGeometry::setPart(const QString &part) {
    if (part == m_part)
        return;
    m_part = part;
    rebuild();
    emit changed();
}

void EditOverlayGeometry::setColor(const QColor &color) {
    if (color == m_color)
        return;
    m_color = color;
    rebuild();
    emit changed();
}

void EditOverlayGeometry::setSelectedColor(const QColor &color) {
    if (color == m_selectedColor)
        return;
    m_selectedColor = color;
    rebuild();
    emit changed();
}

void EditOverlayGeometry::rebuild() {
    // Position then color, three floats and four, for every corner of every
    // triangle.
    QVector<float> data;
    const SceneObject *object = m_backend ? m_backend->editObject() : nullptr;
    if (object && m_camera && m_camera->viewHeight() > 0) {
        const QMatrix4x4 transform = objectTransform(*object);
        const PolyMesh &mesh = object->mesh;
        QVector<QVector3D> points;
        for (const QVector3D &vertex : mesh.vertices)
            points << transform.map(vertex);
        const QVector3D eye = m_camera->position();
        // World units per logical pixel at a distance from the camera.
        const double perPixel = 2 * std::tan(qDegreesToRadians(m_camera->fieldOfView()) / 2) / m_camera->viewHeight();
        auto lift = [&](const QVector3D &p, float amount) { return p + (eye - p) * amount; };
        auto corner = [&](const QVector3D &p, const QColor &color) {
            data << p.x() << p.y() << p.z() << linear(color.redF()) << linear(color.greenF()) << linear(color.blueF())
                 << float(color.alphaF());
        };
        auto quad = [&](const QVector3D &a, const QVector3D &b, const QVector3D &c, const QVector3D &d, const QColor &color) {
            corner(a, color), corner(b, color), corner(c, color);
            corner(a, color), corner(c, color), corner(d, color);
        };

        if (m_part == "faces") {
            const QSet<int> faces = m_backend->coveredFaces();
            const Mesh triangles = triangulate(mesh);
            for (qsizetype t = 0; t < triangles.faceOf.size(); ++t) {
                if (!faces.contains(triangles.faceOf[t]))
                    continue;
                for (int k = 0; k < 3; ++k)
                    corner(lift(transform.map(triangles.positions[triangles.indices[t * 3 + k]]), 0.001f), m_selectedColor);
            }
        } else {
            const QSet<MeshEdge> selected = m_backend->coveredEdges();
            // Unselected first, so a selected edge drawn over the same
            // pixels wins.
            for (int pass = 0; pass < 2; ++pass) {
                for (const MeshEdge &edge : meshEdges(mesh)) {
                    const bool on = selected.contains(edge);
                    if (on != (pass == 1))
                        continue;
                    const QVector3D a = lift(points[edge.a], on ? 0.003f : 0.002f);
                    const QVector3D b = lift(points[edge.b], on ? 0.003f : 0.002f);
                    // A ribbon square to the line of sight, as wide on screen
                    // at each end as the edge should be.
                    const QVector3D middle = (a + b) / 2;
                    QVector3D side = QVector3D::crossProduct(b - a, eye - middle);
                    if (side.lengthSquared() < 1e-12f)
                        continue;
                    side.normalize();
                    const float width = float((on ? selectedEdgeWidth : edgeWidth) / 2 * perPixel);
                    const QVector3D sa = side * width * (eye - a).length(), sb = side * width * (eye - b).length();
                    quad(a - sa, b - sb, b + sb, a + sa, on ? m_selectedColor : m_color);
                }
            }
            if (m_backend->elementModeValue() == Backend::VertexMode) {
                const QSet<int> chosen = m_backend->elements().vertices;
                const QVector3D right = m_camera->right(), up = m_camera->up();
                for (int pass = 0; pass < 2; ++pass) {
                    for (int v = 0; v < points.size(); ++v) {
                        const bool on = chosen.contains(v);
                        if (on != (pass == 1))
                            continue;
                        const QVector3D p = lift(points[v], 0.004f);
                        const float half = float((on ? selectedVertexSize : vertexSize) / 2 * perPixel * (eye - p).length());
                        const QVector3D r = right * half, u = up * half;
                        quad(p - r - u, p + r - u, p + r + u, p - r + u, on ? m_selectedColor : m_color);
                    }
                }
            }
        }
    }

    m_triangles = int(data.size() / 21);
    QVector3D low, high;
    for (qsizetype i = 0; i + 6 < data.size(); i += 7) {
        const QVector3D p(data[i], data[i + 1], data[i + 2]);
        low = i ? QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z())) : p;
        high = i ? QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z())) : p;
    }
    clear();
    setVertexData(QByteArray(reinterpret_cast<const char *>(data.constData()), data.size() * qsizetype(sizeof(float))));
    setStride(7 * sizeof(float));
    setBounds(low, high);
    setPrimitiveType(PrimitiveType::Triangles);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::ColorSemantic, 3 * sizeof(float), Attribute::F32Type);
    update();
    emit changed();
}

void GizmoGeometry::setKind(const QString &kind) {
    if (kind == m_kind)
        return;
    m_kind = kind;
    rebuild();
}

void GizmoGeometry::setSpotAngle(double degrees) {
    if (qFuzzyCompare(degrees, m_spotAngle))
        return;
    m_spotAngle = degrees;
    rebuild();
}

void GizmoGeometry::setFieldOfView(double degrees) {
    if (qFuzzyCompare(degrees, m_fieldOfView))
        return;
    m_fieldOfView = degrees;
    rebuild();
}

void GizmoGeometry::setAspect(double aspect) {
    if (qFuzzyCompare(aspect, m_aspect))
        return;
    m_aspect = aspect;
    rebuild();
}

void GizmoGeometry::rebuild() {
    const QVector<QVector3D> lines = gizmoLines(m_kind, float(m_spotAngle), float(m_fieldOfView), float(m_aspect));
    setLines(this, lines);
    m_lines = int(lines.size() / 2);
    emit changed();
}
