#include "usdimport.h"

#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>
#include <vector>

#include "attributes.h"
#include "depthoffield.h"
#include "gltfimport.h"
#include "importimages.h"
#include "importparts.h"
#include "leftout.h"
#include "lights.h"
#include "materiallayers.h"
#include "meshedit.h"
#include "shownscene.h"
#include "texcoords.h"
#include "usdscene.h"

namespace {
// Corners and vertices gone through in all.
constexpr qint64 maxElements = 8 * maxGltfFaces;
// Prims looked at, those shown over and over counted each time.
constexpr qint64 maxVisits = 400 * 1000;
// Steps of transforms worked out for keys.
constexpr qint64 maxMoves = 20 * 1000 * 1000;
// Transforms kept, of all prims, which is a third of a kilobyte each.
constexpr qint64 maxOps = 1000 * 1000;
constexpr int mostAttributes = 64;
// As much of a name as is kept.
constexpr int longestName = 1000;

QString shortName(const QByteArray &text) { return QString::fromUtf8(text.left(longestName)); }

double within(double value, double least, double most, double otherwise) {
    return std::isfinite(value) ? std::clamp(value, least, most) : otherwise;
}

Place scaledBy(double x, double y, double z) {
    Place out;
    out.m[0][0] = x, out.m[1][1] = y, out.m[2][2] = z;
    return out;
}
Place movedBy(double x, double y, double z) {
    Place out;
    out.at[0] = x, out.at[1] = y, out.at[2] = z;
    return out;
}
Place turnedAbout(int axis, double degrees) {
    Place out;
    const double c = std::cos(qDegreesToRadians(degrees)), s = std::sin(qDegreesToRadians(degrees));
    const int a = (axis + 1) % 3, b = (axis + 2) % 3;
    out.m[a][a] = c, out.m[a][b] = -s, out.m[b][a] = s, out.m[b][b] = c;
    return out;
}
// The real part first.
Place turnedBy(double w, double x, double y, double z) {
    const double length = std::sqrt(w * w + x * x + y * y + z * z);
    if (!(length > 0) || !std::isfinite(length))
        return {};
    w /= length, x /= length, y /= length, z /= length;
    return {{{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
             {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
             {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}},
            {0, 0, 0}};
}
// The same place with its shape that many times larger.
Place enlarged(Place place, double times) {
    for (auto &row : place.m)
        for (double &part : row)
            part *= times;
    return place;
}
double volumeOf(const Place &p) {
    return p.m[0][0] * (p.m[1][1] * p.m[2][2] - p.m[1][2] * p.m[2][1]) - p.m[0][1] * (p.m[1][0] * p.m[2][2] - p.m[1][2] * p.m[2][0])
        + p.m[0][2] * (p.m[1][0] * p.m[2][1] - p.m[1][1] * p.m[2][0]);
}
// The way back from a place, or false for one that squashes something flat.
bool inverse(const Place &p, Place *out) {
    const double volume = volumeOf(p);
    if (!(std::abs(volume) > 1e-30) || !std::isfinite(volume))
        return false;
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            const int a = (c + 1) % 3, b = (c + 2) % 3, d = (r + 1) % 3, e = (r + 2) % 3;
            out->m[r][c] = (p.m[a][d] * p.m[b][e] - p.m[a][e] * p.m[b][d]) / volume;
        }
    for (int r = 0; r < 3; ++r)
        out->at[r] = -(out->m[r][0] * p.at[0] + out->m[r][1] * p.at[1] + out->m[r][2] * p.at[2]);
    return true;
}
double lengthOf(const Place &place, int axis) {
    return std::sqrt(place.m[0][axis] * place.m[0][axis] + place.m[1][axis] * place.m[1][axis] + place.m[2][axis] * place.m[2][axis]);
}

// One xformOp, at rest and over time.
struct Op {
    enum Kind { Translate, Scale, Turn, Orient, Matrix, Fixed };
    Kind kind = Translate;
    int axes[3] = {0, 1, 2}; // The first turned about first; or -1 for no more.
    bool inverted = false;
    int width = 3;
    std::array<double, 16> rest{};
    QVector<double> times;
    QVector<double> values; // `width` for each time.
    Place fixed;

    Place placeOf(const double *v) const {
        switch (kind) {
        case Translate: {
            double move[3] = {0, 0, 0};
            for (int i = 0; i < 3 && axes[i] >= 0; ++i)
                move[axes[i]] = v[i];
            return movedBy(move[0], move[1], move[2]);
        }
        case Scale: {
            double size[3] = {1, 1, 1};
            for (int i = 0; i < 3 && axes[i] >= 0; ++i)
                size[axes[i]] = v[i];
            return scaledBy(size[0], size[1], size[2]);
        }
        case Turn: {
            Place out;
            // "rotateXYZ" gives its angles as X, Y and Z whatever the order.
            for (int i = 0; i < 3 && axes[i] >= 0; ++i)
                out = turnedAbout(axes[i], v[width == 1 ? 0 : axes[i]]) * out;
            return out;
        }
        case Orient: return turnedBy(v[0], v[1], v[2], v[3]);
        case Matrix: {
            // USD's work on rows, so they lie on their side here.
            Place out;
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c)
                    out.m[r][c] = v[4 * c + r];
                out.at[r] = v[12 + r];
            }
            return out;
        }
        case Fixed: return fixed;
        }
        return {};
    }
    Place turnedRound(const Place &place) const {
        Place back;
        return !inverted ? place : inverse(place, &back) ? back : Place();
    }
    Place atRest() const { return turnedRound(placeOf(rest.data())); }
    // The value between two samples lies on the way from one to the other.
    Place at(double time) const {
        if (times.size() < 2)
            return atRest();
        const auto after = std::upper_bound(times.cbegin(), times.cend(), time);
        if (after == times.cbegin())
            return turnedRound(placeOf(values.constData()));
        const qsizetype before = after - times.cbegin() - 1;
        const double *a = values.constData() + before * width;
        if (after == times.cend() || time == times[before])
            return turnedRound(placeOf(a));
        const double *b = a + width;
        const double share = (time - times[before]) / (*after - times[before]);
        std::array<double, 16> mixed{};
        if (kind == Orient) {
            double dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3], side = dot < 0 ? -1 : 1;
            const double angle = std::acos(std::min(1.0, std::abs(dot) / std::max(1e-30, std::sqrt((a[0] * a[0] + a[1] * a[1] + a[2] * a[2] + a[3] * a[3]) * (b[0] * b[0] + b[1] * b[1] + b[2] * b[2] + b[3] * b[3])))));
            const double whole = std::sin(angle), near = whole > 1e-6 ? std::sin((1 - share) * angle) / whole : 1 - share,
                         far = whole > 1e-6 ? std::sin(share * angle) / whole : share;
            for (int i = 0; i < 4; ++i)
                mixed[size_t(i)] = near * a[i] + side * far * b[i];
        } else {
            for (int i = 0; i < width; ++i)
                mixed[size_t(i)] = a[i] + (b[i] - a[i]) * share;
        }
        return turnedRound(placeOf(mixed.data()));
    }
};

// Where a prim is under another: each has the one above it, and those that
// don't move anything have none of their own.
struct Link {
    int above = -1;
    QVector<Op> ops; // The outermost first.
    bool moves = false;      // Itself, or by one above it.
    Vector signs{1, 1, 1};
    Place rest; // In the world.
};

// Something to make an object of.
struct Item {
    int prim = 0;
    int link = 0;
    int above = -1; // The item it is parented to.
    bool hidden = false;
    QString name;
    int material = -1; // The prim of what it is made of, but for its parts.
};

// How an image is laid by one of a mesh's texture coordinates.
struct Laying {
    QByteArray set = "st";
    double m[2][3] = {{1, 0, 0}, {0, 1, 0}};
    bool repeats[2] = {true, true};

    bool isLike(const Laying &other) const { return set == other.set && std::equal(&m[0][0], &m[0][0] + 6, &other.m[0][0]); }
    void lay(double *u, double *v) const {
        const double x = *u, y = *v;
        *u = m[0][0] * x + m[0][1] * y + m[0][2];
        *v = m[1][0] * x + m[1][1] * y + m[1][2];
    }
};

struct Surface {
    QString name;
    QColor color = SceneObject().color;
    SurfaceMaterial material;
    Laying laying;
};

struct Model {
    SceneObject object;
    bool crowded = false;
};

class Reader {
public:
    Reader(const QString &path, qint64 limit) : m_info(path), m_limit(limit), m_scene(path, limit) {}

    bool read(const QString &path);
    QVector<SceneObject> objects;
    int droppedFaces = 0;
    ImageStore images;
    SceneError error; // Without the file's name.
    bool keyed = false;
    Timing timing;
    QStringList leftOut() const;

private:
    bool refuse(const QString &why) {
        if (error.kind == SceneError::None)
            error = {SceneError::ReadFailed, {why}};
        return false;
    }
    // What the scene said of itself.
    bool failed() {
        if (m_scene.tooLarge)
            error = {SceneError::ImportTooLarge, {QString::number(m_limit / (1024 * 1024))}};
        return refuse(m_scene.error);
    }
    bool tooManyFaces() { return refuse(QString("it has more than %1 faces, more than Omablend imports.").arg(maxGltfFaces)); }
    bool tooManyObjects() { return refuse(QString("it has more than %1 objects, more than Omablend imports.").arg(maxGltfObjects)); }
    bool spend(qint64 count) {
        m_elements += count;
        return (count >= 0 && m_elements <= maxElements) || tooManyFaces();
    }
    bool value(int prim, const QByteArray &name, UsdValue *out) { return m_scene.value(prim, name, out) || failed(); }
    QByteArray word(int prim, const QByteArray &name);
    double number(int prim, const QByteArray &name, double otherwise);

    // Walking the scene.
    struct Visit {
        int prim, link, above;
        bool hidden, skipped;
        int material;
    };
    bool walk();
    bool visit(Visit next, std::vector<Visit> *waiting);
    bool linkOf(int prim, int above, int *out);
    bool readOp(int prim, QByteArray name, Op *out, bool *known);
    bool instances(const Visit &by, std::vector<Visit> *waiting);
    bool bindingOf(int prim, int *material);
    bool add(const Visit &at, int nameFrom, int *item);
    QString nameOf(int prim);
    void noteMotion(int prim);
    void settleUnit(double unit);

    // Making the objects.
    bool addMesh(const Item &item, int row);
    bool readMesh(int prim, int material, const Model **out);
    bool subsetsOf(int prim, int material, qsizetype faces, QVector<int> *materials, QVector<int> *ofFaces, QByteArray *key);
    bool readUvs(int prim, const QByteArray &set, const PolyMesh &shape, const QVector<int> &cornerAt, const QVector<int> &faceAt, qint64 corners,
                 qint64 faces, qint64 points, const QVector<int> &pointAt, QVector<double> *out, bool *found);
    bool spread(int prim, const QByteArray &name, int width, qint64 points, qint64 faces, qint64 corners, UsdValue *values, QVector<int> *order,
                AttributeOn *on, bool *fits);
    void takeAttributes(int prim, const QVector<QByteArray> &taken, qint64 points, qint64 faces, qint64 corners, const QVector<int> &pointAt,
                        const QVector<int> &faceAt, const QVector<int> &cornerAt, PolyMesh *mesh);
    bool takeCreases(int prim, const QVector<int> &pointAt, PolyMesh *mesh);
    void addCamera(const Item &item);
    void addLight(const Item &item);

    // Surfaces.
    struct Input {
        UsdValue value;      // Of the input itself, or what it is connected to.
        int shader = -1;     // The one it comes from, when that is one.
        QByteArray id, output;
        int prim = -1; // Where the value is, and by what name.
        QByteArray name;
    };
    Input input(int prim, const QByteArray &name);
    struct Picture {
        QByteArray bytes, asset;
        QString name;
        Vector scale{1, 1, 1}, bias{0, 0, 0};
        int channel = 0;
        Laying laying;
        bool given = false;
    };
    Picture picture(const Input &from);
    const Surface &surface(int material);
    void gone(const QString &name, const QString &why) { noteTexture(&m_left.textures, name.left(60) + " (" + why + ")"); }

    // Motion.
    Place worldAt(int link, double time);
    void takeMotion();
    bool keysOf(int row, const std::vector<double> &frames, double speed, double shift);

    QFileInfo m_info;
    qint64 m_limit;
    UsdScene m_scene;
    std::vector<Link> m_links;
    std::vector<Item> m_items; // One for each object.
    std::vector<Place> m_shapeOf; // What was baked into the shape of each,
    std::vector<bool> m_isBaked;  // if anything was.
    qint64 m_visits = 0, m_elements = 0, m_facesRead = 0, m_facesPlaced = 0, m_moves = 0, m_ops = 0;
    double m_inShapes = 1; // How much of the unit goes into the shapes.
    double m_unit = 1;
    std::unordered_map<int, Surface> m_surfaces;
    std::map<QByteArray, Model> m_models;
    QHash<QPair<QByteArray, int>, QString> m_marks;
    QVector<QPair<int, double>> m_intensities;

    struct {
        QStringList textures, maps, crowded, primvars;
        QSet<QString> kinds, solids, lights, materials;
        bool metal = false, cutouts = false, layings = false, unlaid = false, edges = false, colors = false, skins = false, morphs = false,
             motion = false, splines = false, subdivision = false, orthographic = false, purposes = false, groups = false, collections = false,
             specular = false, instancers = false, budget = false, ops = false, tinted = false;
    } m_left;
};

QByteArray Reader::word(int prim, const QByteArray &name) {
    UsdValue read;
    return value(prim, name, &read) ? read.word() : QByteArray();
}

double Reader::number(int prim, const QByteArray &name, double otherwise) {
    UsdValue read;
    if (!value(prim, name, &read) || read.numbers.isEmpty() || !std::isfinite(read.numbers.first()))
        return otherwise;
    return read.numbers.first();
}

bool isLightType(const QByteArray &type) { return type.endsWith("Light") || type == "LightFilter" || type == "PluginLight"; }
bool isDrawn(const QByteArray &type) { return type == "Mesh" || type == "Camera" || isLightType(type); }

bool Reader::read(const QString &path) {
    if (!m_scene.open(path))
        return failed();
    const UsdLayer &root = m_scene.root();
    m_unit = root.metersPerUnit > 0 && std::isfinite(root.metersPerUnit) ? within(root.metersPerUnit, 1e-9, 1e9, 1) : 0.01;
    if (!walk())
        return false;
    settleUnit(m_unit);
    for (size_t i = 0; i < m_items.size(); ++i) {
        const Item &item = m_items[i];
        const QByteArray &type = m_scene.prim(item.prim).type;
        m_shapeOf.emplace_back();
        m_isBaked.push_back(false);
        if (type == "Mesh") {
            if (!addMesh(item, int(i)))
                return false;
        } else if (type == "Camera") {
            addCamera(item);
        } else {
            addLight(item);
        }
        if (!m_scene.error.isEmpty())
            return failed();
        if (error.kind != SceneError::None)
            return false;
    }
    if (m_facesPlaced == 0) {
        error = {SceneError::ImportNoFaces, {}};
        return false;
    }
    takeMotion();
    if (error.kind != SceneError::None)
        return false;
    balanceLights(&objects, m_intensities);
    // The items that made nothing, with no faces or of a light that isn't one,
    // have been kept until here so that rows and items go together.
    QVector<int> rows(objects.size() + 1, 0);
    QVector<SceneObject> kept;
    for (int i = 0; i < objects.size(); ++i)
        if (!objects[i].kind.isEmpty()) {
            kept << objects[i];
            rows[i + 1] = int(kept.size());
        }
    for (SceneObject &object : kept) {
        int above = object.parent;
        while (above > 0 && rows[above] == 0)
            above = objects[above - 1].parent;
        object.parent = rows[above];
    }
    objects = kept;
    return true;
}

// Whether the file's unit goes into its shapes or stays in the scales of its
// prims, by the one in the middle of them.
void Reader::settleUnit(double unit) {
    if (std::abs(unit - 1) < 1e-9)
        return;
    std::vector<double> scales;
    for (const Item &item : m_items)
        if (m_scene.prim(item.prim).type == "Mesh")
            if (const double volume = std::abs(volumeOf(m_links[size_t(item.link)].rest)); volume > 0 && std::isfinite(volume))
                scales.push_back(std::log(volume) / 3);
    if (scales.empty())
        return;
    auto middle = scales.begin() + qsizetype(scales.size() / 2);
    std::nth_element(scales.begin(), middle, scales.end());
    if (std::abs(*middle - std::log(unit)) < std::abs(*middle) - 1e-6)
        m_inShapes = unit;
}

bool Reader::walk() {
    Link root;
    const QByteArray &up = m_scene.root().upAxis;
    Op turned;
    turned.kind = Op::Fixed;
    turned.fixed = scaledBy(m_unit, m_unit, m_unit);
    if (up == "Z")
        turned.fixed = Place{{{1, 0, 0}, {0, 0, 1}, {0, -1, 0}}, {0, 0, 0}} * turned.fixed;
    root.ops << turned;
    root.rest = turned.fixed;
    m_links.push_back(root);

    std::vector<Visit> waiting;
    const QVector<int> *first = m_scene.childrenOf(UsdScene::top);
    if (!first)
        return failed();
    for (auto child = first->crbegin(); child != first->crend(); ++child)
        waiting.push_back({*child, 0, -1, false, false, -1});
    while (!waiting.empty()) {
        const Visit next = waiting.back();
        waiting.pop_back();
        if (++m_visits > maxVisits)
            return refuse("its references and instances show more prims than Omablend imports.");
        if (!visit(next, &waiting))
            return false;
        if (!m_scene.error.isEmpty())
            return failed();
    }
    return true;
}

QString Reader::nameOf(int prim) {
    const UsdScene::Prim at = m_scene.prim(prim);
    if (!at.displayName.trimmed().isEmpty())
        return at.displayName.trimmed();
    for (const char *kept : {"userProperties:omablend:name", "userProperties:blender:object_name"})
        if (const QString name = shortName(word(prim, kept)).trimmed(); !name.isEmpty())
            return name;
    return shortName(at.name);
}

bool Reader::bindingOf(int prim, int *material) {
    if (!m_left.collections) {
        const QVector<QByteArray> names = m_scene.propertiesOf(prim);
        m_left.collections = std::any_of(names.cbegin(), names.cend(), [](const QByteArray &name) { return name.startsWith("material:binding:collection"); });
    }
    for (const char *name : {"material:binding", "material:binding:preview", "material:binding:full"}) {
        const QVector<QByteArray> targets = m_scene.targets(prim, name);
        if (!m_scene.error.isEmpty())
            return failed();
        if (targets.isEmpty())
            continue;
        const int found = m_scene.find(targets.first());
        if (!m_scene.error.isEmpty())
            return failed();
        if (found >= 0)
            *material = found;
        return true;
    }
    return true;
}

// Whether something of the prim but its place changes over time.
void Reader::noteMotion(int prim) {
    if (m_left.motion && m_left.splines)
        return;
    for (const QByteArray &name : m_scene.propertiesOf(prim)) {
        m_left.splines = m_left.splines || m_scene.isSpline(prim, name);
        if (m_left.motion || name.startsWith("xformOp:") || name.startsWith("userProperties:"))
            continue;
        UsdScene::Samples samples;
        if (!m_scene.samples(prim, name, &samples)) {
            failed();
            return;
        }
        m_left.motion = samples.times.size() > 1;
    }
}

bool Reader::add(const Visit &at, int nameFrom, int *item) {
    if (m_items.size() >= size_t(maxGltfObjects))
        return tooManyObjects();
    Item made;
    made.prim = at.prim;
    made.link = at.link;
    made.above = at.above;
    made.hidden = at.hidden;
    made.material = at.material;
    made.name = nameOf(nameFrom);
    if (nameFrom == at.prim && nameOf(nameFrom).isEmpty())
        made.name = m_info.completeBaseName();
    *item = int(m_items.size());
    m_items.push_back(made);
    noteMotion(at.prim);
    if (at.skipped)
        m_left.groups = true;
    return error.kind == SceneError::None;
}

// Makes an item of a prim that is one, and has its children wait.
bool Reader::visit(Visit next, std::vector<Visit> *waiting) {
    const UsdScene::Prim prim = m_scene.prim(next.prim);
    if (!prim.isActive || !prim.isDefined || prim.isClass)
        return true;
    // Materials and the like are found by what names them.
    static const QSet<QByteArray> inert{"Material", "Shader", "NodeGraph", "GeomSubset", "SkelAnimation", "RenderSettings", "RenderProduct",
                                        "RenderVar", "PhysicsScene", "Backdrop"};
    if (inert.contains(prim.type) || prim.type.startsWith("Physics"))
        return true;
    if (prim.type == "Skeleton" || prim.type == "SkelRoot")
        m_left.skins = true;
    if (prim.type == "Skeleton")
        return true;
    if (prim.type == "BlendShape") {
        m_left.morphs = true;
        return true;
    }
    if (const QByteArray purpose = word(next.prim, "purpose"); purpose == "guide" || purpose == "proxy") {
        m_left.purposes = true;
        return true;
    }
    if (error.kind != SceneError::None)
        return false;
    next.hidden = next.hidden || word(next.prim, "visibility") == "invisible";
    if (!linkOf(next.prim, next.link, &next.link) || !bindingOf(next.prim, &next.material))
        return false;
    if (prim.type == "PointInstancer")
        return instances(next, waiting);
    const QVector<int> *found = m_scene.childrenOf(next.prim);
    if (!found)
        return failed();
    const QVector<int> children = *found;

    int above = next.above;
    bool skipped = next.skipped;
    int merged = -1;
    if (isDrawn(prim.type)) {
        if (!add(next, next.prim, &above))
            return false;
        skipped = false;
    } else {
        static const QSet<QByteArray> holders{"", "Xform", "Scope", "SkelRoot"};
        static const QSet<QByteArray> solids{"Cube", "Sphere", "Cylinder", "Cylinder_1", "Cone", "Capsule", "Capsule_1", "Plane"};
        if (solids.contains(prim.type))
            m_left.solids << QString::fromUtf8(prim.type);
        else if (!holders.contains(prim.type) && m_left.kinds.size() < 12)
            m_left.kinds << shortName(prim.type).left(40);
        // An object with its shape in it, by its own word or by its name.
        const bool said = m_scene.has(next.prim, "userProperties:omablend:id") || m_scene.has(next.prim, "userProperties:blender:object_name");
        int drawn = 0, alone = -1;
        for (const int child : children) {
            const UsdScene::Prim &one = m_scene.prim(child);
            if (!one.isActive || !one.isDefined || !isDrawn(one.type))
                continue;
            ++drawn;
            alone = child;
            if (one.name == prim.name)
                merged = child;
        }
        if (merged < 0 && said && drawn == 1)
            merged = alone;
        if (merged >= 0) {
            Visit shape = next;
            shape.prim = merged;
            if (++m_visits > maxVisits)
                return refuse("its references and instances show more prims than Omablend imports.");
            const QByteArray purpose = word(merged, "purpose");
            shape.hidden = shape.hidden || word(merged, "visibility") == "invisible";
            if (purpose == "guide" || purpose == "proxy") {
                m_left.purposes = true;
            } else {
                if (!linkOf(merged, next.link, &shape.link) || !bindingOf(merged, &shape.material) || !add(shape, next.prim, &above))
                    return false;
                skipped = false;
                const QVector<int> *inside = m_scene.childrenOf(merged);
                if (!inside)
                    return failed();
                const QVector<int> under = *inside;
                for (auto child = under.crbegin(); child != under.crend(); ++child)
                    waiting->push_back({*child, shape.link, above, shape.hidden, false, shape.material});
            }
        } else {
            // One at the very top holds everything, which is no loss.
            skipped = skipped || (prim.type == "Xform" && prim.depth > 1 && !children.isEmpty());
        }
    }
    for (auto child = children.crbegin(); child != children.crend(); ++child)
        if (*child != merged)
            waiting->push_back({*child, next.link, above, next.hidden, skipped, next.material});
    return true;
}

bool Reader::readOp(int prim, QByteArray name, Op *out, bool *known) {
    *known = false;
    if (name.startsWith("!invert!")) {
        out->inverted = true;
        name = name.mid(8);
    }
    if (!name.startsWith("xformOp:"))
        return true;
    const QByteArray kind = name.mid(8).split(':').first();
    const auto axis = [](char c) { return c == 'X' ? 0 : c == 'Y' ? 1 : c == 'Z' ? 2 : -1; };
    out->width = 3;
    const auto oneAxis = [&](const char *word, Op::Kind which) {
        const QByteArray start(word);
        if (!kind.startsWith(start) || kind.size() != start.size() + 1 || axis(kind.back()) < 0)
            return false;
        out->kind = which;
        out->width = 1;
        out->axes[0] = axis(kind.back()), out->axes[1] = out->axes[2] = -1;
        return true;
    };
    if (kind == "translate") {
        out->kind = Op::Translate;
    } else if (kind == "scale") {
        out->kind = Op::Scale;
        out->rest = {1, 1, 1};
    } else if (kind == "orient") {
        out->kind = Op::Orient;
        out->width = 4;
        out->rest = {1, 0, 0, 0};
    } else if (kind == "transform") {
        out->kind = Op::Matrix;
        out->width = 16;
        out->rest = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    } else if (oneAxis("translate", Op::Translate) || oneAxis("rotate", Op::Turn)) {
    } else if (oneAxis("scale", Op::Scale)) {
        out->rest = {1};
    } else if (kind.size() == 9 && kind.startsWith("rotate") && axis(kind[6]) >= 0 && axis(kind[7]) >= 0 && axis(kind[8]) >= 0
               && axis(kind[6]) + axis(kind[7]) + axis(kind[8]) == 3 && kind[6] != kind[7]) {
        out->kind = Op::Turn;
        for (int i = 0; i < 3; ++i)
            out->axes[i] = axis(kind[6 + i]);
    } else {
        m_left.ops = true;
        return true;
    }
    if (!m_scene.has(prim, name))
        return true;
    m_left.splines = m_left.splines || m_scene.isSpline(prim, name);
    *known = true;
    UsdValue read;
    if (!value(prim, name, &read))
        return false;
    const auto fine = [&](const UsdValue &one) {
        return one.numbers.size() == out->width && std::all_of(one.numbers.cbegin(), one.numbers.cend(), [](double part) { return std::abs(part) <= farthest; });
    };
    if (fine(read))
        std::copy(read.numbers.cbegin(), read.numbers.cend(), out->rest.begin());
    else if (!read.isEmpty())
        return refuse(QString("its prim \"%1\" has a place that isn't made of numbers, or is too far away.").arg(QString::fromUtf8(m_scene.prim(prim).name).left(60)));
    UsdScene::Samples samples;
    if (!m_scene.samples(prim, name, &samples))
        return failed();
    if (samples.times.size() < 2)
        return true;
    for (qsizetype i = 0; i < samples.times.size(); ++i) {
        if (!m_scene.sampleAt(samples, i, &read))
            return failed();
        if (!fine(read))
            continue; // One that is said to be nothing.
        out->times << samples.times[i];
        out->values += read.numbers;
    }
    if (out->times.size() < 2)
        out->times.clear(), out->values.clear();
    return true;
}

// The link of a prim under another, which is that one's when it isn't moved.
bool Reader::linkOf(int prim, int above, int *out) {
    *out = above;
    UsdValue order;
    if (!m_scene.has(prim, "xformOpOrder"))
        return true;
    if (!value(prim, "xformOpOrder", &order))
        return false;
    if (order.words.isEmpty())
        return true;
    if (order.words.size() > 1000)
        return refuse("one of its prims has more than 1000 transforms.");
    Link link;
    link.above = above;
    for (const QByteArray &name : std::as_const(order.words)) {
        if (name == "!resetXformStack!") {
            // As if it were at the top: what is under the scene's own turn.
            link.ops.clear();
            link.signs = {1, 1, 1};
            link.above = 0;
            continue;
        }
        Op op;
        bool known = false;
        if (!readOp(prim, name, &op, &known))
            return false;
        if (!known)
            continue;
        link.moves = link.moves || !op.times.isEmpty();
        if (op.kind == Op::Scale)
            for (int i = 0; i < 3 && op.axes[i] >= 0; ++i)
                if (op.rest[size_t(i)] < 0)
                    link.signs[size_t(op.axes[i])] *= -1;
        if (++m_ops > maxOps)
            return refuse("its prims have more transforms than Omablend imports.");
        link.ops << op;
    }
    link.rest = m_links[size_t(link.above)].rest;
    for (const Op &op : std::as_const(link.ops))
        link.rest = link.rest * op.atRest();
    link.moves = link.moves || m_links[size_t(link.above)].moves;
    if (!link.rest.isWithinReach())
        return refuse(QString("its prim \"%1\" is too far away or too large.").arg(QString::fromUtf8(m_scene.prim(prim).name).left(60)));
    *out = int(m_links.size());
    m_links.push_back(link);
    return true;
}

// What a PointInstancer shows: one of its prototypes at each of its points.
bool Reader::instances(const Visit &by, std::vector<Visit> *waiting) {
    UsdValue which, positions, turns, sizes, ids, unseen;
    const QByteArray turning = m_scene.has(by.prim, "orientationsf") ? "orientationsf" : "orientations";
    if (!value(by.prim, "protoIndices", &which) || !value(by.prim, "positions", &positions) || !value(by.prim, turning, &turns)
        || !value(by.prim, "scales", &sizes) || !value(by.prim, "ids", &ids) || !value(by.prim, "invisibleIds", &unseen))
        return false;
    noteMotion(by.prim);
    QVector<int> prototypes;
    for (const QByteArray &target : m_scene.targets(by.prim, "prototypes")) {
        prototypes << m_scene.find(target);
        if (!m_scene.error.isEmpty())
            return failed();
    }
    if (!m_scene.error.isEmpty())
        return failed();
    const qsizetype count = std::min(which.numbers.size(), positions.width == 3 ? positions.count() : 0);
    if (count > maxGltfObjects)
        return tooManyObjects();
    if (which.numbers.size() != positions.count())
        m_left.instancers = true;
    // Of those it has, as it may say to hide any number more.
    QSet<double> own, hidden;
    for (qsizetype i = 0; i < count; ++i)
        own.insert(ids.number(i, double(i)));
    for (const double id : std::as_const(unseen.numbers))
        if (own.contains(id))
            hidden.insert(id);
    for (qsizetype i = count; i-- > 0;) {
        if (hidden.contains(ids.number(i, double(i))))
            continue;
        const double proto = which.numbers[i];
        if (!(proto >= 0 && proto < double(prototypes.size())))
            return refuse(QString("its instancer \"%1\" names a prototype it doesn't have.").arg(QString::fromUtf8(m_scene.prim(by.prim).name).left(60)));
        const int prim = prototypes[qsizetype(proto)];
        if (prim < 0) {
            m_left.instancers = true;
            continue;
        }
        Op op;
        op.kind = Op::Fixed;
        const double *p = positions.numbers.constData() + 3 * i;
        op.fixed = movedBy(p[0], p[1], p[2]);
        if (turns.width == 4 && i < turns.count()) {
            const double *q = turns.numbers.constData() + 4 * i;
            op.fixed = op.fixed * turnedBy(q[0], q[1], q[2], q[3]);
        }
        Link link;
        if (sizes.width == 3 && i < sizes.count()) {
            const double *s = sizes.numbers.constData() + 3 * i;
            op.fixed = op.fixed * scaledBy(s[0], s[1], s[2]);
            link.signs = {s[0] < 0 ? -1.0 : 1.0, s[1] < 0 ? -1.0 : 1.0, s[2] < 0 ? -1.0 : 1.0};
        }
        link.above = by.link;
        link.moves = m_links[size_t(by.link)].moves;
        link.rest = m_links[size_t(by.link)].rest * op.fixed;
        link.ops << op;
        if (!link.rest.isWithinReach())
            return refuse(QString("its instancer \"%1\" has a place that is too far away.").arg(QString::fromUtf8(m_scene.prim(by.prim).name).left(60)));
        if (m_links.size() > size_t(maxVisits))
            return tooManyObjects();
        waiting->push_back({prim, int(m_links.size()), by.above, by.hidden, by.skipped, by.material});
        m_links.push_back(link);
    }
    return true;
}

// A primvar's values and which of them each of what it is on has, in the
// file's own order. fits is false for one there isn't, or of another count.
bool Reader::spread(int prim, const QByteArray &name, int width, qint64 points, qint64 faces, qint64 corners, UsdValue *values, QVector<int> *order,
                    AttributeOn *on, bool *fits) {
    *fits = false;
    if (!value(prim, name, values))
        return false;
    if (values->blocked || values->numbers.isEmpty() || values->width != width)
        return true;
    QByteArray how = m_scene.interpolationOf(prim, name);
    if (how.isEmpty())
        how = "constant";
    // Of any other word it can't be known how many values there should be.
    static const QSet<QByteArray> ways{"constant", "uniform", "vertex", "varying", "faceVarying"};
    if (!ways.contains(how))
        return true;
    const qint64 wanted = how == "constant" ? 1 : how == "uniform" ? faces : how == "faceVarying" ? corners : points;
    *on = how == "constant" || how == "vertex" || how == "varying" ? AttributeOn::Point : how == "uniform" ? AttributeOn::Face : AttributeOn::Corner;
    // One for all of it is laid out for each point all the same.
    if (m_scene.elementSizeOf(prim, name) != 1 || !spend(std::max(wanted, points)))
        return error.kind == SceneError::None;
    const qint64 count = values->count();
    if (m_scene.has(prim, name + ":indices")) {
        UsdValue indices;
        if (!value(prim, name + ":indices", &indices))
            return false;
        if (!indices.numbers.isEmpty()) {
            if (indices.numbers.size() != wanted)
                return true;
            order->reserve(wanted);
            for (const double at : std::as_const(indices.numbers)) {
                if (!(at >= 0 && at < double(count)))
                    return true;
                *order << int(at);
            }
        }
    }
    if (order->isEmpty()) {
        if (count != wanted)
            return true;
        order->resize(wanted);
        for (qint64 i = 0; i < wanted; ++i)
            (*order)[i] = int(i);
    }
    if (how == "constant")
        *order = QVector<int>(points, order->value(0));
    *fits = true;
    return true;
}

// Texture coordinates for every corner that was kept.
bool Reader::readUvs(int prim, const QByteArray &set, const PolyMesh &shape, const QVector<int> &cornerAt, const QVector<int> &faceAt, qint64 corners,
                     qint64 faces, qint64 points, const QVector<int> &pointAt, QVector<double> *out, bool *found) {
    *found = false;
    UsdValue values;
    QVector<int> order;
    AttributeOn on = AttributeOn::Corner;
    bool fits = false;
    if (!spread(prim, "primvars:" + set, 2, points, faces, corners, &values, &order, &on, &fits))
        return false;
    if (!fits)
        return true;
    *found = true;
    out->reserve(cornerAt.size() * 2);
    const auto put = [&](int at) { *out << values.numbers[2 * qsizetype(at)] << values.numbers[2 * qsizetype(at) + 1]; };
    if (on == AttributeOn::Corner) {
        for (const int corner : cornerAt)
            put(order[corner]);
        return true;
    }
    // Which point of the file's each of those kept is.
    QVector<int> from(shape.vertices.size());
    for (int i = 0; i < pointAt.size(); ++i)
        if (pointAt[i] >= 0)
            from[pointAt[i]] = i;
    for (qsizetype f = 0; f < shape.faces.size(); ++f)
        for (const int corner : shape.faces[f])
            put(order[on == AttributeOn::Face ? faceAt[f] : from[corner]]);
    return true;
}

// The mesh's other primvars, as attributes.
void Reader::takeAttributes(int prim, const QVector<QByteArray> &taken, qint64 points, qint64 faces, qint64 corners, const QVector<int> &pointAt,
                            const QVector<int> &faceAt, const QVector<int> &cornerAt, PolyMesh *mesh) {
    for (const QByteArray &name : m_scene.propertiesOf(prim)) {
        if (!name.startsWith("primvars:") || name.endsWith(":indices"))
            continue;
        const QByteArray own = name.mid(9);
        if (taken.contains(own) || own == "normals")
            continue;
        if (own.startsWith("skel:")) {
            m_left.skins = true;
            continue;
        }
        const QByteArray type = m_scene.typeOf(prim, name);
        const QByteArray how = m_scene.interpolationOf(prim, name);
        if (own == "displayColor" || own == "displayOpacity") {
            m_left.colors = m_left.colors || (how != "constant" && !how.isEmpty());
            continue;
        }
        // Another set of texture coordinates is of no use without an image,
        // and one of a whole mesh says nothing of its parts.
        if (type.startsWith("texCoord") || how == "constant" || how.isEmpty())
            continue;
        static const QHash<QByteArray, AttributeType> types{{"float[]", AttributeType::Number}, {"int[]", AttributeType::Whole},
                                                            {"bool[]", AttributeType::Flag}, {"float2[]", AttributeType::Vector2},
                                                            {"float3[]", AttributeType::Vector3}, {"color4f[]", AttributeType::Color}};
        const QString called = shortName(own).left(60);
        const auto known = types.constFind(type);
        UsdValue values;
        QVector<int> order;
        AttributeOn on = AttributeOn::Point;
        bool fits = false;
        // What a scene file couldn't say would leave one that doesn't open again.
        const bool named = !called.isEmpty() && !attributeNamed(*mesh, called);
        if (known != types.constEnd() && named && called != uvName && called != materialAttribute && called != "crease" && mesh->attributes.size() < mostAttributes
            && !spread(prim, name, usdWidth(type), points, faces, corners, &values, &order, &on, &fits))
            return;
        const double most = type == "int[]" ? mostWhole : farthest;
        fits = fits && std::all_of(values.numbers.cbegin(), values.numbers.cend(), [most](double part) { return std::abs(part) <= most; });
        if (!fits) {
            if (m_left.primvars.size() < 200 && !m_left.primvars.contains(called))
                m_left.primvars << called;
            continue;
        }
        Attribute made{called, on, *known, {}};
        const int width = made.width();
        const auto put = [&](int at) {
            for (int i = 0; i < width; ++i)
                made.values << float(values.numbers[qsizetype(at) * width + i]);
        };
        if (on == AttributeOn::Corner) {
            for (const int corner : cornerAt)
                put(order[corner]);
        } else if (on == AttributeOn::Face) {
            for (const int face : faceAt)
                put(order[face]);
        } else {
            for (int i = 0; i < pointAt.size(); ++i)
                if (pointAt[i] >= 0)
                    put(order[i]);
        }
        mesh->attributes << made;
    }
}

// Sharpness goes to 10 in USD and grows with the square of a crease here, as
// the export has it.
bool Reader::takeCreases(int prim, const QVector<int> &pointAt, PolyMesh *mesh) {
    UsdValue indices, lengths, sharp;
    if (!m_scene.has(prim, "creaseIndices"))
        return true;
    if (!value(prim, "creaseIndices", &indices) || !value(prim, "creaseLengths", &lengths) || !value(prim, "creaseSharpnesses", &sharp))
        return false;
    if (indices.numbers.isEmpty() || !spend(indices.numbers.size()))
        return error.kind == SceneError::None;
    QHash<MeshEdge, float> creased;
    qsizetype at = 0, said = 0;
    // One sharpness for each run of edges, or for each edge.
    const bool forEach = sharp.numbers.size() != lengths.numbers.size();
    for (qsizetype i = 0; i < lengths.numbers.size(); ++i) {
        const double length = lengths.numbers[i];
        if (!(length >= 2 && length <= double(indices.numbers.size() - at)))
            return true;
        for (qsizetype n = 0; n + 1 < qsizetype(length); ++n, ++said) {
            const double a = indices.numbers[at + n], b = indices.numbers[at + n + 1];
            if (!(a >= 0 && a < double(pointAt.size()) && b >= 0 && b < double(pointAt.size())))
                return true;
            const double much = within(sharp.number(forEach ? said : i), 0, 10, 0);
            if (pointAt[qsizetype(a)] >= 0 && pointAt[qsizetype(b)] >= 0)
                creased.insert(makeEdge(pointAt[qsizetype(a)], pointAt[qsizetype(b)]), float(std::sqrt(much / 10)));
        }
        at += qsizetype(length);
    }
    Attribute crease{QStringLiteral("crease"), AttributeOn::Edge, AttributeType::Number, {}};
    bool any = false;
    for (const MeshEdge &edge : meshEdges(*mesh)) {
        crease.values << creased.value(edge, 0);
        any = any || crease.values.last() > 0;
    }
    if (any)
        mesh->attributes << crease;
    return true;
}

// Which material each face has, by the pieces the mesh is cut into.
bool Reader::subsetsOf(int prim, int material, qsizetype faces, QVector<int> *materials, QVector<int> *ofFaces, QByteArray *key) {
    materials->clear();
    *materials << material;
    ofFaces->fill(0, faces);
    const QVector<int> *found = m_scene.childrenOf(prim);
    if (!found)
        return failed();
    const QVector<int> children = *found;
    QHash<int, int> placeOf{{material, 0}};
    for (const int child : children) {
        const UsdScene::Prim one = m_scene.prim(child);
        if (one.type != "GeomSubset" || !one.isActive)
            continue;
        const QByteArray element = word(child, "elementType"), family = word(child, "familyName");
        if ((!element.isEmpty() && element != "face") || (!family.isEmpty() && family != "materialBind"))
            continue;
        int own = material;
        if (!bindingOf(child, &own))
            return false;
        *key += m_scene.identityOf(child, "indices") + QByteArray::number(own) + ',';
        if (faces == 0)
            continue; // Only the key is asked for.
        UsdValue indices;
        if (!value(child, "indices", &indices) || !spend(indices.numbers.size()))
            return false;
        // Two pieces of one material are one.
        const int place = placeOf.value(own, int(materials->size()));
        if (place == materials->size()) {
            placeOf.insert(own, place);
            *materials << own;
        }
        for (const double face : std::as_const(indices.numbers)) {
            if (!(face >= 0 && face < double(faces)))
                return refuse(QString("its mesh \"%1\" has a part with a face it doesn't have.").arg(QString::fromUtf8(m_scene.prim(prim).name).left(60)));
            (*ofFaces)[qsizetype(face)] = place;
        }
    }
    return true;
}

bool Reader::readMesh(int prim, int material, const Model **out) {
    // What it is made of, by where in the files that is: a thing shown a
    // thousand times is read once.
    QByteArray key;
    for (const char *name : {"points", "faceVertexCounts", "faceVertexIndices", "holeIndices", "orientation", "creaseIndices"})
        key += m_scene.identityOf(prim, name);
    for (const QByteArray &name : m_scene.propertiesOf(prim))
        if (name.startsWith("primvars:"))
            key += name + '=' + m_scene.identityOf(prim, name);
    key += QByteArray::number(material) + '|';
    QVector<int> materials, ofAll;
    if (!subsetsOf(prim, material, 0, &materials, &ofAll, &key))
        return false;
    if (const auto found = m_models.find(key); found != m_models.end()) {
        *out = &found->second;
        return true;
    }
    Model &model = m_models[key];
    *out = &model;
    const QString where = QString("its mesh \"%1\"").arg(QString::fromUtf8(m_scene.prim(prim).name).left(60));

    UsdValue points, counts, indices, holes;
    if (!value(prim, "points", &points) || !value(prim, "faceVertexCounts", &counts) || !value(prim, "faceVertexIndices", &indices)
        || !value(prim, "holeIndices", &holes))
        return false;
    if (points.isEmpty() || counts.isEmpty() || indices.isEmpty())
        return true;
    const qint64 vertexCount = points.count(), faceCount = counts.numbers.size(), cornerCount = indices.numbers.size();
    m_facesRead += faceCount;
    if (m_facesRead > maxGltfFaces)
        return tooManyFaces();
    if (points.width != 3)
        return refuse(where + "'s points aren't of three numbers.");
    if (!spend(vertexCount + cornerCount))
        return false;
    if (!subsetsOf(prim, material, faceCount, &materials, &ofAll, &key))
        return false;
    std::vector<bool> open(size_t(faceCount), false);
    for (const double face : std::as_const(holes.numbers))
        if (face >= 0 && face < double(faceCount))
            open[size_t(face)] = true;
    const bool turned = word(prim, "orientation") == "leftHanded";

    // Which faces are kept, and which points they have.
    QVector<int> faceAt, cornerAt, pointAt(vertexCount, -1), metIn(vertexCount, -1);
    QVector<QVector<int>> faces;
    qint64 first = 0;
    for (qint64 f = 0; f < faceCount; ++f) {
        const double said = counts.numbers[f];
        if (!(said >= 0 && said <= double(cornerCount - first)))
            return refuse(where + " has faces with more corners than there are.");
        const qint64 size = qint64(said), from = first;
        first += size;
        bool folded = size < 3;
        QVector<int> face;
        face.reserve(size);
        for (qint64 i = 0; i < size; ++i) {
            const double vertex = indices.numbers[from + i];
            if (!(vertex >= 0 && vertex < double(vertexCount)))
                return refuse(where + " names a vertex it doesn't have.");
            folded = folded || metIn[qsizetype(vertex)] == f;
            metIn[qsizetype(vertex)] = int(f);
            face << int(vertex);
        }
        if (open[size_t(f)])
            continue;
        if (folded) {
            ++droppedFaces;
            continue;
        }
        if (turned)
            std::reverse(face.begin(), face.end());
        for (qint64 i = 0; i < size; ++i)
            cornerAt << int(turned ? from + size - 1 - i : from + i);
        for (const int vertex : std::as_const(face))
            pointAt[vertex] = 0;
        faceAt << int(f);
        faces << face;
    }
    PolyMesh &mesh = model.object.mesh;
    for (qint64 i = 0; i < vertexCount; ++i) {
        if (pointAt[i] < 0)
            continue;
        const double *p = points.numbers.constData() + 3 * i;
        if (!(std::abs(p[0] * m_inShapes) <= farthest && std::abs(p[1] * m_inShapes) <= farthest && std::abs(p[2] * m_inShapes) <= farthest))
            return refuse(where + " has a vertex that isn't three numbers, or is too far away.");
        pointAt[i] = int(mesh.vertices.size());
        // Adding zero makes -0 the same place as 0.
        mesh.vertices << QVector3D(float(p[0] * m_inShapes) + 0.0f, float(p[1] * m_inShapes) + 0.0f, float(p[2] * m_inShapes) + 0.0f);
    }
    for (QVector<int> &face : faces) {
        for (int &vertex : face)
            vertex = pointAt[vertex];
        mesh.faces << face;
    }
    if (mesh.isEmpty())
        return true;
    if (const QByteArray scheme = word(prim, "subdivisionScheme"); scheme != "none")
        m_left.subdivision = true;

    // The materials some face that is kept has, in the order they are met.
    QVector<int> ofFaces, worn, lookOf(materials.size(), -1);
    for (const int face : std::as_const(faceAt)) {
        int &look = lookOf[ofAll[face]];
        if (look < 0) {
            look = int(worn.size());
            worn << materials[ofAll[face]];
        }
        ofFaces << look;
    }
    // Omablend's own say which is the object's: the part of number 0. For
    // others it is the one the mesh itself has, which is met first or not.
    if (const int own = int(worn.indexOf(material)); own > 0) {
        for (int &look : ofFaces)
            look = look == own ? 0 : look < own ? look + 1 : look;
        worn.move(own, 0);
    }

    QVector<const Surface *> surfaces;
    for (const int one : std::as_const(worn)) {
        surfaces << &surface(one);
        if (error.kind != SceneError::None)
            return false;
    }
    // Each face's texture coordinates are those its own material's image goes
    // by; with no image at all the mesh's own are kept, for one put on later.
    std::map<QByteArray, QVector<double>> sets;
    QVector<QByteArray> taken;
    const auto fetch = [&](const QByteArray &set, bool *found) {
        *found = false;
        if (const auto known = sets.find(set); known != sets.end()) {
            *found = !known->second.isEmpty();
            return true;
        }
        // Each is laid out for every corner, and a file may name any number.
        if (!sets.empty() && !spend(cornerAt.size()))
            return false;
        QVector<double> uvs;
        if (!readUvs(prim, set, mesh, cornerAt, faceAt, cornerCount, faceCount, vertexCount, pointAt, &uvs, found))
            return false;
        if (*found)
            taken << set;
        sets.emplace(set, uvs);
        return true;
    };
    QByteArray usual = "st";
    if (!m_scene.has(prim, "primvars:st")) {
        for (const QByteArray &name : m_scene.propertiesOf(prim))
            if (name.startsWith("primvars:") && m_scene.typeOf(prim, name).startsWith("texCoord2")) {
                usual = name.mid(9);
                break;
            }
    }
    QVector<const QVector<double> *> laid;
    bool any = false;
    for (const Surface *one : std::as_const(surfaces)) {
        const bool pictured = one->material.texture.isSet();
        const QByteArray set = pictured ? one->laying.set : usual;
        bool found = false;
        if (!fetch(set, &found))
            return false;
        // An image that names coordinates there aren't lies by what there is.
        if (!found && !fetch(usual, &found))
            return false;
        laid << (found ? &(sets.count(set) && !sets[set].isEmpty() ? sets[set] : sets[usual]) : nullptr);
        any = any || found;
    }
    if (any) {
        Attribute uv{uvName, AttributeOn::Corner, AttributeType::Vector2, {}};
        uv.values.reserve(cornerAt.size() * 2);
        qsizetype corner = 0;
        for (qsizetype f = 0; f < mesh.faces.size(); ++f) {
            const int look = ofFaces[f];
            const Surface &own = *surfaces[look];
            const bool pictured = own.material.texture.isSet();
            for (qsizetype i = 0; i < mesh.faces[f].size(); ++i, ++corner) {
                double u = laid[look] ? laid[look]->at(2 * corner) : 0, v = laid[look] ? laid[look]->at(2 * corner + 1) : 0;
                if (pictured)
                    own.laying.lay(&u, &v);
                const bool fine = std::abs(u) <= farthest && std::abs(v) <= farthest;
                uv.values << (fine ? float(u) : 0) << (fine ? float(v) : 0);
                const auto beyond = [](double at) { return at < -0.001 || at > 1.001; };
                m_left.edges = m_left.edges || (pictured && ((!own.laying.repeats[0] && beyond(u)) || (!own.laying.repeats[1] && beyond(v))));
            }
        }
        mesh.attributes << uv;
    }
    takeAttributes(prim, taken, vertexCount, faceCount, cornerCount, pointAt, faceAt, cornerAt, &mesh);
    if (error.kind != SceneError::None || !takeCreases(prim, pointAt, &mesh))
        return false;

    QVector<ImportedLook> looks;
    for (int i = 0; i < worn.size(); ++i) {
        const Surface &from = *surfaces[i];
        ImportedLook look{from.name, from.color, from.material};
        // As for a glTF: an image with nothing to say where it lies would be
        // laid by the shape, which is nothing like what the file shows.
        if (look.material.texture.isSet() && !laid[i]) {
            look.material.texture = SceneTexture();
            m_left.unlaid = true;
        }
        if (worn[i] < 0) {
            // With no material, a colour for the whole of it is what it has.
            UsdValue color, solid;
            if (!value(prim, "primvars:displayColor", &color) || !value(prim, "primvars:displayOpacity", &solid))
                return false;
            if (color.numbers.size() == 3)
                look.color = colorOf({within(color.numbers[0], 0, 1, 0), within(color.numbers[1], 0, 1, 0), within(color.numbers[2], 0, 1, 0)},
                                     solid.numbers.size() == 1 ? within(solid.numbers[0], 0, 1, 1) : 1);
        }
        looks << look;
    }
    model.crowded = !wearLooks(&model.object, looks, ofFaces, 0);
    return true;
}

bool Reader::addMesh(const Item &item, int row) {
    const Model *model = nullptr;
    if (!readMesh(item.prim, item.material, &model))
        return false;
    SceneObject object = model->object;
    object.parent = item.above + 1;
    if (object.mesh.isEmpty()) {
        object.kind.clear();
        objects << object;
        return true;
    }
    const Link &link = m_links[size_t(item.link)];
    const Place at = enlarged(link.rest, 1 / m_inShapes);
    m_facesPlaced += object.mesh.faces.size();
    if (m_facesPlaced > maxGltfFaces)
        return tooManyFaces();
    object.kind = importedKind;
    object.name = item.name;
    object.visible = !item.hidden;
    object.position = positionOf(at);
    QVector3D rotation, scale(1, 1, 1);
    if (split(at, link.signs, &rotation, &scale)) {
        object.rotation = rotation;
        object.scale = scale;
    } else {
        object.mesh = baked(object.mesh, at);
        m_shapeOf[size_t(row)] = at;
        m_isBaked[size_t(row)] = true;
        for (const QVector3D &v : std::as_const(object.mesh.vertices))
            if (!(std::abs(v.x()) <= farthest && std::abs(v.y()) <= farthest && std::abs(v.z()) <= farthest))
                return refuse(QString("its prim \"%1\" is too far away or too large.").arg(item.name.left(60)));
    }
    if (model->crowded)
        m_left.crowded << item.name;
    objects << object;
    return true;
}

void Reader::addCamera(const Item &item) {
    SceneObject object;
    object.parent = item.above + 1;
    object.kind.clear();
    if (word(item.prim, "projection") == "orthographic") {
        m_left.orthographic = true;
        objects << object;
        return;
    }
    const Place &place = m_links[size_t(item.link)].rest;
    object.kind = cameraKind;
    object.name = item.name;
    object.visible = !item.hidden;
    object.position = positionOf(place);
    object.rotation = facing(place);
    // The film and the lens are in tenths of the file's unit.
    const double lens = number(item.prim, "focalLength", 50), film = number(item.prim, "verticalAperture", 15.2908);
    if (lens > 0 && film > 0)
        object.fieldOfView = float(std::round(within(qRadiansToDegrees(2 * std::atan(film / 2 / lens)), minFieldOfView, maxFieldOfView, 50) * 1e4) / 1e4);
    const double size = lengthOf(place, 2), stop = number(item.prim, "fStop", 0), focus = number(item.prim, "focusDistance", 0) * size;
    const auto tidy = [](double value) { return float(std::round(value * 1e5) / 1e5); };
    if (focus > 0)
        object.focus = tidy(within(focus, minFocus, maxFocus, 0));
    if (stop > 0 && lens > 0)
        object.blur = tidy(within(lens / 10 * size / stop, 0, maxBlur, 0));
    object.activeCamera = number(item.prim, "userProperties:omablend:renders", 0) != 0
        && std::none_of(objects.cbegin(), objects.cend(), [](const SceneObject &other) { return other.activeCamera; });
    objects << object;
}

void Reader::addLight(const Item &item) {
    const QByteArray type = m_scene.prim(item.prim).type;
    SceneObject object;
    object.parent = item.above + 1;
    object.kind.clear();
    const Place &place = m_links[size_t(item.link)].rest;
    double cone = number(item.prim, "inputs:shaping:cone:angle", 90);
    double area = 1;
    if (type == "DistantLight") {
        object.kind = "sun";
    } else if (type == "SphereLight") {
        object.kind = m_scene.has(item.prim, "inputs:shaping:cone:angle") && cone < 90 ? "spot" : "point";
        const double radius = number(item.prim, "inputs:radius", 0.5) * lengthOf(place, 0);
        area = 4 * M_PI * radius * radius;
    } else if (type == "RectLight" || type == "DiskLight") {
        object.kind = "area";
        object.panel.disc = type == "DiskLight";
        const auto side = [&](double length, int axis) {
            return float(within(std::round(length * lengthOf(place, axis) * 1e5) / 1e5, LightPanel::minSize, LightPanel::maxSize, 1));
        };
        if (object.panel.disc) {
            object.panel.width = object.panel.height = side(2 * number(item.prim, "inputs:radius", 0.5), 0);
        } else {
            object.panel.width = side(number(item.prim, "inputs:width", 1), 0);
            object.panel.height = side(number(item.prim, "inputs:height", 1), 1);
        }
        area = object.panel.area();
    } else {
        if (m_left.lights.size() < 12)
            m_left.lights << shortName(type).left(40);
        objects << object;
        return;
    }
    object.name = item.name;
    object.visible = !item.hidden;
    object.position = positionOf(place);
    object.rotation = facing(place);
    UsdValue color;
    value(item.prim, "inputs:color", &color);
    object.color = color.numbers.size() == 3
        ? colorOf({within(color.numbers[0], 0, 1, 1), within(color.numbers[1], 0, 1, 1), within(color.numbers[2], 0, 1, 1)})
        : QColor(Qt::white);
    m_left.tinted = m_left.tinted || number(item.prim, "inputs:enableColorTemperature", 0) != 0;
    if (object.kind == "spot") // Edge to edge here, and from the middle there.
        object.spotAngle = float(std::round(within(cone * 2, minSpotAngle, maxSpotAngle, object.spotAngle) * 1e4) / 1e4);
    object.castsShadow = number(item.prim, "inputs:shadow:enable", 1) != 0;
    // One of our own says how strong it was.
    if (const double own = number(item.prim, "userProperties:omablend:strength", -1); own >= 0) {
        object.strength = float(std::min(own, double(maxStrength)));
    } else {
        double intensity = number(item.prim, "inputs:intensity", object.kind == "sun" ? 50000 : 1) * std::pow(2, within(number(item.prim, "inputs:exposure", 0), -100, 100, 0));
        // One that isn't told to be as strong whatever its size is stronger
        // the larger it is.
        if (object.kind != "sun" && number(item.prim, "inputs:normalize", 0) == 0 && area > 0)
            intensity *= area;
        m_intensities << QPair<int, double>{int(objects.size()), within(intensity, 0, farthest, 0)};
    }
    objects << object;
}

// What an input is: a number of its own, or where it leads through whatever is
// between, up to an image or a node of another kind.
Reader::Input Reader::input(int prim, const QByteArray &name) {
    Input out;
    QByteArray at = name;
    for (int steps = 0; steps < 32; ++steps) {
        const QVector<QByteArray> targets = m_scene.targets(prim, at);
        if (targets.isEmpty())
            break;
        const QByteArray &target = targets.first();
        const qsizetype dot = target.indexOf('.', target.lastIndexOf('/') + 1);
        const int next = dot < 0 ? -1 : m_scene.find(target.left(dot));
        if (!m_scene.error.isEmpty())
            failed();
        if (next < 0)
            break;
        prim = next;
        at = target.mid(dot + 1);
        if (at.startsWith("outputs:") && m_scene.prim(prim).type == "Shader") {
            out.shader = prim;
            out.id = word(prim, "info:id");
            out.output = at.mid(8);
            return out;
        }
    }
    out.prim = prim, out.name = at;
    value(prim, at, &out.value);
    return out;
}

// The image an input comes from, or none, once the reason is noted.
Reader::Picture Reader::picture(const Input &from) {
    Picture out;
    if (from.shader < 0 || from.id != "UsdUVTexture")
        return out;
    const Input file = input(from.shader, "inputs:file");
    out.asset = file.value.word();
    out.name = QString::fromUtf8(out.asset.right(longestName)).replace('\\', '/').section('/', -1);
    if (out.name.endsWith(']'))
        out.name = out.name.chopped(1).section('[', -1);
    QString why;
    if (out.asset.isEmpty() || !m_scene.file(file.prim, file.name, out.asset, &out.bytes, &why)) {
        gone(out.name.isEmpty() ? QString("one the file names") : out.name, why.isEmpty() ? "it names no file" : why);
        out.bytes.clear();
    }
    out.given = true;
    const auto four = [&](const char *name, Vector *into) {
        const UsdValue read = input(from.shader, name).value;
        for (size_t i = 0; i < 3 && read.numbers.size() == 4; ++i)
            (*into)[i] = within(read.numbers[qsizetype(i)], -1e6, 1e6, (*into)[i]);
    };
    four("inputs:scale", &out.scale);
    four("inputs:bias", &out.bias);
    out.channel = from.output == "g" ? 1 : from.output == "b" ? 2 : 0;
    const auto repeats = [&](const char *name) {
        const QByteArray mode = input(from.shader, name).value.word();
        return mode.isEmpty() || mode == "repeat" || mode == "useMetadata";
    };
    out.laying.repeats[0] = repeats("inputs:wrapS");
    out.laying.repeats[1] = repeats("inputs:wrapT");
    // What says where it lies may be moved on the way, more than once.
    Input st = input(from.shader, "inputs:st");
    for (int steps = 0; steps < 8 && st.shader >= 0; ++steps) {
        if (st.id == "UsdTransform2d") {
            const UsdValue size = input(st.shader, "inputs:scale").value, move = input(st.shader, "inputs:translation").value,
                           turn = input(st.shader, "inputs:rotation").value;
            const double angle = qDegreesToRadians(within(turn.number(), -1e6, 1e6, 0)), c = std::cos(angle), s = std::sin(angle);
            const double x = within(size.number(0, 1), -1e6, 1e6, 1), y = within(size.number(1, 1), -1e6, 1e6, 1);
            const double m[2][3] = {{c * x, -s * y, within(move.number(0), -1e6, 1e6, 0)}, {s * x, c * y, within(move.number(1), -1e6, 1e6, 0)}};
            // Those met later are done first.
            double joined[2][3];
            for (int r = 0; r < 2; ++r) {
                const double *own = out.laying.m[r];
                for (int col = 0; col < 3; ++col)
                    joined[r][col] = own[0] * m[0][col] + own[1] * m[1][col] + (col == 2 ? own[2] : 0);
            }
            std::copy(&joined[0][0], &joined[0][0] + 6, &out.laying.m[0][0]);
            st = input(st.shader, "inputs:in");
        } else {
            if (st.id.startsWith("UsdPrimvarReader"))
                if (const QByteArray set = input(st.shader, "inputs:varname").value.word(); !set.isEmpty())
                    out.laying.set = set;
            break;
        }
    }
    return out;
}

const Surface &Reader::surface(int material) {
    if (const auto found = m_surfaces.find(material); found != m_surfaces.end())
        return found->second;
    Surface &out = m_surfaces[material];
    if (material < 0)
        return out;
    out.name = nameOf(material);
    if (const QString name = shortName(word(material, "userProperties:blender:data_name")).trimmed(); !name.isEmpty())
        out.name = name;
    const Input shader = input(material, "outputs:surface");
    if (shader.id != "UsdPreviewSurface") {
        if (m_left.materials.size() < 200)
            m_left.materials << out.name;
        return out;
    }
    const int prim = shader.shader;
    noteMotion(prim);
    const auto real = [&](const Input &from, double most, double otherwise) { return within(from.value.number(0, otherwise), 0, most, otherwise); };
    const auto rgb = [&](const Input &from, double most, double otherwise) {
        Vector color{otherwise, otherwise, otherwise};
        for (size_t i = 0; i < 3 && from.value.numbers.size() == 3; ++i)
            color[i] = within(from.value.numbers[qsizetype(i)], 0, most, otherwise);
        return color;
    };
    const auto isPicture = [](const Input &from) { return from.shader >= 0 && from.id == "UsdUVTexture"; };

    SceneTexture texture;
    bool laid = false;
    QString why;
    // One that lies otherwise than the first is gone without.
    const auto lies = [&](const Picture &picture) {
        if (picture.bytes.isEmpty())
            return false;
        if (laid && !picture.laying.isLike(out.laying)) {
            m_left.layings = true;
            return false;
        }
        if (!laid)
            out.laying = picture.laying;
        laid = true;
        return true;
    };
    const auto markOf = [&](const Picture &picture, int use, const auto &make) {
        const QPair<QByteArray, int> key(QByteArray::number(quint64(quintptr(picture.bytes.constData()))) + ':' + QByteArray::number(picture.bytes.size()), use);
        if (const auto found = m_marks.constFind(key); found != m_marks.constEnd())
            return *found;
        why.clear();
        const QString mark = make();
        if (mark.isEmpty())
            gone(picture.name, why);
        m_marks.insert(key, mark);
        return mark;
    };

    const Input base = input(prim, "inputs:diffuseColor");
    Vector color = rgb(base, 1, 0.18);
    Picture colored;
    if (isPicture(base)) {
        colored = picture(base);
        for (size_t i = 0; i < 3; ++i)
            color[i] = within(colored.scale[i], 0, 1, 1);
        if (lies(colored))
            texture.image = markOf(colored, 10, [&] { return images.add(colored.name, colored.bytes, &why); });
    } else if (base.shader >= 0) {
        // By vertex, or worked out in some way there is none of here.
        color = {0.8, 0.8, 0.8};
        m_left.colors = m_left.colors || base.id.startsWith("UsdPrimvarReader");
        if (!base.id.startsWith("UsdPrimvarReader"))
            m_left.materials << out.name;
    }

    out.material.metallic = float(real(input(prim, "inputs:metallic"), 1, 0));
    out.material.roughness = float(real(input(prim, "inputs:roughness"), 1, 0.5));
    if (number(prim, "inputs:useSpecularWorkflow", 0) != 0) {
        m_left.specular = true;
        out.material.metallic = 0;
    }
    if (const Input rough = input(prim, "inputs:roughness"); isPicture(rough)) {
        if (const Picture image = picture(rough); lies(image)) {
            const size_t channel = size_t(image.channel);
            const QImage pixels = images.pixels(image.bytes, &why);
            const ChannelLook look = pixels.isNull() ? ChannelLook() : lookAtChannel(pixels, image.channel);
            if (pixels.isNull()) {
                gone(image.name, why);
            } else if (look.even) {
                out.material.roughness = float(within(look.value * image.scale[channel] + image.bias[channel], 0, 1, 0.5));
            } else {
                out.material.roughness = float(within(image.scale[channel], 0, 1, 1));
                texture.roughness = markOf(image, image.channel, [&] {
                    const QString own = image.name.contains("rough", Qt::CaseInsensitive) ? image.name : image.name.section('.', 0, 0) + "-roughness";
                    // One that is grey already is kept as it is.
                    return images.add(own, greyOf(pixels, image.channel), &why);
                });
            }
        }
    }
    if (const Input metal = input(prim, "inputs:metallic"); isPicture(metal)) {
        if (const Picture image = picture(metal); !image.bytes.isEmpty()) {
            const size_t channel = size_t(image.channel);
            const QImage pixels = images.pixels(image.bytes, &why);
            if (pixels.isNull()) {
                gone(image.name, why);
            } else {
                const ChannelLook look = lookAtChannel(pixels, image.channel);
                out.material.metallic = float(within(look.value * image.scale[channel] + image.bias[channel], 0, 1, 0));
                m_left.metal = m_left.metal || !look.even;
            }
        }
    }
    if (const Input normals = input(prim, "inputs:normal"); isPicture(normals)) {
        if (const Picture image = picture(normals); lies(image)) {
            // 0 to 1 stands for -1 to 1, which is twice as much. A map drawn
            // for DirectX has its green the other way up.
            const bool plain = image.scale == Vector{1, 1, 1};
            const double strength = plain ? 1 : std::abs(image.scale[0]) / 2;
            const bool flipped = !plain && image.scale[1] < 0;
            texture.normal = markOf(image, flipped ? 21 : std::abs(strength - 1) < 0.01 ? 20 : 1000 + int(std::min(strength, 100.0) * 1000), [&] {
                if (std::abs(strength - 1) < 0.01 && !flipped)
                    return images.add(image.name, image.bytes, &why);
                QImage pixels = images.pixels(image.bytes, &why);
                if (pixels.isNull())
                    return QString();
                if (flipped) {
                    pixels = pixels.convertToFormat(QImage::Format_RGB32);
                    for (int y = 0; y < pixels.height(); ++y) {
                        QRgb *line = reinterpret_cast<QRgb *>(pixels.scanLine(y));
                        for (int x = 0; x < pixels.width(); ++x)
                            line[x] = qRgb(qRed(line[x]), 255 - qGreen(line[x]), qBlue(line[x]));
                    }
                }
                return images.add(image.name.section('.', 0, 0) + "-normal", strengthened(pixels, std::min(strength, 100.0)), &why);
            });
        }
    }

    const Input solid = input(prim, "inputs:opacity");
    double opacity = isPicture(solid) || solid.shader >= 0 ? 1 : real(solid, 1, 1);
    m_left.cutouts = m_left.cutouts || solid.shader >= 0;
    out.material.ior = float(within(input(prim, "inputs:ior").value.number(0, 1.5), SurfaceMaterial::minIor, SurfaceMaterial::maxIor, SurfaceMaterial::defaultIor));
    // Glass goes out as see-through, with how much of that it was beside it.
    if (const double glass = number(material, "userProperties:omablend:transmission", 0); glass > 0 && glass <= 1) {
        out.material.transmission = float(glass);
        opacity = glass < 1 ? std::min(1.0, opacity / (1 - glass)) : 1;
    }
    const auto layer = [&](const QString &field, const UsdValue &read) {
        if (read.numbers.size() == 1)
            setLayer(&out.material.layers, field, read.numbers.first());
        else if (read.numbers.size() == 3)
            setLayer(&out.material.layers, field, colorOf({within(read.numbers[0], 0, 1, 1), within(read.numbers[1], 0, 1, 1), within(read.numbers[2], 0, 1, 1)}).name());
    };
    if (const Input coat = input(prim, "inputs:clearcoat"); real(coat, 1, 0) > 0) {
        layer("clearcoat", coat.value);
        const Input rough = input(prim, "inputs:clearcoatRoughness");
        out.material.layers.clearcoatRoughness = float(real(rough, 1, 0.01));
    }
    for (const QString &field : layerFields())
        if (const QByteArray name = "userProperties:omablend:" + field.toLatin1(); m_scene.has(material, name)) {
            UsdValue read;
            if (value(material, name, &read))
                layer(field, read);
        }

    const Input glow = input(prim, "inputs:emissiveColor");
    const auto other = [&](const QString &kind) {
        if (!m_left.maps.contains(kind) && m_left.maps.size() < 12)
            m_left.maps << kind;
    };
    if (isPicture(glow)) {
        // One that glows with its colour's image is as a glowing object with a
        // texture is here.
        const Picture image = picture(glow);
        if (image.asset == colored.asset && !texture.image.isEmpty() && image.laying.isLike(colored.laying)) {
            Vector much{0, 0, 0};
            for (size_t i = 0; i < 3; ++i)
                much[i] = within(image.scale[i], 0, SurfaceMaterial::maxEmission, 0);
            takeGlow(much, &color, &out.material);
        } else {
            other("emissiveColor");
        }
    } else if (glow.shader < 0) {
        takeGlow(rgb(glow, SurfaceMaterial::maxEmission, 0), &color, &out.material);
    }
    for (const char *kind : {"specularColor", "clearcoat", "clearcoatRoughness", "ior", "occlusion", "displacement"})
        if (input(prim, QByteArray("inputs:") + kind).shader >= 0)
            other(kind);

    out.color = colorOf(color, opacity);
    if (texture.image.isEmpty() && (!texture.normal.isEmpty() || !texture.roughness.isEmpty()))
        texture.image = images.white();
    if (!texture.image.isEmpty())
        out.material.texture = texture;
    return out;
}

Place Reader::worldAt(int link, double time) {
    QVector<int> chain;
    for (int at = link; at >= 0; at = m_links[size_t(at)].above) {
        if (!m_links[size_t(at)].moves) {
            chain << at;
            break;
        }
        chain << at;
    }
    Place out;
    for (auto at = chain.crbegin(); at != chain.crend(); ++at) {
        const Link &one = m_links[size_t(*at)];
        if (!one.moves) {
            out = one.rest;
            continue;
        }
        for (const Op &op : one.ops)
            out = out * op.at(time);
        m_moves += one.ops.size();
    }
    m_moves += chain.size();
    return out;
}

// Keeps of a run of values only those that aren't on the straight line between
// the ones kept.
std::vector<bool> worthKeeping(const std::vector<int> &frames, const QVector<QVector3D> &values, float slack) {
    std::vector<bool> kept(size_t(values.size()), false);
    kept.front() = kept.back() = true;
    qint64 left = 50 * qint64(values.size());
    std::vector<std::pair<qsizetype, qsizetype>> spans{{0, values.size() - 1}};
    while (!spans.empty()) {
        const auto [from, to] = spans.back();
        spans.pop_back();
        // Cut in two each time they are gone through some 14 times. A path made
        // so that only its end comes off would take as many as there are
        // frames, and is kept as it is instead.
        if ((left -= to - from) < 0) {
            std::fill(kept.begin() + from, kept.begin() + to, true);
            continue;
        }
        float most = slack;
        qsizetype worst = -1;
        for (qsizetype i = from + 1; i < to; ++i) {
            const float share = float(frames[size_t(i)] - frames[size_t(from)]) / float(frames[size_t(to)] - frames[size_t(from)]);
            const QVector3D off = values[i] - (values[from] + (values[to] - values[from]) * share);
            const float far = std::max({std::abs(off.x()), std::abs(off.y()), std::abs(off.z())});
            if (far > most)
                most = far, worst = i;
        }
        if (worst >= 0) {
            kept[size_t(worst)] = true;
            spans.push_back({from, worst});
            spans.push_back({worst, to});
        }
    }
    return kept;
}

bool Reader::keysOf(int row, const std::vector<double> &frames, double speed, double shift) {
    SceneObject &object = objects[row];
    const Item &item = m_items[size_t(row)];
    // What carries it, when that moves too.
    int above = item.above;
    while (above >= 0 && objects[above].kind.isEmpty())
        above = m_items[size_t(above)].above;
    const bool carried = above >= 0 && m_links[size_t(m_items[size_t(above)].link)].moves;
    const int aboveLink = above >= 0 ? m_items[size_t(above)].link : -1;
    const bool shaped = object.hasMesh();
    Place unshaped;
    const Place &shape = m_shapeOf[size_t(row)];
    Place back;
    const bool wasBaked = m_isBaked[size_t(row)];
    if (wasBaked) {
        // Its shape has the place it had at rest in it, but for where that is.
        unshaped = shape;
        unshaped.at[0] = unshaped.at[1] = unshaped.at[2] = 0;
        if (!inverse(unshaped, &back))
            return true;
    }
    std::vector<int> whole;
    QVector<QVector3D> positions, rotations, scales;
    for (const double frame : frames) {
        const double time = (frame - shift) / speed;
        Place at = worldAt(item.link, time);
        if (carried) {
            Place undone;
            if (!inverse(worldAt(aboveLink, time), &undone)) {
                // Squashed flat, it can't say where others are under it.
                object.parent = 0;
                return keysOf(row, frames, speed, shift);
            }
            at = m_links[size_t(aboveLink)].rest * undone * at;
        }
        if (m_moves > maxMoves) {
            m_left.budget = true;
            return true;
        }
        if (!at.isWithinReach())
            return refuse(QString("its prim \"%1\" moves too far away.").arg(item.name.left(60)));
        QVector3D rotation = object.rotation, scale = object.scale;
        const QVector3D last = rotations.isEmpty() ? object.rotation : rotations.last();
        if (!shaped) {
            rotation = facing(at);
        } else {
            Place own = enlarged(at, 1 / m_inShapes);
            if (wasBaked)
                own = own * back;
            if (!split(own, m_links[size_t(item.link)].signs, &rotation, &scale))
                rotation = last, scale = scales.isEmpty() ? object.scale : scales.last(), m_left.ops = true;
        }
        whole.push_back(int(frame));
        positions << positionOf(at);
        rotations << nearestSameTurn(rotation, last);
        scales << scale;
    }
    const auto keep = [&](Channel channel, const QVector<QVector3D> &values, const QVector3D &rest, float slack) {
        if (std::all_of(values.cbegin(), values.cend(), [&](const QVector3D &value) {
                const QVector3D off = value - rest;
                return std::max({std::abs(off.x()), std::abs(off.y()), std::abs(off.z())}) <= slack;
            }))
            return;
        const std::vector<bool> kept = worthKeeping(whole, values, slack);
        Track track;
        track.channel = channel;
        for (qsizetype i = 0; i < values.size() && track.keys.size() < maxKeysPerTrack; ++i)
            if (kept[size_t(i)])
                track.keys << Key{whole[size_t(i)], values[i], Ease::Linear};
        // One that is still where it isn't at rest needs a key all the same.
        if (track.keys.size() == 2 && track.keys[0].value == track.keys[1].value)
            track.keys.removeLast();
        object.tracks << track;
        keyed = true;
    };
    float reach = 1;
    for (const QVector3D &position : std::as_const(positions))
        reach = std::max({reach, std::abs(position.x()), std::abs(position.y()), std::abs(position.z())});
    float size = 0;
    for (const QVector3D &scale : std::as_const(scales))
        size = std::max({size, std::abs(scale.x()), std::abs(scale.y()), std::abs(scale.z())});
    keep(Channel::Position, positions, object.position, 1e-5f * reach);
    keep(Channel::Rotation, rotations, object.rotation, 3e-3f);
    if (shaped)
        keep(Channel::Scale, scales, object.scale, 1e-5f * size);
    return true;
}

void Reader::takeMotion() {
    const UsdLayer &root = m_scene.root();
    const double said = root.timeCodesPerSecond > 0 ? root.timeCodesPerSecond : root.framesPerSecond > 0 ? root.framesPerSecond : 24;
    timing.fps = int(within(std::round(said), Timing::minFps, Timing::maxFps, 24));
    // A film's 23.976 is as good as 24, and keeps its frames whole.
    const double speed = std::abs(said - timing.fps) < 0.5 ? 1 : timing.fps / said;

    // When something moves, over everything above it.
    std::vector<std::pair<double, double>> spans(m_links.size(), {INFINITY, -INFINITY});
    double least = INFINITY, most = -INFINITY;
    for (size_t i = 0; i < m_links.size(); ++i) {
        const Link &link = m_links[i];
        auto &[from, to] = spans[i];
        if (link.above >= 0)
            spans[i] = spans[size_t(link.above)];
        for (const Op &op : link.ops)
            if (!op.times.isEmpty())
                from = std::min(from, op.times.first() * speed), to = std::max(to, op.times.last() * speed);
        if (link.moves)
            least = std::min(least, from), most = std::max(most, to);
    }
    if (!(least <= most))
        return;
    double start = root.hasStart ? root.startTime * speed : least, end = root.hasEnd ? root.endTime * speed : most;
    if (!std::isfinite(start) || !std::isfinite(end) || end < start)
        start = least, end = most;
    // There are no frames before 0 here, so all of it is moved on.
    const double first = std::min(least, start), shift = first < 0 ? std::ceil(-first) : 0;
    if (std::max(most, end) + shift > Timing::maxFrame) {
        m_left.budget = true;
        return;
    }
    timing.first = int(std::floor(start + shift));
    timing.last = std::max(timing.first, int(std::ceil(end + shift)));
    for (int row = 0; row < objects.size(); ++row) {
        const Item &item = m_items[size_t(row)];
        if (objects[row].kind.isEmpty() || !m_links[size_t(item.link)].moves)
            continue;
        const auto [from, to] = spans[size_t(item.link)];
        const int low = int(std::floor(from + shift)), high = int(std::ceil(to + shift));
        // Every frame, unless there are more than can be kept.
        const int step = 1 + (high - low) / maxKeysPerTrack;
        std::vector<double> frames;
        for (int frame = low; frame < high; frame += step)
            frames.push_back(frame);
        frames.push_back(high);
        if (!keysOf(row, frames, speed, shift))
            return;
    }
}

QStringList sorted(const QSet<QString> &names) {
    QStringList out(names.cbegin(), names.cend());
    out.sort();
    return out;
}

QStringList Reader::leftOut() const {
    QStringList out;
    if (!m_scene.missing.isEmpty()) {
        const qsizetype more = m_scene.missing.size() - 5;
        out << QString("What it refers to that can't be had was left out: %1%2.")
                   .arg(m_scene.missing.mid(0, 5).join(", "), more > 0 ? QString(" and %1 more").arg(more) : QString());
    }
    if (!m_left.solids.isEmpty())
        out << QString("Shapes given by their measures alone were left out: %1. Turn them into meshes before exporting to bring them in.").arg(sorted(m_left.solids).join(", "));
    if (!m_left.kinds.isEmpty())
        out << QString("Things Omablend has no kind of were left out: %1.").arg(sorted(m_left.kinds).join(", "));
    if (!m_left.materials.isEmpty())
        out << QString("Materials that aren't a UsdPreviewSurface, or are worked out by other nodes, are plain here: %1.").arg(namedShort(sorted(m_left.materials)));
    if (m_left.collections)
        out << "Materials bound to collections were left out.";
    if (m_left.specular)
        out << "Colours of reflections were left out; Omablend has metal instead.";
    if (!m_left.textures.isEmpty())
        out << unreadTextures(m_left.textures);
    if (!m_left.maps.isEmpty())
        out << QString("Images for what Omablend has no map of were left out: %1.").arg(m_left.maps.join(", "));
    if (!m_left.crowded.isEmpty())
        out << crowdedObjects(m_left.crowded);
    if (m_left.metal)
        out << "Images of which parts are metal were left out; each surface is as most of its image is.";
    if (m_left.cutouts)
        out << "See-through parts of images are drawn solid.";
    if (m_left.layings)
        out << "Images laid differently from their surface's first one were left out.";
    if (m_left.unlaid)
        out << "Textures of meshes without texture coordinates were left out.";
    if (m_left.edges)
        out << "Images that shouldn't repeat do, where a surface reaches past their edge.";
    if (m_left.colors)
        out << "Vertex colours were left out.";
    if (!m_left.primvars.isEmpty())
        out << QString("Primvars of kinds Omablend has no attributes of were left out: %1.").arg(namedShort(m_left.primvars));
    if (m_left.subdivision)
        out << "Subdivision was left out; shapes are as they are without it.";
    if (m_left.skins)
        out << "Bones and skins were left out; skinned meshes stand unbent.";
    if (m_left.morphs)
        out << "Blend shapes were left out; shapes are as they are without them.";
    if (m_left.motion)
        out << "Of animation only places, turns and scales came in; the rest is as it is at rest.";
    if (m_left.splines)
        out << "Animation curves (splines) were left out; what they move is where the file has it at rest.";
    if (m_scene.hasClips)
        out << "Animation from other files (value clips) was left out.";
    if (m_left.budget)
        out << "Some of the motion was left out, as there is more of it than Omablend imports.";
    if (m_left.ops)
        out << "Some transforms that Omablend can't hold were left out.";
    if (m_left.instancers)
        out << "Some instances name no shape or place, and were left out.";
    if (m_left.groups)
        out << "Empty prims that held others were left out; what they held is where it was.";
    if (m_left.purposes)
        out << "Prims meant as guides or stand-ins were left out.";
    if (m_left.orthographic)
        out << "Orthographic cameras were left out.";
    if (!m_left.lights.isEmpty())
        out << QString("Lights of kinds Omablend has none of were left out: %1.").arg(sorted(m_left.lights).join(", "));
    if (m_left.tinted)
        out << "Colour temperatures of lights were left out.";
    if (!m_intensities.isEmpty())
        out << "Lights were given Omablend's own strengths, in the file's proportions.";
    return out;
}
} // namespace

bool isUsdPath(const QString &path) {
    for (const char *ending : {".usd", ".usda", ".usdc", ".usdz"})
        if (path.endsWith(QLatin1StringView(ending), Qt::CaseInsensitive))
            return true;
    return false;
}

ObjImport readUsd(const QString &path, qint64 limit) {
    ObjImport result;
    const QString name = QFileInfo(path).fileName();
    result.file = name.isEmpty() ? path : name;
    Reader reader(path, limit);
    if (reader.read(path)) {
        result.objects = reader.objects;
        result.droppedFaces = reader.droppedFaces;
        result.images = reader.images.images;
        result.leftOut = reader.leftOut();
        result.keyed = reader.keyed;
        result.timing = reader.timing;
    } else {
        result.error = {reader.error.kind, QStringList{result.file} + reader.error.args};
    }
    return result;
}
