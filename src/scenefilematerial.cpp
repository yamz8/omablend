#include "scenefileparts.h"

#include <QJsonArray>
#include <QJsonObject>
#include <charconv>
#include <cmath>

#include "meshes.h"

// Colours and materials in the file.

using namespace scenefile;

namespace scenefile {

// An object's colour and material, as its entry or the scene's "materials"
// holds them. Only what differs from the default is written, so a plain
// object stays a few lines.
QJsonObject materialToJson(const QColor &color, const SurfaceMaterial &material) {
    QJsonObject json{{"color", colorName(color)}};
    const SurfaceMaterial plain;
    if (material.metallic != plain.metallic)
        json.insert("metallic", shortest(material.metallic));
    if (material.roughness != plain.roughness)
        json.insert("roughness", shortest(material.roughness));
    if (material.emission != plain.emission)
        json.insert("emission", shortest(material.emission));
    if (material.transmission != plain.transmission)
        json.insert("transmission", shortest(material.transmission));
    if (material.ior != plain.ior)
        json.insert("ior", shortest(material.ior));
    const QJsonObject layers = layersToJson(material.layers);
    for (auto it = layers.begin(); it != layers.end(); ++it)
        json.insert(it.key(), it.value());
    if (material.shading != plain.shading)
        json.insert("shading", shadingName(material.shading));
    if (material.texture.isSet())
        json.insert("texture", textureToJson(material.texture));
    if (material.vary.isSet())
        json.insert("vary", material.vary.json());
    return json;
}

// Reads them back. False with the field at fault: a material field is a
// number in its range, or left out for the default; one out of range is
// refused rather than quietly clamped.
bool materialFromJson(const QJsonObject &entry, QColor *color, SurfaceMaterial *material, QString *field) {
    const auto bad = [&](const QString &name) {
        *field = name;
        return false;
    };
    const QString name = entry.value("color").toString();
    // QColor also takes SVG names; the file keeps to #rrggbb and #aarrggbb.
    if (!name.startsWith('#') || !QColor::isValidColorName(name))
        return bad("color");
    *color = QColor::fromString(name);
    struct Range {
        const char *field;
        float low, high;
        float *out;
    };
    for (const Range &range : {Range{"metallic", 0, 1, &material->metallic}, Range{"roughness", 0, 1, &material->roughness},
                               Range{"emission", 0, SurfaceMaterial::maxEmission, &material->emission},
                               Range{"transmission", 0, 1, &material->transmission},
                               Range{"ior", SurfaceMaterial::minIor, SurfaceMaterial::maxIor, &material->ior}}) {
        if (!entry.contains(range.field))
            continue;
        const QJsonValue value = entry.value(range.field);
        const double number = value.toDouble();
        if (!value.isDouble() || !std::isfinite(number) || number < range.low || number > range.high)
            return bad(range.field);
        *range.out = float(number);
    }
    if (QString layer; !layersFromJson(entry, &material->layers, &layer))
        return bad(layer);
    if (entry.contains("shading")
        && (!entry.value("shading").isString() || !shadingFromName(entry.value("shading").toString(), &material->shading)))
        return bad("shading");
    if (entry.contains("texture")) {
        QString key;
        if (!textureFromJson(entry.value("texture"), &material->texture, &key))
            return bad(key.isEmpty() ? QStringLiteral("texture") : "texture." + key);
    }
    if (entry.contains("vary"))
        if (QString why; !entry.value("vary").isArray() || !MaterialVary::read(entry.value("vary"), &material->vary, &why))
            return bad(why.isEmpty() ? QStringLiteral("vary") : why);
    return true;
}

QJsonArray partsToJson(const QVector<MaterialPart> &parts) {
    QJsonArray list;
    for (const MaterialPart &part : parts) {
        QJsonObject entry = materialToJson(part.color, part.material);
        entry.insert("name", part.name);
        list << entry;
    }
    return list;
}

bool partsFromJson(const QJsonValue &value, QVector<MaterialPart> *parts, QString *field) {
    *field = "parts";
    const QJsonArray list = value.toArray();
    if (!value.isArray() || list.size() > maxMaterialParts)
        return false;
    for (qsizetype i = 0; i < list.size(); ++i) {
        const QString place = QString("parts[%1]").arg(i);
        const QJsonObject entry = list[i].toObject();
        MaterialPart part;
        part.name = entry.value("name").toString();
        *field = place + ".name";
        if (!partNameProblem(part.name).isEmpty() || partNamed(*parts, part.name) >= 0)
            return false;
        // How it is shaded is the object's, and a part has no parts.
        for (auto it = entry.begin(); it != entry.end(); ++it)
            if (*field = place + '.' + it.key(); it.key() != "name" && (it.key() == "parts" || it.key() == "shading" || !materialFields.contains(it.key())))
                return false;
        QString wrong;
        if (!materialFromJson(entry, &part.color, &part.material, &wrong)) {
            *field = place + '.' + wrong;
            return false;
        }
        *parts << part;
    }
    return true;
}

} // namespace scenefile
