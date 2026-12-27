#include "matchpicture.h"

#include <QFileInfo>
#include <QImageReader>
#include <algorithm>
#include <cmath>

#include "parallel.h"

namespace Match {
namespace {
constexpr float pi = 3.14159265358979f;

// Softened by a Gaussian one pixel wide, so that grain makes no edges.
std::vector<float> softened(const std::vector<float> &values, int wide, int high) {
    static const std::array<float, 4> weights = [] {
        std::array<float, 4> w{1, std::exp(-0.5f), std::exp(-2.0f), std::exp(-4.5f)};
        const float sum = w[0] + 2 * (w[1] + w[2] + w[3]);
        for (float &one : w)
            one /= sum;
        return w;
    }();
    std::vector<float> across(values.size()), both(values.size());
    inRuns(high, 32, [&](qsizetype from, qsizetype to, int) {
        for (int y = int(from); y < int(to); ++y)
            for (int x = 0; x < wide; ++x)
                for (int c = 0; c < 3; ++c) {
                    float sum = 0;
                    for (int k = -3; k <= 3; ++k)
                        sum += weights[size_t(std::abs(k))] * values[size_t((y * wide + std::clamp(x + k, 0, wide - 1)) * 3 + c)];
                    across[size_t((y * wide + x) * 3 + c)] = sum;
                }
    });
    inRuns(high, 32, [&](qsizetype from, qsizetype to, int) {
        for (int y = int(from); y < int(to); ++y)
            for (int x = 0; x < wide; ++x)
                for (int c = 0; c < 3; ++c) {
                    float sum = 0;
                    for (int k = -3; k <= 3; ++k)
                        sum += weights[size_t(std::abs(k))] * across[size_t((std::clamp(y + k, 0, high - 1) * wide + x) * 3 + c)];
                    both[size_t((y * wide + x) * 3 + c)] = sum;
                }
    });
    return both;
}

// Squared distances along one line to the nearest of what it holds, after
// Felzenszwalb and Huttenlocher.
void nearest(float *f, int count, int stride, std::vector<float> &line, std::vector<int> &at, std::vector<float> &from) {
    constexpr float none = 1e12f;
    line.resize(size_t(count)), at.resize(size_t(count)), from.resize(size_t(count) + 1);
    for (int i = 0; i < count; ++i)
        line[size_t(i)] = f[i * stride];
    int k = -1;
    for (int q = 0; q < count; ++q) {
        if (line[size_t(q)] >= none)
            continue;
        float s = -none;
        while (k >= 0) {
            const int p = at[size_t(k)];
            s = ((line[size_t(q)] + float(q) * q) - (line[size_t(p)] + float(p) * p)) / float(2 * (q - p));
            if (s > from[size_t(k)])
                break;
            --k;
        }
        ++k;
        at[size_t(k)] = q;
        from[size_t(k)] = k == 0 ? -none : s;
        from[size_t(k) + 1] = none;
    }
    if (k < 0)
        return;
    int j = 0;
    for (int q = 0; q < count; ++q) {
        while (from[size_t(j) + 1] < q)
            ++j;
        const float apart = float(q - at[size_t(j)]);
        f[q * stride] = apart * apart + line[size_t(at[size_t(j)])];
    }
}

void readSlopes(Relief::Level &level, const std::vector<float> &values, float least) {
    const int wide = level.wide, high = level.high;
    const std::vector<float> soft = softened(values, wide, high);
    const size_t kept = size_t(level.channels);
    level.slopes.resize(size_t(wide) * size_t(high) * kept * 2);
    std::vector<float> strength(size_t(wide) * size_t(high));
    inRuns(high, 32, [&](qsizetype from, qsizetype to, int) {
        for (int y = int(from); y < int(to); ++y)
            for (int x = 0; x < wide; ++x) {
                const auto at = [&](int px, int py, int c) { return soft[size_t((std::clamp(py, 0, high - 1) * wide + std::clamp(px, 0, wide - 1)) * 3 + c)]; };
                const size_t i = size_t(y * wide + x);
                float squared = 0;
                for (int c = 0; c < level.channels; ++c) {
                    const float gx = (at(x + 1, y, c) - at(x - 1, y, c)) / 2, gy = (at(x, y + 1, c) - at(x, y - 1, c)) / 2;
                    qint16 *slope = &level.slopes[(i * kept + size_t(c)) * 2];
                    slope[0] = qint16(std::lround(gx / Relief::Level::slope)), slope[1] = qint16(std::lround(gy / Relief::Level::slope));
                    squared += gx * gx + gy * gy;
                }
                strength[i] = std::sqrt(squared);
            }
    });
    level.least = least;
    if (least <= 0) {
        // A rough picture has slopes everywhere: what counts stands out from them.
        std::vector<float> sorted = strength;
        std::nth_element(sorted.begin(), sorted.begin() + qsizetype(sorted.size() / 2), sorted.end());
        level.least = std::clamp(2 * sorted[sorted.size() / 2], 0.012f, 0.025f);
    }
    if (level.scale == 1)
        return;
    // The thin lines along which the slope is steepest, each in the two of eight
    // directions it is between, and then how far every pixel is from them.
    std::array<std::vector<float>, 8> farther;
    for (std::vector<float> &far : farther)
        far.assign(strength.size(), 1e12f);
    for (int y = 1; y + 1 < high; ++y)
        for (int x = 1; x + 1 < wide; ++x) {
            const size_t i = size_t(y * wide + x);
            if (strength[i] < level.least)
                continue;
            float xx = 0, yy = 0, xy = 0;
            for (size_t c = 0; c < kept; ++c) {
                const float gx = level.slopes[(i * kept + c) * 2] * Relief::Level::slope, gy = level.slopes[(i * kept + c) * 2 + 1] * Relief::Level::slope;
                xx += gx * gx, yy += gy * gy, xy += gx * gy;
            }
            float angle = 0.5f * std::atan2(2 * xy, xx - yy);
            const int sideX = int(std::lround(std::cos(angle))), sideY = int(std::lround(std::sin(angle)));
            if (strength[i] < strength[size_t((y + sideY) * wide + x + sideX)] || strength[i] <= strength[size_t((y - sideY) * wide + x - sideX)])
                continue;
            if (angle < 0)
                angle += pi;
            const float place = angle / pi * 8;
            const int first = int(std::floor(place));
            farther[size_t(first % 8)][i] = 0;
            farther[size_t((place - float(first) > 0.5f ? first + 1 : first + 7) % 8)][i] = 0;
        }
    inRuns(8, 1, [&](qsizetype from, qsizetype to, int) {
        std::vector<float> line, starts;
        std::vector<int> at;
        for (qsizetype way = from; way < to; ++way) {
            std::vector<float> &far = farther[size_t(way)];
            for (int x = 0; x < wide; ++x)
                nearest(far.data() + x, high, wide, line, at, starts);
            for (int y = 0; y < high; ++y)
                nearest(far.data() + qsizetype(y) * wide, wide, 1, line, at, starts);
            level.far[size_t(way)].reserve(far.size());
            for (const float one : far)
                level.far[size_t(way)].push_back(quint16(std::min(65535.0f, std::sqrt(one) * float(level.scale) / Relief::Level::away + 0.5f)));
            far = {};
        }
    });
}

float apart(const float *a, const float *b) { return std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])}); }
} // namespace

Relief::Relief(std::vector<float> values, const QSize &size, float least, int channels) {
    int wide = size.width(), high = size.height();
    for (int scale = 1; scale <= 16; scale *= 2) {
        Level level;
        level.scale = scale, level.wide = wide, level.high = high, level.channels = channels;
        readSlopes(level, values, least);
        m_levels.push_back(std::move(level));
        const int halfWide = wide / 2, halfHigh = high / 2;
        if (std::min(halfWide, halfHigh) < 48)
            break;
        std::vector<float> half(size_t(halfWide) * size_t(halfHigh) * 3);
        for (int y = 0; y < halfHigh; ++y)
            for (int x = 0; x < halfWide; ++x)
                for (int c = 0; c < 3; ++c) {
                    const auto at = [&](int px, int py) { return values[size_t((py * wide + px) * 3 + c)]; };
                    half[size_t((y * halfWide + x) * 3 + c)] = (at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1)) / 4;
                }
        values = std::move(half);
        wide = halfWide, high = halfHigh;
    }
}

const Relief::Level &Relief::level(int scale) const {
    for (const Level &level : m_levels)
        if (level.scale >= scale)
            return level;
    return m_levels.back();
}

int Relief::peaks(int scale, double x, double y, double nx, double ny, double reach, Peak *found, int most) const {
    const Level &level = this->level(scale);
    // Twice as fine as the pixels, so that no peak falls between two samples.
    const double step = 0.5;
    const int half = std::min(64, int(std::ceil(reach / level.scale / step)));
    float strength[131];
    bool square[131];
    for (int k = -half - 1; k <= half + 1; ++k) {
        const double px = (x + nx * k * step * level.scale) / level.scale - 0.5, py = (y + ny * k * step * level.scale) / level.scale - 0.5;
        const size_t i = size_t(k + half + 1);
        strength[i] = 0, square[i] = false;
        if (px < 1 || py < 1 || px > level.wide - 2 || py > level.high - 2)
            continue;
        const int left = std::min(int(px), level.wide - 2), top = std::min(int(py), level.high - 2);
        const float fx = float(px - left), fy = float(py - top);
        const int each = 2 * level.channels;
        const qint16 *a = &level.slopes[size_t(top * level.wide + left) * size_t(each)], *b = a + each, *c = a + level.wide * each, *d = c + each;
        float along = 0, whole = 0;
        for (int n = 0; n < each; n += 2) {
            const float gx = (a[n] * (1 - fx) + b[n] * fx) * (1 - fy) + (c[n] * (1 - fx) + d[n] * fx) * fy;
            const float gy = (a[n + 1] * (1 - fx) + b[n + 1] * fx) * (1 - fy) + (c[n + 1] * (1 - fx) + d[n + 1] * fx) * fy;
            const float across = gx * float(nx) + gy * float(ny);
            along += across * across, whole += gx * gx + gy * gy;
        }
        strength[i] = std::sqrt(along) * Level::slope;
        square[i] = along > 0.75f * whole; // Within some 30 degrees.
    }
    int count = 0;
    for (int i = 1; i <= 2 * half + 1; ++i) {
        if (strength[i] < level.least || !square[i] || strength[i] < strength[i - 1] || strength[i] <= strength[i + 1])
            continue;
        const float bend = strength[i - 1] - 2 * strength[i] + strength[i + 1];
        const float aside = bend < 0 ? std::clamp(0.5f * (strength[i - 1] - strength[i + 1]) / bend, -0.5f, 0.5f) : 0;
        const Peak peak{float((i - half - 1 + aside) * step * level.scale), strength[i]};
        if (std::abs(peak.at) > reach)
            continue;
        if (count < most) {
            found[count++] = peak;
        } else if (Peak *faintest = std::min_element(found, found + count, [](const Peak &a, const Peak &b) { return a.strength < b.strength; }); faintest->strength < peak.strength) {
            *faintest = peak;
        }
    }
    return count;
}

float Relief::away(int scale, double x, double y, double nx, double ny, float most) const {
    const Level &level = this->level(std::max(scale, 2));
    if (level.scale == 1)
        return most;
    const int px = int(std::floor(x / level.scale)), py = int(std::floor(y / level.scale));
    if (px < 0 || py < 0 || px >= level.wide || py >= level.high)
        return most;
    double angle = std::atan2(ny, nx);
    if (angle < 0)
        angle += M_PI;
    const int way = int(std::floor(angle / M_PI * 8)) % 8;
    return std::min(most, level.far[size_t(way)][size_t(py * level.wide + px)] * Level::away);
}

static bool fits(const QSize &size, QString *error) {
    if (std::min(size.width(), size.height()) >= leastPicture && std::max(size.width(), size.height()) <= mostPicture)
        return true;
    *error = QString("is %1 × %2; a picture to match is %3 to %4 pixels a side.").arg(size.width()).arg(size.height()).arg(leastPicture).arg(mostPicture);
    return false;
}

bool Picture::read(const QString &path, QString *error) {
    const QString name = QFileInfo(path).fileName();
    if (!QFileInfo::exists(path)) {
        *error = QString("There is no picture %1.").arg(path);
        return false;
    }
    QImageReader reader(path);
    reader.setAutoTransform(true);
    // Refused by what its header says, before all of it is unpacked.
    if (const QSize size = reader.size(); size.isValid() && !fits(size, error)) {
        *error = name + ' ' + *error;
        return false;
    }
    const QImage picture = reader.read();
    if (picture.isNull()) {
        *error = QString("%1 can't be read as a picture: %2.").arg(name, reader.errorString());
        return false;
    }
    if (take(picture, error))
        return true;
    *error = name + ' ' + *error;
    return false;
}

bool Picture::take(const QImage &picture, QString *error) {
    if (!fits(picture.size(), error))
        return false;
    whole = picture.size();
    const bool large = std::max(whole.width(), whole.height()) > mostMatched;
    image = (large ? picture.scaled(mostMatched, mostMatched, Qt::KeepAspectRatio, Qt::SmoothTransformation) : picture).convertToFormat(QImage::Format_RGBA8888);
    smaller = double(image.width()) / whole.width();
    ground = Full;
    outline.reset();
    const int wide = image.width(), high = image.height();
    const size_t count = size_t(wide) * size_t(high);
    std::vector<float> values(count * 3);
    std::vector<float> clear(count, 1);
    qint64 seeThrough = 0;
    for (int y = 0; y < high; ++y) {
        const uchar *line = image.constScanLine(y);
        for (int x = 0; x < wide; ++x) {
            const size_t i = size_t(y * wide + x);
            const float alpha = line[4 * x + 3] / 255.0f;
            clear[i] = alpha;
            seeThrough += alpha < 0.5f;
            // What is clear is grey, so that its hidden colour makes no edges.
            for (int c = 0; c < 3; ++c)
                values[i * 3 + size_t(c)] = line[4 * x + c] / 255.0f * alpha + 0.5f * (1 - alpha);
        }
    }
    if (seeThrough > qint64(count) / 100 && seeThrough < qint64(count) * 995 / 1000) {
        ground = Clear;
        cover = std::move(clear);
    } else if (seeThrough == 0) {
        // One colour all round, and running in from the edges to things that
        // differ from it, is a picture of those things alone.
        std::vector<size_t> rim;
        for (int x = 0; x < wide; ++x)
            rim.push_back(size_t(x)), rim.push_back(size_t((high - 1) * wide + x));
        for (int y = 1; y + 1 < high; ++y)
            rim.push_back(size_t(y * wide)), rim.push_back(size_t(y * wide + wide - 1));
        float plain[3];
        for (size_t c = 0; c < 3; ++c) {
            std::vector<float> channel;
            for (const size_t i : rim)
                channel.push_back(values[i * 3 + c]);
            std::nth_element(channel.begin(), channel.begin() + qsizetype(channel.size() / 2), channel.end());
            plain[c] = channel[channel.size() / 2];
        }
        constexpr float alike = 7 / 255.0f;
        const auto isPlain = [&](size_t i) { return apart(&values[i * 3], plain) <= alike; };
        const auto same = std::count_if(rim.begin(), rim.end(), isPlain);
        if (same > qsizetype(rim.size()) * 9 / 10) {
            std::vector<char> outside(count, 0);
            std::vector<size_t> next;
            const auto reach = [&](size_t i) {
                if (!outside[i] && isPlain(i))
                    outside[i] = 1, next.push_back(i);
            };
            for (const size_t i : rim)
                reach(i);
            size_t reached = next.size();
            while (!next.empty()) {
                const size_t i = next.back();
                next.pop_back();
                const int x = int(i % size_t(wide)), y = int(i / size_t(wide));
                const size_t before = next.size();
                if (x > 0)
                    reach(i - 1);
                if (x + 1 < wide)
                    reach(i + 1);
                if (y > 0)
                    reach(i - size_t(wide));
                if (y + 1 < high)
                    reach(i + size_t(wide));
                reached += next.size() - before;
            }
            // The same colour shut in by a thing is a hole in it, as in a
            // handle, unless there is much of it: then it is a drawing in lines.
            const auto holes = [&](size_t i) { return !outside[i] && apart(&values[i * 3], plain) <= 2 / 255.0f; };
            size_t shut = 0;
            for (size_t i = 0; i < count; ++i)
                shut += holes(i);
            if (shut < (count - reached) * 3 / 10)
                for (size_t i = 0; i < count; ++i)
                    if (holes(i))
                        outside[i] = 1;
            if (reached > count / 20 && reached < count * 995 / 1000) {
                ground = Plain;
                cover.assign(count, 0);
                for (int y = 0; y < high; ++y)
                    for (int x = 0; x < wide; ++x) {
                        const size_t i = size_t(y * wide + x);
                        // At the rim of a thing a pixel is partly it, which its
                        // colour tells, between what is beside it on both sides.
                        bool inside = false, out = false;
                        float farthest = 0;
                        for (int dy = -2; dy <= 2; ++dy)
                            for (int dx = -2; dx <= 2; ++dx) {
                                const int px = x + dx, py = y + dy;
                                if (px < 0 || py < 0 || px >= wide || py >= high)
                                    continue;
                                const size_t there = size_t(py * wide + px);
                                if (std::abs(dx) <= 1 && std::abs(dy) <= 1)
                                    (outside[there] ? out : inside) = true;
                                if (!outside[there])
                                    farthest = std::max(farthest, apart(&values[there * 3], plain));
                            }
                        cover[i] = inside && out ? std::min(1.0f, apart(&values[i * 3], plain) / std::max(farthest, alike)) : outside[i] ? 0.0f : 1.0f;
                    }
            }
        }
    }
    if (ground != Full) {
        std::vector<float> channels(count * 3, 0);
        for (size_t i = 0; i < count; ++i)
            channels[i * 3] = cover[i];
        outline = std::make_unique<Relief>(std::move(channels), size(), 0.12f, 1);
    }
    colours = std::make_unique<Relief>(std::move(values), size(), 0.0f);
    return true;
}

std::vector<float> Picture::patches(int across, int down) const {
    std::vector<float> means(size_t(across) * size_t(down) * 3, 0);
    for (int row = 0; row < down; ++row)
        for (int column = 0; column < across; ++column) {
            const int left = column * image.width() / across, right = std::max(left + 1, (column + 1) * image.width() / across);
            const int top = row * image.height() / down, bottom = std::max(top + 1, (row + 1) * image.height() / down);
            float *mean = &means[size_t(row * across + column) * 3];
            for (int y = top; y < bottom; ++y) {
                const uchar *line = image.constScanLine(y);
                for (int x = left; x < right; ++x)
                    for (int c = 0; c < 3; ++c)
                        mean[c] += line[4 * x + c] / 255.0f;
            }
            for (int c = 0; c < 3; ++c)
                mean[c] /= float((right - left) * (bottom - top));
        }
    return means;
}

void Picture::fill() {
    ground = Full;
    outline.reset();
    cover.clear();
}

} // namespace Match
