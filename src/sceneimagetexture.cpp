#include "sceneimagetexture.h"

#include "sceneimage.h"

void SceneImageTexture::setSource(const QString &source) {
    if (source == m_source)
        return;
    m_source = source;
    read();
    emit sourceChanged();
}

void SceneImageTexture::setHoles(bool holes) {
    if (holes == m_holes)
        return;
    m_holes = holes;
    if (!m_source.isEmpty())
        read();
    emit holesChanged();
}

void SceneImageTexture::read() {
    QString status;
    QImage image;
    if (!m_source.isEmpty()) {
        sceneimage::Status read;
        image = m_holes ? sceneimage::spread(m_source, &read) : sceneimage::load(m_source, &read);
        status = sceneimage::statusName(read);
    }
    if (image.isNull()) {
        // One white pixel rather than none, so a Texture still bound
        // to it while it changes has something to sample.
        image = QImage(1, 1, QImage::Format_RGBA8888);
        image.fill(Qt::white);
    }
    // Qt Quick 3D takes the rows bottom first, as OpenGL does: V runs up
    // the image.
    image = image.flipped(Qt::Vertical);
    QByteArray bytes(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes());
    if (!m_holes)
        for (qsizetype i = 3; i < bytes.size(); i += 4)
            bytes[i] = char(255);
    setSize(image.size());
    setFormat(RGBA8);
    setHasTransparency(m_holes);
    setTextureData(bytes);
    if (status != m_status) {
        m_status = status;
        emit statusChanged();
    }
}
