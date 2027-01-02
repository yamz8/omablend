#pragma once

#include <QJsonObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

#include "collections.h"
#include "animation.h"
#include "environment.h"
#include "pictureview.h"

class Backend;
struct SceneObject;

// What `omablend describe` says about a scene, worked out from the objects
// as stored with no Backend, no window and no GPU, so it can be tested and
// timed on its own. The shape of the result is the one agentcommands.h
// promises; this file only adds keys to it.
//
// Everything is at one frame, of the scene as shown there (shownScene()),
// in world space, Y up. Positions in a scene are already world space, so an
// object's place is objectTransform() of the shown object over its
// evaluatedMesh(), each vertex mapped: a turned cube's box is the box of its
// turned corners, never a turned box.

// How near two surfaces must be, in scene units, to count as touching, and
// an object's lowest point to count as on the floor or on another object.
// Well under anything a render shows, well over float noise. That is the
// most: an object less than a quarter unit long takes a fiftieth of its longest
// side, or things modelled in metres would touch across gaps anyone can see.
// Between two objects it is the smaller one's.
constexpr float describeTolerance = 0.005f;
constexpr float describeToleranceShare = 0.02f;
constexpr float describeLeastTolerance = 2e-5f;
// The most parts listed per object; the rest are counted in partsTruncated.
// Relations use every part whatever the cap.
constexpr int describeMaxParts = 64;
// The most pairs that overlap, and that touch, before each object keeps only its
// deepest and the rest are counted, in overlapsLeftOut and touchingLeftOut.
constexpr int describeMostPairs = 50000;
// Where Qt Quick 3D clips the render camera (RenderScene.qml).
constexpr float describeClipNear = 0.05f;
constexpr float describeClipFar = 500;

struct DescribeOptions {
    // The rows the "objects" list (and the relations) are limited to; all
    // of them when empty. Rows are the stored list's, from 0.
    QVector<int> only;
    // The render's size, whose aspect is the camera's frustum's.
    int renderWidth = 1920;
    int renderHeight = 1080;
    // What lights the scene all round, reported as "environment".
    Environment environment;
    // How its light becomes a picture, reported as "picture".
    PictureView view;
    double shutter = 0;
    std::optional<bool> halo;
    // A sentence for each field of the file that does nothing (see
    // scenefile.h), each a warning.
    QStringList unknownFields;
    // The scene's collections, listed with their objects.
    Collections collections;
    // Pairs of rows, the lower first, that are told of however many there are.
    QSet<QPair<int, int>> pairs;
};

// The scene described at the frame, as `describe --json` prints it. file is
// written as given.
QJsonObject describeScene(const QVector<SceneObject> &stored, const Timing &timing, int frame, const QString &file,
                          const DescribeOptions &options = {});

// A sentence for each object that is inside out: closed, or some piece of it, with
// its faces wound so that they look inward. What is open has no inside, a
// hollow's wall looks into the hollow rightly, and a mirrored object is as it is drawn.
QStringList insideOutMeshes(const QVector<SceneObject> &stored);

// The options that have a scene described as it is rendered.
DescribeOptions describeOptions(const Backend &backend);

// The same description as a short text for a person or an agent to read:
// one or two lines per object, then the relations, the camera, the lights
// and the warnings. Made from the JSON, so the two never disagree. quiet are
// the remarks left out, as quietOf() in describeremarks.h gives them,
// and accepted how many cases that is.
QString describeText(const QJsonObject &description, const QSet<QString> &quiet = {}, int accepted = 0);
