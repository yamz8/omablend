#include "gltfimport.h"

#include "attributes.h"
#include "bones.h"
#include "gltflayers.h"
#include "gltfstage.h"
#include "importimages.h"
#include "importmotion.h"
#include "importparts.h"
#include "sceneindex.h"
#include "skin.h"
#include "texcoords.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QMatrix4x4>
#include <QQuaternion>
#include <QScopeGuard>
#include <QSet>
#include <QUrl>
#include <QtEndian>
#include <QtMath>
#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "lights.h"
#include "meshedit.h"
#include "picking.h"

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
// Of the weights of one mesh, a number for each point and joint that holds any.
constexpr qint64 maxHeld = 64ll * 1024 * 1024;
// Of all moving nodes together, how many times each is worked out.
constexpr qint64 maxPlacings = 2 * 1000 * 1000;
// And of all shapes that change, how many weights: fifteen faces of fifty shapes
// for as long as a track can be.
constexpr qint64 maxWeighings = 8 * 1000 * 1000;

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

// Corners at the same place are one vertex. Compared as they are in the
// file: a vertex split for its normals is written with the same bytes.
struct Spot {
    float x, y, z;
    // Where its shapes take it: the two lips of a shut mouth are in one place, and
    // not one point.
    QVector<QVector3D> moves = {};
    bool operator==(const Spot &other) const { return x == other.x && y == other.y && z == other.z && moves == other.moves; }
};
size_t qHash(const Spot &spot, size_t seed = 0) {
    size_t hash = qHashMulti(seed, spot.x, spot.y, spot.z);
    for (const QVector3D &move : spot.moves)
        hash = qHashMulti(hash, move.x() + 0.0f, move.y() + 0.0f, move.z() + 0.0f);
    return hash;
}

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
    bool isPart = false; // Marked by our own export as a part's.
};

// A mesh as an object is made of it, with its shape, its materials and no
// place yet, and no faces when none of it could be read.
struct Model {
    SceneObject object;
    // The joints that hold any of it, by their place in the skin; the weights of
    // each are in an attribute named for that number until a skin says what it is.
    QVector<int> joints;
    bool crowded = false; // It has more materials than an object may.
};

class Reader {
public:
    Reader(const QString &path, qint64 limit) : m_info(path), m_limit(limit) {}

    bool read(const QString &path);
    QVector<SceneObject> objects;
    std::optional<Timing> timing; // Of its motion, where it has any.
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
    bool readMesh(int index, const Model **out);
    const Surface &surface(int index);
    bool local(const QJsonObject &node, const QString &where, Place *place, Vector *signs);
    bool spreadInstances();
    bool placeNodes(QVector<int> *order);
    bool skinPlace(int skin, Place *place);
    const Accessor *cornersOf(const QJsonObject &attributes, const QString &key, qint64 count);
    bool findBones(const QVector<int> &order);
    void addBone(int index, const QString &name);
    bool addMesh(int node, const QString &where);
    bool readMotion(const QVector<int> &order, const QVector<int> &nodeOf);
    bool addCamera(const QJsonObject &camera, const QString &name, const Place &place);
    void addLight(const QJsonObject &light, const QString &name, const Place &place);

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
        m_textures, m_images, m_samplers, m_animations;
    QHash<int, QByteArray> m_bufferData;
    QHash<int, QByteArray> m_imageFiles; // Images from files beside this one.
    // These hand out their entries, which adding another never moves.
    std::unordered_map<int, Accessor> m_accessorData;
    std::unordered_map<int, Model> m_meshData;
    std::unordered_map<int, Surface> m_surfaces;
    QHash<int, Place> m_places; // Where each node reached is in the world.
    QHash<int, Vector> m_signs;
    // The bone each joint becomes: as it stood when the mesh was bound to it.
    struct Joint {
        QString key, name;
        QVector3D position, rotation;
        float length = 1;
        Place bound;
    };
    QHash<int, Joint> m_joints;
    QVector<QPair<int, double>> m_intensities; // A light's row, and its strength in the file.

    struct {
        // Those that couldn't be read, and why: only so many, as a file may
        // name any number and each is looked for among the rest.
        QStringList textures;
        QStringList maps;     // Kinds of image a surface here has none of.
        QStringList crowded;  // Objects with more materials than they may have.
        bool metal = false, cutouts = false, layings = false, unlaid = false, edges = false;
        bool colors = false, skins = false, weights = false, morphs = false, motion = false, longMotion = false, compressed = false,
             lines = false, orthographic = false;
        QStringList extensions, clips;
        QString clip; // The motion taken, where there were others.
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
    m_animations = root.value("animations").toArray();
    // An extension the file can't do without that isn't one of those read
    // here, or only about looks or motion, is said.
    for (const QJsonValue &value : root.value("extensionsRequired").toArray()) {
        const QString name = value.toString();
        static const QStringList known{"KHR_lights_punctual", "KHR_mesh_quantization", "KHR_draco_mesh_compression",
                                       "EXT_meshopt_compression", "KHR_meshopt_compression", "KHR_animation_pointer", "EXT_mesh_gpu_instancing"};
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
    if (!spreadInstances())
        return false;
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

    if (!findBones(order))
        return false;
    QHash<int, int> firstOf; // The first object each node with any became.
    QVector<int> nodeOf;     // And each object's node.
    for (int index : std::as_const(order)) {
        const qsizetype had = objects.size();
        const auto told = qScopeGuard([&] {
            if (objects.size() > had)
                firstOf.insert(index, int(had));
            nodeOf.resize(objects.size(), index);
        });
        const QJsonObject node = m_nodes[index].toObject();
        const QString where = QString("its node %1").arg(index);
        const QString name = node.value("name").toString().trimmed();
        if (m_joints.contains(index))
            addBone(index, name);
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
    balanceLights(&objects, m_intensities);
    // Each hangs from the nearest above it in the file that became an object,
    // by its row counted from 1.
    QHash<int, int> above;
    for (int index : std::as_const(order))
        for (const QJsonValue &child : m_nodes[index].toObject().value("children").toArray())
            above.insert(child.toInt(-1), index);
    for (qsizetype row = 0; row < objects.size(); ++row) {
        // What a joint shows itself hangs from its bone.
        if (m_joints.contains(nodeOf[row]) && row != firstOf.value(nodeOf[row])) {
            objects[row].parent = firstOf.value(nodeOf[row]) + 1;
            continue;
        }
        int up = above.value(nodeOf[row], -1);
        for (qsizetype steps = 0; up >= 0 && !firstOf.contains(up) && steps <= order.size(); ++steps)
            up = above.value(up, -1);
        if (up >= 0 && firstOf.contains(up))
            objects[row].parent = firstOf.value(up) + 1;
    }
    return readMotion(order, nodeOf);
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
    const int parts = qstrcmp(type, "SCALAR") == 0 ? 1 : qstrcmp(type, "VEC2") == 0 ? 2 : qstrcmp(type, "VEC3") == 0 ? 3 : qstrcmp(type, "VEC4") == 0 ? 4 : 16;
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

// The four numbers each corner has of a joint or a weight, or null where there are
// none that fit.
const Accessor *Reader::cornersOf(const QJsonObject &attributes, const QString &key, qint64 count) {
    const double at = attributes.value(key).toDouble(-1);
    if (!(at >= 0 && at < double(m_accessors.size())) || isCompressed(int(at)))
        return nullptr;
    const SceneError before = error;
    const Accessor *found = nullptr;
    if (!accessor(int(at), "VEC4", &found) || found->count < count) {
        error = before;
        return nullptr;
    }
    return found;
}

bool Reader::readMesh(int index, const Model **out) {
    if (auto found = m_meshData.find(index); found != m_meshData.end()) {
        *out = &found->second;
        return true;
    }
    const QJsonArray primitives = m_meshes[index].toObject().value("primitives").toArray();
    m_primitives += primitives.size();
    if (m_primitives > maxPrimitives)
        return refuse(QString("its meshes have more than %1 parts, more than Omablend imports.").arg(maxPrimitives));
    // The primitives are one shape, cut up by their materials and for the GPU:
    // a corner of one is the same as that of another in the same place.
    Model model;
    PolyMesh &mesh = model.object.mesh;
    QHash<Spot, int> vertexAt;
    // Texture coordinates for each corner so far, and whether the file gave
    // any of them.
    QVector<float> uv;
    bool hasUv = false;
    // Its other shapes: how far each vertex goes, shape by shape.
    qsizetype shapes = 0;
    for (const QJsonValue &primitive : primitives)
        shapes = std::max(shapes, primitive.toObject().value("targets").toArray().size());
    if (shapes > maxShapeKeys) {
        m_left.morphs = true;
        shapes = maxShapeKeys;
    }
    QVector<QVector<QVector3D>> moves(shapes);
    QVector<QVector<QPair<int, float>>> held; // What holds each vertex, for a skin.
    // The materials in the order they are met, whether the file says where the
    // images of each lie, and which of them each face has.
    QVector<int> materials, ofFaces;
    QVector<bool> laid;
    QHash<int, int> lookOf;
    for (int p = 0; p < primitives.size(); ++p) {
        const QString where = QString("its mesh %1").arg(index);
        QVector<std::array<quint32, 3>> triangles;
        const Accessor *positions = nullptr;
        if (!readPrimitive(primitives[p].toObject(), where, &triangles, &positions))
            return false;
        int material = -1;
        if (!place(primitives[p].toObject(), "material", m_materials, &material, where))
            return false;
        const Laying laying = surface(material).laying;
        const Accessor *uvs = positions ? textureCoordinatesOf(primitives[p].toObject(), laying.set) : nullptr;
        if (uvs && uvs->count < positions->count)
            uvs = nullptr;
        hasUv = hasUv || uvs;
        if (!triangles.isEmpty() && !lookOf.contains(material)) {
            lookOf.insert(material, int(materials.size()));
            materials << material;
            laid << false;
        }
        const int look = lookOf.value(material);
        if (!triangles.isEmpty())
            laid[look] = laid[look] || uvs;
        QVector<QPair<const Accessor *, const Accessor *>> holds;
        const QJsonObject corners = primitives[p].toObject().value("attributes").toObject();
        for (int set = 0; positions && set < 4 && corners.contains(QString("JOINTS_%1").arg(set)); ++set) {
            const Accessor *joints = cornersOf(corners, QString("JOINTS_%1").arg(set), positions->count);
            const Accessor *weights = cornersOf(corners, QString("WEIGHTS_%1").arg(set), positions->count);
            if (joints && weights)
                holds << qMakePair(joints, weights);
            else
                m_left.weights = true;
        }
        QVector<const Accessor *> targets;
        const QJsonArray named = primitives[p].toObject().value("targets").toArray();
        for (qsizetype s = 0; positions && s < shapes; ++s) {
            const double at = named.at(s).toObject().value("POSITION").toDouble(-1);
            const Accessor *far = nullptr;
            if (at >= 0 && at < double(m_accessors.size()) && !isCompressed(int(at))) {
                const SceneError before = error;
                if (!accessor(int(at), "VEC3", &far) || far->count < positions->count || far->component == UnsignedInt) {
                    error = before;
                    far = nullptr;
                }
            }
            m_left.morphs = m_left.morphs || (!far && named.at(s).toObject().contains("POSITION"));
            targets << far;
        }
        // Any number of shapes can name the same few numbers.
        if (qint64(shapes) * (mesh.vertices.size() + (positions ? std::min<qint64>(positions->count, 3 * triangles.size()) : 0)) > maxHeld)
            return refuse(QString("its mesh %1 has too many morph targets for its size.").arg(index));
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
                    Spot spot{float(x) + 0.0f, float(y) + 0.0f, float(z) + 0.0f};
                    spot.moves.reserve(targets.size());
                    for (const Accessor *target : std::as_const(targets)) {
                        QVector3D move;
                        for (int axis = 0; target && axis < 3; ++axis)
                            if (const double far = target->part(corner, axis); std::abs(far) <= farthest)
                                move[axis] = float(far);
                        spot.moves << move;
                    }
                    auto at = vertexAt.constFind(spot);
                    if (at == vertexAt.constEnd()) {
                        at = vertexAt.insert(spot, int(mesh.vertices.size()));
                        mesh.vertices << QVector3D(spot.x, spot.y, spot.z);
                        for (qsizetype s = 0; s < shapes; ++s)
                            moves[s] << spot.moves.value(s);
                        for (const auto &[joints, weights] : std::as_const(holds))
                            for (int c = 0; c < 4; ++c)
                                if (const double weight = weights->part(corner, c), joint = joints->part(corner, c);
                                    weight > 0 && weight <= farthest && joint >= 0 && joint < maxNodes) {
                                    held.resize(mesh.vertices.size());
                                    held.last() << qMakePair(int(joint), float(weight));
                                }
                    }
                    known = vertexOf.insert(corner, *at);
                }
                face << *known;
            }
            if (face[0] == face[1] || face[1] == face[2] || face[2] == face[0]) {
                ++droppedFaces;
                continue;
            }
            mesh.faces << face;
            ofFaces << look;
            for (quint32 corner : triangle) {
                // glTF's V runs down the image, and ours up it.
                double u = uvs ? uvs->part(corner, 0) : 0, v = uvs ? uvs->part(corner, 1) : 0;
                if (uvs)
                    laying.lay(&u, &v);
                const bool fine = std::abs(u) <= farthest && std::abs(v) <= farthest;
                uv << (fine && uvs ? float(u) : 0) << (fine && uvs ? float(1 - v) : 0);
                const auto beyond = [](double at) { return at < -0.001 || at > 1.001; };
                m_left.edges = m_left.edges || (!laying.repeats[0] && beyond(u)) || (!laying.repeats[1] && beyond(v));
            }
        }
    }
    if (hasUv && !mesh.isEmpty())
        mesh.attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, uv};
    if (!held.isEmpty()) {
        held.resize(mesh.vertices.size());
        QMap<int, QVector<float>> ofJoint;
        for (qsizetype vertex = 0; vertex < held.size(); ++vertex)
            for (const auto &[joint, weight] : std::as_const(held[vertex])) {
                QVector<float> &values = ofJoint[joint];
                if (values.isEmpty()) {
                    // A number for each point and joint: a few thousand of both is more
                    // than any figure has, and all that memory holds.
                    if (qint64(ofJoint.size()) * held.size() > maxHeld)
                        return refuse(QString("its mesh %1 is held by too many joints.").arg(index));
                    values.fill(0, held.size());
                }
                values[vertex] += weight;
            }
        for (auto it = ofJoint.cbegin(); it != ofJoint.cend(); ++it) {
            model.joints << it.key();
            mesh.attributes << Attribute{weightPrefix + QString::number(it.key()), AttributeOn::Point, AttributeType::Number, it.value()};
        }
    }
    const QJsonArray called = m_meshes[index].toObject().value("extras").toObject().value("targetNames").toArray();
    for (qsizetype s = 0; s < shapes; ++s) {
        QString name = called.at(s).toString().trimmed().left(maxShapeName - 10);
        if (!isShapeName(name))
            name = QString("Shape %1").arg(s + 1);
        const QString first = name;
        for (int i = 2; shapeNamed(mesh, name); ++i)
            name = QString("%1 %2").arg(first).arg(i);
        mesh.shapes << shapeKeyOf(name, moves[s]);
        moves[s].clear();
    }
    // A corner only of faces left out belongs to none.
    mesh = withoutUnusedVertices(mesh);
    if (!mesh.isEmpty()) {
        QVector<ImportedLook> looks;
        int own = -1;
        for (int i = 0; i < materials.size(); ++i) {
            const Surface &from = surface(materials[i]);
            ImportedLook look;
            look.name = from.name;
            if (from.given) {
                look.color = from.color;
                look.material = from.material;
            }
            // With nothing to say where it lies, an image would be laid by
            // the shape, which is nothing like what the file shows.
            if (look.material.texture.isSet() && !laid[i]) {
                look.material.texture = SceneTexture();
                m_left.unlaid = true;
            }
            looks << look;
            if (own < 0 && !from.isPart && ofFaces.contains(i))
                own = i;
        }
        model.crowded = !wearLooks(&model.object, looks, ofFaces, own);
    }
    *out = &m_meshData.emplace(index, model).first->second;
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
        noteTexture(&m_left.textures, said);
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
        noteTexture(&m_left.textures, said);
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
        } else if (const QImage image = images.pixels(bytes, &why); !image.isNull()) {
            // There is no strength to set here, so it is put into the map.
            texture.normal = images.add(name.section('.', 0, 0) + "-normal", strengthened(image, strength), &why);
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
        // One of our own that is a part's says so, by the name it had.
        const QString part = gltfPart(entry);
        out.isPart = !part.isEmpty();
        out.name = out.isPart ? part : entry.value("name").toString().trimmed();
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

        // With an image of its own that says where it glows, the factor alone
        // would light up the whole model. One that glows with its colour's
        // image is as a glowing object with a texture is here.
        const QJsonObject glowImage = entry.value("emissiveTexture").toObject(), colorImage = pbr.value("baseColorTexture").toObject();
        const bool sameImage = glowImage == colorImage;
        Vector glow{0, 0, 0};
        if (!readNumbers(entry.value("emissiveFactor"), &glow) || (entry.contains("emissiveTexture") && !sameImage))
            glow = {0, 0, 0};
        const double strength = entry.value("extensions").toObject().value("KHR_materials_emissive_strength").toObject()
                                    .value("emissiveStrength").toDouble(1);
        for (double &g : glow)
            g = std::clamp(g * strength, 0.0, double(SurfaceMaterial::maxEmission));
        takeGlow(glow, &color, &out.material);
        out.color = colorOf(color, opacity);

        readTextures(entry, &out);
        const auto otherMaps = [&](const QJsonObject &object) {
            static const QStringList held{"baseColorTexture", "normalTexture", "metallicRoughnessTexture"};
            for (const QString &key : object.keys())
                if (key.endsWith("Texture") && !held.contains(key) && !(key == "emissiveTexture" && sameImage))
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
// A node with EXT_mesh_gpu_instancing shows its mesh many times, each at a place
// of its own below the node's. Blender writes one for what an empty holds many
// of. Each becomes a node of its own.
bool Reader::spreadInstances() {
    const qsizetype count = m_nodes.size();
    for (int i = 0; i < count; ++i) {
        QJsonObject node = m_nodes[i].toObject();
        const QJsonObject places = node.value("extensions").toObject().value("EXT_mesh_gpu_instancing").toObject().value("attributes").toObject();
        if (places.isEmpty() || !node.contains("mesh") || node.contains("skin"))
            continue;
        const QString where = QString("its node %1's instances").arg(i);
        struct Part {
            const char *key, *type, *field;
            const Accessor *values = nullptr;
        };
        Part parts[] = {{"TRANSLATION", "VEC3", "translation"}, {"ROTATION", "VEC4", "rotation"}, {"SCALE", "VEC3", "scale"}};
        qint64 copies = -1;
        for (Part &part : parts) {
            int at = -1;
            if (!place(places, part.key, m_accessors, &at, where))
                return false;
            if (at < 0)
                continue;
            if (!accessor(at, part.type, &part.values))
                return false;
            if (copies >= 0 && part.values->count != copies)
                return refuse(where + " have more of one part than of another.");
            copies = part.values->count;
        }
        if (copies < 0)
            continue;
        if (copies > maxNodes - m_nodes.size())
            return refuse(QString("it has more than %1 nodes, more than Omablend imports.").arg(maxNodes));
        if (!spend(copies))
            return false;
        QJsonArray children = node.value("children").toArray();
        for (qint64 copy = 0; copy < copies; ++copy) {
            QJsonObject one{{"mesh", node.value("mesh")}};
            if (const QString name = node.value("name").toString(); !name.isEmpty())
                one.insert("name", copies == 1 ? name : QString("%1 %2").arg(name).arg(copy + 1));
            for (const Part &part : parts) {
                if (!part.values)
                    continue;
                QJsonArray numbers;
                for (int c = 0; c < (qstrcmp(part.type, "VEC4") == 0 ? 4 : 3); ++c)
                    numbers << part.values->part(copy, c);
                one.insert(QLatin1StringView(part.field), numbers);
            }
            children << int(m_nodes.size());
            m_nodes << one;
        }
        node.remove("mesh");
        node.insert("children", children);
        m_nodes[i] = node;
    }
    return true;
}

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

// The joints of every skin a mesh is seen with, as they stood when it was bound.
// That is how it is at rest here, whatever pose the file's nodes are in.
bool Reader::findBones(const QVector<int> &order) {
    QHash<int, Place> bound;
    for (int index : order) {
        const QJsonObject node = m_nodes[index].toObject();
        const double at = node.value("skin").toDouble(-1);
        if (!node.contains("mesh") || !(at >= 0 && at < double(m_skins.size())))
            continue;
        const QJsonObject skin = m_skins[int(at)].toObject();
        Place mesh;
        if (!skinPlace(int(at), &mesh))
            return false;
        const QJsonArray joints = skin.value("joints").toArray();
        const double inverse = skin.value("inverseBindMatrices").toDouble(-1);
        const Accessor *matrices = nullptr;
        if (inverse >= 0 && !isCompressed(int(inverse)) && !accessor(int(inverse), "MAT4", &matrices))
            return false;
        for (qsizetype i = 0; i < joints.size(); ++i) {
            const int joint = joints[i].toInt(-1);
            if (!m_places.contains(joint) || bound.contains(joint))
                continue;
            Place place = m_places.value(joint);
            if (matrices && i < matrices->count) {
                QMatrix4x4 bind;
                for (int r = 0; r < 3; ++r)
                    for (int c = 0; c < 4; ++c)
                        bind(r, c) = float(matrices->part(i, 4 * c + r));
                bool invertible = false;
                const QMatrix4x4 back = bind.inverted(&invertible);
                Place own;
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c)
                        own.m[r][c] = back(r, c);
                    own.at[r] = back(r, 3);
                }
                if (invertible)
                    place = mesh * own;
            }
            if (!place.isWithinReach())
                return refuse(QString("its node %1 is too far away or too large.").arg(joint));
            bound.insert(joint, place);
        }
    }
    if (bound.isEmpty())
        return true;

    // Those that hang from each, through whatever nodes lie between.
    QHash<int, int> above;
    QHash<int, QVector<int>> below;
    for (int index : order) {
        const int from = bound.contains(index) ? index : above.value(index, -1);
        for (const QJsonValue &child : m_nodes[index].toObject().value("children").toArray())
            above.insert(child.toInt(-1), from);
        if (bound.contains(index) && above.value(index, -1) >= 0)
            below[above.value(index)] << index;
    }
    // glTF doesn't say which way a bone points or how long it is. Where a joint's own Y
    // leads to one that hangs from it, as from Blender, that is it. Any
    // other is turned to point there: how a bone is turned at rest is nothing to the mesh.
    QSet<QString> names;
    for (int index : order) {
        if (!bound.contains(index))
            continue;
        const Place &place = bound[index];
        Joint joint;
        joint.key = freshId();
        joint.position = positionOf(place);
        joint.bound = place;
        QVector3D scale;
        Place square = place;
        const bool whole = split(square, {1, 1, 1}, &joint.rotation, &scale);
        const QVector3D along = QVector3D(float(place.m[0][1]), float(place.m[1][1]), float(place.m[2][1])).normalized();
        QVector3D way;
        for (int child : below.value(index)) {
            const QVector3D to = positionOf(bound[child]) - joint.position;
            if (to.length() >= minBoneLength && (way.isNull() || QVector3D::dotProduct(to.normalized(), along) > QVector3D::dotProduct(way.normalized(), along)))
                way = to;
        }
        const Joint parent = m_joints.value(above.value(index, -1));
        const bool leaf = way.isNull();
        if (leaf) {
            // The last of a finger goes on as the one before it.
            const QVector3D from = parent.key.isEmpty() ? QVector3D() : joint.position - parent.position;
            const QVector3D before = parent.key.isEmpty() ? along : QQuaternion::fromEulerAngles(parent.rotation).rotatedVector({0, 1, 0});
            way = before * (from.isNull() ? 0.1f : from.length() / 2);
        }
        joint.length = way.length();
        if (!whole || QVector3D::dotProduct(way.normalized(), along) < (leaf ? 0.5f : 0.98f))
            joint.rotation = boneRotation(way);
        const QJsonObject node = m_nodes[index].toObject();
        // One of our own says how long it is.
        if (const double length = node.value("extras").toObject().value("omablend").toObject().value("length").toDouble();
            whole && length >= minBoneLength && length <= maxBoneLength) {
            split(square, {1, 1, 1}, &joint.rotation, &scale);
            joint.length = float(length);
        }
        joint.length = std::clamp(joint.length, minBoneLength, maxBoneLength);
        // The weights are named for their bone, so no two may have one name.
        const QString name = node.value("name").toString().trimmed().left(60);
        joint.name = name.isEmpty() ? QStringLiteral("Bone") : name;
        for (int i = 2; names.contains(joint.name); ++i)
            joint.name = QString("%1 %2").arg(name.isEmpty() ? QStringLiteral("Bone") : name).arg(i);
        names << joint.name;
        m_joints.insert(index, joint);
    }
    return true;
}

void Reader::addBone(int index, const QString &) {
    const Joint joint = m_joints.value(index);
    SceneObject object;
    object.kind = boneKind;
    object.key = joint.key;
    object.name = joint.name;
    object.position = joint.position;
    object.rotation = joint.rotation;
    object.length = joint.length;
    objects << object;
}

bool Reader::addMesh(int index, const QString &where) {
    const QJsonObject node = m_nodes[index].toObject();
    int mesh = -1, skin = -1;
    if (!place(node, "mesh", m_meshes, &mesh, where) || !place(node, "skin", m_skins, &skin, where))
        return false;
    Place at = m_places.value(index);
    if (skin >= 0) {
        if (!skinPlace(skin, &at))
            return false;
    }
    const Model *model = nullptr;
    if (!readMesh(mesh, &model))
        return false;
    if (model->object.mesh.isEmpty())
        return true;
    QString name = node.value("name").toString().trimmed();
    if (name.isEmpty())
        name = m_meshes[mesh].toObject().value("name").toString().trimmed();
    if (name.isEmpty())
        name = m_info.completeBaseName();
    if (name.isEmpty())
        name = QStringLiteral("Mesh");

    QVector3D rotation, scale(1, 1, 1);
    const bool whole = split(at, skin >= 0 ? Vector{1, 1, 1} : m_signs.value(index), &rotation, &scale);
    m_facesPlaced += model->object.mesh.faces.size();
    if (m_facesPlaced > maxGltfFaces)
        return tooManyFaces();
    SceneObject object = model->object;
    object.kind = importedKind;
    // The weights are told which bones they are of, or go where there are none.
    Modifier bends;
    bends.type = Modifier::Skin;
    const QJsonArray joints = skin < 0 ? QJsonArray() : m_skins[skin].toObject().value("joints").toArray();
    for (int number : model->joints) {
        const QString was = weightPrefix + QString::number(number);
        const auto found = std::find_if(object.mesh.attributes.begin(), object.mesh.attributes.end(), [&](const Attribute &one) { return one.name == was; });
        const auto joint = number < joints.size() ? m_joints.constFind(joints[number].toInt(-1)) : m_joints.cend();
        if (found == object.mesh.attributes.end())
            continue;
        if (joint == m_joints.cend()) {
            object.mesh.attributes.erase(found);
            continue;
        }
        // Told apart from the numbers still to come, whatever the bone is called.
        found->name = QChar(1) + weightPrefix + joint->name;
        bends.bones << SkinBone{joint->key, weightPrefix + joint->name};
    }
    for (Attribute &one : object.mesh.attributes)
        if (one.name.startsWith(QChar(1)))
            one.name.remove(0, 1);
    if (!bends.bones.isEmpty())
        object.modifiers << bends;
    else if (skin >= 0)
        m_left.skins = true;
    // How much of each shape shows: the node says, or else the mesh.
    const QJsonArray shown = node.contains("weights") ? node.value("weights").toArray() : m_meshes[mesh].toObject().value("weights").toArray();
    for (qsizetype s = 0; s < object.mesh.shapes.size() && s < shown.size(); ++s)
        if (const double weight = shown[s].toDouble(); weight != 0 && std::isfinite(weight)) {
            RigShape shape;
            shape.value = std::clamp(weight, -maxShapeWeight, maxShapeWeight);
            object.rig.shapes.insert(object.mesh.shapes[s].name, shape);
        }
    object.name = name;
    object.position = positionOf(at);
    if (whole) {
        object.rotation = rotation;
        object.scale = scale;
    } else {
        object.mesh = baked(object.mesh, at);
        for (const QVector3D &v : std::as_const(object.mesh.vertices))
            if (!(std::abs(v.x()) <= farthest && std::abs(v.y()) <= farthest && std::abs(v.z()) <= farthest))
                return refuse(where + " is too far away or too large.");
    }
    if (model->crowded)
        m_left.crowded << name;
    objects << object;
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
    // What our own export kept of it. A scene has one active camera at most.
    takeOwnCamera(camera, &object);
    object.activeCamera = object.activeCamera
        && std::none_of(objects.cbegin(), objects.cend(), [](const SceneObject &other) { return other.activeCamera; });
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
    // One of our own says how strong it was; the others only mean something
    // beside each other.
    if (takeOwnLight(light, &object)) {
        objects << object;
        return;
    }
    const double intensity = light.value("intensity").toDouble(1);
    m_intensities << QPair<int, double>{int(objects.size()), std::clamp(intensity, 0.0, farthest)};
    objects << object;
}

namespace {
QMatrix4x4 matrixOf(const Place &place) {
    QMatrix4x4 matrix;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            matrix(r, c) = float(place.m[r][c]);
        matrix(r, 3) = float(place.at[r]);
    }
    return matrix;
}
Place placeOf(const QMatrix4x4 &matrix) {
    Place place;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c)
            place.m[r][c] = double(matrix(r, c));
        place.at[r] = double(matrix(r, 3));
    }
    return place;
}

// One thing of one node over time.
struct Curve4 {
    std::shared_ptr<const std::vector<double>> times;
    const Accessor *values = nullptr;
    int width = 3; // How many numbers it has at a time.
    bool steps = false, cubic = false, turns = false;

    std::vector<double> at(double time) const {
        const std::vector<double> &line = *times;
        // A file's times are rounded, and a step a hair after its frame is one at it.
        if (steps)
            time += 1e-4 + time * 1e-6;
        const size_t next = size_t(std::upper_bound(line.begin(), line.end(), time) - line.begin());
        const size_t from = next == 0 ? 0 : next - 1, to = std::min(next, line.size() - 1);
        const double span = line[to] - line[from], share = span > 0 && time > line[from] ? (time - line[from]) / span : 0;
        // A cubic has the speed coming in, the value and the speed going out.
        const auto number = [&](size_t key, int which, int part) {
            const qint64 value = qint64(key) * (cubic ? 3 : 1) + (cubic ? part : 0);
            const double read = values->part(value * perElement() + which / perValue(), which % perValue());
            return std::abs(read) <= farthest ? read : 0.0;
        };
        std::vector<double> out(size_t(width), 0.0);
        double along = 0;
        for (int i = 0; turns && i < width; ++i)
            along += number(from, i, 1) * number(to, i, 1);
        for (int i = 0; i < width; ++i) {
            const double a = number(from, i, 1);
            double b = number(to, i, 1);
            if (steps || share <= 0) {
                out[size_t(i)] = a;
            } else if (cubic) {
                const double t = share, t2 = t * t, t3 = t2 * t;
                out[size_t(i)] = (2 * t3 - 3 * t2 + 1) * a + span * (t3 - 2 * t2 + t) * number(from, i, 2) + (3 * t2 - 2 * t3) * b + span * (t3 - t2) * number(to, i, 0);
            } else if (turns) {
                // Evenly round the shorter way.
                if (along < 0)
                    b = -b;
                const double angle = std::acos(std::min(1.0, std::abs(along)));
                out[size_t(i)] = angle < 1e-4 ? a + (b - a) * share : (std::sin((1 - share) * angle) * a + std::sin(share * angle) * b) / std::sin(angle);
            } else {
                out[size_t(i)] = a + (b - a) * share;
            }
        }
        return out;
    }
    // Places and turns are an element each, and weights as many elements as there are shapes.
    int perValue() const { return scalar ? 1 : width; }
    int perElement() const { return scalar ? width : 1; }
    bool scalar = false;
};
} // namespace

// What the file has move: where each object is at every frame, as keys. A file
// may have many animations. The first is taken, and with it any that are of other
// nodes altogether, as Blender writes one for each object.
bool Reader::readMotion(const QVector<int> &order, const QVector<int> &nodeOf) {
    struct Moves {
        std::optional<Curve4> place, turn, size, shapes;
    };
    QHash<int, Moves> moving;
    std::unordered_map<int, std::shared_ptr<const std::vector<double>>> lines;
    // The times of a sampler, or null for some that make no sense.
    const auto lineOf = [&](int index) -> std::shared_ptr<const std::vector<double>> {
        if (const auto found = lines.find(index); found != lines.end())
            return found->second;
        std::shared_ptr<std::vector<double>> line;
        const Accessor *times = nullptr;
        if (!isCompressed(index) && accessor(index, "SCALAR", &times) && times->component != UnsignedInt && spend(times->count)) {
            line = std::make_shared<std::vector<double>>();
            for (qint64 i = 0; i < times->count; ++i) {
                const double time = times->part(i, 0);
                if (!(time >= 0 && time <= 1e6) || (i && time < line->back())) {
                    line = nullptr;
                    break;
                }
                line->push_back(time);
            }
        }
        return lines[index] = line;
    };
    const SceneError before = error;
    bool first = true;
    for (qsizetype a = 0; a < m_animations.size(); ++a) {
        const QJsonObject animation = m_animations[a].toObject();
        const QJsonArray samplers = animation.value("samplers").toArray();
        QHash<int, Moves> own;
        bool shares = false;
        for (const QJsonValue &one : animation.value("channels").toArray()) {
            const QJsonObject channel = one.toObject(), target = channel.value("target").toObject();
            const int node = target.value("node").toInt(-1);
            const QString path = target.value("path").toString();
            // Of a node that isn't in the scene, it moves nothing that is seen.
            if (node >= 0 && !m_places.contains(node))
                continue;
            const QJsonObject sampler = samplers.at(channel.value("sampler").toInt(-1)).toObject();
            const int input = sampler.value("input").toInt(-1), output = sampler.value("output").toInt(-1);
            const QString how = sampler.value("interpolation").toString("LINEAR");
            Curve4 curve;
            curve.steps = how == "STEP";
            curve.cubic = how == "CUBICSPLINE";
            curve.turns = path == "rotation";
            curve.scalar = path == "weights";
            curve.width = curve.turns ? 4 : 3;
            if (curve.scalar)
                curve.width = int(std::min<qsizetype>(maxShapeKeys, m_meshes.at(m_nodes.at(node).toObject().value("mesh").toInt(-1)).toObject()
                                                                        .value("primitives").toArray().at(0).toObject().value("targets").toArray().size()));
            const bool known = curve.scalar || curve.turns || path == "translation" || path == "scale";
            if (node < 0 || !known || curve.width < 1 || input < 0 || input >= m_accessors.size() || output < 0 || output >= m_accessors.size() || isCompressed(output)
                || !(curve.times = lineOf(input)) || !accessor(output, curve.scalar ? "SCALAR" : curve.turns ? "VEC4" : "VEC3", &curve.values)
                || curve.values->component == UnsignedInt
                || curve.values->count < qint64(curve.times->size()) * (curve.cubic ? 3 : 1) * curve.perElement()) {
                m_left.motion = true;
                error = before;
                continue;
            }
            shares |= moving.contains(node);
            Moves &moves = own[node];
            (curve.scalar ? moves.shapes : curve.turns ? moves.turn : path == "scale" ? moves.size : moves.place) = curve;
        }
        if (own.isEmpty())
            continue;
        QString name = animation.value("name").toString().trimmed().left(60);
        if (name.isEmpty())
            name = QString("animation %1").arg(a + 1);
        if (!first && shares) {
            if (m_left.clips.size() < 20)
                m_left.clips << name;
            continue;
        }
        if (std::exchange(first, false))
            m_left.clip = name;
        moving.insert(own);
    }
    if (moving.isEmpty())
        return true;

    QVector<double> times;
    double start = 1e9, end = 0;
    for (const Moves &moves : std::as_const(moving))
        for (const auto &curve : {moves.place, moves.turn, moves.size, moves.shapes})
            if (curve)
                start = std::min(start, curve->times->front()), end = std::max(end, curve->times->back());
    for (const auto &[index, line] : lines)
        for (size_t i = 0; line && i < line->size() && times.size() < 100000; ++i)
            times << line->at(i) - start;
    const int fps = frameRateOf(times);

    // What moves goes for all below it, and every bone, since a figure may stand
    // otherwise in the file than it did when it was bound.
    QHash<int, int> above;
    QSet<int> moved;
    for (int index : order) {
        if (moving.contains(index) || m_joints.contains(index) || moved.contains(above.value(index, -1)))
            moved << index;
        for (const QJsonValue &child : m_nodes[index].toObject().value("children").toArray())
            above.insert(child.toInt(-1), index);
    }
    const qint64 whole = qint64(std::ceil((end - start) * fps - 0.01)) + 1;
    // Every object that has a mesh with shapes keeps a weight for each at every frame.
    qint64 weighed = 0;
    for (qsizetype row = 0; row < objects.size(); ++row)
        if (const auto found = moving.constFind(nodeOf[row]); found != moving.cend() && found->shapes)
            weighed += std::min<qint64>(objects[row].mesh.shapes.size(), found->shapes->width);
    const qint64 most = std::min(maxPlacings / std::max<qint64>(1, moved.size()), maxWeighings / std::max<qint64>(1, weighed));
    const int frames = int(std::clamp<qint64>(std::min(whole, most), 1, maxKeysPerTrack));
    m_left.longMotion = frames < whole;

    // An object isn't turned as its node is: a bone points another way, and a
    // camera's node may be stretched. What lies between stays the same.
    QVector<QMatrix4x4> between(objects.size());
    QVector<SeenMotion> seen(objects.size());
    QVector<bool> placed(objects.size(), false);
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const int node = nodeOf[row];
        // A mesh that bones hold goes where they take it, and not with its node.
        if (!moved.contains(node) || objects[row].hasSkin())
            continue;
        placed[row] = true;
        const Place rest = objects[row].isBone() ? m_joints.value(node).bound : m_places.value(node);
        bool invertible = false;
        const QMatrix4x4 back = matrixOf(rest).inverted(&invertible);
        if (invertible)
            between[row] = back * objectTransform(objects[row]);
    }
    QVector<QVector<QVector<float>>> weighings(objects.size()); // By object and shape.
    for (int frame = 0; frame < frames; ++frame) {
        const double time = start + frame / double(fps);
        QHash<int, Place> places;
        for (int index : order) {
            if (!moved.contains(index))
                continue;
            QJsonObject node = m_nodes[index].toObject();
            const auto found = moving.constFind(index);
            if (found != moving.cend() && (found->place || found->turn || found->size)) {
                const auto put = [&](const char *field, const std::optional<Curve4> &curve) {
                    if (!curve)
                        return;
                    QJsonArray numbers;
                    for (double part : curve->at(time))
                        numbers << part;
                    node.insert(QLatin1StringView(field), numbers);
                };
                put("translation", found->place);
                put("rotation", found->turn);
                put("scale", found->size);
                node.remove("matrix");
            }
            Place own;
            Vector signs;
            if (!local(node, QString("its node %1").arg(index), &own, &signs))
                return false;
            const int up = above.value(index, -1);
            if (up >= 0)
                own = (places.contains(up) ? places.value(up) : m_places.value(up)) * own;
            if (!own.isWithinReach())
                return refuse(QString("its node %1 is too far away or too large.").arg(index));
            places.insert(index, own);
        }
        for (qsizetype row = 0; row < objects.size(); ++row) {
            const SceneObject &object = objects[row];
            if (const auto found = moving.constFind(nodeOf[row]); found != moving.cend() && found->shapes && !object.mesh.shapes.isEmpty()) {
                const std::vector<double> weights = found->shapes->at(time);
                weighings[row].resize(std::min(object.mesh.shapes.size(), qsizetype(weights.size())));
                for (qsizetype s = 0; s < weighings[row].size(); ++s)
                    weighings[row][s] << float(std::clamp(weights[size_t(s)], -maxShapeWeight, maxShapeWeight));
            }
            if (!placed[row])
                continue;
            const Place at = placeOf(matrixOf(places.value(nodeOf[row])) * between[row]);
            QVector3D rotation = object.rotation, scale = object.scale;
            const auto sign = [](float part) { return part < 0 ? -1.0 : 1.0; };
            split(at, {sign(object.scale.x()), sign(object.scale.y()), sign(object.scale.z())}, &rotation, &scale);
            seen[row].positions << positionOf(at);
            seen[row].rotations << rotation;
            seen[row].scales << (object.hasScale() ? scale : object.scale);
        }
    }
    for (qsizetype row = 0; row < objects.size(); ++row)
        for (qsizetype s = 0; s < weighings[row].size(); ++s)
            seen[row].shapes.insert(objects[row].mesh.shapes[s].name, std::exchange(weighings[row][s], {}));
    giveMotion(&objects, seen, 1);
    timing = Timing{1, std::max(frames, 2), fps};
    return true;
}

QStringList Reader::leftOut() const {
    QStringList out;
    if (m_left.compressed)
        out << "Meshes compressed with Draco or meshopt were left out; export the file without compression to bring them in.";
    if (m_left.lines)
        out << "Points and lines were left out.";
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
    if (m_left.skins)
        out << "Skins that hold nothing were left out; their meshes follow no bones.";
    if (m_left.weights)
        out << "Some of the weights of skins couldn't be read and were left out.";
    if (m_left.morphs)
        out << "Some morph targets couldn't be read and were left out.";
    if (!m_left.clips.isEmpty())
        out << QString("The file has several animations, and a scene has one: \"%1\" came in, and these were left out: %2.").arg(m_left.clip, m_left.clips.join(", "));
    if (m_left.motion)
        out << "Some of the animation couldn't be read or isn't of places, turns, sizes and shapes, and was left out.";
    if (m_left.longMotion)
        out << "The animation is longer than Omablend takes, and was cut off.";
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
        result->keyed = reader.timing.has_value();
        result->timing = reader.timing.value_or(Timing());
        if (leftOut)
            *leftOut = reader.leftOut();
    } else {
        result->error = {reader.error.kind, QStringList{result->file} + reader.error.args};
    }
    if (error)
        *error = result->error;
    return ok;
}
