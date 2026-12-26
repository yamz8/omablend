#include "hairgeometry.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "backend.h"
#include "parallel.h"

namespace {
// What hair.vert and hair.frag read: the place on the strand; the way out of
// the skin there, by which it is lit; the way it goes; which edge, as half its
// width to either side, and how far along; the strand's own shade; and, from 0
// to 1, when it is its turn to be left out as they get too thin to see.
struct Corner {
    QVector3D place, normal, along;
    float side, far, shade, turn;
};
static_assert(sizeof(Corner) == 13 * sizeof(float));

QVector3D unitOr(const QVector3D &v, const QVector3D &other) {
    const float length = std::sqrt(QVector3D::dotProduct(v, v));
    return length > 1e-20f ? v / length : other;
}

// By how much an object is larger than when its hair was grown.
QVector3D grownBy(const SceneObject &object) {
    const QVector3D rest = object.hairScale.isNull() ? object.scale : object.hairScale;
    const auto share = [](float now, float then) { return then == 0 ? 0 : now / then; };
    return {share(object.scale.x(), rest.x()), share(object.scale.y(), rest.y()), share(object.scale.z(), rest.z())};
}
} // namespace

void HairGeometry::setRows(QAbstractItemModel *rows) {
    if (rows == m_rows)
        return;
    if (m_rows)
        m_rows->disconnect(this);
    m_rows = rows;
    if (rows)
        connect(rows, &QAbstractItemModel::dataChanged, this, [this](const QModelIndex &from, const QModelIndex &to) {
            if (m_row >= from.row() && m_row <= to.row())
                take();
        });
    take();
    emit rowsChanged();
}

void HairGeometry::setRow(int row) {
    if (row == m_row)
        return;
    m_row = row;
    take();
    emit rowChanged();
}

void HairGeometry::take() {
    const auto given = m_rows && m_row >= 0 ? m_rows->index(m_row, 0).data(HairRows::StrandsRole).value<std::shared_ptr<const HairStrands>>() : nullptr;
    if (given == m_strands)
        return;
    m_strands = given;
    rebuild();
}

void HairGeometry::setMost(int most) {
    if (most == m_most)
        return;
    m_most = most;
    if (toDraw() != m_drawn)
        rebuild();
    emit mostChanged();
}

int HairGeometry::toDraw() const {
    return m_strands && m_strands->each > 1 ? std::max(0, std::min({m_strands->count, m_most, mostPoints / m_strands->each})) : 0;
}

void HairGeometry::rebuild() {
    clear();
    const HairStrands *hair = m_strands.get();
    const int drawn = toDraw();
    if (drawn > 0) {
        const int each = hair->each;
        const float wider = std::min(3.0f, float(hair->count) / float(drawn));
        QByteArray vertices(qsizetype(drawn) * each * 2 * qsizetype(sizeof(Corner)), Qt::Uninitialized);
        QByteArray indices(qsizetype(drawn) * (each - 1) * 6 * qsizetype(sizeof(quint32)), Qt::Uninitialized);
        auto *corners = reinterpret_cast<Corner *>(vertices.data());
        auto *order = reinterpret_cast<quint32 *>(indices.data());
        inRuns(drawn, 2000, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i) {
                const float *points = hair->strand(int(i));
                const auto at = [&](int k) { return QVector3D(points[4 * k], points[4 * k + 1], points[4 * k + 2]); };
                const QVector3D root = hair->normals[size_t(i)];
                const float shade = hair->shade(int(i));
                // From its shade's last digits: by its number it would go by
                // where it stands, and whole patches would go at once.
                const float turn = shade * 1021 - std::floor(shade * 1021);
                Corner *out = corners + i * each * 2;
                // What faces out of a coat is told by the skin where a strand
                // stands, and where it lies by the side that was up at its
                // root, which goes round with it as it bends.
                QVector3D along = unitOr(at(1) - at(0), root), up = unitOr(root - along * QVector3D::dotProduct(root, along), root);
                const float stands = std::abs(QVector3D::dotProduct(along, root));
                for (int k = 0; k < each; ++k) {
                    along = unitOr(at(std::min(k + 1, each - 1)) - at(std::max(k - 1, 0)), along);
                    up = unitOr(up - along * QVector3D::dotProduct(up, along), up);
                    const float far = float(k) / float(each - 1), half = points[4 * k + 3] * wider;
                    const Corner one{at(k), unitOr(up * (1 - stands) + root * stands, root), along, half, far, shade, turn};
                    out[2 * k] = out[2 * k + 1] = one;
                    out[2 * k + 1].side = -half;
                }
                quint32 *to = order + i * (each - 1) * 6;
                for (int k = 0; k + 1 < each; ++k) {
                    const quint32 first = quint32(i * each * 2 + 2 * k);
                    for (const quint32 step : {0u, 1u, 2u, 2u, 1u, 3u})
                        *to++ = first + step;
                }
            }
        });
        setStride(sizeof(Corner));
        setPrimitiveType(PrimitiveType::Triangles);
        addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
        addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
        addAttribute(Attribute::TangentSemantic, 6 * sizeof(float), Attribute::F32Type);
        addAttribute(Attribute::TexCoord0Semantic, 9 * sizeof(float), Attribute::F32Type);
        addAttribute(Attribute::TexCoord1Semantic, 11 * sizeof(float), Attribute::F32Type);
        addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
        setVertexData(vertices);
        setIndexData(indices);
        setBounds(hair->low, hair->high);
    }
    update();
    if (std::exchange(m_drawn, drawn) != drawn)
        emit drawnChanged();
}

QVariant HairRows::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_rows.size())
        return {};
    const Row &row = m_rows[index.row()];
    switch (role) {
    case StrandsRole: return QVariant::fromValue(row.strands);
    case PositionRole: return row.position;
    case RotationRole: return row.rotation;
    case ScaleRole: return row.scale;
    case ColorRole: return row.colors.root;
    case TipRole: return row.colors.tip;
    case RoughnessRole: return row.roughness;
    case OtherColorRole: return row.colors.otherRoot;
    case OtherTipRole: return row.colors.otherTip;
    case ShadesRole: return QVector3D(row.colors.otherShare, row.colors.low, row.colors.range);
    }
    return {};
}

QHash<int, QByteArray> HairRows::roleNames() const {
    return {{StrandsRole, "hairStrands"}, {PositionRole, "hairPosition"}, {RotationRole, "hairRotation"}, {ScaleRole, "hairScale"},
            {ColorRole, "hairColor"},     {TipRole, "hairTip"},           {RoughnessRole, "hairRoughness"},
            {OtherColorRole, "hairOtherColor"}, {OtherTipRole, "hairOtherTip"}, {ShadesRole, "hairShades"}};
}

void HairRows::put(const QVector<Row> &rows) {
    if (rows.size() != m_rows.size()) {
        beginResetModel();
        m_rows = rows;
        endResetModel();
        return;
    }
    for (qsizetype i = 0; i < rows.size(); ++i)
        if (!(rows[i] == std::as_const(m_rows)[i])) {
            m_rows[i] = rows[i];
            emit dataChanged(index(int(i)), index(int(i)));
        }
}

void ShownHair::setScene(QAbstractItemModel *scene) {
    if (scene == m_scene)
        return;
    if (m_scene)
        m_scene->disconnect(this);
    m_scene = scene;
    if (scene) {
        const auto lookAgain = [this] { polish(); };
        connect(scene, &QAbstractItemModel::modelReset, this, lookAgain);
        connect(scene, &QAbstractItemModel::rowsInserted, this, lookAgain);
        connect(scene, &QAbstractItemModel::rowsRemoved, this, lookAgain);
        connect(scene, &QAbstractItemModel::rowsMoved, this, lookAgain);
        connect(scene, &QAbstractItemModel::layoutChanged, this, lookAgain);
        connect(scene, &QAbstractItemModel::dataChanged, this, lookAgain);
    }
    polish();
    emit sceneChanged();
}

void ShownHair::updatePolish() {
    QVector<HairRows::Row> rows;
    if (const auto *backend = qobject_cast<Backend *>(m_scene.data()))
        for (const SceneObject &object : backend->objects()) {
            if (object.hairs.isEmpty() || !object.visible || !object.hasMesh())
                continue;
            for (int i = 0; i < int(object.hairs.size()); ++i)
                if (const auto strands = hairStrands(object, i)) {
                    const Hair &hair = object.hairs[i];
                    rows << HairRows::Row{strands, object.position, object.rotation, grownBy(object), hair.colors(), hair.roughness};
                }
        }
    m_rows->put(rows);
}

void ShownHair::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange && data.window)
        polish();
    QQuickItem::itemChange(change, data);
}
