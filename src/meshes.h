#pragma once

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector2D>
#include <QVector3D>
#include <QVector>

#include <array>
#include <memory>

#include "attribute.h"
#include "blend.h"
#include "curve.h"
#include "facelist.h"
#include "shapekeys.h"
#include "text.h"

// Whether the two are the same points, number for number.
bool pointsMatch(const QVector<QVector3D> &a, const QVector<QVector3D> &b);
// How many points have been looked at for that, ever. A test counts these.
qint64 pointsCompared();

// An object's own shape: welded vertices and polygon faces. Each face lists
// three or more vertex indices counter-clockwise as seen from outside, so a
// quad stays a quad and a cylinder's cap is one polygon. There are no loose
// edges or vertices: every vertex belongs to a face. Both lists are
// implicitly shared, so an undo step that keeps the scene copies no mesh
// until one is changed, and comparing a mesh with its own copy is instant.
struct PolyMesh {
    QVector<QVector3D> vertices;
    FaceList faces;
    // Named values kept with it (see attributes.h).
    QVector<Attribute> attributes;
    // Other shapes its points can take (see shapekeys.h).
    QVector<ShapeKey> shapes;
    // The curve it was made from (see curve.h), or none. What changes the
    // mesh in any other way than by its curve makes it a plain one.
    std::shared_ptr<const Curve> curve;
    // Or the text (see text.h), in just the same way.
    std::shared_ptr<const Text> text;
    // Or the blend (see blend.h).
    std::shared_ptr<const Blend> blend;
    // Where its points are when nothing bends it, for one that is drawn bent:
    // a texture is laid by those, so that it stays on its spot of the surface
    // (see drawnMesh()). Empty for any other mesh.
    QVector<QVector3D> unbent;

    // Forgets what it was made from, as it is changed by hand or for good.
    void makePlain() { curve = nullptr, text = nullptr, blend = nullptr; }

    bool isEmpty() const { return faces.isEmpty(); }
    bool operator==(const PolyMesh &other) const {
        return pointsMatch(vertices, other.vertices) && faces == other.faces && attributes == other.attributes && shapes == other.shapes
            && (curve == other.curve || (curve && other.curve && *curve == *other.curve))
            && (text == other.text || (text && other.text && *text == *other.text))
            && (blend == other.blend || (blend && other.blend && *blend == *other.blend)) && pointsMatch(unbent, other.unbent);
    }
    bool operator!=(const PolyMesh &other) const { return !(*this == other); }
};
Q_DECLARE_METATYPE(PolyMesh)

// A mesh as triangles for drawing and picking: one normal per position, and
// the polygon each triangle came from.
struct Mesh {
    QVector<QVector3D> positions;
    QVector<QVector3D> normals; // One per position.
    QVector<quint32> indices;   // Three per triangle.
    QVector<int> faceOf;        // One per triangle: its face in the PolyMesh.
    // Only for a textured object (see texcoords.h), else empty: one each
    // per position, the texture coordinate and the directions of its U and
    // V across the surface, for normal maps.
    QVector<QVector2D> texcoords;
    QVector<QVector3D> tangents, binormals;
};

// Faces meeting at less than this many degrees are drawn smooth across
// their edge, and sharper ones crisp: a sphere stays round and a cylinder's
// caps stay flat with no setting on the object.
constexpr float smoothAngle = 40, roundedAngle = 60;

// How an object's faces are shaded: Auto smooths across edges gentler than
// smoothAngle, Flat leaves every face faceted, and Smooth blends across
// every edge. Written in files as "auto", "flat" and "smooth".
//
// Rounded isn't one to choose: it is Smooth but for edges sharper than
// roundedAngle, and how the path tracer has smooth glass. Light is bent by a
// normal, and one that is half a wall's and half its rim's sends it out where
// there is no glass.
enum class Shading { Auto, Flat, Smooth, Rounded };
QString shadingName(Shading shading);
// False for a name that is none of the three.
bool shadingFromName(const QString &name, Shading *shading);

// "cube", "sphere", "cylinder", "cone", "torus", "plane", in the order the
// app offers them.
QStringList meshKinds();

// The kind of an object whose mesh came from another tool's file rather
// than from a primitive. It has no primitive to fall back on, so a scene
// file must carry its mesh, and it isn't offered among meshKinds().
inline const QString importedKind = QStringLiteral("mesh");

// The primitive a new object of a kind starts as: one unit across, centered
// on the origin, Y up. Empty for a kind that isn't one of meshKinds().
PolyMesh makePrimitive(const QString &kind);

// The vector made one long, or zero if it has no direction to speak of.
// QVector3D::normalized() gives up on anything shorter than 0.00001, and the
// cross product that is a face's direction is as small as its area: a bevel
// of a few thousandths would have faces with no direction.
QVector3D unitVector(const QVector3D &vector);

// A face's normal by Newell's method, which holds for any polygon, flat or
// slightly bent, convex or not; zero for one with no area.
QVector3D faceNormal(const PolyMesh &mesh, int face);
// The face's centre: the mean of its corners.
QVector3D faceCenter(const PolyMesh &mesh, int face);
// The face cut into triangles, as triples of its vertices.
QVector<std::array<int, 3>> faceTriangles(const PolyMesh &mesh, int face);

// The normal at each corner of each face (normals[face][corner]): the mean
// of the faces around the corner's vertex that lie within smoothAngle of
// this one, each weighted by its angle at the vertex, and less the shorter it
// is beside the longest of them, so a wide face stays flat to its edge next
// to a narrow bevel. Flat shading gives
// every corner its face's own normal, and Smooth takes in every face around
// the vertex. Neither Auto nor Smooth goes across edges marked sharp (see
// smoothing.h).
QVector<QVector<QVector3D>> cornerNormals(const PolyMesh &mesh, Shading shading = Shading::Auto);

// Each face cut into triangles, with the corner normals. A corner keeps one
// position for every distinct normal at its vertex.
Mesh triangulate(const PolyMesh &mesh, Shading shading = Shading::Auto);
// The same with a texture coordinate at each corner of each face
// (texcoords[face][corner]): a corner keeps one position for every distinct
// normal and coordinate at its vertex, and each gets its tangent and
// binormal.
Mesh triangulate(const PolyMesh &mesh, Shading shading, const QVector<QVector<QVector2D>> &texcoords);
// Works out the tangents and binormals of one with texture coordinates anew.
void layTangents(Mesh *mesh);

// triangulate(makePrimitive(kind)).
Mesh makeMesh(const QString &kind);

// One shape of letter, and where each copy of it stands, in the text's own
// space. Drawn instead of the whole mesh when a text is long: the letters are
// the same shape, so the picture is the mesh's and the points are held once.
struct LetterRun {
    PolyMesh glyph;
    QVector<QVector3D> places;
};
// Empty when the mesh isn't a text, or is short enough that drawing it whole
// is as cheap, or when OMABLEND_WHOLE_TEXT is set so a picture can be compared
// with the letters drawn apart. A letter's points are shared by every text that
// draws that letter at the same size.
QVector<LetterRun> letterRuns(const PolyMesh &mesh);
