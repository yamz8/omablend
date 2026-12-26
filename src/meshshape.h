#pragma once

#include <QPointF>
#include <QSet>
#include <QString>
#include <QVector3D>
#include <QVector>

#include <functional>

#include "meshedit.h"
#include "meshes.h"

// The modelling operations past moving, extruding and subdividing: insetting
// faces, bevelling edges, cutting loops, and making a solid by turning a
// profile, thickening an outline or drawing a section along a path. Like
// meshedit.h's, each is a function from one mesh (or some points) to the
// next, so it can be tested without a window and undone by keeping the mesh
// from before. Joining and cutting solids by one another is in
// meshboolean.h.
//
// What they give always passes isValidMesh(), faces the way the mesh it was
// made from did (outward, for a new solid), and is closed when what it was
// made from was. One that can't be done returns no mesh, and says why in
// `error`, in plain English, naming what was wrong and what would be
// accepted.
struct ShapeResult {
    PolyMesh mesh;
    // What was made, to take over the selection: see each function.
    QSet<int> faces;
    QSet<MeshEdge> edges;
    // The width, amount or slide used, which is less than was asked for when
    // that would have turned a face inside out.
    float used = 0;
    // Why it couldn't be done, or empty.
    QString error;
    // For a cut by several solids, the one that took nothing off, or empty.
    QString missed;
    // Whether the only thing wrong is that nothing would be left.
    bool nothing = false;
    // Whether it is that there would be more materials than one object can have.
    bool crowded = false;
    // Whether it is that it would have more than maxMadePoints.
    bool tooLarge = false;

    bool ok() const { return error.isEmpty(); }
};

constexpr int maxBevelSegments = 32;
constexpr int maxLoopCuts = 100;
constexpr int maxLatheSegments = 512;
// The most points a shape made from numbers may come to: a few of them say as
// much as fills all memory.
constexpr qint64 maxMadePoints = 3000000;

// Whether the mesh has no border: every edge is walked once each way for
// each pair of faces along it. A solid is, and a plane isn't.
bool isClosedMesh(const PolyMesh &mesh);
// The volume a closed mesh holds, negative when its faces point inward.
double meshVolume(const PolyMesh &mesh);

// Draws a border inside the faces, amount in from the edge of the region
// they make: faces that share an edge are inset together, with nothing
// between them, as extrudeFaces() lifts them together. The faces keep their
// numbers and are the result's `faces`; the quads round them come after the
// other faces. An amount too large for a face to keep its shape is brought
// down to just short of that. Faces that have no border, such as all of a
// closed mesh, can't be inset.
ShapeResult insetFaces(const PolyMesh &mesh, const QSet<int> &faces, float amount);

// Cuts the edges back into flat (one segment) or rounded faces, `width`
// from each edge along the faces beside it. `faces` are the new ones. Where
// several of the edges meet, the corner between them is filled, rounded
// when they are; where a bevelled edge ends among others, those are cut back
// by as much and the bevel ends in a small face between them. The mesh's own
// faces keep their numbers. The width is brought down to just short of where
// a face would turn inside out. An edge on the border of an open mesh has
// only one face, so it is passed over; so is an edge the mesh doesn't have.
ShapeResult bevelEdges(const PolyMesh &mesh, const QSet<MeshEdge> &edges, float width, int segments = 1);

// Cuts across the ring of quads that starts at an edge, `cuts` times, side
// by side. The ring goes both ways from the edge, through each quad to the
// edge opposite, and ends where it comes round to itself, at a border, or
// at a face that isn't a quad, which only gains the cut's corners in its
// edge. `edges` are the new loops. slide moves them all along the edges
// they cross, from 0, evenly spaced, toward 1 or -1, at the higher or the
// lower numbered end of the edge named, and is held just short of either.
ShapeResult loopCut(const PolyMesh &mesh, const MeshEdge &edge, int cuts = 1, float slide = 0);

// The solid a profile sweeps out turning round the Y axis: points of radius
// (x, never negative) and height (y), from one end to the other. A point on
// the axis is one vertex. An end off the axis is closed straight across to
// it, so [1, 0], [1, 2] is a cylinder; a profile whose last point is its
// first again goes round to itself and is closed as it is, so a circle off
// the axis is a torus. Less than 360 degrees, from +X toward +Z, is capped
// at both ends with the profile's own shape. `faces` are every face.
//
// With a thickness the profile isn't closed to the axis but is the outside of
// a wall that thick, open where its ends are off the axis: a lampshade from a
// slanted line, a bowl from a line that begins on the axis. The wall goes to
// the side the solid would be on, so what is drawn stays the size it was.
ShapeResult lathe(const QVector<QPointF> &profile, int segments = 32, float degrees = 360, float thickness = 0);
// Which ends of a profile lathe() would close straight across to the axis, as
// [radius, height]: none for one that comes round to where it began.
QVector<QPointF> closedEnds(const QVector<QPointF> &profile);

// A flat outline (X right, Y up, either way round) made `depth` thick, from
// -depth/2 to depth/2 along Z, with the holes cut through it. A face can't
// have a hole in it here, so a front with holes is split into a few faces
// between them. The outline and the holes may not cross or touch. `faces`
// are the front ones, facing +Z.
ShapeResult extrudeProfile(const QVector<QPointF> &outline, const QVector<QVector<QPointF>> &holes, float depth);

// The solid a flat profile makes drawn along a path. The profile's X points
// right and its Y up, looking back along the path at its start; it stays
// square to the path, mitred at each corner so it keeps its thickness, and
// turns no more than the path makes it. An open path is capped at both
// ends; a closed one goes on from its last point to its first. twist turns
// the profile that many degrees more over the whole path (whole turns, on a
// closed one). scales is its size along the path: none for 1 throughout,
// one for a size throughout, two for the start's and the end's, the size
// between them following the length, or one for each point of the path. A
// size of 0 at an end brings the solid to a point. `faces` are every face.
ShapeResult sweep(const QVector<QPointF> &profile, const QVector<QVector3D> &path, bool closed = false,
                  float twist = 0, const QVector<float> &scales = {});

// The same with more said of it: a turn of its own at each point, in degrees,
// besides the twist. With `folds` given, a path too tight for its profile, or
// one that doubles back, is drawn all the same and folds gets where it folds
// into itself, as something being shaped by hand has to be seen throughout; a
// size of 0 where there may be none is then next to nothing instead.
struct SweepOptions {
    bool closed = false;
    float twist = 0;
    QVector<float> scales, tilts;
    QString *folds = nullptr;
};
ShapeResult sweep(const QVector<QPointF> &profile, const QVector<QVector3D> &path, const SweepOptions &options);

// Flat regions with holes, for faces, which can't have any. A region is
// numbered points, named here only by number: loops[0] is its outline,
// counter-clockwise, and the rest its holes, clockwise; two loops may touch
// at a point they share, but not cross. turn(a, b, c) is 1 when a to b to c
// turns left, -1 right and 0 straight on, and must be exact, as every
// decision rests on it; distance(a, b) only chooses between good cuts.
using PointTurn = std::function<int(int a, int b, int c)>;
using PointDistance = std::function<double(int a, int b)>;
// The region as triangles, counter-clockwise, with corners only at its
// points and no point lying on a side. Empty when the loops aren't as above.
QVector<QVector<int>> trianglesWithin(const QVector<QVector<int>> &loops, const PointTurn &turn,
                                      const PointDistance &distance);
// The region as a few polygons with no holes, no point twice in any, its
// triangles joined up again for as long as that stays so.
QVector<QVector<int>> polygonsWithin(const QVector<QVector<int>> &loops, const PointTurn &turn,
                                     const PointDistance &distance);
