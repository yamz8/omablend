#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QVariantMap>
#include <atomic>
#include <functional>
#include <memory>

#include "backend.h"

class QThread;

// Letting things fall, or be cloth, from the window: the simulate, drape and
// cloth operations as `omablend edit` has them (see sceneops.h), done to a copy
// of the scene on a thread of its own, so the window and agents go on
// meanwhile.
//
// What comes of it is laid into the scene as it is by then, as one undo step:
// what was changed beside it stays. It is all of it or nothing. When something
// that falls was itself moved, reshaped or keyed meanwhile the result is
// dropped, whoever did it; when only what it lands on or the timing changed it
// goes in and `stale` says so. While something keeps the scene as it is (a
// drag, editing a mesh, a render) the result waits.
class FallJob : public QObject {
    Q_OBJECT
    Q_PROPERTY(Backend *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // "": nothing; "working"; "waiting", with a result that can't go in yet;
    // "done"; "failed", which `trouble` tells about; "dropped", as what falls
    // was changed.
    Q_PROPERTY(QString state READ state NOTIFY changed)
    Q_PROPERTY(double progress READ progress NOTIFY progressChanged)
    // Which of "simulate", "drape" and "cloth" it is or was.
    Q_PROPERTY(QString kind READ kind NOTIFY changed)
    // The operation's own result, once done.
    Q_PROPERTY(QVariantMap result READ result NOTIFY changed)
    // Why it failed: {"kind", "names", "text"}, the last in English; or, when
    // dropped, the names of what was changed.
    Q_PROPERTY(QVariantMap trouble READ trouble NOTIFY changed)
    Q_PROPERTY(bool stale READ stale NOTIFY changed)
    // Set by the window while something in it keeps the scene as it is.
    Q_PROPERTY(bool held READ held WRITE setHeld NOTIFY heldChanged)

public:
    // Told before the work begins, with what is to be called once whatever
    // it wants done first is: keeping a copy of unsaved work, as running out
    // of memory on the thread can end the program.
    using Before = std::function<void(const std::function<void()> &then)>;
    explicit FallJob(QObject *parent = nullptr);
    ~FallJob() override;
    Backend *scene() const { return m_backend; }
    void setScene(Backend *backend);
    void setBefore(const Before &before) { m_before = before; }

    QString state() const { return m_state; }
    double progress() const { return m_progress; }
    QString kind() const { return m_op.value("op").toString(); }
    QVariantMap result() const { return m_result; }
    QVariantMap trouble() const { return m_trouble; }
    bool stale() const { return m_stale; }
    bool held() const { return m_held; }
    void setHeld(bool held);

    // One operation, its objects by their lasting ids ("#..."). False when one
    // is at work already.
    bool start(const QJsonObject &op);
    // From the window's choices: "kind", "ids", and what else the kind takes:
    // "made", "from", "to", "still" or "over" (ids; everything seen without it),
    // "pins" ("edge", "corners" or a list of points), "wind", "detail".
    Q_INVOKABLE bool begin(const QVariantMap &choices);
    // The scene stays as it is; nothing was done to it yet.
    Q_INVOKABLE void stop();
    // The same once more, with the scene as it is now.
    Q_INVOKABLE bool again();
    Q_INVOKABLE void dismiss();

    // Tests: called on the thread at each step with how far it is.
    std::function<void(double)> onStep;

signals:
    void sceneChanged();
    void changed();
    void progressChanged();
    void heldChanged();

private:
    // What the thread and the window both hold on to.
    struct Shared;

    void work();
    void finished();
    void layIn();
    void leave(const QString &state);
    void followScene();

    Backend *m_backend = nullptr;
    Before m_before;
    QString m_state;
    double m_progress = 0;
    QJsonObject m_op;
    QVariantMap m_choices, m_result, m_trouble;
    bool m_stale = false, m_held = false;
    int m_scene = 0; // Which scene it is about; see Backend::sceneNumber().
    std::shared_ptr<Shared> m_shared;
    QList<QThread *> m_threads;
};
