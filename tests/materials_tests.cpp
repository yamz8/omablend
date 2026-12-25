// Several materials on one object (see materialparts.h): in the file, shared,
// through modifiers and recipes, and in versions.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "materialparts.h"
#include "meshes.h"
#include "modifiers.h"
#include "recipe.h"
#include "scenediff.h"
#include "scenefile.h"
#include "sceneops.h"

namespace {
MaterialPart part(const QString &name, const char *color, float metallic = 0) {
    MaterialPart made;
    made.name = name;
    made.color = QColor(color);
    made.material.metallic = metallic;
    return made;
}
// A cube whose first face is glass and second is metal.
SceneObject cube() {
    SceneObject object;
    object.id = 1;
    object.key = "a", object.meshId = "m", object.materialId = "s";
    object.name = "Box";
    object.kind = "cube";
    object.mesh = makePrimitive("cube");
    object.parts = {part("Glass", "#aaccff"), part("Metal", "#888888", 1)};
    setPartOfFaces(&object.mesh, {0}, 1);
    setPartOfFaces(&object.mesh, {1}, 2);
    return object;
}
std::shared_ptr<const Recipe> table() {
    QString why;
    const auto recipe = Recipe::read(QJsonDocument::fromJson(QByteArray(
        "{'name':'Table','materials':{'Wood':{'color':'#8a5a3c','roughness':0.5,'texture':{'image':'builtin:wood'}},'Steel':{'color':'#999999','metallic':1}},"
        "'nodes':{'top':{'node':'cube','size':[2,0.1,1]},'leg':{'node':'cube','size':[0.1,1,0.1],'at':[0,-0.5,0]},"
        "'wood':{'node':'paint','of':'top','material':'Wood'},'steel':{'node':'paint','of':'leg','material':'Steel'},"
        "'legs':{'node':'copy','of':'steel','on':'places'},'places':{'node':'places','count':3,'at':['index * 0.5 - 0.5',0,0]},"
        "'table':{'node':'join','of':['wood','legs']}},'result':'table'}").replace('\'', '"')).object(), &why);
    if (!recipe)
        qWarning().noquote() << why;
    return recipe;
}
} // namespace

class MaterialsTests : public QObject {
    Q_OBJECT

private slots:
    void facesWearParts() {
        const SceneObject box = cube();
        QCOMPARE(partOfFaces(box.mesh, 2), (QVector<int>{1, 2, 0, 0, 0, 0}));
        // A number past the last part is the object's own.
        QCOMPARE(partOfFaces(box.mesh, 1), (QVector<int>{1, 0, 0, 0, 0, 0}));
        QCOMPARE(partOfFaces(box.mesh, 0), QVector<int>());
        PolyMesh mesh = box.mesh;
        setPartOfFaces(&mesh, {0, 1}, 0);
        QCOMPARE(mesh, makePrimitive("cube"));
    }

    // What an agent does with them.
    void paintingFaces() {
        Backend backend;
        const auto apply = [&](const char *ops) {
            QJsonArray results;
            QString error;
            int at = -1;
            Backend copy;
            copy.startFrom(backend);
            if (!applyOps(copy, QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"')).array(), &results, &error, &at))
                return error;
            backend.takeFrom(copy, 1);
            return QString();
        };
        QCOMPARE(apply("[{'op':'add','kind':'cube','name':'Table','color':'#112233'},"
                       "{'op':'paint','object':'Table','material':'Top','faces':'top','color':'#aa5522','clearcoat':1,'texture':{'image':'builtin:wood'}},"
                       "{'op':'paint','object':'Table','material':'Feet','faces':[5],'metallic':1}]"), QString());
        const auto table = [&]() -> const SceneObject & { return backend.objects().first(); };
        QCOMPARE(table().parts.size(), 2);
        QCOMPARE(table().parts[0].name, QString("Top"));
        QCOMPARE(table().parts[0].color, QColor("#aa5522"));
        QCOMPARE(table().parts[0].material.layers.clearcoat, 1.0f);
        QCOMPARE(table().parts[0].material.texture.image, QString("builtin:wood"));
        QCOMPARE(partOfFaces(table().mesh, 2), (QVector<int>{0, 0, 0, 0, 1, 2}));
        QCOMPARE(table().color, QColor("#112233"));
        // Only what is given changes, and one batch is one step.
        QCOMPARE(apply("[{'op':'paint','object':'Table','material':'Top','roughness':0.2,'texture':null,'rename':'Slab'}]"), QString());
        QCOMPARE(table().parts[0].name, QString("Slab"));
        QCOMPARE(table().parts[0].color, QColor("#aa5522"));
        QVERIFY(!table().parts[0].material.texture.isSet());
        backend.undo();
        QCOMPARE(table().parts[0].name, QString("Top"));

        // A copy that shares the material and has a mesh of its own, and one
        // that shares the mesh and has a material of its own.
        QCOMPARE(apply("[{'op':'duplicate','object':'Table','name':'Like','linked':true},{'op':'unlink','object':'Like','share':'mesh'},"
                       "{'op':'duplicate','object':'Table','name':'Shape','linked':true},{'op':'unlink','object':'Shape','share':'material'}]"), QString());
        QCOMPARE(apply("[{'op':'paint','object':'Table','material':'Top','remove':true}]"), QString());
        QCOMPARE(partOfFaces(backend.objects()[0].mesh, 1), (QVector<int>{0, 0, 0, 0, 0, 1}));
        QCOMPARE(backend.objects()[1].parts.size(), 1);
        QCOMPARE(partOfFaces(backend.objects()[1].mesh, 1), (QVector<int>{0, 0, 0, 0, 0, 1}));
        QCOMPARE(backend.objects()[2].parts.size(), 2);
        QCOMPARE(partOfFaces(backend.objects()[2].mesh, 2), (QVector<int>{0, 0, 0, 0, 1, 2}));

        QCOMPARE(apply("[{'op':'paint','object':'Table','material':null,'faces':'all'}]"), QString());
        QVERIFY(partOfFaces(table().mesh, 1).isEmpty());
        for (const auto &[op, why] : {std::pair{"'faces':'top'", "paint needs \"material\""}, {"'material':null,'color':'#ffffff'", "which set changes"},
                                      {"'material':null", "changes nothing"}, {"'material':'Nope','remove':true", "it has no material \"Nope\"; it has Feet"},
                                      {"'material':'Feet','remove':true,'color':'#ffffff'", "nothing else"}, {"'material':' '", "material: a part's name"},
                                      {"'material':'Feet','metallic':3", "metallic"}, {"'material':'Feet','faces':[9]", "isn't one of them"},
                                      {"'material':'Feet','shading':'flat'", "shading"}}) {
            const QString said = apply(qPrintable(QString("[{'op':'paint','object':'Table',%1}]").arg(op)));
            QVERIFY2(said.contains(why), qPrintable(QString(op) + " -> " + said));
        }
    }

    // One a recipe brings is taken over, and given back when removed.
    void paintingOverARecipe() {
        Backend backend;
        SceneObject object = cube();
        object.parts.clear();
        object.mesh = makePrimitive("cube");
        Modifier modifier;
        modifier.type = Modifier::Type::Recipe;
        modifier.recipe = table();
        object.modifiers << modifier;
        backend.addObjects({object});
        const int id = backend.objects().first().id;
        QVERIFY(backend.paint(id, "Wood", [](MaterialPart &part) { part.color = QColor("#000001"); }, {}));
        QCOMPARE(backend.objects().first().parts.size(), 1);
        QCOMPARE(backend.objects().first().parts.first().material.roughness, 0.5f);
        const QVector<MaterialPart> shown = shownParts(backend.objects().first());
        QCOMPARE(shown.size(), 2);
        QCOMPARE(shown[partNamed(shown, "Wood")].color, QColor("#000001"));
        QVERIFY(backend.removePart(id, "Wood"));
        QVERIFY(!backend.removePart(id, "Wood"));
        const QVector<MaterialPart> after = shownParts(backend.objects().first());
        QCOMPARE(after[partNamed(after, "Wood")].color, QColor("#8a5a3c"));
    }

    void describeNamesThem() {
        SceneObject box = cube();
        const auto told = [&] { return describeScene({box}, {}, 1, "box.omablend", {}); };
        const QJsonArray materials = told()["objects"][0]["materials"].toArray();
        QCOMPARE(materials.size(), 3);
        QVERIFY(materials[0]["name"].isNull());
        QCOMPARE(materials[0]["faces"].toInt(), 4);
        QCOMPARE(materials[1]["name"].toString(), QString("Glass"));
        QCOMPARE(materials[1]["faces"].toInt(), 1);
        const auto warned = [&] {
            for (const QJsonValue &one : told()["warnings"].toArray())
                if (one["code"].toString() == "no-such-material")
                    return true;
            return false;
        };
        QVERIFY(!warned());
        box.parts.removeLast();
        QVERIFY(warned());
    }

    void theFileKeepsThem() {
        SceneObject box = cube(), other = cube();
        other.id = 2, other.key = "b", other.meshId = "n";
        for (const bool shared : {true, false}) {
            other.materialId = shared ? "s" : "t";
            const QByteArray data = sceneToJson({box, other});
            QCOMPARE(data.count("\"Glass\""), shared ? 1 : 2);
            QVector<SceneObject> read;
            SceneError error;
            QVERIFY(sceneFromJson(data, &read, &error));
            QCOMPARE(read.size(), 2);
            for (const SceneObject &object : std::as_const(read)) {
                QCOMPARE(object.parts, box.parts);
                QCOMPARE(partOfFaces(object.mesh, 2), partOfFaces(box.mesh, 2));
            }
        }
    }

    void aWrongPartIsRefused() {
        const QByteArray good = sceneToJson({cube()});
        const auto refused = [&](const char *from, const char *to) {
            QByteArray data = good;
            data.replace(from, to);
            QVector<SceneObject> read;
            SceneError error;
            if (data == good || sceneFromJson(data, &read, &error))
                return QString();
            return error.args.value(1);
        };
        QCOMPARE(refused("\"Metal\"", "\"Glass\""), QString("parts[1].name"));
        QCOMPARE(refused("\"Metal\"", "\"\""), QString("parts[1].name"));
        QCOMPARE(refused("\"metallic\": 1", "\"metallic\": 7"), QString("parts[1].metallic"));
        QCOMPARE(refused("\"metallic\": 1", "\"shading\": \"flat\""), QString("parts[1].shading"));
    }

    void aSurfaceIsCutUpByWhatItWears() {
        const SceneObject box = cube();
        const WornMaterials worn = wornMaterials(box);
        QCOMPARE(worn.list.size(), 3);
        QCOMPARE(worn.list[0].part, 0);
        QCOMPARE(worn.list[2].name, QString("Metal"));
        const Mesh whole = triangulate(box.mesh, Shading::Smooth);
        qsizetype triangles = 0;
        for (const WornMaterial &one : worn.list) {
            const Mesh piece = trianglesOfPart(whole, worn.ofFaces, one.part);
            triangles += piece.faceOf.size();
            // Its normals are the whole's, seam or no seam.
            for (qsizetype i = 0; i < piece.positions.size(); ++i) {
                bool found = false;
                for (qsizetype j = 0; j < whole.positions.size(); ++j)
                    found = found || (whole.positions[j] == piece.positions[i] && whole.normals[j] == piece.normals[i]);
                QVERIFY(found);
            }
        }
        QCOMPARE(triangles, whole.faceOf.size());
        // One worn by every face leaves one material and nothing to cut.
        SceneObject all = box;
        setPartOfFaces(&all.mesh, {0, 1, 2, 3, 4, 5}, 2);
        QCOMPARE(wornMaterials(all).list.size(), 1);
        QCOMPARE(wornMaterials(all).list[0].name, QString("Metal"));
        QVERIFY(wornMaterials(all).ofFaces.isEmpty());
    }

    void modifiersCarryThem() {
        SceneObject box = cube();
        Modifier twice;
        twice.type = Modifier::Array;
        twice.count = 2;
        twice.offset = {2, 0, 0};
        box.modifiers = {twice};
        QCOMPARE(partOfFaces(evaluatedMesh(box), 2), (QVector<int>{1, 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0}));
    }

    void aRecipeBringsItsOwn() {
        const auto recipe = table();
        QVERIFY(recipe);
        QString why;
        const auto again = Recipe::read(recipe->toJson(), &why);
        QVERIFY2(again && *again == *recipe, qPrintable(why));
        SceneObject object;
        object.kind = "cube";
        object.mesh = makePrimitive("cube");
        Modifier wear;
        wear.type = Modifier::Recipe;
        wear.recipe = recipe;
        object.modifiers = {wear};
        QVector<MaterialPart> parts = shownParts(object);
        QCOMPARE(parts.size(), 2);
        const auto count = [&](const QString &name) {
            const QVector<int> worn = partOfFaces(evaluatedMesh(object), shownParts(object).size());
            return worn.count(partNamed(shownParts(object), name) + 1);
        };
        QCOMPARE(count("Wood"), 6);
        QCOMPARE(count("Steel"), 18);
        // One of its own by that name takes the recipe's place.
        object.parts = {part("Other", "#000000"), part("Steel", "#ff0000")};
        parts = shownParts(object);
        QCOMPARE(parts.size(), 3);
        QCOMPARE(parts[1].color, QColor("#ff0000"));
        QCOMPARE(count("Steel"), 18);
        QCOMPARE(count("Other"), 0);
    }

    void aRecipeSaysWhatIsWrong() {
        QJsonObject json = table()->toJson();
        const auto why = [&](const QJsonObject &from) {
            QString said;
            return Recipe::read(from, &said) ? QString() : said;
        };
        QJsonObject none = json;
        none.remove("materials");
        QVERIFY(why(none).contains("materials"));
        QJsonObject file = json;
        file.insert("materials", QJsonObject{{"Wood", QJsonObject{{"color", "#ffffff"}, {"texture", QJsonObject{{"image", "oak.png"}}}}},
                                             {"Steel", QJsonObject{{"color", "#ffffff"}}}});
        QVERIFY(why(file).contains("builtin"));
    }

    // What cuts it has materials of its own, whose numbers mean nothing here.
    void aCutterKeepsItsNumbersToItself() {
        SceneObject box = cube(), cutter = cube();
        box.parts.clear();
        box.mesh = makePrimitive("cube");
        box.parts = {part("Red", "#ff0000")};
        cutter.id = 2, cutter.key = "b", cutter.position = {0.5f, 0.5f, 0.5f};
        Modifier cut;
        cut.type = Modifier::Boolean;
        cut.with = "b";
        box.modifiers = {cut};
        QVector<SceneObject> objects{box, cutter};
        settleCuts(&objects);
        QCOMPARE(modifierTroubles(objects[0]).value(0), ModifierTrouble::None);
        QCOMPARE(partOfFaces(evaluatedMesh(objects[0]), 1), QVector<int>());
    }

    // The faces' numbers are the mesh's, which two of different materials may
    // share: painting the one leaves the other as it was.
    void paintingLeavesThoseThatShareTheMeshAlone() {
        Backend scene;
        const int c = scene.add("cube"), e = scene.add("cube"), twin = scene.add("cube");
        const auto object = [&](int id) { return scene.storedObjects()[scene.rowOf(id)]; };
        const auto red = [](MaterialPart &made) { made.color = QColor("#ff0000"); };
        const auto blue = [](MaterialPart &made) { made.color = QColor("#0000ff"); };
        QVERIFY(scene.paint(c, "Top", red, {4}));
        scene.link({e}, c, true, false);
        scene.link({twin}, e, true, true);
        QCOMPARE(object(e).meshId, object(c).meshId);
        QCOMPARE(object(twin).materialId, object(e).materialId);

        QVERIFY(scene.paint(e, "Mine", blue, {0}));
        QCOMPARE(partOfFaces(object(c).mesh, 6), (QVector<int>{0, 0, 0, 0, 1, 0}));
        // Only what was asked for is blue: the red one's top is no part of it.
        QCOMPARE(partOfFaces(object(e).mesh, 6), (QVector<int>{1, 0, 0, 0, 0, 0}));
        QVERIFY(object(e).meshId != object(c).meshId);
        // One that shares both goes with it.
        QCOMPARE(object(twin).meshId, object(e).meshId);
        QCOMPARE(object(twin).mesh, object(e).mesh);
        QCOMPARE(object(twin).parts, object(e).parts);
        scene.undo();
        QCOMPARE(object(e).meshId, object(c).meshId);
        QCOMPARE(partOfFaces(object(e).mesh, 6), (QVector<int>{0, 0, 0, 0, 1, 0}));

        // Changing how a part looks touches no faces, and parts nothing.
        QVERIFY(scene.paint(c, "Top", blue, {}));
        QCOMPARE(object(e).meshId, object(c).meshId);
    }

    void aBakedRecipeLeavesThem() {
        Backend scene;
        const int id = scene.add("cube", {0, 0, 0});
        QVERIFY(scene.addRecipe(id, table()) >= 0);
        QVERIFY(scene.applyModifier(id, 0));
        const SceneObject &object = scene.storedObjects().first();
        QCOMPARE(object.parts.size(), 2);
        QCOMPARE(partOfFaces(object.mesh, 2).count(partNamed(object.parts, "Wood") + 1), 6);
    }
};

QTEST_MAIN(MaterialsTests)
#include "materials_tests.moc"
