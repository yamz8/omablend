#pragma once

#include <QImage>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

#include "backend.h"
#include "environment.h"

// Baking: works out from the traced scene what an object's surface is like at
// each place, and puts it in pictures, so that a simple object with those
// pictures looks as the detailed one, or as the one with recipes, several
// materials and lights, did. `omablend bake` is the command (agentcommands.h).
//
// It goes texel by texel. A texel is where it lies on the object by its texture
// coordinates, and there the surface is asked what it is: the object's own, or,
// with other objects to bake from, theirs where a ray through that place meets
// them. The rays go along normals that are the mean of all faces round a point,
// whatever its edges look like, so those of two faces at a hard edge don't part
// and leave a gap between them, nor cross and take the same thing twice.
//
// Several objects can be baked at once, into the same pictures.
namespace Bake {

enum class Map { Color, Normal, Roughness, Metallic, Emission, Occlusion, Opacity, Light, Look };
// "color", "normal" and so on, in that order.
const QStringList &mapNames();
inline QString mapName(Map map) { return mapNames().at(int(map)); }

constexpr int minSize = 16, maxSize = 4096, maxSamples = 4096;

// The texels between islands for a picture so large, when nobody says. A copy
// half the size has half as many, so a larger picture, which has more smaller
// copies before it is down to the same size, has more.
int marginFor(int size);

// Lays the objects' meshes out in one square, none over another, each as large
// as it is in the scene beside the others: a list of coordinates for each, one
// for each face's corners in turn. What is laid out is the mesh without its
// modifiers. False with *error a sentence.
bool layOut(const QVector<SceneObject> &objects, int size, int margin, QVector<QVector<QVector2D>> *coordinates, int *islands, QString *error);

// How the coordinates of the objects as they are drawn lie.
struct Layout {
    int without = -1;     // The first object that has none of its own, or -1.
    int outside = -1;     // The first that goes out of the square, or -1.
    QVector<double> over; // For each, how much of what it covers something else covers too.
    double coverage = 0;  // How much of the square they cover.
    bool good() const;
    static constexpr double mostOver = 0.002;
};
Layout layoutOf(const QVector<SceneObject> &objects);

struct Job {
    // The objects as shown that get the pictures, with their coordinates; all
    // that is baked is of the scene at that moment.
    QVector<SceneObject> onto;
    // What is baked: other objects, or else the ones above as they were
    // before anything was done to their coordinates, as many and in order.
    QVector<SceneObject> of;
    bool fromOthers = false;
    // All of the scene as shown, by which the light is worked out, and which
    // of its rows aren't there for it: the simple objects that stand where the
    // detailed ones are.
    QVector<SceneObject> scene;
    QVector<int> rows, leftOut; // The rows of `of`, and those.
    Environment environment;

    QVector<Map> maps;
    int size = 1024;
    // Rays a texel, for each of what gathers light. The surface itself takes
    // no more than 16 of them.
    int samples = 64;
    // How far from the object the others are looked for, in scene units; 0 to
    // have it found.
    double reach = 0;
    // The bytes that what is gathered may take at once. Where it would be more,
    // light and look are each worked out by themselves, with the same result.
    qint64 room = 600'000'000;
};

struct Picture {
    Map map = Map::Color;
    // One value all over needs no picture: this is null then, and value is it,
    // as the picture would have it.
    QImage image;
    QColor value;
    // What the picture's light was divided by to fit in it.
    double strength = 1;
};
struct Baked {
    QVector<Picture> pictures;
    bool stopped = false;
    QString problem;
    double covered = 0;              // Of the square.
    double missed = 0;               // Of the texels covered, those where nothing was found.
    double reachOut = 0, reachIn = 0; // How far rays went out from the surface, and into it.
    double texelsAUnit = 0;
    bool denoised = false;
    qint64 held = 0; // The most bytes of texels there were at once, but for what the cleaner takes.
};
// How far to look for what is baked from others: out from the simple objects,
// and into them.
void findReach(const QVector<SceneObject> &onto, const QVector<SceneObject> &of, double *out, double *in);

// Asked now and then with the share done, by the thread that called; false stops it.
using Progress = std::function<bool(double)>;
// What isn't covered, and where nothing was found unless the opacity says so, is
// filled from the texels beside it, so that no smaller copy of a picture takes
// in what was never there.
Baked bake(const Job &job, const Progress &progress);

} // namespace Bake
