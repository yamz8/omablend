#include "gltflayers.h"

#include "materialparts.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace {
const char *const clearcoatName = "KHR_materials_clearcoat";
const char *const sheenName = "KHR_materials_sheen";

double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}
double linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
double srgb(double c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055; }
float share(const QJsonObject &from, const char *name) { return float(std::clamp(from.value(name).toDouble(0), 0.0, 1.0)); }
} // namespace

void addGltfLayers(QJsonObject *material, const MaterialLayers &layers, QJsonArray *used) {
    QJsonObject extensions = material->value("extensions").toObject();
    const auto add = [&](const char *name, const QJsonObject &extension) {
        extensions.insert(name, extension);
        if (!used->contains(QJsonValue(name)))
            used->append(name);
        material->insert("extensions", extensions);
    };
    if (layers.clearcoat > 0)
        add(clearcoatName, {{"clearcoatFactor", shortest(layers.clearcoat)},
                            {"clearcoatRoughnessFactor", shortest(layers.clearcoatRoughness)}});
    if (layers.sheen > 0) {
        const QColor &color = layers.sheenColor;
        add(sheenName, {{"sheenColorFactor", QJsonArray{linear(color.redF()) * layers.sheen, linear(color.greenF()) * layers.sheen,
                                                        linear(color.blueF()) * layers.sheen}},
                        {"sheenRoughnessFactor", shortest(layers.sheenRoughness)}});
    }
    if (layers.subsurface > 0) {
        MaterialLayers inner;
        inner.subsurface = layers.subsurface;
        inner.subsurfaceRadius = layers.subsurfaceRadius;
        inner.subsurfaceColor = layers.subsurfaceColor;
        QJsonObject extras = material->value("extras").toObject();
        extras.insert("omablend", layersToJson(inner));
        material->insert("extras", extras);
    }
}

void markGltfPart(QJsonObject *material, const QString &name) {
    QJsonObject extras = material->value("extras").toObject(), own = extras.value("omablend").toObject();
    own.insert("part", name);
    extras.insert("omablend", own);
    material->insert("extras", extras);
}

QString gltfPart(const QJsonObject &material) {
    const QString name = material.value("extras").toObject().value("omablend").toObject().value("part").toString();
    return partNameProblem(name).isEmpty() ? name : QString();
}

MaterialLayers gltfLayers(const QJsonObject &material) {
    MaterialLayers layers;
    const QJsonObject extensions = material.value("extensions").toObject();
    if (const QJsonObject coat = extensions.value(clearcoatName).toObject(); !coat.contains("clearcoatTexture")) {
        layers.clearcoat = share(coat, "clearcoatFactor");
        if (layers.clearcoat > 0)
            layers.clearcoatRoughness = share(coat, "clearcoatRoughnessFactor");
    }
    if (const QJsonObject sheen = extensions.value(sheenName).toObject(); !sheen.contains("sheenColorTexture")) {
        const QJsonArray given = sheen.value("sheenColorFactor").toArray();
        std::array<double, 3> color{0, 0, 0};
        for (int i = 0; i < 3 && given.size() == 3; ++i)
            color[size_t(i)] = std::clamp(given[i].toDouble(0), 0.0, 1.0);
        // The amount is the brightest part, and the colour what is left.
        if (const double most = *std::max_element(color.cbegin(), color.cend()); most > 0) {
            layers.sheen = float(most);
            layers.sheenRoughness = share(sheen, "sheenRoughnessFactor");
            layers.sheenColor = QColor(QColor::fromRgbF(float(srgb(color[0] / most)), float(srgb(color[1] / most)), float(srgb(color[2] / most))).rgb());
        }
    }
    // Another tool may have put anything there, so what isn't right is passed
    // over rather than refused.
    const QJsonObject own = material.value("extras").toObject().value("omablend").toObject();
    MaterialLayers inner;
    if (QString field; layersFromJson(own, &inner, &field)) {
        layers.subsurface = inner.subsurface;
        layers.subsurfaceRadius = inner.subsurfaceRadius;
        layers.subsurfaceColor = inner.subsurfaceColor;
    }
    return layers;
}
