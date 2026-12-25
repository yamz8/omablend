#include "pictureview.h"

#include <QMatrix4x4>
#include <algorithm>
#include <cmath>

namespace {
float toLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
float toSrgb(float c) { return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1 / 2.4f) - 0.055f; }

QMatrix4x4 rows(const float (&m)[9]) { return QMatrix4x4(m[0], m[1], m[2], 0, m[3], m[4], m[5], 0, m[6], m[7], m[8], 0, 0, 0, 0, 1); }

// The colour of a glowing body at a temperature, as X, Y and Z with Y of 1
// (Kim and others' fit of the Planckian locus, good from 1667 to 25000 K).
QVector3D glowing(double kelvin) {
    const double t = 1000 / kelvin;
    const double x = kelvin <= 4000 ? ((-0.2661239 * t - 0.2343589) * t + 0.8776956) * t + 0.179910
                                    : ((-3.0258469 * t + 2.1070379) * t + 0.2226347) * t + 0.240390;
    const double y = kelvin <= 2222   ? ((-1.1063814 * x - 1.34811020) * x + 2.18555832) * x - 0.20219683
                     : kelvin <= 4000 ? ((-0.9549476 * x - 1.37418593) * x + 2.09137015) * x - 0.16748867
                                      : ((3.0817580 * x - 5.87338670) * x + 3.75112997) * x - 0.37001483;
    return QVector3D(float(x / y), 1, float((1 - x - y) / y));
}

// How far a colour pales as its brightest channel is brought down.
float paling(float light, float eased) { return 1 - 1 / (0.15f * (light - eased) + 1); }

float brightest(const QVector3D &v) { return std::max({v.x(), v.y(), v.z()}); }
} // namespace

QMatrix3x3 PictureView::balance() const {
    QMatrix4x4 all;
    if (whiteBalance != neutral) {
        // Bradford's adaptation: each of three cone-like channels is scaled by
        // what takes the one white to the other.
        const QMatrix4x4 toXyz = rows({0.4123908f, 0.3575843f, 0.1804808f, 0.2126390f, 0.7151687f, 0.0721923f, 0.0193308f, 0.1191948f, 0.9505322f});
        const QMatrix4x4 cones = rows({0.8951f, 0.2664f, -0.1614f, -0.7502f, 1.7135f, 0.0367f, 0.0389f, -0.0685f, 1.0296f});
        const QVector3D from = cones.map(glowing(whiteBalance)), to = cones.map(glowing(neutral));
        QMatrix4x4 scaled;
        scaled.scale(to / from);
        all = (cones * toXyz).inverted() * scaled * cones * toXyz;
    }
    const float gain = float(std::exp2(exposure));
    QMatrix3x3 result;
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            result(row, column) = all(row, column) * gain;
    return result;
}

float PictureView::eased(float light) {
    if (light <= knee)
        return light;
    const float past = (std::min(light, white) - knee) / (1 - knee), most = (white - knee) / (1 - knee);
    return knee + (1 - knee) * past * (1 + past / (most * most)) / (1 + past);
}

float PictureView::unease(float shown) {
    if (shown <= knee)
        return shown;
    // The curve's quadratic, solved for how far past the knee it was.
    const float eased = (std::min(shown, 1.0f) - knee) / (1 - knee), most = (white - knee) / (1 - knee), a = 1 / (most * most);
    const float past = (eased - 1 + std::sqrt((1 - eased) * (1 - eased) + 4 * a * eased)) / (2 * a);
    return knee + (1 - knee) * past;
}

QVector3D PictureView::filmicOf(QVector3D light) {
    light = QVector3D(std::max(0.0f, light.x()), std::max(0.0f, light.y()), std::max(0.0f, light.z()));
    const float most = brightest(light);
    if (most <= knee)
        return light;
    const float peak = eased(most), pale = paling(most, peak);
    return light * (peak / most) * (1 - pale) + QVector3D(peak, peak, peak) * pale;
}

QVector3D PictureView::shown(const QVector3D &light) const {
    const QMatrix3x3 m = balance();
    QVector3D out;
    for (int i = 0; i < 3; ++i)
        out[i] = m(i, 0) * light.x() + m(i, 1) * light.y() + m(i, 2) * light.z();
    if (filmic)
        out = filmicOf(out);
    for (int i = 0; i < 3; ++i)
        out[i] = std::clamp(out[i], 0.0f, 1.0f);
    return out;
}

QVector3D PictureView::lightOf(const QVector3D &shown) const {
    QVector3D light = shown;
    const float peak = brightest(shown);
    if (filmic && peak > knee) {
        const float most = unease(peak), pale = paling(most, eased(most));
        light = (shown - QVector3D(peak, peak, peak) * pale) / (1 - pale) * (most / peak);
    }
    const QMatrix3x3 m = balance();
    QMatrix4x4 back;
    for (int row = 0; row < 3; ++row)
        for (int column = 0; column < 3; ++column)
            back(row, column) = m(row, column);
    light = back.inverted().map(light);
    return QVector3D(std::max(0.0f, light.x()), std::max(0.0f, light.y()), std::max(0.0f, light.z()));
}

QColor PictureView::before(const QColor &shown) const {
    if (isPlain())
        return shown;
    const QColor rgb = shown.toRgb();
    const QVector3D light = lightOf({toLinear(float(rgb.redF())), toLinear(float(rgb.greenF())), toLinear(float(rgb.blueF()))});
    return QColor::fromRgbF(toSrgb(light.x()), toSrgb(light.y()), toSrgb(light.z()), float(rgb.alphaF()));
}

QString viewName(bool filmic) { return filmic ? QStringLiteral("filmic") : QStringLiteral("standard"); }

bool viewFromName(const QString &name, bool *filmic) {
    if (name != viewName(true) && name != viewName(false))
        return false;
    *filmic = name == viewName(true);
    return true;
}
