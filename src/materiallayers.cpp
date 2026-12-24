#include "materiallayers.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace {
// A float as the shortest decimal that reads back as the same float.
double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}
} // namespace

const QVector<LayerNumber> &layerNumbers() {
    static const QVector<LayerNumber> list{
        {"clearcoat", &MaterialLayers::clearcoat, 0, 1, "mesh; a layer of clear varnish on top, as on car paint, default 0"},
        {"clearcoatRoughness", &MaterialLayers::clearcoatRoughness, 0, 1, "mesh; the varnish's own, default 0"},
        {"sheen", &MaterialLayers::sheen, 0, 1, "mesh; the soft light on the edges of cloth, default 0; shown by --traced only"},
        {"sheenRoughness", &MaterialLayers::sheenRoughness, 0, 1, "mesh; 0.2 satin to 1 felt, default 0.5"},
        {"subsurface", &MaterialLayers::subsurface, 0, 1,
         "mesh; how much of its colour is light that went in and wandered, as in skin and wax, default 0; shown by --traced only"},
        {"subsurfaceRadius", &MaterialLayers::subsurfaceRadius, 0, MaterialLayers::maxSubsurfaceRadius,
         "mesh; how far light goes in there between turns, in scene units, default 0.1"},
    };
    return list;
}

const QVector<LayerColor> &layerColors() {
    static const QVector<LayerColor> list{
        {"sheenColor", &MaterialLayers::sheenColor, "mesh; default white"},
        {"subsurfaceColor", &MaterialLayers::subsurfaceColor,
         "mesh; how far each colour goes of that radius, default white, all as far; #ff5938 for skin"},
    };
    return list;
}

const QStringList &layerFields() {
    static const QStringList list = [] {
        QStringList names;
        for (const LayerNumber &number : layerNumbers())
            names << number.name;
        for (const LayerColor &color : layerColors())
            names << color.name;
        return names;
    }();
    return list;
}

QJsonObject layersToJson(const MaterialLayers &layers) {
    static const MaterialLayers plain;
    QJsonObject json;
    for (const LayerNumber &number : layerNumbers())
        if (layers.*number.value != plain.*number.value)
            json.insert(number.name, shortest(layers.*number.value));
    for (const LayerColor &color : layerColors())
        if (layers.*color.value != plain.*color.value)
            json.insert(color.name, (layers.*color.value).name());
    return json;
}

bool layersFromJson(const QJsonObject &entry, MaterialLayers *layers, QString *field) {
    for (const LayerNumber &number : layerNumbers()) {
        if (!entry.contains(number.name))
            continue;
        const QJsonValue value = entry.value(number.name);
        // Compared as a float, as it is held: the shortest decimal for a
        // limit may lie a hair past it as a double.
        const float read = float(value.toDouble());
        if (!value.isDouble() || !std::isfinite(read) || read < number.low || read > number.high) {
            *field = number.name;
            return false;
        }
        layers->*number.value = read;
    }
    for (const LayerColor &color : layerColors()) {
        if (!entry.contains(color.name))
            continue;
        const QString name = entry.value(color.name).toString();
        if (name.size() != 7 || !name.startsWith('#') || !QColor::isValidColorName(name)) {
            *field = color.name;
            return false;
        }
        layers->*color.value = QColor::fromString(name);
    }
    return true;
}

bool setLayer(MaterialLayers *layers, const QString &field, const QVariant &value) {
    for (const LayerNumber &number : layerNumbers()) {
        if (field != number.name)
            continue;
        bool ok = false;
        const double read = value.toDouble(&ok);
        if (!ok || !std::isfinite(read))
            return false;
        layers->*number.value = float(std::clamp(read, double(number.low), double(number.high)));
        return true;
    }
    for (const LayerColor &color : layerColors()) {
        if (field != color.name)
            continue;
        const QColor read = value.value<QColor>();
        if (!read.isValid())
            return false;
        // As the file holds it, so a colour compares equal to itself once
        // it has been saved and read back.
        layers->*color.value = QColor(read.rgb());
        return true;
    }
    return false;
}

QString layersText(const MaterialLayers &layers) {
    const QJsonObject json = layersToJson(layers);
    QStringList parts;
    for (const QString &field : layerFields())
        if (json.contains(field))
            parts << field + " " + json.value(field).toVariant().toString();
    return parts.join("  ");
}
