#pragma once

#include <QString>
#include <QStringList>

// How an image lies on what it covers, a texture's "fit":
//
// - Stretch: every tile is a square, whatever the image's own proportions.
//   This is what a scene file that says nothing has always had.
// - Keep: a tile is as wide as the texture's size and as high as the image's
//   own proportions make it.
// - Face, Front, Top, Side: the image once, exactly over one side of the
//   object, as a poster or a screen has it. Face is the object's broadest
//   side; the others name it. The side opposite shows it too, not mirrored,
//   and the edges between them carry on the image's own outermost pixels.
enum class TextureFit { Stretch, Keep, Face, Front, Top, Side };

// "stretch", "keep", "face", "front", "top" and "side", in that order.
inline const QStringList &textureFitNames() {
    static const QStringList names{QStringLiteral("stretch"), QStringLiteral("keep"), QStringLiteral("face"),
                                   QStringLiteral("front"),   QStringLiteral("top"),  QStringLiteral("side")};
    return names;
}
inline QString textureFitName(TextureFit fit) { return textureFitNames().at(int(fit)); }

// Whether the image lies there once rather than being repeated.
inline bool liesOnce(TextureFit fit) { return fit != TextureFit::Stretch && fit != TextureFit::Keep; }
