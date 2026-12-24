#pragma once

#include <QVector>

struct Environment;
struct SceneObject;

// Whether the studio's key light shines on a scene, by the environment's
// "key" (see environment.h) and what else gives light in it. Off, the studio
// image is dimmer too, there for metal and a little fill.
//
// "on" and "off" say so themselves. "auto", what a new scene has, puts it out
// once the scene lights itself: by a light that isn't hidden, or by something
// glowing brightly and widely enough to be called one, which the lamp of a
// switched-on radio isn't. A scene that doesn't say has the rule it always
// had: only a light puts it out, however much glows.
bool studioKeyOn(const QVector<SceneObject> &shown, const Environment &environment);

// How much light what glows gives the scene about it: roughly what a surface
// would get from it on average, 1 being full white.
double glowingLight(const QVector<SceneObject> &shown);
// From this much, what glows counts as the scene's light.
constexpr double enoughGlow = 0.02;
