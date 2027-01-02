#include "hair.h"

#include <QHash>
#include <QJsonArray>
#include <QMatrix4x4>
#include <QMutex>
#include <QQuaternion>
#include <QRegularExpression>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <deque>

#include "attributes.h"
#include "backend.h"
#include "modifiers.h"
#include "parallel.h"
#include "smoothing.h"
#include "trianglecontact.h"

namespace {
constexpr float Pi = 3.14159265358979f;

// Every number a hair has, for the file, the operation and its bounds.
struct HairNumber {
    const char *name;
    float Hair::*field;
    float low, high;
};
const HairNumber hairNumbers[] = {
    {"density", &Hair::density, 0, 1e9f},
    {"length", &Hair::length, 0, maxHairLength},
    {"thickness", &Hair::thickness, 0, maxHairLength},
    {"tipThickness", &Hair::tipThickness, 0, maxHairLength},
    {"lift", &Hair::lift, 0, 90},
    {"droop", &Hair::droop, 0, 1},
    {"curl", &Hair::curl, 0, 1},
    {"wave", &Hair::wave, 0, 1},
    {"clump", &Hair::clump, 0, 1},
    {"turns", &Hair::turns, 0.25f, 12},
    {"random", &Hair::random, 0, 1},
    {"roughness", &Hair::roughness, 0, 1},
    {"shades", &Hair::shades, 0, maxHairShades},
    {"otherShare", &Hair::otherShare, 0, 1},
    {"gust", &Hair::gust, 0, 1},
};
struct HairWhole {
    const char *name;
    int Hair::*field;
    int low, high;
};
const HairWhole hairWholes[] = {
    {"strands", &Hair::strands, 1, maxStrands},
    {"clumpSize", &Hair::clumpSize, 2, maxStrands},
    {"seed", &Hair::seed, 0, 1000000000},
};
struct HairWord {
    const char *name;
    QString Hair::*field;
};
const HairWord hairWords_[] = {{"where", &Hair::where}, {"lengthBy", &Hair::lengthBy}, {"part", &Hair::part}};

// A number from 0 up to 1 told by the strand's number and what it is for.
float chance(quint64 seed, quint64 strand, quint64 what) {
    quint64 x = seed * 0x9e3779b97f4a7c15ull + strand * 0xbf58476d1ce4e5b9ull + what * 0x94d049bb133111ebull + 0x2545f4914f6cdd1dull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    x ^= x >> 31;
    return float(x >> 40) / float(1 << 24);
}

QVector3D normalOr(const QVector3D &v, const QVector3D &other) {
    const float length = std::sqrt(QVector3D::dotProduct(v, v));
    return length > 1e-20f ? v / length : other;
}

QVector3D anyAcross(const QVector3D &n) {
    const QVector3D side = std::abs(n.x()) < 0.7f ? QVector3D(1, 0, 0) : QVector3D(0, 1, 0);
    return normalOr(QVector3D::crossProduct(side, n), {0, 0, 1});
}

float smooth(float t) { return t * t * (3 - 2 * t); }

// Where each strand is rooted, by what the mesh is at rest.
struct Root {
    int corners[3];      // The vertices of its triangle.
    int ways[3];         // The normal at each: see Roots::normals.
    float v = 0, w = 0;  // How far from the first towards the other two.
    float length = 1;    // By the painted attribute.
    int leader = 0;
};

struct Roots {
    // What they were made of.
    Hair hair;
    PolyMesh base;
    QVector<Modifier> modifiers;
    QVector<ModifierPiece> pieces;
    QVector<QString> partNames;
    QVector3D scale, stretch;
    Shading shading = Shading::Auto;

    PolyMesh rest;
    std::vector<Root> roots;
    // A normal is the sum of the faces that share it at rest. Which they are
    // is settled here, so bending the skin never makes a normal jump.
    std::vector<int> starts{0}, sharing;
    // The way it is combed there, on each of those faces along two of its
    // sides. A single face's would turn over where the skin is squeezed, as
    // inside a bent elbow.
    std::vector<std::array<float, 2>> combs;
    float length = 0, thickness = 0, tip = 0, size = 0;
    int leaders = 0;
    int each = 4;
    bool combed = false;
    bool guarded = false; // Whether the strands are kept out of the body.
    bool closed = false;
    bool wanting = false; // Whether density asked for more than there can be.
    QString trouble;
};

QVector3D times(const QVector3D &a, const QVector3D &b) { return {a.x() * b.x(), a.y() * b.y(), a.z() * b.z()}; }

QVector3D restScale(const SceneObject &object) { return object.hairScale.isNull() ? object.scale : object.hairScale; }

// Whether every edge has a face on either side of it, so there is an inside.
// Points in one place count as one.
bool isClosed(const PolyMesh &mesh) {
    QHash<QVector3D, int> places;
    std::vector<int> number(size_t(mesh.vertices.size()));
    for (qsizetype i = 0; i < mesh.vertices.size(); ++i) {
        const QVector3D &p = mesh.vertices[i];
        number[size_t(i)] = *places.tryEmplace(p + QVector3D(0, 0, 0), int(places.size())).iterator;
    }
    QHash<std::pair<int, int>, int> open;
    for (const Face &face : mesh.faces)
        for (qsizetype i = 0; i < face.size(); ++i) {
            const int a = number[size_t(face[i])], b = number[size_t(face[(i + 1) % face.size()])];
            if (a == b)
                continue;
            if (const auto other = open.find({b, a}); other != open.end()) {
                if (--*other == 0)
                    open.erase(other);
            } else {
                ++open[{a, b}];
            }
        }
    return open.isEmpty() && !mesh.faces.isEmpty();
}

std::vector<QVector3D> stretched(const PolyMesh &mesh, const QVector3D &by) {
    std::vector<QVector3D> points(size_t(mesh.vertices.size()));
    for (size_t i = 0; i < points.size(); ++i)
        points[i] = times(mesh.vertices.at(qsizetype(i)), by);
    return points;
}

// Every face's normal with its area for a length, turned the way it faces when
// the object is mirrored by its scale.
std::vector<QVector3D> faceWays(const PolyMesh &mesh, const std::vector<QVector3D> &points, float turn) {
    std::vector<QVector3D> ways(size_t(mesh.faces.size()));
    const FaceList &faces = mesh.faces;
    inRuns(faces.size(), 20000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype f = begin; f < end; ++f) {
            const Face face = faces.at(f);
            QVector3D sum;
            const QVector3D &first = points[size_t(face[0])];
            for (qsizetype i = 1; i + 1 < face.size(); ++i)
                sum += QVector3D::crossProduct(points[size_t(face[i])] - first, points[size_t(face[i + 1])] - first);
            ways[size_t(f)] = sum * 0.5f * turn;
        }
    });
    return ways;
}

// The two sides of a face that ways across it are said by.
std::pair<QVector3D, QVector3D> sidesOf(const Face &face, const std::vector<QVector3D> &points) {
    const QVector3D &first = points[size_t(face[0])];
    return {points[size_t(face[1])] - first, points[size_t(face[face.size() - 1])] - first};
}

float turnOf(const QVector3D &scale) { return scale.x() * scale.y() * scale.z() < 0 ? -1.0f : 1.0f; }

// An attribute's value at a corner of a face; 1 where there is none of it.
struct Painted {
    const Attribute *one = nullptr;
    QHash<std::pair<int, int>, int> edges;
    std::vector<int> firsts; // The number of each face's first corner.

    Painted(const PolyMesh &mesh, const QString &name) {
        one = name.isEmpty() ? nullptr : attributeNamed(mesh, name);
        if (!one || one->on != AttributeOn::Corner)
            return;
        firsts.reserve(size_t(mesh.faces.size()));
        int at = 0;
        for (const Face &face : mesh.faces) {
            firsts.push_back(at);
            at += int(face.size());
        }
    }
    float number(int face, int corner, int vertex, int part = 0) const {
        const qsizetype at = one->on == AttributeOn::Face ? face : one->on == AttributeOn::Corner ? firsts[size_t(face)] + corner : vertex;
        return one->values.value(at * one->width() + part);
    }
};

bool saysHowMuch(const Attribute *one) {
    return one && one->on != AttributeOn::Edge && (one->type == AttributeType::Number || one->type == AttributeType::Flag || one->type == AttributeType::Whole);
}

struct Triangle {
    int face;
    int places[3]; // Which of the face's corners.
    int corners[3];
    float grows[3], longs[3];
    double much = 0;   // Its area, by how thickly it grows there.
    quint64 order = 0; // Along Morton's curve through space.
};

// The number's lowest 21 bits, two free ones after each.
quint64 spaced(quint64 x) {
    x = (x | x << 32) & 0x1f00000000ffffull;
    x = (x | x << 16) & 0x1f0000ff0000ffull;
    x = (x | x << 8) & 0x100f00f00f00f00full;
    x = (x | x << 4) & 0x10c30c30c30c30c3ull;
    return (x | x << 2) & 0x1249249249249249ull;
}

QString attributeTrouble(const PolyMesh &mesh, const QString &name, const char *field, bool way) {
    const Attribute *one = attributeNamed(mesh, name);
    if (!one)
        return QStringLiteral("its %1 names an attribute \"%2\" that the surface doesn't have").arg(QLatin1String(field), name);
    if (way ? one->type != AttributeType::Vector3 || one->on == AttributeOn::Edge : !saysHowMuch(one))
        return way ? QStringLiteral("its %1 names \"%2\", which isn't a Vector3 attribute on points, corners or faces").arg(QLatin1String(field), name)
                   : QStringLiteral("its %1 names \"%2\", which isn't a Number attribute on points, corners or faces").arg(QLatin1String(field), name);
    return {};
}

void groupTufts(Roots *made, const std::vector<QVector3D> &places) {
    const int count = int(made->roots.size());
    const int leaders = std::max(1, count / std::max(made->hair.clumpSize, 2));
    made->leaders = leaders;
    // The leaders in a grid of cells about as wide as they are apart. Any
    // that is nearest lies in the first ring of cells that has one, or the
    // next.
    QVector3D low = places[0], high = places[0];
    for (const QVector3D &p : places)
        for (int a = 0; a < 3; ++a)
            low[a] = std::min(low[a], p[a]), high[a] = std::max(high[a], p[a]);
    const QVector3D size = high - low;
    const float widest = std::max({size.x(), size.y(), size.z(), 1e-9f});
    const float cell = std::max(widest / std::max(1.0f, std::sqrt(float(leaders))), widest / 256);
    const auto at = [&](const QVector3D &p, int a) { return int((p[a] - low[a]) / cell); };
    const auto key = [](int x, int y, int z) { return quint64(x + 2) | quint64(y + 2) << 20 | quint64(z + 2) << 40; };
    QHash<quint64, QVector<int>> cells;
    for (int i = 0; i < leaders; ++i)
        cells[key(at(places[size_t(i)], 0), at(places[size_t(i)], 1), at(places[size_t(i)], 2))] << i;
    const QHash<quint64, QVector<int>> &fixed = cells;
    const int most = int(widest / cell) + 2;
    inRuns(count, 2000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const QVector3D &p = places[size_t(i)];
            const int x = at(p, 0), y = at(p, 1), z = at(p, 2);
            float best = std::numeric_limits<float>::max();
            int leader = 0;
            for (int ring = 0; ring <= most; ++ring) {
                if (best < std::numeric_limits<float>::max() && float(ring - 1) * cell > std::sqrt(best))
                    break;
                for (int dx = -ring; dx <= ring; ++dx)
                    for (int dy = -ring; dy <= ring; ++dy)
                        for (int dz = -ring; dz <= ring; ++dz) {
                            if (std::max({std::abs(dx), std::abs(dy), std::abs(dz)}) != ring || x + dx < 0 || y + dy < 0 || z + dz < 0)
                                continue;
                            const auto found = fixed.constFind(key(x + dx, y + dy, z + dz));
                            if (found == fixed.constEnd())
                                continue;
                            for (const int one : *found) {
                                const QVector3D way = places[size_t(one)] - p;
                                const float far = QVector3D::dotProduct(way, way);
                                if (far < best || (far == best && one < leader))
                                    best = far, leader = one;
                            }
                        }
            }
            made->roots[size_t(i)].leader = leader;
        }
    });
}

std::shared_ptr<const Roots> rootsOf(const SceneObject &object, const Hair &hair) {
    auto made = std::make_shared<Roots>();
    made->hair = hair;
    made->base = object.mesh, made->modifiers = object.modifiers, made->pieces = object.pieces;
    made->scale = object.scale, made->stretch = restScale(object);
    for (const MaterialPart &part : object.parts)
        made->partNames << part.name;
    made->shading = object.material.shading;
    made->rest = unbentMesh(object);
    const PolyMesh &mesh = made->rest;
    if (mesh.isEmpty()) {
        made->trouble = QStringLiteral("there is no surface for it to grow on");
        return made;
    }
    if (!hair.where.isEmpty())
        made->trouble = attributeTrouble(mesh, hair.where, "where", false);
    if (made->trouble.isEmpty() && !hair.lengthBy.isEmpty())
        made->trouble = attributeTrouble(mesh, hair.lengthBy, "lengthBy", false);
    if (made->trouble.isEmpty() && !hair.combBy.isEmpty())
        made->trouble = attributeTrouble(mesh, hair.combBy, "comb", true);
    QVector<int> ofFaces;
    int part = -1;
    if (made->trouble.isEmpty() && !hair.part.isEmpty()) {
        const QVector<MaterialPart> parts = shownParts(object);
        part = partNamed(parts, hair.part) + 1;
        if (part < 1)
            made->trouble = QStringLiteral("its part names a material \"%1\" that the object doesn't have").arg(hair.part);
        ofFaces = partOfFaces(mesh, parts.size());
    }
    if (!made->trouble.isEmpty())
        return made;

    const std::vector<QVector3D> points = stretched(mesh, made->stretch);
    const std::vector<QVector3D> ways = faceWays(mesh, points, turnOf(made->stretch));
    QVector3D low = points[0], high = points[0];
    for (const QVector3D &p : points)
        for (int a = 0; a < 3; ++a)
            low[a] = std::min(low[a], p[a]), high[a] = std::max(high[a], p[a]);
    const QVector3D box = high - low;
    made->size = std::max({box.x(), box.y(), box.z()});

    // The triangles it may grow on, and how much of the hair each has.
    const Painted where(mesh, hair.where), longs(mesh, hair.lengthBy), combs(mesh, hair.combBy);
    std::vector<Triangle> triangles;
    std::vector<double> until;
    double whole = 0;
    for (int f = 0; f < int(mesh.faces.size()); ++f) {
        if (part > 0 && ofFaces.value(f) != part)
            continue;
        const Face face = mesh.faces.at(f);
        QVector<std::array<int, 3>> cuts;
        if (face.size() == 3)
            cuts = {{face[0], face[1], face[2]}};
        else
            cuts = faceTriangles(mesh, f);
        for (const std::array<int, 3> &cut : std::as_const(cuts)) {
            Triangle one;
            one.face = f;
            float grows = 0;
            for (int c = 0; c < 3; ++c) {
                one.corners[c] = cut[size_t(c)];
                one.places[c] = int(face.indexOf(cut[size_t(c)]));
                one.grows[c] = where.one ? std::clamp(where.number(f, one.places[c], cut[size_t(c)]), 0.0f, 1.0f) : 1;
                one.longs[c] = longs.one ? std::clamp(longs.number(f, one.places[c], cut[size_t(c)]), 0.0f, 1.0f) : 1;
                if (!std::isfinite(one.grows[c]))
                    one.grows[c] = 0;
                if (!std::isfinite(one.longs[c]))
                    one.longs[c] = 0;
                grows += one.grows[c] / 3;
            }
            const QVector3D &a = points[size_t(cut[0])], &b = points[size_t(cut[1])], &c = points[size_t(cut[2])];
            const double area = 0.5 * double(QVector3D::crossProduct(b - a, c - a).length());
            if (!(area > 0) || !std::isfinite(area) || !(grows > 0))
                continue;
            one.much = area * double(grows);
            const QVector3D middle = (a + b + c) / 3;
            for (int axis = 0; axis < 3; ++axis)
                one.order |= spaced(quint64(std::clamp((middle[axis] - low[axis]) / made->size, 0.0f, 1.0f) * 2097151.0f)) << axis;
            triangles.push_back(one);
        }
    }
    if (triangles.empty()) {
        made->trouble = !hair.where.isEmpty() ? QStringLiteral("its attribute \"%1\" is 0 everywhere, so nothing grows").arg(hair.where)
            : !hair.part.isEmpty() ? QStringLiteral("no face wears the material \"%1\", so nothing grows").arg(hair.part)
                                   : QStringLiteral("the surface has no area for it to grow on");
        return made;
    }
    // Those near each other one after the other, so that an even walk through
    // them is even on the surface whatever order the mesh has them in.
    std::stable_sort(triangles.begin(), triangles.end(), [](const Triangle &a, const Triangle &b) { return a.order < b.order; });
    for (const Triangle &one : triangles)
        until.push_back(whole += one.much);
    double asked = hair.density > 0 ? std::round(double(hair.density) * whole) : double(hair.strands);
    made->wanting = asked > maxStrands;
    const int count = int(std::clamp(asked, 1.0, double(maxStrands)));

    made->length = hair.length > 0 ? hair.length : made->size * 0.08f;
    // As thick as covers what is under it at this many: about a fifth of the
    // way from one strand to the next. Long hair on a small scalp fans out over
    // far more than that, so its length counts too. But no thicker than a blade
    // is long.
    const float apart = (float(std::sqrt(whole)) + made->length) / std::sqrt(float(count));
    made->thickness = hair.thickness > 0 ? hair.thickness : std::min(apart * 0.22f, made->length * 0.05f);
    made->tip = hair.tipThickness >= 0 ? hair.tipThickness : made->thickness * 0.4f;
    made->combed = !hair.comb.isNull() || !hair.combBy.isEmpty();
    const bool bends = made->combed || hair.droop > 0 || hair.clump > 0 || !hair.wind.isNull();
    made->each = bends ? 7 : 4;
    if (hair.curl > 0 || hair.wave > 0)
        made->each = std::clamp(int(std::ceil(hair.turns * 7)) + 1, 8, 64);
    // Short hair stands clear of the body by itself.
    made->guarded = (hair.droop > 0 || !hair.wind.isNull()) && made->length > made->size * 0.04f && (made->closed = isClosed(mesh));

    // Evenly spread however many are asked for: steps of the golden ratio, which
    // never cluster, pick the triangle by its share of the area, and those on
    // one triangle follow its own such sequence in two dimensions (Roberts
    // 2018, "The Unreasonable Effectiveness of Quasirandom Sequences"). One
    // sequence in three would be even in the whole but not within a triangle.
    constexpr double golden = 0.6180339887498949, g = 1.324717957244746;
    const double start = double(chance(quint64(hair.seed), 0, 101));
    made->roots.resize(size_t(count));
    std::vector<int> grownOn(static_cast<size_t>(count)), before(static_cast<size_t>(count));
    std::vector<QVector3D> places(static_cast<size_t>(count));
    const auto part1 = [](double x) { return x - std::floor(x); };
    inRuns(count, 2000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const double u = part1(start + double(i + 1) * golden) * whole;
            grownOn[size_t(i)] = int(std::min(size_t(std::upper_bound(until.begin(), until.end(), u) - until.begin()), triangles.size() - 1));
        }
    });
    std::vector<int> soFar(triangles.size(), 0);
    for (size_t i = 0; i < size_t(count); ++i)
        before[i] = soFar[size_t(grownOn[i])]++;
    inRuns(count, 2000, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i) {
            const int t = grownOn[size_t(i)];
            const Triangle &one = triangles[t];
            double p = part1(double(chance(quint64(hair.seed), quint64(t), 102)) + double(before[size_t(i)]) / g),
                   q = part1(double(chance(quint64(hair.seed), quint64(t), 103)) + double(before[size_t(i)]) / (g * g));
            const float most = std::max({one.grows[0], one.grows[1], one.grows[2]});
            float v = 0, w = 0;
            for (quint64 again = 0; again < 12; ++again) {
                const double r = std::sqrt(p);
                v = float(r * (1 - q)), w = float(r * q);
                const float here = one.grows[0] * (1 - v - w) + one.grows[1] * v + one.grows[2] * w;
                if (chance(quint64(hair.seed), quint64(i), 200 + again) * most <= here)
                    break;
                p = double(chance(quint64(hair.seed), quint64(i), 220 + again)), q = double(chance(quint64(hair.seed), quint64(i), 240 + again));
            }
            Root &root = made->roots[size_t(i)];
            std::copy(one.corners, one.corners + 3, root.corners);
            root.v = v, root.w = w;
            root.length = one.longs[0] * (1 - v - w) + one.longs[1] * v + one.longs[2] * w;
            const QVector3D &a = points[size_t(one.corners[0])];
            places[size_t(i)] = a + (points[size_t(one.corners[1])] - a) * v + (points[size_t(one.corners[2])] - a) * w;
        }
    });

    // The faces round each vertex, for the normals of the corners in use.
    std::vector<int> firstAt(size_t(mesh.vertices.size()) + 1, 0), around;
    for (const Face &face : mesh.faces)
        for (const int vertex : face)
            ++firstAt[size_t(vertex) + 1];
    for (size_t i = 1; i < firstAt.size(); ++i)
        firstAt[i] += firstAt[i - 1];
    around.resize(size_t(firstAt.back()));
    std::vector<int> filled(firstAt.begin(), firstAt.end() - 1);
    for (int f = 0; f < int(mesh.faces.size()); ++f)
        for (const int vertex : mesh.faces.at(f))
            around[size_t(filled[size_t(vertex)]++)] = f;
    const Shading shading = drawnShading(object);
    const float limit = shading == Shading::Smooth ? -2 : std::cos(smoothAngle * Pi / 180);
    const std::vector<int> cornersFrom = cornerStarts(mesh), fans = shading == Shading::Flat ? std::vector<int>() : cornerFans(mesh, cornersFrom);
    const auto fanOf = [&](int face, int vertex) {
        return fans.empty() ? vertex : fans[size_t(cornersFrom[size_t(face)]) + size_t(mesh.faces.at(face).indexOf(vertex))];
    };
    QHash<std::pair<int, int>, int> slots_;
    std::vector<std::array<int, 3>> slotKeys; // A face, which of its corners, and the vertex there.
    for (size_t i = 0; i < made->roots.size(); ++i) {
        const Triangle &one = triangles[size_t(grownOn[i])];
        for (int c = 0; c < 3; ++c) {
            const std::pair<int, int> key(one.face, one.corners[c]);
            if (const auto had = slots_.constFind(key); had != slots_.constEnd()) {
                made->roots[i].ways[c] = *had;
                continue;
            }
            const int slot = int(made->starts.size()) - 1;
            const QVector3D own = normalOr(ways[size_t(one.face)], {});
            made->sharing.push_back(one.face);
            if (shading != Shading::Flat)
                for (int k = firstAt[size_t(key.second)]; k < firstAt[size_t(key.second) + 1]; ++k)
                    if (const int f = around[size_t(k)]; f != one.face && QVector3D::dotProduct(own, normalOr(ways[size_t(f)], {})) > limit
                        && fanOf(f, key.second) == fanOf(one.face, key.second))
                        made->sharing.push_back(f);
            made->starts.push_back(int(made->sharing.size()));
            slots_.insert(key, slot);
            slotKeys.push_back({one.face, one.places[c], one.corners[c]});
            made->roots[i].ways[c] = slot;
        }
    }

    if (made->combed) {
        made->combs.resize(made->sharing.size());
        inRuns(qsizetype(slotKeys.size()), 4000, [&](qsizetype begin, qsizetype end, int) {
            for (size_t slot = size_t(begin); slot < size_t(end); ++slot) {
                QVector3D way = hair.comb;
                if (combs.one)
                    for (int a = 0; a < 3; ++a)
                        way[a] = combs.number(slotKeys[slot][0], slotKeys[slot][1], slotKeys[slot][2], a);
                // In the object's own axes, which its scale stretches.
                way = normalOr(times(way, made->stretch), {});
                for (int k = made->starts[slot]; k < made->starts[slot + 1]; ++k) {
                    std::array<float, 2> &as = made->combs[size_t(k)] = {0, 0};
                    const auto [e1, e2] = sidesOf(mesh.faces.at(made->sharing[size_t(k)]), points);
                    const double aa = double(QVector3D::dotProduct(e1, e1)), ab = double(QVector3D::dotProduct(e1, e2)), bb = double(QVector3D::dotProduct(e2, e2));
                    const double det = aa * bb - ab * ab, x = double(QVector3D::dotProduct(way, e1)), y = double(QVector3D::dotProduct(way, e2));
                    // By the face's area, so that a sliver says little.
                    const double much = std::sqrt(std::max(det, 0.0)) / (double(made->size) * double(made->size));
                    if (det > 1e-12 * aa * bb && std::isfinite(x) && std::isfinite(y))
                        as = {float((x * bb - y * ab) / det * much), float((y * aa - x * ab) / det * much)};
                }
            }
        });
    }
    if (hair.clump > 0)
        groupTufts(made.get(), places);
    return made;
}

// How far each place round a body is from its surface, below 0 within it, in
// cells that stay where they are as the body moves, so nothing they decide
// jumps from frame to frame.
class Guard {
public:
    Guard(const PolyMesh &mesh, const std::vector<QVector3D> &points, float size, bool inward) {
        constexpr int most = 48;
        m_cell = std::max(size / 26, 1e-6f);
        QVector3D low = points[0], high = points[0];
        for (const QVector3D &p : points)
            for (int a = 0; a < 3; ++a)
                low[a] = std::min(low[a], p[a]), high[a] = std::max(high[a], p[a]);
        // A body that a bone stretches a long way gets wider cells, not more.
        const QVector3D box = high - low;
        while (std::max({box.x(), box.y(), box.z()}) / m_cell > most)
            m_cell *= 2;
        for (int a = 0; a < 3; ++a) {
            m_from[a] = int(std::floor(low[a] / m_cell)) - 2;
            m_count[a] = int(std::ceil(high[a] / m_cell)) + 3 - m_from[a];
        }
        QVector<QVector3D> vertices(points.begin(), points.end());
        QVector<int> corners;
        for (int f = 0; f < int(mesh.faces.size()); ++f) {
            const Face face = mesh.faces.at(f);
            if (face.size() == 3)
                corners << face[0] << face[1] << face[2];
            else
                for (const std::array<int, 3> &cut : faceTriangles(mesh, f))
                    corners << cut[0] << cut[1] << cut[2];
        }
        const TriangleTree tree(vertices, TriangleTree::sorted(vertices, corners), true, inward);
        m_far = 3 * m_cell;
        m_values.resize(size_t(m_count[0]) * size_t(m_count[1]) * size_t(m_count[2]));
        const int across = m_count[0] * m_count[1];
        inRuns(m_count[2], 2, [&](qsizetype begin, qsizetype end, int) {
            for (int z = int(begin); z < int(end); ++z)
                for (int i = 0; i < across; ++i) {
                    const QVector3D p = place(i % m_count[0], i / m_count[0], z);
                    const float far = tree.distance(p, m_far);
                    m_values[size_t(z) * size_t(across) + size_t(i)] = std::min(far, m_far) * (tree.holds(p) ? -1.0f : 1.0f);
                }
        });
    }

    float cell() const { return m_cell; }
    // How far from the body it still knows how far.
    float reach() const { return m_far; }

    // How far out the place is, and the way that leads out.
    float at(const QVector3D &p, QVector3D *out) const {
        float share[3];
        int from[3];
        for (int a = 0; a < 3; ++a) {
            const float x = p[a] / m_cell - float(m_from[a]);
            if (!(x >= 0) || !(x < float(m_count[a] - 1)))
                return m_far;
            from[a] = int(x), share[a] = x - float(from[a]);
        }
        const auto value = [&](int x, int y, int z) {
            return m_values[size_t(from[2] + z) * size_t(m_count[0]) * size_t(m_count[1]) + size_t(from[1] + y) * size_t(m_count[0]) + size_t(from[0] + x)];
        };
        const auto mix = [](float a, float b, float t) { return a + (b - a) * t; };
        const float x = share[0], y = share[1], z = share[2];
        const float c00 = mix(value(0, 0, 0), value(1, 0, 0), x), c10 = mix(value(0, 1, 0), value(1, 1, 0), x);
        const float c01 = mix(value(0, 0, 1), value(1, 0, 1), x), c11 = mix(value(0, 1, 1), value(1, 1, 1), x);
        const float d00 = mix(value(1, 0, 0) - value(0, 0, 0), value(1, 1, 0) - value(0, 1, 0), y);
        const float d01 = mix(value(1, 0, 1) - value(0, 0, 1), value(1, 1, 1) - value(0, 1, 1), y);
        *out = QVector3D(mix(d00, d01, z), mix(c10 - c00, c11 - c01, z), mix(c01, c11, y) - mix(c00, c10, y));
        return mix(mix(c00, c10, y), mix(c01, c11, y), z);
    }

private:
    QVector3D place(int x, int y, int z) const {
        return QVector3D(float(x + m_from[0]), float(y + m_from[1]), float(z + m_from[2])) * m_cell;
    }

    float m_cell = 1, m_far = 1;
    int m_from[3], m_count[3];
    std::vector<float> m_values;
};

// The wind a hair stands in at a moment.
struct Blowing {
    QMatrix4x4 place;              // Where the hair is in the scene.
    QVector3D ahead, across, up;   // The wind's own axes, in the hair's space.
    QVector3D way, aside;          // The first two in the scene.
    float speed = 0, gust = 0;
    double time = 0;

    bool operator==(const Blowing &other) const {
        return speed == other.speed && gust == other.gust && time == other.time && ahead == other.ahead && across == other.across && up == other.up
            && way == other.way && aside == other.aside && place == other.place;
    }

    // What the air at a root pushes its strand with, 1 being as much as holds it
    // up. The gusts are those cloth has (see Draping::blow() in cloth.cpp): they
    // go with the wind, in sizes that never come together again, so strands near
    // each other move alike and a field of grass in waves. A strand is slower to
    // follow the quick ones. late is how far it lags by itself.
    QVector3D at(const QVector3D &root, float late) const {
        const double hard = double(speed) / 4;
        if (!(gust > 0))
            return ahead * float(hard);
        const QVector3D stands = place.map(root);
        const double along = double(QVector3D::dotProduct(stands, way)) - double(speed) * time, side = double(QVector3D::dotProduct(stands, aside)), high = double(stands.y());
        const auto wave = [&](double often, double rest) {
            const double quick = often * double(speed) / 12;
            return std::sin(often * along + rest - double(late)) / std::sqrt(1 + quick * quick);
        };
        const double swell = 0.5 * wave(0.9, 0.7 * side) + 0.3 * wave(2.3, 1.3 - 1.7 * high) + 0.2 * wave(5.1, 3.1 * side + 2.9 * high);
        const double turn = 0.6 * wave(1.3, 0.8 * high + 0.5) + 0.4 * wave(3.7, 4.0 - 2.1 * side);
        const double much = double(gust);
        return ahead * float(hard * (1 + much * swell)) + (across * float(turn) + up * float(0.4 * swell)) * float(0.5 * much * hard);
    }
};

// The skin as it is bent now, and what grows on it.
struct Growing {
    const Roots &roots;
    const std::vector<QVector3D> &points, &normals, &combs;
    QVector3D down;
    const Guard *guard;
    const Blowing *air;

    struct Path {
        QVector3D points[64];
        QVector3D across, normal;
        float length = 0;
    };

    // How far this strand keeps from the body, so that they don't all lie in one
    // place on it.
    float clearance(float length, quint64 strand) const {
        return guard ? std::min(0.12f * length, 1.2f * guard->cell()) * (0.15f + 0.85f * chance(quint64(roots.hair.seed), strand, 4)) : 0;
    }

    // A step on from a point, turned aside where it would lead into the body.
    QVector3D clearOfBody(const QVector3D &from, const QVector3D &way, float step, float needs, const QVector3D &normal) const {
        QVector3D p = from + way * step;
        for (int again = 0; needs > 0 && again < 3; ++again) {
            QVector3D out;
            const float far = guard->at(p, &out);
            if (far >= needs)
                break;
            p += normalOr(out, normal) * (needs - far);
            p = from + normalOr(p - from, way) * step;
        }
        return p;
    }

    // Has the wind bend the strand as it is in still air, piece by piece, each
    // as long as it was: more the further out, as it bends from the root.
    void blow(int i, Path *made) const {
        const Hair &hair = roots.hair;
        const quint64 seed = quint64(hair.seed), strand = quint64(i);
        // A tuft is pushed as one, and no two strands quite alike.
        const quint64 mate = quint64(hair.clump > 0 ? roots.roots[size_t(i)].leader : i);
        const QVector3D push = air->at(made->points[0], 0.8f * chance(seed, mate, 9)) * (1 - 0.3f * hair.random * chance(seed, strand, 10));
        const float flutter = 0.15f * air->gust * push.length();
        const float beat = float(std::fmod((5 + 4 * double(chance(seed, mate, 11))) * air->time, 2 * double(Pi))) + 2 * Pi * chance(seed, mate, 12);
        const float clear = clearance(made->length, strand);
        QVector3D before = made->points[0];
        for (int k = 1; k < roots.each; ++k) {
            const QVector3D piece = made->points[k] - before;
            before = made->points[k];
            const float step = piece.length(), out = float(k) / float(roots.each - 1);
            QVector3D now = normalOr(piece, made->normal);
            const float stood = QVector3D::dotProduct(now, made->normal);
            // What blows against it turns it aside and never over, so it can't leap.
            QVector3D blows = (push + air->across * (flutter * std::sin(beat - 2 * out))) * (out * (2 - out));
            // Near the body the air goes round it, not in: pressed straight against
            // it a strand would slip to one side at one frame and the other at the next.
            if (guard) {
                QVector3D away;
                if (const float far = std::max(guard->at(made->points[k - 1], &away), 0.0f); far < guard->reach()) {
                    away = normalOr(away, made->normal);
                    blows -= away * (std::min(0.0f, QVector3D::dotProduct(blows, away)) * (1 - far / guard->reach()));
                }
            }
            now = normalOr(now + blows - now * std::min(0.0f, QVector3D::dotProduct(now, blows)), now);
            // And it isn't pressed into the skin it stands on.
            if (const float least = std::min(stood, 0.06f), stands = QVector3D::dotProduct(now, made->normal); stands < least)
                now = normalOr(now + made->normal * (least - stands), now);
            made->points[k] = clearOfBody(made->points[k - 1], now, step, clear * std::min(1.0f, float(k) / 2), made->normal);
        }
    }

    // The strand before it curls or gathers with others.
    void path(int i, Path *made) const {
        const Hair &hair = roots.hair;
        const Root &root = roots.roots[size_t(i)];
        const quint64 seed = quint64(hair.seed), strand = quint64(i);
        const QVector3D &a = points[size_t(root.corners[0])];
        const QVector3D e1 = points[size_t(root.corners[1])] - a, e2 = points[size_t(root.corners[2])] - a;
        const float u = 1 - root.v - root.w;
        const QVector3D &n0 = normals[size_t(root.ways[0])], &n1 = normals[size_t(root.ways[1])], &n2 = normals[size_t(root.ways[2])];
        const QVector3D normal = normalOr(n0 * u + n1 * root.v + n2 * root.w, n0);
        QVector3D along;
        if (roots.combed)
            along = combs[size_t(root.ways[0])] * u + combs[size_t(root.ways[1])] * root.v + combs[size_t(root.ways[2])] * root.w;
        along -= normal * QVector3D::dotProduct(along, normal);
        // Straight against the comb, as at a crown, any way will do.
        const float size = along.length();
        const bool lies = roots.combed && size > 1e-4f;
        // A way across the skin that turns with it, for what isn't combed.
        QVector3D side = e1 - normal * QVector3D::dotProduct(e1, normal);
        side = normalOr(side, anyAcross(normal));
        const QVector3D other = QVector3D::crossProduct(normal, side);
        const float turn = 2 * Pi * chance(seed, strand, 1);
        const QVector3D loose = side * std::cos(turn) + other * std::sin(turn);
        along = lies ? along / size : loose;

        const float lift = (hair.lift >= 0 ? hair.lift : roots.combed ? 35.0f : 90.0f) * Pi / 180;
        const float swing = hair.random * 0.6f * std::sqrt(chance(seed, strand, 2));
        const float length = roots.length * root.length * (1 - 0.6f * hair.random * chance(seed, strand, 3));
        const int each = roots.each;
        const float step = length / float(each - 1);
        const float clear = clearance(length, strand);
        made->length = length;
        made->normal = normal;
        made->points[0] = a + e1 * root.v + e2 * root.w;
        QVector3D way = normal;
        for (int k = 1; k < each; ++k) {
            const float t = (float(k) - 0.5f) / float(each - 1);
            // Combed hair leaves the skin steeper than it lies further out.
            const float angle = lies ? std::min(lift * (1.35f - 0.7f * t), Pi / 2) : lift;
            QVector3D now = normal * std::sin(angle) + along * std::cos(angle) + loose * swing;
            now = normalOr(now, normal);
            if (hair.droop > 0) {
                const float falls = hair.droop * (1 - (1 - t) * (1 - t));
                now = normalOr(now * (1 - falls) + down * falls + along * (0.35f * falls * (1 - falls)), down);
            }
            made->points[k] = clearOfBody(made->points[k - 1], now, step, hair.droop > 0 ? clear * std::min(1.0f, float(k) / 2) : 0, normal);
            way = now;
        }
        made->across = normalOr(QVector3D::crossProduct(normal, along), anyAcross(normal));
    }

    void grow(int i, const Path *leader, float *out, QVector3D *normal) const {
        const Hair &hair = roots.hair;
        const quint64 seed = quint64(hair.seed), strand = quint64(i);
        const int each = roots.each;
        Path own;
        path(i, &own);
        *normal = own.normal;
        const int mate = leader ? roots.roots[size_t(i)].leader : i;
        if (leader && mate != i && own.length > 0) {
            // Drawn in towards the middle of its tuft, more the further out,
            // and as far along as it is long itself.
            const float reach = std::min(1.0f, own.length / std::max(leader->length, 1e-9f));
            for (int k = 1; k < each; ++k) {
                const float t = float(k) / float(each - 1), at = t * reach * float(each - 1);
                const int from = std::min(int(at), each - 2);
                const QVector3D to = leader->points[from] + (leader->points[from + 1] - leader->points[from]) * (at - float(from));
                own.points[k] += (to - own.points[k]) * (hair.clump * 0.95f * std::pow(t, 0.7f));
            }
        }
        if (hair.curl > 0 || hair.wave > 0) {
            // A tuft curls as one, and what grows by itself each for itself.
            const float phase = chance(seed, quint64(mate), 5) + (1 - hair.clump) * (chance(seed, strand, 6) - 0.5f) * (0.15f + 0.85f * hair.random);
            const float turns = hair.turns * (1 + 0.3f * hair.random * (chance(seed, quint64(mate), 7) - 0.5f));
            const float wide = own.length / std::max(turns, 0.25f);
            const float round = hair.curl * wide * 0.2f, flat = hair.wave * wide * 0.16f;
            QVector3D across = own.across;
            Path straight = own;
            for (int k = 0; k < each; ++k) {
                const QVector3D way = normalOr(straight.points[std::min(k + 1, each - 1)] - straight.points[std::max(k - 1, 0)], own.normal);
                across = normalOr(across - way * QVector3D::dotProduct(across, way), anyAcross(way));
                const QVector3D over = QVector3D::crossProduct(way, across);
                const float t = float(k) / float(each - 1), turn = 2 * Pi * (turns * t + phase);
                const float grown = smooth(std::min(1.0f, t * std::max(turns, 1.0f)));
                own.points[k] += (across * std::cos(turn) + over * std::sin(turn)) * (round * grown) + across * (std::sin(turn) * flat * grown);
            }
        }
        if (air)
            blow(i, &own);
        const float slim = 0.7f + 0.3f * std::min(1.0f, own.length / std::max(roots.length, 1e-9f));
        for (int k = 0; k < each; ++k) {
            const float t = float(k) / float(each - 1);
            *out++ = own.points[k].x(), *out++ = own.points[k].y(), *out++ = own.points[k].z();
            *out++ = 0.5f * slim * (roots.thickness + (roots.tip - roots.thickness) * t * t);
        }
    }
};

std::shared_ptr<const HairStrands> grown(const Roots &roots, const PolyMesh &mesh, const QVector3D &down, const Blowing *air) {
    auto made = std::make_shared<HairStrands>();
    made->count = int(roots.roots.size()), made->each = roots.each;
    made->length = roots.length, made->thickness = roots.thickness, made->seed = roots.hair.seed;
    const std::vector<QVector3D> points = stretched(mesh, roots.stretch);
    const std::vector<QVector3D> ways = faceWays(mesh, points, turnOf(roots.stretch));
    std::vector<QVector3D> normals(roots.starts.size() - 1), combs(roots.combed ? normals.size() : 0);
    inRuns(qsizetype(normals.size()), 20000, [&](qsizetype begin, qsizetype end, int) {
        for (size_t i = size_t(begin); i < size_t(end); ++i) {
            QVector3D sum;
            for (int k = roots.starts[i]; k < roots.starts[i + 1]; ++k)
                sum += ways[size_t(roots.sharing[size_t(k)])];
            normals[i] = normalOr(sum, {0, 1, 0});
            if (!roots.combed)
                continue;
            // A unit long where the comb lies flat on the skin, and shorter the
            // more it goes into it.
            QVector3D way;
            float much = 0;
            for (int k = roots.starts[i]; k < roots.starts[i + 1]; ++k) {
                const int f = roots.sharing[size_t(k)];
                const auto [e1, e2] = sidesOf(mesh.faces.at(f), points);
                way += e1 * roots.combs[size_t(k)][0] + e2 * roots.combs[size_t(k)][1];
                much += ways[size_t(f)].length();
            }
            combs[i] = much > 0 ? way * (roots.size * roots.size / much) : QVector3D();
        }
    });
    std::unique_ptr<Guard> guard;
    if (roots.guarded)
        guard = std::make_unique<Guard>(mesh, points, roots.size, turnOf(roots.stretch) < 0);
    const Growing growing{roots, points, normals, combs, down, guard.get(), air};
    std::vector<Growing::Path> leaders(size_t(roots.hair.clump > 0 ? roots.leaders : 0));
    inRuns(qsizetype(leaders.size()), 500, [&](qsizetype begin, qsizetype end, int) {
        for (qsizetype i = begin; i < end; ++i)
            growing.path(int(i), &leaders[size_t(i)]);
    });
    made->points.resize(size_t(made->count) * size_t(made->each) * 4);
    made->normals.resize(size_t(made->count));
    std::vector<std::pair<QVector3D, QVector3D>> boxes(size_t(mostRuns()), {QVector3D(1, 1, 1) * 3e38f, QVector3D(1, 1, 1) * -3e38f});
    inRuns(made->count, 500, [&](qsizetype begin, qsizetype end, int run) {
        auto &[low, high] = boxes[size_t(run)];
        for (qsizetype i = begin; i < end; ++i) {
            float *out = made->points.data() + size_t(i) * size_t(made->each) * 4;
            growing.grow(int(i), leaders.empty() ? nullptr : &leaders[size_t(roots.roots[size_t(i)].leader)], out, &made->normals[size_t(i)]);
            for (int k = 0; k < made->each; ++k)
                for (int a = 0; a < 3; ++a) {
                    low[a] = std::min(low[a], out[k * 4 + a] - out[k * 4 + 3]);
                    high[a] = std::max(high[a], out[k * 4 + a] + out[k * 4 + 3]);
                }
        }
    });
    made->low = boxes[0].first, made->high = boxes[0].second;
    for (const auto &[low, high] : boxes)
        for (int a = 0; a < 3; ++a)
            made->low[a] = std::min(made->low[a], low[a]), made->high[a] = std::max(made->high[a], high[a]);
    return made;
}

QVector3D downFor(const Hair &hair, const SceneObject &object) {
    if (!(hair.droop > 0))
        return {0, -1, 0};
    return QQuaternion::fromEulerAngles(object.rotation).inverted().rotatedVector({0, -1, 0});
}

Blowing airFor(const Hair &hair, const SceneObject &object) {
    Blowing air;
    air.speed = hair.wind.length();
    if (!(air.speed > 0))
        return air;
    const QQuaternion back = QQuaternion::fromEulerAngles(object.rotation).inverted();
    air.way = hair.wind / air.speed;
    air.aside = normalOr(QVector3D::crossProduct(air.way, {0, 1, 0}), {1, 0, 0});
    air.ahead = back.rotatedVector(air.way), air.across = back.rotatedVector(air.aside), air.up = back.rotatedVector({0, 1, 0});
    // Air that never changes pushes the same wherever it is and whenever.
    if (hair.gust > 0)
        air.gust = hair.gust, air.time = object.hairTime, air.place = hairPlace(object);
    return air;
}

// What was asked for lately. Objects are copied for every frame shown, so what
// is kept is kept here and found by what it was made of; comparing with a mesh
// that shares its data is instant.
struct Kept {
    std::shared_ptr<const Roots> roots;
    PolyMesh mesh;
    QVector3D down;
    Blowing air;
    std::shared_ptr<const HairStrands> strands;
    // The same once they are let go of here, for as long as something shows them.
    std::weak_ptr<const HairStrands> shown;

    qint64 bytes() const {
        return qint64(roots->roots.size() * sizeof(Root) + roots->sharing.size() * (sizeof(int) + sizeof(roots->combs[0])) + (strands ? strands->points.size() * sizeof(float) : 0));
    }
};
// Little more than what is shown, which is held by what shows it: an animal
// that moves has other strands at every frame, and those of the frames gone by
// would pile up.
constexpr qint64 mostKept = qint64(48) << 20;
QMutex keptMutex;
std::deque<Kept> &keptList() {
    static std::deque<Kept> list;
    return list;
}

bool rootedAlike(const Roots &roots, const SceneObject &object, const Hair &hair) {
    if (!roots.hair.sameShape(hair) || roots.stretch != restScale(object) || roots.shading != object.material.shading
        || roots.modifiers != object.modifiers || roots.base != object.mesh || roots.partNames.size() != object.parts.size())
        return false;
    for (qsizetype i = 0; i < object.parts.size(); ++i)
        if (roots.partNames[i] != object.parts[i].name)
            return false;
    if (roots.scale != object.scale
        && std::any_of(object.modifiers.cbegin(), object.modifiers.cend(), [](const Modifier &m) { return m.enabled && m.heedsScale(); }))
        return false;
    return std::equal(roots.pieces.cbegin(), roots.pieces.cend(), object.pieces.cbegin(), object.pieces.cend(),
                      [](const ModifierPiece &a, const ModifierPiece &b) { return a.sameShape(b); });
}

Kept keptFor(const SceneObject &object, const Hair &hair) {
    // Worked out before the lock is taken, as it may take a while.
    const PolyMesh mesh = evaluatedMesh(object);
    const QVector3D down = downFor(hair, object);
    const Blowing air = airFor(hair, object);
    const Blowing *const blows = air.speed > 0 ? &air : nullptr;
    std::shared_ptr<const Roots> roots;
    {
        const QMutexLocker lock(&keptMutex);
        std::deque<Kept> &list = keptList();
        for (auto it = list.begin(); it != list.end(); ++it) {
            if ((roots && it->roots != roots) || (!roots && !rootedAlike(*it->roots, object, hair)))
                continue;
            roots = it->roots;
            if (it->down == down && it->air == air && it->mesh == mesh) {
                Kept found = *it;
                if (!found.strands)
                    found.strands = found.shown.lock();
                list.erase(it);
                if (!found.strands && !roots->roots.empty())
                    break;
                list.push_front(found);
                return found;
            }
        }
    }
    if (!roots)
        roots = rootsOf(object, hair);
    Kept made{roots, mesh, down, air, nullptr, {}};
    // A bend never changes how the faces go, unless a boolean or a recipe is
    // moving with it. Then the roots are found on the mesh as it is.
    if (!roots->roots.empty()) {
        if (roots->rest.vertices.size() == mesh.vertices.size() && roots->rest.faces.size() == mesh.faces.size()) {
            made.strands = grown(*roots, mesh, down, blows);
        } else {
            SceneObject plain = object;
            plain.mesh = mesh;
            plain.modifiers.clear();
            plain.pieces.clear();
            plain.posed.clear();
            plain.mesh.shapes.clear();
            plain.evaluated = nullptr;
            const auto anew = rootsOf(plain, hair);
            if (!anew->roots.empty())
                made.strands = grown(*anew, mesh, down, blows);
        }
    }
    const QMutexLocker lock(&keptMutex);
    std::deque<Kept> &list = keptList();
    made.shown = made.strands;
    list.push_front(made);
    qint64 bytes = 0;
    for (size_t i = 0; i < list.size(); ++i) {
        bytes += list[i].bytes();
        if (i > 0 && bytes > mostKept)
            list[i].strands.reset();
    }
    // Also gone is the skin of what is no longer shown.
    for (size_t i = list.size(); i-- > 1;)
        if (i >= 256 || (!list[i].strands && !list[i].roots->roots.empty() && list[i].shown.expired()))
            list.erase(list.begin() + qptrdiff(i));
    return made;
}

bool colorFrom(const QJsonValue &value, QColor *color) {
    if (value.isString()) {
        const QColor read(value.toString());
        if (!read.isValid() || !value.toString().startsWith('#'))
            return false;
        *color = read;
        return true;
    }
    return false;
}
} // namespace

bool Hair::sameShape(const Hair &other) const {
    Hair alike = other;
    alike.name = name, alike.color = color, alike.tipColor = tipColor, alike.roughness = roughness;
    alike.shades = shades, alike.otherShare = otherShare, alike.otherColor = otherColor, alike.otherTip = otherTip;
    return *this == alike;
}

HairColors Hair::colors() const {
    HairColors all{color, tip(), otherColor, otherTip.isValid() ? otherTip : otherColor};
    if (otherColor.isValid())
        all.otherShare = otherShare;
    else
        all.otherRoot = all.root, all.otherTip = all.tip;
    // Those as light as the mean of all stay so, however much the rest differ.
    if (shades != 1)
        all.low = 1 - 0.28f * shades, all.range = 0.5f * shades;
    return all;
}

float HairStrands::shade(int i) const { return chance(quint64(seed), quint64(i), 8); }

std::shared_ptr<const HairStrands> hairStrands(const SceneObject &object, int which) {
    if (which < 0 || which >= object.hairs.size() || !object.hasMesh())
        return nullptr;
    return keptFor(object, object.hairs[which]).strands;
}

bool hairSways(const SceneObject &object) {
    return std::any_of(object.hairs.cbegin(), object.hairs.cend(), [](const Hair &hair) { return hair.sways(); });
}

bool hairSways(const QVector<SceneObject> &objects) {
    return std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) { return hairSways(object); });
}

bool setHairRate(QVector<SceneObject> *objects, int fps) {
    bool news = false;
    for (qsizetype row = 0; row < objects->size(); ++row)
        if (const SceneObject &object = std::as_const(*objects)[row]; object.hairRate != fps && hairSways(object))
            (*objects)[row].hairRate = fps, news = true;
    return news;
}

bool growsAlike(const SceneObject &a, const SceneObject &b, int which) {
    if (which >= a.hairs.size() || which >= b.hairs.size())
        return false;
    const Hair &hair = a.hairs[which];
    return hair.sameShape(b.hairs[which]) && restScale(a) == restScale(b) && a.material.shading == b.material.shading && downFor(hair, a) == downFor(hair, b)
        && airFor(hair, a) == airFor(hair, b);
}

QMatrix4x4 hairPlace(const SceneObject &object) {
    const QVector3D rest = restScale(object);
    const auto share = [](float now, float then) { return then == 0 ? 0 : now / then; };
    QMatrix4x4 place;
    place.translate(object.position);
    place.rotate(QQuaternion::fromEulerAngles(object.rotation));
    place.scale(share(object.scale.x(), rest.x()), share(object.scale.y(), rest.y()), share(object.scale.z(), rest.z()));
    return place;
}

QStringList hairTroubles(const SceneObject &object) {
    QStringList troubles;
    for (const Hair &hair : object.hairs) {
        const Kept kept = keptFor(object, hair);
        troubles << (kept.roots->wanting ? QStringLiteral("its density of %1 asks for more than the most there can be, %2 strands, so it is thinner")
                                               .arg(QString::number(hair.density), QString::number(maxStrands))
                                         : kept.roots->trouble);
    }
    return troubles;
}

QString hairWords(const SceneObject &object, int which) {
    const auto strands = hairStrands(object, which);
    if (!strands)
        return QStringLiteral("nothing grows");
    QStringList ways;
    const Hair &hair = object.hairs[which];
    if (!hair.comb.isNull() || !hair.combBy.isEmpty())
        ways << QStringLiteral("combed");
    if (hair.droop > 0)
        ways << QStringLiteral("hanging");
    if (hair.curl > 0)
        ways << QStringLiteral("curled");
    if (hair.wave > 0)
        ways << QStringLiteral("wavy");
    if (hair.clump > 0)
        ways << QStringLiteral("in tufts");
    if (!hair.wind.isNull())
        ways << QStringLiteral("in the wind");
    const QString on = !hair.part.isEmpty() ? QStringLiteral(" on \"%1\"").arg(hair.part) : !hair.where.isEmpty() ? QStringLiteral(" where \"%1\" is painted").arg(hair.where) : QString();
    return QStringLiteral("%1 strands %2 long%3%4").arg(QString::number(strands->count), QString::number(double(strands->length), 'g', 3),
                                                       ways.isEmpty() ? QString() : ", " + ways.join(", "), on);
}

QJsonObject hairToJson(const Hair &hair) {
    static const Hair usual;
    QJsonObject json;
    const auto number = [](float value) { return QJsonValue(QString::number(double(value), 'g', 7).toDouble()); };
    json["name"] = hair.name;
    // How many is always told, one way or the other.
    if (hair.density > 0)
        json["density"] = number(hair.density);
    else
        json["strands"] = hair.strands;
    for (const HairNumber &one : hairNumbers)
        if (one.field != &Hair::density && hair.*one.field != usual.*one.field)
            json[QLatin1String(one.name)] = number(hair.*one.field);
    for (const HairWhole &one : hairWholes)
        if (one.field != &Hair::strands && hair.*one.field != usual.*one.field)
            json[QLatin1String(one.name)] = hair.*one.field;
    for (const HairWord &one : hairWords_)
        if (!(hair.*one.field).isEmpty())
            json[QLatin1String(one.name)] = hair.*one.field;
    if (!hair.combBy.isEmpty())
        json["comb"] = hair.combBy;
    else if (!hair.comb.isNull())
        json["comb"] = QJsonArray{number(hair.comb.x()), number(hair.comb.y()), number(hair.comb.z())};
    if (!hair.wind.isNull())
        json["wind"] = QJsonArray{number(hair.wind.x()), number(hair.wind.y()), number(hair.wind.z())};
    json["color"] = hair.color.name();
    if (hair.tipColor.isValid())
        json["tipColor"] = hair.tipColor.name();
    if (hair.otherColor.isValid())
        json["otherColor"] = hair.otherColor.name();
    if (hair.otherTip.isValid())
        json["otherTip"] = hair.otherTip.name();
    return json;
}

bool hairFromJson(const QJsonObject &json, Hair *hair, QString *why) {
    const auto refuse = [&](const QString &text) {
        if (why)
            *why = text;
        return false;
    };
    static const Hair usual;
    for (auto it = json.begin(); it != json.end(); ++it) {
        const QString field = it.key();
        const QJsonValue value = it.value();
        // Nothing for a value puts it back as it starts.
        const bool none = value.isNull();
        if (field == "name") {
            const QString name = value.toString().trimmed();
            if (!value.isString() || name.isEmpty() || name.size() > 100)
                return refuse(QStringLiteral("name must be 1 to 100 characters"));
            hair->name = name;
            continue;
        }
        if (field == "comb") {
            hair->comb = {}, hair->combBy.clear();
            if (none)
                continue;
            if (value.isString() && !value.toString().isEmpty()) {
                hair->combBy = value.toString();
                continue;
            }
            const QJsonArray list = value.toArray();
            QVector3D way;
            for (int a = 0; a < 3 && list.size() == 3; ++a)
                way[a] = list[a].isDouble() ? float(list[a].toDouble()) : float(qQNaN());
            if (list.size() != 3 || !std::isfinite(way.length()) || way.isNull())
                return refuse(QStringLiteral("comb must be a direction as [x, y, z], not all 0, or the name of a Vector3 attribute"));
            hair->comb = way;
            continue;
        }
        if (field == "wind") {
            hair->wind = {};
            const QJsonArray list = value.toArray();
            for (int a = 0; a < 3 && list.size() == 3; ++a)
                hair->wind[a] = list[a].isDouble() ? float(list[a].toDouble()) : float(qQNaN());
            if (!none && (list.size() != 3 || !(hair->wind.length() <= maxHairWind)))
                return refuse(QStringLiteral("wind must be how fast the air goes each way as [x, y, z], at most %1 units a second").arg(double(maxHairWind)));
            continue;
        }
        if (field == "color" || field == "tipColor" || field == "otherColor" || field == "otherTip") {
            QColor &color = field == "color" ? hair->color : field == "tipColor" ? hair->tipColor : field == "otherColor" ? hair->otherColor : hair->otherTip;
            if (none)
                color = field == "color" ? usual.color : QColor();
            else if (!colorFrom(value, &color))
                return refuse(QStringLiteral("%1 must be a colour as \"#rrggbb\"").arg(field));
            continue;
        }
        const auto number = std::find_if(std::begin(hairNumbers), std::end(hairNumbers), [&](const HairNumber &one) { return field == QLatin1String(one.name); });
        if (number != std::end(hairNumbers)) {
            const double given = none ? double(usual.*(number->field)) : value.isDouble() ? value.toDouble() : qQNaN();
            if (!none && !(given >= double(number->low) && given <= double(number->high)))
                return refuse(QStringLiteral("%1 must be a number from %2 to %3").arg(field, QString::number(double(number->low)), QString::number(double(number->high))));
            hair->*(number->field) = float(given);
            continue;
        }
        const auto whole = std::find_if(std::begin(hairWholes), std::end(hairWholes), [&](const HairWhole &one) { return field == QLatin1String(one.name); });
        if (whole != std::end(hairWholes)) {
            const double given = none ? usual.*(whole->field) : value.isDouble() ? value.toDouble() : qQNaN();
            if (!(given >= whole->low && given <= whole->high) || given != std::floor(given))
                return refuse(QStringLiteral("%1 must be a whole number from %2 to %3").arg(field, QString::number(whole->low), QString::number(whole->high)));
            hair->*(whole->field) = int(given);
            // One says how many instead of the other.
            if (whole->field == &Hair::strands && !json.contains("density"))
                hair->density = 0;
            continue;
        }
        const auto word = std::find_if(std::begin(hairWords_), std::end(hairWords_), [&](const HairWord &one) { return field == QLatin1String(one.name); });
        if (word != std::end(hairWords_)) {
            if (!none && !value.isString())
                return refuse(QStringLiteral("%1 must be a name").arg(field));
            hair->*(word->field) = value.toString();
            continue;
        }
        return refuse(QStringLiteral("hair has no field \"%1\"").arg(field));
    }
    return true;
}
