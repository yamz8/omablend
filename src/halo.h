#pragma once

#include <QSize>
#include <QVector4D>
#include <vector>

// The halo round what glows, for the traced render: the same one the window and
// the plain render draw on the graphics card (EmissionGlow.qml and its shaders,
// which this follows step by step, so change both). It is made of the light a
// thing gives off by itself and not of what is bright, blurred at a half, a
// quarter and an eighth of the picture's size and laid over its light, before
// that is made into a picture.
namespace Halo {

// shining is the light each pixel gives off as the eye sees it, in x, y and z,
// and in w the share of it that is of a thing that glows with an image, which
// keeps its detail. Of each pixel the light to lay over it, and in w how much
// that covers of what is clear. Empty where nothing glows.
//
// times is how many times as finely as the finished picture this one is made: a
// part of it more, and a first small one in the window less. The halo is as wide
// as it is there.
std::vector<QVector4D> of(const QSize &size, const std::vector<QVector4D> &shining, double times = 1);

// It laid over a pixel's light, with its cover multiplied in, and the cover.
void lay(const QVector4D &halo, float light[3], float *cover);

} // namespace Halo
