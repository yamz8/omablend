// Particles: that they go as physics has it, that a frame is the same however
// it is come to, that nothing goes through what it hits, that only their
// settings are in the file, and that both renderers draw them where they are.

#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include <array>
#include <cmath>
#include <cstring>
#include <map>

#include "backend.h"
#include "describe.h"
#include "gpu.h"
#include "leftout.h"
#include "modifiers.h"
#include "particles.h"
#include "particlescene.h"
#include "pathscene.h"
#include "pathtrace.h"
#include "particlesim.h"
#include "picking.h"
#include "scenediff.h"
#include "scenemerge.h"
#include "sceneops.h"
#include "shownparticles.h"
#include "shownscene.h"

using particlesim::Grain;
using particlesim::Setup;
using particlesim::Sim;
using particlesim::Stance;
using particlesim::Stances;
using particlesim::State;
using particlesim::Thing;
using particlesim::Vec;

namespace {
QJsonArray ops(const QString &text) {
    QByteArray json = text.toUtf8();
    json.replace('\'', '"');
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isArray())
        qFatal("Bad test JSON: %s", json.constData());
    return document.array();
}
bool apply(Backend &backend, const QString &text, QString *error = nullptr, QJsonArray *told = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const bool ok = applyOps(backend, ops(text), &results, &why, &failedAt);
    if (error)
        *error = why;
    else if (!ok)
        qWarning() << why;
    if (told)
        *told = results;
    return ok;
}
int rowOf(const Backend &backend, const QString &name) {
    for (int row = 0; row < backend.storedObjects().size(); ++row)
        if (backend.storedObjects()[row].name == name)
            return row;
    qFatal("No object %s", qPrintable(name));
}
const SceneObject &named(const Backend &backend, const QString &name) { return backend.objects()[rowOf(backend, name)]; }
std::vector<ParticleCloud> cloudsAt(const Backend &backend, double frame) {
    std::vector<ParticleCloud> clouds;
    if (!particleClouds(backend.storedObjects(), backend.shownAt(frame), backend.timing(), frame, &clouds))
        qFatal("No clouds");
    return clouds;
}
bool same(const State &a, const State &b) {
    if (a.born != b.born || a.hit != b.hit)
        return false;
    for (int kind = 0; kind < particlesim::kinds; ++kind) {
        if (a.grains[kind].size() != b.grains[kind].size())
            return false;
        for (size_t i = 0; i < a.grains[kind].size(); ++i) {
            const Grain &one = a.grains[kind][i], &other = b.grains[kind][i];
            if (std::memcmp(one.place, other.place, sizeof one.place) || std::memcmp(one.speed, other.speed, sizeof one.speed) || one.id != other.id
                || one.born != other.born || one.life != other.life || one.hits != other.hits || one.turned != other.turned || one.on != other.on)
                return false;
        }
    }
    return true;
}
Thing square(double half) {
    Thing thing;
    thing.points = {{-half, 0, -half}, {half, 0, -half}, {half, 0, half}, {-half, 0, half}};
    thing.triangles = {{0, 2, 1}, {0, 3, 2}};
    return thing;
}
// One particle let go at a place, with a floor at 0 to hit.
Setup dropped(double height, double radius, double bounce) {
    Setup setup;
    setup.things = {square(1), square(100)};
    setup.emitFrom = particlesim::Emit::Point;
    setup.over = {1};
    setup.count = 1, setup.lasting = 0;
    setup.frameSeconds = 1.0 / 240;
    setup.at = [height](int) {
        auto stances = std::make_shared<Stances>(2);
        (*stances)[0].place.at = {0, height, 0};
        return stances;
    };
    particlesim::Way &way = setup.ways[particlesim::Own];
    way.used = true, way.life = 100, way.gravity = {0, -9.81, 0}, way.radius = radius, way.bounce = bounce;
    return setup;
}
// The light of a scene as the traced render has it, 64 by 48, all of its green.
struct Traced {
    std::vector<double> green;
    double at(int x, int y) const { return green[size_t(y * 64 + x)]; }
    double over(int left, int top, int right, int bottom) const {
        double sum = 0;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x)
                sum += at(x, y);
        return sum / ((right - left) * (bottom - top));
    }
};
Traced traced(const Backend &backend, double frame, const Environment &environment, int samples, double shutter = 0) {
    const QVector<SceneObject> shown = backend.shownAt(frame);
    PathTrace::SceneCopy copy = PathTrace::SceneCopy::of(shown, environment);
    PathTrace::addParticles(&copy, backend.storedObjects(), shown, backend.timing(), frame, shutter);
    PathTrace::Settings settings;
    settings.size = {64, 48};
    settings.samples = samples;
    settings.denoise = false;
    settings.passes = true;
    settings.background = Qt::black;
    const PathTrace::Result result = PathTrace::render(copy, PathTrace::Eye::of(shown[rowOf(backend, "Camera")], shown), settings, {});
    Traced light;
    for (int i = 0; i < 64 * 48; ++i)
        light.green.push_back(result.image.isNull() ? -1 : double(result.passes.light[i * 4 + 1]));
    return light;
}
const QString box = "{'op': 'add', 'kind': 'cube', 'name': 'Box'}";
const QString floorOp = "{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'position': [0, -2, 0], 'scale': [40, 1, 40]}";
const QString eye = "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 0, 4], 'rotation': [0, 0, 0], 'fov': 30}";
} // namespace

class ParticlesTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_folder;
    // The same light from every side, and none.
    Environment around(const QString &name, int level) {
        QImage image(32, 16, QImage::Format_RGB888);
        image.fill(QColor(level, level, level));
        Environment environment;
        environment.kind = "image";
        environment.image = m_folder.filePath(name + ".png");
        image.save(environment.image);
        return environment;
    }
    Environment evenLight() { return around("grey", 124); }
    Environment darkness() { return around("black", 0); }
    static double evenGreen() { return std::pow((124.0 / 255 + 0.055) / 1.055, 2.4); }
private slots:
    void cleanup() { forgetParticles(); }

    // Thrown in a vacuum, and through air that slows it: the curves of the books.
    void aThrowGoesAsItShould() {
        for (const double drag : {0.0, 2.0}) {
            Setup setup = dropped(0, 0, 0);
            setup.over.clear();
            setup.frameSeconds = 1.0 / 24;
            particlesim::Way &way = setup.ways[particlesim::Own];
            way.normal = false, way.direction = {3, 4, 0}, way.speed = 5, way.drag = drag, way.wind = {0, 0, drag > 0 ? 1.0 : 0.0};
            Sim sim(setup);
            QVERIFY(sim.direct());
            for (const int frame : {1, 7, 48}) {
                const double t = frame / 24.0;
                const Grain grain = sim.at(frame)->grains[0].at(0);
                Vec p{3 * t, 4 * t - 9.81 * t * t / 2, 0};
                if (drag > 0) {
                    const double left = (1 - std::exp(-drag * t)) / drag, last = -9.81 / drag;
                    p = {3 * left, last * t + (4 - last) * left, t - left};
                }
                const double off = length(Vec{double(grain.place[0]), double(grain.place[1]), double(grain.place[2])} - p);
                QVERIFY2(off < 1e-5 * std::max(1.0, length(p)), qPrintable(QString("drag %1 frame %2 off by %3").arg(drag).arg(frame).arg(off)));
            }
        }
    }

    // In the end as fast as gravity over drag, and with the wind; also step by
    // step, as with something to hit far below.
    void itFallsNoFasterThanDragLets() {
        Setup setup = dropped(0, 0.01, 0);
        setup.things[1].points = {{-1, -900, -1}, {1, -900, -1}, {1, -900, 1}, {-1, -900, 1}};
        setup.frameSeconds = 1.0 / 24;
        particlesim::Way &way = setup.ways[particlesim::Own];
        way.drag = 3, way.wind = {2, 0, 0};
        Sim sim(setup);
        QVERIFY(!sim.direct());
        const Grain grain = sim.at(240)->grains[0].at(0);
        QVERIFY2(std::abs(double(grain.speed[1]) + 9.81 / 3) < 1e-4, qPrintable(QString::number(double(grain.speed[1]))));
        QVERIFY(std::abs(double(grain.speed[0]) - 2) < 1e-4);
        const double left = (1 - std::exp(-30.0)) / 3;
        QVERIFY(std::abs(double(grain.place[1]) - (-9.81 / 3 * 10 + 9.81 / 3 * left)) < 1e-3);
    }

    // Each time as high as before times the bounce squared, and at last still.
    void itBouncesAsHighAsItShould() {
        const double radius = 0.05, bounce = 0.7;
        Sim sim(dropped(1 + radius, radius, bounce));
        QVector<double> tops;
        double before = 1, earlier = 0;
        for (int frame = 1; frame < 240 * 8; ++frame) {
            const double high = double(sim.at(frame)->grains[0].at(0).place[1]) - radius;
            if (before > high && before >= earlier && frame > 2)
                tops << before;
            earlier = before, before = high;
        }
        QVERIFY(tops.size() >= 5);
        for (int i = 0; i < 5; ++i) {
            const double wanted = std::pow(bounce, 2 * (i + 1));
            QVERIFY2(std::abs(tops[i] - wanted) < 0.01, qPrintable(QString("%1: %2, not %3").arg(i).arg(tops[i]).arg(wanted)));
        }
        QVERIFY2(std::abs(before) < 0.0015, qPrintable(QString::number(before)));
        QVERIFY(length(Vec{0, double(sim.at(240 * 8 - 1)->grains[0].at(0).speed[1]), 0}) < 1e-6);
    }

    // A slope holds what its friction is enough for, and lets the rest slide.
    void frictionHoldsOnASlope() {
        for (const auto &[friction, holds] : {std::pair(0.8, true), std::pair(0.2, false)}) {
            Setup setup = dropped(0.2, 0.02, 0);
            // 30 degrees, of which the tangent is 0.577.
            for (Vec &p : setup.things[1].points)
                p.y = -p.x * std::tan(M_PI / 6);
            setup.ways[particlesim::Own].friction = friction;
            Sim sim(setup);
            const Grain early = sim.at(240)->grains[0].at(0), late = sim.at(480)->grains[0].at(0);
            const double along = double(late.place[0] - early.place[0]) / std::cos(M_PI / 6);
            if (holds) {
                QVERIFY2(std::abs(along) < 1e-3, qPrintable(QString::number(along)));
            } else {
                // As the books have a block: g (sin - friction cos).
                const double pull = 9.81 * (0.5 - friction * std::cos(M_PI / 6)), wanted = double(early.speed[0]) / std::cos(M_PI / 6) + pull / 2;
                QVERIFY2(std::abs(along - wanted) < 0.03 * wanted, qPrintable(QString("%1, not %2").arg(along).arg(wanted)));
            }
        }
    }

    // Air that swirls comes from nowhere and goes nowhere, and is about as
    // fast as it is asked to be.
    void theAirNeitherGathersNorThins() {
        double sum = 0, worst = 0;
        for (std::uint32_t i = 0; i < 20000; ++i) {
            const Vec p{particlesim::chance(1, i, 1) * 90 - 45, particlesim::chance(1, i, 2) * 90 - 45, particlesim::chance(1, i, 3) * 90 - 45};
            const Vec v = particlesim::swirl(p);
            sum += dot(v, v);
            const double e = 1e-4;
            double spreads = 0;
            for (int a = 0; a < 3; ++a) {
                Vec off;
                off[a] = e;
                spreads += (particlesim::swirl(p + off)[a] - particlesim::swirl(p - off)[a]) / (2 * e);
            }
            worst = std::max(worst, std::abs(spreads));
        }
        QVERIFY2(worst < 1e-5, qPrintable(QString::number(worst)));
        const double fast = std::sqrt(sum / 20000);
        QVERIFY2(fast > 0.8 && fast < 1.25, qPrintable(QString::number(fast)));
    }

    // A wall flung through a cloud of them faster than any of them: all are
    // pushed ahead of it, thin as it is.
    void nothingGoesThroughAMovingWall() {
        for (const bool bends : {false, true}) {
            Setup setup;
            Thing wall;
            wall.points = {{0, -50, -50}, {0, 50, -50}, {0, 50, 50}, {0, -50, 50}};
            wall.triangles = {{0, 1, 2}, {0, 2, 3}};
            wall.goes = bends ? Thing::Bends : Thing::Moves;
            Thing cube;
            for (int i = 0; i < 8; ++i)
                cube.points.push_back({i & 1 ? 1.0 : -1.0, i & 2 ? 1.0 : -1.0, i & 4 ? 1.0 : -1.0});
            cube.triangles = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6}, {0, 1, 4}, {1, 5, 4}, {2, 6, 3}, {3, 6, 7}, {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};
            setup.things = {cube, wall};
            setup.emitFrom = particlesim::Emit::Volume;
            setup.over = {1};
            setup.moves = true;
            setup.count = 4000, setup.lasting = 0;
            particlesim::Way &way = setup.ways[particlesim::Own];
            way.used = true, way.life = 100, way.speed = 2, way.cone = M_PI, way.radius = 0.005, way.bounce = 0.5;
            const auto wallAt = [](int frame) { return -4 + 2.5 * frame; };
            setup.at = [=](int frame) {
                auto stances = std::make_shared<Stances>(2);
                (*stances)[1].place.at = {wallAt(frame), 0, 0};
                auto points = std::make_shared<std::vector<Vec>>(wall.points);
                for (Vec &p : *points)
                    p.x += wallAt(frame);
                (*stances)[1].points = points;
                return stances;
            };
            Sim sim(setup);
            for (int frame = 0; frame <= 12; ++frame) {
                const auto state = sim.at(frame);
                QCOMPARE(state->grains[0].size(), size_t(4000));
                for (const Grain &grain : state->grains[0])
                    QVERIFY2(double(grain.place[0]) > wallAt(frame) - 1e-3, qPrintable(QString("bends %1, frame %2: %3 is behind %4").arg(bends).arg(frame).arg(double(grain.place[0])).arg(wallAt(frame))));
            }
            QVERIFY(sim.at(12)->hit >= 4000);
        }
    }

    // Whatever order the frames are asked for in, and however little may be
    // kept, a frame is the same; and so on as many threads as there are as on one.
    void aFrameIsTheSameHoweverItIsComeTo() {
        const QString scene = "[" + box + ", " + floorOp + ", {'op': 'key', 'object': 'Box', 'channel': 'position', 'keys': [{'frame': 1, 'value': [-3, 0, 0]}, {'frame': 60, 'value': [3, 1, 0]}]},"
            "{'op': 'particles', 'object': 'Box', 'rate': 4000, 'life': 1.5, 'speed': 2, 'cone': 40, 'inherit': 0.5, 'turbulence': 1, 'over': ['Floor', 'Box'],"
            "'splash': {'count': 2, 'life': 0.3}, 'trail': {'rate': 10}, 'burst': {'count': 1}}]";
        Backend backend;
        QVERIFY(apply(backend, scene));
        std::map<int, std::shared_ptr<const State>> forward;
        for (int frame = 2; frame <= 60; ++frame)
            forward[frame] = cloudsAt(backend, frame).at(0).state;
        QVERIFY(forward[60]->alive() > 5000 && forward[60]->hit > 1000);
        for (const particlesim::Kind kind : {particlesim::Splash, particlesim::Burst, particlesim::Trail})
            QVERIFY(!forward[60]->grains[kind].empty());
        forgetParticles();
        for (const int frame : {60, 7, 33, 32, 34, 60, 2, 59})
            QVERIFY2(same(*cloudsAt(backend, frame).at(0).state, *forward[frame]), qPrintable(QString::number(frame)));
        // Another scene of the same things.
        Backend other;
        QVERIFY(apply(other, scene));
        forgetParticles();
        QVERIFY(same(*cloudsAt(other, 45).at(0).state, *forward[45]));
    }

    void littleMemoryOnlyTakesLonger() {
        Setup setup = dropped(1, 0.01, 0.5);
        setup.count = 0, setup.rate = 20000, setup.lasting = -1, setup.frameSeconds = 1.0 / 24;
        setup.emitFrom = particlesim::Emit::Surface;
        setup.ways[0].life = 1, setup.ways[0].speed = 1, setup.ways[0].cone = 1;
        Sim roomy(setup), tight(setup, 3 << 20);
        for (const int frame : {100, 50, 75, 99})
            QVERIFY(same(*roomy.at(frame), *tight.at(frame)));
        // The kept ones, and the one last asked for.
        QVERIFY2(tight.bytes() < (3 << 20) + 2 * tight.at(99)->bytes(), qPrintable(QString::number(tight.bytes())));
        QVERIFY(roomy.steps() < tight.steps());
        // Broken off again and again it comes to the same.
        Sim slow(setup);
        int turns = 0;
        std::shared_ptr<const State> state;
        while (!(state = slow.at(100, [] { return true; })))
            ++turns;
        QVERIFY(turns > 50);
        QVERIFY(same(*state, *roomy.at(100)));
    }

    // On a limb as a bone bends it: what sticks stays on the skin, and none
    // is ever inside.
    void theyHitWhatBends() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cylinder', 'name': 'Limb', 'scale': [0.4, 2, 0.4], 'position': [0, 1, 0]}, {'op': 'remesh', 'object': 'Limb', 'size': 0.1},"
                               "{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [0, 2, 0]}]},"
                               "{'op': 'skin', 'object': 'Limb', 'root': 'Upper'},"
                               "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 21, 'bones': {'Lower': [80, 0, 0]}},"
                               "{'op': 'add', 'kind': 'plane', 'name': 'Cloud', 'position': [0, 4, 0], 'scale': [3, 1, 3]},"
                               "{'op': 'particles', 'object': 'Cloud', 'rate': 5000, 'from': -20, 'speed': 4, 'direction': [0, -1, 0], 'life': 3, 'over': ['Limb'], 'onHit': 'stick', 'size': 0.02, 'sizeSpread': 0, 'showEmitter': false}]"));
        // A face with four corners is folded along the diagonal it had at first.
        const PolyMesh before = evaluatedMesh(backend.shownAt(-20)[rowOf(backend, "Limb")]);
        qint64 stuck = 0;
        for (int frame = 1; frame <= 21; frame += 4) {
            const std::vector<ParticleCloud> clouds = cloudsAt(backend, frame);
            const QVector<SceneObject> shown = backend.shownAt(frame);
            const SceneObject &limb = shown[rowOf(backend, "Limb")];
            const PolyMesh mesh = evaluatedMesh(limb);
            const QMatrix4x4 place = objectTransform(limb);
            for (const Grain &grain : clouds.at(0).grains()) {
                if (!grain.on)
                    continue;
                ++stuck;
                if (stuck % 5)
                    continue;
                // Off the one it is on by as much as it is large, wherever
                // that has gone; another may be nearer where the skin folds.
                const QVector3D p = QVector3D(grain.place[0], grain.place[1], grain.place[2]) - QVector3D(grain.up[0], grain.up[1], grain.up[2]) * 0.01f;
                float best = 1e9f;
                for (int f = 0; f < int(mesh.faces.size()); ++f)
                    for (const std::array<int, 3> &t : faceTriangles(before, f)) {
                        const QVector3D a = place.map(mesh.vertices[t[0]]), ab = place.map(mesh.vertices[t[1]]) - a, ac = place.map(mesh.vertices[t[2]]) - a, n = QVector3D::crossProduct(ab, ac);
                        const float area = n.lengthSquared();
                        const float v = QVector3D::dotProduct(QVector3D::crossProduct(p - a, ac), n) / area, w = QVector3D::dotProduct(QVector3D::crossProduct(ab, p - a), n) / area;
                        if (v > -1e-2f && w > -1e-2f && v + w < 1.01f)
                            best = std::min(best, std::abs(std::abs(QVector3D::dotProduct(p - a, n)) / std::sqrt(area)));
                    }
                QVERIFY2(best < 1e-3f, qPrintable(QString("frame %1: %2 off").arg(frame).arg(best)));
            }
        }
        QVERIFY2(stuck > 500, qPrintable(QString::number(stuck)));
    }

    void theyLeaveWhereTheyAreTold() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", {'op': 'paint', 'object': 'Box', 'material': 'Top', 'faces': 'top', 'color': '#00ff00'},"
                               "{'op': 'particles', 'object': 'Box', 'count': 500, 'part': 'Top', 'speed': 0, 'gravity': 0}]"));
        float top = 0;
        for (const QVector3D &vertex : named(backend, "Box").mesh.vertices)
            top = std::max(top, vertex.y());
        const std::vector<ParticleCloud> above = cloudsAt(backend, 1);
        for (const Grain &grain : above.at(0).grains())
            QVERIFY(std::abs(grain.place[1] - top) < 1e-5f);
        // From inside, evenly.
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'part': null, 'emitFrom': 'volume'}]"));
        const std::vector<ParticleCloud> inside = cloudsAt(backend, 1);
        QCOMPARE(inside.at(0).grains().size(), size_t(500));
        int left = 0;
        for (const Grain &grain : inside[0].grains()) {
            for (const float p : grain.place)
                QVERIFY(std::abs(p) < top);
            left += grain.place[0] < 0;
        }
        QVERIFY(left > 200 && left < 300);
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'emitFrom': 'point'}, {'op': 'set', 'object': 'Box', 'position': [1, 2, 3]}]"));
        QCOMPARE(QVector3D(cloudsAt(backend, 1).at(0).grains()[0].place[0], cloudsAt(backend, 1).at(0).grains()[0].place[1], cloudsAt(backend, 1).at(0).grains()[0].place[2]), QVector3D(1, 2, 3));
        // A part it hasn't is told of, and none come.
        QJsonArray told;
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'emitFrom': 'surface', 'part': 'Bottom'}]", nullptr, &told));
        QVERIFY2(QJsonDocument(told).toJson().contains("Bottom"), QJsonDocument(told).toJson().constData());
        QVERIFY(cloudsAt(backend, 1).empty());
    }

    // As many as the rate and the life say, from the first frame to the last.
    void asManyAreAliveAsShouldBe() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", {'op': 'particles', 'object': 'Box', 'rate': 1200, 'life': 1, 'lifeSpread': 0, 'from': 1, 'to': 49}]"));
        const auto alive = [&](int frame) { return particleReport(backend.storedObjects(), 0, 0, backend.timing(), frame).alive; };
        QCOMPARE(alive(0), 0);
        QVERIFY(std::abs(alive(13) - 600) <= 2);
        QVERIFY(std::abs(alive(49) - 1200) <= 2);
        QVERIFY(std::abs(alive(61) - 600) <= 2);
        QCOMPARE(alive(80), 0);
        QCOMPARE(particleReport(backend.storedObjects(), 0, 0, backend.timing(), 80).born, 2400);
        // Begun before the scene, the air is full at its first frame.
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'from': -30}]"));
        QVERIFY(std::abs(alive(1) - 1200) <= 2);
    }

    void nonsenseIsRefusedWithASentence() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", " + eye + "]"));
        for (const auto &[fields, says] : QVector<QPair<QString, QString>>{
                 {"'object': 'Box', 'rate': 10, 'count': 5", "give one"}, {"'object': 'Box', 'rate': 1000000, 'life': 10", "1000000 is the most"}, {"'object': 'Box', 'count': 2000000", "count"},
                 {"'object': 'Camera'", "mesh"}, {"'object': 'Box', 'remove': true", "no particles"}, {"'object': 'Box', 'look': 'blob'", "streak"}, {"'object': 'Box', 'from': 20, 'to': 10", "before"},
                 {"'object': 'Box', 'over': ['Camera']", "surface"}, {"'object': 'Box', 'copies': 'Leaf'", "Leaf"}, {"'object': 'Box', 'splash': {'rate': 5}", "count"},
                 {"'object': 'Box', 'splash': {'over': ['Box']}", "over"}, {"'object': 'Box', 'trail': {'fizz': 5}", "fizz"}, {"'object': 'Box', 'color': '#ffffff', 'colors': ['#ffffff']", "one of the three"},
                 {"'object': 'Box', 'fizz': 2", "fizz"}}) {
            QString error;
            QVERIFY2(!apply(backend, "[{'op': 'particles', " + fields + "}]", &error), qPrintable(fields));
            QVERIFY2(error.contains(says), qPrintable(fields + ": " + error));
            QVERIFY(named(backend, "Box").particles.isEmpty());
        }
    }

    // A number typed with too many noughts is answered at once, and as many as
    // may be asked for at each hit neither take forever nor fill the memory.
    void tooManyBornOfThemAreRefusedOrLeftOut() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Tap', 'position': [0, 1, 0], 'scale': 0.2},"
                               " {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': 10}]"));
        const auto refused = [&](const QString &fields) {
            QString error;
            return apply(backend, "[{'op': 'particles', 'object': 'Tap', " + fields + "}]", &error) ? QStringLiteral("taken") : error;
        };
        QVERIFY2(refused("'trail': {'rate': 1000000}").contains("at most 10000"), qPrintable(refused("'trail': {'rate': 1000000}")));
        QVERIFY(refused("'over': ['Floor'], 'splash': {'count': 1001}").contains("1 to 1000"));
        QVERIFY(refused("'burst': {'count': 1000000}").contains("1 to 1000"));
        const QString many = refused("'rate': 5000, 'life': 2, 'trail': {'rate': 1000, 'life': 1}");
        QVERIFY2(many.contains("trail: about 1000 behind each"), qPrintable(many));
        QVERIFY(backend.storedObjects()[rowOf(backend, "Tap")].particles.isEmpty());

        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Tap', 'rate': 20000, 'life': 2, 'direction': [0, -1, 0], 'speed': 3, 'over': ['Floor'],"
                               " 'onHit': 'die', 'splash': {'count': 1000, 'life': 2}}]"));
        const ParticleReport report = particleReport(backend.storedObjects(), rowOf(backend, "Tap"), 0, backend.timing(), 12);
        QVERIFY(report.crowded);
        QVERIFY(report.alive <= maxParticles && report.alive > maxParticles / 2);
    }

    void theyAreKeptUndoneCopiedAndTold() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", " + floorOp + ", {'op': 'add', 'kind': 'plane', 'name': 'Leaf'},"
                               "{'op': 'particles', 'object': 'Box', 'name': 'Leaves', 'copies': 'Leaf', 'over': ['Floor'], 'rate': 50, 'from': -10, 'to': 90, 'life': 3, 'lifeSpread': 0.5, 'speed': 2,"
                               "'speedSpread': 0.1, 'direction': [1, 1, 0], 'cone': 20, 'inherit': 0.5, 'gravity': 0.5, 'wind': [1, 0, 0.5], 'turbulence': 0.5, 'turbulenceSize': 2, 'drag': 3, 'onHit': 'stick',"
                               "'bounce': 0.1, 'friction': 0.9, 'size': 0.1, 'sizeSpread': 0, 'sizeOverLife': [0, 1, 0.5], 'colors': ['#112233', [1, 0, 0]], 'glow': 2, 'glowOverLife': [1, 0], 'spin': 2,"
                               "'roughness': 0.25, 'metallic': 1, 'seed': 9, 'showEmitter': false, 'burst': {'count': 3, 'copies': 'Box', 'speed': 3}, 'trail': {'rate': 5, 'look': 'puff', 'opacity': 0.5, 'opacityOverLife': [1, 0]}},"
                               "{'op': 'particles', 'object': 'Box', 'name': 'Dust', 'emitFrom': 'volume', 'colorOverLife': ['#ffffff', '#000000'], 'streak': 0.5, 'look': 'streak', 'ahead': true}]"));
        const QVector<Particles> sets = named(backend, "Box").particles;
        QCOMPARE(sets.size(), 2);
        QCOMPARE(sets[0].children.size(), 2);
        const QString path = m_folder.filePath("box.omablend");
        QVERIFY(backend.saveAs(path));
        Backend read;
        QVERIFY(read.open(path));
        QCOMPARE(named(read, "Box").particles, sets);
        // The settings alone are in it, not where any is.
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QVERIFY(file.size() < 12000);

        // Copied alone it hits the same floor; with the leaf, its copies are of
        // the leaf's copy.
        QVERIFY(apply(read, "[{'op': 'duplicate', 'object': 'Box', 'name': 'Lone'}, {'op': 'duplicate', 'objects': ['Box', 'Leaf']}]"));
        QVector<Particles> lone = sets;
        lone[0].children[0].copies = named(read, "Lone").key; // It was one of itself.
        QCOMPARE(named(read, "Lone").particles, lone);
        QCOMPARE(named(read, "Box 2").particles[0].copies, named(read, "Leaf 2").key);
        QCOMPARE(named(read, "Box 2").particles[0].children[0].copies, named(read, "Box 2").key);
        QCOMPARE(named(read, "Box 2").particles[0].over, sets[0].over);

        QVERIFY(apply(read, "[{'op': 'particles', 'object': 'Box', 'name': 'Leaves', 'life': 1, 'trail': null, 'colors': null}]"));
        QCOMPARE(named(read, "Box").particles[0].children.size(), 1);
        QVERIFY(named(read, "Box").particles[0].colors.isEmpty());
        read.undo();
        QCOMPARE(named(read, "Box").particles, sets);
        QVERIFY(apply(read, "[{'op': 'particles', 'object': 'Box', 'name': 'Dust', 'remove': true}, {'op': 'particles', 'object': 'Box', 'rename': 'Autumn'}]"));
        QCOMPARE(named(read, "Box").particles.size(), 1);
        QCOMPARE(named(read, "Box").particles[0].name, QString("Autumn"));
    }

    void theDiffAndTheDescriptionTellOfThem() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", " + floorOp + ", {'op': 'particles', 'object': 'Box', 'name': 'Rain', 'rate': 100, 'over': ['Floor']}]"));
        const SceneState before = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'rate': 300, 'over': ['Floor', 'Box']}, {'op': 'particles', 'object': 'Box', 'name': 'Mist', 'drag': 0, 'wind': [1, 0, 0]}]"));
        const QString text = diffText(diffScenes(before, SceneState::of(backend), false));
        QVERIFY2(text.contains("Changed the particles of 1") && text.contains("particles Rain rate 100 → 300") && text.contains("particles Mist"), qPrintable(text));
        const QJsonObject told = describeScene(backend.storedObjects(), backend.timing(), 40, {}, describeOptions(backend));
        const QJsonObject rain = told["objects"][0]["particles"][0].toObject();
        QCOMPARE(rain["over"].toArray().at(0).toString(), QString("Floor"));
        QVERIFY(rain["now"]["alive"].toInt() > 300 && rain["now"]["hits"].toInt() > 100);
        const QString words = describeText(told);
        QVERIFY2(words.contains("particles \"Rain\"") && words.contains("alive") && words.contains("drag of 0"), qPrintable(words));
    }

    // Whoever makes them reads at once how many there are and where they go.
    void theOperationSaysWhereTheyGo() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND names no program to ask.");
        QFile file(m_folder.filePath("ops.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(ops("[" + box + ", {'op': 'particles', 'object': 'Box', 'rate': 100}]")).toJson());
        file.close();
        QProcess process;
        process.start(program, {"edit", m_folder.filePath("told.omablend"), "--new", "--ops", file.fileName()});
        QVERIFY(process.waitForFinished(60000));
        const QString said = QString::fromUtf8(process.readAllStandardOutput());
        QVERIFY2(process.exitCode() == 0 && said.contains("alive at frame") && said.contains("units a second"), qPrintable(said));
    }

    // Merging takes one side's change of them, and asks where both have.
    void aMergeTakesTheirChange() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", {'op': 'particles', 'object': 'Box', 'rate': 100}]"));
        const SceneState base = SceneState::of(backend);
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Box', 'color': '#ff0000'}]"));
        const SceneState mine = SceneState::of(backend);
        backend.undo();
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'rate': 250}]"));
        const MergeResult merged = mergeScenes(base, mine, SceneState::of(backend));
        QCOMPARE(merged.scene.objects[0].particles[0].rate, 250.0);
        QCOMPARE(merged.scene.objects[0].color, QColor("#ff0000"));
    }

    // What changes how they look leaves where they are alone; what changes
    // where they go doesn't.
    void onlyWhatMattersMakesThemAnew() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", " + floorOp + ", {'op': 'add', 'kind': 'cube', 'name': 'Other', 'position': [9, 0, 0]}, {'op': 'particles', 'object': 'Box', 'over': ['Floor']}]"));
        // One that is kept is given again, so its being the same one says that
        // nothing was made anew.
        const auto now = [&] {
            cloudsAt(backend, 5);
            return cloudsAt(backend, 17).at(0).state.get();
        };
        now();
        const State *first = now();
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'color': '#ff0000', 'glow': 3}, {'op': 'set', 'object': 'Other', 'position': [8, 0, 0]}, {'op': 'set', 'object': 'Floor', 'color': '#00ff00'}]"));
        QCOMPARE(now(), first);
        const std::shared_ptr<const State> kept = cloudsAt(backend, 20).at(0).state;
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Floor', 'position': [0, -0.6, 0]}]"));
        QVERIFY(!same(*cloudsAt(backend, 20).at(0).state, *kept));
    }

    void aHiddenEmitterIsNotSeenNorExported() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", " + eye + "]"));
        QVERIFY(named(backend, "Box").visible);
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'showEmitter': false}]"));
        QVERIFY(!named(backend, "Box").visible && named(backend, "Box").outlined);
        QVERIFY(!named(backend, "Box").isExported());
        QCOMPARE(cloudsAt(backend, 10).size(), size_t(1));
        QVERIFY2(objLeftOut(backend.objects()).join(' ').contains("particles"), qPrintable(objLeftOut(backend.objects()).join(' ')));
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Box', 'visible': false}]"));
        QVERIFY(cloudsAt(backend, 10).empty());
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'Box', 'visible': true}, {'op': 'particles', 'object': 'Box', 'showEmitter': true}]"));
        QVERIFY(named(backend, "Box").visible);
    }

    // One of them, or a row of copies, looks as an object there does: as large,
    // as bright, and lighting what is about it as much.
    void theTracedRenderHasThemAsItHasObjects() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const Environment none = darkness();
        const QString room = eye + ", {'op': 'add', 'kind': 'plane', 'name': 'Table', 'position': [0, -0.7, 0], 'scale': [4, 1, 4], 'color': '#ffffff'}";
        const auto alike = [&](const QString &particles, const QString &objects, const Environment &around, double most) {
            Backend some, others;
            if (!apply(some, "[" + room + particles + "]") || !apply(others, "[" + room + objects + "]"))
                return QString("not made");
            const Traced one = traced(some, 1, around, 256), other = traced(others, 1, around, 256);
            const double middle = one.over(28, 20, 36, 28), as = other.over(28, 20, 36, 28), table = one.over(20, 38, 44, 46), asTable = other.over(20, 38, 44, 46);
            const QString told = QString("%1 for %2 in the middle and %3 for %4 on the table").arg(middle).arg(as).arg(table).arg(asTable);
            const bool same = as > 0.02 && asTable > 0.002 && std::abs(middle - as) < most * as && std::abs(table - asTable) < most * asTable;
            return same ? QString() : told;
        };
        const QString from = ", {'op': 'add', 'kind': 'sphere', 'name': 'Dot', 'scale': 0.001}, {'op': 'particles', 'object': 'Dot', 'emitFrom': 'point', 'showEmitter': false, 'count': 1, 'speed': 0, 'gravity': 0, 'sizeSpread': 0, ";
        const QString lamp = ", {'op': 'add', 'kind': 'point', 'name': 'Lamp', 'position': [2, 2, 3], 'strength': 6}";
        QString wrong = alike(lamp + from + "'size': 0.6, 'color': '#ffffff', 'roughness': 1}", lamp + ", {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'scale': 0.6, 'color': '#ffffff', 'roughness': 1}", none, 0.05);
        QVERIFY2(wrong.isEmpty(), qPrintable("a ball: " + wrong));
        wrong = alike(from + "'size': 0.3, 'color': '#ffffff', 'glow': 4}", ", {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'scale': 0.3, 'color': '#ffffff', 'emission': 4}", none, 0.06);
        QVERIFY2(wrong.isEmpty(), qPrintable("a glowing ball: " + wrong));
        // One that is a copy, of two materials, stretched and turned.
        const QString thing = ", {'op': 'add', 'kind': 'cube', 'name': 'Thing', 'scale': [0.8, 0.3, 0.5], 'color': '#ffffff'}, {'op': 'paint', 'object': 'Thing', 'material': 'Top', 'faces': 'top', 'color': '#80ff80', 'emission': 1}";
        wrong = alike(lamp + thing + ", {'op': 'set', 'object': 'Thing', 'visible': false}" + from + "'copies': 'Thing', 'ahead': true, 'speed': 0.001, 'direction': [0, 0, 1]}", lamp + thing, none, 0.05);
        QVERIFY2(wrong.isEmpty(), qPrintable("a copy: " + wrong));
    }

    // A streak that glows gives as much light as a row of balls that glow, and
    // the same whether it is hit by chance or looked for.
    void aStreakGivesTheLightItShould() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        // It goes along X for a unit: by the books a line of light gives a
        // white floor under its middle glow * width / 2h * (sin of the angle to
        // its end, and so on), worked out here in steps.
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [0, 1.5, 0], 'rotation': [-90, 0, 0], 'fov': 5}, {'op': 'add', 'kind': 'plane', 'name': 'Table', 'position': [0, -0.7, 0], 'scale': [40, 1, 40], 'color': '#ffffff'},"
                               "{'op': 'add', 'kind': 'sphere', 'name': 'Dot', 'scale': 0.001, 'position': [-0.5, 0, 0.6]}, {'op': 'particles', 'object': 'Dot', 'emitFrom': 'point', 'showEmitter': false, 'count': 1, 'speed': 24, 'speedSpread': 0, 'direction': [1, 0, 0], 'cone': 0, 'gravity': 0,"
                               "'sizeSpread': 0, 'size': 0.02, 'look': 'streak', 'streak': 0.0416667, 'color': '#ffffff', 'glow': 50}]"));
        const double got = traced(backend, 2, darkness(), 400).over(24, 16, 40, 32);
        double wanted = 0;
        const double h = 0.7, z = 0.6, width = 0.02;
        for (int i = 0; i < 1000; ++i) {
            const double x = (i + 0.5) / 1000 - 0.5, far2 = x * x + h * h + z * z;
            // As wide as it is, seen from the side; and cosine at the floor.
            const double side = std::sqrt(1 - x * x / far2);
            wanted += 50 * width * side / 1000 * (h / std::sqrt(far2)) / far2 / M_PI;
        }
        // The table's white is less than all, as every matte thing's.
        QVERIFY2(std::abs(got - wanted) < 0.06 * wanted, qPrintable(QString("%1, not %2").arg(got).arg(wanted)));
    }

    // Smoke hides as much of what is behind it as its opacity says, sends on no
    // more light than it gets, and casts a shadow.
    void smokeIsAsThickAsItIsSaidToBe() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        const Environment grey = evenLight();
        const auto puff = [&](const QString &fields) {
            Backend backend;
            if (!apply(backend, "[" + eye + ", {'op': 'add', 'kind': 'sphere', 'name': 'Dot', 'scale': 0.001}, {'op': 'particles', 'object': 'Dot', 'emitFrom': 'point', 'showEmitter': false, 'count': 1, 'speed': 0, 'gravity': 0,"
                                "'sizeSpread': 0, 'look': 'puff', 'size': 1.2, " + fields + "}]"))
                return -1.0;
            return traced(backend, 1, grey, 600).over(31, 23, 33, 25);
        };
        // White smoke before nothing, in the same light all round: what
        // goes in comes out, so it shows its opacity's share of that.
        const double thin = puff("'opacity': 0.3, 'color': '#ffffff'"), thick = puff("'opacity': 0.9, 'color': '#ffffff'"), black = puff("'opacity': 0.9, 'color': '#000000'"), nothing = puff("'opacity': 0, 'color': '#ffffff'");
        const double all = evenGreen();
        QVERIFY2(std::abs(thin - nothing - 0.3 * (all - nothing)) < 0.04 * all, qPrintable(QString("%1 of %2").arg(thin).arg(all)));
        QVERIFY2(std::abs(thick - nothing - 0.9 * (all - nothing)) < 0.2 * all && thick < all * 1.02, qPrintable(QString("%1 of %2").arg(thick).arg(all)));
        QVERIFY2(black < 0.02 * all, qPrintable(QString("%1 of %2").arg(black).arg(all)));
        // What glows gives of its own what the same thickness hides.
        const double glows = puff("'opacity': 0.5, 'color': '#808080', 'glow': 2"), dull = puff("'opacity': 0.5, 'color': '#808080'");
        QVERIFY2(glows > dull + 0.5 * 2 * 0.2158, qPrintable(QString("%1 and %2").arg(glows).arg(dull)));
    }

    // Thin smoke, as at the edge of any, is an even veil and not specks where a
    // few paths happened to meet it.
    void thinSmokeIsEven() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QVERIFY(apply(backend, "[" + eye + ", {'op': 'add', 'kind': 'sphere', 'name': 'Dot', 'scale': 0.001}, {'op': 'particles', 'object': 'Dot', 'emitFrom': 'point', 'showEmitter': false, 'count': 1, 'speed': 0, 'gravity': 0,"
                               "'sizeSpread': 0, 'look': 'puff', 'size': 1.6, 'color': '#ffffff', 'opacity': 0.04}]"));
        const Traced smoke = traced(backend, 1, evenLight(), 16);
        const double mean = smoke.over(28, 20, 36, 28);
        double squares = 0;
        for (int y = 20; y < 28; ++y)
            for (int x = 28; x < 36; ++x)
                squares += std::pow(smoke.at(x, y) - mean, 2) / 64;
        QVERIFY2(mean > 0.03 * evenGreen() && mean < 0.045 * evenGreen(), qPrintable(QString("%1 of %2").arg(mean).arg(evenGreen())));
        QVERIFY2(std::sqrt(squares) < 0.3 * mean, qPrintable(QString("%1 about %2").arg(std::sqrt(squares)).arg(mean)));
    }

    // One that flies by while the shutter is open is as long as its way, and as
    // much fainter.
    void theShutterBlursThemAlongTheirWay() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        for (const QString look : {"'look': 'ball', 'size': 0.1", "'copies': 'Bead', 'size': 1", "'look': 'square', 'size': 0.1, 'direction': [1, 0, 0], 'spin': 0"}) {
            Backend backend;
            QVERIFY(apply(backend, "[" + eye + ", {'op': 'add', 'kind': 'sphere', 'name': 'Bead', 'scale': 0.1, 'visible': false}, {'op': 'add', 'kind': 'sphere', 'name': 'Dot', 'scale': 0.001, 'position': [-0.5, -0.5, 0]}, {'op': 'particles', 'object': 'Dot', 'emitFrom': 'point', 'showEmitter': false, 'count': 1,"
                                   "'speed': 12, 'speedSpread': 0, 'direction': [1, 0, 0], 'cone': 0, 'gravity': 0, 'sizeSpread': 0, 'color': '#ffffff', 'glow': 1, " + look + "}]"));
            const auto width = [](const Traced &picture) {
                int wide = 0;
                for (int x = 0; x < 64; ++x) {
                    double most = 0;
                    for (int y = 0; y < 48; ++y)
                        most = std::max(most, picture.at(x, y));
                    wide += most > 0.02;
                }
                return wide;
            };
            // 48 pixels are 2.14 units, so a tenth is 2 of them, and half a frame of the way 5.6.
            const int still = width(traced(backend, 2, darkness(), 64)), open = width(traced(backend, 2, darkness(), 64, 0.5));
            QVERIFY2(still >= 1 && still <= 4 && open >= still + 3 && open <= still + 8, qPrintable(QString("%1: %2 and %3").arg(look).arg(still).arg(open)));
        }
    }

    // The plain render has each kind where it is, in its colour.
    void thePlainRenderDrawsThem() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND names no program to draw with.");
        for (const QString look : {"'look': 'ball', 'size': 0.5", "'look': 'streak', 'size': 0.5", "'look': 'puff', 'size': 0.7, 'opacity': 0.95", "'copies': 'Bead', 'size': 1", "'look': 'flake', 'size': 0.6, 'ahead': true, 'speed': 0.001, 'direction': [0, 1, 0]"}) {
            Backend backend;
            QVERIFY(apply(backend, "[" + eye + ", {'op': 'scene', 'transparent': true}, {'op': 'add', 'kind': 'cube', 'name': 'Bead', 'scale': 0.5, 'visible': false, 'position': [0, 3, 0]}, {'op': 'add', 'kind': 'sphere', 'name': 'Dot', 'scale': 0.001}, {'op': 'particles', 'object': 'Dot', 'emitFrom': 'point', 'showEmitter': false,"
                                   "'count': 1, 'speed': 0, 'gravity': 0, 'sizeSpread': 0, 'color': '#ff0000', " + look + "}]"));
            const QString scene = m_folder.filePath("one.omablend"), picture = m_folder.filePath("one.png");
            QVERIFY(backend.saveAs(scene));
            QProcess process;
            process.start(program, {"render", scene, picture, "--size", "320x240"});
            QVERIFY(process.waitForFinished(120000));
            const QByteArray said = process.readAllStandardError();
            if (process.exitCode() != 0 && said.contains("GPU"))
                SKIP_WITHOUT_GPU("No GPU renderer here, so nothing is drawn.");
            QVERIFY2(process.exitCode() == 0, said.constData());
            const QImage image(picture);
            const QRgb middle = image.pixel(160, 120);
            QVERIFY2(qAlpha(middle) > 200 && qRed(middle) > 60 && qRed(middle) > 3 * qBlue(middle), qPrintable(look + ' ' + QColor::fromRgba(middle).name(QColor::HexArgb)));
            QCOMPARE(qAlpha(image.pixel(60, 120)), 0);
            QCOMPARE(qAlpha(image.pixel(160, 20)), 0);
        }
    }

    // A plain render draws very many of them. Where there are more than it does,
    // as of a thing with many triangles, that is said.
    void moreThanAreDrawnIsSaid() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", {'op': 'particles', 'object': 'Box', 'count': 1000000, 'gravity': 0}]"));
        backend.setCurrentFrame(2);
        QCOMPARE(ShownParticles::notAllDrawn(backend), QString());
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Bead', 'visible': false}, {'op': 'divide', 'object': 'Bead', 'across': 8, 'up': 8},"
                               "{'op': 'particles', 'object': 'Box', 'count': 150000, 'copies': 'Bead', 'size': 0.01}]"));
        qsizetype triangles = 0;
        for (const Face &face : named(backend, "Bead").mesh.faces)
            triangles += face.size() - 2;
        QVERIFY(triangles > 700);
        const qsizetype most = ShownParticles::mostTrianglesDrawn / triangles;
        qint64 leftOut = 0;
        QCOMPARE(ShownParticles::notAllDrawn(backend, &leftOut), QString("Particles: only about %1 of the 150000 of \"Box\" are drawn here. --traced has them all.").arg(most));
        QCOMPARE(leftOut, 150000 - most);
    }

    // And so it is by describe, of the window too, which draws fewer.
    void describeSaysHowManyAreDrawn() {
        Backend backend;
        QVERIFY(apply(backend, "[" + box + ", {'op': 'particles', 'object': 'Box', 'count': 300000, 'gravity': 0}]"));
        const auto now = [&] {
            const QJsonObject said = describeScene(backend.storedObjects(), backend.timing(), 2, "x");
            return said["objects"].toArray()[rowOf(backend, "Box")].toObject()["particles"].toArray()[0].toObject()["now"].toObject();
        };
        QCOMPARE(now()["alive"].toInteger(), 300000);
        QCOMPARE(now()["drawnInWindow"].toInteger(), qint64(maxShownParticles));
        QVERIFY(!now().contains("drawnInRender"));
        const QString text = describeText(describeScene(backend.storedObjects(), backend.timing(), 2, "x"));
        QVERIFY2(text.contains("about 200000 drawn in the window"), qPrintable(text));
        QVERIFY(apply(backend, "[{'op': 'particles', 'object': 'Box', 'count': 200000}]"));
        QVERIFY(!now().contains("drawnInWindow"));
    }

    // Some that stand for all cover as much as all do, and hide as much where
    // they are smoke.
    void someStandForAll() {
        for (const QString look : {"'look': 'ball', 'sizeSpread': 0.3", "'look': 'puff', 'opacity': 0.1, 'opacityOverLife': [1, 0.2]", "'look': 'puff', 'opacity': 0.7"}) {
            Backend backend;
            QVERIFY(apply(backend, "[" + box + ", {'op': 'particles', 'object': 'Box', 'rate': 40000, 'life': 1, 'gravity': 0, " + look + "}]"));
            const ParticleCloud cloud = cloudsAt(backend, 60).at(0);
            const auto alive = qsizetype(cloud.grains().size());
            QVERIFY(alive > 30000);
            // By the area of each, and how much of it a puff hides: the mean
            // over its disc of what puffs.frag has.
            const auto covered = [](const InstanceTable &table, bool puffs) {
                double sum = 0;
                for (int i = 0; i < table.count(); ++i) {
                    const InstanceTable::Entry &one = table.at(i);
                    double hides = puffs ? 0 : 1;
                    for (int ring = 0; puffs && ring < 50; ++ring) {
                        const double inside = (ring + 0.5) / 50;
                        hides += (1 - std::pow(1 - double(one.instanceData.y()), std::pow(inside, 1.5))) / 50;
                    }
                    sum += double(one.row0.x()) * double(one.row0.x()) * hides;
                }
                return sum;
            };
            GrainGroup group(nullptr);
            group.show(cloud, {}, alive);
            QCOMPARE(group.table()->count(), int(alive));
            const double all = covered(*group.table(), look.contains("puff"));
            for (const int share : {2, 3, 10}) {
                group.show(cloud, {}, alive / share);
                const int drawn = group.table()->count();
                // A few more, that are on their way out.
                QVERIFY2(drawn > alive / share && drawn < alive / share * 27 / 25, qPrintable(QString("%1 of %2").arg(drawn).arg(alive)));
                const double some = covered(*group.table(), look.contains("puff"));
                QVERIFY2(std::abs(some / all - 1) < 0.03, qPrintable(QString("%1: a %2th covers %3 of what all do").arg(look).arg(share).arg(some / all)));
            }
        }
    }

    // What of them isn't solid is in a box, for what is seen through which glass
    // (see glassorder.h): all that is drawn and no more, those that are larger
    // as they stand for others too, and of copies what of them is glass.
    void whatIsNotSolidIsInABox() {
        const auto shown = [](Backend &backend, qsizetype most) {
            const ParticleCloud cloud = cloudsAt(backend, 10).at(0);
            auto group = std::make_unique<GrainGroup>(nullptr);
            group->show(cloud, {}, most ? most : qsizetype(cloud.grains().size()));
            return group;
        };
        for (const QString look : {"'look': 'puff', 'size': 0.5", "'look': 'ball', 'transmission': 0.9, 'size': 0.5", "'look': 'streak', 'streak': 0.5, 'transmission': 0.9, 'size': 0.1"}) {
            Backend backend;
            QVERIFY(apply(backend, "[" + box + ", {'op': 'particles', 'object': 'Box', 'count': 400, 'gravity': 0, 'speed': 1, 'sizeSpread': 0, " + look + "}]"));
            for (const qsizetype most : {0, 40}) {
                const auto group = shown(backend, most);
                const QVariantList softBox = group->softBox();
                QCOMPARE(softBox.size(), 3);
                QVERIFY(!softBox[2].toBool());
                float high = -1000;
                const bool streaks = look.contains("streak");
                for (int i = 0; i < group->table()->count(); ++i) {
                    const InstanceTable::Entry &one = group->table()->at(i);
                    const QVector3D row = one.row1.toVector3D();
                    const float wide = QVector3D(one.row0.x(), one.row1.x(), one.row2.x()).length();
                    high = std::max(high, one.row1.w() + (streaks ? wide / 2 + std::max(0.0f, -row.z()) : row.length() / 2));
                }
                QVERIFY2(std::abs(softBox[1].value<QVector3D>().y() - high) < 1e-4f, qPrintable(QString("%1: %2 for %3").arg(look).arg(softBox[1].value<QVector3D>().y()).arg(high)));
            }
        }
        // One copy of a glass rod, its middle where the particle is, and one of wood.
        for (const bool glass : {true, false}) {
            Backend backend;
            QVERIFY(apply(backend, QString("[{'op': 'add', 'kind': 'cube', 'name': 'Rod', 'scale': [0.2, 2, 0.2], 'transmission': %1}, {'op': 'add', 'kind': 'cube', 'name': 'At', 'position': [3, 1, 0]},"
                                           "{'op': 'particles', 'object': 'At', 'copies': 'Rod', 'emitFrom': 'point', 'count': 1, 'gravity': 0, 'speed': 0, 'size': 1, 'sizeSpread': 0, 'life': 9}]").arg(glass ? 1 : 0)));
            ShownParticles particles;
            particles.setScene(&backend);
            backend.setCurrentFrame(10);
            particles.ensurePolished();
            QCOMPARE(particles.groups().size(), 1);
            const QVariantList softBox = qobject_cast<GrainGroup *>(particles.groups()[0])->softBox();
            QCOMPARE(softBox.size(), glass ? 3 : 0);
            if (glass) {
                QVERIFY(softBox[2].toBool());
                const InstanceTable::Entry &one = qobject_cast<GrainGroup *>(particles.groups()[0])->table()->at(0);
                const QVector3D low = softBox[0].value<QVector3D>(), high = softBox[1].value<QVector3D>();
                QVERIFY2(((low + high) / 2 - QVector3D(3, 1, 0)).length() < 1e-4f, qPrintable(QString("its middle is %1 up").arg((low.y() + high.y()) / 2)));
                const float tall = std::abs(one.row1.x()) + std::abs(one.row1.y()) + std::abs(one.row1.z());
                QVERIFY2(std::abs(high.y() - low.y() - tall) < 1e-4f, qPrintable(QString("%1 for %2").arg(high.y() - low.y()).arg(tall)));
            }
        }
    }

    // Which are drawn stays the same as their number goes up and down, as that
    // of a stream does all the time, and none comes or goes at once.
    void thoseDrawnDoNotFlicker() {
        // By where each is, as nothing moves: those there are in both.
        const auto sizes = [](int count) {
            Backend backend;
            std::map<std::array<float, 3>, float> sizes;
            if (!apply(backend, "[" + box + QString(", {'op': 'particles', 'object': 'Box', 'count': %1, 'gravity': 0, 'speed': 0, 'sizeSpread': 0}]").arg(count)))
                return sizes;
            const ParticleCloud cloud = cloudsAt(backend, 2).at(0);
            GrainGroup group(nullptr);
            group.show(cloud, {}, maxShownParticles);
            for (const Grain &grain : cloud.grains())
                sizes[{grain.place[0], grain.place[1], grain.place[2]}] = 0;
            for (int i = 0; i < group.table()->count(); ++i) {
                const InstanceTable::Entry &one = group.table()->at(i);
                sizes[{one.row0.w(), one.row1.w(), one.row2.w()}] = one.row0.x();
            }
            return sizes;
        };
        // Just past as many as can be drawn, and well past.
        for (const int count : {199900, 260000}) {
            const auto before = sizes(count), after = sizes(count + 400);
            QVERIFY(before.size() > size_t(count) - 100 && after.size() > before.size());
            float largest = 0, change = 0;
            for (const auto &[place, size] : before) {
                largest = std::max(largest, size);
                change = std::max(change, std::abs(size - after.at(place)));
            }
            QVERIFY2(change > 0 && change < 0.15f * largest, qPrintable(QString("%1 of %2 at %3").arg(change).arg(largest).arg(count)));
        }
    }

    // What each is born with is kept from frame to frame: a stream asked for
    // here and there is what it is when asked for once, with room for that or
    // without, from something that moves too.
    void aStreamIsTheSameWithItsBirthsKept() {
        for (const bool moves : {false, true}) {
            Setup setup = dropped(3, 0.01, 0);
            setup.over.clear();
            setup.emitFrom = particlesim::Emit::Surface;
            setup.rate = 240 * 3000.0 / 20, setup.count = 0, setup.lasting = -1;
            setup.moves = moves;
            if (moves) {
                setup.things[0].goes = Thing::Moves;
                setup.at = [](int frame) {
                    auto stances = std::make_shared<Stances>(2);
                    (*stances)[0].place.at = {0.1 * frame, 3, 0};
                    return stances;
                };
            }
            particlesim::Way &way = setup.ways[particlesim::Own];
            way.life = 0.1, way.lifeSpread = 0.5, way.speed = 1, way.cone = 0.5, way.drag = 0.5;
            Sim kept(setup), without(setup, 1);
            QVERIFY(kept.direct());
            for (const int frame : {10, 11, 12, 60, 61, 13, 200, 59}) {
                Sim once(setup);
                const auto wanted = once.at(frame);
                QVERIFY(wanted->grains[particlesim::Own].size() > 800);
                QVERIFY2(same(*kept.at(frame), *wanted) && same(*without.at(frame), *wanted), qPrintable(QString("frame %1").arg(frame)));
            }
            QVERIFY(kept.bytes() > without.bytes());
        }
    }

    // What some processors work out four at a time is the same as one by one,
    // so that a scene goes alike on all of them.
    void aSwirlIsTheSameOnEveryProcessor() {
        for (int i = 0; i < 20000; ++i) {
            const auto at = [i](int axis) { return (particlesim::chance(5, std::uint32_t(i), std::uint32_t(axis)) - 0.5) * (i % 3 ? 20 : 2e6); };
            Vec p{at(0), at(1), at(2)};
            if (i % 5 == 0)
                p = {std::floor(p.x), std::floor(p.y), i % 2 ? std::floor(p.z) : p.z};
            const Vec one = particlesim::swirl(p), other = particlesim::swirlOneByOne(p);
            QVERIFY2(std::memcmp(&one, &other, sizeof one) == 0, qPrintable(QString("at %1, %2, %3").arg(p.x).arg(p.y).arg(p.z)));
        }
    }

    // A small scene with a lamp that casts shadows is drawn larger, its eye
    // with it: what is given off must be as large in the picture as without.
    void aLampLeavesTheirSize() {
        const QString program = qEnvironmentVariable("OMABLEND");
        if (program.isEmpty())
            QSKIP("OMABLEND names no program to draw with.");
        for (const QString look : {"'look': 'ball'", "'look': 'streak'", "'look': 'puff', 'opacity': 0.95"}) {
            int wide[2] = {0, 0}, high[2] = {0, 0};
            for (const int shadows : {0, 1}) {
                Backend backend;
                QVERIFY(apply(backend, "[" + eye + ", {'op': 'scene', 'transparent': true}, {'op': 'add', 'kind': 'cube', 'name': 'Bead', 'scale': 0.1, 'position': [0.9, 0.7, 0]}, {'op': 'add', 'kind': 'sphere', 'name': 'Dot', 'scale': 0.001},"
                                       "{'op': 'add', 'kind': 'point', 'position': [0.3, 0.2, 0.8], 'shadows': " + (shadows ? "true" : "false") + "}, {'op': 'particles', 'object': 'Dot', 'emitFrom': 'point', 'showEmitter': false,"
                                       "'count': 1, 'speed': 0, 'gravity': 0, 'sizeSpread': 0, 'size': 0.5, 'color': '#ff0000', " + look + "}]"));
                const QString scene = m_folder.filePath("lamp.omablend"), picture = m_folder.filePath("lamp.png");
                QVERIFY(backend.saveAs(scene));
                QProcess process;
                process.start(program, {"render", scene, picture, "--size", "320x240"});
                QVERIFY(process.waitForFinished(120000));
                const QByteArray said = process.readAllStandardError();
                if (process.exitCode() != 0 && said.contains("GPU"))
                    SKIP_WITHOUT_GPU("No GPU renderer here, so nothing is drawn.");
                QVERIFY2(process.exitCode() == 0, said.constData());
                const QImage image(picture);
                for (int x = 80; x < 240; ++x)
                    wide[shadows] += qAlpha(image.pixel(x, 120)) > 100;
                for (int y = 40; y < 200; ++y)
                    high[shadows] += qAlpha(image.pixel(160, y)) > 100;
            }
            const QString sizes = QStringLiteral("%1: %2x%3 without shadows, %4x%5 with").arg(look).arg(wide[0]).arg(high[0]).arg(wide[1]).arg(high[1]);
            QVERIFY2(wide[0] > 20 && std::abs(wide[0] - wide[1]) <= 2 && std::abs(high[0] - high[1]) <= 2, qPrintable(sizes));
        }
    }
};

QTEST_GUILESS_MAIN(ParticlesTests)
#include "particles_tests.moc"
