#pragma once

#include <QVector>
#include <memory>
#include <vector>

#include "blendfield.h"
#include "matchscene.h"

// How a scene's edges move when the scene changes a little, told without
// making it anew: neither its shapes' trees nor a ray is needed for it, only
// where each point of a shape has gone. Fitting asks that of every number at
// every step (see matchfitter.h).
//
// An edge is held to what it lies on. The rim of a thing goes where that thing
// goes there, but only straight out: a ball that turns has the same outline. An
// edge between two surfaces that go through one another stays on both. A
// shadow's is the light's way past what casts it, onto what it falls on. And the
// skin of a blend, which has no points of its own from one mesh to the next, goes
// out by what its distance there falls, over how steeply that grows.
namespace Match {

// A scene in one set of numbers, with nothing in it to throw rays at.
struct Laying {
    PathTrace::SceneCopy copy;
    std::vector<View> views;
    QVector<Light> lights;
    // The blend of each body whose mesh is just that blend's skin, or none.
    std::vector<std::shared_ptr<const Blend>> blends;

    Laying() = default;
    Laying(const QVector<SceneObject> &objects, PathTrace::SceneCopy copy, std::vector<View> views);
};

// Which parts of a blend are others than they were in one of as many parts.
std::vector<char> partsChanged(const Blend &before, const Blend &after);

class Moves {
public:
    // `edges` are the scene's as it was looked at, those with no `trusted` left out.
    Moves(const Scene &scene, const std::vector<View> &views, Laying at, const QVector<Edge> &edges, const std::vector<double> &trusted);
    ~Moves();

    // How far each edge goes along its own way across when the one scene is
    // changed into the other, in pixels. The first is the scene as it is, in
    // which nothing but the skin of a blend may be another than it had. Right
    // for as long as they go a pixel or so. False when some shape is made of
    // other faces, which only making it all tells of.
    bool to(const Laying &from, const Laying &other, float *off) const;

private:
    struct Side {
        int body = -1; // In the copy.
        V3 place;      // In its own space.
        int points[3] = {};
        float shares[3] = {};
        // Of a blend's skin: the way out of it there, for so much of a fall in its distance.
        double field = 0, way[3] = {};
        BlendField::Pieces near; // The pieces that have a say there.
    };
    struct Hold {
        enum How { Nothing, All, Outward, Both, Cast };
        How how = Nothing;
        int edge = 0;
        Side side, other;     // What it is on, and what else: the second surface, or what a shadow falls on.
        double place[3] = {}; // In the scene.
        // The way the first surface faces, or 0 for one that takes the edge
        // along whichever way it goes, and the way the other does.
        double out[3] = {}, across[3] = {};
        double from[3] = {};  // Where the light passes what casts a shadow.
        // Square to the edge in the picture, right and down. The edge's own way
        // across is read from pixels and a few degrees off, and what goes along
        // an edge is not to look as if it went across.
        double square[2] = {};
    };
    struct Change;
    bool goes(const Side &side, const Change &change, double by[3]) const;
    Side sideOf(const Scene &scene, const Hit &hit) const;
    bool skin(Side *side, const double place[3]) const;
    void hold(const Scene &scene, const Edge &edge, Hold *hold) const;
    void turn(Hold *hold) const;

    const QVector<Edge> m_edges;
    std::vector<View> m_views;
    Laying m_at;
    std::vector<std::unique_ptr<const BlendField>> m_fields; // For each body.
    std::vector<char> m_alike; // Whether its mesh has the faces the scene's has.
    std::vector<Hold> m_holds;
};

} // namespace Match
