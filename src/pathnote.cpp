#include <QStringList>

#include "pathtrace.h"

namespace PathTrace {

QString leftOutUntraced(const QVector<SceneObject> &shown) {
    constexpr int most = 3;
    QStringList names;
    int more = 0;
    for (const SceneObject &object : shown) {
        const MaterialLayers &layers = object.material.layers;
        if (!object.visible || !object.hasMesh() || (layers.sheen <= 0 && layers.subsurface <= 0))
            continue;
        if (names.size() < most)
            names << object.name;
        else
            ++more;
    }
    if (names.isEmpty())
        return {};
    return QString("Materials: the sheen or subsurface of %1%2 shows only with --traced.")
        .arg(names.join(", "), more ? QString(" and %1 more").arg(more) : QString());
}

} // namespace PathTrace
