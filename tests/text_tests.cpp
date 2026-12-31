#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <tuple>

#include "pathtrace.h"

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

    // A string long enough that its letters are held once, and how many points
    // that mesh has. The same letters each time, so two of them are the same
    // size; the mark makes the words different.
    PolyMesh longMesh(QChar mark, int *points = nullptr) {
        QString words(900, QLatin1Char('e'));
        words.append(mark);
        Text text = saying(words);
        PolyMesh mesh = textMesh(text);
        while (mesh.vertices.size() < 8000 && words.size() < 4000) {
            words.append(QString(200, QLatin1Char('e')));
            text.string = words;
            mesh = textMesh(text);
        }
        if (points)
            *points = int(mesh.vertices.size());
        return mesh;
    }

    // The letters, put back where they stand, are the mesh's points. A picture
    // of the copies is then the picture of the mesh.
    void lettersAreTheMesh() {
        const PolyMesh mesh = longMesh('A');
        QVERIFY(mesh.vertices.size() >= 8000);
        const PolyMesh again = textMesh(*mesh.text);
        QCOMPARE(again.vertices.constData(), mesh.vertices.constData());
        const QVector<LetterRun> runs = letterRuns(mesh);
        QVERIFY(!runs.isEmpty());
        QVector<std::tuple<float, float, float>> fromRuns, fromMesh;
        for (const LetterRun &run : runs)
            for (const QVector3D &at : run.places)
                for (const QVector3D &vertex : run.glyph.vertices) {
                    const QVector3D point = vertex + at;
                    fromRuns.append({point.x(), point.y(), point.z()});
                }
        for (const QVector3D &point : mesh.vertices)
            fromMesh.append({point.x(), point.y(), point.z()});
        QCOMPARE(fromRuns.size(), fromMesh.size());
        std::sort(fromRuns.begin(), fromRuns.end());
        std::sort(fromMesh.begin(), fromMesh.end());
        QCOMPARE(fromRuns, fromMesh);
        QVERIFY(letterRuns(textMesh(saying("Hi"))).isEmpty());
    }

    // At most sizes a letter scaled and then moved is a last digit away from one
    // moved and then scaled. That must not send long texts back to being whole.
    void lettersAreSharedAtAnySize() {
        QString words(1200, QLatin1Char('e'));
        for (int i = 60; i < words.size(); i += 60)
            words[i] = QLatin1Char('\n');
        for (float size : {0.1f, 0.25f, 0.3f, 0.7f, 1.0f, 3.3f, 17.0f}) {
            Text text = saying(words);
            text.size = size;
            const PolyMesh mesh = textMesh(text);
            QVERIFY(mesh.vertices.size() >= 8000);
            const QVector<LetterRun> runs = letterRuns(mesh);
            QVERIFY2(!runs.isEmpty(), qPrintable(QString("size %1").arg(size)));
            qsizetype points = 0, held = 0;
            for (const LetterRun &run : runs)
                points += run.glyph.vertices.size() * run.places.size(), held += run.glyph.vertices.size();
            QCOMPARE(points, mesh.vertices.size());
            QVERIFY(held * 100 < points);
        }
    }

    // A text that a skeleton bends keeps its words and as many points as it had.
    // Its letters are no longer the ones held, nor are those of one with an edge
    // marked, so it is drawn as the mesh it has become.
    void changedLettersAreNotTheHeldOnes() {
        const PolyMesh mesh = longMesh('B');
        QVERIFY(!letterRuns(mesh).isEmpty());
        PolyMesh bent = mesh;
        bent.vertices[7] += QVector3D(0, 1, 0);
        QVERIFY(bent.text);
        QVERIFY(letterRuns(bent).isEmpty());
        PolyMesh marked = mesh;
        marked.attributes << Attribute{QStringLiteral("sharp"), AttributeOn::Edge, AttributeType::Flag, QVector<float>(meshEdges(mesh).size(), 1.0f)};
        QVERIFY(letterRuns(marked).isEmpty());
        QVERIFY(!letterRuns(mesh).isEmpty());
    }

    void wholeTextDrawsTheMesh() {
        const PolyMesh mesh = longMesh('W');
        QVERIFY(!letterRuns(mesh).isEmpty());
        qputenv("OMABLEND_WHOLE_TEXT", "1");
        QVERIFY(letterRuns(mesh).isEmpty());
        qunsetenv("OMABLEND_WHOLE_TEXT");
        QVERIFY(!letterRuns(mesh).isEmpty());
    }

    // What the scene still asks for stays, within the limit on points. An
    // older one is dropped whole, not trimmed, so its letters are not a
    // fragment of the words.
    void cacheKeepsWhatIsDrawn() {
        int points = 0;
        const PolyMesh measured = longMesh('M', &points);
        QVERIFY(points >= 8000);
        qputenv("OMABLEND_HELD_TEXT_POINTS", QByteArray::number(2 * points + 4000));
        const QString base = measured.text->string.left(measured.text->string.size() - 1);
        const PolyMesh meshA = textMesh(saying(base + 'A'));
        const PolyMesh meshB = textMesh(saying(base + 'B'));
        QVERIFY(!letterRuns(meshA).isEmpty());
        QVERIFY(!letterRuns(meshB).isEmpty());
        // Asked again while it is still held: the scene is drawing it, so it
        // must outlast one that was only made and left.
        const PolyMesh redrawn = textMesh(saying(base + 'A'));
        QCOMPARE(redrawn.vertices.constData(), meshA.vertices.constData());
        const PolyMesh meshC = textMesh(saying(base + 'C'));
        QVERIFY(!letterRuns(meshA).isEmpty());
        QVERIFY(letterRuns(meshB).isEmpty());
        QVERIFY(!letterRuns(meshC).isEmpty());
        qunsetenv("OMABLEND_HELD_TEXT_POINTS");
    }

    void cacheIsUsedFromSeveralThreads() {
        const Text text = saying(QString(1200, QLatin1Char('o')) + 'T');
        const PolyMesh first = textMesh(text);
        QVERIFY(first.vertices.size() >= 8000);
        std::atomic<int> fails{0};
        const QVector3D *shared = first.vertices.constData();
        auto work = [&] {
            const PolyMesh mesh = textMesh(text);
            if (mesh.vertices.constData() != shared || letterRuns(mesh).isEmpty())
                fails.fetch_add(1);
        };
        QThread *threads[4];
        for (QThread *&thread : threads) {
            thread = QThread::create(work);
            thread->start();
        }
        for (QThread *thread : threads) {
            QVERIFY(thread->wait(60000));
            delete thread;
        }
        QCOMPARE(fails.load(), 0);
    }

    // Letters drawn apart, and the mesh, are the same picture: a glass sign
    // turned and scaled unevenly, beside an ordinary body, so a shadow and
    // the light inside the glass meet both kinds of id.
    void tracedLettersMatchTheMesh() {
        if (!PathTrace::available())
            QSKIP("Built without Embree.");
        Backend backend;
        QString error;
        int failedAt = -1;
        QJsonArray results;
        QString words(400, QLatin1Char('O'));
        while (textMesh(saying(words)).vertices.size() < 8000 && words.size() < 4000)
            words.append(QString(200, QLatin1Char('O')));
        QByteArray ops = QString("[{'op':'add','kind':'plane','name':'Floor','scale':[6,6,1],'position':[0,-1.5,0]},"
                                       "{'op':'add','kind':'cube','name':'Block','position':[-1.2,0,0.4],'scale':[0.4,0.4,0.4]},"
                                       "{'op':'text','name':'Sign','string':'%1','position':[0.2,0,0],'rotation':[12,28,0],"
                                       "'scale':[1.4,0.6,1],'transmission':1,'roughness':0,'color':'#b7d4ff'},"
                                       "{'op':'add','kind':'sun','name':'Sun','rotation':[-50,20,0]},"
                                       "{'op':'add','kind':'camera','name':'Camera','position':[0,0.3,5],'rotation':[0,0,0],'fov':28}]")
                                      .arg(words)
                                      .toUtf8();
        QVERIFY2(applyOps(backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        bool sawLetters = false;
        for (const SceneObject &object : backend.objects())
            if (object.mesh.text && !letterRuns(object.mesh).isEmpty())
                sawLetters = true;
        QVERIFY(sawLetters);
        SceneObject camera;
        for (const SceneObject &object : backend.objects())
            if (object.isCamera())
                camera = object;
        PathTrace::Settings settings;
        settings.size = {48, 36};
        settings.samples = 4;
        settings.denoise = false;
        settings.threads = 1;
        const PathTrace::Result letters = PathTrace::render(backend.objects(), camera, {}, settings);
        QVERIFY2(!letters.image.isNull(), qPrintable(letters.problem));
        qputenv("OMABLEND_WHOLE_TEXT", "1");
        const PathTrace::Result whole = PathTrace::render(backend.objects(), camera, {}, settings);
        qunsetenv("OMABLEND_WHOLE_TEXT");
        QVERIFY2(!whole.image.isNull(), qPrintable(whole.problem));
        QCOMPARE(letters.image.size(), whole.image.size());
        int differ = 0;
        for (int y = 0; y < letters.image.height(); ++y)
            for (int x = 0; x < letters.image.width(); ++x)
                differ += letters.image.pixel(x, y) != whole.image.pixel(x, y);
        QCOMPARE(differ, 0);
    }
};

QTEST_MAIN(TextTests)
#include "text_tests.moc"
