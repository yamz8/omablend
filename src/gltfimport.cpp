#include "gltfimport.h"

#include "attributes.h"
#include "gltflayers.h"
#include "importimages.h"
#include "texcoords.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrl>
#include <QtEndian>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

#include "lights.h"
#include "meshedit.h"

namespace {
// The text of a file, or of a .glb's first chunk. The numbers in it take
// many times its size once read, and an OBJ of this size is refused too.
constexpr qint64 maxJsonBytes = 64ll * 1024 * 1024;
constexpr int maxNodes = 200 * 1000;
// Of all meshes together: empty ones cost a file three bytes each.
constexpr qint64 maxPrimitives = 200 * 1000;
// Corners and sparse values read in all. Pieces of a small file can be named
// over and over, so what is read is counted, not only what the file weighs.
constexpr qint64 maxElements = 8 * maxGltfFaces;
// Further out than anything is, as readObj() has it.
constexpr double farthest = 1e30;

// glTF's numbers for the types of an accessor's parts.
enum Component { Byte = 5120, UnsignedByte = 5121, Short = 5122, UnsignedShort = 5123, UnsignedInt = 5125, Float = 5126 };

int componentBytes(qint64 component) {
    switch (component) {
    case Byte:
    case UnsignedByte: return 1;
    case Short:
    case UnsignedShort: return 2;
    case UnsignedInt:
    case Float: return 4;
    default: return 0;
    }
}

template <typename T> T little(const char *at) { return qFromLittleEndian<T>(at); }

double number(const char *at, int component, bool normalized) {
    switch (component) {
    case Byte: return normalized ? std::max(little<qint8>(at) / 127.0, -1.0) : little<qint8>(at);
    case UnsignedByte: return normalized ? little<quint8>(at) / 255.0 : little<quint8>(at);
    case Short: return normalized ? std::max(little<qint16>(at) / 32767.0, -1.0) : little<qint16>(at);
    case UnsignedShort: return normalized ? little<quint16>(at) / 65535.0 : little<quint16>(at);
    case UnsignedInt: return little<quint32>(at);
    default: return little<float>(at);
    }
}

// The numbers of a list of exactly this many, each finite and within reach.
template <size_t N> bool readNumbers(const QJsonValue &value, std::array<double, N> *out) {
    const QJsonArray list = value.toArray();
    if (list.size() != qsizetype(N))
        return false;
    for (size_t i = 0; i < N; ++i) {
        (*out)[i] = list[qsizetype(i)].toDouble(NAN);
        if (!(std::abs((*out)[i]) <= farthest))
            return false;
    }
    return true;
}

// A place in the world: a 3 x 3 matrix and where it moves the origin, in
// doubles, so a long chain of parents adds no noise of its own.
struct Place {
    double m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    double at[3] = {0, 0, 0};

    Place operator*(const Place &child) const {
        Place out;
        for (int r = 0; r < 3; ++r) {
            out.at[r] = at[r];
            for (int c = 0; c < 3; ++c) {
                out.m[r][c] = m[r][0] * child.m[0][c] + m[r][1] * child.m[1][c] + m[r][2] * child.m[2][c];
                out.at[r] += m[r][c] * child.at[c];
            }
        }
        return out;
    }
    bool isWithinReach() const {
        for (int r = 0; r < 3; ++r) {
            if (!(std::abs(at[r]) <= farthest))
                return false;
            for (double part : m[r])
                if (!(std::abs(part) <= farthest))
                    return false;
        }
        return true;
    }
};

using Vector = std::array<double, 3>;
double dot(const Vector &a, const Vector &b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vector cross(const Vector &a, const Vector &b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
Vector scaled(const Vector &v, double by) { return {v[0] * by, v[1] * by, v[2] * by}; }

// A unit vector square to this unit one.
Vector squareTo(const Vector &v) {
    const Vector axis = std::abs(v[0]) < 0.6 ? Vector{1, 0, 0} : Vector{0, 1, 0};
    const Vector out = cross(v, axis);
    return scaled(out, 1 / std::sqrt(dot(out, out)));
}

// The angles, in degrees about Z, then X, then Y, as Node.eulerRotation and
// QQuaternion::fromEulerAngles() take them, that turn the axes onto these.
// Worked out from the matrix in doubles, as a quaternion of floats loses
// hundredths of a degree near a pitch of 90, which "straight down" is.
QVector3D anglesOf(const Vector axes[3]) {
    const double pitch = std::atan2(-axes[2][1], std::hypot(axes[0][1], axes[1][1]));
    double yaw, roll = 0;
    if (std::hypot(axes[0][1], axes[1][1]) > 1e-6) {
        yaw = std::atan2(axes[2][0], axes[2][2]);
        roll = std::atan2(axes[0][1], axes[1][1]);
    } else {
        // Straight up or down, a yaw and a roll are the same turn.
        yaw = std::atan2(-axes[0][2], axes[0][0]);
    }
    // The file's floats leave 45 degrees as 45.0000032: a thousandth of a
    // degree but for that noise is put on it, and anything else kept.
    auto tidy = [](double radians) {
        const double degrees = qRadiansToDegrees(radians), snapped = std::round(degrees * 1000) / 1000;
        const double kept = std::abs(degrees - snapped) < 2e-5 ? snapped : degrees;
        return float(kept <= -180 ? 180 : kept) + 0.0f;
    };
    return {tidy(pitch), tidy(yaw), tidy(roll)};
}

// The same for a scale: 0.99999994 is 1.
float tidyScale(double scale) {
    const double snapped = std::round(scale * 1e4) / 1e4;
    return float(std::abs(scale - snapped) <= 1e-6 * std::abs(snapped) ? snapped : scale) + 0.0f;
}

// Splits a place into a turning and a scale, or returns false when its axes
// aren't square to each other, which is a shear. A mirroring place needs a
// scale below zero, and signs says which of the node's own were.
bool split(const Place &place, const Vector &signs, QVector3D *rotation, QVector3D *scale) {
    Vector axes[3];
    double lengths[3], longest = 0;
    for (int c = 0; c < 3; ++c) {
        axes[c] = {place.m[0][c], place.m[1][c], place.m[2][c]};
        lengths[c] = std::sqrt(dot(axes[c], axes[c]));
        longest = std::max(longest, lengths[c]);
    }
    QVector<int> flat;
    for (int c = 0; c < 3; ++c) {
        if (lengths[c] <= longest * 1e-12) {
            lengths[c] = 0;
            flat << c;
        } else {
            axes[c] = scaled(axes[c], 1 / lengths[c]);
        }
    }
    // An axis scaled away has no direction left; any that is square to the
    // others will do.
    if (flat.size() == 3) {
        axes[0] = {1, 0, 0}, axes[1] = {0, 1, 0}, axes[2] = {0, 0, 1};
    } else if (flat.size() == 2) {
        const int kept = 3 - flat[0] - flat[1];
        axes[(kept + 1) % 3] = squareTo(axes[kept]);
        axes[(kept + 2) % 3] = cross(axes[kept], axes[(kept + 1) % 3]);
    } else if (flat.size() == 1) {
        const int c = flat.first();
        if (std::abs(dot(axes[(c + 1) % 3], axes[(c + 2) % 3])) > 1e-4)
            return false;
        axes[c] = cross(axes[(c + 1) % 3], axes[(c + 2) % 3]);
    }
    for (int c = 0; c < 3; ++c)
        if (std::abs(dot(axes[c], axes[(c + 1) % 3])) > 1e-4)
            return false;
    double turned[3];
    for (int c = 0; c < 3; ++c) {
        turned[c] = signs[c] < 0 ? -1 : 1;
        axes[c] = scaled(axes[c], turned[c]);
    }
    if (dot(cross(axes[0], axes[1]), axes[2]) < 0) {
        axes[0] = scaled(axes[0], -1);
        turned[0] = -turned[0];
    }
    *rotation = anglesOf(axes);
    *scale = {tidyScale(lengths[0] * turned[0]), tidyScale(lengths[1] * turned[1]), tidyScale(lengths[2] * turned[2])};
    return true;
}

// Which way a light or a camera faces: along its place's -Z with its Y up,
// whatever stretches or mirrors it.
QVector3D facing(const Place &place) {
    Vector back{place.m[0][2], place.m[1][2], place.m[2][2]}, up{place.m[0][1], place.m[1][1], place.m[2][1]};
    const double length = std::sqrt(dot(back, back));
    if (!(length > 0))
        return {};
    back = scaled(back, 1 / length);
    const double along = dot(up, back), whole = std::sqrt(dot(up, up));
    for (int i = 0; i < 3; ++i)
        up[i] -= along * back[i];
    const double left = std::sqrt(dot(up, up));
    up = left > whole * 1e-6 ? scaled(up, 1 / left) : squareTo(back);
    const Vector axes[3] = {cross(up, back), up, back};
    return anglesOf(axes);
}

QVector3D positionOf(const Place &place) {
    auto tidy = [](double v) {
        const double snapped = std::round(v * 1e4) / 1e4;
        return float(std::abs(v - snapped) <= 1e-7 * std::max(1.0, std::abs(v)) ? snapped : v) + 0.0f;
    };
    return {tidy(place.at[0]), tidy(place.at[1]), tidy(place.at[2])};
}

// The shape as the place's matrix leaves it, for one a scale can't hold.
PolyMesh baked(PolyMesh mesh, const Place &place) {
    for (QVector3D &v : mesh.vertices) {
        const double x = v.x(), y = v.y(), z = v.z();
        v = QVector3D(float(place.m[0][0] * x + place.m[0][1] * y + place.m[0][2] * z),
                      float(place.m[1][0] * x + place.m[1][1] * y + place.m[1][2] * z),
                      float(place.m[2][0] * x + place.m[2][1] * y + place.m[2][2] * z));
    }
    // One that mirrors turns every face inside out; wound the other way
    // they face out again.
    const Vector a{place.m[0][0], place.m[1][0], place.m[2][0]}, b{place.m[0][1], place.m[1][1], place.m[2][1]},
        c{place.m[0][2], place.m[1][2], place.m[2][2]};
    return dot(cross(a, b), c) < 0 ? turnedOver(mesh) : mesh;
}

// glTF's colours are linear, and the scene's sRGB.
double encoded(double c) {
    c = std::clamp(c, 0.0, 1.0);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1 / 2.4) - 0.055;
}
QColor colorOf(const Vector &linear, double alpha = 1) {
    return QColor(qRound(encoded(linear[0]) * 255), qRound(encoded(linear[1]) * 255), qRound(encoded(linear[2]) * 255),
                  qRound(std::clamp(alpha, 0.0, 1.0) * 255));
}

// Corners at the same place are one vertex. Compared as they are in the
// file: a vertex split for its normals is written with the same bytes.
struct Spot {
    float x, y, z;
    bool operator==(const Spot &other) const { return x == other.x && y == other.y && z == other.z; }
};
size_t qHash(const Spot &spot, size_t seed = 0) { return qHashMulti(seed, spot.x, spot.y, spot.z); }

// An accessor, checked: every element it names is inside its buffer.
struct Accessor {
    const char *data = nullptr; // The first element; none reads as zeros.
    qint64 count = 0;
    qint64 stride = 0;
    int component = Float;
    bool normalized = false;
    QHash<quint32, const char *> sparse; // Elements that are elsewhere.

    const char *at(qint64 i) const {
        if (!sparse.isEmpty())
            if (auto it = sparse.constFind(quint32(i)); it != sparse.constEnd())
                return *it;
        return data ? data + i * stride : nullptr;
    }
    double part(qint64 i, int which) const {
        const char *element = at(i);
        return element ? number(element + which * componentBytes(component), component, normalized) : 0;
    }
    quint32 index(qint64 i) const {
        const char *element = at(i);
        return !element                     ? 0
            : component == UnsignedByte     ? little<quint8>(element)
            : component == UnsignedShort    ? little<quint16>(element)
                                            : little<quint32>(element);
    }
};

// The most unreadable textures kept to tell of.
constexpr int mostNamed = 200;

// Which of a mesh's texture coordinates a material's images lie by, and how
// KHR_texture_transform moves them there.
struct Laying {
    int set = 0;
    double offset[2] = {0, 0};
    double scale[2] = {1, 1};
    double rotation = 0; // Radians.
    bool repeats[2] = {true, true};

    bool isLike(const Laying &other) const {
        return set == other.set && offset[0] == other.offset[0] && offset[1] == other.offset[1]
            && scale[0] == other.scale[0] && scale[1] == other.scale[1] && rotation == other.rotation;
    }
    // Both run down the image, as glTF has them. The turning is the one of
    // the extension's own example and of every viewer; its GLSL, read by the
    // letter, turns the other way.
    void lay(double *u, double *v) const {
        const double x = *u * scale[0], y = *v * scale[1], c = std::cos(rotation), s = std::sin(rotation);
        *u = offset[0] + c * x + s * y;
        *v = offset[1] - s * x + c * y;
    }
};

struct Surface {
    QColor color;
    Laying laying;
    SurfaceMaterial material;
    QString name;
    bool given = false;
};

// One object's worth of a mesh.
struct Part {
    PolyMesh mesh;
    int material = -1;
    // Texture coordinates for each corner so far, and whether the file gave
    // any of them.
    QVector<float> uv;
    bool hasUv = false;
};

class Reader {
public:
    Reader(const QString &path, qint64 limit) : m_info(path), m_limit(limit) {}

    bool read(const QString &path);
    QVector<SceneObject> objects;
    int droppedFaces = 0;
    ImageStore images;
    SceneError error; // Without the file's name.
    QStringList leftOut() const;

private:
    bool refuse(const QString &why) {
        error = {SceneError::ReadFailed, {why}};
        return false;
    }
    bool tooLarge() {
        error = {SceneError::ImportTooLarge, {QString::number(m_limit / (1024 * 1024))}};
        return false;
    }
    bool tooManyFaces() {
        return refuse(QString("it has more than %1 faces, more than Omablend imports.").arg(maxGltfFaces));
    }
    bool spend(qint64 elements) {
        m_elements += elements;
        return m_elements <= maxElements || tooManyFaces();
    }

    bool unpack(const QByteArray &file, QByteArray *json);
    // A whole number from 0 to max, or otherwise, when it may be left out.
    bool whole(const QJsonObject &from, const char *key, qint64 max, qint64 *out, const QString &where, qint64 otherwise = -1);
    // One that names an element of a list, or -1 when it is left out.
    bool place(const QJsonObject &from, const char *key, const QJsonArray &list, int *out, const QString &where);
    static bool dataUri(const QString &uri, QByteArray *out);
    QString besideFile(const QString &uri, QString *path) const;
    bool buffer(int index, QByteArray *out);
    bool view(int index, qint64 offset, qint64 count, qint64 size, const char **data, qint64 *stride);
    bool accessor(int index, const char *type, const Accessor **out);
    bool isCompressed(int accessor) const;
    bool readPrimitive(const QJsonObject &primitive, const QString &where, QVector<std::array<quint32, 3>> *triangles,
                       const Accessor **positions);
    const Accessor *textureCoordinatesOf(const QJsonObject &primitive, int set);
    bool imageBytes(int index, QByteArray *out, QString *why);
    QByteArray textureBytes(const QJsonObject &info, Laying *laying, QString *name);
    void readTextures(const QJsonObject &material, Surface *surface);
    bool readMesh(int index, const QVector<Part> **out);
    const Surface &surface(int index);
    bool local(const QJsonObject &node, const QString &where, Place *place, Vector *signs);
    bool placeNodes(QVector<int> *order);
    bool skinPlace(int skin, Place *place);
    bool addMesh(int node, const QString &where);
    bool addCamera(const QJsonObject &camera, const QString &name, const Place &place);
    void addLight(const QJsonObject &light, const QString &name, const Place &place);
    void balanceLights();

    QFileInfo m_info;
    qint64 m_limit;
    qint64 m_bytes = 0;    // Read from files, in all.
    qint64 m_elements = 0;
    qint64 m_primitives = 0;
    qint64 m_facesRead = 0;
    qint64 m_facesPlaced = 0;
    QByteArray m_file;
    QByteArray m_bin;
    bool m_hasBin = false;

    QJsonArray m_accessors, m_views, m_buffers, m_meshes, m_materials, m_nodes, m_skins, m_cameras, m_lights,
        m_textures, m_images, m_samplers;
    QHash<int, QByteArray> m_bufferData;
    QHash<int, QByteArray> m_imageFiles; // Images from files beside this one.
    // These hand out their entries, which adding another never moves.
    std::unordered_map<int, Accessor> m_accessorData;
    std::unordered_map<int, QVector<Part>> m_meshData;
    std::unordered_map<int, Surface> m_surfaces;
    QHash<int, Place> m_places; // Where each node reached is in the world.
    QHash<int, Vector> m_signs;
    QVector<QPair<int, double>> m_intensities; // A light's row, and its strength in the file.

    struct {
        // Those that couldn't be read, and why: only so many, as a file may
        // name any number and each is looked for among the rest.
        QStringList textures;
        QStringList maps;     // Kinds of image a surface here has none of.
        bool metal = false, cutouts = false, layings = false, unlaid = false, edges = false;
        bool colors = false, skins = false, morphs = false, animation = false, compressed = false,
             lines = false, orthographic = false;
        QStringList extensions;
    } m_left;
};

bool Reader::read(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return refuse(file.errorString());
    if (file.size() > m_limit)
        return tooLarge();
    // One byte past the limit, as readObj() does, for a file still growing.
    m_file = file.read(m_limit + 1);
    m_bytes = m_file.size();
    if (m_bytes > m_limit)
        return tooLarge();
    if (file.error() != QFileDevice::NoError)
        return refuse(file.errorString());

    QByteArray json;
    if (!unpack(m_file, &json))
        return false;
    if (json.size() > maxJsonBytes)
        return refuse(QString("its description is larger than %1 MB, more than Omablend reads.").arg(maxJsonBytes / (1024 * 1024)));
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(json, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return refuse(m_hasBin || m_file.startsWith("glTF")
                          ? QString("its description isn't JSON: %1.").arg(parse.errorString())
                          : QString("it isn't a glTF file."));
    const QJsonObject root = document.object();
    if (!root.value("asset").isObject())
        return refuse("it isn't a glTF file.");
    const QJsonObject asset = root.value("asset").toObject();
    if (!asset.value("version").toString().startsWith("2."))
        return refuse("it isn't glTF 2.0, the version Omablend reads.");
    if (const QString least = asset.value("minVersion").toString(); !least.isEmpty() && least != "2.0")
        return refuse("it needs a newer glTF than 2.0, the version Omablend reads.");

    m_accessors = root.value("accessors").toArray();
    m_views = root.value("bufferViews").toArray();
    m_buffers = root.value("buffers").toArray();
    m_meshes = root.value("meshes").toArray();
    m_materials = root.value("materials").toArray();
    m_nodes = root.value("nodes").toArray();
    m_skins = root.value("skins").toArray();
    m_cameras = root.value("cameras").toArray();
    m_textures = root.value("textures").toArray();
    m_images = root.value("images").toArray();
    m_samplers = root.value("samplers").toArray();
    m_lights = root.value("extensions").toObject().value("KHR_lights_punctual").toObject().value("lights").toArray();
    m_left.animation = !root.value("animations").toArray().isEmpty();
    // An extension the file can't do without that isn't one of those read
    // here, or only about looks or motion, is said.
    for (const QJsonValue &value : root.value("extensionsRequired").toArray()) {
        const QString name = value.toString();
        static const QStringList known{"KHR_lights_punctual", "KHR_mesh_quantization", "KHR_draco_mesh_compression",
                                       "EXT_meshopt_compression", "KHR_meshopt_compression", "KHR_animation_pointer"};
        if (m_left.extensions.size() < 5 && !name.isEmpty() && !known.contains(name) && !name.startsWith("KHR_materials_")
            && !name.startsWith("KHR_texture_") && !name.startsWith("EXT_texture_"))
            m_left.extensions << name.left(60);
    }

    // The default scene's nodes, or the first's; a file with no scene is a
    // library, whose nodes under no other are taken.
    const QJsonArray scenes = root.value("scenes").toArray();
    qint64 scene = 0;
    if (!whole(root, "scene", std::max<qint64>(0, scenes.size() - 1), &scene, "its default scene", 0))
        return false;
    if (m_nodes.size() > maxNodes)
        return refuse(QString("it has more than %1 nodes, more than Omablend imports.").arg(maxNodes));
    QVector<int> order;
    if (scenes.isEmpty()) {
        QVector<bool> below(m_nodes.size(), false);
        for (const QJsonValue &node : std::as_const(m_nodes))
            for (const QJsonValue &child : node.toObject().value("children").toArray())
                if (const double at = child.toDouble(-1); at >= 0 && at < double(m_nodes.size()))
                    below[int(at)] = true;
        for (int i = 0; i < m_nodes.size(); ++i)
            if (!below[i])
                order << i;
    } else {
        for (const QJsonValue &value : scenes[scene].toObject().value("nodes").toArray()) {
            const double at = value.toDouble(-1);
            if (!(at >= 0 && at < double(m_nodes.size())) || at != std::floor(at))
                return refuse("its scene names a node it doesn't have.");
            order << int(at);
        }
    }
    if (!placeNodes(&order))
        return false;

    for (int index : std::as_const(order)) {
        const QJsonObject node = m_nodes[index].toObject();
        const QString where = QString("its node %1").arg(index);
        const QString name = node.value("name").toString().trimmed();
        if (node.contains("mesh") && !addMesh(index, where))
            return false;
        int camera = -1, light = -1;
        if (!place(node, "camera", m_cameras, &camera, where)
            || !place(node.value("extensions").toObject().value("KHR_lights_punctual").toObject(), "light", m_lights,
                      &light, where))
            return false;
        if (camera >= 0 && !addCamera(m_cameras[camera].toObject(), name, m_places[index]))
            return false;
        if (light >= 0)
            addLight(m_lights[light].toObject(), name, m_places[index]);
        if (objects.size() > maxGltfObjects)
            return refuse(QString("it has more than %1 objects, more than Omablend imports.").arg(maxGltfObjects));
    }
    if (m_facesPlaced == 0) {
        if (m_left.compressed)
            return refuse("its meshes are compressed with Draco or meshopt, which Omablend doesn't read; "
                          "export it without compression.");
        error = {SceneError::ImportNoFaces, {}};
        return false;
    }
    balanceLights();
    return true;
}

// A .glb's description and its binary chunk, or a .gltf, which is all
// description.
bool Reader::unpack(const QByteArray &file, QByteArray *json) {
    if (!file.startsWith("glTF")) {
        // A byte order mark, which some Windows tools write.
        *json = file.startsWith("\xEF\xBB\xBF") ? file.mid(3) : file;
        return true;
    }
    auto word = [&](qint64 at) {
        quint32 out = 0;
        for (int i = 3; i >= 0; --i)
            out = out << 8 | quint8(file.at(at + i));
        return out;
    };
    if (file.size() < 20)
        return refuse("it is cut short.");
    if (word(4) != 2)
        return refuse("it isn't glTF 2.0, the version Omablend reads.");
    const qint64 length = word(8);
    if (length > file.size() || length < 20)
        return refuse("it is cut short.");
    qint64 at = 12;
    for (int chunk = 0; at + 8 <= length; ++chunk) {
        const qint64 size = word(at);
        const quint32 type = word(at + 4);
        at += 8;
        if (size > length - at)
            return refuse("it is cut short.");
        // Not copied: the file's bytes outlive every use of them.
        const QByteArray bytes = QByteArray::fromRawData(file.constData() + at, size);
        if (chunk == 0) {
            if (type != 0x4E4F534A) // "JSON"
                return refuse("it doesn't begin with its description.");
            *json = bytes;
        } else if (chunk == 1 && type == 0x004E4942) { // "BIN"
            m_bin = bytes;
            m_hasBin = true;
        }
        at += size + (4 - size % 4) % 4;
    }
    return true;
}

bool Reader::whole(const QJsonObject &from, const char *key, qint64 max, qint64 *out, const QString &where, qint64 otherwise) {
    const QJsonValue value = from.value(QLatin1StringView(key));
    if (value.isUndefined() && otherwise >= 0) {
        *out = otherwise;
        return true;
    }
    const double read = value.toDouble(-1);
    if (!(read >= 0 && read <= double(max)) || read != std::floor(read))
        return refuse(QString("%1 has no valid %2.").arg(where, QLatin1StringView(key)));
    *out = qint64(read);
    return true;
}

bool Reader::place(const QJsonObject &from, const char *key, const QJsonArray &list, int *out, const QString &where) {
    *out = -1;
    const QJsonValue value = from.value(QLatin1StringView(key));
    if (value.isUndefined())
        return true;
    const double read = value.toDouble(-1);
    if (!(read >= 0 && read < double(list.size())) || read != std::floor(read))
        return refuse(QString("%1 names a %2 it doesn't have.").arg(where, QLatin1StringView(key)));
    *out = int(read);
    return true;
}

bool Reader::dataUri(const QString &uri, QByteArray *out) {
    const qsizetype comma = uri.indexOf(',');
    if (comma < 0)
        return false;
    const QByteArray text = QStringView(uri).mid(comma + 1).toLatin1();
    if (!uri.left(comma).endsWith(";base64", Qt::CaseInsensitive)) {
        *out = QByteArray::fromPercentEncoding(text);
        return true;
    }
    const auto decoded = QByteArray::fromBase64Encoding(text, QByteArray::AbortOnBase64DecodingErrors);
    if (decoded)
        *out = *decoded;
    return bool(decoded);
}

// Where the file a URI names is, or what is wrong with it. Only one beside
// this file, or in a folder below it: a file from elsewhere may not reach
// over the network, nor name the user's other files. A colon in the first
// part makes it a URL.
QString Reader::besideFile(const QString &uri, QString *path) const {
    const QString name = QUrl::fromPercentEncoding(uri.toUtf8());
    const auto isUrl = [](const QString &text) { return text.section('/', 0, 0).contains(':') || text.startsWith("//"); };
    if (isUrl(uri) || isUrl(name))
        return "is a URL; Omablend reads only files beside this one";
    const QString clean = QDir::cleanPath(name);
    if (name.isEmpty() || name.contains(QChar(0)) || QDir::isAbsolutePath(name) || clean == ".." || clean.startsWith("../"))
        return "isn't in this file's folder";
    *path = m_info.absoluteDir().filePath(clean);
    return {};
}

bool Reader::buffer(int index, QByteArray *out) {
    if (auto found = m_bufferData.constFind(index); found != m_bufferData.constEnd()) {
        *out = *found;
        return true;
    }
    const QString where = QString("its buffer %1").arg(index);
    const QJsonObject entry = m_buffers[index].toObject();
    qint64 length = 0;
    if (!whole(entry, "byteLength", maxGltfBytes, &length, where))
        return false;
    QByteArray data;
    if (!entry.contains("uri")) {
        if (index != 0 || !m_hasBin)
            return refuse(where + " isn't in the file.");
        // Its chunk may be padded by a few bytes; it is still not copied.
        data = m_bin.size() > length ? QByteArray::fromRawData(m_bin.constData(), length) : m_bin;
    } else if (const QString uri = entry.value("uri").toString(); uri.startsWith("data:", Qt::CaseInsensitive)) {
        if (!dataUri(uri, &data))
            return refuse(where + " can't be read.");
    } else {
        QString path;
        if (const QString why = besideFile(uri, &path); !why.isEmpty())
            return refuse(where + ' ' + why + '.');
        const QFileInfo info(path);
        const QString shown = m_info.absoluteDir().relativeFilePath(path).left(120);
        // Something that isn't a plain file might never end, or never begin.
        if (!info.exists() || !info.isFile())
            return refuse(QString("its buffer file %1 is missing.").arg(shown));
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            return refuse(QString("its buffer file %1 can't be read: %2").arg(shown, file.errorString()));
        const qint64 room = m_limit - m_bytes;
        data = file.read(std::min(length, room + 1));
        m_bytes += data.size();
        if (data.size() > room)
            return tooLarge();
    }
    if (data.size() < length)
        return refuse(where + " is shorter than it says.");
    if (data.size() > length)
        data.truncate(length);
    m_bufferData.insert(index, data);
    *out = data;
    return true;
}

// Where count elements of size bytes begin in a buffer view, from offset, and
// how far apart they are, once every one of them is known to be inside it.
bool Reader::view(int index, qint64 offset, qint64 count, qint64 size, const char **data, qint64 *stride) {
    const QString where = QString("its buffer view %1").arg(index);
    const QJsonObject entry = m_views[index].toObject();
    int from = -1;
    qint64 start = 0, length = 0, step = 0;
    if (!place(entry, "buffer", m_buffers, &from, where) || !whole(entry, "byteOffset", maxGltfBytes, &start, where, 0)
        || !whole(entry, "byteLength", maxGltfBytes, &length, where) || !whole(entry, "byteStride", 252, &step, where, 0))
        return false;
    if (from < 0)
        return refuse(where + " has no valid buffer.");
    QByteArray bytes;
    if (!buffer(from, &bytes))
        return false;
    if (start + length > bytes.size())
        return refuse(where + " reaches past the end of its buffer.");
    *stride = step > 0 ? step : size;
    if (*stride < size)
        return refuse(where + " has no valid byteStride.");
    // Count is held to what a buffer can be before it multiplies, so none of
    // this can overflow.
    if (count < 1 || count > maxGltfBytes || offset > length || (count - 1) * *stride + size > length - offset)
        return refuse(where + " is too short for what is read from it.");
    // The buffer's bytes are kept in m_bufferData, or are the file's.
    *data = m_bufferData.constFind(from)->constData() + start + offset;
    return true;
}

bool Reader::accessor(int index, const char *type, const Accessor **out) {
    const QString where = QString("its accessor %1").arg(index);
    const QJsonObject entry = m_accessors[index].toObject();
    // Asked each time, as two uses of one accessor may want different types.
    if (entry.value("type").toString() != QLatin1StringView(type))
        return refuse(QString("%1 isn't a %2.").arg(where, QLatin1StringView(type)));
    if (auto found = m_accessorData.find(index); found != m_accessorData.end()) {
        *out = &found->second;
        return true;
    }
    const int parts = qstrcmp(type, "SCALAR") == 0 ? 1 : qstrcmp(type, "VEC2") == 0 ? 2 : qstrcmp(type, "VEC3") == 0 ? 3 : 16;
    Accessor read;
    qint64 component = 0, offset = 0;
    int from = -1;
    if (!whole(entry, "componentType", Float, &component, where) || !whole(entry, "count", UINT_MAX, &read.count, where)
        || !whole(entry, "byteOffset", maxGltfBytes, &offset, where, 0)
        || !place(entry, "bufferView", m_views, &from, where))
        return false;
    const qint64 size = qint64(componentBytes(component)) * parts;
    if (size == 0)
        return refuse(where + " has no valid componentType.");
    if (read.count < 1)
        return refuse(where + " has no valid count.");
    read.component = int(component);
    read.normalized = entry.value("normalized").toBool();
    if (from >= 0 && !view(from, offset, read.count, size, &read.data, &read.stride))
        return false;
    if (entry.contains("sparse")) {
        const QJsonObject sparse = entry.value("sparse").toObject();
        const QJsonObject indices = sparse.value("indices").toObject(), values = sparse.value("values").toObject();
        const QString inside = where + "'s sparse part";
        qint64 count = 0, indexType = 0, indexOffset = 0, valueOffset = 0, valueStride = 0;
        int indexView = -1, valueView = -1;
        Accessor places;
        if (!whole(sparse, "count", read.count, &count, inside) || !whole(indices, "componentType", Float, &indexType, inside)
            || !whole(indices, "byteOffset", maxGltfBytes, &indexOffset, inside, 0)
            || !whole(values, "byteOffset", maxGltfBytes, &valueOffset, inside, 0)
            || !place(indices, "bufferView", m_views, &indexView, inside)
            || !place(values, "bufferView", m_views, &valueView, inside))
            return false;
        if (indexView < 0 || valueView < 0
            || (indexType != UnsignedByte && indexType != UnsignedShort && indexType != UnsignedInt))
            return refuse(inside + " can't be read.");
        places.component = int(indexType);
        const char *data = nullptr;
        if (!view(indexView, indexOffset, count, componentBytes(indexType), &places.data, &places.stride)
            || !view(valueView, valueOffset, count, size, &data, &valueStride) || !spend(count))
            return false;
        read.sparse.reserve(count);
        for (qint64 i = 0; i < count; ++i) {
            const quint32 at = places.index(i);
            if (at >= read.count)
                return refuse(inside + " names an element it doesn't have.");
            read.sparse.insert(at, data + i * valueStride);
        }
    }
    *out = &m_accessorData.emplace(index, std::move(read)).first->second;
    return true;
}

// Whether an accessor's bytes are only there compressed by meshopt: its
// buffer view says so, and the plain buffer beside it is a stand-in.
bool Reader::isCompressed(int accessor) const {
    const double at = m_accessors[accessor].toObject().value("bufferView").toDouble(-1);
    if (!(at >= 0 && at < double(m_views.size())))
        return false;
    const QJsonObject view = m_views[qsizetype(at)].toObject();
    for (const char *name : {"EXT_meshopt_compression", "KHR_meshopt_compression"}) {
        if (!view.value("extensions").toObject().contains(QLatin1StringView(name)))
            continue;
        const double from = view.value("buffer").toDouble(-1);
        if (!(from >= 0 && from < double(m_buffers.size())))
            return false;
        const QJsonObject buffer = m_buffers[qsizetype(from)].toObject();
        const bool standIn = buffer.value("extensions").toObject().value(QLatin1StringView(name)).toObject().value("fallback").toBool();
        return standIn || (!buffer.contains("uri") && (from != 0 || !m_hasBin));
    }
    return false;
}

// One primitive's triangles as numbers of its positions, wound the same way.
// None, and positions null, for one that has no surface or can't be read.
bool Reader::readPrimitive(const QJsonObject &primitive, const QString &where, QVector<std::array<quint32, 3>> *triangles,
                           const Accessor **positions) {
    *positions = nullptr;
    qint64 mode = 4;
    if (!whole(primitive, "mode", 6, &mode, where, 4))
        return false;
    if (mode < 4) {
        m_left.lines = true;
        return true;
    }
    const QJsonObject attributes = primitive.value("attributes").toObject();
    int positionsAt = -1, indicesAt = -1;
    if (!place(attributes, "POSITION", m_accessors, &positionsAt, where)
        || !place(primitive, "indices", m_accessors, &indicesAt, where))
        return false;
    if (positionsAt < 0)
        return true;
    // Draco keeps the shape in a buffer view of its own, and the accessors
    // then name none, unless the file has the plain shape as well.
    if ((primitive.value("extensions").toObject().contains("KHR_draco_mesh_compression")
         && !m_accessors[positionsAt].toObject().contains("bufferView"))
        || isCompressed(positionsAt) || (indicesAt >= 0 && isCompressed(indicesAt))) {
        m_left.compressed = true;
        return true;
    }
    m_left.colors = m_left.colors || attributes.contains("COLOR_0");
    m_left.morphs = m_left.morphs || !primitive.value("targets").toArray().isEmpty();

    const Accessor *corners = nullptr;
    if (!accessor(positionsAt, "VEC3", positions) || (indicesAt >= 0 && !accessor(indicesAt, "SCALAR", &corners)))
        return false;
    if (corners && corners->component != UnsignedByte && corners->component != UnsignedShort
        && corners->component != UnsignedInt)
        return refuse(QString("%1's indices aren't whole numbers.").arg(where));
    if ((*positions)->component == UnsignedInt)
        return refuse(QString("%1's positions aren't of a type glTF allows.").arg(where));

    const qint64 count = corners ? corners->count : (*positions)->count;
    const qint64 faces = mode == 4 ? count / 3 : std::max<qint64>(0, count - 2);
    m_facesRead += faces;
    if (m_facesRead > maxGltfFaces)
        return tooManyFaces();
    if (faces == 0)
        return true;
    if (!spend(count))
        return false;
    const qint64 limit = (*positions)->count;
    bool outside = false;
    auto corner = [&](qint64 i) {
        const quint32 at = corners ? corners->index(i) : quint32(i);
        outside = outside || at >= limit;
        return at;
    };
    triangles->reserve(faces);
    for (qint64 i = 0; i < faces; ++i) {
        std::array<quint32, 3> triangle;
        if (mode == 4)
            triangle = {corner(3 * i), corner(3 * i + 1), corner(3 * i + 2)};
        else if (mode == 5) // Every other one of a strip is wound the other way.
            triangle = {corner(i), corner(i + 1 + i % 2), corner(i + 2 - i % 2)};
        else
            triangle = {corner(i + 1), corner(i + 2), corner(0)};
        // A strip goes from one piece to the next by repeating a corner,
        // which is no face at all.
        if (mode != 4 && (triangle[0] == triangle[1] || triangle[1] == triangle[2] || triangle[2] == triangle[0]))
            continue;
        *triangles << triangle;
    }
    if (outside)
        return refuse(QString("%1 names a vertex it doesn't have.").arg(where));
    return true;
}

// One set of a primitive's texture coordinates, or null when it has none.
// Ones that can't be read are gone without: the shape is still worth having.
const Accessor *Reader::textureCoordinatesOf(const QJsonObject &primitive, int set) {
    const SceneError before = error;
    const Accessor *uvs = nullptr;
    int at = -1;
    const QByteArray name = "TEXCOORD_" + QByteArray::number(set);
    if (!place(primitive.value("attributes").toObject(), name.constData(), m_accessors, &at, "its texture coordinates")
        || (at >= 0 && !isCompressed(at) && !accessor(at, "VEC2", &uvs))) {
        error = before;
        return nullptr;
    }
    return uvs;
}

bool Reader::readMesh(int index, const QVector<Part> **out) {
    if (auto found = m_meshData.find(index); found != m_meshData.end()) {
        *out = &found->second;
        return true;
    }
    const QJsonArray primitives = m_meshes[index].toObject().value("primitives").toArray();
    m_primitives += primitives.size();
    if (m_primitives > maxPrimitives)
        return refuse(QString("its meshes have more than %1 parts, more than Omablend imports.").arg(maxPrimitives));
    QVector<int> materials;
    for (int p = 0; p < primitives.size(); ++p) {
        int material = -1;
        if (!place(primitives[p].toObject(), "material", m_materials, &material, QString("its mesh %1").arg(index)))
            return false;
        materials << material;
    }
    // Primitives all of one material are one shape, cut up for the GPU.
    const bool together = std::all_of(materials.cbegin(), materials.cend(), [&](int m) { return m == materials.first(); });

    QVector<Part> parts;
    QHash<Spot, int> vertexAt;
    Part part;
    auto finish = [&] {
        if (part.hasUv && !part.mesh.isEmpty())
            part.mesh.attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, part.uv};
        // A corner only of faces left out belongs to none.
        part.mesh = withoutUnusedVertices(part.mesh);
        if (!part.mesh.isEmpty())
            parts << part;
        part = Part();
        vertexAt.clear();
    };
    for (int p = 0; p < primitives.size(); ++p) {
        const QString where = QString("its mesh %1").arg(index);
        QVector<std::array<quint32, 3>> triangles;
        const Accessor *positions = nullptr;
        if (!readPrimitive(primitives[p].toObject(), where, &triangles, &positions))
            return false;
        const Laying laying = surface(materials[p]).laying;
        const Accessor *uvs = positions ? textureCoordinatesOf(primitives[p].toObject(), laying.set) : nullptr;
        if (uvs && uvs->count < positions->count)
            uvs = nullptr;
        part.hasUv = part.hasUv || uvs;
        QHash<quint32, int> vertexOf;
        for (const std::array<quint32, 3> &triangle : std::as_const(triangles)) {
            QVector<int> face;
            face.reserve(3);
            for (quint32 corner : triangle) {
                auto known = vertexOf.constFind(corner);
                if (known == vertexOf.constEnd()) {
                    const double x = positions->part(corner, 0), y = positions->part(corner, 1), z = positions->part(corner, 2);
                    if (!(std::abs(x) <= farthest && std::abs(y) <= farthest && std::abs(z) <= farthest))
                        return refuse(QString("%1 has a vertex that isn't three numbers.").arg(where));
                    // Adding zero makes -0 the same place as 0.
                    const Spot spot{float(x) + 0.0f, float(y) + 0.0f, float(z) + 0.0f};
                    auto at = vertexAt.constFind(spot);
                    if (at == vertexAt.constEnd()) {
                        at = vertexAt.insert(spot, int(part.mesh.vertices.size()));
                        part.mesh.vertices << QVector3D(spot.x, spot.y, spot.z);
                    }
                    known = vertexOf.insert(corner, *at);
                }
                face << *known;
            }
            if (face[0] == face[1] || face[1] == face[2] || face[2] == face[0]) {
                ++droppedFaces;
                continue;
            }
            part.mesh.faces << face;
            for (quint32 corner : triangle) {
                // glTF's V runs down the image, and ours up it.
                double u = uvs ? uvs->part(corner, 0) : 0, v = uvs ? uvs->part(corner, 1) : 0;
                if (uvs)
                    laying.lay(&u, &v);
                const bool fine = std::abs(u) <= farthest && std::abs(v) <= farthest;
                part.uv << (fine && uvs ? float(u) : 0) << (fine && uvs ? float(1 - v) : 0);
                const auto beyond = [](double at) { return at < -0.001 || at > 1.001; };
                m_left.edges = m_left.edges || (!laying.repeats[0] && beyond(u)) || (!laying.repeats[1] && beyond(v));
            }
        }
        part.material = materials[p];
        if (!together)
            finish();
    }
    if (together)
        finish();
    *out = &m_meshData.emplace(index, parts).first->second;
    return true;
}

// The bytes of an image, wherever the file keeps them, or false with why, a
// clause.
bool Reader::imageBytes(int index, QByteArray *out, QString *why) {
    const QJsonObject entry = m_images[index].toObject();
    if (entry.contains("uri")) {
        const QString uri = entry.value("uri").toString();
        if (uri.startsWith("data:", Qt::CaseInsensitive)) {
            *why = "it can't be read";
            return dataUri(uri, out);
        }
        if (const auto found = m_imageFiles.constFind(index); found != m_imageFiles.constEnd()) {
            *out = *found;
            return true;
        }
        QString path;
        if (const QString wrong = besideFile(uri, &path); !wrong.isEmpty()) {
            *why = "it " + wrong;
            return false;
        }
        const QFileInfo info(path);
        QFile file(path);
        // As for a buffer: something that isn't a plain file might never end.
        if (!info.exists() || !info.isFile()) {
            *why = "it is missing";
            return false;
        }
        if (info.size() > m_limit - m_bytes) {
            *why = "it is too large";
            return false;
        }
        if (!file.open(QIODevice::ReadOnly)) {
            *why = "it can't be read";
            return false;
        }
        *out = file.read(m_limit - m_bytes);
        m_bytes += out->size();
        m_imageFiles.insert(index, *out);
        return true;
    }
    // A piece of a buffer. What is wrong with it is the image's trouble, and
    // not the shape's.
    const SceneError before = error;
    int at = -1;
    qint64 length = 0, stride = 0;
    const char *data = nullptr;
    const bool found = place(entry, "bufferView", m_views, &at, "it") && at >= 0
        && whole(m_views[at].toObject(), "byteLength", maxGltfBytes, &length, "it") && length > 0
        && view(at, 0, 1, length, &data, &stride);
    error = before;
    if (!found) {
        *why = "it isn't in the file";
        return false;
    }
    *out = QByteArray::fromRawData(data, length);
    return true;
}

// The image a material names and how it lies, or no bytes, once the reason is
// noted for leftOut(), when it can't be had.
QByteArray Reader::textureBytes(const QJsonObject &info, Laying *laying, QString *name) {
    const auto index = [](const QJsonValue &value, const QJsonArray &list) {
        const double at = value.toDouble(-1);
        return at >= 0 && at < double(list.size()) && at == std::floor(at) ? int(at) : -1;
    };
    const auto gone = [&](const QString &which, const QString &why) {
        const QString said = which + " (" + why + ")";
        if (m_left.textures.size() < mostNamed && !m_left.textures.contains(said))
            m_left.textures << said;
        return QByteArray();
    };
    const int texture = index(info.value("index"), m_textures);
    if (texture < 0)
        return gone("one the file names", "it isn't in the file");
    const QJsonObject entry = m_textures[texture].toObject(), others = entry.value("extensions").toObject();
    // A WebP is there beside a plain image for those that can't read it, or
    // alone.
    int image = index(entry.value("source"), m_images);
    if (image < 0)
        image = index(others.value("EXT_texture_webp").toObject().value("source"), m_images);
    if (image < 0)
        return gone(QString("texture %1").arg(texture),
                    others.contains("KHR_texture_basisu") ? "it is a KTX2, which Omablend doesn't read" : "it has no image");

    const QJsonObject source = m_images[image].toObject();
    const QString uri = source.value("uri").toString();
    *name = source.value("name").toString().trimmed();
    if (name->isEmpty() && !uri.startsWith("data:", Qt::CaseInsensitive))
        *name = QUrl::fromPercentEncoding(uri.toUtf8()).section('/', -1);
    const QString shown = name->isEmpty() ? QString("image %1").arg(image) : name->left(60);
    if (name->isEmpty())
        *name = QString("%1-%2").arg(m_info.completeBaseName()).arg(image + 1);
    QByteArray bytes;
    QString why;
    if (!imageBytes(image, &bytes, &why))
        return gone(shown, why);

    *laying = Laying();
    laying->set = std::clamp(info.value("texCoord").toInt(0), 0, 99);
    if (const QJsonObject moved = info.value("extensions").toObject().value("KHR_texture_transform").toObject(); !moved.isEmpty()) {
        std::array<double, 2> pair;
        if (readNumbers(moved.value("offset"), &pair))
            laying->offset[0] = pair[0], laying->offset[1] = pair[1];
        if (readNumbers(moved.value("scale"), &pair))
            laying->scale[0] = pair[0], laying->scale[1] = pair[1];
        if (const double turn = moved.value("rotation").toDouble(0); std::abs(turn) <= 1e6)
            laying->rotation = turn;
        laying->set = std::clamp(moved.value("texCoord").toInt(laying->set), 0, 99);
    }
    if (const int sampler = index(entry.value("sampler"), m_samplers); sampler >= 0) {
        constexpr int repeat = 10497;
        laying->repeats[0] = m_samplers[sampler].toObject().value("wrapS").toInt(repeat) == repeat;
        laying->repeats[1] = m_samplers[sampler].toObject().value("wrapT").toInt(repeat) == repeat;
    }
    return bytes;
}

// The material's images, as the texture Omablend has: a colour image, a
// normal map and a grey roughness map, all lying alike.
void Reader::readTextures(const QJsonObject &material, Surface *surface) {
    const QJsonObject pbr = material.value("pbrMetallicRoughness").toObject();
    SceneTexture texture;
    bool laid = false;
    // An image's bytes, once it is known that it lies as the others do.
    const auto bytesOf = [&](const QJsonObject &from, const char *key, QString *name) {
        const QJsonValue info = from.value(QLatin1StringView(key));
        if (!info.isObject())
            return QByteArray();
        Laying laying;
        const QByteArray bytes = textureBytes(info.toObject(), &laying, name);
        if (bytes.isEmpty())
            return bytes;
        if (laid && !laying.isLike(surface->laying)) {
            m_left.layings = true;
            return QByteArray();
        }
        if (!laid)
            surface->laying = laying;
        laid = true;
        return bytes;
    };
    // An image can turn out to be none only when it is looked into.
    const auto gone = [&](const QString &name, const QString &why) {
        const QString said = name.left(60) + " (" + why + ")";
        if (m_left.textures.size() < mostNamed && !m_left.textures.contains(said))
            m_left.textures << said;
    };

    QString name, why;
    if (const QByteArray bytes = bytesOf(pbr, "baseColorTexture", &name); !bytes.isEmpty()) {
        texture.image = images.add(name, bytes, &why);
        if (texture.image.isEmpty()) {
            gone(name, why);
        } else if (const QString alpha = material.value("alphaMode").toString(); alpha == "BLEND" || alpha == "MASK") {
            // Omablend draws an image solid. Leaves cut out of a square are
            // squares here, which is worth saying.
            const QImage pixels = images.pixels(bytes, &why);
            bool clear = false;
            if (pixels.hasAlphaChannel()) {
                const QImage image = pixels.convertToFormat(QImage::Format_ARGB32);
                for (int y = 0; y < image.height() && !clear; ++y) {
                    const QRgb *line = reinterpret_cast<const QRgb *>(image.constScanLine(y));
                    clear = std::any_of(line, line + image.width(), [](QRgb pixel) { return qAlpha(pixel) < 250; });
                }
            }
            m_left.cutouts = m_left.cutouts || clear;
        }
    }

    if (const QByteArray bytes = bytesOf(pbr, "metallicRoughnessTexture", &name); !bytes.isEmpty()) {
        const QImage pixels = images.pixels(bytes, &why);
        if (pixels.isNull()) {
            gone(name, why);
        } else {
            // Green is how rough it is, and blue how much of a metal, both
            // multiplied with the factors.
            const auto factor = [&](const char *key) { return std::clamp(pbr.value(QLatin1StringView(key)).toDouble(1), 0.0, 1.0); };
            const double metallic = factor("metallicFactor"), roughness = factor("roughnessFactor");
            const ChannelLook metal = lookAtChannel(pixels, 2), rough = lookAtChannel(pixels, 1);
            surface->material.metallic = float(metallic * metal.value);
            m_left.metal = m_left.metal || (metallic > 0 && !metal.even);
            surface->material.roughness = float(roughness * (rough.even ? rough.value : 1));
            if (!rough.even && roughness > 0) {
                const QString own = name.contains("rough", Qt::CaseInsensitive) ? name : name.section('.', 0, 0) + "-roughness";
                texture.roughness = images.add(own, greyOf(pixels, 1), &why);
                if (texture.roughness.isEmpty())
                    gone(name, why);
            }
        }
    }

    if (const QByteArray bytes = bytesOf(material, "normalTexture", &name); !bytes.isEmpty()) {
        const double strength = material.value("normalTexture").toObject().value("scale").toDouble(1);
        if (std::abs(strength - 1) < 0.01 || !(std::abs(strength) <= 100)) {
            texture.normal = images.add(name, bytes, &why);
        } else if (QImage image = images.pixels(bytes, &why); !image.isNull()) {
            // There is no strength to set here, so it is put into the map.
            image = image.convertToFormat(QImage::Format_RGB32);
            for (int y = 0; y < image.height(); ++y) {
                QRgb *line = reinterpret_cast<QRgb *>(image.scanLine(y));
                for (int x = 0; x < image.width(); ++x) {
                    const auto part = [](int value) { return value / 127.5 - 1; };
                    Vector n{part(qRed(line[x])) * strength, part(qGreen(line[x])) * strength, part(qBlue(line[x]))};
                    const double length = std::sqrt(dot(n, n));
                    n = length > 0 ? scaled(n, 1 / length) : Vector{0, 0, 1};
                    const auto held = [](double value) { return qRound((value + 1) * 127.5); };
                    line[x] = qRgb(held(n[0]), held(n[1]), held(n[2]));
                }
            }
            texture.normal = images.add(name.section('.', 0, 0) + "-normal", image, &why);
        }
        if (texture.normal.isEmpty())
            gone(name, why);
    }

    if (texture.image.isEmpty() && (!texture.normal.isEmpty() || !texture.roughness.isEmpty()))
        texture.image = images.white();
    if (!texture.image.isEmpty())
        surface->material.texture = texture;
}

const Surface &Reader::surface(int index) {
    if (auto found = m_surfaces.find(index); found != m_surfaces.end())
        return found->second;
    Surface out;
    if (index >= 0) {
        const QJsonObject entry = m_materials[index].toObject();
        const QJsonObject pbr = entry.value("pbrMetallicRoughness").toObject();
        out.given = true;
        out.name = entry.value("name").toString().trimmed();
        std::array<double, 4> base{1, 1, 1, 1};
        if (!readNumbers(pbr.value("baseColorFactor"), &base))
            base = {1, 1, 1, 1};
        const QString alpha = entry.value("alphaMode").toString();
        Vector color{std::clamp(base[0], 0.0, 1.0), std::clamp(base[1], 0.0, 1.0), std::clamp(base[2], 0.0, 1.0)};
        const double opacity = alpha == "BLEND" || alpha == "MASK" ? base[3] : 1;

        // glTF's own defaults are all metal and all rough, which is what a
        // file with an image for them writes, the image saying where. If that
        // image can't be read a factor of 1 says nothing, so the surface is
        // Omablend's plain one there rather than a chrome model.
        const bool mapped = pbr.contains("metallicRoughnessTexture");
        const double metallic = std::clamp(pbr.value("metallicFactor").toDouble(1), 0.0, 1.0);
        const double roughness = std::clamp(pbr.value("roughnessFactor").toDouble(1), 0.0, 1.0);
        out.material.metallic = mapped && metallic == 1 ? 0 : float(metallic);
        out.material.roughness = mapped && roughness == 1 ? SurfaceMaterial::defaultRoughness : float(roughness);

        const QJsonObject extensions = entry.value("extensions").toObject();
        out.material.transmission = float(std::clamp(
            extensions.value("KHR_materials_transmission").toObject().value("transmissionFactor").toDouble(0), 0.0, 1.0));
        out.material.ior = float(std::clamp(extensions.value("KHR_materials_ior").toObject().value("ior").toDouble(SurfaceMaterial::defaultIor),
                                            double(SurfaceMaterial::minIor), double(SurfaceMaterial::maxIor)));
        out.material.layers = gltfLayers(entry);

        // An object glows in its own colour. A glow of the colour's own hue
        // is so many times it; another hue takes the colour over when it is
        // the brighter of the two, as for a lamp that is black but for its
        // glow. With an image that says where it glows, the factor alone
        // would light up the whole model.
        Vector glow{0, 0, 0};
        if (!readNumbers(entry.value("emissiveFactor"), &glow) || entry.contains("emissiveTexture"))
            glow = {0, 0, 0};
        const double strength = entry.value("extensions").toObject().value("KHR_materials_emissive_strength").toObject()
                                    .value("emissiveStrength").toDouble(1);
        for (double &g : glow)
            g = std::clamp(g * strength, 0.0, double(SurfaceMaterial::maxEmission));
        const double brightest = *std::max_element(glow.cbegin(), glow.cend());
        if (brightest > 0) {
            const double own = *std::max_element(color.cbegin(), color.cend());
            const double times = own > 0 ? brightest / own : 0;
            bool sameHue = own > 0;
            for (int i = 0; i < 3; ++i)
                sameHue = sameHue && std::abs(glow[i] - times * color[i]) <= 0.01 * brightest;
            if (sameHue || brightest < own) {
                out.material.emission = float(std::min(times, double(SurfaceMaterial::maxEmission)));
            } else {
                color = scaled(glow, 1 / brightest);
                out.material.emission = float(brightest);
            }
        }
        out.color = colorOf(color, opacity);

        readTextures(entry, &out);
        const auto otherMaps = [&](const QJsonObject &object) {
            static const QStringList held{"baseColorTexture", "normalTexture", "metallicRoughnessTexture"};
            for (const QString &key : object.keys())
                if (key.endsWith("Texture") && !held.contains(key))
                    if (const QString kind = key.chopped(7).left(40); !m_left.maps.contains(kind) && m_left.maps.size() < 12)
                        m_left.maps << kind;
        };
        otherMaps(entry);
        for (const QJsonValue &extension : extensions)
            otherMaps(extension.toObject());
    }
    return m_surfaces.emplace(index, out).first->second;
}

// A node's own place, under its parent, and the signs of its scale.
bool Reader::local(const QJsonObject &node, const QString &where, Place *place, Vector *signs) {
    *place = Place();
    *signs = {1, 1, 1};
    if (node.contains("matrix")) {
        std::array<double, 16> m;
        if (!readNumbers(node.value("matrix"), &m))
            return refuse(where + " has no valid matrix.");
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c)
                place->m[r][c] = m[size_t(4 * c + r)];
            place->at[r] = m[size_t(12 + r)];
        }
        return true;
    }
    Vector move{0, 0, 0}, scale{1, 1, 1};
    std::array<double, 4> q{0, 0, 0, 1};
    if (node.contains("translation") && !readNumbers(node.value("translation"), &move))
        return refuse(where + " has no valid translation.");
    if (node.contains("scale") && !readNumbers(node.value("scale"), &scale))
        return refuse(where + " has no valid scale.");
    if (node.contains("rotation") && !readNumbers(node.value("rotation"), &q))
        return refuse(where + " has no valid rotation.");
    const double length = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (length > 0)
        for (double &part : q)
            part /= length;
    else
        q = {0, 0, 0, 1};
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    const double turn[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - w * z), 2 * (x * z + w * y)},
                               {2 * (x * y + w * z), 1 - 2 * (x * x + z * z), 2 * (y * z - w * x)},
                               {2 * (x * z - w * y), 2 * (y * z + w * x), 1 - 2 * (x * x + y * y)}};
    for (int r = 0; r < 3; ++r) {
        place->at[r] = move[size_t(r)];
        for (int c = 0; c < 3; ++c)
            place->m[r][c] = turn[r][c] * scale[size_t(c)];
    }
    *signs = scale;
    return true;
}

// Puts every node under the ones given in the world, and order in the order
// they are met. glTF's nodes make trees, so meeting one twice is a loop or a
// node with two parents.
bool Reader::placeNodes(QVector<int> *order) {
    struct Waiting {
        int node;
        int parent;
    };
    QVector<Waiting> waiting;
    for (auto it = order->crbegin(); it != order->crend(); ++it)
        waiting << Waiting{*it, -1};
    order->clear();
    while (!waiting.isEmpty()) {
        const Waiting next = waiting.takeLast();
        const QString where = QString("its node %1").arg(next.node);
        if (m_places.contains(next.node))
            return refuse(where + " is reached twice, in a loop or from two parents.");
        const QJsonObject node = m_nodes[next.node].toObject();
        Place own;
        Vector signs;
        if (!local(node, where, &own, &signs))
            return false;
        if (next.parent >= 0)
            own = m_places.value(next.parent) * own;
        if (!own.isWithinReach())
            return refuse(where + " is too far away or too large.");
        m_places.insert(next.node, own);
        m_signs.insert(next.node, signs);
        *order << next.node;
        const QJsonArray children = node.value("children").toArray();
        for (qsizetype i = children.size() - 1; i >= 0; --i) {
            const double child = children[i].toDouble(-1);
            if (!(child >= 0 && child < double(m_nodes.size())) || child != std::floor(child))
                return refuse(where + " names a child it doesn't have.");
            waiting << Waiting{int(child), next.node};
        }
    }
    return true;
}

// Where a skin's first joint holds the mesh. glTF places a skinned mesh by
// its joints alone, never by its own node, so a figure a hundred times too
// large under a small skeleton comes in at the size it shows.
bool Reader::skinPlace(int skin, Place *out) {
    const QJsonObject entry = m_skins[skin].toObject();
    const QString where = QString("its skin %1").arg(skin);
    const double joint = entry.value("joints").toArray().at(0).toDouble(-1);
    int inverse = -1;
    if (!(joint >= 0 && joint < double(m_nodes.size())))
        return refuse(where + " names a joint it doesn't have.");
    if (!place(entry, "inverseBindMatrices", m_accessors, &inverse, where))
        return false;
    // Joints outside the scene hold nothing.
    if (!m_places.contains(int(joint)))
        return true;
    Place bind;
    if (inverse >= 0 && !isCompressed(inverse)) {
        const Accessor *matrices = nullptr;
        if (!accessor(inverse, "MAT4", &matrices))
            return false;
        if (matrices->component != Float)
            return refuse(where + " has no valid inverseBindMatrices.");
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c)
                bind.m[r][c] = matrices->part(0, 4 * c + r);
            bind.at[r] = matrices->part(0, 12 + r);
        }
    }
    const Place held = m_places.value(int(joint)) * bind;
    if (!held.isWithinReach())
        return refuse(where + " is too far away or too large.");
    *out = held;
    return true;
}

bool Reader::addMesh(int index, const QString &where) {
    const QJsonObject node = m_nodes[index].toObject();
    int mesh = -1, skin = -1;
    if (!place(node, "mesh", m_meshes, &mesh, where) || !place(node, "skin", m_skins, &skin, where))
        return false;
    Place at = m_places.value(index);
    if (skin >= 0) {
        m_left.skins = true;
        if (!skinPlace(skin, &at))
            return false;
    }
    const QVector<Part> *parts = nullptr;
    if (!readMesh(mesh, &parts))
        return false;
    QString name = node.value("name").toString().trimmed();
    if (name.isEmpty())
        name = m_meshes[mesh].toObject().value("name").toString().trimmed();
    if (name.isEmpty())
        name = m_info.completeBaseName();
    if (name.isEmpty())
        name = QStringLiteral("Mesh");

    QVector3D rotation, scale(1, 1, 1);
    const bool whole = split(at, skin >= 0 ? Vector{1, 1, 1} : m_signs.value(index), &rotation, &scale);
    for (int p = 0; p < parts->size(); ++p) {
        const Part &part = parts->at(p);
        m_facesPlaced += part.mesh.faces.size();
        if (m_facesPlaced > maxGltfFaces)
            return tooManyFaces();
        SceneObject object;
        object.kind = importedKind;
        object.name = name;
        object.position = positionOf(at);
        object.mesh = part.mesh;
        if (whole) {
            object.rotation = rotation;
            object.scale = scale;
        } else {
            object.mesh = baked(part.mesh, at);
        }
        for (const QVector3D &v : std::as_const(object.mesh.vertices))
            if (!whole && !(std::abs(v.x()) <= farthest && std::abs(v.y()) <= farthest && std::abs(v.z()) <= farthest))
                return refuse(where + " is too far away or too large.");
        const Surface &look = surface(part.material);
        if (look.given) {
            object.color = look.color;
            object.material = look.material;
            // With nothing to say where it lies, an image would be laid by
            // the shape, which is nothing like what the file shows.
            if (look.material.texture.isSet() && !ownTextureCoordinates(object.mesh)) {
                object.material.texture = SceneTexture();
                m_left.unlaid = true;
            }
        }
        if (parts->size() > 1)
            object.name += " " + (look.name.isEmpty() ? QString::number(p + 1) : look.name);
        objects << object;
        if (objects.size() > maxGltfObjects)
            return refuse(QString("it has more than %1 objects, more than Omablend imports.").arg(maxGltfObjects));
    }
    return true;
}

bool Reader::addCamera(const QJsonObject &camera, const QString &name, const Place &place) {
    if (camera.value("type").toString() != "perspective") {
        m_left.orthographic = true;
        return true;
    }
    SceneObject object;
    object.kind = cameraKind;
    object.name = !name.isEmpty() ? name : camera.value("name").toString().trimmed();
    if (object.name.isEmpty())
        object.name = QStringLiteral("Camera");
    object.position = positionOf(place);
    object.rotation = facing(place);
    const double fov = camera.value("perspective").toObject().value("yfov").toDouble(NAN);
    if (std::isfinite(fov))
        object.fieldOfView = std::clamp(float(std::round(qRadiansToDegrees(fov) * 1e4) / 1e4), minFieldOfView, maxFieldOfView);
    objects << object;
    return true;
}

void Reader::addLight(const QJsonObject &light, const QString &name, const Place &place) {
    const QString type = light.value("type").toString();
    const QString kind = type == "directional" ? "sun" : type;
    if (!isLightKind(kind) || type == "sun")
        return;
    SceneObject object;
    object.kind = kind;
    object.name = !name.isEmpty() ? name : light.value("name").toString().trimmed();
    if (object.name.isEmpty())
        object.name = kind.left(1).toUpper() + kind.mid(1);
    object.position = positionOf(place);
    object.rotation = facing(place);
    Vector color{1, 1, 1};
    if (!readNumbers(light.value("color"), &color))
        color = {1, 1, 1};
    object.color = colorOf(color);
    if (kind == "spot") {
        // glTF's is from the middle to the edge, the scene's edge to edge.
        const double half = light.value("spot").toObject().value("outerConeAngle").toDouble(M_PI / 4);
        object.spotAngle = std::clamp(float(std::round(qRadiansToDegrees(half) * 2e4) / 1e4), minSpotAngle, maxSpotAngle);
    }
    const double intensity = light.value("intensity").toDouble(1);
    m_intensities << QPair<int, double>{int(objects.size()), std::clamp(intensity, 0.0, farthest)};
    objects << object;
}

void Reader::balanceLights() {
    QHash<QString, double> brightest;
    for (const auto &[row, intensity] : std::as_const(m_intensities)) {
        double &most = brightest[objects[row].kind];
        most = std::max(most, intensity);
    }
    for (const auto &[row, intensity] : std::as_const(m_intensities)) {
        SceneObject &light = objects[row];
        const double most = brightest.value(light.kind);
        light.strength = most > 0 ? float(initialStrength(light.kind) * intensity / most) : 0;
    }
}

QStringList Reader::leftOut() const {
    QStringList out;
    if (m_left.compressed)
        out << "Meshes compressed with Draco or meshopt were left out; export the file without compression to bring them in.";
    if (m_left.lines)
        out << "Points and lines were left out.";
    if (!m_left.textures.isEmpty())
        out << QString("Textures that can't be read were left out: %1.")
                   .arg(m_left.textures.mid(0, 5).join(", ")
                        + (m_left.textures.size() > 5 ? QString(" and %1%2 more").arg(m_left.textures.size() - 5).arg(m_left.textures.size() < mostNamed ? "" : " or") : QString()));
    if (!m_left.maps.isEmpty())
        out << QString("Images for what Omablend has no map of were left out: %1.").arg(m_left.maps.join(", "));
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
    if (m_left.skins)
        out << "Skins were left out; skinned meshes stand unbent.";
    if (m_left.morphs)
        out << "Morph targets were left out; shapes are as they are without them.";
    if (m_left.animation)
        out << "Animation was left out; everything stands where the file has it at rest.";
    if (m_left.orthographic)
        out << "Orthographic cameras were left out.";
    if (!m_intensities.isEmpty())
        out << "Lights were given Omablend's own strengths, in the file's proportions.";
    if (!m_left.extensions.isEmpty())
        out << QString("The file needs %1, which Omablend doesn't read, so something may be missing.")
                   .arg(m_left.extensions.join(", "));
    return out;
}
} // namespace

bool isGltfPath(const QString &path) {
    return path.endsWith(".glb", Qt::CaseInsensitive) || path.endsWith(".gltf", Qt::CaseInsensitive);
}

bool readGltf(const QString &path, ObjImport *result, SceneError *error, QStringList *leftOut, qint64 limit) {
    *result = ObjImport();
    const QString name = QFileInfo(path).fileName();
    result->file = name.isEmpty() ? path : name;
    if (leftOut)
        leftOut->clear();
    Reader reader(path, limit);
    const bool ok = reader.read(path);
    if (ok) {
        result->objects = reader.objects;
        result->droppedFaces = reader.droppedFaces;
        result->images = reader.images.images;
        if (leftOut)
            *leftOut = reader.leftOut();
    } else {
        result->error = {reader.error.kind, QStringList{result->file} + reader.error.args};
    }
    if (error)
        *error = result->error;
    return ok;
}
