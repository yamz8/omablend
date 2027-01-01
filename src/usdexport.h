#pragma once

#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

#include "backend.h"

// USD export, as the readable .usda, or as a .usdz that holds one with its
// images: Y up and in metres, as the scene is.
//
// Every object with a mesh is an Xform under /Scene, or under its parent's,
// with its mesh as a child of the same name:
//
//   /Scene/Table_k3f9x2ab/Table_k3f9x2ab         the table's mesh
//   /Scene/Table_k3f9x2ab/Cup_h2m4q8ws/...       a cup parented to it
//
// A name is the object's in plain letters and its lasting id, so what else is
// in the scene never moves it; renaming the object or giving it another parent
// does. The name and the id as they are go along as displayName and as
// userProperties:omablend:name and :id. An object's place is relative to its
// parent, as USD has it, where the scene's own are in the world. A parent's
// scale would stretch its children in USD but not here, so an object with
// children has its scale on its mesh, where it reaches nothing else, and one
// without has it on its Xform. A parent that isn't exported itself (a light,
// a camera, one outside the collection asked for) is there as a bare Xform,
// holding the place.
//
// Hiding an object doesn't hide its children here but does in USD, so
// it is the mesh that is made invisible and never the Xform.
//
// A mesh is what the window draws, modifiers applied and every polygon kept,
// with the normals it is drawn with. One that several objects use is written
// once, in a class outside /Scene that they refer to. Its attributes are
// primvars: "uv" is st, and a "crease" on edges is USD's own, 1 being as
// sharp as can be. A material is a UsdPreviewSurface in /Scene/Materials.
//
// An object of several materials (see materialparts.h) is one mesh still, with
// a GeomSubset of the family materialBind for each that some face wears, called
// Part_ and the part's number (0 is the object's own), and bound to its own.
// A shared mesh has the subsets, and each object that refers to it says what
// they are of. The texture coordinates of each face are as the texture of its
// own material lies, all in the one st. Only the object's own is animated.
//
// A texture's images are UsdUVTextures, repeated and multiplied with the
// material as the window does, by coordinates worked out as the window's are
// (see texcoords.h): the tile's size, its turn and the object's own scale are
// all in st. A PNG or a JPEG is taken as it is, and any other image and a
// builtin as a PNG. Beside a .usda they are in "textures", where a different
// file of the same name is never written over; in a .usdz they are in it. One
// that can't be read is gone without, as in the window.
//
// A light keeps its colour, and gives a surface facing it the light it gives
// it here, which is pi times its strength (a white surface then sends on its
// strength of light every way, see lightlevel.h). A sun is a DistantLight of
// that, and the same everywhere. A lamp is a SphereLight the size of the
// traced render's bulbs. It fades here as strength / (1 + d² / 10), softer
// than light does, and in USD as light does, with 1 / d²: the two can only
// meet at one distance. That is √10 units, some 3.2, about how far a lamp
// hangs from what it lights. Its intensity I gives a surface I / 4d², so
// I = 4 pi d² strength / (1 + d² / 10) = 20 pi strength. Then a lamp is 1.75
// times as bright as here at 2 units and 5.5 times at 1, and never less than
// half as bright however far. The strength it had is kept beside it. A spot's
// cone is half its angle, as USD measures it, with the rim of the last
// quarter as its softness. OpenUSD's own renderer, HdEmbree, and Blender's
// Cycles both give a floor under a lamp what these numbers say. Blender's
// import takes a DistantLight for four times as bright as UsdLux has it,
// whatever it says; the file keeps to UsdLux, as others do.
//
// An area light is a RectLight or a DiskLight of its own size. It fades here as
// light does, so it is the same there at every distance: 5 pi times its
// strength, shared over its surface.
//
// A camera has a film 36 mm wide and as high as the render's shape makes it,
// the lens that gives its field of view, its focus, and an f-number that opens
// the lens as wide as its blur. One without a focus gets the distance it finds.
// One without perspective has a film as large as what it shows.
//
// Keys become time samples, a time being a frame: the scene's range, a sample
// for each frame where something changes, as USD has no ease but the straight
// line. An object that a moving parent carries stays put under it. What is
// keyed of a material is in one of the object's own.
//
// Bones that hang together, by each other or by a mesh that follows them, are
// one Skeleton in a SkelRoot of their own, and the meshes that follow them are
// in it too, wherever they are in the scene:
//
//   /Scene/Walker_k3f9x2ab_Rig/Skeleton/Motion
//   /Scene/Walker_k3f9x2ab_Rig/Walker_k3f9x2ab/Walker_k3f9x2ab
//
// The skeleton stands at the scene's origin, unturned, so its joints are where
// the bones are in the world. A mesh is as its modifiers leave it with nothing
// bent, and where it is at rest; it never moves by its prim, as some programs
// would add that to what its bones do. Points that no bone holds have a joint
// that goes as the mesh does. A joint's scale is handed on in USD and a bone's
// isn't here, so what hangs from a bone that is ever stretched one way more
// than another hangs from none there. The names, the ids, the lengths and,
// where the file's own tree has them otherwise, the parents of the bones are
// kept beside them, and so is the parent of an object that is parented to a
// bone or to such a mesh, which no prim can be under.
//
// How the bones and the shapes come to stand, by keys, reaches or formulas, is
// baked, a sample for each frame. Shapes are BlendShapes, and a mesh that has
// them and no bones gets a skeleton that does nothing, as USD keeps their
// weights there.
//
// What USD makes of each is worked out for every frame as it is written and
// held against how it is here. One that comes out more than a hundredth of its
// size off, by modifiers that work on the bent mesh, has its points, its extent
// and its normals for each frame instead. So has cloth, whose shapes are one
// for each frame anyway, and one whose modifiers make other faces with a shape
// than without. A mesh whose faces aren't the same at every frame, as when a cut
// goes through it, keeps those it has at rest, since all that is said of them
// would have to change along.
//
// What grows on an object (see hair.h) is BasisCurves beside its mesh, straight
// from point to point, one prim for each hair:
//
//   /Scene/Fox_k3f9x2ab/Coat
//
// It goes with the Xform as the mesh does, and its own scale takes back the
// object's, as strands are as long and wide as the scene has them. Where the
// skin bends, or hair hangs from what turns, its points are there for each
// frame: no skeleton bends curves. The colour of each strand, from root to tip,
// is its displayColor, which its material reads.
//
// What has no time samples is as it is at rest. What the file can't hold is
// said, the way lamps fade included.

// What the file has of the scene beside its objects.
struct UsdStage {
    Timing timing;
    float aspect = 16.0f / 9; // The render's width by its height.
    // The most bytes to hold of how meshes bend, for all their frames at once.
    // One of 50,000 points takes 144 MB for 240 frames; what there is no room
    // for is worked out three times instead of once.
    qint64 held = 256 * 1024 * 1024;
    // The most points of hair in the file, each counted once for every frame it
    // is there for: 360 MB of a .usdc, three times that as text. What has more
    // gets as many fewer strands, each up to three times as wide.
    qint64 hairPoints = 30'000'000;
};

// Finds a place for an image, by its path or a builtin's name, and returns
// what the file is to call it: empty for one that can't be read, which is
// then left out. Asked once for each.
using UsdImagePlacer = std::function<QString(const QString &image)>;

class UsdSink;

// Walks the scene and hands each prim, attribute, relationship and connection
// to sink, typed. False when sink.finish() is. leftOut gets a sentence, in
// English, for each kind of thing that isn't in the file as it is in the scene.
bool sendUsd(UsdSink &sink, const QVector<SceneObject> &objects, const UsdStage &stage = {}, const UsdImagePlacer &place = {},
             QStringList *leftOut = nullptr);

// Hands a .usda's bytes to sink a piece at a time, given the whole scene as
// stored: what isExported() is written. False as soon as sink is. leftOut gets
// a sentence, in English, for each kind of thing that isn't in the file as it
// is in the scene.
bool sendUsda(const SceneSink &sink, const QVector<SceneObject> &objects, const UsdStage &stage = {}, const UsdImagePlacer &place = {},
              QStringList *leftOut = nullptr);

// Writes the file atomically: a .usdz by a path ending so, a .usdc crate by a
// path ending so, and otherwise a .usda. Returns true, or false with the
// reason in detail.
bool writeUsd(const QVector<SceneObject> &objects, const UsdStage &stage, const QString &path, QString *detail, QStringList *leftOut = nullptr);
