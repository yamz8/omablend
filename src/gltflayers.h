#pragma once

#include <QJsonArray>
#include <QJsonObject>

#include "materiallayers.h"

// The layers of a surface (materiallayers.h) in a glTF material.
//
// The clear coat is KHR_materials_clearcoat and the sheen KHR_materials_sheen,
// whose colour is the sheen's own times its amount. glTF has no settled
// extension for light under the skin (KHR_materials_subsurface is a first
// draft), so that goes in the material's "extras", under "omablend", with the
// names the scene file has: other tools pass it over, and it comes back whole.

// Adds what the layers have to a material, and the names of the extensions it
// took to used, each once.
void addGltfLayers(QJsonObject *material, const MaterialLayers &layers, QJsonArray *used);

// Says, in the same place, that a material is one of an object's parts (see
// materialparts.h) and what the part is called, so that our own import tells
// it from the object's own; and that name, or an empty one.
void markGltfPart(QJsonObject *material, const QString &name);
QString gltfPart(const QJsonObject &material);

// The layers a material has. An amount that an image spreads over the surface
// is left out, as it alone would coat the whole.
MaterialLayers gltfLayers(const QJsonObject &material);
