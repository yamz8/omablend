#pragma once

#include <array>
#include <functional>
#include <map>
#include <vector>

#include "physics.h"

// Cloths that meet each other, and cloth that has got tangled (see cloth.cpp, which
// steps each cloth by itself and asks this in between).

namespace physics {

// What is needed of a cloth. All of it belongs to the cloth, and stays where it is.
struct Sheet {
    std::vector<Vec> *x = nullptr, *before = nullptr; // Where its points are, and were before this step.
    const std::vector<Vec> *rest = nullptr;           // As it was made.
    const std::vector<Vec> *backed = nullptr;         // Which way what it lies on pushed each point in this step, if at all.
    const std::vector<double> *light = nullptr;       // One over the mass; 0 for a point that is held.
    const std::vector<std::array<int, 3>> *triangles = nullptr;
    const std::vector<std::array<int, 2>> *edges = nullptr;
    double thickness = 0, spacing = 1, friction = 0.5;
};

class Meeting {
public:
    explicit Meeting(const std::vector<Sheet> &sheets);

    // Holds the cloths apart, once each has made its own way in this step of h seconds, and
    // draws what is tangled some way out. What meets nothing isn't touched, to the last bit.
    void keepApart(double h);
    // When what they lie on has pushed them too: puts back what went through on the way.
    void check(double h);

    // Has this cloth looked through for places where it goes through itself, which costs too
    // much to do for one that never does. From then on it is also kept from doing so again.
    bool untangle(int sheet); // Whether it wasn't already.
    // Of that cloth's points, those that its own thickness must not hold on the wrong side now.
    // Empty while there are none.
    const std::vector<char> &freed(int sheet) const { return m_freed[size_t(sheet)]; }

    // How many threads of either go through the other.
    int crossings(int a, int b) const;
    // Whether the two were near enough in the last step to touch.
    bool near(int a, int b) const { return m_near[size_t(a) * m_sheets.size() + size_t(b)] != 0; }
    bool touches(int sheet) const; // Any other cloth.
    bool pushes(int sheet) const { return m_careful[size_t(sheet)] || touches(sheet); } // Whether it may have moved it.
    // More touches than can be followed, at once or in all, and the cloth that has the most.
    bool tooMany() const { return m_tooMany; }
    int busiest() const { return m_busiest; }

private:
    // A point over a triangle, or two threads.
    struct Close {
        int a, b;
        bool thread;
        double gap; // How far apart they are held,
        double far; // and were when last looked.
    };
    struct Lie;
    // A pair that was pushed apart in this step.
    struct Touching {
        int points[4];
        double parts[4];
        Vec way;
        double rubs; // How far it can still hold back what slides.
    };
    struct Crossing {
        int edge, triangle;
        bool pulled = false; // Whether one of the two is cut off by such, and drawn back as a whole.
        std::array<int, 2> past = {-1, -1}; // The edge it only needs to pass, if that is so.
    };
    // A point on the wrong side of a cloth, and the triangle it has to come back through.
    struct Astray {
        int point, triangle;
        double side; // Where it has to go.
    };

    void begin();
    void gather();
    void scatter();
    bool idle() const;
    void look(double h);
    bool usedUp() const;
    Lie lieOf(const Close &one, const std::vector<Vec> &at) const;
    bool inOnePlace(const Close &one, const Lie &is) const;
    bool wentThrough(const Close &one, const Lie &then, const Lie &now);
    bool leftOut(const Close &one) const;
    void travel(double h);
    double leastOf(const Close &one) const;
    void hold(const Close &one);
    void rub();
    void goTogether(const std::map<int, int> &zone, const std::function<int(int)> &zoneOf);
    void calm();
    bool isBacked(const int *points, const double *parts, int count, bool first, const Vec &way) const;
    double push(const int *points, const double *parts, int count, const Vec &way, double by, double friction, bool still);
    void findTangles();
    void drawOut(double h);
    Vec awayFromFirst(int point, int other) const;
    bool wrongFor(int point, int sheet) const { return m_wrong[size_t(point)] == -2 || m_wrong[size_t(point)] == sheet; }
    double gapOf(int a, int b) const { return (m_sheets[size_t(m_of[size_t(a)])].thickness + m_sheets[size_t(m_of[size_t(b)])].thickness) / 2; }

    std::vector<Sheet> m_sheets;
    std::vector<int> m_from, m_edgeFrom, m_triangleFrom; // Where each cloth's begin among all.
    std::vector<int> m_of;                               // The cloth of each point.
    std::vector<Vec> x, before, m_start, m_rest, m_between; // Also as this step began, and as they were made.
    std::vector<double> light;
    std::vector<std::array<int, 3>> triangles;
    std::vector<std::array<int, 2>> edges;
    std::vector<std::array<int, 2>> sidesOf; // Of each edge, the corners across it in its triangles, or -1.
    std::vector<std::vector<int>> facesOf;
    std::vector<double> facing; // Of each cloth: 1 when its normals look up, taken together, or -1.

    std::vector<Close> m_close;
    std::vector<Touching> m_touching;
    std::vector<Vec> m_backed; // Which way each point was last held up by what lies still, itself or through other cloths.
    std::vector<Tree> m_faceTrees, m_edgeTrees;
    std::vector<double> m_rooms, m_went;
    std::vector<Vec> m_lookedAt;
    Vec m_drift;
    double m_used = 0, m_lasts = 0, m_quick = 0, m_farthest = 0, m_work = 0;
    int m_busiest = 0;
    bool m_looked = false, m_tooMany = false, m_changed = false;
    std::vector<char> m_near;

    long m_step = 0, m_looks = 0;

    std::vector<Crossing> m_crossings;
    std::vector<Astray> m_astray;
    std::vector<int> m_wrong;         // Of each point, the cloth it is on the wrong side of, -1 or -2.
    std::vector<char> m_triangleCrossed, m_edgeCrossed;
    std::vector<char> m_careful; // The cloths that are also kept from going through themselves,
    std::vector<long> m_clearSince; // and since which step there was no need to.
    std::vector<long> m_tendedAt;   // Of each point, when there was last need to there,
    std::vector<char> m_tended;     // and whether that is lately.
    bool m_careless = false; // That came to more touches than can be followed.
    // How it goes with two cloths, or one with itself: the fewest crossings yet, and since when.
    struct Effort {
        int fewest = 0;
        long since = 0;
        bool left = false; // It gets no better: what holds it there is stronger, and pulling on would only shake it.
    };
    std::vector<Effort> m_efforts;
    std::vector<std::vector<char>> m_freed;
    long m_searched = -1000;
};

// Whether the way from p to q goes through a triangle.
bool goesThrough(const Vec &p, const Vec &q, const Vec &a, const Vec &b, const Vec &c);
// Where two lines come nearest, as parts of each.
void nearestParts(const Vec &p, const Vec &q, const Vec &a, const Vec &b, double *s, double *t);

} // namespace physics
