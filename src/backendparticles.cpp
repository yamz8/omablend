#include "backend.h"

#include <algorithm>
#include <cmath>

// Particles from the window's side (see particles.h). An agent says the rest
// of them with the particles operation.

QVariantList Backend::particlesOf(const SceneObject &object) const {
    QVariantList list;
    for (const Particles &set : object.particles)
        list << QVariantMap{{"name", set.name}, {"rate", set.rate}, {"count", set.count}, {"life", set.life}, {"speed", set.speed}, {"size", set.ownSize()}};
    return list;
}

int Backend::addParticles(int id) {
    int index = -1;
    editRigs({id}, [&](SceneObject &object) {
        if (!object.hasMesh() || object.particles.size() >= maxParticleSets)
            return false;
        Particles set;
        const auto taken = [&](const QString &name) {
            return std::any_of(object.particles.cbegin(), object.particles.cend(), [&](const Particles &one) { return one.name == name; });
        };
        for (int n = 2; taken(set.name); ++n)
            set.name = QStringLiteral("Particles %1").arg(n);
        index = int(object.particles.size());
        object.particles << set;
        return true;
    });
    return index;
}

void Backend::removeParticles(int id, int index) {
    editRigs({id}, [&](SceneObject &object) {
        if (index < 0 || index >= object.particles.size())
            return false;
        object.particles.remove(index);
        return true;
    });
}

void Backend::setParticleNumber(int id, int index, const QString &field, double value) {
    if (!std::isfinite(value) || !QStringList{"rate", "count", "life", "speed", "size"}.contains(field))
        return;
    editRigs({id}, [&](SceneObject &object) {
        if (index < 0 || index >= object.particles.size())
            return false;
        // The bounds are the file's and the operation's: past one of them it
        // stays as it was.
        QString why;
        Particles &set = object.particles[index];
        const Particles before = set;
        if (!particlesFromJson({{field, field == "count" ? double(std::llround(value)) : value}}, &set, &why)) {
            set = before;
            return false;
        }
        return set != before;
    });
}
