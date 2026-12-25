// Several materials on one object (see materialparts.h): in the file, shared,
// through modifiers and recipes, and in versions.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include "attributes.h"
#include "backend.h"
#include "texcoords.h"
#include "cuts.h"
#include "describe.h"
#include "materialparts.h"
#include "meshes.h"
#include "meshshape.h"
#include "modifiers.h"
#include "picking.h"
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

QString apply(Backend &scene, const char *ops, QJsonArray *results = nullptr) {
    QJsonArray made;
    QString why;
    int failedAt = -1;
    applyOps(scene, QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"')).array(), &made, &why, &failedAt);
    if (results)
        *results = made;
    return why;
}
const SceneObject &named(const Backend &scene, const QString &name) {
    for (const SceneObject &object : scene.storedObjects())
        if (object.name == name)
            return object;
    qFatal("No object named %s", qPrintable(name));
}
// How much of the surface wears each colour, by its name.
QMap<QString, double> areas(const SceneObject &object) {
    QMap<QString, double> sums;
    const PolyMesh mesh = evaluatedMesh(object);
    const QVector<MaterialPart> parts = shownParts(object);
    const QVector<int> worn = partOfFaces(mesh, parts.size());
    for (int f = 0; f < mesh.faces.size(); ++f) {
        QVector3D sum;
        const Face face = std::as_const(mesh.faces)[f];
        for (qsizetype c = 1; c + 1 < face.size(); ++c)
            sum += QVector3D::crossProduct(mesh.vertices[face[c]] - mesh.vertices[face[0]], mesh.vertices[face[c + 1]] - mesh.vertices[face[0]]);
        const int part = worn.value(f);
        sums[(part == 0 ? object.color : parts[part - 1].color).name()] += double(sum.length()) / 2;
    }
    for (double &sum : sums)
        sum = std::round(sum * 1000) / 1000;
    return sums;
}
using Areas = QMap<QString, double>;
QStringList names(const SceneObject &object) {
    QStringList list;
    for (const MaterialPart &one : shownParts(object))
        list << one.name;
    return list;
}
// A green body with a red knob half in its right side, whose top is blue.
const char *bodyAndKnob = "[{'op':'add','kind':'cube','name':'Body','color':'#00ff00'},"
                          " {'op':'add','kind':'cube','name':'Knob','color':'#ff0000','scale':[0.5,0.5,0.5],'position':[0.5,0,0]},"
                          " {'op':'paint','object':'Knob','material':'Cap','color':'#0000ff','faces':'top'}]";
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

    void aUnionKeepsBothsMaterials() {
        // 6 less the quarter the knob covers; its end, and three sides of
        // half its length, and its top.
        const Areas all{{"#00ff00", 5.75}, {"#ff0000", 0.625}, {"#0000ff", 0.125}};
        Backend live, baked;
        QCOMPARE(apply(live, bodyAndKnob), QString());
        QCOMPARE(apply(baked, bodyAndKnob), QString());
        QCOMPARE(apply(live, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union','live':true}]"), QString());
        QCOMPARE(apply(baked, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union'}]"), QString());
        QCOMPARE(areas(named(live, "Body")), all);
        QCOMPARE(areas(named(baked, "Body")), all);
        QCOMPARE(names(named(live, "Body")), (QStringList{"Knob", "Cap"}));
        QVERIFY(named(live, "Body").parts.isEmpty());
        QCOMPARE(named(baked, "Body").parts, shownParts(named(live, "Body")));
        const PolyMesh shown = evaluatedMesh(named(live, "Body"));
        QCOMPARE(named(baked, "Body").mesh, shown);
        // Baked later, it is the same.
        const int id = named(live, "Body").id;
        QVERIFY(live.applyModifier(id, 0));
        QCOMPARE(named(live, "Body").mesh, shown);
        QCOMPARE(named(live, "Body").parts, named(baked, "Body").parts);
        QCOMPARE(live.count(), 1);
        live.undo();
        QVERIFY(named(live, "Body").parts.isEmpty());
        QCOMPARE(areas(named(live, "Body")), all);
        // The shape with its materials is one step, and the knob's going another.
        baked.undo();
        QCOMPARE(baked.count(), 2);
        baked.undo();
        QVERIFY(named(baked, "Body").parts.isEmpty());
        QCOMPARE(areas(named(baked, "Body")), (Areas{{"#00ff00", 6}}));
        baked.redo();
        baked.redo();
        QCOMPARE(areas(named(baked, "Body")), all);
    }

    void theWindowJoinsTheSame() {
        Backend scene;
        apply(scene, bodyAndKnob);
        scene.select(named(scene, "Body").id);
        scene.selectObjects({named(scene, "Knob").id, named(scene, "Body").id});
        QCOMPARE(scene.selectedId(), named(scene, "Body").id);
        QVERIFY(scene.combineSelected("union"));
        QCOMPARE(areas(named(scene, "Body")), (Areas{{"#00ff00", 5.75}, {"#ff0000", 0.625}, {"#0000ff", 0.125}}));
        scene.undo();
        QCOMPARE(scene.count(), 2);
        QVERIFY(named(scene, "Body").parts.isEmpty());
    }

    void aCutIsInWhicheverIsAskedFor() {
        for (const bool live : {true, false}) {
            const auto cut = [&](const QByteArray &wears, const QByteArray &how = "difference") {
                Backend scene;
                apply(scene, bodyAndKnob);
                const QByteArray op = "[{'op':'boolean','object':'Body','with':['Knob'],'how':'" + how + "'" + wears + (live ? ",'live':true}]" : "}]");
                const QString why = apply(scene, op.constData());
                if (!why.isEmpty())
                    qWarning().noquote() << why;
                return areas(named(scene, "Body"));
            };
            QCOMPARE(cut(""), (Areas{{"#00ff00", 6.5}}));
            QCOMPARE(cut(",'wears':'own'"), (Areas{{"#00ff00", 6.5}}));
            QCOMPARE(cut(",'wears':'other'"), (Areas{{"#00ff00", 5.75}, {"#ff0000", 0.625}, {"#0000ff", 0.125}}));
            QCOMPARE(cut(",'wears':'own'", "union"), (Areas{{"#00ff00", 6.5}}));
            QCOMPARE(cut("", "intersection"), (Areas{{"#00ff00", 1}}));
            QCOMPARE(cut(",'wears':'other'", "intersection"), (Areas{{"#00ff00", 0.25}, {"#ff0000", 0.625}, {"#0000ff", 0.125}}));
        }
        Backend scene;
        apply(scene, bodyAndKnob);
        QVERIFY(apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'wears':'red'}]").contains("own or other"));
        QCOMPARE(apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'live':true},{'op':'modifier','object':'Body','index':0,'wears':'other'}]"), QString());
        QVector<SceneObject> read;
        SceneError error;
        QVERIFY(sceneFromJson(scene.sceneData({}), &read, &error));
        QCOMPARE(read[0].modifiers, named(scene, "Body").modifiers);
        QCOMPARE(areas(read[0]).size(), 3);
        scene.setBooleanBrings(named(scene, "Body").id, 0, false);
        QVERIFY(!scene.sceneData({}).contains("wears"));
        QCOMPARE(areas(named(scene, "Body")).size(), 1);
    }

    // Flush faces are joined into one only where they are of one material.
    void aFlushSeamStays() {
        const char *bars = "[{'op':'add','kind':'cube','name':'A','color':'#00ff00'},"
                           " {'op':'add','kind':'cube','name':'B','color':'%1','position':[0.75,0,0]},"
                           " {'op':'boolean','object':'A','with':['B'],'how':'union','live':true}]";
        Backend scene;
        QCOMPARE(apply(scene, QByteArray(bars).replace("%1", "#ff0000").constData()), QString());
        QCOMPARE(areas(named(scene, "A")), (Areas{{"#00ff00", 5}, {"#ff0000", 4}}));
        QCOMPARE(evaluatedMesh(named(scene, "A")).faces.size(), 10);
        QVERIFY(isClosedMesh(evaluatedMesh(named(scene, "A"))));
        // The same look is the same material, and nothing is as it wasn't.
        apply(scene, "[{'op':'set','object':'B','color':'#00ff00'}]");
        QCOMPARE(evaluatedMesh(named(scene, "A")).faces.size(), 6);
        QVERIFY(shownParts(named(scene, "A")).isEmpty());
        QVERIFY(evaluatedMesh(named(scene, "A")).attributes.isEmpty());
        // Its own colour changed, they are two again.
        apply(scene, "[{'op':'set','object':'A','color':'#0000ff'}]");
        QCOMPARE(areas(named(scene, "A")), (Areas{{"#0000ff", 5}, {"#00ff00", 4}}));
        QCOMPARE(names(named(scene, "A")), QStringList{"B"});

        // One that lies flat on a top of two materials, all but touching it,
        // leaves both of them where they were.
        for (const float gap : {0.0f, 2e-7f, -2e-7f, 1e-6f}) {
            SceneObject slab, box;
            slab.mesh = makePrimitive("cube");
            slab.color = QColor("#00ff00"), slab.parts = {part("Half", "#0000ff")};
            const ShapeResult halves = loopCut(slab.mesh, makeEdge(slab.mesh.faces[4][0], slab.mesh.faces[4][1]), 1);
            QVERIFY(halves.ok());
            slab.mesh = halves.mesh;
            for (int f = 0; f < slab.mesh.faces.size(); ++f)
                if (faceCenter(slab.mesh, f).x() + faceCenter(slab.mesh, f).z() > 0.1f)
                    setPartOfFaces(&slab.mesh, {f}, 1);
            slab.key = "a", slab.kind = "cube", slab.id = 1, slab.name = "Slab";
            box = slab;
            box.mesh = makePrimitive("cube"), box.parts.clear(), box.color = QColor("#ff0000");
            box.key = "b", box.id = 2, box.name = "Box", box.scale = {0.25f, 1, 0.25f}, box.position = {0.3f, 1 + gap, 0.3f};
            Modifier join;
            join.type = Modifier::Boolean, join.how = BooleanKind::Union, join.with = "b";
            slab.modifiers = {join};
            const Areas was = areas([&] { SceneObject bare = slab; bare.modifiers.clear(); return bare; }());
            QVector<SceneObject> objects{slab, box};
            settleCuts(&objects);
            QCOMPARE(modifierTroubles(objects[0]).value(0), ModifierTrouble::None);
            const Areas now = areas(objects[0]);
            QVERIFY(std::abs(now.value("#ff0000") - 1.0625) < 0.0011);
            QCOMPARE(now.value("#00ff00"), was.value("#00ff00"));
            QVERIFY(std::abs(now.value("#0000ff") - was.value("#0000ff") + 0.0625) < 0.0011);
        }
    }

    void namesThatClash() {
        Backend scene;
        apply(scene, "[{'op':'add','kind':'cube','name':'Table','color':'#ffffff'},{'op':'paint','object':'Table','material':'Legs','color':'#111111','faces':'top'},"
                     " {'op':'add','kind':'cube','name':'B','color':'#ffffff','position':[0.9,0.1,0.1]},{'op':'paint','object':'B','material':'Legs','color':'#222222','faces':'top'},"
                     " {'op':'add','kind':'cube','name':'C','color':'#333333','position':[-0.9,0.2,0.2]},{'op':'paint','object':'C','material':'Legs','color':'#111111','faces':'top'},"
                     " {'op':'add','kind':'cube','name':'D','color':'#333333','position':[0.1,0.3,0.9]},{'op':'paint','object':'D','material':'Legs','color':'#222222','faces':'top'},"
                     " {'op':'boolean','object':'Table','with':['B','C','D'],'how':'union'}]");
        QCOMPARE(names(named(scene, "Table")), (QStringList{"Legs", "Legs 2", "C"}));
        QCOMPARE(named(scene, "Table").parts[1].color, QColor("#222222"));
    }

    // What no face is left of doesn't come, and more than there is room for is refused.
    void onlyWhatIsSeenComes() {
        Backend scene;
        apply(scene, bodyAndKnob);
        const int knob = named(scene, "Knob").id, body = named(scene, "Body").id;
        // The left side is inside the body.
        QVERIFY(scene.paint(knob, "Hidden", {}, {3}));
        apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union','live':true}]");
        QCOMPARE(names(named(scene, "Body")), (QStringList{"Knob", "Cap"}));
        for (int i = 0; i < maxMaterialParts - 1; ++i)
            QVERIFY(scene.paint(body, QString("P%1").arg(i), [i](MaterialPart &one) { one.color = QColor(i, 0, 9); }, {}));
        QCOMPARE(modifierTroubles(named(scene, "Body")).value(0), ModifierTrouble::Crowded);
        QCOMPARE(evaluatedMesh(named(scene, "Body")), named(scene, "Body").mesh);
        apply(scene, "[{'op':'modifier','object':'Body','index':0,'remove':true}]");
        QVERIFY(apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union'}]").contains("64"));
        QCOMPARE(scene.count(), 2);
        scene.removePart(body, "P0");
        QCOMPARE(apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union'}]"), QString());
        QCOMPARE(named(scene, "Body").parts.size(), maxMaterialParts);
    }

    // A number that named nothing isn't taken for what comes.
    void strayNumbersStayStray() {
        Backend scene;
        apply(scene, bodyAndKnob);
        PolyMesh mesh = named(scene, "Body").mesh;
        setPartOfFaces(&mesh, {0}, 1);
        scene.setMesh(named(scene, "Body").id, mesh);
        apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union'}]");
        QCOMPARE(areas(named(scene, "Body")), (Areas{{"#00ff00", 5.75}, {"#ff0000", 0.625}, {"#0000ff", 0.125}}));
    }

    void aLiveJoinFollowsTheOther() {
        Backend scene;
        apply(scene, bodyAndKnob);
        apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union','live':true}]");
        const PolyMesh was = evaluatedMesh(named(scene, "Body"));
        apply(scene, "[{'op':'set','object':'Knob','color':'#ffff00'}]");
        QCOMPARE(areas(named(scene, "Body")).value("#ffff00"), 0.625);
        // Only the colour is new, so the solids weren't joined again.
        QCOMPARE(evaluatedMesh(named(scene, "Body")).vertices.constData(), was.vertices.constData());
        const QString why = apply(scene, "[{'op':'paint','object':'Body','material':'Knob','color':'#123456'}]");
        QVERIFY2(why.contains("change it there"), qPrintable(why));
        QVERIFY(apply(scene, "[{'op':'paint','object':'Body','material':'Knob','remove':true}]").contains("change it there"));
        // A material of the object's own comes before them.
        QCOMPARE(apply(scene, "[{'op':'paint','object':'Body','material':'Lid','color':'#123456','faces':'top'}]"), QString());
        QCOMPARE(names(named(scene, "Body")), (QStringList{"Lid", "Knob", "Cap"}));
        QCOMPARE(areas(named(scene, "Body")), (Areas{{"#00ff00", 4.75}, {"#123456", 1}, {"#ffff00", 0.625}, {"#0000ff", 0.125}}));
        const QJsonArray objects = describeScene(scene.storedObjects(), {}, 1, "box.omablend", {}).value("objects").toArray();
        const QJsonArray materials = objects[0].toObject().value("materials").toArray();
        QCOMPARE(materials.size(), 4);
        QCOMPARE(materials[2].toObject().value("joinedFrom").toString(), QString("Knob"));
        QVERIFY(!materials[2].toObject().contains("fromRecipe"));
        QVERIFY(!materials[1].toObject().contains("joinedFrom"));
        // The window chooses it on the knob, not here.
        scene.select(named(scene, "Body").id);
        scene.setMaterialPart("Knob");
        QCOMPARE(scene.materialPart(), QString());
        scene.setMaterialPart("Lid");
        QCOMPARE(scene.materialPart(), QString("Lid"));
    }

    void aKeyedColourIsFollowed() {
        Backend scene;
        apply(scene, bodyAndKnob);
        apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union','live':true},"
                     " {'op':'key','object':'Knob','channel':'color','keys':[{'frame':1,'value':'#ff0000'},{'frame':11,'value':'#00ff00','ease':'linear'}]}]");
        const QVector<SceneObject> first = scene.shownAt(1), last = scene.shownAt(11);
        QCOMPARE(areas(first[0]).value("#ff0000"), 0.625);
        // By then it is as green as the body.
        QCOMPARE(areas(last[0]), (Areas{{"#00ff00", 6.375}, {"#0000ff", 0.125}}));
        QCOMPARE(names(last[0]), QStringList{"Cap"});
        scene.setCurrentFrame(6);
        QCOMPARE(shownParts(scene.objects()[0]).first().color, scene.objects()[1].color);
    }

    // The mesh's numbers are only for those that share the material as well.
    void whatSharesTheMesh() {
        Backend scene;
        apply(scene, bodyAndKnob);
        apply(scene, "[{'op':'duplicate','object':'Body','name':'Twin','offset':[5,0,0],'linked':true},"
                     " {'op':'duplicate','object':'Body','name':'Other','offset':[10,0,0]},"
                     " {'op':'link','object':'Other','to':'Body','share':'mesh'},{'op':'set','object':'Other','color':'#777777'}]");
        QCOMPARE(named(scene, "Other").meshId, named(scene, "Body").meshId);
        QJsonArray results;
        QCOMPARE(apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union'}]", &results), QString());
        QCOMPARE(results[0].toObject().value("noLongerShares").toArray(), QJsonArray{"Body"});
        const Areas all{{"#00ff00", 5.75}, {"#ff0000", 0.625}, {"#0000ff", 0.125}};
        QCOMPARE(areas(named(scene, "Body")), all);
        QCOMPARE(areas(named(scene, "Twin")), all);
        QCOMPARE(named(scene, "Twin").meshId, named(scene, "Body").meshId);
        QCOMPARE(areas(named(scene, "Other")), (Areas{{"#777777", 6}}));
        scene.undo();
        scene.undo();
        QCOMPARE(areas(named(scene, "Twin")), (Areas{{"#00ff00", 6}}));
    }

    // Coordinates one of them has don't take the other's texture away.
    void texturesLieAsTheyDid() {
        for (const bool knobHas : {true, false}) {
            Backend scene;
            apply(scene, bodyAndKnob);
            apply(scene, "[{'op':'set','object':'Body','texture':{'image':'builtin:wood','size':2}},{'op':'set','object':'Knob','texture':{'image':'builtin:brick','size':0.5}}]");
            QCOMPARE(apply(scene, knobHas ? "[{'op':'unwrap','object':'Knob'}]" : "[{'op':'unwrap','object':'Body'}]"), QString());
            QCOMPARE(apply(scene, "[{'op':'boolean','object':'Body','with':['Knob'],'how':'union'}]"), QString());
            const SceneObject body = named(scene, "Body");
            QVERIFY(ownTextureCoordinates(body.mesh));
            const QVector<int> worn = partOfFaces(body.mesh, body.parts.size());
            const auto laid = textureCoordinates(body.mesh, TextureMapping());
            for (int f = 0; f < laid.size(); ++f) {
                if (worn.value(f) == 2)
                    continue;
                // Spread over the face rather than all at one place.
                double area = 0;
                for (qsizetype c = 1; c + 1 < laid[f].size(); ++c) {
                    const QVector2D a = laid[f][c] - laid[f][0], b = laid[f][c + 1] - laid[f][0];
                    area += double(a.x() * b.y() - a.y() * b.x()) / 2;
                }
                QVERIFY2(std::abs(area) > 1e-4, qPrintable(QString::number(f)));
            }
        }
    }
};

QTEST_MAIN(MaterialsTests)
#include "materials_tests.moc"
