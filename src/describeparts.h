#pragma once

#include <QJsonArray>
#include <QMatrix4x4>
#include <algorithm>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "modifiers.h"
#include "particlescene.h"
#include "trianglecontact.h"

// What the files that make up `omablend describe` share, and nothing else
// should.

namespace describing {

inline constexpr float inf = std::numeric_limits<float>::infinity();

// A number as an agent wants to read it: worked-out values (a turned
// corner, a sum of offsets) carry float noise in their last digits, so
// they are put on the nearest hundred-thousandth, and -0 is 0.
double clean(double value);

// A value as it was typed, the short number a float holds, as check writes
// it: 0.6, not 0.6000000238.
double typed(float value);
QJsonArray typedVec(const QVector3D &v);

struct Box {
    QVector3D min{inf, inf, inf}, max{-inf, -inf, -inf};
    bool valid() const { return min.x() <= max.x(); }
    void add(const QVector3D &p) {
        for (int i = 0; i < 3; ++i) {
            min[i] = std::min(min[i], p[i]);
            max[i] = std::max(max[i], p[i]);
        }
    }
    void add(const Box &other) {
        if (other.valid()) {
            add(other.min);
            add(other.max);
        }
    }
    QVector3D size() const { return max - min; }
    QVector3D center() const { return (min + max) / 2; }
};

// How far apart two boxes are along the axis that separates them most;
// zero or less when they meet or overlap on every axis.
float boxGap(const Box &a, const Box &b);
// Whether the one box is all in the other.
bool isIn(const Box &one, const Box &other, float tol);

// A rectangle on the ground plane, X then Z.
struct Patch {
    float x0 = inf, x1 = -inf, z0 = inf, z1 = -inf;
    void add(const QVector3D &p) {
        x0 = std::min(x0, p.x());
        x1 = std::max(x1, p.x());
        z0 = std::min(z0, p.z());
        z1 = std::max(z1, p.z());
    }
};

bool patchesMeet(const Patch &a, const Patch &b, float tol);

// What is measured of a scene and could be measured again: its points where they
// stand, its triangles sorted. All of it at once is gigabytes in a scene of
// thousands of finely made objects, so only so much is kept, and what was
// longest not asked for makes room.
class Kept {
public:
    // A place for one such thing, by whatever it belongs to.
    struct Place {
        std::mutex making;
        std::shared_ptr<const void> thing;
        std::atomic<quint64> asked{0};
        size_t bytes = 0;
    };

    // What is in the place, made first when nothing is.
    // It lives as long as it is held.
    template <typename Thing, typename Make>
    std::shared_ptr<const Thing> of(Place &place, const Make &make);

private:
    void keep(Place &place, size_t bytes);

    static constexpr size_t most = size_t(256) << 20;
    std::mutex m_lock;
    std::vector<Place *> m_places;
    size_t m_bytes = 0;
    std::atomic<quint64> m_asked{0};
};

// One connected piece of a mesh, whatever object has it.
struct Piece {
    // Its vertices and its faces, by their place in the mesh, and how many
    // triangles those are.
    QVector<int> points, faces;
    qsizetype triangles = 0;
    // Whether it has an inside, and whether that is on the side its faces
    // look to, as an object turned inside out has it.
    bool closed = false, inward = false;
    // Whether it is the wall of a hollow in another piece, which has its faces
    // too: by itself it is nothing that could stand or be stood on.
    bool wall = false;
    // Whether it is inside out: closed and no hollow's wall, and looking inward
    // at its outermost places too.
    bool insideOut = false;
    // What it holds, less for a hollow in it. Only of a closed one.
    double volume = 0;
    // Which two faces meet at each of its edges, when that is so of all of them
    // and there is no hole through it; else it isn't its own hull.
    bool plain = false;
    // An earlier piece of this same mesh that is this one slid along, so it bends
    // the same way. -1 when it is the first, or not a copy of a letter.
    int like = -1;
    // Whether it is its own hull, when that was worked out with the glyph:
    // -1 unknown, 0 no, 1 yes. A uniform scale does not change it.
    signed char convex = -1;
    QVector<std::pair<int, int>> seams;
    // The edges round an open one.
    QVector<std::pair<int, int>> rim;
    mutable Kept::Place order;
};

// What is so of a mesh wherever it stands, worked out once for all that share it.
struct Form {
    PolyMesh mesh;
    int used = 0; // Its vertices that some face has.
    std::vector<Piece> pieces;
    // Whether the pieces were looked at edge by edge: letters, which are always solid, aren't.
    bool measured = false;
};

// How a mesh is made up, by its pieces: how many of them are inside out, and
// the edges that no other face meets.
struct Soundness {
    int pieces = 0, insideOut = 0;
    qsizetype looseEdges = 0;
    double volume = 0; // At scale 1.
};
Soundness soundnessOf(const Form &form);
std::shared_ptr<const Form> formOf(const PolyMesh &mesh);
// "Cup [3] is inside out ...", or empty.
QString insideOutText(const QString &object, const Soundness &sound);

// And what is so of it at one scale, but for how large it is all in all.
struct Cast {
    struct Ways {
        // The directions of its faces and of its edges, each once.
        QVector<QVector3D> normals, edges;
        bool manyEdges = false;
    };
    struct Side {
        // Whether the piece is its own hull: a ball, a box or a flat square, not a
        // bowl or an L.
        bool convex = false;
        mutable Kept::Place ways;
    };
    std::shared_ptr<const Form> form;
    QVector3D scale;
    bool mirrored = false;
    std::vector<Side> pieces;
    mutable Kept::Place mesh; // At that scale.
};

// One connected piece of an object, where it is in the scene.
struct Part {
    Box box;
    // Where its lowest and highest points are, seen from above.
    Patch bottom, top;
    // Whether it has an inside, whether it is its own hull, and whether it is
    // only the wall of another's hollow.
    bool closed = false, convex = false, wall = false;
    // Whether all of its underside, or its upper side, is at one level, as a
    // box's is: then its level says all there is to say of it.
    bool levelUnder = false, levelOver = false;
};

// Where the sorted triangles of an object's parts are kept, a place for each that
// was asked for: few are, and a scene may have millions of parts.
class Surfaces {
public:
    Kept::Place &of(int part) {
        const std::lock_guard held(m_lock);
        return m_places[part];
    }

private:
    std::mutex m_lock;
    std::unordered_map<int, Kept::Place> m_places; // One stays where it is as more come.
};

// An object's points and directions in the scene.
struct Placed {
    struct Piece {
        QVector<QVector3D> points, normals, edges;
        bool manyEdges = false;
    };
    QVector<QVector3D> vertices;
    std::vector<Piece> pieces;
};

// A part of more triangles than this is judged by its hull, as sorting them
// would take longer than everything else in the scene.
inline constexpr int mostTriangles = 1500000;

// The parts of an object sorted by where they are, as an array of a hundred by a
// hundred bricks has ten thousand and two such walls a hundred million pairs.
class PartsByPlace {
public:
    explicit PartsByPlace(const QVector<Part> &parts);
    // Which of them may be within that of the box, in their order.
    void near(const Box &box, float within, std::vector<int> *found) const;
    // What they are sorted by along an axis: twice the middle of the box, and 0
    // where that is no number. One with nothing in it has none, nor one from
    // minus to plus infinity, as a huge mesh at a huge scale comes to; and
    // sorting by what is no number may run past the end of the list.
    static float placeOf(const Box &box, int axis);

private:
    struct Node {
        Box box;
        int first, count; // Of m_order; count is 0 where it has two below it.
        int right = 0;    // The left one comes right after.
    };
    int split(const QVector<Part> &parts, int first, int count);
    std::vector<Node> m_nodes;
    std::vector<int> m_order;
};

// An object as the description needs it.
struct Shape {
    bool mesh = false;
    bool visible = true;
    Box box;
    QVector<Part> parts;
    std::shared_ptr<const PartsByPlace> byPlace; // Where it has more than a few.
    std::shared_ptr<const Cast> cast;
    // Where the mesh as it is stored goes, and how it is turned.
    QMatrix4x4 transform, turn;
    int vertices = 0, faces = 0;
    bool cut = false;
    // Where its lowest and highest points are, seen from above.
    Patch bottom, top;
    // How near counts as touching it (see describeTolerance).
    float tolerance = describeTolerance;
    std::shared_ptr<Kept> kept;
    std::shared_ptr<Kept::Place> placed;
    std::shared_ptr<Surfaces> surfaces;
};

// Its vertices in the scene, made anew.
QVector<QVector3D> worldVertices(const Shape &shape);

std::shared_ptr<const Placed> placedOf(const Shape &shape);
// One piece of that, in the scene: its points, and the directions the
// separating-axis test wants. Made when a pair is actually compared, not for
// every letter of a long text.
Placed::Piece placedPiece(const Shape &shape, int part);

// The part's triangles in the scene, or null when it has too many.
std::shared_ptr<const TriangleTree> surfaceOf(const Shape &shape, int part);

float toleranceOf(const Shape &a, const Shape &b);

// The shapes of the objects in these rows, by their place in the list; the rest
// are left empty.
QVector<Shape> shapesOf(const QVector<SceneObject> &objects, const QVector<int> &rows);

// A pair of parts costs (axes) × (points of both) projections. A pair may
// take up to maxPairBudget of them, and all pairs together about
// sceneBudget, a fraction of a second; past its share a pair's face
// normals are sampled evenly to keep within it.
// How many pairs of parts are compared in all before each two objects get only so
// many: some seconds of them. No scene that isn't made to has a tenth of it.
inline constexpr double mostPartPairs = 2e6, fewestPartPairs = 64;
inline constexpr double maxPairBudget = 4e6, minPairBudget = 1e5, sceneBudget = 1.5e8;

enum class Contact { Apart, Touching, Overlapping };

struct PairResult {
    Contact contact = Contact::Apart;
    float depth = 0;
    bool sampled = false;
    // Judged by the hulls of shapes that aren't their own, for being too large.
    bool byHull = false;
    Box where;
};

// How many pairs of parts of the two lie within the tolerance by their boxes.
// No more than `most` are counted.
double candidatePairs(const Shape &a, const Shape &b, double most);

// Of two with very many parts near each other only the first mostParts pairs of
// them are compared, and the result is then sampled.
PairResult compare(const Shape &a, const Shape &b, double pairBudget, double mostParts = inf);

// How one stands on another: by its lowest points, or only by some other place of
// its underside, on a slope or an edge. The second matters to what would float
// but for it: a trunk stands in its pot, though it leans over a leaf.
enum class Stand { None, Leans, Stands };

// How some part of a stands on some part of b. contact is what compare() said.
Stand restsOn(const Shape &a, const Shape &b, Contact contact, double mostParts = inf);

// The nearest part of the others under the shape's lowest points and over its
// highest, by their place in the list, -1 for none: under it that is the floor.
struct Support {
    float belowGap = 0, aboveGap = inf;
    int below = -1, above = -1;
};
Support supportOf(const QVector<Shape> &shapes, const QVector<int> &others, int row);
// The same for each of the rows that is listed, by its place in shapes.
QVector<Support> supportsOf(const QVector<Shape> &shapes, const QVector<int> &rows, const QVector<bool> &listed);

// For one that floats, what it would meet first on its way down by any of its
// underside, when that is nearer than what is under its lowest points, or what it
// is sunk into where that is a slope.
void fallsOnto(const QVector<Shape> &shapes, const QVector<int> &rows, const QVector<int> &floating, QVector<Support> *supports);

// The pairs of these rows whose boxes are within the tolerance of each other,
// the first of each the lower, in order.
QVector<QPair<int, int>> nearPairs(const QVector<Shape> &shapes, const QVector<int> &rows);

struct PairContact {
    PairResult result;
    Stand aOnB = Stand::None, bOnA = Stand::None;
};
// How each pair with one that is listed meets, given to tell in their order, and
// with resting, which of the two stands on the other. Worked out side by side, a
// stretch of them at a time, as all of them may be more than there is room for.
// Copies of one shape are compared once, not once per copy. Two casts that
// differ only by a slide are compared once for that slide, and the meeting is moved.
void meetings(const QVector<Shape> &shapes, const QVector<QPair<int, int>> &pairs, const QVector<bool> &listed,
              const std::function<void(int a, int b, const PairContact &)> &tell, bool resting = true);

// How many pairs compare() has worked out since the count was cleared. A test
// uses it: identical shapes must not be compared once for every copy.
qint64 describeComparisons();
void resetDescribeComparisons();
// How many parts supportOf() has gone on to measure since the count was cleared.
// A part wholly above an object is not under it, and must not be counted once
// for every letter.
qint64 describeSupportChecks();
void resetDescribeSupportChecks();

// How each of these pairs of objects as shown meets, by themselves: only the
// objects named are measured. One that cuts its place in the other touches it.
QVector<PairResult> contactsOfPairs(const QVector<SceneObject> &shown, const QVector<QPair<int, int>> &pairs);

QJsonObject ref(const QVector<SceneObject> &objects, int row);

QString refText(const QJsonValue &value);

// A number for the text: three decimals at most, no trailing zeros. A gap has
// more when it is small, as a hair's breadth is what matters on something
// modelled in metres.
QString num(double value);
// How much a camera's entry says it sees: "field of view 50", or of one without
// perspective "no perspective, height 2".
QString lensText(const QJsonObject &camera);
QString gapText(double value);
QString vecText(const QJsonValue &value);
QString sizeText(const QJsonValue &value);

// The parts of the text the short reading of a scene has as the long one does:
// its first line, and the lines on the lights, the environment and the
// animation.
QString headText(const QJsonObject &description);
QStringList stageText(const QJsonObject &description);
QStringList leftOutText(const QJsonObject &description);

// What a mesh's attributes are, and between what values: the values
// themselves are in the file.
QJsonArray attributesReport(const PolyMesh &mesh);
// An object's own material and its others: which faces wear each, and how each looks.
QJsonArray materialsReport(const SceneObject &object, const QString &folder);

// The curve it is made from: how many points, how long and how thick, and the
// points themselves unless there are a great many.
QJsonObject curveReport(const Curve &curve);
// The blend as the file has it, with "hidden" on each part that can't be seen.
QJsonObject blendReport(const Blend &blend);

// The row of the object with the lasting id, or -1.
int rowWith(const QVector<SceneObject> &objects, const QString &key);

QJsonArray modifiersJson(const QVector<SceneObject> &stored, const SceneObject &object);
// What grows on it: each as the file has it, with what it comes to in words.
QJsonArray hairJson(const SceneObject &object);
// How many of each of a scene's clouds of particles a plain render and the
// window draw, worked out when it is first asked for.
struct ParticlesDrawn {
    bool known = false;
    std::vector<ParticleCloud> clouds;
    std::vector<qsizetype> inRender, inWindow;
};
// What it gives off, and where that is at the frame. shown is the scene as it
// is there.
QJsonArray particlesJson(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown, int row, const Timing &timing, int frame, ParticlesDrawn *drawn);

void rigReport(const QVector<SceneObject> &stored, int row, const QStringList &troubles, QJsonObject *entry);
QJsonArray tracksJson(const QVector<Track> &tracks);

QJsonObject warning(const QString &code, const QString &message, const QJsonArray &objects = {});

// Whether the object has the one in the row cut out of it, as shown.
bool hasCutOut(const QVector<SceneObject> &stored, const SceneObject &object, int with);

// Whether one of the two is made with the other, as a boolean and a recipe
// are: stones lie on the ground they are given, and a fence on its curve, so
// that they touch is meant.
bool madeWith(const SceneObject &a, const SceneObject &b);

} // namespace describing
