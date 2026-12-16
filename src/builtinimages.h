#pragma once

#include <QImage>
#include <QString>
#include <QStringList>

// The patterns a scene can name as "builtin:<name>" with no file at all, as
// an agent with no image at hand does: wood, planks, brick, tile, concrete,
// fabric and checker. Each is made in code the first time it is asked for
// and kept for the run. Each tiles seamlessly (its noise is periodic, its
// normals are taken across the wrap), and each has a natural size: the
// scene units one tile of it covers when the texture gives no size, so
// bricks come out brick-sized.
//
// A pattern has its colour image, and where they help a normal map and a
// roughness map, named "builtin:<name>/normal" and "builtin:<name>/roughness".
// A texture whose image is a builtin takes its maps too unless it names
// others. Normal maps point +Y up the image (OpenGL's and glTF's way);
// roughness maps are grey, to be multiplied with the material's roughness.

namespace builtinimages {

// The names, in the order they are offered.
QStringList names();
// A line saying what each looks like, for the help and the guide.
QString summary(const QString &name);
// The scene units one tile covers, or 1 for a name that isn't one.
float naturalSize(const QString &name);
// Whether the pattern has an up: bricks and tiles keep their rows level on
// a wall however the wall is shaped, where wood turns its grain along the
// longest side.
bool upright(const QString &name);
bool hasNormal(const QString &name);
bool hasRoughness(const QString &name);

// "", "normal" or "roughness". A null image for anything else.
QImage make(const QString &name, const QString &map = QString());

// Where drawn maps are kept between runs: the user's cache folder unless
// set (tests set a folder of their own; "" keeps none). Setting it forgets
// what this run has drawn, so the next make reads or draws again.
void setCacheFolder(const QString &folder);

} // namespace builtinimages
