#include "backend.h"

#include <algorithm>
#include <cmath>
#include <QtMath>

// Hair from the window's side (see hair.h). An agent says the rest of it with
// the hair operation.

// Which way over the ground a wind goes, in whole turns of 360 degrees: 0 along
// X and 90 along Z.
static double wayOf(const QVector3D &wind) {
    // To a hundredth, or what is a hair off X the other way would read 360.
    const double way = std::round(qRadiansToDegrees(std::atan2(double(wind.z()), double(wind.x()))) * 100) / 100;
    return way < 0 ? way + 360 : std::abs(way);
}

QVariantList Backend::hairsOf(const SceneObject &object) const {
    QVariantList list;
    for (int i = 0; i < int(object.hairs.size()); ++i) {
        const auto strands = hairStrands(object, i);
        const Hair &hair = object.hairs[i];
        const auto named = [](const QColor &color) { return color.isValid() ? color.name() : QString(); };
        list << QVariantMap{{"name", hair.name},
                            {"strands", strands ? strands->count : 0},
                            {"length", strands ? strands->length : hair.length},
                            {"color", named(hair.color)},
                            {"tipColor", named(hair.tipColor)},
                            {"otherColor", named(hair.otherColor)},
                            {"otherTip", named(hair.otherTip)},
                            {"otherShare", hair.otherShare},
                            {"shades", hair.shades},
                            {"wind", hair.wind.length()},
                            {"windWay", wayOf(hair.wind)},
                            {"gust", hair.gust}};
    }
    return list;
}

int Backend::addHair(int id) {
    int index = -1;
    editRigs({id}, [&](SceneObject &object) {
        if (!object.hasMesh() || object.hairs.size() >= maxHairs)
            return false;
        Hair hair;
        const auto taken = [&](const QString &name) {
            return std::any_of(object.hairs.cbegin(), object.hairs.cend(), [&](const Hair &one) { return one.name == name; });
        };
        for (int n = 2; taken(hair.name); ++n)
            hair.name = QStringLiteral("Hair %1").arg(n);
        index = int(object.hairs.size());
        object.hairs << hair;
        return true;
    });
    return index;
}

void Backend::removeHair(int id, int index) {
    editRigs({id}, [&](SceneObject &object) {
        if (index < 0 || index >= object.hairs.size())
            return false;
        object.hairs.remove(index);
        return true;
    });
}

void Backend::setHairNumber(int id, int index, const QString &field, double value) {
    if (!std::isfinite(value))
        return;
    editRigs({id}, [&](SceneObject &object) {
        if (index < 0 || index >= object.hairs.size())
            return false;
        Hair &hair = object.hairs[index];
        if (field == "strands")
            hair.strands = int(std::lround(std::clamp(value, 1.0, double(maxStrands)))), hair.density = 0;
        else if (field == "length")
            hair.length = float(std::clamp(value, 0.0, double(maxHairLength)));
        else if (field == "shades")
            hair.shades = float(std::clamp(value, 0.0, double(maxHairShades)));
        else if (field == "otherShare")
            hair.otherShare = float(std::clamp(value, 0.0, 1.0));
        else if (field == "gust")
            hair.gust = float(std::clamp(value, 0.0, 1.0));
        else if (field == "wind") {
            // As fast as that the way it goes, and along X where there was none.
            // A hair under the most, or its length could round to over it.
            const QVector3D way = hair.wind.isNull() ? QVector3D(1, 0, 0) : hair.wind.normalized();
            hair.wind = way * float(std::clamp(value, 0.0, double(maxHairWind) * (1 - 1e-6)));
        } else if (field == "windWay") {
            // What goes up or down in it stays so.
            const float over = std::hypot(hair.wind.x(), hair.wind.z());
            if (over <= 0)
                return false;
            const double way = qDegreesToRadians(std::fmod(value, 360.0));
            hair.wind = {over * float(std::cos(way)), hair.wind.y(), over * float(std::sin(way))};
        }
        else
            return false;
        return true;
    });
}

void Backend::setHairColor(int id, int index, const QString &field, const QString &value) {
    const QColor color = value.isEmpty() ? QColor() : QColor::fromString(value);
    // The root always has one of its own.
    if (!color.isValid() && (!value.isEmpty() || field == "color"))
        return;
    editRigs({id}, [&](SceneObject &object) {
        if (index < 0 || index >= object.hairs.size())
            return false;
        Hair &hair = object.hairs[index];
        if (field == "color")
            hair.color = color;
        else if (field == "tipColor")
            hair.tipColor = color;
        else if (field == "otherColor")
            hair.otherColor = color;
        else if (field == "otherTip")
            hair.otherTip = color;
        else
            return false;
        return true;
    });
}
