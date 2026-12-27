#include "livesession.h"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QMetaProperty>
#include <QQuickWindow>
#include <QSaveFile>
#include <algorithm>
#include <cmath>

#include "agentcommands.h"
#include "backend.h"
#include "curve.h"
#include "jsontext.h"
#include "orbitcamera.h"
#include "scenelock.h"
#include "variants.h"
#include "scenediff.h"
#include "sceneops.h"

namespace {
// Far more than any batch of operations; a guard, not a limit to meet.
constexpr qint64 maxRequest = 256ll * 1024 * 1024;

QByteArray line(const QJsonObject &json) { return QJsonDocument(json).toJson(QJsonDocument::Compact) + '\n'; }

QJsonObject refusal(const QString &error) { return {{"ok", false}, {"error", error}}; }

QJsonArray numbers(const QVector3D &v) {
    // To a thousandth, which is plenty to say where someone is looking from.
    const auto short3 = [](float n) { return std::round(double(n) * 1000) / 1000; };
    return {short3(v.x()), short3(v.y()), short3(v.z())};
}

QJsonArray sorted(QList<int> values) {
    std::sort(values.begin(), values.end());
    QJsonArray list;
    for (int value : values)
        list << value;
    return list;
}

// Sends a request to a socket and waits for its one line of answer.
LiveAnswer ask(const QString &socketFile, const QJsonObject &request, int wait, const std::function<void()> &slow = {},
               int slowAfter = 0, const std::function<bool()> &givenUp = {}) {
    QLocalSocket socket;
    socket.connectToServer(socketFile);
    // A socket left by a window that died refuses at once.
    if (!socket.waitForConnected(1000))
        return {};
    socket.write(line(request));
    QElapsedTimer timer;
    timer.start();
    QByteArray reply;
    bool told = !slow;
    while (!reply.endsWith('\n')) {
        const int left = wait - int(timer.elapsed());
        if (left <= 0 || (givenUp && givenUp()))
            break;
        const int untilSlow = std::min(told ? left : std::max(0, slowAfter - int(timer.elapsed())), givenUp ? 250 : left);
        if (socket.bytesAvailable() || socket.waitForReadyRead(std::min(left, untilSlow))) {
            reply += socket.readAll();
        } else if (socket.state() != QLocalSocket::ConnectedState) {
            break;
        } else if (!told && timer.elapsed() >= slowAfter) {
            told = true;
            slow();
        }
    }
    if (!reply.endsWith('\n'))
        return {LiveAnswer::NoAnswer, {}, {}};
    QByteArray scene;
    if (request.value("do") == "scene")
        takeText(&reply, "scene", &scene);
    return {LiveAnswer::Answered, QJsonDocument::fromJson(reply).object(), scene};
}
} // namespace

LiveSession::LiveSession(Backend *backend, QObject *parent) : QObject(parent), m_backend(backend) {
    m_server.setSocketOptions(QLocalServer::UserAccessOption);
    connect(&m_server, &QLocalServer::newConnection, this, &LiveSession::accept);
    connect(m_backend, &Backend::fileChanged, this, &LiveSession::listen);
    // After the drag's own step is made, not in the middle of making it.
    connect(m_backend, &Backend::dragEnded, this, &LiveSession::flush, Qt::QueuedConnection);
    listen();
}

LiveSession::~LiveSession() { m_server.close(); }

void LiveSession::setWindow(QObject *window) {
    m_window = window;
    if (!window)
        return;
    const QMetaObject *meta = window->metaObject();
    const int index = meta->indexOfProperty("sceneHolder");
    if (index >= 0 && meta->property(index).hasNotifySignal())
        connect(window, meta->property(index).notifySignal(), this,
                metaObject()->method(metaObject()->indexOfSlot("flushSoon()")), Qt::QueuedConnection);
}

// The socket is named after the file, so it moves when the file does. A
// scene never saved, or one another window has already, still gets one, by
// this program's number, for `session` to list.
void LiveSession::listen() {
    m_server.close();
    // Closing the listener leaves accepted connections alive. An edit
    // waiting for Open or Save As still belongs to the previous file.
    ++m_session;
    flush();
    const QString folder = sceneRuntimeFolder();
    if (folder.isEmpty())
        return;
    QString name = m_backend->filePath().isEmpty() ? QString() : sceneRuntimeFile(m_backend->filePath(), "sock");
    if (!name.isEmpty()) {
        QLocalSocket other;
        other.connectToServer(name);
        if (other.waitForConnected(200))
            name.clear();
    }
    if (name.isEmpty())
        name = QString("%1/window-%2-%3.sock").arg(folder).arg(QCoreApplication::applicationPid()).arg(quintptr(this), 0, 16);
    // What a window that died left behind.
    QLocalServer::removeServer(name);
    if (!m_server.listen(name))
        qWarning("Omablend can't be reached from the command line while this scene is open: %s", qPrintable(m_server.errorString()));
}

void LiveSession::accept() {
    while (QLocalSocket *socket = m_server.nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        // A long request can straddle a change of file too.
        const auto receive = [this, socket, session = m_session] { read(socket, session); };
        connect(socket, &QLocalSocket::readyRead, this, receive);
        receive();
    }
}

void LiveSession::read(QLocalSocket *socket, int session) {
    if (socket->bytesAvailable() > maxRequest) {
        socket->abort();
        return;
    }
    if (!socket->canReadLine())
        return;
    m_waiting << Waiting{socket, QJsonDocument::fromJson(socket->readLine()).object(), session};
    flush();
}

void LiveSession::flushSoon() { flush(); }

QString LiveSession::holder() const {
    if (m_backend->dragging())
        return "drag";
    return m_window ? m_window->property("sceneHolder").toString() : QString();
}

void LiveSession::flush() {
    for (int i = 0; i < m_waiting.size();) {
        const QString what = m_waiting[i].request.value("do").toString();
        const bool changes = what == "edit" || what == "take" || what == "select";
        const bool previous = m_waiting[i].session != m_session;
        if (!previous && changes && !holder().isEmpty()) {
            ++i;
            continue;
        }
        const Waiting next = m_waiting.takeAt(i);
        // Whoever asked may have given up while it waited.
        if (!next.socket || next.socket->state() != QLocalSocket::ConnectedState)
            continue;
        const QJsonObject reply = previous ? refusal("The window changed scenes before it could answer. Nothing was changed. Try again.")
                                           : answer(next.request);
        if (!previous && what == "scene" && m_backend->dirty()) {
            const AroundText around(reply, "scene");
            next.socket->write(around.before);
            const auto quote = [&](QByteArrayView piece) { return next.socket->write(quotedText(piece)) >= 0; };
            m_backend->sendScene(quote, QFileInfo(m_backend->filePath()).absolutePath());
            next.socket->write(around.after + '\n');
        } else {
            next.socket->write(line(reply));
        }
        next.socket->flush();
        next.socket->disconnectFromServer();
    }
}

QJsonObject LiveSession::answer(const QJsonObject &request) {
    const QString what = request.value("do").toString();
    if (what == "state")
        return state();
    // The scene itself is put in as it is sent, and only when it isn't what
    // the file says already.
    if (what == "scene")
        return m_backend->dirty() ? QJsonObject{{"ok", true}, {"dirty", true}, {"scene", ""}} : QJsonObject{{"ok", true}, {"dirty", false}};
    if (what == "take")
        return take(request);
    if (what == "edit")
        return edit(request);
    if (what == "select")
        return select(request);
    if (what == "picture")
        return picture(request);
    return refusal("The window doesn't know this request; it may be an older Omablend.");
}

QJsonObject LiveSession::edit(const QJsonObject &request) {
    const QJsonArray ops = request.value("ops").toArray();
    Backend copy;
    copy.keepNoHistory();
    copy.startFrom(*m_backend);
    QJsonArray results;
    QString error;
    int failedAt = -1;
    if (!applyOps(copy, ops, &results, &error, &failedAt)) {
        const QJsonValue op = failedAt >= 0 ? ops[failedAt].toObject().value("op") : QJsonValue();
        QJsonObject reply = refusal(error);
        reply.insert("failedAt", failedAt >= 0 ? QJsonValue(failedAt) : QJsonValue());
        reply.insert("op", op.isString() ? op : QJsonValue());
        return reply;
    }
    const bool clean = !m_backend->dirty() && !m_backend->filePath().isEmpty() && !m_backend->changedOnDisk();
    const QJsonObject changes = diffShort(diffScenes(SceneState::of(*m_backend), SceneState::of(copy)));
    if (const QString refused = refusedByRules(changes); !refused.isEmpty()) {
        QJsonObject reply = refusal(refused);
        reply.insert("rules", changes.value("rules"));
        return reply;
    }
    m_backend->takeFrom(copy, int(ops.size()));
    // Saving says nothing in the window, so the notice of the edit stays.
    const bool saved = clean && m_backend->save();
    QJsonObject reply{{"ok", true}, {"applied", int(ops.size())}, {"results", results}, {"objects", m_backend->count()}, {"saved", saved},
                      {"changes", changes},
                      {"warnings", QJsonArray::fromStringList(cutShort(m_backend->storedObjects()))}};
    if (saved && !m_backend->keptOld().isEmpty())
        reply.insert("keptOld", m_backend->keptOld());
    return reply;
}

QJsonObject LiveSession::take(const QJsonObject &request) {
    QJsonObject reply;
    OpenVariant variant;
    QString error;
    if (!openVariant(m_backend->filePath(), request.value("variant").toString(), &variant, &error))
        return refusal(error);
    reply.insert("ok", takeInWindow(variant, m_backend, {request.value("only").toArray(), request.value("prefer").toString()}, &reply));
    return reply;
}

QJsonObject LiveSession::select(const QJsonObject &request) {
    if (m_backend->editing())
        return refusal("The person is editing a mesh; the selection is theirs until they leave edit mode.");
    QList<int> ids;
    for (const QJsonValue &reference : request.value("objects").toArray()) {
        QString error;
        const int row = resolveObject(m_backend->storedObjects(), reference, &error);
        if (row < 0)
            return refusal(error);
        ids << m_backend->storedObjects()[row].id;
    }
    if (ids.isEmpty())
        m_backend->select(-1);
    else
        m_backend->selectObjects(ids);
    if (QObject *viewport = m_window && !ids.isEmpty() ? m_window->findChild<QObject *>("viewport") : nullptr)
        QMetaObject::invokeMethod(viewport, "frameSelected");
    return state();
}

QJsonObject LiveSession::picture(const QJsonObject &request) const {
    auto *window = qobject_cast<QQuickWindow *>(m_window.data());
    if (!window)
        return refusal("There is no window to take a picture of.");
    const QString file = request.value("file").toString();
    if (!m_backend->filePath().isEmpty() && sameSceneFile(file, m_backend->filePath()))
        return refusal("The picture would be written over the scene. Name another .png.");
    const QImage image = window->grabWindow();
    QSaveFile output(file);
    if (image.isNull() || !output.open(QIODevice::WriteOnly) || !image.save(&output, "PNG") || !output.commit())
        return refusal(QString("Could not write the picture to %1.").arg(file));
    return {{"ok", true}, {"png", file}, {"width", image.width()}, {"height", image.height()}};
}

QJsonObject LiveSession::state() const {
    const QVector<SceneObject> &objects = m_backend->storedObjects();
    QJsonArray selected;
    QJsonValue active;
    for (int row = 0; row < objects.size(); ++row) {
        const QJsonObject reference{{"index", row}, {"name", objects[row].name}};
        if (m_backend->isSelected(objects[row].id))
            selected << reference;
        if (objects[row].id == m_backend->selectedId())
            active = reference;
    }
    QJsonObject state{{"ok", true},
                      {"file", m_backend->filePath().isEmpty() ? QJsonValue() : QJsonValue(m_backend->filePath())},
                      {"unsaved", m_backend->dirty()},
                      {"objects", m_backend->count()},
                      {"selected", selected},
                      {"active", active},
                      {"frame", m_backend->currentFrame()},
                      {"busy", !holder().isEmpty()}};
    if (const QString with = holder(); !with.isEmpty())
        state.insert("busyWith", with);
    if (m_backend->editCurve()) {
        // Which of its points, as editCurve numbers them.
        QJsonArray points, handles;
        for (const QJsonValue &value : sorted(m_backend->elements().vertices.values())) {
            const int control = value.toInt();
            if (control % 3 == PointPart)
                points << control / 3;
            else
                handles << QJsonObject{{"point", control / 3}, {"handle", control % 3 == InPart ? "in" : "out"}};
        }
        state.insert("editing", QJsonObject{{"elements", "curve"}, {"points", points}, {"handles", handles}});
    } else if (m_backend->sculpting()) {
        state.insert("sculpting", true);
    } else if (m_backend->editing()) {
        // Which elements, by their numbers in the object's mesh: what "this
        // face" means when the person says it.
        const ElementSelection &elements = m_backend->elements();
        QJsonArray edges;
        for (const MeshEdge &edge : elements.edges)
            edges << QJsonArray{edge.a, edge.b};
        state.insert("editing", QJsonObject{{"elements", m_backend->elementMode()},
                                            {"vertices", sorted(elements.vertices.values())},
                                            {"edges", edges},
                                            {"faces", sorted(elements.faces.values())}});
    }
    if (const auto *orbit = m_window ? m_window->findChild<OrbitCamera *>("orbit") : nullptr) {
        QJsonObject view{{"position", numbers(orbit->position())},
                         {"rotation", numbers({float(orbit->property("pitch").toDouble()), float(orbit->property("yaw").toDouble()), 0})},
                         {"fov", orbit->fieldOfView()},
                         {"throughCamera", orbit->property("lookingThrough").toBool()}};
        // Without perspective, as many scene units as it shows from top to bottom.
        if (orbit->parallelHeight() > 0)
            view.insert("height", orbit->parallelHeight());
        if (const QObject *viewport = m_window->findChild<QObject *>("viewport"))
            view.insert("shading", viewport->property("viewMode").toString());
        state.insert("view", view);
    }
    return state;
}

LiveAnswer askWindow(const QString &scenePath, const QJsonObject &request, int waitMilliseconds, const std::function<void()> &slow,
                     int slowMilliseconds, const std::function<bool()> &givenUp) {
    const QString socket = sceneRuntimeFile(scenePath, "sock");
    if (socket.isEmpty() || !QFileInfo::exists(socket))
        return {};
    return ask(socket, request, waitMilliseconds, slow, slowMilliseconds, givenUp);
}

QString windowBusyWith(const QString &scenePath) {
    return askWindow(scenePath, {{"do", "state"}}, 2000).reply.value("busyWith").toString();
}

QString busyText(const QString &busyWith) {
    return busyWith == "drag"     ? QString("in the middle of a drag")
           : busyWith == "render" ? QString("rendering")
           : busyWith == "dialog" ? QString("showing a dialog that waits for them")
                                  : QString("busy");
}

QString noAnswerText(const QString &busyWith, int waitedMilliseconds) {
    const int seconds = (waitedMilliseconds + 500) / 1000;
    // Held, it was still waiting its turn, and the window drops a request
    // whose asker has gone.
    if (!busyWith.isEmpty())
        return QString("After %1 seconds the person's window is still %2, so the edit was not made. Try again shortly; "
                       "omablend session says when the window is free.")
            .arg(seconds)
            .arg(busyText(busyWith));
    return QString("The window that has the scene open gave no answer, so the edit may or may not have been made. Run "
                   "omablend describe to see before trying again.");
}

QVector<QJsonObject> openWindows() {
    QVector<QJsonObject> windows;
    const QDir folder(sceneRuntimeFolder());
    if (folder.path().isEmpty() || folder.path() == ".")
        return windows;
    for (const QFileInfo &socket : folder.entryInfoList({"*.sock"}, QDir::System | QDir::Files, QDir::Name)) {
        const LiveAnswer answer = ask(socket.absoluteFilePath(), {{"do", "state"}}, 2000);
        if (answer.status == LiveAnswer::Answered && answer.reply.value("ok").toBool())
            windows << answer.reply;
    }
    return windows;
}

bool openAsShown(Backend *backend, const QString &path, bool *inWindow) {
    if (inWindow)
        *inWindow = false;
    const LiveAnswer answer = askWindow(path, {{"do", "scene"}});
    if (answer.status == LiveAnswer::NoWindow)
        return backend->open(path);
    // The window accepted the connection. Falling back to disk on a lost
    // reply would let an edit bypass the window and its unsaved changes.
    if (!answer.reply.value("ok").toBool() || !answer.reply.value("dirty").isBool()) {
        const QString why = answer.reply.value("error").toString("The window did not answer. Try again shortly.");
        backend->setError(SceneError::ReadFailed, {QFileInfo(path).fileName(), why});
        return false;
    }
    if (inWindow)
        *inWindow = true;
    if (answer.reply.value("dirty").toBool())
        return backend->openData(answer.scene, path);
    // With nothing unsaved the file says the same, and reads as ever.
    return backend->open(path);
}
