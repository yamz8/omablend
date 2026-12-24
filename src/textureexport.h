#pragma once

#include <QByteArray>
#include <QSet>
#include <QString>

#include "texture.h"
#include "texcoords.h"

// What the glTF, USD and OBJ exports need of a texture's images.

// How an object's texture is mapped: what the window draws with, at the
// object's own scale (see texcoords.h).
TextureMapping textureMapping(const QString &kind, const QVector3D &scale, const SceneTexture &texture);

// An image's bytes as a file to embed: a PNG's or a JPEG's own, anything
// else (or a builtin) as PNG, with its MIME type in *mime. Empty for one
// that can't be read.
QByteArray embeddedImage(const QString &path, QString *mime);

// A roughness map as glTF's metallic-roughness texture wants it: the
// roughness in green and blue (the metalness, multiplied by the material's
// metallic factor) at full, as PNG. Empty for one that can't be read.
QByteArray gltfRoughnessImage(const QString &path);

// Puts the image beside an exported file, in folder, and returns the name
// it has there, or an empty name with *detail saying why it couldn't. A
// file there with the same bytes is used as it is, and the image itself
// when it is already there; a different file of that name is never
// overwritten: the copy is numbered instead ("oak-2.png"). A builtin is
// written as a PNG named for it ("builtin-wood.png"). taken holds the names
// written so far in this export.
QString placeImage(const QString &path, const QString &folder, QSet<QString> *taken, QString *detail);
// The same for an image's bytes and the name they would like.
QString placeBytes(const QString &name, const QByteArray &bytes, const QString &folder, QSet<QString> *taken, QString *detail);
