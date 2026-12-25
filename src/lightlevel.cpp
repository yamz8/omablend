#include "lightlevel.h"

#include <algorithm>
#include <cmath>

namespace LightLevel {

namespace {
// The share of all a surface sees, weighed by the angle, that a panel facing
// it straight on fills at this distance.
double shareSeen(const LightPanel &panel, double distance) {
    const double w = panel.width / 2.0, h = panel.tall() / 2.0, d = std::max(1e-6, distance);
    if (panel.disc)
        return w * w / (w * w + d * d);
    const double x = w / d, y = h / d, a = std::sqrt(1 + x * x), b = std::sqrt(1 + y * y);
    return 2 / M_PI * (x / a * std::atan(y / a) + y / b * std::atan(x / b));
}

// The light a strength of 1 gives there.
double perStrength(const QString &kind, double distance, const LightPanel &panel) {
    if (kind == "sun")
        return sunFactor;
    if (kind == "area")
        return panelBrightness(panel) * shareSeen(panel, distance);
    return pointFactor / (1 + distance * distance / fadeDistance2);
}
} // namespace

double panelBrightness(const LightPanel &panel) { return fadeDistance2 / 2 * M_PI / std::max(1e-9, double(panel.area())); }

double brightness(const QString &kind, double strength, double distance, const LightPanel &panel) {
    return strength * perStrength(kind, distance, panel);
}

double strengthFor(const QString &kind, double brightness, double distance, const LightPanel &panel) {
    return brightness / perStrength(kind, distance, panel);
}

} // namespace LightLevel
