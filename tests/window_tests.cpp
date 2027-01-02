// The window as a person has it before them: what the viewport draws, on the
// graphics card where there is one; the recipe board while others change the
// same recipe; and the panel at its smallest and with thousands of objects.

#include "flow.h"

#include <QAccessible>
#include <QOpenGLContext>
#include <QElapsedTimer>
#include <QPainter>
#include <QQuickItemGrabResult>
#include <QSemaphore>
#include <QSignalSpy>

#include <algorithm>
#include <array>

#include "builtinrecipes.h"
#include "falljob.h"
#include "gpu.h"
#include "offscreenrender.h"
#include "recipe.h"
#include "sceneops.h"
#include "viewportgeometry.h"
#include "windowmemory.h"

namespace {
// Where to leave the pictures compared, for looking at them.
QString s_out;
bool s_draws = false;
}

namespace {
// A flight of stairs on the board, with the keyboard there.
bool openBoard(Flow &w) {
    w.window->resize(1100, 900);
    w.backend.addBuiltinRecipe(w.backend.add("cube", {0, 0.5f, 0}), "stairs");
    QTest::qWait(50);
    w.key(Qt::Key_N);
    QTest::qWait(50);
    return w.item("recipeBoard")->isVisible() && w.item("recipeBoardCanvas")->hasActiveFocus();
}
} // namespace

namespace {
// A cube on its way from 0 to 10 between the frames 1 and 13 and on to 20 at
// 25, half way to the first, with that key selected.
struct CurveScene {
    Flow &w;
    int cube;
    explicit CurveScene(Flow &flow) : w(flow), cube(flow.backend.add("cube", {0, 0.5f, 0})) {
        for (int i = 0; i < 3; ++i)
            w.backend.setKeyAt(cube, "position", 1 + 12 * i, {10.0f * float(i), 0.5f, 0});
        w.backend.select(cube);
        w.backend.setCurrentFrame(7);
        w.window->setProperty("keySelection", QVariantList{1});
    }
    float shown() const { return w.backend.objects()[0].position.x(); }
    QObject *editor() const { return w.window->findChild<QObject *>("curveEditor"); }
    // Whether one step back these keys had this ease. Counting every step would
    // take back the keys too, and with them what is selected.
    bool lastStepWas(const QList<int> &frames, const QString &ease) {
        w.backend.undo();
        const bool was = w.backend.keyEase(frames) == ease;
        w.backend.redo();
        return was;
    }
    bool open() {
        w.window->setProperty("keySelection", QVariantList{1});
        w.click(w.item("timelineEase-own"));
        return QTest::qWaitFor([&] { return editor()->property("opened").toBool(); });
    }
};

// Keeps a picture of the window, where they are asked for. Of the items, as an
// offscreen window's own surface never grows past the size it began with; its
// ground is no item.
bool picture(const Flow &w, const QString &name) {
    if (s_out.isEmpty())
        return true;
    const auto grab = w.window->contentItem()->grabToImage();
    QSignalSpy ready(grab.data(), &QQuickItemGrabResult::ready);
    if (!grab || !ready.wait())
        return false;
    QImage whole(grab->image().size(), QImage::Format_RGB32);
    whole.fill(w.window->color());
    QPainter(&whole).drawImage(0, 0, grab->image());
    return whole.save(s_out + "/" + name + ".png");
}

// Whether it has any keys.
bool keyed(const Backend &backend, int id) { return !backend.storedObjects()[backend.rowOf(id)].tracks.isEmpty(); }
} // namespace

class WindowTests : public QObject {
    Q_OBJECT
private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        QGuiApplication::setQuitOnLastWindowClosed(false);
        s_out = qEnvironmentVariable("WINDOW_OUT");
    }

    // The keys on Ctrl go on working with the keyboard on the board.
    void undoAndSaveReachTheBoard() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(openBoard(w));
        const auto nodes = [&] { return w.backend.storedObjects().last().modifiers[0].recipe->nodes.size(); };
        w.item("recipeBoard")->setProperty("chosen", "treads");
        const auto before = nodes();
        w.key(Qt::Key_Delete);
        QCOMPARE(nodes(), before - 1);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(nodes(), before);
        w.key(Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(nodes(), before - 1);
        w.key(Qt::Key_S, Qt::ControlModifier);
        QCOMPARE(w.picker.asked, QStringList{"save"});
        w.picker.dismiss();
        QVERIFY(w.clean());
    }

    // Another object selected while a node's number is typed: it goes to the
    // recipe it was typed for, though the other has a node of that name too.
    void aNumberGoesToTheRecipeItWasTypedFor() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(openBoard(w));
        const int a = w.backend.selectedId(), b = w.backend.add("cube", {3, 0.5f, 0});
        QJsonObject other = w.backend.storedObjects()[0].modifiers[0].recipe->toJson();
        other.insert("name", "Other");
        QString why;
        w.backend.addRecipe(b, Recipe::read(other, &why));
        w.backend.select(a);
        w.item("recipeBoard")->setProperty("chosen", "treads");
        QTRY_VERIFY(w.item("recipeField_size_x"));
        QTest::qWait(100);
        // The keyboard brings it into view, below the others as it is.
        auto *field = w.item("recipeField_size_x");
        field->forceActiveFocus();
        QVERIFY(field->hasActiveFocus());
        auto *sheet = w.item("recipeBoardSheet");
        const double top = field->mapToItem(sheet, QPointF()).y();
        QVERIFY2(top >= 0 && top + field->height() <= sheet->height(), qPrintable(QString::number(top)));
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("7");
        w.backend.select(b);
        const auto size = [&](int row) { return w.backend.storedObjects()[row].modifiers[0].recipe->node("treads")->written.value("size").toArray(); };
        QCOMPARE(size(0)[0].toDouble(), 7.0);
        QCOMPARE(size(1), other.value("nodes").toObject().value("treads").toObject().value("size").toArray());
        QVERIFY(w.clean());
    }

    void theBoardFollowsWhatOthersDoToTheRecipe() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(openBoard(w));
        const int cube = w.backend.selectedId();
        auto *board = w.item("recipeBoard");
        board->setProperty("chosen", "slab");
        QTRY_VERIFY(w.item("recipeField_at_x"));
        QTest::qWait(100);
        w.click(w.item("recipeField_at_x"));
        w.type("5");
        // The node goes while a number of it is typed.
        QVERIFY(w.backend.changeRecipe(cube, 0, {{"do", "rename"}, {"node", "slab"}, {"to", "board"}}).value("trouble").toString().isEmpty());
        QTest::qWait(50);
        QCOMPARE(board->property("chosen").toString(), QString());
        QVERIFY(w.item("recipeNode_board"));
        // Another recipe altogether, then none, then all of it taken back.
        w.backend.setRecipe(cube, 0, builtinrecipes::named("gear"));
        QTRY_COMPARE(w.text("recipeBoardName"), builtinrecipes::named("gear")->name);
        w.backend.removeModifier(cube, 0);
        QTRY_VERIFY(!board->property("any").toBool());
        QVERIFY(!w.item("recipeNode_board"));
        w.backend.undo();
        w.backend.undo();
        QTRY_VERIFY(w.item("recipeNode_board"));
        w.backend.removeSelected();
        QTRY_VERIFY(!board->property("any").toBool());
        w.backend.newScene();
        QTest::qWait(50);
        QVERIFY(w.clean());
    }

    // Moving the object is no change of its recipe: the cards stay the same ones.
    void theBoardIsLeftAloneWhileTheObjectMoves() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(openBoard(w));
        QPointer<QQuickItem> card = w.item("recipeNode_slab");
        QVERIFY(card);
        w.backend.setTransform(w.backend.selectedId(), {2, 1, 0}, {}, {1, 1, 1});
        QTest::qWait(50);
        QVERIFY(card);
        QCOMPARE(w.item("recipeNode_slab"), card.data());
        QVERIFY(w.clean());
    }

    // The numbers of a transform go up and down with the arrows, as the help says.
    void theArrowsNudgeATransform() {
        Flow w;
        QVERIFY(w.load());
        const int cube = w.backend.add("cube", {0, 0.5f, 0});
        const int start = undoSteps(w.backend);
        QTest::qWait(50);
        w.click(w.item("positionX"));
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Up);
        w.key(Qt::Key_Down);
        w.key(Qt::Key_Return);
        QCOMPARE(position(w.backend, cube).x(), 0.1f);
        QCOMPARE(undoSteps(w.backend), start + 1);
        QVERIFY(w.clean());
    }

    void theAddMenuFitsTheSmallestWindow() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(w.window->minimumSize());
        QTest::qWait(50);
        w.key(Qt::Key_Space);
        QTRY_VERIFY(w.item("add_camera"));
        QTest::qWait(300);
        auto *last = w.item("add_camera");
        QVERIFY(last->mapToScene({0, last->height()}).y() <= w.window->height());
        QVERIFY(w.clean());
    }

    // As many nodes as a recipe can have: choosing one after another, and moving
    // the object, take no notice of how many there are.
    void aLargeRecipeAnswersAtOnce() {
        const int count = Recipe::maxNodes - 1;
        QJsonObject nodes;
        QJsonArray of;
        for (int i = 0; i < count; ++i) {
            const QString name = QString("n%1").arg(i);
            if (i % 5 == 0) {
                nodes.insert(name, QJsonObject{{"node", "cube"}});
                of << name;
            } else {
                nodes.insert(name, QJsonObject{{"node", "move"}, {"of", QString("n%1").arg(i - 1)}, {"by", QJsonArray{i, 0, 0}}});
                of.last() = name;
            }
        }
        nodes.insert("all", QJsonObject{{"node", "join"}, {"of", of}});
        QString why;
        const auto recipe = Recipe::read(QJsonObject{{"name", "Big"}, {"nodes", nodes}, {"result", "all"}}, &why);
        QVERIFY2(recipe, qPrintable(why));
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1100, 900);
        const int id = w.backend.add("cube", {0, 0.5f, 0});
        w.backend.addRecipe(id, recipe);
        QTest::qWait(50);
        QElapsedTimer time;
        time.start();
        w.key(Qt::Key_N);
        QTRY_VERIFY(w.item("recipeNode_all"));
        const auto opened = time.restart();
        for (int i = 0; i < 10; ++i) {
            w.item("recipeBoard")->setProperty("chosen", QString("n%1").arg(i * 5 + 1));
            QCoreApplication::processEvents();
            QCOMPARE(w.text("recipeNodeName"), QString("n%1").arg(i * 5 + 1));
        }
        const auto chosen = time.restart();
        for (int i = 0; i < 10; ++i) {
            w.backend.setTransform(id, {float(i), 1, 0}, {}, {1, 1, 1});
            QCoreApplication::processEvents();
        }
        const auto moved = time.restart();
        qInfo() << "opened in" << opened << "ms, ten chosen in" << chosen << "ms, ten moves in" << moved << "ms";
        // It was over five seconds, with every choice of every field made each time.
        QVERIFY(chosen < 2000);
        QVERIFY(w.clean());
    }

    // A wall that varies by itself fills the window while the view goes round it and
    // nearer. Its pictures are made beside the window, which neither waits for them
    // nor shows the wall plain while larger ones are on their way.
    void variedWallWhileTheViewMoves() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(960, 540);
        const QJsonObject wall{{"name", "Wall"}, {"kind", "cube"}, {"position", QJsonArray{0, 0, 0}}, {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{40, 40, 40}}, {"color", "#b08050"},
                               {"vary", QJsonArray{QJsonObject{{"where", "smooth(0, 0.3, noise(x, y, z) + 0.5 * noise(x*2, y*2, z*2))"}, {"color", "#304050"}}}}};
        QVERIFY(write(w.path("wall.omablend"), QJsonDocument(QJsonObject{{"format", "omablend"}, {"version", 2}, {"objects", QJsonArray{wall}}}).toJson()));
        QVERIFY(w.backend.open(w.path("wall.omablend")));
        w.key(Qt::Key_Home);
        QVERIFY(w.viewport()->setProperty("viewMode", "material"));
        OrbitCamera *orbit = w.orbit();
        QVERIFY(orbit);
        const auto shown = [&] { return w.backend.data(w.backend.index(0), Backend::VaryRole).toMap(); };
        QTRY_VERIFY_WITH_TIMEOUT(shown().value("pictures").toBool(), 20000);
        const QString first = shown().value("share").toString();
        double longest = 0;
        for (int i = 0; i < 24; ++i) {
            QElapsedTimer time;
            time.start();
            orbit->orbit(3, 0);
            if (i % 8 == 7)
                orbit->zoom(3);
            w.window->grabWindow();
            QCoreApplication::processEvents();
            longest = std::max(longest, double(time.nsecsElapsed()) / 1e6);
            QVERIFY2(shown().value("pictures").toBool(), qPrintable(QString("plain at step %1").arg(i)));
        }
        qInfo("the longest step took %.0f ms", longest);
        // Come nearer, it gets a picture of the size it is seen at.
        QTRY_VERIFY_WITH_TIMEOUT(shown().value("share").toString() != first, 20000);
        QVERIFY(w.clean());
    }

    void thousandsOfObjectsStayQuick() {
        const int count = 5000;
        Flow w;
        QVERIFY(w.load());
        QJsonArray objects;
        const char *kinds[] = {"cube", "sphere", "cylinder", "torus", "cone"};
        for (int i = 0; i < count; ++i)
            objects << QJsonObject{{"name", QString("o%1").arg(i)}, {"kind", kinds[i % 5]}, {"position", QJsonArray{(i % 70) * 1.5, 0.5, (i / 70) * 1.5}},
                                   {"rotation", QJsonArray{0, 0, 0}}, {"scale", QJsonArray{0.5, 0.5, 0.5}}, {"color", QColor::fromHsv(i % 360, 150, 200).name()}};
        QVERIFY(write(w.path("many.omablend"), QJsonDocument(QJsonObject{{"format", "omablend"}, {"version", 2}, {"objects", objects}}).toJson()));
        QVERIFY(w.backend.open(w.path("many.omablend")));
        w.key(Qt::Key_Home);
        w.window->grabWindow();
        // From the key or the pointer until it is drawn, the middle one of five: a
        // computer that is busy with other things now and then holds one up.
        const auto isQuick = [&](const char *what, const std::function<void()> &go) {
            std::array<qint64, 5> took;
            for (qint64 &one : took) {
                QElapsedTimer time;
                time.start();
                go();
                QCoreApplication::processEvents();
                w.window->grabWindow();
                one = time.elapsed();
            }
            std::sort(took.begin(), took.end());
            qInfo() << what << took[2] << "ms, at most" << took[4];
            return took[2] < 1500;
        };
        const auto id = [&](int row) { return w.backend.storedObjects()[row].id; };
        w.backend.select(id(count / 2));
        QVERIFY(isQuick("select", [&] { w.key(Qt::Key_Down); }));
        const int one = w.backend.selectedId();
        const QVector3D from = position(w.backend, one);
        QPoint at(300, 300);
        const auto step = [&] { QTest::mouseMove(w.window, at += QPoint(9, 3)); };
        step();
        w.key(Qt::Key_G);
        QVERIFY(isQuick("drag one", step));
        w.key(Qt::Key_Return);
        QVERIFY(position(w.backend, one) != from);
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(position(w.backend, one), from);
        w.key(Qt::Key_A);
        w.key(Qt::Key_G);
        QVERIFY(isQuick("drag all", step));
        w.key(Qt::Key_Return);
        QVERIFY(position(w.backend, id(7)) != QVector3D(7 * 1.5f, 0.5f, 0));
        bool back = false;
        QVERIFY(isQuick("undo and redo all", [&] { (back = !back) ? w.backend.undo() : w.backend.redo(); }));
        QCOMPARE(position(w.backend, id(7)), QVector3D(7 * 1.5f, 0.5f, 0));
        QVERIFY(w.clean());
    }

    // Every field on the panel, whatever is selected: Escape takes back what was
    // typed and gives the keyboard to the viewport, and what makes no sense never
    // leaves a scene that can't be saved and opened again.
    void fieldsBearWhatIsTyped_data() {
        QTest::addColumn<QString>("kind");
        for (const char *kind : {"cube", "stairs", "text", "curve", "point", "camera"})
            QTest::newRow(kind) << kind;
    }
    void fieldsBearWhatIsTyped() {
        QFETCH(QString, kind);
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1100, 1400);
        const int id = w.backend.add(kind == "stairs" ? "cube" : kind, {0, 0.5f, 0});
        QVERIFY(id >= 0);
        if (kind == "stairs")
            w.backend.addBuiltinRecipe(id, "stairs");
        QTest::qWait(100);
        const auto fields = [&] {
            QList<QPointer<QQuickItem>> found;
            const std::function<void(QQuickItem *)> look = [&](QQuickItem *from) {
                if (from->property("startText").isValid() && from->isVisible() && from->isEnabled())
                    found << from;
                for (auto *child : from->childItems())
                    look(child);
            };
            look(w.window->contentItem());
            return found;
        };
        const int steps = undoSteps(w.backend);
        const auto all = fields();
        QVERIFY(all.size() >= 5);
        for (const auto &field : all) {
            QVERIFY(field);
            const QString before = field->property("text").toString();
            field->forceActiveFocus();
            w.type("7x");
            w.key(Qt::Key_Escape);
            QVERIFY2(!field->hasActiveFocus(), qPrintable(field->objectName()));
            QVERIFY2(w.viewport()->hasActiveFocus(), qPrintable(field->objectName()));
            QCOMPARE(field->property("text").toString(), before);
        }
        QCOMPARE(undoSteps(w.backend), steps);
        const auto count = all.size();
        QStringList bad;
        for (qsizetype i = 0; i < count; ++i)
            for (const char *typed : {"nan", "inf", "-1e999", "1e300", "1e30", "-5", "=", "= 1 /", "", "a b"}) {
                const auto now = fields();
                if (i >= now.size())
                    break;
                const QString what = now[i]->objectName() + " given " + typed;
                now[i]->forceActiveFocus();
                w.key(Qt::Key_A, Qt::ControlModifier);
                w.key(Qt::Key_Backspace);
                w.type(typed);
                w.key(Qt::Key_Return);
                QCoreApplication::processEvents();
                Backend again;
                if (!w.backend.saveAs(w.path("typed.omablend")) || !again.open(w.path("typed.omablend")))
                    bad << what + ": " + again.error();
                else if (!again.saveAs(w.path("again.omablend")) || read(w.path("again.omablend")) != read(w.path("typed.omablend")))
                    bad << what + ": another scene when opened";
                else
                    continue;
                w.backend.undo();
            }
        QVERIFY2(bad.isEmpty(), qPrintable("\n" + bad.join('\n')));
        QVERIFY(w.clean());
    }

    // Each button does what its key does, with a click and from the keyboard.
    void theToolbarRunsTheKeys() {
        Flow w;
        QVERIFY(w.load());
        w.click(w.item("toolAdd"));
        QTRY_VERIFY(w.window->findChild<QObject *>("addMenu")->property("opened").toBool());
        w.key(Qt::Key_1);
        QTRY_COMPARE(w.backend.count(), 1);
        QTRY_VERIFY(!w.window->findChild<QObject *>("addMenu")->property("visible").toBool());
        const int cube = w.backend.selectedId();
        const QVector3D from = position(w.backend, cube);
        w.click(w.item("toolGrab"));
        QCOMPARE(w.mode(), QString("grab"));
        QVERIFY(w.item("toolGrab")->property("on").toBool());
        QTest::mouseMove(w.window, w.center(w.viewport()));
        QTest::mouseMove(w.window, w.center(w.viewport()) + QPoint(60, 0));
        QTest::mouseClick(w.window, Qt::LeftButton, {}, w.center(w.viewport()) + QPoint(60, 0));
        QCOMPARE(w.mode(), QString());
        QVERIFY(position(w.backend, cube) != from);
        for (const auto &[tool, mode] : {std::pair{"toolRotate", "rotate"}, std::pair{"toolScale", "scale"}}) {
            w.click(w.item(tool));
            QCOMPARE(w.mode(), QString(mode));
            w.key(Qt::Key_Escape);
        }
        w.click(w.item("toolEdit"));
        QVERIFY(w.backend.editing());
        QVERIFY(!w.item("toolAdd")->isEnabled());
        w.click(w.item("toolEdit"));
        QVERIFY(!w.backend.editing());
        w.click(w.item("toolView_material"));
        QCOMPARE(w.viewport()->property("viewMode").toString(), QString("material"));
        QVERIFY(w.viewport()->hasActiveFocus());

        // With the keyboard: along the buttons and back.
        w.key(Qt::Key_F10);
        QVERIFY(w.item("toolMenu")->hasActiveFocus());
        w.key(Qt::Key_Right);
        w.key(Qt::Key_Right);
        QVERIFY(w.item("toolGrab")->hasActiveFocus());
        w.key(Qt::Key_Return);
        QCOMPARE(w.mode(), QString("grab"));
        w.key(Qt::Key_Escape);
        w.key(Qt::Key_F10);
        w.key(Qt::Key_Escape);
        QVERIFY(w.viewport()->hasActiveFocus());

        // Nothing selected leaves nothing to move.
        w.key(Qt::Key_Escape);
        QVERIFY(!w.item("toolGrab")->isEnabled());

        // T puts it away, and the viewport has its room.
        const double high = w.viewport()->height();
        w.key(Qt::Key_T);
        QTRY_VERIFY(w.viewport()->height() > high);
        QVERIFY(!w.item("toolbar")->isVisible());
        w.key(Qt::Key_F10);
        QTRY_VERIFY(w.window->findChild<QObject *>("mainMenu")->property("opened").toBool());
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!w.window->findChild<QObject *>("mainMenu")->property("visible").toBool());
        QTRY_VERIFY(w.viewport()->hasActiveFocus() && w.idle());
        w.key(Qt::Key_T);
        QVERIFY(w.item("toolbar")->isVisible());
        QVERIFY(w.clean());
    }

    // The menu names each key as it is, and choosing runs it.
    void theMenuRunsTheKeys() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(640, 460);
        QTest::qWait(50);
        w.backend.add("cube", {0, 0.5f, 0});
        auto *menu = w.window->findChild<QObject *>("mainMenu");
        const auto entries = menu->property("entries").toList();
        int named = 0;
        for (const QVariant &one : entries) {
            const QVariantMap entry = one.toMap();
            if (entry.isEmpty())
                continue;
            ++named;
            auto *shortcut = entry.value("shortcut").value<QObject *>();
            QVERIFY(shortcut);
            QStringList sequences{QKeySequence(shortcut->property("sequence").toString()).toString()};
            for (const QVariant &each : shortcut->property("sequences").toList())
                for (const QKeySequence &bound : each.typeId() == QMetaType::Int ? QKeySequence::keyBindings(QKeySequence::StandardKey(each.toInt()))
                                                                                 : QList{QKeySequence(each.toString())})
                    sequences << bound.toString();
            QVERIFY2(sequences.contains(entry.value("key").toString()), qPrintable(entry.value("name").toString() + sequences.join(' ')));
        }
        QCOMPARE(named, 14);
        const auto open = [&] {
            // Until it, or another menu, has faded it takes the clicks.
            if (!QTest::qWaitFor([&] { return w.idle() && !menu->property("visible").toBool(); }))
                return false;
            w.click(w.item("toolMenu"));
            return QTest::qWaitFor([&] { return menu->property("opened").toBool(); });
        };
        QVERIFY(open());
        if (!s_out.isEmpty())
            w.window->grabWindow().save(s_out + "/menu-640.png");
        // All of it is in the smallest window.
        auto *last = w.item("menu_?");
        QVERIFY(last->mapToScene({0, last->height()}).y() <= w.window->height());
        w.click(w.item("menu_Ctrl+Z"));
        QTRY_COMPARE(w.backend.count(), 0);
        QVERIFY(open());
        w.click(w.item("menu_Ctrl+Shift+Z"));
        QTRY_COMPARE(w.backend.count(), 1);
        QVERIFY(open());
        // New, Open, Import, Save, with the keyboard; what can't be done is passed by.
        for (int i = 0; i < 3; ++i)
            w.key(Qt::Key_Down);
        w.key(Qt::Key_Return);
        QTRY_COMPARE(w.picker.asked, QStringList{"save"});
        w.picker.dismiss();
        QVERIFY(open());
        w.click(w.item("menu_Ctrl+E"));
        QTRY_VERIFY(w.window->findChild<QObject *>("exportMenu")->property("opened").toBool());
        // Its last format has a digit too, and the keyboard stays with it.
        w.key(Qt::Key_6);
        QTRY_COMPARE(w.picker.last(), QString("export"));
        QVERIFY2(w.picker.suggested.last().endsWith("usdc"), qPrintable(w.picker.suggested.last()));
        w.picker.dismiss();
        QTRY_VERIFY(w.idle());
        QVERIFY(w.clean());
    }

    // In the smallest window the board and the properties are both there, and
    // the board takes turns between its nodes and their fields.
    void theBoardLeavesTheProperties() {
        Flow w;
        QVERIFY(w.load());
        QVERIFY(openBoard(w));
        auto *board = w.item("recipeBoard"), *properties = w.item("properties");
        const auto beside = [&] {
            return board->mapToScene({board->width(), 0}).x() <= properties->mapToScene({}).x() && properties->isVisible();
        };
        QVERIFY(beside());
        w.window->resize(640, 460);
        QTest::qWait(100);
        QVERIFY(beside());
        QVERIFY(w.viewport()->height() >= 90);
        QVERIFY(properties->parentItem()->parentItem()->parentItem()->height() >= 90);
        QVERIFY(board->property("narrow").toBool());
        board->setProperty("chosen", "treads");
        QVERIFY(!w.item("recipeBoardSheet")->isVisible());
        w.key(Qt::Key_Return);
        QVERIFY(w.item("recipeBoardSheet")->isVisible());
        QVERIFY(!w.item("recipeBoardCanvas")->isVisible());
        QVERIFY(w.item("recipeBoardBack")->hasActiveFocus());
        w.item("recipeField_size_x")->forceActiveFocus();
        w.key(Qt::Key_A, Qt::ControlModifier);
        w.type("3");
        if (!s_out.isEmpty())
            w.window->grabWindow().save(s_out + "/fields-640.png");
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.storedObjects()[0].modifiers[0].recipe->node("treads")->written.value("size").toArray()[0].toDouble(), 3.0);
        QVERIFY(w.item("recipeBoardBack")->hasActiveFocus());
        w.key(Qt::Key_Escape);
        QVERIFY(w.item("recipeBoardCanvas")->hasActiveFocus());

        // Higher by dragging its top, and by the keys; as high next time.
        w.window->resize(1100, 900);
        QTest::qWait(100);
        const double high = board->height();
        const QPoint grip = board->mapToScene({200, 1}).toPoint();
        QTest::mousePress(w.window, Qt::LeftButton, {}, grip);
        for (int i = 1; i <= 6; ++i)
            QTest::mouseMove(w.window, grip - QPoint(0, 10 * i));
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, grip - QPoint(0, 60));
        QTRY_VERIFY(std::abs(board->height() - high - 60) <= 2);
        w.key(Qt::Key_Down, Qt::ControlModifier);
        QTRY_VERIFY(std::abs(board->height() - high - 36) <= 2);
        QCOMPARE(w.window->findChild<QObject *>("windowMemory")->property("boardHeight").toInt(), qRound(board->height()));
        QVERIFY(w.clean());
    }

    // Eight small curves say little: the status line names the one pointed at, or
    // the selected key's own.
    void theEaseHasAName() {
        Flow w;
        QVERIFY(w.load());
        w.backend.add("cube", {0, 0.5f, 0});
        w.key(Qt::Key_I);
        QCOMPARE(w.text("statusQuiet"), QString());
        const int frame = w.backend.currentFrame();
        w.window->setProperty("keySelection", QVariantList{frame});
        w.backend.setKeyEase({frame}, "linear");
        QTRY_COMPARE_WITH_TIMEOUT(w.text("statusQuiet"), QString("Between keys: Linear"), 2000);
        // A platform without a screen has no hovering unless asked for.
        w.item("timelineEase-bounce")->setProperty("hoverEnabled", true);
        QTest::mouseMove(w.window, w.center(w.item("timelineEase-bounce")));
        QTRY_COMPARE(w.text("statusQuiet"), QString("Between keys: Bounce"));
        QTest::mouseMove(w.window, w.center(w.viewport()));
        QTRY_COMPARE(w.text("statusQuiet"), QString("Between keys: Linear"));
        QVERIFY(w.clean());
    }

    // The curve between two keys, pulled by its handles in the window: the scene
    // follows, letting go is one step, and Escape puts it back and stays there.
    void theCurveIsPulledAbout() {
        Flow w;
        QVERIFY(w.load());
        CurveScene scene(w);
        const float before = scene.shown();
        QCOMPARE(before, 5.0f);
        // Without keys selected there is nothing to shape.
        w.window->setProperty("keySelection", QVariantList());
        w.click(w.item("timelineEase-own"));
        QVERIFY(!scene.editor()->property("active").toBool());

        QVERIFY(scene.open());
        QVERIFY(w.item("curveHandle1")->hasActiveFocus());
        QVERIFY(!w.idle());
        // From the ready one it was, which a curve is the same as.
        QCOMPARE(w.text("curveName"), QString("Smooth"));
        const QPoint from = w.center(w.item("curveHandle1"));
        const double unit = w.item("curvePlot")->property("unit").toDouble();
        const auto to = [&](double right, double up) { return from + QPoint(qRound(right * unit), qRound(-up * unit)); };
        QTest::mousePress(w.window, Qt::LeftButton, {}, from);
        QTest::mouseMove(w.window, to(0.2, 0));
        QTest::mouseMove(w.window, to(0.4, 0));
        QVERIFY2(scene.shown() < before - 0.5f, qPrintable(QString::number(scene.shown())));
        QCOMPARE(w.backend.keyEase({1}), QString("smooth"));
        // Past the side it stays at it, and it may go under the square.
        QTest::mouseMove(w.window, to(2, -0.25));
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, to(2, -0.25));
        const QJsonArray made = QJsonDocument::fromJson(w.backend.keyEase({1}).toUtf8()).array();
        QCOMPARE(made.size(), 4);
        QCOMPARE(made[0].toDouble(), 1.0);
        QVERIFY2(std::abs(made[1].toDouble() + 0.25) < 0.02, qPrintable(w.backend.keyEase({1})));
        QCOMPARE(made[3].toDouble(), 1.0);
        QVERIFY(w.item("timelineEase-own")->property("on").toBool());
        QVERIFY(scene.lastStepWas({1}, "smooth"));

        // Taken back in the middle, and the rest of that pull changes nothing.
        const QString kept = w.backend.keyEase({1});
        const float there = scene.shown();
        const QPoint second = w.center(w.item("curveHandle2"));
        QTest::mousePress(w.window, Qt::LeftButton, {}, second);
        QTest::mouseMove(w.window, second + QPoint(-20, 60));
        QVERIFY(scene.shown() != there);
        w.key(Qt::Key_Escape);
        QCOMPARE(scene.shown(), there);
        QTest::mouseMove(w.window, second + QPoint(-40, 80));
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, second + QPoint(-40, 80));
        QCOMPARE(scene.shown(), there);
        QCOMPARE(w.backend.keyEase({1}), kept);
        QVERIFY(scene.lastStepWas({1}, "smooth"));
        QVERIFY(scene.editor()->property("active").toBool());
        // With nothing pulled it closes.
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(!scene.editor()->property("visible").toBool());
        QVERIFY(w.viewport()->hasActiveFocus());
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QCOMPARE(w.backend.keyEase({1}), QString("smooth"));
        QCOMPARE(scene.shown(), before);
        QVERIFY(w.clean());
    }

    // A key on a curve dragged along the timeline: the button shows its curve as
    // it is pressed, the ruler stays where it is under the pointer, and the key
    // lands where it is let go with the curve it had.
    void aKeyOnACurveIsDraggedInTheTimeline() {
        Flow w;
        QVERIFY(w.load());
        CurveScene scene(w);
        w.window->resize(w.window->minimumSize());
        const QString own = "[0.7, 0, 0.1, 1]";
        QVERIFY(w.backend.setKeyEase({13}, own));
        w.window->setProperty("keySelection", QVariantList());
        QTest::qWait(100);
        auto *timeline = w.item("timeline");
        auto *button = w.item("timelineEase-own");
        QVERIFY(button->isVisible() && !button->isEnabled() && !button->property("on").toBool());
        const auto spot = [&](int frame) {
            QVariant x;
            QMetaObject::invokeMethod(timeline, "xOf", Q_RETURN_ARG(QVariant, x), Q_ARG(QVariant, frame));
            return timeline->mapToScene({x.toDouble(), 50}).toPoint();
        };
        const QPoint from = spot(13), to = spot(60);
        QTest::mousePress(w.window, Qt::LeftButton, {}, from);
        QTest::qWait(100);
        QVERIFY(button->property("on").toBool());
        QCOMPARE(button->property("glyph").toString(), own);
        QVERIFY(button->property("tip").toString().contains("0.7, 0, 0.1, 1"));
        QCOMPARE(spot(13), from);
        QTest::mouseMove(w.window, (from + to) / 2);
        QTest::mouseMove(w.window, to);
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, to);
        const QList<int> frames = w.backend.keyFrames();
        QCOMPARE(frames.size(), 3);
        // A pixel is more than a frame in the smallest window.
        QVERIFY2(std::abs(frames.last() - 60) <= 2, qPrintable(QString::number(frames.last())));
        QCOMPARE(w.backend.keyEase({frames.last()}), own);
        QVERIFY(button->property("on").toBool());
        w.backend.undo();
        QCOMPARE(w.backend.keyFrames(), (QList<int>{1, 13, 25}));
        QCOMPARE(w.backend.keyEase({13}), own);
        QVERIFY(w.clean());
    }

    // The same without a pointer, for every key selected, and the ready ones.
    void theCurveIsReachedByTheKeyboard() {
        Flow w;
        QVERIFY(w.load());
        CurveScene scene(w);
        w.backend.setKeyEase({13}, "linear");
        w.window->setProperty("keySelection", QVariantList{1, 13});
        auto *button = w.item("timelineEase-own");
        QTRY_VERIFY(button->isEnabled());
        button->forceActiveFocus(Qt::TabFocusReason);
        w.key(Qt::Key_Return);
        QTRY_VERIFY(scene.editor()->property("opened").toBool());
        QCOMPARE(w.text("curveName"), QString("The keys go on in different ways"));
        QVERIFY(w.item("curveHandle1")->hasActiveFocus());
        w.key(Qt::Key_Right);
        w.key(Qt::Key_Down, Qt::ShiftModifier);
        QCOMPARE(w.backend.keyEase({1, 13}), QString("[0.34, -0.1, 0.67, 1]"));
        QVERIFY(scene.lastStepWas({1, 13}, "[0.34, 0, 0.67, 1]"));
        w.key(Qt::Key_Tab);
        QVERIFY(w.item("curveHandle2")->hasActiveFocus());
        // Held down it is one step, and Escape before it is let go puts it back.
        QTest::keyPress(w.window, Qt::Key_Up);
        QTest::keyPress(w.window, Qt::Key_Up);
        QTest::keyRelease(w.window, Qt::Key_Up);
        QCOMPARE(w.backend.keyEase({1, 13}), QString("[0.34, -0.1, 0.67, 1.02]"));
        QVERIFY(scene.lastStepWas({1, 13}, "[0.34, -0.1, 0.67, 1]"));
        QTest::keyPress(w.window, Qt::Key_Left);
        w.key(Qt::Key_Escape);
        QTest::keyRelease(w.window, Qt::Key_Left);
        QCOMPARE(w.backend.keyEase({1, 13}), QString("[0.34, -0.1, 0.67, 1.02]"));
        QVERIFY(scene.editor()->property("active").toBool());
        // The objects stay chosen: none of these keys were the window's.
        QCOMPARE(w.backend.selectedCount(), 1);
        for (const char *name : {"anticipate", "anticipateOvershoot", "elastic", "bounce", "constant"}) {
            auto *ready = w.item(QString("curveReady-%1").arg(name));
            QVERIFY(ready);
            ready->forceActiveFocus(Qt::TabFocusReason);
            w.key(Qt::Key_Return);
            QCOMPARE(w.backend.keyEase({1, 13}), QString(name));
            QVERIFY(ready->property("on").toBool());
        }
        // What the screen reader is told.
        auto *said = QAccessible::queryAccessibleInterface(w.item("curveHandle1"));
        QVERIFY(said);
        QCOMPARE(said->text(QAccessible::Name), QString("First handle: 0.33 of the time, 0 of the way"));
        // The keys gone, by an agent perhaps, it has nothing to be about.
        w.backend.deleteKeys({1, 13});
        QTRY_VERIFY(!scene.editor()->property("visible").toBool());
        QVERIFY(w.clean());
    }

    // The window goes on beside the curve: frames, the view and other keys, and a
    // pull is seen at whatever frame is shown. It is there while keys are chosen.
    void theCurveStaysOpenBesideTheWindow() {
        Flow w;
        QVERIFY(w.load());
        CurveScene scene(w);
        w.window->resize(1400, 900);
        const int other = w.backend.add("sphere", {-3, 0.5f, 0});
        w.backend.select(scene.cube);
        QVERIFY(scene.open());
        const auto open = [&] {
            QTest::qWait(50);
            return scene.editor()->property("active").toBool();
        };
        auto *timeline = w.item("timeline");
        const auto spot = [&](int frame, int y) {
            QVariant x;
            QMetaObject::invokeMethod(timeline, "xOf", Q_RETURN_ARG(QVariant, x), Q_ARG(QVariant, frame));
            return timeline->mapToScene({x.toDouble(), double(y)}).toPoint();
        };
        // To a frame with the pointer, and on with the arrows, which the view has then.
        QTest::mouseClick(w.window, Qt::LeftButton, {}, spot(4, 14));
        QCOMPARE(w.backend.currentFrame(), 4);
        w.key(Qt::Key_Right);
        QCOMPARE(w.backend.currentFrame(), 5);
        QVERIFY(open());
        const QPoint middle = w.center(w.viewport());
        const QVector3D before = w.orbit()->position();
        QTest::mousePress(w.window, Qt::MiddleButton, {}, middle);
        QTest::mouseMove(w.window, middle + QPoint(30, 0));
        QTest::mouseMove(w.window, middle + QPoint(60, 0));
        QTest::mouseRelease(w.window, Qt::MiddleButton, {}, middle + QPoint(60, 0));
        QVERIFY(w.orbit()->position() != before);
        w.key(Qt::Key_P);
        QVERIFY(w.backend.playing());
        QVERIFY(open());
        w.key(Qt::Key_P);
        w.backend.setCurrentFrame(5);
        const float there = scene.shown();
        const QPoint handle = w.center(w.item("curveHandle1"));
        QTest::mousePress(w.window, Qt::LeftButton, {}, handle);
        QTest::mouseMove(w.window, handle + QPoint(20, 0));
        QTest::mouseMove(w.window, handle + QPoint(40, 0));
        QVERIFY(scene.shown() < there - 0.1f);
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, handle + QPoint(40, 0));
        // Other keys chosen, and dragged along: it is about those now.
        const QString made = w.backend.keyEase({1});
        QTest::mouseClick(w.window, Qt::LeftButton, {}, spot(13, 50));
        QVERIFY(open());
        QCOMPARE(w.text("curveName"), QString("Smooth"));
        QTest::mousePress(w.window, Qt::LeftButton, {}, spot(13, 50));
        QTest::mouseMove(w.window, spot(15, 50));
        QTest::mouseMove(w.window, spot(17, 50));
        QTest::mouseRelease(w.window, Qt::LeftButton, {}, spot(17, 50));
        QCOMPARE(w.backend.keyFrames(), (QList<int>{1, 17, 25}));
        QVERIFY(open());
        // Escape belongs to a move under way in the view first, then to it, and
        // the object stays selected.
        w.viewport()->forceActiveFocus();
        QTest::mouseMove(w.window, middle);
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        w.key(Qt::Key_Escape);
        QCOMPARE(w.mode(), QString());
        QVERIFY(open());
        w.key(Qt::Key_Escape);
        QVERIFY(!open());
        QCOMPARE(w.backend.selectedId(), scene.cube);
        QCOMPARE(w.backend.keyEase({1}), made);
        // Another object chosen in the middle of a pull ends it as it is then,
        // and nothing of it is left open.
        for (bool pointer : {false, true}) {
            QTRY_VERIFY(!scene.editor()->property("visible").toBool());
            w.backend.select(scene.cube);
            w.backend.setKeyEase({1}, "linear");
            QVERIFY(scene.open());
            const QPoint at = w.center(w.item("curveHandle1"));
            if (pointer) {
                QTest::mousePress(w.window, Qt::LeftButton, {}, at);
                QTest::mouseMove(w.window, at + QPoint(10, 0));
                QTest::mouseMove(w.window, at + QPoint(20, 0));
                // The pointer is held, so this is an agent's doing.
                w.backend.select(other);
            } else {
                QTest::keyPress(w.window, Qt::Key_Right);
                QVERIFY(scene.editor()->property("pulling").toBool());
                QTest::mouseClick(w.window, Qt::LeftButton, {}, w.at({-3, 0.5f, 0}));
            }
            QCOMPARE(w.backend.selectedId(), other);
            QVERIFY(!scene.editor()->property("pulling").toBool());
            const auto stored = w.backend.storedObjects();
            if (pointer) {
                QTest::mouseMove(w.window, at + QPoint(40, 0));
                QTest::mouseRelease(w.window, Qt::LeftButton, {}, at + QPoint(40, 0));
            } else {
                QTest::keyRelease(w.window, Qt::Key_Right);
            }
            QVERIFY(!open());
            QVERIFY(w.backend.storedObjects() == stored);
            w.backend.undo();
            w.backend.select(scene.cube);
            QCOMPARE(w.backend.keyEase({1}), QString("linear"));
        }
        // Editing its mesh leaves the timeline, and this with it.
        QTRY_VERIFY(!scene.editor()->property("visible").toBool());
        QVERIFY(scene.open());
        w.backend.setEditing(true);
        QVERIFY(!open());
        QVERIFY(w.clean());
    }

    // Whole inside the window at its smallest and at a large one, over the
    // timeline, also mirrored and as the window is made smaller under it.
    void theCurveFitsTheWindow() {
        for (const char *mode : {"dark", "light"}) {
            Flow w(QByteArray(mode) == "light"
                ? "mode = \"light\"\naccent = \"#1e66f5\"\nbackground = \"#eff1f5\"\nforeground = \"#4c4f69\"\nselection = \"#ccd0da\"\n"
                : "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\nforeground = \"#c0caf5\"\nselection = \"#33467c\"\n");
            QCOMPARE(w.theme.light(), QByteArray(mode) == "light");
            QVERIFY(w.load());
            CurveScene scene(w);
            w.window->resize(1400, 900);
            QVERIFY(scene.open());
            w.backend.setKeyEase({1}, "[0.68, -0.6, 0.32, 1.6]");
            const auto inside = [&] {
                const QRectF whole(QPointF(), QSizeF(w.window->size()));
                auto *content = scene.editor()->property("contentItem").value<QQuickItem *>();
                const QRectF at = content->mapRectToScene(QRectF(0, 0, content->width(), content->height()));
                return whole.contains(at.adjusted(-12, -12, 12, 12)) && at.bottom() < w.item("timeline")->mapToScene({0, 0}).y()
                    && content->width() >= content->implicitWidth();
            };
            for (const QSize &size : {QSize(1400, 900), w.window->minimumSize()}) {
                w.window->resize(size);
                QTRY_VERIFY(inside());
                QTest::qWait(300);
                QVERIFY(picture(w, QString("curve-%1-%2").arg(mode).arg(size.width())));
            }
            QGuiApplication::setLayoutDirection(Qt::RightToLeft);
            QTRY_VERIFY(inside());
            // Time still runs to the right.
            QVERIFY(w.center(w.item("curveHandle1")).x() > w.center(w.item("curveHandle2")).x());
            w.backend.setKeyEase({1}, "easeIn");
            QTRY_VERIFY(w.center(w.item("curveHandle1")).x() < w.center(w.item("curveHandle2")).x());
            QVERIFY(w.clean());
        }
    }

    // Letting the selection fall from the window: asked by key, worked out while
    // the window goes on, and laid in as one step.
    void thingsFallBesideTheWindow() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1400, 900);
        auto *job = w.window->findChild<FallJob *>("fallJob");
        QVERIFY(job);
        const int floor = w.backend.add("cube", {0, -0.5f, 0});
        w.backend.setTransform(floor, {0, -0.5f, 0}, {}, {10, 1, 10});
        w.backend.setLastFrame(40);
        const int ball = w.backend.add("sphere", {0, 3, 0});
        const int lamp = w.backend.add("point", {4, 4, 0});
        QObject *dialog = w.window->findChild<QObject *>("fallDialog");
        const auto open = [&] { return dialog->property("active").toBool(); };
        const auto shut = [&] { return !dialog->property("visible").toBool(); };

        // Nothing selected, nothing to let fall; and Escape goes back.
        w.backend.select(-1);
        w.viewport()->forceActiveFocus();
        w.key(Qt::Key_G, Qt::ShiftModifier);
        QVERIFY(!open());
        w.backend.select(ball);
        w.key(Qt::Key_G, Qt::ShiftModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QCOMPARE(w.text("fallNames"), w.backend.get(ball).value("name").toString());
        QCOMPARE(w.text("fallFrom"), QString("1"));
        QCOMPARE(w.text("fallTo"), QString("40"));
        w.key(Qt::Key_Escape);
        QTRY_VERIFY(shut());
        QCOMPARE(job->state(), QString());

        // Frames that can't be stay in the dialog, which says so.
        w.key(Qt::Key_G, Qt::ShiftModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        w.item("fallTo")->setProperty("text", "1");
        w.key(Qt::Key_Return);
        QVERIFY(open());
        QVERIFY(!w.text("fallProblem").isEmpty());
        w.item("fallTo")->setProperty("text", "40");

        // It goes on while the person plays and changes other things.
        QSemaphore begun, go;
        job->onStep = [&, steps = std::make_shared<int>(0)](double) {
            if (++*steps == 3)
                begun.release(), go.acquire();
        };
        const auto letGo = qScopeGuard([&] { go.release(100); });
        w.key(Qt::Key_Return);
        QTRY_VERIFY(shut());
        QVERIFY(begun.tryAcquire(1, 60000));
        QTRY_VERIFY(w.item("fallCard")->isVisible());
        QVERIFY(w.item("fallStop")->isVisible());
        QTRY_VERIFY(w.idle());
        w.key(Qt::Key_P);
        QVERIFY(w.backend.playing());
        QTRY_VERIFY(w.backend.currentFrame() > 2);
        w.key(Qt::Key_P);
        w.backend.setTransform(lamp, {5, 4, 0}, {}, {1, 1, 1});
        // A second one waits for the first.
        w.key(Qt::Key_G, Qt::ShiftModifier);
        QVERIFY(!open());
        // Held in the middle of a move, it goes in when that is done.
        w.backend.select(lamp);
        QTest::mouseMove(w.window, w.center(w.viewport()));
        w.key(Qt::Key_G);
        QCOMPARE(w.mode(), QString("grab"));
        go.release(100);
        QTRY_COMPARE_WITH_TIMEOUT(job->state(), QString("waiting"), 60000);
        QVERIFY(!keyed(w.backend, ball));
        w.key(Qt::Key_Escape);
        QTRY_COMPARE(job->state(), QString("done"));
        QVERIFY(keyed(w.backend, ball));
        QCOMPARE(position(w.backend, lamp), QVector3D(5, 4, 0));
        QVERIFY(w.text("fallHeading").contains("rest"));
        QVERIFY(!w.item("changeCard")->isVisible());
        w.click(w.item("fallDismiss"));
        QTRY_VERIFY(!w.item("fallCard")->isVisible());
        w.key(Qt::Key_Z, Qt::ControlModifier);
        QVERIFY(!keyed(w.backend, ball));
        QCOMPARE(position(w.backend, lamp), QVector3D(5, 4, 0));

        // Stopped with the button, the scene is as it was.
        job->onStep = [](double) { QThread::msleep(50); };
        w.backend.select(ball);
        const auto before = w.backend.storedObjects();
        w.key(Qt::Key_G, Qt::ShiftModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        w.key(Qt::Key_Return);
        QTRY_VERIFY(shut());
        QTRY_VERIFY(w.item("fallStop")->isVisible());
        w.click(w.item("fallStop"));
        QCOMPARE(job->state(), QString());
        QTest::qWait(300);
        QCOMPARE(w.backend.storedObjects(), before);
        QVERIFY(w.clean());
    }

    // The points selected while editing hold the cloth, and what can't be is said
    // in the window's language.
    void aClothFromTheWindow() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1400, 900);
        auto *job = w.window->findChild<FallJob *>("fallJob");
        QObject *dialog = w.window->findChild<QObject *>("fallDialog");
        w.backend.setLastFrame(6);
        const int cloth = w.backend.add("plane", {0, 3, 0});
        w.backend.setEditing(true);
        w.backend.selectAllElements();
        w.viewport()->forceActiveFocus();
        w.key(Qt::Key_G, Qt::ShiftModifier);
        QTRY_VERIFY(dialog->property("opened").toBool());
        QVERIFY(dialog->property("cloth").toBool());
        QCOMPARE(w.item("fallPins")->property("currentIndex").toInt(), 3);
        w.item("fallMoves")->setProperty("kept", 1);
        w.item("fallDetail")->setProperty("kept", 0);
        w.item("fallWind")->setProperty("kept", 2);
        w.key(Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(job->state(), QString("done"), 60000);
        QVERIFY(!w.backend.editing());
        QCOMPARE(job->result().value("cloth").toList().value(0).toMap().value("pinned").toInt(), 4);
        QVERIFY(!w.backend.storedObjects()[w.backend.rowOf(cloth)].mesh.shapes.isEmpty());

        QVERIFY(write(w.path("language"), "da\n"));
        QTRY_COMPARE(w.translator.language(), QString("da"));
        const int lamp = w.backend.add("point", {0, 5, 0});
        QVERIFY(job->begin({{"kind", "simulate"}, {"ids", QVariantList{lamp}}, {"made", "wood"}}));
        QTRY_COMPARE(job->state(), QString("failed"));
        QVERIFY2(w.text("fallTrouble").contains("intet net"), qPrintable(w.text("fallTrouble")));
        // What was chosen in the lists is chosen in the other language too.
        auto *asked = dialog->property("contentItem").value<QQuickItem *>();
        QCOMPARE(item(asked, "fallWind")->property("currentText").toString(), QString("frisk"));
        QCOMPARE(item(asked, "fallMoves")->property("currentIndex").toInt(), 1);
        QVERIFY(w.clean());
    }

    void theFallingFitsTheWindow() {
        for (const QByteArray mode : {"dark", "light", "da"}) {
            Flow w(mode == "light" ? "mode = \"light\"\naccent = \"#1e66f5\"\nbackground = \"#eff1f5\"\nforeground = \"#4c4f69\"\nselection = \"#ccd0da\"\n"
                                   : "mode = \"dark\"\naccent = \"#7aa2f7\"\nbackground = \"#1a1b26\"\nforeground = \"#c0caf5\"\nselection = \"#33467c\"\n");
            QVERIFY(w.load());
            if (mode == "da") {
                QVERIFY(write(w.path("language"), "da\n"));
                QTRY_COMPARE(w.translator.language(), QString("da"));
            }
            auto *job = w.window->findChild<FallJob *>("fallJob");
            QObject *dialog = w.window->findChild<QObject *>("fallDialog");
            const int floor = w.backend.add("cube", {0, -0.5f, 0});
            w.backend.setTransform(floor, {0, -0.5f, 0}, {}, {4, 1, 4});
            QVariantList balls;
            for (int i = 0; i < 4; ++i)
                balls << w.backend.add("sphere", {float(i) * 1.5f, 3, 0});
            const auto inside = [&](QQuickItem *of) {
                const QRectF at = of->mapRectToScene(QRectF(0, 0, of->width(), of->height()));
                return QRectF(QPointF(), QSizeF(w.window->size())).contains(at);
            };
            for (const QSize &size : {QSize(1400, 900), w.window->minimumSize()}) {
                w.window->resize(size);
                for (const bool cloth : {false, true}) {
                    QMetaObject::invokeMethod(dialog, "openFor", Q_ARG(QVariant, cloth));
                    w.item("fallMoves")->setProperty("kept", 1);
                    // At its longest, with a list and something wrong.
                    w.item("fallOnly")->setProperty("checked", true);
                    w.item("fallTo")->setProperty("text", "0");
                    QMetaObject::invokeMethod(dialog, "apply");
                    QTest::qWait(400);
                    auto *content = dialog->property("contentItem").value<QQuickItem *>();
                    QVERIFY2(inside(content), qPrintable(QString("%1 high in %2").arg(content->height()).arg(size.height())));
                    QVERIFY(content->width() >= content->implicitWidth() - 0.5);
                    QVERIFY(inside(w.item("fallStart")));
                    auto *form = w.item("fallScroller");
                    QVERIFY(form->height() > 100);
                    // The whole of it, where there is room.
                    QVERIFY(size.height() < 900 || form->height() >= form->property("contentHeight").toDouble() - 0.5);
                    // The things to choose from are named.
                    QVERIFY(w.item("fallOther0")->property("contentItem").value<QQuickItem *>()->height() > 14);
                    QVERIFY(picture(w, QString("fall-%1-%2-%3").arg(mode).arg(size.width()).arg(cloth ? "cloth" : "solid")));
                    QMetaObject::invokeMethod(dialog, "close");
                    QTRY_VERIFY(!dialog->property("visible").toBool());
                }
                job->dismiss();
                job->onStep = [](double share) { QThread::msleep(share > 0.4 && share < 0.5 ? 200 : 0); };
                QVERIFY(job->begin({{"kind", "simulate"}, {"ids", balls}, {"made", "rubber"}, {"from", 1}, {"to", 30}}));
                QTRY_VERIFY_WITH_TIMEOUT(job->progress() > 0.4, 60000);
                QTest::qWait(100);
                QVERIFY(inside(w.item("fallCard")));
                QVERIFY(picture(w, QString("fall-%1-%2-working").arg(mode).arg(size.width())));
                QTRY_COMPARE_WITH_TIMEOUT(job->state(), QString("done"), 60000);
                QTest::qWait(100);
                QVERIFY(inside(w.item("fallCard")));
                QVERIFY(picture(w, QString("fall-%1-%2-done").arg(mode).arg(size.width())));
                w.backend.undo();
            }
            QVERIFY(w.clean());
        }
    }

    // Each vertex's square is told how near its nearest neighbour is, so that it
    // is drawn smaller where they are dense.
    void editPointsKnowTheirRoom() {
        Backend backend;
        backend.add("cube");
        const int cube = backend.selectedId();
        EditOverlayGeometry wire;
        wire.setPart("wire");
        wire.setScene(&backend);
        const auto rooms = [&] {
            QSet<int> found;
            const QByteArray data = wire.vertexData();
            const auto *at = reinterpret_cast<const float *>(data.constData());
            for (qsizetype i = 0; i + 8 <= data.size() / qsizetype(sizeof(float)); i += 8)
                if (at[i + 6] >= 2)
                    found << qRound(at[i + 7] * 1000);
            return found;
        };
        backend.setEditing(true);
        QCOMPARE(rooms(), QSet<int>{1000});
        backend.selectAllElements();
        backend.subdivideElements();
        QCOMPARE(backend.get(cube).value("name").toString(), QString("Cube"));
        QCOMPARE(rooms(), QSet<int>{500});
    }

    void theWindowRemembers() {
        QTemporaryDir dir;
        const QString file = dir.filePath("state/window.json");
        WindowMemory::keepIn(file);
        {
            WindowMemory memory;
            QVERIFY(memory.toolbar());
            QCOMPARE(memory.boardHeight(), 0);
            memory.setToolbar(false);
            memory.setBoardHeight(320);
        }
        WindowMemory again;
        QVERIFY(!again.toolbar());
        QCOMPARE(again.boardHeight(), 320);
        QVERIFY(write(file, "{ not json"));
        WindowMemory broken;
        QVERIFY(broken.toolbar());
        WindowMemory::keepIn({});
    }

    // An empty scene has nothing to act on: every key is harmless there.
    void keysInAnEmptySceneAreHarmless() {
        Flow w;
        QVERIFY(w.load());
        for (const Qt::Key key : {Qt::Key_G, Qt::Key_R, Qt::Key_S, Qt::Key_X, Qt::Key_Delete, Qt::Key_Tab, Qt::Key_A, Qt::Key_H, Qt::Key_M, Qt::Key_K, Qt::Key_N,
                                  Qt::Key_V, Qt::Key_B, Qt::Key_I, Qt::Key_P, Qt::Key_P, Qt::Key_Up, Qt::Key_Down, Qt::Key_F2, Qt::Key_Home, Qt::Key_Period, Qt::Key_0,
                                  Qt::Key_1, Qt::Key_3, Qt::Key_7, Qt::Key_Escape}) {
            w.key(key);
            QTRY_VERIFY2(w.idle(), QKeySequence(key).toString().toUtf8());
        }
        for (const Qt::Key key : {Qt::Key_P, Qt::Key_Minus, Qt::Key_Z, Qt::Key_0})
            w.key(key, Qt::ControlModifier);
        QCOMPARE(w.backend.count(), 0);
        QVERIFY(!w.backend.dirty());
        QVERIFY(w.clean());
    }

    void everyKeyInTheHelpIsAShortcut() {
        Flow w;
        QVERIFY(w.load());
        QSet<QString> live;
        for (QObject *one : w.window->findChildren<QObject *>()) {
            if (!QByteArrayView(one->metaObject()->className()).startsWith("QQuickShortcut"))
                continue;
            QVariantList all = one->property("sequences").toList();
            all << one->property("sequence");
            for (const QVariant &key : std::as_const(all)) {
                const auto sequences = key.typeId() == QMetaType::Int ? QKeySequence::keyBindings(QKeySequence::StandardKey(key.toInt()))
                                                                      : QList<QKeySequence>{QKeySequence(key.toString())};
                for (const QKeySequence &sequence : sequences)
                    live << sequence.toString();
            }
        }
        int checked = 0;
        for (const QVariant &group : w.window->findChild<QObject *>("help")->property("groups").toList())
            for (const QVariant &line : group.toMap().value("keys").toList()) {
                const QString keys = line.toMap().value("keys").toString();
                static const QRegularExpression between(",? +"), mouse("click|drag|wheel|key", QRegularExpression::CaseInsensitiveOption);
                if (keys.contains(mouse) || keys == "Ctrl" || keys.contains(QChar(0x2013)))
                    continue; // The mouse's, one that is held, and a range.
                for (QString key : keys.split(between, Qt::SkipEmptyParts)) {
                    key.replace("↓", "Down").replace("↑", "Up").replace("←", "Left").replace("→", "Right");
                    QVERIFY2(live.contains(QKeySequence(key).toString()), qPrintable(keys));
                    ++checked;
                }
            }
        QVERIFY(checked > 80);
    }

    // With no motion blur F12 borrows the window's own scene. Closing
    // the window must not have the QML engine delete it.
    void aStillRenderLeavesTheSceneWithTheWindow() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("No GPU renderer here, so nothing is rendered.");
        Flow w;
        QVERIFY(w.load());
        w.backend.add("camera");
        w.backend.setRenderSize(160, 90);
        w.key(Qt::Key_F12);
        QTRY_COMPARE_WITH_TIMEOUT(w.picker.last(), QString("render"), 20000);
        w.picker.dismiss();
        QTRY_VERIFY(w.idle());
        QCOMPARE(QQmlEngine::objectOwnership(&w.backend), QQmlEngine::CppOwnership);
        QVERIFY(w.clean());
    }

    // F12 and the window's animation smear what moves as the command does. F12
    // has the window go on showing the frame meanwhile.
    void theWindowRendersWithMotionBlur() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("No GPU renderer here, so nothing is rendered.");
        QTemporaryDir folder;
        Flow w;
        QVERIFY(w.load());
        QByteArray ops = "[{'op': 'scene', 'first': 11, 'last': 12, 'width': 320, 'height': 180, 'shutter': 0.5},"
                         "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -2], 'scale': [16, 9, 0.1], 'color': '#506080'},"
                         "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'color': '#c03020'},"
                         "{'op': 'key', 'object': 'Ball', 'channel': 'position', 'keys': [{'frame': 10, 'value': [-2, 0, 0], 'ease': 'linear'}, {'frame': 14, 'value': [2, 0, 0]}]},"
                         "{'op': 'add', 'kind': 'camera', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'fov': 40}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        w.backend.setCurrentFrame(12);
        SceneError::Kind problem = SceneError::None;
        const QImage wanted = renderOffscreen(&w.backend, &problem, &error);
        QVERIFY2(!wanted.isNull(), qPrintable(error));
        w.backend.setShutter(0);
        const QImage still = renderOffscreen(&w.backend, &problem, &error);
        w.backend.setShutter(0.5);
        // The mean difference of a channel.
        const auto apart = [&](const QImage &one, const QImage &other) {
            if (one.size() != other.size())
                return 255.0;
            const QImage a = one.convertToFormat(QImage::Format_RGB888), b = other.convertToFormat(QImage::Format_RGB888);
            double sum = 0;
            for (int y = 0; y < a.height(); ++y)
                for (int x = 0; x < 3 * a.width(); ++x)
                    sum += std::abs(int(a.constScanLine(y)[x]) - int(b.constScanLine(y)[x]));
            return sum / (3.0 * a.height() * a.width());
        };
        const double smear = apart(wanted, still);
        QVERIFY2(smear > 0.2, qPrintable(QString::number(smear)));

        QSignalSpy shown(&w.backend, &Backend::momentChanged);
        QVariant started;
        QVERIFY(QMetaObject::invokeMethod(w.item("renderJob"), "start", Q_RETURN_ARG(QVariant, started), Q_ARG(QVariant, true)));
        QVERIFY(started.toBool());
        QTRY_COMPARE_WITH_TIMEOUT(w.picker.last(), QString("render"), 60000);
        QCOMPARE(shown.count(), 0);
        const QString one = folder.filePath("one.png");
        w.picker.choose(one);
        QTRY_VERIFY_WITH_TIMEOUT(!w.item("renderJob")->property("busy").toBool() && QFileInfo::exists(one), 20000);
        QTRY_VERIFY(!QImage(one).isNull());
        QVERIFY2(apart(QImage(one), wanted) < smear / 5, qPrintable(QString::number(apart(QImage(one), wanted))));

        auto *run = qvariant_cast<AnimationRender *>(w.item("renderAnimation")->property("render"));
        QVERIFY(run);
        run->setGpu(true);
        QVERIFY2(run->startSequence(folder.filePath("all.png")), qPrintable(run->error()));
        QTRY_VERIFY_WITH_TIMEOUT(!run->running(), 60000);
        const QImage second(folder.filePath("all-0012.png"));
        QVERIFY2(apart(second, wanted) < smear / 5, qPrintable(QString::number(apart(second, wanted)) + run->error()));
        // Nobody else who looks at the scene saw a moment between its frames.
        QCOMPARE(shown.count(), 0);
        QVERIFY(!w.backend.inMoment());
        QVERIFY(w.clean());
    }

    // A render is the same however many came before it in the window. Each has a
    // view of its own, and Quick 3D could take a new one's effects for those of
    // one that had gone: every fourth or so was far too bright (see glow.frag).
    void rendersAfterOneAnotherAreTheSame() {
        QTemporaryDir folder;
        Flow w;
        QVERIFY(w.load());
        QByteArray ops = "[{'op': 'scene', 'first': 11, 'last': 12, 'width': 320, 'height': 180},"
                         "{'op': 'add', 'kind': 'cube', 'name': 'Wall', 'position': [0, 0, -2], 'scale': [16, 9, 0.1], 'color': '#506080'},"
                         "{'op': 'add', 'kind': 'sphere', 'name': 'Ball', 'color': '#c03020'},"
                         "{'op': 'add', 'kind': 'camera', 'position': [0, 0, 6], 'rotation': [0, 0, 0], 'fov': 40}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY(applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt));
        auto *run = qvariant_cast<AnimationRender *>(w.item("renderAnimation")->property("render"));
        run->setGpu(true);
        const auto apart = [&](const QImage &one, const QImage &other) {
            if (one.size() != other.size())
                return 255.0;
            const QImage a = one.convertToFormat(QImage::Format_RGB888), b = other.convertToFormat(QImage::Format_RGB888);
            double sum = 0;
            for (int y = 0; y < a.height(); ++y)
                for (int x = 0; x < 3 * a.width(); ++x)
                    sum += std::abs(int(a.constScanLine(y)[x]) - int(b.constScanLine(y)[x]));
            return sum / (3.0 * a.height() * a.width());
        };
        for (const double shutter : {0.0, 0.5}) {
            w.backend.setShutter(shutter);
            QImage first;
            for (int i = 0; i < 12; ++i) {
                QVERIFY2(run->startFrames(folder.filePath("all.png"), {12}), qPrintable(run->error()));
                QTRY_VERIFY_WITH_TIMEOUT(!run->running(), 60000);
                const QImage got(folder.filePath("all-0012.png"));
                QVERIFY(!got.isNull());
                if (i == 0)
                    first = got;
                QVERIFY2(apart(got, first) < 1, qPrintable(QStringLiteral("render %1, shutter %2: %3").arg(i).arg(shutter).arg(apart(got, first))));
            }
        }
    }

    // The material preview through the camera is what a render will be. The floor
    // fills the picture, so neither the grid nor the background is in it. A render
    // darkens creases, and the floor a little, which the view does without.
    void theViewportDrawsWhatARenderDraws_data() {
        QTest::addColumn<QByteArray>("lens");
        QTest::newRow("perspective") << QByteArray("'fov': 50");
        QTest::newRow("parallel") << QByteArray("'height': 5");
    }
    void theViewportDrawsWhatARenderDraws() {
        QFETCH(QByteArray, lens);
        if (!s_draws)
            SKIP_WITHOUT_GPU("No GPU renderer here, so the viewport isn't drawn.");
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1240, 700);
        QByteArray ops = "[{'op': 'add', 'kind': 'plane', 'name': 'Floor', 'scale': [60, 1, 60], 'color': '#6f7f6a'},"
                         "{'op': 'add', 'kind': 'cube', 'position': [-1.4, 0.5, 0], 'color': '#c04030'},"
                         "{'op': 'add', 'kind': 'sphere', 'position': [0.4, 0.5, 0.4], 'color': '#3060c0', 'roughness': 0.3},"
                         "{'op': 'add', 'kind': 'cylinder', 'position': [2, 0.5, -0.6], 'color': '#d0b040', 'metallic': 0.8},"
                         "{'op': 'add', 'kind': 'sun', 'position': [4, 6, 3], 'rotation': [-55, 35, 0], 'strength': 2},"
                         "{'op': 'add', 'kind': 'camera', 'position': [0, 6, 6], 'lookAt': [0, 0, 0], " + lens + "},"
                         "{'op': 'scene', 'width': 960, 'height': 540}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        w.backend.select(-1);
        w.key(Qt::Key_0);
        QVERIFY(w.orbit()->lookingThrough());

        SceneError::Kind problem = SceneError::None;
        const QImage render = renderOffscreen(&w.backend, &problem, &error);
        QVERIFY2(!render.isNull(), qPrintable(error));
        const QRect frame = w.orbit()->property("frameRect").toRect();
        // The mean difference of a channel, 0 to 255, over cells large enough that
        // an edge a pixel off doesn't count, inside the frame's own line and words.
        const auto apart = [&](const QString &mode) -> double {
            w.viewport()->setProperty("viewMode", mode);
            QTest::qWait(400);
            // The viewport by itself, into a picture of its own: with Mesa's software
            // driver a window without a screen comes out blank.
            const auto grab = w.viewport()->grabToImage();
            if (!grab || !QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000))
                return 255.0;
            const QImage view = grab->image().copy(frame);
            const QSize cells(48, 27);
            const QImage a = view.scaled(cells, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
            const QImage b = render.scaled(cells, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_RGB32);
            double sum = 0;
            int count = 0;
            for (int y = 3; y < cells.height() - 1; ++y)
                for (int x = 1; x < cells.width() - 1; ++x, ++count) {
                    const QColor one = a.pixelColor(x, y), other = b.pixelColor(x, y);
                    sum += (std::abs(one.red() - other.red()) + std::abs(one.green() - other.green()) + std::abs(one.blue() - other.blue())) / 3.0;
                }
            if (!s_out.isEmpty()) {
                view.save(s_out + "/" + QTest::currentDataTag() + "-view-" + mode + ".png");
                render.save(s_out + "/" + QTest::currentDataTag() + "-render.png");
            }
            return sum / count;
        };
        const double material = apart("material"), solid = apart("solid");
        QVERIFY2(material < 10, qPrintable(QString::number(material)));
        QVERIFY2(solid > 3 * material, qPrintable(QString::number(solid)));
        // Edit mode's corners and edges are drawn over the ball, and what is
        // chosen of them in another colour; with the floor away, the grid.
        const auto grabbed = [&](const QString &what) {
            QTest::qWait(400);
            const auto grab = w.viewport()->grabToImage();
            if (!grab || !QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000))
                return QImage();
            if (!s_out.isEmpty())
                grab->image().save(s_out + "/" + QTest::currentDataTag() + "-" + what + ".png");
            return grab->image().convertToFormat(QImage::Format_RGB32);
        };
        const auto changed = [](const QImage &a, const QImage &b) {
            int count = 0;
            for (int y = 0; y < std::min(a.height(), b.height()); ++y)
                for (int x = 0; x < std::min(a.width(), b.width()); ++x)
                    count += std::abs(qRed(a.pixel(x, y)) - qRed(b.pixel(x, y))) > 60;
            return count;
        };
        const QImage plain = grabbed("plain");
        w.backend.select(w.backend.storedObjects()[2].id);
        grabbed("handles");
        w.backend.setEditing(true);
        const int corners = changed(plain, grabbed("corners"));
        QVERIFY2(corners > 1000, qPrintable(QString::number(corners)));
        w.backend.setEditing(false);
        w.backend.setVisible(w.backend.storedObjects()[0].id, false);
        w.backend.select(-1);
        QByteArray bone = "[{'op': 'skeleton', 'bones': [{'name': 'Bone', 'head': [-1.4, 0.2, 0], 'tail': [-1.4, 0.8, 0]}]}]";
        QVERIFY2(applyOps(w.backend, QJsonDocument::fromJson(bone.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        w.backend.select(-1);
        // The red line runs to the left border of the view.
        const QImage grid = grabbed("grid");
        int line = 0;
        for (int y = 0; y < grid.height(); ++y)
            for (int x = 0; x < 40; ++x)
                line += qRed(grid.pixel(x, y)) > 40 && qRed(grid.pixel(x, y)) > 1.5 * qGreen(grid.pixel(x, y));
        QVERIFY2(line > 20, qPrintable(QString::number(line)));
        QVERIFY(w.clean());
    }

    // Hair is seen where it grows, in the views that show the surfaces, and
    // the window keeps up with it as it is turned, dragged and played.
    void hairIsSeenAndKeepsUp() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("No GPU renderer here, so the viewport isn't drawn.");
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1240, 1000);
        // Fewer where the processor draws, as on GitHub: see particlesAreSeenAndKeepUp.
        const QByteArray strands = qEnvironmentVariableIsSet("OMABLEND_TEST_GPU") ? "2000" : "20000";
        QByteArray ops = "[{'op': 'add', 'kind': 'cylinder', 'name': 'Limb', 'scale': [0.4, 2, 0.4], 'position': [0, 1, 0], 'color': '#0000ff'}, {'op': 'remesh', 'object': 'Limb', 'size': 0.05},"
                         "{'op': 'skeleton', 'bones': [{'name': 'Upper', 'head': [0, 0, 0], 'tail': [0, 1, 0]}, {'name': 'Lower', 'parent': 'Upper', 'tail': [0, 2, 0]}]},"
                         "{'op': 'skin', 'object': 'Limb', 'root': 'Upper'},"
                         "{'op': 'hair', 'object': 'Limb', 'strands': " + strands + ", 'length': 0.12, 'comb': [0, 1, 0], 'thickness': 0.02, 'color': '#ff0000', 'roughness': 1},"
                         "{'op': 'pose', 'frame': 1, 'bones': {'Lower': [0, 0, 0]}}, {'op': 'pose', 'frame': 120, 'bones': {'Lower': [0, 0, 85]}}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        w.backend.select(-1);
        w.key(Qt::Key_Home);
        const auto look = [&](const QString &mode) {
            w.viewport()->setProperty("viewMode", mode);
            QTest::qWait(400);
            const auto grab = w.viewport()->grabToImage();
            if (!grab || !QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000))
                return QImage();
            if (!s_out.isEmpty())
                grab->image().save(s_out + "/hair-" + mode + ".png");
            return grab->image();
        };
        // The limb is blue and its hair red, so what is red is hair.
        const auto red = [](const QImage &image) {
            int count = 0;
            for (int y = 0; y < image.height(); y += 2)
                for (int x = 0; x < image.width(); x += 2) {
                    const QColor c = image.pixelColor(x, y);
                    count += c.red() > 60 && c.red() > 2 * c.blue() && c.red() > 2 * c.green();
                }
            return count;
        };
        const int solid = red(look("solid")), material = red(look("material")), wires = red(look("wireframe"));
        QVERIFY2(solid > 500 && material > 500, qPrintable(QString("%1, %2").arg(solid).arg(material)));
        QVERIFY2(wires < solid / 10, qPrintable(QString::number(wires)));

        w.viewport()->setProperty("viewMode", "solid");
        const auto time = [&](const char *what, const std::function<void(int)> &go) {
            w.window->grabWindow();
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < 20; ++i) {
                go(i);
                QCoreApplication::processEvents();
                w.window->grabWindow();
            }
            qInfo() << what << timer.elapsed() / 20.0 << "ms a picture";
            return timer.elapsed() / 20 < 1000;
        };
        QVERIFY(time("standing still", [](int) {}));
        QVERIFY(time("turned", [&](int i) { w.orbit()->setYaw(30 + i); }));
        QVERIFY(time("bending", [&](int i) { w.backend.setCurrentFrame(20 + i); }));
        w.backend.select(w.backend.storedObjects()[0].id);
        QCOMPARE(w.backend.selected().value("hairs").toList().size(), 1);
        // Its number of strands is typed in the panel.
        QTRY_VERIFY(w.item("hair0_strands"));
        QQuickItem *field = w.item("hair0_strands");
        field->forceActiveFocus(Qt::TabFocusReason);
        if (!s_out.isEmpty()) {
            QTest::qWait(300);
            const auto grab = w.item("hairSection")->grabToImage();
            QVERIFY(grab && QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000));
            grab->image().save(s_out + "/hair-panel.png");
        }
        field->setProperty("text", "12000");
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.storedObjects()[0].hairs[0].strands, 12000);
        w.backend.removeHair(w.backend.storedObjects()[0].id, 0);
        QVERIFY(time("bending without hair", [&](int i) { w.backend.setCurrentFrame(60 + i); }));
        QVERIFY2(red(look("solid")) == 0, "Hair that was taken off is still drawn.");
        QVERIFY(w.clean());
    }
    // Every colour a hair has is set in the panel, each change one undo step,
    // and on the active object only, as its number of strands is.
    void hairColorsAreSetInThePanel() {
        Flow w;
        QVERIFY(w.load());
        QByteArray ops = "[{'op': 'add', 'kind': 'sphere', 'name': 'A'}, {'op': 'add', 'kind': 'sphere', 'name': 'B', 'position': [3, 0, 0]},"
                         "{'op': 'hair', 'objects': ['A', 'B'], 'strands': 300, 'color': '#112233'}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        const auto hair = [&](int which) { return w.backend.storedObjects()[which].hairs[0]; };
        const Hair before = hair(0);
        w.backend.selectAll();
        QCOMPARE(w.backend.selectedCount(), 2);
        const int active = w.backend.storedObjects()[0].id == w.backend.selectedId() ? 0 : 1;
        const auto type = [&](const char *name, const char *text) {
            QQuickItem *field = w.item(name);
            if (!field || !field->isVisible())
                return false;
            field->forceActiveFocus(Qt::TabFocusReason);
            field->setProperty("text", text);
            w.key(Qt::Key_Return);
            return true;
        };
        QTRY_VERIFY(w.item("hair0_color"));
        QCOMPARE(w.item("hair0_color")->property("text").toString(), "#112233");
        // The tip is drawn as the root until it has a colour of its own.
        QCOMPARE(w.item("hair0_tipColor")->property("text").toString(), "");
        QCOMPARE(w.item("hair0_tipColorSwatch")->property("color").value<QColor>(), QColor("#112233"));
        QVERIFY(!w.item("hair0_otherShare")->isVisible());

        QVERIFY(type("hair0_color", "#a03010"));
        QCOMPARE(hair(active).color, QColor("#a03010"));
        QCOMPARE(hair(1 - active).color, before.color);
        QVERIFY(type("hair0_tipColor", "fc8"));
        QCOMPARE(hair(active).tipColor, QColor("#ffcc88"));
        QVERIFY(type("hair0_shades", "9"));
        QCOMPARE(hair(active).shades, 3.0f);
        QVERIFY(type("hair0_otherColor", "#eeeeee"));
        QCOMPARE(hair(active).otherColor, QColor("#eeeeee"));
        QTRY_VERIFY(w.item("hair0_otherShare")->isVisible());
        QVERIFY(type("hair0_otherShare", QLocale().toString(0.5, 'f', 2).toUtf8().constData()));
        QCOMPARE(hair(active).otherShare, 0.5f);
        QVERIFY(type("hair0_otherTip", "#00ff00"));
        QCOMPARE(hair(active).otherTip, QColor("#00ff00"));
        if (!s_out.isEmpty() && s_draws) {
            QTest::qWait(300);
            const auto grab = w.item("hairSection")->grabToImage();
            QVERIFY(grab && QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000));
            grab->image().save(s_out + "/hair-colors.png");
        }

        // What is no colour changes nothing, and nothing takes one away, but
        // for the root's.
        const Hair full = hair(active);
        QVERIFY(type("hair0_color", "reddish"));
        QVERIFY(type("hair0_color", ""));
        QCOMPARE(hair(active), full);
        QCOMPARE(w.item("hair0_color")->property("text").toString(), "#a03010");
        QVERIFY(type("hair0_otherColor", ""));
        QVERIFY(!hair(active).otherColor.isValid());
        QTRY_VERIFY(!w.item("hair0_otherShare")->isVisible());
        QVERIFY(type("hair0_tipColor", " "));
        QVERIFY(!hair(active).tipColor.isValid());
        // Two took a colour away and six set one.
        w.backend.undo();
        QCOMPARE(hair(active).tipColor, QColor("#ffcc88"));
        for (int i = 0; i < 7; ++i)
            w.backend.undo();
        QCOMPARE(hair(active), before);
        QCOMPARE(hair(1 - active), before);
        QVERIFY(w.clean());
    }

    // How fast the wind is that hair stands in, which way it goes and its gusts,
    // each change one undo step; the last two only where there is any.
    void hairWindIsSetInThePanel() {
        Flow w;
        QVERIFY(w.load());
        QByteArray ops = "[{'op': 'add', 'kind': 'sphere', 'name': 'A'}, {'op': 'hair', 'object': 'A', 'strands': 300}]";
        QJsonArray results;
        QString error;
        int failedAt = -1;
        QVERIFY2(applyOps(w.backend, QJsonDocument::fromJson(ops.replace('\'', '"')).array(), &results, &error, &failedAt), qPrintable(error));
        w.backend.select(w.backend.storedObjects()[0].id);
        const auto hair = [&] { return w.backend.storedObjects()[0].hairs[0]; };
        const Hair still = hair();
        const auto type = [&](const char *name, const QString &text) {
            QQuickItem *field = w.item(name);
            if (!field || !field->isVisible())
                return false;
            field->forceActiveFocus(Qt::TabFocusReason);
            field->setProperty("text", text);
            w.key(Qt::Key_Return);
            return true;
        };
        const auto blows = [&](float x, float y, float z) { return (hair().wind - QVector3D(x, y, z)).length() < 1e-4f; };
        QTRY_VERIFY(w.item("hair0_wind"));
        QVERIFY(!w.item("hair0_windWay")->isVisible() && !w.item("hair0_gust")->isVisible());

        QVERIFY(type("hair0_wind", "4"));
        QVERIFY(blows(4, 0, 0));
        QTRY_VERIFY(w.item("hair0_windWay")->isVisible());
        QVERIFY(type("hair0_windWay", "90"));
        QVERIFY(blows(0, 0, 4));
        QVERIFY(type("hair0_windWay", "-90"));
        QVERIFY(blows(0, 0, -4));
        QTRY_COMPARE(w.item("hair0_windWay")->property("text").toString(), "270");
        QVERIFY(type("hair0_wind", "2"));
        QVERIFY(blows(0, 0, -2));
        QVERIFY(type("hair0_gust", "7"));
        QCOMPARE(hair().gust, 1.0f);
        if (!s_out.isEmpty() && s_draws) {
            QTest::qWait(300);
            const auto grab = w.item("hairSection")->grabToImage();
            QVERIFY(grab && QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000));
            grab->image().save(s_out + "/hair-wind.png");
        }
        for (int i = 0; i < 5; ++i)
            w.backend.undo();
        QCOMPARE(hair(), still);

        // What an agent had blow upwards too goes on doing so, and as fast as
        // can be is still a wind the file takes.
        const int id = w.backend.storedObjects()[0].id;
        QVERIFY(applyOps(w.backend, QJsonDocument::fromJson(R"([{"op": "hair", "object": "A", "wind": [3, 4, 0]}])").array(), &results, &error, &failedAt));
        w.backend.setHairNumber(id, 0, "windWay", 90);
        QVERIFY(blows(0, 4, 3));
        w.backend.setHairNumber(id, 0, "windWay", 37);
        w.backend.setHairNumber(id, 0, "wind", 1e9);
        QVERIFY(hair().wind.length() > 99.9f);
        Hair read;
        QString why;
        QVERIFY2(hairFromJson(hairToJson(hair()), &read, &why), qPrintable(why));
        w.backend.setHairNumber(id, 0, "wind", 0);
        QVERIFY(hair().wind.isNull());
        // There is no way to turn where no wind goes.
        w.backend.setHairNumber(id, 0, "windWay", 45);
        QVERIFY(hair().wind.isNull());
        QVERIFY(w.clean());
    }

    // What an object gives off is seen in the views that show the surfaces, and
    // a hundred thousand of them are drawn at a rate that can be played.
    void particlesAreSeenAndKeepUp() {
        if (!s_draws)
            SKIP_WITHOUT_GPU("No GPU renderer here, so the viewport isn't drawn.");
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1240, 1000);
        QByteArray ops = "[{'op': 'add', 'kind': 'cube', 'name': 'Floor', 'scale': [6, 0.2, 6], 'position': [0, -0.1, 0], 'color': '#0000ff'}, {'op': 'add', 'kind': 'plane', 'name': 'Cloud', 'position': [0, 2, 0], 'scale': [3, 1, 3], 'color': '#0000ff'},"
                         "{'op': 'particles', 'object': 'Cloud', 'name': 'Drops', 'rate': 500, 'from': -60, 'life': 2, 'size': 0.06, 'color': '#ff0000', 'roughness': 1, 'direction': [0, -1, 0], 'over': ['Floor']}]";
        const auto apply = [&](QByteArray text) {
            QJsonArray results;
            QString error;
            int failedAt = -1;
            const bool ok = applyOps(w.backend, QJsonDocument::fromJson(text.replace('\'', '"')).array(), &results, &error, &failedAt);
            if (!ok)
                qWarning() << error;
            return ok;
        };
        QVERIFY(apply(ops));
        w.backend.select(-1);
        w.key(Qt::Key_Home);
        const auto look = [&](const QString &mode, const QString &name) {
            w.viewport()->setProperty("viewMode", mode);
            QTest::qWait(500);
            const auto grab = w.viewport()->grabToImage();
            if (!grab || !QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000))
                return 0;
            if (!s_out.isEmpty())
                grab->image().save(s_out + "/particles-" + name + ".png");
            int count = 0;
            for (int y = 0; y < grab->image().height(); y += 2)
                for (int x = 0; x < grab->image().width(); x += 2) {
                    const QColor c = grab->image().pixelColor(x, y);
                    count += c.red() > 60 && c.red() > 2 * c.blue() && c.red() > 2 * c.green();
                }
            return count;
        };
        const int solid = look("solid", "solid"), material = look("material", "material"), wires = look("wireframe", "wireframe");
        QVERIFY2(solid > 500 && material > 500, qPrintable(QString("%1, %2").arg(solid).arg(material)));
        QVERIFY2(wires < solid / 10, qPrintable(QString::number(wires)));
        // Each of the ways they look is drawn in their colour.
        for (const QByteArray shape : {"streak", "flake", "square", "puff"}) {
            QVERIFY(apply("[{'op': 'particles', 'object': 'Cloud', 'look': '" + shape + "', 'size': 0.15, 'opacity': 0.9}]"));
            QVERIFY2(look("solid", shape) > 500, shape.constData());
        }
        QVERIFY(apply("[{'op': 'add', 'kind': 'cone', 'name': 'Thing', 'scale': 0.1, 'visible': false, 'color': '#ff0000'}, {'op': 'particles', 'object': 'Cloud', 'copies': 'Thing', 'color': null, 'size': 1}]"));
        QVERIFY(look("solid", "copies") > 500);
        QVERIFY(look("material", "copies-material") > 500);

        // GitHub has no graphics card: its processor draws each picture (see
        // gpu.h), and takes about a second for a million triangles. So there it
        // is given few, for fewer than 20,000 are drawn as finer balls.
        const int alive = qEnvironmentVariableIsSet("OMABLEND_TEST_GPU") ? 3000 : 100000;
        QVERIFY(apply("[{'op': 'particles', 'object': 'Cloud', 'copies': null, 'look': 'ball', 'size': 0.02, 'rate': " + QByteArray::number(alive / 2) + ", 'color': '#ff0000'}]"));
        w.viewport()->setProperty("viewMode", "solid");
        const auto working = [&] { return w.item("shownParticles")->property("working").toBool(); };
        QTest::qWait(50);
        QElapsedTimer timer;
        timer.start();
        QVERIFY(QTest::qWaitFor([&] { return !working(); }, 60000));
        qInfo() << "the first frame of" << alive << "after" << timer.elapsed() << "ms";
        const auto time = [&](const char *what, const std::function<void(int)> &go) {
            w.window->grabWindow();
            timer.restart();
            qint64 longest = 0;
            for (int i = 0; i < 20; ++i) {
                QElapsedTimer one;
                one.start();
                go(i);
                QCoreApplication::processEvents();
                w.window->grabWindow();
                longest = std::max(longest, one.elapsed());
            }
            qInfo() << alive << what << timer.elapsed() / 20.0 << "ms a picture, at most" << longest;
            // Where the processor draws, a picture takes over a second as it is, and
            // twice that when others use the computer too.
            return longest < (qEnvironmentVariableIsSet("OMABLEND_TEST_GPU") ? 6000 : 2000);
        };
        QVERIFY(time("turned", [&](int i) { w.orbit()->setYaw(30 + i); }));
        QVERIFY(time("a frame on", [&](int i) {
            w.backend.setCurrentFrame(2 + i);
            QVERIFY(QTest::qWaitFor([&] { return !working(); }, 60000));
        }));
        // Far on, the window goes on being drawn while they are worked out.
        w.backend.setCurrentFrame(100);
        QTRY_VERIFY_WITH_TIMEOUT(!working(), 60000);

        w.backend.select(w.backend.storedObjects()[1].id);
        QTRY_VERIFY(w.item("particles0_rate"));
        QQuickItem *field = w.item("particles0_rate");
        field->forceActiveFocus(Qt::TabFocusReason);
        if (!s_out.isEmpty()) {
            QTest::qWait(300);
            const auto grab = w.item("particleSection")->grabToImage();
            QVERIFY(grab && QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000));
            grab->image().save(s_out + "/particles-panel.png");
        }
        field->setProperty("text", "120");
        w.key(Qt::Key_Return);
        QCOMPARE(w.backend.storedObjects()[1].particles[0].rate, 120.0);
        w.backend.setParticleNumber(w.backend.selectedId(), 0, "life", -3);
        QCOMPARE(w.backend.storedObjects()[1].particles[0].life, 2.0f);
        QCOMPARE(w.backend.addParticles(w.backend.selectedId()), 1);
        QCOMPARE(w.backend.storedObjects()[1].particles[1].name, QString("Particles"));
        w.backend.removeParticles(w.backend.selectedId(), 1);
        w.backend.removeParticles(w.backend.selectedId(), 0);
        QVERIFY2(look("solid", "none") == 0, "Particles that were taken off are still drawn.");
        QVERIFY(w.clean());
    }

    // What a picture's clear parts do is chosen in the panel, by keys alone.
    void aPicturesClearPartsAreChosen() {
        Flow w;
        QVERIFY(w.load());
        w.window->resize(1100, 900);
        QImage leaf(64, 64, QImage::Format_RGBA8888);
        leaf.fill(Qt::transparent);
        for (int y = 16; y < 48; ++y)
            for (int x = 16; x < 48; ++x)
                leaf.setPixelColor(x, y, Qt::darkGreen);
        QVERIFY(leaf.save(w.path("leaf.png")));
        const QList<int> ids{w.backend.add("cube", {0, 0.5f, 0})};
        const auto texture = [&] { return w.backend.storedObjects()[0].material.texture; };
        QVERIFY(w.backend.setTextureField(ids, "roughness", w.path("leaf.png")));
        QTRY_VERIFY(w.item("textureAlpha"));
        // A picture of roughness alone has no clear parts to ask of.
        QVERIFY(!w.item("textureAlpha")->isVisible());
        QVERIFY(w.backend.setTextureField(ids, "image", w.path("leaf.png")));
        QCOMPARE(texture().alpha, TextureAlpha::Cut);
        QTRY_VERIFY(w.item("textureAlpha")->isVisible());
        auto *cutoff = w.item("textureCutoff"), *choice = w.item("textureAlpha");
        QVERIFY(cutoff->isVisible());
        if (!s_out.isEmpty()) {
            QTest::qWait(300);
            const auto grab = w.item("textureSection")->grabToImage();
            QVERIFY(grab && QTest::qWaitFor([&] { return !grab->image().isNull(); }, 20000));
            grab->image().save(s_out + "/texture-panel.png");
        }
        cutoff->forceActiveFocus(Qt::TabFocusReason);
        cutoff->setProperty("text", "0.25");
        w.key(Qt::Key_Return);
        QCOMPARE(texture().cutoff, 0.25f);
        choice->forceActiveFocus(Qt::TabFocusReason);
        w.key(Qt::Key_Down);
        QCOMPARE(texture().alpha, TextureAlpha::Soft);
        QTRY_VERIFY(!cutoff->isVisible());
        QVERIFY(w.clean());
    }
};

// Its own, as Qt Quick has to be told what to draw with before the first window:
// on the card, offscreen as everything here is, or else with its software
// renderer, on which the 3D view is empty and the rest is as ever.
int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QOpenGLContext context;
    s_draws = context.create();
    qputenv("QT_QUICK_BACKEND", s_draws ? "rhi" : "software");
    WindowTests tests;
    return QTest::qExec(&tests, argc, argv);
}
#include "window_tests.moc"
