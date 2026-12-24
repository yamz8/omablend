#include "panoramatexture.h"

#include <QFloat16>

#include "envprobe.h"

void PanoramaTexture::setSource(const QString &source) {
    if (source == m_source)
        return;
    m_source = source;
    QString error;
    Panorama panorama;
    float scale = 1;
    if (source.startsWith("sky:")) {
        // It is soft but for the sun's disc.
        panorama = SkyModel::Sky(source.mid(4).toDouble()).panorama(1024);
    } else if (!source.isEmpty()) {
        panorama = PanoramaFile::read(source, &error, PanoramaFile::maxSeenWidth);
        if (!panorama.isNull())
            scale = PanoramaFile::lightScale(panorama);
    }
    m_ok = !panorama.isNull();
    const int width = m_ok ? panorama.width : 1, height = m_ok ? panorama.height : 1;
    QByteArray bytes(qsizetype(width) * height * 4 * qsizetype(sizeof(qfloat16)), '\0');
    auto *out = reinterpret_cast<qfloat16 *>(bytes.data());
    // The rows bottom first, as Qt Quick 3D takes them. Half floats end at
    // 65504, and a sun in the picture may be brighter.
    for (int y = m_ok ? height - 1 : -1; y >= 0; --y)
        for (int x = 0; x < width; ++x, out += 4) {
            const QVector3D light = panorama.pixels[qsizetype(y) * width + x] * scale;
            for (int c = 0; c < 3; ++c)
                out[c] = qfloat16(qBound(0.0f, light[c], 65000.0f));
            out[3] = qfloat16(1.0f);
        }
    setSize({width, height});
    setFormat(RGBA16F);
    setHasTransparency(false);
    setTextureData(bytes);
    emit sourceChanged();
}
