#include "match.h"

#include <QHash>
#include <algorithm>
#include <array>
#include <cmath>

#include "parallel.h"

// A scene's forms in the light of a picture: see formsOf() in match.h.

namespace Match {
namespace {
constexpr int terms = 9;
using Basis = std::array<double, terms>;
using Colour = std::array<double, 3>;

// What a surface that faces that way gets of each of the light's parts.
Basis basisOf(V3 n) {
    return {1, n.x, n.y, n.z, n.x * n.y, n.y * n.z, n.z * n.x, n.x * n.x - n.y * n.y, 3 * n.z * n.z - 1.0};
}

struct Light9 {
    std::array<Colour, terms> of{};
    Colour at(const Basis &basis) const {
        Colour sum{};
        for (int k = 0; k < terms; ++k)
            for (int c = 0; c < 3; ++c)
                sum[c] += basis[k] * of[k][c];
        return sum;
    }
};

struct Sample {
    Basis basis;
    Colour colour;
    int row;
    int at; // Its place in the picture.
};

double lightOf(const Colour &c) { return 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]; }

// The light under which these have the colours they have, held to `near` by as
// much as `hold` samples would. Those that fit it badly, as an eye on a plain
// head or the rim of a form in the wrong place, count for little in the end.
Light9 fitted(const std::vector<Sample> &samples, const Light9 &near, double hold) {
    Light9 light = near;
    for (int round = 0; round < 4; ++round) {
        std::array<std::array<double, terms>, terms> m{};
        std::array<Colour, terms> b{};
        for (const Sample &sample : samples) {
            double weight = 1;
            if (round > 0) {
                const double off = lightOf(light.at(sample.basis)) - lightOf(sample.colour);
                weight = 1 / (1 + off * off / (0.08 * 0.08));
            }
            for (int i = 0; i < terms; ++i) {
                for (int k = 0; k <= i; ++k)
                    m[i][k] += weight * sample.basis[i] * sample.basis[k];
                for (int c = 0; c < 3; ++c)
                    b[i][c] += weight * sample.basis[i] * sample.colour[c];
            }
        }
        for (int i = 0; i < terms; ++i) {
            m[i][i] += hold;
            for (int c = 0; c < 3; ++c)
                b[i][c] += hold * near.of[i][c];
        }
        // By Cholesky: what holds it keeps it from ever being singular.
        for (int i = 0; i < terms; ++i)
            for (int k = 0; k <= i; ++k) {
                double sum = m[i][k];
                for (int j = 0; j < k; ++j)
                    sum -= m[i][j] * m[k][j];
                m[i][k] = i == k ? std::sqrt(std::max(sum, 1e-12)) : sum / m[k][k];
            }
        for (int c = 0; c < 3; ++c) {
            for (int i = 0; i < terms; ++i) {
                for (int j = 0; j < i; ++j)
                    b[i][c] -= m[i][j] * b[j][c];
                b[i][c] /= m[i][i];
            }
            for (int i = terms; i-- > 0;) {
                for (int j = i + 1; j < terms; ++j)
                    b[i][c] -= m[j][i] * b[j][c];
                b[i][c] /= m[i][i];
            }
        }
        light.of = b;
    }
    return light;
}

QRgb pixel(const Colour &c) {
    const auto whole = [](double v) { return int(std::lround(std::clamp(v, 0.0, 1.0) * 255)); };
    return qRgba(whole(c[0]), whole(c[1]), whole(c[2]), 255);
}
} // namespace

Forms formsOf(const Scene &scene, const View &view, const Picture &picture, const QSize &size) {
    const int wide = size.width(), high = size.height();
    Forms forms;
    forms.scene = QImage(size, QImage::Format_ARGB32);
    forms.scene.fill(Qt::transparent);
    const double stepX = double(view.size.width()) / wide, stepY = double(view.size.height()) / high;

    std::vector<Hit> hits(size_t(wide) * high);
    inRuns(high, 4, [&](qsizetype from, qsizetype to, int) {
        for (qsizetype y = from; y < to; ++y)
            for (int x = 0; x < wide; ++x)
                hits[size_t(y) * wide + x] = scene.hit(view, (x + 0.5) * stepX, (y + 0.5) * stepY);
    });

    const QImage small = picture.image.convertToFormat(QImage::Format_ARGB32).scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).convertToFormat(QImage::Format_ARGB32);
    const auto covered = [&](int x, int y) {
        if (picture.ground == Picture::Full || picture.cover.empty())
            return true;
        const int px = std::min(int((x + 0.5) * stepX), picture.size().width() - 1), py = std::min(int((y + 0.5) * stepY), picture.size().height() - 1);
        return picture.cover[size_t(py) * picture.size().width() + px] > 0.5f;
    };
    const auto colourAt = [&](int x, int y) {
        const QRgb rgb = reinterpret_cast<const QRgb *>(small.constScanLine(y))[x];
        return Colour{qRed(rgb) / 255.0, qGreen(rgb) / 255.0, qBlue(rgb) / 255.0};
    };

    std::vector<Sample> all;
    QHash<int, std::vector<Sample>> own;
    for (int y = 0; y < high; ++y)
        for (int x = 0; x < wide; ++x) {
            const Hit &hit = hits[size_t(y) * wide + x];
            if (hit.nothing() || !covered(x, y))
                continue;
            const Sample sample{basisOf(hit.smooth), colourAt(x, y), hit.row, y * wide + x};
            all.push_back(sample);
            own[hit.row].push_back(sample);
        }
    // Grey under a light from above, where the picture tells nothing at all.
    Light9 plain;
    plain.of[0] = {0.55, 0.55, 0.55}, plain.of[2] = {0.2, 0.2, 0.2}, plain.of[3] = {0.1, 0.1, 0.1};
    const Light9 common = fitted(all, plain, 1);
    QHash<int, Light9> lights;
    for (auto it = own.cbegin(); it != own.cend(); ++it)
        lights.insert(it.key(), fitted(it.value(), common, 20));

    // How much of what differs from place to place is told by the ways the
    // surfaces face, beyond that each object has a colour.
    double spread = 0, left = 0;
    for (auto it = own.cbegin(); it != own.cend(); ++it) {
        double mean = 0;
        for (const Sample &sample : it.value())
            mean += lightOf(sample.colour) / double(it.value().size());
        for (const Sample &sample : it.value()) {
            const double light = lightOf(sample.colour), off = light - lightOf(lights[it.key()].at(sample.basis));
            spread += (light - mean) * (light - mean), left += off * off;
        }
    }
    // A picture that is as good as flat has no light and dark to tell by.
    if (!all.empty() && spread / double(all.size()) > 0.01 * 0.01)
        forms.told = std::max(0.0, 1 - left / spread);

    const bool differs = forms.told >= 0.5;
    if (differs)
        forms.difference = QImage(size, QImage::Format_ARGB32), forms.difference.fill(Qt::transparent);
    for (int y = 0; y < high; ++y) {
        auto *drawn = reinterpret_cast<QRgb *>(forms.scene.scanLine(y));
        auto *told = differs ? reinterpret_cast<QRgb *>(forms.difference.scanLine(y)) : nullptr;
        for (int x = 0; x < wide; ++x) {
            const Hit &hit = hits[size_t(y) * wide + x];
            const bool shown = covered(x, y);
            if (hit.nothing()) {
                if (told && shown && picture.ground != Picture::Full)
                    told[x] = qRgb(0xb0, 0x4c, 0xff);
                continue;
            }
            const auto light = lights.constFind(hit.row);
            const Colour colour = (light == lights.cend() ? common : *light).at(basisOf(hit.smooth));
            drawn[x] = pixel(colour);
            if (!told)
                continue;
            if (!shown) {
                told[x] = qRgb(0xff, 0xe0, 0x30);
                continue;
            }
            // A tenth of all there is between black and white is plain to see.
            const double off = std::clamp((lightOf(colour) - lightOf(colourAt(x, y))) * 4, -1.0, 1.0);
            const double far = std::abs(off);
            const Colour toward = off > 0 ? Colour{1, 0.5, 0.1} : Colour{0.1, 0.45, 1};
            told[x] = pixel({0.5 + (toward[0] - 0.5) * far, 0.5 + (toward[1] - 0.5) * far, 0.5 + (toward[2] - 0.5) * far});
        }
    }
    return forms;
}

} // namespace Match
