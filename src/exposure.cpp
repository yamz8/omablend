#include "exposure.h"

#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>

namespace {
bool blown(QRgb pixel) {
    return std::min({qRed(pixel), qGreen(pixel), qBlue(pixel)}) >= Exposure::blownLevel;
}

// 1.7, 24 or 190: as many digits as anyone would set a light by.
QString timesText(double times) {
    const double step = times < 10 ? 0.1 : times < 100 ? 1 : std::pow(10, std::floor(std::log10(times)) - 1);
    return QString::number(std::round(times / step) * step);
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
    // How many pixels are how bright, in thousandths.
    std::array<qint64, 1001> levels{};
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
            const double weighed = 0.2126 * qRed(pixel) + 0.7152 * qGreen(pixel) + 0.0722 * qBlue(pixel);
            luma += weighed;
            ++levels[size_t(std::lround(std::min(1.0, weighed / 255) * 1000))];
        }
    }
    const qint64 all = qint64(picture.width()) * picture.height();
    result.counted = all ? share(double(counted) / all) : 0;
    if (counted) {
        result.blownOut = share(double(blownOut) / counted);
        result.black = share(double(black) / counted);
        result.brightness = std::round(luma / counted / 255 * 1000) / 1000;
        qint64 above = 0;
        int level = 1000;
        while (level > 0 && (above += levels[size_t(level)]) * 20 < counted)
            --level;
        result.highlight = level / 1000.0;
    }
    return result;
}

namespace {
constexpr qsizetype enough = 20000; // Pixels to go by.

double encoded(double c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055; }
double decoded(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

// Whether light exposed so is no brighter than it should be.
bool within(const QVector<QVector3D> &light, const PictureView &view) {
    constexpr double middling = 0.46, nearWhite = 0.88, blownShare = 0.005;
    QVector<float> brightness;
    brightness.reserve(light.size());
    double sum = 0;
    qsizetype blownOut = 0;
    for (const QVector3D &one : light) {
        const QVector3D seen = view.shown(one);
        const double r = encoded(seen.x()), g = encoded(seen.y()), b = encoded(seen.z());
        const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        blownOut += std::min({r, g, b}) * 255 >= Exposure::blownLevel;
        sum += luma;
        brightness << float(luma);
    }
    const auto high = brightness.begin() + (brightness.size() - 1) * 95 / 100;
    std::nth_element(brightness.begin(), high, brightness.end());
    return sum <= middling * light.size() && *high <= nearWhite && blownOut <= blownShare * light.size();
}
} // namespace

QVector<QVector3D> lightIn(const QImage &image, const QColor &background, bool transparent, const PictureView &view,
                           const QImage &withoutGlow) {
    QVector<QVector3D> light;
    if (image.isNull())
        return light;
    const QImage &whole = withoutGlow.size() == image.size() ? withoutGlow : image;
    const QImage picture = whole.convertToFormat(QImage::Format_ARGB32);
    const QRgb backdrop = background.rgb() | 0xff000000;
    const qsizetype all = qsizetype(picture.width()) * picture.height(), step = std::max<qsizetype>(1, all / enough);
    for (qsizetype i = 0; i < all; i += step) {
        const QRgb pixel = reinterpret_cast<const QRgb *>(picture.constScanLine(int(i / picture.width())))[i % picture.width()];
        if (transparent ? qAlpha(pixel) == 0 : (pixel | 0xff000000) == backdrop)
            continue;
        light << view.lightOf({float(decoded(qRed(pixel) / 255.0)), float(decoded(qGreen(pixel) / 255.0)), float(decoded(qBlue(pixel) / 255.0))});
    }
    return light;
}

double bestExposure(const QVector<QVector3D> &light, const PictureView &view) {
    const bool any = std::any_of(light.cbegin(), light.cend(), [](const QVector3D &one) { return std::max({one.x(), one.y(), one.z()}) > 1e-5f; });
    if (!any)
        return 0;
    PictureView tried = view;
    double low = -PictureView::maxExposure, high = PictureView::maxExposure;
    while (high - low > 0.02) {
        tried.exposure = (low + high) / 2;
        (within(light, tried) ? low : high) = tried.exposure;
    }
    // A tenth of a stop is as fine as anyone sees.
    return std::floor(low * 10 + 0.5) / 10;
}

QString Exposure::verdict() const {
    if (blownOut > tooBright)
        return "too bright";
    if (isDark())
        return "too dark";
    return "ok";
}

QString Exposure::advice() const {
    const QString leftOut = glowLeftOut ? "the background and what glows" : "the background";
    const auto operation = [this] { return QString("{\"op\": \"scene\", \"exposure\": %1}").arg(*better); };
    const QString lighting = "(omablend skill, \"Lighting that works the first time\")";
    if (blownOut > tooBright) {
        const QString found = QString("Too bright: %1 of the picture (leaving out %2) is blown out to white. ").arg(percent(blownOut), leftOut);
        const QString lights = "lower the strongest lights, as the lights on a surface should add up to a brightness of about 1 " + lighting;
        if (better && *better < stops)
            return found + QString("An exposure of %1 stops would put it right: %2; or %3.").arg(QString::number(*better), operation(), lights);
        return found + QString("To put it right, %1, or darken the surfaces that are white.").arg(lights);
    }
    if (!isDark())
        return {};
    const QString found = QString("Too dark: the mean brightness is %1 and nineteen twentieths of the picture (leaving out %2) are darker than %3, "
                                  "where a well lit one has a mean of 0.3 to 0.6. ")
                              .arg(QString::number(brightness, 'f', 2), leftOut, QString::number(highlight, 'f', 2));
    if (better && *better > stops + 0.2)
        return found + QString("An exposure of %1 stops would put it right: %2; or make the lights %3 times as strong.")
                           .arg(QString::number(*better), operation(), timesText(std::exp2(*better - stops)));
    // Black, or lit in one small place that would burn out.
    return found + "Exposure alone won't help: raise the lights that are weak, add one, or turn them to face what the camera sees " + lighting + ".";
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
            {"highlight", highlight},
            {"counted", counted},
            {"glowLeftOut", glowLeftOut},
            {"stops", stops},
            {"recommendedStops", better ? QJsonValue(*better) : QJsonValue()},
            {"verdict", verdict()},
            {"advice", why.isEmpty() ? QJsonValue() : QJsonValue(why)}};
}
