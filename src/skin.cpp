#include "skin.h"

#include <QHash>
#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "bones.h"
#include "boneweights.h"
#include "picking.h"

SkinWeights skinWeights(const PolyMesh &mesh, const QVector<SkinBone> &bones, int *loose) {
    const qsizetype points = mesh.vertices.size();
    QVector<const float *> values(bones.size(), nullptr);
    for (qsizetype b = 0; b < bones.size(); ++b)
        if (const Attribute *weights = attributeNamed(mesh, bones[b].weights);
            weights && weights->on == AttributeOn::Point && weights->type == AttributeType::Number && weights->values.size() == points)
            values[b] = weights->values.constData();
    QVector<QVector<Influence>> influences(points);
    int held = 0;
    for (qsizetype p = 0; p < points; ++p) {
        for (qsizetype b = 0; b < bones.size(); ++b)
            if (values[b] && values[b][p] > 0)
                influences[p] << Influence{int(b), values[b][p]};
        held += !influences[p].isEmpty();
    }
    if (loose)
        *loose = int(points) - held;
    return limited(influences);
}

void swapSides(PolyMesh *mesh, qsizetype first) {
    QVector<QPair<QString, QString>> pairs;
    for (const Attribute &attribute : std::as_const(mesh->attributes)) {
        if (!attribute.name.startsWith(weightPrefix) || attribute.on != AttributeOn::Point || attribute.type != AttributeType::Number)
            continue;
        const QString other = otherSide(attribute.name.mid(weightPrefix.size()));
        const QPair<QString, QString> pair(attribute.name, weightPrefix + other);
        if (!other.isEmpty() && !pairs.contains({pair.second, pair.first}))
            pairs << pair;
    }
    const auto placeOf = [&](const QString &name) {
        for (qsizetype i = 0; i < mesh->attributes.size(); ++i)
            if (std::as_const(*mesh).attributes[i].name == name)
                return i;
        return qsizetype(-1);
    };
    for (const auto &[one, other] : std::as_const(pairs)) {
        qsizetype b = placeOf(other);
        if (b < 0) {
            Attribute made;
            made.name = other;
            made.values = QVector<float>(mesh->vertices.size(), 0);
            mesh->attributes << made;
            b = mesh->attributes.size() - 1;
        }
        const qsizetype a = placeOf(one);
        if (std::as_const(*mesh).attributes[b].values.size() != std::as_const(*mesh).attributes[a].values.size())
            continue;
        float *mine = mesh->attributes[a].values.data(), *theirs = mesh->attributes[b].values.data();
        for (qsizetype p = first; p < mesh->vertices.size(); ++p)
            std::swap(mine[p], theirs[p]);
    }
}

bool setAutomaticWeights(SceneObject *object, const QVector<const SceneObject *> &bones, const QVector<SkinBone> &skin,
                         int *unreached, QString *error) {
    // What only smooths it tells the bones nothing new, and takes longer.
    QVector<Modifier> wider;
    for (const Modifier &modifier : std::as_const(object->modifiers)) {
        if (modifier.type == Modifier::Skin)
            break;
        if (modifier.enabled && (modifier.type == Modifier::Mirror || modifier.type == Modifier::Array))
            wider << modifier;
    }
    PolyMesh whole = applyModifiers(withoutAttributes(object->mesh), wider, object->scale);
    bool known = false;
    const QMatrix4x4 place = objectTransform(*object);
    place.inverted(&known);
    if (!known) {
        *error = QStringLiteral("it is scaled to nothing");
        return false;
    }
    // Measured in the scene: in the mesh's own space an object scaled long and
    // thin is as thick as it is long, and its bones would reach too far.
    for (QVector3D &point : whole.vertices)
        point = place.map(point);
    QVector<BoneSegment> segments;
    for (const SceneObject *bone : bones) {
        BoneSegment segment;
        segment.head = bone->position;
        segment.tail = boneTail(bone->position, bone->rotation, bone->scale, bone->length);
        segments << segment;
    }
    const WeightResult result = automaticWeights(whole, segments);
    if (!result.ok()) {
        *error = result.error;
        return false;
    }
    const qsizetype points = object->mesh.vertices.size();
    if (unreached)
        *unreached = int(std::count_if(result.unreached.cbegin(), result.unreached.cend(), [&](int p) { return p < points; }));
    QVector<QVector<float>> values(bones.size());
    for (qsizetype p = 0; p < points && p < result.weights.size(); ++p)
        for (int i = 0; i < mostInfluences; ++i) {
            const float weight = std::round(result.weights.weights[p][size_t(i)] * 1e4f) / 1e4f;
            if (!(weight > 0))
                continue;
            QVector<float> &of = values[result.weights.bones[p][size_t(i)]];
            if (of.isEmpty())
                of = QVector<float>(points, 0);
            of[p] = weight;
        }
    for (qsizetype b = 0; b < skin.size(); ++b) {
        object->mesh.attributes.removeIf([&](const Attribute &attribute) { return attribute.name == skin[b].weights; });
        if (values[b].isEmpty())
            continue;
        Attribute weights;
        weights.name = skin[b].weights;
        weights.values = values[b];
        object->mesh.attributes << weights;
    }
    // What is made anew from its parts, its curve or its words has other points then,
    // which know nothing of these.
    object->mesh.makePlain();
    return true;
}

namespace {
const Modifier *skinOf(const SceneObject &object) {
    if (object.hasMesh())
        for (const Modifier &modifier : object.modifiers)
            if (modifier.enabled && modifier.type == Modifier::Skin)
                return &modifier;
    return nullptr;
}

QHash<QString, int> rowsOfBones(const QVector<SceneObject> &objects) {
    QHash<QString, int> rows;
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].isBone())
            rows.insert(objects[row].key, row);
    return rows;
}

bool samePlace(const SceneObject &a, const SceneObject &b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
}
} // namespace

void settleSkins(const QVector<SceneObject> &rest, QVector<SceneObject> *shown) {
    QHash<QString, int> rows;
    // Read through this, so that only what is bent is written to.
    const QVector<SceneObject> &list = std::as_const(*shown);
    for (qsizetype row = 0; row < rest.size() && row < list.size(); ++row) {
        const Modifier *skin = skinOf(rest[row]);
        QVector<QMatrix4x4> posed;
        if (skin) {
            if (rows.isEmpty())
                rows = rowsOfBones(rest);
            bool known = false, bent = false;
            const QMatrix4x4 into = objectTransform(list[row]).inverted(&known), from = objectTransform(rest[row]);
            for (const SkinBone &one : skin->bones) {
                const int bone = rows.value(one.bone, -1);
                QMatrix4x4 way;
                // A mesh that moved without its bones is left behind by them.
                if (known && bone >= 0 && !(samePlace(rest[bone], list[bone]) && samePlace(rest[row], list[row]))) {
                    bool there = false;
                    const QMatrix4x4 back = objectTransform(rest[bone]).inverted(&there);
                    if (there)
                        way = into * objectTransform(list[bone]) * back * from;
                    // One that only goes along with the mesh doesn't bend it,
                    // but for what rounding makes of it.
                    if (qFuzzyCompare(way, QMatrix4x4()) || std::equal(way.constData(), way.constData() + 16, QMatrix4x4().constData(), [](float a, float b) {
                            return std::abs(a - b) < 2e-6f;
                        }))
                        way.setToIdentity();
                }
                bent |= !way.isIdentity();
                posed << way;
            }
            if (!bent)
                posed.clear();
        }
        if (list[row].posed != posed)
            (*shown)[row].posed = posed;
    }
}

QVector<bool> bentRows(const QVector<SceneObject> &objects, const QVector<bool> &animated) {
    QVector<bool> bent(objects.size(), false);
    QHash<QString, int> rows;
    const bool any = animated.contains(true);
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const Rig &rig = objects[row].rig;
        bent[row] = std::any_of(objects[row].tracks.cbegin(), objects[row].tracks.cend(), [](const Track &track) { return track.channel == Channel::Shape; })
            || std::any_of(rig.shapes.cbegin(), rig.shapes.cend(), [&](const RigShape &shape) { return any && !shape.text.isEmpty() && !shape.formula.isConstant(); });
        if (bent[row])
            continue;
        if (const Modifier *skin = skinOf(objects[row])) {
            if (rows.isEmpty())
                rows = rowsOfBones(objects);
            bent[row] = std::any_of(skin->bones.cbegin(), skin->bones.cend(), [&](const SkinBone &one) {
                const int bone = rows.value(one.bone, -1);
                return bone >= 0 && animated[bone];
            });
        }
    }
    return bent;
}
