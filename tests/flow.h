#pragma once

// The real window for the tests that drive it: Main.qml with the real Theme,
// Translator and Backend, a fake file dialog answering in the desktop's place,
// and temp folders for every file.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlListReference>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QtQuick3D/QQuick3DObject>
#include <QTemporaryDir>
#include <QtTest>

#include "tracedview.h"
#include "variants.h"
#include "animationrender.h"
#include "backend.h"
#include "materialparts.h"
#include "curve.h"
#include "filepicker.h"
#include "modelling.h"
#include "orbitcamera.h"
#include "qmltypes.h"
#include "theme.h"
#include "translator.h"

namespace {

inline bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

inline QByteArray read(const QString &path) {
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
    void importModel(const QString &folder) override { asked << "import", suggested << folder; }
    void exportGltf(const QString &path) override { asked << "export", suggested << path; }
    void exportStl(const QString &path) override { asked << "export", suggested << path; }
    void exportUsd(const QString &path) override { asked << "export", suggested << path; }
    void saveRender(const QString &path) override { asked << "render", suggested << path; }

    QString last() const { return asked.value(asked.size() - 1); }
    void choose(const QString &path) { emit chosen(QUrl::fromLocalFile(path)); }
    void dismiss() { emit canceled(); }

    QStringList asked, suggested;
};

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so walk the items.
inline QQuickItem *item(QQuickItem *from, const QString &name) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (auto *found = item(child, name))
            return found;
    }
    return nullptr;
}

inline QVector3D position(const Backend &backend, int id) { return backend.get(id).value("position").value<QVector3D>(); }

// How many steps undo holds, counted by taking them all back and redoing
// them, which leaves the scene and its selection as they were.
inline int undoSteps(Backend &backend) {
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

    // With a theme of these colours, or none.
    explicit Flow(const QByteArray &colors = {})
        : translator((write(dir.filePath("language"), "en\n"), dir.filePath("language"))),
          theme((colors.isEmpty() || (QDir(dir.path()).mkpath("omarchy/theme") && write(dir.filePath("omarchy/theme/colors.toml"), colors)),
                 dir.filePath("omarchy"))) {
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
        engine.rootContext()->setContextProperty("animationRender", new AnimationRender(&backend, nullptr, &engine));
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
inline bool writeScene(const QString &path) {
    Backend other;
    other.add("cube", {1, 0.5f, 0});
    other.add("sphere", {-1, 0.5f, 0});
    return other.saveAs(path);
}
} // namespace
