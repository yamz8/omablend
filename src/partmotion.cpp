#include "partmotion.h"

#include <QMatrix4x4>
#include <QQuaternion>

#include <algorithm>
#include <cmath>
#include <limits>

#include "attributes.h"
#include "cuts.h"
#include "importparts.h"
#include "leftout.h"
#include "materialparts.h"
#include "modifiers.h"
#include "picking.h"
#include "shownscene.h"
#include "texcoords.h"
#include "text.h"
#include "textureexport.h"

#include <QSet>
#include <vector>

namespace {

// Put on the faces before the modifiers, which carry it along as they do any
// attribute, so that a face of a frame says which piece it is of.
const QString pieceName = QStringLiteral("moving piece");

// Which piece each face is of, from 1: by its letter, or by what hangs together.
QVector<float> piecesOf(const PolyMesh &mesh) {
    const Attribute *letter = attributeNamed(mesh, textMarks().first());
    if (letter && letter->on == AttributeOn::Face && letter->values.size() == mesh.faces.size())
        return letter->values;
    QVector<int> above(mesh.vertices.size());
    for (int i = 0; i < above.size(); ++i)
        above[i] = i;
    const auto top = [&](int i) {
        while (above[i] != i)
            i = above[i] = above[above[i]];
        return i;
    };
    for (const Face face : mesh.faces)
        for (int corner : face)
            above[top(corner)] = top(face[0]);
    QHash<int, int> numbers;
    QVector<float> pieces;
    pieces.reserve(mesh.faces.size());
    for (const Face face : mesh.faces) {
        const int of = top(face[0]);
        if (!numbers.contains(of))
            numbers.insert(of, int(numbers.size()) + 1);
        pieces << float(numbers.value(of));
    }
    return pieces;
}

// Has the modifiers that come before any that changes over time in the mesh, so
// that the copies an array makes are pieces each, and not all the one they are of.
// Not past one that other objects or materials have a part in.
void makeWhatStays(SceneObject *object) {
    qsizetype still = 0;
    for (const Modifier &one : std::as_const(object->modifiers)) {
        const bool plain = one.type == Modifier::Mirror || one.type == Modifier::Array || one.type == Modifier::Subdivision || one.type == Modifier::Bevel
            || one.type == Modifier::Solidify;
        if (!plain || std::any_of(one.formulas.cbegin(), one.formulas.cend(), [](const RigNumber &number) { return !number.formula.isConstant(); }))
            break;
        ++still;
    }
    // A recipe is given more of a text than its mesh.
    if (still == 0 || object->pieces.size() > 0)
        return;
    SceneObject before = *object;
    before.modifiers = object->modifiers.mid(0, still);
    before.evaluated = nullptr;
    object->mesh = evaluatedMesh(before);
    object->mesh.makePlain();
    object->modifiers = object->modifiers.mid(still);
    object->evaluated = nullptr;
}

// A piece as a mesh has it: its points in the order its faces come to them, and
// the faces by those.
struct Shape {
    QVector<int> faces, points, corners;
    bool sameFaces(const Shape &other) const { return points.size() == other.points.size() && corners == other.corners; }
};

QHash<int, Shape> shapesOf(const PolyMesh &mesh) {
    QHash<int, Shape> shapes;
    const Attribute *piece = attributeNamed(mesh, pieceName);
    if (!piece || piece->on != AttributeOn::Face || piece->values.size() != mesh.faces.size())
        return shapes;
    QHash<int, QHash<int, int>> numbers;
    for (int f = 0; f < mesh.faces.size(); ++f) {
        const int of = int(std::lround(piece->values[f]));
        Shape &shape = shapes[of];
        QHash<int, int> &number = numbers[of];
        shape.faces << f;
        shape.corners << -int(mesh.faces[f].size());
        for (int point : mesh.faces[f]) {
            auto found = number.constFind(point);
            if (found == number.constEnd()) {
                found = number.insert(point, int(shape.points.size()));
                shape.points << point;
            }
            shape.corners << *found;
        }
    }
    return shapes;
}

// How much surface there is, near enough to tell which frame has the most.
double surfaceOf(const PolyMesh &mesh) {
    double area = 0;
    for (const Face face : mesh.faces) {
        QVector3D sum;
        for (qsizetype c = 2; c < face.size(); ++c)
            sum += QVector3D::crossProduct(mesh.vertices[face[c - 1]] - mesh.vertices[face[0]], mesh.vertices[face[c]] - mesh.vertices[face[0]]);
        area += double(sum.length());
    }
    return area;
}

Vector vectorOf(const QVector3D &v) { return {double(v.x()), double(v.y()), double(v.z())}; }
Vector crossOf(const Vector &a, const Vector &b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double lengthOf(const Vector &a) { return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]); }

// What takes the piece as it is when whole to where its points are at a frame,
// fitted to all of them.
class Fit {
public:
    Fit(const PolyMesh &mesh, const Shape &shape, const QVector3D &middle) {
        m_from.reserve(shape.points.size());
        for (int point : shape.points) {
            m_from << vectorOf(mesh.vertices[point] - middle);
            for (int i = 0; i < 3; ++i)
                m_center[i] += m_from.last()[i];
        }
        for (double &part : m_center)
            part /= double(std::max<qsizetype>(m_from.size(), 1));
        double widest = 0;
        for (const Vector &at : std::as_const(m_from))
            widest = std::max(widest, lengthOf({at[0] - m_center[0], at[1] - m_center[1], at[2] - m_center[2]}));
        // A flat one says nothing of the way out of its plane, which is where
        // its faces look.
        Vector normal{0, 0, 0};
        for (int face : shape.faces)
            if (const Vector one = vectorOf(faceNormal(mesh, face)); lengthOf(one) > 0.5) {
                normal = one;
                break;
            }
        m_flat = lengthOf(normal) > 0.5;
        for (const Vector &at : std::as_const(m_from)) {
            double out = 0;
            for (int i = 0; i < 3; ++i)
                out += (at[i] - m_center[i]) * normal[i];
            m_flat = m_flat && std::abs(out) < 1e-5 * widest;
        }
        m_normal = normal;
        Place spread;
        for (auto &row : spread.m)
            for (double &part : row)
                part = 0;
        for (const Vector &at : std::as_const(m_from))
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    spread.m[r][c] += (at[r] - m_center[r]) * (at[c] - m_center[c]);
        if (m_flat)
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    spread.m[r][c] += widest * widest * normal[r] * normal[c];
        // Made about one in size: a letter may be a thousandth of a unit.
        const double size = widest * widest * double(std::max<qsizetype>(m_from.size(), 1));
        m_scale = size > 0 ? 1 / size : 0;
        for (auto &row : spread.m)
            for (double &part : row)
                part *= m_scale;
        m_ok = size > 0 && inverse(spread, &m_back);
    }
    bool ok() const { return m_ok; }

    Place to(const QVector<QVector3D> &points) const {
        Vector center{0, 0, 0};
        for (const QVector3D &point : points)
            for (int i = 0; i < 3; ++i)
                center[i] += double(point[i]) / double(points.size());
        Place both;
        for (auto &row : both.m)
            for (double &part : row)
                part = 0;
        for (qsizetype i = 0; i < points.size(); ++i)
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 3; ++c)
                    both.m[r][c] += (double(points[i][r]) - center[r]) * (m_from[i][c] - m_center[c]) * m_scale;
        Place back = m_back;
        back.at[0] = back.at[1] = back.at[2] = 0;
        Place way = both * back;
        if (m_flat) {
            // Out of the plane it goes as far as it is large, square to where the
            // plane is now.
            const Vector aside = std::abs(m_normal[0]) < 0.9 ? Vector{1, 0, 0} : Vector{0, 1, 0};
            Vector u = crossOf(m_normal, aside);
            const double length = lengthOf(u);
            for (double &part : u)
                part /= length;
            const Vector v = crossOf(m_normal, u);
            const auto through = [&](const Vector &a) {
                Vector out{0, 0, 0};
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                        out[r] += way.m[r][c] * a[c];
                return out;
            };
            const Vector across = crossOf(through(u), through(v));
            if (const double area = lengthOf(across); area > 0)
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 3; ++c)
                        way.m[r][c] += across[r] / std::sqrt(area) * m_normal[c];
        }
        for (int r = 0; r < 3; ++r) {
            way.at[r] = center[r];
            for (int c = 0; c < 3; ++c)
                way.at[r] -= way.m[r][c] * m_center[c];
        }
        return way;
    }
    const QVector<Vector> &from() const { return m_from; }

private:
    QVector<Vector> m_from;
    Vector m_center{0, 0, 0}, m_normal{0, 0, 0};
    Place m_back;
    double m_scale = 0;
    bool m_flat = false, m_ok = false;
};

// Keys as they come, a frame at a time, without those that a straight line
// between its neighbours gives: of each run only its start, its last frame and
// the slopes that still go past every frame between are kept.
class Keys {
public:
    void add(int frame, const QVector3D &value, float slack) {
        if (m_keys.isEmpty()) {
            m_keys << Key{frame, value, Ease::Linear};
            m_last = m_keys.last();
            open();
            return;
        }
        if (m_last.frame != m_keys.last().frame && !passes(frame, value)) {
            m_keys << m_last;
            open();
        }
        const double run = frame - m_keys.last().frame;
        for (int i = 0; i < 3; ++i) {
            const double rise = double(value[i]) - m_keys.last().value[i];
            m_least[i] = std::max(m_least[i], (rise - slack) / run);
            m_most[i] = std::min(m_most[i], (rise + slack) / run);
        }
        m_last = Key{frame, value, Ease::Linear};
    }
    QVector<Key> take() {
        if (!m_keys.isEmpty() && m_last.frame != m_keys.last().frame && m_last.value != m_keys.last().value)
            m_keys << m_last;
        // What never changes needs no keys.
        return m_keys.size() > 1 ? m_keys : QVector<Key>();
    }

private:
    void open() {
        for (int i = 0; i < 3; ++i)
            m_least[i] = -std::numeric_limits<double>::infinity(), m_most[i] = -m_least[i];
    }
    bool passes(int frame, const QVector3D &value) const {
        const double run = frame - m_keys.last().frame;
        for (int i = 0; i < 3; ++i) {
            const double slope = (double(value[i]) - m_keys.last().value[i]) / run;
            if (slope < m_least[i] || slope > m_most[i])
                return false;
        }
        return true;
    }
    QVector<Key> m_keys;
    Key m_last;
    double m_least[3] = {}, m_most[3] = {};
};

// One object on its way to come apart.
struct Trial {
    int row = 0;
    double most = -1; // Surface at a frame where all of it is there.
    PolyMesh whole;
    float size = 0;
    QMatrix4x4 rest;
    struct Part {
        Part(int number, const Shape &is, const Fit &fitted) : piece(number), shape(is), fit(fitted) {}
        int piece = 0;
        Shape shape;
        Fit fit;
        float width = 0;
        bool seen = false;
        QVector3D position, rotation, scale;
        QVector3D wholePosition, wholeRotation, wholeScale;
        Keys positions, rotations, scales;
        QVector3D middle;
    };
    std::vector<Part> parts;
    bool failed = false;
};

// Where the piece is at the frame, or false when its points don't go together.
bool place(Trial::Part *part, const QVector<QVector3D> &points, const QVector3D &signs, float slack) {
    const Place way = part->fit.to(points);
    QVector3D rotation, scale;
    const QVector3D likely = part->seen ? part->scale : signs;
    // One that is small yet, and far out, has points that are rounded enough to lean
    // a little. Whether it only leans by that is for its points to say.
    if (!way.isWithinReach() || (!split(way, vectorOf(likely), &rotation, &scale) && !splitNearest(way, vectorOf(likely), &rotation, &scale)))
        return false;
    const QVector3D position = positionOf(way);
    if (part->seen)
        rotation = nearestSameTurn(rotation, part->rotation);
    const QQuaternion turn = QQuaternion::fromEulerAngles(rotation);
    for (qsizetype i = 0; i < points.size(); ++i) {
        const Vector &from = part->fit.from()[i];
        const QVector3D at = position + turn.rotatedVector(QVector3D(float(from[0]), float(from[1]), float(from[2])) * scale);
        if (!((at - points[i]).lengthSquared() <= slack * slack))
            return false;
    }
    part->position = position, part->rotation = rotation, part->scale = scale;
    part->seen = true;
    return true;
}

// The faces as a mesh of their own, about a middle.
PolyMesh pieceOf(const PolyMesh &mesh, const QVector<qsizetype> &cornerAt, const QHash<QPair<int, int>, int> &edgeAt, const QVector<int> &faces, const QVector3D &middle) {
    PolyMesh piece;
    QHash<int, int> numbers;
    QVector<int> points;
    for (int f : faces) {
        QVector<int> corners;
        for (int point : mesh.faces[f]) {
            auto found = numbers.constFind(point);
            if (found == numbers.constEnd()) {
                found = numbers.insert(point, int(points.size()));
                points << point;
                piece.vertices << mesh.vertices[point] - middle;
            }
            corners << *found;
        }
        piece.faces << corners;
    }
    for (const Attribute &one : mesh.attributes) {
        if (textMarks().contains(one.name) || one.name == pieceName)
            continue;
        Attribute own{one.name, one.on, one.type, {}};
        const int width = one.width();
        const auto copy = [&](qsizetype at) {
            for (int i = 0; i < width; ++i)
                own.values << one.values[at * width + i];
        };
        if (one.on == AttributeOn::Point) {
            for (int point : std::as_const(points))
                copy(point);
        } else if (one.on == AttributeOn::Face) {
            for (int f : faces)
                copy(f);
        } else if (one.on == AttributeOn::Corner) {
            for (int f : faces)
                for (qsizetype c = 0; c < mesh.faces[f].size(); ++c)
                    copy(cornerAt[f] + c);
        } else {
            // Edges are numbered by the faces there are, so each is found again
            // by its two ends.
            for (const auto &[a, b] : meshEdges(piece))
                copy(edgeAt.value({std::min(points[a], points[b]), std::max(points[a], points[b])}));
        }
        piece.attributes << own;
    }
    return piece;
}

// Whether one is the other, but for how exact a place far from the origin is.
bool alike(const PolyMesh &a, const PolyMesh &b, float slack) {
    if (a.vertices.size() != b.vertices.size() || a.faces != b.faces || a.attributes != b.attributes)
        return false;
    for (qsizetype i = 0; i < a.vertices.size(); ++i)
        if ((a.vertices[i] - b.vertices[i]).lengthSquared() > slack * slack)
            return false;
    return true;
}

// Follows the pieces through the frames, each of which is made, looked at and
// dropped: those of the mesh itself, or of the frame that has the most. `had` is
// how many pieces others have already.
void measure(std::vector<Trial> &trials, const QVector<SceneObject> &objects, const QVector<SceneObject> &marked, const Timing &timing, bool own, int had) {
    if (!own) {
        // The pieces are those of the frame that has the most of them.
        for (int frame = timing.first; frame <= timing.last; ++frame) {
            const QVector<SceneObject> shown = shownScene(marked, frame);
            for (Trial &trial : trials) {
                const PolyMesh mesh = evaluatedMesh(shown[trial.row]);
                const double surface = surfaceOf(mesh);
                if (mesh.faces.size() > trial.whole.faces.size() || (mesh.faces.size() == trial.whole.faces.size() && surface > trial.most * 1.0001))
                    trial.most = surface, trial.whole = mesh;
            }
        }
    } else {
        // No letter is turned in those, so equal ones are equal, and a texture lies
        // as on the text.
        for (Trial &trial : trials)
            trial.whole = marked[trial.row].mesh;
    }
    const int frames = timing.last - timing.first + 1;
    int all = had;
    for (Trial &trial : trials) {
        const SceneObject &object = objects[trial.row];
        trial.rest = objectTransform(object);
        trial.most = -1;
        QVector3D low = trial.whole.vertices.value(0), high = low;
        for (const QVector3D &point : std::as_const(trial.whole.vertices))
            for (int i = 0; i < 3; ++i)
                low[i] = std::min(low[i], point[i]), high[i] = std::max(high[i], point[i]);
        trial.size = ((high - low) * object.scale).length();
        const QHash<int, Shape> shapes = shapesOf(trial.whole);
        QList<int> pieces = shapes.keys();
        std::sort(pieces.begin(), pieces.end());
        if (pieces.isEmpty() || all + pieces.size() > MovingPieces::mostPieces || (all + pieces.size()) * qint64(frames) > MovingPieces::mostPlaces) {
            trial.failed = true;
            continue;
        }
        for (int piece : std::as_const(pieces)) {
            const Shape &shape = shapes[piece];
            QVector3D least = trial.whole.vertices[shape.points.first()], most = least;
            for (int point : shape.points)
                for (int i = 0; i < 3; ++i)
                    least[i] = std::min(least[i], trial.whole.vertices[point][i]), most[i] = std::max(most[i], trial.whole.vertices[point][i]);
            const QVector3D middle = (least + most) / 2;
            Trial::Part part(piece, shape, Fit(trial.whole, shape, middle));
            part.middle = middle;
            part.width = ((most - least) * object.scale).length();
            trial.failed = trial.failed || !part.fit.ok();
            trial.parts.push_back(std::move(part));
        }
        all += int(pieces.size());
    }
    for (int frame = timing.first; frame <= timing.last; ++frame) {
        if (std::all_of(trials.cbegin(), trials.cend(), [](const Trial &trial) { return trial.failed; }))
            break;
        const QVector<SceneObject> shown = shownScene(marked, frame);
        for (Trial &trial : trials) {
            if (trial.failed)
                continue;
            const PolyMesh mesh = evaluatedMesh(shown[trial.row]);
            const QHash<int, Shape> shapes = shapesOf(mesh);
            qsizetype found = 0;
            bool full = true;
            for (Trial::Part &part : trial.parts) {
                const auto shape = shapes.constFind(part.piece);
                const bool first = !part.seen;
                bool there = shape != shapes.constEnd();
                if (there) {
                    ++found;
                    if (!shape->sameFaces(part.shape)) {
                        trial.failed = true;
                        break;
                    }
                    QVector<QVector3D> points;
                    points.reserve(shape->points.size());
                    float width = 0;
                    for (int point : shape->points) {
                        points << trial.rest.map(mesh.vertices[point]);
                        width = std::max(width, (points.last() - points.first()).length());
                    }
                    // One so small can't be told how it is turned.
                    there = width > part.width * 1e-4f;
                    // A share of its own size, as a letter is small beside a page, but
                    // no less than places so far out are rounded by.
                    const float slack = std::min(trial.size / 1000, std::max(part.width / 500, trial.size * 2e-6f));
                    if (there && !place(&part, points, objects[trial.row].scale, slack)) {
                        trial.failed = true;
                        break;
                    }
                }
                full = full && there;
                // Until it is first seen it has no place to be at without a size.
                if (!part.seen)
                    continue;
                if (first && frame > timing.first) {
                    part.scales.add(timing.first, {}, 0);
                    if (frame - 1 > timing.first)
                        part.scales.add(frame - 1, {}, 0);
                }
                if (!there)
                    part.scale = {};
                part.positions.add(frame, part.position, trial.size * 1e-5f);
                part.rotations.add(frame, part.rotation, 0.01f);
                part.scales.add(frame, part.scale, 1e-5f * objects[trial.row].scale.length());
                // What comes back has the signs it had.
                if (!there)
                    part.scale = objects[trial.row].scale;
            }
            // Faces that are of no piece of the whole.
            trial.failed = trial.failed || found != shapes.size();
            if (const double surface = full ? surfaceOf(mesh) : -1; surface > trial.most * 1.0001 && surface > 0) {
                trial.most = surface;
                for (Trial::Part &part : trial.parts)
                    part.wholePosition = part.position, part.wholeRotation = part.rotation, part.wholeScale = part.scale;
            }
        }
    }
    // It has to be all there at some frame, to say how it is when it is.
    for (Trial &trial : trials)
        trial.failed = trial.failed || !(trial.most > 0);
}

} // namespace

MovingPieces::MovingPieces(const QVector<SceneObject> &objects, const Timing &timing) : m_whole(objects) {
    std::vector<Trial> trials;
    QSet<QString> used;
    for (const SceneObject &object : objects)
        for (const QString &tool : cutBy(object))
            used.insert(tool);
    for (int row : rowsCutWhileMoving(objects)) {
        const SceneObject &object = objects[row];
        // What hair grows on, what cuts another and what bones hold are more than
        // their pieces.
        if (object.hasSkin() || object.hasShapes() || !object.hairs.isEmpty() || !object.particles.isEmpty() || used.contains(object.key))
            continue;
        Trial trial;
        trial.row = row;
        trials.push_back(std::move(trial));
    }
    const int frames = timing.last - timing.first + 1;
    if (trials.empty() || frames < 2)
        return;

    QVector<SceneObject> marked = objects;
    for (const Trial &trial : trials) {
        makeWhatStays(&marked[trial.row]);
        PolyMesh &mesh = marked[trial.row].mesh;
        mesh.attributes << Attribute{pieceName, AttributeOn::Face, AttributeType::Whole, piecesOf(mesh)};
    }
    // Making a page of letters takes far longer than measuring it. Where the pieces
    // are still those of the mesh itself every frame is made but once.
    measure(trials, objects, marked, timing, true, 0);
    std::vector<Trial> others;
    int had = 0;
    for (const Trial &trial : trials) {
        had += trial.failed ? 0 : int(trial.parts.size());
        if (!trial.failed)
            continue;
        Trial other;
        other.row = trial.row;
        others.push_back(std::move(other));
    }
    if (!others.empty())
        measure(others, objects, marked, timing, false, had);
    for (Trial &other : others)
        trials.push_back(std::move(other));
    for (Trial &trial : trials) {
        if (trial.failed)
            continue;
        QVector<Piece> pieces;
        for (Trial::Part &part : trial.parts) {
            Piece piece{part.shape.faces, part.middle, part.wholePosition, part.wholeRotation, part.wholeScale, {}};
            QVector<Key> sizes = part.scales.take();
            for (const auto &[channel, keys] : {std::pair(Channel::Position, part.positions.take()), std::pair(Channel::Rotation, part.rotations.take()), std::pair(Channel::Scale, sizes)})
                if (!keys.isEmpty())
                    piece.tracks << Track{channel, keys, {}};
            pieces << piece;
        }
        SceneObject &object = m_whole[trial.row];
        const Shading shading = drawnShading(objects[trial.row]);
        object.mesh = trial.whole;
        object.mesh.makePlain();
        object.mesh.attributes.removeIf([](const Attribute &one) { return one.name == pieceName; });
        object.modifiers.clear();
        object.pieces.clear();
        object.material.shading = shading;
        object.evaluated = nullptr;
        m_pieces.insert(trial.row, pieces);
    }
}

int MovingPieces::count() const {
    int count = 0;
    for (const QVector<Piece> &pieces : m_pieces)
        count += int(pieces.size());
    return count;
}

QVector<SceneObject> MovingPieces::apart(const QVector<SceneObject> &dressed) const {
    QVector<SceneObject> result = dressed;
    int id = 0;
    for (const SceneObject &object : dressed)
        id = std::max(id, object.id);
    QList<int> rows = m_pieces.keys();
    std::sort(rows.begin(), rows.end());
    for (int row : std::as_const(rows)) {
        const QVector<Piece> &pieces = m_pieces[row];
        SceneObject look = dressed[row];
        PolyMesh mesh = evaluatedMesh(look);
        look.laid = nullptr, look.evaluated = nullptr, look.refused = nullptr;
        // A texture lies by the whole shape, and would start anew on each piece.
        const WornMaterials worn = wornMaterials(dressed[row]);
        const bool textured = std::any_of(worn.list.cbegin(), worn.list.cend(), [](const WornMaterial &one) { return one.material.texture.isSet(); });
        if (textured) {
            Attribute uv{uvName, AttributeOn::Corner, AttributeType::Vector2, QVector<float>(mesh.faces.cornerCount() * 2, 0)};
            for (const WornMaterial &one : worn.list) {
                SurfaceMaterial *material = one.part == 0 ? &look.material : one.part <= look.parts.size() ? &look.parts[one.part - 1].material : nullptr;
                if (!material || !one.material.texture.isSet())
                    continue;
                const QVector<QVector<QVector2D>> laid = textureCoordinates(mesh, textureMapping(look.kind, look.scale, one.material.texture));
                qsizetype at = 0;
                for (qsizetype f = 0; f < laid.size(); ++f)
                    for (const QVector2D &corner : laid[f]) {
                        if (worn.ofFaces.isEmpty() || worn.ofFaces[f] == one.part)
                            uv.values[at] = corner.x(), uv.values[at + 1] = corner.y();
                        at += 2;
                    }
                material->texture.size = 1;
                material->texture.rotation = 0;
                material->texture.fit = TextureFit::Stretch;
            }
            mesh.attributes.removeIf([](const Attribute &one) { return one.name == uvName; });
            mesh.attributes << uv;
        }
        // What moves the whole stays its own, and what it is made to look like
        // goes to the pieces, which can't get that from what they hang from.
        const auto moves = [](Channel channel) { return channel == Channel::Position || channel == Channel::Rotation || channel == Channel::Scale || channel == Channel::Along; };
        look.tracks.removeIf([&](const Track &track) { return moves(track.channel); });
        look.rig.drives.removeIf([&](const RigDrive &drive) { return moves(drive.target.channel); });
        look.rig.follow = {};
        look.rig.aim = {};
        look.rig.reach = {};
        look.parent = dressed[row].id;
        look.kind = importedKind;

        SceneObject &whole = result[row];
        whole.mesh = {};
        whole.laid = nullptr, whole.evaluated = nullptr;
        whole.parts.clear();
        // The same as the pieces wear, or a file has one more that nothing does.
        whole.material = look.material;
        whole.tracks.removeIf([&](const Track &track) { return !moves(track.channel) && track.channel != Channel::Number; });
        whole.rig.drives.removeIf([&](const RigDrive &drive) { return !moves(drive.target.channel) && drive.target.channel != Channel::Number; });

        QVector<qsizetype> cornerAt;
        qsizetype corners = 0;
        for (const Face face : mesh.faces)
            cornerAt << corners, corners += face.size();
        QHash<QPair<int, int>, int> edgeAt;
        if (std::any_of(mesh.attributes.cbegin(), mesh.attributes.cend(), [](const Attribute &one) { return one.on == AttributeOn::Edge; }))
            for (const auto &[a, b] : meshEdges(mesh))
                edgeAt.insert({std::min(a, b), std::max(a, b)}, int(edgeAt.size()));
        float size = 0;
        for (const QVector3D &point : std::as_const(mesh.vertices))
            size = std::max(size, (point - mesh.vertices.first()).length());
        // Letters that are the same have one shape among them.
        QHash<QPair<qsizetype, qsizetype>, QVector<int>> like;
        for (qsizetype i = 0; i < pieces.size(); ++i) {
            SceneObject piece = look;
            piece.id = ++id;
            piece.key = QStringLiteral("%1.%2").arg(look.key).arg(i + 1);
            piece.meshId = piece.key;
            piece.name = QStringLiteral("%1 %2").arg(look.name).arg(i + 1);
            piece.mesh = pieceOf(mesh, cornerAt, edgeAt, pieces[i].faces, pieces[i].middle);
            for (int other : like.value({piece.mesh.vertices.size(), piece.mesh.faces.size()}))
                if (alike(result[other].mesh, piece.mesh, size * 2e-6f)) {
                    piece.mesh = result[other].mesh;
                    piece.meshId = result[other].meshId;
                    break;
                }
            if (piece.meshId == piece.key)
                like[{piece.mesh.vertices.size(), piece.mesh.faces.size()}] << int(result.size());
            piece.position = pieces[i].position;
            piece.rotation = pieces[i].rotation;
            piece.scale = pieces[i].scale;
            piece.tracks << pieces[i].tracks;
            std::sort(piece.tracks.begin(), piece.tracks.end(), [](const Track &a, const Track &b) { return a.channel < b.channel; });
            result << piece;
        }
    }
    return result;
}
