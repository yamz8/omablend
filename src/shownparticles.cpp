#include "shownparticles.h"

#include <QElapsedTimer>
#include <QTimer>

#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

#include "backend.h"
#include "glassorder.h"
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

// A number from 0 up to 1 for each, spread evenly over those born one after
// another: with those below a share left, as many are gone everywhere.
float turnOfChoice(quint32 id) { return float((id * 2654435769u) >> 8) * 0x1p-24f; }

// How those are chosen that are drawn of a cloud with more than can be, and
// what they do for the others. They are the same ones at every frame, and where
// there come to be more or fewer, the next to go shrinks away rather than be
// gone at once, which would flicker. Those that are on their way out come on
// top of the share that is asked for.
struct Thinning {
    float whole, fading;
    explicit Thinning(double share) : whole(float(share)), fading(float(share) / 20) {}
    // How large one is drawn, as a share of its size.
    float sizeOf(quint32 id) const { return std::clamp((whole + fading - turnOfChoice(id)) / fading, 0.0f, 1.0f); }
    // How much of what all would cover they do.
    float covers() const {
        const float last = std::max(0.0f, (whole + fading - 1) / fading); // The size of the last there is.
        return std::min(1.0f, whole) + fading / 3 * (1 - last * last * last);
    }
};

// How much of the light that meets a puff it takes, its edge and its middle
// together, by how opaque it is through the middle (see puffs.frag).
float takenBy(float opacity) {
    constexpr int rings = 24;
    float through = 0;
    for (int i = 0; i < rings; ++i) {
        const float inside = (float(i) + 0.5f) / rings;
        through += std::pow(1 - opacity, inside * std::sqrt(inside));
    }
    return 1 - through / rings;
}

// Where some puffs stand for all of them, each is denser, and, once it can't
// be, larger, so that as much is seen through the smoke as through the whole.
struct Denser {
    static constexpr int steps = 256;
    static constexpr float most = 0.99f;
    std::array<float, steps> taken;
    float covers;
    explicit Denser(float covered) : covers(covered) {
        for (int i = 0; i < steps; ++i)
            taken[size_t(i)] = takenBy(most * float(i) / (steps - 1));
    }
    void make(float *opacity, float *size) const {
        const float at = std::clamp(*opacity / most, 0.0f, 1.0f) * (steps - 1);
        const size_t i = std::min(size_t(at), size_t(steps - 2));
        const float wanted = (taken[i] + (taken[i + 1] - taken[i]) * (at - float(i))) / covers;
        if (wanted >= taken.back()) {
            *opacity = most, *size *= std::sqrt(wanted / taken.back());
            return;
        }
        const size_t next = size_t(std::upper_bound(taken.begin(), taken.end(), wanted) - taken.begin());
        *opacity = most * (float(next - 1) + (wanted - taken[next - 1]) / (taken[next] - taken[next - 1])) / (steps - 1);
    }
};
} // namespace

std::vector<qsizetype> ShownParticles::mostDrawn(const std::vector<ParticleCloud> &clouds, const QVector<SceneObject> &shown, bool window) {
    std::vector<qsizetype> most;
    qsizetype all = 0;
    for (const ParticleCloud &cloud : clouds)
        all += qsizetype(cloud.grains().size());
    for (const ParticleCloud &cloud : clouds) {
        const auto many = qsizetype(cloud.grains().size());
        // In a render each has its part of what the whole scene may have.
        qsizetype here = window || all <= maxDrawnParticles ? many : qsizetype(double(many) * maxDrawnParticles / double(all));
        here = std::min(many, window ? qsizetype(maxShownParticles) : std::max<qsizetype>(here, maxShownParticles));
        if (cloud.copied >= 0)
            here = std::min(here, (window ? mostTriangles : mostTrianglesDrawn) / std::max<qsizetype>(1, trianglesOf(shown[cloud.copied])));
        most.push_back(std::max<qsizetype>(here, 1));
    }
    return most;
}

QString ShownParticles::notAllDrawn(const Backend &backend, qint64 *leftOut) {
    if (leftOut)
        *leftOut = 0;
    std::vector<ParticleCloud> clouds;
    if (hasParticles(backend.storedObjects()))
        particleClouds(backend.storedObjects(), backend.objects(), backend.timing(), backend.currentFrame(), &clouds);
    const std::vector<qsizetype> most = mostDrawn(clouds, backend.objects(), false);
    QStringList fewer;
    for (size_t i = 0; i < clouds.size(); ++i)
        if (const qsizetype all = qsizetype(clouds[i].grains().size()); all > most[i]) {
            fewer << QString("about %1 of the %2 of \"%3\"").arg(most[i]).arg(all).arg(backend.objects()[clouds[i].row].name);
            if (leftOut)
                *leftOut += all - most[i];
        }
    return fewer.isEmpty() ? QString() : "Particles: only " + fewer.join(" and ") + " are drawn here. --traced has them all.";
}

void GrainGroup::show(const ParticleCloud &cloud, const QVariantMap &object, qsizetype most, double ahead) {
    const bool same = ahead == m_ahead && most == m_most && cloud.state == m_cloud.state && cloud.time == m_cloud.time && cloud.ahead == m_cloud.ahead && cloud.seed == m_cloud.seed
        && cloud.look == m_cloud.look && cloud.middle == m_cloud.middle && cloud.scale == m_cloud.scale;
    if (same && object == m_object)
        return;
    const std::vector<particlesim::Grain> &grains = cloud.grains();
    const bool copies = cloud.look.look == Particles::Look::Copies, streaks = cloud.look.look == Particles::Look::Streak, puffs = cloud.look.look == Particles::Look::Puff;
    const bool all = qsizetype(grains.size()) <= most;
    const Thinning thinning(all ? 1 : double(most) / double(grains.size()));
    const std::optional<Denser> denser = puffs && !all ? std::optional<Denser>(thinning.covers()) : std::nullopt;
    // Small things are larger, to cover as much as all of them did. A copy is
    // something one knows the size of, so it makes up for half of that only.
    const float larger = all || puffs ? 1 : std::pow(thinning.covers(), copies ? -0.25f : -0.5f);
    // Written where they will lie, each run's behind those of the one before.
    struct Run {
        qsizetype first = 0, count = 0;
        double glow = 0;
    };
    std::vector<Run> runs{size_t(mostRuns())};
    if (!all)
        inRuns(qsizetype(grains.size()), 2000, [&](qsizetype begin, qsizetype end, int run) {
            for (qsizetype i = begin; i < end; ++i)
                runs[size_t(run)].count += thinning.sizeOf(grains[size_t(i)].id) > 0;
        });
    qsizetype room = all ? qsizetype(grains.size()) : 0;
    for (Run &run : runs)
        run.first = std::exchange(room, room + run.count), run.count = 0;
    QByteArray table(room * qsizetype(sizeof(InstanceTable::Entry)), Qt::Uninitialized);
    auto *entries = reinterpret_cast<InstanceTable::Entry *>(table.data());
    inRuns(qsizetype(grains.size()), 2000, [&](qsizetype begin, qsizetype end, int number) {
        Run run;
        run.first = all ? begin : runs[size_t(number)].first;
        for (size_t i = size_t(begin); i < size_t(end); ++i) {
            const float drawn = all ? 1 : thinning.sizeOf(grains[i].id);
            if (!(drawn > 0))
                continue;
            GrainLook look = lookOf(cloud, grains[i]);
            if (!all) {
                look.size *= drawn * larger;
                if (denser)
                    denser->make(&look.opacity, &look.size);
            }
            if (!(look.size > 0))
                continue;
            InstanceTable::Entry &entry = entries[run.first + run.count++];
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
            run.glow += double(look.glow);
        }
        runs[size_t(number)] = run;
    });
    qsizetype count = 0;
    double glow = 0;
    for (const Run &run : runs) {
        if (run.first != count)
            std::copy(entries + run.first, entries + run.first + run.count, entries + count);
        count += run.count, glow += run.glow;
    }
    table.truncate(count * qsizetype(sizeof(InstanceTable::Entry)));
    m_shape = shapeOf(cloud.look.look);
    m_cloud = cloud;
    m_ahead = ahead;
    m_most = most;
    m_rough = count > 20000;
    m_glow = count ? float(glow / double(count)) : 0;
    // Smoke is seen through, so what is behind must be drawn first.
    m_table->setDepthSortingEnabled(m_shape == "puff" || cloud.look.transmission > 0);
    m_tint = Qt::white;
    if (copies && count > 0 && cloud.look.tints()) {
        double sum[3] = {};
        for (qsizetype i = 0; i < count; ++i)
            sum[0] += double(entries[i].color.x()), sum[1] += double(entries[i].color.y()), sum[2] += double(entries[i].color.z());
        const auto share = [&](double all) { return float(std::clamp(all / double(count), 0.0, 1.0)); };
        m_tint = QColor::fromRgbF(share(sum[0]), share(sum[1]), share(sum[2]));
    }
    m_softBox.clear();
    // Of a copy, what of the object is glass or soft; the others are a unit across,
    // and a streak goes on from there to a unit behind, round at both ends.
    const QVariantList clear = object.value("clear").toList();
    if (count > 0 && (copies ? clear.size() == 3 : m_table->depthSortingEnabled())) {
        constexpr float farthest = std::numeric_limits<float>::max();
        QVector3D low(farthest, farthest, farthest), high = -low;
        const QVector3D from = copies ? clear[0].value<QVector3D>() : QVector3D(), to = copies ? clear[1].value<QVector3D>() : QVector3D();
        const QVector3D middle = streaks ? QVector3D(0, 0, -0.5f) : (from + to) / 2, half = (to - from) / 2;
        for (qsizetype i = 0; i < count; ++i) {
            const InstanceTable::Entry &entry = entries[i];
            const QVector3D rows[3] = {entry.row0.toVector3D(), entry.row1.toVector3D(), entry.row2.toVector3D()};
            const QVector3D place(entry.row0.w(), entry.row1.w(), entry.row2.w());
            const float wide = streaks ? QVector3D(rows[0].x(), rows[1].x(), rows[2].x()).length() : 0;
            for (int k = 0; k < 3; ++k) {
                const QVector3D &row = rows[k];
                // However one a unit across is turned it is no farther out than this.
                const float around = copies ? std::abs(row.x()) * half.x() + std::abs(row.y()) * half.y() + std::abs(row.z()) * half.z()
                    : streaks ? 0.5f * (std::abs(row.z()) + wide) : 0.5f * row.length();
                const float at = place[k] + QVector3D::dotProduct(row, middle);
                low[k] = std::min(low[k], at - around), high[k] = std::max(high[k], at + around);
            }
        }
        m_softBox = {low, high, copies && clear[2].toBool()};
    }
    m_table->put(table);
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
    const std::vector<qsizetype> most = backend ? mostDrawn(clouds, backend->objects(), m_patient) : std::vector<qsizetype>();
    QVector<GrainGroup *> groups, old = m_groups;
    for (const ParticleCloud &cloud : clouds) {
        const auto found = std::find_if(old.cbegin(), old.cend(), [&](const GrainGroup *group) { return group->isFor(cloud); });
        GrainGroup *group = found != old.cend() ? *found : new GrainGroup(this);
        if (found != old.cend())
            old.erase(found);
        QVariantMap object;
        if (cloud.copied >= 0) {
            const auto role = [&](int which) { return backend->data(backend->index(cloud.copied), which); };
            const SceneObject &from = backend->objects()[cloud.copied];
            object = {{"mesh", QVariant::fromValue(drawnMesh(from))}, {"shading", role(Backend::ShadingRole)}, {"kind", from.kind},
                      {"objectScale", from.scale}, {"parts", role(Backend::PartsRole)}, {"texture", role(Backend::TextureRole)},
                      {"color", from.color}, {"metallic", from.material.metallic}, {"roughness", from.material.roughness},
                      {"emission", from.material.emission}, {"transmission", from.material.transmission}, {"ior", from.material.ior},
                      {"clearcoat", from.material.layers.clearcoat}, {"clearcoatRoughness", from.material.layers.clearcoatRoughness}, {"vary", role(Backend::VaryRole)}};
            if (const ClearBox box = clearBox(from); box.any)
                object.insert("clear", QVariantList{box.low, box.high, box.glass});
        }
        group->show(cloud, object, most[size_t(&cloud - clouds.data())], backend->momentAhead());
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
