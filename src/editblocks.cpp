#include "editblocks.h"

#include <QtMath>

#include <algorithm>
#include <cmath>

#include "backend.h"
#include "meshedit.h"
#include "parallel.h"
#include "picking.h"
#include "viewportgeometry.h"

namespace {
// Small enough that sending one is quick, large enough that they are few.
constexpr qsizetype edgesInABlock = 25000;

QVector3D least(const QVector3D &a, const QVector3D &b) { return {qMin(a.x(), b.x()), qMin(a.y(), b.y()), qMin(a.z(), b.z())}; }
QVector3D most(const QVector3D &a, const QVector3D &b) { return {qMax(a.x(), b.x()), qMax(a.y(), b.y()), qMax(a.z(), b.z())}; }

void setUp(QQuick3DGeometry *geometry, QQuick3DGeometry::PrimitiveType type) {
    geometry->setStride(3 * sizeof(float));
    geometry->setPrimitiveType(type);
    geometry->addAttribute(QQuick3DGeometry::Attribute::PositionSemantic, 0, QQuick3DGeometry::Attribute::F32Type);
    if (type == QQuick3DGeometry::PrimitiveType::Lines)
        geometry->addAttribute(QQuick3DGeometry::Attribute::IndexSemantic, 0, QQuick3DGeometry::Attribute::U32Type);
}
} // namespace

EditBlock::EditBlock(QObject *parent) : QObject(parent), m_edges(new QQuick3DGeometry), m_points(new QQuick3DGeometry) {
    m_edges->QObject::setParent(this);
    m_points->QObject::setParent(this);
    setUp(m_edges, QQuick3DGeometry::PrimitiveType::Lines);
    setUp(m_points, QQuick3DGeometry::PrimitiveType::Points);
}

// Puts its vertices where the mesh has them.
void EditBlock::place(const PolyMesh &mesh) {
    QByteArray places(m_vertices.size() * qsizetype(sizeof(QVector3D)), Qt::Uninitialized);
    auto *out = reinterpret_cast<QVector3D *>(places.data());
    m_low = m_high = mesh.vertices.at(m_vertices.first());
    for (int v : std::as_const(m_vertices)) {
        const QVector3D &p = mesh.vertices.at(v);
        *out++ = p;
        m_low = least(m_low, p);
        m_high = most(m_high, p);
    }
    for (QQuick3DGeometry *geometry : {m_edges, m_points}) {
        geometry->setVertexData(places);
        geometry->setBounds(m_low, m_high);
        geometry->update();
    }
}

void EditBlock::show(bool edges, bool points) {
    if (edges == m_edgesShown && points == m_pointsShown)
        return;
    m_edgesShown = edges;
    m_pointsShown = points;
    emit shownChanged();
}

QObject *EditBlocks::scene() const { return m_backend; }

void EditBlocks::setScene(QObject *scene) {
    auto *backend = qobject_cast<Backend *>(scene);
    if (backend == m_backend)
        return;
    if (m_backend)
        disconnect(m_backend, nullptr, this, nullptr);
    m_backend = backend;
    if (backend) {
        for (auto signal : {&Backend::editingChanged, &Backend::elementModeChanged})
            connect(backend, signal, this, &EditBlocks::follow);
        connect(backend, &QAbstractItemModel::dataChanged, this, &EditBlocks::follow);
        connect(backend, &QAbstractItemModel::modelReset, this, &EditBlocks::follow);
        connect(backend, &QAbstractItemModel::rowsRemoved, this, &EditBlocks::follow);
    }
    follow();
    emit sceneChanged();
}

void EditBlocks::setCamera(OrbitCamera *camera) {
    if (camera == m_camera)
        return;
    if (m_camera)
        disconnect(m_camera, nullptr, this, nullptr);
    m_camera = camera;
    if (camera) {
        connect(camera, &OrbitCamera::changed, this, &EditBlocks::look);
        connect(camera, &OrbitCamera::viewSizeChanged, this, &EditBlocks::look);
    }
    look();
    emit cameraChanged();
}

void EditBlocks::setAlways(bool always) {
    if (always == m_always)
        return;
    m_always = always;
    look();
    emit alwaysChanged();
}

bool EditBlocks::wantedFor(const PolyMesh &mesh, bool vertices) {
    // A mesh has fewer edges than corners, so most are answered at once.
    const qsizetype more = vertices ? mesh.vertices.size() : 0;
    return mesh.faces.cornerCount() + more >= EditOverlayGeometry::manyPieces
        && meshEdges(mesh).size() + more >= EditOverlayGeometry::manyPieces;
}

// Brings the blocks to the edited mesh: those with a vertex that moved, or all
// anew when it has other faces.
void EditBlocks::follow() {
    const SceneObject *object = m_backend ? m_backend->editObject() : nullptr;
    // A curve shows its points instead.
    const PolyMesh mesh = object && !object->mesh.curve ? object->mesh : PolyMesh();
    const bool same = !m_blocks.isEmpty() && mesh.vertices.size() == m_mesh.vertices.size() && mesh.faces == m_mesh.faces;
    if (!object || !wantedFor(mesh, m_backend->elementModeValue() == Backend::VertexMode)) {
        if (!m_blocks.isEmpty()) {
            const QList<QObject *> old = std::exchange(m_blocks, {});
            m_mesh = {};
            emit blocksChanged();
            for (QObject *block : old)
                block->deleteLater();
        }
        return;
    }
    if (!same) {
        build(mesh);
    } else if (mesh.vertices.constData() != m_mesh.vertices.constData()) {
        const QVector3D *before = m_mesh.vertices.constData(), *after = mesh.vertices.constData();
        const QList<QObject *> &blocks = m_blocks;
        std::vector<char> moved(size_t(blocks.size()), 0);
        // Most often one vertex or a few: found first, and then looked for
        // in each block, which is quicker than comparing every block's own.
        std::vector<std::vector<int>> found;
        found.resize(size_t(mostRuns()));
        inRuns(mesh.vertices.size(), 50000, [&](qsizetype begin, qsizetype end, int run) {
            for (qsizetype v = begin; v < end; ++v)
                if (before[v] != after[v])
                    found[size_t(run)].push_back(int(v));
        });
        for (qsizetype b = 0; b < blocks.size(); ++b) {
            const QVector<int> &own = static_cast<EditBlock *>(blocks[b])->m_vertices;
            for (const std::vector<int> &some : found)
                for (size_t i = 0; i < some.size() && !moved[size_t(b)]; ++i)
                    moved[size_t(b)] = std::binary_search(own.cbegin(), own.cend(), some[i]);
        }
        m_mesh = mesh;
        for (qsizetype b = 0; b < blocks.size(); ++b)
            if (moved[size_t(b)])
                static_cast<EditBlock *>(blocks[b])->place(mesh);
    }
    look();
}

void EditBlocks::build(const PolyMesh &mesh) {
    const QList<QObject *> old = std::exchange(m_blocks, {});
    m_mesh = mesh;
    const QVector<MeshEdge> edges = meshEdges(mesh);
    QVector3D low = mesh.vertices.at(edges.first().a), high = low;
    for (const MeshEdge &edge : edges)
        for (int v : {edge.a, edge.b}) {
            low = least(low, mesh.vertices.at(v));
            high = most(high, mesh.vertices.at(v));
        }
    // A grid over it of cells about as wide each way, as many as make blocks
    // of a good size on a surface, which passes through few of a solid's cells.
    const QVector3D size = high - low;
    const float widest = qMax(size.x(), qMax(size.y(), size.z()));
    const float cells = float(std::clamp(std::sqrt(double(edges.size()) / double(edgesInABlock)), 2.0, 12.0));
    int across[3];
    for (int k = 0; k < 3; ++k)
        across[k] = widest > 0 ? qMax(1, int(std::ceil(cells * size[k] / widest - 1e-4f))) : 1;
    QVector<QVector<MeshEdge>> held(across[0] * across[1] * across[2]);
    for (const MeshEdge &edge : edges) {
        const QVector3D middle = (mesh.vertices.at(edge.a) + mesh.vertices.at(edge.b)) / 2 - low;
        int cell = 0;
        for (int k = 0; k < 3; ++k) {
            const float part = size[k] > 0 ? middle[k] / size[k] : 0;
            cell = cell * across[k] + std::clamp(int(part * float(across[k])), 0, across[k] - 1);
        }
        held[cell] << edge;
    }
    for (const QVector<MeshEdge> &own : std::as_const(held)) {
        if (own.isEmpty())
            continue;
        auto *block = new EditBlock(this);
        block->m_vertices.reserve(own.size() * 2);
        double length = 0;
        for (const MeshEdge &edge : own) {
            block->m_vertices << edge.a << edge.b;
            length += double((mesh.vertices.at(edge.a) - mesh.vertices.at(edge.b)).length());
        }
        QVector<int> &vertices = block->m_vertices;
        std::sort(vertices.begin(), vertices.end());
        vertices.erase(std::unique(vertices.begin(), vertices.end()), vertices.end());
        block->m_length = float(length / double(own.size()));
        const auto numbered = [&](int v) { return quint32(std::lower_bound(vertices.cbegin(), vertices.cend(), v) - vertices.cbegin()); };
        QVector<quint32> order;
        order.reserve(own.size() * 2);
        for (const MeshEdge &edge : own)
            order << numbered(edge.a) << numbered(edge.b);
        block->m_edges->setIndexData(QByteArray(reinterpret_cast<const char *>(order.constData()), order.size() * qsizetype(sizeof(quint32))));
        block->place(mesh);
        m_blocks << block;
    }
    look();
    emit blocksChanged();
    for (QObject *block : old)
        block->deleteLater();
}

// Which blocks there is anything of to see, and close enough to.
void EditBlocks::look() {
    const SceneObject *object = m_backend ? m_backend->editObject() : nullptr;
    if (m_blocks.isEmpty() || !object)
        return;
    const QMatrix4x4 toScene = objectTransform(*object);
    // On average each way: near enough to say what is too small to see.
    const float scale = std::cbrt(std::abs(float(toScene.determinant())));
    if (scale != m_scale) {
        m_scale = scale;
        emit meshScaleChanged();
    }
    const bool vertices = m_backend->elementModeValue() == Backend::VertexMode;
    if (!m_camera) {
        for (QObject *each : std::as_const(m_blocks))
            static_cast<EditBlock *>(each)->show(true, vertices);
        return;
    }
    const QVector3D eye = m_camera->position();
    const QQuaternion turn = m_camera->rotation().inverted();
    // Without perspective the view is as wide however far ahead.
    const bool level = m_camera->parallelHeight() > 0;
    const float half = level ? float(m_camera->parallelHeight()) / 2 : std::tan(qDegreesToRadians(float(m_camera->fieldOfView())) / 2);
    const float wide = half * float(m_camera->viewWidth() / m_camera->viewHeight());
    const float perPixel = 2 * half / float(m_camera->viewHeight());
    for (QObject *each : std::as_const(m_blocks)) {
        auto *block = static_cast<EditBlock *>(each);
        // Out of sight when every corner is past the same side of the view.
        int past[5] = {};
        QVector3D low, high;
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D place(corner & 1 ? block->m_high.x() : block->m_low.x(), corner & 2 ? block->m_high.y() : block->m_low.y(),
                                  corner & 4 ? block->m_high.z() : block->m_low.z());
            const QVector3D seen = turn.rotatedVector(toScene.map(place) - eye);
            past[0] += seen.z() >= 0;
            const float ahead = level ? 1 : -seen.z();
            past[1] += seen.x() > ahead * wide;
            past[2] += seen.x() < -ahead * wide;
            past[3] += seen.y() > ahead * half;
            past[4] += seen.y() < -ahead * half;
            low = corner ? least(low, seen) : seen;
            high = corner ? most(high, seen) : seen;
        }
        if (std::any_of(std::begin(past), std::end(past), [](int corners) { return corners == 8; })) {
            block->show(false, false);
            continue;
        }
        // The eye is at the origin here: how far the nearest of it is.
        const QVector3D nearest = most(low, least(high, QVector3D()));
        const float apart = block->m_length * scale / qMax(1e-9f, perPixel * (level ? 1 : nearest.length()));
        block->show(m_always || apart > edgesFrom, vertices && apart > pointsFrom);
    }
}
