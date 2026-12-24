#pragma once

#include <QColor>
#include <QImage>
#include <QJsonObject>
#include <QString>
#include <QVector3D>
#include <QVector>
#include <optional>

#include "pictureview.h"

// How well exposed a finished render is, in numbers an agent can act on
// without looking: how much of it is blown out to white, how much is
// black, and how bright it is on average. The background (the render's
// own colour, or clear) is left out, and so is what glows: a lamp that is
// meant to be white is not a fault. What glows is told apart by a second
// picture of the same frame drawn with no emission (see render in cli.cpp);
// a pixel is blown out only if it is in both.
struct Exposure {
    // Shares of the pixels counted, 0 to 1.
    double blownOut = 0;
    double black = 0;
    // The mean brightness of the pixels counted, 0 (black) to 1 (white), as
    // the eye weighs the channels (Rec. 709) on the image's own values.
    double brightness = 0;
    // How bright its brightest twentieth is at least, on the same scale: what
    // tells a dark subject with light on it from one in the dark.
    double highlight = 0;
    // The share of the picture counted: what isn't background.
    double counted = 0;
    bool glowLeftOut = false;
    // The stops the picture was exposed by, and those that would suit it when
    // it isn't right as it is.
    double stops = 0;
    std::optional<double> better;

    // A pixel is blown out when all its channels are at least this: white,
    // or so near it that no shading is left. Black is at most blackLevel.
    static constexpr int blownLevel = 250;
    static constexpr int blackLevel = 5;
    // More than this share blown out is too bright. Renders lit as they
    // should be blow out 0.3% or less (specular highlights on shiny
    // objects); renders lit too strongly, 5% to 90%.
    static constexpr double tooBright = 0.02;
    // More than this share black, or a mean below dim, is too dark, unless
    // something in it is lit as it should be: a bright ring on black velvet
    // is no mistake, and a room whose brightest wall is a dark grey is.
    static constexpr double tooDark = 0.25;
    static constexpr double dim = 0.2;
    static constexpr double lit = 0.5;

    // "ok", "too bright" or "too dark".
    QString verdict() const;
    // One sentence on what to do, or nothing when it is fine.
    QString advice() const;
    // The line render prints, after the one that says where it wrote.
    QString line() const;
    QJsonObject toJson() const;

private:
    bool isDark() const { return counted > 0 && highlight < lit && (black > tooDark || brightness < dim); }
};

// Measures image, leaving out pixels of the background (exactly the
// background colour, or clear when transparent). withoutGlow, when given,
// is the same frame drawn with no emission: background is read from it, so
// a glow's halo over the background is left out too, and a pixel is blown
// out only when it is in both.
Exposure measureExposure(const QImage &image, const QColor &background, bool transparent,
                         const QImage &withoutGlow = {});

// The light in a picture that was made by view, but for its background and
// what glows: the view undone, from as many pixels as it takes to know. What
// was too bright for the picture comes back as white.
QVector<QVector3D> lightIn(const QImage &image, const QColor &background, bool transparent, const PictureView &view,
                           const QImage &withoutGlow = {});

// The exposure that suits such light, in stops, a view's other settings being
// as they are: as bright as it can be with next to nothing blown out, the
// brightest parts short of white and the whole not above middling. A dark
// thing with a bright rim keeps its rim, then, rather than being made grey. 0
// when there is no light to go by.
double bestExposure(const QVector<QVector3D> &light, const PictureView &view);
