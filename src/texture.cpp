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

// The picture whose proportions the tiles have.
const QString &shapingPicture(const SceneTexture &texture) {
    if (texture.image.isEmpty())
        for (const TexturePicture &picture : texturePictures())
            if (!(texture.*picture.path).isEmpty())
                return texture.*picture.path;
    return texture.image;
}
} // namespace

const QVector<TexturePicture> &texturePictures() {
    static const QVector<TexturePicture> pictures{
        {QStringLiteral("image"), &SceneTexture::image},         {QStringLiteral("normal"), &SceneTexture::normal},
        {QStringLiteral("roughness"), &SceneTexture::roughness}, {QStringLiteral("metallic"), &SceneTexture::metallic},
        {QStringLiteral("occlusion"), &SceneTexture::occlusion}, {QStringLiteral("emission"), &SceneTexture::emission},
        {QStringLiteral("opacity"), &SceneTexture::opacity}};
    return pictures;
}

QString textureAlphaName(TextureAlpha alpha) {
    switch (alpha) {
    case TextureAlpha::Solid: return QStringLiteral("solid");
    case TextureAlpha::Cut: return QStringLiteral("cut");
    case TextureAlpha::Soft: return QStringLiteral("soft");
    case TextureAlpha::Unsaid: break;
    }
    return {};
}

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
    const QSize pixels = fit == TextureFit::Keep ? sceneimage::sizeOf(shapingPicture(*this)) : QSize();
    return pixels.isEmpty() ? 1.0f : float(pixels.width()) / float(pixels.height());
}

TextureAlpha alphaFor(const SceneTexture &texture) {
    const bool own = texture.opacity.isEmpty();
    switch (sceneimage::clearParts(own ? texture.image : texture.opacity, !own)) {
    case sceneimage::Clear::None: return own ? TextureAlpha::Unsaid : TextureAlpha::Soft;
    case sceneimage::Clear::Cut: return TextureAlpha::Cut;
    case sceneimage::Clear::Soft: break;
    }
    return TextureAlpha::Soft;
}

QJsonValue newTexture(const QJsonValue &value, const QString &folder) {
    QJsonObject json = value.toObject();
    SceneTexture texture;
    if (json.isEmpty() || !textureFromJson(value, &texture))
        return value;
    if (!json.contains("fit") && !sceneimage::isBuiltin(shapingPicture(texture)))
        json.insert("fit", textureFitName(TextureFit::Keep));
    if (!json.contains("alpha"))
        if (const TextureAlpha alpha = alphaFor(absoluteTexture(texture, folder)); alpha != TextureAlpha::Unsaid)
            json.insert("alpha", textureAlphaName(alpha));
    return json;
}

QJsonObject textureToJson(const SceneTexture &texture, const QString &folder) {
    QJsonObject json;
    for (const TexturePicture &picture : texturePictures())
        if (const QString &path = texture.*picture.path; !path.isEmpty())
            json.insert(picture.field, sceneimage::relative(path, folder));
    if (texture.alpha != TextureAlpha::Unsaid)
        json.insert("alpha", textureAlphaName(texture.alpha));
    if (texture.cutoff != SceneTexture::defaultCutoff)
        json.insert("cutoff", shortest(texture.cutoff));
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
    static const QStringList known = [] {
        QStringList names;
        for (const TexturePicture &picture : texturePictures())
            names << picture.field;
        return names + QStringList{"alpha", "cutoff", "size", "rotation", "fit"};
    }();
    for (auto it = json.begin(); it != json.end(); ++it)
        if (!known.contains(it.key()))
            return fail(it.key(), QString("texture has no field \"%1\"; it takes %2").arg(it.key(), known.join(", ")));
    SceneTexture read;
    for (const TexturePicture &picture : texturePictures()) {
        const QString &field = picture.field;
        if (!json.contains(field))
            continue;
        const QJsonValue path = json.value(field);
        if (!path.isString())
            return fail(field, QString("texture.%1 must be a path or a builtin like \"builtin:wood\"").arg(field));
        if (const QString refused = sceneimage::refusal(path.toString()); !refused.isEmpty())
            return fail(field, QString("texture.%1: %2").arg(field, refused));
        read.*picture.path = path.toString();
    }
    if (!read.isSet())
        return fail("image", "texture needs an image: a file, or a builtin like \"builtin:wood\"");
    if (json.contains("alpha")) {
        const QString alpha = json.value("alpha").toString();
        for (const TextureAlpha each : {TextureAlpha::Solid, TextureAlpha::Cut, TextureAlpha::Soft})
            if (alpha == textureAlphaName(each))
                read.alpha = each;
        if (read.alpha == TextureAlpha::Unsaid)
            return fail("alpha", "texture.alpha must be cut (the picture's clear parts are left out), soft (they let through as much "
                                 "as they are clear) or solid (they are drawn like the rest)");
        if (read.alpha == TextureAlpha::Solid && !read.opacity.isEmpty())
            return fail("alpha", "texture.alpha \"solid\" leaves the opacity picture nothing to do: leave one of them out");
        if (read.image.isEmpty() && read.opacity.isEmpty())
            return fail("alpha", "texture.alpha is about the clear parts of an image or an opacity picture, and there is neither");
    } else if (!read.opacity.isEmpty()) {
        read.alpha = TextureAlpha::Soft;
    }
    if (json.contains("cutoff")) {
        const QJsonValue cutoff = json.value("cutoff");
        const double number = cutoff.toDouble();
        if (!cutoff.isDouble() || !std::isfinite(number) || number < double(SceneTexture::minCutoff) || number > 1)
            return fail("cutoff", "texture.cutoff must be how solid the picture has to be for the surface to be there, from 0.01 to 1");
        if (read.alpha != TextureAlpha::Cut)
            return fail("cutoff", "texture.cutoff only goes with \"alpha\": \"cut\"");
        read.cutoff = float(number);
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
    for (const TexturePicture &picture : texturePictures())
        out.*picture.path = sceneimage::absolute(texture.*picture.path, folder);
    return out;
}

SceneTexture relativeTexture(const SceneTexture &texture, const QString &folder) {
    SceneTexture out = texture;
    for (const TexturePicture &picture : texturePictures())
        out.*picture.path = sceneimage::relative(texture.*picture.path, folder);
    return out;
}

QVariantMap textureMap(const SceneTexture &texture) {
    if (!texture.isSet())
        return {};
    return {{"image", texture.image},
            {"normal", texture.normalMap()},
            {"roughness", texture.roughnessMap()},
            {"metallic", texture.metallic},
            {"occlusion", texture.occlusion},
            {"emission", texture.emission},
            {"opacity", texture.opacity},
            {"alpha", texture.isClear() ? textureAlphaName(texture.alpha) : QString()},
            {"cutoff", texture.cutoff},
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
            {"metallic", texture.metallic},
            {"occlusion", texture.occlusion},
            {"emission", texture.emission},
            {"opacity", texture.opacity},
            {"alpha", texture.alpha == TextureAlpha::Unsaid ? QStringLiteral("solid") : textureAlphaName(texture.alpha)},
            {"cutoff", texture.cutoff},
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
    for (const TexturePicture &picture : texturePictures()) {
        const QString &field = picture.field;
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
    for (const TexturePicture &picture : texturePictures()) {
        const QString &field = picture.field;
        const QString path = field == "normal" ? texture.normalMap() : field == "roughness" ? texture.roughnessMap() : texture.*picture.path;
        if (path.isEmpty()) {
            // The first three were there before the others, and are always told.
            if (field == "image" || field == "normal" || field == "roughness")
                report.insert(field, QJsonValue::Null);
            continue;
        }
        const QString shown = sceneimage::relative(path, folder);
        report.insert(field, shown);
        const sceneimage::Status status = sceneimage::probe(path);
        if (status != sceneimage::Status::Ok)
            missing << QJsonObject{{"field", field}, {"path", shown}, {"status", sceneimage::statusName(status)}};
    }
    if (texture.alpha != TextureAlpha::Unsaid)
        report.insert("alpha", textureAlphaName(texture.alpha));
    if (texture.alpha == TextureAlpha::Cut)
        report.insert("cutoff", shortest(texture.cutoff));
    // It takes decoding the image to know, which a report on many large ones
    // would be slow for: what an edit puts on is looked at whatever its size.
    constexpr qint64 mostLookedAt = 2048 * 2048;
    if (const QSize size = sceneimage::sizeOf(texture.image); texture.alpha == TextureAlpha::Unsaid
        && qint64(size.width()) * size.height() <= mostLookedAt && sceneimage::clearParts(texture.image) != sceneimage::Clear::None)
        report.insert("clearDrawnSolid", true);
    report.insert("size", shortest(texture.tileSize()));
    report.insert("rotation", shortest(texture.rotation));
    report.insert("fit", textureFitName(texture.fit));
    const QSize pixels = sceneimage::sizeOf(shapingPicture(texture));
    report.insert("pixels", pixels.isEmpty() ? QJsonValue() : QJsonValue(QJsonArray{pixels.width(), pixels.height()}));
    report.insert("missing", missing);
    return report;
}

QString textureText(const QJsonValue &value) {
    if (!value.isObject())
        return {};
    const QJsonObject report = value.toObject();
    QStringList maps;
    for (const TexturePicture &picture : texturePictures())
        if (picture.field != "image" && report.value(picture.field).isString())
            maps << picture.field;
    const QString fit = report.value("fit").toString();
    const QJsonArray pixels = report.value("pixels").toArray();
    const bool square = pixels.size() < 2 || pixels[0] == pixels[1];
    QString text = "texture";
    if (report.value("image").isString())
        text += ' ' + report.value("image").toString();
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
        text += QString(" (%1%2 %3)").arg(maps.size() > 2 ? maps.mid(0, maps.size() - 1).join(", ") + " and " : QString(),
                                          maps.size() > 2 ? maps.last() : maps.join(" and "), maps.size() == 1 ? "map" : "maps");
    if (const QString alpha = report.value("alpha").toString(); alpha == "cut")
        text += QString(", clear parts cut out%1").arg(report.value("cutoff").toDouble() == 0.5 ? QString() : QString(" under %1").arg(report.value("cutoff").toDouble()));
    else if (alpha == "soft")
        text += ", clear parts see-through";
    else if (report.value("clearDrawnSolid").toBool())
        text += ", clear parts drawn solid (\"alpha\": \"cut\" or \"soft\" has them clear)";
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
