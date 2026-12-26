#include "sceneimagetexture.h"

#include <QHash>

#include "sceneimage.h"

void SceneImageTexture::setSource(const QString &source) {
    PictureForm form = m_form;
    form.source = source;
    setForm(form);
}

void SceneImageTexture::setForm(const PictureForm &form) {
    if (form == m_form)
        return;
    const bool another = form.source != m_form.source;
    m_form = form;
    QString status;
    QImage image;
    bool holed = false;
    const bool own = m_form.byAlpha && m_form.holes == m_form.source;
    if (!m_form.source.isEmpty()) {
        sceneimage::Status read;
        image = own ? sceneimage::spread(m_form.source, &read) : sceneimage::load(m_form.source, &read);
        status = sceneimage::statusName(read);
        holed = own && !image.isNull();
    }
    if (!m_form.holes.isEmpty() && !own)
        if (const QImage both = sceneimage::withAlpha(image, sceneimage::load(m_form.holes), m_form.byAlpha ? 3 : 0); !both.isNull()) {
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
    const bool grey = m_form.grey && !holed && image.width() % 4 == 0;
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
    if (another)
        emit sourceChanged();
    if (status != m_status) {
        m_status = status;
        emit statusChanged();
    }
}

void SharedImage::setSource(const QString &source) {
    if (source == m_form.source)
        return;
    m_form.source = source;
    find();
    emit sourceChanged();
}

void SharedImage::setHoles(const QString &holes) {
    if (holes == m_form.holes)
        return;
    m_form.holes = holes;
    find();
    emit formChanged();
}

void SharedImage::setByAlpha(bool byAlpha) {
    if (byAlpha == m_form.byAlpha)
        return;
    m_form.byAlpha = byAlpha;
    // It says something of the holes alone.
    if (!m_form.holes.isEmpty())
        find();
    emit formChanged();
}

void SharedImage::setGrey(bool grey) {
    if (grey == m_form.grey)
        return;
    m_form.grey = grey;
    find();
    emit formChanged();
}

void SharedImage::itemChange(ItemChange change, const ItemChangeData &data) {
    if (change == ItemSceneChange && data.sceneManager != m_scene) {
        m_scene = data.sceneManager;
        find();
    }
    QQuick3DObject::itemChange(change, data);
}

namespace {
// A picture in one form, in one scene. By the pictures rather than their paths:
// one that is written anew is another, and a copy of a file is the same. The
// form is part of it, or one that is wanted for its grey would be handed to one
// that wants its colours.
struct Shared {
    const void *scene;
    qint64 image, holes;
    bool byAlpha, grey;

    bool operator==(const Shared &other) const {
        return scene == other.scene && image == other.image && holes == other.holes && byAlpha == other.byAlpha && grey == other.grey;
    }
};
size_t qHash(const Shared &one, size_t seed = 0) {
    return qHashMulti(seed, one.scene, one.image, one.holes, one.byAlpha, one.grey);
}
} // namespace

void SharedImage::find() {
    // All of it is the window's thread's.
    static QHash<Shared, std::weak_ptr<SceneImageTexture>> all;
    std::shared_ptr<SceneImageTexture> found;
    const auto read = [this](const QString &path) { return m_scene && !path.isEmpty() ? sceneimage::load(path) : QImage(); };
    const QImage image = read(m_form.source), holes = read(m_form.holes);
    if (!image.isNull() || !holes.isNull()) {
        std::weak_ptr<SceneImageTexture> &kept = all[{m_scene, image.isNull() ? 0 : image.cacheKey(), holes.isNull() ? 0 : holes.cacheKey(),
                                                      !holes.isNull() && m_form.byAlpha, m_form.grey}];
        found = kept.lock();
        if (!found) {
            // Let go of late, as a Texture may name it until its bindings are
            // through.
            found.reset(new SceneImageTexture, [](SceneImageTexture *gone) { gone->deleteLater(); });
            found->setForm(m_form);
            kept = found;
            all.removeIf([](const auto &one) { return one.value().expired(); });
        }
    }
    if (found == m_texture)
        return;
    const std::shared_ptr<SceneImageTexture> before = std::exchange(m_texture, found);
    emit textureChanged();
}
