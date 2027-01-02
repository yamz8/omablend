// One scene and several programs: the file changed under the window, edits
// made at the same moment, and the command line working on the scene a
// window has open. The window is the real Main.qml and the command line the
// built binary, meeting over the files and the socket they meet over in use,
// in a runtime folder of the test's own.

#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>
#include <cmath>
#include <future>
#include <memory>
#include <vector>

#include "animationrender.h"
#include "backend.h"
#include "livesession.h"
#include "matchscene.h"
#include "pathtrace.h"
#include "sceneops.h"
#include "recovery.h"
#include "sceneimage.h"
#include "qmltypes.h"
#include "scenefile.h"
#include "scenelock.h"
#include "theme.h"
#include "translator.h"

namespace {
bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

QByteArray read(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

// JSON written with ' for ", as moc can't read raw strings.
QByteArray json(const char *text) { return QByteArray(text).replace('\'', '"'); }

QStringList names(const Backend &backend) {
    QStringList list;
    for (const SceneObject &object : backend.storedObjects())
        list << object.name;
    return list;
}

QStringList namesIn(const QString &path) {
    Backend backend;
    return backend.open(path) ? names(backend) : QStringList{"(" + backend.error() + ")"};
}

// The program run as an agent runs it, while this one's events go on, as the
// window that answers it is here.
struct Run {
    QProcess process;
    QByteArray out, err;
    explicit Run(const QStringList &arguments, const QByteArray &input = {}) {
        process.start(qEnvironmentVariable("OMABLEND"), arguments);
        process.write(input);
        process.closeWriteChannel();
    }
    int finish() {
        if (!QTest::qWaitFor([this] { return process.state() == QProcess::NotRunning; }, 30000))
            return -1;
        out = process.readAllStandardOutput();
        err = process.readAllStandardError();
        return process.exitCode();
    }
    QJsonObject json() const { return QJsonDocument::fromJson(out).object(); }
};

QByteArray addOp(const QString &name) {
    return QJsonDocument(QJsonArray{QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", name}}}).toJson();
}

// The window on a scene, wired as main.cpp wires it.
struct Open {
    QTemporaryDir dir;
    Translator translator;
    Theme theme;
    Backend backend;
    std::unique_ptr<LiveSession> session;
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;

    explicit Open(const QString &scene)
        : translator((write(dir.filePath("language"), "en\n"), dir.filePath("language"))), theme(dir.filePath("omarchy")) {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        backend.open(scene);
        backend.setWatching(true);
        session = std::make_unique<LiveSession>(&backend);
        registerQmlTypes();
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("animationRender", new AnimationRender(&backend, nullptr, &engine));
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        session->setWindow(window);
        if (QTest::qWaitForWindowExposed(window))
            window->requestActivate();
        ready = QTest::qWaitForWindowActive(window);
    }
    ~Open() { QCoreApplication::removeTranslator(&translator); }

    bool ready = false;
    QObject *dialog() const { return window->findChild<QObject *>("diskDialog"); }
    bool asked() const {
        return QTest::qWaitFor([this] { return dialog()->property("opened").toBool(); });
    }
    bool answer(const char *choice) const {
        QMetaObject::invokeMethod(dialog(), "pick", Q_ARG(QVariant, QString(choice)));
        return QTest::qWaitFor([this] { return !dialog()->property("visible").toBool(); });
    }
};
} // namespace

class LiveSessionTests : public QObject {
    Q_OBJECT

    std::unique_ptr<QTemporaryDir> m_runtime, m_dir;
    QString path(const QString &name) const { return m_dir->filePath(name); }
    // A scene of cubes with these names.
    QString scene(const QStringList &objects, const QString &name = "scene.omablend") {
        Backend backend;
        for (const QString &object : objects)
            backend.rename(backend.add("cube"), object);
        backend.saveAs(path(name));
        return path(name);
    }

private slots:
    void initTestCase() { QQuickStyle::setStyle("Material"); }
    void init() {
        m_runtime = std::make_unique<QTemporaryDir>();
        m_dir = std::make_unique<QTemporaryDir>();
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(m_runtime->path()));
    }

    // The file.

    void untouchedPrimitivesStaySmall() {
        Backend backend;
        for (const QString &kind : meshKinds())
            backend.add(kind);
        QVERIFY(backend.saveAs(path("plain.omablend")));
        QVERIFY(!read(path("plain.omablend")).contains("\"mesh\""));
        Backend again;
        QVERIFY(again.open(path("plain.omablend")));
        QVERIFY(sameScene(again.storedObjects(), backend.storedObjects()));

        // Edited, the shape is written, and only that object's.
        backend.select(backend.storedObjects()[0].id);
        backend.setEditing(true);
        backend.setElementMode("face");
        backend.selectElement(0);
        QVERIFY(backend.subdivideElements());
        QVERIFY(backend.saveAs(path("edited.omablend")));
        QCOMPARE(read(path("edited.omablend")).count("\"mesh\""), qsizetype(1));
        QVERIFY(again.open(path("edited.omablend")));
        QVERIFY(sameScene(again.storedObjects(), backend.storedObjects()));
    }

    void unknownFieldsAreKeptAndSaid() {
        const QString file = path("typo.omablend");
        QVERIFY(write(file, json("{'format': 'omablend', 'version': 2, 'notes': 'keep me', "
                    "'render': {'width': 640, 'height': 480, 'samples': 8}, "
                    "'objects': [ "
                    "{'name': 'Ball', 'kind': 'sphere', 'position': [0, 0, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], "
                    "'color': '#ff0000', 'metalic': 1, 'tags': ['hero']}, "
                    "{'name': 'Lamp', 'kind': 'point', 'position': [0, 3, 0], 'rotation': [0, 0, 0], 'scale': [1, 1, 1], "
                    "'color': '#ffffff', 'light': {'strenght': 3}}]}")));
        Run check({"check", file, "--json"});
        QCOMPARE(check.finish(), 0);
        const QStringList said = check.json().value("warnings").toVariant().toStringList();
        QCOMPARE(said.size(), 5);
        const QString all = said.join('\n');
        QVERIFY2(all.contains("Object 0 \"Ball\" has a field \"metalic\"") && all.contains("did you mean \"metallic\"?"), qPrintable(all));
        QVERIFY2(all.contains("Object 1 \"Lamp\"'s light has a field \"strenght\"") && all.contains("\"strength\"?"), qPrintable(all));
        QVERIFY2(all.contains("The scene has a field \"notes\"") && all.contains("render has a field \"samples\""), qPrintable(all));

        // Changed and saved, they are all still there.
        Run edit({"edit", file}, json("[{'op': 'set', 'object': 'Ball', 'move': [1, 0, 0]}]"));
        QCOMPARE(edit.finish(), 0);
        QVERIFY(edit.out.contains("warning: Object 0"));
        const QJsonObject root = QJsonDocument::fromJson(read(file)).object();
        QCOMPARE(root.value("notes").toString(), QString("keep me"));
        QCOMPARE(root.value("render").toObject().value("samples").toInt(), 8);
        const QJsonArray objects = root.value("objects").toArray();
        QCOMPARE(objects[0].toObject().value("metalic").toInt(), 1);
        QCOMPARE(objects[0].toObject().value("tags").toArray(), QJsonArray{"hero"});
        QCOMPARE(objects[1].toObject().value("light").toObject().value("strenght").toInt(), 3);
        Run describe({"describe", file});
        QCOMPARE(describe.finish(), 0);
        QVERIFY(describe.out.contains("metalic"));
    }

    void editsAtTheSameMomentAllLand() {
        const QString file = scene({});
        std::vector<std::unique_ptr<Run>> runs;
        QStringList wanted;
        for (int i = 0; i < 8; ++i) {
            wanted << QString("Part %1").arg(i);
            runs.push_back(std::make_unique<Run>(QStringList{"edit", file}, addOp(wanted.last())));
        }
        for (const auto &run : runs)
            QVERIFY2(run->finish() == 0, run->err.constData());
        QStringList found = namesIn(file);
        found.sort();
        QCOMPARE(found, wanted);
    }

    // --out naming the scene itself is saving it over itself, whatever way it
    // is spelled: nothing another writes meanwhile is lost, nor is what a
    // window has.
    void editsSavedOverTheSceneByNameAllLand() {
        const QString file = scene({"A"});
        QVERIFY(QFile::link(file, path("link.omablend")));
        const QStringList ways{file, path("./scene.omablend"), path("link.omablend")};
        std::vector<std::unique_ptr<Run>> runs;
        for (int i = 0; i < 9; ++i)
            runs.push_back(std::make_unique<Run>(QStringList{"edit", file, "--out", ways[i % 3]}, addOp("N" + QString::number(i))));
        for (const auto &run : runs)
            QVERIFY2(run->finish() == 0, run->err.constData());
        QStringList all = namesIn(file);
        all.sort();
        QCOMPARE(all, (QStringList{"A", "N0", "N1", "N2", "N3", "N4", "N5", "N6", "N7", "N8"}));
        QVERIFY(QFileInfo(path("link.omablend")).isSymLink());

        Open open(file);
        Run edit({"edit", file, "--out", ways[1], "--json"}, addOp("Seen"));
        QVERIFY2(edit.finish() == 0, edit.err.constData());
        QVERIFY(edit.json().value("inWindow").toBool());
        QVERIFY(names(open.backend).contains("Seen"));

        // Another file is still another file.
        Run copy({"edit", file, "--out", path("other.omablend")}, addOp("Copy"));
        QVERIFY2(copy.finish() == 0, copy.err.constData());
        QVERIFY(namesIn(path("other.omablend")).contains("Copy") && !namesIn(file).contains("Copy"));
    }

    // A program that wasn't told of the runtime folder, as one started by cron,
    // meets the others in the one the system made for the user.
    void programsMeetWithoutBeingToldWhere() {
        const QString theirs = m_runtime->path(), temporary = path("tmp"), none = path("none");
        QCOMPARE(sceneRuntimePath(theirs, none, temporary), theirs + "/omablend");
        QCOMPARE(sceneRuntimePath("", theirs, temporary), theirs + "/omablend");
        QCOMPARE(sceneRuntimePath(none, theirs, temporary), theirs + "/omablend");
        QVERIFY(sceneRuntimePath("", none, temporary).startsWith(temporary + "/omablend-"));
        // One that is someone else's is no use.
        if (QFileInfo("/").ownerId() != QFileInfo(theirs).ownerId())
            QVERIFY(sceneRuntimePath("", "/", temporary).startsWith(temporary + "/omablend-"));
    }

    void anEditWaitsForTheLock() {
        const QString file = scene({"A"});
        auto lock = std::make_unique<SceneLock>(file, 0);
        QVERIFY(lock->held());
        QVERIFY(!SceneLock(file, 0).held());
        Run edit({"edit", file}, addOp("B"));
        QTest::qWait(400);
        QCOMPARE(edit.process.state(), QProcess::Running);
        QCOMPARE(namesIn(file), QStringList{"A"});
        lock.reset();
        QCOMPARE(edit.finish(), 0);
        QCOMPARE(namesIn(file), (QStringList{"A", "B"}));
    }

    // The window and its file.

    void aSaveNeverWritesOverAnothersWork() {
        const QString file = scene({"Mine"});
        Backend backend;
        QVERIFY(backend.open(file));
        backend.add("sphere");
        scene({"Mine", "Theirs"});
        QVERIFY(!backend.save());
        QCOMPARE(int(backend.errorKind().kind), int(SceneError::ChangedOnDisk));
        QVERIFY(backend.diskConflict() && backend.dirty());
        QCOMPARE(namesIn(file), (QStringList{"Mine", "Theirs"}));

        // Theirs, with mine one step back.
        QVERIFY(backend.loadFromDisk());
        QCOMPARE(names(backend), (QStringList{"Mine", "Theirs"}));
        QVERIFY(!backend.dirty() && !backend.diskConflict());
        backend.undo();
        QCOMPARE(names(backend), (QStringList{"Mine", "Sphere"}));
        QVERIFY(backend.dirty());

        // Or mine, once said.
        scene({"Theirs"});
        QVERIFY(!backend.save());
        backend.keepOverDisk();
        QVERIFY(backend.save());
        QCOMPARE(namesIn(file), (QStringList{"Mine", "Sphere"}));
    }

    void aFileTakenAwayIsSavedAgain() {
        const QString file = scene({"A"});
        Backend backend;
        QVERIFY(backend.open(file));
        backend.add("cube");
        QVERIFY(QFile::remove(file));
        QVERIFY(backend.save());
        QCOMPARE(namesIn(file).size(), 2);
    }

    void theWindowFollowsItsFile() {
        const QString file = scene({"A", "B", "C"});
        Open open(file);
        QVERIFY(open.ready);
        const int b = open.backend.storedObjects()[1].id;
        open.backend.select(b);
        // B moves down the list and A goes; the selection stays on B.
        scene({"C", "B", "New"});
        QTRY_COMPARE(names(open.backend), (QStringList{"C", "B", "New"}));
        QCOMPARE(open.backend.selectedId(), b);
        QVERIFY(!open.backend.dirty());
        QVERIFY(open.backend.notice().contains("loaded again"));
        // Again, as the watch must outlive the file being replaced.
        scene({"C"});
        QTRY_COMPARE(names(open.backend), QStringList{"C"});
        open.backend.undo();
        open.backend.undo();
        QCOMPARE(names(open.backend), (QStringList{"A", "B", "C"}));
        QCOMPARE(open.warnings, QStringList());
    }

    void aBrokenFileLeavesTheSceneAlone() {
        const QString file = scene({"A"});
        Open open(file);
        QVERIFY(write(file, "{\"format\": \"omabl"));
        QTRY_VERIFY(!open.backend.error().isEmpty());
        QCOMPARE(names(open.backend), QStringList{"A"});
        // Whole again, it loads and the error goes.
        scene({"A", "B"});
        QTRY_COMPARE(names(open.backend), (QStringList{"A", "B"}));
        QCOMPARE(open.backend.error(), QString());
    }

    void unsavedWorkIsAskedAbout() {
        const QString file = scene({"A"});
        Open open(file);
        open.backend.add("sphere");
        scene({"A", "Theirs"});
        QVERIFY(open.asked());
        QCOMPARE(names(open.backend), (QStringList{"A", "Sphere"}));
        // Decided later, a save asks again rather than write.
        QVERIFY(open.answer(""));
        QTest::keyClick(open.window, Qt::Key_S, Qt::ControlModifier);
        QVERIFY(open.asked());
        QCOMPARE(namesIn(file), (QStringList{"A", "Theirs"}));
        QVERIFY(open.answer("keep"));
        QTRY_COMPARE(namesIn(file), (QStringList{"A", "Sphere"}));
        QVERIFY(!open.backend.dirty());

        open.backend.add("cone");
        scene({"Theirs"});
        QVERIFY(open.asked());
        QVERIFY(open.answer("load"));
        QTRY_COMPARE(names(open.backend), QStringList{"Theirs"});
        QCOMPARE(open.warnings, QStringList());
    }

    // The command line and the window.

    void anEditLandsInTheWindowAndTheFile() {
        const QString file = scene({"A"});
        Open open(file);
        const int a = open.backend.storedObjects()[0].id;
        open.backend.select(a);
        Run edit({"edit", file, "--json"}, json("[{'op': 'add', 'kind': 'cube', 'name': 'B'}, "
                    "{'op': 'set', 'object': 'A', 'move': [1, 0, 0]}]"));
        QVERIFY2(edit.finish() == 0, edit.err.constData());
        QCOMPARE(edit.json().value("inWindow").toBool(), true);
        QVERIFY(!edit.json().contains("written"));
        QCOMPARE(names(open.backend), (QStringList{"A", "B"}));
        QCOMPARE(namesIn(file), (QStringList{"A", "B"}));
        QVERIFY(!open.backend.dirty());
        QCOMPARE(open.backend.selectedIds(), QList<int>{a});
        QVERIFY(open.backend.notice().contains("2 changes made from the command line"));
        // The whole batch is one step.
        open.backend.undo();
        QCOMPARE(names(open.backend), QStringList{"A"});
        QCOMPARE(open.backend.storedObjects()[0].position, QVector3D());
        QVERIFY(!open.backend.canUndo());
        QCOMPARE(open.warnings, QStringList());
    }

    // Edits add up into one change, which can be looked at from before and
    // after, and ends when the person works on.
    void aChangeIsShownBeforeAndAfter() {
        Backend backend;
        const int table = backend.add("cube", {0, 0.5f, 0}), lamp = backend.add("sphere", {2, 0.5f, 0});
        QVERIFY(backend.change().isEmpty());
        const auto edit = [&](const char *ops) {
            Backend copy;
            copy.keepNoHistory();
            copy.startFrom(backend);
            QJsonArray results;
            QString error;
            int failed = -1;
            QVERIFY2(applyOps(copy, QJsonDocument::fromJson(json(ops)).array(), &results, &error, &failed), qPrintable(error));
            backend.takeFrom(copy, 1);
        };
        backend.select(table);
        edit("[{'op': 'set', 'object': 0, 'move': [0, 1, 0]}]");
        QCOMPARE(backend.change().value("changed").toInt(), 1);
        edit("[{'op': 'add', 'kind': 'cone', 'name': 'Tree'}, {'op': 'remove', 'object': 1}]");
        QCOMPARE(backend.change().value("steps").toInt(), 2);
        QCOMPARE(backend.change().value("added").toInt(), 1);
        QCOMPARE(backend.change().value("removed").toInt(), 1);
        const QVariantList items = backend.change().value("items").toList();
        QCOMPARE(items.size(), 3);
        QCOMPARE(items[0].toMap().value("name").toString(), "Tree");
        QCOMPARE(items[1].toMap().value("id").toInt(), lamp);
        QVERIFY(items[2].toMap().value("moved").toBool());
        QCOMPARE(items[2].toMap().value("old").toMap().value("center").value<QVector3D>(), QVector3D(0, 0.5f, 0));
        QCOMPARE(items[2].toMap().value("now").toMap().value("center").value<QVector3D>(), QVector3D(0, 1.5f, 0));

        const QByteArray after = backend.sceneData({});
        backend.toggleChange();
        QVERIFY(backend.change().value("before").toBool());
        QCOMPARE(names(backend), (QStringList{"Cube", "Sphere"}));
        QCOMPARE(backend.selectedId(), table);
        backend.toggleChange();
        QVERIFY(!backend.change().value("before").toBool());
        QCOMPARE(backend.sceneData({}), after);
        QCOMPARE(backend.selectedId(), table);

        // By undo's own steps it is before once both are taken back.
        backend.undo();
        QVERIFY(!backend.change().value("before").toBool());
        backend.undo();
        QVERIFY(backend.change().value("before").toBool());
        backend.redo();
        // From between its steps, too, it goes to one or the other.
        backend.toggleChange();
        QVERIFY(backend.change().value("before").toBool());
        backend.toggleChange();
        QCOMPARE(backend.sceneData({}), after);

        // An edit made while it shows as before starts from there.
        backend.toggleChange();
        edit("[{'op': 'add', 'kind': 'cube', 'name': 'New'}]");
        QCOMPARE(backend.change().value("steps").toInt(), 1);
        QCOMPARE(names(backend), (QStringList{"Cube", "Sphere", "New"}));
        // Taken back by a later one it is no change.
        edit("[{'op': 'remove', 'object': 2}]");
        QVERIFY(backend.change().isEmpty());

        edit("[{'op': 'set', 'object': 0, 'name': 'Table'}]");
        QVERIFY(!backend.change().isEmpty());
        backend.rename(table, "Mine");
        QVERIFY(backend.change().isEmpty());
        backend.toggleChange();
        QCOMPARE(backend.storedObjects()[0].name, "Mine");
        edit("[{'op': 'set', 'object': 0, 'name': 'Table'}]");
        backend.dismissChange();
        QVERIFY(backend.change().isEmpty());
        QCOMPARE(backend.storedObjects()[0].name, "Table");
        edit("[{'op': 'set', 'object': 0, 'name': 'Desk'}]");
        backend.newScene();
        QVERIFY(backend.change().isEmpty());
    }

    void onlyAnothersWorkIsShown() {
        const QString path = m_dir->filePath("mine.omablend");
        Backend backend;
        backend.add("cube");
        QVERIFY(backend.saveAs(path));
        Backend other;
        QVERIFY(other.open(path));
        other.add("cone");
        const QByteArray unsaved = other.sceneData({});
        QVERIFY(other.save());
        QVERIFY(backend.loadFromDisk());
        QVERIFY(backend.change().value("file").toBool());
        QCOMPARE(backend.change().value("added").toInt(), 1);
        // Work given back after a crash is the person's own.
        Backend back;
        QVERIFY(back.saveAs(m_dir->filePath("empty.omablend")));
        QVERIFY(back.recover(unsaved, m_dir->filePath("empty.omablend"), {}));
        QCOMPARE(back.count(), 2);
        QVERIFY(back.change().isEmpty());
    }

    void theWindowShowsAnEdit() {
        const QString path = m_dir->filePath("shown.omablend");
        {
            Backend made;
            made.add("cube", {0, 0.5f, 0});
            QVERIFY(made.saveAs(path));
        }
        Open open(path);
        QVERIFY(open.ready);
        auto *card = open.window->findChild<QQuickItem *>("changeCard");
        QVERIFY(card && !card->isVisible());
        Run run({"edit", path}, json("[{'op': 'set', 'object': 0, 'move': [1, 0, 0]}, {'op': 'add', 'kind': 'cone'}]"));
        QCOMPARE(run.finish(), 0);
        QTRY_VERIFY(card->isVisible());
        QTest::keyClick(open.window, Qt::Key_B);
        QTRY_COMPARE(open.backend.count(), 1);
        QCOMPARE(open.backend.storedObjects()[0].position.x(), 0.0f);
        QTest::keyClick(open.window, Qt::Key_B);
        QTRY_COMPARE(open.backend.count(), 2);
        // As the file has it again, with nothing to save.
        QVERIFY(!open.backend.dirty());
        QTest::keyClick(open.window, Qt::Key_B, Qt::ShiftModifier);
        QTRY_VERIFY(!card->isVisible());
        QCOMPARE(open.backend.count(), 2);
        QVERIFY2(open.warnings.isEmpty(), qPrintable(open.warnings.join('\n')));
    }

    // The recipe on the board changed from the command line meanwhile: the board
    // follows, and what was chosen on it stays unless it is gone.
    void theRecipeBoardFollowsAnEdit() {
        const QString path = m_dir->filePath("board.omablend");
        {
            Backend made;
            made.add("cube", {0, 0.5f, 0});
            QVERIFY(made.saveAs(path));
        }
        const auto change = [&](const char *operations) {
            Run run({"edit", path}, json(operations));
            const int code = run.finish();
            if (code)
                qWarning() << run.err << run.out;
            return code == 0;
        };
        QVERIFY(change("[{'op': 'modifier', 'object': 0, 'type': 'recipe', 'recipe': {'name': 'Slabs', 'nodes': {'a': {'node': 'cube'},"
                       "'b': {'node': 'move', 'of': 'a', 'by': [1, 0, 0]}}, 'result': 'b'}}]"));
        Open open(path);
        QVERIFY(open.ready);
        open.backend.select(open.backend.storedObjects()[0].id);
        QTest::qWait(50);
        QTest::keyClick(open.window, Qt::Key_N);
        auto *board = open.window->findChild<QQuickItem *>("recipeBoard");
        QVERIFY(board);
        QTRY_VERIFY(board->isVisible());
        const auto nodes = [&] { return board->property("nodes").toList().size(); };
        const auto before = nodes();
        board->setProperty("chosen", "b");
        QVERIFY(change("[{'op': 'recipe', 'recipe': {'name': 'Slabs', 'nodes': {'a': {'node': 'cube'}, 'b': {'node': 'move', 'of': 'a', 'by': [2, 0, 0]},"
                       "'c': {'node': 'move', 'of': 'b', 'by': [0, 1, 0]}}, 'result': 'c'}}]"));
        QTRY_COMPARE(nodes(), before + 1);
        QVERIFY(board->isVisible());
        QCOMPARE(board->property("chosen").toString(), QString("b"));
        QVERIFY(change("[{'op': 'recipe', 'recipe': {'name': 'Slabs', 'nodes': {'a': {'node': 'cube'}}, 'result': 'a'}}]"));
        QTRY_COMPARE(nodes(), before - 1);
        QCOMPARE(board->property("chosen").toString(), QString());
        // Taken off the object, the board stays, empty, for undo to fill again.
        QVERIFY(change("[{'op': 'modifier', 'object': 0, 'index': 0, 'remove': true}]"));
        QTRY_COMPARE(nodes(), 0);
        QVERIFY(board->isVisible());
        QVERIFY2(open.warnings.isEmpty(), qPrintable(open.warnings.join('\n')));
    }

    // What a person has open isn't started over under them.
    void aSceneThatIsOpenIsNotStartedOver() {
        const QString file = scene({"A"});
        const QByteArray was = read(file);
        {
            Open open(file);
            Run over({"edit", file, "--replace"}, addOp("B"));
            QCOMPARE(over.finish(), 1);
            QVERIFY2(over.err.contains("is open in the person's window"), over.err.constData());
            QCOMPARE(names(open.backend), QStringList{"A"});
            QCOMPARE(read(file), was);
        }
        Run over({"edit", file, "--replace"}, addOp("B"));
        QVERIFY2(over.finish() == 0, over.err.constData());
        QCOMPARE(namesIn(file), QStringList{"B"});
    }

    void anEditKeepsThePersonsUnsavedWork() {
        const QString file = scene({"A"});
        Open open(file);
        open.backend.add("sphere");
        Run edit({"edit", file}, addOp("B"));
        QCOMPARE(edit.finish(), 0);
        QVERIFY2(edit.out.contains("not saved yet"), edit.out.constData());
        QCOMPARE(names(open.backend), (QStringList{"A", "Sphere", "B"}));
        QCOMPARE(namesIn(file), QStringList{"A"});
        // What is read is what the person sees, and a copy takes it along.
        Run describe({"describe", file, "--json"});
        QCOMPARE(describe.finish(), 0);
        QCOMPARE(describe.json().value("objects").toArray().size(), 3);
        Run copy({"edit", file, "--out", path("copy.omablend")}, addOp("C"));
        QCOMPARE(copy.finish(), 0);
        QCOMPARE(namesIn(path("copy.omablend")), (QStringList{"A", "Sphere", "B", "C"}));
        QCOMPARE(open.backend.count(), 3);
    }

    void aFailedEditNeverShows() {
        const QString file = scene({"A"});
        Open open(file);
        Run edit({"edit", file, "--json"}, json("[{'op': 'add', 'kind': 'cube'}, {'op': 'remove', 'object': 'Nobody'}]"));
        QCOMPARE(edit.finish(), 1);
        QCOMPARE(edit.json().value("failedAt").toInt(), 1);
        QVERIFY(edit.err.contains("Nobody"));
        QCOMPARE(names(open.backend), QStringList{"A"});
        QVERIFY(!open.backend.canUndo());
    }

    void anEditWaitsForADrag() {
        const QString file = scene({"A"});
        Open open(file);
        const int a = open.backend.storedObjects()[0].id;
        open.backend.previewTransform(a, {5, 0, 0}, {}, {1, 1, 1});
        Run edit({"edit", file}, addOp("B"));
        QTest::qWait(500);
        QCOMPARE(names(open.backend), QStringList{"A"});
        open.backend.commitTransform(a);
        QCOMPARE(edit.finish(), 0);
        QCOMPARE(names(open.backend), (QStringList{"A", "B"}));
        QCOMPARE(open.backend.storedObjects()[0].position, QVector3D(5, 0, 0));
    }

    // An agent was editing the first file while the person chose a second.
    // The edit must never follow the window to its new file.
    void anEditWaitingOnOpenStaysWithItsScene() {
        const QString first = scene({"A"}), second = scene({"B"}, "other.omablend");
        Open open(first);
        QVERIFY(open.ready);
        QVERIFY(open.window->setProperty("awaitingOpen", true));
        Run edit({"edit", first, "--json"}, addOp("For A"));
        QByteArray note;
        QTRY_VERIFY_WITH_TIMEOUT((note += edit.process.readAllStandardError()).contains("showing a dialog"), 10000);
        QVERIFY(open.backend.open(second));
        QVERIFY(open.window->setProperty("awaitingOpen", false));
        QCOMPARE(edit.finish(), 1);
        QVERIFY(!edit.json().value("ok").toBool(true));
        QVERIFY(edit.err.contains("scene"));
        QCOMPARE(namesIn(first), QStringList{"A"});
        QCOMPARE(namesIn(second), QStringList{"B"});
        QCOMPARE(names(open.backend), QStringList{"B"});
        QVERIFY(!open.backend.canUndo());

        Run next({"edit", second, "--json"}, addOp("For B"));
        QCOMPARE(next.finish(), 0);
        QVERIFY(next.json().value("inWindow").toBool());
        QCOMPARE(namesIn(second), (QStringList{"B", "For B"}));
    }

    // A copy of a scene with a drag open, of one that has keys and is held
    // apart, has it where it is seen, and so has what is taken back from it.
    void aCopyHasTheDragInIt() {
        Backend scene;
        const int a = scene.add("cube");
        const int b = scene.add("cube");
        QVERIFY(scene.setKeyAt(a, "position", 1, {0, 0, 0}) && scene.setKeyAt(a, "position", 20, {0, 0, 0}));
        scene.previewTransform(a, {2, 0, 0}, {}, {1, 1, 1});
        Backend copy;
        copy.startFrom(scene);
        copy.setColors({b}, QColor("#ff0000"));
        scene.takeFrom(copy, 1);
        QCOMPARE(scene.objects()[0].position, QVector3D(2, 0, 0));
        QCOMPARE(scene.objects()[1].color, QColor("#ff0000"));
        scene.undo();
        QCOMPARE(scene.objects()[0].position, QVector3D(2, 0, 0));
        QVERIFY(scene.objects()[1].color != QColor("#ff0000"));
    }

    // What holds the scene is said, by the session and to whoever waits, and
    // an edit given up on is never made after all.
    void whatHoldsTheSceneIsSaid() {
        const QString file = scene({"A"});
        Open open(file);
        const int a = open.backend.storedObjects()[0].id;
        QCOMPARE(open.session->state().value("busy").toBool(), false);
        QVERIFY(!open.session->state().contains("busyWith"));
        open.backend.previewTransform(a, {5, 0, 0}, {}, {1, 1, 1});
        QCOMPARE(open.session->state().value("busyWith").toString(), QString("drag"));
        Run session({"session", file});
        QCOMPARE(session.finish(), 0);
        QVERIFY2(session.out.contains("busy: in the middle of a drag"), session.out.constData());

        // From a thread of its own, as it blocks and the window is here.
        bool slow = false;
        auto given = std::async(std::launch::async, [&] {
            const LiveAnswer answer = askWindow(file, {{"do", "edit"}, {"ops", QJsonDocument::fromJson(addOp("Late")).array()}}, 600,
                                                [&] { slow = true; }, 200);
            return qMakePair(answer.status, windowBusyWith(file));
        });
        QVERIFY(QTest::qWaitFor([&] { return given.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }));
        const auto [status, with] = given.get();
        QCOMPARE(status, LiveAnswer::NoAnswer);
        QVERIFY(slow);
        QCOMPARE(with, QString("drag"));
        const QString said = noAnswerText(with, 600);
        QVERIFY2(said.contains("in the middle of a drag") && said.contains("was not made"), qPrintable(said));
        QVERIFY(noAnswerText({}, 600).contains("may or may not"));

        // The program itself says what it waits for, then goes on.
        Run edit({"edit", file, "--json"}, addOp("B"));
        QByteArray note;
        QVERIFY(QTest::qWaitFor([&] {
            note += edit.process.readAllStandardError();
            return note.contains("in the middle of a drag");
        }, 10000));
        open.backend.commitTransform(a);
        QCOMPARE(edit.finish(), 0);
        QVERIFY(edit.json().value("ok").toBool());
        QCOMPARE(names(open.backend), (QStringList{"A", "B"}));

        // A dialog that holds the scene says so too.
        open.backend.add("cube");
        scene({"A", "B", "Theirs"});
        QVERIFY(open.asked());
        QCOMPARE(open.session->state().value("busyWith").toString(), QString("dialog"));
        QVERIFY(open.answer("keep"));
        QVERIFY(QTest::qWaitFor([&] { return !open.session->state().value("busy").toBool(); }));
        QCOMPARE(open.warnings, QStringList());
    }

    void anEditLeavesEditModeAlone() {
        const QString file = scene({"A", "B"});
        Open open(file);
        open.backend.select(open.backend.storedObjects()[0].id);
        open.backend.setEditing(true);
        open.backend.setElementMode("face");
        open.backend.selectElement(2);
        Run edit({"edit", file}, json("[{'op': 'set', 'object': 'B', 'color': '#112233'}]"));
        QCOMPARE(edit.finish(), 0);
        QVERIFY(open.backend.editing());
        QCOMPARE(open.backend.elements().faces, QSet<int>{2});
        Run session({"session", file, "--json"});
        QCOMPARE(session.finish(), 0);
        const QJsonObject editing = session.json().value("editing").toObject();
        QCOMPARE(editing.value("elements").toString(), QString("face"));
        QCOMPARE(editing.value("faces").toArray(), QJsonArray{2});
    }

    void sessionSaysWhatIsSelectedAndPoints() {
        const QString file = scene({"A", "B", "C"});
        Run closed({"session", file});
        QCOMPARE(closed.finish(), 1);
        QVERIFY(closed.err.contains("No window has"));
        Run none({"session"});
        QCOMPARE(none.finish(), 0);
        QVERIFY(none.out.contains("No Omablend window is open."));

        Open open(file);
        open.backend.select(open.backend.storedObjects()[1].id);
        Run session({"session", file, "--json"});
        QCOMPARE(session.finish(), 0);
        QCOMPARE(session.json().value("active").toObject().value("name").toString(), QString("B"));
        QCOMPARE(session.json().value("selected").toArray().size(), 1);
        QCOMPARE(session.json().value("view").toObject().value("position").toArray().size(), 3);
        QCOMPARE(session.json().value("unsaved").toBool(), false);
        Run point({"session", file, "--select", "2", "--select", "A"});
        QVERIFY2(point.finish() == 0, point.err.constData());
        QCOMPARE(open.backend.selectedCount(), 2);
        QVERIFY(point.out.contains("0 \"A\"") && point.out.contains("2 \"C\""));
        QVERIFY(!open.backend.dirty() && !open.backend.canUndo());
        Run all({"session"});
        QCOMPARE(all.finish(), 0);
        QVERIFY(all.out.contains("scene.omablend: open in a window, 3 objects"));
        const QByteArray original = read(file);
        QVERIFY(QFile::link(file, path("view.png")));
        Run picture({"session", file, "--picture", path("view.png"), "--json"});
        QCOMPARE(picture.finish(), 1);
        QVERIFY(picture.json().value("error").toString().contains("over the scene"));
        QCOMPARE(read(file), original);
        QCOMPARE(open.warnings, QStringList());
    }

    void theAgentIsAsked() {
        // Omarchy's launcher, writing down what it was given.
        const QString launcher = path("omarchy-agent-prompt"), given = path("given");
        QVERIFY(write(launcher, "#!/bin/sh\nprintf '%s' \"$1\" > \"" + given.toUtf8() + ".part\" && mv \"" + given.toUtf8()
                                    + ".part\" \"" + given.toUtf8() + "\"\n"));
        QFile::setPermissions(launcher, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
        const QByteArray programs = qgetenv("PATH");
        qputenv("PATH", QFile::encodeName(m_dir->path()) + ':' + programs);
        const auto restored = qScopeGuard([&] { qputenv("PATH", programs); });

        const QString file = scene({"Leg", "Top"}, "it's a table.omablend");
        Open open(file);
        open.backend.select(open.backend.storedObjects()[1].id);
        QTest::keyClick(open.window, Qt::Key_Slash);
        QObject *dialog = open.window->findChild<QObject *>("askDialog");
        QTRY_VERIFY(dialog->property("opened").toBool());
        for (const char c : QByteArray("make it round"))
            QTest::keyClick(open.window, c);
        QTest::keyClick(open.window, Qt::Key_Return);
        QTRY_VERIFY(QFileInfo::exists(given));
        const QString prompt = read(given);
        QVERIFY2(prompt.startsWith("make it round\n") && prompt.contains("I have selected: 1 \"Top\"."), qPrintable(prompt));
        QVERIFY(prompt.contains("omablend edit '" + QString(file).replace("'", "'\\''") + "'"));
        QCOMPARE(open.backend.error(), QString());
        QCOMPARE(open.warnings, QStringList());

        // Without Omarchy it says so.
        qputenv("PATH", "/nonexistent");
        QVERIFY(!open.backend.askAgent("anything"));
        QVERIFY(open.backend.error().contains("omarchy-agent-prompt"));
    }

    // Unsaved work through a crash.

    void unsavedWorkIsKeptAndGivenBack() {
        const QString file = scene({"A"}), folder = path("recovery");
        const auto copies = [&] { return QDir(folder).entryList({"*.json"}, QDir::Files).size(); };
        Backend lost;
        QVERIFY(lost.open(file));
        auto keeper = std::make_unique<Recovery>(&lost, folder, 20);
        QTest::qWait(60);
        QCOMPARE(copies(), 0); // Nothing unsaved, nothing kept.
        lost.add("sphere");
        QTRY_COMPARE(copies(), 1);
        // It is a living window's, so no other takes it.
        Backend next;
        Recovery other(&next, folder, 20);
        QVERIFY(other.find({}).copy.isEmpty());
        // Saved, it goes; changed again, it is back.
        QVERIFY(lost.save());
        QTRY_COMPARE(copies(), 0);
        lost.rename(lost.selectedId(), "Unsaved");
        QTRY_COMPARE(copies(), 1);

        // Its window dies: the copy stays, with no one holding it.
        const QString copy = QDir(folder).entryInfoList({"*.json"}, QDir::Files)[0].absoluteFilePath();
        QTRY_VERIFY(read(copy).contains("Unsaved"));
        const QByteArray left = read(copy);
        keeper.reset();
        QCOMPARE(copies(), 0); // Ended as it should, it leaves nothing.
        QVERIFY(write(copy, left));
        QVERIFY(other.find(path("another.omablend")).copy.isEmpty());
        const Recovery::Found found = other.find(file);
        QCOMPARE(found.file, file);
        QVERIFY(other.restore(found));
        QCOMPARE(names(next), (QStringList{"A", "Unsaved"}));
        QVERIFY(next.dirty());
        QCOMPARE(namesIn(file), (QStringList{"A", "Sphere"}));
        QVERIFY(!QFileInfo::exists(copy));
        QCOMPARE(copies(), 1); // The new window's own.
        next.undo();
        QCOMPARE(names(next), (QStringList{"A", "Sphere"}));
        next.redo();
        // A file changed since is still not written over.
        scene({"Newer"});
        QVERIFY(!next.save());
        QVERIFY(next.diskConflict());
    }

    void recoveredImagesAreStillFound() {
        // The scene names its image from its own folder, which the copy isn't
        // in: given back and saved, it names it as before.
        const QString file = path("textured.omablend"), folder = path("recovery");
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(path("red.png")));
        Run made({"edit", file, "--new"}, json("[{'op': 'add', 'kind': 'cube', 'name': 'Box', 'texture': {'image': 'red.png'}}]"));
        QVERIFY2(made.finish() == 0, made.err.constData());
        const QByteArray named = json("'image': 'red.png'");
        QVERIFY(read(file).contains(named));

        Backend lost;
        QVERIFY(lost.open(file));
        Recovery keeper(&lost, folder, 20);
        lost.add("sphere");
        const auto copies = [&] { return QDir(folder).entryInfoList({"*.json"}, QDir::Files); };
        QTRY_COMPARE(copies().size(), 1);
        const QString left = path("recovery/left.json");
        QVERIFY(QFile::copy(copies()[0].absoluteFilePath(), left));

        Backend next;
        Recovery other(&next, folder, 20);
        const Recovery::Found found = other.find(file);
        QCOMPARE(found.copy, left);
        QVERIFY(other.restore(found));
        QCOMPARE(next.count(), 2);
        QCOMPARE(next.storedObjects()[0], lost.storedObjects()[0]);
        QVERIFY(next.save());
        QVERIFY(read(file).contains(named));
    }

    void aCrashedProgramsWorkIsOffered() {
        // The real program, killed with work unsaved.
        const QString state = path("state");
        qputenv("XDG_STATE_HOME", QFile::encodeName(state));
        const auto cleared = qScopeGuard([] { qunsetenv("XDG_STATE_HOME"); });
        const QString file = scene({"A"});
        {
            QProcess window;
            window.start(qEnvironmentVariable("OMABLEND"), {file});
            QTRY_COMPARE_WITH_TIMEOUT(int(askWindow(file, {{"do", "state"}}).status), int(LiveAnswer::Answered), 20000);
            // Broken on purpose under it, so the edit can't be saved.
            QVERIFY(write(file, read(file) + "\n"));
            const LiveAnswer edited = askWindow(file, {{"do", "edit"}, {"ops", QJsonDocument::fromJson(addOp("Unsaved")).array()}});
            QVERIFY(edited.reply.value("ok").toBool());
            QVERIFY(!edited.reply.value("saved").toBool());
            QTRY_VERIFY_WITH_TIMEOUT(!QDir(state + "/omablend/recovery").entryList({"*.json"}, QDir::Files).isEmpty(), 15000);
            window.kill();
            QVERIFY(window.waitForFinished());
        }
        Open open(file);
        Recovery recovery(&open.backend);
        recovery.offer(open.window, file);
        QObject *dialog = open.window->findChild<QObject *>("recoveryDialog");
        QTRY_VERIFY(dialog->property("opened").toBool());
        QTest::keyClick(open.window, Qt::Key_Return);
        QTRY_COMPARE(names(open.backend), (QStringList{"A", "Unsaved"}));
        QVERIFY(open.backend.dirty());
        QCOMPARE(open.warnings, QStringList());
    }

    void aLostReplyDoesNotSendTheEditToDisk() {
        const QString file = scene({"A"});
        QLocalServer window;
        QVERIFY(window.listen(sceneRuntimeFile(file, "sock")));
        connect(&window, &QLocalServer::newConnection, &window, [&] {
            QLocalSocket *socket = window.nextPendingConnection();
            if (socket->bytesAvailable())
                socket->disconnectFromServer();
            else
                connect(socket, &QLocalSocket::readyRead, socket, &QLocalSocket::disconnectFromServer);
        });
        Run edit({"edit", file, "--json"}, addOp("B"));
        QCOMPARE(edit.finish(), 1);
        QVERIFY(edit.json().value("error").toString().contains("window"));
        QCOMPARE(namesIn(file), QStringList{"A"});
    }

    void aWindowThatDiedIsNotWaitedFor() {
        const QString file = scene({"A"});
        QVERIFY(write(sceneRuntimeFile(file, "sock"), "")); // Nothing listens on it.
        QElapsedTimer timer;
        timer.start();
        Run edit({"edit", file}, addOp("B"));
        QVERIFY2(edit.finish() == 0, edit.err.constData());
        QVERIFY(timer.elapsed() < 5000);
        QCOMPARE(namesIn(file), (QStringList{"A", "B"}));
        Open open(file);
        Run again({"edit", file, "--json"}, addOp("C"));
        QCOMPARE(again.finish(), 0);
        QVERIFY(again.json().value("inWindow").toBool());
    }

    // A socket's path can be no longer than some hundred letters, and an edit
    // that found no window would change the file behind it.
    void longPathsStillReachTheWindow_data() {
        QTest::addColumn<int>("scene");
        QTest::addColumn<int>("runtime"); // The length of its path.
        QTest::newRow("a long scene path") << 3000 << 0;
        QTest::newRow("a long runtime folder") << 0 << 200;
        QTest::newRow("one just short enough") << 0 << 51;
        QTest::newRow("one just too long") << 0 << 52;
    }
    void longPathsStillReachTheWindow() {
        QFETCH(int, scene);
        QFETCH(int, runtime);
        const auto deep = [](QString folder, int letters) {
            for (; letters > 0; letters -= 100)
                folder += '/' + QString(std::min(letters, 100), 'x');
            return QDir().mkpath(folder) ? folder : QString();
        };
        const QString folder = deep(m_dir->path(), scene), meeting = deep(m_runtime->path(), runtime - int(m_runtime->path().size()) - 1);
        QVERIFY(!folder.isEmpty() && !meeting.isEmpty());
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(meeting));

        const QString file = folder + "/scene.omablend";
        {
            Backend backend;
            backend.rename(backend.add("cube"), "A");
            QVERIFY(backend.saveAs(file));
        }
        Open open(file);
        open.backend.rename(open.backend.add("cube"), "Unsaved");
        Run edit({"edit", file, "--json"}, addOp("B"));
        QVERIFY2(edit.finish() == 0, edit.err.constData());
        QVERIFY(edit.json().value("inWindow").toBool());
        QCOMPARE(names(open.backend), (QStringList{"A", "Unsaved", "B"}));
        QCOMPARE(namesIn(file), QStringList{"A"});
        Run session({"session", "--json"});
        QCOMPARE(session.finish(), 0);
        QVERIFY(session.out.contains("scene.omablend"));
        // Only this user's programs meet there.
        QCOMPARE(QFileInfo(sceneRuntimeFolder()).permissions() & (QFile::ReadGroup | QFile::ReadOther | QFile::ExeOther), QFile::Permissions());
        if (runtime)
            QVERIFY(QDir(sceneRuntimeFolder()).removeRecursively());
    }

    // match --fit changes the scene a window has open there, as one step.
    void aFitIsAStepInTheWindow() {
        if (!Match::Scene::available())
            QSKIP("built without Embree");
        const QString file = path("fit.omablend"), photo = path("fit.png");
        Backend scene;
        QJsonArray results;
        QString error;
        int failedAt = -1;
        const auto apply = [&](const char *ops) { return applyOps(scene, QJsonDocument::fromJson(json(ops)).array(), &results, &error, &failedAt); };
        QVERIFY(apply("[{'op': 'add', 'kind': 'cube', 'name': 'Block', 'color': '#884422'},"
                      "{'op': 'add', 'kind': 'camera', 'name': 'Camera', 'position': [1, 2, 5], 'lookAt': [0, 0, 0], 'fov': 35}]"));
        PathTrace::Settings settings;
        settings.size = {240, 180}, settings.samples = 8, settings.transparent = true;
        QVERIFY(PathTrace::render(scene.objects(), scene.objects()[1], scene.environment(), settings).image.save(photo));
        QVERIFY(apply("[{'op': 'set', 'object': 'Block', 'position': [0.2, 0, 0]}]"));
        QVERIFY(scene.saveAs(file));

        Open open(file);
        QVERIFY(open.ready);
        Run fit({"match", file, photo, "--fit", "-", "--json"}, json("[{'op': 'set', 'object': 'Block', 'position': {'fit': [0.4, 0.4, 0]}}]"));
        QVERIFY2(fit.finish() == 0, fit.err.constData());
        QVERIFY(fit.json().value("inWindow").toBool() && fit.json().value("written").toBool());
        QVERIFY(std::abs(open.backend.storedObjects()[0].position.x()) < 0.01f);
        open.backend.undo();
        QCOMPARE(open.backend.storedObjects()[0].position.x(), 0.2f);
    }
};

QTEST_MAIN(LiveSessionTests)
#include "livesession_tests.moc"
