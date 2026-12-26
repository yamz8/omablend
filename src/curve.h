#pragma once

#include <QJsonValue>
#include <QPointF>
#include <QString>
#include <QVector>
#include <QVector3D>
#include <QSet>
#include <functional>

struct PolyMesh;

// A curve: a path through points, and the section drawn along it, which make
// a pipe, a cable, a rail or a frame. The object's mesh is made from it and
// keeps it (PolyMesh::curve), so its points can be moved at any time; to
// everything else, modifiers, cuts, materials, renders and exports, it is a
// mesh like any other. Changing that mesh by hand makes it a plain one.
//
// In a scene file it stands where the mesh would:
//
//   "mesh": {"curve": {"points": [[0, 0, 0], [1, 1, 0], [2, 0, 0]],
//                      "radius": 0.05}}
//
// A point is [x, y, z], in the object's own space, or, to say more of it:
//
//   {"at": [1, 1, 0], "corner": true, "size": 2, "tilt": 45}
//   {"at": [1, 1, 0], "in": [-0.4, 0, 0], "out": [0.4, 0, 0]}
//
// The path goes smoothly through a point that says nothing else, bends
// sharply at a "corner", and follows the handles "in" and "out", measured
// from the point, where it has them (one left out is the other's opposite).
// "size" makes the section larger or smaller there and "tilt" turns it, in
// degrees. "closed" joins the last point to the first.
//
// The section is a circle of "radius" with "sides" corners, or a "profile"
// of its own, [[x, y], ...]. "steps" is how many pieces each bend is drawn
// with. What differs from the defaults is all that is written.
struct CurvePoint {
    enum Handles { Smooth, Corner, Free };
    static constexpr float maxSize = 1000;
    static constexpr float maxTilt = 36000; // Either way.

    QVector3D at;
    Handles handles = Smooth;
    QVector3D in, out; // From the point; only when Free.
    float size = 1;
    float tilt = 0;

    bool operator==(const CurvePoint &other) const {
        return at == other.at && handles == other.handles && in == other.in && out == other.out && size == other.size
            && tilt == other.tilt;
    }
};

struct Curve {
    static constexpr int maxPoints = 10000, maxSteps = 64, minSides = 3, maxSides = 128;
    static constexpr float minRadius = 1e-4f, maxRadius = 1000;

    QVector<CurvePoint> points;
    bool closed = false;
    float radius = 0.1f;
    int sides = 16;
    int steps = 12;
    QVector<QPointF> profile; // Instead of the circle, when it has any.

    bool operator==(const Curve &other) const {
        return points == other.points && closed == other.closed && radius == other.radius && sides == other.sides
            && steps == other.steps && profile == other.profile;
    }
};

// The handles each point is drawn with, from the point: its own when Free,
// and otherwise what a smooth one or a corner comes to among its neighbours.
struct CurveHandles {
    QVector3D in, out;
};
QVector<CurveHandles> curveHandles(const Curve &curve);

// The path as it is drawn: places along it, with the section's size and turn
// at each, and the point each piece starts from.
struct CurvePath {
    QVector<QVector3D> places;
    QVector<float> sizes, tilts;
    QVector<int> from;
};
CurvePath curvePath(const Curve &curve);
// How long the path is, in the object's own space.
double curveLength(const Curve &curve);

// Why the curve makes no mesh at all, in plain English, or empty: too few
// points, or a profile that crosses itself.
QString curveProblem(const Curve &curve);
// Where the curve bends more tightly than its section is wide, so the
// surface folds into itself, in plain English, or empty.
QString curveFolds(const Curve &curve);
// The curve's mesh, keeping the curve; empty when curveProblem() says why.
PolyMesh curveMesh(const Curve &curve);

// The same curve with a point more on the piece after the one numbered, in its
// middle or so far along it, from 0 to 1, the path left just as it was.
Curve withPointAfter(const Curve &curve, int point, float along = 0.5f);

// What edit mode shows of a curve and lets a person move, its controls: each
// point and its two handles, numbered 3 * point + the part, the point itself
// being part 0.
enum CurvePart { PointPart, InPart, OutPart };
// Where each is, in the object's own space.
QVector<QVector3D> curveControls(const Curve &curve);
// Whether there is such a control: an open curve's ends each have one handle,
// as there is no path on the other side.
bool hasCurveControl(const Curve &curve, int control);
// Those on show, in order: every point, and the handles of a point that is
// chosen, or has one that is.
QVector<int> shownCurveControls(const Curve &curve, const QSet<int> &chosen);
// The curve with the chosen controls moved. A point takes its handles along,
// and a handle moved makes its point's its own, the other one staying in line
// where it was in line. bends says that this turns or stretches rather than
// moves, which for one smooth point alone does so to its handles.
Curve withControlsMoved(const Curve &curve, const QSet<int> &chosen, const std::function<QVector3D(const QVector3D &)> &move,
                        bool bends = false);

QJsonObject curveToJson(const Curve &curve);
// Reads it, or false with why: a sentence naming what is wrong.
// With tooLarge, one that only comes to too many points is read all the same
// and told there: a scene that has one can still be opened, and it mended.
bool curveFromJson(const QJsonValue &value, Curve *curve, QString *why, bool *tooLarge = nullptr);
// The same without asking whether a shape comes of it, which takes as long as
// making it: for who makes it next, or has no room for it.
bool curveFieldsFromJson(const QJsonValue &value, Curve *curve, QString *why);
