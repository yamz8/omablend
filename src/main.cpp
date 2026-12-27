// omablend — 3D modelling, animation and rendering for people and agents: add primitives, move, rotate and
// scale them from the keyboard, and save or export the scene.

#include <QGuiApplication>
#include <QIcon>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

#include "animationrender.h"
#include "backend.h"
#include "cli.h"
#include "heldimages.h"
#include "falljob.h"
#include "livesession.h"
#include "portalfilepicker.h"
#include "qmltypes.h"
#include "recovery.h"
#include "shadercache.h"
#include "theme.h"
#include "translator.h"
#include "windowmemory.h"

int main(int argc, char *argv[]) {
    // Only `omablend [open] [scene]` opens the window. Every other command
    // draws nothing and must work with no display, even where the desktop
    // exports QT_QPA_PLATFORM=wayland, and QGuiApplication aborts without
    // one before the app sees its arguments, so this is decided first.
    QStringList arguments;
    for (int i = 1; i < argc; ++i)
        arguments << QString::fromLocal8Bit(argv[i]);
    const bool window = wantsWindow(arguments);
    if (!window)
        qputenv("QT_QPA_PLATFORM", "offscreen");
    // Offscreen, Qt Quick picks its software renderer, on which Qt Quick 3D
    // draws nothing; a render asks for the GPU unless told otherwise.
    if (!arguments.isEmpty() && (arguments.first() == "render" || arguments.first() == "look" || (arguments.first() == "variant" && arguments.value(1) == "look") || arguments.contains("--picture")) && !qEnvironmentVariableIsSet("QT_QUICK_BACKEND"))
        qputenv("QT_QUICK_BACKEND", "rhi");

    QGuiApplication app(argc, argv);
    app.setApplicationName("omablend");
    app.setApplicationVersion("0.1.0");
    if (window || qgetenv("QT_QUICK_BACKEND") == "rhi")
        claimShaderCache();
    if (!window)
        return runCli(app.arguments());

    // Matches the window to omablend.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("omablend");
    app.setWindowIcon(QIcon::fromTheme("omablend", QIcon(":/omablend.svg")));

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);

    Theme theme;
    PortalFilePicker picker;
    Backend backend(&picker);
    // The error and the notice are kept in English and translated as they
    // are read, so a language switch only has to ask the window to read
    // them again.
    QObject::connect(&translator, &Translator::changed, &backend, &Backend::errorChanged);
    QObject::connect(&translator, &Translator::changed, &backend, &Backend::noticeChanged);
    // The animation's render asks with a picker of its own, so an answer
    // meant for the Backend's dialog is never taken for its, nor the other
    // way round; its error is translated as it is read, as the Backend's.
    PortalFilePicker animationPicker;
    AnimationRender animationRender(&backend, &animationPicker);
    QObject::connect(&translator, &Translator::changed, &animationRender, &AnimationRender::errorChanged);
    // A scene that can't be opened still opens the window, which says why.
    backend.newScene();
    if (const QString scene = sceneArgument(arguments); !scene.isEmpty())
        backend.open(scene);

    // Agents and other programs change scenes too: the window follows its
    // file, and answers the command line about the scene it has open.
    backend.setWatching(true);
    LiveSession session(&backend);
    Recovery recovery(&backend);
    // The images of imported models last as long as the recovery copies that
    // name them, and what windows long gone left of either is cleared.
    backend.heldImages().keepIn(HeldImages::defaultRoot());
    HeldImages::clearOld(HeldImages::defaultRoot(), Recovery::defaultFolder());

    WindowMemory::keepIn(WindowMemory::defaultFile());
    registerQmlTypes();
    QQmlApplicationEngine engine;
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("animationRender", &animationRender);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    session.setWindow(engine.rootObjects().constFirst());
    // Unsaved work is on the disk before a long work beside the window begins.
    if (auto *falling = engine.rootObjects().constFirst()->findChild<FallJob *>())
        falling->setBefore([&recovery](const std::function<void()> &then) { recovery.keepNow(then); });
    recovery.offer(engine.rootObjects().constFirst(), backend.filePath());

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT"); !shot.isEmpty()) {
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()); window && size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [&engine, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : engine.rootObjects().constFirst()->findChildren<QObject *>()) {
                    // A Shortcut with a property of its own (the digits of a
                    // typed amount) has a longer class name.
                    if (QByteArrayView(shortcut->metaObject()->className()).startsWith("QQuickShortcut")
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        break;
                    }
                }
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [&engine, shot] {
            if (auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst()))
                window->grabWindow().save(shot);
            QCoreApplication::quit();
        });
    }

    return app.exec();
}
