#include <QtTest>

#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>

#include "attributes.h"
#include "curve.h"
#include "meshedit.h"
#include "meshshape.h"
#include "modifiers.h"
#include "builtinrecipes.h"
#include "recipe.h"
#include "recipegraph.h"

namespace {
QJsonObject json(const char *text) {
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(text).replace('\'', '"'), &error);
    if (error.error != QJsonParseError::NoError)
        qFatal("%s in %s", qPrintable(error.errorString()), text);
    return document.object();
}

struct Box {
    QVector3D low, high;
};
Box boxOf(const PolyMesh &mesh) {
    Box box{mesh.vertices.value(0), mesh.vertices.value(0)};
    for (const QVector3D &v : mesh.vertices)
        for (int a = 0; a < 3; ++a)
            box.low[a] = std::min(box.low[a], v[a]), box.high[a] = std::max(box.high[a], v[a]);
    return box;
}
bool near(const QVector3D &a, const QVector3D &b, float by = 1e-4f) { return (a - b).length() < by; }

const char *const stairs = R"({'name': 'Stairs', 'about': 'Straight steps',
  'inputs': {'steps': {'value': 8, 'least': 1, 'most': 100, 'whole': true, 'about': 'How many'}, 'rise': 0.2, 'run': 0.3},
  'nodes': {
    'tread': {'node': 'cube', 'size': [1, 0.04, 'run']},
    'places': {'node': 'places', 'count': 'steps', 'at': [0, '(index + 1) * rise - 0.02', 'index * run']},
    'stairs': {'node': 'copy', 'of': 'tread', 'on': 'places'}},
  'result': 'stairs'})";
} // namespace

class RecipeTests : public QObject {
    Q_OBJECT

    // The recipe of these nodes, showing the one called "out".
    static std::shared_ptr<const Recipe> of(const char *nodes, const char *inputs = "{}") {
        QString why;
        const auto recipe = Recipe::read(QJsonObject{{"name", "Test"}, {"inputs", json(inputs)}, {"nodes", json(nodes)}, {"result", "out"}}, &why);
        if (!recipe)
            qWarning().noquote() << why;
        return recipe;
    }
    static RecipeMade make(const char *nodes, const RecipeGiven &given = {}, const char *inputs = "{}") {
        const auto recipe = of(nodes, inputs);
        RecipeMade made;
        if (!recipe)
            made.trouble = "not read";
        else
            made = makeRecipe(*recipe, given);
        if (made.ok() && (!isValidMesh(made.mesh) || !attributesFit(made.mesh)))
            made.trouble = "NOT A VALID MESH";
        return made;
    }

    static std::shared_ptr<const Recipe> stairsRecipe() {
        QString why;
        return Recipe::read(json(stairs), &why);
    }

private slots:
    static PolyMesh threeCubes() {
        return make("{'on': {'node': 'places', 'count': 3, 'at': ['index * 2', 0, 0]}, 'one': {'node': 'cube'}, 'out': {'node': 'copy', 'of': 'one', 'on': 'on'}}").mesh;
    }

    // Each loose piece goes by formulas of its own, about its own middle or foot.
    void partsMoveByThemselves() {
        RecipeGiven given;
        given.base = threeCubes();
        QCOMPARE(given.base.faces.size(), 18);
        const RecipeMade lifted = make("{'out': {'node': 'parts', 'of': 'base', 'move': [0, 'index', 0]}}", given);
        QVERIFY2(lifted.ok(), qPrintable(lifted.trouble));
        for (qsizetype v = 0; v < given.base.vertices.size(); ++v)
            QVERIFY(near(lifted.mesh.vertices[v], given.base.vertices[v] + QVector3D(0, float(v / 8), 0)));
        // Grown from the foot it stands where it stood.
        const Box grown = boxOf(make("{'out': {'node': 'parts', 'of': 'base', 'size': 'if(index == 2, 3, 1)', 'about': 'bottom'}}", given).mesh);
        QVERIFY(near(grown.low, {-0.5f, -0.5f, -1.5f}) && near(grown.high, {5.5f, 2.5f, 1.5f}));
        const Box turned = boxOf(make("{'out': {'node': 'parts', 'of': 'base', 'turn': [0, 'if(x > 3, 45, 0)', 0]}}", given).mesh);
        QVERIFY(near(turned.high, {4 + std::sqrt(0.5f), 0.5f, std::sqrt(0.5f)}));
        // Of no size it is left out, and below 0 its faces still face out.
        QCOMPARE(make("{'out': {'node': 'parts', 'of': 'base', 'size': 'index != 1'}}", given).mesh.faces.size(), 12);
        const PolyMesh over = make("{'out': {'node': 'parts', 'of': 'base', 'size': ['if(index == 1, -1, 1)', 1, 1]}}", given).mesh;
        QCOMPARE(over.faces.size(), 18);
        QVector3D middles[3]{{0, 0, 0}, {2, 0, 0}, {4, 0, 0}};
        for (int f = 0; f < over.faces.size(); ++f) {
            const QVector3D at = faceCenter(over, f);
            QVERIFY(QVector3D::dotProduct(faceNormal(over, f), at - middles[qRound(at.x() / 2)]) > 0);
        }
    }

    // Pieces with one number in the mesh's "letter" are one part, in the order of the numbers.
    void lettersGoTogether() {
        RecipeGiven given;
        given.base = threeCubes();
        QVector<float> letters(18, 2);
        std::fill(letters.begin() + 6, letters.begin() + 12, 1.0f);
        given.base.attributes = {{"letter", AttributeOn::Face, AttributeType::Whole, letters}};
        const char *const lift = "{'out': {'node': 'parts', 'of': 'base', 'by': '%s', 'move': [0, '1 + index', 0]}}";
        const PolyMesh byLetter = make(QByteArray(lift).replace("%s", "letters").constData(), given).mesh;
        QVERIFY(near(byLetter.vertices[0] - given.base.vertices[0], {0, 2, 0}));
        QVERIFY(near(byLetter.vertices[8] - given.base.vertices[8], {0, 1, 0}));
        QVERIFY(near(byLetter.vertices[16] - given.base.vertices[16], {0, 2, 0}));
        const PolyMesh byPiece = make(QByteArray(lift).replace("%s", "pieces").constData(), given).mesh;
        QVERIFY(near(byPiece.vertices[16] - given.base.vertices[16], {0, 3, 0}));
    }

    // Every line goes from a column to one further on, and no two stand in one place.
    void theBoardLaysOutEveryRecipe() {
        for (const QString &name : builtinrecipes::names()) {
            const auto recipe = builtinrecipes::named(name);
            QSet<QPair<int, int>> taken;
            QHash<QString, int> columns;
            for (const recipegraph::Spot &spot : recipegraph::laidOut(*recipe)) {
                QVERIFY2(!taken.contains({spot.column, spot.row}), qPrintable(name + ": " + spot.name));
                taken << qMakePair(spot.column, spot.row);
                columns.insert(spot.name, spot.column);
            }
            QVERIFY(columns.size() >= recipe->nodes.size());
            for (const recipegraph::Line &line : recipegraph::lines(*recipe))
                QVERIFY2(columns.value(line.from, 99) < columns.value(line.to, -1), qPrintable(name + ": " + line.from + " to " + line.to));
        }
    }

    // What is shown of a field, typed back, is the same recipe.
    void everyFieldReadsBackAsTyped() {
        for (const QString &name : builtinrecipes::names()) {
            const auto recipe = builtinrecipes::named(name);
            for (const QVariant &node : recipegraph::shown(*recipe, {}).value("nodes").toList())
                for (const QVariant &one : node.toMap().value("fields").toList()) {
                    const QVariantMap field = one.toMap();
                    if (!field.value("given").toBool())
                        continue;
                    QString why;
                    const auto same = recipegraph::withField(*recipe, node.toMap().value("name").toString(), field.value("name").toString(),
                                                             field.value("texts").toStringList(), &why);
                    QVERIFY2(same, qPrintable(name + ": " + why));
                    QCOMPARE(same->toJson(), recipe->toJson());
                }
        }
    }

    void nodesAreAddedAndTakenAway() {
        QString why, name;
        const auto was = stairsRecipe();
        // Put on what is shown, it is what is shown.
        const auto bevelled = recipegraph::withNode(*was, "bevel", "stairs", &name, &why);
        QVERIFY2(bevelled, qPrintable(why));
        QCOMPARE(name, QString("bevel"));
        QCOMPARE(bevelled->result, QString("bevel"));
        QVERIFY(makeRecipe(*bevelled, {}).ok());
        // Taken away, what it was made of stands in for it.
        QCOMPARE(recipegraph::withoutNode(*bevelled, "bevel", &why)->toJson(), was->toJson());
        // One that is needed isn't taken.
        QVERIFY(!recipegraph::withoutNode(*was, "places", &why));
        QVERIFY2(why.contains("\"stairs\" is made of it"), qPrintable(why));
        QVERIFY(!recipegraph::withoutNode(*was, "nothing", &why));
        // Every kind can be added to a recipe, and it can be made then unless
        // it waits for an object.
        for (const RecipeNodeKind &kind : recipeNodes()) {
            for (const char *from : {"stairs", "places", "base", ""}) {
                const auto made = recipegraph::withNode(*was, kind.name, from, &name, &why);
                QVERIFY2(made, qPrintable(QString("%1 on %2: %3").arg(kind.name, from, why)));
                QVERIFY(made->node(name));
            }
        }
    }

    void numbersAreReadAsTheyAreTyped() {
        QString why;
        const auto recipe = of("{'out': {'node': 'cube', 'size': 2}}", "{}");
        const auto size = [&](const char *typed) {
            why.clear();
            const auto made = recipegraph::withField(*recipe, "out", "size", {typed}, &why);
            return made ? made->node("out")->written.value("size") : QJsonValue();
        };
        QCOMPARE(size("0.5"), QJsonValue(0.5));
        // As Danish writes it; three with commas between them are three.
        QCOMPARE(size("0,5"), QJsonValue(0.5));
        QCOMPARE(size("1, 2, 3"), QJsonValue(QJsonArray{1, 2, 3}));
        // What Qt takes for a number and a file can't hold is refused, and said.
        for (const char *bad : {"nan", "inf", "-inf", "1e999", "2 +"}) {
            QVERIFY2(size(bad).isNull(), bad);
            QVERIFY2(!why.isEmpty(), bad);
        }
    }

    void namesAreChangedWhereverTheyAre() {
        QString why;
        const auto was = stairsRecipe();
        const auto renamed = recipegraph::renamed(*was, "rise", "step_up", &why);
        QVERIFY2(renamed, qPrintable(why));
        QVERIFY(renamed->input("step_up") && !renamed->input("rise"));
        QVERIFY(QJsonDocument(renamed->toJson()).toJson().contains("(index + 1) * step_up - 0.02"));
        QCOMPARE(makeRecipe(*renamed, {}).mesh, makeRecipe(*was, {}).mesh);
        const auto again = recipegraph::renamed(*was, "stairs", "flight", &why);
        QCOMPARE(again->result, QString("flight"));
        QVERIFY(!recipegraph::renamed(*was, "rise", "run", &why));
        QVERIFY(!recipegraph::renamed(*was, "rise", "index", &why));
        // A function of the same letters isn't the name.
        const auto kept = of("{'out': {'node': 'cube', 'size': 'max(maxi, 1) * maxi'}}", "{'maxi': 2}");
        QCOMPARE(recipegraph::renamed(*kept, "maxi", "m", &why)->node("out")->written.value("size").toString(), QString("max(m, 1) * m"));
    }

    void inputsAreChanged() {
        QString why;
        const auto was = stairsRecipe();
        const auto wide = recipegraph::withInput(*was, "width", {{"value", 1.2}}, &why);
        QVERIFY2(wide, qPrintable(why));
        QCOMPARE(wide->input("width")->value, 1.2);
        // Drawn in, its limits take the value along.
        QCOMPARE(recipegraph::withInput(*was, "steps", {{"most", 5}}, &why)->input("steps")->value, 5.0);
        QVERIFY(!recipegraph::withInput(*was, "steps", {{"most", 0}}, &why));
        // Taken away, a number leaves its value in the formulas.
        const auto fixed = recipegraph::withoutInput(*was, "run", &why);
        QVERIFY2(fixed, qPrintable(why));
        QVERIFY(!fixed->input("run"));
        QCOMPARE(makeRecipe(*fixed, {}).mesh, makeRecipe(*was, {}).mesh);
    }

    void fieldsAreChangedOrRefused() {
        QString why;
        const auto was = stairsRecipe();
        const auto wide = recipegraph::withField(*was, "tread", "size", {"1.5, max(0.04, 0.02), run"}, &why);
        QVERIFY2(wide, qPrintable(why));
        QCOMPARE(boxOf(makeRecipe(*wide, {}).mesh).high.x(), 0.75f);
        // Left empty it is as it is by itself.
        QVERIFY(!recipegraph::withField(*wide, "tread", "size", {"", "", ""}, &why)->node("tread")->written.contains("size"));
        QVERIFY(!recipegraph::withField(*was, "tread", "size", {"wide"}, &why));
        QVERIFY(why.contains("there is no number called \"wide\""));
        QVERIFY(!recipegraph::withField(*was, "places", "count", {""}, &why));
        QCOMPARE(recipegraph::choices(*was, "stairs", was->node("stairs")->kind->fields[0]), (QStringList{"base", "tread"}));
        QCOMPARE(recipegraph::choices(*was, "stairs", was->node("stairs")->kind->fields[1]), QStringList{"places"});
    }

    void makesStairs() {
        QString why;
        const auto recipe = Recipe::read(json(stairs), &why);
        QVERIFY2(recipe, qPrintable(why));
        RecipeMade made = makeRecipe(*recipe, {});
        QVERIFY2(made.ok(), qPrintable(made.trouble));
        QCOMPARE(made.mesh.faces.size(), 8 * 6);
        QVERIFY(near(boxOf(made.mesh).high, {0.5f, 1.6f, 7 * 0.3f + 0.15f}));
        // With numbers of its own, brought within the input's limits.
        RecipeGiven given;
        given.numbers = {{"steps", 12.4}, {"rise", 0.1}};
        made = makeRecipe(*recipe, given);
        QCOMPARE(made.mesh.faces.size(), 12 * 6);
        QVERIFY(std::abs(boxOf(made.mesh).high.y() - 1.2f) < 1e-5f);
        given.numbers["steps"] = -5;
        QCOMPARE(makeRecipe(*recipe, given).mesh.faces.size(), 6);
        // Any node that makes a mesh can be shown.
        QCOMPARE(recipe->shapes(), QStringList({"stairs", "tread"}));
        QCOMPARE(makeRecipe(*recipe, {}, "tread").mesh.faces.size(), 6);
        QVERIFY(makeRecipe(*recipe, {}, "places").trouble.contains("no node \"places\""));
    }

    void isWrittenAsItWasRead() {
        QString why;
        const auto recipe = Recipe::read(json(stairs), &why);
        QVERIFY2(recipe, qPrintable(why));
        QCOMPARE(recipe->toJson(), json(stairs));
        const auto again = Recipe::read(recipe->toJson(), &why);
        QVERIFY(again && *again == *recipe);
    }

    void everyKindIsKnownAndExplained() {
        QSet<QString> names;
        for (const RecipeNodeKind &kind : recipeNodes()) {
            QVERIFY2(!names.contains(kind.name) && *kind.about, kind.name);
            names << kind.name;
            for (const RecipeField &field : kind.fields)
                QVERIFY2(*field.about, field.name);
        }
        for (const QString &solid : meshKinds())
            QVERIFY2(names.contains(solid), qPrintable(solid));
    }

    void saysWhatIsWrong_data() {
        QTest::addColumn<QString>("nodes");
        QTest::addColumn<QString>("part");
        const QVector<QPair<const char *, const char *>> all{
            {"{'out': {'node': 'cub'}}", "no kind \"cub\""},
            {"{'out': {}}", "needs \"node\""},
            {"{'out': {'node': 'cube', 'sise': 1}}", "no field \"sise\"; there are size, at"},
            {"{'out': {'node': 'copy', 'on': 'p'}}", "copy needs \"of\""},
            {"{'out': {'node': 'cube', 'size': 'wide'}}", "no number called \"wide\"; there are n"},
            {"{'out': {'node': 'cube', 'size': 'index'}}", "worked out once"},
            {"{'out': {'node': 'cube', 'size': 'thing'}}", "no number called \"thing\""},
            {"{'out': {'node': 'cube', 'size': '1 +'}}", "size: a number or a name is expected"},
            {"{'out': {'node': 'cube', 'size': [1, 2]}}", "[x, y, z]"},
            {"{'out': {'node': 'join', 'of': 'nowhere'}}", "no node \"nowhere\""},
            {"{'out': {'node': 'join', 'of': 'out'}}", "made from itself"},
            {"{'out': {'node': 'join', 'of': 'b'}, 'b': {'node': 'move', 'of': 'out'}}", "made from itself"},
            {"{'out': {'node': 'cube', 'size': 'a'}, 'a': {'node': 'number', 'value': 'a + 1'}}", "made from itself"},
            {"{'out': {'node': 'join', 'of': 'p'}, 'p': {'node': 'grid', 'count': [1, 1, 1], 'step': [1, 1, 1]}}", "\"p\" makes places, and a mesh is needed"},
            {"{'out': {'node': 'copy', 'of': 'base', 'on': 'base'}}", "\"base\" makes a mesh, and places is needed"},
            {"{'out': {'node': 'grid', 'count': [1, 1, 1], 'step': [1, 1, 1]}}", "\"result\" names the node"},
            {"{'out': {'node': 'cube'}, 'index': {'node': 'cube'}}", "nothing else can be called that"},
            {"{'out': {'node': 'cube'}, 'n': {'node': 'cube'}}", "an input of that name"},
            {"{'out': {'node': 'cube'}, 'a b': {'node': 'cube'}}", "can't be a name"},
            {"{'out': {'node': 'object', 'input': 'n'}}", "\"object\": true"},
            {"{'out': {'node': 'boolean', 'of': 'base', 'with': 'base', 'how': 'glue'}}", "one of difference, union, intersection"},
        };
        int n = 0;
        for (const auto &[nodes, part] : all)
            QTest::addRow("%d", n++) << nodes << part;
    }
    void saysWhatIsWrong() {
        QFETCH(QString, nodes);
        QFETCH(QString, part);
        QString why;
        QVERIFY(!Recipe::read(QJsonObject{{"name", "Test"}, {"inputs", json("{'n': 1, 'thing': {'object': true}}")},
                                          {"nodes", json(nodes.toUtf8())}, {"result", "out"}}, &why));
        QVERIFY2(why.contains(part), qPrintable(why));
    }

    void inputsAreChecked() {
        for (const auto &[inputs, part] : QVector<QPair<const char *, const char *>>{
                 {"{'a': {'value': 5, 'most': 3}}", "within its own limits"}, {"{'a': {'value': 1.5, 'whole': true}}", "within its own limits"},
                 {"{'a': {}}", "needs a \"value\""}, {"{'a': 'x'}", "it is a number"}, {"{'a': {'value': 1, 'max': 3}}", "no field \"max\""},
                 {"{'sin': 1}", "can't be a name"}, {"{'a': {'object': true, 'value': 1}}", "an object has no value"}}) {
            QString why;
            QVERIFY(!Recipe::read(QJsonObject{{"name", "T"}, {"inputs", json(inputs)}, {"nodes", json("{'out': {'node': 'cube'}}")}, {"result", "out"}}, &why));
            QVERIFY2(why.contains(part), qPrintable(why));
        }
    }

    void placesAreWhereTheyShouldBe() {
        // A thin post at each, so its box tells where it is.
        const auto across = [](const char *places) {
            const QByteArray nodes = QByteArray("{'post': {'node': 'cube', 'size': [0.002, 0.002, 0.002]}, 'p': ") + places
                + ", 'out': {'node': 'copy', 'of': 'post', 'on': 'p'}}";
            return make(nodes.constData());
        };
        RecipeMade made = across("{'node': 'grid', 'count': [3, 1, 2], 'step': [2, 1, 1]}");
        QCOMPARE(made.mesh.faces.size(), 6 * 6);
        QVERIFY(near(boxOf(made.mesh).low, {-2, 0, -0.5f}, 0.01f) && near(boxOf(made.mesh).high, {2, 0, 0.5f}, 0.01f));
        made = across("{'node': 'grid', 'count': [3, 1, 2], 'step': [2, 1, 1], 'centered': false}");
        QVERIFY(near(boxOf(made.mesh).low, {0, 0, 0}, 0.01f) && near(boxOf(made.mesh).high, {4, 0, 1}, 0.01f));
        made = across("{'node': 'circle', 'count': 4, 'radius': 2}");
        QCOMPARE(made.mesh.faces.size(), 4 * 6);
        QVERIFY(near(boxOf(made.mesh).low, {-2, 0, -2}, 0.01f) && near(boxOf(made.mesh).high, {2, 0, 2}, 0.01f));
        // Part of the way round, both ends have one.
        made = across("{'node': 'circle', 'count': 2, 'radius': 2, 'degrees': 90}");
        QVERIFY(near(boxOf(made.mesh).low, {0, 0, 0}, 0.01f) && near(boxOf(made.mesh).high, {2, 0, 2}, 0.01f));
    }

    void placesOnACircleFaceOut() {
        // A tongue pointing along +Z reaches out from every place.
        const RecipeMade made = make(R"({'tongue': {'node': 'cube', 'size': [0.01, 0.01, 1], 'at': [0, 0, 0.5]},
            'p': {'node': 'circle', 'count': 4, 'radius': 1}, 'out': {'node': 'copy', 'of': 'tongue', 'on': 'p'}})");
        QVERIFY(near(boxOf(made.mesh).low, {-2, 0, -2}, 0.02f) && near(boxOf(made.mesh).high, {2, 0, 2}, 0.02f));
    }

    void spreadsEvenlyAlongAPath() {
        const auto posts = [](const char *more, const char *path = "") {
            const QByteArray nodes = QByteArray("{'post': {'node': 'cube', 'size': 0.01}, 'line': {'node': 'path', 'smooth': false, 'points': [[0,0,0],[3,0,0],[3,0,4]]")
                + path + "}, 'p': {'node': 'spread', 'along': 'line', " + more + "}, 'out': {'node': 'copy', 'of': 'post', 'on': 'p'}}";
            return make(nodes.constData());
        };
        QCOMPARE(posts("'count': 8").mesh.faces.size(), 8 * 6);
        QCOMPARE(posts("'every': 1").mesh.faces.size(), 8 * 6);
        QCOMPARE(posts("'every': 1.1").mesh.faces.size(), 8 * 6); // Never further apart than asked.
        // Closed, it is 12 long and the last isn't doubled on the first.
        QCOMPARE(posts("'every': 1", ", 'closed': true").mesh.faces.size(), 12 * 6);
        QVERIFY(posts("'every': 0").trouble.contains("more than 0"));
        QVERIFY(posts("'every': 1, 'count': 2").trouble.contains("one of the two"));
        const PolyMesh made = posts("'count': 8").mesh;
        for (int i = 0; i < 8; ++i) {
            QVector3D middle;
            for (int v = 0; v < 8; ++v)
                middle += made.vertices[i * 8 + v] / 8;
            QVERIFY(near(middle, i <= 3 ? QVector3D(i, 0, 0) : QVector3D(3, 0, i - 3), 1e-3f));
        }
    }

    void scattersOverASurface() {
        const char *nodes = R"({'ground': {'node': 'plane', 'size': [10, 1, 10]}, 'stone': {'node': 'cube', 'size': 0.01},
            'p': {'node': 'scatter', 'on': 'ground', 'count': 200, 'apart': 0.3, 'seed': 'seed', 'where': 'x > 0'},
            'out': {'node': 'copy', 'of': 'stone', 'on': 'p'}})";
        const PolyMesh made = make(nodes, {}, "{'seed': 1}").mesh;
        QCOMPARE(made.faces.size(), 200 * 6);
        QVector<QVector3D> middles;
        for (int i = 0; i < 200; ++i) {
            QVector3D middle;
            for (int v = 0; v < 8; ++v)
                middle += made.vertices[i * 8 + v] / 8;
            QVERIFY(middle.x() > 0 && middle.x() <= 5 && std::abs(middle.z()) <= 5);
            for (const QVector3D &other : std::as_const(middles))
                QVERIFY((other - middle).length() > 0.299f);
            middles << middle;
        }
        QVERIFY(make(nodes, {}, "{'seed': 1}").mesh == made);
        QVERIFY(make(nodes, {}, "{'seed': 2}").mesh != made);
    }

    void standsThingsOnASurface() {
        // Spikes on a ball point away from its middle.
        const PolyMesh made = make(R"({'ball': {'node': 'sphere', 'size': 2}, 'spike': {'node': 'cube', 'size': [0.01, 1, 0.01], 'at': [0, 0.5, 0]},
            'p': {'node': 'middles', 'of': 'ball'}, 'out': {'node': 'copy', 'of': 'spike', 'on': 'p'}})").mesh;
        QVERIFY(!made.isEmpty());
        for (qsizetype i = 0; i + 8 <= made.vertices.size(); i += 8) {
            float least = 9, most = 0;
            for (int v = 0; v < 8; ++v)
                least = std::min(least, made.vertices[i + v].length()), most = std::max(most, made.vertices[i + v].length());
            QVERIFY(least > 0.95f && least < 1.01f && most > 1.95f && most < 2.01f);
        }
    }

    void copiesPickTurnAndLeaveOut() {
        RecipeMade made = make(R"({'a': {'node': 'cube'}, 'b': {'node': 'plane'}, 'p': {'node': 'places', 'count': 5, 'at': ['index * 2', 0, 0]},
            'out': {'node': 'copy', 'of': ['a', 'b'], 'on': 'p', 'size': 'if(index == 4, 0, 1)'}})");
        QCOMPARE(made.mesh.faces.size(), 2 * 6 + 2 * 1);
        made = make(R"({'a': {'node': 'cube', 'size': [1, 3, 1]}, 'p': {'node': 'places', 'count': 1, 'at': [0, 0, 0]},
            'out': {'node': 'copy', 'of': 'a', 'on': 'p', 'turn': [0, 0, 90]}})");
        QVERIFY(near(boxOf(made.mesh).high, {1.5f, 0.5f, 0.5f}));
        // Mirrored by a size below 0, it still faces out.
        made = make(R"({'a': {'node': 'cube'}, 'p': {'node': 'places', 'count': 1, 'at': [0, 0, 0]},
            'out': {'node': 'copy', 'of': 'a', 'on': 'p', 'size': [-2, 1, 1]}})");
        QVERIFY(std::abs(meshVolume(made.mesh) - 2) < 1e-5);
    }

    void solidsAreClosedAndFaceOut_data() {
        QTest::addColumn<QByteArray>("nodes");
        QTest::addColumn<double>("volume");
        QTest::newRow("lathe") << QByteArray("{'out': {'node': 'lathe', 'profile': [[1, 0], [1, 2]], 'segments': 256}}") << 2 * M_PI;
        QTest::newRow("extrude") << QByteArray("{'out': {'node': 'extrude', 'outline': [[0, 0], [2, 0], [0, 2]], 'depth': 3}}") << 6.0;
        QTest::newRow("sweep") << QByteArray("{'p': {'node': 'path', 'smooth': false, 'points': [[0,0,0],[4,0,0]]}, 'out': {'node': 'sweep', 'along': 'p', 'profile': [[0,0],[1,0],[1,1],[0,1]]}}") << 4.0;
        QTest::newRow("sweep closed") << QByteArray("{'p': {'node': 'circle', 'count': 128, 'radius': 2}, 'out': {'node': 'sweep', 'along': 'p', 'radius': 0.5, 'sides': 64}}") << 2 * M_PI * M_PI * 2 * 0.25;
        QTest::newRow("boolean") << QByteArray("{'a': {'node': 'cube'}, 'b': {'node': 'cube', 'size': [0.5, 2, 0.5]}, 'out': {'node': 'boolean', 'of': 'a', 'with': 'b'}}") << 0.75;
        QTest::newRow("many holes") << QByteArray("{'a': {'node': 'cube', 'size': [10, 1, 1]}, 'h': {'node': 'cube', 'size': [0.5, 2, 0.5]}, 'p': {'node': 'grid', 'count': [6, 1, 1], 'step': [1.5, 1, 1]}, 'b': {'node': 'copy', 'of': 'h', 'on': 'p'}, 'out': {'node': 'boolean', 'of': 'a', 'with': 'b'}}") << 8.5;
        QTest::newRow("hole beside it") << QByteArray("{'a': {'node': 'cube'}, 'b': {'node': 'cube', 'at': [5, 0, 0]}, 'out': {'node': 'boolean', 'of': 'a', 'with': 'b'}}") << 1.0;
        QTest::newRow("bevel") << QByteArray("{'a': {'node': 'cube', 'size': 2}, 'out': {'node': 'bevel', 'of': 'a', 'width': 0.0001}}") << 8.0;
        QTest::newRow("move") << QByteArray("{'a': {'node': 'cube'}, 'out': {'node': 'move', 'of': 'a', 'by': [1, 2, 3], 'turn': [10, 20, 30], 'size': [2, -1, 1]}}") << 2.0;
        QTest::newRow("mirror") << QByteArray("{'a': {'node': 'cube', 'at': [2, 0, 0]}, 'out': {'node': 'mirror', 'of': 'a', 'axis': 'x'}}") << 2.0;
        QTest::newRow("raise") << QByteArray("{'a': {'node': 'cube'}, 'out': {'node': 'raise', 'of': 'a', 'where': 'ny > 0.5', 'inset': 0.25, 'amount': 1}}") << 1 + (1 + 0.25 + 0.5) / 3;
        QTest::newRow("push in") << QByteArray("{'a': {'node': 'cube', 'size': 2}, 'out': {'node': 'raise', 'of': 'a', 'where': 'nx > 0.5', 'amount': -0.5}}") << 6.0;
        QTest::newRow("shift") << QByteArray("{'a': {'node': 'cube'}, 'out': {'node': 'shift', 'of': 'a', 'by': ['y', 0, 0]}}") << 1.0;
        QTest::newRow("choose") << QByteArray("{'a': {'node': 'cube'}, 'b': {'node': 'cube', 'size': 2}, 'out': {'node': 'choose', 'when': '1 > 2', 'of': 'a', 'else': 'b'}}") << 8.0;
        QTest::newRow("join") << QByteArray("{'a': {'node': 'cube'}, 'b': {'node': 'cube', 'at': [3, 0, 0]}, 'out': {'node': 'join', 'of': ['a', 'b']}}") << 2.0;
        QTest::newRow("numbers") << QByteArray("{'w': {'node': 'number', 'value': 'h * 2'}, 'h': {'node': 'number', 'value': 1}, 'out': {'node': 'cube', 'size': ['w', 'h', 1]}}") << 2.0;
    }
    void solidsAreClosedAndFaceOut() {
        QFETCH(QByteArray, nodes);
        QFETCH(double, volume);
        const RecipeMade made = make(nodes.constData());
        QVERIFY2(made.ok(), qPrintable(made.trouble));
        QVERIFY(isClosedMesh(made.mesh));
        QVERIFY2(std::abs(meshVolume(made.mesh) - volume) < volume * 0.004, qPrintable(QString::number(meshVolume(made.mesh))));
    }

    void keepsFacesAndPlaces() {
        QCOMPARE(make("{'a': {'node': 'cube'}, 'out': {'node': 'keep', 'of': 'a', 'where': 'ny == 0'}}").mesh.faces.size(), 4);
        QCOMPARE(make(R"({'a': {'node': 'cube'}, 'p': {'node': 'grid', 'count': [4, 1, 4], 'step': [2, 1, 2]},
            'k': {'node': 'keep', 'of': 'p', 'where': 'abs(x) > 2 or abs(z) > 2'}, 'out': {'node': 'copy', 'of': 'a', 'on': 'k'}})").mesh.faces.size(), 12 * 6);
    }

    void usesTheWearerAndOtherObjects() {
        RecipeGiven given;
        given.base = makePrimitive("cube");
        given.objects["rail"].mesh = curveMesh([] {
            Curve curve;
            curve.points = {CurvePoint{{0, 0, 0}, CurvePoint::Smooth, {}, {}}, CurvePoint{{4, 0, 0}, CurvePoint::Smooth, {}, {}}};
            return curve;
        }());
        given.objects["rail"].into.translate(0, 5, 0);
        const char *inputs = "{'rail': {'object': true}}";
        RecipeMade made = make("{'c': {'node': 'curve', 'input': 'rail'}, 'p': {'node': 'spread', 'along': 'c', 'count': 3}, 'out': {'node': 'copy', 'of': 'base', 'on': 'p'}}", given, inputs);
        QVERIFY2(made.ok(), qPrintable(made.trouble));
        QVERIFY(near(boxOf(made.mesh).low, {-0.5f, 4.5f, -0.5f}) && near(boxOf(made.mesh).high, {4.5f, 5.5f, 0.5f}));
        made = make("{'out': {'node': 'object', 'input': 'rail'}}", given, inputs);
        QVERIFY(made.ok() && !made.mesh.curve && boxOf(made.mesh).low.y() > 4.8f);
        given.objects["rail"].mesh = makePrimitive("cube");
        QVERIFY(make("{'c': {'node': 'curve', 'input': 'rail'}, 'out': {'node': 'sweep', 'along': 'c'}}", given, inputs).trouble.contains("isn't made from a curve"));
        QVERIFY(make("{'out': {'node': 'object', 'input': 'rail'}}", {}, inputs).trouble.contains("no object is given for \"rail\""));
    }

    void attributesComeAlong() {
        // One cube carries a value on each sort of thing, the other none.
        RecipeGiven given;
        given.base = makePrimitive("cube");
        for (AttributeOn on : {AttributeOn::Point, AttributeOn::Edge, AttributeOn::Face, AttributeOn::Corner}) {
            Attribute attribute{attributeOnName(on), on, AttributeType::Number, {}};
            for (qsizetype i = 0; i < countOn(given.base, on); ++i)
                attribute.values << float(i + 1);
            given.base.attributes << attribute;
        }
        const PolyMesh made = make(R"({'a': {'node': 'cube'}, 'p': {'node': 'places', 'count': 3, 'at': ['index * 2', 0, 0]},
            'out': {'node': 'copy', 'of': ['a', 'base'], 'on': 'p'}})", given).mesh;
        QCOMPARE(made.attributes.size(), 4);
        for (const Attribute &attribute : made.attributes) {
            const qsizetype each = countOn(given.base, attribute.on);
            QCOMPARE(attribute.values.size(), each * 3);
            for (qsizetype i = 0; i < each; ++i) {
                QCOMPARE(attribute.values[i], 0.f);
                QCOMPARE(attribute.values[each + i], float(i + 1));
                QCOMPARE(attribute.values[2 * each + i], 0.f);
            }
        }
    }

    void troubleIsSaidPlainly() {
        for (const auto &[nodes, part] : QVector<QPair<const char *, const char *>>{
                 {"{'out': {'node': 'cube', 'size': '1 / n'}}", "node \"out\": size comes to no number"},
                 {"{'a': {'node': 'sphere'}, 'p': {'node': 'places', 'count': 5000, 'at': ['index', 0, 0]}, 'out': {'node': 'copy', 'of': 'a', 'on': 'p'}}", "250000 is the most"},
                 {"{'a': {'node': 'cube'}, 'p': {'node': 'places', 'count': 1e9, 'at': ['index', 0, 0]}, 'out': {'node': 'copy', 'of': 'a', 'on': 'p'}}", "count comes to 1e+09"},
                 {"{'a': {'node': 'cube'}, 'p': {'node': 'grid', 'count': [1e5, 1e5, 1e5], 'step': [1, 1, 1]}, 'out': {'node': 'copy', 'of': 'a', 'on': 'p'}}", "is the most"},
                 {"{'out': {'node': 'cube', 'at': [1e9, 0, 0]}}", "a million units"},
                 {"{'a': {'node': 'plane'}, 'b': {'node': 'cube'}, 'out': {'node': 'boolean', 'of': 'a', 'with': 'b'}}", "node \"out\": its own surface is open"},
                 {"{'a': {'node': 'cube'}, 'out': {'node': 'keep', 'of': 'a', 'where': 0}}", "nothing at all"},
                 {"{'a': {'node': 'cube'}, 'out': {'node': 'raise', 'of': 'a', 'inset': 0.6}}", "has room for"},
                 {"{'p': {'node': 'places', 'count': 1, 'at': [0, 0, 0]}, 'out': {'node': 'sweep', 'along': 'p'}}", "two places"}}) {
            const RecipeMade made = make(nodes, {}, "{'n': 0}");
            QVERIFY2(made.trouble.contains(part), qPrintable(QString(nodes) + " -> " + made.trouble));
            QVERIFY(made.mesh.isEmpty());
        }
        // A node nothing shown is made from isn't worked out.
        QVERIFY(make("{'bad': {'node': 'cube', 'size': '1 / 0'}, 'out': {'node': 'cube'}}").ok());
    }

    void largeOnesAreQuick() {
        QElapsedTimer timer;
        timer.start();
        const RecipeMade made = make(R"({'a': {'node': 'cube'}, 'g': {'node': 'plane', 'size': 100}, 'p': {'node': 'scatter', 'on': 'g', 'count': 40000, 'apart': 0.1},
            'out': {'node': 'copy', 'of': 'a', 'on': 'p', 'turn': [0, 'random(index) * 360', 0], 'size': '0.1 + random(index, 1) * 0.1'}})");
        QVERIFY2(made.ok() && made.mesh.faces.size() == 240000, qPrintable(made.trouble));
        qInfo() << "40,000 stones in" << timer.elapsed() << "ms";
        QVERIFY(timer.elapsed() < 5000);
    }
};

QTEST_GUILESS_MAIN(RecipeTests)
#include "recipe_tests.moc"
