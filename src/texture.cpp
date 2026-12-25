#include "texture.h"

#include <QJsonArray>
#include <QJsonValue>
#include <charconv>
#include <cmath>

#include "backend.h"
#include "builtinimages.h"
#include "sceneimage.h"

namespace {
// A float as the shortest decimal that reads back as it, as the scene file
// writes its numbers.
double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}
} // namespace

float SceneTexture::tileSize() const {
    if (size > 0)
        return size;
    return sceneimage::isBuiltin(image) ? builtinimages::naturalSize(sceneimage::builtinName(image)) : 1.0f;
}

QString SceneTexture::normalMap() const {
    if (!normal.isEmpty())
        return normal;
    const QString name = sceneimage::builtinName(image);
    return !name.isEmpty() && builtinimages::hasNormal(name) ? sceneimage::builtinPrefix + name + "/normal" : QString();
}

QString SceneTexture::roughnessMap() const {
    if (!roughness.isEmpty())
        return roughness;
    const QString name = sceneimage::builtinName(image);
    return !name.isEmpty() && builtinimages::hasRoughness(name) ? sceneimage::builtinPrefix + name + "/roughness"
                                                                : QString();
}

bool SceneTexture::upright() const {
    const QString name = sceneimage::builtinName(image);
    return !name.isEmpty() && builtinimages::upright(name);
}

float SceneTexture::proportion() const {
    const QSize pixels = fit == TextureFit::Keep ? sceneimage::sizeOf(image) : QSize();
    return pixels.isEmpty() ? 1.0f : float(pixels.width()) / float(pixels.height());
}

QJsonValue newTexture(const QJsonValue &value) {
    QJsonObject json = value.toObject();
    if (json.isEmpty() || json.contains("fit") || sceneimage::isBuiltin(json.value("image").toString()))
        return value;
    json.insert("fit", textureFitName(TextureFit::Keep));
    return json;
}

QJsonObject textureToJson(const SceneTexture &texture, const QString &folder) {
    QJsonObject json{{"image", sceneimage::relative(texture.image, folder)}};
    if (!texture.normal.isEmpty())
        json.insert("normal", sceneimage::relative(texture.normal, folder));
    if (!texture.roughness.isEmpty())
        json.insert("roughness", sceneimage::relative(texture.roughness, folder));
    if (texture.size > 0)
        json.insert("size", shortest(texture.size));
    if (texture.rotation != 0)
        json.insert("rotation", shortest(texture.rotation));
    if (texture.fit != TextureFit::Stretch)
        json.insert("fit", textureFitName(texture.fit));
    return json;
}

bool textureFromJson(const QJsonValue &value, SceneTexture *texture, QString *key, QString *why) {
    QString ignoredKey, ignoredWhy;
    QString &badKey = key ? *key : ignoredKey;
    QString &reason = why ? *why : ignoredWhy;
    auto fail = [&](const QString &field, const QString &sentence) {
        badKey = field;
        reason = sentence;
        return false;
    };
    if (!value.isObject())
        return fail({}, "texture must be an object like {\"image\": \"builtin:wood\"}, or null for none");
    const QJsonObject json = value.toObject();
    static const QStringList known{"image", "normal", "roughness", "size", "rotation", "fit"};
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!known.contains(it.key()))
            return fail(it.key(), QString("texture has no field \"%1\"; it takes %2").arg(it.key(), known.join(", ")));
    SceneTexture read;
    for (const QString field : {"image", "normal", "roughness"}) {
        if (!json.contains(field)) {
            if (field == "image")
                return fail(field, "texture needs an image: a file, or a builtin like \"builtin:wood\"");
            continue;
        }
        const QJsonValue path = json.value(field);
        if (!path.isString())
            return fail(field, QString("texture.%1 must be a path or a builtin like \"builtin:wood\"").arg(field));
        if (const QString refused = sceneimage::refusal(path.toString()); !refused.isEmpty())
            return fail(field, QString("texture.%1: %2").arg(field, refused));
        (field == "image" ? read.image : field == "normal" ? read.normal : read.roughness) = path.toString();
    }
    if (json.contains("size")) {
        const QJsonValue size = json.value("size");
        const double number = size.toDouble();
        if (!size.isDouble() || !std::isfinite(number) || number < SceneTexture::minSize || number > SceneTexture::maxSize)
            return fail("size", QString("texture.size must be the scene units one tile covers, from %1 to %2")
                                    .arg(double(SceneTexture::minSize))
                                    .arg(double(SceneTexture::maxSize)));
        read.size = float(number);
    }
    if (json.contains("rotation")) {
        const QJsonValue rotation = json.value("rotation");
        const double number = rotation.toDouble();
        if (!rotation.isDouble() || !std::isfinite(number) || number < -360 || number > 360)
            return fail("rotation", "texture.rotation must be degrees from -360 to 360");
        read.rotation = float(number);
    }
    if (json.contains("fit")) {
        const qsizetype fit = textureFitNames().indexOf(json.value("fit").toString());
        if (fit < 0)
            return fail("fit", "texture.fit must be one of " + textureFitNames().join(", "));
        read.fit = TextureFit(fit);
        if (liesOnce(read.fit) && json.contains("size"))
            return fail("size", QString("texture.size has no meaning with the fit \"%1\", which lays the image once over that side "
                                        "of the object: leave one of them out").arg(textureFitName(read.fit)));
    }
    *texture = read;
    return true;
}

SceneTexture absoluteTexture(const SceneTexture &texture, const QString &folder) {
    SceneTexture out = texture;
    out.image = sceneimage::absolute(texture.image, folder);
    out.normal = sceneimage::absolute(texture.normal, folder);
    out.roughness = sceneimage::absolute(texture.roughness, folder);
    return out;
}

SceneTexture relativeTexture(const SceneTexture &texture, const QString &folder) {
    SceneTexture out = texture;
    out.image = sceneimage::relative(texture.image, folder);
    out.normal = sceneimage::relative(texture.normal, folder);
    out.roughness = sceneimage::relative(texture.roughness, folder);
    return out;
}

QVariantMap textureMap(const SceneTexture &texture) {
    if (!texture.isSet())
        return {};
    return {{"image", texture.image},
            {"normal", texture.normalMap()},
            {"roughness", texture.roughnessMap()},
            {"size", texture.tileSize()},
            {"rotation", texture.rotation},
            {"upright", texture.upright()},
            {"fit", int(texture.fit)},
            {"proportion", texture.proportion()},
            {"once", liesOnce(texture.fit)}};
}

QVariantMap textureFields(const SceneTexture &texture) {
    if (!texture.isSet())
        return {};
    return {{"image", texture.image},
            {"normal", texture.normal},
            {"roughness", texture.roughness},
            {"size", texture.tileSize()},
            {"sizeGiven", texture.size > 0},
            {"rotation", texture.rotation},
            {"fit", textureFitName(texture.fit)},
            {"once", liesOnce(texture.fit)},
            {"builtin", sceneimage::builtinName(texture.image)}};
}

QVariantMap textureStatus(const SceneTexture &texture) {
    QVariantMap fields = textureFields(texture);
    if (fields.isEmpty())
        return fields;
    QString missing;
    for (const QString field : {"image", "normal", "roughness"}) {
        const QString path = fields.value(field).toString();
        if (path.isEmpty())
            continue;
        const sceneimage::Status status = sceneimage::probe(path);
        fields.insert(field + "Status", sceneimage::statusName(status));
        if (status != sceneimage::Status::Ok && missing.isEmpty())
            missing = field;
    }
    fields.insert("missing", missing);
    return fields;
}

QJsonValue textureReport(const SceneTexture &texture, const QString &folder) {
    if (!texture.isSet())
        return QJsonValue::Null;
    QJsonObject report;
    QJsonArray missing;
    const QString maps[] = {texture.image, texture.normalMap(), texture.roughnessMap()};
    const char *fields[] = {"image", "normal", "roughness"};
    for (int i = 0; i < 3; ++i) {
        if (maps[i].isEmpty()) {
            report.insert(fields[i], QJsonValue::Null);
            continue;
        }
        const QString shown = sceneimage::relative(maps[i], folder);
        report.insert(fields[i], shown);
        const sceneimage::Status status = sceneimage::probe(maps[i]);
        if (status != sceneimage::Status::Ok)
            missing << QJsonObject{{"field", fields[i]}, {"path", shown}, {"status", sceneimage::statusName(status)}};
    }
    report.insert("size", shortest(texture.tileSize()));
    report.insert("rotation", shortest(texture.rotation));
    report.insert("fit", textureFitName(texture.fit));
    const QSize pixels = sceneimage::sizeOf(texture.image);
    report.insert("pixels", pixels.isEmpty() ? QJsonValue() : QJsonValue(QJsonArray{pixels.width(), pixels.height()}));
    report.insert("missing", missing);
    return report;
}

QString textureText(const QJsonValue &value) {
    if (!value.isObject())
        return {};
    const QJsonObject report = value.toObject();
    QStringList maps;
    for (const char *field : {"normal", "roughness"})
        if (report.value(field).isString())
            maps << field;
    const QString fit = report.value("fit").toString();
    const QJsonArray pixels = report.value("pixels").toArray();
    const bool square = pixels.size() < 2 || pixels[0] == pixels[1];
    QString text = "texture " + report.value("image").toString();
    if (fit == "stretch" || fit == "keep")
        text += QString(", tile %1").arg(report.value("size").toDouble());
    else
        text += fit == "face" ? QString(", once over its broadest side") : QString(", once over its %1").arg(fit);
    if (!square)
        text += QString(", %1 x %2 pixels%3").arg(pixels[0].toInt()).arg(pixels[1].toInt())
                    .arg(fit == "stretch" ? QString(" stretched to a square (\"fit\": \"keep\" keeps its proportions)") : QString());
    if (report.value("rotation").toDouble() != 0)
        text += QString(" turned %1").arg(report.value("rotation").toDouble());
    if (!maps.isEmpty())
        text += QString(" (%1 %2)").arg(maps.join(" and "), maps.size() == 1 ? "map" : "maps");
    for (const QJsonValue &each : report.value("missing").toArray()) {
        const QJsonObject missing = each.toObject();
        text += QString("; %1 %2: %3").arg(missing.value("field").toString(), missing.value("status").toString(),
                                           missing.value("path").toString());
    }
    return text;
}

QStringList missingImages(const QVector<SceneObject> &objects, const QString &folder) {
    QStringList sentences;
    for (const SceneObject &object : objects) {
        if (!object.hasMesh())
            continue;
        const auto add = [&](const QString &whose, const SceneTexture &texture) {
            const QJsonValue report = textureReport(texture, folder);
            for (const QJsonValue &each : report.toObject().value("missing").toArray()) {
                const QJsonObject missing = each.toObject();
                sentences << QString("%1's texture %2 %3 is %4")
                                 .arg(whose, missing.value("field").toString(), missing.value("path").toString(),
                                      missing.value("status").toString());
            }
        };
        add(object.name, object.material.texture);
        for (const MaterialPart &part : object.parts)
            add(QString("%1's part %2").arg(object.name, part.name), part.material.texture);
    }
    return sentences;
}
