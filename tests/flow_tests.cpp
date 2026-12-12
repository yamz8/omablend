// The flows that cross the scene, the viewport and the window: saving,
// opening and exporting through the file dialog, the question before work is
// lost, undo from the keyboard, and transforms in the viewport landing in the
// scene's undo. The real Main.qml with the real Theme, Translator and
// Backend, a fake file dialog answering in the desktop's place, and temp
// folders for every file. Every test fails on any QML warning.
//
// Tests run on Qt Quick's software renderer, where Qt Quick 3D draws nothing,
// so nothing here looks at pixels: picking and the transform maths are C++,
// and the window's part is only to hand them the pointer and the keys.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QtTest>

#include "backend.h"
#include "filepicker.h"
#include "orbitcamera.h"
#include "qmltypes.h"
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

// Answers in place of the desktop's dialog: it keeps every request, and the
// test answers the last one through the picker's signals.
class FakePicker : public FilePicker {
public:
    using FilePicker::FilePicker;
    void openScene(const QString &folder) override { asked << "open", suggested << folder; }
    void saveScene(const QString &path) override { asked << "save", suggested << path; }
    void exportObj(const QString &path) override { asked << "export", suggested << path; }
    void importObj(const QString &folder) override { asked << "import", suggested << folder; }
    void exportGltf(const QString &path) override { asked << "export", suggested << path; }
    void exportStl(const QString &path) override { asked << "export", suggested << path; }
    void saveRender(const QString &path) override { asked << "render", suggested << path; }

    QString last() const { return asked.value(asked.size() - 1); }
    void choose(const QString &path) { emit chosen(QUrl::fromLocalFile(path)); }
    void dismiss() { emit canceled(); }

    QStringList asked, suggested;
};

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so walk the items.
QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

QVector3D position(const Backend &backend, int id) { return backend.get(id).value("position").value<QVector3D>(); }

// How many steps undo holds, counted by taking them all back and redoing
// them, which leaves the scene and its selection as they were.
int undoSteps(Backend &backend) {
    const int selected = backend.selectedId();
    int steps = 0;
    for (; backend.canUndo(); ++steps)
        backend.undo();
    for (int i = 0; i < steps; ++i)
        backend.redo();
    backend.select(selected);
    return steps;
}

// The real window with a fake file dialog, as main.cpp wires it.
struct Flow {
    QTemporaryDir dir;
    Translator translator;
    Theme theme;
    FakePicker picker;
    Backend backend{&picker};
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;

    Flow()
        : translator((write(dir.filePath("language"), "en\n"), dir.filePath("language"))),
          theme(dir.filePath("omarchy")) {
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
        QObject::connect(&translator, &Translator::changed, &backend, &Backend::errorChanged);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
    }
    ~Flow() {
        QCoreApplication::removeTranslator(&translator);
        QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates));
        QGuiApplication::setLayoutDirection(Qt::LeftToRight);
    }

    bool load() {
        registerQmlTypes();
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return false;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window || !QTest::qWaitForWindowExposed(window))
            return false;
        window->requestActivate();
        return QTest::qWaitForWindowActive(window);
    }

    QString path(const QString &name) const { return dir.filePath(name); }

    QQuickItem *item(const QString &name) const {
        if (auto *found = ::item(window->contentItem(), name))
            return found;
        auto *overlay = window->contentItem()->parentItem();
        return overlay ? ::item(overlay, name) : nullptr;
    }
    QQuickItem *viewport() const { return item("viewport"); }
    OrbitCamera *orbit() const { return viewport()->findChild<OrbitCamera *>("orbit"); }
    QObject *dialog() const { return window->findChild<QObject *>("unsavedDialog"); }
    QString mode() const { return viewport()->property("mode").toString(); }
    QString text(const QString &name) const { return item(name)->property("text").toString(); }
    bool idle() const { return window->property("idle").toBool(); }

    // Where a point in the scene is on screen, in the window's pixels.
    QPoint at(const QVector3D &point) const {
        return viewport()->mapToScene(orbit()->project(point)).toPoint();
    }

    QPoint center(QQuickItem *target) const {
        return target->mapToScene(QPointF(target->width() / 2, target->height() / 2)).toPoint();
    }
    void click(QQuickItem *target) const {
        QVERIFY(target);
        // Layouts settle on the next frame.
        QTest::qWait(50);
        QTest::mouseClick(window, Qt::LeftButton, {}, center(target));
    }
    void type(const char *text) const {
        for (const char *c = text; *c; ++c)
            QTest::keyClick(window, *c);
    }
    void key(Qt::Key key, Qt::KeyboardModifiers modifiers = {}) const { QTest::keyClick(window, key, modifiers); }

    // Adds the kind with this digit through the menu Space opens, with the
    // pointer over the side panel so it lands in the middle of the view, and
    // waits for the menu to finish closing: until then it is modal, and
    // takes the next click and the window's shortcuts.
    bool addThroughMenu(Qt::Key digit) const {
        QTest::mouseMove(window, center(item("objectList")));
        const int before = backend.count();
        key(Qt::Key_Space);
        key(digit);
        auto *menu = window->findChild<QObject *>("addMenu");
        return QTest::qWaitFor([&] { return backend.count() == before + 1 && !menu->property("visible").toBool(); });
    }

    // The question about unsaved work, opened by a key and fully on screen.
    bool asked() const {
        return QTest::qWaitFor([this] { return dialog()->property("opened").toBool(); });
    }
    // Answered, and the answer acted on: the dialog acts once it has closed.
    bool answered() const {
        return QTest::qWaitFor([this] { return !dialog()->property("visible").toBool(); });
    }

    // Edits the field with this name: click, replace the text, Return.
    void edit(const QString &field, const char *text) const {
        click(item(field));
        key(Qt::Key_A, Qt::ControlModifier);
        type(text);
        key(Qt::Key_Return);
    }

    bool clean() const {
        if (!warnings.isEmpty())
            qWarning().noquote() << warnings.join('\n');
        return warnings.isEmpty();
    }
};

// A scene file of a cube and a sphere, written by a backend of its own.
bool writeScene(const QString &path) {
    Backend other;
    other.add("cube", {1, 0.5f, 0});
    other.add("sphere", {-1, 0.5f, 0});
    return other.saveAs(path);
}

} // namespace

class FlowTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        // Tests close the window; the next test still needs the application.
        QGuiApplication::setQuitOnLastWindowClosed(false);
    }

    // Saving, opening and exporting.

    void saveAsksWhereOnlyTheFirstTime() {
        Flow w;
        QVERIFY(w.load());
        QCOMPARE(w.window->title(), QString("Untitled — Omablend"));

        // An edit through the window marks the scene in the title and the
        // status line.
        QVERIFY(w.addThroughMenu(Qt::Key_1));
        QVERIFY(w.backend.dirty());
        QCOMPARE(w.window->title(), QString("Untitled ● — Omablend"));
        QCOMPARE(w.text("statusFile"), QString("Untitled ●"));

        // Ctrl+S on a scene with no file asks where, and the window's keys
        // wait for the answer.
        w.key(Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(w.picker.asked, QStringList{"save"});
        QVERIFY(w.picker.suggested.last().endsWith("Untitled.omablend"));
        QVERIFY(!w.idle());
        w.picker.choose(w.path("chair"));
        QVERIFY(w.idle());
        QCOMPARE(w.backend.filePath(), w.path("chair.omablend"));
        QVERIFY(QFile::exists(w.path("chair.omablend")));
        QVERIFY(!w.backend.dirty());
        QCOMPARE(w.window->title(), QString("chair.omablend — Omablend"));
        QCOMPARE(w.text("statusFile"), QString("chair.omablend"));

        // With a file, Ctrl+S saves in place without asking.
        QVERIFY(w.addThroughMenu(Qt::Key_2));
        QCOMPARE(w.window->title(), QString("chair.omablend ● — Omablend"));
        w.key(Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(w.picker.asked.size(), 1);
        QVERIFY(!w.backend.dirty());
        QCOMPARE(w.window->title(), QString("chair.omablend — Omablend"));
        QCOMPARE(read(w.path("chair.omablend")).count("\"kind\""), 2);

        // Undo back past the save is unsaved; redo back to it is saved again.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.dirty());
        QCOMPARE(w.text("statusFile"), QString("chair.omablend ●"));
        w.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 2);
        QVERIFY(!w.backend.dirty());
        QCOMPARE(w.text("statusFile"), QString("chair.omablend"));

        // An edit, then undo back to the saved scene, is clean again.
        w.key(Qt::Key_D, Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 3);
        QVERIFY(w.backend.dirty());
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!w.backend.dirty());
        QCOMPARE(w.window->title(), QString("chair.omablend — Omablend"));
        QVERIFY(w.clean());
    }

    void saveAsAlwaysAsks() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("first.omablend")));
        QVERIFY(w.backend.open(w.path("first.omablend")));
        const QByteArray first = read(w.path("first.omablend"));
        w.backend.add("cone");

        w.key(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(w.picker.last(), QString("save"));
        // It starts at the scene's own file.
        QCOMPARE(w.picker.suggested.last(), w.path("first.omablend"));
        w.picker.choose(w.path("second.omablend"));
        QCOMPARE(w.backend.filePath(), w.path("second.omablend"));
        QCOMPARE(w.window->title(), QString("second.omablend — Omablend"));
        QVERIFY(!w.backend.dirty());
        QCOMPARE(read(w.path("second.omablend")).count("\"kind\""), 3);
        // The file it came from is untouched.
        QCOMPARE(read(w.path("first.omablend")), first);

        // Dismissed, it changes nothing.
        w.backend.add("cone");
        w.key(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        w.picker.dismiss();
        QCOMPARE(w.backend.filePath(), w.path("second.omablend"));
        QVERIFY(w.backend.dirty());
        QCOMPARE(w.text("statusError"), QString());
        QVERIFY(w.clean());
    }

    void openReplacesTheScene() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("room.omablend")));

        w.key(Qt::Key_O, Qt::ControlModifier);
        QCOMPARE(w.picker.asked, QStringList{"open"});
        w.picker.choose(w.path("room.omablend"));
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(w.backend.filePath(), w.path("room.omablend"));
        QCOMPARE(w.window->title(), QString("room.omablend — Omablend"));
        QVERIFY(!w.backend.dirty());
        QVERIFY(!w.backend.canUndo());
        QTRY_VERIFY(w.item("row1"));
        QCOMPARE(w.text("statusCount"), QString("2 objects"));

        // A file that isn't a scene is said so, and the scene stays.
        QVERIFY(write(w.path("notes.omablend"), "hello"));
        w.key(Qt::Key_O, Qt::ControlModifier);
        w.picker.choose(w.path("notes.omablend"));
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(w.backend.filePath(), w.path("room.omablend"));
        QVERIFY(w.item("statusError")->isVisible());
        QVERIFY(w.text("statusError").contains("notes.omablend"));
        QVERIFY(w.clean());
    }

    void exportWritesAnObj() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("room.omablend")));
        QVERIFY(w.backend.open(w.path("room.omablend")));

        // Ctrl+E offers the formats; OBJ is the first.
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_1);
        QCOMPARE(w.picker.asked, QStringList{"export"});
        QCOMPARE(w.picker.suggested.last(), w.path("room.obj"));
        w.picker.choose(w.path("room.obj"));
        QVERIFY(read(w.path("room.obj")).contains("\nf "));
        QVERIFY(QFile::exists(w.path("room.mtl")));
        // Exporting is not saving: the scene keeps its file and its state.
        QCOMPARE(w.backend.filePath(), w.path("room.omablend"));
        QVERIFY(!w.backend.dirty());
        QCOMPARE(w.text("statusError"), QString());

        // Never over the scene itself, once the menu has finished closing:
        // until then it is modal and holds the window's keys.
        QTRY_VERIFY(!w.window->findChild<QObject *>("exportMenu")->property("visible").toBool());
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_1);
        w.picker.choose(w.path("room.omablend"));
        QVERIFY(w.item("statusError")->isVisible());
        QVERIFY(read(w.path("room.omablend")).startsWith("{"));
        QVERIFY(w.clean());
    }

    void aFailedSaveSaysWhy() {
        Flow w;
        QVERIFY(w.load());
        // A folder that is a file can't be written in, whoever runs the test.
        QVERIFY(write(w.path("blocked"), "a file, not a folder"));
        w.backend.add("cube");

        w.key(Qt::Key_S, Qt::ControlModifier);
        w.picker.choose(w.path("blocked/scene.omablend"));
        QVERIFY(w.idle());
        QVERIFY(!w.backend.error().isEmpty());
        QVERIFY(w.item("statusError")->isVisible());
        QCOMPARE(w.text("statusError"), w.backend.error());
        QVERIFY(w.text("statusError").contains("scene.omablend"));
        QCOMPARE(w.backend.filePath(), QString());
        QVERIFY(w.backend.dirty());
        QCOMPARE(w.window->title(), QString("Untitled ● — Omablend"));

        // A save that works clears it.
        w.key(Qt::Key_S, Qt::ControlModifier);
        w.picker.choose(w.path("scene.omablend"));
        QCOMPARE(w.text("statusError"), QString());
        QVERIFY(!w.item("statusError")->isVisible());

        // Saving in place fails the same way once the folder has gone.
        QVERIFY(QDir(w.path("sub")).mkpath("."));
        QVERIFY(w.backend.saveAs(w.path("sub/scene.omablend")));
        QVERIFY(QDir(w.path("sub")).removeRecursively());
        QVERIFY(write(w.path("sub"), "now a file"));
        w.backend.add("sphere");
        const int asked = w.picker.asked.size();
        w.key(Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(w.picker.asked.size(), asked);
        QVERIFY(w.item("statusError")->isVisible());
        QCOMPARE(w.text("statusError"), w.backend.error());
        QVERIFY(w.backend.dirty());
        QCOMPARE(w.window->title(), QString("scene.omablend ● — Omablend"));
        QVERIFY(w.clean());
    }

    // The question before work is lost.

    void everyWayOutAsks() {
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube");
        QVERIFY(w.backend.dirty());

        // Q, Escape: everything stays.
        w.key(Qt::Key_Q);
        QVERIFY(w.asked());
        QVERIFY(!w.idle());
        w.key(Qt::Key_Escape);
        QVERIFY(w.answered());
        QVERIFY(w.window->isVisible());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.dirty());
        QVERIFY(w.idle());

        // Closing the window, Cancel.
        w.window->close();
        QVERIFY(w.asked());
        w.click(w.item("cancelButton"));
        QVERIFY(w.answered());
        QVERIFY(w.window->isVisible());
        QCOMPARE(w.backend.count(), 1);

        // Ctrl+N, Escape.
        w.key(Qt::Key_N, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.key(Qt::Key_Escape);
        QVERIFY(w.answered());
        QCOMPARE(w.backend.count(), 1);

        // Ctrl+O, Cancel: no dialog to open a file either.
        w.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(w.asked());
        QVERIFY(w.picker.asked.isEmpty());
        w.click(w.item("cancelButton"));
        QVERIFY(w.answered());
        QVERIFY(w.picker.asked.isEmpty());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.dirty());

        // The keys work again after all that.
        w.key(Qt::Key_D, Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 2);
        QVERIFY(w.clean());
    }

    void discardGoesAhead() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("room.omablend")));

        // Ctrl+N, Discard: a new scene.
        w.backend.add("cube");
        w.key(Qt::Key_N, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("discardButton"));
        QVERIFY(w.answered());
        QCOMPARE(w.backend.count(), 0);
        QVERIFY(!w.backend.dirty());

        // Ctrl+O, Discard: the file dialog. Dismissing it keeps the scene.
        w.backend.add("cube");
        w.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("discardButton"));
        QVERIFY(w.answered());
        QCOMPARE(w.picker.asked, QStringList{"open"});
        w.picker.dismiss();
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.dirty());
        QVERIFY(w.idle());

        // A file that doesn't open keeps it too.
        w.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("discardButton"));
        QVERIFY(w.answered());
        w.picker.choose(w.path("missing.omablend"));
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.dirty());
        QVERIFY(w.item("statusError")->isVisible());

        // And one that does replaces it.
        w.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("discardButton"));
        QVERIFY(w.answered());
        w.picker.choose(w.path("room.omablend"));
        QCOMPARE(w.backend.count(), 2);
        QVERIFY(!w.backend.dirty());

        // Q, Discard: the window closes, and nothing is saved.
        const QByteArray saved = read(w.path("room.omablend"));
        w.backend.add("cone");
        w.key(Qt::Key_Q);
        QVERIFY(w.asked());
        w.click(w.item("discardButton"));
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(read(w.path("room.omablend")), saved);
        QVERIFY(w.clean());
    }

    void saveThenGoOnWithAFile() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("room.omablend")));
        QVERIFY(w.backend.open(w.path("room.omablend")));

        // Ctrl+N, Save: saved in place, then the new scene.
        w.backend.add("cone");
        w.key(Qt::Key_N, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.key(Qt::Key_Return);
        QVERIFY(w.answered());
        QVERIFY(w.picker.asked.isEmpty());
        QCOMPARE(read(w.path("room.omablend")).count("\"kind\""), 3);
        QCOMPARE(w.backend.count(), 0);
        QCOMPARE(w.backend.filePath(), QString());

        // A save that fails goes no further, and says why.
        QVERIFY(QDir(w.path("sub")).mkpath("."));
        QVERIFY(w.backend.open(w.path("room.omablend")));
        QVERIFY(QFile::copy(w.path("room.omablend"), w.path("sub/room.omablend")));
        QVERIFY(w.backend.open(w.path("sub/room.omablend")));
        QVERIFY(QDir(w.path("sub")).removeRecursively());
        QVERIFY(write(w.path("sub"), "now a file"));
        w.backend.add("cone");
        w.key(Qt::Key_Q);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        QTest::qWait(100);
        QVERIFY(w.window->isVisible());
        QCOMPARE(w.backend.count(), 4);
        QVERIFY(w.backend.dirty());
        QVERIFY(w.item("statusError")->isVisible());
        QVERIFY(w.idle());

        // Q, Save with a file that can be written: saved, then closed.
        QVERIFY(w.backend.saveAs(w.path("room.omablend")));
        w.backend.add("cube");
        w.key(Qt::Key_Q);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(read(w.path("room.omablend")).count("\"kind\""), 5);
        QVERIFY(w.clean());
    }

    void saveThenGoOnWithoutAFile() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(write(w.path("blocked"), "a file, not a folder"));
        w.backend.add("cube");

        // Ctrl+N, Save, the dialog dismissed: nothing goes on.
        w.key(Qt::Key_N, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        QCOMPARE(w.picker.asked, QStringList{"save"});
        QVERIFY(!w.idle());
        // The new scene waits on the save.
        QCOMPARE(w.backend.count(), 1);
        w.picker.dismiss();
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.dirty());
        QVERIFY(w.idle());
        QVERIFY(w.window->property("pending").isNull());

        // Ctrl+N, Save, a save that fails: nothing goes on.
        w.key(Qt::Key_N, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        w.picker.choose(w.path("blocked/scene.omablend"));
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.dirty());
        QVERIFY(w.item("statusError")->isVisible());
        QVERIFY(w.idle());

        // Ctrl+N, Save, saved: then the new scene.
        w.key(Qt::Key_N, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        w.picker.choose(w.path("first.omablend"));
        QCOMPARE(read(w.path("first.omablend")).count("\"kind\""), 1);
        QCOMPARE(w.backend.count(), 0);
        QCOMPARE(w.backend.filePath(), QString());
        QCOMPARE(w.window->title(), QString("Untitled — Omablend"));

        // Ctrl+O, Save, saved: then the dialog to open a file.
        w.backend.add("sphere");
        w.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        QCOMPARE(w.picker.last(), QString("save"));
        w.picker.choose(w.path("second.omablend"));
        QCOMPARE(w.picker.last(), QString("open"));
        w.picker.choose(w.path("first.omablend"));
        QCOMPARE(w.backend.filePath(), w.path("first.omablend"));
        QCOMPARE(w.backend.count(), 1);

        // Closing the window, Save: the scene has a file now, so it saves in
        // place and closes.
        w.backend.add("cone");
        w.window->close();
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(read(w.path("first.omablend")).count("\"kind\""), 2);
        QVERIFY(w.clean());
    }

    void quitWaitsOnTheSaveDialog() {
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube");

        // Q, Save, dismissed: the window stays.
        w.key(Qt::Key_Q);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        QVERIFY(w.window->isVisible());
        w.picker.dismiss();
        QTest::qWait(100);
        QVERIFY(w.window->isVisible());

        // Q, Save, saved: it closes only then.
        w.key(Qt::Key_Q);
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        QTest::qWait(100);
        QVERIFY(w.window->isVisible());
        w.picker.choose(w.path("scene.omablend"));
        QTRY_VERIFY(!w.window->isVisible());
        QVERIFY(QFile::exists(w.path("scene.omablend")));
        QVERIFY(w.clean());
    }

    void aSaveDialogStillOutAnswersForTheClose() {
        // A save dialog is out when the window is asked to close, and Save
        // is chosen: the close goes on once that dialog saves, and only then.
        for (const bool saveAs : {true, false}) {
            Flow w;
            QVERIFY(w.load());
            w.backend.add("cube");
            w.key(Qt::Key_S, saveAs ? Qt::ControlModifier | Qt::ShiftModifier : Qt::ControlModifier);
            QCOMPARE(w.picker.asked, QStringList{"save"});
            // The window's keys wait on it, Q among them.
            w.key(Qt::Key_Q);
            QTest::qWait(100);
            QVERIFY(!w.dialog()->property("visible").toBool());

            // The close button doesn't.
            w.window->close();
            QVERIFY(w.asked());
            w.click(w.item("saveButton"));
            QVERIFY(w.answered());
            QVERIFY(w.window->isVisible());
            w.picker.choose(w.path("scene.omablend"));
            QVERIFY(QFile::exists(w.path("scene.omablend")));
            QTRY_VERIFY(!w.window->isVisible());
            QVERIFY(w.clean());
        }

        // Dismissed, the close doesn't go on, and the keys come back.
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube");
        w.key(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        w.window->close();
        QVERIFY(w.asked());
        w.click(w.item("saveButton"));
        QVERIFY(w.answered());
        w.picker.dismiss();
        QTest::qWait(100);
        QVERIFY(w.window->isVisible());
        QVERIFY(w.idle());
        QVERIFY(w.window->property("pending").isNull());
        QCOMPARE(w.picker.asked, QStringList{"save"});
        QVERIFY(w.clean());
    }

    void keysDuringTheClosingQuestionLoseNothing() {
        // The dialog acts once its closing animation ends; keys pressed
        // meanwhile must never discard the scene without an answer.
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube");
        w.key(Qt::Key_N, Qt::ControlModifier);
        QVERIFY(w.asked());
        w.key(Qt::Key_Escape);
        w.key(Qt::Key_N, Qt::ControlModifier);
        w.key(Qt::Key_O, Qt::ControlModifier);
        w.key(Qt::Key_Q);
        QTest::qWait(400);
        // Whatever reopened, cancel it.
        if (w.dialog()->property("visible").toBool()) {
            QVERIFY(w.asked());
            w.key(Qt::Key_Escape);
            QVERIFY(w.answered());
        }
        QVERIFY(w.window->isVisible());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.picker.asked.isEmpty());
        QVERIFY(w.window->property("pending").isNull());
        QVERIFY(w.clean());
    }

    // Undo and redo from the keyboard.

    void undoAndRedoEveryKindOfEdit() {
        Flow w;
        QVERIFY(w.load());

        // Add, through the menu.
        QVERIFY(w.addThroughMenu(Qt::Key_1));
        const int cube = w.backend.selectedId();
        const float startX = position(w.backend, cube).x();
        // A field.
        w.edit("positionX", "2");
        QCOMPARE(position(w.backend, cube).x(), 2.0f);
        // A swatch.
        w.click(w.item("swatch0"));
        const QColor red = w.theme.colors().value("red").value<QColor>();
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), red);
        // The name.
        w.key(Qt::Key_F2);
        w.type("Box");
        w.key(Qt::Key_Return);
        // Duplicate, then delete the copy.
        w.key(Qt::Key_D, Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 2);
        const int copy = w.backend.selectedId();
        w.key(Qt::Key_Delete);
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(undoSteps(w.backend), 6);

        // Back, one step at a time, the panel following.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(w.backend.selectedId(), copy);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 1);
        w.backend.select(cube);
        QCOMPARE(w.text("nameField"), QString("Box"));
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.text("nameField"), QString("Cube"));
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.backend.get(cube).value("color").value<QColor>() != red);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(position(w.backend, cube).x(), startX);
        QCOMPARE(w.text("positionX"), QString::number(startX, 'f', 2));
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 0);
        QVERIFY(!w.backend.dirty());
        // Nothing more to undo.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 0);

        // And forward again.
        for (int i = 0; i < 6; ++i)
            w.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 1);
        w.backend.select(cube);
        QCOMPARE(w.text("nameField"), QString("Box"));
        QCOMPARE(w.text("positionX"), QString("2.00"));
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), red);
        QVERIFY(!w.backend.canRedo());
        QVERIFY(w.clean());
    }

    // The viewport and the scene.

    void grabMoveReturnIsOneStep() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        const QPoint start = w.at({0, 0.5f, 0});
        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        QVERIFY(!w.idle());
        QVERIFY(w.item("statusHint")->isVisible());
        QTest::mouseMove(w.window, start + QPoint(40, 0));
        QTest::mouseMove(w.window, start + QPoint(80, 0));
        const QVector3D moved = position(w.backend, cube);
        QVERIFY(moved.x() > 0.2f);
        // The properties follow the drag.
        QCOMPARE(w.text("positionX"), QString::number(moved.x(), 'f', 2));
        w.key(Qt::Key_Return);
        QCOMPARE(w.mode(), QString());
        QCOMPARE(position(w.backend, cube), moved);
        QCOMPARE(undoSteps(w.backend), 2);

        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(position(w.backend, cube), QVector3D(0, 0.5f, 0));
        QCOMPARE(w.backend.count(), 1);
        w.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(position(w.backend, cube), moved);

        // A left click confirms too.
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(80, 40));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, start + QPoint(80, 40));
        QCOMPARE(w.mode(), QString());
        QCOMPARE(w.backend.selectedId(), cube);
        QCOMPARE(undoSteps(w.backend), 3);
        QVERIFY(w.clean());
    }

    void grabEscapeLeavesNoStep() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("room.omablend")));
        QVERIFY(w.backend.open(w.path("room.omablend")));
        const int cube = w.backend.objects().first().id;
        w.backend.select(cube);
        const QVector3D was = position(w.backend, cube);
        const QPoint start = w.at(was);
        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(0, -60));
        QVERIFY(position(w.backend, cube) != was);
        QVERIFY(w.backend.dirty());
        w.key(Qt::Key_Escape);
        QCOMPARE(w.mode(), QString());
        QCOMPARE(position(w.backend, cube), was);
        QVERIFY(!w.backend.canUndo());
        QVERIFY(!w.backend.dirty());
        QCOMPARE(w.window->title(), QString("room.omablend — Omablend"));
        // Escape belonged to the transform: the selection stays.
        QCOMPARE(w.backend.selectedId(), cube);

        // A right click cancels as well.
        w.key(Qt::Key_R);
        QTest::mouseMove(w.window, start + QPoint(60, 60));
        QTest::mouseClick(w.window, Qt::RightButton, {}, start + QPoint(60, 60));
        QCOMPARE(w.mode(), QString());
        QVERIFY(!w.backend.canUndo());
        QVERIFY(!w.backend.dirty());
        QVERIFY(w.clean());
    }

    void grabReturnWithoutMovingAddsNoStep() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        for (const Qt::Key key : {Qt::Key_G, Qt::Key_R, Qt::Key_S}) {
            w.key(key);
            QVERIFY(w.mode() != QString());
            w.key(Qt::Key_Return);
            QCOMPARE(w.mode(), QString());
        }
        QCOMPARE(undoSteps(w.backend), 1);
        QCOMPARE(position(w.backend, cube), QVector3D(0, 0.5f, 0));
        QVERIFY(w.clean());
    }

    void severalObjectsThroughTheWindow() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {-2, 0.5f, 0});
        const int sphere = w.backend.add("sphere", {0, 0.5f, 0});
        const int cone = w.backend.add("cone", {2, 0.5f, 0});
        QTRY_VERIFY(w.item("row2"));
        auto rowSays = [&](int row, const char *role) { return w.item(QString("row%1").arg(row))->property(role).toBool(); };

        // The list: a click selects one, Shift+click and Ctrl+click add.
        w.click(w.item("row0"));
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ShiftModifier, w.center(w.item("row2")));
        QCOMPARE(w.backend.selectedIds(), (QList<int>{cube, cone}));
        QCOMPARE(w.backend.selectedId(), cone);
        QTRY_VERIFY(rowSays(0, "itemSelected") && rowSays(2, "itemSelected") && !rowSays(1, "itemSelected"));
        QVERIFY(rowSays(2, "itemActive") && !rowSays(0, "itemActive"));
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ControlModifier, w.center(w.item("row1")));
        QCOMPARE(w.backend.selectedCount(), 3);
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ControlModifier, w.center(w.item("row1")));
        QCOMPARE(w.backend.selectedIds(), (QList<int>{cube, cone}));
        QCOMPARE(w.backend.selectedId(), cube);
        // The status line and the properties say how many, and the fields
        // are the active object's.
        QVERIFY(w.item("statusSelected")->isVisible());
        QCOMPARE(w.text("statusSelected"), QString("2 selected"));
        QVERIFY(w.item("selectionCount")->isVisible());
        QCOMPARE(w.text("selectionCount"), QString("2 objects selected"));
        QCOMPARE(w.text("nameField"), QString("Cube"));
        QCOMPARE(w.text("positionX"), QString("-2.00"));

        // G moves both, one step; Ctrl+Z takes back both.
        const QPoint start = w.at({0, 0.5f, 0});
        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(40, 0));
        QTest::mouseMove(w.window, start + QPoint(80, 0));
        const float dx = position(w.backend, cube).x() + 2;
        QVERIFY(dx > 0.2f);
        QCOMPARE(position(w.backend, cone).x() - 2, dx);
        QCOMPARE(position(w.backend, sphere).x(), 0.0f);
        w.key(Qt::Key_Return);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(position(w.backend, cube), QVector3D(-2, 0.5f, 0));
        QCOMPARE(position(w.backend, cone), QVector3D(2, 0.5f, 0));
        QCOMPARE(w.backend.count(), 3);
        // Escape puts both back mid-scale.
        w.key(Qt::Key_S);
        QTest::mouseMove(w.window, start + QPoint(160, 0));
        QVERIFY(position(w.backend, cone).x() > 2.5f);
        w.key(Qt::Key_Escape);
        QCOMPARE(position(w.backend, cube), QVector3D(-2, 0.5f, 0));
        QCOMPARE(position(w.backend, cone), QVector3D(2, 0.5f, 0));
        QCOMPARE(w.backend.get(cone).value("scale").value<QVector3D>(), QVector3D(1, 1, 1));
        QCOMPARE(w.backend.selectedIds(), (QList<int>{cube, cone}));

        // A swatch colors both, one step.
        w.click(w.item("swatch5"));
        const QColor blue = w.theme.colors().value("blue").value<QColor>();
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), blue);
        QCOMPARE(w.backend.get(cone).value("color").value<QColor>(), blue);
        QVERIFY(w.backend.get(sphere).value("color").value<QColor>() != blue);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.backend.get(cube).value("color").value<QColor>() != blue);
        QVERIFY(w.backend.get(cone).value("color").value<QColor>() != blue);
        // So does the hex field.
        w.edit("colorField", "123456");
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), QColor("#123456"));
        QCOMPARE(w.backend.get(cone).value("color").value<QColor>(), QColor("#123456"));
        // A color typed and left by a click on another row goes to the
        // objects selected when the typing began.
        w.click(w.item("colorField"));
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("abcdef");
        w.click(w.item("row1"));
        QCOMPARE(w.backend.selectedIds(), QList<int>{sphere});
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), QColor("#abcdef"));
        QCOMPARE(w.backend.get(cone).value("color").value<QColor>(), QColor("#abcdef"));
        QVERIFY(w.backend.get(sphere).value("color").value<QColor>() != QColor("#abcdef"));
        // The same when the selection changes under the field first.
        w.backend.selectObjects({cube, cone});
        w.click(w.item("colorField"));
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("fedcba");
        w.backend.select(sphere);
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), QColor("#fedcba"));
        QCOMPARE(w.backend.get(cone).value("color").value<QColor>(), QColor("#fedcba"));
        QVERIFY(w.backend.get(sphere).value("color").value<QColor>() != QColor("#fedcba"));
        w.backend.selectObjects({cube, cone});
        // A name edits the active object alone.
        w.edit("nameField", "Box");
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Box"));
        QCOMPARE(w.backend.get(cone).value("name").toString(), QString("Cone"));

        // Shift+D copies both, and the copies are selected; Delete takes
        // them both away again, each one step.
        const int stepsBefore = undoSteps(w.backend);
        w.backend.selectObjects({cube, cone});
        w.key(Qt::Key_D, Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 5);
        QCOMPARE(w.backend.selectedCount(), 2);
        QVERIFY(!w.backend.selectedIds().contains(cube));
        w.key(Qt::Key_Delete);
        QCOMPARE(w.backend.count(), 3);
        QCOMPARE(w.backend.selectedCount(), 0);
        w.backend.selectObjects({cube, cone});
        w.key(Qt::Key_Delete);
        QCOMPARE(w.backend.count(), 1);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 3);
        QCOMPARE(w.backend.selectedIds(), (QList<int>{cube, cone}));
        QCOMPARE(undoSteps(w.backend), stepsBefore + 2);

        // Tab edits the active object's mesh, the others staying selected;
        // taking another out keeps edit mode, and a new active object ends it.
        w.backend.selectObjects({cube, cone});
        w.backend.toggleSelected(cone);
        w.backend.toggleSelected(cone);
        QCOMPARE(w.backend.selectedId(), cone);
        w.key(Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        QCOMPARE(w.backend.editId(), cone);
        QCOMPARE(w.backend.selectedIds(), (QList<int>{cube, cone}));
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ShiftModifier, w.center(w.item("row0")));
        QVERIFY(w.backend.editing());
        QCOMPARE(w.backend.selectedIds(), QList<int>{cone});
        QTest::mouseClick(w.window, Qt::LeftButton, Qt::ShiftModifier, w.center(w.item("row1")));
        QVERIFY(!w.backend.editing());
        QCOMPARE(w.backend.selectedId(), sphere);

        // Down walks on from the active object, selecting one alone.
        w.backend.selectObjects({cube, cone});
        w.key(Qt::Key_Down);
        QCOMPARE(w.backend.selectedIds(), QList<int>{sphere});
        QVERIFY(!w.item("statusSelected")->isVisible());
        QVERIFY(!w.item("selectionCount")->isVisible());
        QVERIFY(w.clean());
    }

    void hidingAndShowingThroughTheWindow() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {-2, 0.5f, 0});
        const int sphere = w.backend.add("sphere", {0, 0.5f, 0});
        const int cone = w.backend.add("cone", {2, 0.5f, 0});
        QTRY_VERIFY(w.item("row2"));
        w.backend.selectObjects({cube, sphere});

        // H hides the selection, which is then empty; the rows show it.
        w.key(Qt::Key_H);
        QVERIFY(!w.backend.get(cube).value("visible").toBool());
        QVERIFY(!w.backend.get(sphere).value("visible").toBool());
        QVERIFY(w.backend.get(cone).value("visible").toBool());
        QCOMPARE(w.backend.selectedCount(), 0);
        QTRY_VERIFY(!w.item("row0")->property("itemVisible").toBool());
        QVERIFY(w.item("row2")->property("itemVisible").toBool());
        QVERIFY(w.backend.dirty());
        // A click where a hidden object is selects nothing.
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({0, 0.5f, 0}));
        QCOMPARE(w.backend.selectedId(), -1);
        // The list still selects it.
        w.click(w.item("row1"));
        QCOMPARE(w.backend.selectedId(), sphere);

        // The eye shows it again, without changing the selection.
        w.click(w.item("eye0"));
        QVERIFY(w.backend.get(cube).value("visible").toBool());
        QCOMPARE(w.backend.selectedIds(), QList<int>{sphere});
        // And hides one, which leaves the selection.
        w.click(w.item("eye1"));
        QVERIFY(w.backend.get(sphere).value("visible").toBool());
        w.click(w.item("eye1"));
        QVERIFY(!w.backend.get(sphere).value("visible").toBool());
        QCOMPARE(w.backend.selectedCount(), 0);

        // Alt+H shows everything; Ctrl+Z hides them again.
        w.key(Qt::Key_H, Qt::AltModifier);
        QVERIFY(w.backend.get(sphere).value("visible").toBool());
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!w.backend.get(sphere).value("visible").toBool());
        QVERIFY(w.backend.get(cube).value("visible").toBool());

        // It is saved, and reads back hidden.
        QVERIFY(w.backend.saveAs(w.path("hidden.omablend")));
        Backend other;
        QVERIFY(other.open(w.path("hidden.omablend")));
        QVERIFY(!other.objects()[1].visible);
        QVERIFY(other.objects()[0].visible);
        QVERIFY(w.clean());
    }

    void undoDuringATransformTakesBackOnlyTheTransform() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        w.backend.setColor(cube, QColor("#123456"));
        const QPoint start = w.at({0, 0.5f, 0});
        const QVariantMap before = w.backend.get(cube);
        for (const Qt::Key key : {Qt::Key_G, Qt::Key_R, Qt::Key_S}) {
            QTest::mouseMove(w.window, start + QPoint(30, 0));
            w.key(key);
            QTest::mouseMove(w.window, start + QPoint(70, 40));
            QVERIFY(w.backend.get(cube) != before);

            // Ctrl+Z mid-transform cancels it, as Escape does: the object
            // goes back to where it began, and nothing from before the
            // transform is touched.
            w.key(Qt::Key_Z, Qt::ControlModifier);
            QCOMPARE(w.mode(), QString());
            QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>(), QVector3D(0, 0.5f, 0));
            QCOMPARE(w.backend.get(cube).value("rotation").value<QVector3D>(), QVector3D(0, 0, 0));
            QCOMPARE(w.backend.get(cube).value("scale").value<QVector3D>(), QVector3D(1, 1, 1));
            QCOMPARE(w.backend.count(), 1);
            QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), QColor("#123456"));
            QCOMPARE(undoSteps(w.backend), 2);
            // And the pointer moves nothing any more.
            QTest::mouseMove(w.window, start + QPoint(120, 30));
            QCOMPARE(position(w.backend, cube), QVector3D(0, 0.5f, 0));
        }
        // With the transform over, Ctrl+Z is the window's undo again.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.backend.get(cube).value("color").value<QColor>() != QColor("#123456"));
        QVERIFY(w.clean());
    }

    void theStatusLineShowsTheAxis() {
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube", {0, 0.5f, 0});
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        QVERIFY(w.item("statusFile")->isVisible());
        QVERIFY(!w.item("statusHint")->isVisible());

        w.key(Qt::Key_G);
        QVERIFY(w.text("statusHint").startsWith("Moving freely"));
        QVERIFY(!w.item("statusFile")->isVisible());
        w.key(Qt::Key_X);
        QCOMPARE(w.viewport()->property("axis").toString(), QString("x"));
        QVERIFY(w.text("statusHint").startsWith("Moving along X"));
        w.key(Qt::Key_Y);
        QVERIFY(w.text("statusHint").startsWith("Moving along Y"));
        w.key(Qt::Key_Y);
        QVERIFY(w.text("statusHint").startsWith("Moving freely"));
        w.key(Qt::Key_R);
        QVERIFY(w.text("statusHint").startsWith("Rotating freely"));
        w.key(Qt::Key_Z);
        QVERIFY(w.text("statusHint").startsWith("Rotating around Z"));
        w.key(Qt::Key_S);
        QVERIFY(w.text("statusHint").startsWith("Scaling evenly"));
        w.key(Qt::Key_X);
        QVERIFY(w.text("statusHint").startsWith("Scaling along X"));
        w.key(Qt::Key_Escape);
        QVERIFY(!w.item("statusHint")->isVisible());
        QVERIFY(w.item("statusFile")->isVisible());
        QVERIFY(!w.backend.canRedo());
        QCOMPARE(undoSteps(w.backend), 1);
        QVERIFY(w.clean());
    }

    void aClickInTheViewportSelects() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int sphere = w.backend.add("sphere", {1.5f, 0.5f, 0});
        QTRY_VERIFY(w.item("row1"));

        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({-1.5f, 0.5f, 0}));
        QCOMPARE(w.backend.selectedId(), cube);
        QCOMPARE(w.text("nameField"), QString("Cube"));
        QCOMPARE(w.text("positionX"), QString("-1.50"));
        QTRY_VERIFY(w.item("row0")->property("itemSelected").toBool());
        QVERIFY(!w.item("row1")->property("itemSelected").toBool());

        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({1.5f, 0.5f, 0}));
        QCOMPARE(w.backend.selectedId(), sphere);
        QCOMPARE(w.text("nameField"), QString("Sphere"));
        QTRY_VERIFY(w.item("row1")->property("itemSelected").toBool());

        // Empty ground clears it, and the panel says so.
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.viewport()->mapToScene({20, 20}).toPoint());
        QCOMPARE(w.backend.selectedId(), -1);
        QVERIFY(w.item("noSelection")->isVisible());
        // Selecting is not an edit.
        QCOMPARE(undoSteps(w.backend), 2);
        QVERIFY(w.clean());
    }

    void aClickInTheViewportCommitsTheFieldBeingEdited() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int sphere = w.backend.add("sphere", {1.5f, 0.5f, 0});
        w.backend.select(cube);

        // Typing in the cube's height, then a click on the sphere.
        w.click(w.item("positionY"));
        QTest::keyClick(w.window, Qt::Key_A, Qt::ControlModifier);
        w.type("3");
        QVERIFY(w.window->property("typing").toBool());
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({1.5f, 0.5f, 0}));

        // The edit lands on the cube, the sphere is selected, and the
        // keyboard is the viewport's again.
        QCOMPARE(position(w.backend, cube).y(), 3.0f);
        QCOMPARE(position(w.backend, sphere).y(), 0.5f);
        QCOMPARE(w.backend.selectedId(), sphere);
        QCOMPARE(w.text("positionY"), QString("0.50"));
        QCOMPARE(w.text("nameField"), QString("Sphere"));
        QVERIFY(w.viewport()->hasActiveFocus());
        QVERIFY(!w.window->property("typing").toBool());
        QCOMPARE(undoSteps(w.backend), 3);

        // So G works straight away, on the sphere.
        QTest::mouseMove(w.window, w.at({1.5f, 0.5f, 0}));
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        w.key(Qt::Key_Escape);
        QVERIFY(w.clean());
    }

    void transformKeysAreDeadWhileTyping() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.key(Qt::Key_F2);
        QVERIFY(w.item("nameField")->hasActiveFocus());
        w.key(Qt::Key_End);
        w.type("gx");
        w.key(Qt::Key_R);
        w.key(Qt::Key_S);
        QCOMPARE(w.mode(), QString());
        // The window's Ctrl keys wait too.
        w.key(Qt::Key_S, Qt::ControlModifier);
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Cubegxrs"));
        QVERIFY(w.picker.asked.isEmpty());
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(undoSteps(w.backend), 2);

        // Ctrl+Z in a field takes back the typing, not the scene's last step.
        w.key(Qt::Key_F2);
        w.key(Qt::Key_End);
        w.type("y");
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.text("nameField"), QString("Cubegxrs"));
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Cubegxrs"));
        w.key(Qt::Key_Escape);
        QCOMPARE(w.mode(), QString());
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(undoSteps(w.backend), 2);
        QVERIFY(w.clean());
    }

    void aDialogMidTransformPutsTheObjectBack() {
        // Closing the window mid-grab asks, since the grab is unsaved; the
        // question takes the keyboard, which cancels the grab, so the scene
        // is clean again by the time it is answered.
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("room.omablend")));
        QVERIFY(w.backend.open(w.path("room.omablend")));
        const int cube = w.backend.objects().first().id;
        w.backend.select(cube);
        const QVector3D was = position(w.backend, cube);
        QTest::mouseMove(w.window, w.at(was));
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, w.at(was) + QPoint(60, 0));
        QVERIFY(w.backend.dirty());

        w.window->close();
        QVERIFY(w.asked());
        QCOMPARE(w.mode(), QString());
        QCOMPARE(position(w.backend, cube), was);
        QVERIFY(!w.backend.dirty());
        w.key(Qt::Key_Escape);
        QVERIFY(w.answered());
        QVERIFY(w.window->isVisible());
        QCOMPARE(position(w.backend, cube), was);
        QVERIFY(!w.backend.canUndo());

        // Discard then closes without touching the file.
        const QByteArray saved = read(w.path("room.omablend"));
        QTest::mouseMove(w.window, w.at(was));
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, w.at(was) + QPoint(60, 0));
        w.window->close();
        QVERIFY(w.asked());
        w.click(w.item("discardButton"));
        QTRY_VERIFY(!w.window->isVisible());
        QCOMPARE(read(w.path("room.omablend")), saved);
        QVERIFY(w.clean());
    }

    void aTransformDoesntStartWhileASaveIsOut() {
        // What is saved is what the scene was when the save was asked for,
        // never an object halfway through a grab.
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.key(Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(w.picker.last(), QString("save"));
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}) + QPoint(80, 0));
        QCOMPARE(w.mode(), QString());
        QCOMPARE(position(w.backend, cube), QVector3D(0, 0.5f, 0));
        w.picker.choose(w.path("scene.omablend"));
        QVERIFY(!w.backend.dirty());
        QVERIFY(w.clean());
    }

    void theMouseWaitsOnAFileDialog() {
        // While a save is out, nothing the mouse or Tab can reach changes
        // the scene: a swatch, a field, a row, the viewport. What is saved is
        // the scene as it was when the save was asked for.
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int sphere = w.backend.add("sphere", {1.5f, 0.5f, 0});
        QTRY_VERIFY(w.item("row1"));
        const QVector<SceneObject> before = w.backend.objects();
        QTest::mouseMove(w.window, w.center(w.item("objectList")));
        w.key(Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(w.picker.last(), QString("save"));
        QVERIFY(w.window->property("awaitingSave").toBool());

        w.click(w.item("swatch0"));
        w.click(w.item("row0"));
        w.click(w.item("eye0"));
        w.click(w.item("positionX"));
        w.type("9");
        w.key(Qt::Key_Return);
        w.key(Qt::Key_Tab);
        w.type("7");
        w.key(Qt::Key_Return);
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({-1.5f, 0.5f, 0}));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.viewport()->mapToScene({20, 20}).toPoint());
        QVERIFY(!w.window->property("typing").toBool());
        QCOMPARE(w.backend.objects(), before);
        QCOMPARE(w.backend.selectedId(), sphere);

        w.picker.choose(w.path("scene.omablend"));
        QVERIFY(!w.backend.dirty());
        Backend saved;
        QVERIFY(saved.open(w.path("scene.omablend")));
        QCOMPARE(saved.objects().first().position, QVector3D(-1.5f, 0.5f, 0));
        QCOMPARE(saved.objects().first().color, before.first().color);

        // Once it answers, the window is the mouse's and the keyboard's again.
        QTRY_VERIFY(w.viewport()->hasActiveFocus());
        w.click(w.item("row0"));
        QCOMPARE(w.backend.selectedId(), cube);
        QTest::mouseMove(w.window, w.at({-1.5f, 0.5f, 0}));
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        w.key(Qt::Key_Escape);

        // The same while an open is out: nothing is made only to be lost.
        w.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(w.window->property("awaitingOpen").toBool());
        w.click(w.item("swatch1"));
        w.click(w.item("eye1"));
        QCOMPARE(w.backend.objects(), before);
        QVERIFY(!w.backend.dirty());
        w.picker.dismiss();
        QVERIFY(w.idle());
        w.click(w.item("swatch1"));
        QVERIFY(w.backend.dirty());
        QVERIFY(w.clean());
    }

    void nothingMadeWhileAnOpenIsOutIsLost() {
        // Ctrl+O on a clean scene asks nothing, and the dialog is out a
        // while: what is made meanwhile would be replaced unasked, so the
        // keys wait on it as they do on a save.
        Flow w;
        QVERIFY(w.load());
        QVERIFY(writeScene(w.path("room.omablend")));
        w.backend.add("cube", {0, 0.5f, 0});
        QVERIFY(w.backend.saveAs(w.path("mine.omablend")));
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.key(Qt::Key_O, Qt::ControlModifier);
        QCOMPARE(w.picker.asked, QStringList{"open"});
        QVERIFY(!w.idle());
        w.key(Qt::Key_D, Qt::ShiftModifier);
        w.key(Qt::Key_Space);
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString());
        QTest::qWait(100);
        QVERIFY(!w.window->findChild<QObject *>("addMenu")->property("visible").toBool());
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(!w.backend.dirty());
        w.picker.choose(w.path("room.omablend"));
        QCOMPARE(w.backend.filePath(), w.path("room.omablend"));
        QVERIFY(w.idle());

        // Dismissed, or failing, the keys come back too.
        w.key(Qt::Key_O, Qt::ControlModifier);
        w.picker.dismiss();
        QVERIFY(w.idle());
        w.key(Qt::Key_O, Qt::ControlModifier);
        w.picker.choose(w.path("missing.omablend"));
        QVERIFY(w.idle());
        QVERIFY(w.item("statusError")->isVisible());
        w.key(Qt::Key_D, Qt::ShiftModifier);
        QVERIFY(w.clean());
    }

    void theSidePanelMidTransform() {
        // A click in the list mid-grab selects another object and puts the
        // grabbed one back; a field takes the keyboard, which does the same;
        // a swatch keeps the grab so far as a step of its own.
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int sphere = w.backend.add("sphere", {1.5f, 0.5f, 0});
        w.backend.select(cube);
        QTRY_VERIFY(w.item("row1"));
        const QPoint start = w.at({-1.5f, 0.5f, 0});
        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(50, 0));
        QVERIFY(position(w.backend, cube) != QVector3D(-1.5f, 0.5f, 0));
        w.click(w.item("row1"));
        QCOMPARE(w.backend.selectedId(), sphere);
        QCOMPARE(w.mode(), QString());
        QCOMPARE(position(w.backend, cube), QVector3D(-1.5f, 0.5f, 0));
        QCOMPARE(undoSteps(w.backend), 2);

        // A field click mid-grab takes the keyboard, which ends the grab.
        w.backend.select(cube);
        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(50, 0));
        QVERIFY(position(w.backend, cube) != QVector3D(-1.5f, 0.5f, 0));
        w.click(w.item("positionZ"));
        QCOMPARE(w.mode(), QString());
        QCOMPARE(position(w.backend, cube), QVector3D(-1.5f, 0.5f, 0));
        w.key(Qt::Key_Return);
        QCOMPARE(position(w.backend, cube), QVector3D(-1.5f, 0.5f, 0));
        QCOMPARE(w.text("positionX"), QString("-1.50"));
        QCOMPARE(undoSteps(w.backend), 2);

        // A swatch mid-grab: the grab so far becomes a step, the color
        // another, and the grab ends there, so Escape and the pointer have
        // nothing left to move.
        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(40, 0));
        QTest::mouseMove(w.window, start + QPoint(50, 0));
        const QVector3D moved = position(w.backend, cube);
        QVERIFY(moved != QVector3D(-1.5f, 0.5f, 0));
        w.click(w.item("swatch0"));
        const QColor red = w.theme.colors().value("red").value<QColor>();
        QCOMPARE(w.backend.get(cube).value("color").value<QColor>(), red);
        QCOMPARE(w.mode(), QString());
        QTest::mouseMove(w.window, start + QPoint(90, 0));
        QCOMPARE(position(w.backend, cube), moved);
        w.key(Qt::Key_Escape);
        QCOMPARE(position(w.backend, cube), moved);
        QCOMPARE(undoSteps(w.backend), 4);
        w.backend.undo();
        QCOMPARE(position(w.backend, cube), moved);
        QVERIFY(w.backend.get(cube).value("color").value<QColor>() != red);
        w.backend.undo();
        QCOMPARE(position(w.backend, cube), QVector3D(-1.5f, 0.5f, 0));
        QVERIFY(w.clean());
    }

    // Lights, cameras and the render.

    void lightsAndACameraFromTheAddMenu() {
        Flow w;
        QVERIFY(w.load());
        // 7, 8, 9 and 0 are the second group's.
        QVERIFY(w.addThroughMenu(Qt::Key_7));
        QCOMPARE(w.backend.selected().value("kind").toString(), QString("sun"));
        QVERIFY(w.addThroughMenu(Qt::Key_8));
        QCOMPARE(w.backend.selected().value("kind").toString(), QString("point"));
        QVERIFY(w.addThroughMenu(Qt::Key_9));
        QCOMPARE(w.backend.selected().value("kind").toString(), QString("spot"));
        QVERIFY(w.addThroughMenu(Qt::Key_0));
        QCOMPARE(w.backend.selected().value("kind").toString(), QString("camera"));
        QCOMPARE(w.backend.lightCount(), 3);
        QCOMPARE(w.backend.cameraCount(), 1);
        // The 0 that chose the camera went to the menu, not the view.
        QVERIFY(!w.orbit()->lookingThrough());
        QVERIFY(w.clean());
    }

    void aLightsPropertiesAreItsOwn() {
        Flow w;
        QVERIFY(w.load());
        // Tall enough for the camera's and the render's fields together.
        w.window->resize(w.window->width(), 1400);
        const int cube = w.backend.add("cube");
        const int spot = w.backend.add("spot");
        QTest::qWait(50);
        QVERIFY(w.item("stagePanel")->isVisible());
        QVERIFY(w.item("spotAngleField")->isVisible());
        QVERIFY(!w.item("scaleX")->isVisible());
        w.edit("strengthField", "4");
        QCOMPARE(w.backend.get(spot).value("strength").toFloat(), 4.0f);
        w.edit("spotAngleField", "60");
        QCOMPARE(w.backend.get(spot).value("spotAngle").toFloat(), 60.0f);
        w.click(w.item("shadowSwitch"));
        QVERIFY(!w.backend.get(spot).value("castsShadow").toBool());
        QVERIFY(w.viewport()->hasActiveFocus());

        // With a mesh and lights selected, strength goes to the lights.
        const int sun = w.backend.add("sun");
        w.backend.selectObjects({cube, sun, spot});
        w.backend.select(spot);
        w.backend.selectObjects({cube, sun, spot});
        QTest::qWait(50);
        w.edit("strengthField", "7");
        QCOMPARE(w.backend.get(spot).value("strength").toFloat(), 7.0f);
        QCOMPARE(w.backend.get(sun).value("strength").toFloat(), 7.0f);

        // S does nothing with only lights selected, and Tab doesn't edit one.
        w.backend.select(sun);
        QTest::mouseMove(w.window, w.center(w.viewport()));
        w.key(Qt::Key_S);
        QCOMPARE(w.mode(), QString());
        w.key(Qt::Key_Tab);
        QVERIFY(!w.backend.editing());
        // G still moves it.
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        w.key(Qt::Key_Escape);
        QCOMPARE(w.mode(), QString());

        // A camera has its field of view and the render's settings.
        const int camera = w.backend.add("camera");
        QTest::qWait(50);
        QVERIFY(!w.item("spotAngleField")->isVisible());
        QVERIFY(w.item("fieldOfViewField")->isVisible());
        w.edit("fieldOfViewField", "35");
        QCOMPARE(w.backend.get(camera).value("fieldOfView").toFloat(), 35.0f);
        w.edit("renderWidthField", "800");
        w.edit("renderHeightField", "600");
        QCOMPARE(w.backend.renderWidth(), 800);
        QCOMPARE(w.backend.renderHeight(), 600);
        w.edit("renderBackgroundField", "#123");
        QCOMPARE(w.backend.renderBackground(), QColor("#112233"));
        w.click(w.item("transparentSwitch"));
        QVERIFY(w.backend.renderTransparent());
        QVERIFY(w.text("activeCameraLabel").contains("this camera"));
        QVERIFY(w.clean());
    }

    void zeroLooksThroughTheCamera() {
        Flow w;
        QVERIFY(w.load());
        auto *frame = w.item("cameraFrame");
        QVERIFY(frame);
        QTest::mouseMove(w.window, w.center(w.viewport()));

        // With no camera, it says so and stays.
        w.key(Qt::Key_0);
        QVERIFY(!w.orbit()->lookingThrough());
        QCOMPARE(w.backend.errorKind().kind, SceneError::NoCamera);

        const int camera = w.backend.add("camera");
        w.backend.setTransform(camera, {1, 2, 5}, {-10, 5, 0}, {1, 1, 1});
        w.key(Qt::Key_0);
        QVERIFY(w.orbit()->lookingThrough());
        QVERIFY(w.backend.error().isEmpty());
        QCOMPARE(w.orbit()->position(), QVector3D(1, 2, 5));
        QVERIFY(frame->isVisible());
        const QRectF area = w.orbit()->frameRect();
        QVERIFY(qAbs(area.width() / area.height() - 16.0 / 9) < 1e-6);

        // It follows the camera as it moves, and the render's shape.
        w.backend.setTransform(camera, {1, 3, 5}, {-10, 5, 0}, {1, 1, 1});
        QCOMPARE(w.orbit()->position(), QVector3D(1, 3, 5));
        w.backend.setRenderSize(1000, 1000);
        QVERIFY(qAbs(w.orbit()->frameRect().width() - w.orbit()->frameRect().height()) < 1e-6);

        // Back out with 0, and on the numpad.
        w.key(Qt::Key_0);
        QVERIFY(!w.orbit()->lookingThrough());
        QVERIFY(!frame->isVisible());
        w.key(Qt::Key_0, Qt::KeypadModifier);
        QVERIFY(w.orbit()->lookingThrough());
        // Orbiting with the mouse leaves it too.
        const QPoint middle = w.center(w.viewport());
        QTest::mousePress(w.window, Qt::MiddleButton, {}, middle);
        QTest::mouseMove(w.window, middle + QPoint(30, 0));
        QTest::mouseRelease(w.window, Qt::MiddleButton, {}, middle + QPoint(30, 0));
        QVERIFY(!w.orbit()->lookingThrough());

        // Deleting the camera leaves the view.
        w.key(Qt::Key_0);
        QVERIFY(w.orbit()->lookingThrough());
        w.backend.remove(camera);
        QVERIFY(!w.orbit()->lookingThrough());
        QVERIFY(w.clean());
    }

    void ctrlAltZeroPutsTheCameraAtTheView() {
        Flow w;
        QVERIFY(w.load());
        QTest::mouseMove(w.window, w.center(w.viewport()));
        const QVector3D eye = w.orbit()->position();
        // With none, a camera is added where the view is, and looked through.
        w.key(Qt::Key_0, Qt::ControlModifier | Qt::AltModifier);
        QCOMPARE(w.backend.cameraCount(), 1);
        const int camera = w.backend.activeCameraId();
        QVERIFY((w.backend.get(camera).value("position").value<QVector3D>() - eye).length() < 1e-4f);
        QVERIFY(w.orbit()->lookingThrough());
        // One step; undoing it takes the camera away, and the view with it.
        QCOMPARE(undoSteps(w.backend), 1);
        QVERIFY(!w.orbit()->lookingThrough());

        // With one, it moves to the free view.
        w.orbit()->orbit(120, 0);
        const QVector3D moved = w.orbit()->position();
        w.key(Qt::Key_0, Qt::ControlModifier | Qt::AltModifier);
        QCOMPARE(w.backend.cameraCount(), 1);
        QVERIFY((w.backend.get(camera).value("position").value<QVector3D>() - moved).length() < 1e-4f);
        QVERIFY(w.orbit()->lookingThrough());

        // Ctrl+0 makes the selected camera the one that renders.
        const int other = w.backend.add("camera");
        QCOMPARE(w.backend.activeCameraId(), camera);
        w.key(Qt::Key_0, Qt::ControlModifier);
        QCOMPARE(w.backend.activeCameraId(), other);
        QVERIFY(w.orbit()->lookingThrough());
        QVERIFY(w.clean());
    }

    void f12SaysWhyItCantRender() {
        Flow w;
        QVERIFY(w.load());
        QTest::mouseMove(w.window, w.center(w.viewport()));
        // No camera first.
        w.key(Qt::Key_F12);
        QCOMPARE(w.backend.errorKind().kind, SceneError::NoCamera);
        QVERIFY(w.idle());
        QVERIFY(w.picker.asked.isEmpty());

        // Then the software renderer the tests draw with, said in the
        // window, and nothing waits.
        w.backend.add("camera");
        QVERIFY(!w.window->property("canRender").toBool());
        w.key(Qt::Key_F12);
        QCOMPARE(w.backend.errorKind().kind, SceneError::RenderNeedsGpu);
        QVERIFY(w.text("statusError").contains("GPU"));
        QVERIFY(w.idle());
        QVERIFY(!w.window->property("awaitingRender").toBool());
        QVERIFY(!w.item("renderJob")->property("busy").toBool());
        QVERIFY(w.picker.asked.isEmpty());

        // And not mid-grab: F12 then belongs to nothing, so it doesn't say
        // the camera it would now find missing.
        w.backend.remove(w.backend.activeCameraId());
        w.backend.add("cube");
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        w.key(Qt::Key_F12);
        QCOMPARE(w.backend.errorKind().kind, SceneError::RenderNeedsGpu);
        w.key(Qt::Key_Escape);
        w.key(Qt::Key_F12);
        QCOMPARE(w.backend.errorKind().kind, SceneError::NoCamera);
        QVERIFY(w.clean());
    }

    void theWindowWaitsOnTheRendersDialog() {
        // What F12 does once the GPU has drawn, which the software renderer
        // never gets to: the image goes to the dialog, the window waits on
        // it, and is back once it is answered or the file is written.
        Flow w;
        QVERIFY(w.load());
        w.backend.add("camera");
        QVERIFY(w.backend.saveAs(w.path("shot.omablend")));
        QImage image(40, 30, QImage::Format_ARGB32);
        image.fill(Qt::red);
        auto rendered = [&] {
            w.window->setProperty("awaitingRender", true);
            w.backend.chooseSaveRender(QVariant::fromValue(image));
        };

        rendered();
        QCOMPARE(w.picker.last(), QString("render"));
        QVERIFY(w.picker.suggested.last().endsWith("shot.png"));
        QVERIFY(!w.idle());
        QVERIFY(!w.item("content")->isEnabled());
        w.picker.dismiss();
        QVERIFY(w.idle());
        QVERIFY(w.backend.error().isEmpty());

        // Not over the scene.
        rendered();
        w.picker.choose(w.path("shot.omablend"));
        QVERIFY(w.idle());
        QCOMPARE(w.backend.errorKind().kind, SceneError::RenderOverScene);
        QVERIFY(read(w.path("shot.omablend")).contains("\"camera\""));

        rendered();
        w.picker.choose(w.path("shot"));
        QVERIFY(QTest::qWaitFor([&] { return w.idle(); }));
        QCOMPARE(QImage(w.path("shot.png")).size(), QSize(40, 30));
        QVERIFY(w.backend.error().isEmpty());
        QVERIFY(w.item("content")->isEnabled());
        QVERIFY(w.clean());
    }

    void theHelpListsTheNewKeys() {
        Flow w;
        QVERIFY(w.load());
        auto *help = w.window->findChild<QObject *>("help");
        QVERIFY(help);
        const QVariantList groups = help->property("groups").toList();
        QStringList keys;
        for (const QVariant &group : groups)
            for (const QVariant &entry : group.toMap().value("keys").toList())
                keys << entry.toMap().value("keys").toString();
        for (const char *key : {"F12", "0", "Ctrl+Alt+0", "Ctrl+0"})
            QVERIFY2(keys.contains(key), key);
        QVERIFY(w.clean());
    }
};

QTEST_MAIN(FlowTests)
#include "flow_tests.moc"
