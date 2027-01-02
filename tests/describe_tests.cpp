// omablend describe: describeScene() on scenes built here, and the built
// binary as an agent runs it, with no display.

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>
#include <ctime>
#include <limits>
#include <sys/resource.h>

#include "backend.h"
#include "builtinrecipes.h"
#include "describe.h"
#include "describeparts.h"
#include "meshes.h"
#include "modifiers.h"
#include "scenefile.h"
#include "slower.h"

namespace {
QJsonArray v3(double x, double y, double z) { return {x, y, z}; }

QJsonObject item(const QString &name, const QString &kind, const QJsonArray &position,
                 const QJsonArray &scale = v3(1, 1, 1), const QJsonArray &rotation = v3(0, 0, 0)) {
    return {{"name", name}, {"kind", kind}, {"position", position}, {"rotation", rotation}, {"scale", scale}, {"color", "#b8bcc4"}};
}

QJsonObject with(QJsonObject object, const QString &key, const QJsonValue &value) {
    object.insert(key, value);
    return object;
}

QByteArray sceneBytes(const QJsonArray &objects, const QJsonObject &extra = {}) {
    QJsonObject root{{"format", "omablend"}, {"version", 2}, {"objects", objects}};
    for (auto it = extra.begin(); it != extra.end(); ++it)
        root.insert(it.key(), it.value());
    return QJsonDocument(root).toJson();
}

QVector<SceneObject> load(const QJsonArray &objects, Timing *timing = nullptr) {
    QVector<SceneObject> list;
    SceneError error;
    Timing own;
    if (!sceneFromJson(sceneBytes(objects), &list, &error, nullptr, timing ? timing : &own))
        qWarning() << "scene failed to load:" << error.kind << error.args;
    return list;
}

QJsonObject describe(const QJsonArray &objects, int frame = 1, const QVector<int> &only = {}) {
    Timing timing;
    const QVector<SceneObject> list = load(objects, &timing);
    DescribeOptions options;
    options.only = only;
    return describeScene(list, timing, frame, "scene.omablend", options);
}

QJsonObject named(const QJsonObject &description, const QString &name) {
    for (const QJsonValue &value : description.value("objects").toArray())
        if (value.toObject().value("name").toString() == name)
            return value.toObject();
    return {};
}

QVector3D vec(const QJsonValue &value) {
    const QJsonArray a = value.toArray();
    return QVector3D(float(a[0].toDouble()), float(a[1].toDouble()), float(a[2].toDouble()));
}
QVector3D size(const QJsonObject &object) { return vec(object.value("bounds").toObject().value("size")); }
QVector3D center(const QJsonObject &object) { return vec(object.value("bounds").toObject().value("center")); }

bool near(const QVector3D &a, const QVector3D &b, float within = 1e-4f) { return (a - b).length() <= within; }

QStringList names(const QJsonArray &refs) {
    QStringList list;
    for (const QJsonValue &value : refs)
        list << value.toObject().value("name").toString();
    return list;
}

// The pairs a relation list holds, as "A+B".
QStringList pairs(const QJsonArray &list) {
    QStringList result;
    for (const QJsonValue &value : list)
        result << value.toObject().value("a").toObject().value("name").toString() + "+"
                      + value.toObject().value("b").toObject().value("name").toString();
    return result;
}

QStringList warningCodes(const QJsonObject &description) {
    QStringList codes;
    for (const QJsonValue &value : description.value("warnings").toArray())
        codes << value.toObject().value("code").toString();
    return codes;
}

// The table of docs/table-legs.omablend: one leg arrayed into four.
QJsonObject tableLegs() {
    return with(item("Leg", "cube", v3(1.1, 0.48, 0.6), v3(0.1, 0.96, 0.1)), "modifiers",
                QJsonArray{QJsonObject{{"type", "array"}, {"count", 2}, {"offset", v3(-2.2, 0, 0)}},
                           QJsonObject{{"type", "array"}, {"count", 2}, {"offset", v3(0, 0, -1.2)}}});
}

// A unit cube's mesh moved along X by dx, as a file writes a mesh.
QJsonObject shiftedCube(float dx) {
    const PolyMesh cube = makePrimitive("cube");
    QJsonArray vertices, faces;
    for (const QVector3D &v : cube.vertices)
        vertices << v3(v.x() + dx, v.y(), v.z());
    for (const QVector<int> &face : cube.faces) {
        QJsonArray corners;
        for (int c : face)
            corners << c;
        faces << corners;
    }
    return {{"vertices", vertices}, {"faces", faces}};
}

struct Result {
    int code = -1;
    QByteArray out, err;
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};
} // namespace

class DescribeTests : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;

    QString path(const QString &name) const { return m_dir.filePath(name); }

    bool write(const QString &name, const QByteArray &data) {
        QFile file(path(name));
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    }

    Result run(const QStringList &arguments) {
        QProcess process;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.remove("DISPLAY");
        environment.remove("WAYLAND_DISPLAY");
        environment.insert("QT_QPA_PLATFORM", "wayland");
        environment.insert("HOME", path("home"));
        environment.insert("XDG_CONFIG_HOME", path("home/.config"));
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(m_dir.path());
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        Result result;
        if (!process.waitForFinished(30000 * slower)) {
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
    void initTestCase() {
        QVERIFY(m_dir.isValid());
        QVERIFY2(QFileInfo(qEnvironmentVariable("OMABLEND")).isExecutable(), "OMABLEND names the built binary");
    }

    // The box of the turned corners, not a turned box: a unit cube turned
    // 45° about Y is √2 across in X and Z.
    void boundsOfATurnedCube() {
        const QJsonObject d = describe({item("Cube", "cube", v3(0, 0.5, 0), v3(1, 1, 1), v3(0, 45, 0))});
        const QJsonObject cube = named(d, "Cube");
        QVERIFY(near(size(cube), QVector3D(std::sqrt(2.0f), 1, std::sqrt(2.0f))));
        QVERIFY(near(center(cube), QVector3D(0, 0.5, 0)));
        QCOMPARE(cube.value("onFloor").toBool(), true);
        // A number from a matrix is clean: no -0 and no float noise.
        const QJsonArray min = cube.value("bounds").toObject().value("min").toArray();
        QCOMPARE(min[1].toDouble(), 0.0);
        QCOMPARE(min[0].toDouble(), -0.70711);
    }

    // A row of the same shape, each cutting into the next: one meeting is worked
    // out and the others are it, moved along, with where it is moved as well.
    void aRowIsComparedOnce() {
        QJsonArray row;
        for (int i = 0; i < 40; ++i)
            row.append(item(QString("Block %1").arg(i), "cube", v3(0.75 * i, 0.5, 0)));
        describing::resetDescribeComparisons();
        const QJsonObject d = describe(row);
        QVERIFY2(describing::describeComparisons() <= 4, qPrintable(QString::number(describing::describeComparisons())));
        const QJsonArray overlaps = d.value("relations").toObject().value("overlaps").toArray();
        QCOMPARE(overlaps.size(), 39);
        for (const QJsonValue &one : overlaps) {
            const QJsonObject where = one.toObject().value("where").toObject();
            const QString first = one.toObject().value("a").toObject().value("name").toString(one.toObject().value("a").toString());
            const int at = first.section(' ', 1).toInt();
            QVERIFY2(std::abs(where.value("min").toArray()[0].toDouble() - (0.75 * at + 0.25)) < 1e-3, QJsonDocument(one.toObject()).toJson());
            QVERIFY2(std::abs(where.value("max").toArray()[0].toDouble() - (0.75 * at + 0.5)) < 1e-3, QJsonDocument(one.toObject()).toJson());
        }
    }

    // Copies standing clear above something are not under it. Each one used to
    // be measured as if it might be.
    void partsAboveAreNotMeasuredAsSupport() {
        const QJsonObject above = with(item("Row", "cube", v3(0, 4, 0)), "modifiers",
                                        QJsonArray{QJsonObject{{"type", "array"}, {"count", 40}, {"offset", v3(0, 0, 0)}}});
        describing::resetDescribeSupportChecks();
        const QJsonObject d = describe({item("Base", "cube", v3(0, 0.5, 0)), above});
        QVERIFY2(describing::describeSupportChecks() <= 50, qPrintable(QString::number(describing::describeSupportChecks())));
        QCOMPARE(named(d, "Base").value("onFloor").toBool(), true);
        QCOMPARE(named(d, "Row").value("below").toObject().value("object").toObject().value("name").toString(), QString("Base"));
        QCOMPARE(named(d, "Base").value("above").toObject().value("object").toObject().value("name").toString(), QString("Row"));
    }

    // A child carried by its moving parent, at its own scale.
    void aScaledParentedCarriedObject() {
        QJsonObject parent = item("Base", "cube", v3(0, 0.5, 0));
        parent.insert("tracks", QJsonArray{QJsonObject{
            {"channel", "position"},
            {"keys", QJsonArray{QJsonObject{{"frame", 1}, {"value", v3(0, 0.5, 0)}, {"ease", "linear"}},
                                QJsonObject{{"frame", 11}, {"value", v3(4, 0.5, 0)}}}}}});
        const QJsonObject child = with(item("Knob", "sphere", v3(0, 1.5, 0), v3(2, 1, 1)), "parent", 0);
        const QJsonObject first = describe({parent, child}, 1), later = describe({parent, child}, 11);
        QVERIFY(near(size(named(first, "Knob")), QVector3D(2, 1, 1), 1e-3f));
        QVERIFY(near(center(named(first, "Knob")), QVector3D(0, 1.5, 0)));
        QVERIFY(near(center(named(later, "Knob")), QVector3D(4, 1.5, 0)));
        QCOMPARE(named(later, "Knob").value("parent").toObject().value("name").toString(), QString("Base"));
        QCOMPARE(names(named(later, "Base").value("children").toArray()), QStringList{"Knob"});
        QCOMPARE(named(later, "Knob").value("animated").toBool(), true);
        QCOMPARE(named(later, "Knob").value("keyFrames").toArray().size(), 0);
        QCOMPARE(named(later, "Base").value("keyFrames").toArray(), (QJsonArray{1, 11}));
        // The knob sits on the base, and moves with it.
        QCOMPARE(names(named(later, "Knob").value("restsOn").toArray()), QStringList{"Base"});
    }

    // docs/table-legs.omablend: one object, four parts at the corners.
    void anArrayedLegIsFourParts() {
        const QJsonObject leg = named(describe({tableLegs()}), "Leg");
        QCOMPARE(leg.value("vertices").toInt(), 32);
        QCOMPARE(leg.value("faces").toInt(), 24);
        QVERIFY(near(size(leg), QVector3D(2.3f, 0.96f, 1.3f)));
        const QJsonArray parts = leg.value("parts").toArray();
        QCOMPARE(parts.size(), 4);
        const QVector<QVector3D> centres{{1.1f, 0.48f, 0.6f}, {-1.1f, 0.48f, 0.6f}, {1.1f, 0.48f, -0.6f}, {-1.1f, 0.48f, -0.6f}};
        for (int p = 0; p < 4; ++p) {
            QVERIFY(near(vec(parts[p].toObject().value("center")), centres[p]));
            QVERIFY(near(vec(parts[p].toObject().value("size")), QVector3D(0.1f, 0.96f, 0.1f)));
        }
        QVERIFY(!leg.contains("partsTruncated"));
        QCOMPARE(leg.value("modifiers").toArray().size(), 2);
        QCOMPARE(leg.value("onFloor").toBool(), true);
    }

    // A mirror of a cube off the plane is two parts; of a half lying on the
    // plane, one closed piece.
    void aMirrorMakesPartsOrOnePiece() {
        const QJsonObject mirror{{"type", "mirror"}, {"axes", QJsonArray{true, false, false}}};
        QJsonObject apart = with(item("Apart", "mesh", v3(0, 0.5, 0)), "mesh", shiftedCube(1));
        apart.insert("modifiers", QJsonArray{mirror});
        QJsonObject joined = with(item("Joined", "mesh", v3(0, 0.5, 4)), "mesh", shiftedCube(0.5));
        joined.insert("modifiers", QJsonArray{mirror});
        const QJsonObject d = describe({apart, joined});
        const QJsonObject a = named(d, "Apart"), j = named(d, "Joined");
        QCOMPARE(a.value("parts").toArray().size(), 2);
        QVERIFY(near(size(a), QVector3D(3, 1, 1)));
        QVERIFY(near(vec(a.value("parts").toArray()[1].toObject().value("center")), QVector3D(-1, 0.5, 0)));
        QCOMPARE(j.value("parts").toArray().size(), 1);
        QVERIFY(near(size(j), QVector3D(2, 1, 1)));
        QCOMPARE(j.value("vertices").toInt(), 12);
    }

    void subdivisionCountsAreTheEvaluatedMesh() {
        const QJsonObject cube = with(item("Smooth", "cube", v3(0, 0.5, 0)), "modifiers",
                                      QJsonArray{QJsonObject{{"type", "subdivision"}, {"levels", 2}}});
        const QVector<SceneObject> list = load({cube});
        const PolyMesh evaluated = evaluatedMesh(list[0]);
        const QJsonObject d = named(describeScene(list, Timing(), 1, "x"), "Smooth");
        QCOMPARE(d.value("faces").toInt(), 96);
        QCOMPARE(d.value("vertices").toInt(), int(evaluated.vertices.size()));
        QCOMPARE(d.value("parts").toArray().size(), 1);
        // Smoothed, it is smaller than the cube it began as.
        QVERIFY(size(d).x() < 0.99f);
    }

    void everyPrimitiveIsOnePiece() {
        QJsonArray objects;
        for (const QString &kind : meshKinds())
            objects << item(kind, kind, v3(objects.size() * 3, 0.5, 0));
        const QJsonObject d = describe(objects);
        for (const QString &kind : meshKinds())
            QVERIFY2(named(d, kind).value("parts").toArray().size() == 1, qPrintable(kind));
    }

    // A top on four legs, a lamp on the top, a ball on the floor plane, one
    // hovering, one sunk, and a post standing flush beside the top.
    void whatRestsOnWhat() {
        const QJsonArray objects{
            item("Floor", "plane", v3(0, 0, 0), v3(10, 1, 10)),
            tableLegs(),
            item("Top", "cube", v3(0, 1, 0), v3(2.4, 0.08, 1.4)),
            item("Lamp", "cylinder", v3(0.5, 1.19, 0), v3(0.2, 0.3, 0.2)),
            item("Ball", "sphere", v3(3, 0.5, 3)),
            item("Hover", "cube", v3(-3, 0.6, 3)),
            item("Sunk", "sphere", v3(3, 0.4, -3)),
            item("Post", "cube", v3(1.25, 0.48, 0), v3(0.1, 0.96, 0.1)),
        };
        const QJsonObject d = describe(objects);
        QCOMPARE(names(named(d, "Top").value("restsOn").toArray()), QStringList{"Leg"});
        QCOMPARE(named(d, "Top").value("onFloor").toBool(), false);
        QCOMPARE(names(named(d, "Lamp").value("restsOn").toArray()), QStringList{"Top"});
        QCOMPARE(names(named(d, "Leg").value("restsOn").toArray()), QStringList{"Floor"});
        QCOMPARE(named(d, "Leg").value("onFloor").toBool(), true);
        QCOMPARE(names(named(d, "Ball").value("restsOn").toArray()), QStringList{"Floor"});
        QCOMPARE(named(d, "Ball").value("onFloor").toBool(), true);
        const QJsonObject hover = named(d, "Hover");
        QCOMPARE(hover.value("onFloor").toBool(), false);
        QVERIFY(hover.value("restsOn").toArray().isEmpty());
        QCOMPARE(hover.value("below").toObject().value("object").toObject().value("name").toString(), QString("Floor"));
        QCOMPARE(hover.value("below").toObject().value("gap").toDouble(), 0.1);
        const QJsonObject sunk = named(d, "Sunk");
        QCOMPARE(sunk.value("onFloor").toBool(), false);
        QVERIFY(sunk.value("restsOn").toArray().isEmpty());
        // The post is as tall as the legs and stands flush beside the top:
        // it touches it, but the top doesn't rest on it.
        QVERIFY(!names(named(d, "Top").value("restsOn").toArray()).contains("Post"));
        const QJsonObject relations = d.value("relations").toObject();
        QVERIFY(pairs(relations.value("touching").toArray()).contains("Top+Post"));
        QVERIFY(pairs(relations.value("touching").toArray()).contains("Leg+Top"));
        QVERIFY(pairs(relations.value("overlaps").toArray()).contains("Floor+Sunk"));
        for (const QJsonValue &value : relations.value("overlaps").toArray())
            if (value.toObject().value("b").toObject().value("name") == "Sunk")
                QCOMPARE(value.toObject().value("depth").toDouble(), 0.1);
        // A leg floating a little: the text says by how much, over what.
        const QJsonObject floating = named(describe({item("Floor", "plane", v3(0, 0, 0), v3(10, 1, 10)),
                                                     item("Leg", "cube", v3(0, 0.53, 0), v3(0.1, 1, 0.1))}),
                                           "Leg");
        QCOMPARE(floating.value("below").toObject().value("gap").toDouble(), 0.03);
        // Sunk into what holds it, it says how deep, into what.
        QCOMPARE(sunk.value("below").toObject().value("gap").toDouble(), -0.1);
        QCOMPARE(sunk.value("below").toObject().value("object").toObject().value("name").toString(), QString("Floor"));
        QJsonArray sunkLamp = objects;
        sunkLamp[3] = item("Lamp", "cylinder", v3(0.5, 1.17, 0), v3(0.2, 0.3, 0.2));
        const QJsonObject lamp = named(describe(sunkLamp), "Lamp");
        QVERIFY(lamp.value("restsOn").toArray().isEmpty());
        QCOMPARE(lamp.value("below").toObject().value("gap").toDouble(), -0.02);
        QCOMPARE(lamp.value("below").toObject().value("object").toObject().value("name").toString(), QString("Top"));
        // A leg a little short of the top it holds up: the gap over it.
        const QJsonObject shortLeg = named(describe({item("Top", "cube", v3(0, 1, 0), v3(2.4, 0.08, 1.4)),
                                                     item("Leg", "cube", v3(1.1, 0.465, 0.6), v3(0.1, 0.93, 0.1))}),
                                           "Leg");
        QCOMPARE(shortLeg.value("onFloor").toBool(), true);
        QCOMPARE(shortLeg.value("above").toObject().value("gap").toDouble(), 0.03);
        QCOMPARE(shortLeg.value("above").toObject().value("object").toObject().value("name").toString(), QString("Top"));
        QVERIFY(named(d, "Ball").value("above").isNull());
    }

    // Things modelled in metres: a gap of 4 mm under a 2 cm cube is a gap,
    // though it is nothing under one a unit across.
    void theToleranceSuitsTheSize() {
        const auto stack = [](double size, double gap) {
            return describe({item("Under", "cube", v3(0, size / 2, 0), v3(size, size, size)),
                             item("Over", "cube", v3(0, size * 1.5 + gap, 0), v3(size, size, size))});
        };
        const QJsonObject apart = stack(0.02, 0.004);
        QVERIFY(named(apart, "Over").value("restsOn").toArray().isEmpty());
        QCOMPARE(named(apart, "Over").value("below").toObject().value("gap").toDouble(), 0.004);
        QVERIFY(apart.value("relations").toObject().value("touching").toArray().isEmpty());
        QCOMPARE(named(apart, "Over").value("tolerance").toDouble(), 0.0004);
        QVERIFY2(describeText(apart).contains("floats 0.004 above Under"), qPrintable(describeText(apart)));
        const QJsonObject hair = stack(0.02, 0.0008);
        QVERIFY2(describeText(hair).contains("floats 0.0008 above Under"), qPrintable(describeText(hair)));
        const QJsonObject resting = stack(0.02, 0);
        QCOMPARE(names(named(resting, "Over").value("restsOn").toArray()), QStringList{"Under"});
        QCOMPARE(pairs(resting.value("relations").toObject().value("touching").toArray()), QStringList{"Under+Over"});
        const QJsonObject large = stack(1, 0.004);
        QCOMPARE(names(named(large, "Over").value("restsOn").toArray()), QStringList{"Under"});
        QCOMPARE(named(large, "Over").value("tolerance").toDouble(), 0.005);
        // Between a small thing and a large one, the small one's counts.
        const QJsonObject bean = describe({item("Table", "cube", v3(0, -0.02, 0), v3(2, 0.04, 1)),
                                           item("Bean", "sphere", v3(0, 0.007, 0), v3(0.008, 0.008, 0.008))});
        QVERIFY(named(bean, "Bean").value("restsOn").toArray().isEmpty());
        QCOMPARE(named(bean, "Bean").value("onFloor").toBool(), false);
    }

    // An array of a hundred lists the first 64 parts and counts the rest,
    // and what touches a part past the cap is still found.
    void manyPartsAreCut() {
        QJsonObject grid = item("Grid", "cube", v3(0, 0.5, 0), v3(0.5, 1, 0.5));
        grid.insert("modifiers", QJsonArray{QJsonObject{{"type", "array"}, {"count", 10}, {"offset", v3(1, 0, 0)}},
                                            QJsonObject{{"type", "array"}, {"count", 10}, {"offset", v3(0, 0, 1)}}});
        const QJsonObject d = describe({grid, item("Last", "cube", v3(9, 1.5, 9), v3(0.5, 1, 0.5))});
        const QJsonObject g = named(d, "Grid");
        QCOMPARE(g.value("parts").toArray().size(), 64);
        QCOMPARE(g.value("partsTruncated").toInt(), 36);
        QCOMPARE(names(named(d, "Last").value("restsOn").toArray()), QStringList{"Grid"});
        QCOMPARE(pairs(d.value("relations").toObject().value("touching").toArray()), QStringList{"Grid+Last"});
    }

    void overlapsAndTouching() {
        const QJsonArray objects{
            item("A", "cube", v3(0, 0.5, 0)),
            item("B", "cube", v3(0.8, 0.5, 0)),   // into A by 0.2
            item("C", "cube", v3(1.8, 0.5, 0)),   // flush against B
            // Two turned cubes whose boxes overlap but whose faces stand
            // 0.05 apart along their diagonal.
            item("D", "cube", v3(5, 0.5, 0), v3(1, 1, 1), v3(0, 45, 0)),
            item("E", "cube", v3(5 + 1.05 / std::sqrt(2.0), 0.5, 1.05 / std::sqrt(2.0)), v3(1, 1, 1), v3(0, 45, 0)),
            // Two balls whose boxes overlap at a corner.
            item("F", "sphere", v3(10, 0.5, 0)),
            item("G", "sphere", v3(10.8, 1.3, 0)),
        };
        const QJsonObject relations = describe(objects).value("relations").toObject();
        const QJsonArray overlaps = relations.value("overlaps").toArray();
        QCOMPARE(pairs(overlaps), QStringList{"A+B"});
        QCOMPARE(overlaps[0].toObject().value("depth").toDouble(), 0.2);
        QVERIFY(near(vec(overlaps[0].toObject().value("where").toObject().value("size")), QVector3D(0.2f, 1, 1)));
        QCOMPARE(pairs(relations.value("touching").toArray()), QStringList{"B+C"});
        QVERIFY(relations.value("method").toString().contains("separating-axis"));
        QCOMPARE(relations.value("tolerance").toDouble(), 0.005);
        // Limited to one object, only its pairs.
        const QJsonObject only = describe(objects, 1, {2}).value("relations").toObject();
        QVERIFY(only.value("overlaps").toArray().isEmpty());
        QCOMPARE(pairs(only.value("touching").toArray()), QStringList{"B+C"});
        QCOMPARE(describe(objects, 1, {2}).value("objects").toArray().size(), 1);
    }

    // A camera at (0, 1, 5) looking along -Z with the default 50° and 16:9.
    void whatTheCameraSees() {
        const double edge = 5 * std::tan(qDegreesToRadians(25.0)) * 16 / 9;
        const QJsonArray objects{
            item("Eye", "camera", v3(0, 1, 5)),
            item("Front", "cube", v3(0, 1, 0)),
            item("Behind", "cube", v3(0, 1, 10)),
            item("Edge", "cube", v3(edge, 1, 0)),
            with(item("Gone", "cube", v3(0.5, 1, 0)), "visible", false),
        };
        const QJsonObject d = describe(objects);
        QCOMPARE(named(d, "Front").value("inCameraView").toString(), QString("full"));
        QCOMPARE(named(d, "Behind").value("inCameraView").toString(), QString("none"));
        QCOMPARE(named(d, "Edge").value("inCameraView").toString(), QString("partial"));
        QVERIFY(named(d, "Eye").value("inCameraView").isNull());
        const QJsonObject camera = d.value("camera").toObject();
        QCOMPARE(camera.value("name").toString(), QString("Eye"));
        QCOMPARE(names(camera.value("sees").toArray()), (QStringList{"Front", "Edge"}));
        QCOMPARE(names(camera.value("misses").toArray()), QStringList{"Behind"});
        QCOMPARE(names(camera.value("hidden").toArray()), QStringList{"Gone"});
        QVERIFY(camera.value("note").toString().contains("not whether something in front hides it"));
        // The front cube's box on screen, around the middle, a unit seen
        // from 4.5 to 5.5 away.
        const QJsonObject front = camera.value("sees").toArray()[0].toObject();
        const QJsonArray lo = front.value("screen").toObject().value("min").toArray();
        const QJsonArray hi = front.value("screen").toObject().value("max").toArray();
        QVERIFY(lo[0].toDouble() < 0.5 && hi[0].toDouble() > 0.5 && lo[1].toDouble() < 0.5 && hi[1].toDouble() > 0.5);
        const double halfTan = std::tan(qDegreesToRadians(25.0));
        QVERIFY(std::abs((hi[1].toDouble() - lo[1].toDouble()) - 0.5 / (4.5 * halfTan)) < 1e-3);
        QCOMPARE(front.value("distance").toDouble(), 5.0);
        // Cut by the frame's right edge, its box reaches it.
        const QJsonObject cut = camera.value("sees").toArray()[1].toObject();
        QCOMPARE(cut.value("screen").toObject().value("max").toArray()[0].toDouble(), 1.0);
        QVERIFY(cut.value("screen").toObject().value("min").toArray()[0].toDouble() > 0.8);
        // The camera marked active renders, not the first.
        QJsonArray two = objects;
        two << with(item("Other", "camera", v3(0, 1, -20), v3(1, 1, 1), v3(0, 180, 0)), "camera",
                    QJsonObject{{"active", true}});
        const QJsonObject other = describe(two).value("camera").toObject();
        QCOMPARE(other.value("name").toString(), QString("Other"));
        QCOMPARE(names(other.value("sees").toArray()), (QStringList{"Front", "Behind", "Edge"}));
        // With no camera, nothing is in view or out of it.
        const QJsonObject none = describe({item("Front", "cube", v3(0, 1, 0))});
        QVERIFY(none.value("camera").isNull());
        QVERIFY(named(none, "Front").value("inCameraView").isNull());
    }

    // The scene at a frame, the stored scene left as it was.
    // Of many in the picture it is told that they are, and each by itself only where it is cut.
    void manyInThePictureAreToldTogether() {
        QJsonArray objects{item("Eye", "camera", v3(0, 0, 20)), item("Cut", "cube", v3(0, 9, 0), v3(1, 2, 1))};
        for (int i = 0; i < 9; ++i)
            objects << item(QString("Box %1").arg(i), "cube", v3(2 * i - 8, 0, 0));
        const QString text = describeText(describe(objects));
        const QString sees = text.section("  sees ", 1).section('\n', 0, 0);
        QVERIFY2(sees.startsWith("9 in full, together x 0.") && sees.contains("Cut [1] partial (x ") && !sees.contains("Box 4"), qPrintable(sees));
        QJsonArray few;
        for (int i = 0; i < 5; ++i)
            few << objects[i];
        QVERIFY(describeText(describe(few)).contains("Box 1 [3] full (x "));
    }

    void aFrameShowsTheAnimation() {
        QJsonObject cube = item("Mover", "cube", v3(0, 0.5, 0));
        cube.insert("tracks", QJsonArray{QJsonObject{
            {"channel", "position"},
            {"keys", QJsonArray{QJsonObject{{"frame", 1}, {"value", v3(0, 0.5, 0)}, {"ease", "linear"}},
                                QJsonObject{{"frame", 10}, {"value", v3(3, 0.5, 0)}}}}}});
        const QVector<SceneObject> list = load({cube});
        const QVector<SceneObject> before = list;
        const QJsonObject at10 = describeScene(list, Timing(), 10, "x");
        QVERIFY(near(center(named(at10, "Mover")), QVector3D(3, 0.5, 0)));
        QVERIFY(sameScene(list, before));
        QCOMPARE(at10.value("frame").toInt(), 10);
        QCOMPARE(at10.value("animation").toObject().value("animatedObjects").toInt(), 1);

        QVERIFY(write("moving.omablend", sceneBytes({cube})));
        QFile file(path("moving.omablend"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray bytes = file.readAll();
        file.close();
        const Result first = run({"describe", "moving.omablend", "--json"});
        const Result last = run({"describe", "moving.omablend", "--frame", "10", "--json"});
        QCOMPARE(first.code, 0);
        QCOMPARE(last.code, 0);
        QCOMPARE(first.json().value("frame").toInt(), 1);
        QVERIFY(near(center(named(first.json(), "Mover")), QVector3D(0, 0.5, 0)));
        QVERIFY(near(center(named(last.json(), "Mover")), QVector3D(3, 0.5, 0)));
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), bytes);
        const Result bad = run({"describe", "moving.omablend", "--frame", "soon", "--json"});
        QCOMPARE(bad.code, 1);
        QCOMPARE(bad.json().value("ok").toBool(), false);
        QVERIFY(bad.err.contains("--frame takes a frame"));
    }

    // A box slides along the floor, into one that stands and out of it again.
    void framesAreSummedUp() {
        QJsonObject slider = item("Slider", "cube", v3(-3, 0.5, 0));
        slider.insert("tracks", QJsonArray{QJsonObject{
            {"channel", "position"},
            {"keys", QJsonArray{QJsonObject{{"frame", 1}, {"value", v3(-3, 0.5, 0)}, {"ease", "constant"}},
                                QJsonObject{{"frame", 11}, {"value", v3(-3, 0.5, 0)}, {"ease", "linear"}},
                                QJsonObject{{"frame", 41}, {"value", v3(3, 0.5, 0)}, {"ease", "linear"}},
                                QJsonObject{{"frame", 51}, {"value", v3(3, 2.5, 0)}}}}}});
        QVERIFY(write("slide.omablend", sceneBytes({slider, item("Post", "cube", v3(0, 0.5, 0)), item("Far", "cube", v3(9, 0.5, 0))})));
        const Result result = run({"describe", "slide.omablend", "--frames", "1-51", "--json"});
        QVERIFY2(result.code == 0, result.err.constData());
        const QJsonObject json = result.json();
        QCOMPARE(json.value("frames").toArray().size(), 51);
        // Only what moves is told of.
        QCOMPARE(json.value("objects").toArray().size(), 1);
        const QJsonObject told = json["objects"][0].toObject();
        QCOMPARE(told.value("name").toString(), QString("Slider"));
        QCOMPARE(told.value("moving").toArray(), (QJsonArray{11, 51}));
        QVERIFY(std::abs(told["fastest"]["perFrame"].toDouble() - 0.2) < 1e-4);
        QCOMPARE(told.value("touchesNothing").toArray(), (QJsonArray{QJsonArray{42, 51}}));
        // It goes 0.2 a frame: at 21 it reaches the post, at 31 it leaves it.
        QCOMPARE(json["overlaps"].toArray().size(), 1);
        QCOMPARE(json["overlaps"][0]["frames"].toArray(), (QJsonArray{QJsonArray{22, 30}}));
        QCOMPARE(json["overlaps"][0]["deepest"]["frame"].toInt(), 26);
        QCOMPARE(json["touching"][0]["frames"].toArray(), (QJsonArray{QJsonArray{21, 21}, QJsonArray{31, 31}}));
        QVERIFY(near(center(json["frames"][40]["objects"][0].toObject().contains("center")
                                ? QJsonObject{{"bounds", QJsonObject{{"center", json["frames"][40]["objects"][0]["center"]}}}}
                                : QJsonObject()), QVector3D(3, 0.5, 0)));

        const Result text = run({"describe", "slide.omablend", "--frames", "1-51"});
        QVERIFY2(text.out.contains("overlap  Slider [0] and Post [1] in 22-30, deepest 1 at 26"), text.out.constData());
        // Alone it takes the scene's own range, and an object asked for is told of though it stands.
        const Result still = run({"describe", "slide.omablend", "--frames", "--object", "Far"});
        QVERIFY2(still.code == 0 && still.out.contains("frames 1 to 120") && still.out.contains("Far [2]  stands still at 9 0.5 0"), still.out.constData());
        QCOMPARE(run({"describe", "slide.omablend", "--frames", "1-9000"}).code, 1);
        QCOMPARE(run({"describe", "slide.omablend", "--frames", "1-5", "--frame", "2"}).code, 1);
    }

    void objectsByNameAndPlace() {
        QVERIFY(write("named.omablend", sceneBytes({item("Box", "cube", v3(0, 0.5, 0)), item("Box", "cube", v3(3, 0.5, 0)),
                                                    item("Ball", "sphere", v3(6, 0.5, 0))})));
        const Result byName = run({"describe", "named.omablend", "--object", "Ball", "--object", "1", "--json"});
        QCOMPARE(byName.code, 0);
        const QJsonArray objects = byName.json().value("objects").toArray();
        QCOMPARE(objects.size(), 2);
        QCOMPARE(objects[0].toObject().value("index").toInt(), 1);
        QCOMPARE(objects[1].toObject().value("name").toString(), QString("Ball"));
        const Result ambiguous = run({"describe", "named.omablend", "--object", "Box", "--json"});
        QCOMPARE(ambiguous.code, 1);
        QCOMPARE(ambiguous.json().value("ok").toBool(), false);
        QVERIFY(ambiguous.json().value("error").toString().contains("2 objects are named \"Box\" (at 0, 1)"));
        QVERIFY(ambiguous.err.contains("name one by its place"));
        const Result missing = run({"describe", "named.omablend", "--object", "9"});
        QCOMPARE(missing.code, 1);
        QVERIFY(missing.out.isEmpty());
        QVERIFY(missing.err.contains("No object is at 9"));
        const Result noFile = run({"describe", "nothing.omablend", "--json"});
        QCOMPARE(noFile.code, 1);
        QCOMPARE(noFile.json().value("ok").toBool(), false);
    }

    void warnings() {
        const QJsonArray objects{
            item("Box", "cube", v3(0, 0.5, 0)),
            item("Box", "cube", v3(0, 0.5, 0)),
            item("Deep", "cube", v3(3, -2, 0)),
            item("Nothing", "cube", v3(6, 0.5, 0), v3(0, 0, 0)),
            item("Squashed", "sphere", v3(9, 0.5, 0), v3(1, 0, 1)),
            item("Huge", "cube", v3(0, 0.5, -1000), v3(500, 1, 500)),
            item("Away", "camera", v3(0, 5, 5), v3(1, 1, 1), v3(0, 180, 0)),
        };
        const QJsonObject d = describe(objects);
        const QStringList codes = warningCodes(d);
        for (const QString &code : QStringList{"no-light", "duplicate-name", "coincident", "below-floor", "zero-size", "flat",
                                    "enormous", "camera-sees-nothing"})
            QVERIFY2(codes.contains(code), qPrintable(code + " in " + codes.join(", ")));
        QVERIFY(!codes.contains("no-camera"));
        QVERIFY(warningCodes(describe({item("Box", "cube", v3(0, 0.5, 0))})).contains("no-camera"));
        // A hidden light lights nothing.
        const QJsonArray lit{item("Box", "cube", v3(0, 0.5, 0)), item("Sun", "sun", v3(0, 4, 0), v3(1, 1, 1), v3(-90, 0, 0))};
        QVERIFY(!warningCodes(describe(lit)).contains("no-light"));
        QJsonArray dark = lit;
        dark[1] = with(dark[1].toObject(), "visible", false);
        QVERIFY(warningCodes(describe(dark)).contains("no-light"));
        // Each says what and names whom.
        for (const QJsonValue &value : d.value("warnings").toArray())
            QVERIFY(!value.toObject().value("message").toString().isEmpty());
    }

    // A mesh says whether it is a solid and how much it holds, and is told of when
    // its faces look inward. What has no inside, or is rightly drawn so, isn't.
    void aMeshInsideOutIsToldOf() {
        const auto box = [](double low, double high, bool inward, int from = 0) {
            const QJsonArray corners{v3(low, low, low), v3(high, low, low), v3(high, high, low), v3(low, high, low),
                                     v3(low, low, high), v3(high, low, high), v3(high, high, high), v3(low, high, high)};
            QJsonArray faces;
            for (const QList<int> &face : {QList<int>{0, 3, 2, 1}, {4, 5, 6, 7}, {0, 1, 5, 4}, {2, 3, 7, 6}, {1, 2, 6, 5}, {0, 4, 7, 3}}) {
                QJsonArray points;
                for (int i = 0; i < 4; ++i)
                    points << from + face[inward ? 3 - i : i];
                faces << points;
            }
            return QJsonObject{{"vertices", corners}, {"faces", faces}};
        };
        const auto both = [](const QJsonObject &a, const QJsonObject &b) {
            QJsonObject all = a;
            for (const char *list : {"vertices", "faces"}) {
                QJsonArray joined = a.value(QLatin1String(list)).toArray();
                for (const QJsonValue &one : b.value(QLatin1String(list)).toArray())
                    joined << one;
                all.insert(QLatin1String(list), joined);
            }
            return all;
        };
        const auto mesh = [](const char *name, double x, const QJsonObject &shape, const QJsonArray &scale = v3(1, 1, 1)) {
            return with(item(name, "mesh", v3(x, 0, 0), scale), "mesh", shape);
        };
        QJsonObject open = box(0, 1, true);
        QJsonArray five = open.value("faces").toArray();
        five.removeLast();
        open.insert("faces", five);
        const QJsonObject sheet{{"vertices", QJsonArray{v3(0, 0, 0), v3(1, 0, 0), v3(1, 1, 0.3), v3(0, 1, 0.3)}},
                                {"faces", QJsonArray{QJsonArray{0, 1, 2, 3}, QJsonArray{3, 2, 1, 0}}}};
        const QJsonArray objects{
            mesh("Right", 0, box(0, 1, false), v3(2, 1, 1)),
            mesh("Wrong", 4, box(0, 1, true)),
            mesh("Mirrored", 8, box(0, 1, false), v3(-1, 1, 1)),
            mesh("Wrong and mirrored", 12, box(0, 1, true), v3(-1, 1, 1)),
            mesh("Open", 16, open),
            mesh("Hollow", 20, both(box(0, 1, false), box(0.25, 0.75, true, 8))),
            mesh("Half", 24, both(box(0, 1, false), box(2, 3, true, 8))),
            mesh("Sheet", 30, sheet),
        };
        const QJsonObject d = describe(objects);
        QStringList told;
        for (const QJsonValue &value : d.value("warnings").toArray())
            if (value.toObject().value("code").toString() == "inside-out")
                told << value.toObject().value("objects").toArray()[0].toObject().value("name").toString();
        QCOMPARE(told, (QStringList{"Wrong", "Wrong and mirrored", "Half"}));
        QCOMPARE(named(d, "Half").value("insideOut").toInt(), 1);
        QVERIFY(named(d, "Right").value("closed").toBool() && !named(d, "Right").contains("insideOut"));
        QCOMPARE(named(d, "Right").value("volume").toDouble(), 2.0);
        QCOMPARE(named(d, "Mirrored").value("volume").toDouble(), 1.0);
        QCOMPARE(named(d, "Hollow").value("volume").toDouble(), 0.875);
        QVERIFY(!named(d, "Open").value("closed").toBool());
        QCOMPARE(named(d, "Open").value("looseEdges").toInt(), 4);
        const QString text = describeText(d);
        QVERIFY2(text.contains("closed, volume 0.875") && text.contains("open, 4 loose edges"), qPrintable(text));
        QVERIFY2(text.contains("Wrong [1] is inside out") && text.contains("1 of the 2 pieces of Half [6] is inside out"), qPrintable(text));

        // check says the same of the file, and is well all the same: a warning is no failure.
        QVERIFY(write("turned.omablend", sceneBytes(objects)));
        const Result checked = run({"check", "turned.omablend", "--json"});
        QCOMPARE(checked.code, 0);
        QVERIFY(checked.out.startsWith("{\n\"ok\": true,\n\"warnings\": ["));
        QCOMPARE(checked.json().value("warnings").toArray().size(), 3);
        QVERIFY(run({"check", "turned.omablend"}).out.contains("Wrong [1] is inside out"));
    }

    // Nothing the program makes itself is inside out.
    void nothingMadeHereIsInsideOut() {
        QJsonArray objects;
        int at = 0;
        const QJsonArray modifiers{
            QJsonArray{}, QJsonArray{QJsonObject{{"type", "mirror"}, {"axes", QJsonArray{true, true, true}}}},
            QJsonArray{QJsonObject{{"type", "subdivision"}, {"levels", 2}}}, QJsonArray{QJsonObject{{"type", "bevel"}, {"width", 0.05}, {"segments", 3}}},
            QJsonArray{QJsonObject{{"type", "solidify"}, {"thickness", 0.05}}}, QJsonArray{QJsonObject{{"type", "solidify"}, {"thickness", 0.05}, {"side", 1}}},
            QJsonArray{QJsonObject{{"type", "array"}, {"count", 3}, {"offset", v3(0.5, 0, 0)}}}};
        for (const char *kind : {"cube", "sphere", "cylinder", "cone", "torus", "plane"})
            for (const QJsonValue &stack : modifiers) {
                ++at;
                objects << with(item(QString("Thing %1").arg(at), kind, v3(4 * at, 0, 0)), "modifiers", stack);
            }
        QVERIFY(write("made.omablend", sceneBytes(objects)));
        QByteArray ops = "[{'op': 'lathe', 'name': 'Down', 'profile': [[0, 1], [0.3, 1], [0.5, 0], [0, 0]]},"
                         "{'op': 'lathe', 'name': 'Up', 'profile': [[0, 0], [0.5, 0], [0.3, 1], [0, 1]]},"
                         "{'op': 'lathe', 'name': 'Shell', 'profile': [[0.1, 0], [0.5, 1]], 'thickness': 0.02},"
                         "{'op': 'extrude', 'name': 'One way', 'outline': [[0, 0], [1, 0], [1, 1], [0, 1]], 'holes': [[[0.2, 0.2], [0.4, 0.2], [0.4, 0.4]]]},"
                         "{'op': 'extrude', 'name': 'The other', 'outline': [[0, 1], [1, 1], [1, 0], [0, 0]], 'holes': [[[0.4, 0.4], [0.4, 0.2], [0.2, 0.2]]]},"
                         "{'op': 'curve', 'name': 'Pipe', 'points': [[0, 0, 0], [1, 0, 0], [1, 1, 0], [0, 1, 1]], 'radius': 0.1},"
                         "{'op': 'text', 'name': 'Word', 'string': 'Bog 80'},"
                         "{'op': 'blend', 'name': 'Body', 'parts': [{'name': 'a', 'ball': 0.5}, {'name': 'b', 'ball': 0.3, 'at': [0.5, 0.2, 0]}]}";
        for (const QString &name : builtinrecipes::names())
            ops += ", {'op': 'add', 'kind': 'cube', 'name': '" + name.toUtf8() + "', 'modifiers': [{'type': 'recipe', 'recipe': 'builtin:" + name.toUtf8() + "'}]}";
        ops += "]";
        QVERIFY(write("ops.json", ops.replace('\'', '"')));
        const Result made = run({"edit", "made.omablend", "--ops", "ops.json"});
        QVERIFY2(made.code == 0, made.err.constData());
        const Result checked = run({"check", "made.omablend", "--json"});
        QVERIFY(checked.json().value("objects").toArray().size() > 42 + 20);
        QCOMPARE(checked.json().value("warnings").toArray(), QJsonArray());
    }

    // Every key agentcommands.h promises, at every level, for a scene with
    // a mesh, a light and a camera.
    void theJsonHasEveryKeyTheContractLists() {
        const QJsonObject d = describe({tableLegs(), with(item("Top", "cube", v3(0, 1, 0), v3(2.4, 0.08, 1.4)), "parent", 0),
                                        item("Key", "sun", v3(0, 4, 0)), item("Camera", "camera", v3(0, 1, 6))});
        auto has = [](const QJsonObject &object, const QStringList &keys, const char *where) {
            for (const QString &key : keys)
                QVERIFY2(object.contains(key), qPrintable(QString("%1 lacks %2").arg(where, key)));
        };
        has(d, {"ok", "file", "frame", "units", "bounds", "objects", "relations", "camera", "lights", "animation"}, "top");
        QCOMPARE(d.value("ok").toBool(), true);
        QCOMPARE(d.value("units").toString(), QString("scene units; Y is up"));
        const QStringList boxKeys{"min", "max", "size", "center"};
        has(d.value("bounds").toObject(), boxKeys, "bounds");
        const QStringList objectKeys{"index", "name", "kind", "parent", "children", "visible", "position", "rotation",
                                     "scale", "bounds", "vertices", "faces", "parts", "material", "modifiers",
                                     "animated", "keyFrames", "onFloor", "restsOn", "inCameraView"};
        QVERIFY(named(d, "Leg").contains("tolerance"));
        for (const QJsonValue &value : d.value("objects").toArray())
            has(value.toObject(), objectKeys, "object");
        const QJsonObject leg = named(d, "Leg");
        has(leg.value("bounds").toObject(), boxKeys, "object bounds");
        has(leg.value("parts").toArray()[0].toObject(), boxKeys, "part");
        has(leg.value("material").toObject(), {"color", "metallic", "roughness", "emission", "shading"}, "material");
        QCOMPARE(named(d, "Top").value("parent").toObject().value("index").toInt(), 0);
        QVERIFY(named(d, "Key").value("bounds").isNull());
        QVERIFY(named(d, "Key").value("parts").toArray().isEmpty());
        const QJsonObject relations = d.value("relations").toObject();
        has(relations, {"overlaps", "touching", "method"}, "relations");
        QJsonArray rel = relations.value("overlaps").toArray();
        for (const QJsonValue &value : relations.value("touching").toArray())
            rel << value;
        QVERIFY(!rel.isEmpty());
        for (const QJsonValue &value : rel) {
            has(value.toObject(), {"a", "b"}, "relation");
            has(value.toObject().value("a").toObject(), {"index", "name"}, "relation's a");
        }
        for (const QJsonValue &value : relations.value("overlaps").toArray())
            has(value.toObject(), {"depth"}, "overlap");
        has(d.value("camera").toObject(), {"index", "name", "position", "rotation", "fieldOfView", "sees", "misses"}, "camera");
        has(d.value("lights").toArray()[0].toObject(), {"index", "name", "kind", "strength"}, "light");
        has(d.value("animation").toObject(), {"first", "last", "fps", "animatedObjects"}, "animation");
    }

    // Describe's modifiers are written as check writes them.
    void modifiersAsCheckWritesThem() {
        QJsonObject leg = tableLegs();
        QJsonArray modifiers = leg.value("modifiers").toArray();
        modifiers << QJsonObject{{"type", "mirror"}, {"axes", QJsonArray{false, true, true}}, {"enabled", false}}
                  << QJsonObject{{"type", "subdivision"}, {"levels", 1}};
        leg.insert("modifiers", modifiers);
        QVERIFY(write("legs.omablend", sceneBytes({leg})));
        const Result check = run({"check", "legs.omablend", "--json"});
        const Result described = run({"describe", "legs.omablend", "--json"});
        QCOMPARE(check.code, 0);
        QCOMPARE(described.code, 0);
        QCOMPARE(named(described.json(), "Leg").value("modifiers"),
                 check.json().value("objects").toArray()[0].toObject().value("modifiers"));
    }

    void theTextSaysSizeAndPlace() {
        QVERIFY(write("table.omablend", sceneBytes({tableLegs(), item("Top", "cube", v3(0, 1, 0), v3(2.4, 0.08, 1.4)),
                                                    item("Shelf", "cube", v3(0, 0.53, 0), v3(2.3, 0.04, 1.3))})));
        const Result text = run({"describe", "table.omablend"});
        QCOMPARE(text.code, 0);
        const QString out = QString::fromUtf8(text.out);
        QVERIFY2(out.contains("1  Top  cube  size 2.4 × 0.08 × 1.4  at 0 1 0  y 0.96 to 1.04  rests on Leg [0]"), qPrintable(out));
        QVERIFY2(out.contains("4 parts: 0.1 × 0.96 × 0.1 at 1.1 0.48 0.6;"), qPrintable(out));
        QVERIFY2(out.contains("floats 0.51 above the floor"), qPrintable(out));
        QVERIFY2(out.contains("overlap  Leg [0] and Shelf [2]"), qPrintable(out));
        QVERIFY2(out.contains("warning: The scene has no camera"), qPrintable(out));
    }

    // A small scene reads in full and a large one in short, which says how to
    // have the rest; the JSON is whole for both.
    void aLargeSceneIsToldInShort() {
        QJsonArray objects{item("Floor", "cube", v3(0, -0.05, 0), v3(60, 0.1, 60))};
        for (int i = 0; i < 120; ++i)
            objects << item(QString("Post %1").arg(i + 1), "cube", v3(i % 12 * 3 - 16, i == 40 ? 0.9 : 0.5, i / 12 * 3 - 14));
        QVERIFY(write("many.omablend", sceneBytes(objects)));
        QJsonArray few;
        for (int i = 0; i < 4; ++i)
            few << objects[i];
        QVERIFY(write("few.omablend", sceneBytes(few)));
        const Result small = run({"describe", "few.omablend"});
        QCOMPARE(small.code, 0);
        QVERIFY(small.out.contains("Post 3"));
        const Result large = run({"describe", "many.omablend"});
        QCOMPARE(large.code, 0);
        QVERIFY2(large.out.count('\n') < 40, large.out.constData());
        QVERIFY2(large.out.contains("Post 41") && large.out.contains("floats 0.4") && large.out.contains("--all"), large.out.constData());
        QVERIFY(run({"describe", "many.omablend", "--all"}).out.count('\n') > 120);
        QVERIFY(run({"describe", "few.omablend", "--brief"}).out != small.out);
        const QByteArray floats = run({"describe", "many.omablend", "--list", "floats"}).out;
        QVERIFY2(floats.contains("Post 41") && !floats.contains("Post 40"), floats.constData());
        const Result whole = run({"describe", "many.omablend", "--json"});
        QCOMPARE(whole.json().value("objects").toArray().size(), 121);
        // An object to a line, so that its first lines say something.
        QVERIFY(whole.out.startsWith("{\n\"file\": ") && whole.out.count('\n') < 400);
        QVERIFY(whole.json().contains("reading"));
        QCOMPARE(run({"describe", "many.omablend", "--list", "flots"}).code, 1);
        QCOMPARE(run({"describe", "many.omablend", "--brief", "--all"}).code, 1);
    }

    // 500 objects, with modifiers among them, well under a second.
    void fiveHundredObjectsAreQuick() {
        QJsonArray objects;
        for (int i = 0; i < 500; ++i) {
            const QString kind = meshKinds()[i % meshKinds().size()];
            QJsonObject object = item(QString("O%1").arg(i), kind, v3((i % 25) * 1.2, 0.5 + (i / 250), (i / 25 % 10) * 1.2));
            if (i % 10 == 0)
                object.insert("modifiers", QJsonArray{QJsonObject{{"type", "array"}, {"count", 3}, {"offset", v3(0.3, 0, 0)}}});
            objects << object;
        }
        objects << item("Camera", "camera", v3(15, 8, 30), v3(1, 1, 1), v3(-15, 0, 0)) << item("Sun", "sun", v3(0, 10, 0));
        const QVector<SceneObject> list = load(objects);
        QCOMPARE(list.size(), 502);
        // The processor's time over all threads, and against a fixed piece of
        // work done beside it: what else the machine is busy with makes the
        // clock run on, and even slows the processor, but slows both.
        const auto worked = [] { return qint64(std::clock()) * 1000 / CLOCKS_PER_SEC; };
        const auto yardstick = [&] {
            const qint64 from = worked();
            QMatrix4x4 turn;
            turn.rotate(1, 1, 2, 3);
            QVector3D point(1, 2, 3), low = point;
            for (int i = 0; i < 20000000; ++i) {
                point = turn.map(point);
                low = QVector3D(std::min(low.x(), point.x()), std::min(low.y(), point.y()), std::min(low.z(), point.z()));
            }
            return low.x() < 4 ? std::max<qint64>(1, worked() - from) : 1;
        };
        qint64 took = std::numeric_limits<qint64>::max();
        double yards = std::numeric_limits<double>::max();
        QJsonObject d;
        for (int i = 0; i < 3; ++i) {
            const qint64 yard = yardstick(), from = worked();
            d = describeScene(list, Timing(), 1, "x");
            took = std::min(took, worked() - from);
            yards = std::min(yards, double(worked() - from) / yard);
        }
        qInfo("500 objects described in %lld ms of processor time, %.2f yardsticks", took, yards);
        QCOMPARE(d.value("objects").toArray().size(), 502);
        QVERIFY(!d.value("relations").toObject().value("overlaps").toArray().isEmpty());
        // Some 4.5 of them, whether the machine is busy or not.
        QVERIFY2(yards < 7 * slower, qPrintable(QString("took %1 yardsticks, %2 ms").arg(yards).arg(took)));
        QVERIFY(write("many.omablend", sceneBytes(objects)));
        const auto childrenWorked = [] {
            rusage used;
            getrusage(RUSAGE_CHILDREN, &used);
            return (qint64(used.ru_utime.tv_sec) + used.ru_stime.tv_sec) * 1000 + (used.ru_utime.tv_usec + used.ru_stime.tv_usec) / 1000;
        };
        const qint64 before = childrenWorked();
        QCOMPARE(run({"describe", "many.omablend", "--json"}).code, 0);
        const qint64 command = childrenWorked() - before;
        qInfo("the command took %lld ms of processor time", command);
        QVERIFY2(command > 0 && command < 3000 * slower, qPrintable(QString("the command took %1 ms").arg(command)));
    }

    // A thousand in one place are half a million overlaps. They are counted,
    // not listed, and one warning names them all.
    void manyInOnePlaceAreCounted() {
        QJsonArray objects;
        for (int i = 0; i < 1000; ++i)
            objects << item(QString("C%1").arg(i), "cube", v3(0, 0.5, 0));
        const QVector<SceneObject> list = load(objects);
        DescribeOptions options;
        options.pairs << qMakePair(700, 900);
        const QJsonObject d = describeScene(list, Timing(), 1, "x", options), relations = d.value("relations").toObject();
        const QJsonArray overlaps = relations.value("overlaps").toArray();
        QVERIFY2(overlaps.size() <= describeMostPairs, qPrintable(QString::number(overlaps.size())));
        QCOMPARE(overlaps.size() + relations.value("overlapsLeftOut").toInt(), 1000 * 999 / 2);
        // Each is told of with some, and a pair that is asked for always.
        QSet<int> told;
        bool asked = false;
        for (const QJsonValue &value : overlaps) {
            const int a = value.toObject().value("a").toObject().value("index").toInt(), b = value.toObject().value("b").toObject().value("index").toInt();
            told << a << b;
            asked = asked || (a == 700 && b == 900);
        }
        QCOMPARE(told.size(), 1000);
        QVERIFY(asked);
        QStringList same;
        for (const QJsonValue &value : d.value("warnings").toArray())
            if (value.toObject().value("code").toString() == "coincident")
                same << value.toObject().value("message").toString();
        QCOMPARE(same.size(), 1);
        QVERIFY2(same[0].contains("998 more"), qPrintable(same[0]));
        QVERIFY(describeText(d).contains(QString::number(relations.value("overlapsLeftOut").toInt())));
    }

    // Copies of one mesh share what is measured of it, so a thousand of them take
    // little more memory than a few. In one place they are compared once: half a
    // million times would take minutes, and the command is stopped after 30 s.
    void linkedCopiesShareTheirMeasure() {
        struct Case {
            const char *what, *kind;
            bool together;
        };
        for (const Case &one : {Case{"spheres that just meet", "sphere", false}, Case{"cubes in one place", "cube", true}, Case{"spheres in one place", "sphere", true}}) {
            const bool round = QByteArray(one.kind) == "sphere";
            QJsonArray objects;
            for (int i = 0; i < 1000; ++i) {
                QJsonObject object = item(QString("O%1").arg(i), one.kind, one.together ? v3(0, 0.5, 0) : v3(i % 32 * 0.98, 0.5, i / 32 * 0.98));
                object.insert("mesh", "aaaaaaaa");
                if (round)
                    object.insert("modifiers", QJsonArray{QJsonObject{{"type", "subdivision"}, {"levels", 2}}});
                objects << object;
            }
            const QJsonObject meshes{{"aaaaaaaa", QJsonObject{{"primitive", one.kind}}}};
            QVERIFY(write("linked.omablend", sceneBytes(objects, {{"version", 3}, {"meshes", meshes}})));
            const Result result = run({"describe", "linked.omablend", "--brief"});
            QVERIFY2(result.code == 0, one.what);
            rusage used;
            getrusage(RUSAGE_CHILDREN, &used);
            const long peak = used.ru_maxrss / 1024;
            qInfo("a thousand %s took %ld MB", one.what, peak);
            // It took from 1,200 to 2,700 when each had its own. A child starts out
            // counted as large as this process, which only makes it look larger.
            QVERIFY2(peak < 700 * (slower > 1 ? 3 : 1), qPrintable(QString::number(peak)));
        }
    }
};

QTEST_GUILESS_MAIN(DescribeTests)
#include "describe_tests.moc"
