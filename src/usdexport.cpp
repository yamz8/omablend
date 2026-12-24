#include "usdexport.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <vector>

#include "attributes.h"
#include "importparts.h"
#include "likemeshes.h"
#include "meshedit.h"
#include "scenefiletext.h"
#include "shownscene.h"
#include "sceneimage.h"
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

// '"Cup", "Plate" and 3 more'
QString listed(const QStringList &names) {
    constexpr int most = 3;
    QStringList said;
    for (const QString &name : names.mid(0, names.size() > most + 1 ? most : most + 1))
        said << u'"' + name + u'"';
    const QString last = names.size() > said.size() ? QStringLiteral("%1 more").arg(names.size() - said.size()) : said.takeLast();
    return said.isEmpty() ? last : said.join(", ") + " and " + last;
}

class Writer {
public:
    Writer(const SceneSink &sink, const QVector<SceneObject> &objects, const UsdImagePlacer &place)
        : m_objects(objects), m_place(place), m_out(sink) {}
    bool write();
    QStringList leftOut() const;

private:
    struct Node {
        bool written = false;
        int parent = -1; // The row it is written under.
        QVector<int> children;
        QByteArray name;
        int shape = -1; // Its mesh's number in m_shapes.
        int material = -1; // Its place in m_materials.
    };
    // What the file calls a material's images, empty for none.
    struct Maps {
        QString color, normal, roughness;
        bool any() const { return !color.isEmpty() || !normal.isEmpty() || !roughness.isEmpty(); }
    };
    struct Material {
        int row; // The first that has it.
        QByteArray name;
        Maps maps;
    };
    struct Shape {
        PolyMesh mesh;
        Shading shading;
        std::optional<TextureMapping> mapping; // For a texture, if it has one.
        int users = 0;
        QByteArray name; // Of the class, when it has several users.
    };

    void arrange();
    void nameShapes();
    QString imageNamed(const QString &path);
    std::optional<TextureMapping> mappingOf(const SceneObject &object, const PolyMesh &mesh, const Maps &maps) const;
    void line(int depth, QByteArrayView text);
    void open(int depth, QByteArrayView prim, const QList<QByteArray> &metadata = {});
    void vector(const QVector3D &v);
    template <typename Entry>
    void list(int depth, QByteArrayView name, qsizetype count, const Entry &entry, const QList<QByteArray> &metadata = {});

    void material(int depth, const Material &material);
    void image(int depth, const QByteArray &material, const char *name, const QString &file, const char *space, const QVector3D &scale,
               const char *output);
    void startObject(int depth, int row);
    void value(int depth, QByteArrayView field, const QVector3D &value);
    void surface(int depth, int row);
    void shape(int depth, const Shape &shape);
    void normals(int depth, const Shape &shape);
    void coordinates(int depth, const Shape &shape);
    void attribute(int depth, const PolyMesh &mesh, const Attribute &attribute, QSet<QString> *taken);
    void creases(int depth, const PolyMesh &mesh, const Attribute &attribute);

    const QVector<SceneObject> &m_objects;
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

void Writer::vector(const QVector3D &v) {
    m_out.add('(');
    m_out.number(v.x());
    m_out.add(", ");
    m_out.number(v.y());
    m_out.add(", ");
    m_out.number(v.z());
    m_out.add(')');
}

void Writer::value(int depth, QByteArrayView field, const QVector3D &value) {
    m_out.spaces(4 * std::min(depth, 16));
    m_out.add(field);
    m_out.add(" = ");
    vector(value);
    m_out.add('\n');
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
        if (m_objects[row].isExported())
            for (int at = row; at >= 0 && !m_nodes[at].written; at = parentOf(at))
                m_nodes[at].written = true;

    QSet<QString> taken{QStringLiteral("Materials")}, materials;
    QHash<QString, int> byId;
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
        const QString id = object.materialId.isEmpty() ? QStringLiteral("of %1").arg(row) : object.materialId;
        auto found = byId.constFind(id);
        if (found == byId.constEnd()) {
            found = byId.insert(id, int(m_materials.size()));
            Material made{row, freeOf(QStringLiteral("Material_") + plainName(id, QStringLiteral("0")), &materials), {}};
            if (const SceneTexture &texture = object.material.texture; texture.isSet())
                made.maps = {imageNamed(texture.image), imageNamed(texture.normalMap()), imageNamed(texture.roughnessMap())};
            m_materials << made;
        }
        node.material = *found;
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

// How the object's texture lies, or nothing when the mesh's own coordinates,
// if it has them, are as they should be: then it is still one with every
// other object that has the mesh.
std::optional<TextureMapping> Writer::mappingOf(const SceneObject &object, const PolyMesh &mesh, const Maps &maps) const {
    if (!maps.any())
        return std::nullopt;
    TextureMapping mapping = textureMapping(object.kind, object.scale, object.material.texture);
    if (ownTextureCoordinates(mesh)) {
        if (mapping.size == 1 && mapping.rotation == 0)
            return std::nullopt;
        // These don't matter to it.
        mapping.kind.clear();
        mapping.scale = {1, 1, 1};
        mapping.upright = false;
    }
    return mapping;
}

void Writer::nameShapes() {
    LikeMeshes like;
    QVector<int> firsts;
    for (int row = 0; row < m_objects.size(); ++row) {
        const SceneObject &object = m_objects[row];
        if (!object.isExported())
            continue;
        const PolyMesh mesh = evaluatedMesh(object);
        if (mesh.isEmpty())
            continue;
        const auto mapping = mappingOf(object, mesh, m_materials[m_nodes[row].material].maps);
        const int number = like.numberOf(mesh, drawnShading(object), mapping);
        if (number == m_shapes.size()) {
            m_shapes << Shape{mesh, drawnShading(object), mapping, 0, {}};
            firsts << row;
        }
        ++m_shapes[number].users;
        m_nodes[row].shape = number;
    }
    QSet<QString> taken;
    for (int i = 0; i < m_shapes.size(); ++i)
        if (m_shapes[i].users > 1)
            m_shapes[i].name = freeOf(QStringLiteral("Mesh_") + plainName(m_objects[firsts[i]].meshId, QString::number(i)), &taken);
}

bool Writer::write() {
    arrange();
    nameShapes();
    m_out.add("#usda 1.0\n(\n    defaultPrim = \"Scene\"\n    doc = \"Omablend\"\n    metersPerUnit = 1\n    upAxis = \"Y\"\n)\n");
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
    };
    QVector<Step> steps;
    const auto push = [&](const QVector<int> &rows, int depth) {
        for (auto row = rows.crbegin(); row != rows.crend(); ++row)
            steps.append({*row, depth});
    };
    push(m_roots, 1);
    while (!steps.isEmpty()) {
        const Step step = steps.takeLast();
        if (step.row < 0) {
            line(step.depth, "}");
            continue;
        }
        startObject(step.depth, step.row);
        steps.append({-1, step.depth});
        push(m_nodes[step.row].children, step.depth + 1);
    }
    line(0, "}");
    return m_out.finish();
}

void Writer::material(int depth, const Material &material) {
    const SceneObject &object = m_objects[material.row];
    const QByteArray &name = material.name;
    const Maps &maps = material.maps;
    const SurfaceMaterial &surface = object.material;
    const QVector3D color = linear(object.color);
    const auto numeric = [&](QByteArrayView field, float number) {
        m_out.spaces(4 * depth + 4);
        m_out.add(field);
        m_out.add(" = ");
        m_out.number(number);
        m_out.add('\n');
    };
    open(depth, "def Material \"" + name + '"');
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
        value(depth + 1, "color3f inputs:diffuseColor", color);
    else
        from("color3f inputs:diffuseColor", "Color.outputs:rgb");
    if (surface.emission > 0)
        value(depth + 1, "color3f inputs:emissiveColor", color * surface.emission);
    numeric("float inputs:metallic", surface.metallic);
    if (maps.roughness.isEmpty())
        numeric("float inputs:roughness", surface.roughness);
    else
        from("float inputs:roughness", "Roughness.outputs:r");
    if (!maps.normal.isEmpty())
        from("normal3f inputs:normal", "Normal.outputs:rgb");
    if (surface.ior != SurfaceMaterial::defaultIor)
        numeric("float inputs:ior", surface.ior);
    if (const float opacity = float(object.color.alphaF()) * (1 - surface.transmission); opacity < 1)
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
        image(depth, name, "Color", maps.color, "sRGB", color, "float3 outputs:rgb");
    if (!maps.normal.isEmpty())
        image(depth, name, "Normal", maps.normal, "raw", {2, 2, 2}, "float3 outputs:rgb");
    if (!maps.roughness.isEmpty())
        image(depth, name, "Roughness", maps.roughness, "raw", QVector3D(1, 1, 1) * surface.roughness, "float outputs:r");
    line(depth - 1, "}");
}

void Writer::image(int depth, const QByteArray &material, const char *name, const QString &file, const char *space, const QVector3D &scale,
                   const char *output) {
    open(depth, QByteArray("def Shader \"") + name + '"');
    line(depth + 1, "uniform token info:id = \"UsdUVTexture\"");
    line(depth + 1, "asset inputs:file = @" + file.toUtf8() + '@');
    line(depth + 1, QByteArray("token inputs:sourceColorSpace = \"") + space + '"');
    line(depth + 1, "float2 inputs:st.connect = </Scene/Materials/" + material + "/Coordinates.outputs:result>");
    line(depth + 1, "token inputs:wrapS = \"repeat\"");
    line(depth + 1, "token inputs:wrapT = \"repeat\"");
    m_out.spaces(4 * depth + 4);
    m_out.add("float4 inputs:scale = (");
    for (int i = 0; i < 3; ++i) {
        m_out.number(scale[i]);
        m_out.add(", ");
    }
    m_out.add("1)\n");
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

    Place place = placeOf(object.position, object.rotation);
    QVector3D position = object.position, rotation = object.rotation, whole;
    if (node.parent >= 0) {
        const Place local = back(m_places[node.parent]) * place;
        split(local, {1, 1, 1}, &rotation, &whole);
        position = positionOf(local);
        place = m_places[node.parent] * placeOf(position, rotation);
    }
    m_places[row] = place;
    value(depth + 1, "double3 xformOp:translate", position);
    value(depth + 1, "float3 xformOp:rotateZXY", rotation);
    // A scale would stretch the children too, which it doesn't do here, so
    // one with children has it on its mesh.
    if (node.children.isEmpty())
        value(depth + 1, "float3 xformOp:scale", object.scale);
    line(depth + 1, QByteArray("uniform token[] xformOpOrder = [\"xformOp:translate\", \"xformOp:rotateZXY\"")
                        + (node.children.isEmpty() ? ", \"xformOp:scale\"]" : "]"));
    if (node.shape >= 0)
        surface(depth + 1, row);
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
    line(depth + 1, "rel material:binding = </Scene/Materials/" + m_materials[node.material].name + '>');
    if (!m_objects[row].visible || m_objects[row].withheld)
        line(depth + 1, "token visibility = \"invisible\"");
    if (!node.children.isEmpty()) {
        value(depth + 1, "float3 xformOp:scale", m_objects[row].scale);
        line(depth + 1, "uniform token[] xformOpOrder = [\"xformOp:scale\"]");
    }
    if (mesh.users == 1)
        shape(depth + 1, mesh);
    line(depth, "}");
}

void Writer::shape(int depth, const Shape &shape) {
    const PolyMesh &mesh = shape.mesh;
    QVector3D low = mesh.vertices.value(0), high = low;
    for (const QVector3D &p : mesh.vertices)
        for (int i = 0; i < 3; ++i)
            low[i] = std::min(low[i], p[i]), high[i] = std::max(high[i], p[i]);
    // Both sides are drawn, as here, so an open mesh doesn't vanish from
    // behind. These are the faces themselves, not a cage to be smoothed.
    line(depth, "uniform bool doubleSided = 1");
    line(depth, "uniform token subdivisionScheme = \"none\"");
    list(depth, "float3[] extent", 2, [&](qsizetype i) { vector(i ? high : low); });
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
    list(depth, "point3f[] points", mesh.vertices.size(), [&](qsizetype i) { vector(mesh.vertices[i]); });
    normals(depth, shape);
    if (shape.mapping)
        coordinates(depth, shape);

    // Its own texture coordinates come first, so nothing else is called st.
    QSet<QString> taken{QStringLiteral("st"), QStringLiteral("normals"), QStringLiteral("displayColor"), QStringLiteral("displayOpacity")};
    for (const Attribute &one : mesh.attributes) {
        if (shape.mapping && &one == ownTextureCoordinates(mesh))
            continue; // Laid already, as its texture has them.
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
}

// The normals the window draws with, one for each face or each point where
// that says it all, and otherwise one for each corner.
void Writer::normals(int depth, const Shape &shape) {
    const PolyMesh &mesh = shape.mesh;
    const QVector<QVector<QVector3D>> corners = cornerNormals(mesh, shape.shading);
    const auto alike = [](const QVector3D &a, const QVector3D &b) { return (a - b).lengthSquared() < 1e-12f; };
    // One with no area has none, and gets one that points up.
    const auto write = [&](const QVector3D &normal) {
        const QVector3D unit = unitVector(normal);
        vector(unit.isNull() ? QVector3D(0, 1, 0) : unit);
    };
    bool byFace = true, byPoint = true;
    QVector<QVector3D> points(mesh.vertices.size());
    std::vector<bool> known(size_t(mesh.vertices.size()));
    for (qsizetype f = 0; f < corners.size() && (byFace || byPoint); ++f) {
        const Face face = mesh.faces[f];
        for (qsizetype c = 0; c < face.size(); ++c) {
            const QVector3D &normal = corners[f][c];
            byFace = byFace && alike(normal, corners[f][0]);
            if (!known[size_t(face[c])])
                known[size_t(face[c])] = true, points[face[c]] = normal;
            else
                byPoint = byPoint && alike(normal, points[face[c]]);
        }
    }
    if (byFace) {
        list(depth, "normal3f[] normals", corners.size(), [&](qsizetype i) { write(corners[i][0]); }, {"interpolation = \"uniform\""});
    } else if (byPoint) {
        list(depth, "normal3f[] normals", points.size(), [&](qsizetype i) { write(points[i]); }, {"interpolation = \"vertex\""});
    } else {
        qsizetype face = 0, corner = 0;
        list(depth, "normal3f[] normals", mesh.faces.cornerCount(), [&](qsizetype) {
            write(corners[face][corner]);
            if (++corner == corners[face].size())
                ++face, corner = 0;
        }, {"interpolation = \"faceVarying\""});
    }
}

// Where the texture's images lie, a corner at a time, V up them as in USD.
void Writer::coordinates(int depth, const Shape &shape) {
    const QVector<QVector<QVector2D>> corners = textureCoordinates(shape.mesh, *shape.mapping);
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
    QStringList sheens, subsurfaces, moving, lights, cameras;
    const QVector<bool> animated = animatedRows(m_objects);
    for (int row = 0; row < m_objects.size(); ++row) {
        const SceneObject &object = m_objects[row];
        if (object.wanted && object.isLight())
            lights << object.name;
        if (object.wanted && object.isCamera())
            cameras << object.name;
        if (!object.isExported())
            continue;
        if (object.material.layers.sheen > 0)
            sheens << object.name;
        if (object.material.layers.subsurface > 0)
            subsurfaces << object.name;
        if (animated[row])
            moving << object.name;
    }
    QStringList said;
    const auto say = [&](const QStringList &names, const QString &sentence) {
        if (!names.isEmpty())
            said << sentence.arg(listed(names));
    };
    say(lights, QStringLiteral("Lights are left out: %1."));
    say(cameras, QStringLiteral("Cameras are left out: %1."));
    say(moving, QStringLiteral("Animation is left out; at rest in the file: %1."));
    QStringList unread;
    for (auto image = m_images.cbegin(); image != m_images.cend(); ++image)
        if (image->isEmpty())
            unread << QFileInfo(image.key()).fileName();
    unread.sort();
    say(unread, QStringLiteral("Images that can't be read are left out: %1."));
    say(sheens, QStringLiteral("USD's surface has no sheen; kept as custom properties, which other programs don't draw: %1."));
    say(subsurfaces, QStringLiteral("USD's surface has no subsurface; kept as custom properties, which other programs don't draw: %1."));
    say(m_edgeAttributes, QStringLiteral("USD has no place for values on edges but creases; attributes left out: %1."));
    say(m_unfit, QStringLiteral("Attributes that don't fit their mesh are left out: %1."));
    return said;
}
} // namespace

bool sendUsda(const SceneSink &sink, const QVector<SceneObject> &objects, const UsdImagePlacer &place, QStringList *leftOut) {
    Writer writer(sink, objects, place);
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

bool sendBeside(QSaveFile *file, const QVector<SceneObject> &objects, QString *why, QStringList *leftOut) {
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
    return sendUsda(sink, objects, place, leftOut) && why->isEmpty();
}

bool sendPacked(QSaveFile *file, const QVector<SceneObject> &objects, QString *why, QStringList *leftOut) {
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
    if (!pack.begin("scene.usda") || !sendUsda([&](QByteArrayView piece) { return pack.write(piece); }, objects, place, leftOut) || !pack.end())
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

bool writeUsd(const QVector<SceneObject> &objects, const QString &path, QString *detail, QStringList *leftOut) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    const auto send = path.endsWith(QLatin1String(".usdz"), Qt::CaseInsensitive) ? sendPacked : sendBeside;
    QString why;
    if (!file.open(QIODevice::WriteOnly) || !send(&file, objects, &why, leftOut) || !file.commit()) {
        *detail = why.isEmpty() ? file.errorString() : why;
        return false;
    }
    return true;
}
