#include "usdexport.h"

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
#include "cuts.h"
#include "depthoffield.h"
#include "importparts.h"
#include "leftout.h"
#include "lightlevel.h"
#include "likemeshes.h"
#include "materialparts.h"
#include "meshedit.h"
#include "scenefiletext.h"
#include "shownscene.h"
#include "sceneimage.h"
#include "skin.h"
#include "texcoords.h"
#include "textureexport.h"
#include "usdzfile.h"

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

QByteArray quoted(const QString &text) {
    QByteArray out = "\"";
    for (const char c : text.toUtf8()) {
        if (c == '"' || c == '\\')
            out += '\\', out += c;
        else if (c == '\n')
            out += "\\n";
        else if (uchar(c) < 32 || c == 127)
            out += "\\x" + QByteArray::number(uchar(c), 16).rightJustified(2, '0');
        else
            out += c;
    }
    return out + '"';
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
    Writer(const SceneSink &sink, const QVector<SceneObject> &objects, const UsdStage &stage, const UsdImagePlacer &place)
        : m_objects(objects), m_stage(stage), m_place(place), m_out(sink) {}
    bool write();
    QStringList leftOut() const;

private:
    struct Node {
        bool written = false;
        int parent = -1; // The row it is written under.
        QVector<int> children;
        QByteArray name;
        int shape = -1; // Its mesh's number in m_shapes.
        // Whether bones or its shapes bend its mesh, and it has the same faces
        // at every frame; or that it bends and hasn't.
        bool bends = false, remade = false;
        // The materials some face of it wears (see materialparts.h), and the
        // place in m_materials of each.
        WornMaterials worn;
        QVector<int> materials;
    };
    // What the file calls a material's images, empty for none.
    struct Maps {
        QString color, normal, roughness;
        bool once = false; // Not repeated.
        bool any() const { return !color.isEmpty() || !normal.isEmpty() || !roughness.isEmpty(); }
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

    void arrange();
    void pose();
    void nameShapes();
    QString imageNamed(const QString &path);
    int materialOf(int row, const WornMaterial &look, QHash<QString, QVector<int>> *known, QSet<QString> *taken);
    std::optional<TextureMapping> mappingOf(const SceneObject &object, const PolyMesh &mesh, const Material &material) const;
    void line(int depth, QByteArrayView text);
    void open(int depth, QByteArrayView prim, const QList<QByteArray> &metadata = {});
    // A value, as a field has it.
    void write(float number) { m_out.number(number); }
    void write(const QVector3D &v);
    void write(const QVector4D &v);
    void write(const Points &all);
    void write(bool shown) { m_out.add(shown ? QByteArrayView("\"inherited\"") : QByteArrayView("\"invisible\"")); }
    template <typename Value>
    void value(int depth, QByteArrayView field, const Value &value);
    // What the field is at each frame, where it is ever anything but rest.
    template <typename Value, typename At>
    void samples(int depth, QByteArrayView field, const Value &rest, qsizetype count, const At &at);
    // Both, for one that is worked out from the pose of the object in a row.
    template <typename Of>
    void varying(int depth, QByteArrayView field, int row, const Of &of);
    // For a material: a part's never changes, as keys are on the object's own.
    template <typename Of>
    void varying(int depth, QByteArrayView field, const Material &material, const Of &of);
    template <typename Entry>
    void list(int depth, QByteArrayView name, qsizetype count, const Entry &entry, const QList<QByteArray> &metadata = {});

    void material(int depth, const Material &material);
    template <typename Of>
    void image(int depth, const Material &material, const char *name, const QString &file, const char *space, const char *output, const Of &scale);
    void startObject(int depth, int row);
    void visibility(int depth, int row);
    void surface(int depth, int row);
    void light(int depth, int row);
    void camera(int depth, int row);
    float lampRadius() const;
    void shape(int depth, const Shape &shape, int row = -1);
    void subsets(int depth, const Shape &shape, const Node *node);
    void bend(int row);
    Points pointsAt(int row, qsizetype i) const;
    void normals(int depth, const Shape &shape, int row);
    void coordinates(int depth, const Shape &shape);
    void attribute(int depth, const PolyMesh &mesh, const Attribute &attribute, QSet<QString> *taken);
    void creases(int depth, const PolyMesh &mesh, const Attribute &attribute);

    const QVector<SceneObject> &m_objects;
    const UsdStage &m_stage;
    const UsdImagePlacer &m_place;
    scenefile::TextOut m_out;
    QVector<Node> m_nodes;
    QVector<int> m_roots;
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
    float m_lampRadius = 0;
    QStringList m_edgeAttributes, m_unfit;
};

void Writer::line(int depth, QByteArrayView text) {
    // Objects may be nested deeper than a line is worth starting in.
    m_out.spaces(4 * std::min(depth, 16));
    m_out.add(text);
    m_out.add('\n');
}

void Writer::open(int depth, QByteArrayView prim, const QList<QByteArray> &metadata) {
    if (metadata.isEmpty()) {
        line(depth, prim);
    } else {
        line(depth, prim.toByteArray() + " (");
        for (const QByteArray &entry : metadata)
            line(depth + 1, entry);
        line(depth, ")");
    }
    line(depth, "{");
}

void Writer::write(const QVector3D &v) {
    m_out.add('(');
    m_out.number(v.x());
    m_out.add(", ");
    m_out.number(v.y());
    m_out.add(", ");
    m_out.number(v.z());
    m_out.add(')');
}

void Writer::write(const QVector4D &v) {
    m_out.add('(');
    for (int i = 0; i < 4; ++i) {
        if (i)
            m_out.add(", ");
        m_out.number(v[i]);
    }
    m_out.add(')');
}

void Writer::write(const Points &all) {
    m_out.add('[');
    for (qsizetype i = 0; i < all.size(); ++i) {
        if (i)
            m_out.add(", ");
        write(all[i]);
    }
    m_out.add(']');
}

template <typename Value>
void Writer::value(int depth, QByteArrayView field, const Value &value) {
    m_out.spaces(4 * std::min(depth, 16));
    m_out.add(field);
    m_out.add(" = ");
    write(value);
    m_out.add('\n');
}

template <typename Value, typename At>
void Writer::samples(int depth, QByteArrayView field, const Value &rest, qsizetype count, const At &at) {
    qsizetype same = 0;
    while (same < count && at(same) == rest)
        ++same;
    if (same == count)
        return;
    m_out.spaces(4 * std::min(depth, 16));
    m_out.add(field);
    m_out.add(".timeSamples = {");
    bool first = true;
    for (qsizetype i = 0; i < count; ++i) {
        // Of a stretch where nothing changes its two ends say it all.
        if (i > 0 && i + 1 < count && at(i) == at(i - 1) && at(i) == at(i + 1))
            continue;
        m_out.add(first ? " " : ", ");
        first = false;
        m_out.number(m_stage.timing.first + int(i));
        m_out.add(": ");
        write(at(i));
    }
    m_out.add(" }\n");
}

template <typename Of>
void Writer::varying(int depth, QByteArrayView field, int row, const Of &of) {
    const auto rest = of(restPose(m_objects[row]));
    value(depth, field, rest);
    const QVector<Pose> &shown = m_shown[row];
    samples(depth, field, rest, shown.size(), [&](qsizetype i) { return of(shown[i]); });
}

template <typename Of>
void Writer::varying(int depth, QByteArrayView field, const Material &material, const Of &of) {
    if (material.look.part == 0) {
        varying(depth, field, material.row, of);
        return;
    }
    Pose pose;
    pose.color = material.look.color;
    pose.metallic = material.look.material.metallic;
    pose.roughness = material.look.material.roughness;
    pose.emission = material.look.material.emission;
    value(depth, field, of(pose));
}

template <typename Entry>
void Writer::list(int depth, QByteArrayView name, qsizetype count, const Entry &entry, const QList<QByteArray> &metadata) {
    m_out.spaces(4 * std::min(depth, 16));
    m_out.add(name);
    m_out.add(" = [");
    for (qsizetype i = 0; i < count; ++i) {
        if (i)
            m_out.add(", ");
        entry(i);
    }
    m_out.add(']');
    if (!metadata.isEmpty()) {
        m_out.add(" (\n");
        for (const QByteArray &said : metadata)
            line(depth + 1, said);
        line(depth, ")");
    } else {
        m_out.add('\n');
    }
}

// Which rows are written, under which, and what each and its material is
// called.
void Writer::arrange() {
    m_nodes.resize(m_objects.size());
    m_places.resize(m_objects.size());
    QHash<int, int> rows;
    for (int row = 0; row < m_objects.size(); ++row)
        rows.insert(m_objects[row].id, row);
    const auto parentOf = [&](int row) { return m_objects[row].parent > 0 ? rows.value(m_objects[row].parent, -1) : -1; };

    for (int row = 0; row < m_objects.size(); ++row)
        if (isWritten(m_objects[row]))
            for (int at = row; at >= 0 && !m_nodes[at].written; at = parentOf(at))
                m_nodes[at].written = true;

    QSet<QString> taken{QStringLiteral("Materials")}, materials;
    QHash<QString, QVector<int>> byId;
    for (int row = 0; row < m_objects.size(); ++row) {
        Node &node = m_nodes[row];
        if (!node.written)
            continue;
        const SceneObject &object = m_objects[row];
        node.name = freeOf(plainName(object.name, QStringLiteral("Object")) + u'_' + plainName(object.key, QString::number(row)), &taken);
        node.parent = parentOf(row);
        (node.parent >= 0 ? m_nodes[node.parent].children : m_roots) << row;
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
    // Recipes may bring objects of one material parts that only share a name.
    for (const int place : std::as_const(places))
        if (const WornMaterial &other = m_materials[place].look; look.part == 0 || (other.color == look.color && other.material == look.material))
            return place;
    QString name = QStringLiteral("Material_") + plainName(id, QStringLiteral("0"));
    if (look.part > 0)
        name += u'_' + plainName(look.name, QStringLiteral("Part"));
    Material made{row, freeOf(name, taken), {}, look};
    if (const SceneTexture &texture = look.material.texture; texture.isSet())
        made.maps = {imageNamed(texture.image), imageNamed(texture.normalMap()), imageNamed(texture.roughnessMap()), liesOnce(texture.fit)};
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
            if (m_nodes[row].written && (animated[row] || focusing.contains(row)))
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
        node.bends = bent[row];
        const int number = node.bends ? int(m_shapes.size()) : numberOf.value(key, int(m_shapes.size()));
        if (number == m_shapes.size()) {
            if (!node.bends)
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
    m_out.add("#usda 1.0\n(\n    defaultPrim = \"Scene\"\n    doc = \"Omablend\"\n");
    if (isAnimated(m_objects)) {
        // A time is a frame, by its own number.
        const Timing &timing = m_stage.timing;
        line(1, "endTimeCode = " + QByteArray::number(timing.last));
        line(1, "framesPerSecond = " + QByteArray::number(timing.fps));
        line(1, "metersPerUnit = 1");
        line(1, "startTimeCode = " + QByteArray::number(timing.first));
        line(1, "timeCodesPerSecond = " + QByteArray::number(timing.fps));
    } else {
        line(1, "metersPerUnit = 1");
    }
    line(1, "upAxis = \"Y\"");
    m_out.add(")\n");
    if (std::any_of(m_shapes.cbegin(), m_shapes.cend(), [](const Shape &shape) { return shape.users > 1; })) {
        m_out.add('\n');
        open(0, "class Scope \"Meshes\"");
        for (const Shape &shared : std::as_const(m_shapes)) {
            if (shared.users < 2)
                continue;
            open(1, "def Mesh \"" + shared.name + '"');
            shape(2, shared);
            line(1, "}");
        }
        line(0, "}");
    }
    m_out.add('\n');
    open(0, "def Xform \"Scene\"");
    if (!m_materials.isEmpty()) {
        open(1, "def Scope \"Materials\"");
        for (const Material &one : std::as_const(m_materials))
            material(2, one);
        line(1, "}");
    }
    // Rows still to write, last first, and between them the ends of those
    // whose children are done; a chain of parents may be too long to call
    // down.
    struct Step {
        int row, depth;
        bool end = false;
    };
    QVector<Step> steps;
    const auto push = [&](const QVector<int> &rows, int depth) {
        for (auto row = rows.crbegin(); row != rows.crend(); ++row)
            steps.append({*row, depth});
    };
    push(m_roots, 1);
    while (!steps.isEmpty()) {
        const Step step = steps.takeLast();
        if (step.end) {
            line(step.depth, "}");
            m_moved[step.row] = {};
            continue;
        }
        startObject(step.depth, step.row);
        steps.append({step.row, step.depth, true});
        push(m_nodes[step.row].children, step.depth + 1);
    }
    line(0, "}");
    return m_out.finish();
}

void Writer::material(int depth, const Material &material) {
    const QByteArray &name = material.name;
    const Maps &maps = material.maps;
    const SurfaceMaterial &surface = material.look.material;
    const auto colorOf = [](const Pose &pose) { return linear(pose.color); };
    const auto numeric = [&](QByteArrayView field, float number) {
        value(depth + 1, field, number);
    };
    open(depth, "def Material \"" + name + '"',
         material.look.part > 0 ? QList<QByteArray>{"displayName = " + quoted(material.look.name)} : QList<QByteArray>());
    line(depth + 1, "token outputs:surface.connect = </Scene/Materials/" + name + "/Surface.outputs:surface>");
    // What a UsdPreviewSurface has no place for, or, as with glass, mixes with
    // something else.
    if (surface.transmission > 0)
        numeric("custom float userProperties:omablend:transmission", surface.transmission);
    const MaterialLayers &layers = surface.layers;
    const auto kept = [&](const QString &field) {
        return (layers.sheen > 0 && field.startsWith("sheen")) || (layers.subsurface > 0 && field.startsWith("subsurface"));
    };
    for (const LayerNumber &number : layerNumbers())
        if (kept(number.name))
            numeric("custom float userProperties:omablend:" + number.name.toLatin1(), layers.*number.value);
    for (const LayerColor &layer : layerColors())
        if (kept(layer.name))
            value(depth + 1, "custom color3f userProperties:omablend:" + layer.name.toLatin1(), linear(layers.*layer.value));
    m_out.add('\n');
    open(depth + 1, "def Shader \"Surface\"");
    ++depth;
    line(depth + 1, "uniform token info:id = \"UsdPreviewSurface\"");
    const auto from = [&](const QByteArray &input, const QByteArray &output) {
        line(depth + 1, input + ".connect = </Scene/Materials/" + name + '/' + output + '>');
    };
    if (maps.color.isEmpty())
        varying(depth + 1, "color3f inputs:diffuseColor", material, colorOf);
    else
        from("color3f inputs:diffuseColor", "Color.outputs:rgb");
    const bool glows = surface.emission > 0 || (material.look.part == 0 && changes(m_objects[material.row], Channel::Emission));
    if (glows && !maps.color.isEmpty())
        from("color3f inputs:emissiveColor", "Glow.outputs:rgb");
    else if (glows)
        varying(depth + 1, "color3f inputs:emissiveColor", material, [](const Pose &pose) { return linear(pose.color) * pose.emission; });
    varying(depth + 1, "float inputs:metallic", material, [](const Pose &pose) { return pose.metallic; });
    if (maps.roughness.isEmpty())
        varying(depth + 1, "float inputs:roughness", material, [](const Pose &pose) { return pose.roughness; });
    else
        from("float inputs:roughness", "Roughness.outputs:r");
    if (!maps.normal.isEmpty())
        from("normal3f inputs:normal", "Normal.outputs:rgb");
    if (surface.ior != SurfaceMaterial::defaultIor)
        numeric("float inputs:ior", surface.ior);
    if (const float opacity = float(material.look.color.alphaF()) * (1 - surface.transmission); opacity < 1)
        numeric("float inputs:opacity", opacity);
    if (layers.clearcoat > 0) {
        numeric("float inputs:clearcoat", layers.clearcoat);
        numeric("float inputs:clearcoatRoughness", layers.clearcoatRoughness);
    }
    line(depth + 1, "token outputs:surface");
    line(depth, "}");
    if (maps.any()) {
        open(depth, "def Shader \"Coordinates\"");
        line(depth + 1, "uniform token info:id = \"UsdPrimvarReader_float2\"");
        line(depth + 1, "string inputs:varname = \"st\"");
        line(depth + 1, "float2 outputs:result");
        line(depth, "}");
    }
    // An image's numbers are multiplied by the material's own.
    if (!maps.color.isEmpty())
        image(depth, material, "Color", maps.color, "sRGB", "float3 outputs:rgb",
              [](const Pose &pose) { return QVector4D(linear(pose.color), 1); });
    // The same image again, as strong as the object glows.
    if (glows && !maps.color.isEmpty())
        image(depth, material, "Glow", maps.color, "sRGB", "float3 outputs:rgb",
              [](const Pose &pose) { return QVector4D(linear(pose.color) * pose.emission, 1); });
    if (!maps.normal.isEmpty())
        image(depth, material, "Normal", maps.normal, "raw", "float3 outputs:rgb", [](const Pose &) { return QVector4D(2, 2, 2, 1); });
    if (!maps.roughness.isEmpty())
        image(depth, material, "Roughness", maps.roughness, "raw", "float outputs:r",
              [](const Pose &pose) { return QVector4D(pose.roughness, pose.roughness, pose.roughness, 1); });
    line(depth - 1, "}");
}

template <typename Of>
void Writer::image(int depth, const Material &material, const char *name, const QString &file, const char *space, const char *output, const Of &scale) {
    open(depth, QByteArray("def Shader \"") + name + '"');
    line(depth + 1, "uniform token info:id = \"UsdUVTexture\"");
    line(depth + 1, "asset inputs:file = @" + file.toUtf8() + '@');
    line(depth + 1, QByteArray("token inputs:sourceColorSpace = \"") + space + '"');
    line(depth + 1, "float2 inputs:st.connect = </Scene/Materials/" + material.name + "/Coordinates.outputs:result>");
    const QByteArray wrap = material.maps.once ? "\"clamp\"" : "\"repeat\"";
    line(depth + 1, "token inputs:wrapS = " + wrap);
    line(depth + 1, "token inputs:wrapT = " + wrap);
    varying(depth + 1, "float4 inputs:scale", material, scale);
    // A normal map's 0 to 1 stands for -1 to 1.
    if (qstrcmp(name, "Normal") == 0)
        line(depth + 1, "float4 inputs:bias = (-1, -1, -1, 0)");
    line(depth + 1, output);
    line(depth, "}");
}

void Writer::startObject(int depth, int row) {
    const SceneObject &object = m_objects[row];
    const Node &node = m_nodes[row];
    m_out.add('\n');
    open(depth, "def Xform \"" + node.name + '"', {"displayName = " + quoted(object.name)});
    line(depth + 1, "custom string userProperties:omablend:id = " + quoted(object.key));
    line(depth + 1, "custom string userProperties:omablend:name = " + quoted(object.name));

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

    const QVector<Pose> &shown = m_shown[row];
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

    value(depth + 1, "double3 xformOp:translate", position);
    samples(depth + 1, "double3 xformOp:translate", position, positions.size(), [&](qsizetype i) { return positions[i]; });
    value(depth + 1, "float3 xformOp:rotateZXY", rotation);
    samples(depth + 1, "float3 xformOp:rotateZXY", rotation, rotations.size(), [&](qsizetype i) { return rotations[i]; });
    // A scale would stretch the children too, which it doesn't do here, so
    // one with children has it on its mesh.
    if (!leads)
        varying(depth + 1, "float3 xformOp:scale", row, [](const Pose &pose) { return pose.scale; });
    line(depth + 1, QByteArray("uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateZXY\"")
                        + (leads ? "]" : ", \"xformOp:scale\"]"));
    if (node.shape >= 0)
        surface(depth + 1, row);
    else if (isWritten(object) && object.isLight())
        light(depth + 1, row);
    else if (isWritten(object) && object.isCamera())
        camera(depth + 1, row);
}

// Only what is drawn is hidden, never the Xform with what is under it.
void Writer::visibility(int depth, int row) {
    const SceneObject &object = m_objects[row];
    const QVector<Pose> &shown = m_shown[row];
    const bool rest = object.visible && !object.withheld;
    const bool changes = !object.withheld && std::any_of(shown.cbegin(), shown.cend(), [rest](const Pose &pose) { return pose.visible != rest; });
    if (!rest || changes)
        value(depth, "token visibility", rest);
    if (changes)
        samples(depth, "token visibility", rest, shown.size(), [&](qsizetype i) { return shown[i].visible; });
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

void Writer::light(int depth, int row) {
    const SceneObject &object = m_objects[row];
    const bool sun = object.kind == u"sun", spot = object.kind == u"spot", panel = object.kind == u"area";
    QByteArray schemas;
    if (spot)
        schemas = "\"ShapingAPI\"";
    if (!object.castsShadow)
        schemas += QByteArray(schemas.isEmpty() ? "" : ", ") + "\"ShadowAPI\"";
    m_out.add('\n');
    open(depth, QByteArray(sun     ? "def DistantLight \""
                                : !panel ? "def SphereLight \""
                                : object.panel.disc ? "def DiskLight \""
                                                    : "def RectLight \"") + m_nodes[row].name + '"',
         schemas.isEmpty() ? QList<QByteArray>() : QList<QByteArray>{"prepend apiSchemas = [" + schemas + ']'});
    varying(depth + 1, "color3f inputs:color", row, [](const Pose &pose) { return linear(pose.color); });
    // See usdexport.h for where these come from.
    const float share = float(sun ? M_PI : panel ? 5 * M_PI : 4 * M_PI * lampReach2 / (1 + lampReach2 / LightLevel::fadeDistance2));
    varying(depth + 1, "float inputs:intensity", row, [&](const Pose &pose) { return pose.strength * share; });
    line(depth + 1, "bool inputs:normalize = 1");
    if (sun) {
        line(depth + 1, "float inputs:angle = 1"); // As wide as the traced render's.
    } else if (panel && object.panel.disc) {
        value(depth + 1, "float inputs:radius", object.panel.width / 2);
    } else if (panel) {
        value(depth + 1, "float inputs:height", object.panel.height);
        value(depth + 1, "float inputs:width", object.panel.width);
    } else {
        if (m_lampRadius == 0)
            m_lampRadius = lampRadius();
        value(depth + 1, "float inputs:radius", m_lampRadius);
    }
    if (spot) {
        // Half of it, and as here a rim as wide as its last quarter.
        value(depth + 1, "float inputs:shaping:cone:angle", object.spotAngle / 2);
        line(depth + 1, "float inputs:shaping:cone:softness = 0.25");
    }
    if (!object.castsShadow)
        line(depth + 1, "bool inputs:shadow:enable = 0");
    visibility(depth + 1, row);
    varying(depth + 1, "custom float userProperties:omablend:strength", row, [](const Pose &pose) { return pose.strength; });
    line(depth, "}");
}

void Writer::camera(int depth, int row) {
    const SceneObject &object = m_objects[row];
    // The film is 36 mm wide, in tenths of a unit as USD counts it, and as high
    // as the picture's shape has it; the lens is then what gives the angle.
    constexpr float width = 0.36f;
    const float height = width / m_stage.aspect;
    const auto length = [height](const Pose &pose) { return height / 2 / std::tan(qDegreesToRadians(pose.fieldOfView) / 2); };
    m_out.add('\n');
    open(depth, "def Camera \"" + m_nodes[row].name + '"');
    line(depth + 1, "float2 clippingRange = (0.01, 10000)");
    varying(depth + 1, "float focalLength", row, length);
    // How wide the lens is open, as a share of its length; 0 is no blur.
    varying(depth + 1, "float fStop", row, [&](const Pose &pose) { return pose.blur > 0 ? length(pose) / 10 / pose.blur : 0; });
    float focus = object.focus;
    if (focus <= 0 && object.blur > 0)
        focus = float(focusOf(shownScene(m_objects, m_stage.timing.first), object));
    value(depth + 1, "float focusDistance", focus);
    samples(depth + 1, "float focusDistance", focus, m_shown[row].size(), [&](qsizetype i) { return m_shown[row][i].focus; });
    value(depth + 1, "float horizontalAperture", width);
    line(depth + 1, "token projection = \"perspective\"");
    value(depth + 1, "float verticalAperture", height);
    line(depth + 1, QByteArray("custom bool userProperties:omablend:renders = ") + (object.activeCamera ? '1' : '0'));
    line(depth, "}");
}

// The object's mesh: its own, or the shared one with what is this object's.
void Writer::surface(int depth, int row) {
    const Node &node = m_nodes[row];
    const Shape &mesh = m_shapes[node.shape];
    QList<QByteArray> metadata{"prepend apiSchemas = [\"MaterialBindingAPI\"]"};
    if (mesh.users > 1)
        metadata << "prepend references = </Meshes/" + mesh.name + '>';
    m_out.add('\n');
    open(depth, "def Mesh \"" + node.name + '"', metadata);
    line(depth + 1, "rel material:binding = </Scene/Materials/" + m_materials[node.materials.first()].name + '>');
    visibility(depth + 1, row);
    if (!node.children.isEmpty()) {
        varying(depth + 1, "float3 xformOp:scale", row, [](const Pose &pose) { return pose.scale; });
        line(depth + 1, "uniform token[] xformOpOrder = [\"xformOp:scale\"]");
    }
    if (mesh.users == 1)
        shape(depth + 1, mesh, row);
    // The pieces of a shared one are there already, and what each is of is the
    // object's own.
    for (qsizetype i = 0; mesh.users > 1 && i < mesh.parts.size(); ++i) {
        open(depth + 1, "over \"Part_" + QByteArray::number(mesh.parts[i]) + '"', {"prepend apiSchemas = [\"MaterialBindingAPI\"]"});
        line(depth + 2, "rel material:binding = </Scene/Materials/" + m_materials[node.materials[i]].name + '>');
        line(depth + 1, "}");
    }
    line(depth, "}");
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
void Writer::shape(int depth, const Shape &shape, int row) {
    const PolyMesh &mesh = shape.mesh;
    if (row >= 0 && m_nodes[row].bends && !m_bent.contains(row))
        bend(row);
    const auto bent = m_bent.constFind(row);
    const bool bends = bent != m_bent.constEnd();
    const Points extent = extentOf(mesh.vertices);
    // Both sides are drawn, as here, so an open mesh doesn't vanish from
    // behind. These are the faces themselves, not a cage to be smoothed.
    line(depth, "uniform bool doubleSided = 1");
    line(depth, "uniform token subdivisionScheme = \"none\"");
    value(depth, "float3[] extent", extent);
    if (bends)
        samples(depth, "float3[] extent", extent, bent->extents.size(), [&](qsizetype i) { return bent->extents[i]; });
    list(depth, "int[] faceVertexCounts", mesh.faces.size(), [&](qsizetype i) { m_out.number(int(mesh.faces[i].size())); });
    m_out.spaces(4 * std::min(depth, 16));
    m_out.add("int[] faceVertexIndices = [");
    bool first = true;
    for (const Face face : mesh.faces) {
        for (const int corner : face) {
            if (!first)
                m_out.add(", ");
            first = false;
            m_out.number(corner);
        }
    }
    m_out.add("]\n");
    value(depth, "point3f[] points", mesh.vertices);
    if (bends)
        samples(depth, "point3f[] points", mesh.vertices, bent->extents.size(), Recall([&](qsizetype i) { return pointsAt(row, i); }));
    normals(depth, shape, row);
    if (bends) {
        m_held -= bent->held;
        m_bent.erase(bent);
    }
    const bool laid = shape.isLaid();
    if (laid)
        coordinates(depth, shape);

    // Its own texture coordinates come first, so nothing else is called st.
    QSet<QString> taken{QStringLiteral("st"), QStringLiteral("normals"), QStringLiteral("displayColor"), QStringLiteral("displayOpacity")};
    for (const Attribute &one : mesh.attributes) {
        if (laid && &one == ownTextureCoordinates(mesh))
            continue; // Laid already, as its texture has them.
        if (!shape.parts.isEmpty() && one.name == materialAttribute)
            continue; // Said by the subsets.
        if (one.values.size() != countOn(mesh, one.on) * one.width())
            m_unfit << one.name;
        else if (one.on != AttributeOn::Edge)
            attribute(depth, mesh, one, &taken);
        else if (std::any_of(one.values.cbegin(), one.values.cend(), [](float value) { return value != 0; })) {
            if (one.name == u"crease" && one.type == AttributeType::Number)
                creases(depth, mesh, one);
            else if (!m_edgeAttributes.contains(one.name))
                m_edgeAttributes << one.name;
        }
    }
    subsets(depth, shape, row >= 0 ? &m_nodes[row] : nullptr);
}

// The faces of each material, where there are several: every face in one.
void Writer::subsets(int depth, const Shape &shape, const Node *node) {
    if (shape.parts.isEmpty())
        return;
    line(depth, "uniform token subsetFamily:materialBind:familyType = \"partition\"");
    for (qsizetype i = 0; i < shape.parts.size(); ++i) {
        const int part = shape.parts[i];
        QVector<int> faces;
        for (qsizetype f = 0; f < shape.ofFaces.size(); ++f)
            if (shape.ofFaces[f] == part)
                faces << int(f);
        open(depth, "def GeomSubset \"Part_" + QByteArray::number(part) + '"',
             node ? QList<QByteArray>{"prepend apiSchemas = [\"MaterialBindingAPI\"]"} : QList<QByteArray>());
        if (node)
            line(depth + 1, "rel material:binding = </Scene/Materials/" + m_materials[node->materials[i]].name + '>');
        line(depth + 1, "uniform token elementType = \"face\"");
        line(depth + 1, "uniform token familyName = \"materialBind\"");
        list(depth + 1, "int[] indices", faces.size(), [&](qsizetype at) { m_out.number(faces[at]); });
        line(depth, "}");
    }
}

// The normals the window draws with. What they are said for can't change with
// time, so it is what does for every frame of a mesh that bends.
void Writer::normals(int depth, const Shape &shape, int row) {
    const QVector<QVector<QVector3D>> corners = cornerNormals(shape.mesh, shape.shading);
    const auto bent = m_bent.constFind(row);
    NormalsOn on = bent != m_bent.constEnd() ? bent->on : NormalsOn();
    on.narrow(shape.mesh, corners);
    const Points rest = on.of(shape.mesh, corners);
    list(depth, "normal3f[] normals", rest.size(), [&](qsizetype i) { write(rest[i]); }, {"interpolation = \"" + on.interpolation() + '"'});
    if (bent == m_bent.constEnd())
        return;
    PolyMesh mesh = shape.mesh;
    samples(depth, "normal3f[] normals", rest, bent->extents.size(), Recall([&](qsizetype i) {
        mesh.vertices = pointsAt(row, i);
        return on.of(mesh, cornerNormals(mesh, shape.shading));
    }));
}

// Where the texture's images lie, a corner at a time, V up them as in USD. Each
// face has them as its own material's texture lies, so that one set does for
// all of them: many programs read no other than st.
void Writer::coordinates(int depth, const Shape &shape) {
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
    qsizetype face = 0, corner = 0;
    list(depth, "texCoord2f[] primvars:st", shape.mesh.faces.cornerCount(), [&](qsizetype) {
        const QVector2D &at = corners[face][corner];
        m_out.add('(');
        m_out.number(at.x());
        m_out.add(", ");
        m_out.number(at.y());
        m_out.add(')');
        if (++corner == corners[face].size())
            ++face, corner = 0;
    }, {"interpolation = \"faceVarying\""});
}

void Writer::attribute(int depth, const PolyMesh &mesh, const Attribute &attribute, QSet<QString> *taken) {
    const bool coordinates = &attribute == ownTextureCoordinates(mesh);
    const QByteArray name = coordinates ? QByteArray("st") : freeOf(plainName(attribute.name, QStringLiteral("attribute")), taken);
    const auto type = [&]() -> QByteArray {
        switch (attribute.type) {
        case AttributeType::Number: return "float";
        case AttributeType::Whole: return "int";
        case AttributeType::Flag: return "bool";
        case AttributeType::Vector2: return coordinates ? "texCoord2f" : "float2";
        case AttributeType::Vector3: return "float3";
        case AttributeType::Color: return "color4f";
        }
        return {};
    };
    QList<QByteArray> metadata;
    if (attribute.name.toUtf8() != name)
        metadata << "displayName = " + quoted(attribute.name);
    metadata << QByteArray("interpolation = \"")
            + (attribute.on == AttributeOn::Point ? "vertex" : attribute.on == AttributeOn::Face ? "uniform" : "faceVarying") + '"';
    const int width = attribute.width();
    const float *values = attribute.values.constData();
    list(depth, type() + "[] primvars:" + name, attribute.values.size() / width, [&](qsizetype i) {
        const float *value = values + i * width;
        if (attribute.type == AttributeType::Flag) {
            m_out.add(*value != 0 ? '1' : '0');
        } else if (attribute.type == AttributeType::Whole) {
            constexpr double low = std::numeric_limits<int>::min(), high = std::numeric_limits<int>::max();
            m_out.number(int(std::clamp(std::round(double(*value)), low, high)));
        } else if (width == 1) {
            m_out.number(*value);
        } else {
            for (int part = 0; part < width; ++part) {
                m_out.add(part ? ", " : "(");
                m_out.number(value[part]);
            }
            m_out.add(')');
        }
    }, metadata);
}

// USD's sharpness goes to 10, for an edge that stays as it is however often
// the mesh is smoothed. It grows with the square of a crease of 0 to 1, as
// Blender has it, so that what is half a crease here is half a one there.
void Writer::creases(int depth, const PolyMesh &mesh, const Attribute &attribute) {
    const QVector<MeshEdge> edges = meshEdges(mesh);
    QVector<qsizetype> said;
    for (qsizetype i = 0; i < edges.size(); ++i)
        if (attribute.values[i] > 0)
            said << i;
    list(depth, "int[] creaseIndices", said.size() * 2, [&](qsizetype i) {
        const MeshEdge &edge = edges[said[i / 2]];
        m_out.number(i % 2 ? edge.b : edge.a);
    });
    list(depth, "int[] creaseLengths", said.size(), [&](qsizetype) { m_out.add('2'); });
    list(depth, "float[] creaseSharpnesses", said.size(), [&](qsizetype i) {
        const float crease = std::min(attribute.values[said[i]], 1.0f);
        m_out.number(10 * crease * crease);
    });
}

QStringList Writer::leftOut() const {
    QStringList sheens, subsurfaces, lamps, glass, bones, hairy, giving;
    for (int row = 0; row < m_objects.size(); ++row) {
        const SceneObject &object = m_objects[row];
        if (isWritten(object) && object.isLight() && object.kind != u"sun" && object.kind != u"area")
            lamps << object.name;
        if (object.wanted && object.isBone())
            bones << object.name;
        if (isWritten(object) && !object.hairs.isEmpty())
            hairy << object.name;
        if (object.wanted && !object.tool && !object.particles.isEmpty())
            giving << object.name;
        const auto wears = [&](float MaterialLayers::*layer) {
            const QVector<WornMaterial> &worn = m_nodes[row].worn.list;
            return std::any_of(worn.cbegin(), worn.cend(), [&](const WornMaterial &one) { return one.material.layers.*layer > 0; });
        };
        if (std::any_of(m_nodes[row].worn.list.cbegin(), m_nodes[row].worn.list.cend(), [](const WornMaterial &one) { return one.material.transmission > 0; }))
            glass << object.name;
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
    say(bones, QStringLiteral("Bones are left out: %1."));
    say(hairy, QStringLiteral("What grows on these, hair or grass, is left out: %1."));
    say(giving, QStringLiteral("The particles these give off are left out: %1."));
    QStringList remade;
    // How these are cut goes along as they bend, or is told here.
    QVector<SceneObject> others = m_objects;
    for (int row = 0; row < m_objects.size(); ++row) {
        if (m_nodes[row].remade)
            remade << m_objects[row].name;
        if (m_nodes[row].remade || m_nodes[row].bends)
            others[row].wanted = false;
    }
    say(remade, QStringLiteral("Meshes that bend and don't have the same faces at every frame stay as they are at rest: %1."));
    say(lamps, QStringLiteral("Lamps fade faster in USD than here, by the square of the distance; they are as bright as here 3.2 units away, "
                              "brighter nearer and down to half as bright farther off: %1."));
    if (const qsizetype cuts = cameraCuts(m_objects).size(); cuts > 0)
        said << QStringLiteral("USD has no cuts between cameras: %1 left out. The cameras are all there.")
                    .arg(cuts == 1 ? QStringLiteral("1 cut is") : QStringLiteral("%1 cuts are").arg(cuts));
    say(cutWhileMoving(others), QStringLiteral("Cuts by or in what moves are as they are at rest: %1."));
    QStringList unread;
    for (auto image = m_images.cbegin(); image != m_images.cend(); ++image)
        if (image->isEmpty())
            unread << QFileInfo(image.key()).fileName();
    unread.sort();
    say(unread, QStringLiteral("Images that can't be read are left out: %1."));
    say(glass, QStringLiteral("USD's surface has no glass, only see-through, so what is behind these isn't bent or blurred: %1."));
    say(sheens, QStringLiteral("USD's surface has no sheen; kept as custom properties, which other programs don't draw: %1."));
    say(subsurfaces, QStringLiteral("USD's surface has no subsurface; kept as custom properties, which other programs don't draw: %1."));
    say(m_edgeAttributes, QStringLiteral("USD has no place for values on edges but creases; attributes left out: %1."));
    say(m_unfit, QStringLiteral("Attributes that don't fit their mesh are left out: %1."));
    return said;
}
} // namespace

bool sendUsda(const SceneSink &sink, const QVector<SceneObject> &objects, const UsdStage &stage, const UsdImagePlacer &place, QStringList *leftOut) {
    Writer writer(sink, objects, stage, place);
    const bool taken = writer.write();
    if (leftOut)
        *leftOut = writer.leftOut();
    return taken;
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
