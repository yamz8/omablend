#pragma once

#include <QVector3D>
#include <QVector>

#include <array>
#include <memory>
#include <vector>

#include "varysteps.h"

// How near each place of a surface is to an outward edge, or how far down in a
// hollow it lies: edge(width) and hollow(width) in the formulas of a material
// that varies (vary.h).
//
// Both are measured by looking round from the place, as far as the width and no
// further, at the surface itself. edge() looks into the object: along how many
// of the ways in does one come out again, through a surface that is turned
// another way? hollow() looks out: along how many does one meet the object
// again? Half of the ways is 1. Beside a square edge, or a square inner corner,
// that falls evenly from 1 at the edge to 0 a width away.
//
// So nothing is asked of the mesh's own edges, and what is measured is the same
// however finely the faces are divided: a flat seam is nothing, a bevel narrower
// than the width is an edge as a sharp one is, and a ball much larger than the
// width has none. What is met counts by how far it is turned from the place, and the
// nearer it is the less it need be: a surface that turns slowly is a round thing, which
// would have the edges of its facets otherwise. The far side of a thin plate doesn't
// count.
//
// Looking round takes too long to do at each pixel. It is done once for a shape,
// at places that lie close where the number changes and far apart where it
// doesn't, and every render reads between those: the traced one and the pictures
// of the quick one have the same numbers.
class EdgeField {
public:
    enum Kind { Edge, Hollow };
    // The widths a formula may ask for, in scene units.
    static constexpr float leastWidth = 1e-4f, mostWidth = 1e4f;

    // `corners` has `stride` numbers for each corner of each triangle, the first
    // six its place and how it faces there, in the object's own space. One that was
    // worked out before, for a copy or an earlier picture, is handed out again.
    static std::shared_ptr<const EdgeField> of(const float *corners, qsizetype triangles, int stride, const QVector3D &scale, Kind kind, float width);

    // The number at a place on a triangle: how much there is in it of the second
    // and of the third corner, with how those change.
    vary::Changing at(qsizetype triangle, vary::Changing second, vary::Changing third) const;

    // Places where there is much of it, at most so many, as far over the surface as
    // they are found: an edge can be too narrow for places by chance to meet it.
    struct Spot {
        qsizetype triangle;
        float second, third;
    };
    std::vector<Spot> spots(size_t most) const;

    // Whether it was too much to look everywhere there may be an edge: the width is
    // too small for so large an object.
    bool isCoarse() const { return m_coarse; }
    qint64 bytes() const { return qint64(m_cells.size() * sizeof(Cell)); }

    // How many were worked out, not handed out again, and from how many places
    // somebody looked round, in this process. For tests.
    static qint64 made();
    static qint64 looks();

private:
    // A triangle with the number at its corners, or one that is halved across an
    // edge. The first ones are the surface's own.
    struct Cell {
        std::array<float, 3> value{0, 0, 0};
        quint32 halves = 0; // Four times the first half's number, plus the edge: 0 for none.
    };
    friend class EdgeFieldMaker;
    std::vector<Cell> m_cells;
    qsizetype m_triangles = 0;
    bool m_coarse = false;
};
