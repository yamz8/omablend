#pragma once

#include <QColor>
#include <QImage>
#include <QMatrix4x4>
#include <QPair>
#include <QStringList>
#include <QVector3D>
#include <QVector>
#include <array>
#include <cmath>

#include "backend.h"

// What reading a scene another tool wrote takes, whichever format it is in:
// places worked out of a tree of matrices, and colours, glows and lights as
// Omablend has them. Shared by gltfimport.cpp, fbximport.cpp and
// usdimport.cpp.

// Further out than anything is, as readObj() has it.
constexpr double farthest = 1e30;

using Vector = std::array<double, 3>;

// A place in the world: a 3 x 3 matrix and where it moves the origin, in
// doubles, so a long chain of parents adds no noise of its own.
struct Place {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    double at[3] = {0, 0, 0};

    Place operator*(const Place &child) const {
        Place out;
        for (int r = 0; r < 3; ++r) {
            out.at[r] = at[r];
            for (int c = 0; c < 3; ++c) {
                out.m[r][c] = m[r][0] * child.m[0][c] + m[r][1] * child.m[1][c] + m[r][2] * child.m[2][c];
                out.at[r] += m[r][c] * child.at[c];
            }
        }
        return out;
    }
    bool isWithinReach() const {
        for (int r = 0; r < 3; ++r) {
            if (!(std::abs(at[r]) <= farthest))
                return false;
            for (double part : m[r])
                if (!(std::abs(part) <= farthest))
                    return false;
        }
        return true;
    }
};

// A name as a file has it, cut to at most so many characters where it is longer,
// never inside a letter: one may be a pair of characters, or have marks on it.
constexpr int longestImportedName = 120;
QString cutName(const QString &name, int most = longestImportedName);
// Cuts the objects' names, as a file can give one of megabytes. Two that
// differed still do, by a number.
struct ObjImport;
void cutNames(ObjImport *model);

// Splits a place into a turning and a scale, or returns false when its axes
// aren't square to each other, which is a shear. A mirroring place needs a
// scale below zero, and signs says which of the node's own were.
bool split(const Place &place, const Vector &signs, QVector3D *rotation, QVector3D *scale);
// The same for a sheared one: the turning nearest to it, and how much longer
// that makes each axis. False, with nothing said, for one that is flat.
bool splitNearest(const Place &place, const Vector &signs, QVector3D *rotation, QVector3D *scale);
// Which way a light or a camera faces: along its place's -Z with its Y up,
// whatever stretches or mirrors it.
QVector3D facing(const Place &place);
QVector3D positionOf(const Place &place);
// The same place as Qt has it, which is less exact, and back.
QMatrix4x4 matrixOf(const Place &place);
Place placeOf(const QMatrix4x4 &matrix);
// One that turns by a quaternion, the real part first, of any length.
Place turnedBy(double w, double x, double y, double z);
// A share of the way from one such turn to another, the shorter one.
void blendTurns(const double *a, const double *b, double share, double *out);
double volumeOf(const Place &place);
// The way back from a place, or false for one that squashes something flat.
bool inverse(const Place &place, Place *out);

// A joint of a file, and the bone it becomes.
struct ImportedBone {
    Place bound;     // Where it stood when the mesh was bound to it.
    int parent = -1; // Among the others, and before it.
    QString name;    // The file's; then one that no other has, as weights are named for it.
    float length = 0; // How long the file has it, whose Y it then lies along; 0 where it doesn't say.
    QString key;     // The rest is worked out.
    QVector3D position, rotation;
};
// Has each stand somewhere: neither glTF nor FBX says which way a joint points
// nor how long it is. Where its own Y leads to one that hangs from it, as from
// Blender, that is it. Any other is turned to point there: how a bone is turned
// at rest is nothing to the mesh.
void standBones(QVector<ImportedBone> *bones);
SceneObject boneOf(const ImportedBone &bone);

// The shape as the place's matrix leaves it, for one a scale can't hold.
PolyMesh baked(PolyMesh mesh, const Place &place);

// A linear colour as the scene's sRGB.
QColor colorOf(const Vector &linear, double alpha = 1);
// Whether a glow is so many times the colour, as an object glows here: with
// one picture for both, it then needs none for the glow.
bool isGlowOf(const Vector &glow, const Vector &color);
// Gives a surface the glow of a file, a linear colour that may be brighter
// than 1, and the colour that goes with it.
void takeGlow(const Vector &glow, Vector *color, SurfaceMaterial *material);
// A file's normal, one long, or null for one that has no direction.
QVector3D fileNormal(double x, double y, double z);
// A way to shade a mesh: its shading, and for each of meshEdges() whether it is
// marked sharp (see smoothing.h), or nothing where none is.
struct ShadingWay {
    Shading shading = Shading::Auto;
    QVector<float> sharp;
};
// Which way of shading gives a mesh the normals a file has, one for each corner of
// each face in turn and null for those it says nothing of, or the way nearest to
// them. Where several do, as on a cube that is flat and sharp alike, the first
// tried is it. Where none does by far, edges are marked where the normals of
// the faces on their two sides part, and the rest is smooth. near is false when
// that doesn't do it either, and it can be seen: normals that lean another way
// than any made from the shape.
struct ShadingFound : ShadingWay {
    bool near = true;
};
// Those of a whole object, auto first, as it is what an object is that nothing is
// said of.
QVector<ShadingWay> plainShadings();
ShadingFound shadingBy(const PolyMesh &mesh, const QVector<QVector3D> &normals, const QVector<ShadingWay> &tried);
void shadeBy(SceneObject *object, const ShadingWay &way);
// What to say of objects that have the nearest to their normals.
QString nearestShading(const QStringList &names);

// A normal map with its strength worked into it.
QImage strengthened(const QImage &normals, double strength);
// Whether an image is a normal map: mostly the blue of a surface that faces
// straight out. FBX has one slot that tools put both kinds of bumps into.
bool looksLikeNormals(const QImage &pixels);
// One of the materials a file's mesh wears.
struct ImportedLook {
    QString name; // The file's, or empty.
    QColor color = SceneObject().color;
    SurfaceMaterial material;
};
// Gives an object with its mesh these materials, in the file's order, ofFaces
// having the place in the list of each face's. The one at `own` becomes the
// object's own, and the others, but for those no face wears, its parts (see
// materialparts.h), named as the file has them, with a number where a name
// comes twice; -1 makes parts of all. Readers give the first as its own: tools
// put what a thing is mostly made of first, it is what the object was coloured
// by when Omablend had no parts, and unlike the most worn one it doesn't change
// when a face does. False when there are more parts than an object may have:
// the most worn are kept, and the faces of the others have the object's own.
bool wearLooks(SceneObject *object, const QVector<ImportedLook> &looks, const QVector<int> &ofFaces, int own);
// The sentence for leftOut on the objects that had more.
QString crowdedObjects(const QStringList &names);
// Gives the lights of these rows Omablend's own strengths, as other tools'
// units mean nothing here: the brightest of a kind gets the one a new light
// starts with, and the others theirs in the proportions of the file.
void balanceLights(QVector<SceneObject> *objects, const QVector<QPair<int, double>> &intensities);

// Adds what is wrong with a texture to a list for unreadTextures(), once, and
// only up to a number: a file may name any, and each is looked for among the
// rest.
void noteTexture(QStringList *textures, const QString &said);
// The sentence for leftOut on those.
QString unreadTextures(const QStringList &textures);
