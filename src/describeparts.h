#pragma once

#include <QJsonArray>
#include <algorithm>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <unordered_set>

#include "backend.h"
#include "cuts.h"
#include "describe.h"
#include "modifiers.h"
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

// One connected piece of an object's evaluated mesh, in world space.
struct Part {
    Box box;
    QVector<QVector3D> points;
    // Its faces' normals and its edges' directions, each direction once.
    QVector<QVector3D> normals;
    QVector<QVector3D> edges;
    bool manyEdges = false;
    // Where its lowest and highest points are, seen from above.
    Patch bottom, top;
    // Its faces, by their place in the object's mesh.
    QVector<int> faces;
    // Whether it has an inside, and whether it is its own hull: a ball, a box
    // or a flat square, not a bowl or an L.
    bool closed = false, convex = false;
    // Its triangles, sorted the first time they are asked for by any thread.
    struct Surface {
        std::once_flag once;
        std::optional<TriangleTree> tree;
    };
    std::shared_ptr<Surface> surface = std::make_shared<Surface>();
};

// A part of more triangles than this is judged by its hull, as sorting them
// would take longer than everything else in the scene.
inline constexpr int mostTriangles = 1500000;

struct Shape;

// The part's triangles, or null when it has too many.
const TriangleTree *surfaceOf(const Shape &shape, const Part &part);

// An object as the description needs it.
struct Shape {
    bool mesh = false;
    bool visible = true;
    Box box;
    QVector<Part> parts;
    PolyMesh world;
    int vertices = 0, faces = 0;
    bool cut = false;
    // Where its lowest and highest points are, seen from above.
    Patch bottom, top;
    // How near counts as touching it (see describeTolerance).
    float tolerance = describeTolerance;
};

float toleranceOf(const Shape &a, const Shape &b);

Shape makeShape(const SceneObject &object);

// A pair of parts costs (axes) × (points of both) projections. A pair may
// take up to maxPairBudget of them, and all pairs together about
// sceneBudget, a fraction of a second; past its share a pair's face
// normals are sampled evenly to keep within it.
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
int candidatePairs(const Shape &a, const Shape &b);

PairResult compare(const Shape &a, const Shape &b, double pairBudget);

// Whether some part of a stands on some part of b: its lowest points within
// the tolerance of b's surface under them. contact is what compare() said.
bool restsOn(const Shape &a, const Shape &b, Contact contact);

// The nearest part of the others under the shape's lowest points and over its
// highest, by their place in the list, -1 for none: under it that is the floor.
struct Support {
    float belowGap = 0, aboveGap = inf;
    int below = -1, above = -1;
};
Support supportOf(const QVector<Shape> &shapes, const QVector<int> &others, int row);
// The same for each of the rows that is listed, by its place in shapes.
QVector<Support> supportsOf(const QVector<Shape> &shapes, const QVector<int> &rows, const QVector<bool> &listed);

// The pairs of these rows whose boxes are within the tolerance of each other,
// the first of each the lower, in order.
QVector<QPair<int, int>> nearPairs(const QVector<Shape> &shapes, const QVector<int> &rows);

struct PairContact {
    PairResult result;
    bool aOnB = false, bOnA = false;
};
// How each pair with one that is listed meets, worked out side by side, and
// with resting, which of the two stands on the other.
QVector<PairContact> contactsAmong(const QVector<Shape> &shapes, const QVector<QPair<int, int>> &pairs, const QVector<bool> &listed,
                                   bool resting = true);

// How each of these pairs of objects as shown meets, by themselves: only the
// objects named are measured. One that cuts its place in the other touches it.
QVector<PairResult> contactsOfPairs(const QVector<SceneObject> &shown, const QVector<QPair<int, int>> &pairs);

QJsonObject ref(const QVector<SceneObject> &objects, int row);

QString refText(const QJsonValue &value);

// A number for the text: three decimals at most, no trailing zeros. A gap has
// more when it is small, as a hair's breadth is what matters on something
// modelled in metres.
QString num(double value);
QString gapText(double value);
QString vecText(const QJsonValue &value);
QString sizeText(const QJsonValue &value);

// The parts of the text the short reading of a scene has as the long one does:
// its first line, and the lines on the lights, the environment and the
// animation.
QString headText(const QJsonObject &description);
QStringList stageText(const QJsonObject &description);

// What a mesh's attributes are, and between what values: the values
// themselves are in the file.
QJsonArray attributesReport(const PolyMesh &mesh);
// An object's own material and its others: which faces wear each, and how each looks.
QJsonArray materialsReport(const SceneObject &object, const QString &folder);

// The curve it is made from: how many points, how long and how thick, and the
// points themselves unless there are a great many.
QJsonObject curveReport(const Curve &curve);

// The row of the object with the lasting id, or -1.
int rowWith(const QVector<SceneObject> &objects, const QString &key);

QJsonArray modifiersJson(const QVector<SceneObject> &stored, const SceneObject &object);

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
