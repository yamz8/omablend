#pragma once

#include <QSet>
#include <QSize>
#include <QString>
#include <QVector>
#include <algorithm>
#include <memory>
#include <vector>

#include "pathparts.h"
#include "pathscene.h"

// A scene as a picture's outlines see it, for `omablend match` (see match.h):
// not its colours or its light, but which object is where, how far off and
// which way it faces, and where the edges between them are, to a fraction of a
// pixel. Rays find all of it, so there is no GPU, and a scene that differs in
// one number can be asked where one edge went for the price of a few rays,
// which is what fitting does thousands of times.
namespace Match {

using PathTrace::parts::V3;

// Where a picture is taken from. Points of the picture are in its pixels from
// the top left, a pixel's middle at a half.
struct View {
    QString name;
    QSize size;
    V3 place, right, up, ahead;
    // Half the picture's height one unit ahead; or, for a picture drawn with
    // no perspective, anywhere.
    double halfHeight = 1;
    bool parallel = false;
    // How a lens bends what should be straight: how much farther from the middle
    // things come, as a share, for each square of half the picture's height.
    // Below 0 lines bulge outward, as most lenses have it. At the middle of the
    // picture's top and bottom nothing moves, so the field of view stays what it is.
    double bend = 0;

    static View through(const PathTrace::Eye &eye, const QSize &size);
    // Without perspective: looking along `ahead` with `middle` in the middle
    // and `height` scene units from top to bottom. The eye is `far` back.
    static View along(const QVector3D &ahead, const QVector3D &up, const QVector3D &middle, double height, double far, const QSize &size);

    // A ray whose length ahead is 1, so that what it meets at t is t deep.
    void ray(double x, double y, V3 *from, V3 *way) const;
    // False for a point behind the eye.
    bool project(V3 point, double *x, double *y) const;
    // From where a straight picture has a point to where this one does, both
    // from the middle and in halves of the picture's height.
    void bent(double *right, double *up) const {
        const double by = 1 + bend * (*right * *right + *up * *up - 1);
        *right *= by, *up *= by;
    }
    // Every how manyth pixel to look at for about so many across.
    int every(int across) const { return std::max(1, int(size.width() / double(across) + 0.2)); }
    // How large a pixel is at that depth, in scene units.
    double pixel(double depth) const { return 2 * halfHeight * (parallel ? 1 : depth) / size.height(); }
};

// The lights whose shadows have an edge worth looking for: suns, spots and
// points, and the sun of a sky or of the studio.
struct Light {
    int row = -1; // The object's place in the scene, or -1 for the environment's.
    bool sun = false;
    V3 toward;    // To the sun.
    V3 place;
};

// What a ray meets.
struct Hit {
    int body = -1; // In the scene's bodies, or -1 for nothing.
    int row = -1;  // The object's place in the scene.
    float depth = 0;
    V3 point;
    V3 flat;       // The way the surface faces, toward the eye.
    V3 smooth;     // The same as it is shaded.
    int triangle = -1; // Of the body's shape, and where in it.
    float u = 0, v = 0;
    // A bit for each light: whether it faces it well, and whether it is lit.
    quint8 faces = 0, lit = 0;
    int shade[3] = {-1, -1, -1}; // What keeps each light off, by its place in the scene.
    bool nothing() const { return body < 0; }
};

// An edge, as a point of the picture and the way across it, from the side of
// the object it belongs to toward the other.
struct Edge {
    enum Kind {
        Outline, // Another object, or nothing, is behind it.
        Fold,    // The object goes on farther off behind it.
        Crease,  // Its surface turns.
        Paint,   // Its material changes.
        Shadow,  // A shadow ends on it.
    };
    Kind kind = Outline;
    int view = 0;
    float x = 0, y = 0, nx = 1, ny = 0;
    int owner = -1; // The object's place in the scene; a shadow's is what casts it.
    int on = -1;    // What a shadow lies on, or what an outline is seen against, or -1.
    int body = -1;
    int light = -1;
    bool litInside = false;
    // Whether the other object touches it there, rather than being behind.
    bool meets = false;
    V3 smoothA, smoothB; // The ways its two sides face, as shaded.
    V3 point, along; // Where it is in the scene, and which way it runs there; no way when that can't be told.
    float depth = 0;
};

// The lights of a scene whose shadows are looked for, the brightest first.
QVector<Light> lightsOf(const PathTrace::SceneCopy &copy);

// The shapes' own trees, kept from one scene to the next as fitting makes them.
class Shapes {
public:
    Shapes();
    ~Shapes();
    struct Inside;
    std::unique_ptr<Inside> m;
};

class Scene {
public:
    static bool available();
    Scene(const PathTrace::SceneCopy &copy, Shapes &shapes);
    ~Scene();
    Scene(Scene &&other) noexcept;
    Scene &operator=(Scene &&other) noexcept;

    // Empty unless it couldn't be made.
    QString problem() const;
    const QVector<Light> &lights() const;
    // The two ends of what it holds. False when it holds nothing.
    bool bounds(V3 *low, V3 *high) const;

    // Whether any of the object would be in the picture, were nothing before it.
    bool within(const View &view, int row) const;

    // On any thread. `shadows` says which lights to ask about, a bit each.
    Hit hit(const View &view, double x, double y, int shadows = 0) const;

    // What a ray meets first, no farther off than so many times its way.
    Hit meets(V3 start, V3 way, float nearest, float farthest) const;

    // The place in the copy the scene was made of, of a body that was hit.
    int numberOf(int body) const;
    // What a point that was hit is a point of.
    struct Spot {
        int body = -1;       // Its place in the copy the scene was made of.
        int points[3] = {};  // Of the body's mesh, and how much it has of each.
        float shares[3] = {};
        V3 place;            // In the body's own space.
    };
    Spot spot(const Hit &hit) const;
    // Whether that body, by its place in the copy, is of the same faces as this.
    bool hasFaces(int body, const PolyMesh &mesh) const;

    // Where the edge now is, as so many pixels along its own way across from
    // where it was found, looked for about `expected` and up to `reach` steps
    // to each side. False when it isn't there.
    bool follow(const View &view, const Edge &edge, double expected, double step, int reach, double *at) const;

    struct Seen {
        QSize size;              // Of the grid that was looked at.
        QVector<int> rows;       // The object at each of its points, or -1.
        QVector<float> depths;
        QVector<Hit> hits;
        QVector<Edge> edges;
        // Where there is an outline too, but one that the grid is too coarse for to
        // say which way it runs: at corners, and where things are thin.
        struct Corner {
            int owner = -1;
            float x = 0, y = 0;
        };
        QVector<Corner> corners;
        // By the object's place in the scene: how many of the grid's points show it.
        QHash<int, int> counts;
    };
    // Looks at every `coarse`th pixel and finds the edges between them, some
    // `each` of them for one object at most, evenly spread. `alone`: on this
    // thread only, for who looks at many scenes side by side.
    Seen look(const View &view, int number, int coarse, int each, bool shadows = true, bool alone = false) const;

    // Where a thing ends, as a pipe, a leg or a bottle does: a short edge across,
    // with the thing behind it and an edge that runs back from each of its two corners.
    struct End {
        int row = -1;
        double x = 0, y = 0;        // Its middle, in the picture,
        double outX = 0, outY = 1;  // and the way out of the thing there.
        double wide = 0;            // From corner to corner, in pixels.
        QVector<Edge> edges;        // Along it, without what is next to the corners.
        // The edges that run back: a point of each beside the end, which way it goes
        // on outward for each pixel that the end would, and the way across it.
        struct Flank {
            double x = 0, y = 0, alongX = 0, alongY = 1, nx = 1, ny = 0;
        };
        Flank flanks[2];
    };
    // The ends of these objects, of those that were looked at, but for those that something is
    // before or that the picture cuts off. How many rays it took is added to *rays.
    QVector<End> ends(const View &view, int number, const Seen &seen, const QSet<int> &of, double *rays) const;

private:
    QVector<End> endsOf(const View &view, int number, const std::vector<const Seen::Corner *> &corners, const std::vector<const Edge *> &edges, double *rays) const;

    struct Inside;
    std::unique_ptr<Inside> m;
};

} // namespace Match
