#include "panoramatexture.h"

#include <QFloat16>
#include <algorithm>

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
    // The rows bottom first, as Qt Quick 3D takes them, and a row at a time, as
    // the processor turns many numbers into halves at once. Half floats end
    // at 65504, and a sun in the picture may be brighter.
    QVector<float> row(qsizetype(width) * 4, 1.0f);
    for (int y = m_ok ? height - 1 : -1; y >= 0; --y, out += row.size()) {
        const QVector3D *from = panorama.pixels.constData() + qsizetype(y) * width;
        float *to = row.data();
        for (int x = 0; x < width; ++x, ++from, to += 4)
            to[0] = std::min(from->x() * scale, 65000.0f), to[1] = std::min(from->y() * scale, 65000.0f), to[2] = std::min(from->z() * scale, 65000.0f);
        qFloatToFloat16(out, row.constData(), row.size());
    }
    setSize({width, height});
    setFormat(RGBA16F);
    setHasTransparency(false);
    setTextureData(bytes);
    emit sourceChanged();
}
