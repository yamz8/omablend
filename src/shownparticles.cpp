#include "shownparticles.h"

#include <QElapsedTimer>
#include <QTimer>

#include <cmath>
#include <limits>

#include "backend.h"
#include "parallel.h"

namespace {
constexpr float pi = 3.14159265358979f;

// Where a corner is and which way it faces, or, of a puff, which corner of its
// square it is.
struct Corner {
    float x, y, z, nx, ny, nz;
};
} // namespace

void GrainGeometry::setShape(const QString &shape) {
    if (shape == m_shape)
        return;
    m_shape = shape;
    rebuild();
    emit shapeChanged();
}

void GrainGeometry::setRough(bool rough) {
    if (rough == m_rough)
        return;
    m_rough = rough;
    rebuild();
    emit shapeChanged();
}

void GrainGeometry::rebuild() {
    std::vector<Corner> corners;
    std::vector<quint32> index;
    if (m_shape == "ball" || m_shape == "streak") {
        // A streak is a ball drawn out: its half ahead begins at 0 along +Z and
        // the other a unit behind, and each is as thick as it is wide in the
        // vertex shader's hands (particles.vert), which knows its length.
        const int around = m_rough ? 6 : 14, up = m_rough ? 4 : 8;
        const bool drawn = m_shape == "streak";
        for (int i = 0; i <= up; ++i)
            for (int k = 0; k <= around; ++k) {
                const float a = pi * float(i) / float(up), b = 2 * pi * float(k) / float(around);
                const float x = std::sin(a) * std::cos(b), y = std::sin(a) * std::sin(b), z = std::cos(a);
                corners.push_back({x / 2, y / 2, drawn ? (2 * i > up ? -1.0f : 0.0f) : z / 2, x, y, z});
            }
        if (drawn) {
            // The middle ring twice, for the part between the two halves.
            for (int k = 0; k <= around; ++k) {
                const float b = 2 * pi * float(k) / float(around);
                corners.push_back({std::cos(b) / 2, std::sin(b) / 2, -1, std::cos(b), std::sin(b), 0});
            }
        }
        const quint32 row = quint32(around) + 1, behind = quint32(up + 1) * row;
        for (int i = 0; i < up; ++i)
            for (int k = 0; k < around; ++k) {
                const quint32 a = quint32(i) * row + quint32(k), b = a + row;
                // The first row behind the middle hangs on the second ring.
                const quint32 from = drawn && 2 * i == up ? behind + quint32(k) : a;
                index.insert(index.end(), {from, b, from + 1, from + 1, b, b + 1});
            }
        if (drawn) {
            const quint32 middle = quint32(up / 2) * row;
            for (quint32 k = 0; k < quint32(around); ++k)
                index.insert(index.end(), {middle + k, behind + k, middle + k + 1, middle + k + 1, behind + k, behind + k + 1});
        }
    } else if (m_shape == "puff") {
        for (const auto &[x, y] : {std::pair(-1.0f, -1.0f), {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}})
            corners.push_back({x / 2, y / 2, 0, 0, 0, 1});
        index = {0, 1, 2, 0, 2, 3};
    } else if (!m_shape.isEmpty()) {
        const int sides = m_shape == "square" ? 4 : 6;
        for (int i = 0; i < sides; ++i) {
            const float a = sides == 4 ? (float(i) + 0.5f) * pi / 2 : float(i) * pi / 3, r = sides == 4 ? std::sqrt(0.5f) : 0.5f;
            corners.push_back({r * std::cos(a), 0, r * std::sin(a), 0, 1, 0});
        }
        for (quint32 i = 2; i < quint32(sides); ++i)
            index.insert(index.end(), {0, i, i - 1});
    }
    clear();
    setStride(sizeof(Corner));
    setVertexData(QByteArray(reinterpret_cast<const char *>(corners.data()), qsizetype(corners.size() * sizeof(Corner))));
    setIndexData(QByteArray(reinterpret_cast<const char *>(index.data()), qsizetype(index.size() * sizeof(quint32))));
    setPrimitiveType(PrimitiveType::Triangles);
    addAttribute(Attribute::PositionSemantic, 0, Attribute::F32Type);
    addAttribute(Attribute::NormalSemantic, 3 * sizeof(float), Attribute::F32Type);
    addAttribute(Attribute::IndexSemantic, 0, Attribute::U32Type);
    setBounds({-1, -1, -1}, {1, 1, 1});
    update();
}

QString GrainGroup::shapeOf(Particles::Look look) {
    switch (look) {
    case Particles::Look::Ball: return "ball";
    case Particles::Look::Streak: return "streak";
    case Particles::Look::Flake: return "flake";
    case Particles::Look::Square: return "square";
    case Particles::Look::Puff: return "puff";
    case Particles::Look::Copies: return "copies";
    }
    return {};
}

namespace {
qsizetype trianglesOf(const SceneObject &object) {
    qsizetype triangles = 0;
    for (const auto &face : drawnMesh(object).faces)
        triangles += face.size() - 2;
    return triangles;
}

// How many of a cloud are drawn; triangles is of what they are copies of.
qsizetype mostDrawn(const ParticleCloud &cloud, qsizetype triangles) {
    if (cloud.look.look != Particles::Look::Copies)
        return maxShownParticles;
    return std::clamp<qsizetype>(ShownParticles::mostTriangles / std::max<qsizetype>(1, triangles), 1, maxShownParticles);
}
} // namespace

QString ShownParticles::notAllDrawn(const Backend &backend) {
    std::vector<ParticleCloud> clouds;
    if (hasParticles(backend.storedObjects()))
        particleClouds(backend.storedObjects(), backend.objects(), backend.timing(), backend.currentFrame(), &clouds);
    QStringList fewer;
    for (const ParticleCloud &cloud : clouds) {
        const qsizetype all = qsizetype(cloud.grains().size()), most = mostDrawn(cloud, cloud.copied < 0 ? 0 : trianglesOf(backend.objects()[cloud.copied]));
        if (all > most)
            fewer << QString("about %1 of the %2 of \"%3\"").arg(most).arg(all).arg(backend.objects()[cloud.row].name);
    }
    return fewer.isEmpty() ? QString() : "Particles: only " + fewer.join(" and ") + " are drawn here. --traced has them all.";
}

void GrainGroup::show(const ParticleCloud &cloud, const QVariantMap &object, qsizetype triangles, double ahead) {
    const bool same = ahead == m_ahead && cloud.state == m_cloud.state && cloud.time == m_cloud.time && cloud.ahead == m_cloud.ahead && cloud.seed == m_cloud.seed
        && cloud.look == m_cloud.look && cloud.middle == m_cloud.middle && cloud.scale == m_cloud.scale;
    if (same && object == m_object)
        return;
    const std::vector<particlesim::Grain> &grains = cloud.grains();
    const bool copies = cloud.look.look == Particles::Look::Copies, streaks = cloud.look.look == Particles::Look::Streak;
    // Where there are more than can be drawn it is the same ones at each frame.
    const qsizetype most = mostDrawn(cloud, triangles);
    // By its number, spread evenly: every one with a remainder below `kept`.
    const quint64 kept = qsizetype(grains.size()) <= most ? 1000 : quint64(1000.0 * double(most) / double(grains.size()));
    std::vector<InstanceTable::Entry> entries(grains.size());
    std::vector<char> seen(grains.size());
    inRuns(qsizetype(grains.size()), 2000, [&](qsizetype begin, qsizetype end, int) {
        for (size_t i = size_t(begin); i < size_t(end); ++i) {
            if (kept < 1000 && (quint64(grains[i].id) * 7919) % 1000 >= kept)
                continue;
            const GrainLook look = lookOf(cloud, grains[i]);
            if (!(look.size > 0))
                continue;
            seen[i] = 1;
            InstanceTable::Entry &entry = entries[i];
            entry.color = {look.rgb[0], look.rgb[1], look.rgb[2], 1};
            entry.instanceData = {look.glow, look.opacity, 0, 0};
            if (copies && !cloud.look.tints())
                entry.color = {1, 1, 1, 1};
            QVector3D place = look.place + look.speed * float(ahead), scale(look.size, look.size, look.size);
            QMatrix3x3 turn;
            if (streaks) {
                const float speed = look.speed.length();
                const QVector3D way = speed > 0 ? look.speed / speed : QVector3D(0, 1, 0);
                turn = QQuaternion::fromDirection(way, std::abs(way.y()) > 0.99f ? QVector3D(1, 0, 0) : QVector3D(0, 1, 0)).toRotationMatrix();
                scale.setZ(std::max(streakOf(cloud, grains[i], look), 1e-6f));
            } else if (cloud.look.look != Particles::Look::Ball && cloud.look.look != Particles::Look::Puff) {
                QQuaternion turned = turnOf(cloud, grains[i]);
                if (const QVector3D spin = ahead == 0 ? QVector3D() : spinOf(cloud, grains[i]) * float(ahead); !spin.isNull())
                    turned = QQuaternion::fromAxisAndAngle(spin.normalized(), qRadiansToDegrees(spin.length())) * turned;
                turn = turned.toRotationMatrix();
                if (copies) {
                    scale *= cloud.scale;
                    // Its middle where the particle is.
                    const QVector3D m = cloud.middle * scale;
                    place -= QVector3D(turn(0, 0) * m.x() + turn(0, 1) * m.y() + turn(0, 2) * m.z(), turn(1, 0) * m.x() + turn(1, 1) * m.y() + turn(1, 2) * m.z(),
                                       turn(2, 0) * m.x() + turn(2, 1) * m.y() + turn(2, 2) * m.z());
                }
            }
            entry.row0 = {turn(0, 0) * scale.x(), turn(0, 1) * scale.y(), turn(0, 2) * scale.z(), place.x()};
            entry.row1 = {turn(1, 0) * scale.x(), turn(1, 1) * scale.y(), turn(1, 2) * scale.z(), place.y()};
            entry.row2 = {turn(2, 0) * scale.x(), turn(2, 1) * scale.y(), turn(2, 2) * scale.z(), place.z()};
        }
    });
    size_t count = 0;
    float glow = 0;
    for (size_t i = 0; i < entries.size(); ++i)
        if (seen[i]) {
            glow += entries[i].instanceData.x();
            entries[count++] = entries[i];
        }
    entries.resize(count);
    m_shape = shapeOf(cloud.look.look);
    m_cloud = cloud;
    m_ahead = ahead;
    m_rough = count > 20000;
    m_glow = count ? glow / float(count) : 0;
    // Smoke is seen through, so what is behind must be drawn first.
    m_table->setDepthSortingEnabled(m_shape == "puff" || cloud.look.transmission > 0);
    m_softBox.clear();
    if (!entries.empty() && !copies && m_table->depthSortingEnabled()) {
        constexpr float most = std::numeric_limits<float>::max();
        QVector3D low(most, most, most), high = -low;
        for (const InstanceTable::Entry &entry : entries) {
            // Each is a unit across, and however it is turned no farther out than this.
            const QVector3D around = 0.5f * QVector3D(entry.row0.toVector3D().length(), entry.row1.toVector3D().length(), entry.row2.toVector3D().length());
            const QVector3D at(entry.row0.w(), entry.row1.w(), entry.row2.w());
            for (int k = 0; k < 3; ++k)
                low[k] = std::min(low[k], at[k] - around[k]), high[k] = std::max(high[k], at[k] + around[k]);
        }
        m_softBox = {low, high};
    }
    m_table->put(entries);
    emit lookChanged();
    if (object != m_object) {
        m_object = object;
        emit objectChanged();
    }
}

void ShownParticles::setScene(QAbstractItemModel *scene) {
    if (scene == m_scene)
        return;
    if (m_scene)
        m_scene->disconnect(this);
    m_scene = scene;
    if (auto *backend = qobject_cast<Backend *>(scene)) {
        const auto lookAgain = [this] { polish(); };
        connect(backend, &Backend::sceneTouched, this, lookAgain);
        connect(backend, &Backend::currentFrameChanged, this, lookAgain);
        connect(backend, &Backend::timingChanged, this, lookAgain);
        connect(backend, &Backend::momentChanged, this, lookAgain);
        connect(backend, &QAbstractItemModel::modelReset, this, lookAgain);
        connect(backend, &QAbstractItemModel::dataChanged, this, lookAgain);
    }
    polish();
    emit sceneChanged();
}

void ShownParticles::updatePolish() {
    const auto *backend = qobject_cast<Backend *>(m_scene.data());
    std::vector<ParticleCloud> clouds;
    if (backend && backend->inMoment()) {
        clouds = m_clouds;
    } else if (backend && hasParticles(backend->storedObjects())) {
        QElapsedTimer since;
        since.start();
        const auto enough = [&] { return m_patient && since.elapsed() > slice; };
        // Where they take longer than the frames do, they are shown behind the
        // rest for as long as it plays, rather than not at all.
        int frame = backend->currentFrame();
        if (m_patient && backend->playing() && frame > m_shownFrame + 3)
            frame = m_shownFrame + 3;
        const bool ready = particleClouds(backend->storedObjects(), backend->objects(), backend->timing(), frame, &clouds, enough);
        if (ready)
            m_shownFrame = frame;
        if (ready && frame != backend->currentFrame())
            QTimer::singleShot(0, this, [this] { polish(); });
        if (m_working == ready) {
            m_working = !ready;
            emit workingChanged();
        }
        if (!ready) {
            // Once more when what else there is to do has been done.
            QTimer::singleShot(0, this, [this] { polish(); });
            return;
        }
    } else if (m_working) {
        m_working = false;
        emit workingChanged();
    }
    m_clouds = clouds;
    QVector<GrainGroup *> groups, old = m_groups;
    for (const ParticleCloud &cloud : clouds) {
        const auto found = std::find_if(old.cbegin(), old.cend(), [&](const GrainGroup *group) { return group->isFor(cloud); });
        GrainGroup *group = found != old.cend() ? *found : new GrainGroup(this);
        if (found != old.cend())
            old.erase(found);
        QVariantMap object;
        qsizetype triangles = 0;
        if (cloud.copied >= 0) {
            const auto role = [&](int which) { return backend->data(backend->index(cloud.copied), which); };
            const SceneObject &from = backend->objects()[cloud.copied];
            object = {{"mesh", QVariant::fromValue(drawnMesh(from))}, {"shading", role(Backend::ShadingRole)}, {"kind", from.kind},
                      {"objectScale", from.scale}, {"parts", role(Backend::PartsRole)}, {"texture", role(Backend::TextureRole)},
                      {"color", from.color}, {"metallic", from.material.metallic}, {"roughness", from.material.roughness},
                      {"emission", from.material.emission}, {"transmission", from.material.transmission}, {"ior", from.material.ior},
                      {"clearcoat", from.material.layers.clearcoat}, {"clearcoatRoughness", from.material.layers.clearcoatRoughness}, {"vary", role(Backend::VaryRole)}};
            triangles = trianglesOf(from);
        }
        group->show(cloud, object, triangles, backend->momentAhead());
        groups << group;
    }
    if (groups == m_groups)
        return;
    m_groups = groups;
    emit groupsChanged();
    for (GrainGroup *group : std::as_const(old))
        group->deleteLater();
}

void ShownParticles::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange && data.window)
        polish();
    QQuickItem::itemChange(change, data);
}
