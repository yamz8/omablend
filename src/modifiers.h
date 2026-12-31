#pragma once

#include <QMap>
#include <QMatrix4x4>
#include <QString>
#include <QVector3D>
#include <QVector>
#include <memory>

#include "meshboolean.h"
#include "joinparts.h"
#include "materialparts.h"
#include "meshes.h"
#include "recipe.h"
#include "rig.h"
#include "skin.h"
#include "subdivision.h"

struct SceneObject;

// A modifier changes how an object's mesh is drawn, exported and picked
// without changing the mesh itself, which edit mode goes on editing. An
// object keeps an ordered list of them, applied first to last.
//
// Mirror adds a copy of the mesh reflected about the object's own origin
// along each of its chosen axes, X, then Y, then Z, each axis mirroring
// what the ones before it made. A copy's faces are wound the other way, so
// they still face out. A vertex lying on the mirror plane, within
// mirrorWeld of it, is shared by the copy rather than doubled, so half a
// shape whose open side lies on the plane mirrors into a closed one with no
// seam; a face lying wholly on the plane isn't copied, as its copy would be
// the same face turned over.
//
// Array adds count - 1 copies of the mesh, copy i moved i * offset. The
// offset is in scene units along the object's own axes, so the object's
// scale is taken out of it: in the mesh's own space copy i moves
// i * offset / scale, and an axis scaled to nothing moves none. A table leg
// scaled to 0.1 across with an offset of 2.2 has its copy 2.2 units away.
//
// Subdivision smooths the mesh as it stands at that point in the list by
// Catmull-Clark, levels times (see subdivision.h): each level turns every
// face of n corners into n quads, so a cube's 6 faces become 24, 96, 384.
// It replaces the mesh rather than adding to it.
//
// Boolean cuts another object out of the mesh as it stands at that point,
// joins it in, or keeps what the two share (see meshboolean.h). The other is
// named by its lasting id, and stays an object of its own: move, turn or
// reshape it, or animate it, and the cut follows (see cuts.h). Where it can't
// be done, as when a surface is open or the two don't meet, the mesh goes on
// to the next modifier as it was, and modifierTroubles() says why. What comes
// of the other keeps the other's materials when it is joined in, and is of the
// object's own where it cut or where the two overlap, unless `wears` says the
// one or the other (see joinparts.h).
//
// Recipe makes a shape from numbers by a graph of nodes (see recipe.h), in
// place of the mesh as it stands, which it may use too. The numbers and the
// objects it is given here are this modifier's own; a number not given is as
// the recipe has it. Where it can't be made the mesh goes on as it was, as
// with a boolean.
//
// Bevel cuts the edges back into flat or rounded faces, a width from each:
// those whose faces turn by more than an angle, or those that an attribute on
// the edges marks, whose numbers scale the width. Which they are is found anew
// each time, so the edge that a boolean before it cuts is bevelled too. Where
// the width would run into something the corners there get less of it (see
// edgemodifiers.h), and modifierTroubles() says so.
//
// Solidify gives the surface a thickness: a wall behind it, before it or some
// of each, joined along the open edges by rims, so a sheet becomes a closed
// solid and a closed mesh gets a hollow. Its width and that of a bevel are in
// scene units: the object's scale is taken out of them, as of an array's
// offset, so a stretched box has the same bevel all round.
//
// Skin has the mesh follow bones, each point as much as its weights say (see
// skin.h). An object has one at most.
struct Modifier {
    enum Type { Mirror, Array, Subdivision, Boolean, Recipe, Skin, Bevel, Solidify };

    Type type = Mirror;
    bool enabled = true;
    // A mirror's axes, X, Y and Z.
    bool axes[3] = {true, false, false};
    // An array's copies, counting the original, and the step between them.
    int count = 2;
    QVector3D offset{1, 0, 0};
    // A subdivision's levels, 1 to maxSubdivisionLevel.
    int levels = 1;
    // What a boolean does, with which object, and whether that is still seen
    // as a surface of its own, as a peg is that has cut its own hole.
    BooleanKind how = BooleanKind::Difference;
    QString with;
    bool keep = false;
    enum class Wears { Usual, Own, Other };
    Wears wears = Wears::Usual;
    // Whether the other's materials come along.
    bool bringsLooks() const { return type == Boolean && broughtFor(how, wears); }
    static bool broughtFor(BooleanKind how, Wears wears) {
        return wears == Wears::Other || (wears == Wears::Usual && how == BooleanKind::Union);
    }
    // A recipe, never null for one; those that wear the same share it.
    std::shared_ptr<const ::Recipe> recipe;
    QMap<QString, double> numbers;  // By the input's name.
    // Those of them that are worked out from the numbers of the object and
    // what is above it (see rig.h), which `numbers` then holds the outcome of.
    QMap<QString, RigNumber> formulas;
    QMap<QString, QString> objects; // Lasting ids, by the input's name.
    QString shows;                  // The node shown, or empty for its result.
    // The bones a skin follows, and how a point between them goes.
    QVector<SkinBone> bones;
    SkinMethod method = SkinMethod::Linear;
    // A bevel's width and how many faces go round it; which edges it takes,
    // by how many degrees their faces turn or, with a name, by that attribute.
    float width = 0.05f;
    int segments = 1;
    float angle = 30;
    QString marks;
    // A solidify's wall, on which side of the surface it is, -1 behind to 1
    // before, whether open edges are closed, and whether the wall is as thick
    // at the corners as between them.
    float thickness = 0.05f;
    float side = -1;
    bool rims = true, even = true;

    // Whether what it does is measured in the scene, not in the mesh.
    bool heedsScale() const { return type == Array || type == Bevel || type == Solidify; }

    // The lasting ids of the other objects it is made with, and the same with
    // some of them exchanged for others.
    QVector<QString> uses() const;
    void exchange(const QHash<QString, QString> &keys);

    bool operator==(const Modifier &other) const {
        return type == other.type && enabled == other.enabled && axes[0] == other.axes[0]
            && axes[1] == other.axes[1] && axes[2] == other.axes[2] && count == other.count && offset == other.offset
            && levels == other.levels && how == other.how && with == other.with && keep == other.keep && wears == other.wears
            && numbers == other.numbers && formulas == other.formulas && objects == other.objects && shows == other.shows
            && bones == other.bones && method == other.method && width == other.width && segments == other.segments
            && angle == other.angle && marks == other.marks && thickness == other.thickness && side == other.side
            && rims == other.rims && even == other.even
            && (recipe == other.recipe || (recipe && other.recipe && *recipe == *other.recipe));
    }
    bool operator!=(const Modifier &other) const { return !(*this == other); }
};

// The limits. An array of 100 is far more than a scene needs; more
// modifiers on one object than maxModifiers are refused, as is an offset
// further than maxArrayOffset. Arrays stacked on arrays multiply, and each
// level of subdivision has four times the faces of the last, so the
// evaluated mesh is capped too: evaluation stops adding copies once the
// next one would take it past maxEvaluatedFaces faces or
// maxEvaluatedVertices vertices, and a subdivision stops at the highest
// level that stays within both, worked out before any of it is made
// (level 0, the mesh as it was, if even one level wouldn't fit). A bevel makes
// fewer segments, or none, and a wall that wouldn't fit isn't made. Each says
// it was cut short.
constexpr int maxModifiers = 16;
constexpr int maxArrayCount = 100;
constexpr float maxArrayOffset = 10000;
constexpr float maxModifierWidth = 1000; // Of a bevel and of a wall.
constexpr int maxEvaluatedFaces = 250000;
constexpr int maxEvaluatedVertices = 1000000;
// How near the mirror plane a vertex must be, in the mesh's own units, to
// be welded to its copy.
constexpr float mirrorWeld = 1e-4f;

// An object that a boolean modifier or a recipe names: its shape, with its own modifiers
// applied, and where that is in the space of the object it shapes.
struct ModifierPiece {
    QString key, name;
    PolyMesh mesh;
    QMatrix4x4 into;
    // Its materials, for a boolean they come along with; empty for one that
    // has no use for them, whose object needn't hear of a new colour.
    Brought brought = {};

    bool sameShape(const ModifierPiece &other) const {
        return key == other.key && into == other.into && brought.ofFaces == other.brought.ofFaces && mesh == other.mesh;
    }
    // The name is only for saying which it was.
    bool operator==(const ModifierPiece &other) const { return sameShape(other) && brought.looks == other.brought.looks; }
    bool operator!=(const ModifierPiece &other) const { return !(*this == other); }
};

// Why a modifier did nothing, or less than it was asked to.
enum class ModifierTrouble {
    None,
    Short,       // A limit stopped it.
    Lost,        // What it names isn't there.
    Open,        // The object's own surface is open, so it has no inside.
    OtherOpen,   // The other's is.
    Missed,      // The other doesn't reach into it.
    NothingLeft, // There would be nothing left of the object.
    Failed,      // The two meet in a way that couldn't be worked out.
    Crowded,     // The two have more materials than one object can.
    Unmade,      // A recipe can't be made: recipeTroubles() says why.
    Unheld,      // None of a skin's bones holds any of its points.
    Narrow,      // Some of a bevel or a wall has less than was asked for.
    Unmarked,    // The edges have no attribute of the name a bevel goes by.
    Blunt,       // None of the edges is one a bevel takes.
    Unbevelled,  // The edges meet in a way that couldn't be worked out.
    NoRoom,      // The scene as a whole has none left for it (see sceneroom.h).
};
// Whether it left the mesh as it was.
inline bool didNothing(ModifierTrouble trouble) {
    return trouble != ModifierTrouble::None && trouble != ModifierTrouble::Short && trouble != ModifierTrouble::Narrow;
}

// "mirror", "array", "subdivision", "boolean", "recipe", "skin", "bevel" and
// "solidify", as files and QML name them; false for anything else.
QString modifierTypeName(Modifier::Type type);
bool modifierTypeFromName(const QString &name, Modifier::Type *type);

// How much of a scene's room (see sceneroom.h) a step takes that is given so
// many points and faces and makes so many, counted together: as many times
// that as it takes longer than a copy does.
qint64 modifierWork(Modifier::Type type, qint64 handled);

// "union", "difference" and "intersection".
QString booleanName(BooleanKind kind);
// "own" and "other", and "" for as is usual.
QString wearsName(Modifier::Wears wears);
bool wearsFromName(const QString &name, Modifier::Wears *wears);

// The materials an object has as its modifiers are applied: given with its own,
// and gets those that recipes and booleans bring.
struct Looks {
    MaterialPart own;             // How the object looks itself.
    QVector<MaterialPart> parts;  // Its parts, then those brought.
    QVector<QString> from;        // For each part, the lasting id of the object it came from, or empty.
    // For each modifier, what a boolean's bringing them came to, and what a
    // recipe brought.
    QVector<Joining> joinings;
    QVector<QVector<MaterialPart>> recipes;

    static Looks of(const SceneObject &object);
};
// "linear" and "volume", for a skin.
QString skinMethodName(SkinMethod method);
bool skinMethodFromName(const QString &name, SkinMethod *method);

// The enabled modifiers of the list applied to base, in order, for an
// object of this scale. The result's first vertices are base's, one for
// one and in their order, so a vertex number of the base names the vertex
// made from it: the same point after a mirror or an array, which add their
// copies after the base, and the point moved toward the smooth surface
// after a subdivision. A boolean and a bevel keep no such order. Faces keep their numbers only while no subdivision
// has run: a mirror or an array puts the base's faces first, but a
// subdivision replaces every face with its quads. Nothing outside the
// modifiers relies on either: edit mode, its overlay and element picking
// work on the base mesh itself. cut, if given, says whether a limit stopped
// it adding copies or levels; subdividedOut, whether a subdivision made at
// least one level that no boolean has cut into since; troubles, one for each
// modifier of the list, and said what is wrong with each recipe. pieces are
// what the booleans and recipes name, and posed how far each of the skin's bones is
// from rest, none for as it is at rest. looks are the object's own, for a recipe's
// materials to be matched with by name, and get those that come added. leasts
// are the least width or thickness anywhere on each bevel or wall, else 0. work
// is what it took, by modifierWork(): past sceneRoom nothing more is applied.
PolyMesh applyModifiers(const PolyMesh &base, const QVector<Modifier> &modifiers, const QVector3D &scale,
                        bool *cut = nullptr, bool *subdividedOut = nullptr, const QVector<ModifierPiece> &pieces = {},
                        QVector<ModifierTrouble> *troubles = nullptr, QStringList *said = nullptr,
                        Looks *looks = nullptr, const QVector<QMatrix4x4> &posed = {}, QVector<float> *leasts = nullptr,
                        qint64 *work = nullptr);

// The object's mesh as drawn, exported and picked: its own mesh with its
// shapes added (see shapekeys.h) and its modifiers applied. With none of either it is the object's mesh itself,
// sharing its data. The result is kept with the object and worked out again
// only when its mesh, its modifiers or what they depend on change: the
// object's scale for an array, a bevel or a wall, and for a boolean the pieces the object was
// handed last (see cuts.h). One that the scene has no room for (SceneObject::overRoom)
// is its own mesh with its shapes, and cut.
PolyMesh evaluatedMesh(const SceneObject &object, bool *cut = nullptr);

// The mesh with the coordinates the object has for a file (SceneObject::laid), where
// it is of the shape they were made for. evaluatedMesh() has them already.
PolyMesh asLaid(const SceneObject &object, PolyMesh mesh);

// The same with no bone turned and no shape added.
PolyMesh unbentMesh(const SceneObject &object);
// evaluatedMesh() for drawing: one that is bent has its unbent points along,
// for a texture to be laid by, unless its faces aren't the same ones.
PolyMesh drawnMesh(const SceneObject &object);

// What came of each of the object's modifiers, one for one, and in English
// what was wrong, for the command line: "\"Window\" doesn't reach into it".
QVector<ModifierTrouble> modifierTroubles(const SceneObject &object);
QString troubleText(ModifierTrouble trouble, const QString &with);
// What is to be said of the object's bevels and walls, in English, one for one:
// empty for one that did as it was asked and for the other modifiers.
QStringList edgeTroubles(const SceneObject &object);
// What is wrong with each that is a recipe, in English, one for one; empty
// for the rest and for one that is made.
QStringList recipeTroubles(const SceneObject &object);

// How the object is drawn and exported: its own shading, except that Auto
// draws a mesh its modifiers subdivided (by at least one level) smooth, as
// the smoothing asks for, where the angle rule would leave a low level
// faceted. Flat and Smooth are as chosen, and the setting itself, which the
// panel and the file show, stays Auto.
Shading drawnShading(const SceneObject &object);

// The mesh as it comes to a skin, with its weights read. While only the bones
// move this stays as it was, and just the points are worked out again.
struct SkinBase {
    PolyMesh mesh;
    SkinWeights weights;
    int loose = 0; // How many points no bone holds.
    qint64 work = 0;
    bool cut = false, subdivided = false;
    QVector<ModifierTrouble> troubles;
    QStringList said;
    QVector<float> leasts;
    Looks looks;
};

// What evaluatedMesh() keeps with an object: the inputs it was worked out
// from, to tell whether it still holds, and the result.
struct EvaluatedMeshCache {
    PolyMesh base;
    QVector<float> shapes; // How much of each of its shapes was added.
    QVector<Modifier> modifiers;
    QVector3D scale;
    QVector<ModifierPiece> pieces;
    QVector<QMatrix4x4> posed;
    std::shared_ptr<const SkinBase> skin;
    PolyMesh result;
    bool cut = false;
    bool subdivided = false;
    QVector<ModifierTrouble> troubles;
    QStringList said;
    QVector<float> leasts;
    // How the object looked, whose parts a recipe's are matched with by name
    // and a joined solid's by how they look, and all it has with those that
    // came (see materialparts.h).
    Looks given, looks;

    qint64 took = 0; // Milliseconds it took to make.
    qint64 work = 0; // By modifierWork().
    bool without = false; // Made for one that is overRoom.
    bool holdsFor(const SceneObject &object) const;
    // Whether it holds but for how things look. Then again() is the same shape
    // with the looks as they are now, or null where they number the faces
    // otherwise: a colour that is keyed needn't have a solid joined again at
    // every frame.
    bool sameShapeFor(const SceneObject &object) const;
    std::shared_ptr<const EvaluatedMeshCache> again(const SceneObject &object) const;
    // Those the object didn't have itself.
    QVector<MaterialPart> broughtParts() const { return looks.parts.mid(given.parts.size()); }
    // Whether it holds but for where the bones are.
    bool isLike(const SceneObject &object) const;

private:
    bool sameButPosed(const SceneObject &object) const;
};
