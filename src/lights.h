#pragma once

#include <QColor>
#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>

#include <optional>

#include "environment.h"
#include "lightpanel.h"
#include "pictureview.h"

// Lights and cameras: scene objects with a place and a direction but no
// mesh. A light or camera looks along its own -Z, turned by its rotation, as
// Qt Quick 3D's lights and cameras do, so a rotation of (-90, 0, 0) points
// straight down. Scale means nothing to them and stays (1, 1, 1).
//
// A light's colour is the object's own colour. A sun's strength is its
// brightness everywhere; a point or spot light's falls off with the
// distance d as strength / (1 + d² / 10), so one of strength 10 two units above
// the ground lights it as a sun of strength 7 would. New suns start at 1,
// point and spot lights at 4: at 10, a lamp hung a unit and a half over a
// table washed it out to white beside one sun. A spot's angle is its cone,
// edge to edge.
//
// An area light shines from a surface (see lightpanel.h). Far away it gives
// 5 x strength / d², as much as a point light of its strength 3.2 units off;
// nearer, and near its edge, what so wide a surface gives.

// "sun", "point", "spot", "area", in the order the app offers them.
QStringList lightKinds();
inline const QString cameraKind = QStringLiteral("camera");
// The lights, then the camera: the add menu's second group.
QStringList lightAndCameraKinds();

bool isLightKind(const QString &kind);
bool isCameraKind(const QString &kind);

// The ranges a setting keeps to. Values outside are clamped by the scene's
// setters and refused by the file reader.
constexpr float maxStrength = 1000;
constexpr float minSpotAngle = 1, maxSpotAngle = 170;
constexpr float minFieldOfView = 5, maxFieldOfView = 150;
// How many scene units a camera without perspective shows from top to bottom.
// Doubles, so that 0.001 as someone writes it is in the range.
constexpr double minParallelHeight = 0.001, maxParallelHeight = 100000;
// The one a number asks for: 0, a camera with perspective, for 0, less, or no
// number at all, and the nearest there can be for any other.
float parallelHeightFrom(double height);

// What a new light or camera starts with, where the pointer put it: the
// point on the ground the add menu was opened over, raised half a unit. A
// sun and a spot sit higher and point down at the scene, a point light
// hangs above the spot, and a camera stands back from it and looks at it.
void initialPlacement(const QString &kind, const QVector3D &dropPoint, QVector3D *position, QVector3D *rotation);
// A new light's strength.
float initialStrength(const QString &kind);
// The strength a file means when it gives a light none: what new lights
// started with when the format was made, so old files keep their look.
float fileStrength(const QString &kind);

// The render: its size in pixels, its background, a colour or nothing, and
// how its light is made into a picture (see pictureview.h).
// The background is the scene's own choice, not the theme's, so a render
// looks the same whoever makes it.
struct RenderSettings {
    // 4096 on a side, enough for 4K. On an Intel UHD 620 a render of more
    // than 2^25 pixels came back black without an error, so the limit
    // keeps well below that rather than trust every GPU to say so.
    static constexpr int minSize = 16;
    static constexpr int maxSize = 4096;

    int width = 1920;
    int height = 1080;
    QColor background{"#404040"};
    bool transparent = false;
    PictureView view;
    // How long the shutter is open, as a share of a frame, half of it before
    // the frame and half after: what moves meanwhile is smeared in a render
    // (see pathmotion.h and shuttermoments.h). 0 is a still of each frame, and 0.5 a film
    // camera's usual.
    double shutter = 0;
    static constexpr double maxShutter = 1;
    // The halo round what glows (see EmissionGlow.qml and halo.h). Nothing said
    // is what a file from before there was a choice has: one in the plain
    // render and the window, and none in a traced render. Said, it is in both or
    // in neither.
    std::optional<bool> halo;
    bool drawnHalo() const { return halo.value_or(true); }
    bool tracedHalo() const { return halo.value_or(false); }
    // What lights the scene from all around: kept with the render settings
    // so it is undone, saved and compared with them, though the file has it
    // at its root (see environment.h).
    Environment environment;

    bool operator==(const RenderSettings &other) const {
        return width == other.width && height == other.height && background == other.background
            && transparent == other.transparent && view == other.view && shutter == other.shutter && halo == other.halo && environment == other.environment;
    }
    // Those a new scene begins with. A file that leaves a setting out means
    // what it always did, so these are written, not taken for granted: light
    // too bright for white rolls off, as nearly everyone wants of a picture,
    // the studio's key light goes off once something else lights the scene, and
    // what glows has its halo however it is rendered.
    static RenderSettings forNewScene() {
        RenderSettings fresh;
        fresh.view.filmic = true;
        fresh.environment.key = "auto";
        fresh.halo = true;
        return fresh;
    }
    bool operator!=(const RenderSettings &other) const { return !(*this == other); }
};

// Gizmos: how lights and cameras are drawn in the viewport, as line
// segments (pairs of points) in their own space. A gizmo keeps its size on
// screen whatever the distance: one of its units is gizmoPixels on screen.
// A camera's frustum takes its field of view and the render's aspect; one
// without perspective is a box, the same however much it shows.
constexpr double gizmoPixels = 32;
// Picking a gizmo: the pointer within this many pixels of its middle, or of
// one of its lines.
constexpr double gizmoCenterTolerance = 12;
constexpr double gizmoLineTolerance = 6;
// An area light's is its own surface, in scene units, so it is as large as
// what it shines from.
// A bone's is as long as the bone, drawn here one unit long, up its Y axis.
QVector<QVector3D> gizmoLines(const QString &kind, float spotAngle, float fieldOfView, float aspect, const LightPanel &panel = {}, bool parallel = false);
// The scene units one of the gizmo's is, where that many go to a pixel.
double gizmoScale(const QString &kind, double unitsPerPixel);
