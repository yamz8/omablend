#include "usdexport.h"

#include "usdawrite.h"
#include "usdcwrite.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QVector4D>
#include <QtMath>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

#include "attributes.h"
#include "bones.h"
#include "cuts.h"
#include "depthoffield.h"
#include "hair.h"
#include "importparts.h"
#include "leftout.h"
#include "lightlevel.h"
#include "likemeshes.h"
#include "materialparts.h"
#include "meshedit.h"
#include "parallel.h"
#include "picking.h"
#include "scenefiletext.h"
#include "shownscene.h"
#include "sceneimage.h"
#include "shapekeys.h"
#include "skin.h"
#include "smoothing.h"
#include "texcoords.h"
#include "textureexport.h"
#include "usdzfile.h"
#include "sceneroom.h"

namespace {
// USD's colours are linear, and the scene's are sRGB as picked.
float linear(double c) { return float(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4)); }
QVector3D linear(const QColor &color) {
    const QColor rgb = color.toRgb();
    return {linear(rgb.redF()), linear(rgb.greenF()), linear(rgb.blueF())};
}

// What a prim or a property may be called everywhere: letters without their
// accents, digits and underscores.
QString plainName(const QString &name, const QString &otherwise) {
    constexpr int longest = 64;
    QString plain;
    for (const QChar c : name.normalized(QString::NormalizationForm_KD)) {
        if (c.category() == QChar::Mark_NonSpacing)
            continue;
        const bool fits = c.unicode() < 128 && c.isLetterOrNumber();
        if (fits || !plain.endsWith(u'_'))
            plain += fits ? c : QChar(u'_');
        if (plain.size() == longest)
            break;
    }
    if (plain.isEmpty() || plain == u"_")
        return otherwise;
    return plain[0].isDigit() ? u'_' + plain : plain;
}

// The name, or with a number after it when it is taken.
QByteArray freeOf(const QString &name, QSet<QString> *taken) {
    QString free = name;
    for (int n = 2; taken->contains(free); ++n)
        free = QStringLiteral("%1_%2").arg(name).arg(n);
    taken->insert(free);
    return free.toLatin1();
}

// Where a position and a rotation put an object, the angles being, as Qt
// Quick 3D has them, about Z, then X, then Y.
Place placeOf(const QVector3D &position, const QVector3D &rotation) {
    double sine[3], cosine[3];
    for (int i = 0; i < 3; ++i) {
        sine[i] = std::sin(qDegreesToRadians(double(rotation[i])));
        cosine[i] = std::cos(qDegreesToRadians(double(rotation[i])));
    }
    const auto [sx, sy, sz] = sine;
    const auto [cx, cy, cz] = cosine;
    return {{{cy * cz + sy * sx * sz, sy * sx * cz - cy * sz, sy * cx},
             {cx * sz, cx * cz, -sx},
             {cy * sx * sz - sy * cz, sy * sz + cy * sx * cz, cy * cx}},
            {position.x(), position.y(), position.z()}};
}

// The way back from a place that only turns and moves.
Place back(const Place &place) {
    Place out;
    for (int r = 0; r < 3; ++r) {
        out.at[r] = 0;
        for (int c = 0; c < 3; ++c) {
            out.m[r][c] = place.m[c][r];
            out.at[r] -= place.m[c][r] * place.at[c];
        }
    }
    return out;
}

// The distance, squared, at which a lamp is as bright in USD as here: some
// 3.2 units.
constexpr double lampReach2 = LightLevel::fadeDistance2;

// Lights and cameras too.
bool isWritten(const SceneObject &object) { return object.isExported() || (object.wanted && (object.isLight() || object.isCamera())); }

// By keys or by a formula.
bool changes(const SceneObject &object, Channel channel) { return trackFor(object.tracks, channel) || object.rig.drivesChannel(channel); }

bool changesMaterial(const SceneObject &object) {
    return changes(object, Channel::Color) || changes(object, Channel::Metallic) || changes(object, Channel::Roughness)
        || changes(object, Channel::Emission);
}

// What a normal is said for: each face or each point where that says it all, and
// otherwise each corner.
struct NormalsOn {
    bool faces = true, points = true;

    // Leaves what holds for these as well.
    void narrow(const PolyMesh &mesh, const QVector<QVector<QVector3D>> &corners) {
        const auto alike = [](const QVector3D &a, const QVector3D &b) { return (a - b).lengthSquared() < 1e-12f; };
        QVector<QVector3D> at(points ? mesh.vertices.size() : 0);
        std::vector<bool> known(size_t(at.size()));
        for (qsizetype f = 0; f < corners.size() && (faces || points); ++f) {
            const Face face = mesh.faces[f];
            for (qsizetype c = 0; c < face.size(); ++c) {
                const QVector3D &normal = corners[f][c];
                faces = faces && alike(normal, corners[f][0]);
                if (!points)
                    continue;
                if (!known[size_t(face[c])])
                    known[size_t(face[c])] = true, at[face[c]] = normal;
                else
                    points = alike(normal, at[face[c]]);
            }
        }
    }
    QByteArray interpolation() const { return faces ? "uniform" : points ? "vertex" : "faceVarying"; }
    QVector<QVector3D> of(const PolyMesh &mesh, const QVector<QVector<QVector3D>> &corners) const {
        QVector<QVector3D> said;
        if (faces) {
            said.reserve(corners.size());
            for (const QVector<QVector3D> &face : corners)
                said << face[0];
        } else if (points) {
            // The first that has the point says it.
            said.resize(mesh.vertices.size());
            for (qsizetype f = corners.size() - 1; f >= 0; --f)
                for (qsizetype c = corners[f].size() - 1; c >= 0; --c)
                    said[mesh.faces[f][c]] = corners[f][c];
        } else {
            said.reserve(mesh.faces.cornerCount());
            for (const QVector<QVector3D> &face : corners)
                said += face;
        }
        // One with no area has none, and gets one that points up.
        for (QVector3D &normal : said) {
            normal = unitVector(normal);
            if (normal.isNull())
                normal = {0, 1, 0};
        }
        return said;
    }
};

using Points = QVector<QVector3D>;

// The box around them, as its lowest and its highest corner.
Points extentOf(const Points &points) {
    QVector3D low = points.value(0), high = low;
    for (const QVector3D &p : points)
        for (int i = 0; i < 3; ++i)
            low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
    return {low, high};
}

// What is worked out for each frame, keeping the last three: samples() goes
// through them in order and looks at the one before and the one after.
class Recall {
public:
    explicit Recall(std::function<Points(qsizetype)> of) : m_of(std::move(of)) {}
    const Points &operator()(qsizetype i) const {
        auto &[at, points] = m_last[size_t(i) % 3];
        if (at != i)
            points = m_of(i), at = i;
        return points;
    }

private:
    std::function<Points(qsizetype)> m_of;
    mutable std::array<std::pair<qsizetype, Points>, 3> m_last{{{-1, {}}, {-1, {}}, {-1, {}}}};
};

class Writer {
public:
    Writer(UsdSink &sink, const QVector<SceneObject> &objects, const UsdStage &stage, const UsdImagePlacer &place)
        : m_objects(objects), m_stage(stage), m_place(place), m_sink(sink) {}
    bool write();
    QStringList leftOut() const;

private:
    struct Node {
        bool written = false;
        int over = -1;   // The row of its parent.
        int parent = -1; // The row it is written under.
        QVector<int> children;
        QByteArray name;
        int shape = -1; // Its mesh's number in m_shapes.
        // Whether bones or its shapes bend its mesh, and it goes point by point
        // as it has the same faces at every frame; or that it bends and hasn't.
        bool bends = false, remade = false;
        // Whether it goes with its bones, or, with none, with its shapes.
        bool skinned = false, shaped = false;
        // The materials some face of it wears (see materialparts.h), and the
        // place in m_materials of each.
        WornMaterials worn;
        QVector<int> materials;
    };
    // What the file calls a material's images, empty for none.
    struct Maps {
        QString color, normal, roughness;
        bool once = false; // Not repeated.
        QString metallic, occlusion, emission, opacity;
        bool any() const {
            return !color.isEmpty() || !normal.isEmpty() || !roughness.isEmpty() || !metallic.isEmpty() || !occlusion.isEmpty() || !emission.isEmpty()
                || !opacity.isEmpty();
        }
    };
    struct Material {
        int row; // The first that has it.
        QByteArray name;
        Maps maps;
        WornMaterial look;
    };
    struct Shape {
        PolyMesh mesh;
        Shading shading;
        // For the texture of each of its materials, if it has one.
        QVector<std::optional<TextureMapping>> mappings;
        // Those materials by their parts, and the part of each face; that is
        // empty when there is only one.
        QVector<int> parts, ofFaces;
        int users = 0;
        QByteArray name; // Of the class, when it has several users.

        bool isLaid() const {
            return std::any_of(mappings.cbegin(), mappings.cend(), [](const auto &mapping) { return mapping.has_value(); });
        }
    };

    // A mesh that bends, through the scene's frames.
    struct Bending {
        NormalsOn on;
        QVector<Points> extents;
        // Empty when there is no room for them, and they are worked out again.
        QVector<Points> points;
        qint64 held = 0; // The room they take, in bytes.
    };

    // How a mesh follows bones, or takes its shapes, as USD tells it.
    struct Skin {
        QVector<int> bones; // Their rows, the mesh's own last where some points follow none.
        SkinWeights weights; // By their places among those.
        SkinMethod method = SkinMethod::Linear;
        QVector<QVector<float>> shown; // How much of each shape at each frame, none where it shows none.
        QVector<float> rest;           // And at rest.
        QVector<Points> extents;       // Where it is at each frame: in the world, or a shaped one in its own space.
        float size = 0;                // How large it is, corner to corner.
        float off = 0, offLinear = 0;  // The farthest a point is from where it is here, the second in what knows only linear skins.
        int rig = -1;
    };
    // Bones that hang together, by each other or by a mesh that follows them,
    // with those meshes.
    struct Joint {
        int row;
        int above = -1; // The place of the one it hangs from among them.
        QByteArray path;
    };
    struct Bones {
        QVector<Joint> joints;
        QVector<int> meshes;
        QByteArray name;
        QString called;
    };
    // What a joint has against the one it hangs from.
    struct Local {
        Points moves, sizes;
        QVector<QVector4D> turns; // The real part first.
        std::vector<Place> whole; // All three together.
    };

    void arrange();
    void place();
    void pose();
    bool takeSkin(int row, const PolyMesh &shown, Shape *shape);
    void measure();
    void joinBones();
    QVector3D boundScale(int row) const;
    Local localsAt(const Bones &rig, qsizetype frame) const;
    void skeleton(const QByteArray &path, const Bones &rig, const QVector<int> &shaped);
    void startBones(const Bones &rig);
    void skinOf(int row);
    void blendShapes(int row, const QByteArray &path);
    QByteArray pathOf(int row) const;
    void tokens(bool custom, bool uniform, QByteArrayView name, const QStringList &all);
    void matrices(QByteArrayView name, const std::vector<Place> &all);
    QStringList saidOfSkins() const;
    void nameShapes();
    QString imageNamed(const QString &path);
    int materialOf(int row, const WornMaterial &look, QHash<QString, QVector<int>> *known, QSet<QString> *taken);
    std::optional<TextureMapping> mappingOf(const SceneObject &object, const PolyMesh &mesh, const Material &material) const;
    void field(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdSent &value, const QVector<UsdMeta> &meta = {});
    template <typename Value, typename At>
    void sampled(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const Value &rest, qsizetype count, const At &at,
                 const QVector<UsdMeta> &meta = {});
    template <typename Of>
    void varying(bool custom, bool uniform, UsdType type, QByteArrayView name, int row, const Of &of);
    template <typename Of>
    void varying(bool custom, bool uniform, UsdType type, QByteArrayView name, const Material &material, const Of &of);

    void material(const Material &material);
    template <typename Of>
    void image(const Material &material, const char *name, const QString &file, const char *space, UsdType output, const char *outputName, const Of &scale,
               const char *second = nullptr);
    void startObject(int row);
    void visibility(int row);
    void surface(int row);
    void light(int row);
    void camera(int row);
    float lampRadius() const;
    void shape(const Shape &shape, int row = -1);
    void subsets(const Shape &shape, const Node *node);
    void bend(int row);
    Points pointsAt(int row, qsizetype i) const;
    void normals(const Shape &shape, int row);
    void coordinates(const Shape &shape);
    void attribute(const PolyMesh &mesh, const Attribute &attribute, QSet<QString> *taken);
    void creases(const PolyMesh &mesh, const Attribute &attribute);
    bool sways(int row, int which) const;
    void shareHair();
    QByteArray hairMaterialName(int row, int which) const { return "Hair_" + m_nodes[row].name + '_' + QByteArray::number(which + 1); }
    void hairMaterials();
    void hair(int row);

    const QVector<SceneObject> &m_objects;
    const UsdStage &m_stage;
    const UsdImagePlacer &m_place;
    UsdSink &m_sink;
    QVector<Node> m_nodes;
    QVector<int> m_roots;
    QSet<QString> m_taken{QStringLiteral("Materials")}; // Names of prims under /Scene.
    QVector<Shape> m_shapes;
    QVector<Material> m_materials;
    QHash<QString, QString> m_images; // By the scene's name for each, the file's.
    // Where each row is once written, which is what its children are placed by,
    // so that what rounding took never adds up.
    QVector<Place> m_places;
    // For a row that moves, how it is shown at each frame, and for one that has
    // children, where that puts it, until they are written.
    QVector<QVector<Pose>> m_shown;
    QVector<std::vector<Place>> m_moved;
    // The meshes that bend, by row, from when they were followed to when they
    // are written.
    QHash<int, Bending> m_bent;
    qint64 m_held = 0; // All they hold.
    QHash<int, Skin> m_skins; // By the row of the mesh.
    QVector<Bones> m_rigs;
    QHash<int, QVector<QByteArray>> m_shapeNames; // What the shapes of the mesh in each row are called.
    // Those that go point by point though they have bones or shapes, by why.
    QVector<int> m_flows, m_changed, m_strayed;
    QVector<int> m_aims; // Bones that are left out.
    QHash<QString, int> m_boneRows; // By the lasting id of each.
    float m_lampRadius = 0;
    QStringList m_edgeAttributes, m_unfit;
    float m_hairShare = 1; // How many of the strands there is room for, of all.
    QStringList m_thinned, m_stiff;
};

namespace {

UsdSent usdFloat(float value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Float;
    out.number = value;
    return out;
}
UsdSent usdBool(bool value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Bool;
    out.boolean = value;
    return out;
}
UsdSent usdToken(const QString &text) {
    UsdSent out;
    out.kind = UsdSent::Kind::Token;
    out.text = text;
    return out;
}
UsdSent usdString(const QString &text) {
    UsdSent out;
    out.kind = UsdSent::Kind::String;
    out.text = text;
    return out;
}
UsdSent usdAsset(const QString &text) {
    UsdSent out;
    out.kind = UsdSent::Kind::Asset;
    out.text = text;
    return out;
}
UsdSent usdVis(bool shown) {
    UsdSent out;
    out.kind = UsdSent::Kind::Visibility;
    out.boolean = shown;
    return out;
}
UsdSent usdVec2(const QVector2D &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Vec2;
    out.vec2 = value;
    return out;
}
UsdSent usdVec3(const QVector3D &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Vec3;
    out.vec3 = value;
    return out;
}
UsdSent usdVec4(const QVector4D &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Vec4;
    out.vec4 = value;
    return out;
}
UsdSent usdVec3s(const QVector<QVector3D> &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Vec3s;
    out.vec3s = value;
    return out;
}
UsdSent usdVec4s(const QVector<QVector4D> &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Vec4s;
    out.vec4s = value;
    return out;
}
UsdSent usdFloats(const QVector<float> &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Floats;
    out.floats = value;
    return out;
}
UsdSent usdInts(const QVector<int> &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Ints;
    out.ints = value;
    return out;
}
UsdSent usdTokens(const QStringList &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Tokens;
    out.texts = value;
    return out;
}
UsdSent usdStrings(const QStringList &value) {
    UsdSent out;
    out.kind = UsdSent::Kind::Strings;
    out.texts = value;
    return out;
}
UsdSent box(float value) { return usdFloat(value); }
UsdSent box(const QVector3D &value) { return usdVec3(value); }
UsdSent box(const QVector4D &value) { return usdVec4(value); }
UsdSent box(const Points &value) { return usdVec3s(value); }
UsdSent box(const QVector<QVector4D> &value) { return usdVec4s(value); }
UsdSent box(const QVector<float> &value) { return usdFloats(value); }

UsdMeta metaString(const char *key, const QString &text) { return {QByteArray(key), UsdMetaKind::String, false, text, 0, {}, {}}; }
UsdMeta metaToken(const char *key, const QString &text) { return {QByteArray(key), UsdMetaKind::Token, false, text, 0, {}, {}}; }
UsdMeta metaInt(const char *key, int value) { return {QByteArray(key), UsdMetaKind::Int, false, {}, value, {}, {}}; }
UsdMeta metaSchemas(const QStringList &names) { return {QByteArray("apiSchemas"), UsdMetaKind::Tokens, true, {}, 0, names, {}}; }
UsdMeta metaReference(const QByteArray &path) { return {QByteArray("references"), UsdMetaKind::Reference, true, {}, 0, {}, path}; }

} // namespace

void Writer::field(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const UsdSent &value, const QVector<UsdMeta> &meta) {
    m_sink.attribute(custom, uniform, type, array, name, value, 0, 0, {}, meta);
}

template <typename Value, typename At>
void Writer::sampled(bool custom, bool uniform, UsdType type, bool array, QByteArrayView name, const Value &rest, qsizetype count, const At &at,
                     const QVector<UsdMeta> &meta) {
    m_sink.attribute(custom, uniform, type, array, name, box(rest), count ? m_stage.timing.first : 0, count, [&](qsizetype i) { return box(at(i)); }, meta);
}

template <typename Of>
void Writer::varying(bool custom, bool uniform, UsdType type, QByteArrayView name, int row, const Of &of) {
    const auto rest = of(restPose(m_objects[row]));
    const QVector<Pose> &shown = m_shown[row];
    sampled(custom, uniform, type, false, name, rest, shown.size(), [&](qsizetype i) { return of(shown[i]); });
}

template <typename Of>
void Writer::varying(bool custom, bool uniform, UsdType type, QByteArrayView name, const Material &material, const Of &of) {
    if (material.look.part == 0) {
        varying(custom, uniform, type, name, material.row, of);
        return;
    }
    Pose pose;
    pose.color = material.look.color;
    pose.metallic = material.look.material.metallic;
    pose.roughness = material.look.material.roughness;
    pose.emission = material.look.material.emission;
    field(custom, uniform, type, false, name, box(of(pose)));
}

// Which rows are written, under which, and what each and its material is
// called.
void Writer::arrange() {
    m_nodes.resize(m_objects.size());
    m_places.resize(m_objects.size());
    QHash<int, int> rows;
    for (int row = 0; row < m_objects.size(); ++row)
        rows.insert(m_objects[row].id, row);
    for (int row = 0; row < m_objects.size(); ++row)
        if (m_objects[row].isBone())
            m_boneRows.insert(m_objects[row].key, row);
    for (int row = 0; row < m_objects.size(); ++row)
        m_nodes[row].over = m_objects[row].parent > 0 ? rows.value(m_objects[row].parent, -1) : -1;

    for (int row = 0; row < m_objects.size(); ++row)
        if (isWritten(m_objects[row]))
            for (int at = row; at >= 0 && !m_nodes[at].written; at = m_nodes[at].over)
                m_nodes[at].written = true;

    QSet<QString> &taken = m_taken;
    QSet<QString> materials;
    QHash<QString, QVector<int>> byId;
    for (int row = 0; row < m_objects.size(); ++row) {
        Node &node = m_nodes[row];
        if (!node.written)
            continue;
        const SceneObject &object = m_objects[row];
        node.name = freeOf(plainName(object.name, QStringLiteral("Object")) + u'_' + plainName(object.key, QString::number(row)), &taken);
        if (!object.isExported())
            continue;
        node.worn = wornMaterials(object);
        for (const WornMaterial &look : std::as_const(node.worn.list))
            node.materials << materialOf(row, look, &byId, &materials);
    }
}

// The place in m_materials of what an object wears, which others that wear the
// same have too.
int Writer::materialOf(int row, const WornMaterial &look, QHash<QString, QVector<int>> *known, QSet<QString> *taken) {
    const SceneObject &object = m_objects[row];
    // Keys are the object's own, so its material is then too, but not its parts.
    const bool own = object.materialId.isEmpty() || (look.part == 0 && changesMaterial(object));
    const QString id = own ? QStringLiteral("of %1").arg(row) : object.materialId;
    QVector<int> &places = (*known)[look.part == 0 ? id : id + u'\n' + look.name];
    // Recipes may bring objects of one material parts that only share a name, and one
    // that varies may have been given a picture for each object.
    for (const int place : std::as_const(places))
        if (const WornMaterial &other = m_materials[place].look; other.color == look.color && other.material == look.material)
            return place;
    QString name = QStringLiteral("Material_") + plainName(id, QStringLiteral("0"));
    if (look.part > 0)
        name += u'_' + plainName(look.name, QStringLiteral("Part"));
    Material made{row, freeOf(name, taken), {}, look};
    if (const SceneTexture &texture = look.material.texture; texture.isSet())
        made.maps = {imageNamed(texture.image), imageNamed(texture.normalMap()), imageNamed(texture.roughnessMap()), liesOnce(texture.fit),
                     imageNamed(texture.metallic), imageNamed(texture.occlusion), imageNamed(texture.emission),
                     texture.isClear() ? imageNamed(texture.opacity) : QString()};
    places << int(m_materials.size());
    m_materials << made;
    return places.last();
}

// How each row that moves is shown, frame by frame.
void Writer::pose() {
    m_shown.resize(m_objects.size());
    m_moved.resize(m_objects.size());
    if (!isAnimated(m_objects))
        return;
    const QVector<bool> animated = animatedRows(m_objects);
    const QVector<AnimatedNode> nodes = animatedNodes(m_objects);
    // A camera that focuses on what is in front of it does so in every frame.
    QVector<int> focusing;
    for (int row = 0; row < m_objects.size(); ++row) {
        const SceneObject &object = m_objects[row];
        const bool blurs = object.blur > 0 || changes(object, Channel::Blur);
        if (isWritten(object) && object.isCamera() && blurs && (object.focus <= 0 || changes(object, Channel::Focus)))
            focusing << row;
    }
    for (int frame = m_stage.timing.first; frame <= m_stage.timing.last; ++frame) {
        const QVector<Pose> poses = posesAt(nodes, frame);
        for (int row = 0; row < m_objects.size(); ++row)
            if ((m_nodes[row].written || m_objects[row].isBone()) && (animated[row] || focusing.contains(row)))
                m_shown[row] << poses[row];
        if (focusing.isEmpty())
            continue;
        const QVector<SceneObject> shown = shownScene(m_objects, frame);
        for (const int row : std::as_const(focusing))
            if (shown[row].blur > 0)
                m_shown[row].last().focus = float(focusOf(shown, shown[row]));
    }
}

QString Writer::imageNamed(const QString &path) {
    if (path.isEmpty())
        return {};
    auto found = m_images.constFind(path);
    if (found == m_images.constEnd())
        found = m_images.insert(path, m_place ? m_place(path) : QString());
    return *found;
}

// How a texture lies on the object, or nothing when the mesh's own coordinates,
// if it has them, are as they should be: then it is still one with every
// other object that has the mesh.
std::optional<TextureMapping> Writer::mappingOf(const SceneObject &object, const PolyMesh &mesh, const Material &material) const {
    if (!material.maps.any())
        return std::nullopt;
    TextureMapping mapping = textureMapping(object.kind, object.scale, material.look.material.texture);
    if (laidByItsOwn(mesh, mapping.fit)) {
        if (mapping.size == 1 && mapping.rotation == 0)
            return std::nullopt;
        // These don't matter to it.
        mapping.kind.clear();
        mapping.scale = {1, 1, 1};
        mapping.upright = false;
        mapping.fit = TextureFit::Stretch;
        mapping.proportion = 1;
    }
    return mapping;
}

void Writer::nameShapes() {
    LikeMeshes like;
    // By the number of the mesh as each of its materials lies on it, and that
    // material's part. Which face wears which follows from the two.
    QHash<QVector<int>, int> numberOf;
    QVector<int> firsts;
    const QVector<bool> bent = bentRows(m_objects, animatedRows(m_objects));
    for (int row = 0; row < m_objects.size(); ++row) {
        const SceneObject &object = m_objects[row];
        if (!object.isExported())
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.isEmpty())
            continue;
        Node &node = m_nodes[row];
        Shape shape{mesh, drawnShading(object), {}, {}, node.worn.ofFaces, 0, {}};
        QVector<int> key;
        for (qsizetype i = 0; i < node.materials.size(); ++i) {
            shape.mappings << mappingOf(object, mesh, m_materials[node.materials[i]]);
            key << like.numberOf(mesh, shape.shading, shape.mappings.last());
            // With only one it doesn't matter which part that is.
            if (node.materials.size() > 1)
                shape.parts << node.worn.list[i].part, key << shape.parts.last();
        }
        // One that bends has a mesh of its own, whoever has the same at rest.
        if (!takeSkin(row, mesh, &shape))
            node.bends = bent[row];
        const bool own = node.bends || node.skinned || node.shaped;
        const int number = own ? int(m_shapes.size()) : numberOf.value(key, int(m_shapes.size()));
        if (number == m_shapes.size()) {
            if (!own)
                numberOf.insert(key, number);
            m_shapes << shape;
            firsts << row;
        }
        ++m_shapes[number].users;
        node.shape = number;
    }
    QSet<QString> taken;
    for (int i = 0; i < m_shapes.size(); ++i)
        if (m_shapes[i].users > 1)
            m_shapes[i].name = freeOf(QStringLiteral("Mesh_") + plainName(m_objects[firsts[i]].meshId, QString::number(i)), &taken);
}

bool Writer::write() {
    arrange();
    nameShapes();
    pose();
    measure();
    joinBones();
    place();
    shareHair();
    QVector<UsdMeta> meta{metaToken("defaultPrim", QStringLiteral("Scene")), metaString("doc", QStringLiteral("Omablend"))};
    if (isAnimated(m_objects) || hairSways(m_objects)) {
        // A time is a frame, by its own number.
        const Timing &timing = m_stage.timing;
        meta << metaInt("endTimeCode", timing.last) << metaInt("framesPerSecond", timing.fps) << metaInt("metersPerUnit", 1)
             << metaInt("startTimeCode", timing.first) << metaInt("timeCodesPerSecond", timing.fps);
    } else {
        meta << metaInt("metersPerUnit", 1);
    }
    meta << metaToken("upAxis", QStringLiteral("Y"));
    m_sink.stage(meta);
    if (std::any_of(m_shapes.cbegin(), m_shapes.cend(), [](const Shape &shape) { return shape.users > 1; })) {
        m_sink.open(UsdOpening::Class, "Scope", "Meshes", {});
        for (const Shape &shared : std::as_const(m_shapes)) {
            if (shared.users < 2)
                continue;
            m_sink.open(UsdOpening::Def, "Mesh", shared.name, {});
            shape(shared);
            m_sink.close();
        }
        m_sink.close();
    }
    m_sink.open(UsdOpening::Def, "Xform", "Scene", {});
    if (!m_materials.isEmpty()) {
        m_sink.open(UsdOpening::Def, "Scope", "Materials", {});
        for (const Material &one : std::as_const(m_materials))
            material(one);
        hairMaterials();
        m_sink.close();
    }
    // Rows still to write, last first, and between them the ends of those
    // whose children are done; a chain of parents may be too long to call
    // down.
    struct Step {
        int row;
        bool end = false;
    };
    QVector<Step> steps;
    const auto push = [&](const QVector<int> &rows) {
        for (auto row = rows.crbegin(); row != rows.crend(); ++row)
            steps.append(Step{*row});
    };
    const auto writeUnder = [&](const QVector<int> &rows) {
        push(rows);
        while (!steps.isEmpty()) {
            const Step step = steps.takeLast();
            if (step.end) {
                m_sink.close();
                m_moved[step.row] = {};
                continue;
            }
            startObject(step.row);
            steps.append(Step{step.row, true});
            push(m_nodes[step.row].children);
        }
    };
    writeUnder(m_roots);
    for (const Bones &rig : std::as_const(m_rigs)) {
        startBones(rig);
        writeUnder(rig.meshes);
        m_sink.close();
    }
    m_sink.close();
    return m_sink.finish();
}

// Finds how the mesh of this row goes with its bones and its shapes, if it can,
// and has shape be the mesh with none of either showing. shown is the mesh as
// it is at rest.
bool Writer::takeSkin(int row, const PolyMesh &shown, Shape *shape) {
    const SceneObject &object = m_objects[row];
    if (!object.hasSkin() && object.mesh.shapes.isEmpty())
        return false;
    // What has a shape for each frame has points for each frame, which is as
    // much to say and is what everything reads.
    if (std::any_of(object.mesh.shapes.cbegin(), object.mesh.shapes.cend(), [](const ShapeKey &one) { return isFrameShape(one.name); })) {
        m_flows << row;
        return false;
    }
    PolyMesh plain;
    QVector<ShapeKey> shapes;
    QString why;
    if (!shapesThrough(object, object.modifiers.size(), &plain, &shapes, &why) || plain.faces != shown.faces || plain.vertices.size() != shown.vertices.size()) {
        m_changed << row;
        return false;
    }
    Skin skin;
    QVector<SkinBone> bones;
    for (const Modifier &modifier : object.modifiers) {
        if (!modifier.enabled || modifier.type != Modifier::Skin)
            continue;
        skin.method = modifier.method;
        for (const SkinBone &one : modifier.bones)
            if (const int bone = m_boneRows.value(one.bone, -1); bone >= 0)
                bones << one, skin.bones << bone;
    }
    int loose = 0;
    skin.weights = skinWeights(plain, bones, &loose);
    if (bones.isEmpty() || loose == plain.vertices.size()) {
        if (shapes.isEmpty())
            return false;
        skin.bones.clear();
        skin.weights = {};
    } else if (loose > 0) {
        // A point without a joint is nowhere in USD: what follows no bone
        // follows the mesh, which is a joint for it.
        const quint16 own = quint16(skin.bones.size());
        skin.bones << row;
        for (qsizetype p = 0; p < skin.weights.size(); ++p)
            if (!(skin.weights.weights[p][0] > 0))
                skin.weights.bones[p] = {own, 0, 0, 0}, skin.weights.weights[p] = {1, 0, 0, 0};
    }
    m_nodes[row].skinned = !skin.bones.isEmpty();
    m_nodes[row].shaped = skin.bones.isEmpty();
    shape->mesh = plain;
    shape->mesh.shapes = shapes;
    skin.rest = shapeWeights(object);
    m_skins.insert(row, skin);
    return true;
}

// Follows the meshes with bones and shapes through every frame, to see how far
// what USD makes of them is from how they are here. One that is too far off, as
// with modifiers after its skin that turn on how it is bent, goes point by point.
void Writer::measure() {
    if (m_skins.isEmpty())
        return;
    const auto seen = [](Points points, const QMatrix4x4 &place) {
        for (QVector3D &point : points)
            point = place.map(point);
        return points;
    };
    for (auto skin = m_skins.begin(); skin != m_skins.end(); ++skin) {
        const Points box = extentOf(seen(m_shapes[m_nodes[skin.key()].shape].mesh.vertices, objectTransform(m_objects[skin.key()])));
        skin->size = (box[1] - box[0]).length();
    }
    if (isAnimated(m_objects))
        for (int frame = m_stage.timing.first; frame <= m_stage.timing.last; ++frame) {
            const QVector<SceneObject> shown = shownScene(m_objects, frame);
            for (auto skin = m_skins.begin(); skin != m_skins.end(); ++skin) {
                const int row = skin.key();
                const PolyMesh &mesh = m_shapes[m_nodes[row].shape].mesh;
                skin->shown << shapeWeights(shown[row]);
                const QMatrix4x4 stands = objectTransform(shown[row]);
                const PolyMesh drawn = evaluatedMesh(shown[row]);
                const Points here = seen(drawn.vertices, m_nodes[row].skinned ? stands : QMatrix4x4());
                skin->extents << extentOf(here);
                if (drawn.vertices.size() != mesh.vertices.size() || drawn.faces != mesh.faces) {
                    m_nodes[row].remade = true;
                    continue;
                }
                const Points unbent = shapedBy(mesh, skin->shown.last()).vertices;
                const auto farthestOff = [&](const Points &there) {
                    float most = 0;
                    for (qsizetype i = 0; i < here.size(); ++i)
                        most = std::max(most, (here[i] - there[i]).lengthSquared());
                    return std::sqrt(most);
                };
                if (m_nodes[row].shaped) {
                    skin->off = std::max(skin->off, farthestOff(unbent) * std::cbrt(std::abs(float(stands.determinant()))));
                    continue;
                }
                QVector<QMatrix4x4> ways;
                for (const int bone : std::as_const(skin->bones))
                    ways << objectTransform(shown[bone]) * objectTransform(m_objects[bone]).inverted();
                const Points bound = seen(unbent, objectTransform(m_objects[row]));
                skin->off = std::max(skin->off, farthestOff(skinned(bound, skin->weights, ways, skin->method)));
                if (skin->method != SkinMethod::Linear)
                    skin->offLinear = std::max(skin->offLinear, farthestOff(skinned(bound, skin->weights, ways)));
            }
        }
    for (int row = 0; row < m_objects.size(); ++row) {
        const auto skin = m_skins.constFind(row);
        if (skin == m_skins.constEnd() || skin->off <= skin->size * 0.01f)
            continue;
        m_strayed << row;
        Node &node = m_nodes[row];
        node.skinned = node.shaped = false;
        node.bends = true;
        m_shapes[node.shape].mesh = evaluatedMesh(m_objects[row]);
        m_skins.erase(skin);
    }
}

// Which bones hang together, and in which order and by which names they are
// joints: each after the one it hangs from.
void Writer::joinBones() {
    QVector<bool> held(m_objects.size(), false);
    for (int row = 0; row < m_objects.size(); ++row)
        held[row] = m_objects[row].isBone() && m_objects[row].wanted;
    for (const Skin &skin : std::as_const(m_skins))
        for (const int bone : skin.bones)
            held[bone] = true;
    // A scale goes on to what hangs from a joint in USD, which only one that is
    // the same every way can be told without: with any other it hangs from none.
    const auto even = [&](int row) {
        const auto fine = [](const QVector3D &scale) {
            return scale.x() > 0 && std::abs(scale.y() - scale.x()) <= 1e-6f * scale.x() && std::abs(scale.z() - scale.x()) <= 1e-6f * scale.x();
        };
        return fine(m_objects[row].scale) && std::all_of(m_shown[row].cbegin(), m_shown[row].cend(), [&](const Pose &pose) { return fine(pose.scale); });
    };
    QVector<int> above(m_objects.size(), -1), group(m_objects.size());
    for (int row = 0; row < m_objects.size(); ++row)
        group[row] = row;
    const auto groupOf = [&](int row) {
        while (group[row] != row)
            row = group[row] = group[group[row]];
        return row;
    };
    QVector<QVector<int>> below(m_objects.size());
    QVector<int> tops;
    for (int row = 0; row < m_objects.size(); ++row) {
        if (!held[row])
            continue;
        int over = m_objects[row].isBone() ? m_nodes[row].over : -1;
        while (over >= 0 && m_objects[over].isBone() && !held[over])
            over = m_nodes[over].over;
        if (over >= 0 && m_objects[over].isBone())
            group[groupOf(row)] = groupOf(over);
        if (over >= 0 && m_objects[over].isBone() && even(over))
            above[row] = over, below[over] << row;
        else
            tops << row;
    }
    for (int row = 0; row < m_objects.size(); ++row)
        if (const auto skin = m_skins.constFind(row); skin != m_skins.constEnd())
            for (const int bone : skin->bones)
                group[groupOf(bone)] = groupOf(skin->bones.first());

    // Bones that are only there for others to reach for have done all they do
    // in how those move, and would be skeletons of nothing.
    QSet<int> wanted, reached;
    for (int row = 0; row < m_objects.size(); ++row) {
        if (m_skins.contains(row) && !m_skins[row].bones.isEmpty())
            wanted << groupOf(m_skins[row].bones.first());
        if (!m_objects[row].isBone() && m_nodes[row].written && m_nodes[row].over >= 0)
            wanted << groupOf(m_nodes[row].over);
        for (const QString &aim : {m_objects[row].rig.reach.target, m_objects[row].rig.reach.pole})
            if (const int bone = m_boneRows.value(aim, -1); bone >= 0)
                reached << groupOf(bone);
    }
    tops.removeIf([&](int row) {
        if (wanted.contains(groupOf(row)) || !reached.contains(groupOf(row)))
            return false;
        m_aims << row;
        return true;
    });

    QHash<int, int> rigOf;
    QVector<QSet<QString>> taken;
    QVector<int> placeOf(m_objects.size(), -1);
    for (const int top : std::as_const(tops)) {
        const int key = groupOf(top);
        if (!rigOf.contains(key)) {
            rigOf.insert(key, int(m_rigs.size()));
            m_rigs << Bones();
            taken << QSet<QString>();
        }
        const int at = rigOf.value(key);
        Bones &rig = m_rigs[at];
        QVector<int> waiting{top};
        while (!waiting.isEmpty()) {
            const int row = waiting.takeLast();
            Joint joint{row, above[row] >= 0 ? placeOf[above[row]] : -1, freeOf(plainName(m_objects[row].name, QStringLiteral("Bone")), &taken[at])};
            if (joint.above >= 0)
                joint.path = rig.joints[joint.above].path + '/' + joint.path;
            placeOf[row] = int(rig.joints.size());
            rig.joints << joint;
            for (auto child = below[row].crbegin(); child != below[row].crend(); ++child)
                waiting << *child;
        }
    }
    for (int row = 0; row < m_objects.size(); ++row) {
        const auto skin = m_skins.find(row);
        if (skin == m_skins.end() || skin->bones.isEmpty())
            continue;
        skin->rig = rigOf.value(groupOf(skin->bones.first()));
        m_rigs[skin->rig].meshes << row;
        for (auto &bones : skin->weights.bones)
            for (size_t i = 0; i < bones.size(); ++i)
                bones[i] = quint16(skin->weights.weights[&bones - skin->weights.bones.data()][i] > 0 ? placeOf[skin->bones[bones[i]]] : 0);
    }
    for (Bones &rig : m_rigs) {
        const SceneObject &first = m_objects[rig.meshes.isEmpty() ? rig.joints.first().row : rig.meshes.first()];
        rig.called = first.name;
        rig.name = freeOf(plainName(first.name, QStringLiteral("Bones")) + u'_' + plainName(first.key, QStringLiteral("0")) + QStringLiteral("_Rig"), &m_taken);
    }
}

// Which prim each row is under. What follows bones is beside them, and what
// is parented to it, or to a bone, stands for itself: a skeleton moves no prim.
void Writer::place() {
    for (int row = 0; row < m_objects.size(); ++row) {
        Node &node = m_nodes[row];
        if (!node.written || node.skinned)
            continue;
        node.parent = node.over >= 0 && m_nodes[node.over].skinned ? -1 : node.over;
        (node.parent >= 0 ? m_nodes[node.parent].children : m_roots) << row;
    }
}

QByteArray Writer::pathOf(int row) const {
    QByteArrayList names;
    for (int at = row; at >= 0; at = m_nodes[at].parent)
        names.prepend(m_nodes[at].name);
    return "/Scene/" + names.join('/');
}

// How large a joint is when it is bound. One that is flat stays so.
QVector3D Writer::boundScale(int row) const {
    const QVector3D scale = m_objects[row].scale;
    return scale.x() != 0 && scale.y() != 0 && scale.z() != 0 ? scale : QVector3D(1, 1, 1);
}

// At a frame, or at rest for one below 0.
Writer::Local Writer::localsAt(const Bones &rig, qsizetype frame) const {
    Local out;
    QVector<Pose> poses;
    for (const Joint &joint : rig.joints) {
        const QVector<Pose> &shown = m_shown[joint.row];
        Pose pose = frame >= 0 && frame < shown.size() ? shown[frame] : restPose(m_objects[joint.row]);
        // Joints are said as large as they are against how they were bound, for
        // Blender takes how far one goes for so many of its own sizes then.
        pose.scale /= boundScale(joint.row);
        poses << pose;
        Place place = placeOf(pose.position, pose.rotation);
        QVector3D size = pose.scale;
        if (joint.above >= 0) {
            const Pose &over = poses[joint.above];
            place = back(placeOf(over.position, over.rotation)) * place;
            for (double &part : place.at)
                part /= double(over.scale.x());
            size /= over.scale.x();
        }
        QMatrix3x3 turn;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                turn(r, c) = float(place.m[r][c]), place.m[r][c] *= double(size[c]);
        out.moves << positionOf(place);
        out.turns << QQuaternion::fromRotationMatrix(turn).normalized().toVector4D();
        out.sizes << size;
        out.whole.push_back(place);
    }
    for (QVector4D &turn : out.turns)
        turn = {turn.w(), turn.x(), turn.y(), turn.z()};
    return out;
}

void Writer::tokens(bool custom, bool uniform, QByteArrayView name, const QStringList &all) {
    field(custom, uniform, UsdType::Token, true, name, usdTokens(all));
}

void Writer::matrices(QByteArrayView name, const std::vector<Place> &all) {
    // USD's matrices work on rows, so a place lies on its side there.
    UsdSent value;
    value.kind = UsdSent::Kind::Matrices;
    for (const Place &place : all)
        value.matrices << matrixOf(place);
    field(false, true, UsdType::Matrix4d, true, name, value);
}

// The joints with how they stand and move, and how much of each shape of the
// meshes in these rows shows. With no bones at all it has one that never moves,
// as a skeleton without joints is none.
void Writer::skeleton(const QByteArray &path, const Bones &rig, const QVector<int> &shaped) {
    m_sink.open(UsdOpening::Def, "Skeleton", "Skeleton", {metaSchemas({QStringLiteral("SkelBindingAPI")})});
    QStringList paths, names, ids, parents;
    std::vector<Place> bound;
    QVector<float> lengths;
    Local still = localsAt(rig, -1);
    bool odd = false;
    for (qsizetype i = 0; i < rig.joints.size(); ++i) {
        const Joint &joint = rig.joints[i];
        const SceneObject &object = m_objects[joint.row];
        paths << QString::fromLatin1(joint.path);
        names << object.name;
        ids << object.key;
        lengths << (object.isBone() ? object.length * std::abs(object.scale.y()) : 0);
        const int over = object.isBone() ? m_nodes[joint.row].over : -1;
        parents << (over >= 0 ? m_objects[over].key : QString());
        odd = odd || (over >= 0 ? joint.above < 0 || rig.joints[joint.above].row != over : false);
        Place stands = placeOf(object.position, object.rotation);
        for (auto &part : stands.m)
            for (int c = 0; c < 3; ++c)
                part[c] *= double(object.scale[c] / boundScale(joint.row)[c]);
        bound.push_back(stands);
    }
    if (rig.joints.isEmpty()) {
        paths << QStringLiteral("Still");
        bound.emplace_back();
        still = {{QVector3D()}, {QVector3D(1, 1, 1)}, {QVector4D(1, 0, 0, 0)}, {Place()}};
    }
    tokens(false, true, "joints", paths);
    matrices("bindTransforms", bound);
    matrices("restTransforms", still.whole);
    if (!rig.joints.isEmpty()) {
        field(true, false, UsdType::String, true, "userProperties:omablend:names", usdStrings(names));
        field(true, false, UsdType::String, true, "userProperties:omablend:ids", usdStrings(ids));
        if (odd)
            field(true, false, UsdType::String, true, "userProperties:omablend:parents", usdStrings(parents));
        field(true, false, UsdType::Float, true, "userProperties:omablend:lengths", usdFloats(lengths));
    } else {
        // So that reading it back makes no bone of it.
        field(true, false, UsdType::String, true, "userProperties:omablend:ids", usdStrings({QString()}));
    }

    QStringList shapes;
    for (const int row : shaped)
        for (const QByteArray &name : m_shapeNames[row])
            shapes << QString::fromLatin1(name);
    qsizetype frames = 0;
    for (const Joint &joint : rig.joints)
        frames = std::max(frames, m_shown[joint.row].size());
    if (frames > 0 || !shapes.isEmpty()) {
        m_sink.relationship("skel:animationSource", {path + "/Skeleton/Motion"}, false);
        m_sink.open(UsdOpening::Def, "SkelAnimation", "Motion", {});
        tokens(false, true, "joints", paths);
        QVector<Local> shown;
        for (qsizetype i = 0; i < frames; ++i) {
            shown << localsAt(rig, i);
            // A turn can be said by two quaternions, and halfway between two
            // frames is only right from one on the same side as the last.
            const QVector<QVector4D> &last = i > 0 ? shown[i - 1].turns : still.turns;
            for (qsizetype j = 0; j < last.size(); ++j)
                if (QVector4D &turn = shown[i].turns[j]; QVector4D::dotProduct(turn, last[j]) < 0)
                    turn = -turn;
        }
        sampled(false, false, UsdType::Float3, true, "translations", still.moves, frames, [&](qsizetype i) { return shown[i].moves; });
        sampled(false, false, UsdType::Quatf, true, "rotations", still.turns, frames, [&](qsizetype i) { return shown[i].turns; });
        sampled(false, false, UsdType::Half3, true, "scales", still.sizes, frames, [&](qsizetype i) { return shown[i].sizes; });
        if (!shapes.isEmpty()) {
            const auto weightsOf = [&](qsizetype frame) {
                QVector<float> all;
                for (const int row : shaped) {
                    const Skin &skin = *m_skins.constFind(row);
                    QVector<float> own = frame < 0 ? skin.rest : skin.shown[frame];
                    own.resize(m_shapeNames[row].size());
                    all << own;
                }
                return all;
            };
            tokens(false, true, "blendShapes", shapes);
            const QVector<float> rested = weightsOf(-1);
            sampled(false, false, UsdType::Float, true, "blendShapeWeights", rested, m_skins.constFind(shaped.first())->shown.size(), weightsOf);
        }
        m_sink.close();
    }
    m_sink.close();
}

// A SkelRoot with its skeleton; what follows it comes next.
void Writer::startBones(const Bones &rig) {
    m_sink.open(UsdOpening::Def, "SkelRoot", rig.name, {metaString("displayName", rig.called)});
    if (!rig.meshes.isEmpty()) {
        // Around all that follow it, wherever they go.
        const auto around = [&](qsizetype frame) {
            Points corners;
            for (const int row : rig.meshes) {
                const Skin &skin = *m_skins.constFind(row);
                if (frame >= 0) {
                    corners << skin.extents[frame];
                    continue;
                }
                Points points = shapedBy(m_shapes[m_nodes[row].shape].mesh, skin.rest).vertices;
                const QMatrix4x4 place = objectTransform(m_objects[row]);
                for (QVector3D &point : points)
                    point = place.map(point);
                corners << extentOf(points);
            }
            return extentOf(corners);
        };
        const Points rest = around(-1);
        sampled(false, false, UsdType::Float3, true, "extent", rest, m_skins.constFind(rig.meshes.first())->extents.size(), around);
    }
    QVector<int> shaped;
    QSet<QString> taken;
    for (const int row : rig.meshes) {
        if (m_shapes[m_nodes[row].shape].mesh.shapes.isEmpty())
            continue;
        shaped << row;
        // The weights of all of them are in one list, by name.
        for (const ShapeKey &shape : std::as_const(m_shapes[m_nodes[row].shape].mesh.shapes))
            m_shapeNames[row] << freeOf(plainName(shape.name, QStringLiteral("Shape")), &taken);
    }
    skeleton("/Scene/" + rig.name, rig, shaped);
}

// What ties a mesh to its skeleton.
void Writer::skinOf(int row) {
    const Node &node = m_nodes[row];
    const Skin &skin = *m_skins.constFind(row);
    const QByteArray root = node.skinned ? "/Scene/" + m_rigs[skin.rig].name : pathOf(row) + '/' + node.name;
    m_sink.relationship("skel:skeleton", {root + "/Skeleton"}, false);
    if (node.skinned) {
        UsdSent bound;
        bound.kind = UsdSent::Kind::Matrix;
        bound.matrix = objectTransform(m_objects[row]);
        field(false, false, UsdType::Matrix4d, false, "primvars:skel:geomBindTransform", bound);
        // As many for each point as the most any has.
        int width = 1;
        for (const auto &weights : skin.weights.weights)
            while (width < mostInfluences && weights[size_t(width)] > 0)
                ++width;
        const QVector<UsdMeta> meta{metaInt("elementSize", width), metaToken("interpolation", QStringLiteral("vertex"))};
        const qsizetype count = skin.weights.size() * width;
        QVector<int> indices(count);
        QVector<float> weights(count);
        for (qsizetype i = 0; i < count; ++i) {
            indices[i] = int(skin.weights.bones[i / width][size_t(i % width)]);
            weights[i] = skin.weights.weights[i / width][size_t(i % width)];
        }
        field(false, false, UsdType::Int, true, "primvars:skel:jointIndices", usdInts(indices), meta);
        field(false, false, UsdType::Float, true, "primvars:skel:jointWeights", usdFloats(weights), meta);
        if (skin.method != SkinMethod::Linear)
            field(false, true, UsdType::Token, false, "primvars:skel:skinningMethod", usdToken(QStringLiteral("dualQuaternion")));
    }
    if (!m_shapes[node.shape].mesh.shapes.isEmpty())
        blendShapes(row, root + '/' + node.name + (node.skinned ? '/' + node.name : QByteArray()));
}

// How far each shape takes the points it moves, and their normals where each
// point has one.
void Writer::blendShapes(int row, const QByteArray &path) {
    const Shape &shape = m_shapes[m_nodes[row].shape];
    const PolyMesh &mesh = shape.mesh;
    const QVector<QByteArray> &names = m_shapeNames[row];
    QStringList shapeNames;
    QVector<QByteArray> targets;
    for (const QByteArray &name : names) {
        shapeNames << QString::fromLatin1(name);
        targets << path + '/' + name;
    }
    tokens(false, true, "skel:blendShapes", shapeNames);
    m_sink.relationship("skel:blendShapeTargets", targets, true);
    NormalsOn on;
    on.faces = false;
    const QVector<QVector<QVector3D>> corners = cornerNormals(mesh, shape.shading);
    on.narrow(mesh, corners);
    const Points normals = on.points ? on.of(mesh, corners) : Points();
    for (qsizetype s = 0; s < names.size(); ++s) {
        const Points moves = movesOf(mesh.shapes[s], mesh.vertices.size());
        Points turned(moves.size());
        if (on.points) {
            PolyMesh taken = withoutShapes(mesh);
            for (qsizetype i = 0; i < moves.size(); ++i)
                taken.vertices[i] += moves[i];
            turned = on.of(taken, cornerNormals(taken, shape.shading));
            for (qsizetype i = 0; i < turned.size(); ++i)
                turned[i] -= normals[i];
        }
        QVector<int> points;
        for (qsizetype i = 0; i < moves.size(); ++i)
            if (!moves[i].isNull() || turned[i].lengthSquared() > 1e-10f)
                points << int(i);
        Points offsets(points.size());
        Points normalOffsets(on.points ? points.size() : 0);
        QVector<int> indices(points.size());
        for (qsizetype i = 0; i < points.size(); ++i) {
            offsets[i] = moves[points[i]];
            if (on.points)
                normalOffsets[i] = turned[points[i]];
            indices[i] = points[i];
        }
        m_sink.open(UsdOpening::Def, "BlendShape", names[s], {metaString("displayName", mesh.shapes[s].name)});
        field(false, true, UsdType::Vector3f, true, "offsets", usdVec3s(offsets));
        if (on.points)
            field(false, true, UsdType::Vector3f, true, "normalOffsets", usdVec3s(normalOffsets));
        field(false, true, UsdType::Int, true, "pointIndices", usdInts(indices));
        m_sink.close();
    }
}

// What of bones and shapes isn't in the file as it is here, and why.
QStringList Writer::saidOfSkins() const {
    QStringList said;
    const auto say = [&](const QStringList &names, const QString &sentence) {
        if (!names.isEmpty())
            said << sentence.arg(namedShort(names));
    };
    const auto length = [](float far) { return QString::number(double(far), 'g', 2); };
    QStringList thinned, off;
    float farThin = 0, farOff = 0;
    for (int row = 0; row < m_objects.size(); ++row) {
        const auto skin = m_skins.constFind(row);
        if (skin == m_skins.constEnd())
            continue;
        // A thousandth of a thing's size is what an eye can just see.
        if (skin->offLinear > skin->size * 1e-3f)
            thinned << m_objects[row].name, farThin = std::max(farThin, skin->offLinear);
        if (skin->off > skin->size * 1e-3f)
            off << m_objects[row].name, farOff = std::max(farOff, skin->off);
    }
    say(thinned, QStringLiteral("These keep their volume where they bend, which the file says as dual quaternions; a program that bends the linear way has their points up to %1 units off, "
                                "as Blender does until Preserve Volume is ticked in their Armature modifier: %2.").arg(length(farThin), QStringLiteral("%1")));
    say(off, QStringLiteral("Modifiers after the bones or shapes of these work on the bent mesh here and on the unbent one in USD, which has points up to %1 units off: %2.")
                 .arg(length(farOff), QStringLiteral("%1")));
    QStringList aims;
    for (const int row : m_aims)
        aims << m_objects[row].name;
    say(aims, QStringLiteral("Bones that others only reach for are left out, as those move as they do without them: %1."));
    // What stands still all along has nothing to say for its frames.
    const auto moving = [&](const QVector<int> &rows) {
        QStringList names;
        for (const int row : rows)
            if (m_nodes[row].bends)
                names << m_objects[row].name;
        return names;
    };
    say(moving(m_strayed), QStringLiteral("Points for every frame and neither bones nor shapes, as the modifiers after those would come out visibly different: %1."));
    say(moving(m_flows), QStringLiteral("Points for every frame, as cloth has another shape in each: %1."));
    say(moving(m_changed), QStringLiteral("Points for every frame and neither bones nor shapes, as modifiers make other faces with a shape than without: %1."));
    return said;
}

void Writer::material(const Material &material) {
    const QByteArray &name = material.name;
    const Maps &maps = material.maps;
    const SurfaceMaterial &surface = material.look.material;
    const auto colorOf = [](const Pose &pose) { return linear(pose.color); };
    const auto numeric = [&](bool custom, QByteArrayView fieldName, float number) { field(custom, false, UsdType::Float, false, fieldName, usdFloat(number)); };
    QVector<UsdMeta> meta;
    if (material.look.part > 0)
        meta << metaString("displayName", material.look.name);
    m_sink.open(UsdOpening::Def, "Material", name, meta);
    m_sink.connection(UsdType::Token, "outputs:surface", "/Scene/Materials/" + name + "/Surface.outputs:surface");
    // What a UsdPreviewSurface has no place for, or, as with glass, mixes with
    // something else.
    if (surface.transmission > 0)
        numeric(true, "userProperties:omablend:transmission", surface.transmission);
    const MaterialLayers &layers = surface.layers;
    const auto kept = [&](const QString &fieldName) {
        return (layers.sheen > 0 && fieldName.startsWith("sheen")) || (layers.subsurface > 0 && fieldName.startsWith("subsurface"));
    };
    for (const LayerNumber &number : layerNumbers())
        if (kept(number.name))
            numeric(true, "userProperties:omablend:" + number.name.toLatin1(), layers.*number.value);
    for (const LayerColor &layer : layerColors())
        if (kept(layer.name))
            field(true, false, UsdType::Color3f, false, "userProperties:omablend:" + layer.name.toLatin1(), usdVec3(linear(layers.*layer.value)));
    m_sink.open(UsdOpening::Def, "Shader", "Surface", {});
    field(false, true, UsdType::Token, false, "info:id", usdToken(QStringLiteral("UsdPreviewSurface")));
    const auto from = [&](UsdType type, QByteArrayView input, const char *output) {
        m_sink.connection(type, input, "/Scene/Materials/" + name + '/' + output);
    };
    if (maps.color.isEmpty())
        varying(false, false, UsdType::Color3f, "inputs:diffuseColor", material, colorOf);
    else
        from(UsdType::Color3f, "inputs:diffuseColor", "Color.outputs:rgb");
    const bool glows = surface.emission > 0 || (material.look.part == 0 && changes(m_objects[material.row], Channel::Emission));
    if (glows && !(maps.color.isEmpty() && maps.emission.isEmpty()))
        from(UsdType::Color3f, "inputs:emissiveColor", "Glow.outputs:rgb");
    else if (glows)
        varying(false, false, UsdType::Color3f, "inputs:emissiveColor", material, [](const Pose &pose) { return linear(pose.color) * pose.emission; });
    if (maps.metallic.isEmpty())
        varying(false, false, UsdType::Float, "inputs:metallic", material, [](const Pose &pose) { return pose.metallic; });
    else
        from(UsdType::Float, "inputs:metallic", "Metallic.outputs:r");
    if (maps.roughness.isEmpty())
        varying(false, false, UsdType::Float, "inputs:roughness", material, [](const Pose &pose) { return pose.roughness; });
    else
        from(UsdType::Float, "inputs:roughness", "Roughness.outputs:r");
    if (!maps.normal.isEmpty())
        from(UsdType::Normal3f, "inputs:normal", "Normal.outputs:rgb");
    if (surface.ior != SurfaceMaterial::defaultIor)
        numeric(false, "inputs:ior", surface.ior);
    if (!maps.occlusion.isEmpty())
        from(UsdType::Float, "inputs:occlusion", "Occlusion.outputs:r");
    const float opacity = float(material.look.color.alphaF()) * (1 - surface.transmission);
    // What is clear is in the colour image's own alpha, or in a picture of its own.
    const bool ownAlpha = surface.texture.isClear() && surface.texture.opacity.isEmpty() && !maps.color.isEmpty();
    if (ownAlpha)
        from(UsdType::Float, "inputs:opacity", "Color.outputs:a");
    else if (!maps.opacity.isEmpty())
        from(UsdType::Float, "inputs:opacity", "Opacity.outputs:r");
    else if (opacity < 1)
        numeric(false, "inputs:opacity", opacity);
    if ((ownAlpha || !maps.opacity.isEmpty()) && surface.texture.alpha == TextureAlpha::Cut)
        numeric(false, "inputs:opacityThreshold", surface.texture.cutoff * opacity);
    if (layers.clearcoat > 0) {
        numeric(false, "inputs:clearcoat", layers.clearcoat);
        numeric(false, "inputs:clearcoatRoughness", layers.clearcoatRoughness);
    }
    field(false, false, UsdType::Token, false, "outputs:surface", {});
    m_sink.close();
    if (maps.any()) {
        m_sink.open(UsdOpening::Def, "Shader", "Coordinates", {});
        field(false, true, UsdType::Token, false, "info:id", usdToken(QStringLiteral("UsdPrimvarReader_float2")));
        field(false, false, UsdType::String, false, "inputs:varname", usdString(QStringLiteral("st")));
        field(false, false, UsdType::Float2, false, "outputs:result", {});
        m_sink.close();
    }
    // An image's numbers are multiplied by the material's own.
    if (!maps.color.isEmpty())
        image(material, "Color", maps.color, "sRGB", UsdType::Float3, "outputs:rgb",
              [=](const Pose &pose) { return QVector4D(linear(pose.color), ownAlpha ? opacity : 1); }, ownAlpha ? "outputs:a" : nullptr);
    // The same image again, as strong as the object glows.
    if (glows && !maps.emission.isEmpty())
        image(material, "Glow", maps.emission, "sRGB", UsdType::Float3, "outputs:rgb",
              [](const Pose &pose) { return QVector4D(pose.emission, pose.emission, pose.emission, 1); });
    else if (glows && !maps.color.isEmpty())
        image(material, "Glow", maps.color, "sRGB", UsdType::Float3, "outputs:rgb",
              [](const Pose &pose) { return QVector4D(linear(pose.color) * pose.emission, 1); });
    if (!maps.normal.isEmpty())
        image(material, "Normal", maps.normal, "raw", UsdType::Float3, "outputs:rgb", [](const Pose &) { return QVector4D(2, 2, 2, 1); });
    if (!maps.roughness.isEmpty())
        image(material, "Roughness", maps.roughness, "raw", UsdType::Float, "outputs:r",
              [](const Pose &pose) { return QVector4D(pose.roughness, pose.roughness, pose.roughness, 1); });
    if (!maps.metallic.isEmpty())
        image(material, "Metallic", maps.metallic, "raw", UsdType::Float, "outputs:r",
              [](const Pose &pose) { return QVector4D(pose.metallic, pose.metallic, pose.metallic, 1); });
    if (!maps.occlusion.isEmpty())
        image(material, "Occlusion", maps.occlusion, "raw", UsdType::Float, "outputs:r", [](const Pose &) { return QVector4D(1, 1, 1, 1); });
    if (!maps.opacity.isEmpty())
        image(material, "Opacity", maps.opacity, "raw", UsdType::Float, "outputs:r", [=](const Pose &) { return QVector4D(opacity, opacity, opacity, 1); });
    m_sink.close();
}

template <typename Of>
void Writer::image(const Material &material, const char *name, const QString &file, const char *space, UsdType output, const char *outputName, const Of &scale,
                   const char *second) {
    m_sink.open(UsdOpening::Def, "Shader", name, {});
    field(false, true, UsdType::Token, false, "info:id", usdToken(QStringLiteral("UsdUVTexture")));
    field(false, false, UsdType::Asset, false, "inputs:file", usdAsset(file));
    field(false, false, UsdType::Token, false, "inputs:sourceColorSpace", usdToken(QString::fromLatin1(space)));
    m_sink.connection(UsdType::Float2, "inputs:st", "/Scene/Materials/" + material.name + "/Coordinates.outputs:result");
    const QString wrap = material.maps.once ? QStringLiteral("clamp") : QStringLiteral("repeat");
    field(false, false, UsdType::Token, false, "inputs:wrapS", usdToken(wrap));
    field(false, false, UsdType::Token, false, "inputs:wrapT", usdToken(wrap));
    varying(false, false, UsdType::Float4, "inputs:scale", material, scale);
    // A normal map's 0 to 1 stands for -1 to 1.
    if (qstrcmp(name, "Normal") == 0)
        field(false, false, UsdType::Float4, false, "inputs:bias", usdVec4({-1, -1, -1, 0}));
    field(false, false, output, false, outputName, {});
    if (second)
        field(false, false, UsdType::Float, false, second, {});
    m_sink.close();
}

void Writer::startObject(int row) {
    const SceneObject &object = m_objects[row];
    const Node &node = m_nodes[row];
    m_sink.open(UsdOpening::Def, "Xform", node.name, {metaString("displayName", object.name)});
    field(true, false, UsdType::String, false, "userProperties:omablend:id", usdString(object.key));
    field(true, false, UsdType::String, false, "userProperties:omablend:name", usdString(object.name));
    // What the file's own tree doesn't say of whose child it is.
    if (node.over >= 0 && (node.over != node.parent || m_objects[node.over].isBone()))
        field(true, false, UsdType::String, false, "userProperties:omablend:parent", usdString(m_objects[node.over].key));

    // Under a parent a place is the way there from the parent's, as that is
    // written, so what rounding takes never adds up.
    const bool leads = !node.children.isEmpty();
    Place place = placeOf(object.position, object.rotation);
    QVector3D position = object.position, rotation = object.rotation, whole;
    if (node.parent >= 0) {
        const Place local = back(m_places[node.parent]) * place;
        split(local, {1, 1, 1}, &rotation, &whole);
        position = positionOf(local);
        place = m_places[node.parent] * placeOf(position, rotation);
    }
    m_places[row] = place;

    // One that follows bones stands where it did when it was bound to them:
    // some programs would have it moved twice.
    const QVector<Pose> still, &shown = node.skinned ? still : m_shown[row];
    const std::vector<Place> *above = node.parent >= 0 && !m_moved[node.parent].empty() ? &m_moved[node.parent] : nullptr;
    QVector<QVector3D> positions, rotations;
    for (qsizetype i = 0; i < shown.size(); ++i) {
        const Pose &pose = shown[i];
        if (node.parent < 0) {
            positions << pose.position;
            rotations << pose.rotation;
        } else {
            const Place &parent = above ? (*above)[size_t(i)] : m_places[node.parent];
            const Place local = back(parent) * placeOf(pose.position, pose.rotation);
            QVector3D turned, moved = positionOf(local);
            split(local, {1, 1, 1}, &turned, &whole);
            const QVector3D lastTurn = i ? rotations.last() : rotation, lastPlace = i ? positions.last() : position;
            // The same turn can be said in two ways, each with any whole
            // turns more; the nearest to the last is what lies between.
            const QVector3D one = nearestTurn(turned, lastTurn), other = nearestTurn({180 - turned.x(), turned.y() + 180, turned.z() + 180}, lastTurn);
            turned = (other - lastTurn).lengthSquared() < (one - lastTurn).lengthSquared() ? other : one;
            // One that only goes along with its parent stays put under it, but
            // for what rounding makes of it. It is held to where it was as
            // long as it is no farther off than that.
            const float reach = std::max({1.0f, std::abs(pose.position.x()), std::abs(pose.position.y()), std::abs(pose.position.z())});
            if ((moved - lastPlace).length() < 1e-5f * reach)
                moved = lastPlace;
            if ((turned - lastTurn).length() < 1e-3f)
                turned = lastTurn;
            positions << moved;
            rotations << turned;
        }
        if (leads)
            m_moved[row].push_back((node.parent < 0 ? Place() : above ? (*above)[size_t(i)] : m_places[node.parent])
                                   * placeOf(positions.last(), rotations.last()));
    }

    sampled(false, false, UsdType::Double3, false, "xformOp:translate", position, positions.size(), [&](qsizetype i) { return positions[i]; });
    sampled(false, false, UsdType::Float3, false, "xformOp:rotateZXY", rotation, rotations.size(), [&](qsizetype i) { return rotations[i]; });
    // A scale would stretch the children too, which it doesn't do here, so
    // one with children has it on its mesh.
    if (!leads && node.skinned)
        field(false, false, UsdType::Float3, false, "xformOp:scale", usdVec3(object.scale));
    else if (!leads)
        varying(false, false, UsdType::Float3, "xformOp:scale", row, [](const Pose &pose) { return pose.scale; });
    QStringList order{QStringLiteral("xformOp:translate"), QStringLiteral("xformOp:rotateZXY")};
    if (!leads)
        order << QStringLiteral("xformOp:scale");
    tokens(false, true, "xformOpOrder", order);
    if (node.shape >= 0)
        surface(row), hair(row);
    else if (isWritten(object) && object.isLight())
        light(row);
    else if (isWritten(object) && object.isCamera())
        camera(row);
}

// Only what is drawn is hidden, never the Xform with what is under it.
void Writer::visibility(int row) {
    const SceneObject &object = m_objects[row];
    const QVector<Pose> &shown = m_shown[row];
    const bool rest = object.visible && !object.withheld;
    const bool changes = !object.withheld && std::any_of(shown.cbegin(), shown.cend(), [rest](const Pose &pose) { return pose.visible != rest; });
    if (!rest || changes)
        m_sink.attribute(false, false, UsdType::Token, false, "visibility", usdVis(rest), m_stage.timing.first, changes ? shown.size() : 0,
                         [&](qsizetype i) { return usdVis(shown[i].visible); }, {});
}

// As the traced render has it: a bulb's size, and less among small things.
float Writer::lampRadius() const {
    QVector3D low, high;
    bool any = false;
    for (int row = 0; row < m_objects.size(); ++row) {
        const SceneObject &object = m_objects[row];
        if (m_nodes[row].shape < 0 || !object.visible || object.withheld)
            continue;
        QVector3D least, most;
        const QVector<QVector3D> &points = m_shapes[m_nodes[row].shape].mesh.vertices;
        for (qsizetype p = 0; p < points.size(); ++p)
            for (int i = 0; i < 3; ++i)
                least[i] = p ? std::min(least[i], points[p][i]) : points[p][i], most[i] = p ? std::max(most[i], points[p][i]) : points[p][i];
        const Place place = placeOf(object.position, object.rotation);
        for (int corner = 0; corner < 8; ++corner) {
            const QVector3D at = QVector3D(corner & 1 ? most.x() : least.x(), corner & 2 ? most.y() : least.y(), corner & 4 ? most.z() : least.z())
                * object.scale;
            for (int i = 0; i < 3; ++i) {
                const float there = float(place.m[i][0] * double(at.x()) + place.m[i][1] * double(at.y()) + place.m[i][2] * double(at.z()) + place.at[i]);
                low[i] = any ? std::min(low[i], there) : there, high[i] = any ? std::max(high[i], there) : there;
            }
            any = true;
        }
    }
    return any ? std::clamp(0.05f * (high - low).length() / 4, 0.0005f, 0.05f) : 0.05f;
}

void Writer::light(int row) {
    const SceneObject &object = m_objects[row];
    const bool sun = object.kind == u"sun", spot = object.kind == u"spot", panel = object.kind == u"area";
    QStringList schemas;
    if (spot)
        schemas << QStringLiteral("ShapingAPI");
    if (!object.castsShadow)
        schemas << QStringLiteral("ShadowAPI");
    const char *type = sun ? "DistantLight" : !panel ? "SphereLight" : object.panel.disc ? "DiskLight" : "RectLight";
    m_sink.open(UsdOpening::Def, type, m_nodes[row].name, schemas.isEmpty() ? QVector<UsdMeta>{} : QVector<UsdMeta>{metaSchemas(schemas)});
    varying(false, false, UsdType::Color3f, "inputs:color", row, [](const Pose &pose) { return linear(pose.color); });
    // See usdexport.h for where these come from.
    const float share = float(sun ? M_PI : panel ? 5 * M_PI : 4 * M_PI * lampReach2 / (1 + lampReach2 / LightLevel::fadeDistance2));
    varying(false, false, UsdType::Float, "inputs:intensity", row, [&](const Pose &pose) { return pose.strength * share; });
    field(false, false, UsdType::Bool, false, "inputs:normalize", usdBool(true));
    if (sun) {
        field(false, false, UsdType::Float, false, "inputs:angle", usdFloat(1)); // As wide as the traced render's.
    } else if (panel && object.panel.disc) {
        field(false, false, UsdType::Float, false, "inputs:radius", usdFloat(object.panel.width / 2));
    } else if (panel) {
        field(false, false, UsdType::Float, false, "inputs:height", usdFloat(object.panel.height));
        field(false, false, UsdType::Float, false, "inputs:width", usdFloat(object.panel.width));
    } else {
        if (m_lampRadius == 0)
            m_lampRadius = lampRadius();
        field(false, false, UsdType::Float, false, "inputs:radius", usdFloat(m_lampRadius));
    }
    if (spot) {
        // Half of it, and as here a rim as wide as its last quarter.
        field(false, false, UsdType::Float, false, "inputs:shaping:cone:angle", usdFloat(object.spotAngle / 2));
        field(false, false, UsdType::Float, false, "inputs:shaping:cone:softness", usdFloat(0.25f));
    }
    if (!object.castsShadow)
        field(false, false, UsdType::Bool, false, "inputs:shadow:enable", usdBool(false));
    visibility(row);
    varying(true, false, UsdType::Float, "userProperties:omablend:strength", row, [](const Pose &pose) { return pose.strength; });
    m_sink.close();
}

void Writer::camera(int row) {
    const SceneObject &object = m_objects[row];
    // The film is 36 mm wide, in tenths of a unit as USD counts it, and as high
    // as the picture's shape has it; the lens is then what gives the angle.
    constexpr float width = 0.36f;
    const float height = width / m_stage.aspect;
    const auto length = [height](const Pose &pose) { return height / 2 / std::tan(qDegreesToRadians(pose.fieldOfView) / 2); };
    m_sink.open(UsdOpening::Def, "Camera", m_nodes[row].name, {});
    field(false, false, UsdType::Float2, false, "clippingRange", usdVec2({0.01f, 10000}));
    varying(false, false, UsdType::Float, "focalLength", row, length);
    // How wide the lens is open, as a share of its length; 0 is no blur.
    varying(false, false, UsdType::Float, "fStop", row, [&](const Pose &pose) { return pose.blur > 0 ? length(pose) / 10 / pose.blur : 0; });
    float focus = object.focus;
    if (focus <= 0 && object.blur > 0)
        focus = float(focusOf(shownScene(m_objects, m_stage.timing.first), object));
    sampled(false, false, UsdType::Float, false, "focusDistance", focus, m_shown[row].size(), [&](qsizetype i) { return m_shown[row][i].focus; });
    if (object.parallelHeight > 0 || changes(object, Channel::Height)) {
        // The film is then as large as what it shows, in tenths of a unit too.
        const auto high = [&object](const Pose &pose) { return 10 * (pose.parallelHeight > 0 ? pose.parallelHeight : std::max(object.parallelHeight, 1.0f)); };
        varying(false, false, UsdType::Float, "horizontalAperture", row, [&](const Pose &pose) { return high(pose) * m_stage.aspect; });
        field(false, false, UsdType::Token, false, "projection", usdToken(QStringLiteral("orthographic")));
        varying(false, false, UsdType::Float, "verticalAperture", row, high);
        if (object.fieldOfView != SceneObject().fieldOfView)
            field(true, false, UsdType::Float, false, "userProperties:omablend:fov", usdFloat(object.fieldOfView));
    } else {
        field(false, false, UsdType::Float, false, "horizontalAperture", usdFloat(width));
        field(false, false, UsdType::Token, false, "projection", usdToken(QStringLiteral("perspective")));
        field(false, false, UsdType::Float, false, "verticalAperture", usdFloat(height));
    }
    field(true, false, UsdType::Bool, false, "userProperties:omablend:renders", usdBool(object.activeCamera));
    m_sink.close();
}

// The object's mesh: its own, or the shared one with what is this object's.
void Writer::surface(int row) {
    const Node &node = m_nodes[row];
    const Shape &mesh = m_shapes[node.shape];
    const bool leads = !node.children.isEmpty();
    // How much of its shapes shows is told by a skeleton, so one that only has
    // shapes gets one that never moves, and both are in a SkelRoot.
    if (node.shaped) {
        m_sink.open(UsdOpening::Def, "SkelRoot", node.name, {});
        const Skin &skin = *m_skins.constFind(row);
        const Points extent = extentOf(shapedBy(mesh.mesh, skin.rest).vertices);
        sampled(false, false, UsdType::Float3, true, "extent", extent, skin.extents.size(), [&](qsizetype i) { return skin.extents[i]; });
        if (leads) {
            varying(false, false, UsdType::Float3, "xformOp:scale", row, [](const Pose &pose) { return pose.scale; });
            tokens(false, true, "xformOpOrder", {QStringLiteral("xformOp:scale")});
        }
        QSet<QString> taken;
        for (const ShapeKey &one : std::as_const(mesh.mesh.shapes))
            m_shapeNames[row] << freeOf(plainName(one.name, QStringLiteral("Shape")), &taken);
        skeleton(pathOf(row) + '/' + node.name, {}, {row});
    }
    const bool bound = node.skinned || node.shaped;
    QVector<UsdMeta> metadata{metaSchemas({QStringLiteral("MaterialBindingAPI")})};
    if (bound)
        metadata[0].tokens << QStringLiteral("SkelBindingAPI");
    if (mesh.users > 1)
        metadata << metaReference("/Meshes/" + mesh.name);
    m_sink.open(UsdOpening::Def, "Mesh", node.name, metadata);
    m_sink.relationship("material:binding", {"/Scene/Materials/" + m_materials[node.materials.first()].name}, false);
    visibility(row);
    if (leads && !node.shaped) {
        varying(false, false, UsdType::Float3, "xformOp:scale", row, [](const Pose &pose) { return pose.scale; });
        tokens(false, true, "xformOpOrder", {QStringLiteral("xformOp:scale")});
    }
    if (mesh.users == 1)
        shape(mesh, row);
    if (bound)
        skinOf(row);
    // The pieces of a shared one are there already, and what each is of is the
    // object's own.
    for (qsizetype i = 0; mesh.users > 1 && i < mesh.parts.size(); ++i) {
        m_sink.open(UsdOpening::Over, QByteArrayView(), "Part_" + QByteArray::number(mesh.parts[i]), {metaSchemas({QStringLiteral("MaterialBindingAPI")})});
        m_sink.relationship("material:binding", {"/Scene/Materials/" + m_materials[node.materials[i]].name}, false);
        m_sink.close();
    }
    m_sink.close();
    if (node.shaped)
        m_sink.close();
}

// Follows the mesh of this row through every frame, and as many more that bend
// as there is room for: the scene is worked out once for all of them.
void Writer::bend(int row) {
    const int first = m_stage.timing.first, frames = m_stage.timing.last - first + 1;
    QVector<int> rows;
    for (int next = 0; next < m_objects.size(); ++next) {
        if (!m_nodes[next].bends || m_bent.contains(next))
            continue;
        const qint64 size = m_shapes[m_nodes[next].shape].mesh.vertices.size() * qint64(sizeof(QVector3D)) * frames;
        const bool fits = m_held + size <= m_stage.held;
        if (!fits && next != row)
            continue;
        m_bent[next].held = fits ? size : 0;
        m_held += m_bent[next].held;
        rows << next;
    }
    for (int i = 0; i < frames; ++i) {
        const QVector<SceneObject> shown = shownScene(m_objects, first + i);
        for (const int next : std::as_const(rows)) {
            Node &node = m_nodes[next];
            if (!node.bends)
                continue;
            const Shape &shape = m_shapes[node.shape];
            const PolyMesh mesh = evaluatedMesh(shown[next]);
            Bending &bent = m_bent[next];
            // Values, materials and coordinates are all said for the faces at
            // rest, so there is no telling them of others.
            if (mesh.vertices.size() != shape.mesh.vertices.size() || mesh.faces != shape.mesh.faces) {
                node.bends = false, node.remade = true;
                m_held -= bent.held;
                m_bent.remove(next);
                continue;
            }
            if (bent.on.faces || bent.on.points)
                bent.on.narrow(mesh, cornerNormals(mesh, shape.shading));
            bent.extents << extentOf(mesh.vertices);
            // While it stands still one does for every frame.
            if (bent.held > 0)
                bent.points << (i > 0 && bent.points.last() == mesh.vertices ? bent.points.last() : mesh.vertices);
        }
    }
}

Points Writer::pointsAt(int row, qsizetype i) const {
    const Bending &bent = *m_bent.constFind(row);
    return bent.held > 0 ? bent.points[i] : evaluatedMesh(shownScene(m_objects, m_stage.timing.first + int(i))[row]).vertices;
}

// A mesh, with what its pieces are of and how it bends when it is the one
// object's in this row.
void Writer::shape(const Shape &shape, int row) {
    const PolyMesh &mesh = shape.mesh;
    if (row >= 0 && m_nodes[row].bends && !m_bent.contains(row))
        bend(row);
    const auto bent = m_bent.constFind(row);
    const bool bends = bent != m_bent.constEnd();
    const Points extent = extentOf(mesh.vertices);
    // Both sides are drawn, as here, so an open mesh doesn't vanish from
    // behind. These are the faces themselves, not a cage to be smoothed.
    field(false, true, UsdType::Bool, false, "doubleSided", usdBool(true));
    field(false, true, UsdType::Token, false, "subdivisionScheme", usdToken(QStringLiteral("none")));
    sampled(false, false, UsdType::Float3, true, "extent", extent, bends ? bent->extents.size() : 0, [&](qsizetype i) { return bent->extents[i]; });
    QVector<int> counts(mesh.faces.size());
    QVector<int> corners;
    corners.reserve(mesh.faces.cornerCount());
    for (qsizetype i = 0; i < mesh.faces.size(); ++i) {
        counts[i] = int(mesh.faces[i].size());
        for (const int corner : mesh.faces[i])
            corners << corner;
    }
    field(false, false, UsdType::Int, true, "faceVertexCounts", usdInts(counts));
    field(false, false, UsdType::Int, true, "faceVertexIndices", usdInts(corners));
    sampled(false, false, UsdType::Point3f, true, "points", mesh.vertices, bends ? bent->extents.size() : 0, Recall([&](qsizetype i) { return pointsAt(row, i); }));
    // Several shadings can give the same normals until the mesh bends.
    field(true, false, UsdType::String, false, "userProperties:omablend:shading", usdString(shadingName(shape.shading)));
    // Normals say it too, but not of edges between faces that lie flat together
    // until the mesh bends.
    if (const QVector<float> *marks = sharpMarks(mesh)) {
        const QVector<MeshEdge> edges = meshEdges(mesh);
        QVector<int> ends;
        for (qsizetype i = 0; i < std::min(edges.size(), marks->size()); ++i)
            if (marks->at(i) != 0)
                ends << edges[i].a << edges[i].b;
        field(true, false, UsdType::Int, true, "userProperties:omablend:sharpEdges", usdInts(ends));
    }
    normals(shape, row);
    if (bends) {
        m_held -= bent->held;
        m_bent.erase(bent);
    }
    const bool laid = shape.isLaid();
    if (laid)
        coordinates(shape);

    // Its own texture coordinates come first, so nothing else is called st.
    QSet<QString> taken{QStringLiteral("st"), QStringLiteral("normals"), QStringLiteral("displayColor"), QStringLiteral("displayOpacity")};
    for (const Attribute &one : mesh.attributes) {
        if (laid && &one == ownTextureCoordinates(mesh))
            continue; // Laid already, as its texture has them.
        if (!shape.parts.isEmpty() && one.name == materialAttribute)
            continue; // Said by the subsets.
        if (row >= 0 && m_nodes[row].skinned && one.name.startsWith(weightPrefix))
            continue; // Said by its joints.
        if (one.values.size() != countOn(mesh, one.on) * one.width())
            m_unfit << one.name;
        else if (one.on != AttributeOn::Edge)
            attribute(mesh, one, &taken);
        else if (std::any_of(one.values.cbegin(), one.values.cend(), [](float value) { return value != 0; })) {
            if (one.name == u"crease" && one.type == AttributeType::Number)
                creases(mesh, one);
            else if (&one.values != sharpMarks(mesh) && !m_edgeAttributes.contains(one.name))
                m_edgeAttributes << one.name;
        }
    }
    subsets(shape, row >= 0 ? &m_nodes[row] : nullptr);
}

// The faces of each material, where there are several: every face in one.
void Writer::subsets(const Shape &shape, const Node *node) {
    if (shape.parts.isEmpty())
        return;
    field(false, true, UsdType::Token, false, "subsetFamily:materialBind:familyType", usdToken(QStringLiteral("partition")));
    for (qsizetype i = 0; i < shape.parts.size(); ++i) {
        const int part = shape.parts[i];
        QVector<int> faces;
        for (qsizetype f = 0; f < shape.ofFaces.size(); ++f)
            if (shape.ofFaces[f] == part)
                faces << int(f);
        m_sink.open(UsdOpening::Def, "GeomSubset", "Part_" + QByteArray::number(part),
                    node ? QVector<UsdMeta>{metaSchemas({QStringLiteral("MaterialBindingAPI")})} : QVector<UsdMeta>{});
        if (node)
            m_sink.relationship("material:binding", {"/Scene/Materials/" + m_materials[node->materials[i]].name}, false);
        field(false, true, UsdType::Token, false, "elementType", usdToken(QStringLiteral("face")));
        field(false, true, UsdType::Token, false, "familyName", usdToken(QStringLiteral("materialBind")));
        field(false, false, UsdType::Int, true, "indices", usdInts(faces));
        m_sink.close();
    }
}

// Whether the strands of this hair go another way from frame to frame, beside
// going along with the object: where its skin bends, and where it hangs from
// something that turns.
bool Writer::sways(int row, int which) const {
    const Node &node = m_nodes[row];
    if (node.remade)
        return false;
    if (m_objects[row].hairs[which].sways())
        return true;
    if (!isAnimated(m_objects))
        return false;
    const QVector<Pose> &shown = m_shown[row];
    return node.bends || node.skinned || node.shaped
        || (m_objects[row].hairs[which].droop > 0
            && std::any_of(shown.cbegin(), shown.cend(), [&](const Pose &pose) { return pose.rotation != m_objects[row].rotation; }));
}

// Strands that sway are in the file once for every frame, which a long
// animation of a thick coat would fill a disk with.
void Writer::shareHair() {
    double points = 0;
    for (int row = 0; row < m_objects.size(); ++row)
        for (int i = 0; m_nodes[row].shape >= 0 && i < m_objects[row].hairs.size(); ++i)
            if (const auto strands = hairStrands(m_objects[row], i))
                points += double(strands->count) * strands->each * (sways(row, i) ? m_stage.timing.last - m_stage.timing.first + 1 : 1);
    if (points > double(m_stage.hairPoints))
        m_hairShare = float(double(m_stage.hairPoints) / points);
}

// What its strands are made of. Their colours are theirs, each point's own, and
// what can't read those has the mean of root and tip.
void Writer::hairMaterials() {
    for (int row = 0; row < m_objects.size(); ++row)
        for (int i = 0; m_nodes[row].shape >= 0 && i < m_objects[row].hairs.size(); ++i) {
            const Hair &hair = m_objects[row].hairs[i];
            const QByteArray name = hairMaterialName(row, i);
            m_sink.open(UsdOpening::Def, "Material", name, {metaString("displayName", hair.name)});
            m_sink.connection(UsdType::Token, "outputs:surface", "/Scene/Materials/" + name + "/Surface.outputs:surface");
            m_sink.open(UsdOpening::Def, "Shader", "Surface", {});
            field(false, true, UsdType::Token, false, "info:id", usdToken(QStringLiteral("UsdPreviewSurface")));
            m_sink.connection(UsdType::Color3f, "inputs:diffuseColor", "/Scene/Materials/" + name + "/Color.outputs:result");
            field(false, false, UsdType::Float, false, "inputs:roughness", usdFloat(hair.roughness));
            field(false, false, UsdType::Token, false, "outputs:surface", {});
            m_sink.close();
            m_sink.open(UsdOpening::Def, "Shader", "Color", {});
            field(false, true, UsdType::Token, false, "info:id", usdToken(QStringLiteral("UsdPrimvarReader_float3")));
            field(false, false, UsdType::String, false, "inputs:varname", usdString(QStringLiteral("displayColor")));
            field(false, false, UsdType::Float3, false, "inputs:fallback", usdVec3((linear(hair.color) + linear(hair.tip())) / 2));
            field(false, false, UsdType::Float3, false, "outputs:result", {});
            m_sink.close();
            m_sink.close();
        }
}

// What grows on the object in this row, each hair as curves beside its mesh:
// straight from point to point, as they are drawn here.
void Writer::hair(int row) {
    const SceneObject &object = m_objects[row];
    const Node &node = m_nodes[row];
    const bool leads = !node.children.isEmpty();
    QSet<QString> taken = m_taken; // No child of the object is called so.
    for (int which = 0; which < object.hairs.size(); ++which) {
        const Hair &hair = object.hairs[which];
        const auto rest = hairStrands(object, which);
        if (!rest || rest->each < 2)
            continue;
        if (node.remade && !m_stiff.contains(object.name))
            m_stiff << object.name;
        // The first of them are as evenly spread as all.
        const int each = rest->each, count = std::clamp(int(float(rest->count) * m_hairShare), 1, rest->count);
        const float wider = std::min(3.0f, float(rest->count) / float(count));
        if (count < rest->count && !m_thinned.contains(object.name))
            m_thinned << object.name;
        const qsizetype size = qsizetype(count) * each;

        m_sink.open(UsdOpening::Def, "BasisCurves", freeOf(plainName(hair.name, QStringLiteral("Hair")), &taken),
                    {metaSchemas({QStringLiteral("MaterialBindingAPI")}), metaString("displayName", hair.name)});
        m_sink.relationship("material:binding", {"/Scene/Materials/" + hairMaterialName(row, which)}, false);
        visibility(row);
        // Its lengths are the scene's own at rest, so that much of the object's
        // scale is taken back.
        const QVector3D scale = object.hairScale.isNull() ? object.scale : object.hairScale;
        const auto over = [&](const QVector3D &now) {
            const auto share = [](float a, float b) { return b == 0 ? 1.0f : a / b; };
            return QVector3D(share(now.x(), scale.x()), share(now.y(), scale.y()), share(now.z(), scale.z()));
        };
        if (leads)
            varying(false, false, UsdType::Float3, "xformOp:scale", row, [&](const Pose &pose) { return over(pose.scale); });
        else
            field(false, false, UsdType::Float3, false, "xformOp:scale", usdVec3(over({1, 1, 1})));
        tokens(false, true, "xformOpOrder", {QStringLiteral("xformOp:scale")});
        field(false, true, UsdType::Token, false, "type", usdToken(QStringLiteral("linear")));
        field(false, true, UsdType::Token, false, "wrap", usdToken(QStringLiteral("nonperiodic")));
        field(false, false, UsdType::Int, true, "curveVertexCounts", usdInts(QVector<int>(count, each)));

        const auto extentAt = [&](const Points &points) {
            Points box = extentOf(points);
            const float round = rest->thickness * wider / 2;
            box[0] -= QVector3D(round, round, round), box[1] += QVector3D(round, round, round);
            return box;
        };
        // One that follows bones doesn't move by its prim, so that is in its
        // points; for any other the two places are the same.
        const QMatrix4x4 stood = hairPlace(object).inverted();
        const auto pointsOf = [&](const HairStrands &strands, const QMatrix4x4 *to) {
            Points points(size);
            QVector3D *out = points.data();
            inRuns(size, 20000, [&](qsizetype begin, qsizetype end, int) {
                for (qsizetype k = begin; k < end; ++k) {
                    const float *from = strands.points.data() + size_t(k) * 4;
                    const QVector3D point(from[0], from[1], from[2]);
                    out[k] = to ? to->map(point) : point;
                }
            });
            return points;
        };
        const Points still = pointsOf(*rest, nullptr);
        const qsizetype frames = sways(row, which) ? m_stage.timing.last - m_stage.timing.first + 1 : 0;
        QVector<Points> extents(frames);
        sampled(false, false, UsdType::Point3f, true, "points", still, frames, Recall([&](qsizetype i) {
                    const SceneObject shown = shownScene(m_objects, m_stage.timing.first + int(i))[row];
                    const auto strands = hairStrands(shown, which);
                    const QMatrix4x4 to = stood * hairPlace(shown);
                    const Points points = strands && strands->count == rest->count && strands->each == each ? pointsOf(*strands, node.skinned ? &to : nullptr) : still;
                    extents[i] = extentAt(points);
                    return points;
                }));
        sampled(false, false, UsdType::Float3, true, "extent", extentAt(still), frames, [&](qsizetype i) { return extents[i]; });

        QVector<float> widths(size);
        for (qsizetype k = 0; k < size; ++k)
            widths[k] = 2 * wider * rest->points[size_t(k) * 4 + 3];
        field(false, false, UsdType::Float, true, "widths", usdFloats(widths), {metaToken("interpolation", QStringLiteral("vertex"))});
        // One for a strand does where it is the same all along.
        const HairColors colors = hair.colors();
        const bool along = colors.root != colors.tip || colors.otherRoot != colors.otherTip;
        const QVector3D ends[2][2] = {{linear(colors.root), linear(colors.tip)}, {linear(colors.otherRoot), linear(colors.otherTip)}};
        Points shades;
        shades.reserve(along ? size : count);
        for (int i = 0; i < count; ++i) {
            const float shade = rest->shade(i), light = colors.low + colors.range * shade;
            const QVector3D *way = ends[HairColors::isOther(shade, colors.otherShare) ? 1 : 0];
            for (int k = 0; k < (along ? each : 1); ++k) {
                const QVector3D color = (way[0] + (way[1] - way[0]) * (float(k) / float(each - 1))) * light;
                shades << QVector3D(std::min(color.x(), 1.0f), std::min(color.y(), 1.0f), std::min(color.z(), 1.0f));
            }
        }
        field(false, false, UsdType::Color3f, true, "primvars:displayColor", usdVec3s(shades),
              {metaToken("interpolation", along ? QStringLiteral("vertex") : QStringLiteral("uniform"))});
        m_sink.close();
    }
}

// The normals the window draws with. What they are said for can't change with
// time, so it is what does for every frame of a mesh that bends.
void Writer::normals(const Shape &shape, int row) {
    const QVector<QVector<QVector3D>> corners = cornerNormals(shape.mesh, shape.shading);
    const auto bent = m_bent.constFind(row);
    NormalsOn on = bent != m_bent.constEnd() ? bent->on : NormalsOn();
    // A skin turns the normals of points and of corners, and no others.
    if (row >= 0 && (m_nodes[row].skinned || m_nodes[row].shaped))
        on.faces = false;
    on.narrow(shape.mesh, corners);
    const Points rest = on.of(shape.mesh, corners);
    const QVector<UsdMeta> meta{metaToken("interpolation", QString::fromLatin1(on.interpolation()))};
    if (bent == m_bent.constEnd()) {
        field(false, false, UsdType::Normal3f, true, "normals", usdVec3s(rest), meta);
        return;
    }
    PolyMesh mesh = shape.mesh;
    sampled(false, false, UsdType::Normal3f, true, "normals", rest, bent->extents.size(), Recall([&](qsizetype i) {
                mesh.vertices = pointsAt(row, i);
                return on.of(mesh, cornerNormals(mesh, shape.shading));
            }),
            meta);
}

// Where the texture's images lie, a corner at a time, V up them as in USD. Each
// face has them as its own material's texture lies, so that one set does for
// all of them: many programs read no other than st.
void Writer::coordinates(const Shape &shape) {
    QVector<QVector<QVector2D>> corners;
    if (shape.parts.isEmpty()) {
        corners = textureCoordinates(shape.mesh, *shape.mappings.first());
    } else {
        // One without an image has the mesh's own, if there are any.
        const Attribute *own = ownTextureCoordinates(shape.mesh);
        qsizetype at = 0;
        for (const Face face : shape.mesh.faces) {
            QVector<QVector2D> plain(face.size());
            for (QVector2D &corner : plain) {
                if (own)
                    corner = {own->values[at], own->values[at + 1]};
                at += 2;
            }
            corners << plain;
        }
        for (qsizetype i = 0; i < shape.parts.size(); ++i) {
            if (!shape.mappings[i])
                continue;
            const QVector<QVector<QVector2D>> laid = textureCoordinates(shape.mesh, *shape.mappings[i]);
            for (qsizetype f = 0; f < corners.size(); ++f)
                if (shape.ofFaces[f] == shape.parts[i])
                    corners[f] = laid[f];
        }
    }
    QVector<QVector2D> laid;
    laid.reserve(shape.mesh.faces.cornerCount());
    for (const QVector<QVector2D> &face : corners)
        laid += face;
    UsdSent st;
    st.kind = UsdSent::Kind::Vec2s;
    st.vec2s = laid;
    field(false, false, UsdType::TexCoord2f, true, "primvars:st", st, {metaToken("interpolation", QStringLiteral("faceVarying"))});
}

void Writer::attribute(const PolyMesh &mesh, const Attribute &attribute, QSet<QString> *taken) {
    const bool coordinates = &attribute == ownTextureCoordinates(mesh);
    const QByteArray name = coordinates ? QByteArray("st") : freeOf(plainName(attribute.name, QStringLiteral("attribute")), taken);
    UsdType type = UsdType::Float;
    switch (attribute.type) {
    case AttributeType::Number: type = UsdType::Float; break;
    case AttributeType::Whole: type = UsdType::Int; break;
    case AttributeType::Flag: type = UsdType::Bool; break;
    case AttributeType::Vector2: type = coordinates ? UsdType::TexCoord2f : UsdType::Float2; break;
    case AttributeType::Vector3: type = UsdType::Float3; break;
    case AttributeType::Color: type = UsdType::Color4f; break;
    }
    QVector<UsdMeta> meta;
    if (attribute.name.toUtf8() != name)
        meta << metaString("displayName", attribute.name);
    meta << metaToken("interpolation", QString::fromLatin1(attribute.on == AttributeOn::Point ? "vertex" : attribute.on == AttributeOn::Face ? "uniform" : "faceVarying"));
    const int width = attribute.width();
    const qsizetype count = attribute.values.size() / width;
    const float *values = attribute.values.constData();
    UsdSent made;
    if (attribute.type == AttributeType::Flag) {
        made.kind = UsdSent::Kind::Bools;
        for (qsizetype i = 0; i < count; ++i)
            made.flags << char(values[i * width] != 0);
    } else if (attribute.type == AttributeType::Whole) {
        made.kind = UsdSent::Kind::Ints;
        constexpr double low = std::numeric_limits<int>::min(), high = std::numeric_limits<int>::max();
        for (qsizetype i = 0; i < count; ++i)
            made.ints << int(std::clamp(std::round(double(values[i * width])), low, high));
    } else if (width == 1) {
        made.kind = UsdSent::Kind::Floats;
        for (qsizetype i = 0; i < count; ++i)
            made.floats << values[i];
    } else if (width == 2) {
        made.kind = UsdSent::Kind::Vec2s;
        for (qsizetype i = 0; i < count; ++i)
            made.vec2s << QVector2D(values[i * 2], values[i * 2 + 1]);
    } else if (width == 3) {
        made.kind = UsdSent::Kind::Vec3s;
        for (qsizetype i = 0; i < count; ++i)
            made.vec3s << QVector3D(values[i * 3], values[i * 3 + 1], values[i * 3 + 2]);
    } else {
        made.kind = UsdSent::Kind::Vec4s;
        for (qsizetype i = 0; i < count; ++i)
            made.vec4s << QVector4D(values[i * width], values[i * width + 1], values[i * width + 2], values[i * width + 3]);
    }
    field(false, false, type, true, "primvars:" + name, made, meta);
}

// USD's sharpness goes to 10, for an edge that stays as it is however often
// the mesh is smoothed. It grows with the square of a crease of 0 to 1, as
// Blender has it, so that what is half a crease here is half a one there.
void Writer::creases(const PolyMesh &mesh, const Attribute &attribute) {
    const QVector<MeshEdge> edges = meshEdges(mesh);
    QVector<qsizetype> said;
    for (qsizetype i = 0; i < edges.size(); ++i)
        if (attribute.values[i] > 0)
            said << i;
    QVector<int> indices;
    QVector<int> lengths(said.size(), 2);
    QVector<float> sharp;
    for (qsizetype i = 0; i < said.size(); ++i) {
        indices << edges[said[i]].a << edges[said[i]].b;
        const float crease = std::min(attribute.values[said[i]], 1.0f);
        sharp << 10 * crease * crease;
    }
    field(false, false, UsdType::Int, true, "creaseIndices", usdInts(indices));
    field(false, false, UsdType::Int, true, "creaseLengths", usdInts(lengths));
    field(false, false, UsdType::Float, true, "creaseSharpnesses", usdFloats(sharp));
}

QStringList Writer::leftOut() const {
    QStringList sheens, subsurfaces, lamps, glass, giving, varied;
    for (int row = 0; row < m_objects.size(); ++row) {
        const SceneObject &object = m_objects[row];
        if (isWritten(object) && object.isLight() && object.kind != u"sun" && object.kind != u"area")
            lamps << object.name;
        if (object.wanted && !object.tool && !object.particles.isEmpty())
            giving << object.name;
        const auto wears = [&](float MaterialLayers::*layer) {
            const QVector<WornMaterial> &worn = m_nodes[row].worn.list;
            return std::any_of(worn.cbegin(), worn.cend(), [&](const WornMaterial &one) { return one.material.layers.*layer > 0; });
        };
        if (std::any_of(m_nodes[row].worn.list.cbegin(), m_nodes[row].worn.list.cend(), [](const WornMaterial &one) { return one.material.transmission > 0; }))
            glass << object.name;
        if (std::any_of(m_nodes[row].worn.list.cbegin(), m_nodes[row].worn.list.cend(), [](const WornMaterial &one) { return one.material.vary.isSet(); }))
            varied << object.name;
        if (wears(&MaterialLayers::sheen))
            sheens << object.name;
        if (wears(&MaterialLayers::subsurface))
            subsurfaces << object.name;
    }
    QStringList said;
    const auto say = [&](const QStringList &names, const QString &sentence) {
        if (!names.isEmpty())
            said << sentence.arg(namedShort(names));
    };
    said << saidOfSkins();
    say(m_thinned, QStringLiteral("Hair and grass take at most %1 million points in a file, all frames counted, so these have only %2% of their strands, each wider: %3.")
                       .arg(QString::number(double(m_stage.hairPoints) / 1e6), QString::number(double(m_hairShare) * 100, 'g', 2)));
    say(m_stiff, QStringLiteral("What grows on these stays as it is at rest, as their meshes do: %1."));
    say(giving, QStringLiteral("The particles these give off are left out: %1."));
    QStringList remade;
    // How these are cut goes along as they bend, or is told here.
    QVector<SceneObject> others = m_objects;
    for (int row = 0; row < m_objects.size(); ++row) {
        if (m_nodes[row].remade)
            remade << m_objects[row].name;
        if (m_nodes[row].remade || m_nodes[row].bends || m_nodes[row].skinned || m_nodes[row].shaped)
            others[row].wanted = false;
    }
    say(remade, QStringLiteral("Meshes that bend and don't have the same faces at every frame keep those they have at rest, and only bones and shapes bend them: %1."));
    say(lamps, QStringLiteral("Lamps fade faster in USD than here, by the square of the distance; they are as bright as here 3.2 units away, "
                              "brighter nearer and down to half as bright farther off: %1."));
    if (const qsizetype cuts = cameraCuts(m_objects).size(); cuts > 0)
        said << QStringLiteral("USD has no cuts between cameras: %1 left out. The cameras are all there.")
                    .arg(cuts == 1 ? QStringLiteral("1 cut is") : QStringLiteral("%1 cuts are").arg(cuts));
    say(cutWhileMoving(others), QStringLiteral("What cuts and recipes make of these changes over time, and is as it is at rest: %1."));
    say(emptyAtRest(others), QStringLiteral("Nothing is to be seen of these at rest, so there is nothing of them in the file; give their numbers a rest where they are whole: %1."));
    QStringList unread;
    for (auto image = m_images.cbegin(); image != m_images.cend(); ++image)
        if (image->isEmpty())
            unread << QFileInfo(image.key()).fileName();
    unread.sort();
    say(unread, QStringLiteral("Images that can't be read are left out: %1."));
    say(glass, QStringLiteral("USD's surface has no glass, only see-through, so what is behind these isn't bent or blurred: %1."));
    say(varied, QStringLiteral("What varies by formulas on these is left out, and they have the plain material (omablend bake puts it in pictures): %1."));
    say(sheens, QStringLiteral("USD's surface has no sheen; kept as custom properties, which other programs don't draw: %1."));
    say(subsurfaces, QStringLiteral("USD's surface has no subsurface; kept as custom properties, which other programs don't draw: %1."));
    say(m_edgeAttributes, QStringLiteral("USD has no place for values on edges but creases; attributes left out: %1."));
    say(m_unfit, QStringLiteral("Attributes that don't fit their mesh are left out: %1."));
    return said;
}
} // namespace

bool sendUsd(UsdSink &sink, const QVector<SceneObject> &objects, const UsdStage &stage, const UsdImagePlacer &place, QStringList *leftOut) {
    Writer writer(sink, objects, stage, place);
    const bool taken = writer.write();
    if (leftOut)
        *leftOut = leftOutForRoom(objects) + writer.leftOut();
    return taken;
}

bool sendUsda(const SceneSink &sink, const QVector<SceneObject> &objects, const UsdStage &stage, const UsdImagePlacer &place, QStringList *leftOut) {
    UsdaText text(sink);
    return sendUsd(text, objects, stage, place, leftOut);
}

namespace {
// The name an image goes by in the file: letters that stand for nothing else
// in a USD path or a zip, and the ending its bytes call for.
QString imageName(const QString &path, const QString &mime) {
    static const QRegularExpression odd(QStringLiteral("[^A-Za-z0-9_-]+"));
    // "builtin:wood/normal" is builtin-wood-normal.png.
    const QString base = sceneimage::isBuiltin(path) ? QString(path).replace(u':', u'-').replace(u'/', u'-') : QFileInfo(path).completeBaseName();
    const QString plain = QString(base).replace(odd, QStringLiteral("_")).left(100);
    QString ending = mime == u"image/jpeg" ? QStringLiteral(".jpg") : QStringLiteral(".png");
    if (ending == u".jpg" && path.endsWith(QLatin1String(".jpeg")))
        ending = QStringLiteral(".jpeg");
    return (plain.isEmpty() ? QStringLiteral("image") : plain) + ending;
}

bool sendBeside(QSaveFile *file, const QVector<SceneObject> &objects, const UsdStage &stage, QString *why, QStringList *leftOut) {
    const QDir beside(QFileInfo(file->fileName()).absolutePath());
    const QString folder = beside.filePath(QStringLiteral("textures"));
    QSet<QString> taken;
    const UsdImagePlacer place = [&](const QString &image) -> QString {
        QString mime;
        const QByteArray bytes = embeddedImage(image, &mime);
        if (bytes.isEmpty())
            return {};
        QString detail;
        if (!beside.mkpath(folder))
            detail = QStringLiteral("can't make the folder %1").arg(folder);
        const QString name = detail.isEmpty() ? placeBytes(imageName(image, mime), bytes, folder, &taken, &detail) : QString();
        if (!name.isEmpty())
            return QStringLiteral("./textures/") + name;
        // The image is fine, so the file isn't written without it.
        *why = detail;
        return {};
    };
    if (file->fileName().endsWith(QLatin1String(".usdc"), Qt::CaseInsensitive)) {
        UsdcFile crate(file);
        return sendUsd(crate, objects, stage, place, leftOut) && why->isEmpty();
    }
    const SceneSink sink = [&](QByteArrayView piece) { return why->isEmpty() && file->write(piece.data(), piece.size()) == piece.size(); };
    return sendUsda(sink, objects, stage, place, leftOut) && why->isEmpty();
}

bool sendPacked(QSaveFile *file, const QVector<SceneObject> &objects, const UsdStage &stage, QString *why, QStringList *leftOut) {
    UsdzFile pack(file);
    // The scene goes first, so the images are named for it and follow it, one
    // in memory at a time.
    struct Image {
        QString path;
        QByteArray name;
    };
    QVector<Image> images;
    QSet<QString> taken;
    const UsdImagePlacer place = [&](const QString &image) -> QString {
        QString mime;
        if (embeddedImage(image, &mime).isEmpty())
            return {};
        const QString name = imageName(image, mime);
        const QFileInfo parts(name);
        QString free = name;
        for (int n = 2; taken.contains(free.toLower()); ++n)
            free = QStringLiteral("%1-%2.%3").arg(parts.completeBaseName()).arg(n).arg(parts.suffix());
        taken << free.toLower();
        images << Image{image, "textures/" + free.toLatin1()};
        return QStringLiteral("./textures/") + free;
    };
    const auto failed = [&] {
        *why = pack.error();
        return false;
    };
    if (!pack.begin("scene.usda") || !sendUsda([&](QByteArrayView piece) { return pack.write(piece); }, objects, stage, place, leftOut) || !pack.end())
        return failed();
    for (const Image &image : std::as_const(images)) {
        QString mime;
        const QByteArray bytes = embeddedImage(image.path, &mime);
        if (bytes.isEmpty()) {
            *why = QStringLiteral("can't read the image %1 any more").arg(image.path);
            return false;
        }
        if (!pack.begin(image.name) || !pack.write(bytes) || !pack.end())
            return failed();
    }
    return pack.finish() || failed();
}
} // namespace

bool writeUsd(const QVector<SceneObject> &objects, const UsdStage &stage, const QString &path, QString *detail, QStringList *leftOut) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    const auto send = path.endsWith(QLatin1String(".usdz"), Qt::CaseInsensitive) ? sendPacked : sendBeside;
    QString why;
    if (!file.open(QIODevice::WriteOnly) || !send(&file, objects, stage, &why, leftOut) || !file.commit()) {
        *detail = why.isEmpty() ? file.errorString() : why;
        return false;
    }
    return true;
}
