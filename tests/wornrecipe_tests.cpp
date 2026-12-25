// Recipes as objects wear them: their numbers and objects through edits, undo,
// the file, copies and versions, and those Omablend comes with.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <cmath>

#include "backend.h"
#include "builtinrecipes.h"
#include "cuts.h"
#include "describe.h"
#include "meshedit.h"
#include "meshshape.h"
#include "modifiers.h"
#include "recipe.h"
#include "scenefile.h"
#include "scenemerge.h"
#include "sceneops.h"

namespace {
QJsonArray apply(Backend &backend, const char *ops, QString *error = nullptr) {
    QJsonArray results;
    QString why;
    int failedAt = -1;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"'));
    if (!document.isArray())
        qFatal("not JSON: %s", ops);
    // On a copy, taken as one step, as the window does what an agent asks.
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
const SceneObject &named(const QVector<SceneObject> &objects, const QString &name) {
    for (const SceneObject &object : objects)
        if (object.name == name)
            return object;
    qFatal("No object named %s", qPrintable(name));
}
const SceneObject &named(const Backend &backend, const QString &name) { return named(backend.storedObjects(), name); }
int faces(const SceneObject &object) { return int(evaluatedMesh(object).faces.size()); }
QVector<SceneObject> reread(const QByteArray &data) {
    QVector<SceneObject> objects;
    SceneError error;
    if (!sceneFromJson(data, &objects, &error))
        qWarning("not read back: %d %s", int(error.kind), qPrintable(error.args.join(", ")));
    return objects;
}

// A row of cubes, as many as `count`.
const char *const row = "[{'op':'add','kind':'cube','name':'Row','modifiers':[{'type':'recipe','recipe':"
                        "{'name':'Row','inputs':{'count':{'value':3,'least':0,'most':50,'whole':true}},'nodes':{'at':{'node':'places','count':'count','at':['index*2',0,0]},"
                        "'one':{'node':'cube'},'row':{'node':'copy','of':'base','on':'at'}},'result':'row'},'inputs':{'count':4}}]}]";
} // namespace

class WornRecipeTests : public QObject {
    Q_OBJECT

private slots:
    void isWornChangedAndUndone() {
        Backend scene;
        QVERIFY(!apply(scene, row).isEmpty());
        QCOMPARE(faces(named(scene, "Row")), 24);
        apply(scene, "[{'op':'modifier','object':'Row','index':0,'inputs':{'count':6}}]");
        QCOMPARE(faces(named(scene, "Row")), 36);
        apply(scene, "[{'op':'modifier','object':'Row','index':0,'shows':'one'}]");
        QCOMPARE(faces(named(scene, "Row")), 6);
        apply(scene, "[{'op':'modifier','object':'Row','index':0,'shows':'row','inputs':{'count':null}}]");
        QCOMPARE(faces(named(scene, "Row")), 18);
        // The mesh under it can still be changed, and it follows.
        scene.setMesh(named(scene, "Row").id, makePrimitive("plane"));
        QCOMPARE(faces(named(scene, "Row")), 3);
        for (int expected : {18, 6, 36, 24}) {
            scene.undo();
            QCOMPARE(faces(named(scene, "Row")), expected);
        }
        // Baked, it is a plain mesh.
        apply(scene, "[{'op':'modifier','object':'Row','index':0,'apply':true}]");
        QVERIFY(named(scene, "Row").modifiers.isEmpty());
        QCOMPARE(named(scene, "Row").mesh.faces.size(), 24);
    }

    void refusesWhatMakesNoSense() {
        for (const auto &[op, part] : QVector<QPair<const char *, const char *>>{
                 {"{'op':'modifier','object':'Row','index':0,'inputs':{'cuont':4}}", "no input \"cuont\"; it has count"},
                 {"{'op':'modifier','object':'Row','index':0,'inputs':{'count':51}}", "a whole number from 0 to 50, not 51"},
                 {"{'op':'modifier','object':'Row','index':0,'inputs':{'count':2.5}}", "a whole number"},
                 {"{'op':'modifier','object':'Row','index':0,'inputs':{'count':'Row'}}", "is a number"},
                 {"{'op':'modifier','object':'Row','index':0,'shows':'at'}", "no node \"at\""},
                 {"{'op':'modifier','object':'Row','type':'recipe'}", "builtin:stairs"},
                 {"{'op':'modifier','object':'Row','type':'recipe','recipe':'builtin:stair'}", "no recipe \"builtin:stair\""},
                 {"{'op':'modifier','object':'Row','type':'recipe','recipe':{'name':'Row','nodes':{'a':{'node':'cube'}},'result':'a'}}", "another called \"Row\""},
                 {"{'op':'modifier','object':'Row','type':'recipe','recipe':{'name':'X','nodes':{'a':{'node':'cub'}},'result':'a'}}", "no kind \"cub\""},
                 {"{'op':'recipe','recipe':{'name':'X','nodes':{'a':{'node':'cube'}},'result':'a'}}", "no object wears"},
                 {"{'op':'recipe','recipe':'Row'}", "the whole of it"},
                 {"{'op':'modifier','object':'Row','index':0,'levels':2}", "a subdivision's"},
                 {"{'op':'modifier','object':'Row','type':'mirror','inputs':{}}", "a recipe's"},
                 {"{'op':'modifier','object':'Row','type':'recipe','recipe':'builtin:scattered','inputs':{'surface':'Row'}}", "the object itself"}}) {
            Backend scene;
            apply(scene, row);
            const QVector<SceneObject> before = scene.storedObjects();
            QString error;
            QVERIFY(apply(scene, ("[" + QByteArray(op) + "]").constData(), &error).isEmpty());
            QVERIFY2(error.contains(part), qPrintable(QString(op) + " -> " + error));
            QVERIFY(scene.storedObjects() == before);
        }
    }

    void changedForAllThatWearIt() {
        Backend scene;
        apply(scene, row);
        apply(scene, "[{'op':'add','kind':'sphere','name':'Balls','modifiers':[{'type':'recipe','recipe':'Row','inputs':{'count':2}}]}]");
        QCOMPARE(named(scene, "Balls").modifiers[0].recipe, named(scene, "Row").modifiers[0].recipe);
        const QJsonArray results = apply(scene, "[{'op':'recipe','recipe':{'name':'Row','inputs':{'count':1,'high':2},'nodes':{'at':{'node':'grid','count':['count','high',1],'step':[2,2,2]},"
                                                "'out':{'node':'copy','of':'base','on':'at'}},'result':'out'}}]");
        QCOMPARE(results.size(), 1);
        QCOMPARE(faces(named(scene, "Row")), 4 * 2 * 6);
        QCOMPARE(faces(named(scene, "Balls")), 2 * 2 * int(makePrimitive("sphere").faces.size()));
        scene.undo();
        QCOMPARE(faces(named(scene, "Row")), 24);
    }

    void isWrittenOnceAndReadBack() {
        Backend scene;
        apply(scene, row);
        apply(scene, "[{'op':'add','kind':'cube','name':'B','modifiers':[{'type':'recipe','recipe':'Row','shows':'one'}]},"
                     " {'op':'add','kind':'cube','name':'Path'},"
                     " {'op':'add','kind':'cube','name':'S','modifiers':[{'type':'recipe','recipe':'builtin:scattered','inputs':{'surface':'Path','count':9,'size':0.1},'enabled':false}]}]");
        const QByteArray data = scene.sceneData({});
        const QJsonObject root = QJsonDocument::fromJson(data).object();
        QCOMPARE(root.value("recipes").toObject().keys(), QStringList({"Row", "Scattered"}));
        const QVector<SceneObject> read = reread(data);
        QCOMPARE(read.size(), 4);
        for (const SceneObject &object : read) {
            QVERIFY2(object.modifiers == named(scene, object.name).modifiers, qPrintable(object.name));
            QVERIFY(evaluatedMesh(object) == evaluatedMesh(named(scene, object.name)));
        }
        QCOMPARE(read[0].modifiers[0].recipe, read[1].modifiers[0].recipe);
        // Two that differ under one name keep apart.
        QVector<SceneObject> two = read;
        QString why;
        two[1].modifiers[0].shows.clear();
        two[1].modifiers[0].recipe = Recipe::read(QJsonDocument::fromJson("{\"name\":\"Row\",\"nodes\":{\"a\":{\"node\":\"cube\"}},\"result\":\"a\"}").object(), &why);
        const QVector<SceneObject> again = reread(sceneToJson(two));
        QCOMPARE(again.size(), 4);
        QCOMPARE(again[1].modifiers[0].recipe->name, QString("Row 2"));
        QCOMPARE(faces(again[0]), 24);
        QCOMPARE(faces(again[1]), 6);
    }

    void aWrongFileIsRefused_data() {
        QTest::addColumn<QByteArray>("from");
        QTest::addColumn<QByteArray>("to");
        QTest::addColumn<QString>("part");
        QTest::newRow("name") << QByteArray("\"recipe\": \"Row\"") << QByteArray("\"recipe\": \"Rwo\"") << "recipe";
        QTest::newRow("input") << QByteArray("\"count\": 4") << QByteArray("\"cuont\": 4") << "inputs.cuont";
        QTest::newRow("node") << QByteArray("\"node\": \"copy\"") << QByteArray("\"node\": \"cpoy\"") << "cpoy";
    }
    void aWrongFileIsRefused() {
        QFETCH(QByteArray, from);
        QFETCH(QByteArray, to);
        QFETCH(QString, part);
        Backend scene;
        apply(scene, row);
        const QByteArray data = scene.sceneData({});
        QVERIFY2(data.contains(from), data.constData());
        QVector<SceneObject> objects;
        SceneError error;
        QVERIFY(!sceneFromJson(QByteArray(data).replace(from, to), &objects, &error));
        QVERIFY2(error.args.join(' ').contains(part), qPrintable(error.args.join(' ')));
    }

    void followsTheObjectsItIsMadeWith() {
        Backend scene;
        QVERIFY(!apply(scene, "[{'op':'curve','name':'Line','points':[[0,0,0],[4,0,0]]},"
                              " {'op':'add','kind':'cube','name':'Beads','position':[0,3,0],'modifiers':[{'type':'recipe','recipe':'builtin:along_curve','inputs':{'curve':'Line','size':0.2}}]}]").isEmpty());
        QCOMPARE(faces(named(scene, "Beads")), 5 * 6);
        QVERIFY(!named(scene, "Line").tool); // It is still to be seen.
        // Longer, there are more; and they are where the curve is, not where the wearer is.
        apply(scene, "[{'op':'editCurve','object':'Line','points':[[0,0,0],[9,0,0]]}]");
        QCOMPARE(faces(named(scene, "Beads")), 10 * 6);
        float low = 99;
        for (const QVector3D &v : evaluatedMesh(named(scene, "Beads")).vertices)
            low = std::min(low, v.y() + 3);
        QVERIFY(std::abs(low + 0.1f) < 1e-4f);
        // Copied together, the copy follows the copied curve.
        apply(scene, "[{'op':'duplicate','objects':['Line','Beads']}]");
        const QVector<SceneObject> all = scene.storedObjects();
        QCOMPARE(all.size(), 4);
        for (const SceneObject &object : all)
            if (!object.modifiers.isEmpty() && object.key != named(scene, "Beads").key)
                QVERIFY(object.modifiers[0].objects["curve"] != named(scene, "Line").key);
        // It can't be made with what is made with it.
        QString error;
        apply(scene, "[{'op':'modifier','object':'Line','type':'recipe','recipe':'builtin:scattered','inputs':{'surface':'Beads'}}]", &error);
        QVERIFY2(error.contains("in turn"), qPrintable(error));
        // Gone, it is said what is missing, and the wearer shows its own mesh.
        scene.remove(named(scene, "Line").id);
        QCOMPARE(faces(named(scene, "Beads")), 6);
        QVERIFY(recipeTroubles(named(scene, "Beads"))[0].contains("no object is given"));
        scene.undo();
        QCOMPARE(faces(named(scene, "Beads")), 10 * 6);
    }

    void troubleIsTold() {
        Backend scene;
        const QJsonArray results = apply(scene, "[{'op':'add','kind':'cube','name':'S','modifiers':[{'type':'recipe','recipe':'builtin:scattered'}]}]");
        const QByteArray said = QJsonDocument(results).toJson();
        QVERIFY2(said.contains("no object is given for"), said.constData());
        const QByteArray described = QJsonDocument(describeScene(scene.storedObjects(), scene.timing(), 1, {})).toJson();
        QVERIFY2(described.contains("can't be made"), described.constData());
        const QVariantMap modifier = scene.get(named(scene, "S").id).value("modifiers").toList().first().toMap();
        QVERIFY(modifier.value("trouble").toString().contains("no object is given"));
        QCOMPARE(modifier.value("inputs").toList().size(), 8);
        QString error;
        apply(scene, "[{'op':'modifier','object':'S','index':0,'apply':true}]", &error);
        QVERIFY2(error.contains("no object is given"), qPrintable(error));
    }

    void versionsAreMerged() {
        Backend base;
        apply(base, row);
        const SceneState beginning = SceneState::of(base);
        Backend mine, theirs;
        for (Backend *one : {&mine, &theirs})
            QVERIFY(!apply(*one, row).isEmpty());
        // One moves it and the other has more of it: both are kept.
        SceneState a = beginning, b = beginning;
        a.objects[0].position = {5, 0, 0};
        b.objects[0].modifiers[0].numbers["count"] = 7;
        const MergeResult merged = mergeScenes(beginning, a, b, {});
        QVERIFY(merged.conflicts.isEmpty());
        QCOMPARE(merged.scene.objects[0].position, QVector3D(5, 0, 0));
        QCOMPARE(faces(merged.scene.objects[0]), 42);
    }

    void theWindowSetsInputs() {
        Backend scene;
        apply(scene, "[{'op':'add','kind':'cube','name':'A'},{'op':'curve','name':'C','points':[[0,0,0],[2,0,0]]}]");
        const int id = named(scene, "A").id;
        QCOMPARE(scene.addBuiltinRecipe(id, "nothing"), -1);
        QCOMPARE(scene.addBuiltinRecipe(id, "along_curve"), 0);
        scene.setRecipeNumber(id, 0, "size", 0.5);
        scene.setRecipeNumber(id, 0, "size", -4); // To the least it can be.
        QCOMPARE(named(scene, "A").modifiers[0].numbers["size"], 0.0001);
        scene.select(named(scene, "C").id);
        scene.toggleSelected(id);
        QCOMPARE(scene.property("selectedId").toInt(), id);
        QVERIFY(scene.useSelectedInRecipe(0, "curve"));
        QCOMPARE(faces(named(scene, "A")), 3 * 6);
        QCOMPARE(scene.builtinRecipes().size(), builtinrecipes::names().size());
    }

    void theBuiltinOnesAreMade_data() {
        QTest::addColumn<QString>("name");
            for (const QString &name : builtinrecipes::names())
            QTest::newRow(qPrintable(name)) << name;
    }
    void theBuiltinOnesAreMade() {
        // As they are, and with each number at either end of a sensible range:
        // a mesh, closed, facing out, or plain words on what is too much.
        QFETCH(QString, name);
        const auto recipe = builtinrecipes::named(name);
        QVERIFY(!recipe->about.isEmpty());
        RecipeGiven given;
        given.base = makePrimitive("cube");
        for (const RecipeInput &input : recipe->inputs) {
            QVERIFY2(!input.about.isEmpty(), qPrintable(input.name));
            if (input.kind == RecipeInput::Object)
                given.objects[input.name].mesh = curveMesh([] {
                    Curve curve;
                    for (const QVector3D &at : {QVector3D(0, 0, 0), QVector3D(3, 0.5f, 1), QVector3D(6, 0, 0)}) {
                        CurvePoint point;
                        point.at = at;
                        curve.points << point;
                    }
                    return curve;
                }());
        }
        const auto good = [&](const QString &what) {
            const RecipeMade made = makeRecipe(*recipe, given);
            if (!made.ok()) {
                qInfo().noquote() << what << "->" << made.trouble;
                return made.trouble.contains("is the most") || made.trouble.contains("nothing at all");
            }
            return isValidMesh(made.mesh) && isClosedMesh(made.mesh) && meshVolume(made.mesh) > 0;
        };
        QVERIFY(makeRecipe(*recipe, given).ok() && good("as it is"));
        for (const RecipeInput &input : recipe->inputs) {
            if (input.kind == RecipeInput::Object)
                continue;
            for (double number : {input.least, input.value / 3, input.value * 3, std::min(input.most, 1000.0)}) {
                given.numbers = {{input.name, input.fitted(number)}};
                const QString what = QString("%1 = %2").arg(input.name).arg(input.fitted(number));
                QVERIFY2(good(what), qPrintable(what));
            }
        }
        // And every part of it can be shown.
        given.numbers.clear();
        for (const QString &node : recipe->shapes())
            QVERIFY2(makeRecipe(*recipe, given, node).ok(), qPrintable(node));
    }
};

QTEST_GUILESS_MAIN(WornRecipeTests)
#include "wornrecipe_tests.moc"
