#pragma once

#include <QColor>
#include <QFont>
#include <QImage>
#include <QMatrix4x4>
#include <QPointF>
#include <QQuaternion>
#include <QRect>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>

#include "meshes.h"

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
    // The part of the camera's picture that is shown (see pictureregion.h).
    QRectF region{0, 0, 1, 1};

    QVector3D right() const { return rotation.rotatedVector({1, 0, 0}); }
    QVector3D up() const { return rotation.rotatedVector({0, 1, 0}); }
    QVector3D forward() const { return rotation.rotatedVector({0, 0, -1}); }
    // Whether it is seen from its place, and what is behind that isn't: a side
    // view shows all there is.
    bool hasBehind() const { return !orthographic || name == "camera"; }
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
// "512x512" as a tile's size, its caption strip included; false with *error set.
bool parseTile(const QString &text, QSize *tile, QString *error);
// The scene's camera as `render` draws it, at a place and turning (Euler
// degrees) with its vertical field of view, its picture as large as fits
// the drawing area at the render's aspect, centred; with a region, that part of
// its picture instead. One without perspective, which has a height for that, is
// orthographic, but has things behind it as any camera has.
LookView cameraView(const SceneObject &camera, double renderAspect, const QSize &picture, const LookBox &scene, const QRectF &region = {0, 0, 1, 1});
LookView cameraView(const QVector3D &position, const QVector3D &rotation, double fieldOfView, double renderAspect,
                    const QSize &picture, const LookBox &scene, const QRectF &region = {0, 0, 1, 1}, double parallelHeight = 0);

// Where a scene point lands in the tile's drawing area, in pixels; inFront
// is false for a point behind a perspective eye.
QPointF projectToTile(const LookView &view, const QVector3D &point, bool *inFront = nullptr);
// Where a box is drawn in a view: the rectangle its corners land in, moved by
// offset, or a null one when it is empty or part of it is behind a
// perspective eye.
QRectF drawnRect(const LookView &view, const LookBox &box, const QPointF &offset);
// The sheet's lettering.
QFont lookFont(int pixels, bool bold = false);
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
    bool tool = false; // Not drawn, as it only cuts or joins others.
    QVector3D tail;    // Where a bone ends, which is drawn from here to there.
    int parent = -1; // The row of the object it is parented to, or -1.
};
// A label as drawn: the tile it is in, where its object's middle is in the
// sheet, its box, and whether something else is in front of that middle in
// that view. In a crowded tile (see LookSheet) it may stand for a group,
// `rows` then being all of it and index and name the first one's and the
// group's; it may be a tag, which has the index alone; and it points at a
// spot of the object that shows rather than at the middle.
struct LookLabel {
    int index = 0;
    QString name;
    QString tile;
    QPointF at;
    QRectF box;
    bool behind = false;
    bool tag = false;
    QVector<int> rows;
    QPointF point;
};
// What became of every object in one tile, as rows, each in one list:
// labelled with its index and name, tagged with its index alone, under a
// group's label or tag, shown but left out for want of room, hidden behind
// others, or out of the view (or hidden in the scene).
struct LookMarking {
    QString tile;
    bool crowded = false;
    QVector<int> labelled, tagged, grouped, leftOut, hidden, outOfView;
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

// The visible objects' meshes as triangles, placed, with the boxes that hold
// them. Making them takes longer than asking one view about them, so they
// are made once for all the views.
struct LookSolid {
    int row = 0;
    Mesh mesh;
    QMatrix4x4 transform;
    LookBox box;
    bool clear = false; // Glass, or an image with clear parts, which hide nothing for certain.
};
QVector<LookSolid> lookSolids(const QVector<SceneObject> &objects);
QVector<bool> behindOthers(const QVector<LookSolid> &solids, const QVector<LookMark> &marks, const LookView &view);
// The row of the object seen at each pixel of the view's picture, line by
// line, or -1 for none: the picture worked out from the meshes, which needs
// no GPU, to tell how much of an object shows and where.
QVector<int> rowsSeen(const QVector<LookSolid> &solids, const LookView &view);

// Objects that belong together, which a crowded tile labels as one and a
// long legend lists as one: rows in list order, under one name.
struct LookGroup {
    QString name;
    QVector<int> rows;
};
// Every mark in one group, those that belong with no other in one of their
// own, ordered by their first row. A parent and all below it are a group
// named after it, unless that is most of the scene. Of the rest, objects
// that touch are when they share a name or, following one another in the
// list, its first word ("Chair seat", "Chair leg": "Chair"), or when the
// same names follow one another and touch elsewhere too ("Pot", "Plant").
// Names that say nothing, such as a primitive's or one three quarters of
// the scene has, join nothing. The rows in apart, and hidden objects, stay alone.
QVector<LookGroup> lookGroups(const QVector<LookMark> &marks, const QVector<int> &apart = {});
// Rows as a person writes them, "0-3, 9, 12-41", ending in "…" after `most`
// runs when that is given.
QString rowRanges(const QVector<int> &rows, int most = 0);

// A line of a long legend, which has every index however many there are.
struct LegendLine {
    QVector<int> rows;
    QStringList names;
    QString base, kind;
    int groups = 1;     // How many of one name, as chairs of six parts each.
    bool visible = true;
    bool span = false;  // Names that differ in their number alone: first and last.

    // In full, or the plainer the less it has room for: 1 leaves out how
    // many objects, which the numbers say too, and 2 their kind.
    QString text(int plainer = 0) const;
};
// The groups by name, those of one name that follow one another on one line,
// and names that differ in a number alone too, one kind to a line; and while
// there are more lines than room, the kinds together, then neighbours, the
// shortest first.
QVector<LegendLine> legendLines(const QVector<LookMark> &marks, int room);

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
    // Per view, rowsSeen() for a crowded one (see crowdedTile()), empty for
    // the others; a crowded tile without it is labelled as a roomy one.
    QVector<QVector<int>> seen;
    // The rows asked for by name, labelled first and never in a group.
    QVector<int> focus;
};
// Whether a label on every object in the view would cover more than a third
// of its picture, which then shows labels rather than the scene.
bool crowdedTile(const LookSheet &sheet, int view);

// The sheet drawn: per tile its grid (the side views' in their own plane,
// the others' on the ground), its picture over that, the lights' and
// cameras' markers, the labels and the caption; and in a slot the tiles
// leave free, a legend of every object and the scale. pictures[i] is
// views[i]'s, of its area's size; one of another size is scaled to it.
// labels, when given, gets every label drawn, and markings what became of
// every object in each tile.
//
// A label sits on its object's middle when it fits inside the object as
// drawn, and beside it with a thin line to the middle when it doesn't, so a
// leg or a rod stays in sight; a label behind something else is drawn
// faint with a dashed edge.
//
// A crowded tile has labels only as far as the scene still shows between
// them: what is asked for first, then what shows the most of itself, a group
// (see lookGroups()) under one label unless its parts have room for their
// own. Once the labels have taken their share the rest get a tag, the index
// alone, and then nothing; what is behind others gets nothing at all. The
// legend, when it has too few lines for the objects, lists the groups, and
// neighbours together on a line as far as it must, so every index is in it.
QImage composeLookSheet(const LookSheet &sheet, const QVector<QImage> &pictures, QVector<LookLabel> *labels = nullptr,
                        QVector<LookMarking> *markings = nullptr);
