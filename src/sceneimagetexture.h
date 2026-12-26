#pragma once

#include <QQuick3DTextureData>
#include <QString>

// An image a scene names, as texture data for a Qt Quick 3D Texture:
//   Texture { textureData: SceneImageTexture { source: path } }
// source is an absolute path or a builtin (see sceneimage.h); the image is
// read once for the run and shared by every object that names it. ok says
// whether there is an image to draw: a missing or unreadable file draws
// nothing, and status says why ("ok", "missing", "unreadable", "too
// large"; "" for no source).
//
// Its alpha is made opaque: a texture colours a surface, and doesn't cut holes
// in it unless it is told to (see SceneTexture::alpha). Then holes is true, and
// the alpha is kept.
class SceneImageTexture : public QQuick3DTextureData {
    Q_OBJECT
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(bool holes READ holes WRITE setHoles NOTIFY holesChanged)
    Q_PROPERTY(bool ok READ ok NOTIFY statusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)

public:
    explicit SceneImageTexture(QQuick3DObject *parent = nullptr) : QQuick3DTextureData(parent) {}

    QString source() const { return m_source; }
    void setSource(const QString &source);
    bool holes() const { return m_holes; }
    void setHoles(bool holes);
    bool ok() const { return m_status == "ok"; }
    QString status() const { return m_status; }

signals:
    void sourceChanged();
    void holesChanged();
    void statusChanged();

private:
    void read();

    QString m_source;
    bool m_holes = false;
    QString m_status;
};
