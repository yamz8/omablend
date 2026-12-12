#pragma once

#include <QAbstractListModel>
#include <QColor>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include <QVector3D>
#include <QVector>

// One object in the scene. Rotation is Euler angles in degrees, applied the
// way Qt Quick 3D's Node.eulerRotation and QQuaternion::fromEulerAngles(x, y, z)
// apply them. The scene is Y up, and a primitive at scale 1 is one unit across.
struct SceneObject {
    int id = 0;
    QString name;
    QString kind; // One of meshKinds().
    QVector3D position;
    QVector3D rotation;
    QVector3D scale{1, 1, 1};
    QColor color{"#b8bcc4"};

    bool operator==(const SceneObject &other) const {
        return id == other.id && name == other.name && kind == other.kind && position == other.position
            && rotation == other.rotation && scale == other.scale && color == other.color;
    }
};

// What was wrong with the last file action, kept as a kind and its arguments
// rather than a sentence, so Backend::error() builds the sentence in the
// language of whoever reads it, even after a language switch.
struct SceneError {
    enum Kind {
        None,
        NoFile,          // Saving a scene that has no file yet.
        ReadFailed,      // file, the system's reason
        NotJson,         // file, the parser's reason
        NotAScene,       // file
        NewerVersion,    // file
        UnknownKind,     // file, object number, kind
        BadField,        // file, object number, field
        SaveFailed,      // file, the system's reason
        ExportFailed,    // file, the system's reason
        ExportOverScene, // file
        NoDialog,
        DialogFailed,    // the system's reason
    };
    Kind kind = None;
    QStringList args;
};

class FilePicker;

// The scene: a list model of its objects for QML (`model: backend`), the
// selection, undo, and the file it is saved in. Everything QML shows is a
// role or a property with a NOTIFY signal.
class Backend : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // The selected object's id, or -1. One object is selected at a time.
    Q_PROPERTY(int selectedId READ selectedId NOTIFY selectionChanged)
    // The selected object as a map (id, name, kind, position, rotation, scale,
    // color), empty with nothing selected. It notifies when the selection
    // moves and when the selected object changes.
    Q_PROPERTY(QVariantMap selected READ selected NOTIFY selectedChanged)
    Q_PROPERTY(QStringList kinds READ kinds CONSTANT)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY undoChanged)
    // Whether the scene differs from what was last saved or opened.
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    // The scene's file, empty for one never saved, and its name alone.
    Q_PROPERTY(QString filePath READ filePath NOTIFY fileChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY fileChanged)
    // What went wrong with the last file action, in the user's language, or
    // empty. The window shows it.
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    enum Role { IdRole = Qt::UserRole + 1, NameRole, KindRole, PositionRole, RotationRole, ScaleRole, ColorRole, SelectedRole };

    // Without a picker the choose* actions finish as not ok with an error,
    // so a test can never open a real dialog by accident; the app passes a
    // PortalFilePicker, and tests a fake. The picker isn't taken over.
    explicit Backend(QObject *parent = nullptr);
    explicit Backend(FilePicker *picker, QObject *parent = nullptr);

    // Roles: itemId, itemName, itemKind, itemPosition, itemRotation,
    // itemScale, itemColor, itemSelected. Prefixed so a delegate's required
    // properties never shadow a Node's own position, rotation, and scale.
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_objects.size()); }
    int selectedId() const { return m_selectedId; }
    QVariantMap selected() const;
    QStringList kinds() const;
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    bool dirty() const { return m_dirty; }
    QString filePath() const { return m_filePath; }
    QString fileName() const;
    QString error() const;
    // The error as stored, for the command line and tests.
    SceneError errorKind() const { return m_error; }
    const QVector<SceneObject> &objects() const { return m_objects; }

    // Objects. Each call that changes the scene is one undo step. add() names
    // the object after its kind ("Cube", "Cube 2"), selects it, and returns
    // its id, or -1 for a kind that doesn't exist. duplicate() returns the
    // copy's id, selected and nudged aside so it is visible.
    Q_INVOKABLE int add(const QString &kind, const QVector3D &position = {});
    Q_INVOKABLE int duplicate(int id);
    Q_INVOKABLE void remove(int id);
    Q_INVOKABLE void rename(int id, const QString &name);
    Q_INVOKABLE void setColor(int id, const QColor &color);
    Q_INVOKABLE void setTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale);
    // The object as the map `selected` gives, empty for an unknown id.
    Q_INVOKABLE QVariantMap get(int id) const;

    // A transform being dragged out in the viewport: previewTransform() shows
    // it live without an undo step, any number of times; commitTransform()
    // then makes the whole drag one undo step, and cancelTransform() puts the
    // object back where the drag started.
    Q_INVOKABLE void previewTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale);
    Q_INVOKABLE void commitTransform(int id);
    Q_INVOKABLE void cancelTransform(int id);

    // Selection, which is not part of undo. select(-1) clears it. The next
    // and previous ones walk the list and wrap around.
    Q_INVOKABLE void select(int id);
    Q_INVOKABLE void selectNext();
    Q_INVOKABLE void selectPrevious();

    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();

    // Files. Each returns whether it worked and sets `error` when it didn't.
    // save() fails for a scene with no file yet; the window then asks for one
    // with chooseSaveAs().
    Q_INVOKABLE void newScene();
    Q_INVOKABLE bool open(const QString &path);
    Q_INVOKABLE bool save();
    Q_INVOKABLE bool saveAs(const QString &path);
    Q_INVOKABLE bool exportObj(const QString &path);

    // The same through the desktop's file dialog, which answers later:
    // finished() carries which action it was ("open", "save", "export") and
    // whether it worked; a dialog the user dismissed finishes as not ok with
    // no error.
    Q_INVOKABLE void chooseOpen();
    Q_INVOKABLE void chooseSaveAs();
    Q_INVOKABLE void chooseExportObj();

signals:
    void countChanged();
    void selectionChanged();
    void selectedChanged();
    void undoChanged();
    void dirtyChanged();
    void fileChanged();
    void errorChanged();
    void finished(const QString &action, bool ok);

private:
    // The scene as an undo step keeps it: the objects, and the selection as a
    // hint for where it lands, since selection itself isn't undone.
    struct Snapshot {
        QVector<SceneObject> objects;
        int selectedId = -1;
    };

    int rowOf(int id) const;
    QVariantMap toMap(const SceneObject &object) const;
    void changed(int row);
    QString freshName(const QString &kind) const;
    void insert(int row, const SceneObject &object);
    Snapshot snapshot() const;
    void record(const Snapshot &before);
    void finishDrag();
    void restore(const Snapshot &target);
    void replaceAll(const QVector<SceneObject> &objects);
    void updateDirty();
    void setFilePath(const QString &path);
    void setError(SceneError::Kind kind, const QStringList &args = {});
    void clearError();
    void choose(const QString &action);
    void chosen(const QUrl &url);
    void canceled();
    void dialogFailed(const QString &detail);
    QString dialogFolder() const;

    QVector<SceneObject> m_objects;
    int m_selectedId = -1;
    int m_nextId = 1;

    QVector<Snapshot> m_undo;
    QVector<Snapshot> m_redo;
    // The object being dragged, or -1, and the scene from before the drag.
    int m_dragId = -1;
    Snapshot m_dragStart;

    // The file's bytes as last saved or opened, to tell dirty by content.
    QByteArray m_saved;
    bool m_dirty = false;
    QString m_filePath;
    SceneError m_error;

    QPointer<FilePicker> m_picker;
    // The choose* action waiting on the dialog, or empty.
    QString m_pendingAction;
};
