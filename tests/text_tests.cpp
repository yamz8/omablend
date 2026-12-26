#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>

#include "attributes.h"
#include "backend.h"
#include "curve.h"
#include "describe.h"
#include "meshes.h"
#include "meshshape.h"
#include "scenefile.h"
#include "sceneops.h"
#include "text.h"

namespace {
Text saying(const QString &string) {
    Text text;
    text.string = string;
    return text;
}
struct Extent {
    QVector3D low{1e9f, 1e9f, 1e9f}, high{-1e9f, -1e9f, -1e9f};
    explicit Extent(const PolyMesh &mesh) {
        for (const QVector3D &v : mesh.vertices)
            for (int axis = 0; axis < 3; ++axis) {
                low[axis] = std::min(low[axis], v[axis]);
                high[axis] = std::max(high[axis], v[axis]);
            }
    }
};
// How many separate pieces of surface less how many tunnels go through them,
// twice over: 2 for a solid with no hole, 0 for one with one.
int euler(const PolyMesh &mesh) {
    int corners = 0;
    for (const Face face : mesh.faces)
        corners += int(face.size());
    return int(mesh.vertices.size()) - corners / 2 + int(mesh.faces.size());
}
} // namespace

class TextTests : public QObject {
    Q_OBJECT

private slots:
    void lettersAreClosedSolids_data() {
        QTest::addColumn<QString>("string");
        QTest::addColumn<int>("shape");
        QTest::newRow("no hole") << "L" << 2;
        QTest::newRow("a hole") << "O" << 0;
        QTest::newRow("two holes") << "B" << -2;
        QTest::newRow("two parts") << "i" << 4;
        QTest::newRow("a part in a hole") << QString::fromUtf8("©") << 2;
        QTest::newRow("several") << "LO" << 2;
    }
    void lettersAreClosedSolids() {
        QFETCH(QString, string);
        QFETCH(int, shape);
        const PolyMesh mesh = textMesh(saying(string));
        QVERIFY(isValidMesh(mesh));
        QVERIFY(isClosedMesh(mesh));
        QVERIFY(meshVolume(mesh) > 0);
        QCOMPARE(euler(mesh), shape);
    }

    // Every letter there is on a keyboard, at every fineness, in both weights.
    void everyLetterIsMade() {
        for (int steps : {1, 2, 6, Text::maxSteps})
            for (bool bold : {false, true})
                for (ushort code = 33; code < 0x180; ++code) {
                    if (code >= 127 && code <= 160)
                        continue;
                    Text text = saying(QString(QChar(code)));
                    text.steps = steps;
                    text.bold = bold;
                    if (code == 0xad)
                        continue; // A soft hyphen shows only where a line breaks.
                    const PolyMesh mesh = textMesh(text);
                    QVERIFY2(isValidMesh(mesh) && isClosedMesh(mesh) && meshVolume(mesh) > 0,
                             qPrintable(QString("U+%1 steps %2 bold %3").arg(code, 4, 16).arg(steps).arg(bold)));
                }
    }

    void itStandsWhereItSays() {
        Text text = saying("HH");
        const Extent middle(textMesh(text));
        QVERIFY(qAbs(middle.low.y()) < 1e-3f);
        QVERIFY(middle.high.y() > 0.6f && middle.high.y() < 0.8f);
        QVERIFY(qAbs(middle.low.x() + middle.high.x()) < 0.02f);
        QCOMPARE(middle.high.z(), 0.1f);
        QCOMPARE(middle.low.z(), -0.1f);
        text.align = Text::Left;
        const Extent left(textMesh(text));
        QVERIFY(left.low.x() >= 0 && left.low.x() < 0.12f);
        text.align = Text::Right;
        const Extent right(textMesh(text));
        QVERIFY(right.high.x() <= 0 && right.high.x() > -0.12f);
        text.size = 2;
        const Extent large(textMesh(text));
        QVERIFY(qAbs(large.high.y() - 2 * middle.high.y()) < 1e-3f);
        QCOMPARE(large.high.z(), 0.1f); // As thick as it says, whatever the size.
    }

    // Every face knows which letter, word and line it is of, counted as they are read.
    void facesKnowTheirLetters() {
        const PolyMesh mesh = textMesh(saying("ij ab\nc"));
        QVERIFY(attributesFit(mesh));
        const auto values = [&](const char *name) {
            const Attribute *marks = attributeNamed(mesh, name);
            return marks ? marks->values : QVector<float>();
        };
        const QVector<float> letters = values("letter"), words = values("word"), lines = values("line");
        QCOMPARE(letters.size(), mesh.faces.size());
        QMap<int, std::pair<int, int>> found;
        for (qsizetype f = 0; f < letters.size(); ++f)
            found.insert(int(letters[f]), {int(words[f]), int(lines[f])});
        QCOMPARE(found, (QMap<int, std::pair<int, int>>{{1, {1, 1}}, {2, {1, 1}}, {3, {2, 1}}, {4, {2, 1}}, {5, {3, 2}}}));
    }

    void linesGoDown() {
        Text text = saying("H\nH");
        const Extent two(textMesh(text));
        QVERIFY(two.low.y() < -1 && two.low.y() > -1.3f);
        text.lineSpacing = 2;
        QVERIFY(qAbs(Extent(textMesh(text)).low.y() - 2 * two.low.y()) < 1e-2f);
        // Words that don't fit go on the next line.
        text = saying("one two three four");
        const float whole = Extent(textMesh(text)).high.x() * 2;
        text.width = whole / 2;
        const Extent broken(textMesh(text));
        QVERIFY(broken.high.x() - broken.low.x() <= text.width);
        QVERIFY(broken.low.y() < -1);
        text = saying("HH");
        const Extent close(textMesh(text));
        text.letterSpacing = 0.5f;
        const Extent spread(textMesh(text));
        QVERIFY(qAbs(spread.high.x() - spread.low.x() - (close.high.x() - close.low.x()) - 0.5f) < 1e-2f);
    }

    void theFileKeepsIt() {
        Text text = saying(QString::fromUtf8("Grüße\n\"quoted\""));
        QCOMPARE(textToJson(text).keys(), (QStringList{"depth", "size", "string"}));
        text.font = "Some Font";
        text.bold = text.italic = true;
        text.size = 0.3f, text.depth = 0.05f, text.width = 4, text.lineSpacing = 1.2f, text.letterSpacing = -0.02f;
        text.align = Text::Right;
        text.steps = 3;
        Text read;
        QString why;
        QVERIFY2(textFromJson(textToJson(text), &read, &why), qPrintable(why));
        QVERIFY(read == text);
    }

    void whatIsWrongIsNamed_data() {
        QTest::addColumn<QJsonObject>("json");
        QTest::addColumn<QString>("says");
        QTest::newRow("no words") << QJsonObject{} << "string";
        QTest::newRow("blank") << QJsonObject{{"string", " \n"}} << "string";
        QTest::newRow("another field") << QJsonObject{{"string", "a"}, {"colour", 1}} << "colour";
        QTest::newRow("no depth") << QJsonObject{{"string", "a"}, {"depth", 0}} << "depth";
        QTest::newRow("align") << QJsonObject{{"string", "a"}, {"align", "middle"}} << "align";
        QTest::newRow("steps") << QJsonObject{{"string", "a"}, {"steps", 1.5}} << "steps";
        QTest::newRow("size") << QJsonObject{{"string", "a"}, {"size", "big"}} << "size";
    }
    void whatIsWrongIsNamed() {
        QFETCH(QJsonObject, json);
        QFETCH(QString, says);
        Text text;
        QString why;
        QVERIFY(!textFromJson(json, &text, &why));
        QVERIFY2(why.contains(says), qPrintable(why));
    }

    void aFontThatIsNotThereIsSaid() {
        Text text = saying("Sign");
        QCOMPARE(textWarning(text), QString());
        const PolyMesh own = textMesh(text);
        text.font = "No Such Font Anywhere";
        QVERIFY(textWarning(text).contains("No Such Font Anywhere"));
        const PolyMesh instead = textMesh(text);
        QCOMPARE(instead.vertices, own.vertices);
        QCOMPARE(instead.faces, own.faces);
        // It goes on asking for its font, for a computer that has it.
        QCOMPARE(instead.text->font, text.font);
    }

    void itIsMadeAndRewordedByEdits() {
        Backend scene;
        QJsonArray results;
        const auto edit = [&](const char *ops) {
            QString error;
            int at = -1;
            results = {};
            applyOps(scene, QJsonDocument::fromJson(QByteArray(ops).replace('\'', '"')).array(), &results, &error, &at);
            return error;
        };
        const auto text = [&] { return scene.storedObjects()[0].mesh.text; };
        QCOMPARE(edit("[{'op':'text','string':'OPEN','size':0.4,'depth':0.05,'color':'#ff0000','position':[0,1,0]}]"), QString());
        QCOMPARE(scene.storedObjects()[0].name, QString("Text"));
        QCOMPARE(scene.storedObjects()[0].position, QVector3D(0, 1, 0));
        QVERIFY(text());
        QCOMPARE(edit("[{'op':'editText','object':'Text','string':'CLOSED','bold':true}]"), QString());
        QCOMPARE(text()->string, QString("CLOSED"));
        QCOMPARE(text()->size, 0.4f);
        QVERIFY(text()->bold);

        // It is written as words and read back as the same mesh.
        const QByteArray file = sceneToJson(scene.storedObjects());
        QVERIFY(file.contains("CLOSED"));
        QVERIFY(!file.contains("vertices"));
        QVector<SceneObject> read;
        SceneError why;
        QVERIFY(sceneFromJson(file, &read, &why));
        QCOMPARE(read[0].mesh, scene.storedObjects()[0].mesh);

        scene.undo();
        QCOMPARE(text()->string, QString("OPEN"));
        scene.redo();

        // What is wrong is said, and nothing is changed.
        QVERIFY(edit("[{'op':'editText','object':'Text'}]").contains("editText changes nothing"));
        QVERIFY(edit("[{'op':'editText','object':'Text','depth':0}]").contains("depth"));
        QVERIFY(edit("[{'op':'text'}]").contains("string"));
        QVERIFY(edit("[{'op':'editText','object':'Text','align':'middle'}]").contains("align"));
        QCOMPARE(text()->string, QString("CLOSED"));
        QCOMPARE(edit("[{'op':'editText','object':'Text','font':'No Such Font Anywhere'}]"), QString());
        QVERIFY(QJsonDocument(results).toJson().contains("No Such Font Anywhere"));

        // Changed by hand it is a plain mesh, and that is told.
        QCOMPARE(edit("[{'op':'inset','object':'Text','faces':[0],'amount':0.001}]"), QString());
        QVERIFY(!text());
        QVERIFY(results[0].toObject().value("noLongerText").toArray().contains("Text"));
        QVERIFY(edit("[{'op':'editText','object':'Text','string':'x'}]").contains("it isn't text"));
    }

    void aLongTextIsQuick() {
        const Text text = saying(QString("The quick brown fox jumps over the lazy dog.\n").repeated(200));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!textMesh(text).isEmpty());
        qInfo("%lld ms", timer.elapsed());
        QVERIFY(timer.elapsed() < 5000);
    }

    // A file may hold a text or a curve that is too large to be made. The rest
    // of the scene opens, it says why it is empty, and it is saved as it was.
    void oneTooLargeStillOpens_data() {
        QTest::addColumn<QJsonObject>("mesh");
        QTest::newRow("text") << QJsonObject{{"text", QJsonObject{{"string", QString("Sag&@ ").repeated(1600)}, {"steps", 32}}}};
        QJsonArray points, profile;
        for (int i = 0; i < 200; ++i)
            points << QJsonArray{i, i % 2, 0};
        for (int i = 0; i < 2000; ++i)
            profile << QJsonArray{std::cos(i * M_PI / 1000) / 100, std::sin(i * M_PI / 1000) / 100};
        QTest::newRow("curve") << QJsonObject{{"curve", QJsonObject{{"points", points}, {"steps", 64}, {"profile", profile}}}};
    }
    void oneTooLargeStillOpens() {
        QFETCH(QJsonObject, mesh);
        QTemporaryDir dir;
        const QString path = dir.filePath("large.omablend");
        Backend made;
        made.add("cube");
        QVERIFY(made.saveAs(path));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QJsonObject scene = QJsonDocument::fromJson(file.readAll()).object();
        file.close();
        QJsonArray objects = scene.value("objects").toArray();
        objects << QJsonObject{{"name", "Large"}, {"kind", importedKind}, {"position", QJsonArray{0, 0, 0}}, {"rotation", QJsonArray{0, 0, 0}},
                               {"scale", QJsonArray{1, 1, 1}}, {"color", "#ffffff"}, {"mesh", mesh}};
        scene.insert("objects", objects);
        QVERIFY(file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(scene).toJson()) > 0);
        file.close();

        Backend opened;
        QVERIFY2(opened.open(path), qPrintable(opened.error()));
        QCOMPARE(opened.count(), 2);
        QVERIFY(opened.objects()[1].mesh.isEmpty());
        QCOMPARE(bool(opened.objects()[1].mesh.text), mesh.contains("text"));
        QCOMPARE(bool(opened.objects()[1].mesh.curve), mesh.contains("curve"));
        QVERIFY(opened.save());
        Backend again;
        QVERIFY2(again.open(path), qPrintable(again.error()));
        QVERIFY(again.objects()[1].mesh == opened.objects()[1].mesh);
        QProcess process;
        process.start(qEnvironmentVariable("OMABLEND"), {"describe", path});
        QVERIFY(process.waitForFinished(60000));
        const QByteArray said = process.readAllStandardOutput();
        QCOMPARE(process.exitCode(), 0);
        QVERIFY2(said.contains("has no faces to draw: ") && said.contains("3000000"), said.constData());
        // Making one is refused as before, and the one there can be removed.
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QJsonObject op = mesh.begin().value().toObject();
        op.insert("op", mesh.begin().key());
        QVERIFY(!applyOps(again, {op}, &results, &error, &failedAt));
        QVERIFY2(error.contains("3000000"), qPrintable(error));
        QVERIFY2(applyOps(again, {QJsonObject{{"op", "remove"}, {"object", "Large"}}}, &results, &error, &failedAt), qPrintable(error));
        QCOMPARE(again.count(), 1);
    }
};

QTEST_MAIN(TextTests)
#include "text_tests.moc"
