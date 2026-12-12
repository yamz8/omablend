#pragma once

#include <QQuick3DTextureData>
#include <QVector3D>

// The studio the material preview is lit by and that metal reflects, as a
// small panorama made in code, so it needs no file and no network and costs
// next to nothing to make: a bright ceiling fading to a soft horizon, a
// darker floor, one broad key light high in front and a dimmer fill
// opposite. Neutral greys, so it tints nothing and suits any theme.
//   SceneEnvironment { lightProbe: Texture { textureData: StudioProbe {} } }
//
// It is an equirectangular image in linear light, 32-bit floats: x goes once
// around, and y from straight down in the first row of the data to straight
// up in the last, as Qt Quick 3D reads a texture's rows bottom first.
class StudioProbe : public QQuick3DTextureData {
    Q_OBJECT

public:
    static constexpr int width = 128;
    static constexpr int height = 64;

    explicit StudioProbe(QQuick3DObject *parent = nullptr);

    // The light it gives from this way, in linear RGB, for tests and for
    // the image itself. direction needn't be of unit length.
    static QVector3D radiance(const QVector3D &direction);
    // The way the pixel at x, y looks, of unit length.
    static QVector3D direction(int x, int y);
};
