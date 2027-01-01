// Recipes that move whole pieces, as a title's letters one by one, taken apart
// for a file into objects with keys (see partmotion.h): at every frame the pieces
// have to be where the recipe has them, and come back so from the files.

#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>

#include "attributes.h"
#include "backend.h"
#include "leftout.h"
#include "modifiers.h"
#include "partmotion.h"
#include "picking.h"
#include "sceneops.h"
#include "shownscene.h"

namespace {
QString tried(Backend &backend, QByteArray ops) {
    QJsonArray results;
    QString error;
    int at = -1;
    QJsonParseError bad;
    const QJsonDocument read = QJsonDocument::fromJson(ops.replace('\'', '"'), &bad);
    if (bad.error != QJsonParseError::NoError)
        return bad.errorString() + " at " + QString::number(bad.offset);
    return applyOps(backend, read.array(), &results, &error, &at) ? QString() : error;
}

// Every point of what is shown, in the scene. A file may cut faces another way.
QVector<QVector3D> pointsAt(const QVector<SceneObject> &shown, const std::function<bool(const SceneObject &)> &which) {
    QVector<QVector3D> places;
    for (const SceneObject &object : shown) {
        if (!which(object) || !object.visible || !object.hasMesh() || object.scale.length() < 1e-3f)
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        const QMatrix4x4 to = objectTransform(object);
        for (const QVector3D &point : mesh.vertices)
            places << to.map(point);
    }
    return places;
}

// How far the one of a that is furthest from any of b is.
float furthest(const QVector<QVector3D> &a, const QVector<QVector3D> &b) {
    float most = 0;
    for (const QVector3D &one : a) {
        float least = 1e9f;
        for (const QVector3D &other : b)
            least = std::min(least, (one - other).lengthSquared());
        most = std::max(most, least);
    }
    return std::sqrt(most);
}

const QByteArray letters = "{'op': 'text', 'name': 'Title', 'string': 'HELLO', 'size': 1, 'depth': 0.1, %1},"
                           "{'op': 'modifier', 'object': 'Title', 'type': 'recipe', 'recipe': 'builtin:letters', 'inputs': {'arrive': 'in', %2}},";
QByteArray title(const QByteArray &place = "'position': [0, 0, 0]", const QByteArray &inputs = "'rise': 0.8, 'turn': 90") {
    return QByteArray(letters).replace("%1", place).replace("%2", inputs);
}
const QByteArray arriving = "{'op': 'key', 'object': 'Title', 'channel': 'number.in', 'keys': [{'frame': 1, 'value': 0, 'ease': 'linear'}, {'frame': 24, 'value': 1}]}";
} // namespace

class PartMotionTests : public QObject {
    Q_OBJECT
private slots:
    void piecesAreWhereTheRecipeHasThem_data() {
        QTest::addColumn<QByteArray>("ops");
        QTest::addColumn<int>("pieces");
        const QByteArray numbers = "{'op': 'number', 'object': 'Title', 'numbers': {'in': 0}},";
        const auto scene = [&](const QByteArray &place, const QByteArray &inputs, const QByteArray &more = {}) {
            QByteArray made = title(place, inputs);
            const qsizetype at = made.indexOf("{'op': 'modifier'");
            made.insert(at, numbers);
            return "[" + made + arriving + more + "]";
        };
        QTest::newRow("rise, turn and grow") << scene("'position': [0, 0, 0]", "'rise': 0.8, 'turn': 90") << 5;
        QTest::newRow("turned more than round") << scene("'position': [0, 0, 0]", "'rise': 0.8, 'turn': 500, 'grow': 0") << 5;
        QTest::newRow("placed, turned and larger") << scene("'position': [3, 1, -2], 'rotation': [20, 130, 10], 'scale': [2, 2, 2]", "'rise': 0.8, 'turn': 90") << 5;
        QTest::newRow("mirrored") << scene("'position': [0, 1, 0], 'scale': [-1, 1, 1]", "'rise': 0.8, 'turn': 90") << 5;
        QTest::newRow("uneven, sliding") << scene("'position': [0, 1, 0], 'scale': [2, 1, 1]", "'rise': 0.8") << 5;
        QTest::newRow("moved by itself") << scene("'position': [0, 0, 0]", "'rise': 0.8, 'turn': 90",
                                                  ", {'op': 'key', 'object': 'Title', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 30, 'value': [4, 2, 0]}]}"
                                                  ", {'op': 'key', 'object': 'Title', 'channel': 'rotation', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 30, 'value': [0, 90, 0]}]}")
                                         << 5;
    }
    void piecesAreWhereTheRecipeHasThem() {
        QFETCH(QByteArray, ops);
        QFETCH(int, pieces);
        Backend backend;
        QCOMPARE(tried(backend, ops), QString());
        const QVector<SceneObject> objects = backend.objects();
        const Timing timing{1, 32, 24};
        const MovingPieces taken(objects, timing);
        QCOMPARE(taken.count(), pieces);
        const QVector<SceneObject> apart = taken.apart(taken.whole());
        QCOMPARE(apart.size(), objects.size() + pieces);
        QVERIFY(cutWhileMoving(apart).isEmpty() && emptyAtRest(apart).isEmpty());
        for (int frame = timing.first; frame <= timing.last; ++frame) {
            const QVector<QVector3D> was = pointsAt(shownScene(objects, frame), [](const SceneObject &) { return true; });
            const QVector<QVector3D> is = pointsAt(shownScene(apart, frame), [](const SceneObject &) { return true; });
            QVERIFY2(std::max(furthest(was, is), furthest(is, was)) < 0.005f,
                     qPrintable(QString("frame %1: %2 points and %3, %4 and %5 apart").arg(frame).arg(was.size()).arg(is.size()).arg(furthest(was, is)).arg(furthest(is, was))));
        }
        // Both Ls are one shape.
        QSet<QString> shapes;
        for (const SceneObject &object : apart.mid(objects.size()))
            shapes.insert(object.meshId);
        QCOMPARE(shapes.size(), pieces - 1);
    }

    // Far from the middle places are rounded, and a letter that has hardly begun to
    // grow is no larger than that.
    void aPageOfLettersComesApart() {
        Backend backend;
        QByteArray page = title();
        page.replace("'HELLO'", "'" + QByteArray("quick brown fox ").repeated(25) + "', 'width': 40");
        page.replace("'position': [0, 0, 0]", "'position': [60, 0, 0]");
        page.insert(page.indexOf("{'op': 'modifier'"), "{'op': 'number', 'object': 'Title', 'numbers': {'in': 0}},");
        QCOMPARE(tried(backend, "[" + page + arriving + "]"), QString());
        const MovingPieces taken(backend.objects(), {1, 24, 24});
        QCOMPARE(taken.count(), 25 * 13);
        const QVector<SceneObject> apart = taken.apart(taken.whole());
        QSet<QString> shapes;
        for (const SceneObject &object : apart)
            if (!object.mesh.isEmpty())
                shapes.insert(object.meshId);
        QVERIFY2(shapes.size() <= 26, qPrintable(QString::number(shapes.size())));
    }

    // The copies an array makes come apart too, and share their shape.
    void copiesOfAnArrayComeApart() {
        Backend backend;
        QByteArray cubes = "{'op': 'add', 'kind': 'cube', 'name': 'Title'}, {'op': 'modifier', 'object': 'Title', 'type': 'array', 'count': 4, 'offset': [2, 0, 0]},";
        QByteArray rest = title();
        rest = rest.mid(rest.indexOf("{'op': 'modifier'"));
        QCOMPARE(tried(backend, "[" + cubes + "{'op': 'number', 'object': 'Title', 'numbers': {'in': 0}}," + rest + arriving + "]"), QString());
        const MovingPieces taken(backend.objects(), {1, 24, 24});
        QCOMPARE(taken.count(), 4);
        const QVector<SceneObject> apart = taken.apart(taken.whole());
        QCOMPARE(apart[1].meshId, apart[4].meshId);
        for (int frame : {1, 5, 9, 15, 24}) {
            const QVector<QVector3D> was = pointsAt(shownScene(backend.objects(), frame), [](const SceneObject &) { return true; });
            const QVector<QVector3D> is = pointsAt(shownScene(apart, frame), [](const SceneObject &) { return true; });
            QVERIFY2(std::max(furthest(was, is), furthest(is, was)) < 0.005f, qPrintable(QString("frame %1: %2 and %3 points").arg(frame).arg(was.size()).arg(is.size())));
        }
    }

    // A texture lies on the letters as on the whole text, and what varies over the
    // whole text goes with them.
    void lettersKeepTheirLooks() {
        Backend backend;
        QByteArray made = title();
        made.insert(made.indexOf("{'op': 'modifier'"), "{'op': 'set', 'object': 'Title', 'texture': {'image': 'builtin:wood', 'size': 0.5}}, {'op': 'number', 'object': 'Title', 'numbers': {'in': 0}},");
        QCOMPARE(tried(backend, "[" + made + arriving + "]"), QString());
        const MovingPieces taken(backend.objects(), {1, 24, 24});
        const QVector<SceneObject> apart = taken.apart(taken.whole());
        QCOMPARE(apart.size(), 6);
        // The Ls are two then, as the wood doesn't start anew on each.
        QVERIFY(apart[3].mesh.vertices.size() == apart[4].mesh.vertices.size() && apart[3].meshId != apart[4].meshId);
        for (const SceneObject &object : apart.mid(1)) {
            QVERIFY(attributeNamed(object.mesh, "uv"));
            QCOMPARE(object.material.texture.size, 1.0f);
        }
    }

    // The pictures of a title that varies are on its letters in the files too.
    void filesHaveLettersThatVary_data() {
        QTest::addColumn<QString>("name");
        for (const char *name : {"a.glb", "a.usda", "a.usdc"})
            QTest::newRow(name) << name;
    }
    void filesHaveLettersThatVary() {
        QFETCH(QString, name);
        QTemporaryDir folder;
        const QString file = folder.filePath(name);
        Backend backend;
        QByteArray made = title();
        made.insert(made.indexOf("{'op': 'modifier'"), "{'op': 'set', 'object': 'Title', 'vary': [{'along': 'height', 'ramp': [[0, '#103080'], [1, '#f0a040']]}]}, {'op': 'number', 'object': 'Title', 'numbers': {'in': 0}},");
        QCOMPARE(tried(backend, "[" + made + arriving + "]"), QString());
        QVERIFY(name.endsWith("glb") ? backend.exportGltf(file) : backend.exportUsd(file));
        Backend other;
        QVERIFY(other.importModel(file));
        int letters = 0;
        for (const SceneObject &object : other.objects())
            if (!object.mesh.isEmpty()) {
                ++letters;
                QVERIFY2(!object.material.texture.image.isEmpty(), qPrintable(object.name));
            }
        QCOMPARE(letters, 5);
    }

    // What isn't pieces that move as wholes stays as it was.
    void theRestStaysTogether() {
        Backend backend;
        // Its letters lean, which no place, turn and size can say.
        QByteArray leaning = title("'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [3, 1, 1]", "'rise': 0, 'turn': 0, 'grow': 0");
        leaning.insert(leaning.indexOf("{'op': 'modifier'"), "{'op': 'number', 'object': 'Title', 'numbers': {'in': 0}},");
        leaning.replace("'recipe': 'builtin:letters', 'inputs': {'arrive': 'in', 'rise': 0, 'turn': 0, 'grow': 0}",
                        "'recipe': {'name': 'Lean', 'inputs': {'arrive': 0}, 'nodes': {'out': {'node': 'parts', 'of': 'base', 'by': 'letters', 'turn': [0, 0, 'arrive * 40']}}, 'result': 'out'}, 'inputs': {'arrive': 'in'}");
        QCOMPARE(tried(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Still'}," + leaning + arriving + "]"), QString());
        QCOMPARE(cutWhileMoving(backend.objects()), QStringList{"Title"});
        const MovingPieces taken(backend.objects(), {1, 20, 24});
        QCOMPARE(taken.count(), 0);
        QVERIFY(taken.apart(taken.whole()) == backend.objects());
    }

    void filesHaveThemAndBringThemBack_data() {
        QTest::addColumn<QString>("name");
        for (const char *name : {"a.glb", "a.usda", "a.usdc"})
            QTest::newRow(name) << name;
    }
    void filesHaveThemAndBringThemBack() {
        QFETCH(QString, name);
        QTemporaryDir folder;
        const QString file = folder.filePath(name);
        Backend backend;
        QByteArray made = title();
        made.insert(made.indexOf("{'op': 'modifier'"), "{'op': 'set', 'object': 'Title', 'color': '#c03010'}, {'op': 'number', 'object': 'Title', 'numbers': {'in': 0}},");
        QCOMPARE(tried(backend, "[{'op': 'scene', 'first': 1, 'last': 32}," + made + arriving + "]"), QString());
        QVERIFY(name.endsWith("glb") ? backend.exportGltf(file) : backend.exportUsd(file));
        QVERIFY2(backend.leftOut().isEmpty(), qPrintable(backend.leftOut().join('\n')));
        QCOMPARE(backend.objects().size(), 1);
        Backend other;
        QVERIFY(other.importModel(file));
        const QVector<SceneObject> was = backend.objects(), back = other.objects();
        QCOMPARE(std::count_if(back.cbegin(), back.cend(), [](const SceneObject &object) { return !object.mesh.isEmpty(); }), 5);
        for (int frame : {1, 6, 11, 17, 24, 32}) {
            const QVector<QVector3D> a = pointsAt(shownScene(was, frame), [](const SceneObject &) { return true; });
            const QVector<QVector3D> b = pointsAt(shownScene(back, frame), [](const SceneObject &) { return true; });
            QVERIFY2(furthest(a, b) < 0.01f || a.isEmpty(), qPrintable(QString("frame %1: %2 apart").arg(frame).arg(furthest(a, b))));
        }
    }
};
QTEST_MAIN(PartMotionTests)
#include "partmotion_tests.moc"
