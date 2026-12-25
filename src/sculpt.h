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

struct Stroke {
    Brush brush = Brush::Draw;
    // The line, along the surface: see Sculptor::along() for one from a few
    // points, as a stroke is straight between those it is given.
    QVector<QVector3D> points;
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

// A mesh being sculpted. Making one sorts the whole mesh, some tenths of a
// second for a million points; after that a stroke costs only what it reaches.
// The result is the same however many threads there are.
class Sculptor {
public:
    // inward says that the mesh is turned inside out, as a mirrored one is.
    explicit Sculptor(const PolyMesh &mesh, bool inward = false);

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

private:
    struct Node {
        QVector3D low, high;
        int first = 0, count = 0; // Of its faces in m_order, when it is a leaf.
        int next = 0;             // Its second child; the first follows it.
        int leaf = -1;
    };
    struct Path;

    static int nodesFor(int faces);
    void build(int node, int first, int last, const std::vector<QVector3D> &middles, int threads);
    void enclose(Node *node) const;
    void refit(const std::vector<int> &moved);
    QVector3D normalAt(int vertex) const;
    QVector3D faceWay(int face) const;
    void smooth(const std::vector<int> &reached, const std::vector<float> &weights, const Stroke &stroke, std::vector<QVector3D> *moved);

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
};
