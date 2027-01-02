#include "meshgeometry.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

#include "materialparts.h"
#include "objectgroups.h"
#include "sculpttool.h"
#include "text.h"
#include "texcoords.h"
#include "varypictures.h"

namespace {
// How a texture as QML has it (see textureMap()) lies.
TextureFit textureFit(const QVariantMap &texture) { return TextureFit(texture.value("fit").toInt()); }

// A picture's layout belongs to the mesh it was made on. The window keeps the
// last pictures while new ones are worked out, and a mesh that has since got
// other faces would be read past the end of that layout.
bool layoutFits(const PolyMesh &mesh, const QVector<QVector<QVector2D>> &given) {
    if (given.size() != mesh.faces.size())
        return false;
    for (int f = 0; f < given.size(); ++f)
        if (given.at(f).size() != mesh.faces.at(f).size())
            return false;
    return true;
}

// Each block is drawn by itself, which takes the graphics driver longer the more
// there are, and a large one takes longer to send. At two million triangles
// under a brush a frame took 23 ms with 272 blocks and 11 with 56; eight million
// went no faster in more. So the grid they are in has at most four cells a side.
constexpr int trianglesInABlock = 130000;
constexpr double mostCells = 4;

QVector3D least(const QVector3D &a, const QVector3D &b) { return {qMin(a.x(), b.x()), qMin(a.y(), b.y()), qMin(a.z(), b.z())}; }
QVector3D most(const QVector3D &a, const QVector3D &b) { return {qMax(a.x(), b.x()), qMax(a.y(), b.y()), qMax(a.z(), b.z())}; }

// Position then normal, three floats each, for every vertex; a textured one
// adds its coordinate (two), tangent and binormal (three each), and a sculpted
// one its colour (four), which the material's own is multiplied with.
constexpr int shadeFloats = 4;
int plainFloats(const Mesh &surface) { return surface.texcoords.isEmpty() ? 6 : 14; }

float *writePlain(float *out, const Mesh &surface, qsizetype i) {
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

void layOutFloats(QQuick3DGeometry *geometry, int plain, bool shaded) {
    using Attribute = QQuick3DGeometry::Attribute;
    geometry->setStride((plain + (shaded ? shadeFloats : 0)) * int(sizeof(float)));
    geometry->setPrimitiveType(QQuick3DGeometry::PrimitiveType::Triangles);
    geometry->addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    geometry->addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
    if (plain == 14) {
        geometry->addAttribute(Attribute::TexCoord0Semantic, 6 * sizeof(float), Attribute::F32Type);
        geometry->addAttribute(Attribute::TangentSemantic, 8 * sizeof(float), Attribute::F32Type);
        geometry->addAttribute(Attribute::BinormalSemantic, 11 * sizeof(float), Attribute::F32Type);
    }
    if (shaded)
        geometry->addAttribute(Attribute::ColorSemantic, plain * int(sizeof(float)), Attribute::F32Type);
    geometry->addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
}

// A scale that mirrors turns a surface inside out: its triangles would show
// their backs, which are lit from the wrong side.
bool mirrors(const QVector3D &scale) { return scale.x() * scale.y() * scale.z() < 0; }

// One triangle's corners where they are sent from, wound as indexBytes() does.
void putTriangle(quint32 *to, int a, int b, int c, bool mirrored) {
    to[0] = quint32(a);
    to[1] = quint32(mirrored ? c : b);
    to[2] = quint32(mirrored ? b : c);
}

// The triangles' corners as they are sent, wound the other way when mirrored.
QByteArray indexBytes(QVector<quint32> order, bool mirrored) {
    if (mirrored)
        for (qsizetype i = 0; i + 2 < order.size(); i += 3)
            std::swap(order[i + 1], order[i + 2]);
    return {reinterpret_cast<const char *>(order.constData()), order.size() * qsizetype(sizeof(quint32))};
}

// All of a surface at once, each of its positions written by write().
template <typename Write>
void putAll(QQuick3DGeometry *geometry, const Mesh &triangles, int floats, bool mirrored, const Write &write) {
    QByteArray vertices(triangles.positions.size() * floats * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(vertices.data());
    QVector3D low, high;
    for (qsizetype i = 0; i < triangles.positions.size(); ++i) {
        const QVector3D &p = triangles.positions[i];
        out = write(out, i);
        low = i ? least(low, p) : p;
        high = i ? most(high, p) : p;
    }
    geometry->setVertexData(vertices);
    geometry->setIndexData(indexBytes(triangles.indices, mirrored));
    geometry->setBounds(low, high);
}
} // namespace

int MeshGeometry::floatsIn(const Mesh &surface) const { return plainFloats(surface) + (m_brushes ? shadeFloats : 0); }

float *MeshGeometry::write(float *out, const Mesh &surface, qsizetype i) const {
    out = writePlain(out, surface, i);
    if (m_brushes) {
        // What is drawn is m_live's then, which knows the vertex.
        const float shade = 1 - 0.75f * m_brushes->heldAt(m_live.vertexOf(int(i)));
        *out++ = shade, *out++ = shade, *out++ = shade, *out++ = 1;
    }
    return out;
}

void MeshGeometry::layOut(QQuick3DGeometry *geometry, const Mesh &surface) const { layOutFloats(geometry, plainFloats(surface), !m_brushes.isNull()); }

QObject *MeshGeometry::brushes() const { return m_brushes; }

void MeshGeometry::setBrushes(QObject *brushes) {
    auto *tool = qobject_cast<SculptTool *>(brushes);
    if (tool == m_brushes)
        return;
    if (m_brushes)
        m_brushes->disconnect(this);
    m_brushes = tool;
    if (tool)
        connect(tool, &SculptTool::shifted, this, &MeshGeometry::followBrush);
    if (m_built)
        rebuild();
    emit brushesChanged();
}

void MeshGeometry::followBrush(const std::vector<int> &vertices) {
    if (!m_built || !m_isLive || !m_brushes || m_live.mesh().vertices.size() != m_brushes->pointCount())
        return;
    const qsizetype before = m_live.drawn().positions.size();
    if (m_brushes->masking()) {
        std::vector<int> places;
        for (int vertex : vertices)
            for (int place = m_live.firstOf(vertex); place >= 0; place = m_live.nextOf(place))
                places.push_back(place);
        m_live.note(places);
    } else {
        m_live.move(vertices, [&](int vertex) { return m_brushes->placeOf(vertex); });
    }
    showChanges(m_live.drawn(), before);
}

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

// Keeps that a block has a position, and at which place.
void MeshGeometry::isIn(int number, int position, int place) {
    m_placeInBlock[size_t(position)] = place;
    int &of = m_blockOfPosition[size_t(position)];
    if (of == noBlock) {
        of = number;
    } else if (of >= 0 && of != number) {
        m_shared.push_back({of, number});
        of = someBlocks + 1 - int(m_shared.size());
    } else if (of <= someBlocks && !m_shared[size_t(someBlocks - of)].contains(number)) {
        m_shared[size_t(someBlocks - of)].append(number);
    }
}

// Its triangles' corners, numbered within the block.
void MeshGeometry::fill(int number, const Mesh &surface) {
    ++m_filled;
    Block &block = m_blocks[size_t(number)];
    QVector<int> &own = block.positions;
    // One it has no more mustn't be looked for where it was.
    for (int place : std::as_const(own))
        if (m_blockOfPosition[size_t(place)] == number)
            m_blockOfPosition[size_t(place)] = noBlock;
    own.clear();
    m_seen.resize(size_t(surface.positions.size()));
    for (int triangle : std::as_const(block.triangles))
        for (int k = 0; k < 3; ++k)
            if (const int place = int(surface.indices.at(qsizetype(triangle) * 3 + k)); !std::exchange(m_seen[size_t(place)], 1))
                own << place;
    std::sort(own.begin(), own.end());
    m_blockOfPosition.resize(size_t(surface.positions.size()), noBlock);
    m_placeInBlock.resize(size_t(surface.positions.size()));
    // Each one's number within the block, for as long as it takes.
    for (int i = 0; i < own.size(); ++i) {
        m_seen[size_t(own.at(i))] = i;
        isIn(number, own.at(i), i);
    }
    QVector<quint32> order;
    order.reserve(block.triangles.size() * 3);
    for (int triangle : std::as_const(block.triangles))
        for (int k = 0; k < 3; ++k)
            order << quint32(m_seen[surface.indices.at(qsizetype(triangle) * 3 + k)]);
    for (int place : std::as_const(own))
        m_seen[size_t(place)] = 0;
    block.geometry->setIndexData(indexBytes(order, mirrors(m_scale)));
    place(block, surface);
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

// Which of a block's positions this one is, or -1 for one it hasn't.
int MeshGeometry::placeIn(int number, int position) const {
    const int of = size_t(position) < m_blockOfPosition.size() ? m_blockOfPosition[size_t(position)] : noBlock;
    if (of == number)
        return m_placeInBlock[size_t(position)];
    if (of > someBlocks)
        return -1;
    const QVector<int> &own = m_blocks[size_t(number)].positions;
    const auto at = std::lower_bound(own.cbegin(), own.cend(), position);
    return at != own.cend() && *at == position ? int(at - own.cbegin()) : -1;
}

// Only these of its triangles, which are all that have other corners. A face
// that bends is cut along its other diagonal, and has the positions it had, or
// where it is now creased one that was just made, which goes behind the others.
// False when one has another position the block hasn't.
bool MeshGeometry::recut(int number, const std::vector<int> &triangles, const Mesh &surface) {
    Block &block = m_blocks[size_t(number)];
    std::vector<int> made;
    for (int triangle : triangles)
        for (int k = 0; k < 3; ++k)
            if (const int position = int(surface.indices.at(qsizetype(triangle) * 3 + k)); placeIn(number, position) < 0)
                made.push_back(position);
    if (!made.empty()) {
        std::sort(made.begin(), made.end());
        made.erase(std::unique(made.begin(), made.end()), made.end());
        if (made.front() < block.positions.last())
            return false;
        m_blockOfPosition.resize(size_t(surface.positions.size()), noBlock);
        m_placeInBlock.resize(size_t(surface.positions.size()));
        QByteArray vertices = block.geometry->vertexData();
        block.geometry->setVertexData(QByteArray());
        const qsizetype at = vertices.size();
        vertices.resize(at + qsizetype(made.size()) * floatsIn(surface) * qsizetype(sizeof(float)));
        auto *out = reinterpret_cast<float *>(vertices.data() + at);
        QVector3D low = block.geometry->boundsMin(), high = block.geometry->boundsMax();
        for (int position : made) {
            isIn(number, position, int(block.positions.size()));
            block.positions << position;
            out = write(out, surface, position);
            low = least(low, surface.positions.at(position));
            high = most(high, surface.positions.at(position));
        }
        block.geometry->setVertexData(vertices);
        block.geometry->setBounds(low, high);
    }
    std::vector<int> corners;
    corners.reserve(triangles.size() * 3);
    for (int triangle : triangles)
        for (int k = 0; k < 3; ++k)
            corners.push_back(placeIn(number, int(surface.indices.at(qsizetype(triangle) * 3 + k))));
    QByteArray indices = block.geometry->indexData();
    // Given back below: holding the only copy saves making another.
    block.geometry->setIndexData(QByteArray());
    auto *all = reinterpret_cast<quint32 *>(indices.data());
    for (size_t i = 0; i < triangles.size(); ++i) {
        // A block has its triangles in order.
        const qsizetype at = std::lower_bound(block.triangles.cbegin(), block.triangles.cend(), triangles[i]) - block.triangles.cbegin();
        putTriangle(all + at * 3, corners[i * 3], corners[i * 3 + 1], corners[i * 3 + 2], mirrors(m_scale));
    }
    block.geometry->setIndexData(indices);
    block.geometry->update();
    return true;
}

// Only these of its positions, which are all that changed.
void MeshGeometry::mend(int number, const std::vector<int> &places, const Mesh &surface) {
    const Block &block = m_blocks[size_t(number)];
    QByteArray vertices = block.geometry->vertexData();
    // Given back below: holding the only copy saves making another.
    block.geometry->setVertexData(QByteArray());
    auto *all = reinterpret_cast<float *>(vertices.data());
    const int floats = floatsIn(surface);
    QVector3D low = block.geometry->boundsMin(), high = block.geometry->boundsMax();
    for (int i : places) {
        // One that no triangle uses any more is in no block either.
        const int at = placeIn(number, i);
        if (at < 0)
            continue;
        write(all + qsizetype(at) * floats, surface, i);
        low = least(low, surface.positions.at(i));
        high = most(high, surface.positions.at(i));
    }
    block.geometry->setVertexData(vertices);
    // Never drawn in: a little too large does no harm.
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
    const float cells = float(std::clamp(std::sqrt(double(count) / trianglesInABlock), 2.0, mostCells));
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
            layOut(m_blocks.back().geometry, surface);
        }
        m_blocks[size_t(block)].triangles << triangle;
        m_blockOf[size_t(triangle)] = block;
    }
    const size_t positions = size_t(surface.positions.size()), room = positions + positions / 16;
    m_blockOfPosition.assign(positions, noBlock);
    // For those that are made as it changes, so that no step of a brush waits for a copy.
    for (std::vector<int> *each : {&m_blockOfPosition, &m_placeInBlock, &m_seen})
        each->reserve(room);
    m_shared.clear();
    for (size_t b = 0; b < m_blocks.size(); ++b)
        fill(int(b), surface);
    emit blocksChanged();
    for (const Block &block : old)
        block.geometry->deleteLater();
}

// Only the blocks with a triangle or a position the live surface changed.
void MeshGeometry::followBlocks(const Mesh &surface) {
    std::vector<std::vector<int>> triangles(m_blocks.size());
    for (int triangle : m_live.changedTriangles())
        triangles[size_t(m_blockOf[size_t(triangle)])].push_back(triangle);
    std::vector<char> renumber(m_blocks.size(), 0);
    for (size_t b = 0; b < m_blocks.size(); ++b)
        renumber[b] = !triangles[b].empty() && !recut(int(b), triangles[b], surface);
    std::vector<std::vector<int>> places(m_blocks.size());
    for (int i : m_live.changedPositions()) {
        const int of = size_t(i) < m_blockOfPosition.size() ? m_blockOfPosition[size_t(i)] : noBlock;
        if (of >= 0) {
            places[size_t(of)].push_back(i);
        } else if (of <= someBlocks) {
            for (int number : m_shared[size_t(someBlocks - of)]) {
                // One may have had it once and no more.
                const size_t b = size_t(number);
                ++m_searched;
                if (!renumber[b] && std::binary_search(m_blocks[b].positions.cbegin(), m_blocks[b].positions.cend(), i))
                    places[b].push_back(i);
            }
        }
    }
    for (size_t b = 0; b < m_blocks.size(); ++b)
        if (renumber[b])
            fill(int(b), surface);
        else if (!places[b].empty())
            mend(int(b), places[b], surface);
}

void MeshGeometry::setMesh(const QVariant &value) {
    const PolyMesh mesh = value.value<PolyMesh>();
    if (m_built && mesh == m_mesh)
        return;
    // The same faces with vertices moved, as dragging them gives: large ones
    // are followed rather than made anew. A small one is as quick to remake.
    // A texture laid by the mesh's shape shifts as that does, all over; one
    // laid by its own coordinates, or by how it is unbent, goes with it.
    const bool own = laidByItsOwn(mesh, textureFit(m_texture));
    const bool stays = !textured()
        || (own && ownTextureCoordinates(m_mesh) && *ownTextureCoordinates(mesh) == *ownTextureCoordinates(m_mesh))
        || (!own && !mesh.unbent.isEmpty() && mesh.unbent == m_mesh.unbent && !laidByItsOwn(m_mesh, textureFit(m_texture)));
    // A part of a surface is cut from all of it, so it is made anew.
    // A drag keeps the faces and only moves vertices. The pictures a vary
    // looks up ride on the coordinates, which do not move with them, so the
    // geometry is followed rather than made anew, as an ordinary mesh is.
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
    const bool turned = mirrors(scale) != mirrors(m_scale);
    m_scale = scale;
    // An untextured object's geometry depends only on whether it is mirrored.
    if (m_built && (textured() || turned))
        rebuild();
    emit objectScaleChanged();
}

// Brings the live surface, and what is drawn, to the mesh. Only what moved is
// written, unless there are more positions than there were.
bool MeshGeometry::follow() {
    const qsizetype before = m_live.drawn().positions.size();
    if (m_live.update(m_mesh, m_shading, m_uvs) && m_isLive) {
        showChanges(m_live.drawn(), before);
        return true;
    }
    m_isLive = true;
    draw(m_live.drawn());
    return true;
}

// What the live surface has just changed, of the positions it had before.
void MeshGeometry::showChanges(const Mesh &surface, qsizetype before) {
    if (!m_blocks.empty()) {
        followBlocks(surface);
        return;
    }
    if (surface.positions.size() != before) {
        draw(surface);
        return;
    }
    if (m_live.changedPositions().empty() && !m_live.indicesChanged())
        return;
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
    if (m_live.indicesChanged()) {
        QByteArray indices = indexData();
        setIndexData(QByteArray());
        auto *corners = reinterpret_cast<quint32 *>(indices.data());
        for (int triangle : m_live.changedTriangles()) {
            const quint32 *from = surface.indices.constData() + qsizetype(triangle) * 3;
            putTriangle(corners + qsizetype(triangle) * 3, int(from[0]), int(from[1]), int(from[2]), mirrors(m_scale));
        }
        setIndexData(indices);
    }
    // Never drawn in: a little too large does no harm.
    setBounds(low, high);
    update();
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
    QVector<QVector<QVector2D>> given = coordinatesOf(m_layout);
    if (!given.isEmpty() && !layoutFits(m_mesh, given))
        given.clear();
    // The brush goes on from the live surface, so it is that from the start.
    if (m_brushes && m_part < 0) {
        if (!given.isEmpty()) {
            for (const QVector<QVector2D> &face : given)
                m_uvs += face;
        } else if (textured() && (laidByItsOwn(m_mesh, textureFit(m_texture)) || !m_mesh.unbent.isEmpty())) {
            QVector<QVector<QVector2D>> laid;
            drawnSurface(m_mesh, m_shading, m_texture, m_kind, m_scale, &laid);
            m_uvs.reserve(m_mesh.faces.cornerCount());
            for (const QVector<QVector2D> &face : std::as_const(laid))
                m_uvs += face;
        }
        m_live.update(m_mesh, m_shading, m_uvs);
        m_live.ready();
        m_isLive = true;
        draw(m_live.drawn());
        return;
    }
    QVector<QVector<QVector2D>> laid = given;
    const Mesh triangles = given.isEmpty() ? drawnSurface(m_mesh, m_shading, m_texture, m_kind, m_scale, &laid)
                                           : triangulate(m_mesh, m_shading, given);
    // Kept for a drag to go on from.
    if (!given.isEmpty()) {
        for (const QVector<QVector2D> &face : given)
            m_uvs += face;
    } else if (textured() && (laidByItsOwn(m_mesh, textureFit(m_texture)) || !m_mesh.unbent.isEmpty())) {
        m_uvs.reserve(m_mesh.faces.cornerCount());
        for (const QVector<QVector2D> &face : std::as_const(laid))
            m_uvs += face;
    }
    const Mesh shown = m_part >= 0 ? trianglesOfPart(triangles, partOfFaces(m_mesh, m_partCount), m_part) : triangles;
    draw(shown);
}

void MeshGeometry::setLayout(const QByteArray &layout) {
    if (layout == m_layout)
        return;
    m_layout = layout;
    if (m_built)
        rebuild();
    emit layoutChanged();
}

void MeshGeometry::draw(const Mesh &triangles) {
    if (m_inBlocks && triangles.indices.size() / 3 >= (m_brushes ? manyToSculpt : manyTriangles)) {
        clear();
        drawBlocks(triangles);
        update();
        return;
    }
    dropBlocks();
    clear();
    putAll(this, triangles, floatsIn(triangles), mirrors(m_scale), [&](float *out, qsizetype i) { return write(out, triangles, i); });
    layOut(this, triangles);
    update();
}

GlyphList::GlyphList(QObject *parent) : QAbstractListModel(parent) {}

int GlyphList::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : int(m_runs.size()); }

QVariant GlyphList::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() < 0 || index.row() >= m_runs.size())
        return {};
    const Run &run = m_runs.at(index.row());
    if (role == Qt::UserRole + 1)
        return QVariant::fromValue(run.glyph);
    if (role == Qt::UserRole + 2)
        return QVariant::fromValue(run.places);
    return {};
}

QHash<int, QByteArray> GlyphList::roleNames() const {
    return {{Qt::UserRole + 1, "glyphMesh"}, {Qt::UserRole + 2, "glyphPlaces"}};
}

void GlyphList::setMesh(const QVariant &value) {
    const PolyMesh mesh = value.value<PolyMesh>();
    const QVector<LetterRun> runs = letterRuns(mesh);
    if (runs.isEmpty() && !m_active)
        return;
    beginResetModel();
    // Models may be drawing from the old places until the list has been reset.
    const QVector<Run> before = std::exchange(m_runs, {});
    for (const LetterRun &run : runs) {
        if (run.glyph.vertices.isEmpty() || run.places.isEmpty())
            continue;
        // InstanceTable's parent is a 3D object; this list is not one, so the
        // table is owned here as a plain QObject.
        auto *table = new InstanceTable;
        table->setParent(this);
        std::vector<InstanceTable::Entry> entries;
        entries.reserve(size_t(run.places.size()));
        for (const QVector3D &at : run.places)
            entries.push_back(InstanceTable::entry(at, {}, {1, 1, 1}, Qt::white));
        table->put(entries);
        Run made;
        made.glyph = run.glyph;
        made.places = table;
        m_runs.append(made);
    }
    const bool on = !m_runs.isEmpty();
    endResetModel();
    for (const Run &run : before)
        run.places->deleteLater();
    if (on != m_active) {
        m_active = on;
        emit activeChanged();
    } else {
        m_active = on;
    }
}

void putSurface(QQuick3DGeometry *geometry, const Mesh &triangles) {
    geometry->clear();
    putAll(geometry, triangles, plainFloats(triangles), false, [&](float *out, qsizetype i) { return writePlain(out, triangles, i); });
    layOutFloats(geometry, plainFloats(triangles), false);
    geometry->update();
}
