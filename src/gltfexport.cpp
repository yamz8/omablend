#include "gltfexport.h"

#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuaternion>
#include <QSaveFile>
#include <QtEndian>
#include <charconv>
#include <cmath>
#include <functional>

#include "gltfanim.h"
#include "gltflayers.h"
#include "gltfnest.h"
#include "gltfstage.h"
#include "leftout.h"
#include "picking.h"
#include "likemeshes.h"
#include "sceneimage.h"
#include "textureexport.h"
#include "meshes.h"
#include "shownscene.h"
#include "sceneroom.h"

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

// A float as the shortest decimal that reads back as it, so a roughness of
// 0.6 is written 0.6 and not 0.6000000238418579.
double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}

// Pads to glTF's four-byte alignment.
void pad(QByteArray *bytes, char with) {
    while (bytes->size() % 4)
        bytes->append(with);
}
} // namespace

namespace {
// The glTF document for these objects and its binary buffer, unpadded, as
// one .glb holds them.
struct Gltf {
    QJsonObject json;
    QByteArray bin;
    GltfCounts counts;
};

// The first repeats an image and the second, when anything needs it, doesn't.
QJsonArray samplers(bool clamps) {
    QJsonArray both;
    for (const int wrap : {10497, 33071})
        if (wrap == 10497 || clamps)
            both << QJsonObject{{"magFilter", 9729}, {"minFilter", 9987}, {"wrapS", wrap}, {"wrapT", wrap}};
    return both;
}

Gltf gltfOf(const QVector<SceneObject> &objects, float aspect) {
    GltfCounts counted;
    QByteArray bin;
    QJsonArray nodes, meshes, accessors, views, materials, roots, images, textures, lights, cameras;
    // One material for each distinct colour and material together.
    QHash<QString, int> materialOf;
    const QVector<bool> animated = animatedRows(objects);
    bool emissiveStrength = false;
    bool glass = false;
    QJsonArray layerExtensions;
    // Objects with the same geometry share its accessors, and those with the
    // same materials too share the whole mesh. A geometry goes by its number in
    // `like`, and a piece of one, cut out for one of several materials, by
    // its part as well; the object's own material has the faces no part is on,
    // so its piece goes by all of them.
    struct Geometry {
        int positions = -1, normals = -1, texcoords = -1, indices = -1, vertices = 0, triangles = 0;
        QJsonArray targets = {}; // Its shapes, as morph targets.
    };
    LikeMeshes like;
    QHash<QVector<int>, Geometry> geometries;
    QHash<QVector<QPair<int, int>>, int> meshOf; // By the number of each primitive's positions, and its material.

    // A buffer view over what was just appended to the buffer.
    // An image's view has no target.
    auto view = [&](qsizetype from, int target) {
        QJsonObject entry{{"buffer", 0}, {"byteOffset", int(from)}, {"byteLength", int(bin.size() - from)}};
        if (target)
            entry.insert("target", target);
        views << entry;
        return int(views.size() - 1);
    };
    // Each image once, embedded in the buffer, as a texture of its own:
    // the colour image and the normal map as they are, a roughness map
    // repacked as glTF wants it. -1 for one that can't be read, which is
    // left out as the window draws without it.
    // One that lies once on its object is a texture that isn't repeated, of
    // the same image.
    QHash<QString, int> textureOf, imageOf;
    bool clamps = false;
    // The bytes are asked of make only for one that isn't there yet, by a key
    // that says what is in it, and path is what it is named by.
    auto pictureFor = [&](const QString &key, const QString &path, bool once, const std::function<QByteArray(QString *)> &make) {
        auto found = textureOf.constFind((once ? "1 " : "") + key);
        if (found != textureOf.constEnd())
            return *found;
        if (const int image = imageOf.value(key, -1); image >= 0) {
            clamps = true;
            textures << QJsonObject{{"sampler", int(once)}, {"source", image}};
            textureOf.insert((once ? "1 " : "") + key, int(textures.size() - 1));
            return int(textures.size() - 1);
        }
        QString mime = "image/png";
        const QByteArray bytes = make(&mime);
        int index = -1;
        if (!bytes.isEmpty()) {
            const qsizetype from = bin.size();
            bin += bytes;
            // Its own name, for whoever takes it out of the file again.
            const QString name = sceneimage::isBuiltin(path) ? QString(path).replace(':', '-').replace('/', '-')
                                                             : QFileInfo(path).completeBaseName();
            images << QJsonObject{{"name", name}, {"bufferView", view(from, 0)}, {"mimeType", mime}};
            pad(&bin, '\0');
            imageOf.insert(key, int(images.size() - 1));
            textures << QJsonObject{{"sampler", int(once)}, {"source", int(images.size() - 1)}};
            clamps = clamps || once;
            index = int(textures.size() - 1);
        }
        textureOf.insert((once ? "1 " : "") + key, index);
        return index;
    };
    auto textureFor = [&](const QString &path, bool once) {
        return path.isEmpty() ? -1 : pictureFor("i " + path, path, once, [&](QString *mime) { return embeddedImage(path, mime); });
    };
    // The colours, with what is clear in their alpha.
    auto colorFor = [&](const SceneTexture &texture) {
        const bool once = liesOnce(texture.fit);
        if (texture.isClear() && !texture.opacity.isEmpty())
            if (const int both = pictureFor("o " + texture.image + '\n' + texture.opacity, texture.image.isEmpty() ? texture.opacity : texture.image, once,
                                            [&](QString *) { return colorWithOpacity(texture); });
                both >= 0)
                return both;
        return textureFor(texture.image, once);
    };
    // How rough and how much of a metal it is, and with those the occlusion.
    const auto isJoined = [](const SceneTexture &texture) {
        return !texture.metallic.isEmpty() || (!texture.occlusion.isEmpty() && !texture.roughnessMap().isEmpty());
    };
    auto roughFor = [&](const SceneTexture &texture) {
        const QString rough = texture.roughnessMap();
        if (isJoined(texture))
            return pictureFor("j " + texture.occlusion + '\n' + rough + '\n' + texture.metallic, rough.isEmpty() ? texture.metallic : rough, liesOnce(texture.fit),
                              [&](QString *) { return gltfJoinedImage(texture); });
        return rough.isEmpty() ? -1 : pictureFor("r " + rough, rough, liesOnce(texture.fit), [&](QString *) { return gltfRoughnessImage(rough); });
    };
    auto occlusionFor = [&](const SceneTexture &texture) {
        // One that can't be read is white in the joined one, and does nothing.
        return texture.occlusion.isEmpty() ? -1 : isJoined(texture) ? roughFor(texture) : textureFor(texture.occlusion, liesOnce(texture.fit));
    };

    // Writes a surface, or gives one with no indices for one with no triangles.
    auto write = [&](const Mesh &mesh) {
        Geometry made;
        if (mesh.indices.isEmpty())
            return made;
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

        // glTF's V runs down the image, the window's up it. Tangents are
        // left to the viewer, which works them out from these as glTF
        // asks (MikkTSpace), in its own convention.
        int texcoords = -1;
        if (!mesh.texcoords.isEmpty()) {
            from = bin.size();
            for (const QVector2D &uv : mesh.texcoords) {
                append(&bin, uv.x());
                append(&bin, 1 - uv.y());
            }
            accessors << QJsonObject{{"bufferView", view(from, ArrayBuffer)}, {"componentType", Float},
                                     {"count", vertexCount}, {"type", "VEC2"}};
            texcoords = int(accessors.size() - 1);
        }

        from = bin.size();
        for (quint32 index : mesh.indices)
            append(&bin, index);
        accessors << QJsonObject{{"bufferView", view(from, ElementArrayBuffer)}, {"componentType", UnsignedInt},
                                 {"count", int(mesh.indices.size())}, {"type", "SCALAR"}};
        const int indices = int(accessors.size() - 1);
        made = {positions, normals, texcoords, indices, vertexCount, int(mesh.indices.size() / 3)};
        return made;
    };

    // The number of the material for a surface, whose colour image is written
    // by now. laid is whether there are coordinates to lay images by.
    auto materialFor = [&](const WornMaterial &one, bool laid, int colorTexture) {
        const QColor color = one.color.toRgb();
        const SurfaceMaterial &surface = one.material;
        const SceneTexture &texture = surface.texture;
        const bool once = liesOnce(texture.fit);
        const int normalTexture = textureFor(texture.normalMap(), once), roughnessTexture = roughFor(texture);
        const int occlusionTexture = occlusionFor(texture), glowTexture = surface.emission > 0 ? textureFor(texture.emission, once) : -1;
        const QString key = QString("%1 %2 %3 %4").arg(color.rgba()).arg(surface.metallic).arg(surface.roughness).arg(surface.emission)
            + QString(" %1 %2 ").arg(surface.transmission).arg(surface.ior) + layersText(surface.layers)
            + (laid ? QString(" %1 %2 %3 %4 %5 %6 %7").arg(colorTexture).arg(normalTexture).arg(roughnessTexture).arg(occlusionTexture).arg(glowTexture)
                          .arg(int(texture.alpha)).arg(texture.cutoff) : QString())
            // A part's isn't shared with what looks the same by another name.
            + (one.part > 0 ? " part " + one.name : QString());
        auto found = materialOf.constFind(key);
        if (found == materialOf.constEnd()) {
            // As the viewport draws it, with both sides drawn, so an open
            // mesh doesn't vanish from behind.
            const QJsonArray linearColor{linear(color.redF()), linear(color.greenF()), linear(color.blueF())};
            QJsonObject material{{"name", color.name(color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb)},
                                 {"pbrMetallicRoughness",
                                  QJsonObject{{"baseColorFactor", QJsonArray{linearColor[0], linearColor[1],
                                                                             linearColor[2], color.alphaF()}},
                                              {"metallicFactor", shortest(surface.metallic)},
                                              {"roughnessFactor", shortest(surface.roughness)}}},
                                 {"doubleSided", true}};
            if (color.alpha() < 255)
                material.insert("alphaMode", "BLEND");
            if (laid) {
                QJsonObject pbr = material.value("pbrMetallicRoughness").toObject();
                if (colorTexture >= 0)
                    pbr.insert("baseColorTexture", QJsonObject{{"index", colorTexture}});
                if (roughnessTexture >= 0)
                    pbr.insert("metallicRoughnessTexture", QJsonObject{{"index", roughnessTexture}});
                material.insert("pbrMetallicRoughness", pbr);
                if (normalTexture >= 0)
                    material.insert("normalTexture", QJsonObject{{"index", normalTexture}});
                if (occlusionTexture >= 0)
                    material.insert("occlusionTexture", QJsonObject{{"index", occlusionTexture}});
                if (colorTexture >= 0 && texture.isClear()) {
                    const bool cut = texture.alpha == TextureAlpha::Cut;
                    material.insert("alphaMode", cut ? "MASK" : "BLEND");
                    // It is held against the two multiplied.
                    if (cut)
                        material.insert("alphaCutoff", shortest(float(texture.cutoff * color.alphaF())));
                }
            }
            // The object glows in its own colour. glTF holds the factor
            // to 1, so a stronger glow keeps the colour there and says
            // how much stronger with the emissive strength extension.
            if (surface.emission > 0) {
                const double factor = std::min(double(surface.emission), 1.0);
                // A picture of what glows has its own colours.
                const bool own = laid && glowTexture >= 0;
                material.insert("emissiveFactor", own ? QJsonArray{factor, factor, factor}
                                                      : QJsonArray{linearColor[0].toDouble() * factor,
                                                                   linearColor[1].toDouble() * factor,
                                                                   linearColor[2].toDouble() * factor});
                // It glows with its image, where it has one.
                if (own)
                    material.insert("emissiveTexture", QJsonObject{{"index", glowTexture}});
                else if (laid && colorTexture >= 0)
                    material.insert("emissiveTexture", QJsonObject{{"index", colorTexture}});
                if (surface.emission > 1) {
                    material.insert("extensions",
                                    QJsonObject{{"KHR_materials_emissive_strength",
                                                 QJsonObject{{"emissiveStrength", shortest(surface.emission)}}}});
                    emissiveStrength = true;
                }
            }
            // Glass, as the transmission and ior extensions have it.
            if (surface.transmission > 0) {
                QJsonObject extensions = material.value("extensions").toObject();
                extensions.insert("KHR_materials_transmission", QJsonObject{{"transmissionFactor", shortest(surface.transmission)}});
                extensions.insert("KHR_materials_ior", QJsonObject{{"ior", shortest(surface.ior)}});
                material.insert("extensions", extensions);
                glass = true;
            }
            addGltfLayers(&material, surface.layers, &layerExtensions);
            if (one.part > 0)
                markGltfPart(&material, one.name);
            materials << material;
            found = materialOf.insert(key, int(materials.size() - 1));
        }
        return *found;
    };

    // The nodes are the objects in their order, so a bone's row is its node's.
    QHash<QString, int> boneNodes;
    for (int row = 0; row < objects.size(); ++row)
        if (objects[row].isBone() && objects[row].scale.x() != 0 && objects[row].scale.y() != 0 && objects[row].scale.z() != 0)
            boneNodes.insert(objects[row].key, row);
    QJsonArray skins;
    // Which of the bones that are in the file hold each point, and their nodes.
    const auto holds = [&](const SceneObject &object, const PolyMesh &shape, int nodeOf, QVector<int> *joints) {
        QVector<SkinBone> bones;
        for (const Modifier &modifier : object.modifiers)
            if (modifier.enabled && modifier.type == Modifier::Skin)
                for (const SkinBone &one : modifier.bones)
                    if (const int bone = boneNodes.value(one.bone, -1); bone >= 0)
                        bones << one, *joints << bone;
        int loose = 0;
        SkinWeights weights = skinWeights(shape, bones, &loose);
        if (bones.isEmpty() || loose == shape.vertices.size()) {
            joints->clear();
            return SkinWeights();
        }
        // glTF has no point that nothing holds: the object's own node is a
        // joint too, for what stays with it.
        if (loose > 0) {
            const quint16 own = quint16(joints->size());
            *joints << nodeOf;
            for (qsizetype p = 0; p < weights.size(); ++p)
                if (!(weights.weights[p][0] > 0))
                    weights.bones[p] = {own, 0, 0, 0}, weights.weights[p] = {1, 0, 0, 0};
        }
        return weights;
    };
    // Which point each drawn vertex is: that of its face in its place.
    const auto pointsOf = [](const PolyMesh &shape, const Mesh &drawn) {
        QVector<int> pointOf(drawn.positions.size(), -1);
        for (qsizetype i = 0; i < drawn.indices.size(); ++i) {
            int &point = pointOf[drawn.indices[i]];
            if (point >= 0)
                continue;
            for (int v : shape.faces[drawn.faceOf[i / 3]])
                if (shape.vertices[v] == drawn.positions[drawn.indices[i]])
                    point = v;
        }
        return pointOf;
    };
    // How far each vertex goes. Where most stay, only those that don't are written.
    const auto writeMoves = [&](const QVector<QVector3D> &moves, bool bounds) {
        QVector<quint32> moved;
        QVector3D low = moves.value(0), high = low;
        for (qsizetype i = 0; i < moves.size(); ++i) {
            if (!moves[i].isNull())
                moved << quint32(i);
            for (int axis = 0; axis < 3; ++axis) {
                low[axis] = std::min(low[axis], moves[i][axis]);
                high[axis] = std::max(high[axis], moves[i][axis]);
            }
        }
        QJsonObject entry{{"componentType", Float}, {"count", int(moves.size())}, {"type", "VEC3"}};
        if (bounds) {
            entry.insert("min", toArray(low));
            entry.insert("max", toArray(high));
        }
        const auto put = [&](const QVector3D &move) {
            for (int axis = 0; axis < 3; ++axis)
                append(&bin, move[axis]);
        };
        if (moved.size() * 4 > moves.size() * 3) {
            const qsizetype from = bin.size();
            for (const QVector3D &move : moves)
                put(move);
            entry.insert("bufferView", view(from, ArrayBuffer));
        } else if (!moved.isEmpty()) {
            qsizetype from = bin.size();
            for (quint32 i : std::as_const(moved))
                append(&bin, i);
            const int indices = view(from, 0);
            from = bin.size();
            for (quint32 i : std::as_const(moved))
                put(moves[i]);
            entry.insert("sparse", QJsonObject{{"count", int(moved.size())}, {"indices", QJsonObject{{"bufferView", indices}, {"componentType", UnsignedInt}}},
                                               {"values", QJsonObject{{"bufferView", view(from, 0)}}}});
        }
        accessors << entry;
        return int(accessors.size() - 1);
    };
    // A shape's moves, and how its light changes: a viewer adds the normals up too.
    const auto writeTargets = [&](const PolyMesh &shape, const Mesh &drawn) {
        const QVector<int> pointOf = pointsOf(shape, drawn);
        const auto normalsOf = [&](const QVector<QVector3D> &positions) {
            QVector<QVector3D> normals(positions.size());
            for (qsizetype i = 0; i + 2 < drawn.indices.size(); i += 3) {
                const quint32 a = drawn.indices[i], b = drawn.indices[i + 1], c = drawn.indices[i + 2];
                const QVector3D normal = QVector3D::crossProduct(positions[b] - positions[a], positions[c] - positions[a]);
                for (quint32 corner : {a, b, c})
                    normals[corner] += normal;
            }
            for (QVector3D &normal : normals)
                normal.normalize();
            return normals;
        };
        const QVector<QVector3D> normals = normalsOf(drawn.positions);
        QJsonArray targets;
        for (const ShapeKey &one : shape.shapes) {
            const QVector<QVector3D> moves = movesOf(one, shape.vertices.size());
            QVector<QVector3D> far(drawn.positions.size()), positions = drawn.positions;
            for (qsizetype i = 0; i < far.size(); ++i)
                if (pointOf[i] >= 0)
                    positions[i] += far[i] = moves[pointOf[i]];
            QVector<QVector3D> turned = normalsOf(positions);
            for (qsizetype i = 0; i < turned.size(); ++i) {
                turned[i] -= normals[i];
                // What rounding makes of a face that stays isn't worth its bytes.
                if (turned[i].lengthSquared() < 1e-10f)
                    turned[i] = {};
            }
            targets << QJsonObject{{"POSITION", writeMoves(far, true)}, {"NORMAL", writeMoves(turned, false)}};
        }
        return targets;
    };
    const auto writeWeights = [&](const PolyMesh &shape, const Mesh &drawn, const SkinWeights &held, QJsonObject *attributes) {
        const QVector<int> pointOf = pointsOf(shape, drawn);
        qsizetype from = bin.size();
        for (int point : std::as_const(pointOf))
            for (int i = 0; i < mostInfluences; ++i) {
                const quint16 joint = point < 0 ? 0 : held.bones[point][size_t(i)];
                bin += char(joint & 0xff), bin += char(joint >> 8);
            }
        accessors << QJsonObject{{"bufferView", view(from, ArrayBuffer)}, {"componentType", 5123}, {"count", int(pointOf.size())}, {"type", "VEC4"}};
        attributes->insert("JOINTS_0", int(accessors.size() - 1));
        from = bin.size();
        for (int point : std::as_const(pointOf)) {
            for (int i = 0; i < mostInfluences; ++i)
                append(&bin, point < 0 ? (i == 0 ? 1.f : 0.f) : held.weights[point][size_t(i)]);
        }
        accessors << QJsonObject{{"bufferView", view(from, ArrayBuffer)}, {"componentType", Float}, {"count", int(pointOf.size())}, {"type", "VEC4"}};
        attributes->insert("WEIGHTS_0", int(accessors.size() - 1));
    };

    for (const SceneObject &object : objects) {
        // Qt's quaternion is scalar first; glTF's puts it last.
        const QQuaternion rotation = QQuaternion::fromEulerAngles(object.rotation).normalized();
        QJsonObject node{{"name", object.name},
                         {"translation", toArray(object.position)},
                         {"rotation", QJsonArray{double(rotation.x()), double(rotation.y()), double(rotation.z()),
                                                 double(rotation.scalar())}},
                         {"scale", toArray(object.scale)}};
        // A joint is a node like any other; what makes it one is the skin.
        // How long a bone is, glTF has no word for.
        if (object.isBone()) {
            node.insert("extras", QJsonObject{{"omablend", QJsonObject{{"length", double(object.length)}}}});
            roots << int(nodes.size());
            nodes << node;
            continue;
        }
        // Neither has a shape: the node says where it is, and which it is.
        if (object.isLight() || object.isCamera()) {
            if (object.isLight()) {
                node.insert("extensions", QJsonObject{{"KHR_lights_punctual", QJsonObject{{"light", int(lights.size())}}}});
                lights << gltfLight(object, changesOverTime(object, Channel::Visible, animated[int(&object - objects.constData())]));
            } else {
                node.insert("camera", int(cameras.size()));
                cameras << gltfCamera(object, aspect);
            }
            roots << int(nodes.size());
            nodes << node;
            continue;
        }
        ++counted.objects;

        // A mirroring scale needs nothing here: glTF has the viewer wind a
        // node's triangles the other way when its transform mirrors them.
        // A mesh's own coordinates go along whether or not it has a texture,
        // for the next program to use, and as they are when it has none.
        PolyMesh shape = evaluatedMesh(object);
        // Its shapes go along as they come through its modifiers, and the mesh as
        // it is with none of them.
        if (!object.mesh.shapes.isEmpty()) {
            PolyMesh plain;
            QVector<ShapeKey> shapes;
            QString why;
            if (shapesThrough(object, object.modifiers.size(), &plain, &shapes, &why) && plain.faces == shape.faces) {
                shape = plain;
                shape.shapes = shapes;
            } else {
                shape = withoutShapes(shape);
            }
        }
        const WornMaterials worn = wornMaterials(object);
        // The mesh is written as it is at rest, and how the bones hold it: a
        // viewer has each point where the bones take it, wherever the node is.
        QVector<int> joints;
        const SkinWeights held = object.hasSkin() ? holds(object, shape, int(nodes.size()), &joints) : SkinWeights();
        // One primitive for each material, all of one mesh, so that it is one
        // object in the next program too.
        QHash<int, Mesh> whole;
        QVector<QPair<int, int>> key;
        QJsonArray primitives;
        for (const WornMaterial &one : worn.list) {
            const SurfaceMaterial &surface = one.material;
            // A textured surface's coordinates are the window's (see
            // texcoords.h), made at the object's own scale.
            const SceneTexture &texture = surface.texture;
            const int colorTexture = colorFor(texture);
            std::optional<TextureMapping> mapping;
            if (colorTexture >= 0 || ownTextureCoordinates(shape) || textureFor(texture.normalMap(), liesOnce(texture.fit)) >= 0 || roughFor(texture) >= 0
                || occlusionFor(texture) >= 0 || (surface.emission > 0 && textureFor(texture.emission, liesOnce(texture.fit)) >= 0))
                mapping = textureMapping(object.kind, object.scale, texture);
            const int kind = like.numberOf(shape, drawnShading(object), mapping);
            QVector<int> piece{kind};
            if (worn.list.size() > 1) {
                piece << one.part;
                if (one.part == 0)
                    for (const WornMaterial &other : worn.list)
                        piece << other.part;
            }
            auto geometry = geometries.constFind(piece);
            if (geometry == geometries.constEnd()) {
                // Each piece is cut from the whole surface, laid as this
                // material's texture lies: its normals then run on across the
                // seam, and the coordinates are its own.
                auto surfaceOf = whole.constFind(kind);
                if (surfaceOf == whole.constEnd())
                    surfaceOf = whole.insert(kind, mapping ? triangulateTextured(shape, drawnShading(object), *mapping)
                                                           : triangulate(shape, drawnShading(object)));
                const Mesh drawn = trianglesOfPart(*surfaceOf, worn.ofFaces, one.part);
                Geometry written = write(drawn);
                if (written.indices >= 0 && !shape.shapes.isEmpty())
                    written.targets = writeTargets(shape, drawn);
                geometry = geometries.insert(piece, written);
            }
            if (geometry->indices < 0)
                continue;
            const int material = materialFor(one, geometry->texcoords >= 0, colorTexture);
            QJsonObject attributes{{"POSITION", geometry->positions}, {"NORMAL", geometry->normals}};
            if (geometry->texcoords >= 0)
                attributes.insert("TEXCOORD_0", geometry->texcoords);
            if (!held.isEmpty()) {
                // Not there yet when another object's points were as good.
                if (!whole.contains(kind))
                    whole.insert(kind, mapping ? triangulateTextured(shape, drawnShading(object), *mapping) : triangulate(shape, drawnShading(object)));
                const Mesh drawn = trianglesOfPart(whole.value(kind), worn.ofFaces, one.part);
                writeWeights(shape, drawn, held, &attributes);
                key << QPair<int, int>(attributes.value("JOINTS_0").toInt(), -1);
            }
            QJsonObject primitive{{"attributes", attributes}, {"indices", geometry->indices}, {"material", material}, {"mode", Triangles}};
            if (!geometry->targets.isEmpty())
                primitive.insert("targets", geometry->targets);
            primitives << primitive;
            key << QPair<int, int>(geometry->positions, material);
            counted.vertices += geometry->vertices;
            counted.triangles += geometry->triangles;
        }
        if (!primitives.isEmpty()) {
            auto made = meshOf.constFind(key);
            if (made == meshOf.constEnd()) {
                QJsonObject mesh{{"name", object.name}, {"primitives", primitives}};
                if (!shape.shapes.isEmpty()) {
                    QJsonArray names, none;
                    for (const ShapeKey &one : std::as_const(shape.shapes))
                        names << one.name, none << 0;
                    // glTF has no place for their names, and this is where all look.
                    mesh.insert("extras", QJsonObject{{"targetNames", names}});
                    mesh.insert("weights", none);
                }
                meshes << mesh;
                made = meshOf.insert(key, int(meshes.size() - 1));
            }
            node.insert("mesh", *made);
            if (const QVector<float> weights = shapeWeights(object); !shape.shapes.isEmpty() && !weights.isEmpty()) {
                QJsonArray list;
                for (float weight : weights)
                    list << shortest(weight);
                node.insert("weights", list);
            }
            if (!held.isEmpty()) {
                const qsizetype from = bin.size();
                const QMatrix4x4 place = objectTransform(object);
                QJsonArray names;
                for (int joint : std::as_const(joints)) {
                    names << joint;
                    QMatrix4x4 bind = objectTransform(objects[joint]).inverted() * place;
                    // It is told to the last digit to be a matrix that keeps
                    // straight lines straight, which rounding may leave it not.
                    bind.setRow(3, {0, 0, 0, 1});
                    for (int i = 0; i < 16; ++i)
                        append(&bin, bind.constData()[i]);
                }
                accessors << QJsonObject{{"bufferView", view(from, 0)}, {"componentType", Float}, {"count", int(joints.size())}, {"type", "MAT4"}};
                node.insert("skin", int(skins.size()));
                skins << QJsonObject{{"name", object.name}, {"joints", names}, {"inverseBindMatrices", int(accessors.size() - 1)}};
            }
        }
        roots << int(nodes.size());
        nodes << node;
    }
    counted.materials = int(materials.size());
    counted.lights = int(lights.size());
    counted.cameras = int(cameras.size());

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
    put("cameras", cameras);
    put("meshes", meshes);
    put("skins", skins);
    put("materials", materials);
    put("textures", textures);
    put("images", images);
    if (!textures.isEmpty())
        root.insert("samplers", samplers(clamps));
    put("accessors", accessors);
    put("bufferViews", views);
    QJsonArray extensions;
    if (!lights.isEmpty()) {
        extensions << "KHR_lights_punctual";
        root.insert("extensions", QJsonObject{{"KHR_lights_punctual", QJsonObject{{"lights", lights}}}});
    }
    if (emissiveStrength)
        extensions << "KHR_materials_emissive_strength";
    if (glass)
        extensions << "KHR_materials_transmission" << "KHR_materials_ior";
    for (const QJsonValue &extension : std::as_const(layerExtensions))
        extensions << extension;
    if (!extensions.isEmpty())
        root.insert("extensionsUsed", extensions);
    if (!bin.isEmpty())
        root.insert("buffers", QJsonArray{QJsonObject{{"byteLength", int(bin.size())}}});
    return {root, bin, counted};
}

// glTF has no light that shines from a surface, so an area light has no node:
// a point light in its place would light the scene otherwise than here.
bool hasNode(const SceneObject &object) {
    return object.isExported() || (object.wanted && ((object.isLight() && object.kind != u"area") || object.isCamera() || object.isBone()));
}

QByteArray packGlb(const QJsonObject &root, QByteArray bin) {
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
    return glb;
}
} // namespace

namespace {
// How much of its shapes each object shows over the range, as a channel of the
// one animation; how many objects that is.
int appendShapes(Gltf *gltf, const QVector<SceneObject> &objects, const QVector<int> &nodeIndex, const Timing &timing) {
    const QJsonArray nodes = gltf->json.value("nodes").toArray(), meshes = gltf->json.value("meshes").toArray();
    QVector<int> rows;
    for (int row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        const bool changes = std::any_of(object.tracks.cbegin(), object.tracks.cend(), [](const Track &track) { return track.channel == Channel::Shape; })
            || std::any_of(object.rig.shapes.cbegin(), object.rig.shapes.cend(), [](const RigShape &shape) { return !shape.text.isEmpty(); });
        if (nodeIndex[row] < 0 || !changes)
            continue;
        const QJsonObject mesh = meshes.at(nodes.at(nodeIndex[row]).toObject().value("mesh").toInt(-1)).toObject();
        if (!mesh.value("primitives").toArray().at(0).toObject().value("targets").toArray().isEmpty())
            rows << row;
    }
    if (rows.isEmpty())
        return 0;
    const int frames = std::max(1, timing.last - timing.first + 1);
    QVector<QVector<float>> over(rows.size());
    QVector<bool> moves(rows.size(), false);
    for (int k = 0; k < frames; ++k) {
        const QVector<SceneObject> shown = shownScene(objects, timing.first + k);
        for (qsizetype i = 0; i < rows.size(); ++i) {
            QVector<float> weights = shapeWeights(shown[rows[i]]);
            weights.resize(objects[rows[i]].mesh.shapes.size());
            for (qsizetype s = 0; s < weights.size() && k > 0; ++s)
                moves[i] |= weights[s] != over[i][s];
            over[i] << weights;
        }
    }
    QJsonArray views = gltf->json.value("bufferViews").toArray(), accessors = gltf->json.value("accessors").toArray(), animations = gltf->json.value("animations").toArray();
    QByteArray &bin = gltf->bin;
    pad(&bin, '\0');
    const auto numbers = [&](const QVector<float> &values) {
        const qsizetype from = bin.size();
        for (float value : values)
            append(&bin, value);
        views << QJsonObject{{"buffer", 0}, {"byteOffset", int(from)}, {"byteLength", int(bin.size() - from)}};
        accessors << QJsonObject{{"bufferView", int(views.size() - 1)}, {"componentType", Float}, {"count", int(values.size())}, {"type", "SCALAR"}};
        return int(accessors.size() - 1);
    };
    QJsonObject animation = animations.isEmpty() ? QJsonObject{{"name", "Animation"}} : animations[0].toObject();
    QJsonArray channels = animation.value("channels").toArray(), samplers = animation.value("samplers").toArray();
    // The time line the places have, where there is one.
    int times = samplers.isEmpty() ? -1 : samplers[0].toObject().value("input").toInt();
    int animated = 0;
    for (qsizetype i = 0; i < rows.size(); ++i) {
        // One that stays has it all said by its node, unless a key has it
        // stay at something else than it has at rest.
        QVector<float> rest = shapeWeights(objects[rows[i]]);
        rest.resize(objects[rows[i]].mesh.shapes.size());
        if (!moves[i] && over[i].mid(0, rest.size()) == rest)
            continue;
        if (times < 0) {
            QVector<float> line;
            for (int k = 0; k < frames; ++k)
                line << float(k / double(std::max(timing.fps, 1)));
            times = numbers(line);
            QJsonObject entry = accessors[times].toObject();
            entry.insert("min", QJsonArray{0.0});
            entry.insert("max", QJsonArray{double(line.last())});
            accessors[times] = entry;
        }
        const int node = nodeIndex[rows[i]];
        animated += std::none_of(channels.cbegin(), channels.cend(), [&](const QJsonValue &one) { return one.toObject().value("target").toObject().value("node").toInt() == node; });
        samplers << QJsonObject{{"input", times}, {"output", numbers(over[i])}, {"interpolation", "LINEAR"}};
        channels << QJsonObject{{"sampler", int(samplers.size() - 1)}, {"target", QJsonObject{{"node", node}, {"path", "weights"}}}};
    }
    if (channels.isEmpty())
        return 0;
    animation.insert("channels", channels);
    animation.insert("samplers", samplers);
    if (animations.isEmpty())
        animations << animation;
    else
        animations[0] = animation;
    gltf->json.insert("animations", animations);
    gltf->json.insert("bufferViews", views);
    gltf->json.insert("accessors", accessors);
    gltf->json.insert("buffers", QJsonArray{QJsonObject{{"byteLength", int(bin.size())}}});
    return animated;
}
} // namespace

QVector<SceneObject> gltfObjects(const QVector<SceneObject> &objects) {
    QVector<SceneObject> written;
    for (const SceneObject &object : objects)
        if (hasNode(object))
            written << object;
    return written;
}

QByteArray glbBytes(const QVector<SceneObject> &objects, GltfCounts *counts, float aspect) {
    Gltf gltf = gltfOf(objects, aspect);
    if (counts)
        *counts = gltf.counts;
    nameMaterials(&gltf.json);
    evenOutBumps(&gltf.json, &gltf.bin, objects);
    nestNodes(&gltf.json, &gltf.bin, objects);
    return packGlb(gltf.json, gltf.bin);
}

QByteArray sceneGlbBytes(const QVector<SceneObject> &objects, const Timing &timing, GltfCounts *counts, float aspect, QStringList *leftOut) {
    const QVector<SceneObject> still = aimedAtRest(objects, timing.first);
    Gltf gltf = gltfOf(gltfObjects(still), aspect);
    if (leftOut)
        *leftOut = leftOutForRoom(objects) + gltfLeftOut(objects);
    QVector<int> nodeIndex;
    int next = 0;
    for (const SceneObject &object : objects)
        nodeIndex << (hasNode(object) ? next++ : -1);
    // The motion is worked out over every object, so one carried by a parent
    // that isn't in the file moves; only those that are, in list order, get
    // channels.
    if (isAnimated(objects)) {
        QVector<Pose> written;
        for (const SceneObject &object : still)
            written << restPose(object);
        gltf.counts.animated = appendAnimation(&gltf.json, &gltf.bin, animatedNodes(objects), nodeIndex, timing, written);
        gltf.counts.animated += appendShapes(&gltf, objects, nodeIndex, timing);
        if (gltf.counts.animated > 0)
            gltf.counts.frames = std::max(1, timing.last - timing.first + 1);
    }
    nameMaterials(&gltf.json);
    evenOutBumps(&gltf.json, &gltf.bin, still, nodeIndex);
    const QVector<int> rehung = nestNodes(&gltf.json, &gltf.bin, still, nodeIndex);
    if (leftOut)
        *leftOut += gltfRehung(objects, rehung, nodeIndex);
    if (counts)
        *counts = gltf.counts;
    return packGlb(gltf.json, gltf.bin);
}

bool writeGlb(const QVector<SceneObject> &objects, const QString &path, QString *detail) {
    return writeGlbBytes(glbBytes(objects), path, detail);
}

bool writeGlbBytes(const QByteArray &data, const QString &path, QString *detail) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        *detail = file.errorString();
        return false;
    }
    return true;
}
