#pragma once

#include <QJsonArray>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <algorithm>
#include <cmath>

// A part of a picture, as shares of it from its top left corner: 0.5, 0, 0.5, 1
// is its right half. Drawn by itself the part gets a picture of its own, as
// large as the whole one's size has room for at the part's shape, so a small
// part is seen closely and not as a few enlarged pixels.
inline constexpr QRectF wholePicture{0, 0, 1, 1};

// "x,y,width,height" as one; false when it isn't four numbers or reaches past
// the picture.
inline bool parseRegion(const QString &text, QRectF *region) {
    const QStringList parts = text.split(',');
    if (parts.size() != 4)
        return false;
    double values[4];
    for (int i = 0; i < 4; ++i) {
        bool number = false;
        values[i] = parts[i].trimmed().toDouble(&number);
        if (!number || !std::isfinite(values[i]))
            return false;
    }
    // Thirds don't add up to a whole one exactly.
    constexpr double slack = 1e-3, least = 1e-3;
    const auto [x, y, width, height] = values;
    if (x < 0 || y < 0 || width < least || height < least || x + width > 1 + slack || y + height > 1 + slack)
        return false;
    *region = QRectF(x, y, std::min(width, 1 - x), std::min(height, 1 - y));
    return region->width() > 0 && region->height() > 0;
}

inline QString regionAdvice() {
    return "--region takes the part's left, top, width and height as shares of the picture from 0 to 1, "
           "like 0.5,0.25,0.2,0.2.";
}

// How many times finer the part is drawn than in the whole picture.
inline double regionDetail(const QRectF &region) { return std::min(1 / region.width(), 1 / region.height()); }

// The size of the part's own picture, where the whole one's is this.
inline QSize regionSize(const QRectF &region, const QSize &whole) {
    const double detail = regionDetail(region);
    return QSize(std::max(1, int(std::lround(whole.width() * region.width() * detail))),
                 std::max(1, int(std::lround(whole.height() * region.height() * detail))));
}

inline QJsonArray regionJson(const QRectF &region) { return {region.x(), region.y(), region.width(), region.height()}; }
