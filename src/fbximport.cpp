#include "fbximport.h"

#include "attributes.h"
#include "gltfimport.h"
#include "importimages.h"
#include "importmotion.h"
#include "importparts.h"
#include "lights.h"
#include "meshedit.h"
#include "picking.h"
#include "skin.h"
#include "smoothing.h"
#include "texcoords.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QtMath>
#include <algorithm>
#include <limits>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

#include <ufbx.h>

namespace {
constexpr size_t maxNodes = 200 * 1000;
constexpr uint32_t maxDepth = 5000;
// Corners and vertices gone through in all, as a small file can place one mesh
// any number of times.
constexpr qint64 maxElements = 8 * maxGltfFaces;
// The most of a mesh's texture coordinates looked through for the ones an
// image names, for each piece of each mesh; tools write up to eight.
constexpr size_t mostUvSets = 64;
// Of weights and shapes together, a number for each point of each that has one.
constexpr qint64 maxHeld = 64ll * 1024 * 1024;
// How many times anything in the file is worked out for its motion.
constexpr qint64 maxPlacings = 2 * 1000 * 1000;
// How many shapes that change are followed, of all objects together: each takes
// room of its own, even for one frame.
constexpr qint64 maxWeighed = maxWeighings / 16;

QString text(const ufbx_string &string) { return QString::fromUtf8(string.data, qsizetype(string.length)); }
QString nameOf(const ufbx_string &string) { return text(string).trimmed(); }

// A number of the file's, held to what it may be.
double within(double value, double least, double most, double otherwise) {
    return std::isfinite(value) ? std::clamp(value, least, most) : otherwise;
}
double unit(double value, double otherwise = 0) { return within(value, 0, 1, otherwise); }

Place placeOf(const ufbx_matrix &matrix) {
    Place place;
    for (int c = 0; c < 3; ++c) {
        const ufbx_vec3 &column = matrix.cols[c];
        place.m[0][c] = column.x, place.m[1][c] = column.y, place.m[2][c] = column.z;
    }
    place.at[0] = matrix.cols[3].x, place.at[1] = matrix.cols[3].y, place.at[2] = matrix.cols[3].z;
    return place;
}

// The same place with its shape that many times larger.
Place enlarged(Place place, double times) {
    for (auto &row : place.m)
        for (double &part : row)
            part *= times;
    return place;
}

// An FBX camera looks along +X and a light shines along -Y, each with an up of
// its own; Omablend's both look along -Z with Y up.
// In a left-handed file the whole scene was mirrored along X, so a camera's
// way is mirrored with it.
Place cameraTurn(bool mirrored) {
    Place turn;
    const double x = mirrored ? 1 : -1;
    const double m[3][3] = {{0, 0, x}, {0, 1, 0}, {1, 0, 0}};
    std::copy(&m[0][0], &m[0][0] + 9, &turn.m[0][0]);
    return turn;
}
Place lightTurn() {
    Place turn;
    const double m[3][3] = {{1, 0, 0}, {0, 0, 1}, {0, -1, 0}};
    std::copy(&m[0][0], &m[0][0] + 9, &turn.m[0][0]);
    return turn;
}

// Which of a mesh's texture coordinates an image lies by, and how it is moved
// there.
struct Laying {
    QString set; // Empty for the first.
    bool moved = false;
    double m[2][3] = {{1, 0, 0}, {0, 1, 0}};
    bool repeats[2] = {true, true};

    bool isLike(const Laying &other) const {
        return set == other.set && std::equal(&m[0][0], &m[0][0] + 6, &other.m[0][0]);
    }
    void lay(double *u, double *v) const {
        if (!moved)
            return;
        const double x = *u, y = *v;
        *u = m[0][0] * x + m[0][1] * y + m[0][2];
        *v = m[1][0] * x + m[1][1] * y + m[1][2];
    }
};

// How Blender's exporter means what it writes of a moved image. The numbers are
// those of its Mapping node, which stretches, then turns, then moves; FBX has it
// the other way about and in degrees, where Blender writes radians.
void blenderLaying(const ufbx_props *props, Laying *laying) {
    const ufbx_vec3 none = {{{0, 0, 0}}}, one = {{{1, 1, 1}}};
    const ufbx_vec3 move = ufbx_find_vec3(props, "Translation", none), turn = ufbx_find_vec3(props, "Rotation", none),
                    size = ufbx_find_vec3(props, "Scaling", one);
    // What it writes for a stretch of nothing is 1, so 0 isn't one of its own.
    const double u = size.x != 0 ? 1 / size.x : 1, v = size.y != 0 ? 1 / size.y : 1;
    const double sine = std::sin(-turn.z), cosine = std::cos(-turn.z);
    const double rows[6] = {cosine * u, -sine * v, move.x, sine * u, cosine * v, move.y};
    if (std::all_of(rows, rows + 6, [](double part) { return std::abs(part) <= farthest; })) {
        laying->moved = true;
        std::copy(rows, rows + 6, &laying->m[0][0]);
    }
}

struct Surface {
    QColor color;
    SurfaceMaterial material;
    Laying laying;
    QString name;
};

// An image's bytes, and what it is called.
struct Picture {
    QByteArray bytes;
    QString name;
};

class Reader {
public:
    Reader(const QString &path, qint64 limit) : m_info(path), m_limit(limit) {}

    bool read(const QString &path);
    QVector<SceneObject> objects; // `parent` is a row of these, counted from 1.
    std::optional<Timing> timing; // Of its motion, where it has any.
    int droppedFaces = 0;
    ImageStore images;
    SceneError error; // Without the file's name.
    QStringList leftOut() const;

private:
    // How a picture is wanted, for the marks to be kept by.
    enum Use { AsColor, AsNormal, AsRoughness, AsGloss, AsMetallic, AsOcclusion, AsOpacity, AsOwnAlpha };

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
    bool load(const QByteArray &file);
    void settleUnit();
    bool findBones();
    bool readMotion();
    bool addNode(const ufbx_node *node, int above, int *row);
    bool addMesh(const ufbx_node *node, int above);
    bool readMesh(const ufbx_node *node, const Place &inner, PolyMesh *out, QVector<const ufbx_material *> *worn, QVector<int> *ofFaces,
                  std::vector<int> *vertexAt, std::optional<ShadingFound> *shading);
    bool takeSkin(const ufbx_mesh *mesh, const std::vector<int> &vertexAt, SceneObject *object);
    bool takeShapes(const ufbx_mesh *mesh, const Place &inner, const std::vector<int> &vertexAt, SceneObject *object);
    bool addObject(const SceneObject &object);
    void addCamera(const ufbx_node *node, int above);
    void addLight(const ufbx_node *node, int above);
    const Surface &surface(const ufbx_material *material);
    void readTextures(const ufbx_material *material, Surface *surface);
    bool fileOf(const ufbx_texture *texture, QByteArray *out, QString *why);
    // The picture a material's map has, or none, once the reason is noted.
    Picture picture(const ufbx_texture *texture, Surface *surface, bool *laid);
    QString markOf(const Picture &picture, Use use);
    void gone(const QString &name, const QString &why) { noteTexture(&m_left.textures, name.left(60) + " (" + why + ")"); }

    struct Freer {
        void operator()(ufbx_scene *scene) const { ufbx_free_scene(scene); }
    };
    std::unique_ptr<ufbx_scene, Freer> m_scene;
    QFileInfo m_info;
    qint64 m_limit;
    qint64 m_bytes = 0; // Read from files, in all.
    qint64 m_elements = 0;
    qint64 m_facesRead = 0;
    qint64 m_facesPlaced = 0;
    bool m_blender = false; // Whether Blender's own exporter wrote it.
    double m_inShapes = 1; // How much of the unit goes into the shapes.
    QHash<const ufbx_node *, ImportedBone> m_bones; // What each joint becomes.
    QVector<const ufbx_node *> m_nodeOf;            // Of each object.
    qint64 m_held = 0;
    // This hands out its entries, which adding another never moves.
    std::unordered_map<const ufbx_material *, Surface> m_surfaces;
    QHash<QString, QByteArray> m_files; // Images beside this file, by path.
    QHash<QPair<const char *, int>, QString> m_marks;
    QVector<QPair<int, double>> m_intensities; // A light's row, and its strength in the file.

    struct {
        QStringList textures;
        QStringList maps;
        QStringList crowded; // Objects with more materials than they may have.
        QStringList shadedNear; // Objects with the nearest to their normals.
        bool layings = false, cutouts = false, unlaid = false, edges = false, layers = false;
        bool colors = false, skins = false, morphs = false, caches = false, between = false, broken = false, manyShapes = false, animation = false, longMotion = false, lines = false, curves = false,
             stereo = false, areas = false, levels = false, groups = false, fits = false, subdivision = false;
        QStringList clips;
        QString clip; // The motion taken, where there were others.
    } m_left;
};

bool Reader::load(const QByteArray &file) {
    ufbx_load_opts options = {};
    options.temp_allocator.memory_limit = size_t(maxFbxMemory);
    options.result_allocator.memory_limit = size_t(maxFbxMemory);
    options.file_format = UFBX_FILE_FORMAT_FBX;
    options.load_external_files = false;
    options.use_blender_pbr_material = true;
    options.skip_skin_vertices = true;
    options.skip_mesh_parts = true;
    options.node_depth_limit = maxDepth;
    // A bad number is told apart from a good one rather than made into one.
    options.index_error_handling = UFBX_INDEX_ERROR_HANDLING_NO_INDEX;
    options.target_axes = ufbx_axes_right_handed_y_up;
    options.target_unit_meters = 1;
    // A left-handed file is a mirror image, which no turning makes right.
    options.handedness_conversion_axis = UFBX_MIRROR_AXIS_X;
    ufbx_error failure = {};
    m_scene.reset(ufbx_load_memory(file.constData(), size_t(file.size()), &options, &failure));
    if (m_scene)
        return true;
    // One key that makes no sense has all of the file refused, and the shapes
    // may be whole all the same.
    if (failure.type == UFBX_ERROR_UNKNOWN) {
        options.ignore_animation = true;
        m_scene.reset(ufbx_load_memory(file.constData(), size_t(file.size()), &options, &failure));
        if (m_scene) {
            m_left.broken = true;
            return true;
        }
    }
    switch (failure.type) {
    case UFBX_ERROR_EMPTY_FILE:
    case UFBX_ERROR_UNRECOGNIZED_FILE_FORMAT: return refuse("it isn't an FBX file.");
    case UFBX_ERROR_OUT_OF_MEMORY:
    case UFBX_ERROR_MEMORY_LIMIT:
    case UFBX_ERROR_ALLOCATION_LIMIT:
        return refuse(QString("it takes more than %1 MB of memory to read.").arg(maxFbxMemory / (1024 * 1024)));
    case UFBX_ERROR_NODE_DEPTH_LIMIT:
        return refuse(QString("its nodes are more than %1 deep, more than Omablend imports.").arg(maxDepth));
    case UFBX_ERROR_UNSUPPORTED_VERSION: return refuse("it is of a version of FBX Omablend doesn't read.");
    default:
        // Any few words read as the beginning of a text file.
        return refuse(failure.type == UFBX_ERROR_TRUNCATED_FILE && file.startsWith("Kaydara FBX Binary")
                          ? "it is cut short."
                          : "it isn't an FBX file, or is a broken one.");
    }
}

bool Reader::read(const QString &path) {
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return refuse(file.errorString());
        if (file.size() > m_limit)
            return tooLarge();
        // One byte past the limit, as readObj() does, for a file still growing.
        const QByteArray bytes = file.read(m_limit + 1);
        m_bytes = bytes.size();
        if (m_bytes > m_limit)
            return tooLarge();
        if (file.error() != QFileDevice::NoError)
            return refuse(file.errorString());
        if (!load(bytes))
            return false;
    }
    if (m_scene->nodes.count > maxNodes)
        return refuse(QString("it has more than %1 nodes, more than Omablend imports.").arg(maxNodes));
    m_blender = m_scene->metadata.exporter == UFBX_EXPORTER_BLENDER_BINARY;
    settleUnit();
    if (!findBones())
        return false;

    // Parents before their children, and those in the file's order. above is
    // the nearest object over a node, by its row from 1, and skipped whether
    // there is a node between that isn't kept.
    struct Waiting {
        const ufbx_node *node;
        int above;
        bool skipped;
    };
    std::vector<Waiting> waiting{{m_scene->root_node, 0, false}};
    while (!waiting.empty()) {
        const Waiting next = waiting.back();
        waiting.pop_back();
        int row = 0;
        if (!next.node->is_root && !addNode(next.node, next.above, &row))
            return false;
        while (m_nodeOf.size() < objects.size())
            m_nodeOf << next.node;
        if (row > 0 && next.skipped)
            m_left.groups = true;
        size_t children = next.node->children.count;
        if (next.node->attrib_type == UFBX_ELEMENT_LOD_GROUP && children > 1) {
            // The levels all stand in the same place, the finest first.
            m_left.levels = true;
            children = 1;
        }
        for (size_t i = children; i-- > 0;)
            waiting.push_back({next.node->children.data[i], row > 0 ? row : next.above,
                               row == 0 && (next.skipped || (!next.node->is_root && !next.node->bone))});
    }
    if (m_facesPlaced == 0) {
        error = {SceneError::ImportNoFaces, {}};
        return false;
    }
    balanceLights(&objects, m_intensities);
    return readMotion();
}

// The joints that hold a mesh, as they stood when it was bound to them, and what else
// is a bone, which stands to those as it does in the file.
bool Reader::findBones() {
    QHash<const ufbx_node *, Place> bound;
    for (const ufbx_skin_cluster *cluster : m_scene->skin_clusters)
        if (const ufbx_node *node = cluster->bone_node; node && !node->is_root && !bound.contains(node)) {
            Place place = placeOf(cluster->bind_to_world);
            if (!place.isWithinReach())
                return refuse(QString("its node \"%1\" is too far away or too large.").arg(nameOf(node->name).left(60)));
            // One bound flat, as nothing is, stands as it does now.
            if (std::abs(volumeOf(place)) < 1e-30)
                place = placeOf(node->node_to_world);
            bound.insert(node, place);
        }
    QVector<ImportedBone> bones;
    QVector<const ufbx_node *> nodes;
    QHash<const ufbx_node *, int> placeIn;
    // Sorted by how deep they are, so each comes after what it hangs from.
    for (const ufbx_node *node : m_scene->nodes) {
        if (node->is_root || (!node->bone && !bound.contains(node)))
            continue;
        const ufbx_node *above = node->parent;
        while (above && !placeIn.contains(above))
            above = above->parent;
        ImportedBone bone;
        bone.name = nameOf(node->name);
        bone.parent = above ? placeIn.value(above) : -1;
        const auto found = bound.constFind(node);
        if (found != bound.cend()) {
            bone.bound = *found;
        } else if (above) {
            const ufbx_matrix back = ufbx_matrix_invert(&above->node_to_world);
            bone.bound = bones[bone.parent].bound * placeOf(ufbx_matrix_mul(&back, &node->node_to_world));
        } else {
            bone.bound = placeOf(node->node_to_world);
        }
        if (!bone.bound.isWithinReach())
            return refuse(QString("its node \"%1\" is too far away or too large.").arg(bone.name.left(60)));
        placeIn.insert(node, int(bones.size()));
        bones << bone;
        nodes << node;
        if (bones.size() > maxGltfObjects)
            return refuse(QString("it has more than %1 objects, more than Omablend imports.").arg(maxGltfObjects));
    }
    standBones(&bones);
    for (qsizetype i = 0; i < bones.size(); ++i)
        m_bones.insert(nodes[i], bones[i]);
    return true;
}

// What the file has move: where each object is at every frame, as keys. A file may
// have many animations. The one that moves the most of what came in is taken, and
// with it any that are of other things altogether, as Blender writes one for each
// object.
bool Reader::readMotion() {
    if (m_left.broken)
        return true;
    // The nodes that carry something that is here.
    std::vector<bool> carries(m_scene->nodes.count, false);
    for (const ufbx_node *of : std::as_const(m_nodeOf))
        for (const ufbx_node *node = of; node && !carries[node->typed_id]; node = node->parent)
            carries[node->typed_id] = true;
    struct Take {
        const ufbx_anim_stack *stack;
        QSet<const ufbx_element *> keyed, changed; // What has keys, and what those move.
        double begin = std::numeric_limits<double>::infinity(), end = -begin; // By its keys.
        bool others = false; // Whether it changes anything but places and shapes.
    };
    std::vector<Take> takes;
    qsizetype best = -1;
    qint64 looked = 0;
    for (const ufbx_anim_stack *stack : m_scene->anim_stacks) {
        Take take{stack, {}, {}};
        for (const ufbx_anim_layer *layer : stack->layers)
            for (const ufbx_anim_prop &prop : layer->anim_props) {
                bool changes = false;
                for (const ufbx_anim_curve *curve : prop.anim_value->curves) {
                    if (!curve || curve->keyframes.count == 0)
                        continue;
                    // One curve can be named any number of times.
                    if ((looked += qint64(curve->keyframes.count)) > maxElements) {
                        m_left.broken = true;
                        return true;
                    }
                    const ufbx_keyframe &first = curve->keyframes.data[0];
                    changes = changes || std::any_of(curve->keyframes.begin(), curve->keyframes.end(), [&](const ufbx_keyframe &key) { return key.value != first.value; });
                    take.begin = std::min(take.begin, first.time);
                    take.end = std::max(take.end, curve->keyframes.data[curve->keyframes.count - 1].time);
                }
                const QString what = text(prop.prop_name);
                const bool node = prop.element->type == UFBX_ELEMENT_NODE && what.startsWith("Lcl ");
                if (node ? !carries[prop.element->typed_id] : prop.element->type != UFBX_ELEMENT_BLEND_CHANNEL || what != "DeformPercent") {
                    // Blender writes keys for a lens that stays as it is, and those
                    // of a shape once more as a number of its mesh.
                    take.others = take.others || (changes && !node && prop.element->type != UFBX_ELEMENT_MESH);
                    continue;
                }
                take.keyed.insert(prop.element);
                if (changes)
                    take.changed.insert(prop.element);
            }
        // Not every file says how long it is, and then its keys do.
        if (stack->time_end > stack->time_begin)
            take.begin = stack->time_begin, take.end = stack->time_end;
        if (take.keyed.isEmpty()) {
            m_left.animation = m_left.animation || take.others;
            continue;
        }
        const auto worth = [&](const Take &one) { return std::make_pair(one.changed.size(), int(one.stack->anim == m_scene->anim)); };
        if (best < 0 || worth(take) > worth(takes[size_t(best)]))
            best = qsizetype(takes.size());
        takes.push_back(take);
    }
    if (best < 0)
        return true;
    std::swap(takes[0], takes[size_t(best)]);
    const auto called = [](const Take &take) { return nameOf(take.stack->name).isEmpty() ? QStringLiteral("one without a name") : nameOf(take.stack->name).left(60); };
    m_left.clip = called(takes[0]);
    QSet<const ufbx_element *> keyed;
    std::vector<uint32_t> layers;
    double begin = takes[0].begin, end = takes[0].end;
    for (const Take &take : takes) {
        if (keyed.intersects(take.keyed)) {
            if (!take.changed.isEmpty() && m_left.clips.size() < 20)
                m_left.clips << called(take);
            continue;
        }
        keyed.unite(take.keyed);
        m_left.animation = m_left.animation || take.others;
        begin = std::min(begin, take.begin);
        end = std::max(end, take.end);
        for (const ufbx_anim_layer *layer : take.stack->layers)
            layers.push_back(layer->typed_id);
    }
    ufbx_anim_opts joined = {};
    joined.layer_ids.data = layers.data();
    joined.layer_ids.count = layers.size();
    struct Stopper {
        void operator()(ufbx_anim *anim) const { ufbx_free_anim(anim); }
    };
    const std::unique_ptr<ufbx_anim, Stopper> anim(ufbx_create_anim(m_scene.get(), &joined, nullptr));
    if (!anim) {
        m_left.broken = true;
        return true;
    }
    std::vector<bool> placed(m_scene->nodes.count, false);
    bool shaped = false;
    for (const ufbx_element *element : std::as_const(keyed)) {
        if (element->type == UFBX_ELEMENT_NODE)
            placed[element->typed_id] = true;
        else
            shaped = true;
    }

    const double rate = m_scene->settings.frames_per_second;
    const int fps = std::isfinite(rate) && rate >= 1 ? clamped({1, 2, int(std::min(std::round(rate), 1000.0))}).fps : 30;
    const double whole = std::floor((end - begin) * fps + 0.01) + 1;
    if (!std::isfinite(begin) || !(whole >= 1))
        return true;
    // Everything in the file is worked out again for each frame.
    // And every object that has a mesh with shapes keeps a weight for each that
    // changes, however few elements the file has: many can share one mesh.
    struct Weighed {
        qsizetype row, shape;
        uint32_t channel;
        QVector<float> weights;
    };
    std::vector<Weighed> weighed;
    for (qsizetype row = 0; shaped && row < objects.size(); ++row) {
        const ufbx_mesh *mesh = m_nodeOf[row]->mesh;
        if (!mesh)
            continue;
        qsizetype s = 0; // As takeShapes has them.
        for (const ufbx_blend_deformer *deformer : mesh->blend_deformers)
            for (const ufbx_blend_channel *channel : deformer->channels) {
                if (!channel->target_shape || s >= objects[row].mesh.shapes.size())
                    continue;
                const qsizetype shape = s++;
                if (!keyed.contains(&channel->element))
                    continue;
                if (qint64(weighed.size()) < maxWeighed)
                    weighed.push_back({row, shape, channel->typed_id, {}});
                else
                    m_left.manyShapes = true;
            }
    }
    const double most = std::min(double(maxPlacings) / double(std::max<size_t>(1, m_scene->elements.count)),
                                 std::floor(double(maxWeighings) / double(std::max<size_t>(1, weighed.size()))));
    const int frames = int(std::clamp(std::min(whole, most), 1.0, double(maxKeysPerTrack)));
    m_left.longMotion = frames < whole;

    // What moves goes for all below it, and for every bone, since a figure may
    // stand otherwise in the file than it did when it was bound.
    for (const ufbx_node *node : m_scene->nodes)
        if (node->typed_id < placed.size() && (m_bones.contains(node) || (node->parent && placed[node->parent->typed_id])))
            placed[node->typed_id] = true;
    // An object isn't turned as its node is: a bone points another way, and a
    // light shines down its own. What lies between stays the same.
    QVector<QMatrix4x4> between(objects.size());
    QVector<SeenMotion> seen(objects.size());
    QVector<bool> goes(objects.size(), false);
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const ufbx_node *node = m_nodeOf[row];
        // A mesh that bones hold goes where they take it, and not with its node.
        if (!placed[node->typed_id] || objects[row].hasSkin())
            continue;
        goes[row] = true;
        const Place rest = objects[row].isBone() ? m_bones.value(node).bound : placeOf(node->node_to_world);
        bool invertible = false;
        const QMatrix4x4 back = matrixOf(rest).inverted(&invertible);
        if (invertible)
            between[row] = back * objectTransform(objects[row]);
    }
    ufbx_evaluate_opts options = {};
    options.temp_allocator.memory_limit = size_t(maxFbxMemory);
    options.result_allocator.memory_limit = size_t(maxFbxMemory);
    for (int frame = 0; frame < frames; ++frame) {
        const std::unique_ptr<ufbx_scene, Freer> now(ufbx_evaluate_scene(m_scene.get(), anim.get(), begin + frame / double(fps), &options, nullptr));
        if (!now) {
            m_left.broken = true;
            return true;
        }
        for (Weighed &one : weighed)
            one.weights << float(within(now->blend_channels.data[one.channel]->weight, -maxShapeWeight, maxShapeWeight, 0));
        for (qsizetype row = 0; row < objects.size(); ++row) {
            const ufbx_node *node = m_nodeOf[row];
            if (!goes[row])
                continue;
            const Place at = placeOf(now->nodes.data[node->typed_id]->node_to_world);
            if (!at.isWithinReach())
                return refuse(QString("its node \"%1\" is too far away or too large.").arg(nameOf(node->name).left(60)));
            seeAt(objects[row], placeOf(matrixOf(at) * between[row]), &seen[row]);
        }
    }
    for (Weighed &one : weighed)
        seen[one.row].shapes.insert(objects[one.row].mesh.shapes[one.shape].name, std::exchange(one.weights, {}));
    giveMotion(&objects, seen, 1);
    timing = Timing{1, std::max(frames, 2), fps};
    return true;
}

// Whether the file's unit goes into its shapes or stays in the scales of its
// nodes, by the one in the middle of them.
void Reader::settleUnit() {
    const double size = m_scene->metadata.root_scale;
    if (!(size > 0) || !std::isfinite(size) || std::abs(size - 1) < 1e-9)
        return;
    std::vector<double> scales;
    for (const ufbx_node *node : m_scene->nodes)
        if (const double volume = node->mesh ? std::abs(volumeOf(placeOf(node->node_to_world))) : 0; volume > 0 && std::isfinite(volume))
            scales.push_back(std::log(volume) / 3);
    if (scales.empty())
        return;
    auto middle = scales.begin() + qsizetype(scales.size() / 2);
    std::nth_element(scales.begin(), middle, scales.end());
    if (std::abs(*middle - std::log(size)) < std::abs(*middle) - 1e-6)
        m_inShapes = size;
}

bool Reader::addObject(const SceneObject &object) {
    objects << object;
    return objects.size() <= maxGltfObjects
        || refuse(QString("it has more than %1 objects, more than Omablend imports.").arg(maxGltfObjects));
}

// Adds what a node has, and row is where the first of it went, from 1, or 0.
bool Reader::addNode(const ufbx_node *node, int above, int *row) {
    const qsizetype before = objects.size();
    if (!placeOf(node->node_to_world).isWithinReach())
        return refuse(QString("its node \"%1\" is too far away or too large.").arg(nameOf(node->name).left(60)));
    if (const auto bone = m_bones.constFind(node); bone != m_bones.cend()) {
        SceneObject object = boneOf(*bone);
        object.parent = above;
        objects << object;
        // What a joint shows itself hangs from its bone.
        above = int(objects.size());
    }
    if (node->mesh) {
        if (!addMesh(node, above))
            return false;
    } else if (node->camera) {
        addCamera(node, above);
    } else if (node->light) {
        addLight(node, above);
    } else if (node->attrib) {
        switch (node->attrib_type) {
        case UFBX_ELEMENT_LINE_CURVE:
        case UFBX_ELEMENT_NURBS_CURVE:
        case UFBX_ELEMENT_NURBS_SURFACE:
        case UFBX_ELEMENT_NURBS_TRIM_SURFACE:
        case UFBX_ELEMENT_NURBS_TRIM_BOUNDARY:
        case UFBX_ELEMENT_PROCEDURAL_GEOMETRY: m_left.curves = true; break;
        case UFBX_ELEMENT_STEREO_CAMERA: m_left.stereo = true; break;
        default: break;
        }
    }
    if (objects.size() > maxGltfObjects)
        return refuse(QString("it has more than %1 objects, more than Omablend imports.").arg(maxGltfObjects));
    *row = objects.size() > before ? int(before) + 1 : 0;
    return true;
}

// The way a file says a mesh is shaded, by edges that are smooth or not or by groups
// of faces that are smooth together. False when it says neither.
bool smoothingOf(const ufbx_mesh *mesh, const PolyMesh &out, const QVector<uint32_t> &kept, const std::vector<int> &vertexAt, ShadingWay *way) {
    const bool byEdge = mesh->num_edges > 0 && mesh->edge_smoothing.count >= mesh->num_edges && mesh->edges.count >= mesh->num_edges;
    const bool byGroup = mesh->face_smoothing_mask.count >= mesh->num_faces, byFace = !byGroup && mesh->face_smoothing.count >= mesh->num_faces;
    if (!byEdge && !byGroup && !byFace)
        return false;
    // An edge that either has as smooth is.
    const QVector<MeshEdge> edges = meshEdges(out);
    QVector<float> sharp(edges.size(), 1);
    if (byGroup || byFace) {
        std::vector<int> before(size_t(edges.size()), -1);
        for (qsizetype f = 0; f < out.faces.size(); ++f) {
            const Face face = out.faces[f];
            for (qsizetype c = 0; c < face.size(); ++c) {
                const qsizetype at = edgeNumber(edges, makeEdge(face[c], face[(c + 1) % face.size()]));
                const int other = std::exchange(before[size_t(at)], int(f));
                if (other < 0)
                    continue;
                const uint32_t a = kept[f], b = kept[other];
                if (byGroup ? (mesh->face_smoothing_mask.data[a] & mesh->face_smoothing_mask.data[b]) != 0
                            : mesh->face_smoothing.data[a] || mesh->face_smoothing.data[b])
                    sharp[at] = 0;
            }
        }
    }
    const auto vertexOf = [&](uint32_t corner) {
        const uint32_t vertex = corner < mesh->vertex_indices.count ? mesh->vertex_indices.data[corner] : UFBX_NO_INDEX;
        return vertex < vertexAt.size() ? vertexAt[vertex] : -1;
    };
    for (size_t e = 0; byEdge && e < mesh->num_edges; ++e) {
        const int a = vertexOf(mesh->edges.data[e].a), b = vertexOf(mesh->edges.data[e].b);
        if (const qsizetype at = mesh->edge_smoothing.data[e] && a >= 0 && b >= 0 ? edgeNumber(edges, makeEdge(a, b)) : -1; at >= 0)
            sharp[at] = 0;
    }
    // All of them is what flat is, and none what smooth is. The border of an open
    // mesh has nothing on its other side to be parted from.
    std::vector<int> sides(size_t(edges.size()));
    for (const Face face : out.faces)
        for (qsizetype c = 0; c < face.size(); ++c)
            ++sides[size_t(edgeNumber(edges, makeEdge(face[c], face[(c + 1) % face.size()])))];
    qsizetype marked = 0, all = 0;
    for (qsizetype e = 0; e < edges.size(); ++e) {
        if (sides[size_t(e)] < 2)
            sharp[e] = 0;
        all += sides[size_t(e)] >= 2, marked += sharp[e] != 0;
    }
    *way = {marked == all && all > 0 ? Shading::Flat : Shading::Smooth, {}};
    if (marked > 0 && marked < all)
        way->sharp = sharp;
    return true;
}

// A mesh's polygons, moved by inner, which is what the file moves only the shape
// by, the materials they have, in the order the file lists them, and which of
// those each has.
bool Reader::readMesh(const ufbx_node *node, const Place &inner, PolyMesh *out, QVector<const ufbx_material *> *worn, QVector<int> *ofFaces,
                      std::vector<int> *vertices, std::optional<ShadingFound> *shading) {
    const ufbx_mesh *mesh = node->mesh;
    const QString where = QString("its mesh \"%1\"").arg(nameOf(node->name).left(60));
    // Counted before any of it is gone through: what is dropped takes time too.
    m_facesRead += qint64(mesh->num_faces);
    m_elements += qint64(mesh->num_indices) + qint64(mesh->num_vertices);
    if (m_facesRead > maxGltfFaces || m_elements > maxElements)
        return tooManyFaces();
    if (mesh->num_vertices > size_t(std::numeric_limits<int>::max()) || mesh->vertex_indices.count < mesh->num_indices)
        return refuse(where + " can't be read.");

    // A node may give the mesh materials of its own, and one can be there
    // twice. A face that names none it has goes by the last place.
    const ufbx_material_list &materials = node->materials.count > 0 ? node->materials : mesh->materials;
    const auto placeOfFace = [&](size_t f) {
        return std::min(size_t(f < mesh->face_material.count ? mesh->face_material.data[f] : 0), materials.count);
    };
    std::vector<bool> used(materials.count + 1, false);
    for (size_t f = 0; f < mesh->faces.count; ++f) {
        if (mesh->faces.data[f].num_indices < 3)
            m_left.lines = true;
        else
            used[placeOfFace(f)] = true;
    }
    // Each with the coordinates its images lie by.
    struct Look {
        const Surface *surface;
        const ufbx_vertex_vec2 *uvs;
    };
    std::vector<Look> looks;
    std::vector<int> lookOf(used.size(), -1);
    QHash<const ufbx_material *, int> met;
    for (size_t place = 0; place < used.size(); ++place) {
        if (!used[place])
            continue;
        const ufbx_material *material = place < materials.count ? materials.data[place] : nullptr;
        auto at = met.constFind(material);
        if (at == met.constEnd()) {
            Look look{&surface(material), mesh->vertex_uv.exists ? &mesh->vertex_uv : nullptr};
            if (!look.surface->laying.set.isEmpty())
                for (size_t i = 0; i < std::min(mesh->uv_sets.count, mostUvSets); ++i)
                    if (const ufbx_uv_set &set = mesh->uv_sets.data[i]; set.vertex_uv.exists && text(set.name) == look.surface->laying.set)
                        look.uvs = &set.vertex_uv;
            at = met.insert(material, int(looks.size()));
            looks.push_back(look);
            *worn << material;
        }
        lookOf[place] = *at;
    }

    // Where each of the file's vertices is in the mesh being made, and the
    // face it was last met in, so one that comes twice is seen.
    std::vector<int> &vertexAt = *vertices;
    vertexAt.assign(mesh->num_vertices, -1);
    std::vector<uint32_t> metIn(mesh->num_vertices, UFBX_NO_INDEX);
    const bool hasUv = std::any_of(looks.cbegin(), looks.cend(), [](const Look &look) { return look.uvs; });
    QVector<float> laid;
    // A normal goes by what turns areas, so that it stays square to a surface
    // that is stretched.
    const auto cross = [](const Vector &a, const Vector &b) {
        return Vector{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
    };
    const Vector columns[3] = {{inner.m[0][0], inner.m[1][0], inner.m[2][0]}, {inner.m[0][1], inner.m[1][1], inner.m[2][1]}, {inner.m[0][2], inner.m[1][2], inner.m[2][2]}};
    const Vector areas[3] = {cross(columns[1], columns[2]), cross(columns[2], columns[0]), cross(columns[0], columns[1])};
    QVector<QVector3D> normals;
    QVector<uint32_t> kept; // Which of the file's faces each is.
    for (size_t f = 0; f < mesh->faces.count; ++f) {
        const ufbx_face face = mesh->faces.data[f];
        if (face.num_indices < 3)
            continue;
        const int place = lookOf[placeOfFace(f)];
        const Look &look = looks[size_t(place)];
        if (face.index_begin > mesh->num_indices || face.num_indices > mesh->num_indices - face.index_begin)
            return refuse(where + " can't be read.");
        bool folded = false;
        for (uint32_t i = 0; i < face.num_indices; ++i) {
            const uint32_t vertex = mesh->vertex_indices.data[face.index_begin + i];
            if (vertex >= mesh->num_vertices || vertex >= mesh->vertices.count)
                return refuse(where + " names a vertex it doesn't have.");
            folded = folded || metIn[vertex] == f;
            metIn[vertex] = uint32_t(f);
        }
        if (folded) {
            ++droppedFaces;
            continue;
        }
        QVector<int> corners;
        corners.reserve(face.num_indices);
        for (uint32_t i = 0; i < face.num_indices; ++i) {
            const uint32_t corner = face.index_begin + i, vertex = mesh->vertex_indices.data[corner];
            if (vertexAt[vertex] < 0) {
                const ufbx_vec3 &v = mesh->vertices.data[vertex];
                double moved[3];
                for (int r = 0; r < 3; ++r) {
                    moved[r] = inner.m[r][0] * v.x + inner.m[r][1] * v.y + inner.m[r][2] * v.z + inner.at[r];
                    if (!(std::abs(moved[r]) <= farthest))
                        return refuse(where + " has a vertex that isn't three numbers, or is too far away.");
                }
                vertexAt[vertex] = int(out->vertices.size());
                // Adding zero makes -0 the same place as 0.
                out->vertices << QVector3D(float(moved[0]) + 0.0f, float(moved[1]) + 0.0f, float(moved[2]) + 0.0f);
            }
            corners << vertexAt[vertex];
            if (mesh->vertex_normal.exists) {
                const uint32_t at = corner < mesh->vertex_normal.indices.count ? mesh->vertex_normal.indices.data[corner] : UFBX_NO_INDEX;
                const ufbx_vec3 n = at < mesh->vertex_normal.values.count ? mesh->vertex_normal.values.data[at] : ufbx_vec3{};
                normals << fileNormal(areas[0][0] * n.x + areas[1][0] * n.y + areas[2][0] * n.z, areas[0][1] * n.x + areas[1][1] * n.y + areas[2][1] * n.z,
                                      areas[0][2] * n.x + areas[1][2] * n.y + areas[2][2] * n.z);
            }
            if (!hasUv)
                continue;
            double u = 0, v = 0;
            if (const uint32_t at = look.uvs && corner < look.uvs->indices.count ? look.uvs->indices.data[corner] : UFBX_NO_INDEX;
                look.uvs && at < look.uvs->values.count)
                u = look.uvs->values.data[at].x, v = look.uvs->values.data[at].y;
            const Laying &laying = look.surface->laying;
            laying.lay(&u, &v);
            const bool fine = std::abs(u) <= farthest && std::abs(v) <= farthest;
            laid << (fine ? float(u) : 0) << (fine ? float(v) : 0);
            const auto beyond = [](double at) { return at < -0.001 || at > 1.001; };
            m_left.edges = m_left.edges || (!laying.repeats[0] && beyond(u)) || (!laying.repeats[1] && beyond(v));
        }
        out->faces << corners;
        *ofFaces << place;
        kept << uint32_t(f);
    }
    if (!out->isEmpty()) {
        QVector<ShadingWay> tried = plainShadings();
        ShadingWay said;
        const bool says = smoothingOf(mesh, *out, kept, vertexAt, &said);
        if (normals.size() == out->faces.cornerCount() && std::any_of(normals.cbegin(), normals.cend(), [](const QVector3D &one) { return !one.isNull(); })) {
            if (says)
                tried << said;
            *shading = shadingBy(*out, normals, tried);
        } else if (says) {
            *shading = ShadingFound{said, true};
        }
        // Here, while the edges are still in the order they were found in.
        if (*shading && !(*shading)->sharp.isEmpty())
            out->attributes << Attribute{sharpName, AttributeOn::Edge, AttributeType::Flag, (*shading)->sharp};
    }
    if (hasUv && !out->isEmpty())
        out->attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, laid};
    return true;
}

// How much each bone holds each point.
bool Reader::takeSkin(const ufbx_mesh *mesh, const std::vector<int> &vertexAt, SceneObject *object) {
    if (mesh->skin_deformers.count == 0)
        return true;
    const ufbx_skin_deformer *skin = mesh->skin_deformers.data[0];
    m_left.skins = m_left.skins || mesh->skin_deformers.count > 1;
    Modifier bends;
    bends.type = Modifier::Skin;
    if (skin->skinning_method == UFBX_SKINNING_METHOD_DUAL_QUATERNION || skin->skinning_method == UFBX_SKINNING_METHOD_BLENDED_DQ_LINEAR)
        bends.method = SkinMethod::DualQuaternion;
    const qsizetype points = object->mesh.vertices.size();
    QHash<const ufbx_node *, int> attributeOf;
    for (const ufbx_skin_cluster *cluster : skin->clusters) {
        const auto bone = m_bones.constFind(cluster->bone_node);
        const size_t count = std::min({cluster->num_weights, cluster->vertices.count, cluster->weights.count});
        if (bone == m_bones.cend() || count == 0)
            continue;
        auto at = attributeOf.constFind(cluster->bone_node);
        if (at == attributeOf.cend()) {
            if ((m_held += points) > maxHeld)
                return refuse("its skins hold too many points by too many bones.");
            at = attributeOf.insert(cluster->bone_node, int(object->mesh.attributes.size()));
            object->mesh.attributes << Attribute{weightPrefix + bone->name, AttributeOn::Point, AttributeType::Number, QVector<float>(points, 0)};
            bends.bones << SkinBone{bone->key, weightPrefix + bone->name};
        }
        if ((m_elements += qint64(count)) > maxElements)
            return tooManyFaces();
        QVector<float> &values = object->mesh.attributes[*at].values;
        for (size_t i = 0; i < count; ++i)
            if (const uint32_t vertex = cluster->vertices.data[i]; vertex < vertexAt.size() && vertexAt[vertex] >= 0)
                values[vertexAt[vertex]] = float(unit(cluster->weights.data[i]));
    }
    if (bends.bones.isEmpty())
        m_left.skins = true;
    else
        object->modifiers << bends;
    return true;
}

// Its blend shapes, and how much of each shows.
bool Reader::takeShapes(const ufbx_mesh *mesh, const Place &inner, const std::vector<int> &vertexAt, SceneObject *object) {
    // Thousands can have one name, and looking through them all for each number
    // tried would take minutes.
    QSet<QString> names;
    QHash<QString, int> tried;
    for (const ufbx_blend_deformer *deformer : mesh->blend_deformers)
        for (const ufbx_blend_channel *channel : deformer->channels) {
            const ufbx_blend_shape *target = channel->target_shape;
            if (!target)
                continue;
            if (object->mesh.shapes.size() >= maxShapeKeys) {
                m_left.morphs = true;
                return true;
            }
            m_left.between = m_left.between || channel->keyframes.count > 1;
            const size_t count = std::min({target->num_offsets, target->offset_vertices.count, target->position_offsets.count});
            m_elements += qint64(count);
            if ((m_held += object->mesh.vertices.size()) > maxHeld || m_elements > maxElements)
                return refuse("its blend shapes move too many points.");
            QVector<QVector3D> moves(object->mesh.vertices.size());
            for (size_t i = 0; i < count; ++i) {
                const uint32_t vertex = target->offset_vertices.data[i];
                if (vertex >= vertexAt.size() || vertexAt[vertex] < 0)
                    continue;
                const ufbx_vec3 &by = target->position_offsets.data[i];
                for (int r = 0; r < 3; ++r)
                    moves[vertexAt[vertex]][r] = float(within(inner.m[r][0] * by.x + inner.m[r][1] * by.y + inner.m[r][2] * by.z, -farthest, farthest, 0));
            }
            const QString plain = (nameOf(channel->name).isEmpty() ? nameOf(target->name) : nameOf(channel->name)).left(maxShapeName - 10);
            const QString first = isShapeName(plain) ? plain : QString("Shape %1").arg(object->mesh.shapes.size() + 1);
            QString name = first;
            for (int &n = tried[first]; names.contains(name);)
                name = QString("%1 %2").arg(first).arg(std::max(++n, 2));
            names.insert(name);
            object->mesh.shapes << shapeKeyOf(name, moves);
            RigShape shown;
            shown.value = within(channel->weight, -maxShapeWeight, maxShapeWeight, 0);
            if (shown.value != 0)
                object->rig.shapes.insert(name, shown);
        }
    return true;
}

bool Reader::addMesh(const ufbx_node *node, int above) {
    const ufbx_mesh *mesh = node->mesh;
    m_left.caches = m_left.caches || mesh->cache_deformers.count > 0;
    m_left.colors = m_left.colors || mesh->vertex_color.exists;
    m_left.subdivision = m_left.subdivision || mesh->subdivision_display_mode == UFBX_SUBDIVISION_DISPLAY_SMOOTH;

    // One that bones hold stands where they held it when it was bound to them.
    Place stands = placeOf(node->node_to_world);
    if (mesh->skin_deformers.count > 0)
        for (const ufbx_skin_cluster *cluster : mesh->skin_deformers.data[0]->clusters)
            if (const auto bone = m_bones.constFind(cluster->bone_node); bone != m_bones.cend()) {
                const ufbx_matrix back = ufbx_matrix_invert(&node->geometry_to_node);
                const Place held = bone->bound * placeOf(ufbx_matrix_mul(&cluster->geometry_to_bone, &back));
                if (held.isWithinReach() && std::abs(volumeOf(held)) > 1e-30)
                    stands = held;
                break;
            }
    const Place at = enlarged(stands, 1 / m_inShapes);
    Place inner = enlarged(placeOf(node->geometry_to_node), m_inShapes);
    for (double &part : inner.at)
        part *= m_inShapes;
    if (!at.isWithinReach() || !inner.isWithinReach())
        return refuse(QString("its node \"%1\" is too far away or too large.").arg(nameOf(node->name).left(60)));
    SceneObject object;
    QVector<const ufbx_material *> worn;
    QVector<int> ofFaces;
    std::vector<int> vertexAt;
    std::optional<ShadingFound> shading;
    if (!readMesh(node, inner, &object.mesh, &worn, &ofFaces, &vertexAt, &shading))
        return false;
    if (object.mesh.isEmpty())
        return true;
    if (!takeShapes(mesh, inner, vertexAt, &object) || !takeSkin(mesh, vertexAt, &object))
        return false;

    QString name = nameOf(node->name);
    if (name.isEmpty())
        name = nameOf(mesh->name);
    if (name.isEmpty())
        name = m_info.completeBaseName();
    if (name.isEmpty())
        name = QStringLiteral("Mesh");
    // One the file mirrors only the shape by is inside out until it is wound
    // the other way.
    const Vector a{inner.m[0][0], inner.m[1][0], inner.m[2][0]}, b{inner.m[0][1], inner.m[1][1], inner.m[2][1]},
        c{inner.m[0][2], inner.m[1][2], inner.m[2][2]};
    const bool mirrored = (a[1] * b[2] - a[2] * b[1]) * c[0] + (a[2] * b[0] - a[0] * b[2]) * c[1] + (a[0] * b[1] - a[1] * b[0]) * c[2] < 0;

    const ufbx_vec3 own = node->local_transform.scale;
    QVector3D rotation, scale(1, 1, 1);
    const bool whole = split(at, {own.x, own.y, own.z}, &rotation, &scale);
    m_facesPlaced += object.mesh.faces.size();
    object.kind = importedKind;
    object.name = name;
    object.visible = node->visible;
    object.parent = above;
    object.position = positionOf(at);
    if (mirrored)
        object.mesh = turnedOver(object.mesh);
    if (whole) {
        object.rotation = rotation;
        object.scale = scale;
    } else {
        object.mesh = baked(object.mesh, at);
        for (const QVector3D &v : std::as_const(object.mesh.vertices))
            if (!(std::abs(v.x()) <= farthest && std::abs(v.y()) <= farthest && std::abs(v.z()) <= farthest))
                return refuse(QString("its node \"%1\" is too far away or too large.").arg(name.left(60)));
    }
    QVector<ImportedLook> looks;
    for (const ufbx_material *material : std::as_const(worn)) {
        ImportedLook look;
        if (material) {
            const Surface &from = surface(material);
            look = {nameOf(material->name), from.color, from.material};
            // As for a glTF: an image with nothing to say where it lies would
            // be laid by the shape, which is nothing like what the file shows.
            if (look.material.texture.isSet() && !ownTextureCoordinates(object.mesh)) {
                look.material.texture = SceneTexture();
                m_left.unlaid = true;
            }
        }
        looks << look;
    }
    // Of those whose faces weren't all left out.
    int first = 0;
    while (!ofFaces.contains(first))
        ++first;
    if (!wearLooks(&object, looks, ofFaces, first))
        m_left.crowded << name;
    if (shading) {
        object.material.shading = shading->shading;
        if (!shading->near)
            m_left.shadedNear << name;
    }
    return addObject(object);
}

void Reader::addCamera(const ufbx_node *node, int above) {
    const ufbx_camera *camera = node->camera;
    const Place place = placeOf(node->node_to_world) * cameraTurn(m_scene->metadata.mirror_axis != UFBX_MIRROR_AXIS_NONE);
    SceneObject object;
    object.kind = cameraKind;
    object.name = nameOf(node->name);
    if (object.name.isEmpty())
        object.name = QStringLiteral("Camera");
    object.visible = node->visible;
    object.parent = above;
    object.position = positionOf(place);
    object.rotation = facing(place);
    double degrees = camera->field_of_view_deg.y;
    if (m_blender && camera->focal_length_mm > 0) {
        // Blender says every camera's film goes by the picture's width. Unless it
        // is told otherwise it is the longer side that does, which in a tall
        // picture is the height. The file doesn't tell which it was.
        if (camera->aspect_ratio < 1)
            degrees = qRadiansToDegrees(2 * std::atan(camera->film_size_inch.x * 25.4 / 2 / camera->focal_length_mm));
        m_left.fits = true;
    }
    if (camera->projection_mode == UFBX_PROJECTION_MODE_ORTHOGRAPHIC) {
        // Blender's scale is the picture's longer side.
        const double height = m_blender ? camera->orthographic_extent / std::max(1.0, double(camera->aspect_ratio)) : double(camera->orthographic_size.y);
        object.parallelHeight = parallelHeightFrom(std::round((std::isfinite(height) && height > 0 ? height : 1) * 1e5) / 1e5);
        degrees = object.fieldOfView;
    }
    const double angle = within(degrees, minFieldOfView, maxFieldOfView, object.fieldOfView);
    object.fieldOfView = float(std::round(angle * 1e4) / 1e4);
    objects << object;
}

void Reader::addLight(const ufbx_node *node, int above) {
    const ufbx_light *light = node->light;
    QString kind;
    switch (light->type) {
    case UFBX_LIGHT_POINT: kind = "point"; break;
    case UFBX_LIGHT_DIRECTIONAL: kind = "sun"; break;
    case UFBX_LIGHT_SPOT: kind = "spot"; break;
    default: m_left.areas = true; return;
    }
    const Place place = placeOf(node->node_to_world) * lightTurn();
    SceneObject object;
    object.kind = kind;
    object.name = nameOf(node->name);
    if (object.name.isEmpty())
        object.name = kind.left(1).toUpper() + kind.mid(1);
    object.visible = node->visible;
    object.parent = above;
    object.position = positionOf(place);
    object.rotation = facing(place);
    object.color = colorOf({unit(light->color.x, 1), unit(light->color.y, 1), unit(light->color.z, 1)});
    if (kind == "spot") // Edge to edge in both.
        object.spotAngle = float(std::round(within(light->outer_angle > 0 ? light->outer_angle : object.spotAngle, minSpotAngle, maxSpotAngle, object.spotAngle) * 1e4) / 1e4);
    m_intensities << QPair<int, double>{int(objects.size()), light->cast_light ? within(light->intensity, 0, farthest, 0) : 0};
    objects << object;
}

// The bytes of an image: in the file, or beside it. False with why, a clause.
bool Reader::fileOf(const ufbx_texture *texture, QByteArray *out, QString *why) {
    if (texture->content.size > 0) {
        *out = QByteArray::fromRawData(static_cast<const char *>(texture->content.data), qsizetype(texture->content.size));
        return true;
    }
    const auto plain = [](const ufbx_string &string) { return text(string).replace('\\', '/'); };
    QString named = plain(texture->relative_filename);
    if (named.isEmpty())
        named = plain(texture->absolute_filename);
    // Only one beside this file, or in a folder below it: a file from elsewhere
    // may not name the user's other files, nor reach over the network.
    const QString clean = QDir::cleanPath(named), last = clean.section('/', -1);
    if (named.isEmpty() || named.contains(QChar(0)) || last.isEmpty() || last == "." || last == "..") {
        *why = "it names no file";
        return false;
    }
    const bool outside = clean.startsWith('/') || clean.section('/', 0, 0).contains(':') || clean.startsWith("../");
    QStringList places;
    if (!outside)
        places << clean;
    if (!last.contains(':'))
        places << last << "textures/" + last << m_info.completeBaseName() + ".fbm/" + last;
    for (const QString &place : std::as_const(places)) {
        const QString path = m_info.absoluteDir().filePath(place);
        if (const auto found = m_files.constFind(path); found != m_files.constEnd()) {
            *out = *found;
            return true;
        }
        const QFileInfo info(path);
        // Something that isn't a plain file might never end.
        if (!info.exists() || !info.isFile())
            continue;
        if (info.size() > m_limit - m_bytes) {
            *why = "it is too large";
            return false;
        }
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            *why = "it can't be read";
            return false;
        }
        *out = file.read(m_limit - m_bytes);
        m_bytes += out->size();
        m_files.insert(path, *out);
        return true;
    }
    *why = outside ? "it isn't in this file's folder" : "it is missing";
    return false;
}

Picture Reader::picture(const ufbx_texture *texture, Surface *surface, bool *laid) {
    if (!texture)
        return {};
    if (texture->type != UFBX_TEXTURE_FILE) {
        // Layers and shader graphs have pictures under them; the lowest is
        // the nearest to what they show.
        m_left.layers = true;
        if (texture->file_textures.count == 0)
            return {};
        texture = texture->file_textures.data[0];
    }
    Picture out;
    const QString path = text(texture->relative_filename.length ? texture->relative_filename : texture->absolute_filename).replace('\\', '/');
    out.name = path.section('/', -1).trimmed();
    if (out.name.isEmpty())
        out.name = nameOf(texture->name);
    if (out.name.isEmpty())
        out.name = QString("%1-%2").arg(m_info.completeBaseName()).arg(texture->typed_id + 1);
    QString why;
    if (!fileOf(texture, &out.bytes, &why)) {
        gone(out.name, why);
        return {};
    }
    Laying laying;
    laying.set = text(texture->uv_set);
    if (texture->has_uv_transform) {
        const ufbx_matrix &m = texture->uv_to_texture;
        const double rows[2][3] = {{m.m00, m.m01, m.m03}, {m.m10, m.m11, m.m13}};
        if (std::all_of(&rows[0][0], &rows[0][0] + 6, [](double part) { return std::abs(part) <= farthest; })) {
            laying.moved = true;
            std::copy(&rows[0][0], &rows[0][0] + 6, &laying.m[0][0]);
        }
    }
    if (m_blender && texture->has_uv_transform)
        blenderLaying(&texture->props, &laying);
    laying.repeats[0] = texture->wrap_u == UFBX_WRAP_REPEAT;
    laying.repeats[1] = texture->wrap_v == UFBX_WRAP_REPEAT;
    if (*laid && !laying.isLike(surface->laying)) {
        m_left.layings = true;
        return {};
    }
    if (!*laid)
        surface->laying = laying;
    *laid = true;
    return out;
}

// The mark of a picture as it is used, or empty once the reason is noted. Kept
// by where its bytes are, as many materials may have the same large one.
QString Reader::markOf(const Picture &picture, Use use) {
    const QPair<const char *, int> key(picture.bytes.constData(), use);
    if (const auto found = m_marks.constFind(key); found != m_marks.constEnd())
        return *found;
    QString why, mark;
    if (use == AsColor || use == AsNormal) {
        mark = images.add(picture.name, picture.bytes, &why);
    } else if (const QImage pixels = images.pixels(picture.bytes, &why); !pixels.isNull()) {
        // An image of several things at once has each where glTF has it, and
        // a grey one everywhere.
        QImage grey = greyOf(pixels, use == AsMetallic ? 2 : use == AsOcclusion || use == AsOpacity ? 0 : use == AsOwnAlpha ? 3 : 1);
        if (use == AsGloss)
            grey.invertPixels();
        const QString what = use == AsMetallic ? "metal" : use == AsOcclusion ? "occlusion" : use == AsOpacity || use == AsOwnAlpha ? "opacity" : "rough";
        const bool said = use != AsGloss && picture.name.contains(what, Qt::CaseInsensitive);
        mark = images.add(said ? picture.name : nameOfChannel(picture.name, what == "rough" ? "roughness" : what == "metal" ? "metallic" : what), grey, &why);
    }
    if (mark.isEmpty())
        gone(picture.name, why);
    m_marks.insert(key, mark);
    return mark;
}

// The material's images, as the texture Omablend has.
void Reader::readTextures(const ufbx_material *material, Surface *surface) {
    const auto has = [](const ufbx_material_map &map) {
        return map.texture && map.texture_enabled && !map.feature_disabled ? map.texture : nullptr;
    };
    SceneTexture texture;
    bool laid = false;
    QString why;
    QByteArray colorBytes;
    QVector<const ufbx_texture *> known;

    if (const ufbx_texture *from = has(material->pbr.base_color)) {
        known << from;
        if (const Picture image = picture(from, surface, &laid); !image.bytes.isEmpty()) {
            texture.image = markOf(image, AsColor);
            colorBytes = image.bytes;
        }
    }

    // A Phong's shininess has an image of its own scale, which no roughness is.
    const bool shiny = material->shader_type == UFBX_SHADER_FBX_PHONG;
    const bool gloss = material->features.roughness_as_glossiness.enabled;
    const ufbx_texture *roughness = shiny ? nullptr : has(material->pbr.roughness);
    if (!roughness && !shiny)
        roughness = has(material->pbr.glossiness);
    if (roughness) {
        known << roughness;
        const bool inverted = gloss || !has(material->pbr.roughness);
        if (const Picture image = picture(roughness, surface, &laid); !image.bytes.isEmpty()) {
            // Green, as an image of several things at once has it there, and a
            // grey one everywhere.
            const QImage pixels = images.pixels(image.bytes, &why);
            const ChannelLook rough = pixels.isNull() ? ChannelLook() : lookAtChannel(pixels, 1);
            if (pixels.isNull()) {
                gone(image.name, why);
            } else if (rough.even) {
                surface->material.roughness = inverted ? 1 - rough.value : rough.value;
            } else if (texture.roughness = markOf(image, inverted ? AsGloss : AsRoughness); !texture.roughness.isEmpty()) {
                surface->material.roughness = 1;
            }
        }
    }

    if (const ufbx_texture *from = has(material->pbr.metalness)) {
        known << from;
        if (const Picture image = picture(from, surface, &laid); !image.bytes.isEmpty()) {
            const QImage pixels = images.pixels(image.bytes, &why);
            if (pixels.isNull()) {
                gone(image.name, why);
            } else {
                const ChannelLook metal = lookAtChannel(pixels, 2);
                surface->material.metallic = metal.even ? metal.value : 1;
                if (!metal.even)
                    texture.metallic = markOf(image, AsMetallic);
                if (!metal.even && texture.metallic.isEmpty())
                    surface->material.metallic = metal.value;
            }
        }
    }

    const ufbx_texture *normals = has(material->pbr.normal_map);
    if (!normals)
        normals = has(material->fbx.normal_map);
    const bool unsure = !normals;
    if (unsure)
        normals = has(material->fbx.bump);
    if (normals) {
        const bool before = laid;
        const Laying kept = surface->laying;
        Picture image = picture(normals, surface, &laid);
        QImage pixels;
        if (!image.bytes.isEmpty() && unsure) {
            pixels = images.pixels(image.bytes, &why);
            if (pixels.isNull())
                gone(image.name, why);
            if (pixels.isNull() || !looksLikeNormals(pixels)) {
                // A height map: what it would have laid lies by nothing now.
                if (pixels.isNull())
                    known << normals;
                image = {};
                laid = before;
                surface->laying = kept;
            }
        }
        if (!image.bytes.isEmpty()) {
            const ufbx_material_map &factor = material->fbx.bump_factor;
            const double strength = factor.has_value ? within(factor.value_real, 0, 100, 1) : 1;
            if (std::abs(strength - 1) < 0.01) {
                texture.normal = markOf(image, AsNormal);
            } else if (strength > 0) {
                // There is no strength to set here, so it is put into the map.
                if (pixels.isNull())
                    pixels = images.pixels(image.bytes, &why);
                if (!pixels.isNull())
                    texture.normal = images.add(image.name.section('.', 0, 0) + "-normal", strengthened(pixels, strength), &why);
                if (texture.normal.isEmpty())
                    gone(image.name, why);
            }
        }
        if (!unsure || !image.bytes.isEmpty())
            known << normals;
    }

    if (const ufbx_texture *from = has(material->pbr.ambient_occlusion)) {
        known << from;
        if (const Picture image = picture(from, surface, &laid); !image.bytes.isEmpty())
            texture.occlusion = markOf(image, AsOcclusion);
    }

    if (const ufbx_texture *from = has(material->pbr.emission_color)) {
        known << from;
        // The image takes the colour's place, and only the factor is left.
        const ufbx_material_map &factor = material->pbr.emission_factor;
        const double much = factor.has_value ? within(factor.value_real, 0, SurfaceMaterial::maxEmission, 1) : 1;
        if (from == has(material->pbr.base_color) && !texture.image.isEmpty()) {
            surface->material.emission = float(much);
        } else if (much > 0) {
            if (const Picture image = picture(from, surface, &laid); !image.bytes.isEmpty()) {
                texture.emission = glowImage(&images, image.name, image.bytes, {much, much, much}, &surface->material.emission, &why);
                if (texture.emission.isEmpty())
                    gone(image.name, why);
            }
        }
    }

    // An image of what shows through is most often the colour's own, or another
    // with an alpha. A grey one says it by white being solid where the material
    // is of a kind with an opacity; older ones have it either way round.
    const bool old = material->shader_type == UFBX_SHADER_FBX_LAMBERT || material->shader_type == UFBX_SHADER_FBX_PHONG
        || material->shader_type == UFBX_SHADER_UNKNOWN;
    for (const ufbx_texture *clear : {has(material->pbr.opacity), has(material->fbx.transparency_color), has(material->fbx.transparency_factor)}) {
        if (!clear || known.contains(clear)) {
            if (clear && texture.alpha == TextureAlpha::Unsaid && clear == has(material->pbr.base_color) && !texture.image.isEmpty())
                if (const Picture image = picture(clear, surface, &laid); !image.bytes.isEmpty())
                    texture.alpha = alphaOf(images.pixels(image.bytes, &why), false);
            continue;
        }
        known << clear;
        if (texture.alpha != TextureAlpha::Unsaid)
            continue;
        const Picture image = picture(clear, surface, &laid);
        if (image.bytes.isEmpty())
            continue;
        const QImage pixels = images.pixels(image.bytes, &why);
        if (pixels.isNull()) {
            gone(image.name, why);
        } else if (!texture.image.isEmpty() && image.bytes == colorBytes) {
            texture.alpha = alphaOf(pixels, false);
        } else if (const TextureAlpha alpha = alphaOf(pixels, false); alpha != TextureAlpha::Unsaid) {
            texture.opacity = markOf(image, AsOwnAlpha);
            texture.alpha = texture.opacity.isEmpty() ? TextureAlpha::Unsaid : alpha;
        } else if (old) {
            m_left.cutouts = true;
        } else if (const TextureAlpha alpha = alphaOf(pixels, true); alpha != TextureAlpha::Unsaid) {
            texture.opacity = markOf(image, AsOpacity);
            texture.alpha = texture.opacity.isEmpty() ? TextureAlpha::Unsaid : alpha;
        }
    }
    for (const ufbx_material_texture &other : material->textures)
        if (!known.contains(other.texture))
            if (const QString kind = text(other.material_prop).section('|', -1).left(40); !m_left.maps.contains(kind) && m_left.maps.size() < 12)
                m_left.maps << kind;

    if (!texture.image.isEmpty()) {
        // An image takes the colour's place; it isn't tinted by it.
        const int alpha = surface->color.alpha();
        surface->color = Qt::white;
        surface->color.setAlpha(alpha);
    }
    if (texture.isSet())
        surface->material.texture = texture;
}

const Surface &Reader::surface(const ufbx_material *material) {
    if (auto found = m_surfaces.find(material); found != m_surfaces.end())
        return found->second;
    Surface out;
    if (material) {
        const ufbx_material_pbr_maps &pbr = material->pbr;
        const auto rgb = [](const ufbx_material_map &map, double most) {
            return Vector{within(map.value_vec3.x, 0, most, 0), within(map.value_vec3.y, 0, most, 0), within(map.value_vec3.z, 0, most, 0)};
        };
        Vector color{0.8, 0.8, 0.8};
        if (pbr.base_color.has_value) {
            color = rgb(pbr.base_color, 1);
            const double factor = pbr.base_factor.has_value ? unit(pbr.base_factor.value_real, 1) : 1;
            for (double &part : color)
                part *= factor;
        }

        // Before physical materials there was a colour of what shows through,
        // and a factor it is multiplied by.
        const bool old = material->shader_type == UFBX_SHADER_FBX_LAMBERT || material->shader_type == UFBX_SHADER_FBX_PHONG
            || material->shader_type == UFBX_SHADER_UNKNOWN;
        double opacity = 1;
        if (!old) {
            if (pbr.opacity.has_value) {
                const Vector solid = rgb(pbr.opacity, 1);
                opacity = pbr.opacity.value_components == 1 ? solid[0] : (solid[0] + solid[1] + solid[2]) / 3;
            }
        } else if (const ufbx_prop *solid = ufbx_find_prop(&material->props, "Opacity")) {
            opacity = unit(solid->value_real, 1);
        } else if (material->fbx.transparency_color.has_value) {
            const Vector clear = rgb(material->fbx.transparency_color, 1);
            const double factor = material->fbx.transparency_factor.has_value ? unit(material->fbx.transparency_factor.value_real) : 1;
            opacity = 1 - (clear[0] + clear[1] + clear[2]) / 3 * factor;
        }
        // Several tools write the factor the wrong way round, and nobody makes
        // a surface that can't be seen at all on purpose.
        if (opacity <= 0 || pbr.opacity.texture || material->fbx.transparency_color.texture)
            opacity = 1;

        if (pbr.roughness.has_value) {
            const double roughness = unit(pbr.roughness.value_real, SurfaceMaterial::defaultRoughness);
            out.material.roughness = float(material->features.roughness_as_glossiness.enabled ? 1 - roughness : roughness);
        } else if (pbr.glossiness.has_value) {
            out.material.roughness = float(1 - unit(pbr.glossiness.value_real, 1 - SurfaceMaterial::defaultRoughness));
        }
        if (pbr.metalness.has_value)
            out.material.metallic = float(unit(pbr.metalness.value_real));
        if (!old && material->shader_type != UFBX_SHADER_BLENDER_PHONG) {
            if (pbr.transmission_factor.has_value && material->features.transmission.enabled)
                out.material.transmission = float(unit(pbr.transmission_factor.value_real));
            if (pbr.specular_ior.has_value)
                out.material.ior = float(within(pbr.specular_ior.value_real, SurfaceMaterial::minIor, SurfaceMaterial::maxIor, SurfaceMaterial::defaultIor));
        }

        // With an image that says where it glows, the factor alone would light
        // up the whole model.
        if (pbr.emission_color.has_value && !pbr.emission_color.texture && !pbr.emission_factor.texture) {
            Vector glow = rgb(pbr.emission_color, SurfaceMaterial::maxEmission);
            const double factor = pbr.emission_factor.has_value ? within(pbr.emission_factor.value_real, 0, SurfaceMaterial::maxEmission, 0) : 1;
            for (double &part : glow)
                part = std::min(part * factor, double(SurfaceMaterial::maxEmission));
            takeGlow(glow, &color, &out.material);
        }
        out.color = colorOf(color, opacity);
        readTextures(material, &out);
    }
    return m_surfaces.emplace(material, out).first->second;
}

QStringList Reader::leftOut() const {
    QStringList out;
    if (m_left.lines)
        out << "Points and lines were left out.";
    if (m_left.curves)
        out << "Curves and NURBS surfaces were left out; turn them into meshes before exporting to bring them in.";
    if (!m_left.textures.isEmpty())
        out << unreadTextures(m_left.textures);
    if (!m_left.maps.isEmpty())
        out << QString("Images for what Omablend has no map of were left out: %1.").arg(m_left.maps.join(", "));
    if (m_left.layers)
        out << "Images laid over others were left out; the lowest is there alone.";
    if (!m_left.crowded.isEmpty())
        out << crowdedObjects(m_left.crowded);
    if (!m_left.shadedNear.isEmpty())
        out << nearestShading(m_left.shadedNear);
    if (m_left.cutouts)
        out << "Grey images of what is see-through were left out, as files of this kind have them either way round; those surfaces are solid.";
    if (m_left.layings)
        out << "Images laid differently from their surface's first one were left out.";
    if (m_left.unlaid)
        out << "Textures of meshes without texture coordinates were left out.";
    if (m_left.edges)
        out << "Images that shouldn't repeat do, where a surface reaches past their edge.";
    if (m_left.colors)
        out << "Vertex colours were left out.";
    if (m_left.subdivision)
        out << "Subdivision was left out; shapes are as they are without it.";
    if (m_left.skins)
        out << "Some skins, without bones or over another, were left out.";
    if (m_left.morphs)
        out << "Some blend shapes were left out, as there were too many.";
    if (m_left.between)
        out << "Blend shapes with others on the way to them go straight there.";
    if (m_left.caches)
        out << "Shapes kept frame by frame in other files were left out.";
    if (!m_left.clips.isEmpty())
        out << QString("The file has several animations, and a scene has one: \"%1\" came in, and these were left out: %2.").arg(m_left.clip, m_left.clips.join(", "));
    if (m_left.animation)
        out << "Animation of anything but places, turns, sizes and shapes was left out.";
    if (m_left.broken)
        out << "Animation was left out, as it can't be read; everything stands where the file has it at rest.";
    if (m_left.manyShapes)
        out << "More shapes change than Omablend takes, and the motion of some was left out.";
    if (m_left.longMotion)
        out << "The animation is longer than Omablend takes, and was cut off.";
    if (m_left.levels)
        out << "Only the first level of detail was brought in.";
    if (m_left.groups)
        out << "Empty nodes that held others were left out; what they held is where it was.";
    if (m_left.stereo)
        out << "Stereo cameras were left out.";
    if (m_left.areas)
        out << "Area and volume lights were left out.";
    if (m_left.fits)
        out << "Blender's FBX doesn't say which side of the picture a camera's sensor is fitted to, so one that isn't on Auto may see more or less than it did.";
    if (m_blender)
        out << "Blender's FBX names only objects disabled in viewports as hidden, so ones hidden with H or in renders alone are visible.";
    if (!m_intensities.isEmpty())
        out << "Lights were given Omablend's own strengths, in the file's proportions.";
    return out;
}
} // namespace

bool isFbxPath(const QString &path) { return path.endsWith(".fbx", Qt::CaseInsensitive); }

ObjImport readFbx(const QString &path, qint64 limit) {
    ObjImport result;
    const QString name = QFileInfo(path).fileName();
    result.file = name.isEmpty() ? path : name;
    Reader reader(path, limit);
    if (reader.read(path)) {
        result.objects = reader.objects;
        result.droppedFaces = reader.droppedFaces;
        result.images = reader.images.images;
        result.keyed = reader.timing.has_value();
        result.timing = reader.timing.value_or(Timing());
        result.leftOut = reader.leftOut();
    } else {
        result.error = {reader.error.kind, QStringList{result.file} + reader.error.args};
    }
    return result;
}
