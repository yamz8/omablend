#include "lightlevel.h"

namespace LightLevel {

double brightness(const QString &kind, double strength, double distance) {
    if (kind == "sun")
        return sunFactor * strength;
    return pointFactor * strength / (1 + distance * distance / fadeDistance2);
}

double strengthFor(const QString &kind, double brightness, double distance) {
    if (kind == "sun")
        return brightness / sunFactor;
    return brightness * (1 + distance * distance / fadeDistance2) / pointFactor;
}

} // namespace LightLevel
