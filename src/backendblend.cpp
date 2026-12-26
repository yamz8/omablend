#include <QJsonArray>
#include <QJsonObject>

#include "backend.h"
#include "blend.h"
#include "meshes.h"

// Backend's blends: parts that flow into one another (see blend.h), and what
// the window changes of them.

bool Backend::setBlend(int id, const PolyMesh &mesh) { return mesh.blend && setMadeMesh(id, mesh); }

QVariantMap Backend::blend() const {
    const int row = rowOf(m_selectedId);
    if (row < 0 || !m_objects[row].mesh.blend)
        return {};
    const Blend &blend = *m_objects[row].mesh.blend;
    const QStringList hidden = hiddenParts(blend);
    QVariantList parts;
    for (const BlendPart &part : blend.parts)
        parts << QVariantMap{{"name", part.name}, {"soft", part.soft >= 0 ? part.soft : blend.soft}, {"cut", part.cut}, {"hidden", hidden.contains(part.name)}};
    return {{"soft", blend.soft}, {"detail", blend.detail}, {"parts", parts}};
}

bool Backend::setBlendValue(int id, const QString &part, const QString &field, double value) {
    const int row = rowOf(id);
    if (row < 0 || !std::as_const(m_objects)[row].mesh.blend)
        return false;
    Blend blend = *std::as_const(m_objects)[row].mesh.blend;
    if (!(value >= (field == "detail" ? Blend::least : 0) && value <= Blend::most))
        return false;
    if (!part.isEmpty()) {
        const int place = blend.part(part);
        if (place < 0 || field != "soft")
            return false;
        blend.parts[place].soft = value;
    } else if (field == "soft") {
        blend.soft = value;
    } else if (field == "detail") {
        blend.detail = value;
    } else {
        return false;
    }
    return setBlend(id, blendMesh(blend));
}

bool Backend::blendToMesh(int id) {
    const int row = rowOf(id);
    return row >= 0 && std::as_const(m_objects)[row].mesh.blend && forgetSource(row);
}
