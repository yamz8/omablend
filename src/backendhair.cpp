#include "backend.h"

#include <algorithm>
#include <cmath>

// Hair from the window's side (see hair.h). An agent says the rest of it with
// the hair operation.

QVariantList Backend::hairsOf(const SceneObject &object) const {
    QVariantList list;
    for (int i = 0; i < int(object.hairs.size()); ++i) {
        const auto strands = hairStrands(object, i);
        list << QVariantMap{{"name", object.hairs[i].name},
                            {"strands", strands ? strands->count : 0},
                            {"length", strands ? strands->length : object.hairs[i].length}};
    }
    return list;
}

int Backend::addHair(int id) {
    int index = -1;
    editRigs({id}, [&](SceneObject &object) {
        if (!object.hasMesh() || object.hairs.size() >= maxHairs)
            return false;
        Hair hair;
        const auto taken = [&](const QString &name) {
            return std::any_of(object.hairs.cbegin(), object.hairs.cend(), [&](const Hair &one) { return one.name == name; });
        };
        for (int n = 2; taken(hair.name); ++n)
            hair.name = QStringLiteral("Hair %1").arg(n);
        index = int(object.hairs.size());
        object.hairs << hair;
        return true;
    });
    return index;
}

void Backend::removeHair(int id, int index) {
    editRigs({id}, [&](SceneObject &object) {
        if (index < 0 || index >= object.hairs.size())
            return false;
        object.hairs.remove(index);
        return true;
    });
}

void Backend::setHairNumber(int id, int index, const QString &field, double value) {
    if (!std::isfinite(value))
        return;
    editRigs({id}, [&](SceneObject &object) {
        if (index < 0 || index >= object.hairs.size())
            return false;
        Hair &hair = object.hairs[index];
        if (field == "strands")
            hair.strands = int(std::lround(std::clamp(value, 1.0, double(maxStrands)))), hair.density = 0;
        else if (field == "length")
            hair.length = float(std::clamp(value, 0.0, double(maxHairLength)));
        else
            return false;
        return true;
    });
}
