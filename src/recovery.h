#pragma once

#include <QDateTime>
#include <QLockFile>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <functional>
#include <memory>

class Backend;
class QThread;

// Unsaved work kept through a crash, a power cut or a logout. A few seconds
// after a change that isn't saved, a copy of the scene is written beside the
// others in $XDG_STATE_HOME/omablend/recovery, never to the scene's own file;
// saving, or choosing to discard the changes, takes it away again. Each
// window holds a lock on its copy, so a copy whose lock can be taken was left
// by a window that never got to end, and the next window offers it.
class Recovery : public QObject {
    Q_OBJECT

public:
    static constexpr int defaultDelay = 3000;

    explicit Recovery(Backend *backend, const QString &folder = defaultFolder(), int delay = defaultDelay,
                      QObject *parent = nullptr);
    // A window that ends as it should leaves nothing behind.
    ~Recovery() override;
    static QString defaultFolder();

    // The newest copy left behind: of this scene, or of any with no path.
    struct Found {
        QString copy; // Empty when there is none.
        QString file; // The scene's own file, empty if it never had one.
        QDateTime when;
    };
    Found find(const QString &scenePath) const;
    // Opens the scene with the copy's work as one unsaved step on top.
    bool restore(const Found &found);
    void discard(const Found &found);
    // Writes the copy now rather than in a few seconds, where there is unsaved
    // work, and calls `then` once it is on the disk: before what might end the program.
    void keepNow(const std::function<void()> &then);
    // Asks in the window (its recoveryDialog) about what find() has.
    void offer(QObject *window, const QString &scenePath);

private slots:
    void restoreChosen();
    void discardChosen();

private:
    void changed();
    void write();
    void written();
    void remove();

    Backend *m_backend;
    QString m_folder, m_copy;
    std::unique_ptr<QLockFile> m_lock;
    QTimer m_timer;
    QPointer<QThread> m_writing;
    QList<std::function<void()>> m_asked; // Who waits for a copy of the scene as it was when they asked.
    bool m_older = false; // The copy being written was begun before that.
    Found m_offered;
};
