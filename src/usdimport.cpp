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
#include "importmotion.h"
#include "importparts.h"
#include "leftout.h"
#include "lights.h"
#include "materiallayers.h"
#include "meshedit.h"
#include "picking.h"
#include "shapekeys.h"
#include "shownscene.h"
#include "skin.h"
#include "texcoords.h"
#include "usdscene.h"
#include "usdskel.h"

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
// The weights bones have for points, and the moves of points in shapes, held in all.
constexpr qint64 maxHeld = 64ll * 1024 * 1024;
// And of those, in the shapes of meshes that have their points for each frame.
constexpr qint64 maxFlowing = 16 * 1000 * 1000;
// Numbers that are kept for the animations of all skeletons.
constexpr qint64 maxLed = 16 * 1000 * 1000;
// Places of bones, and of what goes with them, for all frames.
constexpr qint64 maxSeen = 4 * 1000 * 1000;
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
// The same place with its shape that many times larger.
Place enlarged(Place place, double times) {
    for (auto &row : place.m)
        for (double &part : row)
            part *= times;
    return place;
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
            blendTurns(a, b, share, mixed.data());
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
    int binding = 0; // Which of m_bindings has its skin.
    int rig = -1;    // The bones it follows, if any.
    QByteArray id, over; // Of one Omablend wrote: its lasting id, and that of its parent where the file has it elsewhere.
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
    bool shadedNear = false, lostNormals = false; // Whether its normals are others here, or broken.
    // The joints that hold each point, by the mesh's own list, the one with the
    // most first and -1 for none.
    QVector<std::array<int, mostInfluences>> joints;
    QVector<std::array<float, mostInfluences>> weights;
    QVector<QByteArray> tokens; // What an animation calls each of its shapes.
    // For one with its points at each frame, when it has each shape, the first
    // of them being at the first time, and -1 for the mesh as it is at rest.
    QVector<QPair<double, int>> flow;
};

// A skeleton where the scene shows it, and the bones made of it.
struct Rig {
    int prim = 0, link = 0, animation = -1, root = 0;
    UsdSkeleton skeleton;
    UsdSkelMotion motion;
    QVector<ImportedBone> bones; // For each joint, though some are none.
    QVector<int> rows;           // Where in the list each is, or -1.
    QVector<int> mapped;         // Where the animation has each joint, or -1.
    QVector<int> itself;         // Or the mesh that is there for points that follow no bone.
    std::vector<Place> after;    // What takes a joint's place now to its bone's,
    std::vector<bool> goes;      // for those it can be said of.
    bool holds = false, shapes = false; // Whether a mesh follows it, and whether one has its shapes by it.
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
        int binding = 0;
    };
    bool walk();
    bool visit(Visit next, std::vector<Visit> *waiting);
    bool linkOf(int prim, int above, int *out);
    bool readOp(int prim, QByteArray name, Op *out, bool *known);
    bool goInto(Visit *at);
    std::vector<bool> goWithBones() const;
    bool instances(const Visit &by, std::vector<Visit> *waiting);
    bool bindingOf(int prim, int *material);
    bool add(const Visit &at, int nameFrom, int *item);
    QString nameOf(int prim);
    void noteMotion(int prim);
    void settleUnit(double unit);

    // Bones.
    bool skeletonAt(Visit at);
    bool bindSkins();
    bool standRigs();
    bool relate();
    bool takeInfluences(const UsdBinding &binding, qint64 points, const QVector<int> &pointAt, const QString &where, Model *model);
    bool takeShapes(int prim, qint64 points, const QVector<int> &pointAt, const QString &where, Model *model);
    bool takeFlow(int prim, const UsdValue &rest, const QVector<int> &pointAt, const QString &where, Model *model);
    bool holdBy(const Item &item, const Model &model, SceneObject *object);
    UsdSkelMotion *motionOf(const Item &item);
    bool wrong(const QString &why) { return m_scene.error.isEmpty() ? refuse(why) : failed(); }
    bool ledBy(int prim, UsdSkelMotion *motion);
    bool placeRig(Rig *rig, double time, std::vector<Place> *places);
    bool seeRigs(double speed, double shift);
    void takeFlows(double speed, double shift);

    // Making the objects.
    bool addMesh(const Item &item, int row);
    bool readMesh(int prim, int material, const UsdBinding &binding, const Model **out);
    bool subsetsOf(int prim, int material, qsizetype faces, QVector<int> *materials, QVector<int> *ofFaces, QByteArray *key);
    bool readUvs(int prim, const QByteArray &set, const PolyMesh &shape, const QVector<int> &cornerAt, const QVector<int> &faceAt, qint64 corners,
                 qint64 faces, qint64 points, const QVector<int> &pointAt, QVector<double> *out, bool *found);
    bool spread(int prim, const QByteArray &name, int width, qint64 points, qint64 faces, qint64 corners, UsdValue *values, QVector<int> *order,
                AttributeOn *on, bool *fits);
    bool ownMarks(int prim, const QVector<int> &pointAt, const PolyMesh &mesh, QVector<float> *sharp);
    bool takeNormals(int prim, qint64 points, qint64 faces, qint64 corners, const QVector<int> &pointAt, const QVector<int> &faceAt,
                     const QVector<int> &cornerAt, Model *model);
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
        std::array<double, 4> scale{1, 1, 1, 1}, bias{0, 0, 0, 0};
        int channel = 0; // Red to blue, and alpha.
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
    std::vector<UsdBinding> m_bindings{1};
    std::vector<Rig> m_rigs;
    std::map<int, UsdSkelMotion> m_motions; // Of those that only move shapes, by prim.
    std::vector<const Model *> m_modelOf;   // For each object, if it is a mesh.
    int m_roots = 0;
    qint64 m_held = 0, m_flowing = 0;
    qint64 m_visits = 0, m_led = 0, m_elements = 0, m_facesRead = 0, m_facesPlaced = 0, m_moves = 0, m_ops = 0;
    QSet<QByteArray> m_holders; // Ids of prims with nothing of their own in them.
    double m_inShapes = 1; // How much of the unit goes into the shapes.
    double m_unit = 1;
    std::unordered_map<int, Surface> m_surfaces;
    std::map<QByteArray, Model> m_models;
    QHash<QPair<QByteArray, int>, QString> m_marks;
    QVector<QPair<int, double>> m_intensities;

    struct {
        QStringList textures, maps, crowded, primvars, unbound, skewed, flows, shadedNear, lostNormals;
        QSet<QString> kinds, solids, lights, materials;
        bool layings = false, unlaid = false, edges = false, colors = false, morphs = false, betweens = false,
             motion = false, splines = false, subdivision = false, purposes = false, groups = false, collections = false,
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
    if (!bindSkins())
        return false;
    settleUnit(m_unit);
    if (!standRigs())
        return false;
    for (size_t i = 0; i < m_items.size(); ++i) {
        const Item &item = m_items[i];
        const QByteArray &type = m_scene.prim(item.prim).type;
        m_shapeOf.emplace_back();
        m_isBaked.push_back(false);
        m_modelOf.push_back(nullptr);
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
    for (const Rig &rig : m_rigs)
        for (int joint = 0; joint < rig.rows.size(); ++joint)
            if (rig.rows[joint] >= 0) {
                objects << boneOf(rig.bones[joint]);
                const int above = rig.skeleton.joints[joint].parent;
                objects.last().parent = above >= 0 ? rig.rows[above] + 1 : 0;
            }
    if (!relate())
        return false;
    takeMotion();
    if (error.kind != SceneError::None)
        return false;
    balanceLights(&objects, m_intensities);
    // The items that made nothing, with no faces or of a light that isn't one,
    // have been kept until here so that rows and items go together. A parent
    // goes before what is under it.
    QVector<int> rows(objects.size() + 1, 0);
    QVector<SceneObject> kept;
    std::vector<bool> met(size_t(objects.size()), false);
    for (int i = 0; i < objects.size(); ++i) {
        QVector<int> chain;
        for (int at = i; at >= 0 && !met[size_t(at)]; at = objects[at].parent - 1)
            met[size_t(at)] = true, chain << at;
        for (auto at = chain.crbegin(); at != chain.crend(); ++at)
            if (!objects[*at].kind.isEmpty()) {
                kept << objects[*at];
                rows[*at + 1] = int(kept.size());
            }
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
        // How a mesh bends is seen to where it is read.
        static const QSet<QByteArray> bending{"points", "normals", "extent", "velocities", "accelerations", "primvars:normals", "faceVertexCounts", "faceVertexIndices"};
        if (m_left.motion || name.startsWith("xformOp:") || name.startsWith("userProperties:") || bending.contains(name))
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
    made.binding = at.binding;
    made.id = word(nameFrom, "userProperties:omablend:id");
    made.over = word(nameFrom, "userProperties:omablend:parent");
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
    static const QSet<QByteArray> inert{"Material", "Shader", "NodeGraph", "GeomSubset", "SkelAnimation", "BlendShape", "RenderSettings", "RenderProduct",
                                        "RenderVar", "PhysicsScene", "Backdrop"};
    if (inert.contains(prim.type) || prim.type.startsWith("Physics"))
        return true;
    // It is one whether it is there to be seen or as a guide.
    if (prim.type == "Skeleton")
        return skeletonAt(next);
    if (const QByteArray purpose = word(next.prim, "purpose"); purpose == "guide" || purpose == "proxy") {
        m_left.purposes = true;
        return true;
    }
    if (error.kind != SceneError::None)
        return false;
    if (!goInto(&next))
        return false;
    if (prim.type == "SkelRoot") {
        // One of its own for each time it is shown.
        m_bindings.push_back(m_bindings[size_t(next.binding)]);
        next.binding = int(m_bindings.size()) - 1;
        m_bindings.back().root = ++m_roots;
    }
    if (prim.type == "PointInstancer")
        return instances(next, waiting);
    const QVector<int> *found = m_scene.childrenOf(next.prim);
    if (!found)
        return failed();
    const QVector<int> children = *found;

    int above = next.above;
    bool skipped = next.skipped;
    int merged = -1, through = -1;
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
        // Omablend has one with shapes and no bones in a SkelRoot of its name.
        for (const int child : children) {
            const UsdScene::Prim one = m_scene.prim(child);
            if (merged >= 0 || !said || !one.isActive || !one.isDefined || one.type != "SkelRoot" || one.name != prim.name)
                continue;
            const QVector<int> *inside = m_scene.childrenOf(child);
            if (!inside)
                return failed();
            for (const int mesh : *inside)
                if (const UsdScene::Prim &its = m_scene.prim(mesh); its.isActive && its.isDefined && its.type == "Mesh" && its.name == prim.name)
                    merged = mesh, through = child;
        }
        if (merged >= 0) {
            Visit shape = next;
            if (through >= 0) {
                shape.prim = through;
                if (!goInto(&shape))
                    return false;
                m_bindings[size_t(shape.binding)].root = ++m_roots;
                const QVector<int> *beside = m_scene.childrenOf(through);
                if (!beside)
                    return failed();
                const QVector<int> others = *beside;
                for (const int other : others)
                    if (other != merged)
                        waiting->push_back({other, shape.link, above, shape.hidden, false, shape.material, shape.binding});
            }
            shape.prim = merged;
            if (++m_visits > maxVisits)
                return refuse("its references and instances show more prims than Omablend imports.");
            const QByteArray purpose = word(merged, "purpose");
            if (purpose == "guide" || purpose == "proxy") {
                m_left.purposes = true;
            } else {
                if (!goInto(&shape) || !add(shape, next.prim, &above))
                    return false;
                skipped = false;
                const QVector<int> *inside = m_scene.childrenOf(merged);
                if (!inside)
                    return failed();
                const QVector<int> under = *inside;
                for (auto child = under.crbegin(); child != under.crend(); ++child)
                    waiting->push_back({*child, shape.link, above, shape.hidden, false, shape.material, shape.binding});
            }
        } else {
            // One at the very top holds everything, which is no loss.
            // Omablend has its bones there too, for what hangs from them; which
            // are bones isn't known yet, see relate().
            if (const QByteArray own = word(next.prim, "userProperties:omablend:id"); own.isEmpty())
                skipped = skipped || (prim.type == "Xform" && prim.depth > 1 && !children.isEmpty());
            else if (!children.isEmpty())
                m_holders << own;
        }
    }
    for (auto child = children.crbegin(); child != children.crend(); ++child)
        if (*child != merged && *child != through)
            waiting->push_back({*child, next.link, above, next.hidden, skipped, next.material, next.binding});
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
        waiting->push_back({prim, int(m_links.size()), by.above, by.hidden, by.skipped, by.material, by.binding});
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
        how = name == "normals" ? "vertex" : "constant";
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

// The edges marked sharp in a file of Omablend's own, as pairs of its points.
// Any that aren't there have nothing to mark.
bool Reader::ownMarks(int prim, const QVector<int> &pointAt, const PolyMesh &mesh, QVector<float> *sharp) {
    const QByteArray name = "userProperties:omablend:sharpEdges";
    UsdValue pairs;
    if (!m_scene.has(prim, name))
        return true;
    if (!value(prim, name, &pairs) || !spend(pairs.numbers.size()))
        return false;
    const QVector<MeshEdge> edges = meshEdges(mesh);
    sharp->fill(0, edges.size());
    const auto pointOf = [&](double at) { return at >= 0 && at < double(pointAt.size()) ? pointAt[qsizetype(at)] : -1; };
    for (qsizetype i = 0; i + 1 < pairs.numbers.size(); i += 2) {
        const int a = pointOf(pairs.numbers[i]), b = pointOf(pairs.numbers[i + 1]);
        if (const qsizetype at = a >= 0 && b >= 0 ? edgeNumber(edges, makeEdge(a, b)) : -1; at >= 0)
            (*sharp)[at] = 1;
    }
    if (!sharp->contains(1.0f))
        sharp->clear();
    return true;
}

// Has the object shaded as the normals of the file have it.
bool Reader::takeNormals(int prim, qint64 points, qint64 faces, qint64 corners, const QVector<int> &pointAt, const QVector<int> &faceAt,
                         const QVector<int> &cornerAt, Model *model) {
    const PolyMesh &mesh = model->object.mesh;
    const QByteArray name = m_scene.has(prim, "primvars:normals") ? "primvars:normals" : "normals";
    UsdValue values;
    QVector<int> order;
    AttributeOn on = AttributeOn::Corner;
    bool fits = false;
    if (!spread(prim, name, 3, points, faces, corners, &values, &order, &on, &fits))
        return false;
    Shading &shading = model->object.material.shading;
    if (values.isEmpty()) {
        // USD has a mesh of plain faces with no normals drawn faceted, and says
        // that a subdivision makes its own, which are smooth.
        const QByteArray scheme = word(prim, "subdivisionScheme");
        shading = scheme == "none" || scheme == "bilinear" ? Shading::Flat : Shading::Smooth;
        return true;
    }
    QVector<QVector3D> normals;
    normals.reserve(cornerAt.size());
    const auto put = [&](int at) {
        const double *n = values.numbers.constData() + 3 * qsizetype(at);
        normals << fileNormal(n[0], n[1], n[2]);
        return std::isfinite(n[0] + n[1] + n[2]);
    };
    if (fits) {
        QVector<int> from(mesh.vertices.size());
        for (int i = 0; i < pointAt.size(); ++i)
            if (pointAt[i] >= 0)
                from[pointAt[i]] = i;
        qsizetype corner = 0;
        for (qsizetype f = 0; f < mesh.faces.size() && fits; ++f) {
            bool whole = true;
            for (const int point : mesh.faces[f]) {
                fits = fits && put(order[on == AttributeOn::Corner ? cornerAt[corner] : on == AttributeOn::Face ? faceAt[f] : from[point]]);
                whole = whole && !normals.last().isNull();
                ++corner;
            }
            // Tools give a face with no area a normal with no length.
            fits = fits && (whole || faceNormal(mesh, int(f)).isNull());
        }
    }
    if (!fits) {
        model->lostNormals = true;
        return true;
    }
    // What gives the same normals now may not once the mesh bends, so what is
    // tried first is what the file has it be: Omablend's own by its word.
    ShadingWay own{on == AttributeOn::Face ? Shading::Flat : on == AttributeOn::Point ? Shading::Smooth : Shading::Auto, {}};
    if (const QByteArray said = word(prim, "userProperties:omablend:shading"); shadingFromName(QString::fromUtf8(said.left(20)), &own.shading)
        && !ownMarks(prim, pointAt, mesh, &own.sharp))
        return false;
    QVector<ShadingWay> tried{own};
    for (const Shading one : {Shading::Auto, Shading::Smooth, Shading::Flat})
        if (one != own.shading || !own.sharp.isEmpty())
            tried << ShadingWay{one, {}};
    const ShadingFound found = shadingBy(mesh, normals, tried);
    shadeBy(&model->object, found);
    model->shadedNear = !found.near;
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
        if (own.startsWith("skel:"))
            continue;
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

bool Reader::readMesh(int prim, int material, const UsdBinding &binding, const Model **out) {
    // What it is made of, by where in the files that is: a thing shown a
    // thousand times is read once.
    QByteArray key;
    for (const char *name : {"points", "faceVertexCounts", "faceVertexIndices", "holeIndices", "orientation", "creaseIndices", "normals", "subdivisionScheme", "userProperties:omablend:shading", "userProperties:omablend:sharpEdges"})
        key += m_scene.identityOf(prim, name);
    for (const QByteArray &name : m_scene.propertiesOf(prim))
        if (name.startsWith("primvars:"))
            key += name + '=' + m_scene.identityOf(prim, name);
    for (const auto &[from, name] : {std::pair(binding.indices, "primvars:skel:jointIndices"), std::pair(binding.weights, "primvars:skel:jointWeights")})
        if (from >= 0)
            key += m_scene.identityOf(from, name);
    for (const QByteArray &target : m_scene.targets(prim, "skel:blendShapeTargets")) {
        const int shape = m_scene.find(target);
        key += shape < 0 ? QByteArray("-;") : m_scene.identityOf(shape, "offsets") + m_scene.identityOf(shape, "pointIndices");
    }
    if (!m_scene.error.isEmpty())
        return failed();
    key += m_scene.identityOf(prim, "skel:blendShapes");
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
    if (!takeNormals(prim, vertexCount, faceCount, cornerCount, pointAt, faceAt, cornerAt, &model))
        return false;
    return takeInfluences(binding, vertexCount, pointAt, where, &model) && takeShapes(prim, vertexCount, pointAt, where, &model)
        && (!model.joints.isEmpty() || !model.tokens.isEmpty() || takeFlow(prim, points, pointAt, where, &model));
}

bool Reader::addMesh(const Item &item, int row) {
    const Model *model = nullptr;
    if (!readMesh(item.prim, item.material, m_bindings[size_t(item.binding)], &model))
        return false;
    m_modelOf.back() = model;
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
    if (model->shadedNear)
        m_left.shadedNear << item.name;
    if (model->lostNormals)
        m_left.lostNormals << item.name;
    if (!holdBy(item, *model, &object))
        return false;
    objects << object;
    return true;
}

void Reader::addCamera(const Item &item) {
    SceneObject object;
    object.parent = item.above + 1;
    object.kind.clear();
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
    if (word(item.prim, "projection") == "orthographic") {
        // The film is then what it shows, in tenths as well, and has no angle.
        const double height = film / 10 * lengthOf(place, 1);
        object.parallelHeight = parallelHeightFrom(std::isfinite(height) && height > 0 ? std::round(height * 1e5) / 1e5 : 1);
        object.fieldOfView = float(within(number(item.prim, "userProperties:omablend:fov", 50), minFieldOfView, maxFieldOfView, 50));
    }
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
    const auto four = [&](const char *name, std::array<double, 4> *into) {
        const UsdValue read = input(from.shader, name).value;
        for (size_t i = 0; i < 4 && read.numbers.size() == 4; ++i)
            (*into)[i] = within(read.numbers[qsizetype(i)], -1e6, 1e6, (*into)[i]);
    };
    four("inputs:scale", &out.scale);
    four("inputs:bias", &out.bias);
    out.channel = from.output == "g" ? 1 : from.output == "b" ? 2 : from.output == "a" ? 3 : 0;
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

    // What one channel of an image is called, unless the whole of it is for that.
    const auto ownName = [](const Picture &picture, const char *what) {
        return picture.name.contains(QLatin1StringView(what), Qt::CaseInsensitive) ? picture.name : nameOfChannel(picture.name, QString::fromLatin1(what));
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
        if (const Picture image = picture(metal); lies(image)) {
            const size_t channel = size_t(image.channel);
            const QImage pixels = images.pixels(image.bytes, &why);
            if (pixels.isNull()) {
                gone(image.name, why);
            } else {
                const ChannelLook look = lookAtChannel(pixels, image.channel);
                out.material.metallic = float(within((look.even ? look.value : 1) * image.scale[channel] + (look.even ? image.bias[channel] : 0), 0, 1, 0));
                if (!look.even)
                    texture.metallic = markOf(image, 100 + image.channel, [&] { return images.add(ownName(image, "metal"), greyOf(pixels, image.channel), &why); });
            }
        }
    }
    if (const Input normals = input(prim, "inputs:normal"); isPicture(normals)) {
        if (const Picture image = picture(normals); lies(image)) {
            // 0 to 1 stands for -1 to 1, which is twice as much. A map drawn
            // for DirectX has its green the other way up.
            const bool plain = image.scale[0] == 1 && image.scale[1] == 1 && image.scale[2] == 1;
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
    if (isPicture(solid)) {
        const double threshold = real(input(prim, "inputs:opacityThreshold"), 1, 0);
        const Picture image = picture(solid);
        const size_t channel = size_t(image.channel);
        // The colour image's own alpha, or a picture of its own.
        const bool own = image.channel == 3 && image.asset == colored.asset && !texture.image.isEmpty() && image.laying.isLike(colored.laying);
        if (own || lies(image)) {
            const QImage pixels = images.pixels(image.bytes, &why);
            const QImage grey = pixels.isNull() || own ? pixels : greyOf(pixels, image.channel);
            if (pixels.isNull()) {
                gone(image.name, why);
            } else if (const TextureAlpha alpha = alphaOf(grey, !own); alpha != TextureAlpha::Unsaid) {
                if (!own)
                    texture.opacity = markOf(image, 200 + image.channel, [&] { return images.add(ownName(image, "opacity"), grey, &why); });
                if (own || !texture.opacity.isEmpty()) {
                    opacity = within(image.scale[channel], 0, 1, 1);
                    texture.alpha = threshold > 0 ? TextureAlpha::Cut : TextureAlpha::Soft;
                    if (threshold > 0 && opacity > 0)
                        texture.cutoff = float(std::clamp(threshold / opacity, double(SceneTexture::minCutoff), 1.0));
                }
            }
        }
    }
    if (const Input shade = input(prim, "inputs:occlusion"); isPicture(shade)) {
        if (const Picture image = picture(shade); lies(image)) {
            const QImage pixels = images.pixels(image.bytes, &why);
            if (pixels.isNull())
                gone(image.name, why);
            else if (!lookAtChannel(pixels, image.channel).even)
                texture.occlusion = markOf(image, 300 + image.channel, [&] { return images.add(ownName(image, "occlusion"), greyOf(pixels, image.channel), &why); });
        }
    }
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
        // One that glows with its colour's image, in the colour that tints it,
        // is as a glowing object with a texture is here.
        const Picture image = picture(glow);
        Vector much{0, 0, 0};
        for (size_t i = 0; i < 3; ++i)
            much[i] = within(image.scale[i], 0, SurfaceMaterial::maxEmission, 0);
        if (image.asset == colored.asset && !texture.image.isEmpty() && image.laying.isLike(colored.laying) && isGlowOf(much, color)) {
            takeGlow(much, &color, &out.material);
        } else {
            if (much != Vector{0, 0, 0} && lies(image)) {
                texture.emission = glowImage(&images, image.name, image.bytes, much, &out.material.emission, &why);
                if (texture.emission.isEmpty())
                    gone(image.name, why);
            }
        }
    } else if (glow.shader < 0) {
        takeGlow(rgb(glow, SurfaceMaterial::maxEmission, 0), &color, &out.material);
    }
    for (const char *kind : {"specularColor", "clearcoat", "clearcoatRoughness", "ior", "displacement"})
        if (input(prim, QByteArray("inputs:") + kind).shader >= 0)
            other(kind);

    out.color = colorOf(color, opacity);
    if (texture.isSet())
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
                // Squashed flat, it can't say where others are under it. This one goes
                // by itself from here on, or the same would be found again without end.
                object.parent = 0;
                m_items[size_t(row)].above = -1;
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

// Works in what the prim itself says of where it is, whether it is seen, what it
// is made of and which bones it follows.
bool Reader::goInto(Visit *at) {
    at->hidden = at->hidden || word(at->prim, "visibility") == "invisible";
    UsdBinding binding = m_bindings[size_t(at->binding)];
    if (!bindUsd(m_scene, at->prim, &binding))
        return failed();
    if (binding != m_bindings[size_t(at->binding)]) {
        at->binding = int(m_bindings.size());
        m_bindings.push_back(binding);
    }
    return linkOf(at->prim, at->link, &at->link) && bindingOf(at->prim, &at->material) && error.kind == SceneError::None;
}

bool Reader::skeletonAt(Visit at) {
    if (!goInto(&at))
        return false;
    const UsdBinding &binding = m_bindings[size_t(at.binding)];
    Rig rig;
    rig.prim = at.prim, rig.link = at.link, rig.animation = binding.animation, rig.root = binding.root;
    if (m_rigs.size() >= size_t(maxGltfObjects))
        return tooManyObjects();
    m_rigs.push_back(rig);
    return true;
}

// An animation is kept for each skeleton it moves, with where that was last.
bool Reader::ledBy(int prim, UsdSkelMotion *motion) {
    QString why;
    if (!readUsdMotion(m_scene, prim, motion, &why))
        return wrong(why);
    m_led += motion->joints.size() + motion->shapes.size();
    for (const UsdTrack *track : {&motion->moves, &motion->turns, &motion->sizes, &motion->weights})
        m_led += 3 * track->rest().size() + track->times().size();
    return m_led <= maxLed || refuse("its bones and shapes move by more numbers than Omablend imports.");
}

// Reads the skeletons and has each mesh that follows one stand where it did
// when it was bound: where its own prim is counts for nothing.
bool Reader::bindSkins() {
    QString why;
    std::map<std::pair<int, int>, int> rigAt;
    std::map<int, int> anyAt;
    qint64 joints = 0;
    for (size_t i = 0; i < m_rigs.size(); ++i) {
        Rig &rig = m_rigs[i];
        if (!readUsdSkeleton(m_scene, rig.prim, &rig.skeleton, &why))
            return wrong(why);
        // One skeleton can be shown over and over, and is read anew for each.
        // Those that do nothing but hold shapes become no objects, hence twice.
        if ((joints += rig.skeleton.joints.size()) > 2 * maxGltfObjects)
            return tooManyObjects();
        if (rig.animation >= 0 && m_scene.prim(rig.animation).type == "SkelAnimation" && !ledBy(rig.animation, &rig.motion))
            return false;
        rigAt.emplace(std::pair(rig.root, rig.prim), int(i));
        anyAt.emplace(rig.prim, int(i));
    }
    for (Item &item : m_items) {
        if (m_scene.prim(item.prim).type != "Mesh")
            continue;
        const UsdBinding binding = m_bindings[size_t(item.binding)];
        const bool follows = binding.indices >= 0 && binding.weights >= 0, shapes = m_scene.has(item.prim, "skel:blendShapes");
        if (!follows && !shapes)
            continue;
        int rig = -1;
        if (const auto found = rigAt.find({binding.root, binding.skeleton}); found != rigAt.end())
            rig = found->second;
        else if (const auto any = anyAt.find(binding.skeleton); any != anyAt.end())
            rig = any->second;
        if (shapes) {
            if (rig >= 0)
                m_rigs[size_t(rig)].shapes = true;
            const int own = rig >= 0 && m_rigs[size_t(rig)].animation >= 0 ? -1 : binding.animation;
            if (own >= 0 && !m_motions.count(own) && m_scene.prim(own).type == "SkelAnimation" && !ledBy(own, &m_motions[own]))
                return false;
        }
        if (!follows)
            continue;
        if (rig < 0 || m_rigs[size_t(rig)].skeleton.joints.isEmpty()) {
            m_left.unbound << item.name;
            continue;
        }
        m_rigs[size_t(rig)].holds = true;
        item.rig = rig;
        item.above = -1;
        Op placed;
        placed.kind = Op::Matrix;
        placed.width = 16;
        placed.rest = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        if (UsdValue read; binding.placed >= 0) {
            if (!value(binding.placed, "primvars:skel:geomBindTransform", &read))
                return false;
            if (read.numbers.size() == 16)
                std::copy(read.numbers.cbegin(), read.numbers.cend(), placed.rest.begin());
        }
        Link link;
        link.rest = m_links[size_t(m_rigs[size_t(rig)].link)].rest * placed.atRest();
        if (!link.rest.isWithinReach())
            return refuse(QString("its mesh \"%1\" was bound to its bones in a place that isn't made of numbers, or is too far away.").arg(item.name.left(60)));
        link.signs = {volumeOf(link.rest) < 0 ? -1.0 : 1.0, 1, 1};
        item.link = int(m_links.size());
        m_links.push_back(link);
    }
    return true;
}

// Makes bones of the joints, after everything else in the list.
bool Reader::standRigs() {
    int next = int(m_items.size());
    for (Rig &rig : m_rigs) {
        const QVector<UsdSkeleton::Joint> &joints = rig.skeleton.joints;
        const Place &stands = m_links[size_t(rig.link)].rest;
        // A mesh with shapes has to have a skeleton in USD, and tools give one
        // without bones a joint that does nothing.
        const bool idle = joints.size() == 1 && !rig.holds && rig.shapes;
        for (const UsdSkeleton::Joint &joint : joints) {
            ImportedBone bone;
            bone.bound = stands * joint.bound;
            bone.parent = joint.parent;
            bone.name = joint.name;
            bone.length = float(double(joint.length) * lengthOf(bone.bound, 1));
            if (!bone.bound.isWithinReach())
                return refuse(QString("its joint \"%1\" is too far away.").arg(joint.name.left(60)));
            rig.bones << bone;
            rig.rows << (joint.isBone && !idle ? next++ : -1);
            if (next > maxGltfObjects)
                return tooManyObjects();
        }
        standBones(&rig.bones);
        QHash<QByteArray, int> moved;
        for (qsizetype i = 0; i < rig.motion.joints.size(); ++i)
            moved.insert(rig.motion.joints[i], int(i));
        for (const UsdSkeleton::Joint &joint : joints)
            rig.mapped << (rig.motion.places() ? moved.value(joint.path, -1) : -1);
    }
    return true;
}

// Has what Omablend wrote be parented as it was, where the file's own tree has
// it elsewhere: a prim can't be under a joint.
bool Reader::relate() {
    // An id that comes twice, as of a file referred to twice, tells nothing.
    QHash<QByteArray, int> rowOf;
    const auto met = [&](const QByteArray &id, int row) {
        if (!id.isEmpty())
            rowOf.insert(id, rowOf.contains(id) ? -1 : row);
    };
    for (size_t row = 0; row < m_items.size(); ++row)
        met(m_items[row].id, int(row));
    for (const Rig &rig : m_rigs)
        for (int j = 0; j < rig.rows.size(); ++j)
            if (rig.rows[j] >= 0)
                met(rig.skeleton.joints[j].id.toUtf8(), rig.rows[j]);
    for (const QByteArray &holder : std::as_const(m_holders))
        m_left.groups = m_left.groups || !rowOf.contains(holder);
    const auto hang = [&](int row, const QByteArray &over) {
        const int above = over.isEmpty() ? -1 : rowOf.value(over, -1);
        if (above < 0 || above == row || objects[above].kind.isEmpty())
            return;
        objects[row].parent = above + 1;
        if (row < int(m_items.size()))
            m_items[size_t(row)].above = above < int(m_items.size()) ? above : -1;
    };
    for (size_t row = 0; row < m_items.size(); ++row)
        hang(int(row), m_items[row].over);
    for (Rig &rig : m_rigs) {
        for (int j = 0; j < rig.rows.size(); ++j) {
            const UsdSkeleton::Joint &joint = rig.skeleton.joints[j];
            // What isn't a bone is a mesh, for the points that follow none.
            const int itself = joint.isBone || joint.id.isEmpty() ? -1 : rowOf.value(joint.id.toUtf8(), -1);
            rig.itself << (itself >= 0 && itself < int(m_items.size()) && m_items[size_t(itself)].rig >= 0 && !m_isBaked[size_t(itself)] ? itself : -1);
            if (rig.rows[j] >= 0)
                hang(rig.rows[j], joint.over.toUtf8());
        }
        for (int j = 0; j < rig.rows.size(); ++j) {
            Place back, after;
            const int row = rig.rows[j] >= 0 ? rig.rows[j] : rig.itself[j];
            const bool fine = row >= 0 && inverse(rig.bones[j].bound, &back);
            if (fine)
                after = back * placeOf(objectTransform(objects[row]));
            else if (row >= 0)
                m_left.ops = true; // One bound flat can't say how it moves.
            rig.after.push_back(after);
            rig.goes.push_back(fine);
        }
    }
    // Nobody is above himself, whatever the file says.
    std::vector<int> walk(size_t(objects.size()), -1);
    for (int row = 0; row < objects.size(); ++row) {
        int last = row;
        for (int at = row; at >= 0 && walk[size_t(at)] < 0; at = objects[at].parent - 1)
            walk[size_t(at)] = row, last = at;
        if (const int above = objects[last].parent - 1; above >= 0 && walk[size_t(above)] == row) {
            objects[last].parent = 0;
            if (last < int(m_items.size()))
                m_items[size_t(last)].above = -1;
        }
    }
    return true;
}

// Which joints hold each point, and how much. Of the more a file may have, the
// four that hold most are taken.
bool Reader::takeInfluences(const UsdBinding &binding, qint64 points, const QVector<int> &pointAt, const QString &where, Model *model) {
    if (binding.indices < 0 || binding.weights < 0)
        return true;
    constexpr const char *indices = "primvars:skel:jointIndices", *weights = "primvars:skel:jointWeights";
    UsdValue which, much;
    if (!value(binding.indices, indices, &which) || !value(binding.weights, weights, &much))
        return false;
    if (which.numbers.isEmpty() && much.numbers.isEmpty())
        return true;
    const qint64 each = m_scene.elementSizeOf(binding.indices, indices);
    const qint64 count = which.numbers.size();
    // Every point alike, or each its own; files leave out which.
    const QByteArray how = m_scene.interpolationOf(binding.indices, indices);
    const bool alike = how == "constant" || (how.isEmpty() && count == each);
    if (each < 1 || count != much.numbers.size() || count != (alike ? each : each * points) || m_scene.elementSizeOf(binding.weights, weights) != each)
        return refuse(where + " doesn't have bones and weights for just the points it has.");
    const auto most = [&](qint64 from, std::array<int, mostInfluences> *joints, std::array<float, mostInfluences> *shares) {
        std::array<double, mostInfluences> held{};
        joints->fill(-1);
        for (qint64 i = from; i < from + each; ++i) {
            const double share = much.numbers[i], joint = which.numbers[i];
            if (!std::isfinite(share) || !std::isfinite(joint))
                return false;
            if (!(share > 0))
                continue; // Whichever it is: places that aren't used have any.
            if (!(joint >= 0 && joint < double(maxGltfObjects)))
                return false;
            int at = mostInfluences;
            while (at > 0 && share > held[size_t(at - 1)])
                --at;
            if (at == mostInfluences)
                continue;
            for (int k = mostInfluences - 1; k > at; --k)
                held[size_t(k)] = held[size_t(k - 1)], (*joints)[size_t(k)] = (*joints)[size_t(k - 1)];
            held[size_t(at)] = share;
            (*joints)[size_t(at)] = int(joint);
        }
        const double whole = held[0] + held[1] + held[2] + held[3];
        for (size_t k = 0; k < held.size(); ++k)
            (*shares)[k] = whole > 0 ? float(held[k] / whole) : 0;
        return std::isfinite(whole);
    };
    const qsizetype kept = model->object.mesh.vertices.size();
    model->joints.resize(kept);
    model->weights.resize(kept);
    const QString bad = where + " has a point that follows a bone it doesn't have, or with a weight that isn't a number.";
    if (alike) {
        if (!most(0, &model->joints.first(), &model->weights.first()))
            return refuse(bad);
        model->joints.fill(model->joints.first());
        model->weights.fill(model->weights.first());
        return true;
    }
    for (qint64 p = 0; p < points; ++p)
        if (pointAt[p] >= 0 && !most(p * each, &model->joints[pointAt[p]], &model->weights[pointAt[p]]))
            return refuse(bad);
    return true;
}

bool Reader::takeShapes(int prim, qint64 points, const QVector<int> &pointAt, const QString &where, Model *model) {
    if (!m_scene.has(prim, "skel:blendShapes"))
        return true;
    UsdValue tokens;
    if (!value(prim, "skel:blendShapes", &tokens))
        return false;
    const QVector<QByteArray> targets = m_scene.targets(prim, "skel:blendShapeTargets");
    if (!m_scene.error.isEmpty())
        return failed();
    if (tokens.words.size() != targets.size())
        return refuse(where + " doesn't have a name for each of its blend shapes.");
    if (targets.size() > maxShapeKeys)
        return refuse(where + QString(" has more than %1 blend shapes, more than Omablend imports.").arg(maxShapeKeys));
    PolyMesh &mesh = model->object.mesh;
    QSet<QString> names;
    for (qsizetype s = 0; s < targets.size(); ++s) {
        const int shape = m_scene.find(targets[s]);
        if (!m_scene.error.isEmpty())
            return failed();
        if (shape < 0 || m_scene.prim(shape).type != "BlendShape") {
            m_left.morphs = true;
            continue;
        }
        UsdValue offsets, which;
        if (!value(shape, "offsets", &offsets) || !value(shape, "pointIndices", &which))
            return false;
        for (const QByteArray &name : m_scene.propertiesOf(shape))
            m_left.betweens = m_left.betweens || name.startsWith("inbetweens:");
        const QString its = where + QString("'s blend shape \"%1\"").arg(QString::fromUtf8(tokens.words[s]).left(60));
        const qint64 moved = offsets.numbers.size() / 3;
        if ((moved > 0 && offsets.width != 3) || moved != (which.numbers.isEmpty() ? (moved > 0 ? points : 0) : which.numbers.size()))
            return refuse(its + " doesn't have a move for each of its points.");
        // Each is laid out for every point.
        if ((m_held += mesh.vertices.size()) > maxHeld)
            return refuse("its blend shapes move more points than Omablend imports.");
        QVector<QVector3D> moves(mesh.vertices.size());
        for (qint64 i = 0; i < moved; ++i) {
            const double point = which.numbers.isEmpty() ? double(i) : which.numbers[i];
            const double *v = offsets.numbers.constData() + 3 * i;
            if (!(point >= 0 && point < double(points)) || !(std::abs(v[0]) <= farthest && std::abs(v[1]) <= farthest && std::abs(v[2]) <= farthest))
                return refuse(its + " moves a point it doesn't have, or too far away.");
            if (const int at = pointAt[qsizetype(point)]; at >= 0)
                moves[at] = QVector3D(float(v[0] * m_inShapes), float(v[1] * m_inShapes), float(v[2] * m_inShapes));
        }
        const QString said = m_scene.prim(shape).displayName.left(maxShapeName - 10), token = QString::fromUtf8(tokens.words[s]).left(maxShapeName - 10);
        const QString plain = isShapeName(said) ? said : isShapeName(token) ? token : QStringLiteral("Shape");
        QString name = plain;
        for (int n = 2; names.contains(name); ++n)
            name = QString("%1 %2").arg(plain).arg(n);
        names << name;
        mesh.shapes << shapeKeyOf(name, moves);
        model->tokens << tokens.words[s];
    }
    return true;
}

// A mesh whose points are there for each frame has a shape for each, as one
// that moved as cloth has here. They get their frames' names when it is known
// which those are.
bool Reader::takeFlow(int prim, const UsdValue &rest, const QVector<int> &pointAt, const QString &where, Model *model) {
    UsdScene::Samples samples;
    if (!m_scene.samples(prim, "points", &samples))
        return failed();
    if (samples.times.size() < 2)
        return true;
    PolyMesh &mesh = model->object.mesh;
    const auto stays = [&] {
        model->flow.clear();
        mesh.shapes.clear();
        m_left.flows << nameOf(prim);
        return true;
    };
    m_flowing += mesh.vertices.size() * samples.times.size();
    if (samples.times.size() >= maxShapeKeys || m_flowing > maxFlowing)
        return stays();
    // Shapes are of the same faces throughout. Some files say them at every
    // frame though they are; a few are looked at, and the count of points is
    // held to in all.
    for (const char *name : {"faceVertexCounts", "faceVertexIndices"}) {
        UsdScene::Samples faces;
        UsdValue first, other;
        if (!m_scene.samples(prim, name, &faces))
            return failed();
        for (const qsizetype at : {faces.times.size() / 2, faces.times.size() - 1}) {
            if (faces.times.size() < 2)
                break;
            if ((first.isEmpty() && !value(prim, name, &first)) || !m_scene.sampleAt(faces, at, &other))
                return failed();
            if (other.numbers != first.numbers)
                return stays();
        }
    }
    QVector<QVector3D> last;
    for (qsizetype i = 0; i < samples.times.size(); ++i) {
        UsdValue read;
        if (!m_scene.sampleAt(samples, i, &read))
            return failed();
        if (read.blocked)
            continue;
        if (read.numbers.size() != rest.numbers.size() || read.width != 3)
            return stays();
        QVector<QVector3D> moves(mesh.vertices.size());
        for (qsizetype p = 0; p < pointAt.size(); ++p) {
            if (pointAt[p] < 0)
                continue;
            const double *v = read.numbers.constData() + 3 * p;
            if (!(std::abs(v[0]) <= farthest && std::abs(v[1]) <= farthest && std::abs(v[2]) <= farthest))
                return refuse(where + " has a vertex that isn't three numbers, or is too far away.");
            moves[pointAt[p]] = QVector3D(float(v[0] * m_inShapes), float(v[1] * m_inShapes), float(v[2] * m_inShapes)) - mesh.vertices[pointAt[p]];
        }
        if (model->flow.isEmpty() || moves != last) {
            const bool still = std::all_of(moves.cbegin(), moves.cend(), [](const QVector3D &move) { return move.isNull(); });
            if (!still)
                mesh.shapes << shapeKeyOf(frameShapeName(int(i)), moves);
            model->flow << QPair<double, int>{samples.times[i], still ? -1 : int(mesh.shapes.size()) - 1};
            last = moves;
        } else {
            model->flow << QPair<double, int>{samples.times[i], model->flow.last().second};
        }
    }
    return true;
}

// What moves the shapes of a mesh.
UsdSkelMotion *Reader::motionOf(const Item &item) {
    const UsdBinding &binding = m_bindings[size_t(item.binding)];
    for (Rig &rig : m_rigs)
        if (rig.prim == binding.skeleton && rig.root == binding.root && rig.animation >= 0)
            return &rig.motion;
    const auto own = m_motions.find(binding.animation);
    return own == m_motions.end() ? nullptr : &own->second;
}

// Has the bones hold the object's mesh, and it show as much of its shapes as
// it does at rest.
bool Reader::holdBy(const Item &item, const Model &model, SceneObject *object) {
    if (!model.tokens.isEmpty())
        if (const UsdSkelMotion *motion = motionOf(item); motion && motion->weights.isGiven())
            for (qsizetype s = 0; s < model.tokens.size(); ++s)
                if (const int at = motion->shapeAt.value(model.tokens[s], -1); at >= 0 && motion->weights.rest()[at] != 0) {
                    RigShape shape;
                    shape.value = std::clamp(motion->weights.rest()[at], -maxShapeWeight, maxShapeWeight);
                    object->rig.shapes.insert(object->mesh.shapes[s].name, shape);
                }
    if (item.rig < 0 || model.joints.isEmpty())
        return true;
    const Rig &rig = m_rigs[size_t(item.rig)];
    const UsdBinding &binding = m_bindings[size_t(item.binding)];
    const QString where = QString("its mesh \"%1\"").arg(item.name.left(60));
    // The mesh may have a list of its own, of joints in another order.
    QVector<int> placeOf = rig.skeleton.places;
    if (binding.joints >= 0) {
        UsdValue own;
        if (!value(binding.joints, "skel:joints", &own))
            return false;
        if (!own.words.isEmpty())
            placeOf.clear();
        for (const QByteArray &path : std::as_const(own.words)) {
            placeOf << rig.skeleton.known.value(path, -1);
            if (placeOf.last() < 0)
                return refuse(where + QString(" follows the joint \"%1\", which its skeleton doesn't have.").arg(QString::fromUtf8(path).left(60)));
        }
    }
    QVector<int> slot(rig.rows.size(), -1);
    for (const auto &joints : model.joints)
        for (const int joint : joints) {
            if (joint >= placeOf.size())
                return refuse(where + " has a point that follows a bone it doesn't have, or with a weight that isn't a number.");
            if (joint >= 0 && rig.rows[placeOf[joint]] >= 0)
                slot[placeOf[joint]] = 0;
        }
    Modifier bends;
    bends.type = Modifier::Skin;
    if (binding.method >= 0 && word(binding.method, "primvars:skel:skinningMethod") == "dualQuaternion")
        bends.method = SkinMethod::DualQuaternion;
    QVector<Attribute> weights;
    for (int joint = 0; joint < slot.size(); ++joint) {
        if (slot[joint] < 0)
            continue;
        if ((m_held += model.joints.size()) > maxHeld)
            return refuse("its bones hold more points than Omablend imports.");
        slot[joint] = int(weights.size());
        weights << Attribute{weightPrefix + rig.bones[joint].name, AttributeOn::Point, AttributeType::Number, QVector<float>(model.joints.size(), 0)};
        bends.bones << SkinBone{rig.bones[joint].key, weights.last().name};
    }
    for (qsizetype p = 0; p < model.joints.size(); ++p)
        for (size_t k = 0; k < mostInfluences; ++k)
            if (const int joint = model.joints[p][k]; joint >= 0 && slot[placeOf[joint]] >= 0)
                weights[slot[placeOf[joint]]].values[p] += model.weights[p][k];
    for (const Attribute &one : std::as_const(weights)) {
        object->mesh.attributes.removeIf([&](const Attribute &other) { return other.name == one.name; });
        object->mesh.attributes << one;
    }
    if (!bends.bones.isEmpty())
        object->modifiers << bends;
    return true;
}

// Where each of the skeleton's joints is at a time, in the world.
bool Reader::placeRig(Rig *rig, double time, std::vector<Place> *places) {
    QVector<double> moves, turns, sizes;
    if (rig->motion.places()) {
        QString why;
        if (!rig->motion.moves.at(m_scene, time, &moves, &why) || !rig->motion.turns.at(m_scene, time, &turns, &why)
            || !rig->motion.sizes.at(m_scene, time, &sizes, &why))
            return wrong(why);
    }
    const Place stands = worldAt(rig->link, time);
    places->clear();
    places->reserve(size_t(rig->rows.size()));
    for (int j = 0; j < rig->rows.size(); ++j) {
        const UsdSkeleton::Joint &joint = rig->skeleton.joints[j];
        Place own = joint.rest;
        if (const int at = rig->mapped[j]; at >= 0) {
            const double *move = moves.constData() + 3 * at, *turn = turns.constData() + 4 * at, *size = sizes.constData() + 3 * at;
            own = movedBy(move[0], move[1], move[2]) * turnedBy(turn[0], turn[1], turn[2], turn[3]) * scaledBy(size[0], size[1], size[2]);
        }
        places->push_back((joint.parent < 0 ? stands : (*places)[size_t(joint.parent)]) * own);
        if (!places->back().isWithinReach())
            return refuse(QString("its joint \"%1\" moves too far away.").arg(joint.name.left(60)));
    }
    return true;
}

// Which objects are bones or go with them, up and down: they are carried by
// what they hang from as it is seen, and not by how its prims are placed.
std::vector<bool> Reader::goWithBones() const {
    std::vector<bool> with(size_t(objects.size()), false);
    std::vector<int> seeds;
    for (const Rig &rig : m_rigs)
        for (int j = 0; j < rig.rows.size(); ++j)
            if (const int row = rig.rows[j] >= 0 ? rig.rows[j] : rig.itself[j]; row >= 0)
                with[size_t(row)] = true, seeds.push_back(row);
    std::vector<bool> known = with;
    for (int row = 0; row < objects.size(); ++row) {
        std::vector<int> chain;
        int at = row;
        for (; at >= 0 && !known[size_t(at)]; at = objects[at].parent - 1)
            chain.push_back(at);
        const bool carried = at >= 0 && with[size_t(at)];
        for (const int one : chain)
            known[size_t(one)] = true, with[size_t(one)] = carried;
    }
    for (const int seed : seeds)
        for (int at = objects[seed].parent - 1; at >= 0 && !with[size_t(at)]; at = objects[at].parent - 1)
            with[size_t(at)] = true;
    return with;
}

// Gives the bones, what goes with them and the shapes their keys. False when
// the file is refused.
bool Reader::seeRigs(double speed, double shift) {
    const std::vector<bool> with = goWithBones();
    struct Shown {
        int row;
        UsdSkelMotion *motion;
        QVector<QPair<QString, int>> shapes; // By name, and where the animation has how much.
    };
    std::vector<Shown> shaped;
    const qint64 frames = timing.last - timing.first + 1;
    qint64 places = 0, weighings = 0;
    for (const bool one : with)
        places += one ? frames : 0;
    for (size_t row = 0; row < m_items.size(); ++row) {
        const Model *model = m_modelOf[row];
        if (!model || model->tokens.isEmpty())
            continue;
        UsdSkelMotion *motion = motionOf(m_items[row]);
        if (!motion || motion->weights.times().size() < 2)
            continue;
        Shown one{int(row), motion, {}};
        for (qsizetype s = 0; s < model->tokens.size(); ++s)
            if (const int at = motion->shapeAt.value(model->tokens[s], -1); at >= 0)
                one.shapes << QPair<QString, int>{objects[int(row)].mesh.shapes[s].name, at};
        weighings += one.shapes.size() * frames;
        shaped.push_back(one);
    }
    if (places == 0 && weighings == 0)
        return true;
    if (frames > maxKeysPerTrack || places > maxSeen || weighings > maxWeighings) {
        m_left.budget = true;
        return true;
    }
    QVector<SeenMotion> seen(objects.size());
    std::vector<Place> stand;
    std::vector<bool> skewed(size_t(objects.size()), false);
    for (int frame = timing.first; frame <= timing.last; ++frame) {
        const double time = (frame - shift) / speed;
        for (Rig &rig : m_rigs) {
            if (!placeRig(&rig, time, &stand))
                return false;
            for (int j = 0; j < rig.rows.size(); ++j)
                if (const int row = rig.rows[j] >= 0 ? rig.rows[j] : rig.itself[j]; row >= 0)
                    if (!seeAt(objects[row], rig.goes[size_t(j)] ? stand[size_t(j)] * rig.after[size_t(j)] : placeOf(objectTransform(objects[row])), &seen[row])
                        && rig.goes[size_t(j)])
                        skewed[size_t(row)] = true;
        }
        for (size_t row = 0; row < m_items.size(); ++row) {
            const SceneObject &object = objects[int(row)];
            if (!with[row] || object.kind.isEmpty() || seen[int(row)].positions.size() > frame - timing.first)
                continue;
            Place at = worldAt(m_items[row].link, time);
            if (!at.isWithinReach())
                return refuse(QString("its prim \"%1\" moves too far away.").arg(m_items[row].name.left(60)));
            if (object.hasMesh()) {
                at = enlarged(at, 1 / m_inShapes);
                if (Place unshaped = m_shapeOf[row], back; m_isBaked[row]) {
                    unshaped.at[0] = unshaped.at[1] = unshaped.at[2] = 0;
                    if (inverse(unshaped, &back))
                        at = at * back;
                }
                seeAt(object, at, &seen[int(row)]);
            } else {
                seen[int(row)].positions << positionOf(at);
                seen[int(row)].rotations << facing(at);
                seen[int(row)].scales << object.scale;
            }
        }
        if (m_moves > maxMoves) {
            m_left.budget = true;
            return true;
        }
        for (const Shown &one : shaped) {
            QVector<double> weights;
            QString why;
            if (!one.motion->weights.at(m_scene, time, &weights, &why))
                return wrong(why);
            for (const auto &[name, at] : one.shapes)
                seen[one.row].shapes[name] << float(std::clamp(weights[at], -maxShapeWeight, maxShapeWeight));
        }
    }
    for (int row = 0; row < objects.size(); ++row)
        if (skewed[size_t(row)])
            m_left.skewed << objects[row].name;
    giveMotion(&objects, seen, timing.first);
    keyed = keyed || std::any_of(objects.cbegin(), objects.cend(), [](const SceneObject &object) { return !object.tracks.isEmpty(); });
    return true;
}

// Has each shape of a mesh with its points at every frame show at its own, and
// no more of it than is halfway to the next at half a frame.
void Reader::takeFlows(double speed, double shift) {
    for (size_t row = 0; row < m_items.size(); ++row) {
        if (!m_modelOf[row] || m_modelOf[row]->flow.isEmpty())
            continue;
        QVector<QPair<int, int>> at;
        for (const auto &[time, shape] : m_modelOf[row]->flow) {
            const int frame = int(std::round(time * speed + shift));
            if (!at.isEmpty() && at.last().first == frame)
                at.last().second = shape;
            else
                at << QPair<int, int>{frame, shape};
        }
        SceneObject &object = objects[int(row)];
        QVector<ShapeKey> kept;
        for (qsizetype i = 0; i < at.size(); ++i) {
            qsizetype last = i;
            while (last + 1 < at.size() && at[last + 1].second == at[i].second)
                ++last;
            if (at[i].second >= 0) {
                kept << object.mesh.shapes[at[i].second];
                kept.last().name = frameShapeName(at[i].first);
                Track track{Channel::Shape, {}, kept.last().name};
                const auto key = [&](qsizetype which, float much) { track.keys << Key{at[which].first, {much, 0, 0}, Ease::Linear}; };
                if (i > 0)
                    key(i - 1, 0);
                key(i, 1);
                if (last > i)
                    key(last, 1);
                if (last + 1 < at.size())
                    key(last + 1, 0);
                object.tracks << track;
                keyed = true;
            }
            i = last;
        }
        object.mesh.shapes = kept;
    }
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
    const auto reach = [&](const QVector<double> &times) {
        if (times.size() > 1)
            least = std::min(least, times.first() * speed), most = std::max(most, times.last() * speed);
    };
    const auto spansOf = [&](const UsdSkelMotion &motion) {
        for (const UsdTrack *one : {&motion.moves, &motion.turns, &motion.sizes, &motion.weights})
            reach(one->times());
    };
    for (const Rig &rig : m_rigs)
        spansOf(rig.motion);
    for (const auto &one : m_motions)
        spansOf(one.second);
    for (const Model *model : m_modelOf)
        if (model && !model->flow.isEmpty())
            reach({model->flow.first().first, model->flow.last().first});
    if (!(least <= most)) {
        // Nothing moves, but bones may stand otherwise than when they were bound.
        timing.last = timing.first;
        const Timing usual;
        seeRigs(1, 0);
        timing.last = usual.last;
        return;
    }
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
    const std::vector<bool> withBones = goWithBones();
    for (int row = 0; row < int(m_items.size()); ++row) {
        const Item &item = m_items[size_t(row)];
        if (objects[row].kind.isEmpty() || !m_links[size_t(item.link)].moves || withBones[size_t(row)])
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
    if (seeRigs(speed, shift))
        takeFlows(speed, shift);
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
    if (!m_left.unbound.isEmpty())
        out << QString("The bones of these were left out, as the skeleton they follow isn't there, and they stand unbent: %1.").arg(namedShort(m_left.unbound));
    if (!m_left.lostNormals.isEmpty())
        out << QString("The normals of these were left out, as they aren't a direction for each point, face or corner: %1.").arg(namedShort(m_left.lostNormals));
    if (!m_left.shadedNear.isEmpty())
        out << nearestShading(m_left.shadedNear);
    if (!m_left.skewed.isEmpty())
        out << QString("These bones are skewed as they move, by one above them that is stretched one way, and only turn and stretch as near to that as they can: %1.").arg(namedShort(m_left.skewed));
    if (m_left.morphs)
        out << "Some blend shapes were left out, as they aren't there or are of no use here.";
    if (m_left.betweens)
        out << "Shapes between a blend shape and none were left out; each goes straight to its own.";
    if (!m_left.flows.isEmpty())
        out << QString("These have other points or faces at each frame than Omablend can hold, and are as they are at rest: %1.").arg(namedShort(m_left.flows));
    if (m_left.motion)
        out << "Of animation only places, turns, scales, bones and shapes came in; the rest is as it is at rest.";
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
