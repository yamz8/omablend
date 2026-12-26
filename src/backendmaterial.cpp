#include "backendparts.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonValue>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <cmath>

#include "backend.h"
#include "cuts.h"
#include "meshes.h"
#include "sceneimage.h"
#include "shownscene.h"

// Backend's colours, materials and textures.

using namespace backendparts;

void Backend::setColor(int id, const QColor &color) { setColors({id}, color); }

void Backend::setColors(const QList<int> &ids, const QColor &color) {
    // Kept as RGB, so a colour picked as HSL compares equal to the same
    // colour read back from a file.
    const QColor rgb = color.toRgb();
    if (!color.isValid())
        return;
    if (m_pendingDrag)
        finishDrag();
    if (changesPart(ids)) {
        paint(ids.first(), materialPart(), [&](MaterialPart &part) { part.color = rgb; }, {});
        return;
    }
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || objects()[row].color == rgb || made.contains(row))
            continue;
        SceneObject object = m_objects[row];
        if (keyOrRest(&object, Channel::Color, m_frame, colorValue(rgb), [&] { object.color = rgb; }))
            made.insert(row, object);
    }
    if (made.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    putRows(made);
    record(before);
}

namespace {

// The material with field set to value, held to the field's range, or
// false for a field that isn't one or a value that isn't a number.
bool withField(SurfaceMaterial material, const QString &field, const QVariant &value, SurfaceMaterial *out) {
    if (field == "shading") {
        if (!shadingFromName(value.toString(), &material.shading))
            return false;
    } else if (layerFields().contains(field)) {
        if (!setLayer(&material.layers, field, value))
            return false;
    } else {
        bool ok = false;
        const double number = value.toDouble(&ok);
        if (!ok || !std::isfinite(number))
            return false;
        if (field == "metallic")
            material.metallic = float(std::clamp(number, 0.0, 1.0));
        else if (field == "roughness")
            material.roughness = float(std::clamp(number, 0.0, 1.0));
        else if (field == "emission")
            material.emission = float(std::clamp(number, 0.0, double(SurfaceMaterial::maxEmission)));
        else if (field == "transmission")
            material.transmission = float(std::clamp(number, 0.0, 1.0));
        else if (field == "ior")
            material.ior = float(std::clamp(number, double(SurfaceMaterial::minIor), double(SurfaceMaterial::maxIor)));
        else
            return false;
    }
    *out = material;
    return true;
}

} // namespace

void Backend::setMaterial(const QList<int> &ids, const QString &field, double value) {
    applyMaterial(ids, field, value, false);
}

void Backend::setMaterialColor(const QList<int> &ids, const QString &field, const QColor &color) {
    applyMaterial(ids, field, color, false);
}

void Backend::setShading(const QList<int> &ids, const QString &shading) { applyMaterial(ids, "shading", shading, false); }

QString Backend::imageFolder() const {
    if (!m_filePath.isEmpty())
        return QFileInfo(m_filePath).absolutePath();
    return m_imageFolder.isEmpty() ? QDir::currentPath() : m_imageFolder;
}

// Each listed mesh's material changed by edit, but for its shading, as one undo
// step; none when nothing changes.
bool Backend::editMaterials(const QList<int> &ids, const std::function<bool(SurfaceMaterial &)> &edit) {
    if (m_pendingDrag)
        finishDrag();
    if (changesPart(ids)) {
        MaterialPart part = partToEdit(m_objects[rowOf(ids.first())], materialPart());
        return edit(part.material) && paint(ids.first(), part.name, [&](MaterialPart &into) { into.material = part.material; }, {});
    }
    QList<int> rows;
    QVector<SurfaceMaterial> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || rows.contains(row) || !m_objects[row].hasMesh())
            continue;
        SurfaceMaterial material = m_objects[row].material;
        if (!edit(material))
            return false;
        if (material != m_objects[row].material)
            rows << row, made << material;
    }
    if (rows.isEmpty())
        return true;
    const Snapshot before = snapshot();
    for (qsizetype i = 0; i < rows.size(); ++i) {
        m_objects[rows[i]].material = made[i];
        changed(rows[i]);
    }
    record(before);
    return true;
}

bool Backend::editTextures(const QList<int> &ids, const std::function<bool(SceneTexture &)> &edit) {
    return editMaterials(ids, [&](SurfaceMaterial &material) { return edit(material.texture); });
}

bool Backend::setVary(const QList<int> &ids, const QJsonValue &value) {
    MaterialVary vary;
    if (QString why; !MaterialVary::read(value, &vary, &why))
        return false;
    return editMaterials(ids, [&](SurfaceMaterial &material) {
        material.vary = vary;
        return true;
    });
}

bool Backend::setTexture(const QList<int> &ids, const QVariant &value) {
    SceneTexture texture;
    if (!value.isNull() && value.isValid()) {
        if (!textureFromJson(QJsonValue::fromVariant(value), &texture))
            return false;
        texture = absoluteTexture(texture, imageFolder());
    }
    return editTextures(ids, [&](SceneTexture &each) {
        each = texture;
        return true;
    });
}

namespace {
constexpr TextureAlpha alphas[] = {TextureAlpha::Solid, TextureAlpha::Cut, TextureAlpha::Soft};
}

bool Backend::setTextureField(const QList<int> &ids, const QString &field, const QVariant &value) {
    const QString path = value.toString().trimmed();
    const TexturePicture *picture = nullptr;
    for (const TexturePicture &one : texturePictures())
        if (one.field == field)
            picture = &one;
    if (picture && !path.isEmpty() && !sceneimage::refusal(path).isEmpty())
        return false;
    const QString full = sceneimage::absolute(path, imageFolder());
    bool ok = false;
    const double number = value.toDouble(&ok);
    return editTextures(ids, [&](SceneTexture &texture) {
        if (field == "image") {
            if (path.isEmpty())
                texture = SceneTexture();
            else {
                // A file's image put where none was keeps its proportions.
                if (!sceneimage::isBuiltin(full) && (!texture.isSet() || sceneimage::isBuiltin(texture.image)) && texture.fit == TextureFit::Stretch)
                    texture.fit = TextureFit::Keep;
                texture.image = full;
                // Its clear parts are as its own are, and not the last one's.
                if (texture.opacity.isEmpty()) {
                    texture.alpha = alphaFor(texture);
                    texture.cutoff = SceneTexture::defaultCutoff;
                }
            }
            return true;
        }
        // An object with no texture has nothing to change but its pictures.
        if (!texture.isSet() && !(picture && !path.isEmpty()))
            return true;
        if (picture) {
            if (!texture.isSet())
                texture.fit = TextureFit::Keep;
            texture.*picture->path = full;
            if (field == "opacity") {
                texture.alpha = alphaFor(texture);
                texture.cutoff = SceneTexture::defaultCutoff;
            }
            if (!texture.isSet())
                texture = SceneTexture();
        } else if (field == "alpha") {
            const QString wanted = value.toString();
            const auto found = std::find_if(std::begin(alphas), std::end(alphas), [&](TextureAlpha each) { return textureAlphaName(each) == wanted; });
            if (found == std::end(alphas))
                return false;
            // Without a picture that could have any there are no clear parts.
            if (texture.image.isEmpty() && texture.opacity.isEmpty())
                return true;
            // One with a picture of what is clear is for showing that.
            if (*found == TextureAlpha::Solid)
                texture.opacity.clear();
            texture.alpha = *found;
            if (*found != TextureAlpha::Cut)
                texture.cutoff = SceneTexture::defaultCutoff;
        } else if (field == "cutoff" && ok && std::isfinite(number)) {
            if (texture.alpha == TextureAlpha::Cut)
                texture.cutoff = float(std::clamp(number, double(SceneTexture::minCutoff), 1.0));
        } else if (field == "size" && ok && std::isfinite(number))
            texture.size = number <= 0 ? 0 : float(std::clamp(number, double(SceneTexture::minSize), double(SceneTexture::maxSize)));
        else if (field == "rotation" && ok && std::isfinite(number))
            texture.rotation = float(std::clamp(number, -360.0, 360.0));
        else if (field == "fit" && textureFitNames().contains(value.toString())) {
            texture.fit = TextureFit(textureFitNames().indexOf(value.toString()));
            // An image that lies once has no tiles to have a size.
            if (liesOnce(texture.fit))
                texture.size = 0;
        }
        else
            return false;
        return true;
    });
}

void Backend::previewMaterial(const QList<int> &ids, const QString &field, double value) {
    applyMaterial(ids, field, value, true);
}

void Backend::commitMaterial() {
    if (m_materialDrag)
        finishDrag();
}

void Backend::cancelMaterial() {
    if (m_materialDrag)
        cancelDrag();
}

// One field of every listed object's material: as a step of its own, or
// as part of a slider's drag, which a transform still open ends first.
void Backend::applyMaterial(const QList<int> &ids, const QString &field, const QVariant &value, bool preview) {
    if (!preview && m_pendingDrag)
        finishDrag();
    Channel channel = Channel::Metallic;
    const bool keyable = field != "shading" && channelFromName(field, &channel);
    // Only an object with a surface has a material: a light or a camera
    // in the selection is passed over.
    QSet<int> present;
    for (int id : ids) {
        const int row = rowOf(id);
        SurfaceMaterial changed;
        if (row >= 0 && m_objects[row].hasMesh() && withField(m_objects[row].material, field, value, &changed))
            present.insert(id);
    }
    if (preview) {
        if (present.isEmpty())
            return;
        beginDrag(present, true, isAnimated(m_objects));
    }
    // A drag held apart is worked out afresh from its start each time, so a
    // value dragged back to where it began keys nothing.
    const QVector<SceneObject> &base = m_pendingDrag ? m_dragStart.objects : m_objects;
    const QVector<SceneObject> start = m_pendingDrag ? shownScene(base, m_frame) : QVector<SceneObject>();
    const QVector<SceneObject> &shown = m_pendingDrag ? start : objects();
    QMap<int, SceneObject> made;
    // One of the object's materials has no keys, and is changed as it is.
    const bool part = field != "shading" && changesPart(ids);
    if (part && present.contains(ids.first())) {
        const int row = rowOf(ids.first());
        SceneObject object = base[row];
        MaterialPart changed = partToEdit(object, materialPart());
        withField(changed.material, field, value, &changed.material);
        putPart(&object, changed);
        if (object.parts != shown[row].parts)
            made.insert(row, object);
    }
    for (int id : part ? QList<int>() : ids) {
        const int row = rowOf(id);
        SurfaceMaterial seen, rest;
        if (row < 0 || made.contains(row) || !present.contains(id) || !withField(shown[row].material, field, value, &seen)
            || seen == shown[row].material)
            continue;
        SceneObject object = base[row];
        withField(object.material, field, value, &rest);
        const float number = field == "metallic" ? seen.metallic : field == "roughness" ? seen.roughness : seen.emission;
        if (keyable ? keyOrRest(&object, channel, m_frame, {number, 0, 0}, [&] { object.material = rest; })
                    : (object.material = rest, true))
            made.insert(row, object);
    }
    if (m_pendingDrag) {
        QVector<SceneObject> scene = base;
        for (auto it = made.begin(); it != made.end(); ++it) {
            scene[it.key()] = it.value();
            for (int id : known().usersOfMaterial(it.value().materialId))
                takeMaterial(&scene[rowOf(id)], it.value());
        }
        if (scene != m_pending) {
            m_pending = scene;
            m_shownValid = false;
            updateDirty();
        }
        return;
    }
    if (!preview) {
        if (made.isEmpty())
            return;
        finishDrag();
    }
    const Snapshot before = preview ? Snapshot() : snapshot();
    putRows(made);
    if (preview)
        updateDirty();
    else
        record(before);
}
