#pragma once

#include <QImage>
#include <QJsonObject>
#include <QMatrix4x4>
#include <QRect>
#include <QSet>
#include <QString>
#include <QVector>
#include <cmath>
#include <memory>
#include <vector>

#include "blend.h"
#include "matchpicture.h"
#include "matchscene.h"

// How a scene lies against a picture of what it should be: `omablend match`.
//
// A photograph doesn't say which of its pixels is which object, and its
// colours and its light are not the scene's. What the two share is where
// things end and where they turn. So the scene's own edges are found with rays
// (matchscene.h), and each is looked for in the picture along the way across
// it (matchpicture.h). One edge alone may find anything; those of one object
// together must move as one, so for each object the one shift, size and turn
// is found that lays most of its edges on edges of the picture, from far off
// in a small copy of it to a fraction of a pixel in the picture itself.
//
// A crowded picture has an edge near anywhere, so what an object finds is
// weighed against what it would find a little to the side: without a clear
// difference it isn't said to fit.
//
// Where the picture shows what is nothing (a clear or a plain background), the
// outlines are matched with the outline of what it does show, and with nothing
// else.
namespace Match {

// The shift, size and turn that take a group of edges onto the picture's.
struct Laid {
    double middleX = 0, middleY = 0;
    double right = 0, down = 0; // Pixels, at the middle.
    double larger = 0;          // As a share: 0.04 is 4% larger.
    double turned = 0;          // Radians, clockwise as seen.
    // What the edges can't tell: a straight one slides along itself unseen.
    bool knowsRight = false, knowsDown = false, knowsLarger = false, knowsTurned = false;
    void at(double x, double y, double *toX, double *toY) const;
};

// What one edge found.
struct Pull {
    bool found = false;
    float at = 0;     // How far along its way across, in pixels, from where it is.
    float beyond = 0; // How far of that the shift of its object leaves.
};

// Lays the edges at these places in the list on the picture. Looks up to
// `reach` pixels away, from `start` when it is given and only near that when
// `near` is set.
Laid lay(const Picture &picture, const QVector<Edge> &edges, const QVector<int> &places, double reach, std::vector<Pull> *pulls,
         const Laid *start = nullptr, int coarsest = 8);
// The share of the edges that have one of the picture's within `within` pixels
// where that puts them, and what it would be, on average, a little to the side.
double shareFound(const Picture &picture, const QVector<Edge> &edges, const QVector<int> &places, const Laid &laid, double within, double *byChance);

// One side of an object: edges of one kind that run alike, in line with one another.
// An object is laid as a whole, so one that is too wide by a tenth has three sides
// in place and the fourth beside its own, where nothing is.
struct OwnSide {
    QVector<int> places; // In the list of edges.
    bool lost = false;   // Most of it found nothing, or only strays.
    bool led = false;    // It was lost, and found by itself farther off.
    bool agrees = false; // Whether most of it is off by the same,
    double off = 0;      // which is so much, in pixels. Of one led by a turn, about so much.
    bool curved = false; // Whether it turns, as a round foot does, and so is off one way as a whole.
    bool isAstray(double by = 1.5) const { return agrees && std::abs(off) > by; }
};
QVector<OwnSide> sidesOf(const QVector<Edge> &edges, const QVector<int> &places);
// Of an object's sides, those too short to be looked for by themselves that go on in
// one another, as those along the foot of a bottle do: as one.
QVector<OwnSide> curvesOf(const QVector<Edge> &edges, const QVector<OwnSide> &sides);
// Says which sides are lost where their object lies. With `reach`, each of those is
// looked for by itself, up to so many pixels across: where most of it has an
// edge at one shift and turn, as grain and clutter don't, its pulls are made to lead there.
// Only shifts from `least` to `most` are looked at.
void judgeSide(const Picture &picture, const QVector<Edge> &edges, double reach, std::vector<Pull> *pulls, OwnSide *side, double least = -1e9, double most = 1e9);

// One line of the picture is one edge of the scene. Of two sides that lie apart and
// both found the same line, as a dark frame's own edge and that of its shadow, the
// one that is farther from it has found nothing. But a pipe that lies beside where it
// should, its left side on the picture's right one, looks the same: with `slips`, the
// picture, the side that has the line is led to the next one that way where there is
// one. That is for the objects `may` has, and how many sides were led on is returned.
int settleClaims(const QVector<Edge> &edges, const QVector<OwnSide *> &sides, std::vector<Pull> *pulls, const Picture *slips = nullptr, const QSet<int> &may = {});

// Where the picture has an end of something (see Scene::End). Its own edge is short, and
// what it finds may be anything; but the edges that run back from it are in the picture
// as far as the thing goes and no farther.
struct EndPull {
    bool found = false; // Whether it is known where it is,
    double off = 0;     // and how far out from where the scene has it, in pixels.
    std::vector<Pull> pulls; // Of its edges.
};
EndPull seekEnd(const Picture &picture, const Scene::End &end, double reach);

// How the light and dark on an object in the picture goes with the way its surface
// faces, where it does at all: not with a pattern on it, or in one even light.
struct Shading {
    bool tells = false;
    double told = 0; // How much of what differs from place to place its form explains, 0 to 1.
    // Where the surface faces another way than the picture has it, the worst first.
    struct Place {
        QPoint at;
        double lighter = 0; // How much lighter the scene's is there, of 1 from black to white, or darker below 0.
        QStringList parts;  // Of a blend, the part that is nearest, and the one it flows into there.
    };
    QVector<Place> places;
};

struct ObjectMatch {
    enum Verdict {
        Fits,    // On the picture's edges, to a pixel and a half or so.
        Doubtful, // As much of it as there is lies there, but that is little of it.
        Off,     // Its form is in the picture, elsewhere or not quite so.
        Missing, // Nothing in the picture is like it near there.
        Little,  // It shows too little edge to say.
        Hidden,  // Something is before it.
        Outside, // It isn't in the picture.
    };
    int row = -1;
    QString name, key;
    Verdict verdict = Little;
    int edges = 0;
    double found = 0, byChance = 0;
    double off = 0;  // The middle one of how far its edges are off, in pixels.
    double left = 0; // The same once it is laid as below.
    Laid laid;
    double depth = 0, unitsPerPixel = 0;
    QVector3D move; // What the shift is in the scene, square to the view.
    QRect box;      // Of its pixels in the picture.
    // Its shadows' edges, for those light throws.
    int shadowEdges = 0;
    double shadowFound = 0, shadowOff = 0;
    Laid shadow;
    Shading shading;
};

// Lays one object's edges on the picture, near or far off as it must, and says
// how well that went. `from` is a shift to try as well, as that of everything.
void place(const Picture &picture, const QVector<Edge> &edges, const QVector<int> &places, double reach, ObjectMatch *match, std::vector<Pull> *pulls,
           const Laid *from = nullptr, int coarsest = 4);

struct ViewMatch {
    QString picture, camera;
    View view;
    QSize size, whole; // Of the picture as it was matched, which all pixels here are of, and as it is.
    Picture::Ground ground = Picture::Full;
    QVector<ObjectMatch> objects;
    ObjectMatch all; // Every edge together: what moving the camera would mend.
    // Of the picture's things and the scene's together, the share both have; -1
    // for a picture that doesn't tell.
    double shared = -1;
    double onlyPicture = 0, onlyScene = 0; // As shares of what the picture's things cover.
    QRect pictureBox, sceneBox;            // The outline of it all in each.
    QVector<Edge> edges;
    std::vector<Pull> pulls;
    // Of all edges but shadows', those that lie on the picture's as they are,
    // and what chance would have it.
    double on = 0, onByChance = 0;
};

// Whether so much of an object is found, beside what chance finds, that it is
// said to fit. A thing hardly brighter than what is behind it stays below that
// in its right place too; but so does a wrong one before bricks, and the two
// can't be told apart.
inline bool isWellFound(double found, double byChance) { return found - byChance >= 0.6 * (1 - byChance); }
constexpr double onPixels = 1.5; // How far off still counts as on.
// Whether so many found are more than chance has it.
bool isFound(double found, double byChance);

// The eigenvalues of a symmetric matrix of n rows, and its vectors, one a column.
void eigen(std::vector<double> matrix, size_t n, std::vector<double> *values, std::vector<double> *vectors);

// What the scene is known by, beside its shapes.
struct Named {
    QString name, key;
    std::shared_ptr<const Blend> blend; // Where it is made of one, and the way into its own space.
    QMatrix4x4 inward;
};

ViewMatch compare(const Scene &scene, const View &view, const Picture &picture, const QVector<Named> &objects);

QString verdictName(ObjectMatch::Verdict verdict);
QJsonObject toJson(const ViewMatch &match);
// A line for each object, those that are off first.
QStringList toText(const ViewMatch &match, bool all);

// The scene drawn from where the picture is seen, to lay beside it: edges say
// where things end, and this how they are formed between.
//
// It is drawn in the picture's own light. What a surface looks like in soft light
// goes by the way it faces alone, and smoothly, so for each object the few numbers
// (spherical harmonics of the second order) are found that give its surface, as
// the scene has it, the colours the picture has in the same places. Then a
// form that is right looks the same in both, and where one is wrong the shade
// is, whatever the scene's own lights and colours are.
struct Forms {
    QImage scene; // Clear where nothing is.
    // Grey where both are as light, orange where the scene's is lighter, blue
    // where it is darker, yellow for what only the scene has there and purple for
    // what only the picture has. Null for a picture whose light and dark is mostly
    // something else than form: patterns, sharp shadows.
    QImage difference;
    double told = 0; // How much of the picture's light and dark the forms tell, 0 to 1.
};
Forms formsOf(const Scene &scene, const View &view, const Picture &picture, const QSize &size);

// The scene's edges over the picture, the picture and the scene's forms side by
// side, and the places where edges are farthest off, larger. Of one picture the
// first is as large as the picture is; several are a row each, so small that all
// can be looked at together.
struct Compared {
    const ViewMatch *match = nullptr;
    const Picture *picture = nullptr;
};
QImage sheet(const Scene &scene, const QVector<Compared> &views);
constexpr int widestSheet = 1800, tallestSheet = 2000; // Of several; larger is shrunk by who looks.

} // namespace Match
