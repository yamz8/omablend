#pragma once

#include <QHash>
#include <QLockFile>
#include <QMutex>
#include <QString>
#include <QTemporaryDir>
#include <QVector>
#include <memory>

struct SceneObject;

// Where the images of an imported model are until the scene is saved.
//
// A scene names its images by path, so an image out of a .glb has to be a
// file somewhere. Beside the scene is where it belongs, but a scene not saved
// yet has no place, and an edit that is refused, tried out or undone should
// leave nothing lying about. So an import puts them in a folder of the
// program's own, and saving copies the ones the scene still uses into
// "textures" beside its file, and has the scene name them there.
//
// The window keeps that folder beside its recovery copies, which name the
// images too, so work brought back after a crash still has them. A window
// that ends as it should takes it away again. The command line, which is done
// in a moment, uses a temporary folder.
class HeldImages {
public:
    HeldImages() = default;
    ~HeldImages();
    HeldImages(const HeldImages &) = delete;
    HeldImages &operator=(const HeldImages &) = delete;

    // $XDG_STATE_HOME/omablend/images, for the window.
    static QString defaultRoot();
    // Has the folder made in here, rather than among the temporary ones.
    void keepIn(const QString &root) { m_root = root; }
    // The folder, made when it is first asked for: empty, with the reason in
    // *why, when it can't be. Any thread may ask.
    QString folder(QString *why);
    // Whether the image at this path is one held, here or by a window.
    bool holds(const QString &path) const;

    // Copies the images held that these objects use to where the scene saved
    // at this path keeps its own, and returns the new path of each by its old
    // one. A file there with the same bytes is used, and one with others is
    // never written over: the new one is numbered. An image that has gone is
    // passed over, as any that is missing. *why is left empty, or says what
    // couldn't be written.
    QHash<QString, QString> settle(const QVector<SceneObject> &objects, const QString &scenePath, QString *why) const;

    // Takes away the folders that windows which crashed left behind: a week
    // old, and named by no recovery copy.
    static void clearOld(const QString &root, const QString &recoveryFolder, int days = 7);

private:
    QString m_root;
    mutable QMutex m_lock;
    QString m_folder;
    std::unique_ptr<QTemporaryDir> m_temporary;
    std::unique_ptr<QLockFile> m_mine;
};

// The folder a scene keeps its imported images in: "textures" beside it. A
// variant's are the scene's own, as the variant may be thrown away after its
// changes are taken.
QString texturesFolder(const QString &scenePath);

// These objects' textures with each path in the list replaced by its new one.
void movePaths(QVector<SceneObject> *objects, const QHash<QString, QString> &moved);
