#include "halo.h"

#include <algorithm>
#include <cmath>

#include "parallel.h"

namespace Halo {
namespace {

// As EmissionGlow has them.
constexpr float intensity = 1.2f, nearWeight = 0.4f, midWeight = 0.5f, farWeight = 0.5f;
// How much of its own halo lies over a thing that glows with an image.
constexpr float overPicture = 0.15f;

struct Sheet {
    QSize size;
    std::vector<QVector4D> all;
    explicit Sheet(const QSize &size) : size(size), all(size_t(size.width()) * size_t(size.height())) {}
    const QVector4D &at(int x, int y) const {
        return all[size_t(std::clamp(y, 0, size.height() - 1)) * size_t(size.width()) + size_t(std::clamp(x, 0, size.width() - 1))];
    }
    // Between the pixels, as the graphics card reads it: 0 to 1 is all of it.
    QVector4D read(float u, float v) const {
        const float x = u * float(size.width()) - 0.5f, y = v * float(size.height()) - 0.5f;
        const float left = std::floor(x), top = std::floor(y), across = x - left, down = y - top;
        const int i = int(left), j = int(top);
        return (at(i, j) * (1 - across) + at(i + 1, j) * across) * (1 - down) + (at(i, j + 1) * (1 - across) + at(i + 1, j + 1) * across) * down;
    }
};

QSize shareOf(const QSize &size, int part) { return {std::max(1, size.width() / part), std::max(1, size.height() / part)}; }

template <typename Read>
Sheet made(const QSize &size, const Read &read) {
    Sheet sheet(size);
    inRuns(size.height(), 16, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype y = begin; y < end; ++y)
            for (int x = 0; x < size.width(); ++x)
                sheet.all[size_t(y) * size_t(size.width()) + size_t(x)] = read((float(x) + 0.5f) / float(size.width()), (float(y) + 0.5f) / float(size.height()));
    });
    return sheet;
}

// glowblur.frag, across and then down.
Sheet blurred(const Sheet &from, const QSize &size) {
    const auto along = [&](const Sheet &sheet, float right, float below) {
        const float du = right / float(sheet.size.width()), dv = below / float(sheet.size.height());
        return made(size, [&sheet, du, dv](float u, float v) {
            QVector4D sum = sheet.read(u, v) * 0.2270270270f;
            for (const auto &[far, share] : {std::pair(1.3846153846f, 0.3162162162f), {3.2307692308f, 0.0702702703f}})
                sum += (sheet.read(u + du * far, v + dv * far) + sheet.read(u - du * far, v - dv * far)) * share;
            return sum;
        });
    };
    return along(along(from, 1, 0), 0, 1);
}

} // namespace

std::vector<QVector4D> of(const QSize &size, const std::vector<QVector4D> &shining) {
    if (size.isEmpty() || std::none_of(shining.cbegin(), shining.cend(), [](const QVector4D &one) { return one.x() > 0 || one.y() > 0 || one.z() > 0; }))
        return {};
    // glowdownsample.frag: each pixel the mean of the four it covers.
    Sheet half(shareOf(size, 2));
    for (int y = 0; y < half.size.height(); ++y)
        for (int x = 0; x < half.size.width(); ++x) {
            QVector4D sum;
            for (const int j : {2 * y, 2 * y + 1})
                for (const int i : {2 * x, 2 * x + 1})
                    sum += shining[size_t(std::min(j, size.height() - 1)) * size_t(size.width()) + size_t(std::min(i, size.width() - 1))];
            half.all[size_t(y) * size_t(half.size.width()) + size_t(x)] = sum / 4;
        }
    const Sheet near = blurred(half, half.size), mid = blurred(near, shareOf(size, 4)), far = blurred(mid, shareOf(size, 8));
    Sheet whole = made(size, [&](float u, float v) { return (near.read(u, v) * nearWeight + mid.read(u, v) * midWeight + far.read(u, v) * farWeight) * intensity; });
    for (size_t i = 0; i < whole.all.size(); ++i) {
        const float detail = 1 - (1 - overPicture) * std::clamp(shining[i].w(), 0.0f, 1.0f);
        QVector4D &one = whole.all[i];
        one *= detail;
        one.setW(std::clamp(std::max({one.x(), one.y(), one.z()}), 0.0f, 1.0f));
    }
    return whole.all;
}

// glowcomposite.frag: screened on.
void lay(const QVector4D &halo, float light[3], float *cover) {
    for (int i = 0; i < 3; ++i)
        light[i] += halo[i] * (1 - std::clamp(light[i], 0.0f, 1.0f));
    *cover += halo.w() * (1 - *cover);
}

} // namespace Halo
