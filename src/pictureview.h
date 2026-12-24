#pragma once

#include <QColor>
#include <QMatrix3x3>
#include <QString>
#include <QVector3D>

// How a scene's light becomes a picture: the "exposure", "view" and
// "whiteBalance" of a scene file's render settings. The light itself, and the
// passes of a traced render, are as they were whatever these are.
//
// - exposure: stops, each doubling (or halving) the light, as a camera's.
// - filmic: light brighter than white rolls off towards it rather than
//   ending there. Up to 0.4 of full white nothing changes, so a colour in
//   ordinary light is the colour it was given and only the highlights ease:
//   1 is drawn as 0.7, and white is 16 times as bright as paper. The curve
//   is worked out for the brightest of the three channels and the others
//   keep their share of it, so a bright orange stays orange, and only very
//   bright light pales, as on film.
// - whiteBalance: the temperature of light, in kelvin, that comes out white.
//   6500 is daylight, and changes nothing. 3200 makes lamplight white, and
//   daylight blue.
//
// Not filmic is what a scene that says nothing has always had: the window and
// the plain render go straight on and end at white, and the traced render
// eases above 0.6 (see shown() in pathtrace.cpp).
struct PictureView {
    static constexpr double maxExposure = 10;
    static constexpr double neutral = 6500, coolest = 2000, warmest = 12000;
    double exposure = 0;
    bool filmic = false;
    double whiteBalance = neutral;

    // Whether anything is done to the light at all.
    bool isPlain() const { return exposure == 0 && !filmic && whiteBalance == neutral; }
    bool operator==(const PictureView &other) const {
        return exposure == other.exposure && filmic == other.filmic && whiteBalance == other.whiteBalance;
    }
    bool operator!=(const PictureView &other) const { return !(*this == other); }

    // What the light is multiplied by, exposure and white balance together:
    // linear Rec. 709 in and out.
    QMatrix3x3 balance() const;
    // The filmic curve and back: linear light to linear light, 0 to 16 and 0
    // to 1. pictureview.frag is the same for the window and the plain render.
    static constexpr float knee = 0.4f, white = 16.0f;
    static float eased(float light);
    static float unease(float shown);
    static QVector3D filmicOf(QVector3D light);
    // All of it, for one light and back. A plain view's ends at white.
    QVector3D shown(const QVector3D &light) const;
    QVector3D lightOf(const QVector3D &shown) const;
    // The colour that is drawn as this one: for what isn't lit, as the
    // background, and is to look as it was chosen.
    QColor before(const QColor &shown) const;
};

// "standard" and "filmic".
QString viewName(bool filmic);
bool viewFromName(const QString &name, bool *filmic);
