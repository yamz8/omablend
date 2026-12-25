#pragma once

#include <QString>
#include <QStringList>

#include "objimport.h"

// glTF 2.0 import, a .glb or a .gltf with its buffers: what Omablend can
// hold of a file another tool wrote, as the same ObjImport readObj() gives,
// so what takes one takes the other.
//
// Read: the default scene's nodes, first to last and children after their
// parent, each node with a mesh as one object of the kind "mesh". Its place
// in the world becomes the object's position, rotation and scale; where a
// parent's stretch shears it, which those three can't hold, the shape itself
// is stretched instead and only the position kept. Triangles, strips and
// fans, from any accessor glTF allows: every index and position type, strides,
// normalized and sparse ones. A vertex written several times, as glTF asks
// where its normals or texture coordinates differ, becomes one again, so edit
// mode gets a connected mesh; its faces are the file's triangles. A mesh of
// several materials is one object with a part for each (see materialparts.h),
// named after the material, but for the first, which is the object's own. In a
// file of Omablend's own what was a part is one again. Colours, metallic and roughness come from each
// material, and its glow with KHR_materials_emissive_strength. Perspective
// cameras come in too, and KHR_lights_punctual's lights, whose units mean
// nothing here: the brightest of a kind gets the strength a new one starts
// with, and the others theirs in proportion.
//
// A material's colour image, normal map and metallic-roughness image become
// the object's texture, wherever they are: in the .glb, in a data URI, or in
// a file beside this one. The images come out as bytes in ObjImport::images,
// for placeImages() to write (see importimages.h). The green of a
// metallic-roughness image becomes a grey roughness map, or a plain roughness
// if it is the same all over. Omablend has no map of what is metal, so the
// blue gives one value, that of most of the image. KHR_texture_transform and
// a second set of texture coordinates are worked into the mesh's own "uv",
// and a normal map's strength into its image. An image that is broken,
// missing, too large, or somewhere it may not be is left out and said to be,
// as the shape is still worth having.
//
// A skinned mesh stands where its first joint holds it, unbent, and its joints
// become bones that stand as they did when it was bound, with a Skin modifier and
// the weights (see skin.h). glTF doesn't say which way a bone points nor how
// long it is, so each goes to the next; one of our own says.
//
// Morph targets become shapes (see shapekeys.h). Motion becomes keys, of places,
// turns, sizes and how much of each shape shows: the first animation and any of
// other nodes, with only as many keys as it takes (see importmotion.h).
//
// Refused, with nothing read: a file that can't be read or isn't glTF 2, one
// past the limits below, any number, index or size in it that points outside
// what it has, a node reached twice (a loop, or one with two parents), a
// buffer given as a URL, an absolute path or one outside the file's folder,
// and a file with no faces at all.

// The file with the buffers and images beside it. More than an OBJ may be, as
// most of a large .glb is images.
constexpr qint64 maxGltfBytes = 256ll * 1024 * 1024;
// What maxObjBytes keeps an OBJ to, said outright, as one mesh in a glTF file
// can be placed any number of times: the faces of all the objects together.
constexpr qint64 maxGltfFaces = 1000 * 1000;
constexpr int maxGltfObjects = 20 * 1000;

// Whether a path is named as a glTF file, .glb or .gltf.
bool isGltfPath(const QString &path);

// Reads the file into result and returns true, or returns false with
// result's objects empty and what was wrong in result->error, and in error
// when given: ReadFailed, whose reason is the system's or a clause on what is
// wrong in the file ("its buffer view 3 reaches past the end of its buffer."),
// ImportTooLarge or ImportNoFaces. leftOut, when given, gets a sentence for
// each thing the file has that didn't come in as it was. Both are in English,
// as the command line speaks. Touches nothing but the file and its buffers,
// so it may run on any thread.
bool readGltf(const QString &path, ObjImport *result, SceneError *error = nullptr, QStringList *leftOut = nullptr,
              qint64 limit = maxGltfBytes);
