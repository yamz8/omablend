#pragma once

#include <QHash>
#include <QSet>
#include <array>
#include <memory>
#include <vector>

#include "blendfield.h"
#include "match.h"
#include "matchmoves.h"
#include "matchpicture.h"
#include "matchscene.h"

// The light and dark of a picture within the outlines, and how a scene's forms
// agree with it.
//
// What a plain surface looks like goes by the way it faces alone, and smoothly.
// So for each object in each picture a smooth light is found that gives the
// ways its surface faces the brightness the picture has there (as formsOf() does
// for the sheet, see match.h). Where the form is right that leaves next to nothing
// untold; where it isn't, what is left says so, and how the surface would have to
// turn to mend it. Of a thing with a pattern, or in cast shadows, the ways tell
// little, and it is left out.
namespace Match {

// Which way a scene's surfaces face at points of its pictures. That of a blend is
// told by its distance and not by the skin, which is made of flat faces.
class Surfaces {
public:
    Surfaces(std::shared_ptr<const Scene> scene, Laying laying);

    struct Spot {
        int body = -1; // In the copy, or -1 where the object isn't.
        double way[3] = {};
        // Of a blend, in its own space: the place, the ray there, and how fast the distance falls along it.
        BlendVector place{}, ray{};
        double falls = 0;
        BlendField::Pieces near;
    };
    // What is at that point of the picture, if it is of that object.
    Spot at(int view, double x, double y, int row) const;
    // The way another blend, which differs a little, faces there. False where it
    // is the same.
    bool turned(const Spot &spot, const BlendField &other, const std::vector<char> &parts, double way[3]) const;
    const Laying &laying() const { return m_laying; }

private:
    std::shared_ptr<const Scene> m_scene;
    Laying m_laying;
    std::vector<std::unique_ptr<const BlendField>> m_fields; // For each body of the copy.
};

// The points at which the brightness is compared.
struct Shade {
    // Sixteen that go smoothly all the way round, as a sky does, and two lamps, each as
    // bright as the surface is turned to it and dark from where it turns away, each with
    // the gleam it has on what is half polished.
    static constexpr int smooth = 16, lamps = 2, terms = smooth + 2 * lamps;
    using Basis = std::array<double, terms>;
    // A difference of brightness, of 1 from black to white, that says as much as an edge a pixel off.
    static constexpr double unit = 0.01;

    struct Point {
        int view = 0, group = 0;
        float x = 0, y = 0;
        double seen = 0;  // How bright the picture is there, as it is drawn,
        double light = 0; // and how much light that is, by which lights add up.
        double steep = 1; // How much brighter it is drawn for a little more light.
    };
    struct Group {
        int view = 0, row = 0;
        size_t first = 0, count = 0;
        double told = 0;   // How much of its light and dark the ways it faces tell, 0 to 1,
        double spread = 0; // and how much there is, as a standard deviation.
        double off = 0;    // What is left of it, the middle one.
        std::array<double, terms> light{};
        std::array<double, 3> eye{};                   // The way to who looks.
        std::array<std::array<double, 3>, lamps> to{}; // Where the lamps are, or nothing but noughts.
        Basis basisOf(const double way[3]) const;
        double at(const Basis &basis) const;
        int ways = 0;      // About how many different ways it faces.
        // Whether the picture tells its form by light and dark. Of a box any three
        // shades would be right, as some light suits each.
        bool tells() const { return ways >= 20 && spread > 0.02 && told > 0.6; }
    };
    std::vector<Point> points;
    std::vector<Group> groups;

    // Adds the points of a view, some `most` of each of these objects at most, away from
    // every edge. `wanted` may be null for all of them.
    void take(const Picture &picture, const View &view, int number, const Scene::Seen &seen, const QSet<int> *wanted, int most);
    // How much brighter the picture is at each point than a surface that faces that way is in the
    // light that suits all of them best, which is found; NAN where there is no surface.
    // Where the lamps are is found too if `seek`, and is as it was if not.
    std::vector<double> off(const std::vector<Surfaces::Spot> &spots, bool seek);
};

// Says of each object how the picture's light and dark goes with its form.
void shade(const Scene &scene, const View &view, const Picture &picture, const Scene::Seen &seen, const QVector<Named> &objects, ViewMatch *match);

} // namespace Match
