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

Cloth moved(Cloth cloth, const Vec &by) {
    for (Vec &p : cloth.points)
        p += by;
    return cloth;
}
// Tipped about x by so many degrees, about its middle.
Cloth tipped(Cloth cloth, double degrees) {
    const Vec middle = cloth.points[cloth.points.size() / 2];
    const double s = std::sin(degrees * M_PI / 180), c = std::cos(degrees * M_PI / 180);
    for (Vec &p : cloth.points) {
        const Vec d = p - middle;
        p = middle + Vec{d.x, d.y * c - d.z * s, d.y * s + d.z * c};
    }
    return cloth;
}
struct Together {
    std::vector<Flowed> done;
    std::vector<Met> met;
    std::vector<std::vector<Vec>> points; // At the end.
};
// Cloths over surfaces that stand still. What is pinned is held where it is, or has gone so far by a frame.
Together flowTogether(const std::vector<Cloth> &cloths, const std::vector<std::vector<Vec>> &surfaces, int frames, const std::function<Vec(size_t, int)> &gone = {}) {
    Together all;
    all.points.resize(cloths.size());
    std::vector<Flow> flows(cloths.size());
    std::vector<Falling> falling;
    for (size_t i = 0; i < cloths.size(); ++i) {
        flows[i].frames = frames;
        flows[i].at = [&, i](int frame, std::vector<std::vector<Vec>> *next, std::vector<Vec> *pinned) {
            *next = surfaces;
            for (int p : cloths[i].pinned)
                pinned->push_back(cloths[i].points[size_t(p)] + (gone ? gone(i, frame) : Vec{}));
        };
        flows[i].done = [&, i](int, const std::vector<Vec> &points) {
            all.points[i] = points;
            return true;
        };
        falling.push_back({&cloths[i], &surfaces, &flows[i]});
    }
    all.done = flow(falling, {0, -9.81, 0}, &all.met);
    return all;
}
bool same(const std::vector<Vec> &a, const std::vector<Vec> &b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const Vec &p, const Vec &q) { return p.x == q.x && p.y == q.y && p.z == q.z; });
}
std::pair<double, double> heights(const std::vector<Vec> &points) {
    double low = 1e9, high = -1e9;
    for (const Vec &p : points)
        low = std::min(low, p.y), high = std::max(high, p.y);
    return {low, high};
}
// Two that begin in each other, over a ball: all that is looked for in threads, and one number of it.
double tangle() {
    const Together all = flowTogether({sheet(20, 1.2, 0.6), tipped(moved(sheet(16, 0.7, 0.65), {0.2, 0, 0.1}), 30)}, {fineBall({}, 0.4, 24)}, 14);
    double sum = 0;
    for (const auto &points : all.points)
        for (const Vec &p : points)
            sum = 1.01 * sum + p.x + 2 * p.y + 3 * p.z;
    return sum;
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
        const QList<QByteArray> said = other.readAllStandardOutput().split(' ');
        QCOMPARE(said.size(), 2);
        QCOMPARE(said[0].toDouble(), here);
        const double tangled = tangle();
        QCOMPARE(tangle(), tangled);
        QCOMPARE(said[1].toDouble(), tangled);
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

    // One that lands flat doesn't turn, so it gets no new keys to turn by. Without its old ones
    // it stood as it does without keys, and not as it fell.
    void whatDoesNotTurnKeepsTheTurnItHad() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [10, 1, 10]},
            {'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, 2, 0]},
            {'op': 'key', 'object': 'Box', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 45, 0]}, {'frame': 30, 'value': [0, 90, 0]}]},
            {'op': 'simulate', 'object': 'Box', 'from': 1, 'to': 40}])");
        for (int frame : {1, 20, 40}) {
            const SceneObject box = named(shownScene(backend.storedObjects(), frame), "Box");
            const QVector3D way = QQuaternion::fromEulerAngles(box.rotation).rotatedVector({1, 0, 0});
            QVERIFY2(std::abs(std::abs(way.x()) - std::sqrt(0.5f)) < 0.02f, qPrintable(QString("%1: %2").arg(frame).arg(box.rotation.y())));
        }
    }

    // Numbers for all, as the operation's help has it.
    void whatThingsAreMadeOfInNumbers() {
        const char *scene = R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [10, 1, 10]},
            {'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 3, 0]}, {'op': 'simulate', 'object': 'Ball', 'from': 1, 'to': 40, 'made': %1}])";
        QVector<Track> tracks[3];
        const char *made[]{"{'density': 600, 'friction': 0.5, 'bounce': 0.9}", "{'all': {'density': 600, 'friction': 0.5, 'bounce': 0.9}}", "'wood'"};
        for (int i = 0; i < 3; ++i) {
            Backend backend;
            apply(backend, QString(scene).arg(made[i]));
            tracks[i] = named(backend.storedObjects(), "Ball").tracks;
            QVERIFY(!tracks[i].isEmpty());
        }
        QVERIFY(tracks[0] == tracks[1] && !(tracks[0] == tracks[2]));
    }

    // Its pins lie on the pole: the threads beside them were thrown farther with every push.
    void aFlagOnItsPole() {
        Backend backend;
        const QJsonObject said = flowed(apply(backend, R"([{'op': 'add', 'kind': 'cylinder', 'name': 'Pole', 'position': [0, 1.5, 0], 'scale': [0.06, 3, 0.06]},
            {'op': 'add', 'kind': 'plane', 'name': 'Flag', 'position': [0.78, 2.5, 0], 'rotation': [90, 0, 0], 'scale': [1.5, 1, 0.9]},
            {'op': 'cloth', 'object': 'Flag', 'pins': [[[0.03, 2.05, 0], [0.03, 2.95, 0]]], 'wind': [7, 0, 1.5], 'made': 'silk', 'from': 1, 'to': 13}])"));
        const QJsonArray low = said.value("min").toArray(), high = said.value("max").toArray();
        for (int axis = 0; axis < 3; ++axis)
            QVERIFY2(high[axis].toDouble() - low[axis].toDouble() < 2, QJsonDocument(said).toJson().constData());
        QVERIFY2(said.value("stretched").toDouble() < 0.1, QJsonDocument(said).toJson().constData());
    }

    // Linked copies would all have the last one's shape.
    void linkedClothsFallByThemselves() {
        for (const char *way : {"'drape'", "'cloth', 'from': 1, 'to': 8"}) {
            Backend backend;
            apply(backend, (QByteArray(R"([{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.5, 0]},
                {'op': 'add', 'kind': 'plane', 'name': 'One', 'position': [0, 1.05, 0], 'scale': [1.6, 1, 1.6]},
                {'op': 'duplicate', 'object': 'One', 'name': 'Two', 'linked': true, 'offset': [5, 1, 0]},
                {'op': 'duplicate', 'object': 'One', 'name': 'Aside', 'linked': true, 'offset': [9, 1, 0]},
                {'op': )") + way + ", 'objects': ['One', 'Two'], 'detail': 8}]").constData());
            const QVector<SceneObject> all = backend.storedObjects();
            QVERIFY(named(all, "One").meshId != named(all, "Two").meshId);
            QCOMPARE(named(all, "One").meshId, named(all, "Aside").meshId);
        }
    }

    // Done one after the other, the second took the first one's motion from the mesh they share.
    void aLinkedClothLeavesTheOtherItsMotion() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'One', 'position': [0, 2, 0]},
            {'op': 'duplicate', 'object': 'One', 'name': 'Two', 'linked': true, 'offset': [5, 0, 0]},
            {'op': 'duplicate', 'object': 'One', 'name': 'Still', 'linked': true, 'offset': [9, 0, 0]},
            {'op': 'cloth', 'object': 'One', 'from': 1, 'to': 8, 'detail': 8}])");
        const SceneObject before = named(backend.storedObjects(), "One");
        QCOMPARE(before.mesh.shapes.size(), 7);
        const QJsonArray results = apply(backend, "[{'op': 'cloth', 'object': 'Two', 'from': 1, 'to': 5, 'detail': 8, 'wind': [0, 0, 9]}]");
        const SceneObject after = named(backend.storedObjects(), "One");
        QVERIFY(after.mesh == before.mesh && after.tracks == before.tracks);
        QCOMPARE(named(backend.storedObjects(), "Two").mesh.shapes.size(), 4);
        QVERIFY(QString::fromUtf8(QJsonDocument(results).toJson()).contains("goes on moving as cloth"));
        // One that only lies there with the same mesh is no reason to part them.
        apply(backend, "[{'op': 'cloth', 'object': 'One', 'from': 1, 'to': 6, 'detail': 8}]");
        QCOMPARE(named(backend.storedObjects(), "One").meshId, named(backend.storedObjects(), "Still").meshId);
    }

    void drapeForgetsWhatClothDid() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.5, 0]},
            {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 1.05, 0], 'scale': [1.6, 1, 1.6]},
            {'op': 'cloth', 'object': 'Cloth', 'from': 1, 'to': 8, 'detail': 8},
            {'op': 'duplicate', 'object': 'Cloth', 'name': 'Other', 'linked': true, 'offset': [5, 0, 0]}])");
        QVERIFY(!named(backend.storedObjects(), "Cloth").mesh.shapes.isEmpty());
        apply(backend, "[{'op': 'drape', 'object': 'Cloth', 'detail': 8}]");
        const SceneObject cloth = named(backend.storedObjects(), "Cloth");
        QVERIFY(cloth.mesh.shapes.isEmpty() && cloth.tracks.isEmpty() && cloth.rig.shapes.isEmpty());
        QCOMPARE(named(backend.storedObjects(), "Other").mesh.shapes.size(), 7);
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

    // All that hangs over a table's rim pulls at the few threads that go over it. Each keeps its
    // length, and the cloth comes to rest however fine it is.
    void drapedClothKeepsItsLength() {
        constexpr int sides = 32;
        constexpr double radius = 0.6, under = 0.71, upper = 0.75;
        std::vector<Vec> corners;
        for (int i = 0; i < sides; ++i) {
            const auto at = [&](int k, double y) { return Vec{radius * std::cos(k * 2 * M_PI / sides), y, radius * std::sin(k * 2 * M_PI / sides)}; };
            for (const Vec &corner : {Vec{0, upper, 0}, at(i + 1, upper), at(i, upper), Vec{0, under, 0}, at(i, under), at(i + 1, under),
                                      at(i, under), at(i, upper), at(i + 1, upper), at(i, under), at(i + 1, upper), at(i + 1, under)})
                corners.push_back(corner);
        }
        Cloth cloth = sheet(40, 1.6, 0.8);
        cloth.thickness = 0.008;
        const Settled settled = settle(cloth, {corners}, {0, -9.81, 0}, 12);
        QVERIFY(!settled.lost && settled.rests);
        QCOMPARE(settled.through, 0);
        QCOMPARE(settled.crossed, 0);
        double worst = 0, low = 9;
        for (const auto &thread : cloth.threads) {
            const double is = length(settled.points[size_t(thread[0])] - settled.points[size_t(thread[1])]);
            const double was = length(cloth.points[size_t(thread[0])] - cloth.points[size_t(thread[1])]);
            worst = std::max(worst, std::abs(is / was - 1));
        }
        for (const Vec &p : settled.points)
            low = std::min(low, p.y);
        QVERIFY2(worst < 0.015, qPrintable(QString("a thread is off its length by %1").arg(worst)));
        QVERIFY2(low > 0.2 && low < 0.3, qPrintable(QString::number(low)));
    }

    // What slides off an edge whips its corners round: over something of many small faces that
    // was given up as thrown about.
    void slidesOffWhatHasManyFaces() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'cube', 'name': 'Seat', 'position': [0, 1, 0], 'scale': [1, 0.5, 1],
            'modifiers': [{'type': 'bevel', 'width': 0.05, 'segments': 4}, {'type': 'subdivision', 'levels': 4}]}])");
        const SceneObject seat = named(backend.storedObjects(), "Seat");
        const PolyMesh mesh = evaluatedMesh(seat);
        const QMatrix4x4 place = objectTransform(seat);
        std::vector<Vec> corners;
        for (qsizetype f = 0; f < mesh.faces.size(); ++f)
            for (int c = 1; c + 1 < mesh.faces.at(f).size(); ++c)
                for (const int point : {mesh.faces.at(f)[0], mesh.faces.at(f)[c], mesh.faces.at(f)[c + 1]}) {
                    const QVector3D at = place.map(mesh.vertices[point]);
                    corners.push_back({at.x(), at.y(), at.z()});
                }
        Cloth cloth = moved(sheet(64, 1, 1.3), {0.35, 0, 0.3});
        cloth.thickness = 0.0065;
        const Settled settled = settle(cloth, {corners}, {0, -9.81, 0}, 0.5);
        QVERIFY(!settled.lost);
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

    // Where cloths don't meet, each is as it would be by itself, to the last bit; and one that never
    // gets tangled is as it was before cloths could meet.
    void clothThatMeetsNothingIsAsEver() {
        const std::vector<std::vector<Vec>> ball{fineBall({}, 0.4, 24)};
        const Cloth one = sheet(16, 1, 0.45), other = moved(sheet(12, 0.6, 0.45), {0, 1.5, 0});
        const Together alone = flowTogether({one}, ball, 12), above = flowTogether({other}, ball, 12), both = flowTogether({one, other}, ball, 12);
        QVERIFY(same(alone.points[0], both.points[0]));
        QVERIFY(same(above.points[0], both.points[1]));
        QCOMPARE(both.met.size(), size_t(1));
        QCOMPARE(both.met[0].crossedFrom, -1);
        // A sheet on a ball, once a flat thread is held off the curve. A change that
        // moves these has to be looked at: cloth that meets nothing must stay put.
        const std::vector<std::pair<int, Vec>> before{{0, {-0.314864412262, -0.0617014798346, -0.322623273869}}, {40, {-0.33404515788, 0.253291429352, -0.0912537736328}},
            {200, {0.158833605474, 0.26135980581, 0.282194363758}}, {288, {0.339415546855, -0.047709944883, 0.338213474972}}};
        for (const auto &[i, p] : before)
            QVERIFY2(length(alone.points[0][size_t(i)] - p) < 1e-7, qPrintable(QString("%1: %2 %3 %4").arg(i).arg(alone.points[0][size_t(i)].x, 0, 'g', 12).arg(alone.points[0][size_t(i)].y, 0, 'g', 12).arg(alone.points[0][size_t(i)].z, 0, 'g', 12)));
    }

    // Five sheets lie on a table as far from each other as they are thick, and don't stir or creep.
    void manyLayersLieStill() {
        std::vector<Cloth> cloths;
        for (int i = 0; i < 5; ++i) {
            cloths.push_back(moved(sheet(12, 0.6, 0.13 + 0.03 * i), {0.01 * i, 0, 0.007 * i}));
            cloths.back().thickness = 0.01;
        }
        const Together all = flowTogether(cloths, {surfaceOfBox({0.5, 0.1, 0.5})}, 48);
        for (size_t i = 0; i < 5; ++i) {
            const auto [low, high] = heights(all.points[i]);
            const double wanted = 0.105 + 0.01 * double(i);
            QVERIFY2(std::abs(low - wanted) < 1e-3 && std::abs(high - wanted) < 1e-3, qPrintable(QString("%1: %2 to %3").arg(i).arg(low).arg(high)));
            QVERIFY2(all.done[i].fastest < 0.02, qPrintable(QString("%1 goes %2").arg(i).arg(all.done[i].fastest)));
            QVERIFY(length(all.points[i][84] - cloths[i].points[84] - Vec{0, all.points[i][84].y - cloths[i].points[84].y, 0}) < 1e-3);
        }
        for (const Met &one : all.met)
            QCOMPARE(one.crossed, 0);
    }

    // The second falls on the first where that lies in folds, and neither goes through the other at any frame.
    void clothFallsOnClothOverABall() {
        std::vector<Vec> floor = surfaceOfBox({2, 0.1, 2});
        for (Vec &p : floor)
            p.y -= 0.55;
        const Together fell = flowTogether({sheet(20, 1.4, 0.45), moved(sheet(20, 1.4, 0.7), {0.07, 0, 0.03})}, {fineBall({}, 0.4, 24), floor}, 36);
        QCOMPARE(fell.met[0].crossed, 0);
        for (const Flowed &one : fell.done)
            QVERIFY2(one.crossed == 0 && one.through == 0 && one.stretched < 0.1, qPrintable(QString("%1 %2 %3").arg(one.crossed).arg(one.through).arg(one.stretched)));
        QVERIFY(heights(fell.points[1]).second > 0.405);
    }

    void clothsFromTheVerySamePlaceComeApart() {
        const Together all = flowTogether({sheet(16, 0.8, 0.15), sheet(16, 0.8, 0.15)}, {surfaceOfBox({0.3, 0.1, 0.3})}, 36);
        QCOMPARE(all.met[0].crossedAtEnd, 0);
        // The later one is on top of the earlier.
        QVERIFY(all.points[1][144].y > all.points[0][144].y + 0.008);
        for (const Flowed &one : all.done)
            QVERIFY2(!one.lost && one.fastest < 0.5, qPrintable(QString::number(one.fastest)));
    }

    void tangledClothComesOut() {
        // Two sheets through each other in the air.
        const std::vector<Vec> table = surfaceOfBox({0.3, 0.1, 0.3});
        const Together two = flowTogether({sheet(20, 1, 0.55), tipped(moved(sheet(14, 0.5, 0.6), {0.15, 0, 0.05}), 30)}, {table}, 36);
        QCOMPARE(two.met[0].crossedFrom, 0);
        QCOMPARE(two.met[0].crossedAtEnd, 0);
        // One whose end comes back over it and goes down through it.
        Cloth roll = sheet(24, 1, 0.6);
        for (Vec &p : roll.points)
            if (const double along = p.x; along > 0.25)
                p = {0.4 - 0.8 * along, 0.85 - 0.6 * along, p.z};
            else if (along > 0.15)
                p = {0.15 + 0.5 * (along - 0.15), 0.6 + along - 0.15, p.z};
        const Together own = flowTogether({roll}, {table}, 48);
        QVERIFY(own.done[0].crossedFrom >= 0);
        QCOMPARE(own.done[0].crossedAtEnd, 0);
        // And one that begins in a ball.
        const std::vector<Vec> ball = fineBall({}, 0.4, 24);
        const Together in = flowTogether({sheet(12, 0.3, 0.05)}, {ball}, 36);
        for (const Vec &p : in.points[0])
            QVERIFY2(length(p) > 0.39, qPrintable(QString::number(length(p))));
        QVERIFY(!in.done[0].lost);
    }

    // Two curtains hung through each other can't come out: they hang still, and it is told.
    void whatIsHeldInATangleDoesNotShake() {
        Cloth one = tipped(sheet(16, 0.8, 1), 90), other = one;
        for (Vec &p : other.points)
            p = {p.z + 0.02, p.y + 0.05, p.x + 0.03};
        for (int i = 0; i < int(one.points.size()); ++i)
            if (one.points[size_t(i)].y > 1.39)
                one.pinned.push_back(i), other.pinned.push_back(i);
        QCOMPARE(one.pinned.size(), size_t(17));
        const Together all = flowTogether({one, other}, {}, 60);
        QVERIFY(all.met[0].crossedAtEnd > 0);
        for (const Flowed &done : all.done)
            QVERIFY2(!done.lost && done.fastest < 0.02 && done.stretched < 0.1, qPrintable(QString("%1 %2").arg(done.fastest).arg(done.stretched)));
    }

    void whatIsPushedHardStaysWhole() {
        const auto held = [](Cloth cloth) {
            for (int i = 0; i < int(cloth.points.size()); ++i)
                cloth.pinned.push_back(i);
            return cloth;
        };
        const auto hung = [](int across) {
            Cloth cloth = tipped(sheet(across, 0.8, 0.4), 90);
            for (int i = 0; i < int(cloth.points.size()); ++i)
                if (cloth.points[size_t(i)].y > 0.79)
                    cloth.pinned.push_back(i);
            return cloth;
        };
        // A stiff board swung at a curtain at five metres a second doesn't go through it.
        const Together swung = flowTogether({hung(16), held(tipped(moved(sheet(8, 0.3, 0.35), {0.05, 0, -0.2}), 46))}, {}, 16,
                                            [](size_t i, int frame) { return Vec{0, 0, i ? std::min(0.2 * frame, 0.4) : 0}; });
        QCOMPARE(swung.met[0].crossed, 0);
        // One pressed down on a cloth over a ball folds it, and pushes it neither through itself nor away.
        const Together pressed = flowTogether({sheet(24, 1, 0.45), held(sheet(8, 0.2, 0.6))}, {fineBall({0, 0.2, 0}, 0.15, 24), surfaceOfBox({2, 0.001, 2})}, 20,
                                              [](size_t i, int frame) { return Vec{0, i ? -0.02 * std::min(frame, 16) : 0, 0}; });
        QCOMPARE(pressed.met[0].crossedAtEnd, 0);
        QCOMPARE(pressed.done[0].crossedAtEnd, 0);
        // One that pushes close beneath the pins doesn't tear at the threads there.
        const Together beside = flowTogether({hung(16), held(tipped(moved(sheet(6, 0.3, 0.79), {0, 0, -0.1}), 90))}, {}, 36,
                                             [](size_t i, int frame) { return Vec{0, 0, i ? 0.02 * std::min(frame, 6) : 0}; });
        QVERIFY2(beside.done[0].stretched < 0.6, qPrintable(QString::number(beside.done[0].stretched)));
    }

    void oddClothsMeetToo() {
        const std::vector<Vec> table = surfaceOfBox({0.5, 0.1, 0.5});
        // A stamp on a sheet twenty times as large.
        Cloth stamp = moved(sheet(8, 0.05, 0.16), {0.11, 0, 0.07});
        stamp.thickness = 0.001;
        const Together sizes = flowTogether({sheet(16, 1, 0.12), stamp}, {table}, 30);
        QCOMPARE(sizes.met[0].crossed, 0);
        const auto [low, high] = heights(sizes.points[1]);
        QVERIFY2(low > 0.108 && high < 0.125, qPrintable(QString("%1 to %2").arg(low).arg(high)));
        // One held at every point: it stays, and carries the other.
        Cloth held = sheet(12, 0.8, 0.3);
        for (int i = 0; i < int(held.points.size()); ++i)
            held.pinned.push_back(i);
        const Together carried = flowTogether({held, moved(sheet(12, 0.5, 0.35), {0.02, 0, 0.01})}, {table}, 30);
        QVERIFY(same(carried.points[0], held.points));
        QVERIFY(heights(carried.points[1]).first > 0.305);
        // One with no area, and one that is only a line.
        Cloth spot = sheet(6, 0.5, 0.2), line = spot;
        for (Vec &p : spot.points)
            p = {0, 0.2, 0};
        for (Vec &p : line.points)
            p.z = 0;
        for (const Cloth &none : {spot, line}) {
            const Together odd = flowTogether({sheet(12, 0.8, 0.15), none, none}, {table}, 12);
            QVERIFY(!odd.done[0].lost && !odd.done[1].lost);
            for (const auto &points : odd.points)
                for (const Vec &p : points)
                    QVERIFY(std::isfinite(p.x + p.y + p.z) && length(p) < 2);
        }
    }

    void clothsDrapedTogetherLieOnEachOther() {
        const auto draped = [](const char *order) {
            Backend backend;
            apply(backend, R"([{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.45, 0], 'scale': [0.8, 0.1, 0.8]},
                {'op': 'add', 'kind': 'plane', 'name': 'Tablecloth', 'position': [0, 0.52, 0], 'scale': [1.2, 1, 1.2]},
                {'op': 'add', 'kind': 'plane', 'name': 'Napkin', 'position': [0.1, 0.56, 0.05], 'scale': [0.3, 1, 0.3]}])");
            const QJsonArray results = apply(backend, QString("[{'op': 'drape', 'objects': %1, 'detail': 20, 'made': {'Napkin': 'silk', 'all': 'wool'}}]").arg(order));
            return std::make_pair(results.last().toObject(), std::make_pair(pointsAt(backend, "Tablecloth", 1), pointsAt(backend, "Napkin", 1)));
        };
        const auto [said, points] = draped("['Tablecloth', 'Napkin']");
        const QJsonArray all = said.value("draped").toArray();
        QCOMPARE(all.size(), 2);
        for (const QJsonValue &one : all)
            QVERIFY2(one.toObject().value("atRest").toBool() && !one.toObject().contains("throughCloth"), QJsonDocument(all).toJson().constData());
        // Each point of the napkin lies over what is under it there, and close to it.
        QVERIFY(points.second.size() > 100);
        for (const QVector3D &over : points.second) {
            QVector3D under = points.first.first();
            for (const QVector3D &p : points.first)
                if (p.y() > 0.49f && std::hypot(p.x() - over.x(), p.z() - over.z()) < std::hypot(under.x() - over.x(), under.z() - over.z()))
                    under = p;
            QVERIFY2(over.y() > under.y() && over.y() < under.y() + 0.03f, qPrintable(QString("%1 on %2").arg(over.y()).arg(under.y())));
        }
        // The order they are named in is nothing to the result.
        const auto turned = draped("['Napkin', 'Tablecloth']");
        QCOMPARE(turned.second.first, points.first);
        QCOMPARE(turned.second.second, points.second);
    }

    void clothsOfOneOperationPushEachOther() {
        Backend backend;
        // The skirt hangs from the cape's object as its child, and each is pinned by its own points.
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Outer', 'position': [0, 1, 0], 'rotation': [90, 0, 0]},
            {'op': 'add', 'kind': 'plane', 'name': 'Inner', 'position': [0, 1, -0.05], 'rotation': [90, 0, 0]},
            {'op': 'parent', 'object': 'Inner', 'parent': 'Outer'},
            {'op': 'key', 'object': 'Outer', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 1, 0]}, {'frame': 24, 'value': [0, 1, 0.3]}]},
            {'op': 'scene', 'first': 1, 'last': 30}])");
        QString error;
        const QJsonArray results = apply(backend, R"([{'op': 'cloth', 'objects': ['Outer', 'Inner'], 'detail': 12, 'wind': [0, 0, 5],
            'pins': {'Outer': [[[-0.5, 1.5, 0], [0.5, 1.5, 0]]], 'Inner': [[[-0.5, 1.5, -0.05], [0.5, 1.5, -0.05]]]}, 'pinnedTo': {'Inner': 'Outer'}, 'made': {'Inner': 'silk'}}])", &error);
        QVERIFY2(!results.isEmpty(), qPrintable(error));
        const QJsonArray all = results.last().toObject().value("cloth").toArray();
        QCOMPARE(all.size(), 2);
        for (const QJsonValue &one : all) {
            QVERIFY(one.toObject().value("pinned").toInt() > 3);
            QVERIFY2(!one.toObject().contains("throughCloth"), QJsonDocument(all).toJson().constData());
        }
        // The light one behind is blown against the heavier, and stays behind it.
        const QVector<QVector3D> outer = pointsAt(backend, "Outer", 30), inner = pointsAt(backend, "Inner", 30);
        QCOMPARE(outer.size(), inner.size());
        for (int i = 0; i < outer.size(); ++i)
            QVERIFY2(inner[i].z() < outer[i].z() + 0.02f, qPrintable(QString("%1: %2 before %3").arg(i).arg(inner[i].z()).arg(outer[i].z())));
    }

    // What begins in each other is told of: since when, where it was worst, and whether it came out.
    void tangledClothIsToldOf() {
        Backend backend;
        apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Low', 'position': [0, 1, 0]},
            {'op': 'add', 'kind': 'plane', 'name': 'Aslant', 'position': [0.2, 1.05, 0.1], 'rotation': [30, 0, 0], 'scale': [0.5, 1, 0.5]},
            {'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 0.5, 0], 'scale': [0.6, 0.2, 0.6]},
            {'op': 'scene', 'first': 1, 'last': 40}])");
        const QJsonArray results = apply(backend, "[{'op': 'cloth', 'objects': ['Aslant', 'Low'], 'detail': 16}]");
        const QJsonObject said = results.last().toObject();
        for (const QJsonValue &one : said.value("cloth").toArray()) {
            const QJsonObject through = one.toObject().value("throughCloth").toArray().first().toObject();
            QCOMPARE(through.value("object").toString(), one.toObject().value("object").toString() == "Low" ? "Aslant" : "Low");
            QVERIFY(through.value("threads").toInt() > 0);
            QCOMPARE(through.value("from").toInt(), 1);
            QCOMPARE(through.value("atEnd").toInt(), 0);
        }
        QVERIFY2(QJsonDocument(said.value("said").toArray()).toJson().contains("has come out by the end"), QJsonDocument(said).toJson().constData());
    }

    // A point that has gone through an open face belongs on the side it had at the
    // start of that step, and one that sits on the edge is put back. A silk napkin
    // dropped on a wide floor otherwise ends through it.
    void silkDroppedOnAFloorStaysOnTop() {
        const char *ops = R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [3, 1, 3]},
            {'op': 'add', 'kind': 'plane', 'name': 'Napkin', 'position': [0, 1.2, 0], 'scale': [0.36, 1, 0.36]},
            {'op': 'drape', 'object': 'Napkin', 'made': 'silk', 'over': ['Floor'], 'detail': 24}])";
        Backend once, twice;
        const QJsonObject said = draped(apply(once, ops));
        QVERIFY(said.value("atRest").toBool());
        QVERIFY2(!said.contains("throughOthers"), QJsonDocument(said).toJson().constData());
        apply(twice, ops);
        QCOMPARE(pointsAt(once, "Napkin", 1), pointsAt(twice, "Napkin", 1));
    }

    // A surface edge through the middle of a cloth triangle is held out, as a corner
    // would be. A silk napkin over a small floor otherwise hangs through that edge.
    void silkOverASmallFloorDoesNotHangThrough() {
        Backend backend;
        const QJsonObject said = draped(apply(backend, R"([{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [0.28, 1, 0.28]},
            {'op': 'add', 'kind': 'plane', 'name': 'Napkin', 'position': [0.02, 0.08, 0.01], 'scale': [0.55, 1, 0.5]},
            {'op': 'drape', 'object': 'Napkin', 'made': 'silk', 'over': ['Floor'], 'detail': 24}])"));
        QVERIFY(said.value("atRest").toBool());
        QVERIFY2(!said.contains("throughOthers"), QJsonDocument(said).toJson().constData());
    }

    // A pin that lies on an edge of what it hits is a hair inside one face, and the
    // thread from it then counts as through. It is put just outside, or a flag pinned
    // to its pole is said to go through the pole.
    void flagPinnedToItsPoleStaysOut() {
        Backend backend;
        const QJsonObject said = flowed(apply(backend, R"([{'op': 'scene', 'first': 1, 'last': 36, 'fps': 24},
            {'op': 'add', 'kind': 'cylinder', 'name': 'Pole', 'position': [0, 2.5, 0], 'scale': [0.06, 2.2, 0.06]},
            {'op': 'add', 'kind': 'plane', 'name': 'Flag', 'position': [0.78, 2.5, 0], 'rotation': [90, 0, 0], 'scale': [1.5, 1, 0.9]},
            {'op': 'cloth', 'object': 'Flag', 'pins': [[[0.03, 2.05, 0], [0.03, 2.95, 0]]], 'wind': [7, 0, 1.5], 'made': 'silk', 'before': 24, 'over': ['Pole'], 'detail': 24}])"));
        QVERIFY2(!said.contains("throughOthers"), QJsonDocument(said).toJson().constData());
        QCOMPARE(said.value("pinned").toInt(), 17);
    }

    // An intersection that forms in the last steps of a frame is drawn out before it
    // is reported. A cape in a gust otherwise ends the frame tangled in itself.
    void capeInAGustEndsUntangled() {
        Backend backend;
        const QJsonObject said = flowed(apply(backend, R"([{'op': 'scene', 'first': 1, 'last': 48, 'fps': 24},
            {'op': 'add', 'kind': 'cylinder', 'name': 'Body', 'position': [0, 0.9, 0], 'scale': [0.32, 1.55, 0.22]},
            {'op': 'add', 'kind': 'sphere', 'name': 'Head', 'position': [0, 1.8, 0], 'scale': 0.2},
            {'op': 'add', 'kind': 'plane', 'name': 'Cape', 'position': [0, 1.15, -0.3], 'rotation': [85, 0, 0], 'scale': [1.4, 1, 1.5]},
            {'op': 'cloth', 'object': 'Cape', 'detail': 18, 'made': 'silk', 'pins': [[[-0.7, 1.897, -0.365], [0.7, 1.897, -0.365]]], 'wind': [9, 10, 14], 'gust': 0.9, 'before': 36, 'over': ['Body', 'Head']}])"));
        QCOMPARE(said.value("throughItself").toObject().value("atEnd").toInt(), 0);
        QVERIFY(said.value("points").toInt() == 289);
    }

    // Silk on a turned ramp slides off and hangs below the plane, which is where it
    // belongs. Taking it for the front side keeps it moving and puts it through.
    void silkOnATurnedRampComesToRest() {
        const char *ops = R"([{'op': 'add', 'kind': 'plane', 'name': 'Ramp', 'position': [0, 0.4, 0], 'scale': [1.2, 1, 1.2], 'rotation': [20, 0, 12]},
            {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'position': [0, -0.4, 0], 'scale': [5, 1, 5]},
            {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 0.9, 0], 'scale': [0.8, 1, 0.8]},
            {'op': 'drape', 'object': 'Cloth', 'over': ['Ramp', 'Floor'], 'made': 'silk', 'detail': 22}])";
        Backend once, twice;
        const QJsonObject said = draped(apply(once, ops));
        QVERIFY(said.value("atRest").toBool());
        QVERIFY2(!said.contains("throughOthers") && !said.contains("throughItself"), QJsonDocument(said).toJson().constData());
        apply(twice, ops);
        QCOMPARE(pointsAt(once, "Cloth", 1), pointsAt(twice, "Cloth", 1));
    }

    // Points keep their distance, but a flat triangle between them sinks into a
    // round face. Leather over a ball otherwise shows the ball through in dozens of places.
    void leatherOverABallIsNotCalledThrough() {
        Backend backend;
        const QJsonObject said = draped(apply(backend, R"([{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 0.4, 0], 'scale': 0.8},
            {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [4, 1, 4]},
            {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 1, 0], 'scale': [1.6, 1, 1.6]},
            {'op': 'drape', 'object': 'Cloth', 'over': ['Ball', 'Floor'], 'made': 'leather', 'detail': 22}])"));
        QVERIFY(said.value("atRest").toBool());
        QVERIFY2(!said.contains("throughOthers") && !said.contains("throughItself"), QJsonDocument(said).toJson().constData());
    }

    // A cone's tip sits between cloth points. The triangle there has to be held
    // off the tip, or the tip sticks through and the threads cut the sides.
    void silkOverAConeDoesNotLetTheTipThrough() {
        Backend backend;
        const QJsonObject said = draped(apply(backend, R"([{'op': 'add', 'kind': 'cone', 'name': 'Cone', 'position': [0, 0.5, 0], 'scale': 1},
            {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [4, 1, 4]},
            {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 1.2, 0], 'scale': [1.4, 1, 1.4]},
            {'op': 'drape', 'object': 'Cloth', 'over': ['Cone', 'Floor'], 'made': 'silk', 'detail': 26}])"));
        QVERIFY(said.value("atRest").toBool());
        QVERIFY2(!said.contains("throughOthers") && !said.contains("throughItself"), QJsonDocument(said).toJson().constData());
    }

    // How far a point stays off a face goes over from each into the next, and only the
    // point of a cone is held as one. Leather over a small cone otherwise never lies
    // still, and silk over a leaning one is thrown off it and past the floor.
    void clothOverConesLiesStillOnThem() {
        for (const char *ops : {R"([{'op': 'add', 'kind': 'cone', 'name': 'Thing', 'position': [0, 0.5543, 0], 'scale': [0.887, 0.7777, 0.887], 'rotation': [0, 0, 0]},
                    {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [5, 1, 5]},
                    {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0.1392, 1.497, 0], 'scale': [1.4977, 1, 1.396], 'rotation': [0, 26.5713, 0]},
                    {'op': 'drape', 'object': 'Cloth', 'over': ['Thing', 'Floor'], 'made': 'leather', 'detail': 20}])",
                                R"([{'op': 'add', 'kind': 'cone', 'name': 'Thing', 'position': [0, 0.3629, 0], 'scale': [0.4875, 0.5807, 0.4875], 'rotation': [-53.9721, 24.9254, 0]},
                    {'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [5, 1, 5]},
                    {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [-0.1316, 1.0146, 0], 'scale': [1.1762, 1, 0.9217], 'rotation': [0, 17.8904, 0]},
                    {'op': 'drape', 'object': 'Cloth', 'over': ['Thing', 'Floor'], 'made': 'silk', 'detail': 14}])"}) {
            Backend backend;
            const QJsonObject said = draped(apply(backend, ops));
            QVERIFY2(said.value("atRest").toBool(), QJsonDocument(said).toJson().constData());
            QVERIFY2(!said.contains("throughOthers") && !said.contains("throughItself"), QJsonDocument(said).toJson().constData());
            QVERIFY2(said.value("from").toDouble() > -0.01, QJsonDocument(said).toJson().constData());
        }
    }

    // Over a finely divided surface the nearest triangles stand for those in their
    // plane, which halves the time. The cloth lies on it as well as if all of them
    // were looked at. (Not timed here: how long it takes is the machine's affair.)
    void drapeOverAFinelyDividedSurfaceLiesOnIt() {
        Backend backend;
        const QJsonObject said = draped(apply(backend, R"([{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 0.35, 0], 'scale': 0.7, 'modifiers': [{'type': 'subdivision', 'levels': 3}]},
            {'op': 'add', 'kind': 'plane', 'name': 'Cloth', 'position': [0, 0.85, 0], 'scale': [1.1, 1, 1.1]},
            {'op': 'drape', 'object': 'Cloth', 'over': ['Ball'], 'detail': 24}])"));
        QVERIFY(said.value("atRest").toBool());
        QVERIFY2(!said.contains("throughOthers"), QJsonDocument(said).toJson().constData());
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
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'made': {'Sheet': 'silc'}}]").contains("Sheet: \"silc\" is none of"));
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'pins': {'Sheet': 'top'}}]").contains("Sheet: a list of points"));
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'pins': {'Sun': [1]}}]").contains("none of the cloths"));
        QVERIFY(why("[{'op': 'add', 'kind': 'plane', 'name': 'Other'}, {'op': 'cloth', 'objects': ['Sheet', 'Other'], 'detail': 200, 'to': 200}]").contains("too much to work out"));
        QVERIFY(why("[{'op': 'cloth', 'object': 'Sheet', 'detail': 200, 'to': 1900}]").contains("too much to work out"));
        // So thick that each point touches half of the other cloth: that ends, and says where.
        const QString thick = why("[{'op': 'add', 'kind': 'plane', 'name': 'Upper', 'position': [0, 3, 0]}, {'op': 'add', 'kind': 'plane', 'name': 'Under', 'position': [0, 2.9, 0]}, {'op': 'cloth', 'objects': ['Upper', 'Under'], 'detail': 60, 'to': 3, 'thickness': 0.8}]");
        QVERIFY2(thick.contains("more places than can be followed, by frame ") && (thick.contains("Upper") || thick.contains("Under")), qPrintable(thick));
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
        printf("%.17g %.17g", heap(), tangle());
        return 0;
    }
    QCoreApplication app(argc, argv);
    PhysicsTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "physics_tests.moc"
