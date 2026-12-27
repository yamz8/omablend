#include "recipe.h"

#include <QQuaternion>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <optional>
#include <unordered_map>

#include "attributes.h"
#include "backend.h"
#include "curve.h"
#include "faceplace.h"
#include "facesteps.h"
#include "meshedit.h"
#include "meshshape.h"
#include "modelling.h"
#include "modifiers.h"

// Recipes worked out into meshes (see recipe.h).

namespace {
constexpr double furthest = 1e6; // How far from 0 anything may be.

QString quoted(const QString &text) { return '"' + text + '"'; }

// What stops a recipe, thrown from however deep and caught in makeRecipe().
struct Trouble {
    QString why;
};

struct Place {
    QVector3D at;
    QQuaternion turn; // Its own Y is up, and its Z the way it faces.
    QVector3D size{1, 1, 1};
};
struct Places {
    QVector<Place> list;
    bool closed = false; // Whether, as a path, the last goes on to the first.
};
struct Made {
    PolyMesh mesh;
    Places places;
};

// What a formula can ask of one place, point or face.
struct Each {
    double index = 0, total = 0, t = 0;
    QVector3D at, normal;
    double height = 0, up = 0; // As FaceSpot has them.

    static Each of(qsizetype index, qsizetype count) {
        Each each;
        each.index = double(index), each.total = double(count);
        each.t = count > 1 ? double(index) / double(count - 1) : 0;
        return each;
    }
    double named(const QString &name, bool *known) const {
        *known = true;
        if (name == "index") return index;
        if (name == "total") return total;
        if (name == "t") return t;
        if (name == "x") return at.x();
        if (name == "y") return at.y();
        if (name == "z") return at.z();
        if (name == "nx") return normal.x();
        if (name == "ny") return normal.y();
        if (name == "nz") return normal.z();
        if (name == "height") return height;
        if (name == "up") return up;
        *known = false;
        return 0;
    }
};

QMatrix4x4 matrixOf(const QVector3D &at, const QQuaternion &turn, const QVector3D &size) {
    QMatrix4x4 matrix;
    matrix.translate(at);
    matrix.rotate(turn);
    matrix.scale(size);
    return matrix;
}

// The turn that stands something on a surface facing this way.
QQuaternion standing(const QVector3D &normal) {
    return normal.isNull() ? QQuaternion() : QQuaternion::rotationTo(QVector3D(0, 1, 0), normal);
}

// The turn that faces something along a direction: its Z that way, its Y as
// near up as that leaves it.
QQuaternion facing(const QVector3D &direction) {
    const QVector3D z = unitVector(direction);
    if (z.isNull())
        return {};
    QVector3D x = QVector3D::crossProduct({0, 1, 0}, z);
    x = x.length() < 1e-4f ? QVector3D(1, 0, 0) : unitVector(x);
    return QQuaternion::fromAxes(x, unitVector(QVector3D::crossProduct(z, x)), z);
}

// Meshes put side by side as one, their attributes with them: 0 on what comes
// from a mesh without one.
class Together {
public:
    void add(const PolyMesh &mesh) {
        const int shift = int(m_mesh.vertices.size());
        const PolyMesh before = m_mesh.attributes.isEmpty() && mesh.attributes.isEmpty() ? PolyMesh() : m_mesh;
        m_mesh.vertices += mesh.vertices;
        QVector<int> corners;
        for (const Face face : mesh.faces) {
            corners.resize(face.size());
            std::transform(face.begin(), face.end(), corners.begin(), [shift](int v) { return v + shift; });
            m_mesh.faces << corners;
        }
        for (const Attribute &attribute : mesh.attributes) {
            Attribute *own = nullptr;
            bool taken = false;
            for (Attribute &one : m_mesh.attributes) {
                taken |= one.name == attribute.name;
                if (one.isLike(attribute))
                    own = &one;
            }
            if (!own) {
                if (taken) // Another sort of thing by that name came first.
                    continue;
                m_mesh.attributes << attribute;
                own = &m_mesh.attributes.last();
                own->values = QVector<float>(countOn(before, attribute.on) * attribute.width(), 0);
            }
            own->values += attribute.values;
        }
        for (Attribute &one : m_mesh.attributes)
            one.values.resize(countOn(m_mesh, one.on) * one.width(), 0);
    }
    const PolyMesh &mesh() const { return m_mesh; }

private:
    PolyMesh m_mesh;
};

PolyMesh placed(PolyMesh mesh, const QMatrix4x4 &matrix) {
    for (QVector3D &vertex : mesh.vertices)
        vertex = matrix.map(vertex);
    if (matrix.determinant() < 0)
        mesh = turnedOver(mesh);
    mesh.makePlain();
    return mesh;
}

QVector<QVector3D> pointNormals(const PolyMesh &mesh) {
    QVector<QVector3D> normals(mesh.vertices.size());
    for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
        const QVector3D normal = faceNormal(mesh, int(f));
        for (int v : mesh.faces.at(f))
            normals[v] += normal;
    }
    for (QVector3D &normal : normals)
        normal = unitVector(normal);
    return normals;
}

class Maker {
public:
    Maker(const Recipe &recipe, const RecipeGiven &given) : m_recipe(recipe), m_given(given), m_parts(given.parts) {
        for (const RecipeInput &input : recipe.inputs)
            if (input.kind == RecipeInput::Number)
                m_numbers.insert(input.name, input.fitted(given.numbers.value(input.name, input.value)));
        for (const RecipeNode &node : recipe.nodes)
            m_nodes.insert(node.name, &node);
    }

    const Made &made(const QString &name) {
        const auto known = m_made.find(name);
        if (known != m_made.end())
            return known->second;
        Made made;
        if (name == "base") {
            made.mesh = m_given.base;
            made.mesh.makePlain();
        } else {
            const RecipeNode *outer = std::exchange(m_node, m_nodes.value(name));
            made = make();
            checkSize(made.mesh.vertices.size(), made.mesh.faces.size());
            takeRoom(made.mesh.vertices.size() + made.mesh.faces.size() + made.places.list.size());
            for (const QVector3D &vertex : std::as_const(made.mesh.vertices))
                checkNear(vertex);
            for (const Place &place : std::as_const(made.places.list))
                checkNear(place.at);
            m_node = outer;
        }
        return m_made.emplace(name, made).first->second;
    }
    const QVector<MaterialPart> &parts() const { return m_parts; }
    qint64 work() const { return m_work; }

private:
    [[noreturn]] void fail(const QString &why) const { throw Trouble{m_node ? "node " + quoted(m_node->name) + ": " + why : why}; }

    void checkSize(qint64 vertices, qint64 faces) const {
        if (faces > maxEvaluatedFaces || vertices > maxEvaluatedVertices)
            fail(QString("it would make %1 faces, and %2 is the most").arg(faces).arg(maxEvaluatedFaces));
    }
    // Each node is within its limit, and there may be many of them.
    void takeRoom(qint64 size) {
        if ((m_work += size) > m_given.room)
            fail(QString("with it the nodes would make over %1 points and faces together, more than there is room for").arg(m_given.room));
    }
    void checkNear(const QVector3D &point) const {
        for (int axis = 0; axis < 3; ++axis)
            if (!(std::abs(point[axis]) <= furthest))
                fail("it reaches further than a million units from 0");
    }

    // Numbers.

    double named(const QString &name) {
        const auto known = m_numbers.constFind(name);
        if (known != m_numbers.constEnd())
            return *known;
        const RecipeNode *outer = std::exchange(m_node, m_nodes.value(name));
        const double value = number("value");
        m_node = outer;
        m_numbers.insert(name, value);
        return value;
    }
    bool isNumber(const QString &name) const {
        const RecipeNode *node = m_nodes.value(name);
        return node && node->kind->makes == RecipeNodeKind::Number;
    }
    double value(const Formula &formula, const char *field, const Each *each = nullptr) {
        QVarLengthArray<double, 16> values;
        for (const QString &name : formula.names()) {
            bool known = false;
            // Recipes had numbers called height long before faces did, and
            // those go first.
            const bool ours = (name == "height" || name == "up") && (m_numbers.contains(name) || isNumber(name));
            const double own = each && !ours ? each->named(name, &known) : 0;
            values << (known ? own : named(name));
        }
        const double made = formula.value(values.constData());
        if (!std::isfinite(made))
            fail(QString("%1 comes to no number%2: is something divided by 0?")
                     .arg(QLatin1String(field), each ? QString(" at index %1").arg(each->index) : QString()));
        return made;
    }
    bool has(const char *field) const { return !m_node->numbers.value(field).isEmpty(); }
    double number(const char *field, const Each *each = nullptr) { return value(m_node->numbers.value(field).value(0), field, each); }
    bool flag(const char *field) { return number(field) != 0; }
    // A count, rounded, between the two.
    int whole(const char *field, int least, int most) {
        const double made = std::round(number(field));
        if (made < least || made > most)
            fail(QString("%1 comes to %2, and it is from %3 to %4").arg(QLatin1String(field)).arg(made).arg(least).arg(most));
        return int(made);
    }
    QVector3D vector(const char *field, const Each *each = nullptr) {
        const QVector<Formula> formulas = m_node->numbers.value(field);
        if (formulas.size() == 1) {
            const float all = float(value(formulas[0], field, each));
            return {all, all, all};
        }
        return {float(value(formulas[0], field, each)), float(value(formulas[1], field, each)), float(value(formulas[2], field, each))};
    }
    QVector<QPointF> points2(const char *field) {
        QVector<QPointF> points;
        const QVector<Formula> formulas = m_node->numbers.value(field);
        for (qsizetype i = 0; i + 1 < formulas.size(); i += 2)
            points << QPointF(value(formulas[i], field), value(formulas[i + 1], field));
        return points;
    }

    // What other nodes made.

    QString linked(const char *field) const { return m_node->links.value(field).value(0); }
    const PolyMesh &mesh(const char *field) { return made(linked(field)).mesh; }
    const Places &places(const char *field) { return made(linked(field)).places; }
    bool isPlaces(const QString &name) const {
        const RecipeNode *node = m_nodes.value(name);
        if (!node)
            return false;
        return node->kind->makes == RecipeNodeKind::Same ? isPlaces(node->links.value("of").value(0)) : node->kind->makes == RecipeNodeKind::Places;
    }
    const RecipeObject &object() const {
        const QString name = linked("input");
        const auto found = m_given.objects.constFind(name);
        if (found == m_given.objects.constEnd())
            fail(QString("no object is given for %1").arg(quoted(name)));
        return *found;
    }

    PolyMesh shaped(const ShapeResult &result) const {
        if (!result.ok())
            fail(result.error);
        return result.mesh;
    }

    Made make() {
        const QString kind = m_node->kind->name;
        Made made;
        if (kind == "object")
            made.mesh = placed(object().mesh, object().into);
        else if (meshKinds().contains(kind))
            made.mesh = placed(makePrimitive(kind), matrixOf(vector("at"), {}, vector("size")));
        else if (kind == "lathe")
            made.mesh = shaped(lathe(points2("profile"), whole("segments", 3, maxLatheSegments), float(number("degrees"))));
        else if (kind == "extrude")
            made.mesh = shaped(extrudeProfile(points2("outline"), {}, float(number("depth"))));
        else if (kind == "sweep")
            made.mesh = swept();
        else if (kind == "curve")
            made.places = curved();
        else if (kind == "places")
            made.places = placesByFormula();
        else if (kind == "grid")
            made.places = grid();
        else if (kind == "circle")
            made.places = circle();
        else if (kind == "path")
            made.places = path();
        else if (kind == "spread")
            made.places = spread();
        else if (kind == "scatter")
            made.places = scatter();
        else if (kind == "corners") {
            const PolyMesh of = mesh("of");
            const QVector<QVector3D> normals = pointNormals(of);
            checkPlaces(of.vertices.size());
            for (qsizetype v = 0; v < of.vertices.size(); ++v)
                made.places.list << Place{of.vertices[v], standing(normals[v]), {1, 1, 1}};
        } else if (kind == "middles") {
            const PolyMesh of = mesh("of");
            checkPlaces(of.faces.size());
            for (int f = 0; f < of.faces.size(); ++f)
                made.places.list << Place{faceCenter(of, f), standing(faceNormal(of, f)), {1, 1, 1}};
        } else if (kind == "copy")
            made.mesh = copies();
        else if (kind == "paint")
            made.mesh = painted();
        else if (kind == "join") {
            Together all;
            qint64 vertices = 0, faces = 0;
            for (const QString &name : m_node->links.value("of")) {
                const PolyMesh &one = this->made(name).mesh;
                checkSize(vertices += one.vertices.size(), faces += one.faces.size());
                all.add(one);
            }
            made.mesh = all.mesh();
        } else if (kind == "boolean")
            made.mesh = combinedShapes();
        else if (kind == "move") {
            const QMatrix4x4 matrix = matrixOf(vector("by"), QQuaternion::fromEulerAngles(vector("turn")), vector("size"));
            if (!isPlaces(linked("of"))) {
                made.mesh = placed(mesh("of"), matrix);
            } else {
                made.places = places("of");
                const QQuaternion turn = QQuaternion::fromEulerAngles(vector("turn"));
                for (Place &place : made.places.list) {
                    place.at = matrix.map(place.at);
                    place.turn = turn * place.turn;
                    place.size *= vector("size");
                }
            }
        } else if (kind == "parts")
            made.mesh = parted();
        else if (kind == "shift")
            made = shifted();
        else if (kind == "keep")
            made = kept();
        else if (kind == "mirror") {
            Modifier mirror;
            for (int axis = 0; axis < 3; ++axis)
                mirror.axes[axis] = axis == whole("axis", 0, 2);
            made.mesh = modified(mesh("of"), mirror);
        } else if (kind == "raise")
            made.mesh = raised();
        else if (kind == "divide")
            made.mesh = divided();
        else if (kind == "bevel") {
            SceneObject whole;
            whole.mesh = mesh("of");
            whole.scale = {1, 1, 1};
            const float width = float(number("width"));
            const int segments = this->whole("segments", 1, maxBevelSegments);
            const QSet<MeshEdge> edges = sharpEdges(whole, float(number("angle")));
            made.mesh = width <= 0 || edges.isEmpty() ? whole.mesh : shaped(bevelEdges(whole.mesh, edges, width, segments));
        } else if (kind == "subdivide") {
            Modifier smooth;
            smooth.type = Modifier::Subdivision;
            smooth.levels = whole("levels", 0, maxSubdivisionLevel);
            made.mesh = smooth.levels == 0 ? mesh("of") : modified(mesh("of"), smooth);
        } else if (kind == "choose") {
            const bool first = number("when") != 0;
            if (first || !linked("else").isEmpty())
                made = this->made(linked(first ? "of" : "else"));
        }
        return made;
    }

    PolyMesh modified(const PolyMesh &mesh, const Modifier &modifier) {
        bool cut = false;
        const PolyMesh made = applyModifiers(mesh, {modifier}, {1, 1, 1}, &cut);
        if (cut)
            fail(QString("it would make more than %1 faces").arg(maxEvaluatedFaces));
        return made;
    }

    void checkPlaces(qint64 count) const {
        if (count > Recipe::maxPlaces)
            fail(QString("it would make %1 places, and %2 is the most").arg(count).arg(Recipe::maxPlaces));
    }

    Places placesByFormula() {
        Places made;
        const int count = whole("count", 0, Recipe::maxPlaces);
        made.closed = flag("closed");
        made.list.reserve(count);
        for (int i = 0; i < count; ++i) {
            const Each each = Each::of(i, count);
            made.list << Place{vector("at", &each), QQuaternion::fromEulerAngles(vector("turn", &each)), vector("size", &each)};
        }
        return made;
    }

    Places grid() {
        Places made;
        const QVector3D asked = vector("count"), step = vector("step");
        qint64 count[3], all = 1;
        for (int axis = 0; axis < 3; ++axis) {
            count[axis] = qint64(std::round(qBound(0.f, asked[axis], float(Recipe::maxPlaces))));
            all *= count[axis];
            checkPlaces(all);
        }
        QVector3D first;
        if (flag("centered"))
            for (int axis = 0; axis < 3; ++axis)
                first[axis] = -step[axis] * float(count[axis] - 1) / 2;
        for (int y = 0; y < count[1]; ++y)
            for (int z = 0; z < count[2]; ++z)
                for (int x = 0; x < count[0]; ++x)
                    made.list << Place{first + QVector3D(x, y, z) * step, {}, {1, 1, 1}};
        return made;
    }

    Places circle() {
        Places made;
        const int count = whole("count", 0, Recipe::maxPlaces);
        const double degrees = number("degrees"), from = number("from"), radius = number("radius");
        // All the way round, the last is a step short of the first.
        made.closed = std::abs(degrees) >= 360;
        const double step = degrees / std::max(made.closed ? count : count - 1, 1);
        for (int i = 0; i < count; ++i) {
            const double angle = from + step * i, radians = qDegreesToRadians(angle);
            made.list << Place{QVector3D(float(radius * std::sin(radians)), 0, float(radius * std::cos(radians))),
                               QQuaternion::fromAxisAndAngle(0, 1, 0, float(angle)), {1, 1, 1}};
        }
        return made;
    }

    // Places through these points, each turned along the path there.
    static Places along(const QVector<QVector3D> &points, bool closed) {
        Places made;
        made.closed = closed;
        const qsizetype count = points.size();
        for (qsizetype i = 0; i < count; ++i) {
            const QVector3D before = points[i > 0 ? i - 1 : closed ? count - 1 : 0];
            const QVector3D after = points[i + 1 < count ? i + 1 : closed ? 0 : count - 1];
            made.list << Place{points[i], facing(unitVector(points[i] - before) + unitVector(after - points[i])), {1, 1, 1}};
        }
        return made;
    }
    Places alongCurve(const Curve &curve, const QMatrix4x4 &into = {}) {
        if (curve.points.size() < 2)
            fail("a path needs two points or more");
        QVector<QVector3D> points;
        for (const QVector3D &point : curvePath(curve).places)
            points << into.map(point);
        if (curve.closed && points.size() > 1 && (points.first() - points.last()).length() < 1e-6f)
            points.removeLast();
        return along(points, curve.closed);
    }
    Places path() {
        Curve curve;
        curve.closed = flag("closed");
        curve.steps = whole("steps", 1, Curve::maxSteps);
        const bool smooth = flag("smooth");
        const QVector<Formula> formulas = m_node->numbers.value("points");
        for (qsizetype i = 0; i + 2 < formulas.size(); i += 3) {
            CurvePoint point;
            point.at = {float(value(formulas[i], "points")), float(value(formulas[i + 1], "points")), float(value(formulas[i + 2], "points"))};
            point.handles = smooth ? CurvePoint::Smooth : CurvePoint::Corner;
            curve.points << point;
        }
        return alongCurve(curve);
    }
    Places curved() {
        const RecipeObject &from = object();
        if (!from.mesh.curve)
            fail(QString("the object given for %1 isn't made from a curve").arg(quoted(linked("input"))));
        return alongCurve(*from.mesh.curve, from.into);
    }

    Places spread() {
        const Places &path = places("along");
        if (has("count") == has("every"))
            fail("give \"count\" or \"every\", one of the two");
        QVector<QVector3D> points;
        for (const Place &place : path.list)
            points << place.at;
        if (path.closed && points.size() > 1)
            points << points.first();
        QVector<double> reached{0};
        for (qsizetype i = 1; i < points.size(); ++i)
            reached << reached.last() + double((points[i] - points[i - 1]).length());
        const double length = reached.last();
        if (points.size() < 2 || length <= 0)
            fail("the path has no length");
        qint64 count;
        if (has("every")) {
            const double every = number("every");
            if (every <= 0)
                fail("every is how far apart they are, so it is more than 0");
            checkPlaces(qint64(std::min(length / every, 1e15)) + 1);
            // A hair more than a whole number of steps is that many.
            count = std::max<qint64>(1, qint64(std::ceil(length / every - 1e-4))) + (path.closed ? 0 : 1);
        } else {
            count = whole("count", 0, Recipe::maxPlaces);
        }
        const bool upright = flag("upright");
        Places made;
        made.closed = path.closed;
        qsizetype piece = 1;
        for (qint64 i = 0; i < count; ++i) {
            const double at = count == 1 && !path.closed ? length / 2 : length * double(i) / double(path.closed ? count : count - 1);
            while (piece < points.size() - 1 && reached[piece] < at)
                ++piece;
            const double span = reached[piece] - reached[piece - 1];
            QVector3D along = points[piece] - points[piece - 1];
            const QVector3D where = points[piece - 1] + along * float(span > 0 ? qBound(0.0, (at - reached[piece - 1]) / span, 1.0) : 0);
            if (upright)
                along.setY(0);
            made.list << Place{where, facing(along), {1, 1, 1}};
        }
        return made;
    }

    Places scatter() {
        const PolyMesh on = mesh("on");
        const int count = whole("count", 0, Recipe::maxPlaces);
        const double seed = number("seed"), apart = number("apart");
        const bool upright = flag("upright");
        struct Piece {
            QVector3D a, b, c, normal;
        };
        std::vector<Piece> pieces;
        std::vector<double> reached;
        double area = 0;
        for (int f = 0; f < on.faces.size(); ++f) {
            const QVector3D normal = faceNormal(on, f);
            for (const auto &corners : faceTriangles(on, f)) {
                const Piece piece{on.vertices[corners[0]], on.vertices[corners[1]], on.vertices[corners[2]], normal};
                const double own = double(QVector3D::crossProduct(piece.b - piece.a, piece.c - piece.a).length()) / 2;
                if (own <= 0)
                    continue;
                pieces.push_back(piece);
                reached.push_back(area += own);
            }
        }
        Places made;
        if (pieces.empty())
            return made;
        // The same random numbers formulas have, so a seed means one thing.
        static const Formula random = [] {
            Formula formula;
            QString why;
            Formula::read("random(a, b, c)", &formula, &why);
            return formula;
        }();
        // Those already there, by the box they are in, a box being as wide as
        // two must be apart.
        std::unordered_map<quint64, std::vector<QVector3D>> near;
        const auto box = [&](const QVector3D &at, int x, int y, int z) {
            const auto part = [&](float value, int step) { return quint64(qint64(std::floor(double(value) / apart)) + step) & 0x1fffff; };
            return part(at.x(), x) << 42 | part(at.y(), y) << 21 | part(at.z(), z);
        };
        const auto crowded = [&](const QVector3D &at) {
            for (int x = -1; x <= 1; ++x)
                for (int y = -1; y <= 1; ++y)
                    for (int z = -1; z <= 1; ++z)
                        if (const auto found = near.find(box(at, x, y, z)); found != near.end())
                            for (const QVector3D &other : found->second)
                                if (double((other - at).length()) < apart)
                                    return true;
            return false;
        };
        const qint64 tries = apart > 0 ? qint64(count) * 30 : count;
        for (qint64 i = 0; i < tries && made.list.size() < count; ++i) {
            const auto pick = [&](int which) {
                const double given[3] = {double(i), seed, double(which)};
                return random.value(given);
            };
            const size_t chosen = std::min(size_t(std::upper_bound(reached.begin(), reached.end(), pick(0) * area) - reached.begin()), pieces.size() - 1);
            const Piece &piece = pieces[chosen];
            const float r = float(std::sqrt(pick(1))), s = float(pick(2));
            Each each;
            each.at = piece.a * (1 - r) + piece.b * (r * (1 - s)) + piece.c * (r * s);
            each.normal = piece.normal;
            if (number("where", &each) == 0 || (apart > 0 && crowded(each.at)))
                continue;
            if (apart > 0)
                near[box(each.at, 0, 0, 0)].push_back(each.at);
            made.list << Place{each.at, upright ? QQuaternion() : standing(each.normal), {1, 1, 1}};
        }
        return made;
    }

    PolyMesh swept() {
        const Places &path = places("along");
        QVector<QVector3D> points;
        SweepOptions options;
        options.closed = path.closed;
        options.twist = float(number("twist"));
        for (qsizetype i = 0; i < path.list.size(); ++i) {
            // Two in one place are one: there is no way from one to the other.
            if (!points.isEmpty() && (points.last() - path.list[i].at).length() < 1e-6f)
                continue;
            const Each each = Each::of(i, path.list.size());
            points << path.list[i].at;
            options.scales << float(number("size", &each));
        }
        if (points.size() < 2)
            fail("the path needs two places or more");
        QVector<QPointF> profile = points2("profile");
        if (profile.isEmpty()) {
            const int sides = whole("sides", Curve::minSides, Curve::maxSides);
            const double radius = number("radius");
            if (radius <= 0)
                fail("radius is more than 0");
            for (int i = 0; i < sides; ++i)
                profile << QPointF(radius * std::cos(2 * M_PI * i / sides), radius * std::sin(2 * M_PI * i / sides));
        }
        checkSize(points.size() * profile.size(), points.size() * profile.size());
        return shaped(sweep(profile, points, options));
    }

    // Which part each vertex is of, from 0 in their order, and how many there are.
    // What hangs together is one, and all that is of one letter, as an i and its dot.
    static QVector<int> partsOf(const PolyMesh &mesh, const QString &by, int *count) {
        QVector<int> root(mesh.vertices.size());
        std::iota(root.begin(), root.end(), 0);
        const auto find = [&](int v) {
            while (root[v] != v)
                v = root[v] = root[root[v]];
            return v;
        };
        const Attribute *mark = by.isEmpty() ? nullptr : attributeNamed(mesh, by);
        if (mark && (mark->on != AttributeOn::Face || mark->type != AttributeType::Whole))
            mark = nullptr;
        QHash<int, int> first; // A vertex of each letter.
        QVector<int> marked(mesh.vertices.size(), 0);
        for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
            const Face face = mesh.faces.at(f);
            const int number = mark ? int(mark->values.value(f)) : 0;
            int with = *face.begin();
            if (number > 0) {
                if (const auto known = first.constFind(number); known != first.constEnd())
                    with = *known;
                else
                    first.insert(number, with);
            }
            for (int v : face) {
                root[find(v)] = find(with);
                if (number > 0)
                    marked[v] = number;
            }
        }
        // Letters go in the order they are read, and pieces as they come in the
        // mesh, after any letters.
        QHash<int, int> numbered;
        QVector<std::pair<int, int>> order;
        for (int v = 0; v < root.size(); ++v)
            if (const int at = find(v); !numbered.contains(at)) {
                numbered.insert(at, int(order.size()));
                order << std::pair{marked[v] > 0 ? marked[v] : std::numeric_limits<int>::max(), int(order.size())};
            }
        QVector<std::pair<int, int>> sorted = order;
        std::sort(sorted.begin(), sorted.end());
        QVector<int> place(order.size());
        for (int i = 0; i < sorted.size(); ++i)
            place[sorted[i].second] = i;
        QVector<int> parts(root.size());
        for (int v = 0; v < root.size(); ++v)
            parts[v] = place[numbered.value(find(v))];
        *count = int(order.size());
        return parts;
    }

    PolyMesh parted() {
        PolyMesh of = mesh("of");
        of.makePlain();
        static const QString marks[] = {QStringLiteral("letter"), QStringLiteral("word"), QStringLiteral("line"), QString()};
        int count = 0;
        const QVector<int> part = partsOf(of, marks[whole("by", 0, 3)], &count);
        const bool bottom = whole("about", 0, 1) == 1;
        struct Box {
            QVector3D least{float(furthest), float(furthest), float(furthest)}, most = -least;
        };
        QVector<Box> boxes(count);
        for (qsizetype v = 0; v < part.size(); ++v)
            for (int axis = 0; axis < 3; ++axis) {
                boxes[part[v]].least[axis] = std::min(boxes[part[v]].least[axis], of.vertices[v][axis]);
                boxes[part[v]].most[axis] = std::max(boxes[part[v]].most[axis], of.vertices[v][axis]);
            }
        QVector<QMatrix4x4> matrices(count);
        QVector<char> gone(count, 0), over(count, 0);
        for (int i = 0; i < count; ++i) {
            Each each = Each::of(i, count);
            each.at = (boxes[i].least + boxes[i].most) / 2;
            const QVector3D size = vector("size", &each);
            gone[i] = size.x() == 0 || size.y() == 0 || size.z() == 0;
            over[i] = size.x() * size.y() * size.z() < 0;
            QVector3D about = each.at;
            if (bottom)
                about.setY(boxes[i].least.y());
            matrices[i] = matrixOf(about + vector("move", &each), QQuaternion::fromEulerAngles(vector("turn", &each)), size);
            matrices[i].translate(-about);
        }
        for (qsizetype v = 0; v < part.size(); ++v)
            of.vertices[v] = matrices[part[v]].map(of.vertices[v]);
        const bool anyOver = over.contains(1), anyGone = gone.contains(1);
        if (!anyOver && !anyGone)
            return of;
        // Those of no size are left out, and those turned inside out by a size
        // below 0 have their faces turned back.
        const auto only = [&](const auto &stays) {
            QSet<int> go;
            for (int f = 0; f < of.faces.size(); ++f)
                if (!stays(part[*of.faces.at(f).begin()]))
                    go.insert(f);
            return go.isEmpty() ? of : deleteFaces(of, go);
        };
        if (!anyOver)
            return only([&](int i) { return !gone[i]; });
        Together all;
        all.add(only([&](int i) { return !gone[i] && !over[i]; }));
        all.add(turnedOver(only([&](int i) { return !gone[i] && over[i]; })));
        return all.mesh();
    }

    PolyMesh copies() {
        const Places on = places("on");
        QVector<PolyMesh> shapes;
        for (const QString &name : m_node->links.value("of"))
            shapes << made(name).mesh;
        const bool upright = flag("upright");
        struct Copy {
            qsizetype shape;
            QMatrix4x4 matrix;
        };
        QVector<Copy> all;
        qint64 vertices = 0, faces = 0;
        for (qsizetype i = 0; i < on.list.size(); ++i) {
            const Place &place = on.list[i];
            Each each = Each::of(i, on.list.size());
            each.at = place.at;
            const QVector3D size = place.size * vector("size", &each);
            if (size.x() == 0 || size.y() == 0 || size.z() == 0)
                continue;
            const double pick = std::floor(number("pick", &each));
            const qsizetype shape = qsizetype(pick - shapes.size() * std::floor(pick / shapes.size()));
            const QQuaternion own = upright ? QQuaternion() : place.turn;
            all << Copy{shape, matrixOf(place.at + own.rotatedVector(vector("move", &each)), own * QQuaternion::fromEulerAngles(vector("turn", &each)), size)};
            vertices += shapes[shape].vertices.size();
            faces += shapes[shape].faces.size();
        }
        checkSize(vertices, faces);
        // Counted first, and put in arrays made large enough, as adding a
        // thousand one by one would copy the first of them a thousand times.
        if (std::any_of(shapes.cbegin(), shapes.cend(), [](const PolyMesh &shape) { return !shape.attributes.isEmpty(); })) {
            QVector<PolyMesh> made;
            for (const Copy &copy : std::as_const(all))
                made << placed(shapes[copy.shape], copy.matrix);
            // Two by two, for the same reason.
            while (made.size() > 1) {
                QVector<PolyMesh> half;
                for (qsizetype i = 0; i < made.size(); i += 2) {
                    Together pair;
                    pair.add(made[i]);
                    if (i + 1 < made.size())
                        pair.add(made[i + 1]);
                    half << pair.mesh();
                }
                made = half;
            }
            return made.isEmpty() ? PolyMesh() : made.first();
        }
        PolyMesh made;
        made.vertices.reserve(vertices);
        made.faces.reserve(faces);
        QVector<int> corners;
        for (const Copy &copy : std::as_const(all)) {
            const PolyMesh &shape = std::as_const(shapes)[copy.shape];
            const int shift = int(made.vertices.size());
            for (const QVector3D &vertex : shape.vertices)
                made.vertices << copy.matrix.map(vertex);
            const bool over = copy.matrix.determinant() < 0;
            for (const Face face : shape.faces) {
                corners.resize(face.size());
                for (qsizetype c = 0; c < face.size(); ++c)
                    corners[over ? face.size() - 1 - c : c] = face[c] + shift;
                made.faces << corners;
            }
        }
        return made;
    }

    PolyMesh combinedShapes() {
        static const BooleanKind kinds[] = {BooleanKind::Difference, BooleanKind::Union, BooleanKind::Intersection};
        PolyMesh solid = mesh("of");
        Modifier modifier;
        modifier.type = Modifier::Boolean;
        modifier.how = kinds[whole("how", 0, 2)];
        for (const QString &name : m_node->links.value("with")) {
            modifier.with = name;
            const PolyMesh &other = made(name).mesh;
            // Nothing takes nothing away and adds nothing.
            if (other.isEmpty() && modifier.how != BooleanKind::Intersection)
                continue;
            QVector<ModifierTrouble> troubles;
            qint64 work = 0;
            solid = applyModifiers(solid, {modifier}, {1, 1, 1}, nullptr, nullptr, {ModifierPiece{name, name, other, {}}}, &troubles, nullptr, nullptr, {}, nullptr, &work);
            takeRoom(work);
            // A hole that falls beside the solid leaves it whole.
            if (troubles.value(0) != ModifierTrouble::None && troubles.value(0) != ModifierTrouble::Missed)
                fail(troubleText(troubles.value(0), name));
        }
        return solid;
    }

    Made shifted() {
        Made made = this->made(linked("of"));
        if (isPlaces(linked("of"))) {
            for (qsizetype i = 0; i < made.places.list.size(); ++i) {
                Place &place = made.places.list[i];
                Each each = Each::of(i, made.places.list.size());
                each.at = place.at;
                each.normal = place.turn.rotatedVector({0, 1, 0});
                place.at += vector("by", &each);
            }
            return made;
        }
        const QVector<QVector3D> normals = pointNormals(made.mesh);
        for (qsizetype v = 0; v < made.mesh.vertices.size(); ++v) {
            Each each = Each::of(v, made.mesh.vertices.size());
            each.at = std::as_const(made.mesh.vertices)[v];
            each.normal = normals[v];
            made.mesh.vertices[v] += vector("by", &each);
        }
        return made;
    }

    // The faces of the mesh where the formula isn't 0, and that are in or near
    // the shapes the node names, if it does.
    QSet<int> facesWhere(const PolyMesh &mesh) {
        FaceRule rule;
        rule.where = [this](const FaceSpot &spot) {
            Each each = Each::of(int(spot.index), int(spot.total));
            each.at = spot.at, each.normal = spot.normal;
            each.height = spot.height, each.up = spot.up;
            return number("where", &each) != 0;
        };
        std::optional<ShapeNear> inside, near;
        if (const QString name = linked("inside"); !name.isEmpty()) {
            inside.emplace(this->made(name).mesh, QMatrix4x4());
            if (!inside->isEmpty() && !inside->closed())
                fail("inside: " + quoted(name) + " is open, so it has no inside: use near, or close it");
            rule.inside = &*inside;
        }
        if (const QString name = linked("near"); !name.isEmpty()) {
            if (!has("within"))
                fail("near needs within, how far from it");
            near.emplace(this->made(name).mesh, QMatrix4x4());
            rule.near = &*near;
            rule.distance = float(number("within"));
        } else if (has("within")) {
            fail("within is how far from near: name a shape with near");
        }
        return ::facesWhere(faceSpots(mesh), rule);
    }

    Made kept() {
        Made made = this->made(linked("of"));
        if (!isPlaces(linked("of"))) {
            const QSet<int> stay = facesWhere(made.mesh);
            QSet<int> go;
            for (int f = 0; f < made.mesh.faces.size(); ++f)
                if (!stay.contains(f))
                    go.insert(f);
            if (!go.isEmpty())
                made.mesh = deleteFaces(made.mesh, go);
            return made;
        }
        if (!linked("inside").isEmpty() || !linked("near").isEmpty())
            fail("inside and near are for the faces of a mesh, and these are places");
        QVector<Place> stay;
        float low = std::numeric_limits<float>::infinity(), high = -low;
        for (const Place &place : std::as_const(made.places.list))
            low = std::min(low, place.at.y()), high = std::max(high, place.at.y());
        for (qsizetype i = 0; i < made.places.list.size(); ++i) {
            const Place &place = std::as_const(made.places.list)[i];
            Each each = Each::of(i, made.places.list.size());
            each.at = place.at;
            each.normal = place.turn.rotatedVector({0, 1, 0});
            each.up = each.normal.y(), each.height = high > low ? (place.at.y() - low) / (high - low) : 0;
            if (number("where", &each) != 0)
                stay << place;
        }
        if (stay.size() != made.places.list.size())
            made.places.closed = false;
        made.places.list = stay;
        return made;
    }

    PolyMesh painted() {
        PolyMesh after = mesh("of");
        const QSet<int> chosen = facesWhere(after);
        putMaterial(&after, chosen);
        return after;
    }
    // Has the faces wear the material the node names.
    void putMaterial(PolyMesh *mesh, const QSet<int> &chosen) {
        const QString name = linked("material");
        int part = partNamed(m_parts, name);
        if (part < 0) {
            for (const MaterialPart &one : m_recipe.materials)
                if (one.name == name)
                    m_parts << one;
            part = int(m_parts.size()) - 1;
        }
        setPartOfFaces(mesh, QVector<int>(chosen.begin(), chosen.end()), part + 1);
    }

    PolyMesh raised() {
        const PolyMesh before = mesh("of");
        const QSet<int> chosen = facesWhere(before);
        const float inset = float(number("inset")), amount = float(number("amount"));
        PolyMesh after = shaped(raiseEach(before, chosen, inset, amount, number("straight") != 0));
        checkSize(after.vertices.size(), after.faces.size());
        // They keep their numbers, so what is round them stays as it was.
        if (!linked("material").isEmpty())
            putMaterial(&after, chosen);
        return after;
    }

    PolyMesh divided() {
        const PolyMesh before = mesh("of");
        FaceGrid grid;
        grid.across = whole("across", 1, FaceGrid::most), grid.up = whole("up", 1, FaceGrid::most);
        if (has("size"))
            grid.size = float(number("size"));
        if (grid.size < 0)
            fail("size is above 0, or left out");
        int left = 0;
        return shaped(divideFaces(before, facesWhere(before), grid, {}, maxEvaluatedFaces, &left));
    }

    const Recipe &m_recipe;
    const RecipeGiven &m_given;
    QVector<MaterialPart> m_parts;
    const RecipeNode *m_node = nullptr;
    qint64 m_work = 0;
    QHash<QString, const RecipeNode *> m_nodes;
    QHash<QString, double> m_numbers;
    // Of the standard library, as what it holds stays where it is when more
    // is added, and a node reads what others made while they are being made.
    std::unordered_map<QString, Made> m_made;
};
} // namespace

RecipeMade makeRecipe(const Recipe &recipe, const RecipeGiven &given, const QString &shows) {
    RecipeMade result;
    const QString name = shows.isEmpty() ? recipe.result : shows;
    if (!recipe.shapes().contains(name)) {
        result.trouble = "the recipe has no node " + quoted(name) + " that makes a mesh";
        return result;
    }
    std::optional<Maker> maker;
    try {
        maker.emplace(recipe, given);
        result.mesh = maker->made(name).mesh;
        result.parts = maker->parts();
        result.mesh.makePlain();
        result.nothing = result.mesh.isEmpty();
        if (result.nothing)
            result.trouble = "it makes nothing at all";
    } catch (const Trouble &trouble) {
        result.mesh = {};
        result.trouble = trouble.why;
    }
    result.work = maker ? maker->work() : 0;
    return result;
}
