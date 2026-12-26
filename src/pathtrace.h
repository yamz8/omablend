#pragma once

#include <QColor>
#include <QImage>
#include <QSize>
#include <QString>
#include <QVector>
#include <functional>

#include "backend.h"
#include "environment.h"
#include "pathscene.h"
#include "renderpasses.h"
#include "roomlight.h"

// The traced render: the scene drawn by following light rather than by
// rasterising it, so light bounces from one surface to the next, a glowing
// object lights what is near it, shadows soften with distance, metal reflects
// the scene itself, and glass bends what is behind it. It runs on the
// processor, with no GPU and no display, so it works over SSH and in a build.
//
// It reads the same scene the window shows and means the same by it: a
// surface facing a sun of strength s gets s of light, one facing a lamp d
// away gets s / (1 + d² / 10) (see lightlevel.h), and the studio, a sky or an
// image lights it from all around. What it adds is everything that light does
// next, so a traced picture is a little brighter than the window's where
// surfaces face one another, and has no made-up ambient light where nothing
// reaches.
//
// A mesh shaded smooth is lit as the round thing it stands for, so shade falls
// softly over a coarse one rather than in steps from triangle to triangle.
//
// Rays are traced by Embree and the grain left over is cleaned by Open Image
// Denoise, the libraries Blender's own renderer uses. Both are found when
// Omablend is built; built without them, available() or canDenoise() is false.
namespace PathTrace {

struct Settings {
    QSize size;
    // Paths per pixel. The grain halves for every four times as many.
    int samples = 128;
    // Stop after this many seconds with what there is, 0 for no limit.
    double seconds = 0;
    // How many times light may bounce between matte surfaces.
    int bounces = 8;
    bool denoise = true;
    QColor background = "#404040";
    // How the light is made into the picture; the passes keep the light.
    PictureView view;
    // The halo round what glows (see halo.h), which the passes leave out.
    bool halo = false;
    double haloTimes = 1; // How much finer than the finished picture this one is.
    // Finds the exposure itself, whatever the view's, and says it in Result.
    bool autoExposure = false;
    bool transparent = false;
    // Whether to say what each pixel shows too (see renderpasses.h).
    bool passes = false;
    // How many threads trace, 0 for one a processor.
    int threads = 0;
    // Asked by those threads, often: true ends it with a null image.
    std::function<bool()> stopped;
};

constexpr int maxSamples = 65536;

struct Result {
    // Null when nothing was drawn, with why in problem.
    QImage image;
    // The same picture with what glows and the visible environment replaced
    // by the background, for measureExposure().
    QImage withoutGlow;
    // Paths per pixel drawn: fewer than asked when time ran out.
    int samples = 0;
    double seconds = 0;
    // The grain before denoising: the standard error of a pixel's light, as a
    // share of full white, over the pixels that aren't background.
    double noise = 0;
    bool denoised = false;
    // The exposure the picture has, and what would suit it (see
    // bestExposure()).
    double exposure = 0, bestExposure = 0;
    // Empty unless they were asked for.
    RenderPasses passes;
    QString problem;
};

bool available();
bool canDenoise();

// Draws the objects as shown (see shownscene.h) from the camera among them.
// progress, when given, is called between passes with the paths per pixel
// done and wanted; returning false stops and gives a null image.
Result render(const QVector<SceneObject> &shown, const SceneObject &camera, const Environment &environment,
              const Settings &settings, const std::function<bool(int done, int total)> &progress = {});

// The same of a copy, on any thread.
Result render(const SceneCopy &scene, const Eye &eye, const Settings &settings, const std::function<bool(int done, int total)> &progress = {});

// How much of the light from all around comes to what the eye sees, by casting
// some thousands of rays (see roomlight.h). All of it without Embree.
RoomLight roomLight(const SceneCopy &scene, const Eye &eye, double aspect);

// A sentence naming the objects whose sheen or light under the skin only a
// traced render shows, for one that isn't; empty when there are none.
QString leftOutUntraced(const QVector<SceneObject> &shown);

} // namespace PathTrace
