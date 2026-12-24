#pragma once

#include <QString>

#include "lightpanel.h"

// How much light a light gives where it points, as a render shows it, so
// a light can be set by the brightness wanted rather than a raw strength.
//
// Measured on renders (a matte card at distances of 1 to 8 and at 30 to 90
// degrees): a surface facing the light gets
//   sun:          0.96 x strength
//   point, spot:  0.95 x strength / (1 + distance² / 10)
//   area:         5π x strength x the share of what it sees that is the
//                 light, straight ahead of its middle; 5 x strength /
//                 distance² from far away
// times the cosine of the angle it is lit at, and renders as its own colour
// times that, clipped at white (the tonemapping is linear). So a brightness
// of 1 turns a white surface facing the light full white on its own, and
// the studio image adds about 0.3 more wherever a scene has lights.
//
// Qt Quick 3D's own docs give a quadratic fade of d² x 0.0001 x
// quadraticFade, which with SceneLights' 10000 would be 1 / (1 + d²); what
// the renderer does is ten times gentler, and these numbers are what it
// does. They describe stored strengths, never change them.
namespace LightLevel {
constexpr double sunFactor = 0.96;
constexpr double pointFactor = 0.95;
constexpr double fadeDistance2 = 10;

// The light a surface facing it gets, at distance (ignored for a sun).
double brightness(const QString &kind, double strength, double distance, const LightPanel &panel = {});
// The strength that gives that light there.
double strengthFor(const QString &kind, double brightness, double distance, const LightPanel &panel = {});
// What an area light of strength 1 is as bright as to look at.
double panelBrightness(const LightPanel &panel);
} // namespace LightLevel
