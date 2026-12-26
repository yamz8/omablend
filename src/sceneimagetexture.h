#pragma once

#include <QQuick3DTextureData>
#include <QString>
#include <memory>

// A picture of a scene as a material wants it: which, and in what form.
struct PictureForm {
    // An absolute path or a builtin (see sceneimage.h).
    QString source;
    // The picture that says what of it is clear, "" for one that is solid all
    // over: by its alpha where byAlpha is true, and otherwise by being black
    // there. It may be the source itself.
    QString holes;
    bool byAlpha = false;
    // Only its red is read, so a quarter of the memory holds it.
    bool grey = false;

    bool operator==(const PictureForm &other) const {
        return source == other.source && holes == other.holes && byAlpha == other.byAlpha && grey == other.grey;
    }
};

// An image a scene names, as texture data for a Qt Quick 3D Texture:
//   Texture { textureData: SceneImageTexture { source: path } }
// source is an absolute path or a builtin (see sceneimage.h); the image is
// read once for the run and shared by every object that names it. ok says
// whether there is an image to draw: a missing or unreadable file draws
// nothing, and status says why ("ok", "missing", "unreadable", "too
// large"; "" for no source).
//
// Its alpha is made opaque: a texture colours a surface, and doesn't cut holes
// in it unless its form says so (see SceneTexture::alpha). One with holes and
// no source is white but for the holes, as the plain views draw it.
class SceneImageTexture : public QQuick3DTextureData {
    Q_OBJECT
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(bool ok READ ok NOTIFY statusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)

public:
    explicit SceneImageTexture(QQuick3DObject *parent = nullptr) : QQuick3DTextureData(parent) {}

    QString source() const { return m_form.source; }
    void setSource(const QString &source);
    void setForm(const PictureForm &form);
    bool ok() const { return m_status == "ok"; }
    QString status() const { return m_status; }

signals:
    void sourceChanged();
    void statusChanged();

private:
    PictureForm m_form;
    QString m_status;
};

// The same for a material, of which a scene has hundreds that name one image:
//   SharedImage { id: image; source: path }
//   Texture { textureData: image.texture }
// All in one scene that name an image in the same form get one
// SceneImageTexture, so it is in memory and on the graphics card once. Each
// scene has its own, as Qt Quick 3D ties what it draws with to the first scene
// that uses it. texture is null until this is in a scene, and where there is no
// image to draw.
class SharedImage : public QQuick3DObject {
    Q_OBJECT
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    // As in PictureForm.
    Q_PROPERTY(QString holes READ holes WRITE setHoles NOTIFY formChanged)
    Q_PROPERTY(bool byAlpha READ byAlpha WRITE setByAlpha NOTIFY formChanged)
    Q_PROPERTY(bool grey READ grey WRITE setGrey NOTIFY formChanged)
    Q_PROPERTY(QQuick3DTextureData *texture READ texture NOTIFY textureChanged)

public:
    explicit SharedImage(QQuick3DObject *parent = nullptr) : QQuick3DObject(parent) {}

    QString source() const { return m_form.source; }
    void setSource(const QString &source);
    QString holes() const { return m_form.holes; }
    void setHoles(const QString &holes);
    bool byAlpha() const { return m_form.byAlpha; }
    void setByAlpha(bool byAlpha);
    bool grey() const { return m_form.grey; }
    void setGrey(bool grey);
    QQuick3DTextureData *texture() const { return m_texture.get(); }

signals:
    void sourceChanged();
    void formChanged();
    void textureChanged();

protected:
    void itemChange(ItemChange change, const ItemChangeData &data) override;

private:
    void find();

    PictureForm m_form;
    const void *m_scene = nullptr;
    std::shared_ptr<SceneImageTexture> m_texture;
};
