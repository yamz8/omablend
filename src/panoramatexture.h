#pragma once

#include <QQuick3DTextureData>
#include <QString>

// A panorama as a Qt Quick 3D Texture's data, as fine as the traced render
// reads one that is seen (PanoramaFile::maxSeenWidth) and as bright as the
// plain render has it, in half floats of linear light:
//   Texture { textureData: PanoramaTexture { source: path } }
// source is an image, or "sky:35" for the sky with its sun that high. What
// lights a scene is a cube of 256 a side, plenty for light but soft as a
// picture behind it. ok says whether there is one.
class PanoramaTexture : public QQuick3DTextureData {
    Q_OBJECT
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(bool ok READ ok NOTIFY sourceChanged)

public:
    explicit PanoramaTexture(QQuick3DObject *parent = nullptr) : QQuick3DTextureData(parent) {}

    QString source() const { return m_source; }
    void setSource(const QString &source);
    bool ok() const { return m_ok; }

signals:
    void sourceChanged();

private:
    QString m_source;
    bool m_ok = false;
};
