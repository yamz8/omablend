#include "exposure.h"

#include <QtMath>
#include <algorithm>
#include <cmath>

namespace {
bool blown(QRgb pixel) {
    return std::min({qRed(pixel), qGreen(pixel), qBlue(pixel)}) >= Exposure::blownLevel;
}

// Shares to a hundredth of a percent, which is as fine as anyone reads.
double share(double value) { return std::round(value * 10000) / 10000; }

QString percent(double value) {
    if (value > 0 && value < 0.001)
        return "under 0.1%";
    return QString::number(value * 100, 'f', 1) + "%";
}
} // namespace

Exposure measureExposure(const QImage &image, const QColor &background, bool transparent, const QImage &withoutGlow) {
    Exposure result;
    if (image.isNull())
        return result;
    const QImage picture = image.convertToFormat(QImage::Format_ARGB32);
    const bool glow = !withoutGlow.isNull() && withoutGlow.size() == image.size();
    const QImage plain = glow ? withoutGlow.convertToFormat(QImage::Format_ARGB32) : picture;
    result.glowLeftOut = glow;
    const QRgb backdrop = background.rgb() | 0xff000000;
    qint64 counted = 0, blownOut = 0, black = 0;
    double luma = 0;
    for (int y = 0; y < picture.height(); ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(picture.constScanLine(y));
        const auto *plainRow = reinterpret_cast<const QRgb *>(plain.constScanLine(y));
        for (int x = 0; x < picture.width(); ++x) {
            const QRgb pixel = row[x], bare = plainRow[x];
            if (transparent ? qAlpha(bare) == 0 : (bare | 0xff000000) == backdrop)
                continue;
            ++counted;
            if (blown(pixel) && blown(bare))
                ++blownOut;
            if (std::max({qRed(pixel), qGreen(pixel), qBlue(pixel)}) <= Exposure::blackLevel)
                ++black;
            luma += 0.2126 * qRed(pixel) + 0.7152 * qGreen(pixel) + 0.0722 * qBlue(pixel);
        }
    }
    const qint64 all = qint64(picture.width()) * picture.height();
    result.counted = all ? share(double(counted) / all) : 0;
    if (counted) {
        result.blownOut = share(double(blownOut) / counted);
        result.black = share(double(black) / counted);
        result.brightness = std::round(luma / counted / 255 * 1000) / 1000;
    }
    return result;
}

QString Exposure::verdict() const {
    if (blownOut > tooBright)
        return "too bright";
    if (black > tooDark)
        return "too dark";
    return "ok";
}

QString Exposure::advice() const {
    const QString leftOut = glowLeftOut ? "the background and what glows" : "the background";
    if (blownOut > tooBright)
        return QString("Too bright: %1 of the picture (leaving out %2) is blown out to white; lower the strongest "
                       "lights, as the lights on a surface should add up to a brightness of about 1 (omablend skill, "
                       "\"Lighting that works the first time\"), or darken the surfaces that are white.")
            .arg(percent(blownOut), leftOut);
    if (black > tooDark)
        return QString("Too dark: %1 of the picture (leaving out %2) is black; raise the lights or turn them to "
                       "face what the camera sees (omablend skill, \"Lighting that works the first time\").")
            .arg(percent(black), leftOut);
    return {};
}

QString Exposure::line() const {
    if (counted == 0)
        return "Exposure: nothing but background in the picture.";
    return QString("Exposure: %1 blown out to white, %2 black, mean brightness %3 (over the %4 of the picture that "
                   "isn't background%5).")
        .arg(percent(blownOut), percent(black), QString::number(brightness, 'f', 2), percent(counted),
             glowLeftOut ? "; what glows is not counted as blown out" : "");
}

QJsonObject Exposure::toJson() const {
    const QString why = advice();
    return {{"blownOut", blownOut},
            {"black", black},
            {"brightness", brightness},
            {"counted", counted},
            {"glowLeftOut", glowLeftOut},
            {"verdict", verdict()},
            {"advice", why.isEmpty() ? QJsonValue() : QJsonValue(why)}};
}
