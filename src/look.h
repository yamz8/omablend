#pragma once

#include <QColor>
#include <QImage>
#include <QPointF>
#include <QQuaternion>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>

struct SceneObject;

// The parts of `omablend look` that need no GPU: where each view's eye is,
// the scale the side views share, where a scene point lands in a tile, how
// the tiles are laid out on the sheet, where the labels go, what each
// caption says, and the sheet drawn from the tiles' pictures. cli_look.cpp
// renders the pictures and hands them over, so tests can hand over fake
// ones.
//
// Pixels are the sheet's, or a picture's from its top left corner; y goes
// down on screen and up in the scene.

// An axis-aligned box in the scene. An empty one holds nothing yet.
struct LookBox {
    QVector3D min, max;
    bool empty = true;

    void add(const QVector3D &point);
    void add(const LookBox &box);
    QVector3D center() const { return (min + max) / 2; }
    QVector3D size() const { return max - min; }
    // Half the diagonal: a sphere about the centre that holds the box.
    float radius() const { return size().length() / 2; }
};

// The box of an object's mesh as drawn (modifiers applied), placed by its
// transform; empty for a light, a camera or an empty mesh.
LookBox objectBox(const SceneObject &object);
// What the views are framed on: the boxes of the rows listed or, with none
// listed, of every visible object with a mesh. A light or camera listed
// counts as a box a unit across about it. With nothing to hold, the
// positions of the lights and cameras, and failing those a unit box at the
// origin, so there is always something to frame.
LookBox lookBounds(const QVector<SceneObject> &objects, const QVector<int> &rows = {});

// The views by name: front, back, right, left, top and bottom look along an
// axis, orthographic; persp is a three-quarter view from the front right,
// above; camera is the scene's active camera as rendered.
QStringList lookViewNames();
QStringList defaultLookViews(bool hasCamera);
// A comma-separated list of those names, in the order given, each once.
// False with *error set for an unknown name, a repeat, an empty list, or
// camera in a scene that has none.
bool parseLookViews(const QString &list, bool hasCamera, QStringList *views, QString *error);
bool isOrthographicView(const QString &name);

// How an axis view and the three-quarter view are turned, as OrbitCamera
// turns the viewport's front, right and top views: Qt Quick 3D's camera
// looks down its own -Z with +X right and +Y up.
QQuaternion lookRotation(const QString &name);

// One tile's view: the eye and its projection, and where its picture sits in
// the tile's drawing area (all of it, except the camera's view, which keeps
// the render's aspect and is letterboxed into it).
struct LookView {
    QString name;
    bool orthographic = true;
    QVector3D position;
    QQuaternion rotation;
    double fieldOfView = 50; // Vertical degrees, for perspective.
    double pixelsPerUnit = 1; // For orthographic.
    double clipFar = 1000;
    QVector3D target;        // What the view is centred on.
    QRect area;              // The picture in the drawing area.
    QString cameraName;      // The camera's, for the camera view.

    QVector3D right() const { return rotation.rotatedVector({1, 0, 0}); }
    QVector3D up() const { return rotation.rotatedVector({0, 1, 0}); }
    QVector3D forward() const { return rotation.rotatedVector({0, 0, -1}); }
};

// The pixels per scene unit every orthographic view in the list shares, the
// largest at which the box fits each of them in a picture of this size with
// `margin` of it left free on every side.
double commonPixelsPerUnit(const LookBox &box, const QStringList &views, const QSize &picture, double margin = 0.08);
// An axis view centred on the box at that scale. scene is the whole
// scene's box, so the eye is outside everything and nothing is clipped.
LookView orthographicView(const QString &name, const LookBox &box, const LookBox &scene, double pixelsPerUnit,
                          const QSize &picture);
// The three-quarter view, as near as fits every corner of the box in the
// picture with the margin free.
LookView perspectiveView(const LookBox &box, const LookBox &scene, const QSize &picture, double margin = 0.08);
// The scene's camera as `render` draws it, at a place and turning (Euler
// degrees) with its vertical field of view, its picture as large as fits
// the drawing area at the render's aspect, centred.
LookView cameraView(const QVector3D &position, const QVector3D &rotation, double fieldOfView, double renderAspect,
                    const QSize &picture, const LookBox &scene);

// Where a scene point lands in the tile's drawing area, in pixels; inFront
// is false for a point behind a perspective eye.
QPointF projectToTile(const LookView &view, const QVector3D &point, bool *inFront = nullptr);
// The scene units a pixel spans in an orthographic view; 0 in perspective,
// where it changes with the distance.
double unitsPerPixel(const LookView &view);

// "+X", "-Z": the axis a direction runs along, or the nearest one.
QString axisName(const QVector3D &direction);
// The grid's spacing: the smallest of 1, 2 or 5 times a power of ten whose
// cells are at least minPixels across at this scale.
double gridSpacingFor(double pixelsPerUnit, double minPixels = 22);
// A number as short as it can be written: 0.5, 2, 0.25.
QString shortNumber(double value);
// What a tile's caption says: the view, which way right and up run in it,
// and the grid's spacing, e.g. "front · +X → · +Y ↑ · grid 0.5".
QString lookCaption(const LookView &view, double gridSpacing);

// The sheet: tiles in rows, each a caption strip over its drawing area.
struct SheetLayout {
    int columns = 0, rows = 0;
    QSize tile;                // Caption included.
    int caption = 0;           // The caption strip's height.
    QSize sheet;
    QVector<QRect> tiles;      // Each tile in the sheet.
    QVector<QRect> pictures;   // Each tile's drawing area in the sheet.
};
// Up to three tiles in a row, four as two by two, five or six as three by
// two, more four to a row.
SheetLayout sheetLayout(int count, const QSize &tile, int caption);

// Labels set out so none covers another: each is tried centred on its
// anchor, then further and further out around it, and then anywhere in the
// bounds, nearest first; one that finds no room at all keeps its anchor.
// Every box is inside the bounds when it fits in them. Earlier labels get
// the better places. No label covers anything in avoid either (the lights'
// and cameras' markers) where it can help it.
QVector<QRectF> placeLabels(const QVector<QPointF> &anchors, const QVector<QSizeF> &sizes, const QRectF &bounds,
                            double gap = 2, const QVector<QRectF> &avoid = {});

// What gets a label: an object's index (its row) and name, the scene point
// it is labelled at (its box's centre, or a light's or camera's position),
// its box, and whether it is a light or a camera, which gets a marker. A
// hidden object is listed in the legend only.
struct LookMark {
    int index = 0;
    QString name;
    QString kind;
    QColor color;
    QVector3D at;
    LookBox box;
    bool marker = false;
    bool visible = true;
};
// A label as drawn: the tile it is in, where its object's middle is in the
// sheet, its box, and whether something else is in front of that middle in
// that view.
struct LookLabel {
    int index = 0;
    QString name;
    QString tile;
    QPointF at;
    QRectF box;
    bool behind = false;
};

// The colour an object is drawn in by look's own views: its own, or 28%
// darker or lighter by its index, in turn, so neighbours of one colour (a
// leg in front of a leg) still part where one ends.
QColor lookShade(const QColor &color, int index);

// Every object of the scene as a mark, in list order, in its lookShade().
QVector<LookMark> lookMarks(const QVector<SceneObject> &objects);
// Per mark, whether another visible object's surface is between the view's
// eye and the mark's middle, as rays through the meshes tell it (see
// picking.h). A hollow object's middle, as a ring's, counts as shown unless
// something else is nearer than it.
QVector<bool> behindOthers(const QVector<SceneObject> &objects, const QVector<LookMark> &marks, const LookView &view);

// Everything the sheet is drawn from but the pictures.
struct LookSheet {
    SheetLayout layout;
    QVector<LookView> views;
    QVector<LookMark> marks;
    // Per view, per mark, whether the mark is behind others there; empty
    // for none.
    QVector<QVector<bool>> behind;
    double gridSpacing = 1;
    bool labels = true;
    int frame = 0;
};

// The sheet drawn: per tile its grid (the side views' in their own plane,
// the others' on the ground), its picture over that, the lights' and
// cameras' markers, the labels and the caption; and in a slot the tiles
// leave free, a legend of every object and the scale. pictures[i] is
// views[i]'s, of its area's size; one of another size is scaled to it.
// labels, when given, gets every label drawn.
//
// A label sits on its object's middle when it fits inside the object as
// drawn, and beside it with a thin line to the middle when it doesn't, so a
// leg or a rod stays in sight; a label behind something else is drawn
// faint with a dashed edge.
QImage composeLookSheet(const LookSheet &sheet, const QVector<QImage> &pictures, QVector<LookLabel> *labels = nullptr);
