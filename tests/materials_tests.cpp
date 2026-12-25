// Several materials on one object (see materialparts.h): in the file, shared,
// through modifiers and recipes, and in versions.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>

#include "attributes.h"
#include "backend.h"
#include "cuts.h"
#include "materialparts.h"
#include "meshes.h"
#include "modifiers.h"
#include "recipe.h"
#include "scenediff.h"
#include "scenefile.h"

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
