#pragma once

#include <QElapsedTimer>
#include <QSet>
#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <memory>
#include <vector>

#include "backend.h"
#include "blend.h"
#include "matchfit.h"
#include "matchmoves.h"
#include "matchshade.h"

// The insides of a fit (see matchfit.h): one scene in many sets of numbers, how
// far the edges of each are from the pictures', and the ways from one set to a
// better one. matchfitter.cpp has the steps downhill, matchsearch.cpp the
// looking about for where to begin them, and matchfit.cpp the order of it all.
namespace Match {

// What a fit does, on stderr, for whoever mends it.
double talkedFor();
template <typename... Args>
void talk(const char *what, Args... args) {
    static const bool wanted = qEnvironmentVariableIsSet("OMABLEND_MATCH_TALK");
    if (!wanted)
        return;
    fprintf(stderr, "%7.2f ", talkedFor());
    fprintf(stderr, what, args...);
    fprintf(stderr, "\n");
}

// The one that this share of them are under.
double middleOf(std::vector<double> values, double share = 0.5);
// Solves a * x = b for a symmetric a that is above zero, in place. False when it isn't.
bool solve(std::vector<double> a, std::vector<double> b, size_t n, std::vector<double> *x);
// The share of i in the evenly spread points of the base.
double halton(int i, int base);

using Values = std::vector<double>;

// So many sets of numbers are tried between two looks at how much work is left.
constexpr size_t together = 16;

// Which numbers may change for now, and which of the scene's edges are heeded.
struct Part {
    std::vector<char> open;
    QSet<int> without;   // Objects whose own edges aren't.
    bool shadows = true, outlines = true;
    // Shadows are soft, and lie on what has edges of its own: one that isn't
    // about where it should be says nothing, but of where the light is.
    bool farShadows = false;
    bool slips = false; // Whether sides that lie on one another's lines are led on (settleClaims).
    bool shade = false; // Whether light and dark within the outlines have a say, where the pictures tell by them.
};

// The scene with one set of numbers.
struct Try {
    bool good = false;
    std::shared_ptr<const Scene> scene;
    std::vector<View> views;
    std::shared_ptr<const Surfaces> surfaces; // For who asks for shade.
};

// Where the brightness of the pictures is compared with the scene's, and what each point says.
struct Shaded {
    Shade shade;
    std::shared_ptr<const Surfaces> surfaces;
    std::vector<Surfaces::Spot> spots;
    std::vector<double> off; // How much brighter the picture is, in Shade::unit, or NAN.
};

// The edges of a scene, where the picture has each, and what it counts for.
struct Asked {
    QVector<Edge> edges;
    std::vector<double> wanted;  // How far along its way across the picture has it.
    std::vector<double> trusted; // 0 for one that found nothing.
    std::vector<int> cluster;    // Edges that err together, as neighbours on one thing do.
    int clusters = 0;
    int slipped = 0;             // How many sides were led on from another's line.
    double typical = 0, far = 0; // The middle one of what is wanted, and the larger ones.
    double on = -1;              // The share of them that lies on the picture's, if anybody is told.
    std::vector<char> lost;      // Whether it is of a side that is mostly not found.
    std::vector<char> astray;    // Whether all of that side is elsewhere together.
    std::vector<double> scale;   // From about here on an edge counts for less, by how far off its own object is.
    // After the edges come the points of these, of which the same is known, in
    // Shade::unit where an edge has pixels.
    std::shared_ptr<Shaded> shaded;
    // How much of it is still to be mended: 0 to 1 of the edges, and as much of the brightness.
    double left() const;
    double cost(size_t i, double off) const {
        const double squared = off * off;
        return trusted[i] * scale[i] * squared / (squared + scale[i] * scale[i]);
    }
    // Half the cost's slope for each pixel off.
    double weight(size_t i, double off) const {
        const double size = scale[i] * scale[i], share = 1 + off * off / size;
        return trusted[i] / (scale[i] * share * share);
    }
};

class Fitter {
public:
    Fitter(const Backend &backend, double frame, const OpenOps &open, std::vector<Sight> &sights) : m_base(backend), m_frame(frame), m_open(open), m_sights(sights) {
        m_scratch.keepNoHistory();
        m_since.start();
        for (const OpenNumber &number : open.numbers())
            m_numbers << number;
    }

    // What it has done so far, in about microseconds of a laptop of 2026. It is
    // counted by what is made and looked at and not by the clock, so that a fit
    // that ends for it ends with the same numbers wherever it is done.
    double work() const { return m_work; }
    // Whether it has done this share of all it may.
    bool spent(double share = 1) const { return m_work >= share * mostWork; }
    double mostWork = 60e6;
    // Is told how it goes once it has taken so many seconds, and then now and then.
    std::function<void(const QString &)> tell;
    double quiet = 3, between = 4;

    const QVector<OpenNumber> &numbers() const { return m_numbers; }
    qsizetype own() const { return m_open.numbers().size(); }
    // The picture a pin is in.
    const Picture &pinnedIn(qsizetype pin) const { return m_sights[size_t(m_pinned[pin])].picture; }
    QVector<double> ownOf(const Values &values) const { return {values.cbegin(), values.cbegin() + own()}; }
    bool isSkin(int k) const { return !m_does[size_t(k)].empty(); } // Whether it is one of a blend's.
    const QVector<Named> &named() const { return m_named; }

    // The first look: that everything can be made, and where the sides that
    // don't say how large they are begin.
    bool begin(Values *start, QString *error);

    // All that may change; how a lens bends a picture only once that is known to matter.
    Part everything() const { return only({Eyes, Lights, Things}); }
    // The numbers that say where a picture is taken from, those that are of a
    // light, those that change things, and how each lens bends its picture.
    enum Of { Eyes, Lights, Things, Lens };
    bool isThing(int number) const { return m_of[size_t(number)] == Things; }
    bool has(Of of) const { return std::find(m_of.cbegin(), m_of.cend(), of) != m_of.cend(); }
    Part only(const QVector<Of> &those) const;
    // Whether anything stays put, to tell by where the rest is seen from.
    bool hasFixed() const;
    // The objects some number changes.
    const QSet<int> &changing() const { return m_changing; }
    const QSet<int> &changedBy(int number) const { return m_changes[size_t(number)]; }

    // Where a pin is in the scene. False when what it is on isn't there.
    static bool pinnedPoint(const QVector<SceneObject> &objects, const Pin &pin, V3 *at);

    // How far each pin is from where it was seen, across and down, in pixels.
    // One behind the eye is as far off as anything.
    std::vector<double> pins(const Values &values);
    double pinsOff(const Values &values);

    // What the pins have against it, beside edges that could cost so much at most:
    // nothing for a hundredth of the picture's width, as nobody points to the pixel,
    // and from there ever more, so that one wrong step doesn't set it free of them.
    // Each pin's share, and what of `off` counts.
    std::vector<double> pinsAgainst(const std::vector<double> &off, double most, std::vector<double> *counts = nullptr, std::vector<double> *weights = nullptr) const;

    // The numbers that lay the pins on the picture, those the pins don't tell
    // left as they are. From what was given, and from elsewhere if that is too
    // far off to lead there.
    void pinned(Values *values);
    // Whether enough of them say where that picture is taken from.
    bool isPinned(size_t v) const { return std::count(m_pinned.cbegin(), m_pinned.cend(), int(v)) >= 4; }

    // `rough`: how many times coarser the skins of blends are, for where a
    // pixel more or less doesn't matter yet.
    Try attempt(const Values &values, double rough = 1);

    // The first of these, as many as there are threads, made side by side.
    std::vector<Try> attempts(size_t most, const std::function<Values(size_t)> &which, double rough = 1);

    // The scene's edges and where the picture has them, looked for up to
    // `reach` pixels away.
    // `forgiving`: a side that is off all along counts for as little as noise.
    Asked ask(const Try &now, double reach, int coarsest, const Part &part, bool forgiving = false);

    // How far each edge goes for each number, in pixels for one of it: a row
    // for each edge. Most of it is told by where each point of a shape goes (see
    // matchmoves.h). A number that has a shape made of other faces is asked by
    // making the scene again, with steps such that things move a pixel or so,
    // which are kept for the next time.
    std::vector<float> slopes(const Try &now, const Values &values, const Asked &asked, bool bothWays, const Part &part);
    // Adds the rows of the points of brightness after the edges'.
    void shadeSlopes(const Try &now, const Values &values, const Asked &asked, const Part &part, std::vector<float> *rows);
    std::vector<Surfaces::Spot> spotsOf(const Try &made, const Shade &shade);
    // Adds to what is asked the points where the pictures tell forms by light and dark.
    void askShade(const Try &now, const std::vector<Scene::Seen> &seen, const Part &part, Asked *asked);
    // Those of these numbers alone, all of them by making the scene again.
    void madeSlopes(const Values &values, const Asked &asked, bool bothWays, std::vector<char> done, std::vector<float> *rows);

    // Where the edges are with other numbers, those lost as NAN.
    std::vector<double> follow(const Try &made, const Asked &asked, const std::vector<double> &expected, double step);

    // One step from these numbers toward what is asked, and the scene there.
    // False when none is better.
    bool improve(Values *values, const Asked &asked, const std::vector<float> &rows, const std::vector<char> &open, double *moved, double rough, Try *there);

    // Lets each lens bend its picture, and keeps that if the edges lie clearly
    // better for it. From numbers that lie about right already.
    bool findBends(Values *values);
    // How much that is for a picture, as View::bend.
    double bendOf(const Values &values, size_t v) const { return m_sides[v].lens < 0 ? 0 : values[size_t(m_sides[v].lens)]; }

    // From these numbers to the best near them, the edges looked for from far
    // off at first and nearer each time.
    int settle(Values *values, const Part &part, double enough, double reach = 1e9);

    // How badly the scene's edges lie, seen small and quickly, to choose among
    // many sets of numbers: 0 to 1, each object as much as another.
    double roughly(const Values &values, const Part &part) { return roughly(std::vector<Values>{values}, part)[0]; }
    // The same of many, side by side; those there is no more work for are the worst.
    std::vector<double> roughly(const std::vector<Values> &all, const Part &part);

    // Of the scene's edges, the share that lies on the picture's as it is, each
    // object as much as another.
    struct Share {
        double on = 0, byChance = 1;
        double more() const { return on - byChance; }
        bool good() const { return isFound(on, byChance); }
    };
    Share finely(const Values &values, const Part &part);
    // Whether something that stays put has a side that the picture shows elsewhere.
    // However well the rest lies, it isn't seen from there then.
    bool isBelied(const Values &values, bool shadows = false);

    // Where the light may be, from all over what its numbers may be: shadows
    // are thin and alike, so from far off one is soon taken for another's.
    // False when that is no better.
    bool searchLight(Values *values, const Part &part);

    // Tries numbers from all over what they may be, those of one operation at a
    // time.
    bool wander(Values *values, int most);

    // Numbers that lie in a hollow no small step leads out of, begun anew from
    // several places about where they were first, when `far` is set, and some
    // pixels from the best of that. Of many such places the ones that look best
    // from far are followed. `badly`: from about the first as well where no place
    // beside the best was any better.
    bool shake(Values *values, const Values &first, const std::vector<char> &which, bool far, bool badly);

    // A light that was only guessed throws shadows that the picture hasn't, and those lead
    // the eye astray. Shadows not found may also be so because it isn't there yet: what
    // tells is whether the things lie well without them, and better than they do from
    // `with`. Then *values, where it began, becomes where it gets without, and *eyes too.
    bool isBetterUnshadowed(Values *values, const Values &with, Part *eyes, double enough, double reach);

    // Lays things whose one side lies on the picture's line for the other, as a pipe
    // beside itself, one line on, and keeps that if it lies better. False when it doesn't.
    bool slip(Values *values);

    QVector<ViewMatch> compareAll(const Values &values);

    // How sure each number is, from how its edges lie and how they move with it.
    void judge(const Values &values, const Values &was, const QVector<ViewMatch> &after, QVector<FittedNumber> *list);

    // Where the eye of one picture may be, when it is far off, by what doesn't
    // move in the scene. False when nowhere is better.
    bool searchEye(Values *values, const Part &part, size_t v);

private:
    friend class EyeSearch;
    bool eyeAt(const QVector<SceneObject> &objects, const Values &values, size_t v, View *view) const;

    // A camera as eight numbers: its position, rotation, field of view and height.
    std::array<double, 8> eyeOf(const Values &values, size_t v);

    // The scene without these objects.
    Scene without(const Values &values, const QSet<int> &rows);

    // Says of each number what it changes, by changing it.
    void sort(const Values &start);
    // What one of each number that changes a blend's skin and nothing else does to
    // that blend's own numbers. With that the blend it makes is known without the operations.
    void sortSkins(const Values &start);

    struct Side {
        View view;
        int right = -1, up = -1, height = -1, lens = -1; // Places of its own open numbers.
    };

    bool apply(const Values &values, QVector<SceneObject> *objects, QString *error);
    // The same with nothing made to throw rays at. False when it can't be.
    bool lay(const Values &values, Laying *laying);

    void add(double work) { m_work += work; }
    // The same for what shapes of the scene had to be made anew.
    void addMade(const PathTrace::SceneCopy &copy);
    // Says how it goes, if it is time to: what share of the edges is in place, if that is known.
    void say(double on = -1);
    double roughlyOf(const Try &now, const Part &part) const;

    const Backend &m_base;
    double m_frame;
    const OpenOps &m_open;
    std::vector<Sight> &m_sights;
    Backend m_scratch;
    Shapes m_shapes;
    QVector<Named> m_named;
    QVector<OpenNumber> m_numbers; // The operations', then the sides' own.
    std::vector<Side> m_sides;
    std::vector<double> m_steps;
    QVector<PolyMesh> m_held; // The shapes the scene had when the fit began,
    QSet<const void *> m_there; // and where their points are.
    Values m_home; // What the numbers were written down as.
    bool m_bends = false; // Whether lenses bend their pictures.
    bool m_shades = false; // Whether what is made is asked which way its surfaces face.
    double m_work = 0, m_said = -1, m_on = -1, m_onFirst = -1;
    QElapsedTimer m_since;
    std::vector<Of> m_of;
    std::vector<char> m_skins; // Whether it changes the skin of a blend and nothing else.
    std::vector<std::vector<std::pair<int, double>>> m_does; // Of such a one, by the places in blendNumbers(), or none.
    KeptSkins m_keptSkins;
    QVector<int> m_pinned; // The view of each pin.
    QSet<int> m_changing; // Objects that some number changes.
    std::vector<QSet<int>> m_changes; // The same for each number.
};

} // namespace Match
