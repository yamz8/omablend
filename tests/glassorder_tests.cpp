#include <QtTest>

#include "backend.h"
#include "glassorder.h"

// Which glass is seen through which: what a render draws first, so that it is
// there behind other glass (see glassorder.h).

namespace {
SceneObject glass(int id, const QVector3D &position, const QVector3D &scale = {1, 1, 1}, const QVector3D &rotation = {}) {
    SceneObject object;
    object.id = id;
    object.kind = "cube";
    object.mesh = makePrimitive("cube");
    object.position = position, object.scale = scale, object.rotation = rotation;
    object.material.transmission = 1;
    return object;
}
SceneObject eyeAt(const QVector3D &position, const QVector3D &rotation = {}) {
    SceneObject camera;
    camera.id = 99;
    camera.kind = "camera";
    camera.position = position, camera.rotation = rotation;
    camera.fieldOfView = 50;
    return camera;
}
QVector<int> levels(const QVector<SceneObject> &shown, const SceneObject &camera) {
    const GlassOrder order = glassOrder(shown, camera, 1.5);
    QVector<int> list{order.deepest};
    for (const SceneObject &object : shown)
        list << order.levels.value(object.id, -1);
    return list;
}
using Levels = QVector<int>;
} // namespace

class GlassOrderTests : public QObject {
    Q_OBJECT

private slots:
    void whatIsBehindComesAfter() {
        const SceneObject front = glass(1, {0, 0, 2}), middle = glass(2, {0.2f, 0, 0}), back = glass(3, {0, 0.2f, -2});
        QCOMPARE(levels({front, middle, back}, eyeAt({0, 0, 8})), (Levels{2, 0, 1, 2}));
        // However they are listed, and the other way round from behind.
        QCOMPARE(levels({back, front, middle}, eyeAt({0, 0, 8})), (Levels{2, 2, 0, 1}));
        QCOMPARE(levels({front, middle, back}, eyeAt({0, 0, -8}, {0, 180, 0})), (Levels{2, 2, 1, 0}));
        SceneObject flat = eyeAt({0, 0, 8});
        flat.parallelHeight = 5;
        QCOMPARE(levels({front, middle, back}, flat), (Levels{2, 0, 1, 2}));
    }

    void whatIsBesideIsNotBehind() {
        QCOMPARE(levels({glass(1, {-2, 0, 2}), glass(2, {2, 0, -2})}, eyeAt({0, 0, 10})), (Levels{0, 0, 0}));
        // One alone, and what isn't glass, hidden or out of the picture.
        SceneObject wood = glass(2, {0, 0, 0}), hidden = glass(3, {0, 0, -2});
        wood.material.transmission = 0;
        hidden.visible = false;
        QCOMPARE(levels({glass(1, {0, 0, 2}), wood, hidden, glass(4, {0, 0, 20})}, eyeAt({0, 0, 8})), (Levels{0, 0, -1, -1, -1}));
    }

    // The near edge of a table is nearer than the glass on it, which is before
    // it all the same when seen from above.
    void whatStandsOnATableIsBeforeIt() {
        const SceneObject table = glass(1, {0, 0, 0}, {6, 0.1f, 6}), tumbler = glass(2, {0, 0.55f, -1}, {0.5f, 1, 0.5f});
        QCOMPARE(levels({table, tumbler}, eyeAt({0, 4, 6}, {-35, 0, 0})), (Levels{1, 1, 0}));
        // From under it, the other way round.
        QCOMPARE(levels({table, tumbler}, eyeAt({0, -4, 6}, {35, 0, 0})), (Levels{1, 0, 1}));
    }

    // Long panes that stand aslant, whose boxes along the scene's axes cross.
    void panesThatStandAslant() {
        const QVector3D turn{0, 45, 0};
        const SceneObject one = glass(1, {0.5f, 0, 0.5f}, {5, 2, 0.05f}, turn), other = glass(2, {-0.1f, 0, -0.1f}, {5, 2, 0.05f}, turn);
        QCOMPARE(levels({other, one}, eyeAt({4, 0, 4}, {0, 45, 0})), (Levels{1, 1, 0}));
        QCOMPARE(levels({other, one}, eyeAt({-4, 0, -4}, {0, 225, 0})), (Levels{1, 0, 1}));
    }

    void whatIsInsideComesAfter() {
        QCOMPARE(levels({glass(1, {0, 0, 0}, {0.5f, 0.5f, 0.5f}), glass(2, {0, 0, 0}, {3, 3, 3})}, eyeAt({0, 0, 8})), (Levels{1, 1, 0}));
    }

    void noMorePicturesThanTheMost() {
        QVector<SceneObject> many;
        for (int i = 0; i < 9; ++i)
            many << glass(i + 1, {0, 0, float(-2 * i)});
        QCOMPARE(levels(many, eyeAt({0, 0, 8})), (Levels{4, 0, 1, 2, 3, 4, 4, 4, 4, 4}));
    }

    // A wall as wide as the picture, one end of which is glass: that is what
    // things are seen through, and not the rest of it.
    void onlyTheGlassOfAnObjectCounts() {
        SceneObject wall = glass(1, {0, 0, 2}, {4, 4, 0.2f});
        wall.material.transmission = 0;
        const SceneObject left = glass(2, {-2.67f, 0, 0}, {0.3f, 0.3f, 0.3f}), right = glass(3, {2.67f, 0, 0}, {0.3f, 0.3f, 0.3f});
        QCOMPARE(levels({wall, left, right}, eyeAt({0, 0, 8})), (Levels{0, -1, 0, 0}));
        MaterialPart pane;
        pane.name = "Pane";
        pane.material.transmission = 1;
        wall.parts = {pane};
        for (int f = 0; f < wall.mesh.faces.size(); ++f) {
            bool end = true;
            for (const int v : wall.mesh.faces[f])
                end = end && wall.mesh.vertices[v].x() > 0.4f;
            if (end)
                setPartOfFaces(&wall.mesh, {f}, 1);
        }
        QCOMPARE(levels({wall, left, right}, eyeAt({0, 0, 8})), (Levels{1, 0, 0, 1}));
    }
};

QTEST_GUILESS_MAIN(GlassOrderTests)
#include "glassorder_tests.moc"
