#pragma once

#include <QQuaternion>
#include <QVector3D>
#include <algorithm>
#include <cmath>

#include "attributes.h"
#include "backend.h"

// Between an object and the Sculptor that works on it, for the sculpt operation
// and the window's brushes alike.

// The object's mesh at the size it is shown and lying as it does in its own
// space, so that only a turn and a move are between it and the scene.
class Shown {
public:
    explicit Shown(const SceneObject &object)
        : m_scale(object.scale), m_turn(QQuaternion::fromEulerAngles(object.rotation)), m_position(object.position) {}
    bool flat() const { return std::min({std::abs(m_scale.x()), std::abs(m_scale.y()), std::abs(m_scale.z())}) < 1e-6f; }
    bool inward() const { return m_scale.x() * m_scale.y() * m_scale.z() < 0; }
    PolyMesh sized(PolyMesh mesh) const {
        if (m_scale != QVector3D(1, 1, 1))
            for (QVector3D &vertex : mesh.vertices)
                vertex *= m_scale;
        return mesh;
    }
    // A point left where it was goes back exactly, not nearly.
    void putBack(PolyMesh *mesh, const PolyMesh &before, const PolyMesh &sculpted) const {
        QVector3D *to = mesh->vertices.data();
        const QVector3D *was = before.vertices.constData(), *now = sculpted.vertices.constData();
        for (qsizetype i = 0; i < mesh->vertices.size(); ++i)
            if (now[i] != was[i])
                to[i] = now[i] / m_scale;
    }
    QVector3D pointIn(const QVector3D &scene) const { return wayIn(scene - m_position); }
    QVector3D wayIn(const QVector3D &scene) const { return m_turn.conjugated().rotatedVector(scene); }
    QVector3D pointOut(const QVector3D &own) const { return wayOut(own) + m_position; }
    QVector3D wayOut(const QVector3D &own) const { return m_turn.rotatedVector(own); }

private:
    QVector3D m_scale;
    QQuaternion m_turn;
    QVector3D m_position;
};

// Held in the mesh so that a later stroke, by hand or not, finds it. No formula can
// say the name and the attribute operation refuses it, so nobody's own is taken for it.
inline const QString maskAttribute = QStringLiteral("sculpt mask");

inline QVector<float> maskOf(const PolyMesh &mesh) {
    const Attribute *mask = attributeNamed(mesh, maskAttribute);
    return mask && mask->on == AttributeOn::Point && mask->type == AttributeType::Number ? mask->values : QVector<float>();
}

// One that holds nothing is no mask.
inline void putMask(PolyMesh *mesh, const QVector<float> &mask) {
    mesh->attributes.removeIf([](const Attribute &attribute) { return attribute.name == maskAttribute; });
    if (std::any_of(mask.cbegin(), mask.cend(), [](float held) { return held > 0; }))
        mesh->attributes << Attribute{maskAttribute, AttributeOn::Point, AttributeType::Number, mask};
}
