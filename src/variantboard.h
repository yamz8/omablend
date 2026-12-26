#pragma once

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QThreadPool>
#include <QTimer>
#include <QVariantList>
#include <memory>
#include <vector>

#include "look.h"
#include "variants.h"

// The variants of the window's scene, opened to be compared and taken from:
// what VariantsView.qml shows. They are read on threads of their own, so the
// window goes on meanwhile, and each is there once it is read. While the
// board is open it follows their files, as the agents that make them may
// still be at work.
class VariantBoard : public QObject {
    Q_OBJECT
    Q_PROPERTY(Backend *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // Each {"name", "note", "ready": whether it is read, "scene": its Backend,
    // "items": what it changed, as changeItems() has it, "error": why it
    // can't be read, or empty}.
    Q_PROPERTY(QVariantList entries READ entries NOTIFY entriesChanged)
    // How many there are beyond those shown.
    Q_PROPERTY(int more READ more NOTIFY entriesChanged)
    // A sphere round the scene and all of them, to look at.
    Q_PROPERTY(QVector3D center READ center NOTIFY entriesChanged)
    Q_PROPERTY(double radius READ radius NOTIFY entriesChanged)

public:
    // As many as can be told apart beside each other.
    static constexpr int mostShown = 8;

    explicit VariantBoard(QObject *parent = nullptr);
    ~VariantBoard() override;

    Backend *scene() const { return m_scene; }
    void setScene(Backend *scene);
    const QVariantList &entries() const { return m_entries; }
    int more() const { return m_more; }
    QVector3D center() const { return m_center; }
    double radius() const { return m_radius; }

    // Lists the variants there are now, reads and follows them; how many.
    Q_INVOKABLE int open();
    Q_INVOKABLE void close();
    // Takes one into the scene, or, with keys, only those objects of it.
    // prefer is as in TakeOptions. {"ok", "both": [names] of what both had
    // changed when it asks whose to go by, "rules": [ids] of those it would
    // break, "error": anything else, in English}.
    Q_INVOKABLE QVariantMap take(int index, const QStringList &keys, const QString &prefer);

signals:
    void sceneChanged();
    void entriesChanged();

private:
    // What a thread makes of a variant's files.
    struct Read {
        OpenVariant variant;
        QVariantList items;
        LookBox box;
        QString error;
    };
    struct Shown {
        Variant variant;
        // The file as it was when it was last asked for, to read it again
        // only when it is another.
        QDateTime stamp;
        std::shared_ptr<const Read> read;
        std::shared_ptr<Backend> scene;
    };
    void list();
    void ask(const Variant &variant);
    void take(const QString &name, const QDateTime &stamp, const std::shared_ptr<const Read> &read);
    void tell();

    Backend *m_scene = nullptr;
    QMetaObject::Connection m_moved;
    bool m_following = false;
    std::vector<Shown> m_shown;
    QVariantList m_entries;
    int m_more = 0;
    LookBox m_sceneBox;
    QVector3D m_center;
    double m_radius = 1;
    QFileSystemWatcher m_watcher;
    QTimer m_settle;
    QThreadPool m_threads;
};
