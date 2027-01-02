// Sculpting: strokes on a mesh, a mesh made anew in even quads or in fewer
// triangles, and the operations an agent does them with.

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <atomic>
#include <cmath>
#include <map>
#include <new>

#include "attributes.h"
#include "backend.h"
#include "keptthreads.h"
#include "livesurface.h"
#include "meshedit.h"
#include "meshes.h"
#include "meshshape.h"
#include "remesh.h"
#include "sceneops.h"
#include "sculpt.h"
#include "slower.h"

namespace {
QString run(Backend &backend, QByteArray ops, QJsonArray *results = nullptr) {
    QJsonArray own;
    QString error;
    int failed = -1;
    const QJsonDocument document = QJsonDocument::fromJson(ops.replace('\'', '"'));
    if (!document.isArray())
        return "not JSON";
    return applyOps(backend, document.array(), results ? results : &own, &error, &failed) ? QString() : error.isEmpty() ? QString("failed") : error;
}

const PolyMesh &meshOf(const Backend &backend, const QString &name) {
    for (const SceneObject &object : backend.storedObjects())
        if (object.name == name)
            return object.mesh;
    static const PolyMesh none;
    return none;
}

// A ball one unit in radius, in rings: rows * rows * 2 points or so.
PolyMesh ball(int rows) {
    PolyMesh mesh;
    const int columns = rows * 2;
    const auto at = [&](int row, int column) { return 1 + (row - 1) * columns + column % columns; };
    mesh.vertices << QVector3D(0, 1, 0);
    for (int row = 1; row < rows; ++row)
        for (int column = 0; column < columns; ++column) {
            const double down = M_PI * row / rows, round = 2 * M_PI * column / columns;
            mesh.vertices << QVector3D(float(std::sin(down) * std::cos(round)), float(std::cos(down)), float(-std::sin(down) * std::sin(round)));
        }
    mesh.vertices << QVector3D(0, -1, 0);
    const int last = int(mesh.vertices.size()) - 1;
    for (int column = 0; column < columns; ++column) {
        mesh.faces << QVector<int>{0, at(1, column), at(1, column + 1)};
        for (int row = 1; row < rows - 1; ++row)
            mesh.faces << QVector<int>{at(row, column), at(row + 1, column), at(row + 1, column + 1), at(row, column + 1)};
        mesh.faces << QVector<int>{at(rows - 1, column), last, at(rows - 1, column + 1)};
    }
    return mesh;
}

// A flat sheet in the ground plane, facing up, from -1 to 1.
PolyMesh sheet(int across) {
    PolyMesh mesh;
    for (int z = 0; z <= across; ++z)
        for (int x = 0; x <= across; ++x)
            mesh.vertices << QVector3D(2.0f * x / across - 1, 0, 2.0f * z / across - 1);
    const auto at = [&](int x, int z) { return z * (across + 1) + x; };
    for (int z = 0; z < across; ++z)
        for (int x = 0; x < across; ++x)
            mesh.faces << QVector<int>{at(x, z), at(x, z + 1), at(x + 1, z + 1), at(x + 1, z)};
    return mesh;
}

// Edges that aren't used once each way: those of a border, or shared by more
// than two faces.
int badEdges(const PolyMesh &mesh) {
    std::map<std::pair<int, int>, int> uses;
    for (const Face face : mesh.faces)
        for (int i = 0; i < face.size(); ++i)
            ++uses[{face[i], face[(i + 1) % face.size()]}];
    int bad = 0;
    for (const auto &[edge, count] : uses) {
        const auto back = uses.find({edge.second, edge.first});
        bad += count != 1 || back == uses.end() || back->second != 1;
    }
    return bad;
}

double volume(const PolyMesh &mesh) {
    double sum = 0;
    for (int f = 0; f < mesh.faces.size(); ++f)
        for (const auto &cut : faceTriangles(mesh, f))
            sum += double(QVector3D::dotProduct(mesh.vertices[cut[0]], QVector3D::crossProduct(mesh.vertices[cut[1]], mesh.vertices[cut[2]]))) / 6;
    return sum;
}

Stroke strokeOf(Brush brush, const QVector<QVector3D> &points, float radius, float amount) {
    Stroke stroke;
    stroke.brush = brush;
    stroke.points = points;
    stroke.radius = radius;
    stroke.amount = amount;
    return stroke;
}

float highest(const PolyMesh &mesh) {
    float most = -1e9f;
    for (const QVector3D &p : mesh.vertices)
        most = std::max(most, p.y());
    return most;
}
} // namespace

class SculptTests : public QObject {
    Q_OBJECT

private slots:
    // What is asked for is what is got: a ridge as high as the amount, whether
    // the line is given by two points or by forty, and nothing beyond the radius.
    void aStrokeIsAsHighAsItsAmount() {
        for (int points : {2, 40}) {
            Sculptor sculptor(sheet(100));
            QVector<QVector3D> line;
            for (int i = 0; i < points; ++i)
                line << QVector3D(-0.5f + float(i) / float(points - 1), 0, 0);
            const auto result = sculptor.apply(strokeOf(Brush::Draw, line, 0.2f, 0.1f));
            QVERIFY(result.ok() && result.points > 100);
            QVERIFY(std::abs(highest(sculptor.mesh()) - 0.1f) < 1e-4f);
            const PolyMesh flat = sheet(100);
            for (qsizetype i = 0; i < flat.vertices.size(); ++i) {
                const QVector3D was = flat.vertices[i], now = sculptor.mesh().vertices[i];
                const float away = (was - QVector3D(std::clamp(was.x(), -0.5f, 0.5f), 0, 0)).length();
                if (away > 0.2001f)
                    QCOMPARE(now, was);
            }
        }
    }

    void everyBrushDoesWhatItSays() {
        const auto roundness = [](const PolyMesh &mesh, const QVector3D &at, float reach) {
            float low = 1e9f, high = -1e9f;
            for (const QVector3D &p : mesh.vertices)
                if ((p - at).length() < reach)
                    low = std::min(low, p.y()), high = std::max(high, p.y());
            return high - low;
        };
        const PolyMesh round = ball(60);
        const QVector3D top(0, 1, 0);
        Sculptor inflated(round), creased(round), flat(round), grabbed(round), pinched(round), rough(round);
        inflated.apply(strokeOf(Brush::Inflate, {top}, 0.4f, -0.1f));
        QVERIFY(std::abs(inflated.mesh().vertices[0].y() - 0.9f) < 1e-3f);
        creased.apply(strokeOf(Brush::Crease, {top}, 0.4f, -0.1f));
        QVERIFY(std::abs(creased.mesh().vertices[0].y() - 0.9f) < 1e-3f);
        flat.apply(strokeOf(Brush::Flatten, {top}, 0.5f, 1));
        QVERIFY(roundness(flat.mesh(), {0, 0.95f, 0}, 0.2f) < roundness(round, top, 0.2f) * 0.5f);
        Stroke grab = strokeOf(Brush::Grab, {top}, 0.4f, 0);
        grab.move = {0.2f, 0.3f, 0};
        grabbed.apply(grab);
        QVERIFY((grabbed.mesh().vertices[0] - QVector3D(0.2f, 1.3f, 0)).length() < 1e-4f);
        const auto within = [&](const PolyMesh &mesh) {
            int count = 0;
            for (const QVector3D &p : mesh.vertices)
                count += (p - top).length() < 0.15f;
            return count;
        };
        pinched.apply(strokeOf(Brush::Pinch, {top}, 0.4f, 1));
        QVERIFY(within(pinched.mesh()) > within(round) * 3 / 2);
        Stroke all = strokeOf(Brush::Rough, {}, 0.3f, 0.1f);
        all.everywhere = true;
        rough.apply(all);
        float low = 2, high = 0;
        for (const QVector3D &p : rough.mesh().vertices)
            low = std::min(low, p.length()), high = std::max(high, p.length());
        QVERIFY2(low > 0.899f && high < 1.101f && high - low > 0.08f, qPrintable(QString("%1 %2").arg(low).arg(high)));
        // And smoothing takes most of that away again, whatever the mesh.
        all.brush = Brush::Smooth, all.amount = 1, all.radius = 0.6f;
        rough.apply(all);
        low = 2, high = 0;
        for (const QVector3D &p : rough.mesh().vertices)
            low = std::min(low, p.length()), high = std::max(high, p.length());
        QVERIFY2(high - low < 0.08f, qPrintable(QString::number(high - low)));
        Sculptor nowhere(round);
        all.brush = Brush::Draw;
        QVERIFY(nowhere.apply(all).error.contains("needs a place"));
    }

    // A sheet's border stays where it is when it is smoothed.
    void smoothingLeavesABorderStraight() {
        Sculptor sculptor(sheet(20));
        Stroke all = strokeOf(Brush::Smooth, {}, 1, 1);
        all.everywhere = true;
        sculptor.apply(all);
        for (qsizetype i = 0; i < 21; ++i)
            QVERIFY(std::abs(sculptor.mesh().vertices[i].z() + 1) < 1e-5f);
    }

    void theFarSideOfAThinThingStays() {
        PolyMesh thin = remeshed(makePrimitive("cube"), 0.03f).mesh;
        for (QVector3D &p : thin.vertices)
            p.setY(p.y() * 0.05f);
        Sculptor sculptor(thin);
        sculptor.apply(strokeOf(Brush::Draw, {{0, 0.025f, 0}}, 0.2f, 0.1f));
        for (qsizetype i = 0; i < thin.vertices.size(); ++i)
            if (thin.vertices[i].y() < -0.024f)
                QCOMPARE(sculptor.mesh().vertices[i], thin.vertices[i]);
        QVERIFY(highest(sculptor.mesh()) > 0.12f);
    }

    void aMaskHolds() {
        Sculptor sculptor(ball(40));
        Stroke mask = strokeOf(Brush::Mask, {{0, 1, 0}}, 0.5f, 1);
        mask.falloff = Falloff::Flat;
        sculptor.apply(mask);
        QCOMPARE(sculptor.mask()[0], 1.0f);
        sculptor.apply(strokeOf(Brush::Draw, {{0, 1, 0}}, 0.8f, 0.2f));
        QCOMPARE(sculptor.mesh().vertices[0], QVector3D(0, 1, 0));
        QVERIFY(sculptor.mesh() != ball(40));
    }

    // Both sides alike, and what is drawn on the middle isn't drawn twice.
    void mirroredStrokesAreAlike() {
        const PolyMesh round = ball(40);
        Sculptor once(round), twice(round), side(round);
        Stroke stroke = strokeOf(Brush::Draw, {{0, 0.2f, -0.98f}, {0, -0.2f, -0.98f}}, 0.3f, 0.1f);
        once.apply(stroke);
        stroke.mirror = 1;
        twice.apply(stroke);
        for (qsizetype i = 0; i < round.vertices.size(); ++i)
            QVERIFY((once.mesh().vertices[i] - twice.mesh().vertices[i]).length() < 1e-5f);
        stroke.points = side.along({{0.3f, 0.2f, -0.9f}, {0.1f, 0.3f, -0.95f}}, 0.3f);
        side.apply(stroke);
        const PolyMesh &made = side.mesh();
        QVERIFY(made != round);
        const int columns = 80;
        for (int row = 1; row < 40; ++row)
            for (int column = 0; column < columns; ++column) {
                const QVector3D a = made.vertices[1 + (row - 1) * columns + column], b = made.vertices[1 + (row - 1) * columns + (columns * 3 / 2 - column) % columns];
                QVERIFY2((a - QVector3D(-b.x(), b.y(), b.z())).length() < 1e-4f, qPrintable(QString("%1 %2").arg(row).arg(column)));
            }
    }

    // The same strokes come to the very same points every time, though the
    // threads never finish in the same order.
    void theResultIsTheSameEachTime() {
        const PolyMesh round = ball(200);
        PolyMesh first;
        for (int time = 0; time < 4; ++time) {
            Sculptor sculptor(round);
            for (Brush brush : {Brush::Draw, Brush::Crease, Brush::Flatten, Brush::Rough, Brush::Smooth}) {
                Stroke stroke = strokeOf(brush, {}, 0.4f, brush == Brush::Smooth ? 0.6f : 0.05f);
                stroke.points = sculptor.along({{0.5f, 0.5f, 0.7f}, {-0.4f, 0.1f, 0.9f}, {-0.9f, -0.3f, 0.3f}}, stroke.radius);
                stroke.mirror = 5;
                sculptor.apply(stroke);
            }
            if (time)
                QVERIFY(sculptor.mesh() == first);
            first = sculptor.mesh();
        }
        const PolyMesh again = remeshed(first, 0.03f).mesh;
        QVERIFY(remeshed(first, 0.03f).mesh == again);
        QVERIFY(simplified(again, 3000).mesh == simplified(again, 3000).mesh);
    }

    // A small stroke on a million points costs what it reaches, not the whole.
    void aStrokeOnAMillionPointsTouchesOnlyWhatItReaches() {
        const PolyMesh round = ball(707);
        QVERIFY(round.vertices.size() > 990000);
        QElapsedTimer timer;
        timer.start();
        Sculptor sculptor(round);
        const double sorted = double(timer.nsecsElapsed()) / 1e6;
        Stroke stroke = strokeOf(Brush::Draw, {{0, 0, 1}}, 0.05f, 0.01f);
        sculptor.apply(stroke); // The first copies the points, which others share.
        double least = 1e9;
        qsizetype reached = 0;
        for (int i = 0; i < 10; ++i) {
            stroke.points = {sculptor.nearest({0.1f * float(i) - 0.5f, 0.2f, 1}).at};
            timer.restart();
            reached = sculptor.apply(stroke).points;
            least = std::min(least, double(timer.nsecsElapsed()) / 1e6);
        }
        qInfo("sorting a million points %.0f ms; then a stroke that reaches %lld of them %.2f ms", sorted, static_cast<long long>(reached), least);
        QVERIFY(reached > 100 && reached < 5000);
        // Passing over a million points takes several times this.
        QVERIFY2(least < std::max(20.0 * slower, sorted / 10), qPrintable(QString::number(least)));
        qsizetype changed = 0;
        for (qsizetype i = 0; i < round.vertices.size(); ++i)
            changed += round.vertices[i] != sculptor.mesh().vertices[i];
        QVERIFY(changed > 0 && changed < 40000);
    }

    // Drawn a place at a time, as by hand, a stroke comes to what it is when all
    // of it is given at once; and one that is given up leaves nothing.
    void aStrokeDrawnBitByBitIsTheSame() {
        const PolyMesh round = ball(60);
        QVector<QVector3D> places;
        QVector<float> pressure;
        for (int i = 0; i < 30; ++i) {
            // Back over itself at the end, and through the mirror's plane.
            const float turn = i < 20 ? 0.09f * float(i) : 0.09f * float(38 - i);
            places << QVector3D(std::sin(turn - 0.6f), 0.2f * std::sin(turn * 4), std::cos(turn - 0.6f)).normalized();
            pressure << 0.3f + 0.7f * float(i) / 29;
        }
        for (int mirror : {0, 1, 7})
            for (const QString &name : brushNames()) {
                Brush brush;
                QVERIFY(brushFromName(name, &brush));
                Stroke stroke;
                stroke.brush = brush;
                stroke.radius = 0.25f;
                stroke.amount = usualAmount(brush, stroke.radius);
                stroke.falloff = usualFalloff(brush);
                stroke.mirror = mirror;
                Sculptor whole(round), drawn(round);
                QVector<float> mask(round.vertices.size(), 0);
                for (qsizetype i = 0; i < mask.size(); i += 7)
                    mask[i] = 0.5f;
                whole.setMask(mask);
                drawn.setMask(mask);
                const bool grab = brush == Brush::Grab;
                const QVector<QVector3D> all = grab ? places.mid(0, 1) : places;
                const QVector<float> pressed = mirror == 1 && !grab ? pressure : QVector<float>();

                drawn.begin(stroke);
                QVector<QVector3D> shown = drawn.shown();
                std::vector<int> gone = drawn.extend(places.mid(5, 1), {}, {0, 1, 0});
                QVERIFY(!gone.empty());
                drawn.abandon();
                QVERIFY(drawn.shown() == round.vertices);
                QVERIFY(drawn.shownMask() == mask);

                drawn.begin(stroke);
                shown = drawn.shown();
                for (int i = 1; i <= 30; ++i) {
                    const auto changed = grab ? drawn.extend(all, {}, {0.01f * float(i), 0.01f * float(i), 0}) : drawn.extend(places.mid(0, i), pressed.mid(0, i));
                    // What it says has moved is all that has.
                    for (int vertex : changed)
                        shown[vertex] = drawn.shown()[vertex];
                    QVERIFY2(shown == drawn.shown(), qPrintable(name));
                }
                for (int vertex : drawn.finish())
                    shown[vertex] = drawn.shown()[vertex];
                QVERIFY(shown == drawn.shown());

                stroke.points = whole.along(all, stroke.radius);
                stroke.pressure = pressuresThrough(all, pressed, stroke.radius / 4);
                stroke.move = grab ? QVector3D(0.01f * float(30), 0.01f * float(30), 0) : QVector3D();
                QVERIFY(whole.apply(stroke).points > 0);
                QVERIFY2(whole.mesh() == drawn.mesh(), qPrintable(QString("%1, mirror %2").arg(name).arg(mirror)));
                QVERIFY(whole.mask() == drawn.mask());
                QVERIFY2(whole.mesh() != round || whole.mask() != mask, qPrintable(QString("%1, mirror %2").arg(name).arg(mirror)));

                // And the next goes on from it, after an undo too.
                drawn.moveTo(round.vertices);
                QVERIFY(drawn.mesh() == round);
                QCOMPARE(drawn.nearest({0, 0, 2}).at, Sculptor(round).nearest({0, 0, 2}).at);
            }
    }

    // Pressed half as hard, half as high.
    void pressureSaysHowMuch() {
        Stroke stroke = strokeOf(Brush::Draw, {{-0.5f, 0, 0}, {0.5f, 0, 0}}, 0.2f, 0.1f);
        stroke.pressure = {0, 1};
        Sculptor sculptor(sheet(100));
        QVERIFY(sculptor.apply(stroke).ok());
        const auto height = [&](int x) { return sculptor.mesh().vertices[50 * 101 + x].y(); };
        QVERIFY2(std::abs(height(50) - 0.05f) < 1e-4f && std::abs(height(75) - 0.1f) < 1e-4f && std::abs(height(25)) < 1e-4f,
                 qPrintable(QString("%1 %2 %3").arg(height(25)).arg(height(50)).arg(height(75))));

        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball'}, {'op': 'remesh', 'object': 'Ball', 'size': 0.03}]"), QString());
        const char *line = "[{'op': 'sculpt', 'object': 'Ball', 'strokes': [{'brush': 'draw', 'radius': 0.2, 'at': [['front', 0, 0], ['front', 0.1, 0]], 'pressure': ";
        QVERIFY(run(backend, QByteArray(line) + "[1]}]}]").contains("one for each place"));
        QVERIFY(run(backend, QByteArray(line) + "[1, 2]}]}]").contains("0 to 1"));
        QCOMPARE(run(backend, QByteArray(line) + "[1, 0.2]}]}]"), QString());
    }

    // A place found beside another is the one found by itself, to the last bit,
    // as the circle under the pointer is drawn from these.
    void nearestBesideAnotherIsTheSame() {
        for (const PolyMesh &mesh : {ball(60), sheet(90), makePrimitive("cube")}) {
            const Sculptor sculptor(mesh);
            Sculptor::Hit last;
            for (int i = 0; i < 2000; ++i) {
                const float turn = 0.05f * float(i);
                // Along points and edges too, where several faces are as near.
                const QVector3D at = i % 3 ? QVector3D(std::sin(turn), 0.4f * std::cos(turn * 0.3f), std::cos(turn)) * (0.8f + 0.1f * float(i % 5)) : mesh.vertices[i * 7 % mesh.vertices.size()];
                const Sculptor::Hit alone = sculptor.nearest(at);
                last = sculptor.nearest(at, last);
                QVERIFY(alone.hits());
                QCOMPARE(last.face, alone.face);
                QVERIFY(last.at == alone.at && last.normal == alone.normal && last.distance == alone.distance);
            }
        }
    }

    // The threads a brush works with are started once, each run is done once,
    // and what one throws comes out here.
    void threadsAreKept() {
        inKeptRuns(mostRuns(), 1, [](qsizetype, qsizetype, int) {});
        const int started = KeptThreads::started();
        QVERIFY(started < mostRuns());
        for (int time = 0; time < 300; ++time) {
            std::vector<int> done(1000);
            inKeptRuns(1000, 10, [&](qsizetype begin, qsizetype end, int) {
                for (qsizetype i = begin; i < end; ++i)
                    ++done[size_t(i)];
            });
            QVERIFY(std::all_of(done.begin(), done.end(), [](int times) { return times == 1; }));
        }
        // From within one another, as they may be from several threads.
        std::atomic<int> sum{0};
        inKeptRuns(8, 1, [&](qsizetype begin, qsizetype end, int) {
            for (qsizetype i = begin; i < end; ++i)
                inKeptRuns(8, 1, [&](qsizetype from, qsizetype to, int) { sum += int(to - from); });
        });
        QCOMPARE(sum.load(), 64);
        QVERIFY_THROWS_EXCEPTION(std::bad_alloc, inKeptRuns(1000, 10, [](qsizetype, qsizetype end, int) {
            if (end == 1000)
                throw std::bad_alloc();
        }));
        Sculptor sculptor(ball(200));
        sculptor.apply(strokeOf(Brush::Draw, {{0, 0, 1}, {0.3f, 0, 1}}, 0.5f, 0.1f));
        QCOMPARE(KeptThreads::started(), started);
    }

    // The first step of a stroke moves its points where they are: what is as
    // large as the mesh has been copied before.
    void theFirstMoveCopiesNothingWhole() {
        const PolyMesh round = ball(100);
        LiveSurface live;
        live.update(round, Shading::Auto);
        live.ready();
        const void *points = live.mesh().vertices.constData(), *positions = live.drawn().positions.constData(), *normals = live.drawn().normals.constData(),
                   *corners = live.drawn().indices.constData();
        std::vector<int> moved{5000, 5001, 5002};
        live.move(moved, [&](int vertex) { return round.vertices[vertex] * 1.3f; });
        QVERIFY(live.drawn().positions.size() > round.vertices.size());
        QVERIFY(live.mesh().vertices.constData() == points && live.drawn().positions.constData() == positions);
        QVERIFY(live.drawn().normals.constData() == normals && live.drawn().indices.constData() == corners);
        // Nor after the mesh it came to is stored and given back.
        PolyMesh after = round;
        for (int vertex : moved)
            after.vertices[vertex] = round.vertices[vertex] * 1.3f;
        QVERIFY(live.update(after, Shading::Auto));
        QVERIFY(live.mesh() == after);
        live.move(moved, [&](int vertex) { return round.vertices[vertex]; });
        QVERIFY(live.mesh().vertices.constData() == points && live.mesh() == round);
    }

    // Smoothing a fine mesh goes over the points some hundred times, with the
    // same few threads from the first to the last.
    void smoothingStartsItsThreadsOnce() {
        Sculptor sculptor(ball(300));
        Stroke stroke = strokeOf(Brush::Smooth, {{0, 0, 1}}, 0.8f, 0.5f);
        QVERIFY(sculptor.apply(stroke).points > 8000);
        QVERIFY2(sculptor.threadsStarted() < mostRuns(), qPrintable(QString::number(sculptor.threadsStarted())));
    }

    // While it is drawn each step costs only what the end of the line reaches.
    void drawingOnAMillionPointsIsQuick() {
        Sculptor sculptor(ball(707));
        for (const QString &name : brushNames()) {
            Stroke stroke;
            brushFromName(name, &stroke.brush);
            stroke.radius = 0.2f;
            stroke.amount = usualAmount(stroke.brush, stroke.radius);
            stroke.falloff = usualFalloff(stroke.brush);
            QElapsedTimer timer;
            timer.start();
            sculptor.begin(stroke);
            const double begun = double(timer.nsecsElapsed()) / 1e6;
            std::vector<double> took;
            QVector<QVector3D> places;
            size_t reached = 0;
            for (int i = 0; i < 40; ++i) {
                const float turn = 0.04f * float(i);
                places << QVector3D(std::sin(turn - 0.6f), 0.3f, std::cos(turn - 0.6f)).normalized();
                timer.restart();
                reached = std::max(reached, sculptor.extend(stroke.brush == Brush::Grab ? places.mid(0, 1) : places, {}, {0, 0.01f * float(i + 1), 0}).size());
                took.push_back(double(timer.nsecsElapsed()) / 1e6);
            }
            timer.restart();
            sculptor.finish();
            const double finished = double(timer.nsecsElapsed()) / 1e6;
            std::sort(took.begin(), took.end());
            qInfo("%-8s begins in %.1f ms, a step that moves up to %zu points %.1f ms, at worst %.1f, ends in %.1f", qPrintable(name), begun, reached,
                  took[took.size() / 2], took.back(), finished);
            QVERIFY2(took[took.size() / 2] < (stroke.brush == Brush::Smooth ? 250 : 50) * slower, qPrintable(name));
        }
    }

    // Every shape comes out as quads alone, closed, and as large as it was.
    void aRemeshIsEvenAndClosed() {
        for (const QString &kind : meshKinds()) {
            if (kind == "plane")
                continue;
            const PolyMesh before = makePrimitive(kind);
            const Remeshed after = remeshed(before, 0.031f);
            QVERIFY2(after.ok(), qPrintable(after.error));
            QVERIFY2(isValidMesh(after.mesh) && badEdges(after.mesh) == 0, qPrintable(kind));
            double shortest = 1e9, longest = 0;
            for (const Face face : after.mesh.faces) {
                QCOMPARE(face.size(), 4);
                double round = 0;
                for (int i = 0; i < 4; ++i)
                    round += double((after.mesh.vertices[face[i]] - after.mesh.vertices[face[(i + 1) % 4]]).length()) / 4;
                shortest = std::min(shortest, round), longest = std::max(longest, round);
            }
            QVERIFY2(shortest > 0.031 * 0.1 && longest < 0.031 * 2, qPrintable(QString("%1: %2 to %3").arg(kind).arg(shortest).arg(longest)));
            QVERIFY2(std::abs(volume(after.mesh) / volume(before) - 1) < 0.03, qPrintable(QString("%1: %2 of %3").arg(kind).arg(volume(after.mesh)).arg(volume(before))));
        }
    }

    // Balls that pass into one another at every angle: no edge has four faces,
    // and what was inside both is gone.
    void overlappingPartsBecomeOne() {
        PolyMesh many;
        for (int i = 0; i < 7; ++i) {
            PolyMesh one = makePrimitive("sphere");
            for (QVector3D &p : one.vertices)
                p = p * (0.5f + 0.07f * float(i)) + QVector3D(std::sin(float(i) * 2.1f), std::cos(float(i) * 1.7f), std::sin(float(i) * 0.9f)) * 0.3f;
            const int from = int(many.vertices.size());
            many.vertices += one.vertices;
            for (const Face face : one.faces) {
                QVector<int> corners = face;
                for (int &corner : corners)
                    corner += from;
                many.faces << corners;
            }
        }
        for (float size : {0.11f, 0.06f, 0.025f}) {
            const Remeshed one = remeshed(many, size);
            QVERIFY2(one.ok(), qPrintable(one.error));
            QCOMPARE(badEdges(one.mesh), 0);
            QVERIFY(volume(one.mesh) < volume(many) * 0.9);
            // One skin: every point can be walked to from the first.
            QVector<int> root(one.mesh.vertices.size());
            for (int i = 0; i < root.size(); ++i)
                root[i] = i;
            const auto find = [&](int v) {
                while (root[v] != v)
                    v = root[v] = root[root[v]];
                return v;
            };
            for (const Face face : one.mesh.faces)
                for (int corner : face)
                    root[find(corner)] = find(face[0]);
            for (int i = 0; i < root.size(); ++i)
                QCOMPARE(find(i), find(0));
        }
    }

    void aRemeshRefusesWhatItCannotDo() {
        const PolyMesh cube = makePrimitive("cube");
        const QString fine = remeshed(cube, 0.0005f).error;
        QVERIFY2(fine.contains("faces") && fine.contains("least size"), qPrintable(fine));
        // The size it names does work.
        const float least = fine.mid(fine.lastIndexOf(' ') + 1).toFloat();
        QVERIFY(least > 0.0005f);
        QVERIFY(!remeshed(cube, least * 0.9f).ok());
        QVERIFY(remeshed(makePrimitive("plane"), 0.05f).error.contains("open sheet"));
        QVERIFY(remeshed(cube, 3).error.contains("coarse"));
        // A cube with its lid off is closed, more or less where the lid was.
        PolyMesh open = cube;
        open.faces.removeLast();
        const Remeshed shut = remeshed(open, 0.05f);
        QVERIFY2(shut.ok(), qPrintable(shut.error));
        QCOMPARE(badEdges(shut.mesh), 0);
        QVERIFY(std::abs(volume(shut.mesh) - 1) < 0.1);
    }

    // Materials, weights and texture coordinates are found again on new faces.
    void valuesComeAlong() {
        PolyMesh round = ball(40);
        Attribute material{"material", AttributeOn::Face, AttributeType::Whole, {}}, weight{"weight:Arm", AttributeOn::Point, AttributeType::Number, {}},
            uv{"uv", AttributeOn::Corner, AttributeType::Vector2, {}}, crease{"crease", AttributeOn::Edge, AttributeType::Number, {}};
        for (int f = 0; f < round.faces.size(); ++f)
            material.values << (faceCenter(round, f).y() > 0 ? 2.0f : 0.0f);
        for (const QVector3D &p : std::as_const(round.vertices))
            weight.values << p.x();
        // Two halves laid out far from one another, as an unwrap does.
        for (int f = 0; f < round.faces.size(); ++f)
            for (int corner : std::as_const(round.faces)[f]) {
                const QVector3D p = round.vertices[corner];
                uv.values << p.x() * 0.2f + (faceCenter(round, f).y() > 0 ? 0.25f : 0.75f) << p.z() * 0.2f + 0.5f;
            }
        crease.values.fill(1, meshEdges(round).size());
        round.attributes = {material, weight, uv, crease};
        for (const Remeshed &made : {remeshed(round, 0.07f), simplified(round, 1500)}) {
            QVERIFY2(made.ok(), qPrintable(made.error));
            QVERIFY(attributesFit(made.mesh));
            QCOMPARE(made.lost, QStringList{"crease"});
            QCOMPARE(made.mesh.attributes.size(), 3);
            const Attribute *materials = attributeNamed(made.mesh, "material"), *weights = attributeNamed(made.mesh, "weight:Arm"), *uvs = attributeNamed(made.mesh, "uv");
            for (qsizetype v = 0; v < made.mesh.vertices.size(); ++v)
                QVERIFY(std::abs(weights->values[v] - made.mesh.vertices[v].x()) < 0.02f);
            qsizetype corner = 0;
            for (int f = 0; f < made.mesh.faces.size(); ++f) {
                const QVector3D middle = faceCenter(made.mesh, f);
                if (std::abs(middle.y()) > 0.1f)
                    QCOMPARE(materials->values[f], middle.y() > 0 ? 2.0f : 0.0f);
                for (int vertex : std::as_const(made.mesh.faces)[f]) {
                    // None is stretched from the one half to the other.
                    const QVector3D p = made.mesh.vertices[vertex];
                    const float u = uvs->values[2 * corner], half = u - p.x() * 0.2f;
                    QVERIFY2(std::abs(half - 0.25f) < 0.04f || std::abs(half - 0.75f) < 0.04f, qPrintable(QString("%1 %2").arg(f).arg(half)));
                    ++corner;
                }
            }
        }
    }

    void aSimplifyKeepsTheShape() {
        const PolyMesh round = ball(80);
        const Remeshed fewer = simplified(round, 800);
        QVERIFY2(fewer.ok(), qPrintable(fewer.error));
        QVERIFY(fewer.mesh.faces.size() <= 800 && fewer.mesh.faces.size() > 780);
        QCOMPARE(badEdges(fewer.mesh), 0);
        for (const QVector3D &p : fewer.mesh.vertices)
            QVERIFY(std::abs(p.length() - 1) < 0.02f);
        // A finely cut cube needs twelve triangles, and its corners stay.
        const Remeshed cube = simplified(subdivideFaces(subdivideFaces(makePrimitive("cube"), {0, 1, 2, 3, 4, 5}), {0, 1, 2, 3, 4, 5, 6, 7}), 12);
        QVERIFY(std::abs(volume(cube.mesh) - 1) < 1e-4);
        // One with a frame round every side, set in, doesn't shrink with its grooves.
        PolyMesh crate = makePrimitive("cube");
        for (int side = 0; side < 6; ++side) {
            crate = extrudeFaces(insetFaces(crate, {side}, 0.08f).mesh, {side}).mesh;
            const Face panel = crate.faces.at(side);
            const QVector3D in = -faceNormal(crate, side) * 0.01f;
            for (const int point : QList<int>(panel.begin(), panel.end()))
                crate.vertices[point] += in;
        }
        const Remeshed few = simplified(crate, 12);
        QVERIFY(few.ok() && badEdges(few.mesh) == 0);
        QVERIFY2(std::abs(volume(few.mesh) / volume(crate) - 1) < 0.01, qPrintable(QString("%1 of %2").arg(volume(few.mesh)).arg(volume(crate))));
        // And a sheet its border.
        const Remeshed flat = simplified(sheet(30), 20);
        float area = 0;
        for (int f = 0; f < flat.mesh.faces.size(); ++f)
            area += QVector3D::crossProduct(flat.mesh.vertices[flat.mesh.faces.at(f)[1]] - flat.mesh.vertices[flat.mesh.faces.at(f)[0]],
                                            flat.mesh.vertices[flat.mesh.faces.at(f)[2]] - flat.mesh.vertices[flat.mesh.faces.at(f)[0]]).length() / 2;
        QVERIFY2(std::abs(area - 4) < 0.01f, qPrintable(QString::number(area)));
        QVERIFY(simplified(round, 1000000).error.contains("no more"));
    }

    // Operations: places named three ways come to the same spot, on an object
    // that is moved, turned and stretched.
    void placesAreFoundAsAPictureShowsThem() {
        for (const char *at : {"['front', 0.1, 0.2]", "[5.1, 2.2, 1]", "['toward', 0.1, 0.2, 0.97]"}) {
            Backend backend;
            QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'scale': 2, 'position': [5, 2, 0], 'rotation': [0, 90, 0]},"
                                  "{'op': 'remesh', 'object': 'Ball', 'size': 0.04}]"), QString());
            const PolyMesh before = meshOf(backend, "Ball");
            QJsonArray results;
            QCOMPARE(run(backend, QByteArray("[{'op': 'sculpt', 'object': 'Ball', 'strokes': [{'brush': 'draw', 'at': ") + at + ", 'radius': 0.3, 'amount': 0.2}]}]", &results), QString());
            QVERIFY(results[0].toObject().value("sculpted").toArray()[0].toObject().value("moved").toInt() > 50);
            const PolyMesh &after = meshOf(backend, "Ball");
            QCOMPARE(after.vertices.size(), before.vertices.size());
            float most = 0;
            QVector3D where;
            for (qsizetype i = 0; i < after.vertices.size(); ++i)
                if (const float moved = (after.vertices[i] - before.vertices[i]).length() * 2; moved > most)
                    most = moved, where = before.vertices[i] * 2;
            QVERIFY2(std::abs(most - 0.2f) < 0.01f, qPrintable(QString::number(most)));
            // Turned a quarter, its own -X is the scene's front.
            QVERIFY2((where - QVector3D(-0.97f, 0.2f, 0.1f)).length() < 0.08f, qPrintable(QString("%1: %2 %3 %4").arg(at).arg(where.x()).arg(where.y()).arg(where.z())));
        }
    }

    void aSculptIsOneStepToUndo() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Rock'}, {'op': 'remesh', 'object': 'Rock', 'size': 0.05}]"), QString());
        const PolyMesh before = meshOf(backend, "Rock");
        QCOMPARE(run(backend, "[{'op': 'sculpt', 'object': 'Rock', 'mirror': 'x', 'strokes': [{'brush': 'rough', 'at': 'all', 'radius': 0.4},"
                              "{'brush': 'flatten', 'at': ['toward', 1, 1, 0], 'radius': 0.4}, {'brush': 'grab', 'at': ['top', 0, 0], 'radius': 0.3, 'move': [0, 0.2, 0]},"
                              "{'brush': 'mask', 'at': ['left', 0, 0], 'radius': 0.3, 'falloff': 'flat'}]}]"), QString());
        QVERIFY(meshOf(backend, "Rock") != before);
        QVERIFY(attributeNamed(meshOf(backend, "Rock"), "sculpt mask"));
        backend.undo();
        QVERIFY(meshOf(backend, "Rock") == before);
        backend.redo();
        // A mask holds in the operations that follow, until it is taken off.
        const PolyMesh masked = meshOf(backend, "Rock");
        QCOMPARE(run(backend, "[{'op': 'sculpt', 'object': 'Rock', 'strokes': [{'brush': 'inflate', 'at': 'all', 'radius': 0.1, 'amount': 0.1}, {'brush': 'mask', 'at': 'all', 'radius': 1, 'amount': -1}]}]"), QString());
        QVERIFY(!attributeNamed(meshOf(backend, "Rock"), "sculpt mask"));
        const Attribute *mask = attributeNamed(masked, "sculpt mask");
        int held = 0;
        for (qsizetype i = 0; i < masked.vertices.size(); ++i)
            if (mask->values[i] == 1) {
                QCOMPARE(meshOf(backend, "Rock").vertices[i], masked.vertices[i]);
                ++held;
            }
        QVERIFY(held > 0);
    }

    // A place is where a look shows it, so keys that turn, move and size it count.
    void aStrokeIsWhereItsKeysShowIt() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball'}, {'op': 'remesh', 'object': 'Ball', 'size': 0.05},"
                              "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'frame': 1, 'value': [5, 0, 0]},"
                              "{'op': 'key', 'object': 'Ball', 'channel': 'rotation', 'frame': 1, 'value': [0, 0, 90]},"
                              "{'op': 'key', 'object': 'Ball', 'channel': 'scale', 'frame': 1, 'value': [2, 2, 2]}]"), QString());
        const PolyMesh before = meshOf(backend, "Ball");
        QCOMPARE(run(backend, "[{'op': 'sculpt', 'object': 'Ball', 'strokes': [{'brush': 'draw', 'at': [5, 1, 0], 'radius': 0.4, 'amount': 0.2}]}]"), QString());
        const PolyMesh after = meshOf(backend, "Ball");
        QVector3D most;
        for (qsizetype i = 0; i < after.vertices.size(); ++i)
            if (const QVector3D by = after.vertices[i] - before.vertices[i]; by.length() > most.length())
                most = by;
        // Turned a quarter about Z, what is up in the scene is its own +X; at twice the size, 0.2 is 0.1.
        QVERIFY2((most - QVector3D(0.1f, 0, 0)).length() < 0.02f, qPrintable(QString("%1 %2 %3").arg(most.x()).arg(most.y()).arg(most.z())));
    }

    // A value that somebody named "mask" is theirs, on whatever it is, and holds nothing still.
    void anAttributeNamedMaskIsLeftAlone() {
        for (const char *on : {"face", "point"}) {
            Backend backend;
            QCOMPARE(run(backend, QByteArray("[{'op': 'add', 'kind': 'sphere', 'name': 'Ball'}, {'op': 'attribute', 'object': 'Ball', 'name': 'mask', 'on': '") + on
                                      + "', 'type': 'number', 'value': 1}]"), QString());
            const PolyMesh before = meshOf(backend, "Ball");
            QCOMPARE(run(backend, "[{'op': 'sculpt', 'object': 'Ball', 'strokes': [{'brush': 'mask', 'at': ['left', 0, 0], 'radius': 0.3},"
                                  "{'brush': 'draw', 'at': ['top', 0, 0], 'radius': 0.4, 'amount': 0.1}]}]"), QString());
            const PolyMesh after = meshOf(backend, "Ball");
            QVERIFY(after.vertices != before.vertices);
            QVERIFY(attributeNamed(after, "mask") && *attributeNamed(after, "mask") == *attributeNamed(before, "mask"));
            QVERIFY(attributeNamed(after, "sculpt mask"));
        }
        Backend backend;
        QVERIFY(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'attribute', 'object': 'Box', 'name': 'sculpt mask', 'on': 'point', 'type': 'number', 'value': 1}]")
                    .contains("another name"));
    }

    // Each refusal says what would do instead.
    void whatCannotBeDoneIsSaidSo() {
        Backend backend;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'add', 'kind': 'point', 'name': 'Lamp'}]"), QString());
        const auto refused = [&](const QByteArray &ops, const QString &has) {
            const QString error = run(backend, ops);
            const bool ok = error.contains(has);
            if (!ok)
                qWarning() << ops << error;
            return ok;
        };
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'draw', 'at': ['front', 0, 0], 'radius': 0.2}]}]", "remesh"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box'}]", "strokes"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Lamp', 'strokes': [{'brush': 'draw', 'at': ['front', 0, 0], 'radius': 0.2}]}]", "no shape"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'drow', 'at': ['front', 0, 0], 'radius': 0.2}]}]", "draw"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'draw', 'at': ['fornt', 0, 0], 'radius': 0.2}]}]", "front"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'draw', 'at': ['front', 3, 0], 'radius': 0.2}]}]", "away from the surface"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'draw', 'at': 'all', 'radius': 0.2}]}]", "needs a place"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'grab', 'at': ['front', 0, 0], 'radius': 0.2}]}]", "move"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'smooth', 'at': 'all', 'radius': 0.2, 'amount': 3}]}]", "share"));
        QVERIFY(refused("[{'op': 'sculpt', 'object': 'Box', 'strokes': [{'brush': 'draw', 'at': [0, 0, 0.5], 'size': 0.2}]}]", "radius"));
        QVERIFY(refused("[{'op': 'remesh', 'object': 'Box', 'size': 0.0001}]", "least size"));
        QVERIFY(refused("[{'op': 'simplify', 'object': 'Box'}]", "faces"));
        QVERIFY(refused("[{'op': 'simplify', 'object': 'Box', 'faces': 100}]", "no more"));
    }

    // Those that share a mesh are sculpted once, and the result says so.
    void aSharedMeshIsSculptedOnce() {
        Backend backend;
        QJsonArray results;
        QCOMPARE(run(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'A'}, {'op': 'duplicate', 'object': 'A', 'name': 'B', 'offset': [2, 0, 0], 'linked': true},"
                              "{'op': 'remesh', 'objects': ['A', 'B'], 'size': 0.05},"
                              "{'op': 'sculpt', 'object': 'A', 'strokes': [{'brush': 'draw', 'at': ['top', 0, 0], 'radius': 0.3, 'amount': 0.2}]}]", &results), QString());
        QVERIFY(meshOf(backend, "A") == meshOf(backend, "B"));
        QCOMPARE(results[3].toObject().value("alsoChanged").toInt(), 1);
        QVERIFY(std::abs(highest(meshOf(backend, "A")) - 0.7f) < 0.01f);
    }
};

QTEST_GUILESS_MAIN(SculptTests)
#include "sculpt_tests.moc"
