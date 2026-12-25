// Things that fall, stack, collide and drape (see physics.h), and the
// operations that put them in a scene: simulate and drape.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTest>
#include <cmath>
#include <cstdio>
#include <sched.h>
#include <sys/resource.h>

#include "backend.h"
#include "physics.h"
#include "picking.h"
#include "sceneops.h"
#include "shownscene.h"

using namespace physics;

namespace {
QJsonArray apply(Backend &backend, const char *ops, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"'));
    if (!document.isArray())
        qFatal("not JSON: %s", ops);
    Backend copy;
    copy.startFrom(backend);
    const bool ok = applyOps(copy, document.array(), &results, &why, &failedAt);
    if (ok)
        backend.takeFrom(copy, int(document.array().size()));
    if (error)
        *error = why;
    else if (!ok)
        qWarning("%s", qPrintable(why));
    return ok ? results : QJsonArray();
}
QJsonArray apply(Backend &backend, const QString &ops, QString *error = nullptr) { return apply(backend, ops.toUtf8().constData(), error); }
const SceneObject &named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return object;
    qFatal("No object named %s", qPrintable(name));
}
QJsonObject simulated(const QJsonArray &results) { return results.last().toObject().value("simulated").toObject(); }
QJsonObject flowed(const QJsonArray &results) { return results.last().toObject().value("cloth").toArray().first().toObject(); }
// Where the object's points are in the scene at a frame.
QVector<QVector3D> pointsAt(const Backend &backend, const QString &name, int frame) {
    const SceneObject object = named(shownScene(backend.storedObjects(), frame), name);
    const QMatrix4x4 place = objectTransform(object);
    QVector<QVector3D> points;
    for (const QVector3D &p : evaluatedMesh(object).vertices)
        points << place.map(p);
    return points;
}
QJsonObject draped(const QJsonArray &results) { return results.last().toObject().value("draped").toArray().first().toObject(); }

// A limb with two bones, the upper half of which swings from one frame to another.
QString limb(int from, int to) {
    return QString("{'op': 'add', 'kind': 'cylinder', 'name': 'Limb', 'scale': [0.4, 2, 0.4], 'position': [0, 1, 0]}, {'op': 'remesh', 'object': 'Limb', 'size': 0.1},"
                   "{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [0, 2, 0]}]},"
                   "{'op': 'skin', 'object': 'Limb', 'root': 'Upper'},"
                   "{'op': 'pose', 'frame': %1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': %2, 'bones': {'Lower': [80, 0, 0]}},").arg(from).arg(to);
}
// A slab that goes up by one from frame 10 to 40, as a shape of it.
const char *const risingSlab = "{'op': 'add', 'kind': 'mesh', 'name': 'Slab', 'mesh': {'vertices': [[-2, 0, -2], [-2, 0, 2], [2, 0, 2], [2, 0, -2]], 'faces': [[0, 1, 2, 3]]}},"
                               "{'op': 'add', 'kind': 'mesh', 'name': 'High', 'mesh': {'vertices': [[-2, 1, -2], [-2, 1, 2], [2, 1, 2], [2, 1, -2]], 'faces': [[0, 1, 2, 3]]}},"
                               "{'op': 'shape', 'object': 'Slab', 'name': 'up', 'from': 'High'}, {'op': 'remove', 'object': 'High'},"
                               "{'op': 'key', 'object': 'Slab', 'channel': 'shape.up', 'keys': [{'frame': 10, 'value': 0, 'ease': 'linear'}, {'frame': 40, 'value': 1}]},";

// A square of floor, tipped about z.
Body ground(double friction, double slope = 0) {
    Body body;
    body.moves = false;
    const double s = 50;
    body.surface = {{-s, 0, -s}, {-s, 0, s}, {s, 0, s}, {-s, 0, -s}, {s, 0, s}, {s, 0, -s}};
    body.stuff.friction = friction;
    body.stuff.bounce = 0;
    body.start.turn = turnBy({0, 0, slope});
    return body;
}
Body block(const Vec &half, const Vec &at, double friction = 0.5) {
    Body body;
    body.pieces = {box(half)};
    body.start.at = at;
    body.stuff.friction = friction;
    body.stuff.bounce = 0;
    return body;
}

// A heap of sixty, enough for its contacts to be found by several threads.
double heap() {
    World world;
    world.add(ground(0.5));
    std::vector<int> all;
    for (int i = 0; i < 60; ++i) {
        const double r = 0.2 + 0.013 * (i * 7 % 10);
        Body body = block({r, 0.8 * r, r}, {(i % 3) * 0.7 - 0.7, 0.6 + (i / 9) * 0.8, ((i / 3) % 3) * 0.7 - 0.7});
        if (i % 3 == 1)
            body.pieces = {ball({}, r)};
        if (i % 3 == 2)
            body.pieces = {cylinder({}, {0, 1, 0}, r, r)};
        body.start.turn = turnBy({0.3 * (i % 5), 0, 0.2 * (i % 7)});
        all.push_back(world.add(body));
    }
    world.advance(2);
    double sum = 0;
    for (int i : all)
        sum = sum * 1.0001 + world.place(i).at.x + world.place(i).turn.w;
    return sum;
}

Cloth sheet(int across, double size, double height) {
    Cloth cloth;
    for (int i = 0; i <= across; ++i)
        for (int j = 0; j <= across; ++j)
            cloth.points.push_back({size * (double(i) / across - 0.5), height, size * (double(j) / across - 0.5)});
    const auto at = [&](int i, int j) { return i * (across + 1) + j; };
    for (int i = 0; i <= across; ++i)
        for (int j = 0; j <= across; ++j) {
            if (i < across)
                cloth.threads.push_back({at(i, j), at(i + 1, j)});
            if (j < across)
                cloth.threads.push_back({at(i, j), at(i, j + 1)});
            if (i == across || j == across)
                continue;
            cloth.triangles.push_back({at(i, j), at(i, j + 1), at(i + 1, j + 1)});
            cloth.triangles.push_back({at(i, j), at(i + 1, j + 1), at(i + 1, j)});
            cloth.slants.push_back({at(i, j), at(i + 1, j + 1)});
            cloth.slants.push_back({at(i + 1, j), at(i, j + 1)});
        }
    return cloth;
}
// A ball of small faces, so that what slides over it goes over many between two looks.
std::vector<Vec> fineBall(const Vec &middle, double radius, int around) {
    const auto at = [&](int i, int j) {
        const double a = 2 * M_PI * (i % around) / around, b = M_PI * j / around;
        return middle + Vec{std::sin(b) * std::cos(a), std::cos(b), std::sin(b) * std::sin(a)} * radius;
    };
    std::vector<Vec> corners;
    for (int i = 0; i < around; ++i)
        for (int j = 0; j < around; ++j)
            for (const auto &[di, dj] : std::initializer_list<std::pair<int, int>>{{0, 0}, {1, 1}, {0, 1}, {0, 0}, {1, 0}, {1, 1}})
                corners.push_back(at(i + di, j + dj));
    return corners;
}
// Something with one outline all along x, given round so that its inside is on the left.
std::vector<Vec> prism(const std::vector<std::array<double, 2>> &outline, const std::vector<std::array<int, 3>> &ends, double from, double to) {
    const auto at = [&](double x, size_t i) { return Vec{x, outline[i][1], outline[i][0]}; };
    std::vector<Vec> corners;
    for (size_t i = 0; i < outline.size(); ++i) {
        const size_t j = (i + 1) % outline.size();
        for (const Vec &c : {at(from, i), at(from, j), at(to, j), at(from, i), at(to, j), at(to, i)})
            corners.push_back(c);
    }
    for (const auto &t : ends)
        for (const Vec &c : {at(from, size_t(t[2])), at(from, size_t(t[1])), at(from, size_t(t[0])), at(to, size_t(t[0])), at(to, size_t(t[1])), at(to, size_t(t[2]))})
            corners.push_back(c);
    return corners;
}
std::vector<Vec> surfaceOfBox(const Vec &half) {
    std::vector<Vec> corners;
    const Convex shape = box(half);
    for (const std::vector<int> &face : shape.faces)
        for (size_t i = 2; i < face.size(); ++i)
            for (int v : {face[0], face[i - 1], face[i]})
                corners.push_back(shape.centre + shape.points[size_t(v)] - shape.centre);
    return corners;
}
} // namespace

class PhysicsTests : public QObject {
    Q_OBJECT

private slots:
    void fallsAsTheFormulaSays() {
        World world;
        const int one = world.add(block({0.5, 0.5, 0.5}, {0, 100, 0}));
        world.advance(1);
        QVERIFY(std::abs(world.place(one).at.y - (100 - 9.81 / 2)) < 1e-9);
        QVERIFY(std::abs(world.speed(one).y + 9.81) < 1e-9);
    }

    // A slope of 1 in 2 holds what has a friction above 0.5 and lets go of what has less.
    void slopeHoldsByFriction_data() {
        QTest::addColumn<double>("friction");
        for (double friction : {0.4, 0.47, 0.53, 0.8})
            QTest::newRow(qPrintable(QString::number(friction))) << friction;
    }
    void slopeHoldsByFriction() {
        QFETCH(double, friction);
        const double slope = std::atan(0.5);
        World world;
        world.add(ground(friction, slope));
        Body body = block({0.5, 0.2, 0.5}, {-std::sin(slope) * 0.2, std::cos(slope) * 0.2, 0}, friction);
        body.start.turn = turnBy({0, 0, slope});
        const int one = world.add(body);
        world.advance(2);
        const double moved = length(world.place(one).at - body.start.at);
        const double wanted = std::max(0.0, 9.81 * (std::sin(slope) - friction * std::cos(slope)) * 2 * 2 / 2);
        QVERIFY2(std::abs(moved - wanted) < 0.01 + 0.01 * wanted, qPrintable(QString("%1, not %2").arg(moved).arg(wanted)));
        QCOMPARE(world.rests(one), friction > 0.5);
    }

    void tenStay() {
        World world;
        world.add(ground(0.5));
        std::vector<int> all;
        for (int i = 0; i < 10; ++i)
            all.push_back(world.add(block({0.5, 0.5, 0.5}, {0, 0.5 + i, 0})));
        world.advance(10);
        for (int i = 0; i < 10; ++i) {
            const Vec at = world.place(all[size_t(i)]).at;
            QVERIFY2(std::abs(at.x) < 0.01 && std::abs(at.z) < 0.01 && std::abs(at.y - 0.5 - i) < 0.02, qPrintable(QString("%1: %2 %3 %4").arg(i).arg(at.x).arg(at.y).arg(at.z)));
            QVERIFY(world.rests(all[size_t(i)]));
        }
    }

    void energyIsNeverGained() {
        World world;
        world.add(ground(0.5));
        for (int i = 0; i < 24; ++i) {
            Body body = block({0.3, 0.25, 0.3}, {(i % 3) * 0.7, 1 + (i / 3) * 0.8, (i % 2) * 0.3});
            body.start.turn = turnBy({0.4 * (i % 4), 0, 0.3 * (i % 5)});
            body.stuff.bounce = i % 2 ? 0.8 : 0.1;
            world.add(body);
        }
        double before = world.energy();
        const double first = before;
        for (int i = 0; i < 100; ++i) {
            world.advance(0.05);
            const double now = world.energy();
            QVERIFY2(now < before + 1e-3 * first, qPrintable(QString("%1 after %2").arg(now).arg(before)));
            before = now;
        }
        QVERIFY(before < 0.5 * first);
    }

    // Two that hit off their middles, with nothing else about.
    void momentumIsKept() {
        World world({0, 0, 0});
        Body a = block({0.5, 0.3, 0.4}, {-2, 0.2, 0}), b = block({0.4, 0.6, 0.3}, {2, 0, 0.1});
        a.speed = {4, 0, 0}, a.spin = {0, 1, 2};
        b.speed = {-1, 0.1, 0}, b.stuff.density = 1500;
        const int one = world.add(a), two = world.add(b);
        const auto momentum = [&] { return world.speed(one) * world.mass(one) + world.speed(two) * world.mass(two); };
        const Vec before = momentum(), speed = world.speed(two);
        world.advance(3);
        QVERIFY2(length(world.speed(two) - speed) > 0.5, "they never hit");
        QVERIFY(length(momentum() - before) < 1e-9 * length(before));
    }

    void bouncesAsHighAsItsBounceSays() {
        World world;
        world.add(ground(0.5));
        Body body = block({0.5, 0.5, 0.5}, {0, 2.5, 0});
        body.pieces = {ball({}, 0.5)};
        body.stuff.bounce = 0.5;
        const int one = world.add(body);
        world.advance(std::sqrt(2 * 2 / 9.81) + 0.01);
        double top = 0;
        for (int i = 0; i < 100; ++i) {
            world.advance(0.01);
            top = std::max(top, world.place(one).at.y - 0.5);
        }
        QVERIFY2(std::abs(top - 0.5) < 0.02, qPrintable(QString::number(top)));
    }

    // The corners take the blow together, so it comes up as flat as it fell.
    void whatFallsFlatBouncesFlat() {
        World world;
        world.add(ground(0.5));
        Body body = block({0.5, 0.5, 0.5}, {0, 3, 0});
        body.stuff.bounce = 0.4;
        const int one = world.add(body);
        world.advance(1);
        const Place place = world.place(one);
        QVERIFY(place.at.y > 0.6);
        QVERIFY2(std::abs(place.at.x) + std::abs(place.at.z) < 1e-3 && place.turn.w > 0.99999, qPrintable(QString("%1 %2 %3").arg(place.at.x).arg(place.at.z).arg(place.turn.w)));
    }

    void sameOnEveryRunAndAnyNumberOfThreads() {
        const double here = heap();
        QCOMPARE(heap(), here);
        QProcess other;
        other.start(QCoreApplication::applicationFilePath(), {"--on-one-processor"});
        QVERIFY(other.waitForFinished(120000));
        QCOMPARE(other.readAllStandardOutput().toDouble(), here);
    }

    void clothEndsClearOfABall() {
        std::vector<Vec> corners;
        const auto on = [](int i, int j) { return Vec{0.5 * std::sin(M_PI * j / 16) * std::cos(M_PI * i / 16), 0.5 * std::cos(M_PI * j / 16), -0.5 * std::sin(M_PI * j / 16) * std::sin(M_PI * i / 16)}; };
        for (int i = 0; i < 32; ++i)
            for (int j = 0; j < 16; ++j) {
                if (j < 15)
                    for (const Vec &p : {on(i, j), on(i, j + 1), on(i + 1, j + 1)})
                        corners.push_back(p);
                if (j > 0)
                    for (const Vec &p : {on(i, j), on(i + 1, j + 1), on(i + 1, j)})
                        corners.push_back(p);
            }
        const Settled settled = settle(sheet(32, 2, 0.55), {corners}, {0, -9.81, 0}, 12);
        QCOMPARE(settled.through, 0);
        QVERIFY(settled.stretched < 0.08);
        double low = 9;
        for (const Vec &p : settled.points) {
            QVERIFY(length(p) > 0.495);
            low = std::min(low, p.y);
        }
        QVERIFY2(low < -0.2, "it doesn't hang down");
    }

    void clothEndsClearOfATable() {
        const Vec half{0.5, 0.05, 0.5};
        const Settled settled = settle(sheet(24, 1.6, 0.08), {surfaceOfBox(half)}, {0, -9.81, 0}, 12);
        QVERIFY(settled.rests);
        QCOMPARE(settled.through, 0);
        QCOMPARE(settled.crossed, 0);
        double low = 9, high = -9;
        for (const Vec &p : settled.points) {
            QVERIFY(std::abs(p.x) > half.x || std::abs(p.y) > half.y || std::abs(p.z) > half.z);
            low = std::min(low, p.y), high = std::max(high, p.y);
        }
        QVERIFY(low < -0.15 && high < 0.09);
    }

    void simulateMakesFewKeysInOneStep() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [20, 1, 20]},
            {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 5, 0]},
            {'op': 'scene', 'first': 1, 'last': 72}])");
        const QVector<SceneObject> before = backend.storedObjects();
        const QJsonArray results = apply(backend, "[{'op': 'simulate', 'object': 'Box'}]");
        const QJsonObject said = simulated(results);
        QCOMPARE(said.value("atRest").toInt(), 1);
        QVERIFY(said.value("allRestFrom").toInt() > 20);
        QVERIFY(!results.last().toObject().value("said").toArray().isEmpty());
        const QVector<Track> tracks = named(backend.storedObjects(), "Box").tracks;
        const Track *track = trackFor(tracks, Channel::Position);
        QVERIFY(track);
        // The whole fall is one ease; the bounces after it are short, and need more.
        QVERIFY(track->keys[0].ease == Ease::EaseIn);
        QVERIFY2(track->keys[1].frame >= 23, qPrintable(QString::number(track->keys[1].frame)));
        QVERIFY2(track->keys.size() < 20, qPrintable(QString::number(track->keys.size())));
        // Half a second of falling, and where it ends.
        const int fps = backend.timing().fps;
        const double fallen = named(shownScene(backend.storedObjects(), 1 + fps / 2), "Box").position.y(), wanted = 5 - 9.81 / 2 * 0.25;
        QVERIFY2(std::abs(fallen - wanted) < 0.005, qPrintable(QString::number(fallen)));
        QVERIFY(std::abs(named(shownScene(backend.storedObjects(), 72), "Box").position.y() - 0.5f) < 0.005f);
        backend.undo();
        QVERIFY(named(backend.storedObjects(), "Box").tracks.isEmpty());
        QCOMPARE(backend.storedObjects().size(), before.size());
    }

    // Done a second time it is the same, not the first with more on top.
    void simulateAgainReplacesItsKeys() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [20, 1, 20]},
            {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 3, 0], 'rotation': [20, 0, 30]},
            {'op': 'simulate', 'object': 'Box', 'from': 10, 'to': 60, 'speed': {'Box': {'move': [1, 0, 0], 'turn': [0, 90, 0]}}}])");
        const QVector<Track> first = named(backend.storedObjects(), "Box").tracks;
        QVERIFY(!first.isEmpty());
        apply(backend, "[{'op': 'simulate', 'object': 'Box', 'from': 10, 'to': 60, 'speed': {'Box': {'move': [1, 0, 0], 'turn': [0, 90, 0]}}}]");
        const QVector<Track> second = named(backend.storedObjects(), "Box").tracks;
        QCOMPARE(second.size(), first.size());
        for (int i = 0; i < first.size(); ++i)
            QCOMPARE(second[i].keys.size(), first[i].keys.size());
    }

    // What had come to rest is woken by a thing its own keys move.
    void aMovedThingWakesWhatSleeps() {
        Backend backend;
        const QJsonArray results = apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [20, 1, 20]},
            {'op': 'add', 'kind': 'cube', 'name': 'Domino', 'position': [0, 0.5, 0], 'scale': [0.15, 1, 0.5]},
            {'op': 'add', 'kind': 'cube', 'name': 'Pusher', 'position': [-2, 0.8, 0], 'scale': [0.2, 0.2, 0.2]},
            {'op': 'key', 'object': 'Pusher', 'channel': 'position', 'keys': [{'frame': 40, 'value': [-2, 0.8, 0]}, {'frame': 60, 'value': [0, 0.8, 0]}]},
            {'op': 'simulate', 'object': 'Domino', 'from': 1, 'to': 120}])");
        QVERIFY(!results.isEmpty());
        QVERIFY(std::abs(named(shownScene(backend.storedObjects(), 40), "Domino").position.y() - 0.5f) < 0.01f);
        QVERIFY(named(shownScene(backend.storedObjects(), 120), "Domino").position.y() < 0.2f);
    }

    // A limb that only its bones swing hits what is in its way, and nothing behind it.
    void aLimbKicksABall() {
        Backend backend;
        const QJsonObject said = simulated(apply(backend, "[" + limb(1, 11) + "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'scale': 0.3, 'position': [0, 1.6, 0.6]},"
            "{'op': 'add', 'kind': 'sphere', 'name': 'Behind', 'scale': 0.3, 'position': [0, 1.6, -0.6]},"
            "{'op': 'simulate', 'objects': ['Ball', 'Behind'], 'from': 1, 'to': 24, 'gravity': [0, 0, 0]}]"));
        QCOMPARE(said.value("neverMoved").toArray(), QJsonArray{"Behind"});
        const QVector3D ball = named(shownScene(backend.storedObjects(), 24), "Ball").position;
        QVERIFY2(ball.z() > 1.2f, qPrintable(QString::number(ball.z())));
        // It is hit once and goes on, no faster than the end of the limb came.
        const float fast = (ball - named(shownScene(backend.storedObjects(), 23), "Ball").position).length() * 24;
        QVERIFY2(fast > 1 && fast < 8, qPrintable(QString::number(fast)));
    }

    // Lying on what its shape lifts, it goes up with it; it slept until then, and does again.
    void whatRisesByItsShapeLifts() {
        Backend backend;
        const QJsonObject said = simulated(apply(backend, QString("[{'op': 'scene', 'fps': 10},") + risingSlab + "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 0.5, 'position': [0.5, 0.25, 0.3]},"
            "{'op': 'simulate', 'object': 'Box', 'from': 1, 'to': 60}]"));
        QVERIFY(!said.isEmpty());
        for (const auto &[frame, high] : {std::pair{9, 0.25f}, {25, 0.75f}, {40, 1.25f}, {60, 1.25f}}) {
            const QVector3D at = named(shownScene(backend.storedObjects(), frame), "Box").position;
            QVERIFY2((at - QVector3D(0.5f, high, 0.3f)).length() < 0.01f, qPrintable(QString("%1: %2 %3 %4").arg(frame).arg(at.x()).arg(at.y()).arg(at.z())));
        }
        QVERIFY(said.value("allRestFrom").toInt() > 40);
    }

    // What the surface goes along with takes what lies on it with it.
    void aSkinThatSlidesCarries() {
        World world;
        Body back = ground(0.8);
        const std::vector<Vec> corners = back.surface;
        back.pathStep = 0.05;
        back.bent = [&](int step, std::vector<Vec> *now) {
            *now = corners;
            for (Vec &p : *now)
                p.x += 0.05 * 0.5 * step;
            return true;
        };
        world.add(back);
        const int box = world.add(block({0.2, 0.2, 0.2}, {0, 0.2, 0}, 0.8));
        world.advance(2);
        QVERIFY2(std::abs(world.place(box).at.x - 1) < 0.05, qPrintable(QString::number(world.place(box).at.x)));
        QVERIFY(std::abs(world.place(box).at.y - 0.2) < 0.005);
    }

    // What sleeps wakes when a limb comes, and not before.
    void aLimbWakesWhatSleeps() {
        Backend backend;
        QVERIFY(!apply(backend, "[" + limb(60, 70) + "{'op': 'add', 'kind': 'cube', 'name': 'Stand', 'scale': [0.4, 1.4, 0.4], 'position': [0, 0.7, 0.7]},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 0.3, 'position': [0, 1.55, 0.7]},"
            "{'op': 'simulate', 'object': 'Box', 'from': 1, 'to': 90}]").isEmpty());
        const QVector3D before = named(shownScene(backend.storedObjects(), 59), "Box").position, after = named(shownScene(backend.storedObjects(), 90), "Box").position;
        QVERIFY((before - QVector3D(0, 1.55f, 0.7f)).length() < 0.005f);
        QVERIFY2(after.z() > 1.2f, qPrintable(QString::number(after.z())));
    }

    // A body that could bend and doesn't is as solid as one that can't, to the last digit.
    void whatStandsStiffIsAsBefore() {
        const auto keys = [](const QString &skin) {
            Backend backend;
            apply(backend, "[{'op': 'add', 'kind': 'cylinder', 'name': 'Block', 'position': [0, 0.5, 0]}," + skin +
                "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 0.3, 'position': [0.4, 1.6, 0.1], 'rotation': [20, 30, 10]}, {'op': 'simulate', 'object': 'Box', 'from': 1, 'to': 24}]");
            return named(backend.storedObjects(), "Box").tracks;
        };
        const QVector<Track> plain = keys("");
        QVERIFY(!plain.isEmpty());
        QVERIFY(plain == keys("{'op': 'add', 'kind': 'bone', 'name': 'Bone', 'position': [0, 0, 0], 'length': 1}, {'op': 'skin', 'object': 'Block', 'root': 'Bone'},"
                              "{'op': 'key', 'object': 'Bone', 'channel': 'rotation', 'keys': [{'frame': 30, 'value': [0, 0, 0]}, {'frame': 40, 'value': [0, 0, 60]}]},"));
    }

    // One that a moving thing cuts has other faces from frame to frame. That is told, and not
    // passed over; cut by what stands still it is as any other.
    void whatIsCutLiveIsTold() {
        const auto why = [](const QString &does, float to) {
            Backend backend;
            QString error;
            apply(backend, QString("[{'op': 'scene', 'first': 1, 'last': 24}, {'op': 'add', 'kind': 'cube', 'name': 'Table', 'scale': [2, 2, 2]}, {'op': 'add', 'kind': 'cube', 'name': 'Cutter', 'scale': [1, 2, 1], 'position': [0, 1, 0]},"
                                   "{'op': 'boolean', 'object': 'Table', 'with': ['Cutter'], 'how': 'difference', 'live': true},"
                                   "{'op': 'key', 'object': 'Cutter', 'channel': 'position', 'keys': [{'frame': 6, 'value': [0, 1, 0]}, {'frame': 18, 'value': [%1, 1, 0]}]},"
                                   "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 0.4, 'position': [0, 0.5, 0]}, {'op': 'add', 'kind': 'plane', 'name': 'Sheet', 'position': [0, 1.2, 0]}, %2]").arg(to).arg(does), &error);
            return error;
        };
        const QString falls = "{'op': 'simulate', 'object': 'Box', 'still': ['Table']}", lies = "{'op': 'cloth', 'object': 'Sheet', 'over': ['Table'], 'detail': 8}";
        for (const QString &does : {falls, lies}) {
            QVERIFY2(why(does, 0.7f).contains("\"Table\" has other faces at frame"), qPrintable(why(does, 0.7f)));
            QCOMPARE(why(does, 0), QString());
        }
    }

    // What its keys make taller lifts what lies on it.
    void whatGrowsLifts() {
        Backend backend;
        QVERIFY(!apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Table'}, {'op': 'key', 'object': 'Table', 'channel': 'scale', 'keys': [{'frame': 10, 'value': [1, 1, 1]}, {'frame': 40, 'value': [1, 2, 1]}]},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 0.4, 'position': [0, 0.7, 0]}, {'op': 'simulate', 'object': 'Box', 'from': 1, 'to': 60}]").isEmpty());
        const float box = named(shownScene(backend.storedObjects(), 60), "Box").position.y();
        QVERIFY2(std::abs(box - 1.2f) < 0.01f, qPrintable(QString::number(box)));
    }

    void simulateSaysWhatHappened() {
        Backend backend;
        const QJsonObject said = simulated(apply(backend, R"([{'op': 'add', 'kind': 'cube', 'name': 'Shelf', 'position': [0, -0.5, 0], 'scale': [4, 1, 4]},
            {'op': 'add', 'kind': 'cube', 'name': 'A', 'position': [0, 0.5, 0]},
            {'op': 'add', 'kind': 'cube', 'name': 'B', 'position': [0.7, 0.5, 0]},
            {'op': 'add', 'kind': 'cube', 'name': 'Lost', 'position': [9, 0, 0]},
            {'op': 'add', 'kind': 'torus', 'name': 'Ring', 'position': [-1.2, 1, 1.2], 'scale': 0.5},
            {'op': 'simulate', 'objects': ['A', 'B', 'Lost', 'Ring'], 'from': 1, 'to': 96}])"));
        QCOMPARE(said.value("fellOff").toArray(), QJsonArray{"Lost"});
        QCOMPARE(said.value("hollowsFilled").toArray(), QJsonArray{"Ring"});
        const QJsonArray overlapped = said.value("overlapped").toArray();
        QCOMPARE(overlapped.size(), 1);
        QVERIFY(std::abs(overlapped[0].toObject().value("depth").toDouble() - 0.3) < 0.02);
    }

    // Balls dropped in a bowl stay in it: what stands still has its true shape.
    void aBowlHoldsBalls() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [20, 1, 20]},
            {'op': 'lathe', 'name': 'Bowl', 'profile': [[0, 0], [0.5, 0], [1, 0.35], [1.2, 0.8]], 'thickness': 0.06},
            {'op': 'add', 'kind': 'sphere', 'name': 'One', 'position': [0.5, 1.5, 0], 'scale': 0.3},
            {'op': 'add', 'kind': 'sphere', 'name': 'Two', 'position': [-0.4, 2, 0.2], 'scale': 0.3},
            {'op': 'simulate', 'objects': ['One', 'Two'], 'from': 1, 'to': 120}])");
        for (const char *name : {"One", "Two"}) {
            const QVector3D at = named(shownScene(backend.storedObjects(), 120), name).position;
            QVERIFY2(std::hypot(at.x(), at.z()) < 0.7 && at.y() > 0.15 && at.y() < 0.5, qPrintable(QString("%1 %2 %3").arg(at.x()).arg(at.y()).arg(at.z())));
        }
    }

    // A stool of a seat and legs is one body, and its legs go with it without keys of their own.
    void childrenFallAsOneWithTheirParent() {
        Backend backend;
        const QJsonObject said = simulated(apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [20, 1, 20]},
            {'op': 'add', 'kind': 'cube', 'name': 'Seat', 'position': [0, 2, 0], 'scale': [1, 0.1, 1]},
            {'op': 'add', 'kind': 'cube', 'name': 'L1', 'position': [0.4, 1.5, 0.4], 'scale': [0.1, 0.9, 0.1], 'parent': 'Seat'},
            {'op': 'add', 'kind': 'cube', 'name': 'L2', 'position': [-0.4, 1.5, 0.4], 'scale': [0.1, 0.9, 0.1], 'parent': 'Seat'},
            {'op': 'add', 'kind': 'cube', 'name': 'L3', 'position': [0, 1.5, -0.4], 'scale': [0.1, 0.9, 0.1], 'parent': 'Seat'},
            {'op': 'simulate', 'objects': ['Seat', 'L1'], 'from': 1, 'to': 96}])"));
        QCOMPARE(said.value("atRest").toInt(), 1);
        QVERIFY(named(backend.storedObjects(), "L1").tracks.isEmpty());
        const float high = named(shownScene(backend.storedObjects(), 96), "Seat").position.y();
        QVERIFY2(std::abs(high - 0.95f) < 0.01f, qPrintable(QString::number(high)));
    }

    // Objects have other ids in each of these, which must change nothing.
    void sceneComesOutTheSameEachTime() {
        QVector<Track> first;
        for (int i = 0; i < 4; ++i) {
            Backend backend;
            apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [20, 1, 20]},
                {'op': 'add', 'kind': 'cube', 'name': 'Seat', 'position': [0, 2, 0], 'scale': [1, 0.1, 1]},
                {'op': 'add', 'kind': 'cube', 'name': 'L1', 'position': [0.4, 1.5, 0.4], 'scale': [0.1, 0.9, 0.1], 'parent': 'Seat'},
                {'op': 'add', 'kind': 'cube', 'name': 'L2', 'position': [-0.4, 1.5, 0.4], 'scale': [0.1, 0.9, 0.1], 'parent': 'Seat'},
                {'op': 'add', 'kind': 'cube', 'name': 'L3', 'position': [0, 1.5, -0.4], 'scale': [0.1, 0.9, 0.1], 'parent': 'Seat'},
                {'op': 'set', 'object': 'Seat', 'rotation': [30, 0, 40]},
                {'op': 'simulate', 'object': 'Seat', 'from': 1, 'to': 72}])");
            const QVector<Track> tracks = named(backend.storedObjects(), "Seat").tracks;
            QVERIFY(!tracks.isEmpty());
            if (i == 0)
                first = tracks;
            QVERIFY(tracks == first);
        }
    }

    void simulateRefusesWhatCannotFall() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'add', 'kind': 'point', 'name': 'Lamp'},
            {'op': 'add', 'kind': 'cube', 'name': 'Child', 'position': [0, 2, 0], 'parent': 'Box'},
            {'op': 'key', 'object': 'Box', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 9, 'value': [1, 0, 0]}]}])");
        const auto why = [&](const char *op) {
            QString error;
            apply(backend, op, &error);
            return error;
        };
        QVERIFY(why("[{'op': 'simulate', 'object': 'Lamp'}]").contains("nothing to fall with"));
        QVERIFY(why("[{'op': 'simulate', 'object': 'Child'}]").contains("carried by"));
        QVERIFY(why("[{'op': 'simulate', 'object': 'Box', 'still': ['Child']}]").contains("goes with one"));
        QVERIFY(why("[{'op': 'simulate', 'object': 'Box', 'from': 9, 'to': 9}]").contains("after from"));
        QVERIFY(why("[{'op': 'simulate', 'object': 'Box', 'made': 'wod'}]").contains("wood"));
        QVERIFY(why("[{'op': 'simulate', 'object': 'Box', 'made': {'Bx': 'wood'}}]").contains("Bx"));
        QVERIFY(why("[{'op': 'simulate', 'object': 'Box', 'speed': {'Box': 3}}]").contains("units a second"));
        QVERIFY(why("[{'op': 'drape', 'object': 'Lamp'}]").contains("only a mesh"));
        QVERIFY(why("[{'op': 'drape', 'object': 'Box', 'made': 'coton'}]").contains("cotton"));
        QVERIFY(why("[{'op': 'drape', 'object': 'Box', 'pins': [900]}]").contains("points 0 to"));
        QVERIFY(why("[{'op': 'drape', 'object': 'Box', 'over': ['Box']}]").contains("the cloth itself"));
    }

    void drapeKeepsTheRestingShape() {
        Backend backend;
        const QJsonArray results = apply(backend, R"([{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.5, 0]},
            {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 1.05, 0], 'rotation': [0, 20, 0], 'scale': [1.8, 1, 1.8]},
            {'op': 'drape', 'object': 'Cloth', 'detail': 24}])");
        const QJsonObject said = draped(results);
        QVERIFY(said.value("atRest").toBool());
        QVERIFY(!said.contains("throughOthers") && !said.contains("throughItself"));
        const SceneObject cloth = named(backend.storedObjects(), "Cloth");
        const QMatrix4x4 place = objectTransform(cloth);
        float low = 9;
        for (const QVector3D &p : cloth.mesh.vertices) {
            const QVector3D at = place.map(p);
            QVERIFY(std::max({std::abs(at.x()), std::abs(at.y() - 0.5f), std::abs(at.z())}) > 0.5f);
            low = std::min(low, at.y());
        }
        QVERIFY(low < 0.8f);
        QCOMPARE(cloth.position, QVector3D(0, 1.05f, 0));
    }

    void pinnedPointsStay() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Flag', 'position': [0, 2, 0]},
            {'op': 'drape', 'object': 'Flag', 'detail': 12, 'pins': [[-0.5, 2, -0.5], [0.5, 2, -0.5]]}])");
        const SceneObject flag = named(backend.storedObjects(), "Flag");
        const QMatrix4x4 place = objectTransform(flag);
        for (const QVector3D &corner : {QVector3D(-0.5f, 2, -0.5f), QVector3D(0.5f, 2, -0.5f)})
            QVERIFY(std::any_of(flag.mesh.vertices.cbegin(), flag.mesh.vertices.cend(), [&](const QVector3D &p) { return (place.map(p) - corner).length() < 1e-4f; }));
        float low = 9;
        for (const QVector3D &p : flag.mesh.vertices)
            low = std::min(low, place.map(p).y());
        QVERIFY2(low > 0.95f && low < 1.3f, qPrintable(QString::number(low)));
    }

    // A ball goes through a hanging curtain: it is pushed aside, stays out of the
    // ball at every frame, and hangs again after.
    void aCurtainGivesWay() {
        Backend backend;
        const char *cloth = "[{'op': 'cloth', 'object': 'Curtain', 'detail': 20, 'pins': [[[0, 2, -0.5], [0, 2, 0.5]]]}]";
        apply(backend, R"([{'op': 'scene', 'first': 1, 'last': 72}, {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [-1, 1.3, 0], 'scale': 0.5},
            {'op': 'key', 'object': 'Ball', 'channel': 'position', 'frame': 1, 'value': [-1, 1.3, 0]},
            {'op': 'key', 'object': 'Ball', 'channel': 'position', 'frame': 40, 'value': [1.5, 1.3, 0]},
            {'op': 'add', 'kind': 'plane', 'name': 'Curtain', 'position': [0, 1.5, 0], 'rotation': [90, 90, 0]}])");
        const QJsonObject said = flowed(apply(backend, cloth));
        QVERIFY2(!said.isEmpty() && !said.contains("throughOthers") && !said.contains("stretched"), QJsonDocument(said).toJson().constData());
        const QVector<QVector3D> first = pointsAt(backend, "Curtain", 1);
        float pushed = 0;
        for (int frame = 1; frame <= 72; ++frame) {
            const QVector<QVector3D> now = pointsAt(backend, "Curtain", frame);
            const QVector3D ball = named(shownScene(backend.storedObjects(), frame), "Ball").position;
            QCOMPARE(now.size(), first.size());
            for (int i = 0; i < now.size(); ++i) {
                // The ball's flat faces lie a little inside its radius.
                QVERIFY2((now[i] - ball).length() > 0.247f, qPrintable(QString("point %1 at frame %2").arg(i).arg(frame)));
                if (first[i].y() > 1.999f)
                    QVERIFY((now[i] - first[i]).length() < 1e-4f);
                pushed = std::max(pushed, now[i].x());
            }
        }
        QVERIFY(pushed > 0.3f);
        for (const QVector3D &p : pointsAt(backend, "Curtain", 72))
            QVERIFY(std::abs(p.x()) < 0.35f);
        // Doing it again begins with the cloth as it was, and gives the very same.
        const PolyMesh once = named(backend.storedObjects(), "Curtain").mesh;
        QCOMPARE(once.shapes.size(), 71);
        apply(backend, cloth);
        QVERIFY(named(backend.storedObjects(), "Curtain").mesh == once);
        QCOMPARE(named(backend.storedObjects(), "Curtain").tracks.size(), 71);
    }

    void windCarriesAFlag() {
        const auto far = [](const char *wind) {
            Backend backend;
            apply(backend, QByteArray(R"([{'op': 'scene', 'first': 1, 'last': 48}, {'op': 'add', 'kind': 'plane', 'name': 'Flag', 'position': [0.5, 2, 0], 'rotation': [90, 0, 0]},
                {'op': 'cloth', 'object': 'Flag', 'detail': 14, 'pins': [[[0, 1.5, 0], [0, 2.5, 0]]], 'before': 48, 'gust': 0.3, 'wind': )").append(wind).append("}]").constData());
            QVector3D middle;
            const QVector<QVector3D> points = pointsAt(backend, "Flag", 48);
            for (const QVector3D &p : points)
                middle += p / float(points.size());
            return middle;
        };
        const QVector3D still = far("[0, 0, 0]"), blown = far("[9, 0, 0]"), aside = far("[0, 0, 9]");
        QVERIFY2(blown.x() > still.x() + 0.1f && blown.y() > still.y() + 0.1f, qPrintable(QString("%1 %2, %3 %4").arg(still.x()).arg(still.y()).arg(blown.x()).arg(blown.y())));
        QVERIFY(aside.z() > 0.2f);
    }

    // A cape goes with the bone it hangs from, and stays out of the body the bones bend.
    void aCapeGoesWithABone() {
        Backend backend;
        QString why;
        const QJsonArray results = apply(backend, R"([{'op': 'scene', 'first': 1, 'last': 36},
            {'op': 'add', 'kind': 'bone', 'name': 'Hip', 'position': [0, 0, 0], 'length': 1},
            {'op': 'add', 'kind': 'bone', 'name': 'Chest', 'position': [0, 1, 0], 'length': 1, 'parent': 'Hip'},
            {'op': 'key', 'object': 'Chest', 'channel': 'rotation', 'frame': 6, 'value': [0, 0, 0]},
            {'op': 'key', 'object': 'Chest', 'channel': 'rotation', 'frame': 24, 'value': [0, 0, -50]},
            {'op': 'add', 'kind': 'plane', 'name': 'Cape', 'position': [-0.3, 1.4, 0], 'rotation': [90, 90, 0]},
            {'op': 'cloth', 'object': 'Cape', 'detail': 12, 'pins': [[[-0.3, 1.9, -0.5], [-0.3, 1.9, 0.5]]], 'pinnedTo': 'Chest'}])", &why);
        QVERIFY2(!results.isEmpty(), qPrintable(why));
        const QVector<QVector3D> first = pointsAt(backend, "Cape", 1), last = pointsAt(backend, "Cape", 36);
        const QVector<SceneObject> began = shownScene(backend.storedObjects(), 1), ended = shownScene(backend.storedObjects(), 36);
        const QMatrix4x4 went = objectTransform(named(ended, "Chest")) * objectTransform(named(began, "Chest")).inverted();
        int held = 0;
        for (int i = 0; i < first.size(); ++i)
            if (first[i].y() > 1.899f) {
                ++held;
                QVERIFY((last[i] - went.map(first[i])).length() < 1e-3f);
                QVERIFY((last[i] - first[i]).length() > 0.3f);
            }
        QVERIFY(held > 8);
    }

    // A body that only its bones move is no object that moves, and pushes the cloth all the same.
    void whatBonesBendPushesCloth() {
        Backend backend;
        const QJsonObject said = flowed(apply(backend, R"([{'op': 'scene', 'first': 1, 'last': 30},
            {'op': 'add', 'kind': 'sphere', 'name': 'Fist', 'position': [-0.5, 1.4, 0], 'scale': 0.4},
            {'op': 'add', 'kind': 'bone', 'name': 'Arm', 'position': [-0.5, 1.2, 0], 'length': 0.4},
            {'op': 'skin', 'object': 'Fist', 'root': 'Arm'},
            {'op': 'key', 'object': 'Arm', 'channel': 'position', 'frame': 1, 'value': [-0.5, 1.2, 0]},
            {'op': 'key', 'object': 'Arm', 'channel': 'position', 'frame': 24, 'value': [0.2, 1.2, 0]},
            {'op': 'add', 'kind': 'plane', 'name': 'Curtain', 'position': [0, 1.5, 0], 'rotation': [90, 90, 0]},
            {'op': 'cloth', 'object': 'Curtain', 'detail': 14, 'pins': [[[0, 2, -0.5], [0, 2, 0.5]]]}])"));
        QVERIFY2(!said.isEmpty() && !said.contains("throughOthers"), QJsonDocument(said).toJson().constData());
        float pushed = 0;
        for (const QVector3D &p : pointsAt(backend, "Curtain", 30)) {
            QVERIFY((p - QVector3D(0.2f, 1.4f, 0)).length() > 0.195f);
            pushed = std::max(pushed, p.x());
        }
        QVERIFY2(pushed > 0.35f, qPrintable(QString::number(pushed)));
    }

    // What was beside a small face when the cloth last looked round is over it a few steps
    // later, and must not go in there.
    void aFastBallOfSmallFacesStaysOutOfCloth() {
        Cloth cloth = sheet(30, 1, 0.3);
        cloth.thickness = 0.003;
        for (int i = 0; i <= 30; ++i)
            cloth.pinned.push_back(i);
        const std::vector<Vec> pins(cloth.points.begin(), cloth.points.begin() + 31);
        const auto middle = [](int frame) { return Vec{0.1 * frame, 0.25 * frame, 0.03 * frame}; };
        Flow how;
        how.frames = 3;
        how.at = [&](int frame, std::vector<std::vector<Vec>> *surfaces, std::vector<Vec> *pinned) {
            *surfaces = {fineBall(middle(frame), 0.2, 90)};
            *pinned = pins;
        };
        int inside = 0;
        how.done = [&](int frame, const std::vector<Vec> &points) {
            for (const Vec &p : points)
                inside += length(p - middle(frame)) < 0.199;
            return true;
        };
        const Flowed done = flow(cloth, {fineBall({}, 0.2, 90)}, {0, -9.81, 0}, how);
        QVERIFY2(!inside && !done.lost, qPrintable(QString("%1 points inside").arg(inside)));
    }

    // In the hollow of a fold what goes in is over neither side, as in an armpit.
    void clothThrownIntoAFoldStaysOut() {
        // A trough, 45 degrees to both sides.
        const std::vector<std::array<double, 2>> outline{{0, 0}, {1, 1}, {1, -1}, {-1, -1}, {-1, 1}};
        const std::vector<Vec> trough = prism(outline, {{0, 1, 2}, {0, 2, 3}, {0, 3, 4}}, -1, 1);
        Cloth cloth = sheet(10, 0.3, 0.5);
        cloth.thickness = 0.003;
        Flow how;
        how.frames = 24;
        how.at = [&](int frame, std::vector<std::vector<Vec>> *surfaces, std::vector<Vec> *) {
            // It comes up at ten units a second to meet the cloth, and stops.
            *surfaces = {trough};
            for (Vec &p : surfaces->front())
                p.y += std::min(frame, 3) * 0.4;
        };
        double deepest = 0;
        how.done = [&](int frame, const std::vector<Vec> &points) {
            for (const Vec &p : points)
                deepest = std::max(deepest, std::min(frame, 3) * 0.4 + std::abs(p.z) - p.y);
            return true;
        };
        flow(cloth, {trough}, {0, -9.81, 0}, how);
        QVERIFY2(deepest < 0.001, qPrintable(QString::number(deepest)));
    }

    // One corner that goes fast must not have all of the cloth looked at against all of
    // the body: that took gigabytes, and the machine with it.
    void aFastCornerTakesLittleMemory() {
        const auto most = [] {
            rusage used{};
            getrusage(RUSAGE_SELF, &used);
            return used.ru_maxrss / 1024;
        };
        const std::vector<Vec> body = fineBall({}, 0.4, 80);
        Cloth cloth = sheet(36, 1.2, 0.45);
        cloth.pinned = {0};
        Flow how;
        how.frames = 3;
        how.at = [&](int frame, std::vector<std::vector<Vec>> *surfaces, std::vector<Vec> *pinned) {
            *surfaces = {body};
            // Out and back, thirty units a second.
            pinned->push_back(cloth.points[0] + Vec{0, frame % 2 ? 1.25 : 0, 0});
        };
        int frames = 0;
        how.done = [&](int, const std::vector<Vec> &) { return ++frames < 9; };
        const long before = most();
        const Flowed done = flow(cloth, {body}, {0, -9.81, 0}, how);
        QVERIFY2(most() - before < 300, qPrintable(QString("%1 MB").arg(most() - before)));
        QVERIFY(!done.lost);
        QCOMPARE(frames, 4);
    }

    // Nor may cloth that is torn apart by its pins: that is told, and what it took given back.
    void clothThrownTooFastIsToldNotFollowed() {
        const std::vector<Vec> body = fineBall({}, 0.4, 80);
        Cloth cloth = sheet(36, 1.2, 0.45);
        for (int i = 0; i < int(cloth.points.size()); i += 2)
            cloth.pinned.push_back(i);
        Flow how;
        how.frames = 3;
        how.at = [&](int frame, std::vector<std::vector<Vec>> *surfaces, std::vector<Vec> *pinned) {
            *surfaces = {body};
            for (int i : cloth.pinned)
                pinned->push_back(cloth.points[size_t(i)] + Vec{(i % 4 ? 200.0 : -200.0) * frame, 0, 0});
        };
        int last = 0;
        how.done = [&](int frame, const std::vector<Vec> &) { last = frame; return true; };
        const Flowed done = flow(cloth, {body}, {0, -9.81, 0}, how);
        QVERIFY(done.lost);
        QCOMPARE(done.lostAt, last + 1);
    }

    void clothSaysWhatIsWrong() {
        Backend backend;
        apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Sheet'}, {'op': 'add', 'kind': 'sun', 'name': 'Sun'}]");
        const auto why = [&](const char *ops) {
            QString error;
            apply(backend, ops, &error);
            return error;
        };
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sun'}]").contains("only a mesh"));
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'from': 9, 'to': 9}]").contains("after from"));
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'from': 1, 'to': 4000}]").contains("frames are more"));
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'pinnedTo': 'Sun'}]").contains("with pins"));
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'pins': [[[5, 5, 5], [6, 5, 5]]]}]").contains("no point of"));
        QVERIFY(why("[{'op': 'shape', 'object': 'Sheet', 'name': 'Bulge'}, {'op': 'cloth', 'object': 'Sheet'}]").contains("shapes of its own"));
    }
};

// Asked so, it only says how the heap ends when it has one processor.
int main(int argc, char **argv) {
    if (argc > 1 && qstrcmp(argv[1], "--on-one-processor") == 0) {
        cpu_set_t all, one;
        sched_getaffinity(0, sizeof all, &all);
        CPU_ZERO(&one);
        for (int i = 0; i < CPU_SETSIZE; ++i)
            if (CPU_ISSET(i, &all)) {
                CPU_SET(i, &one);
                break;
            }
        sched_setaffinity(0, sizeof one, &one);
        printf("%.17g", heap());
        return 0;
    }
    QCoreApplication app(argc, argv);
    PhysicsTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "physics_tests.moc"
