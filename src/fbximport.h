#pragma once

#include <QString>
#include <QStringList>

#include "objimport.h"

// FBX import, text or binary, from version 3000 to 7700: what Omablend can
// hold of a file another tool wrote, as the same ObjImport readGltf() gives.
// The file itself is read by ufbx (third_party/ufbx), which opens nothing
// but the bytes it is handed.
//
// Read: every node with a mesh, a light or a camera, a parent before its
// children, turned to Y up and measured in metres whatever axes and unit the
// file is in. Its place in the world becomes the object's position, rotation
// and scale, with pivots, turning orders and the ways an FBX child may take
// its parent's scale all worked in; what a file moves only the shape by is
// worked into the shape. Where a parent's stretch shears it, the shape itself
// is stretched and only the position kept, as for a glTF. A mesh keeps its
// polygons and its vertices. One of several materials is one object with a
// part for each (see materialparts.h), named after the material, but for the
// first the file lists for it that a face has, which is the object's own.
//
// An object is parented to the nearest object above it in the file, so moving
// one carries what it carried there. A node that is neither a mesh, a light nor a
// camera isn't kept, as everything stands where it stood without it.
//
// A file in centimetres has either shapes in centimetres under nodes of scale
// 1, or shapes in metres under nodes of scale 100. The unit is put into the
// shapes or into the scales, whichever leaves most of the scales nearer to 1.
//
// Materials: colour, opacity, glow, and roughness and metallic where the file
// has them or where Blender hid them in its older kind of material. A colour
// image, normal map and roughness image become the object's texture, whether
// they are in the file or beside it, by the rules glTF's are (see
// gltfimport.h). An image takes the place of the number it is for, as FBX has
// it. Most files name images by a path on the computer they were made on, so
// one is also looked for by its name alone: beside the file, in `textures`
// there, and in the folder ending in .fbm that other tools unpack one into.
//
// Files of Blender's own exporter, which say so, are read by what it means:
// the turn of an image is in radians there, and a camera's film goes by the
// longer side of the picture. What it doesn't write, the side a camera was set
// to go by and what was hidden by eye or in renders alone, is said.
//
// Bones, skins, blend shapes and motion come as from a glTF (see gltfimport.h): a
// joint, and whatever the file calls a bone, becomes one that stands as it did
// when the mesh was bound to it, and blend shapes become shapes. Of a file's
// animations, the one that moves the most becomes keys, together with those of
// other things altogether, each frame worked out by ufbx. Animation that can't be
// read is left out, and the rest comes in as it stands at rest.
//
// Not read, and said in leftOut: other animations and keys of anything else, the
// steps on the way to a blend shape, shapes kept in files beside this one, curves and NURBS, area and volume lights,
// orthographic cameras, vertex colours, all but the first level of detail,
// and any other image.
//
// Refused, with nothing read: a file that can't be read or isn't FBX, one past
// glTF's limits or that takes more than maxFbxMemory to read, a mesh naming a
// vertex it doesn't have, a place that isn't a number or is out of reach, and
// a file with no faces at all.

// What ufbx may take for the scene, and as much again while reading: a small
// file can unpack into any amount.
constexpr qint64 maxFbxMemory = 1024ll * 1024 * 1024;

// Whether a path is named as an FBX file.
bool isFbxPath(const QString &path);

// Reads the file, as readGltf() does. The limit is on the file with the images
// beside it. May run on any thread.
ObjImport readFbx(const QString &path, qint64 limit = 256ll * 1024 * 1024);
