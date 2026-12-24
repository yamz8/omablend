#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
#include <QVariantList>
#include <memory>
#include <vector>

#include "variants.h"

// The variants of the window's scene, opened to be compared and taken from:
// what VariantsView.qml shows. While it is open it follows their files, as
// the agents that make them may still be at work.
class VariantBoard : public QObject {
    Q_OBJECT
    Q_PROPERTY(Backend *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // Each {"name", "note", "scene": its Backend, "taken", "items": what it
    // changed, as changeItems() has it, "count": how many in all}.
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

    Backend *scene() const { return m_scene; }
    void setScene(Backend *scene);
    const QVariantList &entries() const { return m_entries; }
    int more() const { return m_more; }
    QVector3D center() const { return m_center; }
    double radius() const { return m_radius; }

    // Opens the variants there are now and follows them; how many there are.
    Q_INVOKABLE int open();
    Q_INVOKABLE void close();
    // Takes one into the scene, or, with keys, only those objects of it.
    // prefer is as in TakeOptions. {"ok", "both": [names] of what both had
    // changed when it asks whose to go by, "rules": [ids] of those it would
    // break, "error": anything else, in English}.
    Q_INVOKABLE QVariantMap take(int index, const QStringList &keys, const QString &prefer);
    Q_INVOKABLE bool drop(int index);

signals:
    void sceneChanged();
    void entriesChanged();

private:
    using Opened = std::vector<std::shared_ptr<OpenVariant>>;
    void read();
    void watch();
    void letGo(Opened opened);

    Backend *m_scene = nullptr;
    Opened m_open;
    QVariantList m_entries;
    int m_more = 0;
    QVector3D m_center;
    double m_radius = 1;
    QFileSystemWatcher m_watcher;
    QTimer m_settle;
};
