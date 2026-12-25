#include "meshgeometry.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "materialparts.h"
#include "texcoords.h"

namespace {
// How a texture as QML has it (see textureMap()) lies.
TextureFit textureFit(const QVariantMap &texture) { return TextureFit(texture.value("fit").toInt()); }

// Many small blocks take longer to draw than a few, and a large one longer to
// send: this is about the quickest of both.
constexpr int trianglesInABlock = 40000;

QVector3D least(const QVector3D &a, const QVector3D &b) { return {qMin(a.x(), b.x()), qMin(a.y(), b.y()), qMin(a.z(), b.z())}; }
QVector3D most(const QVector3D &a, const QVector3D &b) { return {qMax(a.x(), b.x()), qMax(a.y(), b.y()), qMax(a.z(), b.z())}; }

// Position then normal, three floats each, for every vertex; a textured one
// adds its coordinate (two), tangent and binormal (three each).
int floatsIn(const Mesh &surface) { return surface.texcoords.isEmpty() ? 6 : 14; }

float *write(float *out, const Mesh &surface, qsizetype i) {
    const QVector3D &p = surface.positions.at(i), &n = surface.normals.at(i);
    *out++ = p.x(), *out++ = p.y(), *out++ = p.z();
    *out++ = n.x(), *out++ = n.y(), *out++ = n.z();
    if (!surface.texcoords.isEmpty()) {
        const QVector2D &t = surface.texcoords.at(i);
        const QVector3D &tangent = surface.tangents.at(i), &binormal = surface.binormals.at(i);
        *out++ = t.x(), *out++ = t.y();
        *out++ = tangent.x(), *out++ = tangent.y(), *out++ = tangent.z();
        *out++ = binormal.x(), *out++ = binormal.y(), *out++ = binormal.z();
    }
    return out;
}

void layOut(QQuick3DGeometry *geometry, int floats) {
    using Attribute = QQuick3DGeometry::Attribute;
    geometry->setStride(floats * int(sizeof(float)));
    geometry->setPrimitiveType(QQuick3DGeometry::PrimitiveType::Triangles);
    geometry->addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    geometry->addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
    if (floats == 14) {
        geometry->addAttribute(Attribute::TexCoord0Semantic, 6 * sizeof(float), Attribute::F32Type);
        geometry->addAttribute(Attribute::TangentSemantic, 8 * sizeof(float), Attribute::F32Type);
        geometry->addAttribute(Attribute::BinormalSemantic, 11 * sizeof(float), Attribute::F32Type);
    }
    geometry->addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
}
} // namespace

QList<QObject *> MeshGeometry::blocks() const {
    QList<QObject *> list;
    for (const Block &block : m_blocks)
        list << block.geometry;
    return list;
}

void MeshGeometry::setInBlocks(bool inBlocks) {
    if (inBlocks == m_inBlocks)
        return;
    m_inBlocks = inBlocks;
    if (m_built)
        rebuild();
    emit inBlocksChanged();
}

void MeshGeometry::dropBlocks() {
    if (m_blocks.empty())
        return;
    const std::vector<Block> old = std::exchange(m_blocks, {});
    m_blockOf.clear();
    emit blocksChanged();
    // After the view has let go of them.
    for (const Block &block : old)
        block.geometry->deleteLater();
}

// Its triangles' corners, numbered within the block.
void MeshGeometry::fill(Block *block, const Mesh &surface) {
    QVector<int> &own = block->positions;
    own.clear();
    own.reserve(block->triangles.size() * 3);
    for (int triangle : std::as_const(block->triangles))
        for (int k = 0; k < 3; ++k)
            own << int(surface.indices.at(qsizetype(triangle) * 3 + k));
    std::sort(own.begin(), own.end());
    own.erase(std::unique(own.begin(), own.end()), own.end());
    QVector<quint32> order;
    order.reserve(block->triangles.size() * 3);
    for (int triangle : std::as_const(block->triangles))
        for (int k = 0; k < 3; ++k)
            order << quint32(std::lower_bound(own.cbegin(), own.cend(), int(surface.indices.at(qsizetype(triangle) * 3 + k))) - own.cbegin());
    block->geometry->setIndexData(QByteArray(reinterpret_cast<const char *>(order.constData()), order.size() * qsizetype(sizeof(quint32))));
    place(*block, surface);
}

void MeshGeometry::place(const Block &block, const Mesh &surface) {
    QByteArray vertices(block.positions.size() * floatsIn(surface) * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(vertices.data());
    QVector3D low = surface.positions.at(block.positions.first()), high = low;
    for (int i : block.positions) {
        out = write(out, surface, i);
        low = least(low, surface.positions.at(i));
        high = most(high, surface.positions.at(i));
    }
    block.geometry->setVertexData(vertices);
    block.geometry->setBounds(low, high);
    block.geometry->update();
}

void MeshGeometry::drawBlocks(const Mesh &surface) {
    const std::vector<Block> old = std::exchange(m_blocks, {});
    const int count = int(surface.indices.size() / 3);
    QVector3D low = surface.positions.at(0), high = low;
    for (const QVector3D &p : surface.positions) {
        low = least(low, p);
        high = most(high, p);
    }
    // By which cell of a grid over the mesh a triangle is in, as EditBlocks.
    const QVector3D size = high - low;
    const float widest = qMax(size.x(), qMax(size.y(), size.z()));
    const float cells = float(std::clamp(std::sqrt(double(count) / trianglesInABlock), 2.0, 12.0));
    int across[3];
    for (int k = 0; k < 3; ++k)
        across[k] = widest > 0 ? qMax(1, int(std::ceil(cells * size[k] / widest - 1e-4f))) : 1;
    std::vector<int> blockAt(size_t(across[0] * across[1] * across[2]), -1);
    m_blockOf.resize(size_t(count));
    for (int triangle = 0; triangle < count; ++triangle) {
        const QVector3D from = surface.positions.at(surface.indices.at(qsizetype(triangle) * 3)) - low;
        int cell = 0;
        for (int k = 0; k < 3; ++k)
            cell = cell * across[k] + (size[k] > 0 ? std::clamp(int(from[k] / size[k] * float(across[k])), 0, across[k] - 1) : 0);
        int &block = blockAt[size_t(cell)];
        if (block < 0) {
            block = int(m_blocks.size());
            m_blocks.push_back({new QQuick3DGeometry, {}, {}});
            m_blocks.back().geometry->QObject::setParent(this);
            layOut(m_blocks.back().geometry, floatsIn(surface));
        }
        m_blocks[size_t(block)].triangles << triangle;
        m_blockOf[size_t(triangle)] = block;
    }
    for (Block &block : m_blocks)
        fill(&block, surface);
    emit blocksChanged();
    for (const Block &block : old)
        block.geometry->deleteLater();
}

// Only the blocks with a triangle or a position the live surface changed.
void MeshGeometry::followBlocks(const Mesh &surface) {
    std::vector<char> renumber(m_blocks.size(), 0);
    for (int triangle : m_live.changedTriangles())
        renumber[size_t(m_blockOf[size_t(triangle)])] = 1;
    for (size_t b = 0; b < m_blocks.size(); ++b) {
        Block &block = m_blocks[b];
        if (renumber[b]) {
            fill(&block, surface);
            continue;
        }
        const std::vector<int> &changed = m_live.changedPositions();
        if (std::any_of(changed.cbegin(), changed.cend(),
                        [&](int i) { return std::binary_search(block.positions.cbegin(), block.positions.cend(), i); }))
            place(block, surface);
    }
}

void MeshGeometry::setMesh(const QVariant &value) {
    const PolyMesh mesh = value.value<PolyMesh>();
    if (m_built && mesh == m_mesh)
        return;
    // The same faces with vertices moved, as dragging them gives: large ones
    // are followed rather than made anew. A small one is as quick to remake.
    // A texture laid by the mesh's shape shifts as that does, all over; one
    // laid by its own coordinates goes with it.
    const bool stays = !textured()
        || (laidByItsOwn(mesh, textureFit(m_texture)) && ownTextureCoordinates(m_mesh) && *ownTextureCoordinates(mesh) == *ownTextureCoordinates(m_mesh));
    // A part of a surface is cut from all of it, so it is made anew.
    const bool dragged = m_part < 0 && m_built && stays && mesh.faces.size() >= 1000 && mesh.vertices.size() == m_mesh.vertices.size()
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
                             : QVariantList{map.value("size"), map.value("rotation"), map.value("upright"), map.value("fit"),
                                            map.value("proportion")};
    };
    const bool same = shape(texture) == shape(m_texture);
    m_texture = texture;
    if (same)
        return;
    if (m_built)
        rebuild();
    emit textureChanged();
}

void MeshGeometry::setPart(int part) {
    if (part == m_part)
        return;
    m_part = part;
    if (m_built)
        rebuild();
    emit partChanged();
}

void MeshGeometry::setPartCount(int count) {
    if (count == m_partCount)
        return;
    m_partCount = count;
    if (m_built && m_part >= 0)
        rebuild();
    emit partChanged();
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
    if (partly && !m_blocks.empty()) {
        followBlocks(surface);
        return true;
    }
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
        const QVector3D &p = surface.positions[i];
        write(all + qsizetype(i) * floatsIn(surface), surface, i);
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

Mesh drawnSurface(const PolyMesh &mesh, Shading shading, const QVariantMap &texture, const QString &kind, const QVector3D &scale,
                  QVector<QVector<QVector2D>> *laid) {
    if (texture.isEmpty())
        return triangulate(mesh, shading);
    TextureMapping mapping;
    mapping.kind = kind;
    mapping.scale = scale;
    mapping.size = texture.value("size").toFloat();
    mapping.rotation = texture.value("rotation").toFloat();
    mapping.upright = texture.value("upright").toBool();
    mapping.fit = textureFit(texture);
    mapping.proportion = texture.value("proportion", 1).toFloat();
    const QVector<QVector<QVector2D>> coordinates = textureCoordinates(mesh, mapping);
    if (laid)
        *laid = coordinates;
    return triangulate(mesh, shading, coordinates);
}

void MeshGeometry::rebuild() {
    m_isLive = false;
    m_uvs.clear();
    QVector<QVector<QVector2D>> laid;
    const Mesh triangles = drawnSurface(m_mesh, m_shading, m_texture, m_kind, m_scale, &laid);
    // Kept for a drag to go on from.
    if (textured() && laidByItsOwn(m_mesh, textureFit(m_texture))) {
        m_uvs.reserve(m_mesh.faces.cornerCount());
        for (const QVector<QVector2D> &face : std::as_const(laid))
            m_uvs += face;
    }
    if (m_part >= 0)
        draw(trianglesOfPart(triangles, partOfFaces(m_mesh, m_partCount), m_part));
    else
        draw(triangles);
}

void MeshGeometry::draw(const Mesh &triangles) {
    if (m_inBlocks && triangles.indices.size() / 3 >= manyTriangles) {
        clear();
        drawBlocks(triangles);
        update();
        return;
    }
    dropBlocks();
    putSurface(this, triangles);
}

void putSurface(QQuick3DGeometry *geometry, const Mesh &triangles) {
    geometry->clear();
    const int floats = floatsIn(triangles);
    QByteArray vertices(triangles.positions.size() * floats * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(vertices.data());
    QVector3D low, high;
    for (qsizetype i = 0; i < triangles.positions.size(); ++i) {
        const QVector3D &p = triangles.positions[i];
        out = write(out, triangles, i);
        low = i ? QVector3D(qMin(low.x(), p.x()), qMin(low.y(), p.y()), qMin(low.z(), p.z())) : p;
        high = i ? QVector3D(qMax(high.x(), p.x()), qMax(high.y(), p.y()), qMax(high.z(), p.z())) : p;
    }
    const QByteArray indices(reinterpret_cast<const char *>(triangles.indices.constData()),
                             triangles.indices.size() * qsizetype(sizeof(quint32)));

    geometry->setVertexData(vertices);
    geometry->setIndexData(indices);
    geometry->setBounds(low, high);
    layOut(geometry, floats);
    geometry->update();
}
