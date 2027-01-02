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

    void whatIsSoftIsSeenThroughGlassAsWell() {
        // A leaf whose picture has soft edges is a step behind a pane, and none
        // behind another leaf; and the glass behind a leaf is no nearer than it.
        const auto leaf = [](int id, const QVector3D &position) {
            SceneObject object = glass(id, position);
            object.material.transmission = 0;
            object.material.texture.image = "builtin:leaf", object.material.texture.alpha = TextureAlpha::Soft;
            return object;
        };
        const SceneObject eye = eyeAt({0, 0, 12});
        QCOMPARE(levels({glass(1, {0, 0, 2}), leaf(2, {0, 0, 0}), leaf(3, {0, 0, -2}), glass(4, {0, 0, -4}), leaf(5, {0, 0, -6})}, eye), (Levels{2, 0, 1, 1, 1, 2}));
        QCOMPARE(levels({leaf(1, {0, 0, 2}), glass(2, {0, 0, 0})}, eye), (Levels{0, 0, 0}));
        QCOMPARE(levels({leaf(1, {0, 0, 2}), leaf(2, {0, 0, 0})}, eye), (Levels{0, 0, 0}));
        SceneObject cut = leaf(2, {0, 0, 0});
        cut.material.texture.alpha = TextureAlpha::Cut;
        QCOMPARE(levels({glass(1, {0, 0, 2}), cut}, eye), (Levels{0, 0, -1}));
        // Smoke is a box of its own, all at once.
        const QVector<SceneObject> panes{glass(1, {0, 0, 2}), glass(2, {0, 0, -3})};
        const GlassOrder order = glassOrder(panes, eye, 1.5, {{-1, {-1, -1, -1}, {1, 1, 1}}, {-2, {-1, -1, 4}, {1, 1, 5}}});
        QCOMPARE(order.levels.value(-1), 1);
        QCOMPARE(order.levels.value(-2), 0);
        QCOMPARE(order.levels.value(2), 1);
        // Where it reaches through a pane its middle says on which side it is,
        // and in a jar it is behind the glass.
        SceneObject thin = glass(1, {0, 0, 0}, {2, 2, 0.02f});
        const auto smoke = [&](const SceneObject &object, const QVector3D &low, const QVector3D &high) { return glassOrder({object}, eye, 1.5, {{-1, low, high}}).levels.value(-1); };
        QCOMPARE(smoke(thin, {-2, -1, -3}, {2, 1, 1}), 1);
        QCOMPARE(smoke(thin, {-2, -1, -1}, {2, 1, 3}), 0);
        QCOMPARE(smoke(glass(1, {0, 0, 0}, {2, 2, 2}), {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}), 1);
    }

    // Many small things of glass are a box as well, but hide the glass behind
    // them, and are on the side of a pane that most of them are.
    void manyThingsOfGlassAreOneMore() {
        const SceneObject eye = eyeAt({0, 0, 12}), pane = glass(1, {0, 0, 0}, {2, 2, 0.02f});
        const auto asked = [&](float from, float to, bool isGlass) {
            const GlassOrder order = glassOrder({pane}, eye, 1.5, {{-1, {-1, -1, from}, {1, 1, to}, isGlass}});
            return Levels{order.deepest, order.levels.value(1), order.levels.value(-1)};
        };
        QCOMPARE(asked(1, 2, true), (Levels{1, 1, 0}));
        QCOMPARE(asked(1, 2, false), (Levels{0, 0, 0}));
        QCOMPARE(asked(-2, -1, true), (Levels{1, 0, 1}));
        QCOMPARE(asked(-3, 1, true), (Levels{1, 0, 1}));
        QCOMPARE(asked(-1, 3, true), (Levels{1, 1, 0}));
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
