#pragma once

#include <QMatrix4x4>
#include <QQuaternion>
#include <QSet>
#include <QVector3D>
#include <QVector>
#include <algorithm>
#include <deque>
#include <functional>
#include <limits>
#include <memory>
#include <vector>

#include "backend.h"
#include "trianglecontact.h"

// How high the ground is: the surfaces of some objects as they are drawn, asked
// from above at one place or thousands. What is stood on it and what walks over
// it goes by this, and so does `omablend describe --at`.
class Ground {
public:
    struct Spot {
        double height = 0;
        QVector3D normal{0, 1, 0}; // Up, whichever way its face looks.
        int row = -1;              // Of the object, or -1 where there is nothing.
        bool under = false;        // Whether its face looks down, as that of a ceiling does.
        bool found() const { return row >= 0; }
    };

    // shown is the scene as a frame has it, and rows those of it that are the ground.
    Ground(const QVector<SceneObject> &shown, const QVector<int> &rows);
    bool isEmpty() const { return m_surfaces.empty() && (!m_still || m_still->isEmpty()); }
    // The highest surface at a place, or the highest no higher than below: a bridge hides
    // what goes under it, but for one who is there. What is solid at that height counts whole.
    Spot at(double x, double z, double below = std::numeric_limits<double>::infinity()) const;
    // The heights there where one can stand, highest first: the top, and under a ceiling
    // those with so much room over them.
    std::vector<double> floors(double x, double z, double room) const;
    // No lower than all of it over a rectangle, and seldom by more than a triangle or two;
    // below every height where there is nothing.
    double topOver(float x0, float x1, float z0, float z1) const;

    // From above, a rectangle along X and Z.
    struct Area {
        float x0, x1, z0, z1;
        bool holds(float fromX, float toX, float fromZ, float toZ) const { return fromX >= x0 && toX <= x1 && fromZ >= z0 && toZ <= z1; }
    };

private:
    friend class MovingGround;
    // The triangles of an object, where they are in the scene, or in its own space
    // with where that is: then the ray is turned instead of all of them.
    struct Surface {
        int row = -1;
        std::shared_ptr<const TriangleTree> tree;
        bool carried = false;
        QMatrix4x4 place, back;
        QVector3D corner(int triangle, int which) const {
            const QVector3D &p = tree->triangle(triangle)[which];
            return carried ? place.map(p) : p;
        }
    };
    Ground() = default;
    // Of the triangles over those areas, or of all of them where there are none.
    static std::shared_ptr<const TriangleTree> treeOf(const SceneObject &object, const QMatrix4x4 &place, const std::vector<Area> &areas = {});
    bool isKnown(float x0, float x1, float z0, float z1) const {
        return m_areas.empty() || std::any_of(m_areas.cbegin(), m_areas.cend(), [&](const Area &one) { return one.holds(x0, x1, z0, z1); });
    }
    void add(const Surface &surface);
    double over() const; // A height over all of it.
    Spot lookDown(double x, double z, double from) const;
    template <typename Work>
    void each(const Work &work) const {
        if (m_still)
            m_still->each(work);
        for (const Surface &one : m_surfaces)
            work(one);
    }

    std::shared_ptr<const Ground> m_still; // What of it is the same at every frame.
    std::vector<Surface> m_surfaces;
    // Where only a part was kept: the areas it is of, and whom to ask of the rest.
    std::vector<Area> m_areas;
    std::function<std::shared_ptr<const Ground>()> m_whole;
    float m_top = -std::numeric_limits<float>::infinity(), m_size = 1;
};

// A ground whose parts may move, over some frames in a row. What keeps its shape is
// kept once, however many the frames. What bends is made for each of them, and of that
// is kept what is near those that go over it, as much as fits in some room. What is
// asked for after all is made again.
class MovingGround {
public:
    // Those of rows that aren't in always count only while they are drawn.
    MovingGround(const QVector<SceneObject> &stored, const QVector<int> &rows, const QSet<int> &always, int first);
    // Of the frames one by one from the first on, where all is at each, and where the
    // ground will most likely be asked about; none for all over.
    void addFrame(const QVector<Pose> &poses, const std::vector<Ground::Area> &areas = {});
    bool moves() const { return !m_moving.empty(); }
    // Whether anything of it is there at any of the frames.
    bool isThere() const;
    std::shared_ptr<const Ground> at(size_t frame) const;
    // How many triangles are kept now.
    qsizetype held() const;

private:
    std::shared_ptr<const Ground> made(size_t frame, const std::vector<Ground::Area> &areas) const;
    void keep(size_t frame, const std::shared_ptr<const Ground> &made) const;
    struct Moving {
        int row;
        bool always, bends;
        std::shared_ptr<const TriangleTree> tree; // Of one that doesn't bend, in its own space.
        struct Place {
            QVector3D position, rotation, scale;
            bool there;
        };
        std::vector<Place> places;
    };
    QVector<SceneObject> m_stored, m_shown; // As they are kept, and at the first frame.
    int m_first;
    std::shared_ptr<const Ground> m_still;
    mutable std::vector<Moving> m_moving;
    std::vector<std::vector<Ground::Area>> m_areas;            // By frame.
    mutable std::vector<std::shared_ptr<const Ground>> m_made; // By frame.
    mutable size_t m_wholeAt = 0;                              // The frame of the last that was made whole after all.
    mutable std::shared_ptr<const Ground> m_whole;
    mutable std::deque<size_t> m_bent;                         // The frames made with something that bends, the first made first.
    mutable qsizetype m_triangles = 0;                         // Of all of those.
};

// The way the ground lies under some places: how much it rises along X and along Z.
struct GroundSlope {
    double x = 0, z = 0;
    // Whether the places are on both sides of an edge, as on the nose of a stair,
    // where no one slope is that of the ground.
    bool edge = false;
    // How many of the places have ground under them.
    int found = 0;
    // The turn from upright to square on it, of most degrees at most.
    QQuaternion turn(double most) const;
};
GroundSlope slopeUnder(const Ground &ground, const QVector<QVector3D> &places, double below = std::numeric_limits<double>::infinity());

// What is said where the keys of some that were put on the ground became others, so
// that what they were before is no longer remembered.
QString groundForgotten(const QStringList &names);
// The same of a hidden one that was named as the ground, with its name in quotes.
QString hiddenGround(const QString &name);

// The points of an object as drawn, where they are in the scene. Not all of a fine
// one, but some evenly over it, and between those of a coarse one as well, so that
// a rock under the middle of a crate is felt.
QVector<QVector3D> pointsOver(const SceneObject &object, int most = 1500);
