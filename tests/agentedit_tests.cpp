// omablend edit: the operations through applyOps() on a Backend, each
// checked in the scene as saved and opened again, and the command itself
// through the built binary, as an agent drives it.

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQuaternion>
#include <QTemporaryDir>
#include <QTest>

#include "attributes.h"
#include "backend.h"
#include "describe.h"
#include "lightlevel.h"
#include "meshes.h"
#include "modelling.h"
#include "sceneops.h"

namespace {
// An operation's object without its lasting id, which is another each time.
QJsonObject unmarked(const QJsonValue &object) {
    QJsonObject rest = object.toObject();
    if (rest.contains("id"))
        rest.remove("id");
    else
        rest.insert("id", "missing");
    return rest;
}
// Operations written with ' for ", so they read as JSON in the source
// without escapes (and without raw strings, which moc can't read).
QJsonArray ops(const char *text) {
    QByteArray json(text);
    json.replace('\'', '"');
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("Bad test JSON: %s in %s", qPrintable(error.errorString()), json.constData());
    return document.array();
}

QByteArray bytes(const char *text) {
    QByteArray json(text);
    json.replace('\'', '"');
    return json;
}

struct Applied {
    bool ok = false;
    QJsonArray results;
    QString error;
    int failedAt = -2;
};

Applied apply(Backend &backend, const char *text) {
    Applied applied;
    applied.ok = applyOps(backend, ops(text), &applied.results, &applied.error, &applied.failedAt);
    return applied;
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}

bool near(const QVector3D &a, const QVector3D &b, float tolerance = 1e-4f) { return (a - b).length() <= tolerance; }

struct Result {
    int code = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};
} // namespace

class AgentEditTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    int m_saved = 0;

    QString path(const QString &name) const { return m_dir.filePath(name); }

    // The scene saved and opened again, as the command writes it.
    QVector<SceneObject> reloaded(Backend &backend, Backend &into) {
        const QString file = path(QString("saved-%1.omablend").arg(++m_saved));
        if (!backend.saveAs(file) || !into.open(file))
            qFatal("Could not save and open %s", qPrintable(file));
        return into.storedObjects();
    }

    Result run(const QStringList &arguments, const QByteArray &input = {}) {
        QProcess process;
        process.setWorkingDirectory(m_dir.path());
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        process.write(input);
        process.closeWriteChannel();
        Result result;
        if (!process.waitForFinished(30000)) {
            process.kill();
            process.waitForFinished();
            return result;
        }
        result.code = process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
        result.out = process.readAllStandardOutput();
        result.err = process.readAllStandardError();
        return result;
    }

private slots:
    // Modifiers over the limit make less than was asked, and edit says so.
    void modifiersThatStopShortAreSaid() {
        Backend backend;
        const auto levels = [](int first, int second) {
            const auto subdivision = [](int count) { return QJsonObject{{"type", "subdivision"}, {"levels", count}}; };
            return QJsonArray{QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", "Pebble"},
                                          {"modifiers", QJsonArray{subdivision(first), subdivision(second)}}}};
        };
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(backend, levels(1, 1), &results, &error, &failedAt), qPrintable(error));
        QCOMPARE(cutShort(backend.storedObjects()), QStringList());
        QVERIFY2(applyOps(backend, levels(maxSubdivisionLevel, maxSubdivisionLevel), &results, &error, &failedAt), qPrintable(error));
        QCOMPARE(cutShort(backend.storedObjects()).size(), qsizetype(1));
    }

    // A scene changed once and thrown away keeps no undo, and is otherwise
    // the same scene.
    void aThrowawaySceneKeepsNoHistory() {
        Backend kept, thrown;
        thrown.keepNoHistory();
        const QJsonArray batch{QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", "Box"}},
                               QJsonObject{{"op", "add"}, {"kind", "sphere"}, {"name", "Ball"}, {"parent", "Box"}},
                               QJsonObject{{"op", "set"}, {"object", "Box"}, {"position", QJsonArray{1, 2, 3}}},
                               QJsonObject{{"op", "remove"}, {"object", "Ball"}}};
        for (Backend *backend : {&kept, &thrown}) {
            QJsonArray results;
            QString error;
            int failedAt = -1;
            QVERIFY2(applyOps(*backend, batch, &results, &error, &failedAt), qPrintable(error));
        }
        QVERIFY(kept.canUndo());
        QVERIFY(!thrown.canUndo());
        QVERIFY(sameScene(thrown.storedObjects(), kept.storedObjects()));
    }

    // Shapes.

    void shapesAreMade() {
        Backend backend;
        const Applied made = apply(backend, "[{'op': 'lathe', 'name': 'Drum', 'profile': [[1, 0], [1, 2]], 'segments': 64, 'position': [3, 0, 0], 'color': '#336699'},"
                                            "{'op': 'extrude', 'name': 'Wall', 'outline': [[-2, 0], [2, 0], [2, 3], [-2, 3]],"
                                            " 'holes': [[[-1, 1], [1, 1], [1, 2], [-1, 2]]], 'depth': 0.5},"
                                            "{'op': 'sweep', 'name': 'Pipe', 'radius': 0.1, 'segments': 32, 'path': [[0, 0, 0], [0, 2, 0]], 'onFloor': true},"
                                            "{'op': 'sweep', 'profile': [[-0.1, -0.1], [0.1, -0.1], [0.1, 0.1], [-0.1, 0.1]],"
                                            " 'path': [[0, 0, 0], [1, 0, 0], [1, 0, 1], [0, 0, 1]], 'closed': true}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        const auto &objects = backend.storedObjects();
        QCOMPARE(objects.size(), 4);
        for (const SceneObject &object : objects)
            QVERIFY2(isValidMesh(object.mesh) && isClosedMesh(object.mesh) && meshVolume(object.mesh) > 0, qPrintable(object.name));
        QVERIFY(qAbs(meshVolume(objects[0].mesh) - 2 * M_PI) < 0.05);
        QCOMPARE(objects[0].position, QVector3D(3, 0, 0));
        QCOMPARE(objects[0].color, QColor("#336699"));
        QVERIFY(qAbs(meshVolume(objects[1].mesh) - (12 - 2) * 0.5) < 1e-3);
        QVERIFY(qAbs(meshVolume(objects[2].mesh) - M_PI * 0.01 * 2) < 1e-3);
        QCOMPARE(objects[3].name, QString("Sweep"));
    }

    void badShapesAreRefused() {
        Backend backend;
        const auto refuses = [&](const char *op, const char *said) {
            const Applied applied = apply(backend, op);
            const bool right = !applied.ok && applied.error.contains(said);
            if (!right)
                qWarning("%s", qPrintable(applied.error));
            return right && backend.count() == 0;
        };
        QVERIFY(refuses("[{'op': 'lathe'}]", "needs \"profile\""));
        QVERIFY(refuses("[{'op': 'lathe', 'profile': [[1, 0, 0], [1, 2, 0]]}]", "points [x, y]"));
        QVERIFY(refuses("[{'op': 'lathe', 'profile': [[-1, 0], [1, 2]]}]", "lathe"));
        QVERIFY(refuses("[{'op': 'sweep', 'path': [[0, 0, 0], [1, 0, 0]]}]", "needs a section"));
        QVERIFY(refuses("[{'op': 'extrude', 'outline': [[0, 0], [1, 1], [1, 0], [0, 1]]}]", "extrude"));
        QVERIFY(refuses("[{'op': 'import', 'file': 'nowhere.glb'}]", "nowhere.glb"));
        QVERIFY(refuses("[{'op': 'bevle', 'object': 0}]", "Did you mean"));
    }

    void bevelsAreInSceneUnits() {
        Backend backend;
        // A table top: a cube far wider than it is thick.
        const Applied bevelled = apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Top', 'scale': [2, 0.2, 1]},"
                                                "{'op': 'bevel', 'object': 'Top', 'width': 0.05}]");
        QVERIFY2(bevelled.ok, qPrintable(bevelled.error));
        const SceneObject &top = backend.storedObjects()[0];
        QVERIFY(isClosedMesh(top.mesh));
        // The top face is 0.05 in on every side, however the cube is stretched.
        QVector3D most;
        for (int face : facesToward(top, "top"))
            for (int vertex : top.mesh.faces[face]) {
                const QVector3D at = top.mesh.vertices[vertex] * top.scale;
                most = {qMax(most.x(), at.x()), qMax(most.y(), at.y()), qMax(most.z(), at.z())};
            }
        QVERIFY2(near(most, {0.95f, 0.1f, 0.45f}, 1e-3f), qPrintable(QString("%1 %2 %3").arg(most.x()).arg(most.y()).arg(most.z())));
        // A smooth ball has no sharp edges to cut.
        const Applied ball = apply(backend, "[{'op': 'add', 'kind': 'sphere', 'name': 'Ball'}, {'op': 'bevel', 'object': 'Ball'}]");
        QVERIFY(!ball.ok && ball.error.contains("no edges sharper"));
    }

    // A named value set on a part, kept through an edit, changed and removed.
    void attributesAreSetByName() {
        Backend backend;
        const Applied made = apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'},"
                                            "{'op': 'attribute', 'object': 'Box', 'name': 'paint', 'on': 'face', 'type': 'color',"
                                            " 'faces': 'top', 'value': [1, 0, 0, 1]},"
                                            "{'op': 'attribute', 'object': 'Box', 'name': 'crease', 'on': 'edge', 'type': 'number',"
                                            " 'edges': 'top', 'value': 0.5},"
                                            "{'op': 'attribute', 'object': 'Box', 'name': 'paint', 'faces': [0], 'value': [0, 1, 0, 1]},"
                                            "{'op': 'inset', 'object': 'Box', 'amount': 0.1}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        const PolyMesh mesh = backend.objects()[0].mesh;
        QVERIFY(attributesFit(mesh));
        const Attribute *paint = attributeNamed(mesh, "paint"), *crease = attributeNamed(mesh, "crease");
        QVERIFY(paint && crease);
        // The top's middle and the four faces of its border are red, the
        // front green, and four edges are creased.
        int red = 0, green = 0;
        for (int f = 0; f < mesh.faces.size(); ++f)
            red += paint->values[f * 4] == 1, green += paint->values[f * 4 + 1] == 1;
        QCOMPARE(red, 5);
        QCOMPARE(green, 1);
        QCOMPARE(crease->values.count(0.5f), 4);

        const QJsonObject said = describeScene(backend.objects(), Timing(), 1, {})
                                     .value("objects").toArray()[0].toObject();
        const QJsonArray list = said.value("attributes").toArray();
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0]["name"].toString(), QString("paint"));
        QCOMPARE(list[1]["max"].toDouble(), 0.5);

        const auto refusal = [&](const char *text) { return apply(backend, text).error; };
        QVERIFY(refusal("[{'op': 'attribute', 'object': 'Box', 'name': 'new', 'value': 1}]").contains("no attribute"));
        QVERIFY(refusal("[{'op': 'attribute', 'object': 'Box', 'name': 'paint', 'value': 1}]").contains("list of 4 numbers"));
        QVERIFY(refusal("[{'op': 'attribute', 'object': 'Box', 'name': 'paint', 'on': 'point', 'value': [1, 1, 1, 1]}]").contains("already"));
        QVERIFY(refusal("[{'op': 'attribute', 'object': 'Box', 'name': 'paint'}]").contains("needs one of value"));
        QVERIFY(refusal("[{'op': 'attribute', 'object': 'Box', 'name': 'w', 'on': 'point', 'type': 'number', 'points': [99], 'value': 1}]").contains("isn't one of them"));
        QVERIFY(refusal("[{'op': 'attribute', 'object': 'Box', 'name': 'w', 'on': 'point', 'type': 'number', 'values': [1]}]").contains("1 values"));
        QVERIFY(backend.objects()[0].mesh == mesh);

        QVERIFY(apply(backend, "[{'op': 'attribute', 'object': 'Box', 'name': 'paint', 'remove': true}]").ok);
        QCOMPARE(backend.objects()[0].mesh.attributes.size(), 1);
        QVERIFY(refusal("[{'op': 'attribute', 'object': 'Box', 'name': 'paint', 'remove': true}]").contains("no attribute"));
    }

    void insetAndExtrudeMakeARecess() {
        Backend backend;
        const Applied box = apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 2},"
                                           "{'op': 'inset', 'object': 'Box', 'amount': 0.2},"
                                           "{'op': 'extrudeFaces', 'object': 'Box', 'faces': [2], 'amount': 0.0},"
                                           "{'op': 'set', 'object': 'Box', 'rotation': [0, 30, 0]}]");
        QVERIFY2(box.ok, qPrintable(box.error));
        Backend recess;
        const Applied made = apply(recess, "[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'scale': 2},"
                                           "{'op': 'inset', 'object': 'Box', 'faces': 'front', 'amount': 0.2}]");
        QVERIFY2(made.ok, qPrintable(made.error));
        const SceneObject inset = recess.storedObjects()[0];
        // The four quads of the border face front as well: the middle is the
        // one with its number kept.
        QCOMPARE(facesToward(inset, "front").size(), 5);
        QVERIFY(qAbs(meshVolume(inset.mesh) - 1) < 1e-4); // Nothing lost yet.
        int middle = -1;
        PolyMesh cube = makePrimitive("cube");
        SceneObject plain = inset;
        plain.mesh = cube;
        middle = *facesToward(plain, "front").cbegin();
        const Applied pushed = apply(recess, qPrintable(QString("[{'op': 'extrudeFaces', 'object': 'Box', 'faces': [%1], 'amount': -0.5}]").arg(middle)));
        QVERIFY2(pushed.ok, qPrintable(pushed.error));
        const SceneObject &box2 = recess.storedObjects()[0];
        QVERIFY(isClosedMesh(box2.mesh));
        // 1.6 x 1.6 x 0.5 out of 2 x 2 x 2, at the mesh's half size.
        QVERIFY(qAbs(meshVolume(box2.mesh) * 8 - (8 - 1.6 * 1.6 * 0.5)) < 1e-3);
    }

    void booleansCutJoinAndKeep() {
        const char *scene = "[{'op': 'add', 'kind': 'cube', 'name': 'Block', 'scale': [2, 1, 2], 'position': [1, 0, 0]},"
                            "{'op': 'add', 'kind': 'cube', 'name': 'Tool', 'scale': 1, 'position': [1, 0.5, 0], 'rotation': [0, 90, 0]},"
                            "{'op': 'boolean', 'object': 'Block', 'with': ['Tool'], 'how': '%1', 'keep': %2}]";
        const QHash<QString, double> volumes{{"difference", 4 - 0.5}, {"union", 4 + 0.5}, {"intersection", 0.5}};
        for (auto it = volumes.cbegin(); it != volumes.cend(); ++it) {
            Backend backend;
            const Applied cut = apply(backend, qPrintable(QString(scene).arg(it.key(), it.key() == "union" ? "true" : "false")));
            QVERIFY2(cut.ok, qPrintable(cut.error));
            QCOMPARE(backend.count(), it.key() == "union" ? 2 : 1);
            const SceneObject &block = backend.storedObjects()[0];
            QCOMPARE(block.name, QString("Block"));
            QVERIFY(isClosedMesh(block.mesh));
            const double volume = meshVolume(block.mesh) * 4; // Its scale's.
            QVERIFY2(qAbs(volume - it.value()) < 1e-3, qPrintable(QString("%1: %2").arg(it.key()).arg(volume)));
        }
        Backend open;
        const Applied plane = apply(open, "[{'op': 'add', 'kind': 'plane', 'name': 'Sheet'}, {'op': 'add', 'kind': 'cube', 'name': 'C'},"
                                          "{'op': 'boolean', 'object': 'C', 'with': ['Sheet']}]");
        QVERIFY(!plane.ok && plane.error.contains("\"Sheet\" has an open border"));
        const Applied self = apply(open, "[{'op': 'boolean', 'object': 'C', 'with': ['C']}]");
        QVERIFY(!self.ok && self.error.contains("the object itself"));
        const Applied missing = apply(open, "[{'op': 'boolean', 'object': 'C', 'with': ['Nothing']}]");
        QVERIFY2(!missing.ok && missing.error.contains("with: ") && !missing.error.contains("objects:"), qPrintable(missing.error));
    }

    // A cutter that cuts nothing is an error, not a cutter gone for nothing:
    // well away, only touching a face, or in the hole an earlier one made.
    void aCutThatMissesIsRefused() {
        const char *scene = "[{'op': 'add', 'kind': 'cube', 'name': 'Block'},"
                            "{'op': 'add', 'kind': 'cube', 'name': 'Hit', 'scale': [0.5, 2, 0.5]},"
                            "{'op': 'add', 'kind': 'cube', 'name': 'Tool', 'scale': 0.25, 'position': [%1]},"
                            "{'op': 'boolean', 'object': 'Block', 'with': ['Hit', 'Tool']}]";
        for (const char *where : {"3, 0, 0", "0.625, 0, 0", "0, 0, 0"}) {
            Backend backend;
            const Applied cut = apply(backend, qPrintable(QString(scene).arg(where)));
            QVERIFY2(!cut.ok && cut.error.contains("\"Block\": \"Tool\" doesn't reach into it"), qPrintable(where + (": " + cut.error)));
        }
        // A nick in a corner is a cut, and so is taking off a whole part.
        Backend backend;
        const Applied nick = apply(backend, qPrintable(QString(scene).arg("0.62, 0.62, 0.62")));
        QVERIFY2(nick.ok, qPrintable(nick.error));
        const Applied part = apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Pair'},"
                                            "{'op': 'add', 'kind': 'cube', 'name': 'Second', 'position': [3, 0, 0]},"
                                            "{'op': 'boolean', 'object': 'Pair', 'with': ['Second'], 'how': 'union'},"
                                            "{'op': 'add', 'kind': 'cube', 'name': 'Eater', 'position': [3, 0, 0], 'scale': 2},"
                                            "{'op': 'boolean', 'object': 'Pair', 'with': ['Eater']}]");
        QVERIFY2(part.ok, qPrintable(part.error));

        // In the window the same is said, and nothing changes.
        Backend window;
        const int block = window.add("cube"), tool = window.add("sphere");
        window.previewTransform(tool, {4, 0, 0}, {}, {1, 1, 1});
        window.commitTransform(tool);
        window.select(block);
        window.selectObjects({tool, block});
        QCOMPARE(window.selectedId(), block);
        QVERIFY(!window.combineSelected("difference"));
        QCOMPARE(window.count(), 2);
        QCOMPARE(window.error(), QString("Sphere doesn't reach into Cube, so there is nothing to cut out."));
        QVERIFY(window.combineSelected("union"));
        QCOMPARE(window.error(), QString());
    }

    void importsLandInTheScene() {
        // Written by Omablend itself, and read back beside what is there.
        Backend source;
        QVERIFY(apply(source, "[{'op': 'add', 'kind': 'cube', 'name': 'Seat', 'position': [1, 0, 0], 'color': '#aa3322'},"
                              "{'op': 'add', 'kind': 'cone', 'name': 'Leg'}]").ok);
        QVERIFY(source.exportGltf(m_dir.filePath("chair.glb")));
        Backend backend;
        backend.setImageFolder(m_dir.path());
        const Applied in = apply(backend, "[{'op': 'add', 'kind': 'plane', 'name': 'Floor'},"
                                          "{'op': 'import', 'file': 'chair.glb', 'name': 'Chair', 'position': [0, 1, 0], 'rotation': [0, 90, 0],"
                                          " 'scale': 2, 'parent': 'Floor'}]");
        QVERIFY2(in.ok, qPrintable(in.error));
        QCOMPARE(backend.count(), 3);
        const SceneObject &seat = backend.storedObjects()[1];
        QCOMPARE(seat.name, QString("Chair Seat"));
        QCOMPARE(seat.parent, backend.storedObjects()[0].id);
        QVERIFY(near(seat.position, {0, 1, -2}));
        QVERIFY(near(seat.scale, {2, 2, 2}));
        QCOMPARE(in.results[1].toObject().value("objects").toArray().size(), 2);
    }

    void initTestCase() {
        QVERIFY(m_dir.isValid());
        QVERIFY2(QFileInfo(qEnvironmentVariable("OMABLEND")).isExecutable(), "OMABLEND names no binary");
    }

    void addsEveryKind() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [1, 2, 3], 'rotation': [0, 45, 0], 'scale': [2, 1, 1],"
            " 'color': '#ff0000', 'metallic': 0.5, 'roughness': 0.2, 'emission': 3, 'shading': 'flat', 'visible': false},"
            "{'op': 'add', 'kind': 'sphere', 'scale': 0.5},"
            "{'op': 'add', 'kind': 'cylinder'}, {'op': 'add', 'kind': 'cone'}, {'op': 'add', 'kind': 'torus'},"
            "{'op': 'add', 'kind': 'plane', 'parent': 'Box'},"
            "{'op': 'add', 'kind': 'mesh', 'name': 'Tri', 'mesh': {'vertices': [[0,0,0],[1,0,0],[0,1,0]], 'faces': [[0,1,2]]}},"
            "{'op': 'add', 'kind': 'sun', 'strength': 2, 'shadows': false, 'color': '#fff4e0'},"
            "{'op': 'add', 'kind': 'point', 'position': [0, 3, 0]},"
            "{'op': 'add', 'kind': 'spot', 'spotAngle': 30},"
            "{'op': 'add', 'kind': 'camera', 'fov': 35, 'active': true, 'position': [0, 1, 5]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QCOMPARE(applied.results.size(), 11);
        QCOMPARE(unmarked(applied.results[0].toObject().value("objects").toArray()[0]),
                 (QJsonObject{{"index", 0}, {"name", "Box"}}));
        QCOMPARE(applied.results[1].toObject().value("objects").toArray()[0].toObject().value("name").toString(),
                 QString("Sphere"));

        Backend opened;
        const QVector<SceneObject> objects = reloaded(backend, opened);
        QCOMPARE(objects.size(), 11);
        const SceneObject &box = objects[0];
        QCOMPARE(box.name, QString("Box"));
        QCOMPARE(box.position, QVector3D(1, 2, 3));
        QCOMPARE(box.rotation, QVector3D(0, 45, 0));
        QCOMPARE(box.scale, QVector3D(2, 1, 1));
        QCOMPARE(box.color, QColor("#ff0000"));
        QCOMPARE(box.material.metallic, 0.5f);
        QCOMPARE(box.material.roughness, 0.2f);
        QCOMPARE(box.material.emission, 3.0f);
        QCOMPARE(box.material.shading, Shading::Flat);
        QVERIFY(!box.visible);
        QCOMPARE(objects[1].scale, QVector3D(0.5f, 0.5f, 0.5f));
        QStringList kinds;
        for (const SceneObject &object : objects)
            kinds << object.kind;
        QCOMPARE(kinds, (QStringList{"cube", "sphere", "cylinder", "cone", "torus", "plane", "mesh", "sun", "point", "spot", "camera"}));
        QCOMPARE(parentRows(objects)[5], 0);
        QCOMPARE(objects[6].mesh.faces.size(), 1);
        QCOMPARE(objects[6].mesh.vertices.size(), 3);
        QCOMPARE(objects[7].strength, 2.0f);
        QVERIFY(!objects[7].castsShadow);
        QCOMPARE(objects[8].position, QVector3D(0, 3, 0));
        QCOMPARE(objects[9].spotAngle, 30.0f);
        QCOMPARE(objects[10].fieldOfView, 35.0f);
        QVERIFY(objects[10].activeCamera);
    }

    void setsEveryField() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'B'},"
                               "{'op': 'add', 'kind': 'spot', 'name': 'Lamp'}, {'op': 'add', 'kind': 'camera', 'name': 'Cam'},"
                               "{'op': 'add', 'kind': 'camera', 'name': 'Cam2'}]").ok);
        const Applied applied = apply(backend, "["
            "{'op': 'set', 'objects': ['A', 1], 'position': [1, 2, 3], 'rotation': [10, 20, 30], 'scale': [1, 2, 3],"
            " 'color': '#00ff00', 'metallic': 1, 'roughness': 0, 'emission': 2, 'shading': 'smooth'},"
            "{'op': 'set', 'object': 'B', 'move': [0, 0.5, 0], 'rotate': [0, 90, 0], 'scaleBy': 2, 'visible': false, 'name': 'Bee'},"
            "{'op': 'set', 'object': 'Lamp', 'strength': 7, 'angle': 60, 'shadows': false, 'color': [0, 0, 1]},"
            "{'op': 'set', 'object': 'Cam2', 'fieldOfView': 70, 'active': true}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QCOMPARE(applied.results[0].toObject().value("objects").toArray().size(), 2);
        Backend opened;
        const QVector<SceneObject> objects = reloaded(backend, opened);
        QCOMPARE(objects[0].position, QVector3D(1, 2, 3));
        QCOMPARE(objects[0].rotation, QVector3D(10, 20, 30));
        QCOMPARE(objects[0].scale, QVector3D(1, 2, 3));
        QCOMPARE(objects[0].color, QColor("#00ff00"));
        QCOMPARE(objects[0].material.metallic, 1.0f);
        QCOMPARE(objects[0].material.roughness, 0.0f);
        QCOMPARE(objects[0].material.emission, 2.0f);
        QCOMPARE(objects[0].material.shading, Shading::Smooth);
        QCOMPARE(objects[1].name, QString("Bee"));
        QCOMPARE(objects[1].position, QVector3D(1, 2.5f, 3));
        QCOMPARE(objects[1].rotation, QVector3D(10, 110, 30));
        QCOMPARE(objects[1].scale, QVector3D(2, 4, 6));
        QVERIFY(!objects[1].visible);
        QCOMPARE(objects[2].strength, 7.0f);
        QCOMPARE(objects[2].spotAngle, 60.0f);
        QVERIFY(!objects[2].castsShadow);
        QCOMPARE(objects[2].color, QColor("#0000ff"));
        QCOMPARE(objects[4].fieldOfView, 70.0f);
        QVERIFY(objects[4].activeCamera);
        QVERIFY(!objects[3].activeCamera);
    }

    void removesDuplicatesAndParents() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Chair', 'position': [1, 0, 0]},"
            "{'op': 'add', 'kind': 'sphere', 'name': 'Gone'},"
            "{'op': 'duplicate', 'object': 'Chair', 'offset': [2, 0, 0], 'count': 2, 'name': 'Seat'},"
            "{'op': 'duplicate', 'object': 'Chair'},"
            "{'op': 'remove', 'object': 'Gone'},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Table'},"
            "{'op': 'parent', 'objects': ['Seat', 'Seat 2'], 'parent': 'Table'},"
            "{'op': 'parent', 'object': 'Chair', 'parent': 'Table'},"
            "{'op': 'unparent', 'object': 'Chair'}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        // The copies by their places after the batch: Gone's removal moved them up.
        const QJsonArray copies = applied.results[2].toObject().value("objects").toArray();
        QCOMPARE(unmarked(copies[0]), (QJsonObject{{"index", 1}, {"name", "Seat"}}));
        QCOMPARE(unmarked(copies[1]), (QJsonObject{{"index", 2}, {"name", "Seat 2"}}));
        const QJsonObject removed = applied.results[4].toObject();
        QVERIFY(removed.value("removed").toBool());
        QCOMPARE(removed.value("objects").toArray()[0].toObject(), (QJsonObject{{"index", 1}, {"name", "Gone"}}));

        Backend opened;
        const QVector<SceneObject> objects = reloaded(backend, opened);
        QCOMPARE(objects.size(), 5);
        QCOMPARE(objects[1].position, QVector3D(3, 0, 0));
        QCOMPARE(objects[2].position, QVector3D(5, 0, 0));
        // With no offset a copy is exactly where its original is.
        QCOMPARE(objects[3].position, QVector3D(1, 0, 0));
        const QVector<int> parents = parentRows(objects);
        QCOMPARE(parents, (QVector<int>{-1, 4, 4, -1, -1}));
    }

    void duplicateMovesKeysWithTheCopy() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Ball'},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 24, 'value': [4, 0, 0], 'ease': 'linear'}]},"
            "{'op': 'duplicate', 'object': 'Ball', 'offset': [0, 0, 2]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const Track *track = trackFor(backend.storedObjects()[1].tracks, Channel::Position);
        QVERIFY(track);
        QCOMPARE(track->keys[0].value, QVector3D(0, 0, 2));
        QCOMPARE(track->keys[1].value, QVector3D(4, 0, 2));
        QCOMPARE(track->keys[1].ease, Ease::Linear);
    }

    void modifiers() {
        Backend backend;
        Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Leg', 'scale': [0.1, 1, 0.1],"
            " 'modifiers': [{'type': 'array', 'count': 2, 'offset': [-2.2, 0, 0]}, {'type': 'mirror', 'axes': [false, false, true]}]},"
            "{'op': 'modifier', 'object': 'Leg', 'type': 'subdivision', 'levels': 2},"
            "{'op': 'modifier', 'object': 'Leg', 'index': 0, 'count': 3, 'offset': [-1, 0, 0]},"
            "{'op': 'modifier', 'object': 'Leg', 'index': -1, 'enabled': false},"
            "{'op': 'modifier', 'object': 'Leg', 'index': 1, 'axes': [true, false, false]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QCOMPARE(applied.results[1].toObject().value("modifiers").toArray(), (QJsonArray{2}));
        Backend opened;
        QVector<SceneObject> objects = reloaded(backend, opened);
        QCOMPARE(objects[0].modifiers.size(), 3);
        QCOMPARE(objects[0].modifiers[0].count, 3);
        QCOMPARE(objects[0].modifiers[0].offset, QVector3D(-1, 0, 0));
        QVERIFY(objects[0].modifiers[1].axes[0] && !objects[0].modifiers[1].axes[2]);
        QCOMPARE(objects[0].modifiers[2].levels, 2);
        QVERIFY(!objects[0].modifiers[2].enabled);

        applied = apply(backend, "[{'op': 'modifier', 'object': 'Leg', 'index': 2, 'remove': true},"
                                 "{'op': 'modifier', 'object': 'Leg', 'index': 0, 'apply': true}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        Backend again;
        objects = reloaded(backend, again);
        QCOMPARE(objects[0].modifiers.size(), 1);
        QCOMPARE(objects[0].modifiers[0].type, Modifier::Mirror);
        QCOMPARE(objects[0].mesh.faces.size(), 18); // three cubes baked in
    }

    void checkSaysWhatASkinIs() {
        const Result made = run({"edit", "skinned.omablend", "--new", "--ops", "-"}, R"([
            {"op": "add", "kind": "cylinder", "name": "Arm", "position": [0, 1, 0], "scale": [0.4, 2, 0.4]},
            {"op": "skeleton", "bones": [{"name": "Upper", "head": [0, 0, 0], "tail": [0, 1, 0]},
                                         {"name": "Lower", "head": [0, 1, 0], "tail": [0, 2, 0], "parent": "Upper"}]},
            {"op": "skin", "object": "Arm", "bones": ["Upper", "Lower"]}])");
        QVERIFY2(made.code == 0, made.err.constData());
        const Result text = run({"check", "skinned.omablend"});
        QVERIFY2(text.out.contains("skin on 2 bones"), text.out.constData());
        const Result json = run({"check", "skinned.omablend", "--json"});
        QVERIFY2(json.out.contains("\"method\":\"linear\"") && json.out.contains("\"weight:Lower\""), json.out.constData());
    }

    void checkSaysWhichShapesThereAre() {
        const Result made = run({"edit", "shaped.omablend", "--new", "--ops", "-"}, R"([
            {"op": "add", "kind": "sphere", "name": "Head"},
            {"op": "shape", "object": "Head", "name": "smile", "weight": 0.5},
            {"op": "shape", "object": "Head", "name": "blink", "weight": "frame / 10"}])");
        QVERIFY2(made.code == 0, made.err.constData());
        const Result text = run({"check", "shaped.omablend"});
        QVERIFY2(text.out.contains("shapes smile 0.5, blink = frame / 10"), text.out.constData());
        const Result json = run({"check", "shaped.omablend", "--json"});
        QVERIFY2(json.out.contains("\"smile\"") && json.out.contains("\"formula\":\"frame / 10\""), json.out.constData());
    }

    void keysAndTiming() {
        Backend backend;
        Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'sphere', 'name': 'Ball'},"
            "{'op': 'scene', 'first': 1, 'last': 48, 'fps': 30, 'width': 640, 'height': 360, 'background': '#202020', 'transparent': true},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'keys': [{'frame': 1}, {'frame': 24, 'value': [3, 0, 0], 'ease': 'linear'}, {'frame': 48, 'value': [3, 2, 0]}]},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'visible', 'frame': 40, 'value': false},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'color', 'frame': 10, 'value': '#ff0000'},"
            "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'frame': 48, 'ease': 'constant'}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        Backend opened;
        QVector<SceneObject> objects = reloaded(backend, opened);
        QCOMPARE(opened.timing(), (Timing{1, 48, 30}));
        QCOMPARE(opened.renderWidth(), 640);
        QCOMPARE(opened.renderHeight(), 360);
        QCOMPARE(opened.renderBackground(), QColor("#202020"));
        QVERIFY(opened.renderTransparent());
        const Track *position = trackFor(objects[0].tracks, Channel::Position);
        QVERIFY(position);
        QCOMPARE(position->keys.size(), 3);
        QCOMPARE(position->keys[0].value, QVector3D(0, 0, 0));
        QCOMPARE(position->keys[1].ease, Ease::Linear);
        QCOMPARE(position->keys[2].value, QVector3D(3, 2, 0));
        QCOMPARE(position->keys[2].ease, Ease::Constant);
        QCOMPARE(trackFor(objects[0].tracks, Channel::Visible)->keys[0].value.x(), 0.0f);
        QCOMPARE(trackFor(objects[0].tracks, Channel::Color)->keys[0].value, QVector3D(1, 0, 0));

        applied = apply(backend, "[{'op': 'unkey', 'object': 'Ball', 'channel': 'position', 'frame': 24},"
                                 "{'op': 'unkey', 'object': 'Ball', 'channel': 'color'}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QCOMPARE(trackFor(backend.storedObjects()[0].tracks, Channel::Position)->keys.size(), 2);
        QVERIFY(!trackFor(backend.storedObjects()[0].tracks, Channel::Color));

        // Cleared at frame 48, the ball keeps the pose it shows there.
        applied = apply(backend, "[{'op': 'clearAnimation', 'object': 'Ball', 'frame': 48}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QVERIFY(backend.storedObjects()[0].tracks.isEmpty());
        QCOMPARE(backend.storedObjects()[0].position, QVector3D(3, 2, 0));
        QVERIFY(!backend.storedObjects()[0].visible);

        applied = apply(backend, "[{'op': 'unkey', 'object': 'Ball'}]");
        QVERIFY(!applied.ok);
        QVERIFY2(applied.error.contains("has no keys"), qPrintable(applied.error));
    }

    // The keyed-value rule: a channel with keys needs frame or rest, and
    // frame needs keys.
    void keyedValues() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Box'},"
                               "{'op': 'key', 'object': 'Box', 'channel': 'position', 'keys': [{'frame': 1, 'value': [0, 0, 0]}, {'frame': 24, 'value': [2, 0, 0]}]}]").ok);

        Applied applied = apply(backend, "[{'op': 'set', 'object': 'Box', 'position': [5, 0, 0]}]");
        QVERIFY(!applied.ok);
        QCOMPARE(applied.failedAt, 0);
        QVERIFY2(applied.error.contains("\"frame\": n") && applied.error.contains("\"rest\": true"), qPrintable(applied.error));

        applied = apply(backend, "[{'op': 'set', 'object': 'Box', 'color': '#ff0000', 'frame': 12}]");
        QVERIFY(!applied.ok);
        QVERIFY2(applied.error.contains("has no keys on color")
                     && applied.error.contains("\"op\": \"key\""),
                 qPrintable(applied.error));

        applied = apply(backend, "[{'op': 'set', 'object': 'Box', 'position': [5, 1, 0], 'frame': 12}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const Track *track = trackFor(backend.storedObjects()[0].tracks, Channel::Position);
        QCOMPARE(track->keys.size(), 3);
        QCOMPARE(track->keys[1].frame, 12);
        QCOMPARE(track->keys[1].value, QVector3D(5, 1, 0));
        QCOMPARE(backend.storedObjects()[0].position, QVector3D(0, 0, 0));

        applied = apply(backend, "[{'op': 'set', 'object': 'Box', 'position': [0, 7, 0], 'rest': true}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QCOMPARE(backend.storedObjects()[0].position, QVector3D(0, 7, 0));
        QCOMPARE(trackFor(backend.storedObjects()[0].tracks, Channel::Position)->keys.size(), 3);

        // A channel with no keys takes the value with neither, as rest.
        applied = apply(backend, "[{'op': 'set', 'object': 'Box', 'color': '#ff0000'}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QCOMPARE(backend.storedObjects()[0].color, QColor("#ff0000"));
        QVERIFY(!trackFor(backend.storedObjects()[0].tracks, Channel::Color));
    }

    void parentCarriesChild() {
        Backend backend;
        Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Table', 'position': [0, 1, 0]},"
            "{'op': 'add', 'kind': 'sphere', 'name': 'Vase', 'position': [0.5, 1.5, 0], 'parent': 'Table'},"
            "{'op': 'set', 'object': 'Table', 'move': [2, 0, 0], 'rotate': [0, 90, 0]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        Backend opened;
        const QVector<SceneObject> objects = reloaded(backend, opened);
        QVERIFY(near(objects[0].position, {2, 1, 0}));
        // Turned a quarter about the table's centre, then moved with it.
        QVERIFY2(near(objects[1].position, {2, 1.5f, -0.5f}), qPrintable(QString("%1 %2 %3").arg(objects[1].position.x()).arg(objects[1].position.y()).arg(objects[1].position.z())));

        // Moving both in one list leaves each where asked, not carried twice.
        applied = apply(backend, "[{'op': 'set', 'objects': ['Table', 'Vase'], 'move': [0, 0, 1]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QVERIFY(near(backend.storedObjects()[0].position, {2, 1, 1}));
        QVERIFY(near(backend.storedObjects()[1].position, {2, 1.5f, 0.5f}));
    }

    // In a scene with keys a value given with no frame goes in as given,
    // whatever a keyed parent shows at the first frame.
    void childOfKeyedParentTakesExactValues() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Parent'},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Child', 'parent': 'Parent'},"
            "{'op': 'key', 'object': 'Parent', 'channel': 'position', 'keys': [{'frame': 1, 'value': [5, 0, 0]}, {'frame': 24, 'value': [0, 0, 0]}]},"
            "{'op': 'set', 'object': 'Child', 'position': [1.25, 2, 3]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        Backend opened;
        QCOMPARE(reloaded(backend, opened)[1].position, QVector3D(1.25f, 2, 3));
    }

    // A parent and its child in one list, in either order, in a scene with
    // keys: each ends where asked, never carried twice.
    void parentAndChildInOneListWithKeys_data() {
        QTest::addColumn<QByteArray>("batch");
        QTest::newRow("child first") << bytes("[{'op': 'set', 'objects': ['Child', 'Parent'], 'move': [0, 0, 1]}]");
        QTest::newRow("parent first") << bytes("[{'op': 'set', 'objects': ['Parent', 'Child'], 'move': [0, 0, 1]}]");
    }

    void parentAndChildInOneListWithKeys() {
        QFETCH(QByteArray, batch);
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'name': 'Parent', 'position': [1, 0, 0]},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'Child', 'position': [2, 0, 0], 'parent': 'Parent'},"
                               "{'op': 'add', 'kind': 'cube', 'name': 'Spinner'},"
                               "{'op': 'key', 'object': 'Spinner', 'channel': 'rotation', 'frame': 1}]").ok);
        QJsonArray results;
        QString error;
        int at;
        QVERIFY2(applyOps(backend, QJsonDocument::fromJson(batch).array(), &results, &error, &at), qPrintable(error));
        Backend opened;
        const QVector<SceneObject> objects = reloaded(backend, opened);
        QCOMPARE(objects[0].position, QVector3D(1, 0, 1));
        QCOMPARE(objects[1].position, QVector3D(2, 0, 1));
    }

    // Turns are keyed as typed, for one object or several.
    void keysTurnsAsTyped() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'B'},"
            "{'op': 'key', 'objects': ['A', 'B'], 'channel': 'rotation', 'keys': [{'frame': 1}, {'frame': 48}], 'ease': 'linear'},"
            "{'op': 'set', 'objects': ['A', 'B'], 'rotation': [0, 720, 0], 'frame': 48},"
            "{'op': 'set', 'object': 'A', 'rotation': [0, 0, 0], 'frame': 1}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        Backend opened;
        const QVector<SceneObject> objects = reloaded(backend, opened);
        for (const SceneObject &object : objects) {
            const Track *track = trackFor(object.tracks, Channel::Rotation);
            QVERIFY(track);
            QCOMPARE(track->keys.size(), 2);
            QCOMPARE(track->keys[0].ease, Ease::Linear);
            QCOMPARE(track->keys[1].value, QVector3D(0, 720, 0));
        }
        // A value the same as what is shown there still makes the key "frame" asks for.
        QVERIFY(apply(backend, "[{'op': 'set', 'object': 'A', 'rotation': [0, 360, 0], 'frame': 24}]").ok);
        QVERIFY(hasKey(backend.storedObjects()[0].tracks, Channel::Rotation, 24));
    }

    void arrayStepFollowsTheScale() {
        Backend backend;
        QVERIFY(apply(backend, "[{'op': 'add', 'kind': 'cube', 'scale': [0.1, 1, 0.1], 'modifiers': [{'type': 'array'}]}]").ok);
        Backend opened;
        QCOMPARE(reloaded(backend, opened)[0].modifiers[0].offset, QVector3D(0.1f, 0, 0));
    }

    void restCameraParentAndFrames() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Box'}, {'op': 'add', 'kind': 'cube', 'name': 'Lid', 'parent': 'Box'},"
            "{'op': 'add', 'kind': 'camera', 'name': 'One'}, {'op': 'add', 'kind': 'camera', 'name': 'Two'},"
            "{'op': 'scene', 'camera': 'Two'},"
            "{'op': 'key', 'objects': ['Box', 'Lid'], 'channel': 'color', 'keys': [{'frame': 1, 'value': [1, 0, 0]}, {'frame': 12}, {'frame': 24}]},"
            "{'op': 'set', 'object': 'Box', 'color': '#00ff00', 'rest': true},"
            "{'op': 'set', 'object': 'Lid', 'parent': null},"
            "{'op': 'unkey', 'object': 'Lid', 'channel': 'color', 'frames': [12, 24]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        QCOMPARE(applied.results[5].toObject().value("objects").toArray().size(), 2);
        Backend opened;
        const QVector<SceneObject> objects = reloaded(backend, opened);
        QCOMPARE(opened.activeCameraId(), objects[3].id);
        QCOMPARE(objects[0].color, QColor("#00ff00"));
        QCOMPARE(trackFor(objects[0].tracks, Channel::Color)->keys.size(), 3);
        QCOMPARE(trackFor(objects[0].tracks, Channel::Color)->keys[0].value, QVector3D(1, 0, 0));
        QCOMPARE(parentRows(objects)[1], -1);
        QCOMPARE(trackFor(objects[1].tracks, Channel::Color)->keys.size(), 1);

        const Applied missing = apply(backend, "[{'op': 'unkey', 'object': 'Lid', 'channel': 'color', 'frame': 30}]");
        QVERIFY(!missing.ok);
        QVERIFY2(missing.error.contains("no color key at frame 30; its color keys are at 1"), qPrintable(missing.error));
    }

    void looksAt() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Target', 'position': [1, 0.5, -2]},"
            "{'op': 'add', 'kind': 'camera', 'position': [4, 3, 5], 'lookAt': 'Target'},"
            "{'op': 'add', 'kind': 'spot', 'position': [0, 4, 0], 'lookAt': [0, 0, 0]},"
            "{'op': 'add', 'kind': 'sun', 'position': [0, 4, 0], 'lookAt': [3, 4, 0]}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const QVector<SceneObject> &objects = backend.storedObjects();
        auto forward = [](const SceneObject &object) {
            return QQuaternion::fromEulerAngles(object.rotation).rotatedVector({0, 0, -1});
        };
        QVERIFY(near(forward(objects[1]), (QVector3D(1, 0.5f, -2) - QVector3D(4, 3, 5)).normalized(), 1e-3f));
        QVERIFY(near(objects[2].rotation, {-90, 0, 0}));
        QVERIFY(near(forward(objects[3]), {1, 0, 0}, 1e-3f));
    }

    // A light set by the light it gives where it looks: the strength is
    // worked out once and stored, so the file means what it always did.
    void setsLightsByBrightness() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'position': [0, 0.5, 0]},"
            "{'op': 'add', 'kind': 'spot', 'name': 'Key', 'position': [0, 4.5, 3], 'lookAt': 'Ball', 'brightness': 0.6},"
            "{'op': 'add', 'kind': 'point', 'name': 'Fill', 'position': [-3, 0.5, 0], 'lookAt': [0, 0.5, 0], 'brightness': 0.2},"
            "{'op': 'add', 'kind': 'sun', 'name': 'Sun', 'brightness': 0.5},"
            "{'op': 'set', 'object': 'Fill', 'move': [-1, 0, 0], 'lookAt': 'Ball', 'brightness': 0.2}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        Backend again;
        const QVector<SceneObject> objects = reloaded(backend, again);
        // The key is 5 away: 0.6 x (1 + 25 / 10) / 0.95.
        QVERIFY2(qAbs(objects[1].strength - 0.6f * 3.5f / 0.95f) < 1e-3f, qPrintable(QString::number(objects[1].strength)));
        QVERIFY(near(QQuaternion::fromEulerAngles(objects[1].rotation).rotatedVector({0, 0, -1}), QVector3D(0, -4, -3).normalized(), 1e-3f));
        // The fill, moved to 4 away first: 0.2 x 2.6 / 0.95.
        QVERIFY(qAbs(objects[2].strength - 0.2f * 2.6f / 0.95f) < 1e-3f);
        QVERIFY(qAbs(objects[3].strength - 0.5f / 0.96f) < 1e-3f);
        QVERIFY(qAbs(LightLevel::brightness("spot", objects[1].strength, 5) - 0.6) < 1e-3);
    }

    void restsOnThingsAndTheFloor() {
        Backend backend;
        const Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Leg', 'position': [1.1, 5, 0.6], 'scale': [0.1, 0.96, 0.1], 'onFloor': true,"
            " 'modifiers': [{'type': 'array', 'count': 2, 'offset': [-2.2, 0, 0]}]},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Top', 'scale': [2.4, 0.08, 1.4], 'restOn': 'Leg'},"
            "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'scale': 0.3, 'position': [0.2, 0, 0.1], 'restOn': 'Top'}]");
        QVERIFY2(applied.ok, qPrintable(applied.error));
        const QVector<SceneObject> &objects = backend.storedObjects();
        QVERIFY(qFuzzyCompare(objects[0].position.y(), 0.48f));
        QVERIFY(qFuzzyCompare(objects[1].position.y(), 1.0f));
        QCOMPARE(objects[2].position.x(), 0.2f);
        QVERIFY(qAbs(objects[2].position.y() - 1.19f) < 2e-3f); // the sphere's bottom is a pole, near enough -0.15
    }

    void references() {
        Backend backend;
        Applied applied = apply(backend, "["
            "{'op': 'add', 'kind': 'cube', 'name': 'Leg'}, {'op': 'add', 'kind': 'cube', 'name': 'Leg'},"
            "{'op': 'set', 'object': 1, 'name': 'Leg B'},"
            "{'op': 'set', 'object': 'Leg B', 'color': '#123456'},"
            "{'op': 'add', 'kind': 'cube', 'name': 'Leg'},"
            "{'op': 'set', 'object': 'Leg', 'color': '#000000'}]");
        QVERIFY(!applied.ok);
        QCOMPARE(applied.failedAt, 5);
        QVERIFY2(applied.error.contains("2 objects are named \"Leg\" (at 0, 2)"), qPrintable(applied.error));

        Backend other;
        applied = apply(other, "[{'op': 'set', 'object': 3, 'color': '#000000'}]");
        QVERIFY(!applied.ok);
        QVERIFY2(applied.error.contains("no objects"), qPrintable(applied.error));
        applied = apply(other, "[{'op': 'add', 'kind': 'cube', 'name': 'Top'}, {'op': 'set', 'object': 'Tpo', 'move': [0, 1, 0]}]");
        QVERIFY(!applied.ok);
        QVERIFY2(applied.error.contains("Did you mean \"Top\"?"), qPrintable(applied.error));
    }

    void errorsReadWell_data() {
        QTest::addColumn<QByteArray>("batch");
        QTest::addColumn<int>("failedAt");
        QTest::addColumn<QString>("says");
        QTest::newRow("unknown op") << bytes("[{'op': 'ad', 'kind': 'cube'}]") << 0 << "no operation \"ad\". Did you mean \"add\"?";
        QTest::newRow("unknown field") << bytes("[{'op': 'add', 'kind': 'cube'}, {'op': 'set', 'object': 0, 'postion': [0, 1, 0]}]")
                                       << 1 << "set has no field \"postion\". Did you mean \"position\"?";
        QTest::newRow("wrong type") << bytes("[{'op': 'add', 'kind': 'cube', 'position': 'up'}]") << 0
                                    << "position must be three numbers [x, y, z], not \"up\"";
        QTest::newRow("out of range") << bytes("[{'op': 'add', 'kind': 'cube', 'metallic': 1.5}]") << 0
                                      << "metallic must be a number from 0 to 1, not 1.5";
        QTest::newRow("unknown kind") << bytes("[{'op': 'add', 'kind': 'cub'}]") << 0 << "Did you mean \"cube\"?";
        QTest::newRow("misfit") << bytes("[{'op': 'add', 'kind': 'sun', 'metallic': 0.5}]") << 0
                                << "\"Sun\" is a sun, and metallic is for objects with a mesh";
        QTest::newRow("not an object") << bytes("[{'op': 'add', 'kind': 'cube'}, 3]") << 1 << "an operation is an object";
        QTest::newRow("clash") << bytes("[{'op': 'add', 'kind': 'cube'}, {'op': 'set', 'object': 0, 'position': [0, 0, 0], 'move': [1, 0, 0]}]")
                               << 1 << "give position or move, not both";
        QTest::newRow("modifier field") << bytes("[{'op': 'add', 'kind': 'cube', 'modifiers': [{'type': 'mirror', 'count': 2}]}]")
                                        << 0 << "count is an array's field, and this modifier is a mirror";
        QTest::newRow("bad mesh") << bytes("[{'op': 'add', 'kind': 'mesh', 'mesh': {'vertices': [[0,0,0],[1,0,0],[0,1,0]], 'faces': [[0,1,5]]}}]")
                                  << 0 << "mesh.faces[0][2] is 5, but a corner is a vertex number from 0 to 2";
        QTest::newRow("brightness with no target")
            << bytes("[{'op': 'add', 'kind': 'point', 'position': [0, 3, 0], 'brightness': 0.5}]") << 0
            << "brightness on a point light needs lookAt in the same operation";
        QTest::newRow("brightness and strength")
            << bytes("[{'op': 'add', 'kind': 'sun', 'brightness': 0.5, 'strength': 2}]") << 0
            << "give strength or brightness, not both";
        QTest::newRow("brightness on a mesh") << bytes("[{'op': 'add', 'kind': 'cube', 'brightness': 1}]") << 0
                                              << "brightness is for lights";
        QTest::newRow("brightness too far")
            << bytes("[{'op': 'add', 'kind': 'spot', 'position': [0, 300, 0], 'lookAt': [0, 0, 0], 'brightness': 1}]")
            << 0 << "needs a strength of 9475, more than 1000: move the light closer";
        QTest::newRow("loop") << bytes("[{'op': 'add', 'kind': 'cube', 'name': 'A'}, {'op': 'add', 'kind': 'cube', 'name': 'B', 'parent': 'A'},"
                                       "{'op': 'parent', 'object': 'A', 'parent': 'B'}]")
                              << 2 << "would make a loop";
    }

    void errorsReadWell() {
        QFETCH(QByteArray, batch);
        QFETCH(int, failedAt);
        QFETCH(QString, says);
        Backend backend;
        QJsonArray results;
        QString error;
        int at = -2;
        QVERIFY(!applyOps(backend, QJsonDocument::fromJson(batch).array(), &results, &error, &at));
        QCOMPARE(at, failedAt);
        QVERIFY2(error.startsWith(QString("Operation %1").arg(failedAt)), qPrintable(error));
        QVERIFY2(error.contains(says), qPrintable(error));
    }

    // The whole batch's shape is checked before anything is applied.
    void shapeIsCheckedFirst() {
        Backend backend;
        const Applied applied = apply(backend, "[{'op': 'add', 'kind': 'cube'}, {'op': 'set', 'object': 0, 'colour': '#fff'}]");
        QVERIFY(!applied.ok);
        QCOMPARE(applied.failedAt, 1);
        QCOMPARE(backend.count(), 0);
    }

    // Who loses what its formulas read is told so without asking for JSON.
    void commandSaysWhatNumbersAreKept() {
        const QString scene = path("kept.omablend");
        QFile::remove(scene);
        const Result result = run({"edit", scene, "--new"}, bytes("[{'op': 'add', 'kind': 'cube', 'name': 'Lead', 'position': [3, 0, 0]}, {'op': 'add', 'kind': 'cube', 'name': 'Dog'}, "
                                                                  "{'op': 'number', 'object': 'Dog', 'reads': {'x': {'object': 'Lead', 'channel': 'position.x'}}}, {'op': 'remove', 'object': 'Lead'}]"));
        QCOMPARE(result.code, 0);
        QVERIFY2(result.out.contains("Dog's number x was read off Lead, which is gone: it stays at 3\n"), result.out.constData());
    }

    // The command: stdin, --ops, --out, --new, and all or nothing.
    void commandReadsStdinAndWrites() {
        const QString scene = path("cmd.omablend");
        QFile::remove(scene);
        Result result = run({"edit", scene, "--json"}, bytes("[{'op': 'add', 'kind': 'cube', 'name': 'Box'}]"));
        QCOMPARE(result.code, 1);
        QVERIFY2(result.err.contains("add --new"), result.err.constData());

        result = run({"edit", scene, "--new", "--json", "--ops", "-"}, bytes("[{'op': 'add', 'kind': 'cube', 'name': 'Box'}]"));
        QVERIFY2(result.code == 0, result.err.constData());
        const QJsonObject json = result.json();
        QCOMPARE(json.value("ok").toBool(), true);
        QCOMPARE(json.value("file").toString(), QFileInfo(scene).absoluteFilePath());
        QCOMPARE(json.value("applied").toInt(), 1);
        QCOMPARE(json.value("objects").toInt(), 1);
        const QJsonObject added = json.value("results").toArray()[0].toObject();
        QCOMPARE(added.keys(), (QStringList{"objects", "op"}));
        QCOMPARE(added.value("op").toString(), "add");
        QCOMPARE(added.value("objects").toArray().size(), 1);
        QCOMPARE(unmarked(added.value("objects").toArray()[0]), (QJsonObject{{"index", 0}, {"name", "Box"}}));

        result = run({"edit", scene, "--new"}, "[]");
        QCOMPARE(result.code, 1);
        QVERIFY2(result.err.contains("exists already") && result.err.contains("--replace"), result.err.constData());
        // Said in so many words it is started over, whether or not it is there, and nothing of it is left.
        for (const char *option : {"--replace", "--force"}) {
            const QString again = path("again.omablend");
            for (int round = 0; round < 2; ++round) {
                result = run({"edit", again, "--new", option}, bytes("[{'op': 'add', 'kind': 'cube', 'name': 'Box'}]"));
                QVERIFY2(result.code == 0, result.err.constData());
                Backend started;
                QVERIFY(started.open(again));
                QCOMPARE(started.count(), 1);
            }
            // One that fails leaves what was there.
            const QByteArray was = read(again);
            QCOMPARE(run({"edit", again, option}, bytes("[{'op': 'remove', 'object': 'Box'}]")).code, 1);
            QCOMPARE(read(again), was);
            // A file that is no scene is never written over by a slip in its name.
            const QString notes = path("notes.txt");
            QFile file(notes);
            QVERIFY(file.open(QIODevice::WriteOnly) && file.write("My notes\n") > 0);
            file.close();
            result = run({"edit", notes, option}, bytes("[{'op': 'add', 'kind': 'cube'}]"));
            QCOMPARE(result.code, 1);
            QVERIFY2(result.err.contains("no scene"), result.err.constData());
            QCOMPARE(read(notes), QByteArray("My notes\n"));
        }

        // From a file, in text.
        QVERIFY(write(path("ops.json"), bytes("[{'op': 'set', 'object': 'Box', 'move': [0, 1, 0]}, {'op': 'add', 'kind': 'sun', 'name': 'Key'}]")));
        result = run({"edit", scene, "--ops", path("ops.json")});
        QVERIFY2(result.code == 0, result.err.constData());
        QVERIFY2(result.out.contains("set → 0 \"Box\"") && result.out.contains("add → 1 \"Key\""), result.out.constData());
        Backend opened;
        QVERIFY(opened.open(scene));
        QCOMPARE(opened.storedObjects()[0].position, QVector3D(0, 1, 0));

        // --out leaves the scene as it was.
        const QByteArray before = read(scene);
        result = run({"edit", scene, "--out", path("other.omablend"), "--json"}, bytes("[{'op': 'remove', 'object': 'Key'}]"));
        QVERIFY2(result.code == 0, result.err.constData());
        QCOMPARE(read(scene), before);
        QVERIFY(opened.open(path("other.omablend")));
        QCOMPARE(opened.count(), 1);

        // An empty shell variable after --out isn't permission to edit in place.
        result = run({"edit", scene, "--out", "", "--json"}, bytes("[{'op': 'remove', 'object': 'Key'}]"));
        QCOMPARE(result.code, 1);
        QVERIFY(result.json().value("error").toString().contains("--out"));
        QCOMPARE(read(scene), before);
        const QByteArray script = read(path("ops.json"));
        QVERIFY(QFile::link(path("ops.json"), path("ops.png")));
        for (const QString &option : QStringList{"--out", "--picture"}) {
            result = run({"edit", scene, "--ops", "ops.json", option, "ops.png"});
            QCOMPARE(result.code, 1);
            QVERIFY(result.err.contains("over the operations"));
            QCOMPARE(read(path("ops.json")), script);
            QCOMPARE(read(scene), before);
        }
    }

    void commandIsAllOrNothing() {
        const QString scene = path("atomic.omablend");
        QFile::remove(scene);
        QCOMPARE(run({"edit", scene, "--new"}, bytes("[{'op': 'add', 'kind': 'cube', 'name': 'Box'}]")).code, 0);
        const QByteArray before = read(scene);
        const Result result = run({"edit", scene, "--json"},
                                  bytes("[{'op': 'set', 'object': 'Box', 'move': [0, 1, 0]}, {'op': 'add', 'kind': 'sphere'},"
                                        "{'op': 'set', 'object': 'Nope', 'move': [0, 1, 0]}]"));
        QCOMPARE(result.code, 1);
        const QJsonObject json = result.json();
        QCOMPARE(json.value("ok").toBool(), false);
        QCOMPARE(json.value("failedAt").toInt(), 2);
        QCOMPARE(json.value("op").toString(), QString("set"));
        QVERIFY2(json.value("error").toString().contains("No object is named \"Nope\""), result.out.constData());
        QVERIFY(!result.err.isEmpty());
        QCOMPARE(read(scene), before);

        const Result broken = run({"edit", scene, "--json"}, "[{\"op\": \"add\",]");
        QCOMPARE(broken.code, 1);
        QVERIFY2(broken.json().value("error").toString().contains("line 1, column"), broken.out.constData());
        QVERIFY(broken.json().value("failedAt").isNull());
        QCOMPARE(read(scene), before);
    }

    void commandHelpListsEveryOperation() {
        const Result help = run({"edit", "--help"});
        QCOMPARE(help.code, 0);
        for (const char *op : {"add", "set", "remove", "duplicate", "parent", "unparent", "modifier", "key", "unkey", "clearAnimation", "scene"})
            QVERIFY2(help.out.contains(QByteArray("  ") + op + " "), op);
        const Result reference = run({"edit", "--ops-help"});
        QCOMPARE(reference.code, 0);
        QVERIFY(reference.out.contains("\n  lathe "));
        // It says what there is; what each takes, and an example, is asked for by name.
        QVERIFY(!reference.out.contains("e.g. {\"op\": \"add\""));
        QVERIFY(run({"edit", "--ops-help", "add"}).out.contains("e.g. {\"op\": \"add\""));
        const Result all = run({"edit", "--ops-help", "all"});
        QCOMPARE(all.code, 0);
        QVERIFY(all.out.contains("lookAt"));
        // Each by itself, those of the animation and the recipes too.
        for (const auto &[part, field] : {std::pair("recipe", "builtin:"), std::pair("retime", "stretch"), std::pair("modifier", "inputs"),
                                          std::pair("key", "easeIn"), std::pair("notes", "active")}) {
            const Result one = run({"edit", "--ops-help", part});
            QCOMPARE(one.code, 0);
            QVERIFY2(one.out.contains(field), one.out.constData());
            QVERIFY(one.out.size() < all.out.size() / 5);
        }
        // A wrong name keeps nothing back, and one from another program finds its like.
        const Result some = run({"edit", "--ops-help", "lathe", "nonsense", "delete"});
        QCOMPARE(some.code, 1);
        QVERIFY(some.err.contains("nonsense") && !some.err.contains("delete"));
        QVERIFY(some.out.contains("lathe: ") && some.out.contains("this is for remove") && some.out.contains("remove: "));
        QVERIFY(run({"edit", "--ops-help", "bake"}).out.contains("omablend bake --help"));
        // Each of those names leads to an operation there is.
        for (const char *name : {"move", "cut", "copy", "mirror", "cube", "animate", "group", "pipe", "flag", "render", "path", "formula", "revolve", "channel", "uv", "merge", "profile", "vary", "shading"}) {
            const Result led = run({"edit", "--ops-help", name});
            QVERIFY2(led.code == 0 && led.out.contains("this is for "), name);
        }
    }

    // Hundreds of lines would hide the few that matter, and fill an agent's memory.
    void aLongBatchIsToldInShort() {
        QJsonArray batch{QJsonObject{{"op", "collection"}, {"name", "Boxes"}}};
        for (int i = 0; i < 200; ++i)
            batch << QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", QString("Box %1").arg(i)}, {"position", QJsonArray{2 * i, 0, 0}}};
        batch << QJsonObject{{"op", "lathe"}, {"name", "Vase"}, {"profile", QJsonArray{QJsonArray{0.2, 5}, QJsonArray{0.3, 6}}}};
        QJsonArray boxes;
        for (int i = 0; i < 200; ++i)
            boxes << i;
        batch << QJsonObject{{"op", "set"}, {"objects", boxes}, {"color", "#336699"}};
        const QString ops = path("long.json");
        QVERIFY(write(ops, QJsonDocument(batch).toJson()));
        const Result told = run({"edit", path("long.omablend"), "--new", "--ops", ops});
        QVERIFY2(told.code == 0, told.err.constData());
        QVERIFY2(told.out.size() < 3000, told.out.constData());
        QVERIFY2(told.out.contains("191 add") && told.out.contains("closed"), told.out.constData());
        const Result all = run({"edit", path("long2.omablend"), "--new", "--ops", ops, "--json"});
        QCOMPARE(all.json().value("results").toArray().size(), batch.size());
    }

    void bigBatchIsQuick() {
        QJsonArray batch;
        for (int i = 0; i < 100; ++i) {
            batch << QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", QString("Box %1").arg(i)}, {"position", QJsonArray{i, 0, 0}}};
            batch << QJsonObject{{"op", "set"}, {"object", QString("Box %1").arg(i)}, {"move", QJsonArray{0, 1, 0}}, {"color", "#336699"}};
        }
        const QString scene = path("big.omablend");
        QFile::remove(scene);
        QElapsedTimer timer;
        timer.start();
        const Result result = run({"edit", scene, "--new", "--json"}, QJsonDocument(batch).toJson());
        const qint64 elapsed = timer.elapsed();
        QVERIFY2(result.code == 0, result.err.constData());
        QCOMPARE(result.json().value("objects").toInt(), 100);
        QVERIFY2(elapsed < 1000, qPrintable(QString("200 operations took %1 ms").arg(elapsed)));
    }
};

QTEST_GUILESS_MAIN(AgentEditTests)
#include "agentedit_tests.moc"
