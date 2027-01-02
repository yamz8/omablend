#include "describeparts.h"

#include <numeric>

#include <QHash>
#include <QQuaternion>
#include <array>
#include <cmath>
#include <map>
#include <unordered_set>

#include "backend.h"
#include "describe.h"
#include "meshes.h"
#include "modifiers.h"
#include "parallel.h"
#include "picking.h"

// The objects as the description measures them: their pieces, which of those
// are solid or their own hulls, and where all of it is in the scene. What is so
// of a mesh is worked out once for however many objects share it.

using namespace describing;

namespace {

// A direction with its sign put so that it and its opposite are one key,
// on a grid of about a twentieth of a degree.
quint64 directionKey(QVector3D d) {
    for (int i = 0; i < 3; ++i) {
        if (std::abs(d[i]) > 1e-6f) {
            if (d[i] < 0)
                d = -d;
            break;
        }
    }
    auto q = [](float c) { return quint64(std::lround(c * 1024) + 2048); };
    return q(d.x()) << 24 | q(d.y()) << 12 | q(d.z());
}

// The edge directions a part keeps for the separating-axis test's cross
// products: a box has 3, a cylinder of 32 sides 17; a ball has hundreds,
// and then its face normals alone are tested.
constexpr int maxEdgeDirections = 64;

int findRoot(QVector<int> &up, int v) {
    while (up[v] != v) {
        up[v] = up[up[v]];
        v = up[v];
    }
    return v;
}

size_t sizeOf(const Placed &placed) {
    size_t bytes = sizeof(Placed) + size_t(placed.vertices.size()) * sizeof(QVector3D);
    for (const Placed::Piece &piece : placed.pieces)
        bytes += sizeof(Placed::Piece) + size_t(piece.points.size() + piece.normals.size() + piece.edges.size()) * sizeof(QVector3D);
    return bytes;
}
size_t sizeOf(const Cast::Ways &ways) { return sizeof(ways) + size_t(ways.normals.size() + ways.edges.size()) * sizeof(QVector3D); }
size_t sizeOf(const TriangleTree::Order &order) {
    return sizeof(order) + size_t(order.corners.size()) * sizeof(int) + order.nodes.size() * sizeof(TriangleTree::Node);
}
size_t sizeOf(const PolyMesh &mesh) { return sizeof(mesh) + size_t(mesh.vertices.size()) * sizeof(QVector3D); }
size_t sizeOf(const TriangleTree &tree) {
    return sizeof(tree) + size_t(tree.count()) * 3 * sizeof(QVector3D) + tree.nodes().size() * sizeof(TriangleTree::Node);
}

// A closed piece that faces inwards is the wall of a hollow, a room's or a
// bottle's, which no face joins to the outside. It becomes part of the surface
// it is hollowed out of, so what is in the hollow isn't in the solid.
void joinHollows(Form &form, const QVector<Box> &boxes) {
    QVector<int> hollows, solids;
    for (int p = 0; p < int(form.pieces.size()); ++p) {
        const Piece &piece = form.pieces[p];
        if (!piece.closed)
            continue;
        const QVector3D middle = boxes[p].center();
        double volume = 0;
        for (int f : piece.faces) {
            const Face face = form.mesh.faces[f];
            for (int c = 1; c + 1 < face.size(); ++c)
                volume += QVector3D::dotProduct(form.mesh.vertices[face[0]] - middle,
                                                QVector3D::crossProduct(form.mesh.vertices[face[c]] - middle, form.mesh.vertices[face[c + 1]] - middle));
        }
        (volume < 0 ? hollows : solids) << p;
        form.pieces[p].inward = volume < 0;
        form.pieces[p].volume = volume / 6;
    }
    // One that faces inwards all over is inside out, and has no hollows for that.
    if (solids.isEmpty())
        return;
    for (int hollow : std::as_const(hollows)) {
        Piece &wall = form.pieces[hollow];
        int around = -1;
        for (int p : std::as_const(solids)) {
            bool holds = true;
            for (int i = 0; i < 3; ++i)
                holds = holds && boxes[p].min[i] <= boxes[hollow].min[i] && boxes[p].max[i] >= boxes[hollow].max[i];
            if (holds && (around < 0 || boxes[p].size().length() < boxes[around].size().length()))
                around = p;
        }
        if (around < 0)
            continue;
        Piece &solid = form.pieces[around];
        solid.faces << wall.faces;
        solid.triangles += wall.triangles;
        solid.volume += wall.volume;
        solid.plain = false;
        wall.wall = true;
        wall.closed = wall.plain = false;
    }
}

// Whether a closed piece that holds less than nothing is inside out. Two sheets
// back to back hold nothing, give or take a rounding, and a skin that passes
// through itself may hold less than nothing and still look outward all round; so
// its outermost places are asked as well, one each way along each axis.
bool looksInward(const PolyMesh &mesh, const Piece &piece, const Box &box) {
    double area = 0;
    double steepest[6] = {}; // How much the outermost face there looks outward, by the axis.
    for (int f : piece.faces) {
        const Face face = mesh.faces[f];
        QVector3D normal;
        for (int c = 1; c + 1 < face.size(); ++c)
            normal += QVector3D::crossProduct(mesh.vertices[face[c]] - mesh.vertices[face[0]], mesh.vertices[face[c + 1]] - mesh.vertices[face[0]]);
        const float length = normal.length();
        if (!(length > 0))
            continue;
        area += length / 2;
        for (int axis = 0; axis < 3; ++axis) {
            for (int end = 0; end < 2; ++end) {
                const float outermost = end ? box.max[axis] : box.min[axis];
                if (std::none_of(face.begin(), face.end(), [&](int v) { return mesh.vertices[v][axis] == outermost; }))
                    continue;
                const double outward = double(normal[axis] / length) * (end ? 1 : -1);
                if (std::abs(outward) > std::abs(steepest[2 * axis + end]))
                    steepest[2 * axis + end] = outward;
            }
        }
    }
    const auto inward = std::count_if(std::begin(steepest), std::end(steepest), [](double outward) { return outward < 0; });
    return inward > 3 && -piece.volume > 1e-5 * area * std::sqrt(area);
}

// The pieces of a mesh: vertices joined by sharing a face. Numbered in the
// order their first faces come, so the original of an array is piece 0 and its
// copies follow.
std::shared_ptr<const Form> formOfMesh(const PolyMesh &mesh) {
    auto form = std::make_shared<Form>();
    form->mesh.vertices = mesh.vertices;
    form->mesh.faces = mesh.faces;
    const int count = int(mesh.vertices.size());
    QVector<int> up(count);
    for (int v = 0; v < count; ++v)
        up[v] = v;
    QVector<bool> used(count, false);
    for (const Face face : mesh.faces) {
        for (int corner : face) {
            used[corner] = true;
            const int a = findRoot(up, face.first()), b = findRoot(up, corner);
            if (a != b)
                up[b] = a;
        }
    }
    QVector<int> pieceOfRoot(count, -1), pieceOf(count, -1);
    int pieces = 0;
    for (const Face face : mesh.faces)
        if (int &piece = pieceOfRoot[findRoot(up, face.first())]; piece < 0)
            piece = pieces++;
    form->pieces = std::vector<Piece>(size_t(pieces));
    QVector<Box> boxes(pieces);
    for (int v = 0; v < count; ++v) {
        if (!used[v])
            continue;
        ++form->used;
        pieceOf[v] = pieceOfRoot[findRoot(up, v)];
        form->pieces[pieceOf[v]].points << v;
        boxes[pieceOf[v]].add(mesh.vertices[v]);
    }
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        Piece &piece = form->pieces[pieceOf[face.first()]];
        piece.faces << f;
        piece.triangles += face.size() - 2;
    }

    // Which faces meet at which edges.
    struct Side {
        quint64 edge;
        int face;
        bool forward;
    };
    std::vector<Side> sides;
    sides.reserve(size_t(mesh.faces.size()) * 4);
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const Face face = mesh.faces[f];
        for (int c = 0; c < face.size(); ++c) {
            const quint64 a = quint32(face[c]), b = quint32(face[(c + 1) % face.size()]);
            sides.push_back({a < b ? a << 32 | b : b << 32 | a, f, a < b});
        }
    }
    std::sort(sides.begin(), sides.end(), [](const Side &a, const Side &b) { return a.edge < b.edge; });
    for (Piece &piece : form->pieces)
        piece.closed = piece.plain = true;
    std::vector<int> edges(size_t(pieces), 0);
    for (size_t i = 0; i < sides.size();) {
        size_t j = i;
        int balance = 0;
        for (; j < sides.size() && sides[j].edge == sides[i].edge; ++j)
            balance += sides[j].forward ? 1 : -1;
        const int at = pieceOf[mesh.faces[sides[i].face].first()];
        Piece &piece = form->pieces[at];
        ++edges[at];
        if (balance != 0) {
            piece.closed = false;
            piece.rim << std::pair(int(sides[i].edge >> 32), int(sides[i].edge & 0xffffffff));
        } else if (j - i != 2) {
            piece.plain = false;
        } else {
            piece.seams << std::pair(sides[i].face, sides[i + 1].face);
        }
        i = j;
    }
    for (int p = 0; p < pieces; ++p) {
        Piece &piece = form->pieces[p];
        piece.plain = piece.closed && piece.plain && piece.points.size() - edges[p] + piece.faces.size() == 2;
        if (!piece.plain)
            piece.seams = {};
    }
    joinHollows(*form, boxes);
    for (int p = 0; p < pieces; ++p)
        if (Piece &piece = form->pieces[p]; piece.closed && piece.inward)
            piece.insideOut = looksInward(form->mesh, piece, boxes[p]);
    form->measured = true;
    return form;
}

bool bendsNowhereInwards(const PolyMesh &mesh, const Piece &piece, bool inward, float longest);
bool isFlatHull(const PolyMesh &mesh, const Piece &piece, float longest);

// The glyph's pieces, and whether each is its own hull. A uniform scale does
// not change that, so every copy of the letter can take the answer.
struct GlyphMade {
    std::shared_ptr<const Form> form;
    std::vector<signed char> convex;
};

GlyphMade glyphMadeOf(const PolyMesh &glyph) {
    GlyphMade made;
    made.form = formOfMesh(glyph);
    made.convex.assign(made.form->pieces.size(), 0);
    for (size_t p = 0; p < made.form->pieces.size(); ++p) {
        const Piece &piece = made.form->pieces[p];
        if (piece.wall || (piece.closed && !piece.plain))
            continue;
        Box box;
        for (int v : piece.points)
            box.add(glyph.vertices[v]);
        const QVector3D size = box.size();
        const float longest = std::max({size.x(), size.y(), size.z(), 0.f});
        const bool hull = piece.closed ? bendsNowhereInwards(glyph, piece, piece.inward, longest) : isFlatHull(glyph, piece, longest);
        made.convex[p] = hull ? 1 : 0;
    }
    return made;
}

// A long text is the same few letters, each stood somewhere else. Measuring
// every copy as a new shape is most of the time; the glyph, measured once,
// has the same pieces. Empty when this mesh is not such a text, or the letters
// do not land on it, in which case the whole mesh is measured as before.
std::shared_ptr<const Form> formOfLetters(const PolyMesh &mesh) {
    const QVector<LetterRun> runs = letterRuns(mesh);
    if (runs.isEmpty())
        return nullptr;
    const Attribute *letters = nullptr;
    for (const Attribute &one : mesh.attributes)
        if (one.name == QStringLiteral("letter") && one.on == AttributeOn::Face && one.values.size() == mesh.faces.size())
            letters = &one;
    if (!letters)
        return nullptr;
    struct Glyph {
        const LetterRun *run = nullptr;
        std::shared_ptr<const Form> form;
        std::vector<signed char> convex;
    };
    std::vector<Glyph> glyphs;
    glyphs.reserve(size_t(runs.size()));
    for (const LetterRun &run : runs) {
        // A space is a letter with nothing to draw. It is not in the mesh.
        if (run.glyph.vertices.isEmpty() || run.glyph.faces.isEmpty())
            continue;
        GlyphMade made = glyphMadeOf(run.glyph);
        glyphs.push_back({&run, made.form, std::move(made.convex)});
    }
    const auto samePoint = [](const QVector3D &got, const QVector3D &want, const QVector3D &place) {
        const float room = 1e-6f * (std::abs(place.x()) + std::abs(place.y()) + std::abs(place.z()) + 1.f);
        return std::abs(got.x() - want.x()) <= room && std::abs(got.y() - want.y()) <= room && std::abs(got.z() - want.z()) <= room;
    };
    struct Span {
        int face = 0, base = 0;
        const Glyph *glyph = nullptr;
    };
    std::vector<Span> spans;
    for (int f = 0; f < mesh.faces.size();) {
        const float mark = letters->values.at(f);
        int end = f + 1;
        while (end < mesh.faces.size() && letters->values.at(end) == mark)
            ++end;
        const Glyph *found = nullptr;
        int base = 0;
        for (const Glyph &glyph : glyphs) {
            if (glyph.run->glyph.faces.size() != end - f)
                continue;
            // The first face says where the glyph was appended. A different
            // letter fails that, or the points, without walking every face.
            const Face first = mesh.faces[f], local = glyph.run->glyph.faces[0];
            if (first.size() != local.size() || first.isEmpty())
                continue;
            int at = first[0] - local[0];
            bool fits = at >= 0;
            for (int c = 1; c < first.size() && fits; ++c)
                fits = first[c] - local[c] == at;
            if (!fits || at + glyph.run->glyph.vertices.size() > mesh.vertices.size())
                continue;
            const QVector3D place = mesh.vertices[at] - glyph.run->glyph.vertices[0];
            const qsizetype step = std::max<qsizetype>(1, glyph.run->glyph.vertices.size() / 4);
            for (qsizetype v = 0; v < glyph.run->glyph.vertices.size() && fits; v += step)
                fits = samePoint(mesh.vertices[at + int(v)], glyph.run->glyph.vertices[int(v)] + place, place);
            if (!fits)
                continue;
            for (int i = f + 1; i < end && fits; ++i) {
                const Face face = mesh.faces[i], own = glyph.run->glyph.faces[i - f];
                if (face.size() != own.size()) {
                    fits = false;
                    break;
                }
                for (int c = 0; c < face.size() && fits; ++c)
                    fits = face[c] - own[c] == at;
            }
            if (!fits)
                continue;
            found = &glyph;
            base = at;
            break;
        }
        if (!found)
            return nullptr;
        spans.push_back({f, base, found});
        f = end;
    }
    auto form = std::make_shared<Form>();
    form->mesh.vertices = mesh.vertices;
    form->mesh.faces = mesh.faces;
    // A piece holds a mutex, so it is built in place, not moved.
    size_t count = 0;
    for (const Span &span : spans)
        count += span.glyph->form->pieces.size();
    form->pieces = std::vector<Piece>(count);
    struct Seen {
        const Form *form;
        int piece, at;
    };
    std::vector<Seen> seen;
    size_t at = 0;
    for (const Span &span : spans) {
        const Form &glyph = *span.glyph->form;
        for (int p = 0; p < int(glyph.pieces.size()); ++p, ++at) {
            const Piece &from = glyph.pieces[size_t(p)];
            Piece &piece = form->pieces[at];
            piece.triangles = from.triangles;
            piece.closed = from.closed;
            piece.inward = from.inward;
            piece.wall = from.wall;
            piece.plain = from.plain;
            piece.points.reserve(from.points.size());
            for (int v : from.points)
                piece.points << v + span.base;
            piece.faces.reserve(from.faces.size());
            for (int face : from.faces)
                piece.faces << face + span.face;
            piece.seams.reserve(from.seams.size());
            for (const auto &seam : from.seams)
                piece.seams << std::pair(seam.first + span.face, seam.second + span.face);
            piece.rim.reserve(from.rim.size());
            for (const auto &edge : from.rim)
                piece.rim << std::pair(edge.first + span.base, edge.second + span.base);
            piece.convex = p < int(span.glyph->convex.size()) ? span.glyph->convex[size_t(p)] : -1;
            piece.like = -1;
            for (const Seen &one : seen)
                if (one.form == span.glyph->form.get() && one.piece == p) {
                    piece.like = one.at;
                    break;
                }
            if (piece.like < 0)
                seen.push_back({span.glyph->form.get(), p, int(at)});
            form->used += int(piece.points.size());
        }
    }
    return form;
}

// Whether a closed piece is its own hull: each two faces that share an edge lean
// away from each other all the way round.
bool bendsNowhereInwards(const PolyMesh &mesh, const Piece &piece, bool inward, float longest) {
    const float slack = 1e-4f * longest;
    return std::all_of(piece.seams.cbegin(), piece.seams.cend(), [&](const std::pair<int, int> &seam) {
        const auto [f, g] = seam;
        const QVector3D along = faceCenter(mesh, g) - faceCenter(mesh, f);
        const float before = QVector3D::dotProduct(faceNormal(mesh, f), along), behind = QVector3D::dotProduct(faceNormal(mesh, g), along);
        return inward ? before >= -slack && behind <= slack : before <= slack && behind >= -slack;
    });
}

// An open one is its own hull only when it is flat and its rim bends one way:
// every point on one side of each stretch of it.
bool isFlatHull(const PolyMesh &mesh, const Piece &piece, float longest) {
    constexpr qsizetype most = 256;
    if (piece.rim.size() > most)
        return false;
    QVector3D normal;
    for (int f : piece.faces) {
        const QVector3D one = faceNormal(mesh, f);
        if (one.isNull())
            continue;
        if (normal.isNull())
            normal = one;
        else if (directionKey(one) != directionKey(normal))
            return false;
    }
    if (normal.isNull())
        return false;
    const float slack = 1e-4f * longest;
    for (const auto &[a, b] : piece.rim) {
        const QVector3D from = mesh.vertices[a], across = QVector3D::crossProduct(normal, mesh.vertices[b] - from).normalized();
        float least = 0, farthest = 0;
        for (const auto &[c, d] : piece.rim) {
            const float side = QVector3D::dotProduct(across, mesh.vertices[c] - from);
            least = std::min(least, side);
            farthest = std::max(farthest, side);
            Q_UNUSED(d)
        }
        if (least < -slack && farthest > slack)
            return false;
    }
    return true;
}

PolyMesh scaled(const PolyMesh &mesh, const QVector3D &scale) {
    PolyMesh made;
    made.faces = mesh.faces;
    made.vertices = mesh.vertices;
    if (scale != QVector3D(1, 1, 1))
        for (QVector3D &v : made.vertices)
            v *= scale;
    return made;
}

std::shared_ptr<const Cast> castOf(const std::shared_ptr<const Form> &form, const QVector3D &scale) {
    auto cast = std::make_shared<Cast>();
    cast->form = form;
    cast->scale = scale;
    cast->mirrored = scale.x() * scale.y() * scale.z() < 0;
    cast->pieces = std::vector<Cast::Side>(form->pieces.size());
    const PolyMesh mesh = scaled(form->mesh, scale);
    for (size_t p = 0; p < form->pieces.size(); ++p) {
        const Piece &piece = form->pieces[p];
        // Whether a letter is its own hull was worked out on the glyph. An even
        // scale that doesn't mirror leaves that so, and no copy is walked again.
        const float ax = std::abs(scale.x()), ay = std::abs(scale.y()), az = std::abs(scale.z());
        const bool uniform = std::abs(ax - ay) <= 1e-5f * std::max(1.f, ax) && std::abs(ay - az) <= 1e-5f * std::max(1.f, ay);
        if (piece.convex >= 0 && uniform && !cast->mirrored) {
            cast->pieces[p].convex = piece.convex == 1;
            continue;
        }
        // A later copy of a letter bends as the first one does: the test does
        // not care where the letter stands.
        if (piece.like >= 0) {
            cast->pieces[p].convex = cast->pieces[size_t(piece.like)].convex;
            continue;
        }
        if (piece.wall || (piece.closed && !piece.plain))
            continue;
        Box box;
        for (int v : piece.points)
            box.add(mesh.vertices[v]);
        const QVector3D size = box.size();
        const float longest = std::max({size.x(), size.y(), size.z()});
        cast->pieces[p].convex = piece.closed ? bendsNowhereInwards(mesh, piece, piece.inward != cast->mirrored, longest) : isFlatHull(mesh, piece, longest);
    }
    return cast;
}

Cast::Ways waysOf(const Cast &cast, const PolyMesh &mesh, size_t p) {
    Cast::Ways ways;
    std::unordered_set<quint64> normals, edges;
    for (int f : cast.form->pieces[p].faces) {
        if (const QVector3D n = faceNormal(mesh, f); !n.isNull() && normals.insert(directionKey(n)).second)
            ways.normals << n;
        if (ways.manyEdges)
            continue;
        const Face face = mesh.faces[f];
        for (int c = 0; c < face.size(); ++c) {
            const QVector3D d = mesh.vertices[face[(c + 1) % face.size()]] - mesh.vertices[face[c]];
            if (d.lengthSquared() <= 1e-18f)
                continue;
            const QVector3D e = unitVector(d);
            if (edges.insert(directionKey(e)).second)
                ways.edges << e;
        }
        if (ways.edges.size() > maxEdgeDirections) {
            ways.manyEdges = true;
            ways.edges.clear();
        }
    }
    return ways;
}

void place(Shape &shape, const SceneObject &object) {
    const Form &form = *shape.cast->form;
    shape.transform = objectTransform(object);
    shape.turn.rotate(QQuaternion::fromEulerAngles(object.rotation));
    const QVector<QVector3D> points = worldVertices(shape);
    shape.parts.resize(qsizetype(form.pieces.size()));
    Part *parts = shape.parts.data();
    for (size_t p = 0; p < form.pieces.size(); ++p) {
        const Piece &piece = form.pieces[p];
        Part &part = parts[p];
        part.closed = piece.closed;
        part.convex = shape.cast->pieces[p].convex;
        part.wall = piece.wall;
        for (int v : piece.points)
            part.box.add(points[v]);
        shape.box.add(part.box);
    }
    if (!shape.box.valid())
        return;
    const QVector3D size = shape.box.size();
    const float tol = shape.tolerance = std::clamp(describeToleranceShare * std::max({size.x(), size.y(), size.z()}), describeLeastTolerance,
                                                   describeTolerance);
    for (size_t p = 0; p < form.pieces.size(); ++p) {
        Part &part = parts[p];
        for (int v : form.pieces[p].points) {
            const QVector3D &point = points[v];
            if (point.y() <= part.box.min.y() + tol)
                part.bottom.add(point);
            if (point.y() >= part.box.max.y() - tol)
                part.top.add(point);
            if (point.y() <= shape.box.min.y() + tol)
                shape.bottom.add(point);
            if (point.y() >= shape.box.max.y() - tol)
                shape.top.add(point);
        }
        const auto coversAll = [&](const Patch &patch) {
            return part.convex && patch.x0 <= part.box.min.x() + tol && patch.x1 >= part.box.max.x() - tol && patch.z0 <= part.box.min.z() + tol
                && patch.z1 >= part.box.max.z() - tol;
        };
        part.levelUnder = coversAll(part.bottom);
        part.levelOver = coversAll(part.top);
    }
    if (shape.parts.size() > 8)
        shape.byPlace = std::make_shared<const PartsByPlace>(shape.parts);
}

} // namespace

namespace describing {

std::shared_ptr<const Form> formOf(const PolyMesh &mesh) {
    if (std::shared_ptr<const Form> letters = formOfLetters(mesh))
        return letters;
    return formOfMesh(mesh);
}

Soundness soundnessOf(const Form &form) {
    Soundness sound;
    for (const Piece &piece : form.pieces) {
        if (piece.wall)
            continue;
        ++sound.pieces;
        sound.insideOut += piece.insideOut;
        sound.looseEdges += piece.rim.size();
        sound.volume += piece.volume;
    }
    return sound;
}

QString insideOutText(const QString &object, const Soundness &sound) {
    if (sound.insideOut == 0)
        return {};
    const bool all = sound.insideOut == sound.pieces;
    return QString("%1 inside out: seen from outside, the points of its faces go clockwise. A boolean, an export and other programs take its inside for "
                   "its outside. Give each face its points in the opposite order.")
        .arg(all ? object + " is" : QString("%1 of the %2 pieces of %3 %4").arg(sound.insideOut).arg(sound.pieces).arg(object, sound.insideOut == 1 ? "is" : "are"));
}

PartsByPlace::PartsByPlace(const QVector<Part> &parts) : m_order(size_t(parts.size())) {
    std::iota(m_order.begin(), m_order.end(), 0);
    m_nodes.reserve(m_order.size() / 2);
    split(parts, 0, int(parts.size()));
}

float PartsByPlace::placeOf(const Box &box, int axis) {
    const float twice = box.min[axis] + box.max[axis];
    return std::isfinite(twice) ? twice : 0;
}

int PartsByPlace::split(const QVector<Part> &parts, int first, int count) {
    const int at = int(m_nodes.size());
    Box box, middles;
    for (int i = first; i < first + count; ++i) {
        const Box &one = parts[m_order[size_t(i)]].box;
        box.add(one);
        if (one.valid())
            middles.add(one.center());
    }
    m_nodes.push_back({box, first, count});
    if (count <= 4)
        return at;
    const QVector3D size = middles.valid() ? middles.size() : QVector3D();
    const int axis = size.x() >= size.y() && size.x() >= size.z() ? 0 : size.y() >= size.z() ? 1 : 2;
    const auto from = m_order.begin() + first;
    std::nth_element(from, from + count / 2, from + count, [&](int a, int b) {
        const float one = placeOf(parts[a].box, axis), other = placeOf(parts[b].box, axis);
        return one != other ? one < other : a < b;
    });
    m_nodes[size_t(at)].count = 0;
    split(parts, first, count / 2);
    const int right = split(parts, first + count / 2, count - count / 2);
    m_nodes[size_t(at)].right = right;
    return at;
}

void PartsByPlace::near(const Box &box, float within, std::vector<int> *found) const {
    found->clear();
    int waiting[64], left = 0;
    waiting[left++] = 0;
    while (left) {
        const int at = waiting[--left];
        const Node &node = m_nodes[size_t(at)];
        if (!node.box.valid() || boxGap(node.box, box) > within)
            continue;
        if (node.count) {
            found->insert(found->end(), m_order.begin() + node.first, m_order.begin() + node.first + node.count);
            continue;
        }
        waiting[left++] = node.right;
        waiting[left++] = at + 1;
    }
    std::sort(found->begin(), found->end());
}

void Kept::keep(Place &place, size_t bytes) {
    std::vector<std::shared_ptr<const void>> gone;
    const std::lock_guard<std::mutex> lock(m_lock);
    place.bytes = bytes;
    m_places.push_back(&place);
    m_bytes += bytes;
    if (m_bytes <= most)
        return;
    // When each was last asked for is written down first, as others go on asking.
    std::vector<std::pair<quint64, Place *>> byAge;
    byAge.reserve(m_places.size());
    for (Place *one : m_places)
        byAge.emplace_back(one->asked, one);
    std::sort(byAge.begin(), byAge.end());
    m_places.clear();
    for (const auto &[asked, one] : byAge) {
        if (m_bytes <= most / 4 * 3 || one == &place) {
            m_places.push_back(one);
            continue;
        }
        m_bytes -= one->bytes;
        gone.push_back(std::atomic_exchange(&one->thing, std::shared_ptr<const void>()));
    }
}

template <typename Thing, typename Make>
std::shared_ptr<const Thing> Kept::of(Place &place, const Make &make) {
    place.asked = ++m_asked;
    if (auto thing = std::atomic_load(&place.thing))
        return std::static_pointer_cast<const Thing>(thing);
    std::shared_ptr<const Thing> made;
    {
        const std::lock_guard<std::mutex> lock(place.making);
        if (auto thing = std::atomic_load(&place.thing))
            return std::static_pointer_cast<const Thing>(thing);
        made = std::make_shared<const Thing>(make());
        std::atomic_store(&place.thing, std::shared_ptr<const void>(made));
    }
    keep(place, sizeOf(*made));
    return made;
}

QVector<QVector3D> worldVertices(const Shape &shape) {
    QVector<QVector3D> points;
    if (!shape.cast)
        return points;
    const QVector<QVector3D> &own = shape.cast->form->mesh.vertices;
    points.reserve(own.size());
    for (const QVector3D &v : own)
        points << shape.transform.map(v);
    return points;
}

std::shared_ptr<const Placed> placedOf(const Shape &shape) {
    return shape.kept->of<Placed>(*shape.placed, [&] {
        Placed placed;
        // Vertices only. A long text has thousands of letters and a question
        // about one of them must not copy every letter's points and directions.
        placed.vertices = worldVertices(shape);
        return placed;
    });
}

Placed::Piece placedPiece(const Shape &shape, int part) {
    Placed::Piece piece;
    const Form &form = *shape.cast->form;
    const QVector<QVector3D> &vertices = placedOf(shape)->vertices;
    const QVector<int> &points = form.pieces[size_t(part)].points;
    if (points.size() == vertices.size()) {
        piece.points = vertices;
    } else {
        piece.points.reserve(points.size());
        for (int v : points)
            piece.points << vertices[v];
    }
    const auto ways = shape.kept->of<Cast::Ways>(shape.cast->pieces[size_t(part)].ways, [&] {
        const auto mesh = shape.kept->of<PolyMesh>(shape.cast->mesh, [&] { return scaled(form.mesh, shape.cast->scale); });
        return waysOf(*shape.cast, *mesh, size_t(part));
    });
    piece.normals = ways->normals;
    piece.edges = ways->edges;
    piece.manyEdges = ways->manyEdges;
    if (!shape.turn.isIdentity()) {
        for (QVector<QVector3D> *list : {&piece.normals, &piece.edges})
            for (QVector3D &way : *list)
                way = shape.turn.mapVector(way);
    }
    return piece;
}

std::shared_ptr<const TriangleTree> surfaceOf(const Shape &shape, int part) {
    const Piece &piece = shape.cast->form->pieces[size_t(part)];
    if (piece.triangles > mostTriangles || piece.triangles < 1)
        return nullptr;
    return shape.kept->of<TriangleTree>(shape.surfaces->of(part), [&] {
        const auto order = shape.kept->of<TriangleTree::Order>(piece.order, [&] {
            const PolyMesh &mesh = shape.cast->form->mesh;
            QVector<int> corners;
            corners.reserve(3 * piece.triangles);
            for (int f : piece.faces) {
                const Face face = mesh.faces[f];
                if (face.size() == 3) {
                    corners << face[0] << face[1] << face[2];
                    continue;
                }
                for (const std::array<int, 3> &cut : faceTriangles(mesh, f))
                    corners << cut[0] << cut[1] << cut[2];
            }
            return TriangleTree::sorted(mesh.vertices, corners);
        });
        return TriangleTree(placedOf(shape)->vertices, *order, piece.closed, piece.inward != shape.cast->mirrored);
    });
}

QVector<Shape> shapesOf(const QVector<SceneObject> &objects, const QVector<int> &rows) {
    QVector<Shape> shapes(objects.size());
    Shape *made = shapes.data();
    const auto kept = std::make_shared<Kept>();
    // Those that share a mesh share its points in memory as well, and what is so
    // of it at one scale holds at twice that.
    struct Mesh {
        PolyMesh mesh;
        std::shared_ptr<const Form> form;
    };
    struct Scaled {
        int mesh;
        QVector3D scale;
        std::shared_ptr<const Cast> cast;
    };
    std::vector<Mesh> meshes;
    std::vector<Scaled> casts;
    std::vector<std::pair<int, int>> wanted; // Which row has which of the casts.
    QHash<const void *, QVector<int>> meshesAt;
    // The same shape built apart, as two texts of the same words, or two arrays
    // whose points were copied: told by a few of the points, then compared whole.
    QHash<size_t, QVector<int>> meshesLike;
    std::map<std::array<float, 3>, QVector<int>> castsAt;
    const auto contentHash = [](const PolyMesh &mesh) {
        size_t hash = qHashMulti(0, mesh.vertices.size(), mesh.faces.size());
        const qsizetype step = std::max<qsizetype>(1, mesh.vertices.size() / 16);
        for (qsizetype i = 0; i < mesh.vertices.size(); i += step) {
            const QVector3D &v = mesh.vertices.at(i);
            hash = qHashMulti(hash, v.x(), v.y(), v.z());
        }
        return hash;
    };
    for (int row : rows) {
        const SceneObject &object = objects[row];
        Shape &shape = made[row];
        shape.visible = object.visible;
        if (!object.hasMesh())
            continue;
        shape.mesh = true;
        // One after another, as those alike find what the first of them made.
        const PolyMesh mesh = evaluatedMesh(object, &shape.cut);
        shape.vertices = int(mesh.vertices.size());
        shape.faces = int(mesh.faces.size());
        int which = -1;
        QVector<int> &same = meshesAt[mesh.vertices.constData()];
        for (int one : std::as_const(same))
            if (meshes[one].mesh.faces.isSameAs(mesh.faces) && meshes[one].mesh.vertices.size() == mesh.vertices.size())
                which = one;
        if (which < 0) {
            QVector<int> &like = meshesLike[contentHash(mesh)];
            for (int one : std::as_const(like))
                if (meshes[one].mesh == mesh)
                    which = one;
            if (which < 0) {
                which = int(meshes.size());
                like << which;
                meshes.push_back({mesh, nullptr});
            }
            same << which;
        }
        const QVector3D scale = object.scale;
        const float largest = std::max({std::abs(scale.x()), std::abs(scale.y()), std::abs(scale.z())});
        const QVector3D share = largest > 0 ? scale / largest : scale;
        QVector<int> &alike = castsAt[{share.x(), share.y(), share.z()}];
        int cast = -1;
        for (int one : std::as_const(alike))
            if (casts[one].mesh == which)
                cast = one;
        if (cast < 0) {
            cast = int(casts.size());
            alike << cast;
            casts.push_back({which, share, nullptr});
        }
        wanted.push_back({row, cast});
    }
    qsizetype faces = 0;
    for (const auto &one : meshes)
        faces += one.mesh.faces.size();
    // A handful of boxes is not worth a thread; a scene of long texts is.
    const qsizetype least = faces >= 50000 ? 1 : 8;
    const auto each = [&](size_t count, const auto &work) {
        std::atomic<size_t> next{0};
        inRuns(qsizetype(count), least, [&](qsizetype, qsizetype, int) {
            for (size_t i; (i = next++) < count;)
                work(i);
        });
    };
    each(meshes.size(), [&](size_t i) { meshes[i].form = formOf(meshes[i].mesh); });
    each(casts.size(), [&](size_t i) { casts[i].cast = castOf(meshes[casts[i].mesh].form, casts[i].scale); });
    each(wanted.size(), [&](size_t i) {
        const auto [row, cast] = wanted[i];
        Shape &shape = made[row];
        shape.cast = casts[cast].cast;
        shape.kept = kept;
        shape.placed = std::make_shared<Kept::Place>();
        shape.surfaces = std::make_shared<Surfaces>();
        place(shape, objects[row]);
    });
    return shapes;
}

} // namespace describing

QStringList insideOutMeshes(const QVector<SceneObject> &stored) {
    QStringList said;
    // Hundreds of copies may share one mesh, which is looked at once. Held here, so
    // that no other can come to stand where it was.
    QHash<const void *, QVector<std::pair<PolyMesh, Soundness>>> known;
    for (int row = 0; row < stored.size(); ++row) {
        if (!stored[row].hasMesh())
            continue;
        const PolyMesh mesh = evaluatedMesh(stored[row]);
        QVector<std::pair<PolyMesh, Soundness>> &here = known[mesh.vertices.constData()];
        auto found = std::find_if(here.cbegin(), here.cend(), [&](const auto &one) { return one.first.faces.isSameAs(mesh.faces); });
        if (found == here.cend())
            found = here.insert(here.cend(), {mesh, soundnessOf(*formOf(mesh))});
        if (const QString text = insideOutText(QString("%1 [%2]").arg(stored[row].name).arg(row), found->second); !text.isEmpty())
            said << text;
    }
    return said;
}
