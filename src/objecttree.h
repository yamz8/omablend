#pragma once

#include <QAbstractListModel>
#include <QPointer>
#include <QSet>
#include <QVector>

class Backend;

// The scene as the window's list shows it: the collections as folders, each
// with the collections and then the objects in it, and after them the
// objects in none. A folder that is closed shows nothing of what is in it.
// Which are closed is the window's own, not the scene's.
//
// A scene without collections is its objects in their order, and its rows
// come and go exactly as the Backend's. With collections the rows are made
// again once a change is done, and only those that differ come and go, so
// the list stays where it was scrolled to.
class ObjectTree : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(Backend *scene READ scene WRITE setScene NOTIFY sceneChanged)
    // Where the active object is, or the closed folder it is in; or -1.
    Q_PROPERTY(int activeRow READ activeRow NOTIFY activeRowChanged)

public:
    // Those of the Backend's roles the list shows, and these. A folder's itemKind is "collection",
    // its itemId -1, and its itemVisible what it says of itself.
    enum Role {
        DepthRole = Qt::UserRole + 1000,
        // The folder's own id, or that of the collection an object is in.
        KeyRole,
        OpenRole,
        // How many objects are in the folder, at any depth.
        CountRole,
        // Whether a collection it is in hides it.
        WithheldRole
    };

    using QAbstractListModel::QAbstractListModel;

    Backend *scene() const { return m_scene; }
    void setScene(Backend *scene);
    int activeRow() const { return m_activeRow; }

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    Q_INVOKABLE void toggle(const QString &key);
    // Opens a folder and those it is in, and gives its row, or -1.
    Q_INVOKABLE int reveal(const QString &key);
    // Selects the object after (1) or before (-1) the active one, in the
    // order shown and round the end.
    Q_INVOKABLE void step(int by);

signals:
    void sceneChanged();
    void activeRowChanged();

private:
    struct Entry {
        // An object's id, or -1 and the collection's.
        int id = -1;
        QString key;
        int depth = 0;
        bool operator==(const Entry &other) const { return id == other.id && key == other.key && depth == other.depth; }
    };
    QVector<Entry> entries() const;
    void place();
    void rebuild();
    void tell(int first, int last, const QList<int> &roles);
    void updateActive();

    QPointer<Backend> m_scene;
    // With no collections there are no entries: a row is the Backend's.
    bool m_flat = true;
    bool m_stale = false;
    QVector<Entry> m_entries;
    // By the Backend's row, the row here, or -1 in a closed folder.
    QVector<int> m_places;
    QHash<QString, int> m_counts;
    QSet<QString> m_closed;
    int m_activeRow = -1;
};
