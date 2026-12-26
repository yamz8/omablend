#include "gltfnest.h"

#include <QHash>
#include <QJsonArray>
#include <QQuaternion>
#include <QRegularExpression>
#include <QStringList>
#include <QVector3D>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>

#include "backend.h"
#include "gltflayers.h"
#include "materialparts.h"
#include "modifiers.h"
#include "sceneimage.h"
#include "texcoords.h"

namespace {
constexpr int Float = 5126;

float floatAt(const QByteArray &bytes, qsizetype at) {
    const quint32 bits = qFromLittleEndian<quint32>(bytes.constData() + at);
    float value;
    memcpy(&value, &bits, 4);
    return value;
}

void putFloat(QByteArray *bytes, qsizetype at, float value) {
    quint32 bits;
    memcpy(&bits, &value, 4);
    qToLittleEndian(bits, bytes->data() + at);
}

QVector3D vectorOf(const QJsonValue &value, const QVector3D &otherwise) {
    const QJsonArray list = value.toArray();
    return list.size() == 3 ? QVector3D(float(list[0].toDouble()), float(list[1].toDouble()), float(list[2].toDouble())) : otherwise;
}

QQuaternion turnOf(const QJsonValue &value) {
    const QJsonArray list = value.toArray();
    return list.size() == 4 ? QQuaternion(float(list[3].toDouble()), float(list[0].toDouble()), float(list[1].toDouble()), float(list[2].toDouble()))
                            : QQuaternion();
}

QJsonArray toJson(const QVector3D &v) { return {double(v.x()), double(v.y()), double(v.z())}; }
QJsonArray toJson(const QQuaternion &q) { return {double(q.x()), double(q.y()), double(q.z()), double(q.scalar())}; }

// The document taken apart, changed in place and put back.
class Document {
public:
    Document(QJsonObject *gltf, QByteArray *bin)
        : nodes(gltf->value("nodes").toArray()), meshes(gltf->value("meshes").toArray()), accessors(gltf->value("accessors").toArray()),
          views(gltf->value("bufferViews").toArray()), animations(gltf->value("animations").toArray()), m_gltf(gltf), m_bin(bin) {}

    void write() {
        for (const auto &[key, list] : {std::pair<const char *, const QJsonArray &>("nodes", nodes), {"meshes", meshes}, {"accessors", accessors},
                                        {"bufferViews", views}, {"animations", animations}})
            if (!list.isEmpty())
                m_gltf->insert(QLatin1String(key), list);
        if (!m_bin->isEmpty())
            m_gltf->insert("buffers", QJsonArray{QJsonObject{{"byteLength", int(m_bin->size())}}});
    }

    qsizetype start(int accessor) const {
        return views[accessors[accessor].toObject().value("bufferView").toInt()].toObject().value("byteOffset").toInteger();
    }
    int count(int accessor) const { return accessors[accessor].toObject().value("count").toInt(); }
    QVector3D vector(int accessor, int i) const {
        const qsizetype at = start(accessor) + 12 * qsizetype(i);
        return {floatAt(*m_bin, at), floatAt(*m_bin, at + 4), floatAt(*m_bin, at + 8)};
    }
    void setVector(int accessor, int i, const QVector3D &v) {
        const qsizetype at = start(accessor) + 12 * qsizetype(i);
        for (int c = 0; c < 3; ++c)
            putFloat(m_bin, at + 4 * c, v[c]);
    }
    QQuaternion turn(int accessor, int i) const {
        const qsizetype at = start(accessor) + 16 * qsizetype(i);
        return {floatAt(*m_bin, at + 12), floatAt(*m_bin, at), floatAt(*m_bin, at + 4), floatAt(*m_bin, at + 8)};
    }
    void setTurn(int accessor, int i, const QQuaternion &q) {
        const qsizetype at = start(accessor) + 16 * qsizetype(i);
        const float parts[4] = {q.x(), q.y(), q.z(), q.scalar()};
        for (int c = 0; c < 4; ++c)
            putFloat(m_bin, at + 4 * c, parts[c]);
    }
    // The same accessor over bytes of its own.
    int copied(int accessor) {
        while (m_bin->size() % 4)
            m_bin->append('\0');
        QJsonObject entry = accessors[accessor].toObject();
        QJsonObject view = views[entry.value("bufferView").toInt()].toObject();
        const QByteArray bytes = m_bin->mid(start(accessor), view.value("byteLength").toInteger());
        view.insert("byteOffset", m_bin->size());
        m_bin->append(bytes);
        views << view;
        entry.insert("bufferView", int(views.size() - 1));
        accessors << entry;
        return int(accessors.size() - 1);
    }
    // One for as many values, all of them 0, after the pattern of another.
    int blank(int count, const char *type, int floats) {
        while (m_bin->size() % 4)
            m_bin->append('\0');
        const qsizetype from = m_bin->size(), length = qsizetype(count) * floats * 4;
        m_bin->append(length, '\0');
        views << QJsonObject{{"buffer", 0}, {"byteOffset", from}, {"byteLength", length}};
        accessors << QJsonObject{{"bufferView", int(views.size() - 1)}, {"componentType", Float}, {"count", count}, {"type", type}};
        return int(accessors.size() - 1);
    }
    quint32 index(int accessor, int i) const { return qFromLittleEndian<quint32>(m_bin->constData() + start(accessor) + 4 * qsizetype(i)); }
    void setIndex(int accessor, int i, quint32 value) { qToLittleEndian(value, m_bin->data() + start(accessor) + 4 * qsizetype(i)); }

    QJsonArray nodes, meshes, accessors, views, animations;

private:
    QJsonObject *m_gltf;
    QByteArray *m_bin;
};

// A node's keys, by the accessors that hold them; -1 for none.
struct Keys {
    int translation = -1, rotation = -1, scale = -1;
};

struct Place {
    QVector3D position;
    QQuaternion turn;

    Place from(const Place &parent) const {
        const QQuaternion back = parent.turn.conjugated();
        return {back.rotatedVector(position - parent.position), (back * turn).normalized()};
    }
};

// Whether the keys leave the size as it is throughout.
bool keepsSize(const Document &document, int accessor, const QVector3D &size) {
    for (int i = 0; accessor >= 0 && i < document.count(accessor); ++i)
        if ((document.vector(accessor, i) - size).length() > 1e-4f * std::max(1e-6f, size.length()))
            return false;
    return true;
}

// By how many nodes a mesh is worn, and in how many of them numbers are.
struct Uses {
    QHash<int, int> meshes, accessors;
    explicit Uses(const Document &document) {
        for (const QJsonValue &node : document.nodes)
            if (node.toObject().contains("mesh"))
                ++meshes[node.toObject().value("mesh").toInt()];
        for (const QJsonValue &mesh : document.meshes)
            for (const QJsonValue &primitive : mesh.toObject().value("primitives").toArray()) {
                for (const QJsonValue &accessor : primitive.toObject().value("attributes").toObject())
                    ++accessors[accessor.toInt()];
                ++accessors[primitive.toObject().value("indices").toInt()];
            }
    }
};

// Gives the mesh a node has the node's scale, so the node can do without. One
// that other nodes have as well is copied first.
void bakeScale(Document *document, int node, QHash<QString, int> *made, const Uses &uses) {
    QJsonObject entry = document->nodes[node].toObject();
    const QVector3D scale = vectorOf(entry.value("scale"), {1, 1, 1});
    if (scale == QVector3D(1, 1, 1))
        return;
    entry.insert("scale", QJsonArray{1.0, 1.0, 1.0});
    const int mesh = entry.value("mesh").toInt(-1);
    if (mesh < 0) {
        document->nodes[node] = entry;
        return;
    }
    const QString key = QString("%1 %2 %3 %4").arg(mesh).arg(scale.x()).arg(scale.y()).arg(scale.z());
    if (const auto known = made->constFind(key); known != made->constEnd()) {
        entry.insert("mesh", *known);
        document->nodes[node] = entry;
        return;
    }
    QJsonObject shape = document->meshes[mesh].toObject();
    QJsonArray primitives = shape.value("primitives").toArray();
    const bool mirrored = scale.x() * scale.y() * scale.z() < 0;
    for (qsizetype p = 0; p < primitives.size(); ++p) {
        QJsonObject primitive = primitives[p].toObject(), attributes = primitive.value("attributes").toObject();
        const auto own = [&](int accessor) {
            return uses.meshes.value(mesh) == 1 && uses.accessors.value(accessor) == 1 ? accessor : document->copied(accessor);
        };
        const int positions = own(attributes.value("POSITION").toInt()), normals = own(attributes.value("NORMAL").toInt());
        QVector3D low, high;
        for (int i = 0; i < document->count(positions); ++i) {
            const QVector3D point = document->vector(positions, i) * scale;
            document->setVector(positions, i, point);
            for (int c = 0; c < 3; ++c) {
                low[c] = i == 0 ? point[c] : std::min(low[c], point[c]);
                high[c] = i == 0 ? point[c] : std::max(high[c], point[c]);
            }
        }
        QJsonObject bounds = document->accessors[positions].toObject();
        bounds.insert("min", toJson(low));
        bounds.insert("max", toJson(high));
        document->accessors[positions] = bounds;
        for (int i = 0; i < document->count(normals); ++i) {
            // A side squashed in one direction leans the other way.
            const QVector3D old = document->vector(normals, i);
            QVector3D normal;
            for (int c = 0; c < 3; ++c)
                normal[c] = scale[c] == 0 ? (old[c] == 0 ? 0 : 1e6f * old[c]) : old[c] / scale[c];
            document->setVector(normals, i, normal.lengthSquared() > 0 ? normal.normalized() : old);
        }
        attributes.insert("POSITION", positions);
        attributes.insert("NORMAL", normals);
        // Mirrored, the triangles face in until they go round the other way.
        if (mirrored) {
            const int indices = own(primitive.value("indices").toInt());
            for (int i = 0; i + 2 < document->count(indices); i += 3) {
                const quint32 second = document->index(indices, i + 1);
                document->setIndex(indices, i + 1, document->index(indices, i + 2));
                document->setIndex(indices, i + 2, second);
            }
            primitive.insert("indices", indices);
        }
        primitive.insert("attributes", attributes);
        primitives[p] = primitive;
    }
    shape.insert("primitives", primitives);
    int at = mesh;
    if (uses.meshes.value(mesh) == 1) {
        document->meshes[mesh] = shape;
    } else {
        document->meshes << shape;
        at = int(document->meshes.size() - 1);
    }
    made->insert(key, at);
    entry.insert("mesh", at);
    document->nodes[node] = entry;
}
} // namespace

QVector<int> nestNodes(QJsonObject *gltf, QByteArray *bin, const QVector<SceneObject> &objects, const QVector<int> &nodeIndex) {
    Document document(gltf, bin);
    const int count = int(document.nodes.size());
    const auto nodeOf = [&](int row) { return nodeIndex.isEmpty() ? (row < count ? row : -1) : nodeIndex[row]; };
    const QVector<int> parents = parentRows(objects);
    if (std::none_of(parents.cbegin(), parents.cend(), [](int parent) { return parent >= 0; }))
        return {};

    // Every node as it is in the scene, with its keys.
    QVector<Place> places(count);
    QVector<Keys> keys(count);
    for (int node = 0; node < count; ++node) {
        const QJsonObject entry = document.nodes[node].toObject();
        places[node] = {vectorOf(entry.value("translation"), {}), turnOf(entry.value("rotation"))};
    }
    QJsonObject animation = document.animations.isEmpty() ? QJsonObject() : document.animations.last().toObject();
    QJsonArray channels = animation.value("channels").toArray(), samplers = animation.value("samplers").toArray();
    for (const QJsonValue &channel : std::as_const(channels)) {
        const QJsonObject target = channel.toObject().value("target").toObject();
        const int node = target.value("node").toInt(-1);
        const int output = samplers[channel.toObject().value("sampler").toInt()].toObject().value("output").toInt();
        if (node < 0 || node >= count)
            continue;
        const QString path = target.value("path").toString();
        (path == "translation" ? keys[node].translation : path == "rotation" ? keys[node].rotation : keys[node].scale) = output;
    }

    // Which hangs from which.
    QVector<bool> carries(count, false);
    for (int node = 0; node < count; ++node)
        carries[node] = keepsSize(document, keys[node].scale, vectorOf(document.nodes[node].toObject().value("scale"), {1, 1, 1}));
    QVector<int> above(count, -1);
    QVector<int> rehung;
    bool any = false;
    for (int row = 0; row < objects.size(); ++row) {
        const int node = nodeOf(row);
        if (node < 0)
            continue;
        int up = parents[row];
        for (qsizetype steps = 0; up >= 0 && steps <= objects.size() && (nodeOf(up) < 0 || !carries[nodeOf(up)]); ++steps)
            up = parents[up];
        if (up >= 0 && nodeOf(up) >= 0 && nodeOf(up) != node) {
            above[node] = nodeOf(up);
            any = true;
        }
        if (parents[row] >= 0 && up != parents[row])
            rehung << row;
    }
    if (!any)
        return rehung;

    // Each place, and each key, from its parent's. They are read whole before
    // any is written, as a parent's own are changed too.
    const auto placeAt = [&](int node, int i) {
        return Place{keys[node].translation >= 0 ? document.vector(keys[node].translation, i) : places[node].position,
                     keys[node].rotation >= 0 ? document.turn(keys[node].rotation, i) : places[node].turn};
    };
    const int frames = [&] {
        for (const Keys &one : std::as_const(keys))
            if (one.translation >= 0)
                return document.count(one.translation);
        return 0;
    }();
    QHash<int, QVector<Place>> moved;
    for (int node = 0; node < count; ++node) {
        if (above[node] < 0 || (keys[node].translation < 0 && keys[above[node]].translation < 0))
            continue;
        QVector<Place> all;
        all.reserve(frames);
        for (int i = 0; i < frames; ++i)
            all << placeAt(node, i).from(placeAt(above[node], i));
        moved.insert(node, all);
    }
    int input = -1;
    for (const QJsonValue &sampler : std::as_const(samplers))
        input = sampler.toObject().value("input").toInt();
    QVector<bool> still(count, false);
    for (auto it = moved.cbegin(); it != moved.cend(); ++it) {
        const int node = it.key();
        const Place rest = places[node].from(places[above[node]]);
        // Carried and nothing more: its parent's keys say it all.
        const float slack = 1e-5f * (1 + rest.position.length() + places[node].position.length());
        still[node] = std::all_of(it->cbegin(), it->cend(), [&](const Place &place) {
            return (place.position - rest.position).length() <= slack && std::abs(QQuaternion::dotProduct(place.turn, rest.turn)) >= 1 - 1e-6f;
        });
        if (still[node])
            continue;
        const auto key = [&](const char *path, int output) {
            samplers << QJsonObject{{"input", input}, {"output", output}, {"interpolation", "LINEAR"}};
            channels << QJsonObject{{"sampler", int(samplers.size() - 1)}, {"target", QJsonObject{{"node", node}, {"path", QLatin1String(path)}}}};
            return output;
        };
        if (keys[node].translation < 0)
            keys[node].translation = key("translation", document.blank(frames, "VEC3", 3));
        if (keys[node].rotation < 0)
            keys[node].rotation = key("rotation", document.blank(frames, "VEC4", 4));
        QQuaternion last;
        for (int i = 0; i < frames; ++i) {
            QQuaternion turn = (*it)[i].turn;
            // The short way round from each key to the next.
            if (i > 0 && QQuaternion::dotProduct(last, turn) < 0)
                turn = -turn;
            last = turn;
            document.setVector(keys[node].translation, i, (*it)[i].position);
            document.setTurn(keys[node].rotation, i, turn);
        }
    }

    // Those with children, at a size of 1.
    QVector<bool> hasChildren(count, false);
    for (int node = 0; node < count; ++node)
        if (above[node] >= 0)
            hasChildren[above[node]] = true;
    const Uses uses(document);
    QHash<QString, int> made;
    QVector<bool> dropped(count, false); // Its size's keys, which would undo that.
    for (int node = 0; node < count; ++node)
        if (hasChildren[node]) {
            bakeScale(&document, node, &made, uses);
            dropped[node] = true;
        }

    // The tree itself, in the list's order.
    QVector<QJsonArray> children(count);
    QJsonArray roots;
    for (int node = 0; node < count; ++node) {
        if (above[node] < 0) {
            roots << node;
            continue;
        }
        children[above[node]] << node;
        const Place own = places[node].from(places[above[node]]);
        QJsonObject entry = document.nodes[node].toObject();
        entry.insert("translation", toJson(own.position));
        entry.insert("rotation", toJson(own.turn));
        document.nodes[node] = entry;
    }
    for (int node = 0; node < count; ++node)
        if (!children[node].isEmpty()) {
            QJsonObject entry = document.nodes[node].toObject();
            entry.insert("children", children[node]);
            document.nodes[node] = entry;
        }
    QJsonArray scenes = gltf->value("scenes").toArray();
    QJsonObject scene = scenes[0].toObject();
    scene.insert("nodes", roots);
    scenes[0] = scene;
    gltf->insert("scenes", scenes);

    if (!animation.isEmpty()) {
        // Without those that say nothing now.
        QJsonArray keptChannels, keptSamplers;
        for (const QJsonValue &value : std::as_const(channels)) {
            QJsonObject channel = value.toObject();
            const QJsonObject target = channel.value("target").toObject();
            const int node = target.value("node").toInt();
            const bool ofSize = target.value("path").toString() == "scale";
            if ((ofSize && dropped[node]) || (still[node] && (!ofSize || keepsSize(document, keys[node].scale, vectorOf(document.nodes[node].toObject().value("scale"), {1, 1, 1})))))
                continue;
            keptSamplers << samplers[channel.value("sampler").toInt()];
            channel.insert("sampler", int(keptSamplers.size() - 1));
            keptChannels << channel;
        }
        animation.insert("channels", keptChannels);
        animation.insert("samplers", keptSamplers);
        document.animations[document.animations.size() - 1] = animation;
    }
    document.write();
    return rehung;
}

void evenOutBumps(QJsonObject *gltf, QByteArray *bin, const QVector<SceneObject> &objects, const QVector<int> &nodeIndex) {
    std::optional<Document> document;
    std::optional<Uses> uses;
    QHash<QString, int> made;
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        const int node = nodeIndex.isEmpty() ? row : nodeIndex[row];
        const QVector3D size(std::abs(object.scale.x()), std::abs(object.scale.y()), std::abs(object.scale.z()));
        const float least = std::min({size.x(), size.y(), size.z()}), most = std::max({size.x(), size.y(), size.z()});
        if (node < 0 || !object.hasMesh() || !(least > 0) || most < 1.001f * least || object.hasSkin() || !object.mesh.shapes.isEmpty())
            continue;
        bool bumps = false;
        forEachTexture(object, [&](const SceneTexture &texture) { bumps = bumps || (!texture.normal.isEmpty() && !sceneimage::isBuiltin(texture.normal) && !liesOnce(texture.fit)); });
        if (!bumps || !ownTextureCoordinates(evaluatedMesh(object)))
            continue;
        if (!document)
            document.emplace(gltf, bin), uses.emplace(*document);
        const auto grows = [&](const QJsonValue &channel) {
            const QJsonObject target = channel.toObject().value("target").toObject();
            return target.value("node").toInt(-1) == node && target.value("path").toString() == "scale";
        };
        bool still = true;
        for (const QJsonValue &animation : std::as_const(document->animations)) {
            const QJsonArray channels = animation.toObject().value("channels").toArray();
            still = still && std::none_of(channels.cbegin(), channels.cend(), grows);
        }
        if (still)
            bakeScale(&*document, node, &made, *uses);
    }
    if (document)
        document->write();
}

void nameMaterials(QJsonObject *gltf) {
    const QJsonArray nodes = gltf->value("nodes").toArray(), meshes = gltf->value("meshes").toArray();
    QJsonArray materials = gltf->value("materials").toArray();
    QVector<QStringList> wearers(materials.size());
    for (const QJsonValue &value : nodes) {
        const QJsonObject node = value.toObject();
        if (!node.contains("mesh"))
            continue;
        for (const QJsonValue &primitive : meshes[node.value("mesh").toInt()].toObject().value("primitives").toArray())
            if (const int material = primitive.toObject().value("material").toInt(-1); material >= 0 && material < wearers.size())
                wearers[material] << node.value("name").toString();
    }
    static const QRegularExpression numbered("[\\s_.-]*\\d+$");
    QSet<QString> taken;
    for (qsizetype i = 0; i < materials.size(); ++i) {
        if (wearers[i].isEmpty())
            continue;
        // One of an object's parts has a name already.
        const QString part = gltfPart(materials[i].toObject());
        QString name = part.isEmpty() ? wearers[i].first() : part;
        if (part.isEmpty() && wearers[i].size() > 1) {
            // What all of them begin with, if that says anything.
            QString plain = QString(name).remove(numbered);
            const bool alike = !plain.isEmpty() && std::all_of(wearers[i].cbegin(), wearers[i].cend(), [&](const QString &other) {
                return QString(other).remove(numbered) == plain;
            });
            if (alike)
                name = plain;
        }
        if (name.trimmed().isEmpty())
            continue;
        QString own = name;
        for (int n = 2; taken.contains(own); ++n)
            own = QString("%1 %2").arg(name).arg(n);
        taken.insert(own);
        QJsonObject material = materials[i].toObject();
        material.insert("name", own);
        materials[i] = material;
    }
    if (!materials.isEmpty())
        gltf->insert("materials", materials);
}
