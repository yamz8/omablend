#include "sceneimagetexture.h"

#include "sceneimage.h"

void SceneImageTexture::setSource(const QString &source) {
    if (source == m_source)
        return;
    m_source = source;
    read();
    emit sourceChanged();
}

void SceneImageTexture::setHoles(const QString &holes) {
    if (holes == m_holes)
        return;
    m_holes = holes;
    read();
    emit holesChanged();
}

void SceneImageTexture::setByAlpha(bool byAlpha) {
    if (byAlpha == m_byAlpha)
        return;
    m_byAlpha = byAlpha;
    if (!m_holes.isEmpty())
        read();
    emit holesChanged();
}

void SceneImageTexture::setGrey(bool grey) {
    if (grey == m_grey)
        return;
    m_grey = grey;
    if (!m_source.isEmpty())
        read();
    emit greyChanged();
}

void SceneImageTexture::read() {
    QString status;
    QImage image;
    bool holed = false;
    const bool own = m_byAlpha && m_holes == m_source;
    if (!m_source.isEmpty()) {
        sceneimage::Status read;
        image = own ? sceneimage::spread(m_source, &read) : sceneimage::load(m_source, &read);
        status = sceneimage::statusName(read);
        holed = own && !image.isNull();
    }
    if (!m_holes.isEmpty() && !own)
        if (const QImage both = sceneimage::withAlpha(image, sceneimage::load(m_holes), m_byAlpha ? 3 : 0); !both.isNull()) {
            image = both, holed = true;
            status = sceneimage::statusName(sceneimage::Status::Ok);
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
    QByteArray bytes;
    // Rows of one byte a pixel are only sure to be read right where they end
    // at a whole four.
    const bool grey = m_grey && !holed && image.width() % 4 == 0;
    if (grey) {
        bytes.resize(qsizetype(image.width()) * image.height());
        char *to = bytes.data();
        for (int y = 0; y < image.height(); ++y) {
            const uchar *line = image.constScanLine(y);
            for (int x = 0; x < image.width(); ++x)
                *to++ = char(line[4 * x]);
        }
    } else {
        bytes = QByteArray(reinterpret_cast<const char *>(image.constBits()), image.sizeInBytes());
        if (!holed)
            for (qsizetype i = 3; i < bytes.size(); i += 4)
                bytes[i] = char(255);
    }
    setSize(image.size());
    setFormat(grey ? R8 : RGBA8);
    setHasTransparency(holed);
    setTextureData(bytes);
    if (status != m_status) {
        m_status = status;
        emit statusChanged();
    }
}
