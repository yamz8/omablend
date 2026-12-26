#include "objectgroups.h"

#include <QQuickWindow>
#include <algorithm>
#include <cmath>
#include <unordered_map>

#include "coarsemesh.h"
#include "meshgeometry.h"

namespace {
// How large on the screen, in pixels, a copy is drawn with fewer triangles,
// and how far off, in pixels, these may put its surface.
constexpr float pixelsOf[] = {60, 20, 7};
constexpr float pixelsOff = 0.25f;

bool isStaged(const QString &kind) { return kind == "sun" || kind == "point" || kind == "spot" || kind == "area" || kind == "camera" || kind == "bone"; }

float lightness(const QColor &c) { return 0.299f * c.redF() + 0.587f * c.greenF() + 0.114f * c.blueF(); }

// Qt.tint(): the second colour over the first.
QColor tinted(const QColor &under, const QColor &over, float share) {
    const auto mix = [&](float a, float b) { return a * (1 - share) + b * share; };
    return QColor::fromRgbF(mix(under.redF(), over.redF()), mix(under.greenF(), over.greenF()), mix(under.blueF(), over.blueF()));
}

template <typename Type>
bool change(Type *held, const Type &value) {
    if (*held == value)
        return false;
    *held = value;
    return true;
}
} // namespace

void InstanceTable::put(const std::vector<Entry> &entries) {
    const qsizetype size = qsizetype(entries.size() * sizeof(Entry));
    if (entries.empty() && !m_count)
        return;
    if (size == m_data.size() && !memcmp(m_data.constData(), entries.data(), size_t(size)))
        return;
    m_data = QByteArray(reinterpret_cast<const char *>(entries.data()), size);
    const int before = std::exchange(m_count, int(entries.size()));
    markDirty();
    if (before != m_count)
        emit countChanged();
}

bool ObjectLook::operator==(const ObjectLook &other) const {
    return metallic == other.metallic && roughness == other.roughness && emission == other.emission && ior == other.ior
        && clearcoat == other.clearcoat && clearcoatRoughness == other.clearcoatRoughness
        && glow == other.glow && shading == other.shading && kind == other.kind && scale == other.scale && texture == other.texture && vary == other.vary
        && mesh == other.mesh;
}

size_t ObjectLook::hash() const {
    size_t hash = qHashMulti(0, metallic, roughness, emission, ior, clearcoat, clearcoatRoughness, glow.rgba64().operator quint64(), shading, kind, mesh.vertices.size(), mesh.faces.size(), vary.value("steps").toByteArray());
    // Enough of the mesh to tell most apart; whole ones are compared after.
    const qsizetype size = mesh.vertices.size(), step = std::max<qsizetype>(1, size / 16);
    for (qsizetype i = 0; i < size; i += step) {
        const QVector3D &v = mesh.vertices.at(i);
        hash = qHashMulti(hash, v.x(), v.y(), v.z());
    }
    return hash;
}

ObjectGroup::ObjectGroup(QObject *parent) : QObject(parent) {
    for (InstanceTable *&table : m_tables) {
        table = new InstanceTable;
        table->QObject::setParent(this);
    }
}

void ObjectGroup::setLook(const ObjectLook &look, const QVector3D &scale) {
    m_look = look;
    m_scale = QVector3D(std::abs(scale.x()), std::abs(scale.y()), std::abs(scale.z()));
    m_hash = look.hash();
    m_low = m_high = look.mesh.vertices.value(0);
    for (const QVector3D &p : look.mesh.vertices)
        for (int k = 0; k < 3; ++k) {
            m_low[k] = std::min(m_low[k], p[k]);
            m_high[k] = std::max(m_high[k], p[k]);
        }
    m_changed = true;
    m_shaped = false;
    emit lookChanged();
    if (m_shapes[0])
        needShapes();
}

// Where the item is drawn, from what the scene says of it.
void ObjectGroup::settle(Item *item) const {
    item->entry = InstanceTable::entry(item->position, item->rotation, item->scale, m_look.emission > 0 ? QColor(Qt::white) : item->color);
    if (!m_look.vary.isEmpty()) {
        // Its layers lie over its colour, so the colour goes with the rest of
        // what the shader is told of each (vary.copies) and tints nothing.
        // Which way is up fits in two numbers, folded onto a diamond's sides.
        item->entry = InstanceTable::entry(item->position, item->rotation, item->scale, Qt::white);
        const QVector3D up = item->up / (std::abs(item->up.x()) + std::abs(item->up.y()) + std::abs(item->up.z()));
        float x = up.x(), z = up.z();
        if (up.y() < 0) {
            const float folded = (1 - std::abs(z)) * (x < 0 ? -1.0f : 1.0f);
            z = (1 - std::abs(x)) * (z < 0 ? -1.0f : 1.0f), x = folded;
        }
        item->entry.instanceData = QVector4D(x, z, item->number, float(item->color.rgb() & 0xffffff));
    }
    const QVector3D middle = (m_low + m_high) / 2;
    item->middle = item->position + QQuaternion::fromEulerAngles(item->rotation).rotatedVector(item->scale * middle);
    item->radius = (item->scale * (m_high - m_low)).length() / 2;
    const QVector3D size = (m_high - m_low) * m_scale, stretch = item->scale / m_scale;
    item->size = std::max({size.x(), size.y(), size.z()}) * std::max({std::abs(stretch.x()), std::abs(stretch.y()), std::abs(stretch.z())});
}

void ObjectGroup::needShapes() {
    if (m_shaped)
        return;
    m_shaped = true;
    Shading shading = Shading::Auto;
    shadingFromName(m_look.shading, &shading);
    Mesh surface = scaledMesh(drawnSurface(m_look.mesh, shading, m_look.texture, m_look.kind, m_look.scale), m_scale);
    const bool made = !m_shapes[0];
    for (int i = 0; i < levels - 1; ++i) {
        surface = coarseMesh(surface, pixelsOff / pixelsOf[i]);
        if (!m_shapes[i]) {
            m_shapes[i] = new QQuick3DGeometry;
            m_shapes[i]->QObject::setParent(this);
        }
        putSurface(m_shapes[i], scaledMesh(surface, QVector3D(1, 1, 1) / m_scale));
    }
    if (made)
        emit shapesChanged();
}

// The scene but for what is held.
class ObjectGroups::Singles : public QSortFilterProxyModel {
public:
    explicit Singles(ObjectGroups *groups) : QSortFilterProxyModel(groups), m_groups(groups) {}
    void look() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
        endFilterChange(Direction::Rows);
#else
        invalidateRowsFilter();
#endif
    }

    QVariant data(const QModelIndex &index, int role) const override {
        const QVariantList &colors = m_groups->m_colors;
        if (!colors.isEmpty() && role == m_groups->m_roles.value("itemColor")) {
            const int row = mapToSource(index).row();
            if (row >= 0 && row < colors.size())
                return colors.at(row);
        }
        return QSortFilterProxyModel::data(index, role);
    }
    void recolor() {
        if (rowCount() > 0)
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0));
    }

protected:
    bool filterAcceptsRow(int row, const QModelIndex &) const override {
        return m_groups->m_held.isEmpty() || !m_groups->m_held.contains(m_groups->m_scene->index(row, 0).data(m_groups->m_idRole).toInt());
    }

private:
    ObjectGroups *m_groups;
};

// What the camera shows.
struct ObjectGroups::Seen {
    bool camera = false, cull = false;
    QVector3D eye, ahead;
    // The four sides of the view, through the eye, facing in.
    QVector3D sides[4];
    // Or without perspective, as far out as each says.
    bool level = false;
    float out[4] = {};
    // Pixels across for a length at a distance of the same length.
    float pixels = 0;
};

ObjectGroups::ObjectGroups(QQuickItem *parent) : QQuickItem(parent), m_singles(new Singles(this)), m_singlesModel(m_singles), m_boxes(new InstanceTable) {
    m_boxes->QObject::setParent(this);
}

ObjectGroups::~ObjectGroups() = default;

QList<QObject *> ObjectGroups::groups() const { return QList<QObject *>(m_groups.cbegin(), m_groups.cend()); }

bool ObjectGroups::grouped(int id) const {
    const auto record = m_records.value(id);
    return record && record->group;
}

QVariant ObjectGroups::value(int row, const char *role) const { return m_scene->index(row, 0).data(m_roles.value(role)); }

void ObjectGroups::setScene(QAbstractItemModel *scene) {
    if (scene == m_scene)
        return;
    if (m_scene)
        m_scene->disconnect(this);
    m_singles->setSourceModel(nullptr);
    m_scene = scene;
    m_roles.clear();
    if (scene) {
        const QHash<int, QByteArray> names = scene->roleNames();
        for (auto it = names.begin(); it != names.end(); ++it)
            m_roles.insert(it.value(), it.key());
        m_idRole = m_roles.value("itemId", -1);
        m_positionRole = m_roles.value("itemPosition", -1);
        m_rotationRole = m_roles.value("itemRotation", -1);
        m_scaleRole = m_roles.value("itemScale", -1);
        // Connected before the singles are, so that these know what to leave
        // out by the time they look.
        connect(scene, &QAbstractItemModel::modelReset, this, &ObjectGroups::readAll);
        connect(scene, &QAbstractItemModel::rowsInserted, this, [this](const QModelIndex &, int first, int last) {
            for (int row = first; row <= last; ++row)
                read(row, true);
            // Many at once are a scene, and go straight to their groups.
            if (last - first + 1 >= fewest)
                regroup(false);
        });
        connect(scene, &QAbstractItemModel::rowsRemoved, this, [this](const QModelIndex &, int first, int last) {
            for (int row = first; row <= last; ++row)
                if (const auto record = m_records.take(m_ids.at(row))) {
                    leave(record.get());
                    m_held.remove(m_ids.at(row));
                }
            m_ids.remove(first, last - first + 1);
        });
        connect(scene, &QAbstractItemModel::dataChanged, this,
                [this](const QModelIndex &first, const QModelIndex &last, const QList<int> &roles) {
                    const bool placed = !roles.isEmpty()
                        && std::all_of(roles.cbegin(), roles.cend(), [this](int role) {
                               return role == m_positionRole || role == m_rotationRole || role == m_scaleRole;
                           });
                    for (int row = first.row(); row <= last.row(); ++row)
                        if (!placed || !readPlace(row))
                            read(row, false);
                });
    }
    readAll();
    m_singles->setSourceModel(scene);
    emit sceneChanged();
}

void ObjectGroups::readAll() {
    for (const auto &record : std::as_const(m_records))
        leave(record.get());
    m_records.clear();
    m_ids.clear();
    m_held.clear();
    for (int row = 0; m_scene && row < m_scene->rowCount(); ++row)
        read(row, true);
    regroup(false);
}

// Reads only where an object is, which is quicker when thousands are dragged.
// False if that may take it from its group, and all of it is to be read.
bool ObjectGroups::readPlace(int row) {
    const auto found = m_records.constFind(m_ids.at(row));
    if (found == m_records.cend() || !(*found)->group || !(*found)->look.texture.isEmpty() || !(*found)->look.vary.isEmpty())
        return false;
    ObjectGroup *group = (*found)->group;
    ObjectGroup::Item &item = group->m_items[size_t((*found)->at)];
    const QModelIndex at = m_scene->index(row, 0);
    const QVector3D scale = at.data(m_scaleRole).value<QVector3D>();
    if (!(scale.x() * scale.y() * scale.z() > 0))
        return false;
    item.position = at.data(m_positionRole).value<QVector3D>();
    item.rotation = at.data(m_rotationRole).value<QVector3D>();
    item.scale = scale;
    group->settle(&item);
    group->m_changed = true;
    m_boxesChanged |= item.selected;
    polish();
    return true;
}

void ObjectGroups::read(int row, bool added) {
    const int id = value(row, "itemId").toInt();
    std::shared_ptr<Record> record;
    if (added) {
        m_ids.insert(row, id);
        record = std::make_shared<Record>();
        m_records.insert(id, record);
    } else {
        record = m_records.value(id);
        if (!record)
            return;
    }
    const QString kind = value(row, "itemKind").toString();
    if (isStaged(kind)) {
        record->alike = false;
        return;
    }
    ObjectGroup::Item item;
    item.id = id;
    item.position = value(row, "itemPosition").value<QVector3D>();
    item.rotation = value(row, "itemRotation").value<QVector3D>();
    item.scale = value(row, "itemScale").value<QVector3D>();
    item.color = row < m_colors.size() ? m_colors.at(row).value<QColor>() : value(row, "itemColor").value<QColor>();
    item.visible = value(row, "itemVisible").toBool();
    item.selected = value(row, "itemSelected").toBool();
    item.active = value(row, "itemActive").toBool();

    ObjectLook look;
    look.mesh = value(row, "itemMesh").value<PolyMesh>();
    look.shading = value(row, "itemShading").toString();
    if (m_roles.contains("itemTexture"))
        look.texture = value(row, "itemTexture").toMap();
    if (!look.texture.isEmpty()) {
        look.kind = kind;
        look.scale = item.scale;
    }
    if (m_roles.contains("itemVary"))
        look.vary = value(row, "itemVary").toMap();
    if (!look.vary.isEmpty()) {
        item.up = look.vary.take("up").value<QVector3D>();
        item.number = look.vary.take("number").toFloat();
        const QVector3D rest = look.vary.value("scale").value<QVector3D>();
        const auto over = [](float a, float b) { return a == b || b == 0 ? 1.0f : a / b; };
        look.vary.insert("scale", QVector3D(over(rest.x(), item.scale.x()), over(rest.y(), item.scale.y()), over(rest.z(), item.scale.z())));
    }
    look.metallic = value(row, "itemMetallic").toFloat();
    look.roughness = value(row, "itemRoughness").toFloat();
    look.emission = value(row, "itemEmission").toFloat();
    look.ior = value(row, "itemIor").toFloat();
    look.clearcoat = value(row, "itemClearcoat").toFloat();
    look.clearcoatRoughness = value(row, "itemClearcoatRoughness").toFloat();
    if (look.emission > 0)
        look.glow = item.color;
    // Glass is drawn after what is behind it, each on its own. A scale that
    // turns an object inside out turns its triangles round too, which is told
    // of a whole Model only.
    // So is one of several materials, and what a picture makes partly clear.
    const bool alike = id != m_apart && value(row, "itemParts").toList().isEmpty() && !value(row, "itemOutlined").toBool() && !(value(row, "itemTransmission").toFloat() > 0)
        && look.texture.value("alpha").toString() != "soft"
        && item.scale.x() * item.scale.y() * item.scale.z() > 0 && !look.mesh.vertices.isEmpty();

    const bool same = !added && alike == record->alike && look == record->look;
    if (!same) {
        record->look = look;
        record->hash = look.hash();
        record->alike = alike;
        if (record->group) {
            // Held until the groups are made again, which may be for a new
            // one: every copy of a shape that is dragged comes by here.
            leave(record.get());
            m_regroup = true;
        } else if (alike) {
            m_regroup = true;
            // One of many that come is kept from the singles until it is
            // known whether it joins a group: a Model for each would be made
            // only to be dropped.
            if (added && m_ids.size() >= fewest)
                m_held.insert(id);
        }
    }
    if (ObjectGroup *group = record->group) {
        ObjectGroup::Item &was = group->m_items[size_t(record->at)];
        m_boxesChanged |= item.selected || was.selected;
        const bool moved = item.position != was.position || item.rotation != was.rotation || item.scale != was.scale
            || item.color != was.color || item.visible != was.visible || item.up != was.up || item.number != was.number;
        item.entry = was.entry, item.middle = was.middle, item.radius = was.radius, item.size = was.size;
        was = item;
        if (moved) {
            group->settle(&was);
            group->m_changed = true;
        }
    } else {
        record->item = item;
    }
    if (m_regroup || m_boxesChanged || (record->group && record->group->m_changed))
        polish();
}

void ObjectGroups::join(Record *record, ObjectGroup *group) {
    record->group = group;
    record->left = nullptr;
    record->at = int(group->m_items.size());
    group->settle(&record->item);
    group->m_items.push_back(record->item);
    group->m_changed = true;
    m_held.insert(record->item.id);
    m_boxesChanged |= record->item.selected;
}

void ObjectGroups::leave(Record *record) {
    ObjectGroup *group = std::exchange(record->group, nullptr);
    if (!group)
        return;
    const size_t at = size_t(record->at);
    record->item = group->m_items[at];
    record->left = group;
    m_boxesChanged |= record->item.selected;
    if (at + 1 < group->m_items.size()) {
        group->m_items[at] = group->m_items.back();
        if (const auto moved = m_records.value(group->m_items[at].id))
            moved->at = int(at);
    }
    group->m_items.pop_back();
    group->m_changed = true;
    m_regroup = true;
    polish();
}

void ObjectGroups::regroup(bool tell) {
    m_regroup = false;
    // A group with few left isn't worth it. Half as many as make one, so
    // that one object to and fro doesn't make and drop it each time.
    QSet<ObjectGroup *> spare;
    for (ObjectGroup *group : std::as_const(m_groups)) {
        if (int(group->m_items.size()) >= fewest / 2)
            continue;
        const std::vector<ObjectGroup::Item> last = group->m_items;
        for (const ObjectGroup::Item &item : last)
            if (const auto record = m_records.value(item.id))
                leave(record.get());
        spare << group;
    }
    m_regroup = false;

    std::unordered_multimap<size_t, ObjectGroup *> made;
    for (ObjectGroup *group : std::as_const(m_groups))
        if (!spare.contains(group))
            made.emplace(group->m_hash, group);
    std::unordered_multimap<size_t, std::vector<Record *>> sets;
    // In the order of the rows, so that the same scene gives the same groups.
    QVector<std::vector<Record *> *> order;
    for (int id : std::as_const(m_ids)) {
        Record *record = m_records.value(id).get();
        if (!record || record->group || !record->alike)
            continue;
        const auto [first, last] = made.equal_range(record->hash);
        const auto group = std::find_if(first, last, [&](const auto &pair) { return pair.second->m_look == record->look; });
        if (group != last) {
            join(record, group->second);
            continue;
        }
        const auto [from, to] = sets.equal_range(record->hash);
        auto set = std::find_if(from, to, [&](const auto &pair) { return pair.second.front()->look == record->look; });
        if (set == to) {
            set = sets.emplace(record->hash, std::vector<Record *>());
            order << &set->second;
        }
        set->second.push_back(record);
    }
    bool changed = false;
    for (std::vector<Record *> *set : std::as_const(order)) {
        if (int(set->size()) < fewest)
            continue;
        ObjectGroup *group = nullptr;
        for (Record *record : *set)
            if (spare.remove(record->left)) {
                group = record->left;
                break;
            }
        if (!group) {
            group = new ObjectGroup(this);
            m_groups << group;
            changed = true;
        }
        group->setLook(set->front()->look, set->front()->item.scale);
        group->m_items.reserve(set->size());
        for (Record *record : *set)
            join(record, group);
    }
    for (ObjectGroup *group : std::as_const(spare)) {
        m_groups.removeOne(group);
        // After the view has let go of it.
        group->deleteLater();
        changed = true;
    }
    QSet<int> held;
    for (auto it = m_records.begin(); it != m_records.end(); ++it) {
        it.value()->left = nullptr;
        if (it.value()->group)
            held << it.key();
    }
    // What was held and joined nothing is on its own again, and what was on
    // its own and joined goes.
    m_held = held;
    m_regroup = false;
    m_seenChanged = true;
    m_singlesBehind = !tell;
    if (tell)
        m_singles->look();
    if (changed)
        emit groupsChanged();
    polish();
}

void ObjectGroups::bringUpToDate() {
    if (m_regroup)
        regroup();
    if (std::exchange(m_singlesBehind, false))
        m_singles->look();
    Seen seen;
    if (m_camera && !m_groups.isEmpty()) {
        const auto number = [&](const char *name) { return m_camera->property(name).toFloat(); };
        const float width = number("viewWidth"), height = number("viewHeight"), field = number("fieldOfView");
        if (width > 0 && height > 0 && field > 0 && field < 179) {
            const QQuaternion turn = m_camera->property("rotation").value<QQuaternion>();
            const float up = std::tan(qDegreesToRadians(field) / 2), across = up * width / height;
            seen.camera = true;
            seen.cull = m_cull;
            seen.eye = m_camera->property("position").value<QVector3D>();
            seen.ahead = turn.rotatedVector({0, 0, -1});
            const QVector3D sides[4] = {{1, 0, -across}, {-1, 0, -across}, {0, 1, -up}, {0, -1, -up}};
            for (int i = 0; i < 4; ++i)
                seen.sides[i] = turn.rotatedVector(sides[i].normalized());
            seen.pixels = height / (2 * up) * float(window() ? window()->effectiveDevicePixelRatio() : 1);
            // Without perspective the sides are upright, each so far out, and
            // a thing is as large however far off.
            if (const float tall = number("parallelHeight"); tall > 0) {
                seen.level = true;
                const QVector3D ways[4] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
                for (int i = 0; i < 4; ++i)
                    seen.sides[i] = turn.rotatedVector(ways[i]), seen.out[i] = tall / 2 * (i < 2 ? width / height : 1);
                seen.pixels = height / tall * float(window() ? window()->effectiveDevicePixelRatio() : 1);
            }
        }
    }
    for (ObjectGroup *group : std::as_const(m_groups))
        if (group->m_changed || m_seenChanged)
            fill(group, seen);
    m_seenChanged = false;
    if (m_boxesChanged)
        fillBoxes();
}

void ObjectGroups::fill(ObjectGroup *group, const Seen &seen) {
    group->m_changed = false;
    std::vector<InstanceTable::Entry> tables[ObjectGroup::levels];
    tables[0].reserve(group->m_items.size());
    // Only a mesh with triangles to spare is worth another shape.
    const bool shapes = seen.camera && !m_wires && group->m_look.mesh.faces.size() > 12
        // What is painted, or bent, is known of the corners it has in full only.
        && (group->m_look.vary.isEmpty() || (group->m_look.vary.value("painted").toList().isEmpty() && group->m_look.mesh.unbent.isEmpty()));
    for (const ObjectGroup::Item &item : group->m_items) {
        if (!item.visible)
            continue;
        int level = 0;
        if (seen.camera) {
            const QVector3D to = item.middle - seen.eye;
            if (seen.cull
                && std::any_of(std::begin(seen.sides), std::end(seen.sides),
                               [&](const QVector3D &side) { return QVector3D::dotProduct(to, side) < -item.radius - seen.out[&side - seen.sides]; }))
                continue;
            if (shapes) {
                // Its nearest point, so none of it is too coarse.
                const float distance = QVector3D::dotProduct(to, seen.ahead) - item.radius;
                const float across = seen.level ? item.size * seen.pixels : distance > 0 ? item.size * seen.pixels / distance : 2 * pixelsOf[0];
                while (level < ObjectGroup::levels - 1 && across <= pixelsOf[level])
                    ++level;
            }
        }
        tables[level].push_back(item.entry);
        if (m_wires) {
            const QColor color = wireColor(item.color);
            tables[level].back().color = InstanceTable::entry({}, {}, {1, 1, 1}, color).color;
        }
    }
    if (std::any_of(std::begin(tables) + 1, std::end(tables), [](const auto &table) { return !table.empty(); }))
        group->needShapes();
    for (int level = 0; level < ObjectGroup::levels; ++level)
        group->m_tables[level]->put(tables[level]);
}

// As SelectionBoxGeometry has it: a little outside the faces, in the scene
// the same all round.
void ObjectGroups::fillBoxes() {
    m_boxesChanged = false;
    std::vector<InstanceTable::Entry> boxes;
    const QColor others = tinted(m_accent, m_background, 0.45f);
    for (const ObjectGroup *group : std::as_const(m_groups))
        for (const ObjectGroup::Item &item : group->m_items) {
            if (!item.selected || !item.visible)
                continue;
            QVector3D size = (group->m_high - group->m_low) * item.scale;
            const float longest = std::max({std::abs(size.x()), std::abs(size.y()), std::abs(size.z())});
            const float gap = std::max(0.04f * std::min(1.0f, longest), 0.003f * longest);
            size += 2 * QVector3D(gap, gap, gap);
            boxes.push_back(InstanceTable::entry(item.middle, item.rotation, size, item.active ? m_accent : others));
        }
    m_boxes->put(boxes);
}

QColor ObjectGroups::wireColor(const QColor &color) const {
    if (std::abs(lightness(color) - lightness(m_background)) >= 0.3f)
        return color;
    return tinted(color, m_foreground, 0.55f);
}

void ObjectGroups::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange && data.window)
        polish();
    if (change == ItemDevicePixelRatioHasChanged)
        lookAgain();
    QQuickItem::itemChange(change, data);
}

// Everything is seen from elsewhere, or in other colours.
void ObjectGroups::lookAgain() {
    m_seenChanged = true;
    polish();
}

void ObjectGroups::redraw() {
    m_boxesChanged = true;
    lookAgain();
}

void ObjectGroups::setCamera(QObject *camera) {
    if (camera == m_camera)
        return;
    if (m_camera)
        m_camera->disconnect(this);
    m_camera = camera;
    if (camera) {
        connect(camera, SIGNAL(changed()), this, SLOT(lookAgain()));
        connect(camera, SIGNAL(viewSizeChanged()), this, SLOT(lookAgain()));
    }
    lookAgain();
    emit cameraChanged();
}

void ObjectGroups::setCull(bool cull) {
    if (!change(&m_cull, cull))
        return;
    lookAgain();
    emit cullChanged();
}

void ObjectGroups::setApart(int id) {
    if (id == m_apart)
        return;
    const int before = std::exchange(m_apart, id);
    for (int one : {before, id})
        if (const qsizetype row = m_ids.indexOf(one); one >= 0 && row >= 0)
            read(int(row), false);
    // At once: the one that is edited has a Model of its own from the start.
    if (m_regroup)
        regroup();
    emit apartChanged();
}

void ObjectGroups::setColors(const QVariantList &colors) {
    if (!change(&m_colors, colors))
        return;
    for (int row = 0; row < m_ids.size(); ++row)
        read(row, false);
    m_singles->recolor();
    emit colorsChanged();
}

void ObjectGroups::setWires(bool wires) {
    if (!change(&m_wires, wires))
        return;
    lookAgain();
    emit wiresChanged();
}

void ObjectGroups::setBackground(const QColor &color) {
    if (!change(&m_background, color))
        return;
    redraw();
    emit paletteChanged();
}

void ObjectGroups::setForeground(const QColor &color) {
    if (!change(&m_foreground, color))
        return;
    redraw();
    emit paletteChanged();
}

void ObjectGroups::setAccent(const QColor &color) {
    if (!change(&m_accent, color))
        return;
    redraw();
    emit paletteChanged();
}

void StagedObjects::setScene(QAbstractItemModel *scene) {
    if (scene == sourceModel())
        return;
    m_kindRole = scene ? scene->roleNames().key("itemKind", -1) : -1;
    setSourceModel(scene);
    emit sceneChanged();
}

bool StagedObjects::filterAcceptsRow(int row, const QModelIndex &parent) const {
    return isStaged(sourceModel()->index(row, 0, parent).data(m_kindRole).toString());
}
