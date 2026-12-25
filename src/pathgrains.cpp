#include "pathgrains.h"

#include <cstring>

#include "parallel.h"
#include "particlescene.h"
#include "pathscene.h"

namespace PathTrace {

bool Grains::operator==(const Grains &other) const {
    return shape == other.shape && moves == other.moves && transmission == other.transmission && middle == other.middle && scale == other.scale
        && tinted == other.tinted && all.size() == other.all.size() && std::memcmp(all.data(), other.all.data(), all.size() * sizeof(One)) == 0;
}

void addParticles(SceneCopy *copy, const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, const Timing &timing, double frame, double shutter) {
    if (!hasParticles(stored))
        return;
    std::vector<ParticleCloud> clouds;
    particleClouds(stored, shown, timing, frame, &clouds);
    const float open = float(std::max(0.0, shutter) / timing.fps);
    for (const ParticleCloud &cloud : clouds) {
        auto grains = std::make_shared<Grains>();
        switch (cloud.look.look) {
        case Particles::Look::Ball: grains->shape = Grains::Balls; break;
        case Particles::Look::Streak: grains->shape = Grains::Streaks; break;
        case Particles::Look::Flake: grains->shape = Grains::Flakes; break;
        case Particles::Look::Square: grains->shape = Grains::Squares; break;
        case Particles::Look::Puff: grains->shape = Grains::Puffs; break;
        case Particles::Look::Copies: grains->shape = Grains::Copies; break;
        }
        const bool turns = grains->shape == Grains::Flakes || grains->shape == Grains::Squares || grains->shape == Grains::Copies;
        grains->moves = open > 0;
        grains->transmission = cloud.look.transmission;
        grains->middle = cloud.middle, grains->scale = cloud.scale, grains->tinted = cloud.look.tints();
        const std::vector<particlesim::Grain> &from = cloud.grains();
        std::vector<Grains::One> &all = grains->all;
        all.resize(from.size());
        inRuns(qsizetype(from.size()), 2000, [&](qsizetype begin, qsizetype end, int) {
            for (size_t i = size_t(begin); i < size_t(end); ++i) {
                const GrainLook look = lookOf(cloud, from[i]);
                Grains::One &one = all[i];
                one = {look.place, look.size, look.speed * open, 0, {0, 0, 0, 1}, {}, {look.rgb[0], look.rgb[1], look.rgb[2]}, look.glow, look.opacity};
                if (grains->shape == Grains::Streaks) {
                    one.length = streakOf(cloud, from[i], look);
                    const float speed = look.speed.length();
                    const QVector3D way = speed > 0 ? look.speed / speed : QVector3D(0, 1, 0);
                    one.turn[0] = way.x(), one.turn[1] = way.y(), one.turn[2] = way.z(), one.turn[3] = 0;
                }
                if (turns) {
                    const QQuaternion turn = turnOf(cloud, from[i]);
                    one.turn[0] = turn.x(), one.turn[1] = turn.y(), one.turn[2] = turn.z(), one.turn[3] = turn.scalar();
                    one.spin = spinOf(cloud, from[i]) * open;
                }
            }
        });
        // What has no size can't be seen, and what has no opacity either.
        all.erase(std::remove_if(all.begin(), all.end(), [&](const Grains::One &one) { return !(one.size > 0) || (grains->shape == Grains::Puffs && !(one.opacity > 0)); }), all.end());
        if (all.empty())
            continue;
        QVector<SceneCopy::Body> bodies;
        const SceneObject &object = shown[cloud.row];
        if (grains->shape == Grains::Copies) {
            bodies = SceneCopy::bodiesOf(shown[cloud.copied], cloud.copied);
        } else {
            SceneCopy::Body body;
            body.material.roughness = cloud.look.roughness, body.material.metallic = cloud.look.metallic;
            body.color = cloud.look.ownColor();
            body.partName = cloud.look.born == Particles::Born::Own ? cloud.look.name : object.particles[cloud.set].name + ' ' + bornName(cloud.look.born);
            if (!object.key.isEmpty())
                body.materialId = object.key + "/particles/" + body.partName;
            bodies << body;
        }
        // After what else there is of the object that gives them off.
        qsizetype at = 0;
        while (at < copy->bodies.size() && std::as_const(copy->bodies)[at].row <= cloud.row)
            ++at;
        for (SceneCopy::Body &body : bodies) {
            body.grains = grains;
            body.row = cloud.row;
            body.name = object.name, body.key = object.key;
            copy->bodies.insert(at++, body);
        }
    }
}

} // namespace PathTrace
