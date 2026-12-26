#include "viewportgeometry.h"

#include "curve.h"

#include "attributes.h"
#include "smoothing.h"
#include "unwrap.h"

#include <QVector3D>
#include <QVector>
#include <QtMath>

#include <cmath>
#include <limits>
#include <numeric>

#include "backend.h"
#include "lights.h"
#include "meshedit.h"
#include "parallel.h"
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

void SelectionBoxGeometry::setUnit(bool unit) {
    if (unit == m_unit)
        return;
    m_unit = unit;
    rebuild();
    emit unitChanged();
}

void SelectionBoxGeometry::rebuild() {
    if (m_mesh.vertices.isEmpty() && !m_unit) {
        setLines(this, {});
        return;
    }
    QVector3D low(-0.5f, -0.5f, -0.5f), high = -low;
    if (!m_unit)
        low = high = m_mesh.vertices.first();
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
    for (int i = 0; i < 3 && !m_unit; ++i) {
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

// A piece's corner: this end, the other end, which corner and nothing.
static constexpr int pieceStride = 8 * sizeof(float);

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
        // Anything in the scene may change the edited mesh; finding that
        // nothing has is quick, and nothing is built outside edit mode.
        for (auto signal : {&Backend::editingChanged, &Backend::elementModeChanged, &Backend::elementsChanged})
            connect(backend, signal, this, &EditOverlayGeometry::rebuild);
        connect(backend, &QAbstractItemModel::dataChanged, this, &EditOverlayGeometry::rebuild);
        connect(backend, &QAbstractItemModel::modelReset, this, &EditOverlayGeometry::rebuild);
        connect(backend, &QAbstractItemModel::rowsRemoved, this, &EditOverlayGeometry::rebuild);
    }
    rebuild();
    emit changed();
}

void EditOverlayGeometry::setPart(const QString &part) {
    if (part == m_part)
        return;
    m_part = part;
    m_mode = -1;
    rebuild();
    emit changed();
}

// Follows the object where it goes, which leaves what is built as it is.
void EditOverlayGeometry::place() {
    const SceneObject *object = m_backend ? m_backend->editObject() : nullptr;
    const QMatrix4x4 to = object ? objectTransform(*object) : QMatrix4x4();
    if (to == m_toScene)
        return;
    m_toScene = to;
    emit changed();
}

// The lines and squares a part is made of, for editoverlay.vert.
void EditOverlayGeometry::putPieces(const QVector<QVector3D> &places, const QVector<MeshEdge> &edges, const QVector<int> &squares,
                                    QByteArray *corners, QByteArray *indices, const QVector<float> &rooms) const {
    // Four corners a piece: this end, the other end and which corner.
    const qsizetype edgeCount = edges.size(), pieces = edgeCount + squares.size();
    corners->resize(pieces * 4 * pieceStride);
    indices->resize(pieces * 6 * qsizetype(sizeof(quint32)));
    auto *floats = reinterpret_cast<float *>(corners->data());
    auto *order = reinterpret_cast<quint32 *>(indices->data());
    // Read by several threads at once, so through what never detaches.
    const MeshEdge *edgeAt = edges.constData();
    const int *squareAt = squares.constData();
    inRuns(pieces, 20000, [&](qsizetype begin, qsizetype end, int) {
        float *out = floats + begin * 32;
        quint32 *index = order + begin * 6;
        const auto corner = [&](const QVector3D &here, const QVector3D &there, float which, float room = 0) {
            *out++ = here.x(), *out++ = here.y(), *out++ = here.z();
            *out++ = there.x(), *out++ = there.y(), *out++ = there.z();
            *out++ = which, *out++ = room;
        };
        for (qsizetype i = begin; i < end; ++i) {
            if (i < edgeCount) {
                // The far end sees the edge run the other way, so its
                // sides are the other way round.
                const QVector3D &a = places[edgeAt[i].a], &b = places[edgeAt[i].b];
                corner(a, b, 0), corner(a, b, 1), corner(b, a, 0), corner(b, a, 1);
            } else {
                const int at = squareAt[i - edgeCount];
                const QVector3D &p = places[at];
                const float room = at < rooms.size() ? rooms[at] : 0;
                corner(p, p, 2, room), corner(p, p, 3, room), corner(p, p, 4, room), corner(p, p, 5, room);
            }
            const quint32 first = quint32(i * 4);
            for (quint32 step : {0, 1, 2, 0, 2, 3})
                *index++ = first + step;
        }
    });
}

void EditOverlayGeometry::drawCurve(const Curve &curve) {
    const QSet<int> elements = m_backend->elements().vertices;
    QVector<QVector3D> places = curveControls(curve);
    QVector<MeshEdge> edges;
    QVector<int> squares;
    const bool chosen = m_part == "chosen";
    if (chosen || m_part == "wire") {
        for (int control : shownCurveControls(curve, elements)) {
            // A point's handles go where it goes, so they are chosen with it.
            const int point = control / 3 * 3;
            if (chosen && control != point)
                edges << MeshEdge{point, control};
            if (!chosen || elements.contains(control) || elements.contains(point))
                squares << control;
        }
    }
    if (m_part == "wire") {
        const int first = int(places.size());
        places += curvePath(curve).places;
        for (int i = first; i + 1 < places.size(); ++i)
            edges << MeshEdge{i, i + 1};
        if (curve.closed)
            edges << MeshEdge{int(places.size()) - 1, first};
    }
    QByteArray corners, indices;
    putPieces(places, edges, squares, &corners, &indices);
    // A mesh drawn after this is another thing altogether.
    m_empty = true;
    m_compact = false;
    if (corners == vertexData() && indices == indexData())
        return;
    m_triangles = int(indices.size() / qsizetype(3 * sizeof(quint32)));
    QVector3D low = places.value(0), high = low;
    for (const QVector3D &p : std::as_const(places))
        for (int axis = 0; axis < 3; ++axis) {
            low[axis] = std::min(low[axis], p[axis]);
            high[axis] = std::max(high[axis], p[axis]);
        }
    clear();
    setVertexData(corners);
    setIndexData(indices);
    setStride(pieceStride);
    setBounds(low, high);
    setPrimitiveType(PrimitiveType::Triangles);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
    addAttribute(Attribute::TexCoord0Semantic, 6 * sizeof(float), Attribute::F32Type);
    addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
    update();
    emit changed();
}

void EditOverlayGeometry::rebuild() {
    place();
    const SceneObject *object = m_backend ? m_backend->editObject() : nullptr;
    if (object && object->mesh.curve) {
        drawCurve(*object->mesh.curve);
        return;
    }
    const PolyMesh mesh = object ? object->mesh : PolyMesh();
    const int mode = object ? int(m_backend->elementModeValue()) : -1;
    const bool vertexMode = object && m_backend->elementModeValue() == Backend::VertexMode;
    QSet<int> vertices, faces;
    QSet<MeshEdge> chosenEdges;
    if (object && m_part == "faces")
        faces = m_backend->coveredFaces();
    const bool chosen = m_part.startsWith("chosen"), points = m_part.endsWith("Points");
    const bool plain = m_part.startsWith("wire");
    // A drag of a very large mesh changes nothing here: EditBlocks draws it.
    if (object && plain && m_compact && !m_empty && mode == m_mode && mesh.vertices.size() == m_mesh.vertices.size()
        && mesh.faces == m_mesh.faces)
        return;
    if (object && chosen) {
        chosenEdges = m_backend->coveredEdges();
        if (vertexMode)
            vertices = m_backend->elements().vertices;
    }
    const bool marked = m_part == "seams" || m_part == "sharp";
    if (object && marked) {
        const ::Attribute *marks = attributeNamed(mesh, m_part == "seams" ? seamName : sharpName);
        if (marks && marks->on == AttributeOn::Edge && marks->width() == 1) {
            const QVector<MeshEdge> all = meshEdges(mesh);
            for (qsizetype i = 0; i < all.size(); ++i)
                if (marks->values[i] != 0)
                    chosenEdges.insert(all[i]);
        }
    }
    // Nor does one with nothing chosen.
    const bool nothing = !plain && vertices.isEmpty() && faces.isEmpty() && chosenEdges.isEmpty();
    if (nothing && !m_empty && m_triangles == 0 && vertexData().isEmpty())
        return;
    if (!m_empty && mode == m_mode && mesh == m_mesh && vertices == m_vertices && faces == m_faces && chosenEdges == m_edges)
        return;
    // With the same elements to draw, only where they are is new.
    const bool onlyMoved = !m_empty && mode == m_mode && mesh.faces == m_mesh.faces
        && mesh.vertices.size() == m_mesh.vertices.size() && vertices == m_vertices && faces == m_faces
        && chosenEdges == m_edges;
    m_empty = false;
    m_mode = mode;
    m_mesh = mesh;
    m_vertices = vertices;
    m_faces = faces;
    m_edges = chosenEdges;

    QVector3D low, high;
    if (!mesh.vertices.isEmpty()) {
        low = high = mesh.vertices.first();
        for (const QVector3D &p : mesh.vertices) {
            low = QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z()));
            high = QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z()));
        }
    }
    static_assert(sizeof(QVector3D) == 3 * sizeof(float));
    const auto ownVertices = [&] {
        return QByteArray(reinterpret_cast<const char *>(mesh.vertices.constData()), mesh.vertices.size() * qsizetype(sizeof(QVector3D)));
    };
    if (onlyMoved && m_compact) {
        if (!indexData().isEmpty())
            setVertexData(ownVertices());
        setBounds(low, high);
        update();
        emit changed();
        return;
    }

    QByteArray corners, indices;
    int stride = 3 * sizeof(float);
    PrimitiveType primitive = PrimitiveType::Triangles;
    m_compact = false;
    if (m_part == "faces") {
        // Only the chosen faces, each with corners of its own.
        QVector<int> order(faces.cbegin(), faces.cend());
        std::sort(order.begin(), order.end());
        QVector<QVector3D> places;
        for (int f : std::as_const(order))
            for (const auto &triangle : faceTriangles(mesh, f))
                for (int vertex : triangle)
                    places << mesh.vertices[vertex];
        QVector<quint32> each(places.size());
        std::iota(each.begin(), each.end(), 0);
        corners = QByteArray(reinterpret_cast<const char *>(places.constData()), places.size() * qsizetype(sizeof(QVector3D)));
        indices = QByteArray(reinterpret_cast<const char *>(each.constData()), each.size() * qsizetype(sizeof(quint32)));
    } else {
        QVector<MeshEdge> edges;
        QVector<int> squares;
        if (chosen || marked) {
            edges = QVector<MeshEdge>(chosenEdges.cbegin(), chosenEdges.cend());
            squares = QVector<int>(vertices.cbegin(), vertices.cend());
        } else if (object) {
            edges = meshEdges(mesh);
            if (vertexMode) {
                squares.resize(mesh.vertices.size());
                std::iota(squares.begin(), squares.end(), 0);
            }
        }
        const qsizetype edgeCount = edges.size(), pieces = edgeCount + squares.size();
        m_compact = pieces >= manyPieces;
        if (m_compact && plain) {
            // EditBlocks draws these.
        } else if (m_compact) {
            primitive = points ? PrimitiveType::Points : PrimitiveType::Lines;
            corners = ownVertices();
            static_assert(sizeof(MeshEdge) == 2 * sizeof(quint32));
            indices = points ? QByteArray(reinterpret_cast<const char *>(squares.constData()), squares.size() * qsizetype(sizeof(int)))
                             : QByteArray(reinterpret_cast<const char *>(edges.constData()), edgeCount * qsizetype(sizeof(MeshEdge)));
        } else if (!points) {
            stride = pieceStride;
            if (!squares.isEmpty() && !(m_roomsOf == mesh)) {
                m_roomsOf = mesh;
                m_rooms.fill(std::numeric_limits<float>::max(), mesh.vertices.size());
                for (const MeshEdge &edge : chosen ? meshEdges(mesh) : edges) {
                    const float apart = (mesh.vertices[edge.a] - mesh.vertices[edge.b]).length();
                    m_rooms[edge.a] = std::min(m_rooms[edge.a], apart);
                    m_rooms[edge.b] = std::min(m_rooms[edge.b], apart);
                }
            }
            putPieces(mesh.vertices, edges, squares, &corners, &indices, m_rooms);
        }
    }

    // Lines and points aren't triangles.
    m_triangles = m_compact ? 0 : int(indices.size() / qsizetype(3 * sizeof(quint32)));
    clear();
    setVertexData(corners);
    setIndexData(indices);
    setStride(stride);
    setBounds(low, high);
    setPrimitiveType(primitive);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    if (stride > 3 * int(sizeof(float))) {
        addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
        addAttribute(Attribute::TexCoord0Semantic, 6 * sizeof(float), Attribute::F32Type);
    }
    addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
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

void GizmoGeometry::setParallel(bool parallel) {
    if (std::exchange(m_parallel, parallel) != parallel)
        rebuild();
}

void GizmoGeometry::setAspect(double aspect) {
    if (qFuzzyCompare(aspect, m_aspect))
        return;
    m_aspect = aspect;
    rebuild();
}

void GizmoGeometry::setPanelWidth(double width) {
    if (std::exchange(m_panelWidth, width) != width)
        rebuild();
}

void GizmoGeometry::setPanelHeight(double height) {
    if (std::exchange(m_panelHeight, height) != height)
        rebuild();
}

void GizmoGeometry::setPanelDisc(bool disc) {
    if (std::exchange(m_panelDisc, disc) != disc)
        rebuild();
}

void GizmoGeometry::rebuild() {
    const QVector<QVector3D> lines = gizmoLines(m_kind, float(m_spotAngle), float(m_fieldOfView), float(m_aspect),
                                                {float(m_panelWidth), float(m_panelHeight), m_panelDisc}, m_parallel);
    setLines(this, lines);
    m_lines = int(lines.size() / 2);
    emit changed();
}
