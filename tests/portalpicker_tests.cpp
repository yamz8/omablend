// The desktop portal's file dialog, as the window uses it. A private session
// bus is started before anything here can touch one, and this process owns
// org.freedesktop.portal.Desktop on it. If that name is taken, the suite
// stops: it must never call out to a real portal.

#include <QCoreApplication>
#include <QDBusAbstractAdaptor>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusVirtualObject>
#include <QDBusError>
#include <QDBusObjectPath>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QtTest>
#include <memory>

#include "animationrender.h"
#include "backend.h"
#include "livesession.h"
#include "portalfilepicker.h"
#include "qmltypes.h"
#include "theme.h"
#include "translator.h"

class RequestObject;

class RequestAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.Request")

public:
    explicit RequestAdaptor(RequestObject *parent);

    void send(uint response, const QVariantMap &results) { emit Response(response, results); }

signals:
    void Response(uint response, QVariantMap results);

public slots:
    void Close();
};

class RequestObject : public QObject {
    Q_OBJECT

public:
    bool closed = false;
    RequestAdaptor *adaptor;
    explicit RequestObject(QObject *parent = nullptr) : QObject(parent), adaptor(new RequestAdaptor(this)) {}
    void send(uint response, const QVariantMap &results) { adaptor->send(response, results); }
};

RequestAdaptor::RequestAdaptor(RequestObject *parent) : QDBusAbstractAdaptor(parent) {}

void RequestAdaptor::Close() { static_cast<RequestObject *>(parent())->closed = true; }

class Portal;

class FileChooserAdaptor : public QDBusAbstractAdaptor {
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.freedesktop.portal.FileChooser")

public:
    explicit FileChooserAdaptor(Portal *portal);

public slots:
    QDBusObjectPath OpenFile(const QString &parentWindow, const QString &title, const QVariantMap &options);
    QDBusObjectPath SaveFile(const QString &parentWindow, const QString &title, const QVariantMap &options);

private:
    Portal *m_portal;
};

// The fake portal. One request per OpenFile or SaveFile; the test answers it.
class Portal : public QObject {
    Q_OBJECT

public:
    struct Call {
        QString method;
        QString title;
        QString path;
        RequestObject *object = nullptr;
    };

    bool differentPath = false;
    // Emit Response before returning the request path, as a portal may.
    bool answerBeforeReply = false;
    uint earlyCode = 0;
    QStringList earlyUris;
    QVector<Call> calls;

    explicit Portal(QObject *parent = nullptr) : QObject(parent), m_chooser(new FileChooserAdaptor(this)) {}

    void reset() {
        differentPath = false;
        answerBeforeReply = false;
        earlyCode = 0;
        earlyUris.clear();
        for (const Call &call : std::as_const(calls)) {
            if (!call.path.isEmpty())
                QDBusConnection::sessionBus().unregisterObject(call.path);
            if (call.object)
                call.object->deleteLater();
        }
        calls.clear();
    }

    bool waitFor(int count, int ms = 5000) const {
        return QTest::qWaitFor([this, count] { return calls.size() >= count; }, ms);
    }

    void respond(int index, uint code, const QStringList &uris) {
        QVariantMap results;
        if (!uris.isEmpty())
            results.insert(QStringLiteral("uris"), uris);
        calls[index].object->send(code, results);
    }

    QDBusObjectPath begin(const QString &method, const QString &title, const QVariantMap &options) {
        const QString token = options.value(QStringLiteral("handle_token")).toString();
        QString sender = QDBusConnection::sessionBus().baseService().mid(1);
        sender.replace(QLatin1Char('.'), QLatin1Char('_'));
        QString path = QStringLiteral("/org/freedesktop/portal/desktop/request/%1/%2").arg(sender, token);
        if (differentPath)
            path = QStringLiteral("/org/freedesktop/portal/desktop/request/not_predicted/other");
        auto *object = new RequestObject(this);
        if (!QDBusConnection::sessionBus().registerObject(path, object, QDBusConnection::ExportAdaptors)) {
            delete object;
            return {};
        }
        calls << Call{method, title, path, object};
        if (answerBeforeReply) {
            QVariantMap results;
            if (!earlyUris.isEmpty())
                results.insert(QStringLiteral("uris"), earlyUris);
            object->send(earlyCode, results);
        }
        return QDBusObjectPath(path);
    }

private:
    FileChooserAdaptor *m_chooser;
};

FileChooserAdaptor::FileChooserAdaptor(Portal *portal) : QDBusAbstractAdaptor(portal), m_portal(portal) {}

// A portal that answers the call with a D-Bus error. sendErrorReply on the
// adaptor isn't usable here: the call is delivered on the main thread without
// a QDBusContext, and that call crashes. This object sends the error itself.
class ErrorPortal : public QDBusVirtualObject {
    Q_OBJECT

public:
    QString error;
    explicit ErrorPortal(const QString &error, QObject *parent = nullptr) : QDBusVirtualObject(parent), error(error) {}

    QString introspect(const QString &) const override {
        return QStringLiteral(
            "<interface name=\"org.freedesktop.portal.FileChooser\">"
            "<method name=\"OpenFile\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/>"
            "<arg type=\"a{sv}\" direction=\"in\"/><arg type=\"o\" direction=\"out\"/></method>"
            "<method name=\"SaveFile\"><arg type=\"s\" direction=\"in\"/><arg type=\"s\" direction=\"in\"/>"
            "<arg type=\"a{sv}\" direction=\"in\"/><arg type=\"o\" direction=\"out\"/></method>"
            "</interface>");
    }

    bool handleMessage(const QDBusMessage &message, const QDBusConnection &connection) override {
        if (message.member() == QLatin1String("Introspect")) {
            connection.send(message.createReply(QStringLiteral("<node>") + introspect(message.path()) + QStringLiteral("</node>")));
            return true;
        }
        connection.send(message.createErrorReply(QDBusError::Failed, error));
        return true;
    }
};

const QString portalPath = QStringLiteral("/org/freedesktop/portal/desktop");

QDBusObjectPath FileChooserAdaptor::OpenFile(const QString &, const QString &title, const QVariantMap &options) {
    return m_portal->begin(QStringLiteral("OpenFile"), title, options);
}

QDBusObjectPath FileChooserAdaptor::SaveFile(const QString &, const QString &title, const QVariantMap &options) {
    return m_portal->begin(QStringLiteral("SaveFile"), title, options);
}

namespace {
QString g_busSocket;

bool writeFile(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

QString fileUri(const QString &path) { return QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded); }

QStringList namesOf(const Backend &backend) {
    QStringList list;
    for (const SceneObject &object : backend.storedObjects())
        list << object.name;
    return list;
}

QStringList namesIn(const QString &path) {
    Backend backend;
    if (!backend.open(path))
        return {QString("(%1)").arg(backend.error())};
    return namesOf(backend);
}

QStringList textsOf(QQuickItem *item) {
    QStringList found;
    const QString text = item->property("text").toString();
    if (!text.isEmpty())
        found << text;
    for (QQuickItem *child : item->childItems())
        found += textsOf(child);
    return found;
}

QQuickItem *findItem(QQuickItem *from, const QString &name) {
    for (QQuickItem *child : from->childItems()) {
        if (child->objectName() == name)
            return child;
        if (QQuickItem *found = findItem(child, name))
            return found;
    }
    return nullptr;
}

QByteArray addOp(const QString &name) {
    return QJsonDocument(QJsonArray{QJsonObject{{"op", "add"}, {"kind", "cube"}, {"name", name}}}).toJson();
}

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

// The window, wired as main.cpp wires it: both pickers, the session, Main.qml.
struct Desk {
    QTemporaryDir runtime;
    QTemporaryDir dir;
    Translator translator;
    Theme theme;
    PortalFilePicker picker;
    PortalFilePicker animationPicker;
    Backend backend;
    std::unique_ptr<LiveSession> session;
    QQmlApplicationEngine engine;
    QStringList warnings;
    QQuickWindow *window = nullptr;
    bool ready = false;

    explicit Desk(const QString &scene = {})
        : translator((writeFile(dir.filePath("language"), "en\n"), dir.filePath("language"))),
          theme(dir.filePath("omarchy")),
          backend(&picker) {
        qputenv("XDG_RUNTIME_DIR", QFile::encodeName(runtime.path()));
        QCoreApplication::installTranslator(&translator);
        QObject::connect(&engine, &QQmlEngine::warnings, &engine, [this](const QList<QQmlError> &errors) {
            for (const QQmlError &error : errors)
                warnings << error.toString();
        });
        QObject::connect(&translator, &Translator::changed, &backend, &Backend::errorChanged);
        QObject::connect(&translator, &Translator::changed, &backend, &Backend::noticeChanged);
        backend.newScene();
        if (!scene.isEmpty())
            backend.open(scene);
        backend.setWatching(true);
        session = std::make_unique<LiveSession>(&backend);
        registerQmlTypes();
        auto *animation = new AnimationRender(&backend, &animationPicker, &engine);
        QObject::connect(&translator, &Translator::changed, animation, &AnimationRender::errorChanged);
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("animationRender", animation);
        engine.load(QUrl("qrc:/Main.qml"));
        if (engine.rootObjects().isEmpty())
            return;
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        if (!window)
            return;
        session->setWindow(window);
        if (QTest::qWaitForWindowExposed(window))
            window->requestActivate();
        ready = QTest::qWaitForWindowActive(window);
    }
    ~Desk() { QCoreApplication::removeTranslator(&translator); }

    QString path(const QString &name) const { return dir.filePath(name); }
    QQuickItem *item(const QString &name) const { return window ? findItem(window->contentItem(), name) : nullptr; }
    QString statusError() const {
        QQuickItem *error = item("statusError");
        return error ? error->property("text").toString() : QString();
    }
    bool shows(const QString &text) const {
        return window && (window->title().contains(text) || textsOf(window->contentItem()).contains(text));
    }
    void key(Qt::Key key, Qt::KeyboardModifiers modifiers = {}) const { QTest::keyClick(window, key, modifiers); }

    QString sceneFile(const QStringList &objects, const QString &name) {
        Backend made;
        for (const QString &object : objects)
            made.rename(made.add("cube"), object);
        made.saveAs(path(name));
        return path(name);
    }
};

Portal *g_portal = nullptr;
} // namespace

class PortalPickerTests : public QObject {
    Q_OBJECT

    // An edit that was waiting on a dialog must not follow the window onto
    // the file it just opened or saved as. Landing in the file it was sent
    // to, or a plain refusal, are both acceptable.
    bool stayedOut(Run &edit, const QString &own, const QString &other, const Desk &desk) const {
        const int code = edit.finish();
        const QStringList ownNames = namesIn(own), otherNames = namesIn(other), shown = namesOf(desk.backend);
        if (otherNames.contains("ForA") || shown.contains("ForA") || desk.shows("ForA")) {
            qWarning() << "the edit landed in the other scene" << otherNames << shown << desk.window->title() << edit.out << edit.err;
            return false;
        }
        if (code == 0)
            return ownNames.contains("ForA") && edit.json().value("ok").toBool();
        const QString error = edit.json().value("error").toString();
        if (code != 1 || edit.json().value("ok").toBool(true) || error.isEmpty() || ownNames.contains("ForA")) {
            qWarning() << "the edit was neither applied to its scene nor refused plainly" << code << ownNames << edit.out << edit.err;
            return false;
        }
        return edit.err.contains(error.toUtf8()) || edit.err.contains("scene");
    }

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        QGuiApplication::setQuitOnLastWindowClosed(false);
        const QString address = QString::fromLocal8Bit(qgetenv("DBUS_SESSION_BUS_ADDRESS"));
        if (!address.contains(g_busSocket))
            QFAIL("session bus is not the private one; refusing to call a portal");
        QDBusConnection bus = QDBusConnection::sessionBus();
        if (!bus.isConnected())
            QFAIL("private session bus is not connected; refusing to call a portal");
        if (!bus.registerService(QStringLiteral("org.freedesktop.portal.Desktop")))
            QFAIL("org.freedesktop.portal.Desktop is already owned; refusing to call out");
        g_portal = new Portal;
        QVERIFY(bus.registerObject(portalPath, g_portal, QDBusConnection::ExportAdaptors));
    }
    void cleanup() { if (g_portal) g_portal->reset(); }
    void cleanupTestCase() { delete g_portal; g_portal = nullptr; }

    void openAcceptedWhileAnEditWaits() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        const QString second = desk.sceneFile({"B"}, "second.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        desk.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(g_portal->waitFor(1));
        QCOMPARE(g_portal->calls[0].method, QString("OpenFile"));
        QVERIFY(desk.window->property("awaitingOpen").toBool());

        Run edit({"edit", first, "--json"}, addOp("ForA"));
        QByteArray note;
        QTRY_VERIFY_WITH_TIMEOUT((note += edit.process.readAllStandardError()).contains("showing a dialog"), 10000);
        g_portal->respond(0, 0, {fileUri(second)});
        QVERIFY(QTest::qWaitFor([&] { return desk.backend.filePath() == second; }));
        QVERIFY(!desk.window->property("awaitingOpen").toBool());
        QCOMPARE(desk.window->title(), QString("second.omablend — Omablend"));
        QVERIFY(desk.shows("B"));
        const bool kept = stayedOut(edit, first, second, desk);
        QVERIFY2(kept, edit.err.constData());
        QCOMPARE(desk.warnings, QStringList());
    }

    void openCancelledWhileAnEditWaits() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        desk.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(g_portal->waitFor(1));
        Run edit({"edit", first, "--json"}, addOp("ForA"));
        QByteArray note;
        QTRY_VERIFY_WITH_TIMEOUT((note += edit.process.readAllStandardError()).contains("showing a dialog"), 10000);
        g_portal->respond(0, 1, {});
        QVERIFY(QTest::qWaitFor([&] { return !desk.window->property("awaitingOpen").toBool(); }));
        QCOMPARE(edit.finish(), 0);
        QVERIFY(edit.json().value("ok").toBool());
        QCOMPARE(namesIn(first), (QStringList{"A", "ForA"}));
        QCOMPARE(namesOf(desk.backend), (QStringList{"A", "ForA"}));
        QVERIFY(desk.shows("ForA"));
        QCOMPARE(desk.backend.filePath(), first);
        QCOMPARE(desk.statusError(), QString());
        QCOMPARE(desk.warnings, QStringList());
    }

    void saveAsAcceptedWhileAnEditWaits() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        const QString saved = desk.path("saved as.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        desk.key(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(g_portal->waitFor(1));
        QCOMPARE(g_portal->calls[0].method, QString("SaveFile"));
        QVERIFY(desk.window->property("awaitingSave").toBool());

        Run edit({"edit", first, "--json"}, addOp("ForA"));
        QByteArray note;
        QTRY_VERIFY_WITH_TIMEOUT((note += edit.process.readAllStandardError()).contains("showing a dialog"), 10000);
        g_portal->respond(0, 0, {fileUri(saved)});
        QVERIFY(QTest::qWaitFor([&] { return desk.backend.filePath() == saved; }));
        QVERIFY(!desk.window->property("awaitingSave").toBool());
        QCOMPARE(desk.window->title(), QString("saved as.omablend — Omablend"));
        const bool kept = stayedOut(edit, first, saved, desk);
        QVERIFY2(kept, edit.err.constData());
        QCOMPARE(desk.warnings, QStringList());
    }

    void saveAsCancelledWhileAnEditWaits() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        desk.key(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(g_portal->waitFor(1));
        Run edit({"edit", first, "--json"}, addOp("ForA"));
        QByteArray note;
        QTRY_VERIFY_WITH_TIMEOUT((note += edit.process.readAllStandardError()).contains("showing a dialog"), 10000);
        g_portal->respond(0, 1, {});
        QVERIFY(QTest::qWaitFor([&] { return !desk.window->property("awaitingSave").toBool(); }));
        QCOMPARE(edit.finish(), 0);
        QVERIFY(edit.json().value("ok").toBool());
        QCOMPARE(namesIn(first), (QStringList{"A", "ForA"}));
        QCOMPARE(namesOf(desk.backend), (QStringList{"A", "ForA"}));
        QCOMPARE(desk.backend.filePath(), first);
        QVERIFY(desk.shows("ForA"));
        QCOMPARE(desk.statusError(), QString());
        QCOMPARE(desk.warnings, QStringList());
    }

    void namesWithSpacesAndNonAscii() {
        Desk desk;
        const QString opened = desk.sceneFile({"Café"}, QStringLiteral("my scène.omablend"));
        QVERIFY(desk.ready);
        desk.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(g_portal->waitFor(1));
        g_portal->respond(0, 0, {fileUri(opened)});
        QVERIFY(QTest::qWaitFor([&] { return desk.backend.filePath() == opened; }));
        QCOMPARE(namesOf(desk.backend), QStringList{"Café"});
        QVERIFY(desk.shows(QStringLiteral("Café")));
        QVERIFY(desk.window->title().contains(QStringLiteral("my scène.omablend")));

        const QString saved = desk.path(QStringLiteral("café table.omablend"));
        desk.key(Qt::Key_S, Qt::ControlModifier | Qt::ShiftModifier);
        QVERIFY(g_portal->waitFor(2));
        QCOMPARE(g_portal->calls[1].method, QString("SaveFile"));
        g_portal->respond(1, 0, {fileUri(saved)});
        QVERIFY(QTest::qWaitFor([&] { return desk.backend.filePath() == saved; }));
        QVERIFY(QFileInfo::exists(saved));
        QCOMPARE(namesIn(saved), QStringList{"Café"});
        QCOMPARE(namesIn(opened), QStringList{"Café"});
        QVERIFY(desk.window->title().contains(QStringLiteral("café table.omablend")));
        QCOMPARE(desk.statusError(), QString());
        QCOMPARE(desk.warnings, QStringList());
    }

    void aPortalErrorIsSaid() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        QDBusConnection bus = QDBusConnection::sessionBus();
        bus.unregisterObject(portalPath);
        ErrorPortal errors(QStringLiteral("the portal is down"));
        QVERIFY(bus.registerVirtualObject(portalPath, &errors));
        desk.key(Qt::Key_O, Qt::ControlModifier);
        const bool said = QTest::qWaitFor([&] { return desk.statusError().contains(QStringLiteral("the portal is down")); });
        bus.unregisterObject(portalPath);
        QVERIFY(bus.registerObject(portalPath, g_portal, QDBusConnection::ExportAdaptors));
        QVERIFY(said);
        QVERIFY(!desk.window->property("awaitingOpen").toBool());
        QCOMPARE(desk.backend.filePath(), first);
        QCOMPARE(namesOf(desk.backend), QStringList{"A"});
        QCOMPARE(desk.warnings, QStringList());
    }

    void aSilentPortalDoesNotWedgeTheNextRequest() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        const QString second = desk.sceneFile({"B"}, "second.omablend");
        const QString decoy = desk.sceneFile({"Nope"}, "decoy.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        desk.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(g_portal->waitFor(1));
        const QString stuck = g_portal->calls[0].path;
        // The window's keys wait while a dialog is out; a later ask replaces it.
        desk.backend.chooseOpen();
        QVERIFY(g_portal->waitFor(2));
        QVERIFY(QTest::qWaitFor([&] { return g_portal->calls[0].object->closed; }));
        QCOMPARE(g_portal->calls[1].method, QString("OpenFile"));
        g_portal->respond(1, 0, {fileUri(second)});
        QVERIFY(QTest::qWaitFor([&] { return desk.backend.filePath() == second; }));
        // A late answer for the request that never came is not this one's.
        g_portal->respond(0, 0, {fileUri(decoy)});
        QTest::qWait(100);
        QCOMPARE(desk.backend.filePath(), second);
        QCOMPARE(namesOf(desk.backend), QStringList{"B"});
        QVERIFY(!namesIn(second).contains("Nope"));
        QCOMPARE(desk.warnings, QStringList());
        Q_UNUSED(stuck);
    }

    void aDifferentRequestPathStillAnswers() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        const QString second = desk.sceneFile({"B"}, "second.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        g_portal->differentPath = true;
        desk.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(g_portal->waitFor(1));
        QCOMPARE(g_portal->calls[0].path, QString("/org/freedesktop/portal/desktop/request/not_predicted/other"));
        // The reply has to be in hand before the response, so the picker can move its subscription.
        QTest::qWait(100);
        g_portal->respond(0, 0, {fileUri(second)});
        QVERIFY(QTest::qWaitFor([&] { return desk.backend.filePath() == second; }, 5000));
        QCOMPARE(namesOf(desk.backend), QStringList{"B"});
        QVERIFY(desk.shows("B"));
        QCOMPARE(desk.warnings, QStringList());
    }

    void anAnswerBeforeTheReplyIsNotMissed() {
        Desk desk;
        const QString first = desk.sceneFile({"A"}, "first.omablend");
        const QString second = desk.sceneFile({"B"}, "second.omablend");
        QVERIFY(desk.backend.open(first));
        QVERIFY(desk.ready);
        g_portal->answerBeforeReply = true;
        g_portal->earlyCode = 0;
        g_portal->earlyUris = {fileUri(second)};
        desk.key(Qt::Key_O, Qt::ControlModifier);
        QVERIFY(QTest::qWaitFor([&] { return desk.backend.filePath() == second; }, 5000));
        QCOMPARE(namesOf(desk.backend), QStringList{"B"});
        QVERIFY(desk.shows("B"));
        QVERIFY(!desk.window->property("awaitingOpen").toBool());
        QCOMPARE(desk.warnings, QStringList());
    }
};

namespace {
class PrivateBus {
public:
    QProcess daemon;
    bool start(const QString &socket) {
        daemon.setStandardErrorFile(QFileInfo(socket).dir().filePath("dbus-daemon.err"));
        daemon.start("dbus-daemon", {"--session", "--nofork", "--nopidfile", "--address", "unix:path=" + socket});
        if (!daemon.waitForStarted(5000))
            return false;
        QElapsedTimer timer;
        timer.start();
        while (!QFileInfo::exists(socket) && timer.elapsed() < 5000 && daemon.state() == QProcess::Running)
            QThread::msleep(20);
        return QFileInfo::exists(socket) && daemon.state() == QProcess::Running;
    }
    void stop() {
        if (daemon.state() == QProcess::NotRunning)
            return;
        daemon.terminate();
        if (!daemon.waitForFinished(2000))
            daemon.kill();
        daemon.waitForFinished(1000);
    }
};
} // namespace

int main(int argc, char **argv) {
    QTemporaryDir busDir;
    if (!busDir.isValid())
        return 1;
    g_busSocket = busDir.filePath("bus");
    PrivateBus bus;
    if (!bus.start(g_busSocket)) {
        fprintf(stderr, "could not start a private dbus-daemon; refusing to run\n");
        return 1;
    }
    qputenv("DBUS_SESSION_BUS_ADDRESS", QByteArray("unix:path=") + QFile::encodeName(g_busSocket));
    qputenv("QT_QPA_PLATFORM", "offscreen");
    qputenv("NO_AT_BRIDGE", "1");
    qputenv("QT_ACCESSIBILITY", "0");

    QGuiApplication app(argc, argv);
    PortalPickerTests tests;
    const int code = QTest::qExec(&tests, argc, argv);
    bus.stop();
    return code;
}

#include "portalpicker_tests.moc"
