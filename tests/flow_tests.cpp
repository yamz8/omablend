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

#include "flow.h"
#include "sceneops.h"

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

    void typedAmountsAreExact() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        const QPoint start = w.at({0, 0.5f, 0});
        QTest::mouseMove(w.window, start);
        // G Z 1 . 5: the pointer no longer matters.
        w.key(Qt::Key_G);
        w.key(Qt::Key_Z);
        w.type("1.5");
        QTest::mouseMove(w.window, start + QPoint(90, 30));
        QCOMPARE(position(w.backend, cube), QVector3D(0, 0.5f, 1.5f));
        QVERIFY(w.text("statusHint").contains("Moving along Z: 1.5 "));
        // The other way, a digit taken back, and the lock moved to Y.
        w.type("-");
        QCOMPARE(position(w.backend, cube), QVector3D(0, 0.5f, -1.5f));
        w.key(Qt::Key_Backspace);
        w.key(Qt::Key_Backspace);
        w.key(Qt::Key_Y);
        QCOMPARE(position(w.backend, cube), QVector3D(0, -0.5f, 0));
        w.key(Qt::Key_Return);
        QCOMPARE(undoSteps(w.backend), 2);
        QCOMPARE(w.backend.count(), 1); // Backspace removed a digit, not the cube.

        // With no axis, a grab's number goes along X.
        w.key(Qt::Key_G);
        w.type("2");
        w.key(Qt::Key_Return);
        QCOMPARE(position(w.backend, cube), QVector3D(2, -0.5f, 0));
        // A turn is about the axis itself, seen from whichever side.
        for (const char axis : {'x', 'y', 'z'}) {
            w.backend.setTransform(cube, {}, {}, {1, 1, 1});
            w.key(Qt::Key_R);
            w.type(QByteArray(1, axis).constData());
            w.type("30");
            w.key(Qt::Key_Return);
            const QVector3D turned = w.backend.get(cube).value("rotation").value<QVector3D>();
            QVERIFY(qAbs(turned[axis - 'x'] - 30) < 1e-3f);
        }
        w.backend.setTransform(cube, {}, {}, {1, 1, 1});
        w.key(Qt::Key_S);
        w.type("x0.25");
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("scale").value<QVector3D>(), QVector3D(0.25f, 1, 1));
        // Everything taken back leaves it to the pointer again.
        w.key(Qt::Key_G);
        w.type("4");
        w.key(Qt::Key_Backspace);
        w.key(Qt::Key_Escape);
        QCOMPARE(position(w.backend, cube), QVector3D());
        QVERIFY(w.clean());
    }

    void typedAmountsInEditMode() {
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube");
        w.key(Qt::Key_Tab);
        w.key(Qt::Key_3);
        w.key(Qt::Key_A);
        QCOMPARE(w.backend.elementMode(), QString("face"));
        // Flattened, which also shows the digits don't change the mode.
        w.key(Qt::Key_S);
        w.type("y0");
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.elementMode(), QString("face"));
        for (const QVector3D &vertex : w.backend.storedObjects()[0].mesh.vertices)
            QCOMPARE(vertex.y(), 0.0f);
        QVERIFY(w.clean());
    }

    void shapingTools() {
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube");
        const auto mesh = [&] { return w.backend.storedObjects()[0].mesh; };
        const PolyMesh cube = mesh();
        w.key(Qt::Key_Tab);
        w.key(Qt::Key_3);
        w.backend.selectElement(0);

        // Inset, by an exact amount: one step, its middle still selected.
        QTest::mouseMove(w.window, w.at({}));
        w.key(Qt::Key_I);
        QCOMPARE(w.mode(), QString("inset"));
        w.type("0.2");
        QVERIFY2(w.text("statusHint").startsWith("Insetting by 0.2"), qPrintable(w.text("statusHint")));
        w.key(Qt::Key_Return);
        QCOMPARE(mesh().faces.size(), 10);
        QCOMPARE(w.backend.elements().faces, QSet<int>{0});
        // Escape puts back the mesh and what was selected.
        w.key(Qt::Key_I);
        w.type("0.1");
        w.key(Qt::Key_Escape);
        QCOMPARE(mesh().faces.size(), 10);
        QCOMPARE(w.backend.elements().faces, QSet<int>{0});
        // Confirmed at nothing, it leaves no step: one undo takes back the
        // inset before it.
        w.key(Qt::Key_I);
        w.key(Qt::Key_Return);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(mesh(), cube);

        // Bevel every edge, rounder with Up and drawn out by the pointer.
        w.key(Qt::Key_2);
        w.key(Qt::Key_A);
        w.key(Qt::Key_B, Qt::ControlModifier);
        QCOMPARE(w.mode(), QString("bevel"));
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Up);
        w.type("0.1");
        QVERIFY2(w.text("statusHint").startsWith("Bevelling by 0.1, 3 segments"), qPrintable(w.text("statusHint")));
        w.key(Qt::Key_Return);
        QVERIFY(mesh().faces.size() > 6 + 12 * 3);
        QVERIFY(isClosedMesh(mesh()));
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(mesh(), cube);

        // A loop cut through the one selected edge, three at once.
        w.backend.selectElement(0);
        w.key(Qt::Key_R, Qt::ControlModifier);
        QCOMPARE(w.mode(), QString("cut"));
        QCOMPARE(mesh().faces.size(), 10);
        w.type("3");
        QVERIFY(w.text("statusHint").startsWith("Cutting 3 loops"));
        w.key(Qt::Key_Return);
        QCOMPARE(mesh().faces.size(), 6 + 4 * 3);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(mesh(), cube);

        // Every face of a closed mesh has no border to inset from: it says so.
        w.key(Qt::Key_3);
        w.key(Qt::Key_A);
        w.key(Qt::Key_I);
        QCOMPARE(w.mode(), QString());
        QVERIFY(w.text("statusNotice").contains("Select faces with an edge around them"));
        QCOMPARE(mesh(), cube);
        QVERIFY(w.clean());
    }

    void solidsCutEachOther() {
        Flow w;
        QVERIFY(w.load());
        const int hole = w.backend.add("cylinder", {0, 0, 0});
        w.backend.setTransform(hole, {}, {}, {0.5f, 2, 0.5f});
        const int block = w.backend.add("cube", {0, 0, 0});
        w.key(Qt::Key_A);
        w.backend.selectObjects({hole, block});
        const int steps = undoSteps(w.backend);
        w.backend.selectObjects({hole, block});
        w.key(Qt::Key_Minus, Qt::ControlModifier | Qt::AltModifier);
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(w.backend.storedObjects()[0].id, block);
        const double volume = meshVolume(w.backend.storedObjects()[0].mesh);
        QVERIFY2(volume < 0.81 && volume > 0.8, qPrintable(QString::number(volume)));
        QCOMPARE(undoSteps(w.backend), steps + 1);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 2);

        // A sheet has no inside.
        const int sheet = w.backend.add("plane");
        w.backend.selectObjects({sheet, block});
        w.key(Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 3);
        QVERIFY(w.text("statusError").contains("isn't solid"));
        QVERIFY(w.clean());
    }

    void aCutFollowsWhatCutsIt() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1260);
        const int hole = w.backend.add("cylinder", {0, 0, 0});
        w.backend.setTransform(hole, {}, {}, {0.5f, 2, 0.5f});
        const int block = w.backend.add("cube", {0, 0, 0});
        const auto shown = [&](int id) -> const SceneObject & { return w.backend.objects()[w.backend.rowOf(id)]; };
        const auto volume = [&] { return meshVolume(evaluatedMesh(shown(block))); };
        const auto modifier = [&] { return w.backend.selected().value("modifiers").toList().value(0).toMap(); };
        w.backend.selectObjects({hole, block});
        const int steps = undoSteps(w.backend);
        w.backend.selectObjects({hole, block});
        w.key(Qt::Key_Minus, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(undoSteps(w.backend), steps + 1);
        QVERIFY(volume() < 0.81 && volume() > 0.8);
        QVERIFY(shown(hole).outlined && !shown(hole).visible);
        QCOMPARE(w.backend.parentOf(hole), block);

        // Its card says with what, selects it, and says when it misses.
        QTRY_VERIFY(w.item("modifier0With") && w.item("modifier0With")->isVisible());
        QCOMPARE(w.item("modifier0With")->property("text").toString(), QString("Cylinder"));
        QVERIFY(!w.item("modifier0Trouble")->isVisible());
        QTest::qWait(50);
        w.click(w.item("modifier0With"));
        QCOMPARE(w.backend.selectedId(), hole);
        // Dragged by hand, the hole goes with it, and back on Escape.
        const QPoint start = w.at({0, 0, 0});
        QTest::mouseMove(w.window, start);
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, start + QPoint(120, 0));
        QTRY_VERIFY(volume() > 0.81);
        w.key(Qt::Key_Escape);
        QVERIFY(volume() < 0.81);
        w.backend.setTransform(hole, {3, 0, 0}, {}, {0.5f, 2, 0.5f});
        QCOMPARE(volume(), 1.0);
        w.backend.select(block);
        QTRY_VERIFY(w.item("modifier0Trouble")->isVisible());
        QVERIFY(w.text("modifier0Trouble").contains("doesn't reach"));
        QVERIFY(!w.item("modifier0Apply")->isEnabled());
        w.key(Qt::Key_Z, Qt::ControlModifier);

        // What it does, and whether the other is seen too.
        w.backend.select(block);
        QTest::qWait(50);
        w.click(w.item("modifier0How_intersection"));
        QCOMPARE(modifier().value("how").toString(), QString("intersection"));
        QVERIFY(volume() < 0.2);
        w.click(w.item("modifier0Keep"));
        QVERIFY(shown(hole).visible);
        w.click(w.item("modifier0Keep"));
        QVERIFY(!shown(hole).visible);
        // Baked, what made it goes, as one step.
        const int before = undoSteps(w.backend);
        w.backend.select(block);
        w.click(w.item("modifier0Apply"));
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(undoSteps(w.backend), before + 1);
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
        // Tall enough for the whole panel over the timeline.
        w.window->resize(w.window->width(), 800);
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

    void rulesThroughTheWindow() {
        Flow w;
        QVERIFY(w.load());
        const int table = w.backend.add("cube", {0, 0.5f, 0});
        const int cup = w.backend.add("sphere", {0, 1.5f, 0});
        QVERIFY(!w.item("rulesHeading")->isVisible());
        QObject *menu = w.window->findChild<QObject *>("collectionMenu");

        // K with two selected keeps the other as it stands to the active one.
        w.backend.selectObjects({cup, table});
        const int active = w.backend.selectedId();
        w.key(Qt::Key_K);
        QTRY_VERIFY(menu->property("opened").toBool());
        w.key(Qt::Key_Down);
        w.key(Qt::Key_Return);
        QTRY_COMPARE(w.backend.rules().size(), 1);
        QCOMPARE(w.backend.rules()[0].kind, "touches");
        QCOMPARE(w.backend.rules()[0].with, w.backend.storedObjects()[w.backend.rowOf(active)].key);
        QTRY_VERIFY(w.item("rule0"));
        QVERIFY(w.item("rulesHeading")->isVisible());
        QCOMPARE(w.backend.brokenRules(), 0);

        // Moved away, it is said to be broken; undone, no more.
        w.backend.setTransform(cup, {0, 4, 0}, {}, {1, 1, 1});
        QTRY_COMPARE(w.backend.brokenRules(), 1);
        QTRY_VERIFY(w.item("rulesHeading")->property("text").toString().contains("1"));
        w.backend.undo();
        QTRY_COMPARE(w.backend.brokenRules(), 0);

        // The lock has it hold for agents, and the cross ends it.
        w.click(w.item("ruleLock0"));
        QVERIFY(w.backend.rules()[0].must);
        QTRY_VERIFY(w.backend.ruleList()[0].toMap().value("must").toBool());
        QTest::qWait(50); // The list makes its rows anew.
        w.click(w.item("ruleRemove0"));
        QVERIFY(w.backend.rules().isEmpty());
        QTRY_VERIFY(!w.item("rulesHeading")->isVisible());
        w.backend.undo();
        QTRY_VERIFY(w.item("rule0"));
    }

    void variantsThroughTheWindow() {
        QTemporaryDir dir;
        const QString path = dir.filePath("room.omablend");
        Flow w;
        QVERIFY(w.load());
        const int sofa = w.backend.add("cube", {0, 0.5f, 0}), lamp = w.backend.add("sphere", {3, 0.5f, 0});
        QVERIFY(w.backend.saveAs(path));
        QObject *view = w.window->findChild<QObject *>("variantsView");
        // With none there is nothing to show.
        w.key(Qt::Key_V);
        QTest::qWait(50);
        QVERIFY(!view->property("active").toBool());

        const auto make = [&](const QString &name, const std::function<void(Backend &)> &change) {
            Backend scene;
            QVERIFY(scene.open(path));
            Variant made;
            QString error;
            QVERIFY2(makeVariant(path, scene, scene, name, "", &made, &error), qPrintable(error));
            QVERIFY(scene.open(made.path));
            change(scene);
            QVERIFY(scene.save());
        };
        const auto moved = [](Backend &scene, int row, const QVector3D &to) {
            scene.setTransform(scene.storedObjects()[row].id, to, {}, {1, 1, 1});
        };
        make("first", [&](Backend &scene) { moved(scene, 0, {0, 0.5f, 5}); });
        make("second", [&](Backend &scene) {
            moved(scene, 0, {0, 0.5f, 9});
            moved(scene, 1, {3, 0.5f, 9});
        });
        w.key(Qt::Key_V);
        QTRY_VERIFY(view->property("opened").toBool());
        QCOMPARE(w.item("variantName")->property("text").toString(), "first");
        QVERIFY(w.item("variantCell2"));
        w.key(Qt::Key_Right);
        QCOMPARE(w.item("variantName")->property("text").toString(), "second");

        // An agent still at work on it is followed.
        {
            Backend scene;
            QVERIFY(scene.open(dir.filePath("room.variants/second.omablend")));
            scene.add("cone", {-3, 0.5f, 0});
            QVERIFY(scene.save());
        }
        QTRY_COMPARE(view->property("items").toList().size(), 3);
        // All but the first, the cone that was added, is taken.
        w.key(Qt::Key_Space);
        w.key(Qt::Key_Return);
        QTRY_VERIFY(!view->property("visible").toBool());
        const auto at = [&](int id) { return w.backend.storedObjects()[w.backend.rowOf(id)].position; };
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(at(sofa), QVector3D(0, 0.5f, 9));
        QCOMPARE(at(lamp), QVector3D(3, 0.5f, 9));
        QCOMPARE(w.backend.change().value("changed").toInt(), 2);
        w.backend.undo();
        QCOMPARE(at(sofa), QVector3D(0, 0.5f, 0));

        // Where both moved it, it is asked whose it should be.
        w.backend.setTransform(sofa, {4, 0.5f, 0}, {}, {1, 1, 1});
        w.key(Qt::Key_V);
        QTRY_VERIFY(view->property("opened").toBool());
        w.key(Qt::Key_Return);
        QVERIFY(view->property("asking").toBool());
        QVERIFY(w.item("variantAnswer")->property("text").toString().contains("Cube"));
        QCOMPARE(at(sofa), QVector3D(4, 0.5f, 0));
        w.key(Qt::Key_T);
        QTRY_VERIFY(!view->property("visible").toBool());
        QCOMPARE(at(sofa), QVector3D(0, 0.5f, 5));
        w.backend.undo();

        // A rule that must hold does.
        Rule rule;
        rule.kind = "place";
        rule.object = w.backend.storedObjects()[1].key;
        rule.at = {3, 0.5f, 0};
        rule.must = true;
        w.backend.setRules({rule});
        w.key(Qt::Key_V);
        QTRY_VERIFY(view->property("opened").toBool());
        w.key(Qt::Key_Right);
        w.key(Qt::Key_Return);
        w.key(Qt::Key_T);
        QVERIFY(view->property("visible").toBool());
        QVERIFY(w.item("variantAnswer")->property("text").toString().contains("must hold"));
        QCOMPARE(at(lamp), QVector3D(3, 0.5f, 0));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!view->property("visible").toBool());
    }

    void collectionsThroughTheWindow() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {-2, 0.5f, 0});
        const int sphere = w.backend.add("sphere", {0, 0.5f, 0});
        const int cone = w.backend.add("cone", {2, 0.5f, 0});
        QTRY_VERIFY(w.item("row2"));
        const auto nameAt = [&](int row) { return w.item(QString("row%1").arg(row))->property("itemName").toString(); };
        QObject *menu = w.window->findChild<QObject *>("collectionMenu");

        // M, and the first entry puts the selection in a new one, whose
        // name is typed at once.
        w.backend.selectObjects({cube, sphere});
        w.key(Qt::Key_M);
        QTRY_VERIFY(menu->property("opened").toBool());
        w.key(Qt::Key_Return);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QTRY_VERIFY(w.item("folderName"));
        QTRY_VERIFY(w.item("folderName")->hasActiveFocus());
        QVERIFY(!w.idle());
        w.type("Shapes");
        w.key(Qt::Key_Return);
        QTRY_VERIFY(!w.item("folderName"));
        QTRY_COMPARE(nameAt(0), "Shapes");
        QVERIFY(w.viewport()->hasActiveFocus());
        QCOMPARE(nameAt(1), "Cube");
        QCOMPARE(nameAt(3), "Cone");
        const QString shapes = w.backend.collections()[0].key;

        // Its eye hides both; the object's own eye then says nothing.
        w.click(w.item("eye0"));
        QVERIFY(!w.backend.objects()[0].visible && !w.backend.objects()[1].visible && w.backend.objects()[2].visible);
        w.click(w.item("eye1"));
        QVERIFY(w.backend.storedObjects()[0].visible);
        w.click(w.item("eye0"));
        QVERIFY(w.backend.objects()[0].visible);

        // A click selects what is in it, and Down follows the list.
        w.click(w.item("row0"));
        QCOMPARE(w.backend.selectedCount(), 2);
        w.backend.select(sphere);
        w.key(Qt::Key_Down);
        QCOMPARE(w.backend.selectedId(), cone);

        // The arrow closes it.
        w.click(w.item("arrow0"));
        QTRY_COMPARE(w.item("objectList")->property("count").toInt(), 2);
        // Dragged on to the folder, the cone goes in; the drag ends with no
        // click on the row.
        QTest::qWait(50);
        const QPoint from = w.center(w.item("row1")), to = w.center(w.item("row0"));
        QTest::mousePress(w.window, Qt::LeftButton, {}, from);
        QTest::mouseMove(w.window, from - QPoint(0, 12));
        QTest::mouseMove(w.window, to);
        QVERIFY(w.item("row0")->property("targeted").toBool());
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, to);
        QCOMPARE(w.backend.storedObjects()[2].collection, shapes);
        QVERIFY(!w.item("objectList")->property("carrying").toBool());
        w.click(w.item("arrow0"));
        QTRY_COMPARE(w.item("objectList")->property("count").toInt(), 4);

        // Dragged below the rows, out of every folder.
        QTest::qWait(50);
        const QPoint cones = w.center(w.item("row3"));
        QTest::mousePress(w.window, Qt::LeftButton, {}, cones);
        QTest::mouseMove(w.window, cones + QPoint(0, 12));
        QTest::mouseMove(w.window, cones + QPoint(0, 34));
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, cones + QPoint(0, 34));
        QVERIFY(w.backend.storedObjects()[2].collection.isEmpty());

        // A right click asks what to do with the folder.
        QTest::mouseClick(w.window, Qt::RightButton, {}, w.center(w.item("row0")));
        QTRY_VERIFY(menu->property("opened").toBool());
        w.key(Qt::Key_3);
        QTRY_VERIFY(!menu->property("visible").toBool());
        QVERIFY(w.backend.collections().isEmpty());
        QCOMPARE(w.backend.count(), 3);
        QTRY_COMPARE(w.item("objectList")->property("count").toInt(), 3);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.collections().size(), 1);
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
        // Ctrl+S finishes the field, then saves.
        w.key(Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Cubegxrs"));
        QCOMPARE(w.picker.asked, QStringList{"save"});
        w.picker.dismiss();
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

    // Exports, materials and the view.

    void anExportWaitsOnItsDialog() {
        // The scene is exported as it was when the export was asked for:
        // while the dialog is out, nothing the keys or the mouse can reach
        // changes it, as for a save.
        Flow w;
        QVERIFY(w.load());
        // Tall enough for the whole panel over the timeline.
        w.window->resize(w.window->width(), 800);
        QVERIFY(writeScene(w.path("room.omablend")));
        QVERIFY(w.backend.open(w.path("room.omablend")));
        const int cube = w.backend.objects().first().id;
        w.backend.select(cube);
        QTRY_VERIFY(w.item("swatch0"));
        const QVector<SceneObject> before = w.backend.objects();
        QTest::mouseMove(w.window, w.center(w.item("objectList")));
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_2);
        QCOMPARE(w.picker.last(), QString("export"));
        // The menu is gone, so nothing but the wait holds the keys.
        QTRY_VERIFY(!w.window->findChild<QObject *>("exportMenu")->property("visible").toBool());
        QVERIFY(w.window->property("awaitingExport").toBool());
        QVERIFY(!w.idle());
        w.key(Qt::Key_Delete);
        w.key(Qt::Key_D, Qt::ShiftModifier);
        w.key(Qt::Key_H);
        w.key(Qt::Key_Z);
        w.click(w.item("swatch0"));
        w.click(w.item("eye1"));
        w.click(w.item("shading_flat"));
        QCOMPARE(w.backend.objects(), before);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("solid"));

        w.picker.choose(w.path("room.glb"));
        QVERIFY(QFile::exists(w.path("room.glb")));
        QVERIFY(w.idle());
        QVERIFY(!w.window->property("awaitingExport").toBool());
        QTRY_VERIFY(w.viewport()->hasActiveFocus());
        w.key(Qt::Key_D, Qt::ShiftModifier);
        QCOMPARE(w.backend.count(), 3);

        // Dismissed, the wait ends too.
        QTRY_VERIFY(w.idle());
        w.key(Qt::Key_E, Qt::ControlModifier);
        w.key(Qt::Key_1);
        QTRY_VERIFY(!w.window->findChild<QObject *>("exportMenu")->property("visible").toBool());
        QVERIFY(!w.idle());
        w.picker.dismiss();
        QVERIFY(w.idle());
        QVERIFY(w.clean());
    }

    void zCyclesTheViewAndChangesNothing() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QVERIFY(w.backend.saveAs(w.path("scene.omablend")));
        auto view = [&] { return w.viewport()->property("viewMode").toString(); };
        QCOMPARE(view(), QString("solid"));
        QCOMPARE(w.text("statusView"), QString("Solid"));
        w.key(Qt::Key_Z);
        QCOMPARE(view(), QString("wireframe"));
        QCOMPARE(w.text("statusView"), QString("Wireframe"));
        w.key(Qt::Key_Z);
        QCOMPARE(view(), QString("material"));
        QCOMPARE(w.text("statusView"), QString("Material preview"));
        // The traced view only where this Omablend can trace.
        if (LiveTrace::available()) {
            w.key(Qt::Key_Z);
            QCOMPARE(view(), QString("traced"));
        }
        w.key(Qt::Key_Z);
        QCOMPARE(view(), QString("solid"));
        w.key(Qt::Key_Z, Qt::ShiftModifier);
        QCOMPARE(view(), QString(LiveTrace::available() ? "traced" : "material"));
        w.viewport()->setProperty("viewMode", "material");
        // A view, not an edit: no step, nothing unsaved, nothing in the file.
        QVERIFY(!w.backend.dirty());
        QCOMPARE(undoSteps(w.backend), 1);
        QVERIFY(w.backend.save());
        QVERIFY(!read(w.path("scene.omablend")).contains("material"));

        // Mid-grab, Z locks the axis and leaves the view alone.
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        w.key(Qt::Key_Z);
        QCOMPARE(w.viewport()->property("axis").toString(), QString("z"));
        QCOMPARE(view(), QString("material"));
        w.key(Qt::Key_Escape);
        QCOMPARE(w.mode(), QString());

        // In edit mode it works the same, and edit mode stays.
        w.backend.select(cube);
        w.key(Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        w.viewport()->setProperty("viewMode", "wireframe");
        w.key(Qt::Key_Z, Qt::ShiftModifier);
        QCOMPARE(view(), QString("solid"));
        QVERIFY(w.backend.editing());
        w.key(Qt::Key_Z);
        QCOMPARE(view(), QString("wireframe"));
        w.key(Qt::Key_A);
        QCOMPARE(w.backend.editCounts().value("selectedVertices").toInt(), 8);
        w.key(Qt::Key_Tab);
        QVERIFY(!w.backend.editing());

        // While typing, Z is a letter.
        w.edit("nameField", "Zed");
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Zed"));
        QCOMPARE(view(), QString("wireframe"));
        QVERIFY(w.clean());
    }

    void theMaterialFieldsEditEverySelectedObject() {
        Flow w;
        QVERIFY(w.load());
        const int a = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int b = w.backend.add("sphere", {1.5f, 0.5f, 0});
        w.backend.selectAll();
        QTRY_VERIFY(w.item("metallicField"));
        QTest::qWait(50);
        auto value = [&](int id, const char *field) { return w.backend.get(id).value(field).toDouble(); };
        // Counting the steps leaves the active object selected alone; the
        // test goes on with both.
        auto steps = [&] {
            const int counted = undoSteps(w.backend);
            w.backend.selectAll();
            return counted;
        };
        // The keyboard reaches the numbers from the name, past the color.
        auto reach = [&](const char *field, int tabs) {
            w.key(Qt::Key_F2);
            for (int i = 0; i < tabs; ++i)
                w.key(Qt::Key_Tab);
            return w.item(field)->hasActiveFocus();
        };
        QVERIFY(reach("metallicField", 11));
        QCOMPARE(w.text("metallicField"), QString("0.00"));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("0.5");
        w.key(Qt::Key_Return);
        QVERIFY(qFuzzyCompare(value(a, "metallic"), 0.5) && qFuzzyCompare(value(b, "metallic"), 0.5));
        QCOMPARE(steps(), 3);
        QVERIFY(w.viewport()->hasActiveFocus());

        // Up and Down nudge it, and Return commits the lot as one step.
        QVERIFY(reach("roughnessField", 12));
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Down);
        w.key(Qt::Key_Up);
        QCOMPARE(w.text("roughnessField"), QString("0.70"));
        QCOMPARE(value(a, "roughness"), double(0.6f));
        w.key(Qt::Key_Return);
        QCOMPARE(value(a, "roughness"), double(0.7f));
        QCOMPARE(value(b, "roughness"), double(0.7f));
        QCOMPARE(steps(), 4);

        // The window's keys are dead while typing, and Escape puts it back.
        QVERIFY(reach("emissionField", 13));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("3z");
        w.key(Qt::Key_Delete);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("solid"));
        QCOMPARE(w.backend.count(), 2);
        w.key(Qt::Key_Escape);
        QCOMPARE(value(a, "emission"), 0.0);
        QCOMPARE(w.text("emissionField"), QString("0.00"));
        QCOMPARE(steps(), 4);
        // A glow can go past the slider's end, but not below nothing.
        QVERIFY(reach("emissionField", 13));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("12");
        w.key(Qt::Key_Return);
        QCOMPARE(value(b, "emission"), 12.0);
        QCOMPARE(w.text("emissionField"), QString("12.00"));
        QVERIFY(reach("emissionField", 13));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("-4");
        w.key(Qt::Key_Return);
        QCOMPARE(value(a, "emission"), 0.0);
        QVERIFY(w.clean());
    }

    void theMaterialFieldsReadTheLocale() {
        Flow w;
        QVERIFY(write(w.path("language"), "da\n"));
        QTRY_COMPARE(w.translator.language(), QString("da"));
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("metallicField"));
        QTest::qWait(50);
        QCOMPARE(w.text("roughnessField"), QString("0,60"));
        QCOMPARE(w.text("statusView"), QString("Massiv"));
        w.key(Qt::Key_F2);
        for (int i = 0; i < 12; ++i)
            w.key(Qt::Key_Tab);
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("0,25");
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("metallic").toFloat(), 0.25f);
        QVERIFY(w.clean());
    }

    // A layer's settings come out under it once the surface has any of it.
    void theMaterialsLayers() {
        Flow w;
        QVERIFY(w.load());
        const int id = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("clearcoatField"));
        // By the keyboard, as the panel scrolls to what has it.
        const auto edit = [&](const char *field, const char *text) {
            w.item(field)->forceActiveFocus(Qt::TabFocusReason);
            w.key(Qt::Key_A, Qt::ControlModifier);
            w.type(text);
            w.key(Qt::Key_Return);
        };
        QVERIFY(!w.item("clearcoatRoughnessField")->isVisible());
        QVERIFY(!w.item("sheenColorField")->isVisible());
        QVERIFY(!w.item("tracedOnly")->isVisible());
        edit("clearcoatField", "0.5");
        QCOMPARE(w.backend.get(id).value("clearcoat").toDouble(), 0.5);
        QTRY_VERIFY(w.item("clearcoatRoughnessField")->isVisible());
        QVERIFY(!w.item("tracedOnly")->isVisible());
        edit("sheenField", "1");
        QTRY_VERIFY(w.item("sheenColorField")->isVisible());
        QVERIFY(w.item("tracedOnly")->isVisible());
        edit("sheenColorField", "4080ff");
        QCOMPARE(w.backend.get(id).value("sheenColor").value<QColor>(), QColor("#4080ff"));
        QCOMPARE(w.text("sheenColorField"), QString("#4080ff"));
        edit("sheenColorField", "mauve");
        QCOMPARE(w.backend.get(id).value("sheenColor").value<QColor>(), QColor("#4080ff"));
        edit("subsurfaceField", "1");
        edit("subsurfaceRadiusField", "2.5");
        QCOMPARE(w.backend.get(id).value("subsurfaceRadius").toDouble(), 2.5);
        QCOMPARE(undoSteps(w.backend), 6);
        QVERIFY(w.clean());
    }

    void aSliderDragIsOneStepForEverySelectedObject() {
        Flow w;
        QVERIFY(w.load());
        const int a = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int b = w.backend.add("sphere", {1.5f, 0.5f, 0});
        w.backend.selectAll();
        QTRY_VERIFY(w.item("metallicSlider"));
        QTest::qWait(50);
        // Bring the section into view the way the keyboard does.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 11; ++i)
            w.key(Qt::Key_Tab);
        w.key(Qt::Key_Escape);
        QTest::qWait(50);
        QQuickItem *slider = w.item("metallicSlider");
        const int y = int(slider->height() / 2);
        const QPoint from = slider->mapToScene(QPointF(slider->width() * 0.2, y)).toPoint();
        const QPoint to = slider->mapToScene(QPointF(slider->width() - 2, y)).toPoint();
        QVERIFY(from.y() > 0 && from.y() < w.window->height() - 28);
        QTest::mousePress(w.window, Qt::LeftButton, {}, from);
        for (int i = 1; i <= 8; ++i)
            QTest::mouseMove(w.window, from + (to - from) * i / 8);
        // Live in the scene while it moves, before any step.
        QVERIFY(w.backend.get(a).value("metallic").toDouble() > 0.5);
        QVERIFY(w.backend.dirty());
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, to);
        QCOMPARE(w.backend.get(a).value("metallic").toDouble(), 1.0);
        QCOMPARE(w.backend.get(b).value("metallic").toDouble(), 1.0);
        QCOMPARE(w.text("metallicField"), QString("1.00"));
        QCOMPARE(undoSteps(w.backend), 3);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.get(a).value("metallic").toDouble(), 0.0);
        QCOMPARE(w.backend.get(b).value("metallic").toDouble(), 0.0);
        QCOMPARE(w.backend.count(), 2);

        // While it is held the window's single keys wait, and Escape takes
        // the drag back; the rest of it, to the release, changes nothing.
        // (Taking the step back can move the panel; bring the section into
        // view again and find the slider there.)
        w.backend.selectAll();
        QTest::qWait(50);
        w.key(Qt::Key_F2);
        for (int i = 0; i < 11; ++i)
            w.key(Qt::Key_Tab);
        w.key(Qt::Key_Escape);
        QTest::qWait(50);
        const QPoint start = slider->mapToScene(QPointF(slider->width() * 0.2, y)).toPoint();
        const QPoint end = slider->mapToScene(QPointF(slider->width() - 2, y)).toPoint();
        QVERIFY(start.y() > 0 && start.y() < w.window->height() - 28);
        QTest::mousePress(w.window, Qt::LeftButton, {}, start);
        for (int i = 1; i <= 4; ++i)
            QTest::mouseMove(w.window, start + (end - start) * i / 8);
        QVERIFY(w.backend.get(a).value("metallic").toDouble() > 0.3);
        QVERIFY(w.window->property("typing").toBool());
        w.key(Qt::Key_G);
        w.key(Qt::Key_Delete);
        w.key(Qt::Key_Z);
        QCOMPARE(w.mode(), QString());
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("solid"));
        w.key(Qt::Key_Escape);
        QCOMPARE(w.backend.get(a).value("metallic").toDouble(), 0.0);
        QCOMPARE(w.backend.get(b).value("metallic").toDouble(), 0.0);
        QCOMPARE(w.backend.selectedCount(), 2);
        QTest::mouseMove(w.window, end);
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, end);
        QCOMPARE(w.backend.get(a).value("metallic").toDouble(), 0.0);
        QCOMPARE(w.text("metallicField"), QString("0.00"));
        QVERIFY(!w.window->property("typing").toBool());
        QCOMPARE(undoSteps(w.backend), 2);
        QVERIFY(w.clean());
    }

    void theShadingChoiceTakesClicksAndKeys() {
        Flow w;
        QVERIFY(w.load());
        const int a = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int b = w.backend.add("sphere", {1.5f, 0.5f, 0});
        w.backend.selectAll();
        QTRY_VERIFY(w.item("shadingChoice"));
        QTest::qWait(50);
        auto shading = [&](int id) { return w.backend.get(id).value("shading").toString(); };
        // Tab brings the keyboard to it, after the numbers; the window's
        // single keys wait while it has it.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 18; ++i)
            w.key(Qt::Key_Tab);
        QVERIFY(w.item("shadingChoice")->hasActiveFocus());
        QVERIFY(w.window->property("typing").toBool());
        w.key(Qt::Key_Right);
        QCOMPARE(shading(a), QString("flat"));
        QCOMPARE(shading(b), QString("flat"));
        w.key(Qt::Key_Right);
        QCOMPARE(shading(b), QString("smooth"));
        w.key(Qt::Key_Right); // Already the last.
        w.key(Qt::Key_1);
        QCOMPARE(shading(a), QString("auto"));
        w.key(Qt::Key_Delete);
        w.key(Qt::Key_Z);
        w.key(Qt::Key_G);
        QCOMPARE(w.backend.count(), 2);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("solid"));
        QCOMPARE(w.mode(), QString());
        QCOMPARE(undoSteps(w.backend), 5);
        w.backend.selectAll();
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(w.viewport()->hasActiveFocus());
        QVERIFY(!w.window->property("typing").toBool());

        // A click picks one for every selected object, as one step. The
        // keyboard brings it into view first, as it is below the fold.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 18; ++i)
            w.key(Qt::Key_Tab);
        w.key(Qt::Key_Escape);
        QTest::qWait(50);
        QVERIFY(w.center(w.item("shading_smooth")).y() < w.window->height() - 28);
        w.click(w.item("shading_smooth"));
        QCOMPARE(shading(a), QString("smooth"));
        QCOMPARE(shading(b), QString("smooth"));
        QCOMPARE(undoSteps(w.backend), 6);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(shading(a), QString("auto"));
        QVERIFY(w.clean());
    }

    void theModifiersSectionEditsTheStack() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1360);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("addArray"));
        QTest::qWait(50);
        auto modifiers = [&] { return w.backend.get(cube).value("modifiers").toList(); };
        auto modifier = [&](int index) { return modifiers().value(index).toMap(); };
        const int start = undoSteps(w.backend);
        // The keyboard reaches the add buttons by Tab, after the shading.
        // While one holds it the window's single keys wait.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 21; ++i)
            w.key(Qt::Key_Tab);
        QVERIFY(w.item("addArray")->hasActiveFocus());
        QVERIFY(w.window->property("typing").toBool());
        w.key(Qt::Key_G);
        w.key(Qt::Key_Delete);
        w.key(Qt::Key_Z);
        QCOMPARE(w.mode(), QString());
        QCOMPARE(w.backend.count(), 1);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("solid"));
        // Return adds an array, and the keyboard stays to go on.
        w.key(Qt::Key_Return);
        QCOMPARE(modifiers().size(), qsizetype(1));
        QCOMPARE(modifier(0).value("type").toString(), QString("array"));
        QCOMPARE(undoSteps(w.backend), start + 1);
        QVERIFY(w.item("addArray")->hasActiveFocus());

        // On past the four after it and + Recipe, then the card's switch, Apply
        // and Remove to the count.
        for (int i = 0; i < 8; ++i)
            w.key(Qt::Key_Tab);
        QVERIFY(w.item("modifier0Count")->hasActiveFocus());
        QCOMPARE(w.text("modifier0Count"), QString("2"));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("4");
        w.key(Qt::Key_Return);
        QCOMPARE(modifier(0).value("count").toInt(), 4);
        QCOMPARE(w.backend.get(cube).value("evaluatedFaces").toInt(), 24);
        QCOMPARE(undoSteps(w.backend), start + 2);
        QVERIFY(w.viewport()->hasActiveFocus());

        // Up and Down nudge the count, one step with the Return; the
        // window's keys stay dead while typing, and Escape puts it back.
        QVERIFY(w.item("modifier0Count")->property("visible").toBool());
        w.key(Qt::Key_F2);
        for (int i = 0; i < 29; ++i)
            w.key(Qt::Key_Tab);
        QVERIFY(w.item("modifier0Count")->hasActiveFocus());
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Down);
        w.key(Qt::Key_Up);
        QCOMPARE(w.text("modifier0Count"), QString("6"));
        QCOMPARE(modifier(0).value("count").toInt(), 4);
        w.key(Qt::Key_Return);
        QCOMPARE(modifier(0).value("count").toInt(), 6);
        QCOMPARE(undoSteps(w.backend), start + 3);
        w.key(Qt::Key_F2);
        for (int i = 0; i < 29; ++i)
            w.key(Qt::Key_Tab);
        w.type("9x");
        w.key(Qt::Key_Delete);
        w.key(Qt::Key_H);
        QCOMPARE(w.backend.count(), 1);
        QVERIFY(w.backend.get(cube).value("visible").toBool());
        w.key(Qt::Key_Escape);
        QCOMPARE(modifier(0).value("count").toInt(), 6);
        QCOMPARE(undoSteps(w.backend), start + 3);

        // The offset, in the next three fields.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 31; ++i)
            w.key(Qt::Key_Tab);
        QVERIFY(w.item("modifier0OffsetY")->hasActiveFocus());
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("2.5");
        w.key(Qt::Key_Return);
        QCOMPARE(modifier(0).value("offset").value<QVector3D>(), QVector3D(1, 2.5f, 0));
        QCOMPARE(w.text("modifier0OffsetY"), QString("2.50"));
        // Up and Down nudge an offset by a tenth, one step with the Return.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 31; ++i)
            w.key(Qt::Key_Tab);
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Up);
        QCOMPARE(w.text("modifier0OffsetY"), QString("2.70"));
        w.key(Qt::Key_Return);
        QCOMPARE(modifier(0).value("offset").value<QVector3D>(), QVector3D(1, 2.7f, 0));
        QCOMPARE(undoSteps(w.backend), start + 5);

        // Clicks: a mirror added, its Y switched on, the array switched
        // off, each a step, then the array removed.
        w.click(w.item("addMirror"));
        QCOMPARE(modifiers().size(), qsizetype(2));
        QTRY_VERIFY(w.item("modifier1AxisY"));
        w.click(w.item("modifier1AxisY"));
        QCOMPARE(modifier(1).value("axes").toList(), (QVariantList{true, true, false}));
        w.click(w.item("modifier0Enabled"));
        QVERIFY(!modifier(0).value("enabled").toBool());
        QVERIFY(!w.item("modifier0Apply")->isEnabled());
        QCOMPARE(undoSteps(w.backend), start + 8);
        QVERIFY(w.viewport()->hasActiveFocus());
        w.click(w.item("modifier0Remove"));
        QCOMPARE(modifiers().size(), qsizetype(1));
        QCOMPARE(modifier(0).value("type").toString(), QString("mirror"));
        // Apply bakes the mirror into the mesh: twice the faces, none left
        // to apply.
        QTRY_VERIFY(w.item("modifier0Apply"));
        w.click(w.item("modifier0Apply"));
        QVERIFY(modifiers().isEmpty());
        QCOMPARE(w.backend.objects()[0].mesh.faces.size(), qsizetype(24));
        QCOMPARE(undoSteps(w.backend), start + 10);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(modifiers().size(), qsizetype(1));
        // Nothing for a light.
        w.backend.add("sun");
        QTRY_VERIFY(!w.item("modifierSection")->isVisible());
        QVERIFY(w.clean());
    }

    void theModifiersSectionMakesARecipe() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1600);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("addRecipe"));
        QTest::qWait(50);
        auto modifier = [&] { return w.backend.get(cube).value("modifiers").toList().value(0).toMap(); };
        const int start = undoSteps(w.backend);
        // The menu lists what Omablend comes with; the one clicked is worn.
        w.click(w.item("addRecipe"));
        auto *menu = w.window->findChild<QObject *>("recipeMenu");
        QVERIFY(menu);
        QTRY_VERIFY(menu->property("opened").toBool());
        QCOMPARE(menu->property("count").toInt(), int(w.backend.builtinRecipes().size()));
        QTRY_VERIFY(w.item("recipe_stairs"));
        w.click(w.item("recipe_stairs"));
        QTRY_VERIFY(!menu->property("visible").toBool());
        QCOMPARE(modifier().value("type").toString(), QString("recipe"));
        QCOMPARE(undoSteps(w.backend), start + 1);
        QTRY_VERIFY(w.viewport()->hasActiveFocus());

        // A number typed is one step, and the shape follows.
        QTRY_VERIFY(w.item("modifier0Input_steps"));
        QCOMPARE(w.text("modifier0Input_steps"), QString("12"));
        const int before = w.backend.get(cube).value("evaluatedFaces").toInt();
        w.click(w.item("modifier0Input_steps"));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("20");
        w.key(Qt::Key_Return);
        QVERIFY(w.backend.get(cube).value("evaluatedFaces").toInt() > before);
        QCOMPARE(w.text("modifier0Input_steps"), QString("20"));
        QCOMPARE(undoSteps(w.backend), start + 2);
        // Undone, it is the cube again.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(w.backend.get(cube).value("modifiers").toList().isEmpty());
    }

    void theBoardChangesARecipesNodes() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1100, 1400);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QCOMPARE(w.backend.addBuiltinRecipe(cube, "stairs"), 0);
        QTRY_VERIFY(w.item("modifier0Nodes"));
        QTest::qWait(50);
        QVERIFY(!w.item("recipeBoard")->isVisible());
        w.click(w.item("modifier0Nodes"));
        QTRY_VERIFY(w.item("recipeBoard")->isVisible());
        QCOMPARE(w.text("recipeBoardName"), QString("Stairs"));
        const auto recipe = [&] { return w.backend.storedObjects().last().modifiers[0].recipe; };
        const auto type = [&](const QString &field, const char *text) {
            QTRY_VERIFY(w.item(field));
            w.click(w.item(field));
            w.key(Qt::Key_A, Qt::ControlModifier);
            w.type(text);
            w.key(Qt::Key_Return);
        };
        const int start = undoSteps(w.backend);
        const QString result = recipe()->result;
        // The arrows start at what it makes, and Delete there leaves what it was made of.
        QTest::qWait(50);
        w.key(Qt::Key_Left);
        QTRY_VERIFY(w.item("recipeNodeName"));
        QCOMPARE(w.text("recipeNodeName"), result);
        type("recipeNodeName", "whole flight");
        QCOMPARE(recipe()->result, QString("whole_flight"));
        QCOMPARE(undoSteps(w.backend), start + 1);
        // One put on it is what the recipe makes from then on.
        const QVariantMap added = w.backend.changeRecipe(cube, 0, {{"do", "add"}, {"kind", "bevel"}, {"node", "whole_flight"}});
        QCOMPARE(added.value("trouble").toString(), QString());
        QCOMPARE(recipe()->result, QString("bevel"));
        w.item("recipeBoard")->setProperty("chosen", "bevel");
        QTest::qWait(100); // Its fields are laid out.
        type("recipeField_width", "wide");
        QVERIFY(w.text("recipeBoardTrouble").contains("wide"));
        QCOMPARE(undoSteps(w.backend), start + 2);
        // Counting took the node away for a moment, and so its choosing.
        w.item("recipeBoard")->setProperty("chosen", "bevel");
        type("recipeField_width", "0.01");
        QCOMPARE(w.text("recipeBoardTrouble"), QString());
        QCOMPARE(recipe()->node("bevel")->written.value("width").toDouble(), 0.01);
        QCOMPARE(undoSteps(w.backend), start + 3);
        w.item("recipeBoard")->setProperty("chosen", "bevel");
        w.key(Qt::Key_Delete);
        QCOMPARE(recipe()->result, QString("whole_flight"));
        // Escape closes it, and the viewport has the keyboard.
        w.key(Qt::Key_Escape);
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!w.item("recipeBoard")->isVisible());
        QVERIFY(w.item("viewport")->hasActiveFocus());
    }

    void aFieldTakesAFormula() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1400);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("addNumber"));
        QTest::qWait(50);
        const auto type = [&](const char *field, const char *text) {
            w.click(w.item(field));
            w.key(Qt::Key_A, Qt::ControlModifier);
            w.type(text);
            w.key(Qt::Key_Return);
        };
        const int start = undoSteps(w.backend);
        type("addNumber", "wide = 3");
        QTRY_VERIFY(w.item("number_wide"));
        QCOMPARE(w.text("number_wide"), QString("3"));
        QCOMPARE(w.text("addNumber"), QString());
        type("scaleX", "= wide / 2");
        QCOMPARE(w.backend.get(cube).value("scale").value<QVector3D>().x(), 1.5f);
        QCOMPARE(w.text("scaleX"), QString("1.50"));
        QCOMPARE(undoSteps(w.backend), start + 2);
        // The number changed, what uses it follows, as one step.
        type("number_wide", "4");
        QCOMPARE(w.text("scaleX"), QString("2.00"));
        QCOMPARE(undoSteps(w.backend), start + 3);
        // While it is edited the formula shows, and left alone it stays.
        w.click(w.item("scaleX"));
        QCOMPARE(w.text("scaleX"), QString("= wide / 2"));
        w.key(Qt::Key_Return);
        QCOMPARE(undoSteps(w.backend), start + 3);
        // A slip is said, and changes nothing.
        type("scaleY", "= wid / 2");
        QVERIFY(w.text("formulaTrouble").contains("wide"));
        QCOMPARE(undoSteps(w.backend), start + 3);
        // A plain number takes the formula's place.
        type("scaleX", "1");
        QCOMPARE(w.backend.get(cube).value("scale").value<QVector3D>().x(), 1.0f);
        QVERIFY(w.backend.get(cube).value("drives").toMap().isEmpty());
        QVERIFY(w.text("formulaTrouble").isEmpty());
    }

    void anObjectFollowsTheCurveSelected() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1500);
        Curve line;
        line.points.resize(2);
        line.points[1].at = {10, 0, 0};
        const int path = w.backend.addMesh(curveMesh(line));
        const int cube = w.backend.add("cube", {0, 3, 0});
        QTRY_VERIFY(w.item("addNumber"));
        QVERIFY(!w.item("followSelected") || !w.item("followSelected")->isVisible());
        w.backend.toggleSelected(path);
        w.backend.toggleSelected(cube);
        w.backend.toggleSelected(cube);
        QCOMPARE(w.backend.selectedId(), cube);
        QTRY_VERIFY(w.item("followSelected") && w.item("followSelected")->isVisible());
        QTest::qWait(50);
        w.click(w.item("followSelected"));
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>(), QVector3D(0, 0, 0));
        QTRY_VERIFY(w.item("followAlong")->isVisible());
        QTest::qWait(50);
        w.click(w.item("followAlong"));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("4");
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>(), QVector3D(4, 0, 0));
        w.click(w.item("stopFollowing"));
        QVERIFY(!w.backend.get(cube).contains("follow"));
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>(), QVector3D(4, 0, 0));
    }

    void anObjectAimsAtTheOtherSelected() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1500);
        const int fly = w.backend.add("sphere", {4, 0, 0});
        const int cube = w.backend.add("cube", {0, 0, 0});
        QTRY_VERIFY(w.item("addNumber"));
        QVERIFY(!w.item("aimSelected") || !w.item("aimSelected")->isVisible());
        w.backend.toggleSelected(fly);
        w.backend.toggleSelected(cube);
        w.backend.toggleSelected(cube);
        QCOMPARE(w.backend.selectedId(), cube);
        QTRY_VERIFY(w.item("aimSelected") && w.item("aimSelected")->isVisible());
        QTest::qWait(50);
        w.click(w.item("aimSelected"));
        const auto turned = [&] { return w.backend.get(cube).value("rotation").value<QVector3D>(); };
        QCOMPARE(turned(), QVector3D(0, 90, 0));
        QTRY_VERIFY(w.item("stopAiming") && w.item("stopAiming")->isVisible());
        QVERIFY(w.text("aimSummary").contains(w.backend.get(fly).value("name").toString()));
        w.backend.setTransform(fly, {0, 0, 4}, {}, {1, 1, 1});
        QCOMPARE(turned(), QVector3D(0, 0, 0));
        QTest::qWait(50);
        w.click(w.item("stopAiming"));
        QVERIFY(!w.backend.get(cube).contains("aim"));
        w.backend.setTransform(fly, {4, 0, 0}, {}, {1, 1, 1});
        QCOMPARE(turned(), QVector3D(0, 0, 0));
    }

    void theModifiersSectionBevelsAndThickens() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1360);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("addBevel"));
        QTest::qWait(50);
        auto modifier = [&](int index) { return w.backend.get(cube).value("modifiers").toList().value(index).toMap(); };
        const int start = undoSteps(w.backend);
        const auto put = [&](const char *field, const char *text) {
            w.click(w.item(field));
            w.key(Qt::Key_A, Qt::ControlModifier);
            w.type(text);
            w.key(Qt::Key_Return);
        };
        w.click(w.item("addBevel"));
        QCOMPARE(modifier(0).value("type").toString(), QString("bevel"));
        QCOMPARE(w.backend.get(cube).value("evaluatedFaces").toInt(), 26);
        QTRY_VERIFY(w.item("modifier0_width"));
        QVERIFY(w.item("modifier0_width")->isVisible());
        QVERIFY(!w.item("modifier0Levels")->isVisible() && !w.item("modifier0_thickness")->isVisible());
        put("modifier0_width", "0.1");
        QCOMPARE(modifier(0).value("width").toFloat(), 0.1f);
        put("modifier0_segments", "3");
        QCOMPARE(modifier(0).value("segments").toInt(), 3);
        QCOMPARE(undoSteps(w.backend), start + 3);
        // Wider than there is room for, it says so and can still be applied.
        QVERIFY(!w.item("modifier0Trouble")->isVisible());
        put("modifier0_width", "0.8");
        QVERIFY(w.item("modifier0Trouble")->isVisible());
        QVERIFY(w.item("modifier0Apply")->isEnabled());
        // By a mark that isn't there it does nothing, and can't be.
        put("modifier0_marks", "soft");
        QCOMPARE(modifier(0).value("marks").toString(), QString("soft"));
        QVERIFY(!w.item("modifier0_angle")->isVisible());
        QVERIFY(w.text("modifier0Trouble").contains("soft"));
        QVERIFY(!w.item("modifier0Apply")->isEnabled());
        w.backend.removeModifier(cube, 0);

        w.click(w.item("addSolidify"));
        QCOMPARE(modifier(0).value("type").toString(), QString("solidify"));
        QTRY_VERIFY(w.item("modifier0_thickness"));
        QCOMPARE(w.backend.get(cube).value("evaluatedFaces").toInt(), 12);
        put("modifier0_thickness", "0.2");
        put("modifier0_side", "1");
        QCOMPARE(modifier(0).value("thickness").toFloat(), 0.2f);
        QCOMPARE(modifier(0).value("side").toFloat(), 1.0f);
        w.click(w.item("modifier0_rims"));
        QCOMPARE(modifier(0).value("rims").toBool(), false);
        w.backend.undo();
        QCOMPARE(modifier(0).value("rims").toBool(), true);
    }

    void theModifiersSectionAddsASubdivision() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1120);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("addSubdivision"));
        QTest::qWait(50);
        auto modifier = [&](int index) { return w.backend.get(cube).value("modifiers").toList().value(index).toMap(); };
        const int start = undoSteps(w.backend);
        // Clicked, it adds one level, drawn smooth at once.
        w.click(w.item("addSubdivision"));
        QCOMPARE(modifier(0).value("type").toString(), QString("subdivision"));
        QCOMPARE(modifier(0).value("levels").toInt(), 1);
        QCOMPARE(w.backend.get(cube).value("evaluatedFaces").toInt(), 24);
        QCOMPARE(undoSteps(w.backend), start + 1);
        QVERIFY(w.viewport()->hasActiveFocus());
        QTRY_VERIFY(w.item("modifier0Levels"));
        QVERIFY(w.item("modifier0Levels")->isVisible());
        QVERIFY(!w.item("modifier0Count")->isVisible());
        QCOMPARE(w.text("modifier0Levels"), QString("1"));

        // Tab reaches the levels past the add buttons and the card's
        // switch, Apply and Remove. A level typed commits on Return.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 29; ++i)
            w.key(Qt::Key_Tab);
        QVERIFY(w.item("modifier0Levels")->hasActiveFocus());
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("3");
        w.key(Qt::Key_Return);
        QCOMPARE(modifier(0).value("levels").toInt(), 3);
        QCOMPARE(w.backend.get(cube).value("evaluatedFaces").toInt(), 384);
        QCOMPARE(undoSteps(w.backend), start + 2);
        QVERIFY(w.viewport()->hasActiveFocus());

        // While typing the window's single keys are dead; Up and Down nudge
        // within 1 to 4, and one Return is one step.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 29; ++i)
            w.key(Qt::Key_Tab);
        QVERIFY(w.item("modifier0Levels")->hasActiveFocus());
        QVERIFY(w.window->property("typing").toBool());
        w.key(Qt::Key_G);
        w.key(Qt::Key_X);
        w.key(Qt::Key_Delete);
        w.key(Qt::Key_Z);
        QCOMPARE(w.mode(), QString());
        QCOMPARE(w.backend.count(), 1);
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("3");
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Up);
        QCOMPARE(w.text("modifier0Levels"), QString("4"));
        QCOMPARE(modifier(0).value("levels").toInt(), 3);
        w.key(Qt::Key_Return);
        QCOMPARE(modifier(0).value("levels").toInt(), 4);
        QCOMPARE(undoSteps(w.backend), start + 3);
        // Typed past the top, it is held there, and the same again is no
        // step; Escape puts back what was typed.
        w.key(Qt::Key_F2);
        for (int i = 0; i < 29; ++i)
            w.key(Qt::Key_Tab);
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("9");
        w.key(Qt::Key_Return);
        QCOMPARE(modifier(0).value("levels").toInt(), 4);
        QCOMPARE(undoSteps(w.backend), start + 3);
        w.key(Qt::Key_F2);
        for (int i = 0; i < 29; ++i)
            w.key(Qt::Key_Tab);
        w.key(Qt::Key_Down);
        w.key(Qt::Key_Escape);
        QCOMPARE(modifier(0).value("levels").toInt(), 4);
        QCOMPARE(w.text("modifier0Levels"), QString("4"));
        QCOMPARE(undoSteps(w.backend), start + 3);
        // Undo takes the level back to 3.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(modifier(0).value("levels").toInt(), 3);
        QVERIFY(w.clean());
    }

    // Lights, cameras and the render.

    // The open menu takes the pointer from the viewport, so where the new
    // object lands is settled when Space opens it, not when a kind is picked.
    void theAddMenuPlacesWhereThePointerWas() {
        Flow w;
        QVERIFY(w.load());
        auto *menu = w.window->findChild<QObject *>("addMenu");
        const QVector3D spots[] = {{2, 0, 1}, {-2, 0, -1}};
        for (const QVector3D &spot : spots) {
            QTest::mouseMove(w.window, w.at(spot) + QPoint(3, 3));
            QTest::mouseMove(w.window, w.at(spot));
            const int before = w.backend.count();
            w.key(Qt::Key_Space);
            w.key(Qt::Key_1);
            QVERIFY(QTest::qWaitFor([&] { return w.backend.count() == before + 1 && !menu->property("visible").toBool(); }));
            const QVector3D landed = w.backend.objects().last().position;
            QVERIFY2(qAbs(landed.x() - spot.x()) < 0.2f && qAbs(landed.z() - spot.z()) < 0.2f,
                     qPrintable(QString("%1 %2 %3").arg(landed.x()).arg(landed.y()).arg(landed.z())));
        }
    }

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

    // An area light's own fields, and no switch drawn over what is above it.
    void anAreaLightInThePanel() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1400);
        QVERIFY(w.addThroughMenu(Qt::Key_A));
        QCOMPARE(w.backend.selected().value("kind").toString(), QString("area"));
        const int panel = w.backend.selectedId();
        QTest::qWait(50);
        w.edit("panelWidthField", "2");
        w.edit("panelHeightField", "0.5");
        QCOMPARE(w.backend.get(panel).value("panelWidth").toFloat(), 2.0f);
        QCOMPARE(w.backend.get(panel).value("panelHeight").toFloat(), 0.5f);
        const auto drawn = [&](const char *name) {
            QQuickItem *item = w.item(name);
            if (auto *indicator = item->property("indicator").value<QQuickItem *>())
                item = indicator;
            return item->mapRectToScene(QRectF(0, 0, item->width(), item->height()));
        };
        const QRectF field = drawn("panelHeightField"), round = drawn("panelDiscSwitch"), shadow = drawn("shadowSwitch");
        QVERIFY2(round.top() >= field.bottom() && shadow.top() >= round.bottom(),
                 qPrintable(QString("%1 %2-%3 %4").arg(field.bottom()).arg(round.top()).arg(round.bottom()).arg(shadow.top())));
        QVERIFY(drawn("studioKeySwitch").top() >= drawn("environmentKind").bottom());
        w.click(w.item("panelDiscSwitch"));
        QVERIFY(w.backend.get(panel).value("panelDisc").toBool());
        QVERIFY(!w.item("panelHeightField")->isVisible());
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
        // Without perspective it has the height it shows in place of that, the
        // same at where it is focused, and what it had is there to go back to.
        QVERIFY(!w.item("parallelHeightField")->isVisible());
        w.click(w.item("perspectiveSwitch"));
        QVERIFY(w.backend.get(camera).value("parallelHeight").toFloat() > 0);
        QVERIFY(!w.item("fieldOfViewField")->isVisible());
        QVERIFY(w.item("parallelHeightField")->isVisible());
        w.edit("parallelHeightField", "2.5");
        QCOMPARE(w.backend.get(camera).value("parallelHeight").toFloat(), 2.5f);
        w.edit("parallelHeightField", "0");
        QCOMPARE(w.backend.get(camera).value("parallelHeight").toFloat(), 2.5f);
        w.click(w.item("perspectiveSwitch"));
        QCOMPARE(w.backend.get(camera).value("parallelHeight").toFloat(), 0.0f);
        QCOMPARE(w.backend.get(camera).value("fieldOfView").toFloat(), 35.0f);
        QVERIFY(w.item("fieldOfViewField")->isVisible());
        w.edit("renderWidthField", "800");
        w.edit("renderHeightField", "600");
        QCOMPARE(w.backend.renderWidth(), 800);
        QCOMPARE(w.backend.renderHeight(), 600);
        w.edit("renderBackgroundField", "#123");
        QCOMPARE(w.backend.renderBackground(), QColor("#112233"));
        w.click(w.item("transparentSwitch"));
        QVERIFY(w.backend.renderTransparent());
        w.edit("shutterField", "0.5");
        QCOMPARE(w.backend.shutter(), 0.5);
        QVERIFY(w.text("activeCameraLabel").contains("this camera"));
        QVERIFY(w.clean());
    }

    void theCameraPanelSetsDepthOfField() {
        Flow w;
        QVERIFY(w.load());
        const int ball = w.backend.add("sphere");
        w.backend.setTransform(ball, {0, 0.5f, -3}, {}, {1, 1, 1});
        const int camera = w.backend.add("camera");
        w.backend.setTransform(camera, {0, 0.5f, 3}, {}, {1, 1, 1});
        QTest::qWait(50);
        // A focus never set reads as automatic; a blur sets it where the
        // render would focus, in one undoable step.
        QVERIFY(w.item("blurField")->isVisible());
        QVERIFY(!w.item("focusOnButton")->isVisible());
        QVERIFY(w.item("focusOnHint")->isVisible());
        w.edit("blurField", "0.5");
        QCOMPARE(w.backend.get(camera).value("blur").toFloat(), 0.5f);
        QVERIFY(std::abs(w.backend.get(camera).value("focus").toFloat() - 5.5f) < 1e-3f);
        w.backend.undo();
        QCOMPARE(w.backend.get(camera).value("focus").toFloat(), 0.0f);
        w.backend.redo();
        w.edit("focusField", "2.25");
        QCOMPARE(w.backend.get(camera).value("focus").toFloat(), 2.25f);
        // The ball, then the camera too: the camera is the one shown, and
        // it focuses on the ball's middle.
        w.backend.select(ball);
        w.backend.toggleSelected(camera);
        QTest::qWait(50);
        QVERIFY(w.item("focusOnButton")->isVisible());
        QCOMPARE(w.text("focusOnButton"), QString("Focus on Sphere"));
        // Pressed as the keyboard would, as it may sit below the panel's fold.
        QVERIFY(QMetaObject::invokeMethod(w.item("focusOnButton"), "click"));
        QCOMPARE(w.backend.get(camera).value("focus").toFloat(), 6.0f);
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
        // The file is the size the scene asks for, whatever size was grabbed.
        QCOMPARE(QImage(w.path("shot.png")).size(), QSize(w.backend.renderWidth(), w.backend.renderHeight()));
        QVERIFY(w.backend.error().isEmpty());
        QVERIFY(w.item("content")->isEnabled());
        QVERIFY(w.clean());
    }

    // Where the two features meet.

    // One of an object's materials chosen in the panel is what the fields
    // there show and change.
    void theMaterialListChoosesWhatThePanelEdits() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1500);
        const int cube = w.backend.add("cube");
        w.backend.select(cube);
        w.backend.setMaterial({cube}, "roughness", 0.3);
        w.backend.setColor(cube, QColor("#112233"));
        QTest::qWait(50);
        QVERIFY(!w.item("materialList")->isVisible());
        w.click(w.item("addMaterial"));
        QTest::qWait(50);
        QVERIFY(w.item("materialList")->isVisible());
        const QString name = w.backend.materialPart();
        QVERIFY(!name.isEmpty());
        // It starts as the object is, and is changed without it.
        QCOMPARE(w.text("roughnessField"), QString("0.30"));
        w.edit("roughnessField", "0.9");
        w.edit("colorField", "#ff0000");
        const auto object = [&]() -> const SceneObject & { return w.backend.objects().first(); };
        QCOMPARE(object().parts.first().material.roughness, 0.9f);
        QCOMPARE(object().parts.first().color, QColor("#ff0000"));
        QCOMPARE(object().material.roughness, 0.3f);
        QCOMPARE(object().color, QColor("#112233"));
        w.backend.setTextureField({cube}, "image", "builtin:brick");
        QCOMPARE(object().parts.first().material.texture.image, QString("builtin:brick"));
        QVERIFY(!object().material.texture.isSet());
        // A slider's drag is one step, and Escape's is none.
        w.backend.previewMaterial({cube}, "metallic", 0.4);
        w.backend.previewMaterial({cube}, "metallic", 0.7);
        w.backend.commitMaterial();
        QCOMPARE(object().parts.first().material.metallic, 0.7f);
        w.backend.previewMaterial({cube}, "metallic", 0.1);
        w.backend.cancelMaterial();
        QCOMPARE(object().parts.first().material.metallic, 0.7f);
        w.backend.undo();
        QCOMPARE(object().parts.first().material.metallic, 0.0f);

        // The selected faces are given it, and it is drawn on them alone.
        QVERIFY(!w.item("paintFaces")->isVisible());
        w.backend.setEditing(true);
        w.backend.setElementMode("face");
        w.backend.selectElement(4);
        QTest::qWait(50);
        QVERIFY(w.item("paintFaces")->isVisible());
        w.click(w.item("paintFaces"));
        QCOMPARE(partOfFaces(object().mesh, 1), (QVector<int>{0, 0, 0, 0, 1, 0}));
        w.backend.setEditing(false);
        QTest::qWait(50);
        QCOMPARE(w.backend.index(0).data(Backend::PartsRole).toList().size(), 2);

        // Named, unchosen and removed.
        w.edit("materialName", "Lid");
        QCOMPARE(w.backend.materialPart(), QString("Lid"));
        w.click(w.item("materialRow0"));
        QCOMPARE(w.backend.materialPart(), QString());
        QTest::qWait(50);
        QCOMPARE(w.text("roughnessField"), QString("0.30"));
        w.click(w.item("materialRow1"));
        QTest::qWait(50);
        w.click(w.item("removeMaterial"));
        QVERIFY(object().parts.isEmpty());
        QVERIFY(partOfFaces(object().mesh, 1).isEmpty());
        QVERIFY(w.clean());
    }

    void theMaterialSectionIsTheMeshesAlone() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1400);
        const int cube = w.backend.add("cube", {-1.5f, 0.5f, 0});
        const int sun = w.backend.add("sun");
        const int camera = w.backend.add("camera");
        QTest::qWait(50);
        auto *section = w.item("materialSection");
        QVERIFY(section);

        // A light or a camera alone: no material to show.
        QVERIFY(!section->isVisible());
        w.backend.select(sun);
        QTest::qWait(50);
        QVERIFY(!section->isVisible());
        QVERIFY(w.item("stagePanel")->isVisible());
        w.backend.selectObjects({sun, camera});
        QTest::qWait(50);
        QVERIFY(!section->isVisible());

        // With a mesh among them, even with a light active, it shows the
        // mesh's material and an edit goes to the mesh alone.
        w.backend.setMaterial({cube}, "roughness", 0.3);
        w.backend.select(sun);
        w.backend.selectObjects({sun, cube, camera});
        QTest::qWait(50);
        QCOMPARE(w.backend.selectedId(), sun);
        QVERIFY(section->isVisible());
        QCOMPARE(w.text("roughnessField"), QString("0.30"));
        w.edit("metallicField", "0.8");
        QCOMPARE(w.backend.get(cube).value("metallic").toFloat(), 0.8f);
        QCOMPARE(w.text("metallicField"), QString("0.80"));
        w.click(w.item("shading_flat"));
        QCOMPARE(w.backend.get(cube).value("shading").toString(), QString("flat"));
        for (int id : {sun, camera})
            QVERIFY(!w.backend.get(id).contains("metallic"));

        // The viewport draws no surface or wireframe for a light or a
        // camera, in any view: their gizmos stand in for them.
        auto *meshes = w.viewport()->findChild<QObject *>("meshObjects");
        QVERIFY(meshes);
        auto delegate = [&](int row) {
            QQuick3DObject *object = nullptr;
            QMetaObject::invokeMethod(meshes, "objectAt", Q_RETURN_ARG(QQuick3DObject *, object), Q_ARG(int, row));
            return object;
        };
        w.key(Qt::Key_Z);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("wireframe"));
        QVERIFY(delegate(0) && delegate(0)->property("visible").toBool());
        for (int row : {1, 2}) {
            QVERIFY(delegate(row));
            QVERIFY(!delegate(row)->property("visible").toBool());
            QVERIFY(!delegate(row)->property("hasMesh").toBool());
        }
        QVERIFY(w.clean());
    }

    void theTracedViewClearsUpAndFollowsTheScene() {
        if (!LiveTrace::available())
            QSKIP("This Omablend can't trace");
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QVERIFY(w.backend.saveAs(w.path("scene.omablend")));
        auto *traced = w.viewport()->findChild<TracedView *>("tracedView");
        QVERIFY(traced);
        QObject *scene = w.item("sceneView");
        auto *environment = scene->property("environment").value<QObject *>();
        auto clear = [&] { return environment->property("transparent").toBool(); };
        QVERIFY(!traced->on() && !traced->shown() && !clear());

        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.key(Qt::Key_Z, Qt::ShiftModifier);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("traced"));
        QCOMPARE(w.text("statusView"), QString("Traced: starting"));
        // Until there is a picture the 3D view draws the material preview.
        QVERIFY(!clear());
        QTRY_VERIFY_WITH_TIMEOUT(traced->shown(), 20000);
        QVERIFY(clear());
        QVERIFY(w.text("statusView").startsWith("Traced"));

        // What changes nothing in the picture leaves it there.
        w.backend.select(-1);
        w.backend.select(cube);
        QVERIFY(w.backend.save());
        QVERIFY(traced->shown());

        // A change takes it away at once, and there is a new one after it.
        w.backend.setColor(cube, "#ff0000");
        QVERIFY(!traced->shown() && !clear());
        QTRY_VERIFY_WITH_TIMEOUT(traced->shown(), 20000);
        auto *orbit = w.viewport()->findChild<OrbitCamera *>("orbit");
        orbit->orbit(20, 0);
        QVERIFY(!traced->shown());
        QTRY_VERIFY_WITH_TIMEOUT(traced->shown(), 20000);

        // While something is dragged out nothing is traced; until it moves,
        // the picture is still true.
        w.key(Qt::Key_G);
        QVERIFY(traced->busy() && traced->shown());
        QTest::mouseMove(w.window, w.at({1, 0.5f, 0}));
        QTRY_VERIFY(!traced->shown());
        QTest::qWait(400);
        QVERIFY(!traced->shown());
        w.key(Qt::Key_Return);
        QVERIFY(!traced->busy());
        QTRY_VERIFY_WITH_TIMEOUT(traced->shown(), 20000);

        // Out of the view it is all let go of.
        w.key(Qt::Key_Z);
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("solid"));
        QVERIFY(!traced->on() && !traced->shown() && !clear());
        QVERIFY(w.clean());
    }

    // The blur of what moves is the camera's: seen through it, at rest.
    void theTracedViewIsBlurredThroughTheCamera() {
        if (!LiveTrace::available())
            QSKIP("Built without Embree.");
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        const auto apply = [&](QByteArray ops) {
            QJsonArray results;
            QString why;
            int failedAt = -1;
            return applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &why, &failedAt);
        };
        QVERIFY(apply("[{'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0.5, 6], 'active': true}, {'op': 'scene', 'shutter': 0.5},"
                                        "{'op': 'key', 'object': 0, 'channel': 'position', 'keys': [{'frame': 1, 'value': [-3, 0.5, 0], 'ease': 'linear'}, {'frame': 5, 'value': [3, 0.5, 0]}]}]"));
        w.backend.setCurrentFrame(3);
        auto *traced = w.viewport()->findChild<TracedView *>("tracedView");
        auto *orbit = w.viewport()->findChild<OrbitCamera *>("orbit");
        w.key(Qt::Key_Z, Qt::ShiftModifier);
        const auto full = [&] { return traced->shown() && traced->samples() >= 16; };
        // The free view is sharp, however long it is left alone.
        QVERIFY(!orbit->lookingThrough());
        QTRY_VERIFY_WITH_TIMEOUT(full(), 60000);
        QVERIFY(!traced->blurred());
        w.key(Qt::Key_0);
        QVERIFY(orbit->lookingThrough());
        QVERIFY(!traced->shown());
        QTRY_VERIFY_WITH_TIMEOUT(traced->blurred(), 60000);
        // A value being dragged out is shown sharp until it is let go of.
        w.backend.previewMaterial({cube}, "roughness", 0.9);
        QVERIFY(w.backend.dragging());
        QTRY_VERIFY_WITH_TIMEOUT(full(), 60000);
        QVERIFY(!traced->blurred());
        w.backend.commitMaterial();
        QVERIFY(!w.backend.dragging());
        QTRY_VERIFY_WITH_TIMEOUT(traced->blurred(), 60000);
        w.backend.setShutter(0);
        QVERIFY(!traced->shown());
        QTRY_VERIFY_WITH_TIMEOUT(full(), 60000);
        QVERIFY(!traced->blurred());
        QVERIFY(w.clean());
    }

    // Particles are too, by the shutter alone: the frame stays as it is, which
    // running ops would not leave it.
    void particlesInTheTracedViewAreBlurredThroughTheCamera() {
        if (!LiveTrace::available())
            QSKIP("Built without Embree.");
        Flow w;
        QVERIFY(w.load());
        const auto apply = [&](QByteArray ops) {
            QJsonArray results;
            QString why;
            int failedAt = -1;
            return applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &why, &failedAt);
        };
        QVERIFY(apply("[{'op': 'add', 'kind': 'camera', 'name': 'Eye', 'position': [0, 0, 6], 'active': true},"
                      "{'op': 'add', 'kind': 'cube', 'name': 'Box', 'position': [0, -1.5, 0], 'scale': [0.3, 0.3, 0.3]},"
                      "{'op': 'particles', 'object': 'Box', 'rate': 60, 'life': 2, 'speed': 30, 'cone': 20, 'size': 0.3, 'color': '#ffd040'}]"));
        w.backend.setCurrentFrame(24);
        auto *traced = w.viewport()->findChild<TracedView *>("tracedView");
        w.key(Qt::Key_0);
        w.key(Qt::Key_Z, Qt::ShiftModifier);
        const auto seen = [&] {
            [&] { QTRY_VERIFY_WITH_TIMEOUT(traced->shown() && traced->samples() >= 4, 60000); }();
            return traced->picture().scaled(160, 120, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        };
        // How many of them look quite otherwise.
        const auto apart = [](const QImage &a, const QImage &b) {
            int count = 0;
            for (int y = 0; y < a.height(); ++y)
                for (int x = 0; x < a.width(); ++x)
                    count += std::abs(qRed(a.pixel(x, y)) - qRed(b.pixel(x, y))) > 30;
            return count;
        };
        const QImage still = seen();
        w.backend.setShutter(1);
        QVERIFY(!traced->shown());
        const QImage blurred = seen();
        QVERIFY2(apart(still, blurred) > 100, qPrintable(QString::number(apart(still, blurred))));
        w.backend.setShutter(0);
        QVERIFY(!traced->shown());
        const QImage again = seen();
        QCOMPARE(w.backend.currentFrame(), 24);
        QVERIFY2(apart(still, again) < 10, qPrintable(QString("%1, and %2 blurred").arg(apart(still, again)).arg(apart(still, blurred))));
        QVERIFY(w.clean());
    }

    void theSceneLightsLightTheMaterialPreviewAlone() {
        // Solid and wireframe always have the studio lighting; the material
        // preview has the scene's own lights once one is visible.
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube", {0, 0.5f, 0});
        auto *studio = w.viewport()->findChild<QObject *>("studioLight");
        auto *lights = w.viewport()->findChild<QObject *>("sceneLights");
        QVERIFY(studio && lights);
        auto byScene = [&] { return w.viewport()->property("sceneLights").toBool(); };
        auto view = [&] { return w.viewport()->property("viewMode").toString(); };
        auto lit = [&](bool scene) {
            return byScene() == scene && lights->property("visible").toBool() == scene
                && studio->property("visible").toBool() == !scene;
        };
        QTest::mouseMove(w.window, w.center(w.viewport()));

        // No lights: the studio in every view.
        for (int i = 0; i < (LiveTrace::available() ? 4 : 3); ++i) {
            QVERIFY2(lit(false), qPrintable(view()));
            w.key(Qt::Key_Z);
        }
        QCOMPARE(view(), QString("solid"));

        const int sun = w.backend.add("sun");
        QVERIFY(w.backend.sceneLit());
        QVERIFY(lit(false));
        w.key(Qt::Key_Z);
        QCOMPARE(view(), QString("wireframe"));
        QVERIFY(lit(false));
        w.key(Qt::Key_Z);
        QCOMPARE(view(), QString("material"));
        QVERIFY(lit(true));
        // The studio image stays for reflections, dimmer, and the glow is on.
        auto *environment = w.item("sceneView")->property("environment").value<QObject *>();
        QVERIFY(environment);
        QVERIFY(environment->property("lightProbe").value<QObject *>());
        QCOMPARE(QQmlListReference(environment, "effects").count(), 1);
        QCOMPARE(environment->property("probeExposure").toFloat(), 0.35f);

        // A hidden light lights nothing: back to the studio.
        w.backend.setVisible(sun, false);
        QVERIFY(lit(false));
        w.backend.setVisible(sun, true);
        QVERIFY(lit(true));
        w.viewport()->setProperty("viewMode", "solid");
        QVERIFY(lit(false));
        QVERIFY(!environment->property("lightProbe").value<QObject *>());
        QCOMPARE(QQmlListReference(environment, "effects").count(), 0);
        QVERIFY(w.clean());
    }

    void ctrlPParentsAndAltPClears() {
        Flow w;
        QVERIFY(w.load());
        const int body = w.backend.add("cube", {0, 0.5f, 0});
        const int wheel = w.backend.add("cylinder", {2, 0.5f, 0});
        const int hub = w.backend.add("sphere", {-2, 0.5f, 0});
        QTRY_VERIFY(w.item("row2"));
        // Whether the item is there and showing. A row's items can be
        // remade as the list settles, so they are looked up afresh each time.
        auto shown = [&](const char *name) {
            QQuickItem *found = w.item(name);
            return found && found->isVisible();
        };

        // With one object selected there is nothing to parent; the status
        // line says how to go about it.
        w.backend.select(body);
        w.key(Qt::Key_P, Qt::ControlModifier);
        QCOMPARE(w.backend.parentOf(body), -1);
        QTRY_COMPARE(w.text("statusNotice"), QString("Select the children, then the parent last, and press Ctrl+P."));
        QVERIFY(w.item("parentRow") && !w.item("parentRow")->isVisible());

        // The children first, the parent last: it is the active one.
        w.backend.selectObjects({wheel, hub});
        w.backend.toggleSelected(body);
        w.key(Qt::Key_P, Qt::ControlModifier);
        QCOMPARE(w.backend.parentOf(wheel), body);
        QCOMPARE(w.backend.parentOf(hub), body);
        QTRY_COMPARE(w.text("statusNotice"), QString("Parented 2 objects to Cube."));
        QCOMPARE(undoSteps(w.backend), 4);
        // The children's rows have the hook; the parent's hasn't.
        QTRY_VERIFY(shown("link1"));
        QTRY_VERIFY(shown("link2"));
        QTRY_VERIFY(w.item("link0"));
        QVERIFY(!w.item("link0")->isVisible());

        // The panel names the active object's parent, and follows a rename.
        w.backend.select(wheel);
        QTRY_VERIFY(shown("parentRow"));
        QCOMPARE(w.text("parentLabel"), QString("Parent: Cube"));
        w.backend.rename(body, "Body");
        QCOMPARE(w.text("parentLabel"), QString("Parent: Body"));

        // A G in the viewport carries the unselected hub with the body.
        w.backend.select(body);
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.key(Qt::Key_G);
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}) + QPoint(80, 0));
        QTRY_VERIFY(position(w.backend, body).x() > 0.2f);
        const float moved = position(w.backend, body).x();
        QVERIFY(std::abs(position(w.backend, hub).x() - (-2 + moved)) < 1e-4f);
        // Escape puts both back.
        w.key(Qt::Key_Escape);
        QCOMPARE(position(w.backend, body), QVector3D(0, 0.5f, 0));
        QCOMPARE(position(w.backend, hub), QVector3D(-2, 0.5f, 0));

        // The panel's button clears the parent, as one step.
        w.backend.select(wheel);
        QTRY_VERIFY(shown("clearParentButton"));
        w.click(w.item("clearParentButton"));
        QCOMPARE(w.backend.parentOf(wheel), -1);
        QTRY_VERIFY(w.item("parentRow") && !w.item("parentRow")->isVisible());
        QVERIFY(w.viewport()->hasActiveFocus());
        QCOMPARE(undoSteps(w.backend), 6);

        // Alt+P clears every selected object's parent.
        w.backend.selectAll();
        w.key(Qt::Key_P, Qt::AltModifier);
        QCOMPARE(w.backend.parentOf(hub), -1);
        QTRY_COMPARE(w.text("statusNotice"), QString("Cleared the parent of 1 object."));
        QCOMPARE(undoSteps(w.backend), 7);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.parentOf(hub), body);
        QVERIFY(w.clean());
    }

    void parentKeysWaitWhileTyping() {
        Flow w;
        QVERIFY(w.load());
        const int body = w.backend.add("cube", {0, 0.5f, 0});
        const int wheel = w.backend.add("cylinder", {2, 0.5f, 0});
        w.backend.setParent({wheel}, body);
        w.backend.selectObjects({wheel, body});
        QTRY_VERIFY(w.item("row1"));
        const int steps = undoSteps(w.backend);
        // undoSteps() leaves the active object alone selected.
        w.backend.select(wheel);
        w.backend.toggleSelected(body);
        QCOMPARE(w.backend.selectedCount(), 2);

        // In the name field Ctrl+P and Alt+P are the field's, not the scene's.
        w.key(Qt::Key_F2);
        QVERIFY(w.item("nameField")->hasActiveFocus());
        w.key(Qt::Key_P, Qt::AltModifier);
        QCOMPARE(w.backend.parentOf(wheel), body);
        w.backend.clearParent({wheel});
        QCOMPARE(w.backend.selectedCount(), 2);
        QCOMPARE(w.backend.selectedId(), body);
        w.key(Qt::Key_P, Qt::ControlModifier);
        QCOMPARE(w.backend.parentOf(wheel), -1);
        // Escape puts back what the keys typed into the name, if anything.
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(w.viewport()->hasActiveFocus());
        QCOMPARE(w.backend.get(body).value("name").toString(), QString("Cube"));
        QCOMPARE(undoSteps(w.backend), steps + 1);

        // Nor in edit mode, where the keys belong to the mesh.
        w.backend.select(body);
        w.key(Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        w.backend.selectObjects({wheel}, true);
        QCOMPARE(w.backend.selectedCount(), 2);
        QVERIFY(w.backend.editing());
        w.key(Qt::Key_P, Qt::ControlModifier);
        QCOMPARE(w.backend.parentOf(wheel), -1);
        QVERIFY(w.clean());
    }

    void everyKeyHasOneShortcutInEveryMode() {
        // Two enabled Shortcuts on one key make it ambiguous: Qt then runs
        // neither, and logs nothing. So in each mode the window can be in,
        // every key has at most one, and while a dialog is out none at all.
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->width(), 1400);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        const int camera = w.backend.add("camera");
        w.backend.setTransform(camera, {0, 2, 8}, {-10, 0, 0}, {1, 1, 1});
        w.backend.select(-1);
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        QList<QObject *> shortcuts;
        for (QObject *object : w.window->findChildren<QObject *>())
            if (QByteArray(object->metaObject()->className()).startsWith("QQuickShortcut"))
                shortcuts << object;
        // Every popup's too.
        QVERIFY2(shortcuts.size() > 80, qPrintable(QString::number(shortcuts.size())));
        auto keysOf = [](QObject *shortcut) {
            QSet<QKeySequence> keys;
            auto add = [&](const QVariant &value) {
                if (value.metaType().id() == QMetaType::Int) {
                    for (const QKeySequence &key : QKeySequence::keyBindings(QKeySequence::StandardKey(value.toInt())))
                        keys << key;
                }
                else if (!value.toString().isEmpty())
                    keys << QKeySequence(value.toString());
            };
            add(shortcut->property("sequence"));
            for (const QVariant &value : shortcut->property("sequences").toList())
                add(value);
            return keys;
        };
        auto enabled = [&] {
            QHash<QString, int> count;
            for (QObject *shortcut : std::as_const(shortcuts))
                if (shortcut->property("enabled").toBool())
                    for (const QKeySequence &key : keysOf(shortcut))
                        ++count[key.toString(QKeySequence::PortableText)];
            return count;
        };
        auto oneEach = [&](const char *mode) {
            const QHash<QString, int> count = enabled();
            QStringList twice;
            for (auto it = count.begin(); it != count.end(); ++it)
                if (it.value() > 1)
                    twice << it.key();
            if (!twice.isEmpty())
                qWarning().noquote() << mode << "has more than one shortcut on" << twice.join(", ");
            return twice.isEmpty() && !count.isEmpty();
        };
        auto has = [&](const char *key) { return enabled().value(key) == 1; };

        QVERIFY(oneEach("idle"));
        QVERIFY(has("Z") && has("0") && has("F12") && has("Ctrl+E") && has("1") && has("Space"));
        w.backend.select(cube);
        QVERIFY(oneEach("selected"));
        QVERIFY(has("Ctrl+0"));
        QVERIFY(has("Ctrl+P") && has("Alt+P"));
        QVERIFY(has("Del"));
        QVERIFY(has("G"));
        for (const char *key : {"I", "Alt+I", "P", "Left", "Right", "Shift+Left", "Shift+Right", "Ctrl+Left", "Ctrl+Right"})
            QVERIFY2(has(key), key);
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        QVERIFY(oneEach("grab"));
        QVERIFY(has("Z") && has("Esc") && !has("F12"));
        // The digits type an amount then, and nothing else of theirs is on.
        QVERIFY(has("0") && has("7") && has(".") && has("Backspace") && !has("Del"));
        w.key(Qt::Key_0);
        QVERIFY(!w.orbit()->lookingThrough());
        QCOMPARE(w.viewport()->property("typed").toString(), QString("0"));
        w.key(Qt::Key_Escape);
        w.key(Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        QVERIFY(oneEach("edit mode"));
        QVERIFY(has("1") && has("Z") && has("0") && has("X") && has("Del") && !has("Ctrl+0"));
        QVERIFY(!has("Ctrl+P") && !has("Alt+P"));
        QVERIFY(!has("P") && !has("Left") && !has("Shift+Right"));
        // I insets here, where in object mode it keys.
        QVERIFY(has("I") && has("Ctrl+B") && has("Ctrl+R") && !has("Ctrl+-"));
        w.key(Qt::Key_A);
        w.key(Qt::Key_B, Qt::ControlModifier);
        QCOMPARE(w.mode(), QString("bevel"));
        QVERIFY(oneEach("bevel"));
        QVERIFY(has("Up") && has("Down") && has("1") && has("Return") && !has("I"));
        w.key(Qt::Key_Escape);
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        QVERIFY(oneEach("edit mode grab"));
        w.key(Qt::Key_Escape);
        w.key(Qt::Key_Tab);
        QVERIFY(!w.backend.editing());

        w.key(Qt::Key_0);
        QVERIFY(w.orbit()->lookingThrough());
        QVERIFY(oneEach("through the camera"));
        w.key(Qt::Key_0);

        w.key(Qt::Key_Space);
        QTRY_VERIFY(w.window->findChild<QObject *>("addMenu")->property("opened").toBool());
        QVERIFY(oneEach("add menu"));
        QVERIFY(has("0") && has("7") && !has("Z") && !has("F12"));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!w.window->findChild<QObject *>("addMenu")->property("visible").toBool());

        w.backend.selectObjects({cube, camera});
        QVERIFY(oneEach("several selected"));
        QVERIFY(has("Ctrl+-") && has("Ctrl++") && has("/"));
        w.backend.select(cube);

        w.key(Qt::Key_E, Qt::ControlModifier);
        QTRY_VERIFY(w.window->findChild<QObject *>("exportMenu")->property("opened").toBool());
        QVERIFY(oneEach("export menu"));
        QVERIFY(has("1") && !has("0"));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!w.window->findChild<QObject *>("exportMenu")->property("visible").toBool());

        QTest::keyClick(w.window, '?');
        QTRY_VERIFY(w.window->findChild<QObject *>("help")->property("opened").toBool());
        QVERIFY(oneEach("help"));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!w.window->findChild<QObject *>("help")->property("visible").toBool());
        QTRY_VERIFY(w.idle());

        // Typing, and the shading choice holding the keyboard: the field's
        // own keys only, none of the window's single keys.
        w.key(Qt::Key_F2);
        QVERIFY(w.window->property("typing").toBool());
        QVERIFY(!has("Z") && !has("0") && !has("G") && !has("1") && !has("Ctrl+P") && !has("Alt+P"));
        QVERIFY(!has("I") && !has("Alt+I") && !has("P") && !has("Left") && !has("Ctrl+Right"));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(w.viewport()->hasActiveFocus());
        w.item("shadingChoice")->forceActiveFocus();
        QVERIFY(w.window->property("typing").toBool());
        QVERIFY(!has("1") && !has("Z") && !has("Esc"));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(w.viewport()->hasActiveFocus());
        // A modifier's button or switch holding the keyboard: Space and
        // Return are its own.
        w.item("addArray")->forceActiveFocus();
        QVERIFY(w.window->property("typing").toBool());
        QVERIFY(!has("1") && !has("Z") && !has("Esc") && !has("Space") && !has("Del"));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(w.viewport()->hasActiveFocus());

        // While a dialog is out, whichever, no key of the window's is live:
        // an export's waits on a render's keys, a render's on an export's.
        for (const char *waiting : {"awaitingSave", "awaitingOpen", "awaitingExport", "awaitingRender"}) {
            w.window->setProperty(waiting, true);
            QVERIFY2(enabled().isEmpty(), waiting);
            QVERIFY(!w.item("content")->isEnabled());
            QVERIFY(!w.viewport()->property("keysEnabled").toBool());
            w.key(Qt::Key_F12);
            w.key(Qt::Key_0);
            w.key(Qt::Key_0, Qt::ControlModifier);
            w.key(Qt::Key_Z);
            w.key(Qt::Key_E, Qt::ControlModifier);
            QVERIFY(!w.orbit()->lookingThrough());
            QCOMPARE(w.viewport()->property("viewMode").toString(), QString("solid"));
            QVERIFY(!w.window->findChild<QObject *>("exportMenu")->property("visible").toBool());
            QVERIFY(!w.item("renderJob")->property("busy").toBool());
            w.window->setProperty(waiting, false);
            QVERIFY(w.idle());
        }
        QVERIFY(w.clean());
    }

    void theGridGivesWayToTheGround() {
        // A plane on the ground hides the grid rather than tying with it in
        // depth: the grid is pushed back along the line of sight, more with
        // the distance and at grazing angles. Only the GPU draws it, so this
        // checks it is wired.
        Flow w;
        QVERIFY(w.load());
        auto *material = w.viewport()->findChild<QObject *>("gridMaterial");
        QVERIFY(material);
        QVERIFY(material->inherits("QQuick3DCustomMaterial"));
        QVERIFY(material->property("groundStep").toDouble() > 0);
        QVERIFY(material->property("groundStep").toDouble() < 0.01);
        QFile shader(":/grid.vert");
        QVERIFY(shader.open(QIODevice::ReadOnly));
        const QByteArray code = shader.readAll();
        QVERIFY(code.contains("groundStep * length(sight)"));
        // Along the line of sight, so the lines stay on their pixels.
        QVERIFY(code.contains("CAMERA_POSITION + sight * (1.0 + push)"));
        QVERIFY(QFile::exists(":/grid.frag"));
        QVERIFY(w.clean());
    }

    // Animation.

    // Shift+I: everything from the frame shown comes later, or the keys chosen
    // in the timeline take longer; what can't be done is said where it was asked.
    void retimingFromTheWindow() {
        Flow w;
        QVERIFY(w.load());
        const int id = w.backend.add("cube", {0, 0.5f, 0});
        for (int frame : {1, 20, 40})
            QVERIFY(w.backend.setKeyAt(id, "position", frame, {float(frame), 0, 0}));
        const auto frames = [&] { return w.backend.keyFrames(); };
        QObject *dialog = w.window->findChild<QObject *>("retimeDialog");
        QVERIFY(dialog);
        w.backend.setCurrentFrame(20);
        w.key(Qt::Key_I, Qt::ShiftModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(!w.idle());
        QCOMPARE(w.text("retimeFrom"), QString("20"));
        QCOMPARE(w.text("retimeAmount"), QString("12"));
        w.key(Qt::Key_Return);
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(frames(), (QList<int>{1, 20, 32, 52}));
        QVERIFY(w.window->property("keyMessage").toString().contains("132"));
        w.backend.undo();
        QCOMPARE(frames(), (QList<int>{1, 20, 40}));
        QCOMPARE(w.backend.lastFrame(), 120);

        // Onto a key of its own it stays open and says why.
        w.click(w.item("timelineRetime"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        w.item("retimeAmount")->setProperty("text", "-19");
        w.key(Qt::Key_Return);
        QVERIFY(dialog->property("visible").toBool());
        QVERIFY2(w.text("retimeProblem").contains("frame 1"), qPrintable(w.text("retimeProblem")));
        QCOMPARE(frames(), (QList<int>{1, 20, 40}));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!dialog->property("visible").toBool());

        w.window->setProperty("keySelection", QVariantList{1, 20});
        w.click(w.item("timelineRetime"));
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(dialog->property("stretching").toBool());
        QCOMPARE(w.text("retimeTo"), QString("20"));
        w.item("retimePercent")->setProperty("text", "200");
        w.click(w.item("retimeButton"));
        QTRY_VERIFY(!dialog->property("visible").toBool());
        QCOMPARE(frames(), (QList<int>{1, 39, 59}));
        QVERIFY(w.clean());
    }

    void theTimelineFollowsTheScene() {
        Flow w;
        QVERIFY(w.load());
        QQuickItem *timeline = w.item("timeline");
        QVERIFY(timeline);
        // Along the bottom, over the status line, no taller than it asks.
        QCOMPARE(timeline->height(), timeline->implicitHeight());
        QCOMPARE(timeline->width(), qreal(w.window->width()));
        QVERIFY(w.viewport()->height() + timeline->height() + 28 <= w.window->height());
        QCOMPARE(timeline->property("first").toInt(), w.backend.firstFrame());
        QCOMPARE(timeline->property("last").toInt(), w.backend.lastFrame());
        QCOMPARE(timeline->property("fps").toInt(), w.backend.fps());
        QCOMPARE(timeline->property("frame").toInt(), 1);

        w.backend.setFrameRange(10, 80);
        w.backend.setFps(30);
        w.backend.setCurrentFrame(20);
        QCOMPARE(timeline->property("first").toInt(), 10);
        QCOMPARE(timeline->property("last").toInt(), 80);
        QCOMPARE(timeline->property("fps").toInt(), 30);
        QCOMPARE(timeline->property("frame").toInt(), 20);

        // What it asks for lands in the scene: the frame, the range and the
        // speed, those two a step each.
        QMetaObject::invokeMethod(timeline, "frameRequested", Q_ARG(int, 33));
        QCOMPARE(w.backend.currentFrame(), 33);
        QMetaObject::invokeMethod(timeline, "rangeEdited", Q_ARG(int, 5), Q_ARG(int, 50));
        QCOMPARE(w.backend.firstFrame(), 5);
        QCOMPARE(w.backend.lastFrame(), 50);
        QMetaObject::invokeMethod(timeline, "fpsEdited", Q_ARG(int, 25));
        QCOMPARE(w.backend.fps(), 25);
        QMetaObject::invokeMethod(timeline, "loopToggled");
        QVERIFY(!w.backend.loop());
        QVERIFY(!timeline->property("loop").toBool());

        // Playing, on the backend's clock: the play button shows Pause and
        // the frame moves on.
        qint64 clock = 0;
        w.backend.setClock([&clock] { return clock; });
        QMetaObject::invokeMethod(timeline, "playToggled");
        QVERIFY(w.backend.playing());
        QVERIFY(timeline->property("playing").toBool());
        QCOMPARE(w.item("timelinePlay")->property("glyph").toString(), QString("pause"));
        const int from = w.backend.currentFrame();
        clock += 200;
        w.backend.tick();
        QCOMPARE(w.backend.currentFrame(), from + 5);
        QCOMPARE(timeline->property("frame").toInt(), from + 5);
        QMetaObject::invokeMethod(timeline, "playToggled");
        QVERIFY(!w.backend.playing());

        // Edit mode holds the frame still: the timeline is off.
        w.backend.add("cube", {0, 0.5f, 0});
        QVERIFY(timeline->isEnabled());
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.key(Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        QVERIFY(!timeline->isEnabled());
        w.key(Qt::Key_Tab);
        QVERIFY(timeline->isEnabled());
        QVERIFY(w.clean());
    }

    void keysFromTheKeyboard() {
        Flow w;
        QVERIFY(w.load());
        const QString notice = "statusNotice";
        // With nothing selected there is nothing to key, and it says so.
        QTest::mouseMove(w.window, w.center(w.viewport()));
        w.key(Qt::Key_I);
        QVERIFY(w.backend.keyFrames().isEmpty());
        QCOMPARE(w.text(notice), QString("Select an object to set a key"));

        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QCOMPARE(w.backend.selectedId(), cube);
        const int start = undoSteps(w.backend);
        w.backend.setCurrentFrame(12);
        w.key(Qt::Key_I);
        QCOMPARE(w.backend.keyFrames(), QList<int>{12});
        QCOMPARE(w.backend.channelKeys().value("position").toString(), QString("keyed"));
        QCOMPARE(w.backend.channelKeys().value("rotation").toString(), QString("keyed"));
        QCOMPARE(w.backend.channelKeys().value("scale").toString(), QString("keyed"));
        QCOMPARE(w.backend.channelKeys().value("color").toString(), QString());
        QCOMPARE(undoSteps(w.backend), start + 1);
        QCOMPARE(w.text(notice), QString("Key set at frame 12"));
        // Again on the same pose: the key is there, and no new step.
        w.key(Qt::Key_I);
        QCOMPARE(undoSteps(w.backend), start + 1);
        QCOMPARE(w.text(notice), QString("Key set at frame 12"));
        w.backend.setCurrentFrame(40);
        w.key(Qt::Key_I);
        QCOMPARE(w.backend.keyFrames(), (QList<int>{12, 40}));

        // Moving through time changes nothing stored.
        QVERIFY(w.backend.saveAs(w.path("keys.omablend")));
        QVERIFY(!w.backend.dirty());
        const int steps = undoSteps(w.backend);
        w.key(Qt::Key_Right);
        QCOMPARE(w.backend.currentFrame(), 41);
        w.key(Qt::Key_Left);
        w.key(Qt::Key_Left);
        QCOMPARE(w.backend.currentFrame(), 39);
        w.key(Qt::Key_Left, Qt::ShiftModifier);
        QCOMPARE(w.backend.currentFrame(), 12);
        w.key(Qt::Key_Left, Qt::ShiftModifier);
        QCOMPARE(w.backend.currentFrame(), 12);
        QCOMPARE(w.text(notice), QString("No key before frame 12"));
        w.key(Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(w.backend.currentFrame(), 40);
        w.key(Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(w.backend.currentFrame(), w.backend.lastFrame());
        w.key(Qt::Key_Left, Qt::ControlModifier);
        QCOMPARE(w.backend.currentFrame(), w.backend.firstFrame());
        QCOMPARE(w.item("timeline")->property("frame").toInt(), w.backend.firstFrame());
        QVERIFY(!w.backend.dirty());
        QCOMPARE(undoSteps(w.backend), steps);

        // P plays and pauses.
        w.key(Qt::Key_P);
        QVERIFY(w.backend.playing());
        w.key(Qt::Key_P);
        QVERIFY(!w.backend.playing());

        // Alt+I takes away the keys at this frame, and says when there are
        // none.
        w.backend.setCurrentFrame(12);
        w.key(Qt::Key_I, Qt::AltModifier);
        QCOMPARE(w.backend.keyFrames(), QList<int>{40});
        QCOMPARE(w.text(notice), QString("Keys removed at frame 12"));
        QCOMPARE(undoSteps(w.backend), steps + 1);
        w.key(Qt::Key_I, Qt::AltModifier);
        QCOMPARE(w.text(notice), QString("No key at frame 12 to remove"));
        QCOMPARE(undoSteps(w.backend), steps + 1);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.keyFrames(), (QList<int>{12, 40}));

        // The backend's own notice, newer, takes the line over.
        w.key(Qt::Key_I);
        QCOMPARE(w.text(notice), QString("Key set at frame 12"));
        w.key(Qt::Key_P, Qt::ControlModifier);
        QCOMPARE(w.text(notice), w.backend.notice());
        QVERIFY(!w.backend.notice().isEmpty());
        QVERIFY(w.clean());
    }

    void animationKeysWaitWhileTypingAndInEditMode() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTest::mouseMove(w.window, w.at({0, 0.5f, 0}));
        w.backend.setCurrentFrame(10);
        const int start = undoSteps(w.backend);
        // Counting the steps would take the field's object away under it,
        // so that waits for the end.
        auto untouched = [&] {
            return w.backend.keyFrames().isEmpty() && w.backend.currentFrame() == 10 && !w.backend.playing();
        };

        // In the name field the keys are the field's.
        w.key(Qt::Key_F2);
        QVERIFY(w.item("nameField")->hasActiveFocus());
        w.key(Qt::Key_End);
        w.key(Qt::Key_I);
        w.key(Qt::Key_P);
        w.key(Qt::Key_Left);
        w.key(Qt::Key_Right, Qt::ShiftModifier);
        w.key(Qt::Key_Left, Qt::ControlModifier);
        w.key(Qt::Key_I, Qt::AltModifier);
        QVERIFY(untouched());
        w.key(Qt::Key_Escape);
        QCOMPARE(w.backend.get(cube).value("name").toString(), QString("Cube"));
        QCOMPARE(w.backend.selectedId(), cube);

        // In the timeline's own frame field too.
        w.item("timelineFrame")->forceActiveFocus();
        QVERIFY(w.window->property("typing").toBool());
        w.key(Qt::Key_I);
        w.key(Qt::Key_P);
        w.key(Qt::Key_Right);
        w.key(Qt::Key_Right, Qt::ControlModifier);
        QCOMPARE(w.text("timelineFrame"), QString("ip"));
        QCOMPARE(w.backend.selectedId(), cube);
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(w.viewport()->hasActiveFocus());
        QCOMPARE(w.text("timelineFrame"), QString("10"));
        QVERIFY(untouched());
        QCOMPARE(w.backend.selectedId(), cube);

        // Edit mode holds the frame still and keeps its keys for the mesh.
        w.key(Qt::Key_Tab);
        QVERIFY(w.backend.editing());
        w.key(Qt::Key_I);
        w.key(Qt::Key_P);
        w.key(Qt::Key_Right);
        w.key(Qt::Key_Right, Qt::ShiftModifier);
        QVERIFY(untouched());
        // The panel's key markers wait with them.
        QVERIFY(!w.item("keyMarker_position")->isEnabled());
        w.key(Qt::Key_Tab);
        QVERIFY(!w.backend.editing());
        QCOMPARE(undoSteps(w.backend), start);
        w.key(Qt::Key_Right);
        QCOMPARE(w.backend.currentFrame(), 11);
        QVERIFY(w.clean());
    }

    void thePanelsKeyMarkersKeyOneChannel() {
        Flow w;
        QVERIFY(w.load());
        // Tall enough for the whole panel over the timeline.
        w.window->resize(w.window->width(), 1100);
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        QTRY_VERIFY(w.item("keyMarker_rotation"));
        QTest::qWait(50);
        const int start = undoSteps(w.backend);
        for (const char *channel : {"position", "rotation", "scale", "color", "metallic", "roughness", "emission", "visible"})
            QVERIFY2(w.item(QString("keyMarker_") + channel)->isVisible(), channel);
        QVERIFY(!w.item("keyMarker_strength")->isVisible());
        QVERIFY(!w.item("keyMarker_fov")->isVisible());
        QVERIFY(!w.item("animationRow")->isVisible());

        // A click keys that channel alone, one step.
        w.backend.setCurrentFrame(8);
        w.click(w.item("keyMarker_rotation"));
        QVariantMap keys = w.backend.channelKeys();
        QCOMPARE(keys.value("rotation").toString(), QString("keyed"));
        QCOMPARE(keys.value("position").toString(), QString());
        QCOMPARE(keys.value("scale").toString(), QString());
        QCOMPARE(w.backend.keyFrames(), QList<int>{8});
        QCOMPARE(undoSteps(w.backend), start + 1);
        QVERIFY(w.item("animationRow")->isVisible());
        QVERIFY(w.viewport()->hasActiveFocus());
        w.click(w.item("keyMarker_metallic"));
        QCOMPARE(w.backend.channelKeys().value("metallic").toString(), QString("keyed"));
        // Elsewhere the channels are animated, not keyed.
        w.backend.setCurrentFrame(20);
        QCOMPARE(w.backend.channelKeys().value("rotation").toString(), QString("animated"));
        QVERIFY(w.item("keyMarker_rotation")->property("animated").toBool());
        QVERIFY(!w.item("keyMarker_rotation")->property("keyed").toBool());
        // On a keyed channel the click takes the key away.
        w.backend.setCurrentFrame(8);
        w.click(w.item("keyMarker_rotation"));
        QCOMPARE(w.backend.channelKeys().value("rotation").toString(), QString());
        QCOMPARE(w.backend.channelKeys().value("metallic").toString(), QString("keyed"));
        QCOMPARE(undoSteps(w.backend), start + 3);

        // A field typed in and left by a click on a marker commits first.
        w.click(w.item("positionX"));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("3");
        w.click(w.item("keyMarker_position"));
        QCOMPARE(w.backend.channelKeys().value("position").toString(), QString("keyed"));
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>().x(), 3.0f);

        // Clear animation takes every key of the selection away.
        w.click(w.item("clearAnimationButton"));
        QVERIFY(w.backend.keyFrames().isEmpty());
        QVERIFY(!w.item("animationRow")->isVisible());
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>().x(), 3.0f);

        // A light's strength and a camera's field of view have markers; a
        // light's material marks don't show the mesh's channels.
        const int sun = w.backend.add("sun");
        QTRY_VERIFY(w.item("keyMarker_strength")->isVisible());
        QVERIFY(!w.item("keyMarker_scale")->isVisible());
        w.backend.select(cube);
        w.backend.toggleSelected(sun);
        QCOMPARE(w.backend.selectedId(), sun);
        QVERIFY(w.item("materialSection")->isVisible());
        QVERIFY(!w.item("keyMarker_metallic")->isVisible());
        w.backend.add("camera");
        QTRY_VERIFY(w.item("keyMarker_fov")->isVisible());
        QVERIFY(!w.item("keyMarker_color")->isVisible());
        w.click(w.item("keyMarker_fov"));
        QCOMPARE(w.backend.channelKeys().value("fov").toString(), QString("keyed"));
        QVERIFY(w.clean());
    }

    void playingLeavesWhatIsTypedAlone() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        w.backend.setCurrentFrame(1);
        QVERIFY(w.backend.insertKey());
        w.backend.setCurrentFrame(48);
        w.backend.setTransform(cube, {4, 0.5f, 0}, {0, 0, 0}, {1, 1, 1});
        qint64 clock = 0;
        w.backend.setClock([&clock] { return clock; });
        w.backend.setCurrentFrame(1);
        w.backend.setPlaying(true);
        w.click(w.item("positionY"));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("2");
        // The frame moves on and the shown X with it; the Y being typed stays.
        clock += 1000;
        w.backend.tick();
        QCOMPARE(w.backend.currentFrame(), 25);
        QCOMPARE(w.text("positionY"), QString("2"));
        QVERIFY(w.text("positionX") != QString("0.00"));
        w.backend.setPlaying(false);
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.get(cube).value("position").value<QVector3D>().y(), 2.0f);
        QCOMPARE(w.backend.channelKeys().value("position").toString(), QString("keyed"));
        QVERIFY(w.clean());
    }

    void movingKeysOnTheTimelineMovesTheirSelection() {
        Flow w;
        QVERIFY(w.load());
        QQuickItem *timeline = w.item("timeline");
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        for (int frame : {5, 10}) {
            w.backend.setCurrentFrame(frame);
            QVERIFY(w.backend.insertKey());
        }
        auto selected = [&] {
            QList<int> frames;
            for (const QVariant &frame : timeline->property("selectedKeys").toList())
                frames << frame.toInt();
            return frames;
        };
        auto select = [&](const QVariantList &frames) {
            QMetaObject::invokeMethod(timeline, "keySelectionRequested", Q_ARG(QVariant, QVariant(frames)));
        };
        select({5});
        QCOMPARE(selected(), QList<int>{5});
        // A new key eases smoothly, and the ease buttons show it.
        QCOMPARE(timeline->property("ease").toString(), QString("smooth"));
        QMetaObject::invokeMethod(timeline, "easeRequested", Q_ARG(QString, "linear"));
        QCOMPARE(timeline->property("ease").toString(), QString("linear"));

        // Moved, the selection goes with the keys.
        QMetaObject::invokeMethod(timeline, "keysMoveRequested", Q_ARG(int, 3), Q_ARG(bool, false));
        QCOMPARE(w.backend.keyFrames(), (QList<int>{8, 10}));
        QCOMPARE(selected(), QList<int>{8});
        QCOMPARE(timeline->property("ease").toString(), QString("linear"));
        // Copied, it stays on the originals.
        QMetaObject::invokeMethod(timeline, "keysMoveRequested", Q_ARG(int, 4), Q_ARG(bool, true));
        QCOMPARE(w.backend.keyFrames(), (QList<int>{8, 10, 12}));
        QCOMPARE(selected(), QList<int>{8});
        // A move onto other keys replaces them; the selection follows still.
        select({8, 12});
        QMetaObject::invokeMethod(timeline, "keysMoveRequested", Q_ARG(int, -2), Q_ARG(bool, false));
        QCOMPARE(w.backend.keyFrames(), (QList<int>{6, 10}));
        QCOMPARE(selected(), (QList<int>{6, 10}));
        // Undone, the keys it names are gone, and so is it.
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.keyFrames(), (QList<int>{8, 10, 12}));
        QCOMPARE(selected(), QList<int>{10});

        // Deleted, the selection goes too.
        QMetaObject::invokeMethod(timeline, "keysDeleteRequested");
        QCOMPARE(w.backend.keyFrames(), (QList<int>{8, 12}));
        QVERIFY(selected().isEmpty());
        QCOMPARE(timeline->property("ease").toString(), QString());

        // Another selection of objects drops it.
        select({8});
        QCOMPARE(selected(), QList<int>{8});
        w.backend.select(-1);
        QVERIFY(selected().isEmpty());
        w.backend.select(cube);
        QVERIFY(selected().isEmpty());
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
        for (const char *key : {"F12", "0", "Ctrl+Alt+0", "Ctrl+0", "Ctrl+P", "Alt+P", "I", "Alt+I", "P"})
            QVERIFY2(keys.contains(key), key);
        QVERIFY(w.clean());
    }
};

QTEST_MAIN(FlowTests)
#include "flow_tests.moc"
