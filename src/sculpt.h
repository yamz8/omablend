#pragma once

#include <QString>
#include <QStringList>
#include <QVector3D>
#include <QVector>

#include <vector>

#include "meshes.h"
#include "topology.h"

// Sculpting: a stroke pushes, smooths or gathers the points of a mesh within
// a radius of a line along its surface. Faces are never made or taken away
// (see remesh.h for that), so everything else about the mesh stays as it was.
//
// A stroke is one sweep, however closely its points are given: each point of
// the mesh is moved once, by how near the line it is. So `amount` is what is
// got, a ridge 0.1 high for 0.1, and a line that crosses itself isn't twice as
// high where it does. Whoever wants more goes over it again.

enum class Brush {
    Draw,    // Raises the surface the way it faces on the whole under the brush.
    Inflate, // Pushes every point out the way it faces itself.
    Crease,  // A sharp ridge or, below 0, a groove, drawn in towards the line.
    Grab,    // Moves what is there by `move`.
    Smooth,
    Flatten, // Towards the plane that lies best through what is there.
    Pinch,   // Gathers points towards the line, along the surface.
    Rough,   // Bumps and hollows with no order to them, as stone has.
    Mask,    // Holds points still for the strokes that follow.
};
enum class Falloff { Smooth, Round, Sharp, Flat };

QString brushName(Brush brush);
bool brushFromName(const QString &name, Brush *brush);
QStringList brushNames();
QString falloffName(Falloff falloff);
bool falloffFromName(const QString &name, Falloff *falloff);
QStringList falloffNames();
// Whether its amount is a length, rather than a share from 0 to 1.
bool movesByLength(Brush brush);
// What a stroke has when nothing is said of it.
float usualAmount(Brush brush, float radius);
Falloff usualFalloff(Brush brush);

struct Stroke {
    Brush brush = Brush::Draw;
    // The line, along the surface: see Sculptor::along() for one from a few
    // points, as a stroke is straight between those it is given.
    QVector<QVector3D> points;
    // How hard a pen was pressed at each of the points, 0 to 1, by which the
    // amount goes; none for all of it everywhere.
    QVector<float> pressure;
    // The whole mesh instead of a line: for inflate, smooth, rough and mask.
    bool everywhere = false;
    float radius = 0.1f; // Everywhere, how wide the bumps or the smoothing are.
    float amount = 0;
    Falloff falloff = Falloff::Smooth;
    QVector3D move;
    // The same again mirrored across x = 0 (1), y = 0 (2) and z = 0 (4), or
    // any of them together, as `centre` has 0.
    int mirror = 0;
    QVector3D centre;
};

// A smooth line through all of these points, in steps no longer than this.
QVector<QVector3D> lineThrough(const QVector<QVector3D> &points, float step);
// The pressures at the points of that line, from those at the points given.
QVector<float> pressuresThrough(const QVector<QVector3D> &points, const QVector<float> &pressure, float step);

// A mesh being sculpted. Making one sorts the whole mesh, some tenths of a
// second for a million points; after that a stroke costs only what it reaches.
// The result is the same however many threads there are.
class Sculptor {
public:
    // inward says that the mesh is turned inside out, as a mirrored one is.
    explicit Sculptor(const PolyMesh &mesh, bool inward = false);
    ~Sculptor();
    Sculptor(const Sculptor &) = delete;
    Sculptor &operator=(const Sculptor &) = delete;

    const PolyMesh &mesh() const { return m_mesh; }
    // How much each point is held still, 0 to 1; empty when none is.
    const QVector<float> &mask() const { return m_mask; }
    void setMask(const QVector<float> &mask) { m_mask = mask; }

    struct Hit {
        int face = -1;
        QVector3D at, normal; // The normal faces out, whichever side was met.
        float distance = 0;
        bool hits() const { return face >= 0; }
    };
    // The first of the surface a ray meets; way is of length 1.
    Hit first(const QVector3D &from, const QVector3D &way) const;
    Hit nearest(const QVector3D &point) const;
    // The same, for one close to where another was found: the search is over
    // sooner, as it needn't go farther than that.
    Hit nearest(const QVector3D &point, const Hit &neighbour) const;
    // A smooth line through these points, in steps short enough for a stroke of
    // this radius, laid on the surface.
    QVector<QVector3D> along(const QVector<QVector3D> &points, float radius) const;
    // How long the edges are round a face, on average.
    float spacingAt(int face) const;

    struct Result {
        qsizetype points = 0; // How many were within reach and not held still.
        QString error;
        bool ok() const { return error.isEmpty(); }
    };
    Result apply(const Stroke &stroke);

    // A stroke while it is drawn. begin() takes all of it but its line, and
    // extend() the places it has gone through so far, which need not be on the
    // surface: they become the line along() makes of them. What it does shows in
    // shown() and shownMask(), and each step costs what the new end of the line
    // reaches, however long the rest is. mesh(), and what first() and nearest()
    // find, stay as they were before the stroke until finish(), which leaves
    // just what apply() of the whole would.
    void begin(const Stroke &stroke);
    // Makes the copies the first stroke would otherwise have to wait for.
    void ready();
    // The points that show elsewhere, or are held otherwise, than before.
    std::vector<int> extend(const QVector<QVector3D> &places, const QVector<float> &pressure = {}, const QVector3D &move = {});
    std::vector<int> finish(Result *result = nullptr);
    std::vector<int> abandon();
    bool drawing() const { return m_drawing; }
    const QVector<QVector3D> &shown() const { return m_drawing ? m_shown : m_mesh.vertices; }
    const QVector<float> &shownMask() const { return m_drawing ? m_shownMask : m_mask; }
    // Where a place on the surface shows while a stroke is drawn.
    QVector3D shownAt(const Hit &hit) const;

    // The same faces with their points elsewhere, as after an undo: quicker than
    // to sort the mesh again. Answers which moved.
    std::vector<int> moveTo(const QVector<QVector3D> &vertices);
    // How many threads smoothing has started, ever. A test counts these.
    int threadsStarted() const { return m_started; }

private:
    struct Node {
        QVector3D low, high;
        int first = 0, count = 0; // Of its faces in m_order, when it is a leaf.
        int next = 0;             // Its second child; the first follows it.
        int leaf = -1;
    };
    struct Path;
    // What a stroke does to the points of some leaves, in the leaves' order.
    struct Pushed {
        std::vector<int> points;
        std::vector<float> weights;
        std::vector<QVector3D> moved;
    };

    std::vector<Path> pathsOf(const Stroke &stroke) const;
    std::vector<int> leavesNear(const std::vector<Path> &paths, float radius, size_t fromPiece) const;
    Hit nearestWithin(const QVector3D &point, float least) const;
    void wake(const std::vector<int> &leaves);
    void orient(Path *path, const Stroke &stroke, size_t from) const;
    float bluntness(const Stroke &stroke) const;
    Pushed push(const Stroke &stroke, const std::vector<Path> &paths, const std::vector<int> &leaves, float blunt, const QVector3D *others);
    QString troubleWith(const Stroke &stroke) const;
    static int nodesFor(int faces);
    void build(int node, int first, int last, const std::vector<QVector3D> &middles, int threads);
    void enclose(Node *node) const;
    void refit(const std::vector<int> &moved);
    QVector3D normalAt(int vertex) const;
    QVector3D faceWay(int face) const;
    // others is where the points out of reach are.
    void smooth(const std::vector<int> &reached, const std::vector<float> &weights, const Stroke &stroke, const QVector3D *others, std::vector<QVector3D> *moved);

    PolyMesh m_mesh;
    std::shared_ptr<const VertexFaces> m_around;
    QVector<float> m_mask;
    float m_facing = 1;
    std::vector<Node> m_nodes;
    std::vector<int> m_leaves;     // The nodes that are leaves.
    std::vector<int> m_order;      // The faces, leaf by leaf.
    std::vector<int> m_leafOf;     // Of each face.
    std::vector<int> m_points;     // The points, by the first leaf that has them.
    std::vector<int> m_firstPoint; // Of each leaf, and one past the last.
    std::vector<int> m_local;      // Of each point: its place in the stroke, or -1.
    // The points' normals, worked out leaf by leaf as strokes come by: a leaf's
    // are good while it has the number of the mesh as it now is.
    std::vector<QVector3D> m_normals;
    std::vector<int> m_wokenAt;
    int m_state = 1;
    int m_started = 0;

    // The stroke being drawn.
    bool m_drawing = false;
    Stroke m_stroke;
    float m_blunt = 0;
    std::vector<Path> m_paths;
    QVector<QVector3D> m_unlaid; // Its line before it was laid on the surface.
    QVector<QVector3D> m_shown;
    QVector<float> m_shownMask;
    std::vector<int> m_touched; // Every point it has moved or held.
    std::vector<char> m_isTouched;
};
