#include "sceneimagetexture.h"

#include <QHash>

#include "sceneimage.h"

void SceneImageTexture::setSource(const QString &source) {
    if (source == m_source)
        return;
    m_source = source;
    QString status;
    QImage image;
    if (!source.isEmpty()) {
        sceneimage::Status read;
        image = sceneimage::load(source, &read);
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
    for (qsizetype i = 3; i < bytes.size(); i += 4)
        bytes[i] = char(255);
    setSize(image.size());
    setFormat(RGBA8);
    setHasTransparency(false);
    setTextureData(bytes);
    emit sourceChanged();
    if (status != m_status) {
        m_status = status;
        emit statusChanged();
    }
}

void SharedImage::setSource(const QString &source) {
    if (source == m_source)
        return;
    m_source = source;
    find();
    emit sourceChanged();
}

void SharedImage::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange && data.sceneManager != m_scene) {
        m_scene = data.sceneManager;
        find();
    }
    QQuick3DObject::itemChange(change, data);
}

void SharedImage::find() {
    // All of it is the window's thread's. By the picture rather than its path:
    // one that is written anew is another, and a copy of a file is the same.
    static QHash<QPair<const void *, qint64>, std::weak_ptr<SceneImageTexture>> all;
    std::shared_ptr<SceneImageTexture> found;
    if (const QImage image = m_scene && !m_source.isEmpty() ? sceneimage::load(m_source) : QImage(); !image.isNull()) {
        std::weak_ptr<SceneImageTexture> &kept = all[{m_scene, image.cacheKey()}];
        found = kept.lock();
        if (!found) {
            // Let go of late, as a Texture may name it until its bindings are
            // through.
            found.reset(new SceneImageTexture, [](SceneImageTexture *gone) { gone->deleteLater(); });
            found->setSource(m_source);
            kept = found;
            all.removeIf([](const auto &one) { return one.value().expired(); });
        }
    }
    if (found == m_texture)
        return;
    const std::shared_ptr<SceneImageTexture> before = std::exchange(m_texture, found);
    emit textureChanged();
}
