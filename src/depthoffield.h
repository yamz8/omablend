#pragma once

#include <QImage>
#include <QPointF>
#include <QString>
#include <QVector>
#include <vector>

#include "backend.h"

// Depth of field: a camera's focus and blur, and how a render draws them.
//
// A camera with a blur draws as a real lens does. Its "blur" is the width of
// the lens, in scene units, and its "focus" the distance, along the view,
// at which the picture is sharp. The render draws the frame many times, the
// eye moved each time to another point on the lens and the view sheared so
// that the plane at the focus distance stays where it was, and averages them
// in linear light: what lies on that plane is in the same place in every
// frame and stays sharp, and what is nearer or farther is spread over a disc.
// A point at the distance d (along the view) is blurred over a disc as wide,
// as a share of the picture's height, as
//
//     c(d) = blur · |d − focus| / (2 · d · focus · tan(fov / 2))
//
// with fov the vertical field of view: the lens seen from the focus plane,
// scaled by how far the point is from it and by how much of the picture
// the focus plane fills. A blur of 0.5 with the focus at 5 units (where a
// new camera stands from what it looks at) and a field of view of 50 blurs
// what is twice as far over 5.4% of the picture's height, and what is half
// as far as much: a product shot's soft background. 0.25 is gentle, and 1
// strong. The scale is the scene's: the same lens blurs a scene built ten
// times smaller ten times as much, as a real one would.
//
// A blur of 0 (the default) is off, and the render is drawn once, as it
// always was. A focus of 0 means none was set: the render then focuses on
// what is in the middle of the picture (autoFocus()).

// The ranges, which the file and edit refuse beyond and the setters clamp to.
constexpr double minFocus = 0.05;
constexpr double maxFocus = 10000;
constexpr double maxBlur = 10;

// A blur disc this small, as a share of the picture's height, counts as
// sharp: two pixels of a 1080-pixel render. describe's sharp range uses it.
constexpr double sharpCircle = 0.002;
// An object whose middle is blurred less than this reads as the one in
// focus: describe warns when nothing the camera sees is.
constexpr double focusedCircle = 0.01;

// c(d) above, as a share of the picture's height.
double circleOfConfusion(double blur, double focus, double fieldOfView, double depth);
// The same of a camera as it is. One without perspective has a lens as well,
// and blurs what is d ahead over
//
//     c(d) = blur · |d − focus| / (focus · height)
//
// as its picture is as high at every depth: as with perspective a point is
// spread as wide as the lens where the view has gone on as far again.
double circleOfConfusion(const SceneObject &camera, double focus, double depth);

// The depths, along the view, between which c(d) is at most `circle`; far
// is infinite (std::numeric_limits<double>::infinity()) when even the
// horizon is sharp enough.
struct SharpRange {
    double near = 0;
    double far = 0;
};
SharpRange sharpRange(double blur, double focus, double fieldOfView, double circle = sharpCircle);
SharpRange sharpRange(const SceneObject &camera, double focus, double circle = sharpCircle);

// The distance along the view from the camera to a point: what "focus" is.
double depthAlong(const SceneObject &camera, const QVector3D &point);
// The middle of an object's bounds in the scene, or its place when it has
// no mesh: where focusing on it focuses, as lookAt looks.
QVector3D centreOfBounds(const SceneObject &object);

// Where a camera with no focus set focuses: the depth of the nearest visible
// surface the ray through the middle of the picture meets, or failing that
// the depth of the middle of the visible meshes' bounds in front of the
// camera, or failing that 5.
double autoFocus(const QVector<SceneObject> &objects, const SceneObject &camera);
// The camera's focus, or autoFocus() when it has none.
double focusOf(const QVector<SceneObject> &objects, const SceneObject &camera);

// The points on the lens the frames are drawn from, in the unit disc: a
// golden-angle spiral, each point the middle of an equal share of the disc's
// area, so they cover it evenly with no pattern that lines up. The same count
// gives the same points, so the frames of an animation blur alike.
QVector<QPointF> lensSamples(int count);

// How many frames make a blur `pixels` wide look smooth: copies of an edge
// that is spread over a disc that wide are then about three pixels apart,
// from minSamples to maxSamples.
constexpr int minSamples = 16;
constexpr int maxSamples = 256;
int samplesFor(double pixels);

// The widest blur in the picture, in pixels of a picture `height` high: the
// largest c(d) over the depths the visible meshes in front of the camera
// reach, the nearest taken no closer than a tenth of the focus (a mesh
// nearer is a smear whose copies can't be told apart anyway).
double widestBlur(const QVector<SceneObject> &objects, const SceneObject &camera, double focus, int height);

// What a render's RenderScene needs to draw one camera's depth of field:
// the focus, the lens's radius, and the frames' lens points. Empty (no
// samples) when the camera has no blur.
struct LensPlan {
    double focus = 0;
    double radius = 0;
    QVector<QPointF> samples;
    bool active() const { return !samples.isEmpty(); }
};
LensPlan lensPlan(const QVector<SceneObject> &objects, const SceneObject &camera, int height);

// Averages frames in linear light. Each frame is 8-bit sRGB, premultiplied
// or not, with alpha: a pixel is taken back to straight colour, to linear
// light, weighted by its alpha and summed in float, so a transparent edge
// keeps no dark or light fringe. A pixel the same in every frame comes back
// exactly as it was, so a plain background stays its exact colour.
//
// With the filmic view (see pictureview.h) the curve is undone before the sum
// and done again after it, as it is the light that a lens blurs: a bright
// point spreads into a bright disc. The background isn't light, so where a
// frame shows that very colour nothing covers the pixel.
class LensAccumulator {
public:
    LensAccumulator() = default;
    LensAccumulator(bool filmic, const QColor &background, bool transparent)
        : m_filmic(filmic), m_clear(transparent), m_background(qRgb(background.red(), background.green(), background.blue())) {}
    // Every frame must be the first one's size; a frame of another size is
    // scaled to it.
    void add(const QImage &frame);
    int count() const { return m_count; }
    // The average, as RGBA8888 with straight alpha, or a null image before
    // any frame.
    QImage result() const;

private:
    bool m_filmic = false, m_clear = false;
    QRgb m_background = 0;
    QSize m_size;
    int m_count = 0;
    QImage m_first;
    // Red, green and blue in linear light times alpha, then alpha, per pixel.
    std::vector<float> m_sum;
    // Whether the pixel ever differed from the first frame's.
    std::vector<unsigned char> m_differs;
};
