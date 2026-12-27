#pragma once

#include <QJsonObject>
#include <QLocalServer>
#include <QObject>
#include <QPointer>
#include <QVector>
#include <functional>

class Backend;
class QLocalSocket;

// A person at the window and an agent on the command line, on one scene at
// once. While a window has a scene open it listens on a socket named after
// the file (see scenelock.h), and the commands go to it before the file:
// `edit` changes the scene in the window, as one step the person can undo,
// and the commands that read a scene read it as the window has it, unsaved
// work and all. `session` says what the person has selected and is looking
// at. Only this user's programs can reach the socket.
//
// A request is one line of JSON, and so is its answer:
//
//   {"do": "state"}                    what is open, selected and in view
//   {"do": "scene"}                    "scene", the file as it would be saved
//   {"do": "edit", "ops": [...]}       applyOps()'s result, "saved" with it
//   {"do": "take", "variant": "cosy", "only": [..], "prefer": ""}
//                                      takeVariant()'s result, "saved" with it
//   {"do": "select", "objects": [..]}  selects them, and brings them in view
//   {"do": "picture", "file": "x.png"} the window as the person sees it
//
// An edit is all or nothing, made on a copy of the scene, so one that fails
// never shows. It is saved at once when the window had nothing unsaved, so
// the file and the window stay the same; when it had, saving is left to the
// person. One that arrives in the middle of a drag, or while a dialog or a
// render holds the scene still, waits for its end; if the one who asked
// has gone by then, it is dropped. A change of file in the meantime
// refuses the request. The state says what holds the scene, "busyWith".
class LiveSession : public QObject {
    Q_OBJECT

public:
    explicit LiveSession(Backend *backend, QObject *parent = nullptr);
    ~LiveSession() override;

    // The window, for what only it knows: the view, and what holds the scene
    // still, if anything (its sceneHolder property: "dialog", "render" or "").
    void setWindow(QObject *window);
    // What {"do": "state"} answers.
    QJsonObject state() const;

private slots:
    // For a signal known only by name, the window's sceneHolderChanged.
    void flushSoon();

private:
    struct Waiting {
        QPointer<QLocalSocket> socket;
        QJsonObject request;
        int session;
    };
    void listen();
    void accept();
    void read(QLocalSocket *socket, int session);
    void flush();
    // "drag", "dialog", "render", or "" when nothing holds the scene.
    QString holder() const;
    QJsonObject answer(const QJsonObject &request);
    QJsonObject edit(const QJsonObject &request);
    QJsonObject take(const QJsonObject &request);
    QJsonObject select(const QJsonObject &request);
    QJsonObject picture(const QJsonObject &request) const;

    Backend *m_backend;
    QPointer<QObject> m_window;
    QLocalServer m_server;
    int m_session = 0;
    QVector<Waiting> m_waiting;
};

// The command line's side.

struct LiveAnswer {
    enum Status {
        NoWindow, // No window has the scene open; nothing was asked.
        Answered,
        NoAnswer, // It was asked, but didn't answer in time.
    };
    Status status = NoWindow;
    QJsonObject reply;
    QByteArray scene; // What "scene" answers with, which the reply has only as "".
};
// slow, if given, is called once when no answer has come in slowMilliseconds.
// givenUp, if given, is asked every so often: once it is true the asker goes,
// and a window that hadn't got to it yet drops the request.
LiveAnswer askWindow(const QString &scenePath, const QJsonObject &request, int waitMilliseconds = 10000,
                     const std::function<void()> &slow = {}, int slowMilliseconds = 2000,
                     const std::function<bool()> &givenUp = {});
// What holds the scene in the window that has it open, as its state's
// "busyWith": empty when nothing does, or when no window answers.
QString windowBusyWith(const QString &scenePath);
// That in words, for the end of "The person's window is ...".
QString busyText(const QString &busyWith);
// Why an edit got no answer in the time it waited: what held it, and whether
// it can have been made.
QString noAnswerText(const QString &busyWith, int waitedMilliseconds);
// The state of every window open now.
QVector<QJsonObject> openWindows();
// Opens the scene as the person has it: from the window that has it open, or
// else from the file. A window that accepts but doesn't answer is a
// failed read. inWindow, if given, says which. False as
// Backend::open() is, with the Backend's error set.
bool openAsShown(Backend *backend, const QString &path, bool *inWindow = nullptr);
