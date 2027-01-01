#pragma once

#include <QJsonArray>
#include <QMatrix4x4>
#include <QStringList>
#include <QVariantMap>
#include <QVector3D>
#include <QVector>

#include <memory>

#include "edgefield.h"
#include "meshes.h"
#include "varysteps.h"

struct SceneObject;
struct WornMaterial;
struct WornMaterials;

// A material that varies over the surface by itself, with no picture: stains
// and dirt, snow on what faces up, bands along an axis, a shade for each object.
// A list of layers, each laid over the one before, on an object's own material
// and on each of its parts:
//
//   "vary": [{"where": "smooth(0.5, 0.8, up + 0.2 * noise(x*8, y*8, z*8))",
//             "color": "#f4f7fb", "roughness": 0.9, "bump": 0.01},
//            {"along": "height", "ramp": [[0, "#7a5230"], [1, "#a87848"]]}]
//
// `where` says how much a layer counts, from 0 to 1, by a formula (formula.h);
// without it, everywhere. What it brings is a colour, or one of a ramp by a
// formula, `along`, or one painted on the mesh, {"attribute": "tint"}; a
// roughness, a metallic and an emission, each a number or a formula; and a
// bump, by how many scene units the surface stands out there.
//
// The formulas know x, y and z, in scene units on the object at rest, height, up,
// object, and every number painted on the mesh by its name, and may ask how near an
// edge a place is, or how deep in a hollow, with edge(width) and hollow(width)
// (edgefield.h). They are made into
// short steps once, when they are read (varysteps.h). The traced render runs
// those steps at each place. The quick render and the window do not: the
// processor works them out into pictures, which the card only looks up
// (varypictures.h).
class MaterialVary {
public:
    static constexpr int mostLayers = 8, mostStops = 16, mostSteps = 120;
    // What costOf() of all the steps may be, so a formula that would take too
    // long to work out into a picture is refused when it is read.
    static constexpr float mostCost = 80;

    // A number painted on the mesh, or the part of a painted colour, that an
    // input of the steps holds; or one measured on it, "edge" or "hollow", with its
    // width, and then nothing painted is meant.
    struct Painted {
        QString name;
        int part = 0;
        bool color = false;
        float width = 0;
        bool measured() const { return width > 0; }
        bool operator==(const Painted &other) const {
            return name == other.name && part == other.part && color == other.color && width == other.width;
        }
    };
    struct Made {
        QVector<vary::Step> steps;
        QVector<Painted> painted; // By input, from vary::firstPainted on.
        float cost = 0;
        int layers = 0;
        bool bumps = false, colors = false, shines = false;
        bool glows = false;
        float mostGlow = 0; // The most emission a layer brings, 1000 for a formula.
        bool random = false; // Whether a formula has random() or noise().
        bool measures = false; // Whether one has edge() or hollow().
    };

    bool isSet() const { return m_made != nullptr; }
    const QJsonArray &json() const { return m_json; }
    const Made &made() const { return *m_made; }
    // Whether two are made alike is told at once for copies.
    std::shared_ptr<const Made> shared() const { return m_made; }

    // Reads the layers, or returns false with a plain sentence that names the
    // place. An empty list, or null, is none.
    static bool read(const QJsonValue &value, MaterialVary *vary, QString *why);

    bool operator==(const MaterialVary &other) const { return m_made == other.m_made || m_json == other.m_json; }
    bool operator!=(const MaterialVary &other) const { return !(*this == other); }

private:
    QJsonArray m_json;
    std::shared_ptr<const Made> m_made;
};

// "varies by 2 layers: color, bump", for a line of text.
QString varyText(const MaterialVary &vary);
// What `describe` says of it: what each layer changes and by which formula.
QJsonArray varyReport(const MaterialVary &vary);
// What is wrong with it on this object, a sentence each: a name that is painted
// nowhere on it, a layer that counts nowhere, a formula that has no number. It
// looks at so many places of the surface.
QStringList varyFaults(const SceneObject &object, int looks = 2048);
// How brightly one of an object's materials that varies glows, on average over
// what wears it.
double variedGlow(const SceneObject &object, const WornMaterials &worn, const WornMaterial &one);
// The names formulas in it know but for what is painted.
const QStringList &varyNames();
// The functions only they have: edge and hollow.
const QStringList &varyMeasures();

// How an object stands without its animation, which is what its material varies
// by: it is carried along by whatever moves the object.
struct VaryStance {
    QVector3D up{0, 1, 0};    // Which way is up, in the object's own turned axes.
    QVector3D scale{1, 1, 1}; // At rest.
    float low = 0, high = 1;  // Its own Y from its lowest point to its highest, before the scale.
    float number = 0;         // Its own whole number.

    bool operator==(const VaryStance &other) const {
        return up == other.up && scale == other.scale && low == other.low && high == other.high && number == other.number;
    }

    static VaryStance of(const SceneObject &object);
    static VaryStance of(const SceneObject &object, const PolyMesh &mesh);
    static float numberOf(const QString &key);
    // Which way is up for one turned so (Euler degrees).
    static QVector3D upOf(const QVector3D &rotation);
};

// What is known of each corner of a surface's triangles that isn't in the
// triangles themselves: where it is with nothing bending the mesh, how it faces
// there, and what is painted. And what is measured on it, which three corners don't say.
struct VaryCorners {
    int width = 6;
    QVector<float> values; // width numbers for each corner of each triangle.
    const float *at(qsizetype triangle, int corner) const { return values.constData() + (3 * triangle + corner) * width; }

    // `drawn` is made of mesh, whole or a part of it, in the mesh's own space.
    static VaryCorners of(const PolyMesh &mesh, const Mesh &drawn, Shading shading, const MaterialVary::Made &made, const VaryStance &stance);
    // Whether the triangles alone don't say it.
    static bool needed(const PolyMesh &mesh, const MaterialVary::Made &made);

    // Puts what is measured at a place among its inputs.
    void measure(qsizetype triangle, float u, float v, vary::Inputs *inputs) const;
    // Places, as a triangle and how far along its sides, that are sure to be at the
    // edges and in the hollows there are.
    struct Spot {
        qsizetype triangle;
        float u, v;
    };
    QVector<Spot> spots(int most) const;
    // Whether a width is too small for so large an object, see EdgeField::isCoarse().
    bool isCoarse() const;

private:
    struct Measured {
        int input;
        std::shared_ptr<const EdgeField> field;
    };
    QVector<Measured> m_measured;
    // All of the mesh at rest, which is what is measured: also of an object that has
    // more materials, and the same however it bends. Which of its triangles each of
    // these is, or -1 minus the first of its face's where a bend has the face cut into
    // others.
    struct Rest {
        QVector<float> corners;
        QVector<int> faceOf;
    };
    std::shared_ptr<const Rest> m_rest;
    QVector<int> m_restOf;
};
// The three corners' inputs, and what they are between: at `u` along the first
// side and `v` along the second, with the changes along those two sides.
// Each corner is six numbers, its place and how it faces, and then as many as are
// painted.
vary::Inputs varyInputs(const float *a, const float *b, const float *c, int painted, float u, float v, const VaryStance &stance);
inline vary::Inputs varyInputs(const VaryCorners &corners, qsizetype triangle, float u, float v, const VaryStance &stance) {
    vary::Inputs inputs = varyInputs(corners.at(triangle, 0), corners.at(triangle, 1), corners.at(triangle, 2), corners.width - 6, u, v, stance);
    corners.measure(triangle, u, v, &inputs);
    return inputs;
}
// The same normal with bumps put on it: `across` and `along` are the two ways the
// height was found to change in.
QVector3D bumped(const QVector3D &normal, const QVector3D &across, const QVector3D &along, const vary::Changing &height);
