#include "varyexport.h"

#include <QHash>
#include <QImage>
#include <QSet>
#include <QTemporaryDir>

#include <algorithm>

#include "leftout.h"
#include "materialparts.h"
#include "modifiers.h"
#include "picking.h"
#include "texcoords.h"
#include "textureexport.h"
#include "varypictures.h"

namespace {

// How many pixels the largest object is drawn over, and the least for any
// other: nobody can say from where another program will look.
constexpr int mostAcross = 1024, leastAcross = 128;

bool varies(const SceneObject &object) {
    return object.material.vary.isSet()
        || std::any_of(object.parts.cbegin(), object.parts.cend(), [](const MaterialPart &part) { return part.material.vary.isSet(); });
}

// A file's name for a picture of the object, which says whose it is.
QString plainFileName(const QString &name) {
    QString plain;
    for (const QChar c : name)
        plain += c.isLetterOrNumber() ? c.toLower() : QChar('-');
    return plain.isEmpty() ? QStringLiteral("surface") : plain.left(40);
}

// Corner by corner, one after another.
QVector<float> flat(const QVector<QVector<QVector2D>> &coordinates) {
    QVector<float> values;
    for (const QVector<QVector2D> &face : coordinates)
        for (const QVector2D &corner : face)
            values << corner.x() << corner.y();
    return values;
}

} // namespace

QVector<SceneObject> withVaryAsPictures(const QVector<SceneObject> &objects, const QTemporaryDir &folder, bool hasChanges) {
    QVector<SceneObject> varied;
    QHash<int, float> widths;
    float widest = 0;
    for (const SceneObject &object : objects) {
        if (!object.hasMesh() || object.tool || !varies(object))
            continue;
        const auto changes = [&](Channel channel) { return changesOverTime(object, channel, false); };
        if (hasChanges && (changes(Channel::Color) || changes(Channel::Metallic) || changes(Channel::Roughness) || changes(Channel::Emission)))
            continue;
        varied << object;
        varied.last().visible = true;
        const float width = boundingSphere(object).second;
        widths.insert(object.id, width);
        widest = std::max(widest, width);
    }
    if (varied.isEmpty())
        return objects;
    QHash<int, int> pixels;
    for (const SceneObject &object : std::as_const(varied))
        pixels.insert(object.id, widest > 0 ? std::max(leastAcross, int(mostAcross * widths.value(object.id) / widest)) : leastAcross);
    const VaryScene scene = varyPicturesForFile(varied, pixels);

    // Copies that share their pictures share the files.
    QHash<QString, SceneTexture> written;
    QSet<QString> names;
    const auto textureOf = [&](const VaryDraw &draw, const QString &object, SceneTexture texture) {
        if (const auto found = written.constFind(draw.share); found != written.constEnd())
            return *found;
        const QString plain = plainFileName(object);
        QString name = plain;
        for (int next = 2; names.contains(name); ++next)
            name = QStringLiteral("%1-%2").arg(plain).arg(next);
        names.insert(name);
        const auto save = [&](const QImage &image, const char *kind) {
            const QString path = folder.filePath(QStringLiteral("%1-%2.png").arg(name, QLatin1String(kind)));
            return !image.isNull() && image.save(path) ? path : QString();
        };
        texture.image = save(draw.colorImage, "color");
        texture.normal = save(draw.normalImage, "normal");
        texture.roughness = save(draw.roughnessImage, "roughness");
        texture.metallic = save(draw.metallicImage, "metallic");
        texture.emission = save(draw.emissionImage, "emission");
        texture.occlusion = save(draw.occlusionImage, "occlusion");
        // What is clear is in the colour picture.
        texture.opacity.clear();
        texture.size = 1;
        texture.rotation = 0;
        texture.fit = TextureFit::Stretch;
        written.insert(draw.share, texture);
        return texture;
    };

    QVector<SceneObject> result = objects;
    for (SceneObject &object : result) {
        if (!widths.contains(object.id))
            continue;
        const WornMaterials worn = wornMaterials(object);
        const PolyMesh mesh = drawnMesh(object);
        const auto materialOf = [&](int part) { return part == 0 ? &object.material : part <= object.parts.size() ? &object.parts[part - 1].material : nullptr; };
        // Each face lies where its own material's picture has it. Those of the
        // other materials keep what they have, or get what was worked out for them.
        QVector<QVector<QVector2D>> laid;
        QVector<int> pictured;
        for (const WornMaterial &one : worn.list) {
            const VaryDraw *draw = scene.find(object.id, one.part);
            SurfaceMaterial *material = materialOf(one.part);
            if (!draw || !material || draw->refused || !(draw->nothing || draw->constant || draw->pictures))
                continue;
            QColor &color = one.part == 0 ? object.color : object.parts[one.part - 1].color;
            if (draw->pictures) {
                const QVector<QVector<QVector2D>> coordinates = coordinatesOf(draw->layout);
                SceneTexture texture = textureOf(*draw, object.name, material->texture);
                if (texture.image.isEmpty() || coordinates.size() != mesh.faces.size())
                    continue;
                if (laid.isEmpty()) {
                    TextureMapping own;
                    laid = textureCoordinates(mesh, own);
                }
                for (qsizetype f = 0; f < laid.size(); ++f)
                    if (worn.ofFaces.isEmpty() || worn.ofFaces[f] == one.part)
                        laid[f] = coordinates[f];
                material->texture = texture;
                pictured << one.part;
            }
            if (draw->setColor)
                color = draw->color;
            if (draw->setRough)
                material->roughness = draw->roughness;
            else if (draw->pictures)
                material->roughness = 1;
            if (draw->setMetal)
                material->metallic = draw->metallic;
            else if (draw->pictures)
                material->metallic = 1;
            if (draw->setGlow)
                material->emission = draw->emission;
            material->vary = {};
        }
        if (pictured.isEmpty())
            continue;
        // With coordinates of its own, the mesh would lay the pictures of its other
        // materials by them too, so those get theirs the same way.
        if (!ownTextureCoordinates(mesh))
            for (const WornMaterial &one : worn.list) {
                SurfaceMaterial *material = materialOf(one.part);
                if (!material || pictured.contains(one.part) || !material->texture.isSet() || liesOnce(material->texture.fit))
                    continue;
                const QVector<QVector<QVector2D>> coordinates = textureCoordinates(mesh, textureMapping(object.kind, object.scale, material->texture));
                for (qsizetype f = 0; f < laid.size(); ++f)
                    if (!worn.ofFaces.isEmpty() && worn.ofFaces[f] == one.part)
                        laid[f] = coordinates[f];
                material->texture.size = 1;
                material->texture.rotation = 0;
                material->texture.fit = TextureFit::Stretch;
            }
        object.laid = std::make_shared<const QVector<float>>(flat(laid));
    }
    return result;
}
