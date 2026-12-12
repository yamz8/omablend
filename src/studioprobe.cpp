#include "studioprobe.h"

#include <QByteArray>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace {
QVector3D mix(const QVector3D &a, const QVector3D &b, float t) { return a + (b - a) * t; }

float smoothstep(float low, float high, float x) {
    const float t = std::clamp((x - low) / (high - low), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

// A light spread over a cone: full within inner degrees of its middle,
// fading to nothing at outer.
float lobe(const QVector3D &direction, const QVector3D &middle, float inner, float outer) {
    const float along = QVector3D::dotProduct(direction, middle.normalized());
    return smoothstep(std::cos(qDegreesToRadians(outer)), std::cos(qDegreesToRadians(inner)), along);
}
} // namespace

StudioProbe::StudioProbe(QQuick3DObject *parent) : QQuick3DTextureData(parent) {
    QByteArray pixels(width * height * 4 * qsizetype(sizeof(float)), Qt::Uninitialized);
    auto *out = reinterpret_cast<float *>(pixels.data());
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const QVector3D light = radiance(direction(x, y));
            *out++ = light.x(), *out++ = light.y(), *out++ = light.z(), *out++ = 1;
        }
    }
    setSize({width, height});
    setFormat(RGBA32F);
    setHasTransparency(false);
    setTextureData(pixels);
}

QVector3D StudioProbe::direction(int x, int y) {
    const float around = float((x + 0.5) / width * 2 * M_PI);
    // Qt Quick 3D takes the first row of the data as the image's bottom.
    const float up = float(((y + 0.5) / height - 0.5) * M_PI);
    return {std::cos(up) * std::sin(around), std::sin(up), std::cos(up) * std::cos(around)};
}

QVector3D StudioProbe::radiance(const QVector3D &way) {
    const QVector3D d = way.normalized();
    const float up = d.y();
    // Linear greys: a ceiling of about 0.3, a horizon a little brighter,
    // and a floor that darkens toward straight down.
    const QVector3D ceiling(0.30f, 0.31f, 0.33f), horizon(0.45f, 0.45f, 0.46f);
    const QVector3D floorEdge(0.16f, 0.16f, 0.16f), floorMiddle(0.04f, 0.04f, 0.045f);
    QVector3D light = up >= 0 ? mix(horizon, ceiling, std::pow(up, 0.6f))
                              : mix(floorEdge, floorMiddle, std::pow(-up, 0.5f));
    // The key light high in front, a little warm, and a cooler fill low
    // behind on the other side; broad, as a softbox is.
    light += QVector3D(7.0f, 6.7f, 6.3f) * lobe(d, {0.5f, 0.8f, 0.6f}, 6, 28);
    light += QVector3D(0.9f, 0.95f, 1.0f) * lobe(d, {-0.7f, 0.3f, -0.6f}, 10, 45);
    return light;
}
