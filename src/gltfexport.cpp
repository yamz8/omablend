#include "gltfexport.h"

#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuaternion>
#include <QSaveFile>
#include <QtEndian>
#include <cmath>

#include "meshes.h"

namespace {
// glTF's numbers for what the accessors and buffer views hold.
constexpr int Float = 5126;
constexpr int UnsignedInt = 5125;
constexpr int ArrayBuffer = 34962;
constexpr int ElementArrayBuffer = 34963;
constexpr int Triangles = 4;

void append(QByteArray *bytes, quint32 value) {
    const quint32 little = qToLittleEndian(value);
    bytes->append(reinterpret_cast<const char *>(&little), 4);
}

void append(QByteArray *bytes, float value) {
    quint32 bits;
    memcpy(&bits, &value, 4);
    append(bytes, bits);
}

QJsonArray toArray(const QVector3D &v) { return {double(v.x()), double(v.y()), double(v.z())}; }

// glTF's colours are linear, and the scene's are sRGB as picked.
double linear(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }

// Pads to glTF's four-byte alignment.
void pad(QByteArray *bytes, char with) {
    while (bytes->size() % 4)
        bytes->append(with);
}
} // namespace

QByteArray glbBytes(const QVector<SceneObject> &objects, GltfCounts *counts) {
    GltfCounts counted;
    QByteArray bin;
    QJsonArray nodes, meshes, accessors, views, materials, roots;
    QHash<QRgb, int> materialOf;

    // A buffer view over what was just appended to the buffer.
    auto view = [&](qsizetype from, int target) {
        views << QJsonObject{{"buffer", 0}, {"byteOffset", int(from)}, {"byteLength", int(bin.size() - from)},
                             {"target", target}};
        return int(views.size() - 1);
    };

    for (const SceneObject &object : objects) {
        // Qt's quaternion is scalar first; glTF's puts it last.
        const QQuaternion rotation = QQuaternion::fromEulerAngles(object.rotation).normalized();
        QJsonObject node{{"name", object.name},
                         {"translation", toArray(object.position)},
                         {"rotation", QJsonArray{double(rotation.x()), double(rotation.y()), double(rotation.z()),
                                                 double(rotation.scalar())}},
                         {"scale", toArray(object.scale)}};
        ++counted.objects;

        // A mirroring scale needs nothing here: glTF has the viewer wind a
        // node's triangles the other way when its transform mirrors them.
        const Mesh mesh = triangulate(object.mesh);
        if (!mesh.indices.isEmpty()) {
            const int vertexCount = int(mesh.positions.size());
            qsizetype from = bin.size();
            QVector3D low = mesh.positions.first(), high = low;
            for (const QVector3D &p : mesh.positions) {
                append(&bin, p.x());
                append(&bin, p.y());
                append(&bin, p.z());
                low = QVector3D(std::min(low.x(), p.x()), std::min(low.y(), p.y()), std::min(low.z(), p.z()));
                high = QVector3D(std::max(high.x(), p.x()), std::max(high.y(), p.y()), std::max(high.z(), p.z()));
            }
            accessors << QJsonObject{{"bufferView", view(from, ArrayBuffer)}, {"componentType", Float},
                                     {"count", vertexCount}, {"type", "VEC3"},
                                     {"min", toArray(low)}, {"max", toArray(high)}};
            const int positions = int(accessors.size() - 1);

            // glTF wants unit normals; a face with no area has none, so it
            // gets one that points up rather than a zero.
            from = bin.size();
            for (QVector3D n : mesh.normals) {
                n = n.lengthSquared() > 1e-12f ? n.normalized() : QVector3D(0, 1, 0);
                append(&bin, n.x());
                append(&bin, n.y());
                append(&bin, n.z());
            }
            accessors << QJsonObject{{"bufferView", view(from, ArrayBuffer)}, {"componentType", Float},
                                     {"count", vertexCount}, {"type", "VEC3"}};
            const int normals = int(accessors.size() - 1);

            from = bin.size();
            for (quint32 index : mesh.indices)
                append(&bin, index);
            accessors << QJsonObject{{"bufferView", view(from, ElementArrayBuffer)}, {"componentType", UnsignedInt},
                                     {"count", int(mesh.indices.size())}, {"type", "SCALAR"}};
            const int indices = int(accessors.size() - 1);

            const QColor color = object.color.toRgb();
            auto found = materialOf.constFind(color.rgba());
            if (found == materialOf.constEnd()) {
                // Matched to the viewport: not metal, fairly rough, and both
                // sides drawn, so an open mesh doesn't vanish from behind.
                QJsonObject material{{"name", color.name(color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb)},
                                     {"pbrMetallicRoughness",
                                      QJsonObject{{"baseColorFactor", QJsonArray{linear(color.redF()), linear(color.greenF()),
                                                                                 linear(color.blueF()), color.alphaF()}},
                                                  {"metallicFactor", 0},
                                                  {"roughnessFactor", 0.6}}},
                                     {"doubleSided", true}};
                if (color.alpha() < 255)
                    material.insert("alphaMode", "BLEND");
                materials << material;
                found = materialOf.insert(color.rgba(), int(materials.size() - 1));
            }

            meshes << QJsonObject{{"name", object.name},
                                  {"primitives", QJsonArray{QJsonObject{
                                                     {"attributes", QJsonObject{{"POSITION", positions}, {"NORMAL", normals}}},
                                                     {"indices", indices},
                                                     {"material", *found},
                                                     {"mode", Triangles}}}}};
            node.insert("mesh", int(meshes.size() - 1));
            counted.vertices += vertexCount;
            counted.triangles += int(mesh.indices.size() / 3);
        }
        roots << int(nodes.size());
        nodes << node;
    }
    counted.materials = int(materials.size());

    // glTF forbids empty lists, so what the scene doesn't have is left out.
    QJsonObject scene;
    if (!roots.isEmpty())
        scene.insert("nodes", roots);
    QJsonObject root{{"asset", QJsonObject{{"version", "2.0"}, {"generator", "Omablend"}}},
                     {"scene", 0},
                     {"scenes", QJsonArray{scene}}};
    auto put = [&](const char *key, const QJsonArray &list) {
        if (!list.isEmpty())
            root.insert(key, list);
    };
    put("nodes", nodes);
    put("meshes", meshes);
    put("materials", materials);
    put("accessors", accessors);
    put("bufferViews", views);
    if (!bin.isEmpty())
        root.insert("buffers", QJsonArray{QJsonObject{{"byteLength", int(bin.size())}}});

    // The JSON chunk is padded with spaces and the binary one with zeros,
    // each to four bytes, as the format asks.
    QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    pad(&json, ' ');
    pad(&bin, '\0');
    const bool hasBin = !bin.isEmpty();
    QByteArray glb;
    append(&glb, quint32(0x46546C67)); // "glTF"
    append(&glb, quint32(2));
    append(&glb, quint32(12 + 8 + json.size() + (hasBin ? 8 + bin.size() : 0)));
    append(&glb, quint32(json.size()));
    append(&glb, quint32(0x4E4F534A)); // "JSON"
    glb += json;
    if (hasBin) {
        append(&glb, quint32(bin.size()));
        append(&glb, quint32(0x004E4942)); // "BIN"
        glb += bin;
    }
    if (counts)
        *counts = counted;
    return glb;
}

bool writeGlb(const QVector<SceneObject> &objects, const QString &path, QString *detail) {
    const QByteArray data = glbBytes(objects);
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        *detail = file.errorString();
        return false;
    }
    return true;
}
