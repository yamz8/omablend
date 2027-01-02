#pragma once

#include <QJsonValue>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <memory>
#include <vector>

struct PolyMesh;

// A blend: balls, limbs and boxes that flow softly into one another, for what
// grows rather than is built: a neck out of a body, a handle out of a mug,
// roots into a trunk. The object's mesh is made from its parts and keeps them
// (PolyMesh::blend), so each can be moved, added or taken away at any time; to
// everything else it is a mesh like any other. Changing that mesh by hand
// makes it a plain one.
//
// In a scene file it stands where the mesh would:
//
//   "mesh": {"blend": {"soft": 0.08, "detail": 0.02, "parts": [
//     {"name": "body", "ball": [0.5, 0.35, 0.3], "at": [0, 0.5, 0]},
//     {"name": "neck", "from": [0.3, 0.6, 0], "to": [0.45, 0.95, 0], "radius": [0.14, 0.08]}]}}
//
// A part is one of
//
//   "ball": its radius, or one along each axis;
//   "box": its size edge to edge, or one along each axis, its edges rounded by
//     "round" (a tenth of its shortest side when none is said);
//   "from" and "to": a limb with round ends, its "radius" one number or one for
//     each end; with "flat" its ends are cut straight, and "round" as a box's;
//   "points": a limb that goes smoothly through them, its "radius" one number
//     or one for each point.
//
// "at" moves a part and "rotation" turns it about that, in degrees as an
// object's; "mirror" has it on both sides of the object's own axes ("x", "xz").
//
// The parts are joined in their order. "soft" is the radius of the fillet
// between one and those before it, in the object's own units, or the whole's
// where the part has none: a ball of that radius rolled along the corner where
// they meet would touch the fillet all the way. "cut" takes a part away from
// those before it, the edge of the hole rounded by its "soft".
//
// The surface is where a distance to all of it is 0, and every number changes
// that smoothly, so a fit can find them (see matchfit.h). It is drawn in
// quads about "detail" across, on a grid that stays where it is when a part
// moves; what is thinner than that may be lost.
using BlendVector = std::array<double, 3>;

struct BlendPart {
    enum Shape { Ball, Box, Limb, Path };
    enum Mirror { X = 1, Y = 2, Z = 4 };
    static constexpr int maxPoints = 200;

    QString name;
    Shape shape = Ball;
    BlendVector size{};             // A ball's radii, or a box's sides.
    QVector<BlendVector> points;    // A limb's two ends, or a path's points.
    QVector<double> radii;          // One for all of it, or one for each point.
    bool flat = false;
    double round = -1;              // Below 0 is what it is when none is said.
    BlendVector at{}, rotation{};
    double soft = -1;               // Below 0 is the whole's.
    bool cut = false;
    int mirror = 0;

    double radius(qsizetype point) const { return radii.size() == 1 ? radii[0] : radii.value(point); }
    bool operator==(const BlendPart &o) const {
        return name == o.name && shape == o.shape && size == o.size && points == o.points && radii == o.radii && flat == o.flat && round == o.round
            && at == o.at && rotation == o.rotation && soft == o.soft && cut == o.cut && mirror == o.mirror;
    }
};

struct Blend {
    static constexpr int maxParts = 256, maxPieces = 20000;
    static constexpr double least = 1e-6, most = 1e6; // Of any length in it.
    static constexpr int maxFaces = 1000000;

    QVector<BlendPart> parts;
    double soft = 0;
    double detail = 0.02;

    int part(const QString &name) const;
    bool operator==(const Blend &o) const { return soft == o.soft && detail == o.detail && parts == o.parts; }

    // How many of the mesh's points lie on each part, so that one that shows
    // nothing can be told. Worked out with the mesh, and no part of what a
    // blend is.
    QVector<int> seen;
};

// The blend's mesh, keeping the blend, or an empty one with why, in plain
// English and with the numbers. Closed, with no edge that more than two faces
// share, and the same whatever the number of processors.
PolyMesh blendMesh(const Blend &blend, QString *why = nullptr);

// While there is one, the skins this thread makes are of quads so many times
// wider than the blends say, though no wider than the thinnest part bears: for
// who makes one after another and only wants to know about where each comes
// (see matchfitter.h). What the blend says of its detail stays as it was. With
// 0 a blend that an operation changes keeps the skin it had, as the next
// operation changes it again and makes the one that counts.
class RoughBlends {
public:
    explicit RoughBlends(double times);
    ~RoughBlends();
    static bool keepSkin();
    RoughBlends(const RoughBlends &) = delete;
    RoughBlends &operator=(const RoughBlends &) = delete;

private:
    double m_before;
};

// While there is one, this thread makes no skin twice: that of a blend it has
// lately made is that mesh again, with the very same points, by which what was
// worked out from them is known too. And as such skins are looked at and thrown
// away, their points lie on the surface as others' do, but less evenly.
class KeptSkins {
public:
    KeptSkins();
    ~KeptSkins();
    KeptSkins(const KeptSkins &) = delete;
    KeptSkins &operator=(const KeptSkins &) = delete;

private:
    struct Inside;
    friend PolyMesh blendMesh(const Blend &blend, QString *why);
    std::unique_ptr<Inside> m;
    KeptSkins *m_before;
};

// Every number of a blend in order, for who changes one of them by itself.
// Those of two blends are of the same things when their parts are of the same
// kinds with as many points, and `blendShape` is then the same of both.
std::vector<double *> blendNumbers(Blend *blend);
QString blendShape(const Blend &blend);

// About the most points and faces its mesh can have, told by the size of its
// grid alone. 0 for one that is refused.
qint64 blendAtMost(const Blend &blend);

// Whether its numbers can't make a mesh whatever its detail, and why: only what
// is quick to tell.
bool blendRefused(const Blend &blend, QString *why);

// How far a place is from the surface, below 0 inside, near enough: exactly so
// off a single part.
double blendDistance(const Blend &blend, const BlendVector &place);

// A softness and a detail that suit the parts when none is said.
double usualBlendSoft(const Blend &blend);
double usualBlendDetail(const Blend &blend);

// The middle of a part's own box and its halves along the box's axes, in the
// object's own space: a ball's and a box's turn with it.
struct BlendBox {
    BlendVector middle{};
    std::array<BlendVector, 3> half{};
};
BlendBox blendBox(const BlendPart &part);

// The parts that show nothing of themselves, by name: inside the others,
// thinner than the detail, or a cut that meets nothing.
QStringList hiddenParts(const Blend &blend);

QJsonObject blendToJson(const Blend &blend);
QJsonObject blendPartToJson(const BlendPart &part);
// Reads it, or false with why: a sentence naming the part and the field. It
// says nothing of whether the blend makes a mesh. One with no "soft" or no
// "detail" gets the one that suits it.
bool blendFromJson(const QJsonValue &value, Blend *blend, QString *why);
