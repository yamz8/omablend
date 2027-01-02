// The brushes of sculpt mode, as a person has them: with the mouse, the keys and
// a pen in the real window. What a stroke comes to is held against the operation
// `sculpt`, and what is shown while it is drawn against the mesh drawn whole.

#include "flow.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QOpenGLContext>
#include <QPainter>
#include <QPointingDevice>
#include <QQuickItemGrabResult>
#include <QTabletEvent>
#include <algorithm>
#include <array>
#include <atomic>

#include "attributes.h"
#include "meshgeometry.h"
#include "sceneops.h"
#include "sculptshown.h"
#include "sculpttool.h"
#include "slower.h"
#include "varypictures.h"
#include "viewportgeometry.h"

namespace {
// Where to leave pictures, for looking at them; and the sizes to time besides.
QString s_out;
bool s_draws = false;

QString run(Backend &backend, const QJsonArray &ops) {
    QJsonArray results;
    QString error;
    int failed = -1;
    return applyOps(backend, ops, &results, &error, &failed) ? QString() : error.isEmpty() ? QString("failed") : error;
}
QString run(Backend &backend, QByteArray ops) { return run(backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array()); }

// A ball one unit in radius, in rings: rows * rows * 2 faces.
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

int addBall(Backend &backend, int rows, const QVector3D &position = {}) {
    const int id = backend.add("cube", position);
    backend.setMesh(id, ball(rows));
    backend.select(id);
    return id;
}

const SceneObject &stored(const Backend &backend, int id) {
    for (const SceneObject &object : backend.storedObjects())
        if (object.id == id)
            return object;
    return backend.storedObjects().first();
}

// Every corner a geometry draws, as position, normal and the rest, whatever
// order its vertices are in.
QVector<QVector<float>> cornersOf(const QQuick3DGeometry &geometry) {
    QVector<QVector<float>> corners;
    const QByteArray vertices = geometry.vertexData(), indices = geometry.indexData();
    const auto *index = reinterpret_cast<const quint32 *>(indices.constData());
    for (qsizetype i = 0; i < indices.size() / 4; ++i) {
        const auto *at = reinterpret_cast<const float *>(vertices.constData() + qsizetype(index[i]) * geometry.stride());
        corners << QVector<float>(at, at + geometry.stride() / int(sizeof(float)));
    }
    return corners;
}
QVector<QVector<float>> cornersOf(const MeshGeometry &geometry) {
    QVector<QVector<float>> all = cornersOf(static_cast<const QQuick3DGeometry &>(geometry));
    for (QObject *block : geometry.blocks())
        all += cornersOf(*qobject_cast<QQuick3DGeometry *>(block));
    return all;
}
// Each triangle's three corners, by where they are: a mesh that has changed may
// be drawn in other blocks when it is drawn anew.
QVector<QVector<float>> trianglesOf(const MeshGeometry &geometry) {
    const QVector<QVector<float>> corners = cornersOf(geometry);
    QVector<QVector<float>> triangles;
    for (qsizetype i = 0; i + 2 < corners.size(); i += 3)
        triangles << corners[i].first(3) + corners[i + 1].first(3) + corners[i + 2].first(3) + corners[i].sliced(3) + corners[i + 1].sliced(3) + corners[i + 2].sliced(3);
    std::sort(triangles.begin(), triangles.end());
    return triangles;
}
// The farthest a number of the one is from the other's.
double apart(const QVector<QVector<float>> &a, const QVector<QVector<float>> &b) {
    if (a.size() != b.size())
        return 1e9;
    double most = 0;
    for (qsizetype i = 0; i < a.size(); ++i) {
        if (a[i].size() != b[i].size())
            return 1e9;
        for (qsizetype j = 0; j < a[i].size(); ++j)
            most = std::max(most, double(std::abs(a[i][j] - b[i][j])));
    }
    return most;
}

// A window with a ball in sculpt mode, 640 pixels wide or as said.
struct Bench : Flow {
    int id = -1;
    SculptTool *tool = nullptr;
    bool open(int rows = 60, const QSize &size = {1000, 700}) {
        if (!load())
            return false;
        window->resize(size);
        id = addBall(backend, rows);
        QTest::qWait(50);
        orbit()->view("front");
        orbit()->setTarget({});
        orbit()->setDistance(4);
        key(Qt::Key_Tab, Qt::ControlModifier);
        tool = viewport()->findChild<SculptTool *>("sculpt");
        QTest::qWait(50);
        return tool && backend.sculpting();
    }
    const PolyMesh &mesh() const { return stored(backend, id).mesh; }
    // A drag through these places in the scene.
    void drag(const QVector<QVector3D> &places, Qt::KeyboardModifiers modifiers = {}, bool release = true) {
        QTest::mouseMove(window, at(places.first()));
        QTest::mousePress(window, Qt::LeftButton, modifiers, at(places.first()));
        for (qsizetype i = 1; i < places.size(); ++i)
            for (int step = 1; step <= 6; ++step)
                QTest::mouseMove(window, at(places[i - 1] + (places[i] - places[i - 1]) * float(step) / 6));
        if (release)
            QTest::mouseRelease(window, Qt::LeftButton, modifiers, at(places.last()));
    }
};
void keep(Flow &w, const QString &name) {
    QTest::qWait(400);
    const auto grab = w.window->contentItem()->grabToImage();
    QVERIFY(QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000));
    // What is behind the items is the window's, not theirs.
    QImage picture(grab->image().size(), QImage::Format_RGB32);
    picture.fill(w.theme.property("background").value<QColor>());
    QPainter(&picture).drawImage(0, 0, grab->image());
    picture.save(s_out + "/" + name + ".png");
}
const QVector<QVector3D> across{{-0.4f, 0.1f, 0.9f}, {0.1f, 0.3f, 0.95f}, {0.4f, -0.1f, 0.9f}};
} // namespace

class BrushesTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        QGuiApplication::setQuitOnLastWindowClosed(false);
        s_out = qEnvironmentVariable("BRUSHES_OUT");
    }

    // In from the objects, in from edit mode, and out; only one at a time, and
    // only where there is a surface.
    void theModeStandsBesideTheOthers() {
        Flow w;
        QVERIFY(w.load());
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QVERIFY(!w.backend.sculpting());
        w.backend.add("sun", {0, 3, 0});
        w.backend.setSculpting(true);
        QVERIFY(!w.backend.sculpting() && !w.backend.editing());

        addBall(w.backend, 20);
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QVERIFY(w.backend.sculpting() && w.backend.editing());
        QVERIFY(w.text("statusMode").contains("Draw"));
        QVERIFY(w.item("sculptInfo")->isVisible() && !w.item("editInfo")->isVisible());
        w.key(Qt::Key_Tab);
        QVERIFY(!w.backend.sculpting() && !w.backend.editing());
        w.key(Qt::Key_Tab);
        QVERIFY(w.backend.editing() && !w.backend.sculpting());
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QVERIFY(w.backend.sculpting());
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QVERIFY(!w.backend.editing());

        w.click(w.item("toolSculpt"));
        QVERIFY(w.backend.sculpting());
        // Another object chosen, or this one gone, ends it.
        w.backend.add("cube", {3, 0, 0});
        QVERIFY(!w.backend.sculpting());
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        w.backend.removeSelected();
        QVERIFY(!w.backend.sculpting());
        QVERIFY(w.clean());
    }

    // Every brush, by its key and a drag: one step, and the very mesh that the
    // operation makes of the same stroke.
    void aStrokeIsWhatTheOperationMakesOfIt_data() {
        QTest::addColumn<QString>("brush");
        QTest::addColumn<int>("key");
        QTest::addColumn<bool>("shift");
        QTest::addColumn<QString>("mirror");
        QTest::addColumn<bool>("invert");
        QTest::newRow("draw") << "draw" << int(Qt::Key_X) << false << "" << false;
        QTest::newRow("draw, carving, both sides") << "draw" << int(Qt::Key_X) << false << "x" << true;
        QTest::newRow("inflate") << "inflate" << int(Qt::Key_I) << false << "" << false;
        QTest::newRow("crease") << "crease" << int(Qt::Key_C) << true << "y" << true;
        QTest::newRow("grab") << "grab" << int(Qt::Key_G) << false << "x" << false;
        QTest::newRow("smooth") << "smooth" << int(Qt::Key_S) << false << "" << false;
        QTest::newRow("flatten") << "flatten" << int(Qt::Key_T) << true << "" << false;
        QTest::newRow("pinch") << "pinch" << int(Qt::Key_P) << false << "xy" << false;
        QTest::newRow("rough") << "rough" << int(Qt::Key_R) << false << "" << false;
        QTest::newRow("mask") << "mask" << int(Qt::Key_M) << false << "x" << false;
    }
    void aStrokeIsWhatTheOperationMakesOfIt() {
        QFETCH(QString, brush);
        QFETCH(int, key);
        QFETCH(bool, shift);
        QFETCH(QString, mirror);
        QFETCH(bool, invert);
        Bench w;
        QVERIFY(w.open());
        w.key(Qt::Key(key), shift ? Qt::ShiftModifier : Qt::NoModifier);
        QCOMPARE(w.tool->brush(), brush);
        w.tool->setMirror(mirror);
        const PolyMesh before = w.mesh();
        const int steps = undoSteps(w.backend);
        w.backend.setSculpting(true);

        w.drag(across, invert ? Qt::ControlModifier : Qt::NoModifier, false);
        // Nothing is stored until it ends, though it shows.
        QVERIFY(w.tool->stroking());
        QVERIFY(w.mesh() == before);
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, w.at(across.last()));
        QVERIFY(!w.tool->stroking());
        const PolyMesh after = w.mesh();
        QVERIFY(after != before);

        Backend other;
        const int id = addBall(other, 60);
        const QJsonObject op{{"op", "sculpt"}, {"object", stored(other, id).name}, {"mirror", mirror}, {"strokes", QJsonArray{w.tool->lastStroke()}}};
        QJsonObject said = op;
        if (mirror.isEmpty())
            said.remove("mirror");
        QCOMPARE(run(other, QJsonArray{said}), QString());
        const PolyMesh made = stored(other, id).mesh;
        QCOMPARE(made.vertices.size(), after.vertices.size());
        for (qsizetype i = 0; i < made.vertices.size(); ++i)
            QVERIFY2((made.vertices[i] - after.vertices[i]).length() < 1e-5f, qPrintable(QString::number(i)));
        const QVector<float> held = maskOf(made), shown = maskOf(after);
        for (qsizetype i = 0; i < std::max(held.size(), shown.size()); ++i)
            QVERIFY(std::abs(held.value(i) - shown.value(i)) < 1e-5f);

        // One step back and one forth.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.mesh() == before);
        QVERIFY(w.backend.sculpting());
        w.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(w.mesh() == after);
        QCOMPARE(undoSteps(w.backend), steps + 1);
        QVERIFY(w.clean());
    }

    // Turned, moved and stretched, it is still the same stroke.
    void anObjectThatIsTurnedAndStretched() {
        Bench w;
        QVERIFY(w.open());
        const char *place = "[{'op': 'set', 'object': 0, 'position': [0.3, 0.2, 0.1], 'rotation': [20, 30, 40], 'scale': [1, 0.7, 1.3]}]";
        QCOMPARE(run(w.backend, QByteArray(place)), QString());
        w.backend.setSculpting(true);
        QTest::qWait(50);
        const PolyMesh before = w.mesh();
        w.drag({{0.1f, 0.2f, 1}, {0.4f, 0.4f, 1}});
        QVERIFY(w.mesh() != before);
        Backend other;
        const int id = addBall(other, 60);
        QCOMPARE(run(other, QByteArray(place)), QString());
        QCOMPARE(run(other, QJsonArray{QJsonObject{{"op", "sculpt"}, {"object", 0}, {"strokes", QJsonArray{w.tool->lastStroke()}}}}), QString());
        float most = 0;
        for (qsizetype i = 0; i < before.vertices.size(); ++i)
            most = std::max(most, (stored(other, id).mesh.vertices[i] - w.mesh().vertices[i]).length());
        QVERIFY2(most < 1e-4f, qPrintable(QString::number(double(most))));
        QVERIFY(w.clean());
    }

    // Shift smooths whatever the brush, and Ctrl turns it round.
    void theKeysHeldChangeTheBrush() {
        Bench w;
        QVERIFY(w.open());
        w.drag({{0, 0, 1}, {0.1f, 0, 1}});
        QCOMPARE(w.tool->lastStroke().value("brush").toString(), QString("draw"));
        QVERIFY(w.tool->lastStroke().value("amount").toDouble() > 0);
        w.drag({{0, 0, 1}, {0.1f, 0, 1}}, Qt::ControlModifier);
        QVERIFY(w.tool->lastStroke().value("amount").toDouble() < 0);
        w.drag({{0, 0, 1}, {0.1f, 0, 1}}, Qt::ShiftModifier);
        QCOMPARE(w.tool->lastStroke().value("brush").toString(), QString("smooth"));
        QCOMPARE(w.tool->brush(), QString("draw"));
        // The pointer moves on with nothing held, and it is the brush again.
        QTest::mouseMove(w.window, w.at({0.2f, 0, 1}));
        QCOMPARE(w.tool->working(), QString("draw"));
    }

    // F drags out the size and Shift+F the strength, a click keeping it and
    // Escape putting it back; nothing of it is a step.
    void sizeAndStrengthAreDraggedOut() {
        Bench w;
        QVERIFY(w.open());
        const int steps = undoSteps(w.backend);
        w.backend.setSculpting(true);
        const QPoint start = w.at({0, 0, 1});
        QTest::mouseMove(w.window, start);
        QCOMPARE(w.tool->size(), 50.0);
        w.key(Qt::Key_F);
        QCOMPARE(w.tool->adjusting(), QString("size"));
        QTest::mouseMove(w.window, start + QPoint(30, 0));
        QCOMPARE(w.tool->size(), 80.0);
        w.key(Qt::Key_Escape);
        QCOMPARE(w.tool->size(), 50.0);
        QCOMPARE(w.tool->adjusting(), QString());

        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_F);
        QTest::mouseMove(w.window, start - QPoint(20, 0));
        const PolyMesh before = w.mesh();
        QTest::mouseClick(w.window, Qt::LeftButton, {}, start - QPoint(20, 0));
        QCOMPARE(w.tool->size(), 30.0);
        QCOMPARE(w.tool->adjusting(), QString());
        QVERIFY(w.mesh() == before);

        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_F, Qt::ShiftModifier);
        QCOMPARE(w.tool->adjusting(), QString("strength"));
        QVERIFY(w.text("statusNotice").contains("strength"));
        QTest::mouseMove(w.window, start + QPoint(50, 0));
        QCOMPARE(w.tool->strength(), 0.75);
        w.key(Qt::Key_Return);
        QCOMPARE(w.tool->strength(), 0.75);
        // Each brush has its own.
        w.key(Qt::Key_I);
        QCOMPARE(w.tool->strength(), 0.5);
        w.key(Qt::Key_X);
        QCOMPARE(w.tool->strength(), 0.75);
        QCOMPARE(undoSteps(w.backend), steps);
        QVERIFY(w.clean());
    }

    // Escape, Ctrl+Z, the other button and a dialog each take back a stroke that
    // is still being drawn, and the rest of the drag does nothing.
    void aStrokeIsGivenUp() {
        Bench w;
        QVERIFY(w.open());
        const PolyMesh before = w.mesh();
        const auto kept = [&] {
            const bool ended = !w.tool->stroking();
            QTest::mouseMove(w.window, w.at({-0.3f, -0.3f, 0.9f}));
            QTest::mouseRelease(w.window, Qt::LeftButton, {}, w.at({-0.3f, -0.3f, 0.9f}));
            return ended && w.mesh() == before && w.backend.sculpting();
        };
        const int steps = undoSteps(w.backend);
        w.backend.setSculpting(true);
        w.drag(across, {}, false);
        w.key(Qt::Key_Escape);
        QVERIFY(kept());
        w.drag(across, {}, false);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(kept());
        w.drag(across, {}, false);
        QTest::mousePress(w.window, Qt::RightButton, {}, w.at(across.last()));
        QTest::mouseRelease(w.window, Qt::RightButton, {}, w.at(across.last()));
        QVERIFY(kept());
        // And something else changing the scene meanwhile.
        w.drag(across, {}, false);
        w.backend.rename(w.id, "Other");
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, w.at(across.last()));
        QCOMPARE(undoSteps(w.backend), steps + 1);
        w.backend.setSculpting(true);
        QVERIFY(w.mesh() == before);
        // And the next stroke is as good as the first.
        w.drag(across);
        QVERIFY(w.mesh() != before);
        QVERIFY(w.clean());
    }

    // Beside the object a drag turns the view, and the circle lies on the
    // surface or is plain.
    void besideTheObjectTheViewTurns() {
        Bench w;
        QVERIFY(w.open());
        const PolyMesh before = w.mesh();
        const double yaw = w.orbit()->yaw();
        const QPoint beside = w.at({1.6f, 0, 0});
        QTest::mouseMove(w.window, beside);
        w.tool->bringUpToDate();
        QVERIFY(!w.tool->onSurface() && !w.tool->ring().isEmpty());
        QTest::mousePress(w.window, Qt::LeftButton, {}, beside);
        QTest::mouseMove(w.window, beside + QPoint(40, 0));
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, beside + QPoint(40, 0));
        QVERIFY(w.orbit()->yaw() != yaw);
        QVERIFY(w.mesh() == before);
        w.orbit()->view("front");

        QTest::mouseMove(w.window, w.at({0.7f, 0, 0.7f}));
        w.tool->bringUpToDate();
        QVERIFY(w.tool->onSurface());
        // Seen from the side the circle is narrower than it is tall.
        double left = 1e9, right = -1e9, top = 1e9, bottom = -1e9;
        for (const QVariant &one : w.tool->ring()) {
            const QPointF at = one.toPointF();
            left = std::min(left, at.x()), right = std::max(right, at.x()), top = std::min(top, at.y()), bottom = std::max(bottom, at.y());
        }
        QVERIFY2(right - left < 0.85 * (bottom - top), qPrintable(QString("%1 by %2").arg(right - left).arg(bottom - top)));
        QVERIFY(std::abs(bottom - top - 100) < 15);
    }

    // What is drawn while a stroke goes on is the mesh as it then is, drawn whole:
    // the places, the normals, the texture's and what the mask darkens. In one
    // piece and in blocks.
    void whatIsShownIsTheMesh_data() {
        QTest::addColumn<int>("rows");
        QTest::addColumn<QString>("shading");
        QTest::addColumn<bool>("stretched");
        QTest::addColumn<bool>("blocks");
        QTest::newRow("small, smooth") << 60 << "smooth" << false << false;
        QTest::newRow("small, flat, stretched") << 60 << "flat" << true << false;
        QTest::newRow("in blocks") << 150 << "auto" << false << true;
        // Its strokes change enough to be worked out on several threads.
        QTest::newRow("large, flat") << 250 << "flat" << false << false;
    }
    void whatIsShownIsTheMesh() {
        QFETCH(int, rows);
        QFETCH(QString, shading);
        QFETCH(bool, stretched);
        QFETCH(bool, blocks);
        Backend backend;
        const int id = addBall(backend, rows);
        if (stretched)
            backend.setTransform(id, {}, {}, {1.2f, 0.8f, 1});
        OrbitCamera camera;
        camera.setViewWidth(800);
        camera.setViewHeight(600);
        camera.setTarget({});
        camera.setDistance(4);
        SculptTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        backend.setSculpting(true);
        const auto dress = [&](MeshGeometry &geometry) {
            geometry.setInBlocks(blocks);
            geometry.setShading(shading);
            geometry.setObjectScale(stored(backend, id).scale);
            geometry.setBrushes(&tool);
            geometry.setMesh(QVariant::fromValue(stored(backend, id).mesh));
        };
        MeshGeometry shown;
        dress(shown);
        QCOMPARE(shown.blocks().isEmpty(), !blocks);
        const auto matches = [&] {
            MeshGeometry whole;
            dress(whole);
            return apart(cornersOf(shown), cornersOf(whole));
        };
        for (const QString &brush : tool.brushes()) {
            tool.setBrush(brush);
            QVERIFY(tool.press({380, 280}));
            for (int i = 0; i < 12; ++i) {
                tool.move({380.0 + 9 * i, 280.0 + 5 * i});
                tool.bringUpToDate();
            }
            const auto during = cornersOf(shown);
            tool.release();
            shown.setMesh(QVariant::fromValue(stored(backend, id).mesh));
            const double off = matches();
            QVERIFY2(off < 2e-3, qPrintable(QString("%1: %2").arg(brush).arg(off)));
            // Smoothing is shown nearly, until it ends.
            if (brush != "smooth")
                QVERIFY2(apart(during, cornersOf(shown)) < 2e-3, qPrintable(brush));
        }
        for (int i = 0; i < 5; ++i) {
            backend.undo();
            shown.setMesh(QVariant::fromValue(stored(backend, id).mesh));
            tool.bringUpToDate();
        }
        QVERIFY(matches() < 2e-3);
    }

    // A position on the border of blocks is looked for in those it is in, two or
    // a few, and not in every one there is.
    void aChangeIsLookedForWhereItIs() {
        Backend backend;
        const int id = addBall(backend, 250);
        OrbitCamera camera;
        camera.setViewWidth(800);
        camera.setViewHeight(600);
        camera.setTarget({});
        camera.setDistance(4);
        camera.view("front");
        SculptTool tool;
        tool.setCamera(&camera);
        tool.setScene(&backend);
        backend.setSculpting(true);
        MeshGeometry shown;
        shown.setInBlocks(true);
        shown.setBrushes(&tool);
        shown.setMesh(QVariant::fromValue(stored(backend, id).mesh));
        QVERIFY(shown.blocks().size() >= 8);
        qint64 told = 0;
        connect(&tool, &SculptTool::shifted, this, [&](const std::vector<int> &vertices) { told += qint64(vertices.size()); });
        // Over the middle, where blocks meet: there are two across, or more.
        QVERIFY(tool.press({380, 280}));
        for (int i = 0; i < 12; ++i) {
            tool.move({380.0 + 4 * i, 280.0 + 4 * i});
            tool.bringUpToDate();
        }
        tool.release();
        QVERIFY2(told > 1000 && shown.blocksSearched() > 0, qPrintable(QString("%1 for %2 points").arg(shown.blocksSearched()).arg(told)));
        QVERIFY2(shown.blocksSearched() < 2 * told, qPrintable(QString("%1 for %2 points").arg(shown.blocksSearched()).arg(told)));
    }

    // Where the surface bends its faces are cut along their other diagonal, and
    // where it creases it gets more positions. Neither has a block put together
    // anew from all its triangles, mirrored or not.
    void aBendIsOnlyPatched() {
        for (float side : {1.0f, -1.0f}) {
            Backend backend;
            const int id = addBall(backend, 250);
            backend.setTransform(id, {}, {}, {side, 1, 1});
            OrbitCamera camera;
            camera.setViewWidth(800);
            camera.setViewHeight(600);
            camera.setTarget({});
            camera.setDistance(4);
            SculptTool tool;
            tool.setCamera(&camera);
            tool.setScene(&backend);
            backend.setSculpting(true);
            const auto dress = [&](MeshGeometry &geometry) {
                geometry.setInBlocks(true);
                geometry.setShading("auto");
                geometry.setObjectScale(stored(backend, id).scale);
                geometry.setBrushes(&tool);
                geometry.setMesh(QVariant::fromValue(stored(backend, id).mesh));
            };
            MeshGeometry shown;
            dress(shown);
            const auto size = [&] {
                qsizetype bytes = 0;
                for (QObject *block : shown.blocks())
                    bytes += qobject_cast<QQuick3DGeometry *>(block)->vertexData().size();
                return bytes;
            };
            const auto corners = [&] {
                QVector<QByteArray> all;
                for (QObject *block : shown.blocks())
                    all << qobject_cast<QQuick3DGeometry *>(block)->indexData();
                return all;
            };
            const qint64 filled = shown.blocksFilled();
            QCOMPARE(filled, qint64(shown.blocks().size()));
            const qsizetype before = size();
            const QVector<QByteArray> cut = corners();
            tool.setBrush("grab");
            QVERIFY(tool.press({400, 300}));
            for (int i = 1; i <= 12; ++i) {
                tool.move({400.0 + 12 * i, 300.0 + 5 * i});
                tool.bringUpToDate();
            }
            QVERIFY(corners() != cut);
            QVERIFY2(size() > before, "nothing was creased");
            QCOMPARE(shown.blocksFilled(), filled);
            tool.release();
            shown.setMesh(QVariant::fromValue(stored(backend, id).mesh));
            MeshGeometry whole;
            dress(whole);
            const double off = apart(trianglesOf(shown), trianglesOf(whole));
            QVERIFY2(off < 2e-3, qPrintable(QString::number(off)));
        }
    }

    // However many triangles there are, each block is one more thing to draw in
    // every frame.
    void aVeryLargeMeshIsInFewBlocks() {
        MeshGeometry shown;
        shown.setInBlocks(true);
        shown.setMesh(QVariant::fromValue(ball(600)));
        QVERIFY2(shown.blocks().size() >= 8 && shown.blocks().size() <= 64, qPrintable(QString::number(shown.blocks().size())));
    }

    // The end of a stroke, and its undoing, are told to many that each ask what
    // is another. The first of them goes through the points to find it.
    void whatChangedIsFoundOnce() {
        Bench w;
        QVERIFY(w.open());
        w.drag(across);
        const PolyMesh after = w.mesh();
        const qint64 before = pointsCompared();
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.mesh().vertices != after.vertices);
        const qint64 compared = pointsCompared() - before;
        QVERIFY2(compared < 2 * after.vertices.size(), qPrintable(QString("%1 compared, of %2").arg(compared).arg(after.vertices.size())));
        QVERIFY(w.clean());
    }

    // A stroke is for the view it is drawn in. The pictures of the variants, which
    // are not open, hold no mesh to follow it with.
    void whatIsNotSeenDoesNotFollow() {
        Bench w;
        QVERIFY(w.open());
        w.drag(across);
        auto *variants = w.window->findChild<QObject *>("variantsView");
        QVERIFY(variants);
        auto *inside = variants->property("contentItem").value<QQuickItem *>();
        QVERIFY(inside);
        QQuickItem *cell = ::item(inside, "variantCell0");
        QVERIFY(cell);
        QCOMPARE(cell->findChildren<MeshGeometry *>().size(), 0);
        QVERIFY(w.clean());
    }
    void aHiddenSelectionBoxIsNotMeasured() {
        Bench w;
        QVERIFY(w.open());
        w.drag(across);
        for (SelectionBoxGeometry *box : w.window->findChildren<SelectionBoxGeometry *>())
            QVERIFY(box->mesh().value<PolyMesh>().vertices.isEmpty());
        // And it is there again once the brushes are put away.
        w.key(Qt::Key_Tab);
        bool boxed = false;
        for (SelectionBoxGeometry *box : w.window->findChildren<SelectionBoxGeometry *>())
            boxed |= box->mesh().value<PolyMesh>() == w.mesh();
        QVERIFY(boxed);
        QVERIFY(w.clean());
    }

    // How large an object is in the picture is asked for the pictures of what
    // varies alone: where nothing does, no point is looked at.
    void whatDoesNotVaryIsNotMeasured() {
        Bench w;
        QVERIFY(w.open());
        w.backend.noteVaryView(1000, 700, {0, 0, 4}, {}, 50, 0);
        const qint64 before = footprintWork();
        w.drag(across);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(footprintWork() - before, 0);
        // What does is, by its points.
        QCOMPARE(run(w.backend, "[{'op': 'set', 'object': 0, 'vary': [{'where': 'up', 'color': '#ff8800'}]}]"), QString());
        QTRY_VERIFY(footprintWork() - before >= w.mesh().vertices.size());
    }

    // What sculpting an object with more to it does, and that the panel says so.
    void objectsWithMoreToThem() {
        Bench w;
        QVERIFY(w.open());
        w.key(Qt::Key_Tab);
        QCOMPARE(run(w.backend, "[{'op': 'modifier', 'object': 0, 'type': 'mirror'}]"), QString());
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QTRY_VERIFY(w.item("sculptNote_modifiers"));
        const auto shownFaces = [&] { return w.backend.data(w.backend.index(0), Backend::MeshRole).value<PolyMesh>().faces.size(); };
        QCOMPARE(shownFaces(), w.mesh().faces.size());
        w.drag(across);
        QCOMPARE(stored(w.backend, w.id).modifiers.size(), 1);
        w.key(Qt::Key_Tab);
        QVERIFY(shownFaces() > w.mesh().faces.size());

        // One that shares its mesh: they change together.
        w.backend.duplicateSelected(true);
        const int other = w.backend.selectedId();
        w.backend.select(w.id);
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        w.drag(across);
        QVERIFY(stored(w.backend, other).mesh == w.mesh());
        QVERIFY(w.item("sharingText")->isVisible());

        // Words become a mesh with the first stroke, which one step takes back.
        w.key(Qt::Key_Tab);
        const int words = w.backend.add("text", {0, 0, 0});
        QVERIFY(stored(w.backend, words).mesh.text);
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QVERIFY(w.backend.sculpting());
        QTRY_VERIFY(w.item("sculptNote_text"));
        QVERIFY(w.clean());
    }

    // One that bones move is sculpted as it was before they did, keeps its
    // weights, and is moved by them again afterwards.
    void anObjectWithBones() {
        Bench w;
        QVERIFY(w.open());
        w.key(Qt::Key_Tab);
        QCOMPARE(run(w.backend, "[{'op': 'set', 'object': 0, 'name': 'Arm'},"
                                "{'op': 'skeleton', 'bones': [{'name': 'Lower', 'head': [0, -1, 0], 'tail': [0, 0, 0]}, {'name': 'Upper', 'parent': 'Lower', 'tail': [0, 1, 0]}]},"
                                "{'op': 'skin', 'object': 'Arm', 'root': 'Lower'},"
                                "{'op': 'pose', 'frame': 1, 'bones': {'Upper': [70, 0, 0]}}]"), QString());
        w.backend.select(w.id);
        const auto shown = [&] { return w.backend.data(w.backend.index(0), Backend::MeshRole).value<PolyMesh>().vertices; };
        QVERIFY(shown() != w.mesh().vertices);
        const qsizetype attributes = w.mesh().attributes.size();
        QVERIFY(attributes > 0);
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QTRY_VERIFY(w.item("sculptNote_skin"));
        QVERIFY(shown() == w.mesh().vertices);
        const PolyMesh before = w.mesh();
        w.drag(across);
        QVERIFY(w.mesh() != before);
        QCOMPARE(w.mesh().attributes.size(), attributes);
        w.key(Qt::Key_Tab);
        QVERIFY(shown() != w.mesh().vertices);
        QVERIFY(w.clean());
    }

    // Of an object with shapes, strokes go into the one chosen, all of which then
    // shows, or into the mesh itself, which takes its shapes along.
    void strokesGoIntoTheShapeChosen() {
        Bench w;
        QVERIFY(w.open());
        w.key(Qt::Key_Tab);
        const char *shapes = "[{'op': 'sculpt', 'object': 0, 'shape': 'smile', 'strokes': [{'brush': 'draw', 'at': ['front', 0.5, 0.3], 'radius': 0.3, 'amount': 0.2}]},"
                             "{'op': 'sculpt', 'object': 0, 'shape': 'frown', 'strokes': [{'brush': 'draw', 'at': ['front', -0.5, 0.3], 'radius': 0.3, 'amount': -0.2}]},"
                             "{'op': 'shape', 'object': 0, 'name': 'frown', 'weight': 1}]";
        QCOMPARE(run(w.backend, QByteArray(shapes)), QString());
        w.backend.select(w.id);
        const auto drawn = [&] { return w.backend.data(w.backend.index(0), Backend::MeshRole).value<PolyMesh>().vertices; };
        const PolyMesh before = w.mesh();
        const auto all = [&](int which) { return shapedBy(w.mesh(), {which == 0 ? 1.0f : 0.0f, which == 1 ? 1.0f : 0.0f}).vertices; };
        QVERIFY(drawn() == all(1));
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        auto *choice = w.item("sculptShape");
        QTRY_VERIFY(choice->isVisible());
        QCOMPARE(choice->property("currentIndex").toInt(), 0);
        QVERIFY(drawn() == before.vertices);
        const int steps = undoSteps(w.backend);
        w.backend.setSculpting(true);

        // Into the mesh: the shapes are as they were.
        w.drag(across);
        QVERIFY(w.mesh().vertices != before.vertices);
        QVERIFY(w.mesh().shapes == before.shapes);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.mesh() == before);

        // Chosen in the panel, by the keyboard as a person can.
        choice->forceActiveFocus();
        w.key(Qt::Key_Down);
        QTRY_COMPARE(w.backend.sculptShape(), QString("smile"));
        QVERIFY(drawn() == all(0));
        w.viewport()->forceActiveFocus();
        QTRY_VERIFY(w.text("sculptNote_shapes").contains("smile"));
        if (!s_out.isEmpty() && s_draws) {
            QTest::mouseMove(w.window, w.at({0.5f, 0.3f, 0.85f}));
            keep(w, "12-into-a-shape-before");
        }
        w.drag(across);
        const PolyMesh after = w.mesh();
        QVERIFY(after.vertices == before.vertices);
        QVERIFY(after.shapes[1] == before.shapes[1]);
        QVERIFY(after.shapes[0] != before.shapes[0]);
        QVERIFY(shapesFit(after));
        QVERIFY(drawn() == all(0));
        if (!s_out.isEmpty() && s_draws)
            keep(w, "13-into-a-shape");
        const QJsonObject first = w.tool->lastStroke();
        // And another on top, from where the first left off.
        w.key(Qt::Key_I);
        w.drag({{0, -0.3f, 0.95f}, {0.3f, -0.3f, 0.9f}});

        Backend other;
        addBall(other, 60);
        QCOMPARE(run(other, QByteArray(shapes)), QString());
        for (const QJsonObject &stroke : {first, w.tool->lastStroke()})
            QCOMPARE(run(other, QJsonArray{QJsonObject{{"op", "sculpt"}, {"object", 0}, {"shape", "smile"}, {"strokes", QJsonArray{stroke}}}}), QString());
        const auto made = shapedBy(other.storedObjects()[0].mesh, {1, 0}).vertices, here = all(0);
        for (qsizetype i = 0; i < made.size(); ++i)
            QVERIFY2((made[i] - here[i]).length() < 1e-5f, qPrintable(QString::number(i)));

        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.mesh() == after);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.mesh() == before);
        QCOMPARE(w.backend.sculptShape(), QString("smile"));
        QVERIFY(drawn() == all(0));
        w.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(w.mesh() == after);

        // A mask there leaves the shapes alone, on and off.
        w.key(Qt::Key_M);
        w.drag(across);
        QVERIFY(w.tool->masked());
        w.tool->clearMask();
        QVERIFY(w.mesh().shapes == after.shapes && maskOf(w.mesh()).isEmpty());

        // The shape taken away, it is the mesh itself again.
        QVERIFY(w.backend.removeShape(w.id, "smile"));
        QCOMPARE(w.backend.sculptShape(), QString());
        QVERIFY(drawn() == before.vertices);
        w.key(Qt::Key_Tab);
        QVERIFY(drawn() == shapedBy(w.mesh(), {1}).vertices);
        for (int i = 0; i < 4; ++i)
            w.backend.undo();
        QCOMPARE(undoSteps(w.backend), steps);
        QVERIFY(w.clean());
    }

    // Under the brushes it is what they work on at every frame, and out of the
    // mode it is what the frame says, in the window and for a render alike.
    void theTimelineAndTheBrushesAgree() {
        Bench w;
        QVERIFY(w.open(30));
        w.key(Qt::Key_Tab);
        QCOMPARE(run(w.backend, "[{'op': 'sculpt', 'object': 0, 'shape': 'up', 'strokes': [{'brush': 'draw', 'at': ['front', 0, 0], 'radius': 0.5, 'amount': 0.3}]},"
                                "{'op': 'key', 'object': 0, 'channel': 'shape.up', 'keys': [{'frame': 1, 'value': 0, 'ease': 'linear'}, {'frame': 11, 'value': 1}]}]"), QString());
        w.backend.select(w.id);
        const auto drawn = [&] { return w.backend.data(w.backend.index(0), Backend::MeshRole).value<PolyMesh>().vertices; };
        w.backend.setCurrentFrame(6);
        const auto half = shapedBy(w.mesh(), {0.5f}).vertices;
        QVERIFY(drawn() == half);
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        for (const QString &into : {QString(), QString("up")}) {
            w.backend.setSculptShape(into);
            for (int frame : {1, 6, 11}) {
                w.backend.setCurrentFrame(frame);
                QVERIFY(drawn() == shapedBy(w.mesh(), {into.isEmpty() ? 0.0f : 1.0f}).vertices);
                w.tool->bringUpToDate();
                // What the brush is on is what is drawn.
                for (int i : {0, 100, 700})
                    QCOMPARE(w.tool->placeOf(i), drawn()[i]);
            }
        }
        w.backend.setCurrentFrame(6);
        w.drag(across);
        w.key(Qt::Key_Tab);
        QVERIFY(drawn() != half);
        for (int frame : {1, 6, 11}) {
            w.backend.setCurrentFrame(frame);
            QVERIFY(drawn() == evaluatedMesh(w.backend.shownAt(frame)[0]).vertices);
        }
        QVERIFY(w.clean());
    }

    // The points are others, and the shapes come over to them as they do for
    // `omablend edit`, which the panel says beforehand.
    void remeshAndSimplifyTakeTheShapesAlong() {
        Bench w;
        QVERIFY(w.open(30));
        w.key(Qt::Key_Tab);
        const char *shape = "[{'op': 'sculpt', 'object': 0, 'shape': 'up', 'strokes': [{'brush': 'draw', 'at': ['front', 0, 0], 'radius': 0.5, 'amount': 0.3}]}]";
        QCOMPARE(run(w.backend, QByteArray(shape)), QString());
        w.backend.select(w.id);
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        w.backend.setSculptShape("up");
        QTRY_VERIFY(w.text("sculptNote_shapes").contains("Remesh"));
        Backend other;
        addBall(other, 30);
        QCOMPARE(run(other, QByteArray(shape)), QString());
        for (const bool fewer : {false, true}) {
            QCOMPARE(fewer ? w.tool->simplify(900) : w.tool->remesh(0.08), QString());
            QCOMPARE(run(other, fewer ? "[{'op': 'simplify', 'object': 0, 'faces': 900}]" : "[{'op': 'remesh', 'object': 0, 'size': 0.08}]"), QString());
            QVERIFY(w.mesh() == other.storedObjects()[0].mesh);
            QCOMPARE(w.mesh().shapes.size(), 1);
            QVERIFY(shapesFit(w.mesh()));
            QVERIFY(movedBy(w.mesh().shapes[0]) > 5);
            QCOMPARE(w.backend.sculptShape(), QString("up"));
        }
        const PolyMesh before = w.mesh();
        w.tool->setSize(120); // Its faces are larger now than the usual brush.
        w.drag(across);
        QVERIFY(w.mesh().vertices == before.vertices && w.mesh().shapes != before.shapes);
        QVERIFY(w.clean());
    }

    // A curve is a plain mesh after its first stroke, and one step takes it back.
    // So are words, whose faces may be too large for a brush until a remesh.
    void curvesAndWordsBecomeMeshes() {
        Bench w;
        QVERIFY(w.open());
        w.key(Qt::Key_Tab);
        w.backend.removeSelected();
        w.id = w.backend.add("curve", {0, 0, 0});
        QVERIFY(w.mesh().curve);
        const PolyMesh curve = w.mesh();
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QTRY_VERIFY(w.item("sculptNote_curve"));
        const auto middleOf = [&] {
            QVector3D sum;
            for (const QVector3D &v : w.mesh().vertices)
                sum += v;
            return stored(w.backend, w.id).position + sum / float(w.mesh().vertices.size());
        };
        // On the tube, which lies along a bend: the point of it nearest the eye.
        const auto front = [&] {
            const auto &vertices = w.mesh().vertices;
            const QVector3D eye = w.orbit()->position(), at = stored(w.backend, w.id).position;
            return at + *std::min_element(vertices.cbegin(), vertices.cend(), [&](const QVector3D &a, const QVector3D &b) { return (at + a - eye).lengthSquared() < (at + b - eye).lengthSquared(); });
        };
        w.tool->setSize(150);
        w.drag({front(), front()});
        if (!w.mesh().curve) {
            QVERIFY(w.mesh().vertices != curve.vertices);
            w.key(Qt::Key_Z, Qt::ControlModifier);
        } else {
            QFAIL("the stroke did nothing to the curve");
        }
        QVERIFY(w.mesh() == curve);
        QTRY_VERIFY(w.item("sculptNote_curve"));

        w.key(Qt::Key_Tab);
        w.backend.removeSelected();
        w.id = w.backend.add("text", {0, 0, 0});
        const PolyMesh words = w.mesh();
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        w.tool->setSize(20);
        w.orbit()->setTarget(middleOf());
        w.orbit()->setDistance(3);
        // A place well on a letter: with the surface a little to each side too.
        QVector3D spot;
        bool found = false;
        const QVector3D middle = middleOf();
        const auto on = [&](const QVector3D &place) {
            w.tool->hover(w.orbit()->project(place));
            w.tool->bringUpToDate();
            return w.tool->onSurface();
        };
        for (int y = -20; y <= 20 && !found; ++y)
            for (int x = -40; x <= 40 && !found; ++x) {
                spot = middle + QVector3D(0.02f * float(x), 0.02f * float(y), 0);
                found = on(spot) && on(spot + QVector3D(0.02f, 0, 0)) && on(spot - QVector3D(0.02f, 0, 0));
            }
        QVERIFY(found);
        w.drag({spot, spot + QVector3D(0.01f, 0, 0)});
        // By the font there is, the faces there are fine enough or too large.
        if (w.mesh() == words) {
            QVERIFY2(w.text("statusNotice").contains("remesh"), qPrintable(w.text("statusNotice")));
        } else {
            QVERIFY(!w.mesh().text && w.mesh().vertices != words.vertices);
            w.key(Qt::Key_Z, Qt::ControlModifier);
            QVERIFY(w.mesh() == words);
        }
        QCOMPARE(w.tool->remesh(0.02), QString());
        QVERIFY(!w.mesh().text);
        const PolyMesh plain = w.mesh();
        w.drag({spot, spot + QVector3D(0.05f, 0, 0)});
        QVERIFY(w.mesh() != plain);
        QVERIFY(w.clean());
    }

    // Several materials, which the panel says are hidden, and are all there after.
    void severalMaterials() {
        Bench w;
        QVERIFY(w.open(30));
        w.key(Qt::Key_Tab);
        QCOMPARE(run(w.backend, "[{'op': 'paint', 'object': 0, 'material': 'Red', 'color': '#ff0000', 'faces': [0, 1, 2, 3]}]"), QString());
        w.backend.select(w.id);
        const auto parts = stored(w.backend, w.id).parts;
        QVERIFY(!parts.isEmpty());
        QVERIFY(!w.backend.data(w.backend.index(0), Backend::PartsRole).toList().isEmpty());
        w.key(Qt::Key_Tab, Qt::ControlModifier);
        QTRY_VERIFY(w.item("sculptNote_parts"));
        QVERIFY(w.backend.data(w.backend.index(0), Backend::PartsRole).toList().isEmpty());
        const auto attributes = w.mesh().attributes;
        w.drag(across);
        QVERIFY(stored(w.backend, w.id).parts == parts && w.mesh().attributes == attributes);
        w.key(Qt::Key_Tab);
        QVERIFY(!w.backend.data(w.backend.index(0), Backend::PartsRole).toList().isEmpty());
        QVERIFY(w.clean());
    }

    // Scaled to nothing there is no surface: it says why, in the panel and when
    // a stroke is tried, and is as any other once it has a scale.
    void anObjectScaledToNothingSaysWhy() {
        Bench w;
        QVERIFY(w.open());
        QCOMPARE(run(w.backend, "[{'op': 'set', 'object': 0, 'scale': [1, 0, 1]}]"), QString());
        w.backend.setSculpting(true);
        QTRY_VERIFY(w.item("sculptNote_flat"));
        const PolyMesh before = w.mesh();
        w.drag({{0, 0, 0}, {0.1f, 0, 0}});
        QVERIFY(w.mesh() == before);
        QVERIFY2(w.text("statusNotice").contains("scale"), qPrintable(w.text("statusNotice")));
        QCOMPARE(w.tool->remesh(0.1), QString("flat"));
        QCOMPARE(run(w.backend, "[{'op': 'set', 'object': 0, 'scale': [1, 1, 1]}]"), QString());
        w.backend.setSculpting(true);
        w.orbit()->view("front");
        w.orbit()->setTarget({});
        w.orbit()->setDistance(4);
        w.drag(across);
        QVERIFY(w.mesh() != before);
        QVERIFY(!w.item("sculptNote_flat"));
        QVERIFY(w.clean());
    }

    // Faces larger than the brush can't take its shape: it says so, and what to
    // do, and a remesh in the panel is that.
    void aCoarseMeshIsRemeshedInPlace() {
        Bench w;
        QVERIFY(w.open(6));
        const PolyMesh before = w.mesh();
        w.drag({{0, 0, 1}, {0.1f, 0, 1}});
        QVERIFY(w.mesh() == before);
        QVERIFY2(w.text("statusNotice").contains("remesh"), qPrintable(w.text("statusNotice")));
        w.edit("remeshField", "0.05");
        w.click(w.item("remeshButton"));
        QVERIFY(w.mesh().faces.size() > 2000);
        QVERIFY(w.backend.sculpting());
        const PolyMesh fine = w.mesh();
        w.drag({{0, 0, 1}, {0.1f, 0, 1}});
        QVERIFY(w.mesh() != fine);

        w.edit("simplifyField", "500");
        w.click(w.item("simplifyButton"));
        QVERIFY(w.mesh().faces.size() <= 500 && w.mesh().faces.size() > 300);
        w.edit("remeshField", "0.000001");
        w.click(w.item("remeshButton"));
        QVERIFY(!w.text("sculptTrouble").isEmpty());
        w.key(Qt::Key_Z, Qt::ControlModifier);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.mesh() == before);
        QVERIFY(w.clean());
    }

    void theMaskIsShownAndCleared() {
        Bench w;
        QVERIFY(w.open());
        QVERIFY(!w.item("clearMask")->isVisible());
        w.key(Qt::Key_M);
        w.drag(across);
        QVERIFY(w.tool->masked());
        QTRY_VERIFY(w.item("clearMask")->isVisible());
        const PolyMesh held = w.mesh();
        w.key(Qt::Key_X);
        w.drag(across);
        int moved = 0;
        for (qsizetype i = 0; i < held.vertices.size(); ++i)
            if (maskOf(held).value(i) >= 1)
                moved += held.vertices[i] != w.mesh().vertices[i];
        QCOMPARE(moved, 0);
        w.click(w.item("clearMask"));
        QTRY_VERIFY(!w.tool->masked());
        QVERIFY(maskOf(w.mesh()).isEmpty());
        QVERIFY(w.clean());
    }

    // At 640 pixels the one brush opens the list of them; with room they all show.
    void theToolbarHasThemAtAnyWidth() {
        Bench w;
        QVERIFY(w.open(30, {640, 460}));
        QTRY_VERIFY(w.item("toolBrush")->isVisible());
        QVERIFY(!w.item("toolGrab")->isVisible() && !w.item("toolAdd")->isVisible() && !w.item("toolBrush_draw")->isVisible());
        auto *bar = w.item("toolbar");
        const auto fits = [&] {
            // The last there is: "traced" is only there where this build can trace.
            for (QQuickItem *one : {w.item("toolMenu"), w.item("toolSculpt"), w.item("toolView_traced") ? w.item("toolView_traced") : w.item("toolView_material")}) {
                const QRectF at = one->mapRectToItem(bar, QRectF(0, 0, one->width(), one->height()));
                if (at.left() < 0 || at.right() > bar->width())
                    return false;
            }
            return true;
        };
        QVERIFY(fits());
        w.backend.setSculpting(false);
        QTRY_VERIFY(w.item("toolGrab")->isVisible());
        QTRY_VERIFY(fits());
        w.backend.setSculpting(true);
        QTRY_VERIFY(w.item("toolBrush")->isVisible());
        w.click(w.item("toolBrush"));
        auto *menu = w.window->findChild<QObject *>("brushMenu");
        QTRY_VERIFY(menu->property("opened").toBool());
        w.key(Qt::Key_Down);
        w.key(Qt::Key_Return);
        QCOMPARE(w.tool->brush(), QString("inflate"));
        QTRY_VERIFY(!menu->property("visible").toBool());

        w.window->resize(1100, 700);
        QTRY_VERIFY(w.item("toolBrush_mask")->isVisible());
        QVERIFY(!w.item("toolBrush")->isVisible());
        QVERIFY(fits());
        w.click(w.item("toolBrush_pinch"));
        QCOMPARE(w.tool->brush(), QString("pinch"));
        w.click(w.item("toolSculpt"));
        QVERIFY(!w.backend.editing());
        QTRY_VERIFY(w.item("toolGrab")->isVisible());
        QVERIFY(w.clean());
    }

    // From the menu too, which still fits the smallest window.
    void theMenuHasIt() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(640, 460);
        addBall(w.backend, 20);
        w.click(w.item("toolMenu"));
        auto *menu = w.window->findChild<QObject *>("mainMenu");
        QTRY_VERIFY(menu->property("opened").toBool());
        QVERIFY(menu->property("y").toDouble() + menu->property("height").toDouble() <= 460);
        if (!s_out.isEmpty())
            w.window->grabWindow().save(s_out + "/11-menu.png");
        w.click(w.item("menu_Ctrl+Tab"));
        QTRY_VERIFY(w.backend.sculpting());
        QVERIFY(w.clean());
    }

    // A pen pressed lightly does less. Its events come as Qt hands them on: to
    // the window as a pen's, and as a mouse's when nobody has taken them.
    void aPenSaysHowHardItIsPressed() {
        Bench w;
        QVERIFY(w.open());
        QPointingDevice device("pen", 77, QInputDevice::DeviceType::Stylus, QPointingDevice::PointerType::Pen,
                               QInputDevice::Capability::Position | QInputDevice::Capability::Pressure, 1, 1);
        const auto send = [&](QEvent::Type type, const QVector3D &place, double pressure) {
            const QPointF at = w.at(place);
            const Qt::MouseButton button = type == QEvent::TabletMove ? Qt::NoButton : Qt::LeftButton;
            const Qt::MouseButtons buttons = type == QEvent::TabletRelease ? Qt::NoButton : Qt::LeftButton;
            QTabletEvent event(type, &device, at, w.window->mapToGlobal(at), pressure, 0, 0, 0, 0, 0, {}, button, buttons);
            event.setAccepted(false); // As Qt does.
            QCoreApplication::sendEvent(w.window, &event);
            if (event.isAccepted())
                return;
            if (type == QEvent::TabletPress)
                QTest::mousePress(w.window, Qt::LeftButton, {}, at.toPoint());
            else if (type == QEvent::TabletMove)
                QTest::mouseMove(w.window, at.toPoint());
            else
                QTest::mouseRelease(w.window, Qt::LeftButton, {}, at.toPoint());
        };
        send(QEvent::TabletPress, {-0.3f, 0, 0.95f}, 0.2);
        QVERIFY(w.tool->stroking());
        for (int i = 1; i <= 10; ++i)
            send(QEvent::TabletMove, {-0.3f + 0.06f * float(i), 0, 0.95f}, 0.2 + 0.08 * i);
        send(QEvent::TabletRelease, {0.3f, 0, 0.95f}, 0);
        QVERIFY(!w.tool->stroking());
        const QJsonArray pressure = w.tool->lastStroke().value("pressure").toArray();
        QVERIFY(pressure.size() > 3);
        QVERIFY(std::abs(pressure.first().toDouble() - 0.2) < 0.02);
        QVERIFY(pressure.last().toDouble() > 0.8);
    }

    // A move of the mouse costs what the brush touches: the shape, the normals,
    // the picking, the circle and the vertices for the card. BRUSHES_TIME also
    // times 200,000 and a million faces.
    void aMoveOfTheMouseIsQuick() {
        QVector<int> rows{158};
        if (qEnvironmentVariableIsSet("BRUSHES_TIME"))
            rows << 316 << 707;
        for (int count : std::as_const(rows)) {
            Backend backend;
            const int id = addBall(backend, count);
            OrbitCamera camera;
            camera.setViewWidth(1200);
            camera.setViewHeight(900);
            camera.setTarget({});
            camera.setDistance(4);
            SculptTool tool;
            tool.setCamera(&camera);
            tool.setScene(&backend);
            QElapsedTimer timer;
            timer.start();
            // How long of a move goes to what follows the stroke, for the card.
            double following = 0;
            qint64 told = 0;
            backend.setSculpting(true);
            const double sorted = double(timer.nsecsElapsed()) / 1e6;
            timer.restart();
            MeshGeometry shown;
            shown.setInBlocks(true);
            shown.setShading("smooth");
            QElapsedTimer drawing;
            connect(&tool, &SculptTool::shifted, this, [&](const std::vector<int> &vertices) { told += qint64(vertices.size()), drawing.start(); });
            shown.setBrushes(&tool);
            connect(&tool, &SculptTool::shifted, this, [&] { following += double(drawing.nsecsElapsed()) / 1e6; });
            shown.setMesh(QVariant::fromValue(stored(backend, id).mesh));
            qInfo("%lld faces: sorted in %.0f ms and first drawn in %.0f", static_cast<long long>(stored(backend, id).mesh.faces.size()), sorted, double(timer.nsecsElapsed()) / 1e6);
            for (const QString &brush : tool.brushes()) {
                tool.setBrush(brush);
                timer.restart();
                QVERIFY(tool.press({520, 400}));
                const double first = double(timer.nsecsElapsed()) / 1e6;
                std::vector<double> moves;
                following = 0, told = 0;
                for (int i = 1; i <= 40; ++i) {
                    timer.restart();
                    tool.move({520.0 + 5 * i, 400.0 + 30 * std::sin(i * 0.2)});
                    tool.bringUpToDate();
                    moves.push_back(double(timer.nsecsElapsed()) / 1e6);
                }
                timer.restart();
                tool.release();
                shown.setMesh(QVariant::fromValue(stored(backend, id).mesh));
                const double last = double(timer.nsecsElapsed()) / 1e6;
                std::sort(moves.begin(), moves.end());
                qInfo("  %-8s press %5.1f  a move %5.1f, worst %5.1f, of it for the card %5.1f, %5lld points  release %6.1f ms", qPrintable(brush), first, moves[moves.size() / 2], moves.back(), following / 40, static_cast<long long>(told / 40), last);
                if (count == rows.first())
                    QVERIFY2(moves[moves.size() / 2] < 60 * slower, qPrintable(brush));
            }
        }
    }

    // Pictures to look at, and frames timed on the card, when asked for.
    void pictures() {
        if (s_out.isEmpty() || !s_draws)
            QSKIP("BRUSHES_OUT says where to leave them");
        {
            Bench w;
            QVERIFY(w.open(200, {1280, 800}));
            keep(w, "1-start");
            w.tool->setMirror("x");
            w.drag({{0.15f, 0.35f, 0.95f}, {0.3f, 0.45f, 0.9f}, {0.45f, 0.35f, 0.85f}});
            w.drag({{0.3f, 0.2f, 0.95f}, {0.31f, 0.2f, 0.95f}}, Qt::ControlModifier);
            w.key(Qt::Key_C, Qt::ShiftModifier);
            w.drag({{0.0f, -0.3f, 0.95f}, {0.2f, -0.28f, 0.95f}, {0.4f, -0.15f, 0.9f}}, Qt::ControlModifier);
            w.key(Qt::Key_G);
            w.drag({{0, 0.05f, 1}, {0, 0.05f, 1.0f}, {0, -0.1f, 1}});
            keep(w, "2-face");
            w.orbit()->orbit(-160, 60);
            QTest::mouseMove(w.window, w.at({0.6f, 0.1f, 0.75f}));
            keep(w, "3-ring-from-the-side");
            w.key(Qt::Key_M);
            w.tool->setMirror("");
            w.drag({{0.3f, 0.1f, 0.9f}, {0.6f, 0.5f, 0.6f}});
            w.key(Qt::Key_X);
            keep(w, "4-mask");
            w.key(Qt::Key_F);
            QTest::mouseMove(w.window, w.at({0.6f, 0.5f, 0.6f}) + QPoint(60, 0));
            keep(w, "5-size");
            w.key(Qt::Key_Escape);
            w.viewport()->setProperty("viewMode", "wireframe");
            keep(w, "6-wireframe");
            w.viewport()->setProperty("viewMode", "material");
            keep(w, "7-material");
        }
        {
            Bench w;
            QVERIFY(w.open(100, {640, 460}));
            w.drag(across);
            keep(w, "8-640");
            w.click(w.item("toolBrush"));
            keep(w, "9-640-list");
        }
        {
            Bench w;
            QVERIFY(w.open(100, {1000, 700}));
            write(w.dir.filePath("language"), "da\n");
            QTest::qWait(600);
            w.window->resize(1000, 701);
            keep(w, "10-danish");
        }
    }

    // From a move of the mouse to its frame being handed to the card, in the real
    // window with its own way of drawing. BRUSHES_TIME asks for it.
    void framesOnTheCard() {
        if (!qEnvironmentVariableIsSet("BRUSHES_TIME") || !s_draws)
            QSKIP("BRUSHES_TIME asks for it");
        for (int rows : {158, 316, 707})
            for (const char *brush : {"draw", "grab", "smooth"}) {
                Bench w;
                QVERIFY(w.open(rows, {1280, 800}));
                w.tool->setBrush(brush);
                QTest::qWait(1500);
                std::atomic<int> swapped = 0;
                connect(w.window, &QQuickWindow::frameSwapped, w.window, [&] { ++swapped; }, Qt::DirectConnection);
                const auto timed = [&](const QPoint &to) {
                    QElapsedTimer timer;
                    timer.start();
                    const int before = swapped;
                    QTest::mouseMove(w.window, to);
                    while (swapped == before && timer.elapsed() < 2000)
                        QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 1);
                    return double(timer.nsecsElapsed()) / 1e6;
                };
                // The circle alone, with nothing pressed, to hold it against.
                std::vector<double> idle, frames;
                for (int i = 0; i < 30; ++i)
                    idle.push_back(timed(w.at({-0.5f + float(i) / 100, 0, 0.85f})));
                QTest::mousePress(w.window, Qt::LeftButton, {}, w.at({-0.5f, 0, 0.85f}));
                for (int i = 1; i <= 60; ++i)
                    frames.push_back(timed(w.at({-0.5f + float(i) / 60, 0.2f * std::sin(i * 0.1f), 0.85f})));
                QTest::mouseRelease(w.window, Qt::LeftButton, {}, w.at({0.5f, 0, 0.85f}));
                std::sort(idle.begin(), idle.end());
                std::sort(frames.begin(), frames.end());
                qInfo("%7d faces, %-6s: a move to its frame %.1f ms, nine in ten under %.1f, worst %.1f; the circle alone %.1f", rows * rows * 2, brush,
                      frames[30], frames[54], frames.back(), idle[15]);
            }
    }

    // A stroke on a million faces in the real window, in its parts, with a brush
    // that covers about a hundredth of them: from a press, a move, a release, an
    // undo and a redo to the frame that shows it. BRUSHES_TIME asks for it, and
    // BRUSHES_ROWS for a ball of other than 707 rows.
    void aStrokeInItsParts_data() {
        QTest::addColumn<QString>("brush");
        for (const QString &brush : brushNames())
            QTest::newRow(qPrintable(brush)) << brush;
    }
    void aStrokeInItsParts() {
        if (!qEnvironmentVariableIsSet("BRUSHES_TIME") || !s_draws)
            QSKIP("BRUSHES_TIME asks for it");
        QFETCH(QString, brush);
        const int rows = qEnvironmentVariableIntValue("BRUSHES_ROWS") > 0 ? qEnvironmentVariableIntValue("BRUSHES_ROWS") : 707;
        Bench w;
        QVERIFY(w.open(rows, {1280, 800}));
        w.tool->setBrush(brush);
        // A hundredth of the ball's surface is a cap 0.2 across from its middle.
        w.tool->setSize(0.2 / w.orbit()->unitsPerPixel({0, 0, 1}));
        QTest::qWait(1000);
        enum { Sync, Synced, Rendered, Swapped, Count };
        QElapsedTimer timer;
        std::array<std::atomic<qint64>, Count> met{};
        std::atomic<qint64> handed = 0;
        const auto note = [&](auto signal, int which) { connect(w.window, signal, w.window, [&, which] {
            if (!met[Swapped])
                met[size_t(which)] = timer.nsecsElapsed();
        }, Qt::DirectConnection); };
        note(&QQuickWindow::beforeSynchronizing, Sync);
        connect(w.window, &QQuickWindow::afterSynchronizing, w.window, [&] {
            if (!met[Swapped])
                handed = met[Synced] = timer.nsecsElapsed();
        }, Qt::DirectConnection);
        note(&QQuickWindow::afterRendering, Rendered);
        // The renderer has a thread of its own, and may still be at the frame before.
        connect(w.window, &QQuickWindow::frameSwapped, w.window, [&] {
            if (met[Synced])
                met[Swapped] = timer.nsecsElapsed(), met[Synced] = 0;
        }, Qt::DirectConnection);
        // What is done: the event itself, the work before the frame, the scene
        // handed to the renderer, its drawing prepared, and drawn.
        using Parts = std::array<double, 6>;
        const auto timed = [&](const auto &act) {
            QCoreApplication::processEvents();
            QTest::qWait(20);
            timer.start();
            met[Synced] = met[Swapped] = 0;
            act();
            const qint64 acted = timer.nsecsElapsed();
            while (!met[Swapped] && timer.elapsed() < 5000)
                QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents, 1);
            const auto between = [](qint64 a, qint64 b) { return double(b - a) / 1e6; };
            return Parts{between(0, met[Swapped]), between(0, acted), between(acted, met[Sync]), between(met[Sync], handed),
                         between(handed, met[Rendered]), between(met[Rendered], met[Swapped])};
        };
        const auto tell = [&](const char *what, std::vector<Parts> all) {
            std::sort(all.begin(), all.end());
            const Parts &p = all[all.size() / 2];
            qInfo("%-8s %-8s %6.1f ms, worst %6.1f: event %5.1f, before the frame %5.1f, handed over %5.1f, prepared and drawn %5.1f, shown %4.1f",
                  qPrintable(brush), what, p[0], all.back()[0], p[1], p[2], p[3], p[4], p[5]);
        };
        std::vector<Parts> presses, moves, releases, undos, redos;
        qint64 told = 0;
        connect(w.tool, &SculptTool::shifted, this, [&](const std::vector<int> &vertices) { told += qint64(vertices.size()); });
        const auto place = [&](int stroke, int i) { return w.at({-0.4f + float(i) / 50, 0.15f * float(stroke) - 0.3f + 0.1f * std::sin(float(i) * 0.15f), 0.9f}); };
        for (int stroke = 0; stroke < 4; ++stroke) {
            QTest::mouseMove(w.window, place(stroke, 0));
            QTest::qWait(50);
            presses.push_back(timed([&] { QTest::mousePress(w.window, Qt::LeftButton, {}, place(stroke, 0)); }));
            told = 0;
            for (int i = 1; i <= 40; ++i)
                moves.push_back(timed([&] { QTest::mouseMove(w.window, place(stroke, i)); }));
            told /= 40;
            releases.push_back(timed([&] { QTest::mouseRelease(w.window, Qt::LeftButton, {}, place(stroke, 40)); }));
            undos.push_back(timed([&] { w.key(Qt::Key_Z, Qt::ControlModifier); }));
            redos.push_back(timed([&] { w.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier); }));
        }
        qInfo("%-8s %lld faces, %lld points shifted a move", qPrintable(brush), static_cast<long long>(w.mesh().faces.size()), static_cast<long long>(told));
        tell("press", presses), tell("move", moves), tell("release", releases), tell("undo", undos), tell("redo", redos);
    }
};

// Its own, for the same reason as in window_tests.cpp.
int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QOpenGLContext context;
    s_draws = context.create();
    qputenv("QT_QUICK_BACKEND", s_draws ? "rhi" : "software");
    BrushesTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "brushes_tests.moc"
