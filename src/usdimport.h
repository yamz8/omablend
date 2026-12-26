#pragma once

#include <QString>

#include "objimport.h"

// USD import, .usda, .usdc, .usd and .usdz: what Omablend can hold of a scene
// another tool wrote, as the same ObjImport readGltf() gives. usdscene.h puts
// the scene together out of its files, and this makes objects of it.
//
// Read: every defined and active Mesh, light and Camera, a parent before what
// is under it, turned to Y up and measured in metres whatever the file is in
// (its unit goes into the shapes or the scales, whichever leaves most scales
// nearer to 1, as for an FBX). An object's place in the world becomes its
// position, rotation and scale, with every kind of xformOp worked in; where a
// parent's stretch shears it, the shape itself is stretched. A mesh keeps its
// polygons, its vertices, its creases and its primvars, those on corners,
// points or faces as attributes. Its GeomSubsets are its parts. A PointInstancer
// becomes the objects it shows.
//
// Most tools, Omablend and Blender among them, write an object as an Xform with
// its shape in it. The two are one object here, with the Xform's name, where
// they say so or have the same name, and what else is in the Xform is parented
// to it. Any other prim that only holds others isn't kept, and what it held
// stands where it stood.
//
// Materials are UsdPreviewSurfaces, their numbers and their images: colour,
// normals and roughness, by the rules glTF's are (see gltfimport.h), laid by
// the primvar the image names and as a UsdTransform2d moves it.
//
// Time samples of xformOps become keys on whole frames, straight from one to
// the next, and only as many as say the same. An object that a parent carries
// has keys only for how it moves under it. The file's range and speed come
// along in ObjImport::timing.
//
// What Omablend's own export notes beside things (userProperties:omablend) is
// read back: a light's strength, glass, sheen, the camera in use.
//
// Normals choose which way the object is shaded and which of its edges are
// marked sharp (see shadingBy()); with none it is flat, or smooth for a mesh that is
// to be subdivided, which is what USD has such meshes look like.
//
// Skeletons become bones (see usdskel.h), and a mesh that follows one stands as
// it was bound, with weights and a skin. What an animation makes of the joints
// becomes the bones' own keys, whichever way standBones() turned them, and the
// one it has of blend shapes their weights'. A mesh with its points at each
// frame gets a shape for each, as cloth has.
//
// Not read, and said in leftOut: animation of anything else, curves, points,
// volumes and the plain solids (Sphere and the like), vertex colours,
// subdivision, dome lights, orthographic cameras, prims for guides and
// stand-ins, value clips, and materials of other kinds.
//
// Refused, with nothing read: a file that can't be read or isn't USD, one past
// glTF's limits or usdlayer.h's, damaged ones, a place out of reach, and one
// with no faces at all. A file it only refers to is gone without, and said.

// Whether a path is named as a USD file.
bool isUsdPath(const QString &path);

// Reads the file, as readGltf() does. The limit is on the file with everything
// beside it that it names. May run on any thread.
ObjImport readUsd(const QString &path, qint64 limit = 256ll * 1024 * 1024);
