#include "scenefile.h"

#include "sceneroom.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

#include "attributejson.h"
#include "cuts.h"
#include "environment.h"
#include "meshedit.h"
#include "meshes.h"
#include "scenefileparts.h"
#include "scenefiletext.h"

using namespace scenefile;

namespace scenefile {

// A float as the shortest decimal that reads back as the same float, so the
// file says 0.1 rather than 0.10000000149011612 and still round-trips exactly.
double shortest(float value) {
    char buffer[32];
    const auto result = std::to_chars(buffer, buffer + sizeof buffer, value);
    // Read back with Qt rather than strtod, which follows the C locale and
    // would stop at the point under a Danish one.
    return QByteArray(buffer, result.ptr - buffer).toDouble();
}

QJsonArray toArray(const QVector3D &vector) {
    return {shortest(vector.x()), shortest(vector.y()), shortest(vector.z())};
}

bool fromArray(const QJsonValue &value, QVector3D *vector) {
    const QJsonArray array = value.toArray();
    if (!value.isArray() || array.size() != 3)
        return false;
    float parts[3];
    for (int i = 0; i < 3; ++i) {
        parts[i] = float(array[i].toDouble());
        // One like 1e300 is a number in the file and infinite here.
        if (!array[i].isDouble() || !std::isfinite(parts[i]))
            return false;
    }
    *vector = {parts[0], parts[1], parts[2]};
    return true;
}

QString colorName(const QColor &color) {
    return color.name(color.alpha() == 255 ? QColor::HexRgb : QColor::HexArgb);
}

} // namespace scenefile

namespace {
// "with" and "body" are left out where there is nothing to say.
QJsonObject groundToJson(const GroundMemory &ground) {
    QJsonObject json{{"flat", tracksToJson(ground.flat)}, {"made", tracksToJson(ground.made)}};
    if (!ground.with.isEmpty())
        json.insert("with", QJsonArray::fromStringList(QStringList(ground.with.cbegin(), ground.with.cend())));
    if (ground.body)
        json.insert("body", true);
    return json;
}


// A mesh as the file has it, or false, with why in English, for one that
// isn't whole. Vertices no face uses are dropped, as a mesh has none.
// `made` counts what curves, texts and blends came to: once there is no room for
// more (see sceneroom.h) the rest are only read, and settleMade() says which of
// all are made.
bool meshFromJson(const QJsonValue &value, PolyMesh *mesh, QString *why, qint64 *made) {
    const auto fail = [&](const QString &what) {
        *why = what;
        return false;
    };
    const QJsonObject object = value.toObject();
    if (object.contains("curve")) {
        if (object.size() > 1)
            return fail("a curve makes its own mesh, so it stands alone, with no vertices or faces");
        Curve curve;
        if (!curveFieldsFromJson(object.value("curve"), &curve, why))
            return false;
        // One of too many points is there with nothing to draw, so that the
        // rest of the scene opens and it can be mended or removed. One that no
        // shape comes of is refused, where there was room to try.
        if (mesh->curve = std::make_shared<const Curve>(curve); *made <= sceneRoom) {
            *mesh = curveMesh(curve);
            if (!mesh->curve) {
                *why = curveProblem(curve);
                return false;
            }
        }
        *made += roomOf(*mesh);
        return true;
    }
    if (object.contains("text")) {
        if (object.size() > 1)
            return fail("a text makes its own mesh, so it stands alone, with no vertices or faces");
        Text text;
        if (!textFromJson(object.value("text"), &text, why))
            return false;
        if (mesh->text = std::make_shared<const Text>(text); *made <= sceneRoom)
            *mesh = textMesh(text, why);
        *made += roomOf(*mesh);
        return !mesh->isEmpty() || mesh->text;
    }
    if (object.contains("blend")) {
        if (object.size() > 1)
            return fail("a blend makes its own mesh, so it stands alone, with no vertices or faces");
        Blend blend;
        if (!blendFromJson(object.value("blend"), &blend, why))
            return false;
        if (*made > sceneRoom) {
            mesh->blend = std::make_shared<const Blend>(blend);
            return true;
        }
        *mesh = blendMesh(blend, why);
        *made += roomOf(*mesh);
        return !mesh->isEmpty();
    }
    if (!value.isObject() || !object.value("vertices").isArray() || !object.value("faces").isArray())
        return fail("it needs vertices and faces, each a list");
    PolyMesh read;
    for (const QJsonValue &vertex : object.value("vertices").toArray()) {
        QVector3D point;
        if (!fromArray(vertex, &point))
            return fail(QString("vertices[%1] must be three numbers").arg(read.vertices.size()));
        read.vertices << point;
    }
    for (const QJsonValue &face : object.value("faces").toArray()) {
        const qsizetype f = read.faces.size();
        QVector<int> corners;
        for (const QJsonValue &corner : face.toArray()) {
            const double number = corner.toDouble(-1);
            if (!corner.isDouble() || number != std::floor(number) || number < 0 || number >= read.vertices.size())
                return fail(QString("faces[%1][%2] must be a vertex's number, from 0 to %3")
                                .arg(f).arg(corners.size()).arg(read.vertices.size() - 1));
            if (corners.contains(int(number)))
                return fail(QString("faces[%1] names vertex %2 twice").arg(f).arg(int(number)));
            corners << int(number);
        }
        if (corners.size() < 3)
            return fail(QString("faces[%1] must list three or more vertices").arg(f));
        read.faces << corners;
    }
    if (!isValidMesh(read))
        return fail("its vertices and faces don't make a shape");
    if (object.contains("attributes") && !attributesFromJson(object.value("attributes"), &read, why))
        return false;
    const QJsonArray shapes = object.value("shapes").toArray();
    if ((object.contains("shapes") && !object.value("shapes").isArray()) || shapes.size() > maxShapeKeys)
        return fail(QString("shapes must be a list of at most %1").arg(maxShapeKeys));
    for (const QJsonValue &one : shapes) {
        const QJsonObject said = one.toObject();
        ShapeKey shape;
        shape.name = said.value("name").toString();
        const PackedShape held{said.value("moved").toInteger(-1), said.value("step").toInt(), said.value("points").toString().toLatin1(), said.value("moves").toString().toLatin1()};
        if (!unpacked(held, read.vertices.size(), &shape))
            return fail(QString("shapes[%1] doesn't fit its points").arg(read.shapes.size()));
        read.shapes << shape;
    }
    if (!shapesFit(read))
        return fail("each of its shapes needs a name of its own");
    *mesh = withoutUnusedVertices(read);
    return true;
}

// The scene's "meshes" as it is written: each mesh once, however many
// objects have one like it.
class MeshTable {
public:
    explicit MeshTable(const QVector<SceneObject> &objects) {
        for (const SceneObject &object : objects)
            if (!object.meshId.isEmpty())
                ++m_users[object.meshId];
    }
    QJsonObject json;

    // The scene's JSON written out, with the meshes where they belong in it.
    void write(const QJsonObject &root, TextOut *out) const {
        const QByteArray text = QJsonDocument(root).toJson(QJsonDocument::Indented);
        const QByteArray mark = '"' + m_mark.toUtf8();
        qsizetype from = 0;
        for (qsizetype at; !m_marked.isEmpty() && (at = text.indexOf(mark, from)) >= 0;) {
            writeTidy(QByteArrayView(text).sliced(from, at - from), out);
            const qsizetype number = at + mark.size(), end = text.indexOf('"', number);
            const auto &[mesh, indent] = m_marked[QByteArrayView(text).sliced(number, end - number).toLongLong()];
            writeMesh(mesh, indent, out);
            from = end + 1;
        }
        writeTidy(QByteArrayView(text).sliced(from), out);
    }

    // What the object's "mesh" is: undefined to leave it out.
    QJsonValue of(const SceneObject &object) {
        const bool shared = m_users.value(object.meshId) > 1;
        // A primitive nobody has edited is made again from its kind. One
        // that is shared says so, or it would open as its own.
        if (object.mesh == makePrimitive(object.kind)) {
            if (!shared)
                return QJsonValue(QJsonValue::Undefined);
            if (!json.contains(object.meshId))
                json.insert(object.meshId, QJsonObject{{"primitive", object.kind}});
            return object.meshId;
        }
        // Objects with no ids, which only the app's own code makes, hold
        // their meshes themselves.
        if (object.meshId.isEmpty())
            return marked(object.mesh, 12);
        if (json.contains(object.meshId))
            return object.meshId;
        // One nobody shares may still be just like one written already, as
        // a copy is until it is edited.
        const QString like = written(object.mesh);
        if (!like.isEmpty() && !shared)
            return QJsonObject{{"copyOf", like}};
        json.insert(object.meshId, marked(object.mesh, 8));
        m_written[hash(object.mesh)] << QPair<QString, PolyMesh>{object.meshId, object.mesh};
        return object.meshId;
    }

private:
    // What stands in the JSON for the mesh until it is written: a string no
    // scene can hold, as it is made up anew each time.
    QJsonValue marked(const PolyMesh &mesh, int indent) {
        if (mesh.curve)
            return QJsonObject{{"curve", curveToJson(*mesh.curve)}};
        if (mesh.text)
            return QJsonObject{{"text", textToJson(*mesh.text)}};
        if (mesh.blend)
            return QJsonObject{{"blend", blendToJson(*mesh.blend)}};
        m_marked << QPair<PolyMesh, int>{mesh, indent};
        return m_mark + QString::number(m_marked.size() - 1);
    }
    // Meshes that share their points hash once: copies nearly always do.
    size_t hash(const PolyMesh &mesh) {
        const auto found = m_hashes.constFind(mesh.vertices.constData());
        if (found != m_hashes.constEnd())
            return *found;
        const size_t all = qHashBits(mesh.vertices.constData(), size_t(mesh.vertices.size()) * sizeof(QVector3D));
        m_hashes.insert(mesh.vertices.constData(), all);
        return all;
    }
    QString written(const PolyMesh &mesh) {
        for (const auto &[id, other] : m_written.value(hash(mesh)))
            if (other == mesh)
                return id;
        return {};
    }
    const QString m_mark = QUuid::createUuid().toString() + ' ';
    QVector<QPair<PolyMesh, int>> m_marked; // Each with how far in it stands.
    QHash<QString, int> m_users;
    QHash<const QVector3D *, size_t> m_hashes;
    QHash<size_t, QVector<QPair<QString, PolyMesh>>> m_written;
};

// The scene's "meshes" as it is read: each made once, when first asked for,
// and shared by every object that has it.
class ReadMeshes {
public:
    ReadMeshes(const QJsonObject &table, const QHash<QString, PolyMesh> &taken) : m_table(table), m_read(taken) {}
    bool find(const QString &id, PolyMesh *mesh, QString *why) {
        if (const auto found = m_read.constFind(id); found != m_read.constEnd()) {
            *mesh = *found;
            return true;
        }
        if (!m_table.contains(id)) {
            *why = QString("the scene's meshes have no \"%1\"").arg(id);
            return false;
        }
        const QJsonObject entry = m_table.value(id).toObject();
        if (entry.contains("primitive")) {
            const QString kind = entry.value("primitive").toString();
            if (!meshKinds().contains(kind)) {
                *why = QString("mesh \"%1\" is no primitive Omablend knows").arg(id);
                return false;
            }
            *mesh = makePrimitive(kind);
        } else if (!meshFromJson(entry, mesh, why, &m_made)) {
            return false;
        }
        m_read.insert(id, *mesh);
        return true;
    }

    // What curves, texts and blends came to, those of the objects too.
    qint64 *made() { return &m_made; }

private:
    QJsonObject m_table;
    QHash<QString, PolyMesh> m_read;
    qint64 m_made = 0;
};

// All that objects share as their material.
QJsonObject lookToJson(const SceneObject &object) {
    QJsonObject look = materialToJson(object.color, object.hasMesh() ? object.material : SurfaceMaterial());
    if (object.hasMesh() && !object.parts.isEmpty())
        look.insert("parts", partsToJson(object.parts));
    return look;
}

} // namespace

QByteArray sceneToJson(const QVector<SceneObject> &objects, const RenderSettings &render, const Timing &timing,
                       const QString &folder, const QJsonObject &extra, const Collections &collections, const Rules &rules) {
    QByteArray json;
    const SceneSink sink = [&](QByteArrayView piece) {
        json += piece;
        return true;
    };
    sendSceneJson(sink, objects, render, timing, folder, extra, collections, rules);
    return json;
}

bool sendSceneJson(const SceneSink &sink, const QVector<SceneObject> &objects, const RenderSettings &render, const Timing &timing,
                   const QString &folder, const QJsonObject &extra, const Collections &collections, const Rules &rules) {
    QJsonArray list;
    const QVector<int> parents = parentRows(objects);
    MeshTable meshes(objects);
    RecipeTable recipes;
    QJsonObject materials;
    QHash<QString, int> materialUsers;
    for (const SceneObject &object : objects)
        if (!object.materialId.isEmpty())
            ++materialUsers[object.materialId];
    for (qsizetype row = 0; row < objects.size(); ++row) {
        const SceneObject &object = objects[row];
        QJsonObject entry{{"name", object.name},
                          {"kind", object.kind},
                          {"position", toArray(object.position)},
                          {"rotation", toArray(object.rotation)},
                          {"scale", toArray(object.scale)}};
        if (!object.key.isEmpty())
            entry.insert("id", object.key);
        if (object.hasMesh())
            if (const QJsonValue mesh = meshes.of(object); !mesh.isUndefined())
                entry.insert("mesh", mesh);
        // Only a hidden object says so, so a scene with nothing hidden is
        // written as it always was.
        if (!object.visible)
            entry.insert("visible", false);
        // A light or a camera has no surface and never writes a material but
        // its colour. One that is shared is written once, in "materials".
        if (object.hasMesh() && materialUsers.value(object.materialId) > 1) {
            entry.insert("material", object.materialId);
            if (!materials.contains(object.materialId))
                materials.insert(object.materialId, lookToJson(object));
        } else {
            const QJsonObject look = lookToJson(object);
            for (auto it = look.begin(); it != look.end(); ++it)
                entry.insert(it.key(), it.value());
        }
        if (object.isLight() || object.isCamera())
            writeStaging(object, &entry);
        if (object.isBone())
            entry.insert("length", shortest(object.length));
        // Only an object with modifiers says so.
        if (object.hasMesh() && !object.modifiers.isEmpty())
            entry.insert("modifiers", modifiersToJson(object.modifiers, &recipes));
        if (object.hasMesh() && !object.hairs.isEmpty()) {
            QJsonArray hairs;
            for (const Hair &hair : object.hairs)
                hairs << hairToJson(hair);
            entry.insert("hair", hairs);
        }
        if (object.hasMesh() && !object.particles.isEmpty()) {
            QJsonArray sets;
            for (const Particles &set : object.particles)
                sets << particlesToJson(set);
            entry.insert("particles", sets);
        }
        // The parent by its place in the list, as names needn't be unique;
        // only a linked object says so.
        if (parents[row] >= 0)
            entry.insert("parent", parents[row]);
        if (!object.collection.isEmpty())
            entry.insert("collection", object.collection);
        // Only an animated object says so.
        if (!object.tracks.isEmpty())
            entry.insert("tracks", tracksToJson(object.tracks));
        if (object.ground.isSet())
            entry.insert("ground", groundToJson(object.ground));
        rigToJson(object.rig, &entry);
        addUnknown(&entry, object.extra, objectParts);
        list << entry;
    }
    QJsonObject root{{"format", "omablend"}, {"version", sceneVersion}, {"objects", list}};
    if (!meshes.json.isEmpty())
        root.insert("meshes", meshes.json);
    if (!materials.isEmpty())
        root.insert("materials", materials);
    // The environment sits at the root, not in "render", though it is kept
    // with the render settings; each is written only when it isn't the
    // default.
    if (const QJsonObject settings = renderToJson(render); !settings.isEmpty())
        root.insert("render", settings);
    if (const QJsonObject environment = EnvironmentFile::toJson(render.environment, folder); !environment.isEmpty())
        root.insert("environment", environment);
    if (timing != Timing())
        root.insert("animation", timingToJson(timing));
    if (!collections.isEmpty())
        root.insert("collections", collectionsToJson(collections));
    if (!rules.isEmpty())
        root.insert("rules", rulesToJson(rules));
    if (!recipes.json.isEmpty())
        root.insert("recipes", recipes.json);
    addUnknown(&root, extra, rootParts);
    TextOut out(sink);
    meshes.write(root, &out);
    return out.finish();
}

bool sceneFromJson(const QByteArray &data, QVector<SceneObject> *objects, SceneError *error, RenderSettings *render,
                   Timing *timing, QJsonObject *extra, int *fileVersion, Collections *collections, Rules *rules) {
    // The meshes first, straight from the text, and the rest as JSON.
    const TakenMeshes taken = takeMeshes(data);
    QJsonParseError parse;
    const QJsonDocument document = QJsonDocument::fromJson(taken.rest, &parse);
    if (parse.error != QJsonParseError::NoError) {
        *error = {SceneError::NotJson, {parse.errorString()}};
        return false;
    }
    const QJsonObject root = document.object();
    const QJsonValue version = root.value("version");
    if (!document.isObject() || root.value("format").toString() != "omablend" || !version.isDouble()
        || version.toDouble() != std::floor(version.toDouble()) || version.toDouble() < 1
        || !root.value("objects").isArray()) {
        *error = {SceneError::NotAScene, {}};
        return false;
    }
    if (version.toDouble() > sceneVersion) {
        *error = {SceneError::NewerVersion, {}};
        return false;
    }

    RenderSettings settings;
    if (root.contains("render")) {
        QString field;
        if (!renderFromJson(root.value("render"), &settings, &field)) {
            *error = {SceneError::BadRenderSetting, {field}};
            return false;
        }
    }
    if (root.contains("environment")) {
        QString field;
        const QString key = settings.environment.key;
        if (!EnvironmentFile::fromJson(root.value("environment"), &settings.environment, &field)) {
            *error = {SceneError::BadRenderSetting, {field}};
            return false;
        }
        settings.environment.key = key;
    }

    Timing frames;
    if (root.contains("animation")) {
        QString field;
        if (!timingFromJson(root.value("animation"), &frames, &field)) {
            *error = {SceneError::BadAnimation, {field}};
            return false;
        }
    }

    Collections groups;
    if (root.contains("collections")) {
        int number = 0;
        QString field;
        if (!collectionsFromJson(root.value("collections"), &groups, &number, &field)) {
            *error = {SceneError::BadCollection, {QString::number(number), field}};
            return false;
        }
    }
    Rules promises;
    if (root.contains("rules")) {
        int number = 0;
        QString field;
        if (!rulesFromJson(root.value("rules"), &promises, &number, &field)) {
            *error = {SceneError::BadRule, {QString::number(number), field}};
            return false;
        }
    }
    ReadRecipes recipes;
    if (root.contains("recipes")) {
        QString why;
        if (!recipesFromJson(root.value("recipes"), &recipes, &why)) {
            *error = {SceneError::BadRecipe, {why}};
            return false;
        }
    }
    QSet<QString> groupKeys;
    for (const Collection &group : std::as_const(groups))
        groupKeys << group.key;

    for (const char *table : {"meshes", "materials"})
        if (root.contains(table) && !root.value(table).isObject()) {
            *error = {SceneError::NotAScene, {}};
            return false;
        }
    ReadMeshes meshes(root.value("meshes").toObject(), taken.table);
    const QJsonObject materials = root.value("materials").toObject();
    QSet<QString> keys;
    QHash<int, QString> parentKeys;

    QVector<SceneObject> read;
    bool activeSeen = false;
    const QJsonArray list = root.value("objects").toArray();
    for (qsizetype i = 0; i < list.size(); ++i) {
        const QString number = QString::number(i + 1);
        auto bad = [&](const QString &field) {
            *error = {SceneError::BadField, {number, field}};
            return false;
        };
        const QJsonObject entry = list[i].toObject();
        if (!list[i].isObject())
            return bad("kind");
        SceneObject object;
        object.id = int(i) + 1;
        if (!entry.value("kind").isString())
            return bad("kind");
        object.kind = entry.value("kind").toString();
        const bool imported = object.kind == importedKind;
        const bool staged = isLightKind(object.kind) || isCameraKind(object.kind);
        const bool bone = isBoneKind(object.kind);
        if (!meshKinds().contains(object.kind) && !imported && !staged && !bone) {
            *error = {SceneError::UnknownKind, {number, object.kind}};
            return false;
        }
        object.name = entry.value("name").toString().trimmed();
        if (object.name.isEmpty())
            return bad("name");
        if (!fromArray(entry.value("position"), &object.position))
            return bad("position");
        if (!fromArray(entry.value("rotation"), &object.rotation))
            return bad("rotation");
        if (!fromArray(entry.value("scale"), &object.scale))
            return bad("scale");
        // An imported mesh has no primitive to stand in for it.
        if (imported && (version.toDouble() < 2 || !entry.contains("mesh")))
            return bad("mesh");
        if (entry.contains("visible") && !entry.value("visible").isBool())
            return bad("visible");
        object.visible = entry.value("visible").toBool(true);
        // Its lasting id; two objects can't have the same.
        if (entry.contains("id")) {
            object.key = entry.value("id").toString();
            if (!isId(object.key) || keys.contains(object.key))
                return bad("id");
            keys.insert(object.key);
        }
        if (entry.contains("collection")) {
            object.collection = entry.value("collection").toString();
            if (!groupKeys.contains(object.collection))
                return bad("collection");
        }
        // Its material is its own fields, or one of the scene's by id, and
        // never some of each, which would leave it unclear which counts.
        QJsonObject look = entry;
        if (entry.contains("material")) {
            object.materialId = entry.value("material").toString();
            if (staged || bone || !isId(object.materialId) || !materials.value(object.materialId).isObject())
                return bad("material");
            for (const QString &field : materialFields)
                if (entry.contains(field))
                    return bad(field);
            look = materials.value(object.materialId).toObject();
        }
        if (QString field; !materialFromJson(look, &object.color, &object.material, &field))
            return bad(entry.contains("material") ? "material: " + field : field);
        if (QString field; look.contains("parts") && !partsFromJson(look.value("parts"), &object.parts, &field))
            return bad(entry.contains("material") ? "material: " + field : field);
        if (entry.contains("length") != bone)
            return bad("length");
        if (staged || bone) {
            // A light, a camera or a bone has no shape to carry, and no
            // surface for a material: a file that gives it one is refused,
            // as one giving it a mesh is, rather than the field dropped.
            if (entry.contains("mesh"))
                return bad("mesh");
            for (const char *field : {"metallic", "roughness", "emission", "transmission", "ior", "shading", "texture", "vary", "parts"})
                if (entry.contains(field))
                    return bad(field);
            for (const QString &field : layerFields())
                if (entry.contains(field))
                    return bad(field);
            if (bone) {
                const double length = entry.value("length").toDouble();
                if (!entry.value("length").isDouble() || !(length >= double(minBoneLength) - 1e-9 && length <= double(maxBoneLength)))
                    return bad("length");
                object.length = float(length);
                for (const char *field : {"light", "camera"})
                    if (entry.contains(field))
                        return bad(field);
            }
            // Nor has the first two a scale.
            if (staged)
                object.scale = {1, 1, 1};
            QString field;
            if (staged && !readStaging(entry, &object, &field))
                return bad(field);
            if (object.activeCamera && std::exchange(activeSeen, true))
                return bad("camera");
        } else if (entry.contains("light") || entry.contains("camera")) {
            return bad(entry.contains("light") ? "light" : "camera");
        } else if (version.toDouble() < 2 || !entry.contains("mesh")) {
            object.mesh = makePrimitive(object.kind);
        } else if (const auto own = taken.objects.constFind(i); own != taken.objects.constEnd()) {
            object.mesh = *own;
        } else if (const QJsonValue mesh = entry.value("mesh"); mesh.isString() || mesh.toObject().contains("copyOf")) {
            // The scene's mesh with this id: the same one as the others
            // that name it, or its own that is like it for now.
            const QString id = mesh.isString() ? mesh.toString() : mesh.toObject().value("copyOf").toString();
            if (QString why; !isId(id) || !meshes.find(id, &object.mesh, &why)) {
                *error = {SceneError::BadMesh, {number, why.isEmpty() ? QStringLiteral("its mesh names no id") : why}};
                return false;
            }
            if (mesh.isString())
                object.meshId = id;
        } else if (QString why; !meshFromJson(entry.value("mesh"), &object.mesh, &why, meshes.made())) {
            *error = {SceneError::BadMesh, {number, why}};
            return false;
        }
        if (entry.contains("modifiers")) {
            // A light, a camera or a bone has no mesh to modify.
            if (staged || bone) {
                *error = {SceneError::StagedModifiers, {number}};
                return false;
            }
            if (!modifiersFromJson(entry.value("modifiers"), number, recipes, &object.modifiers, error))
                return false;
        }
        if (entry.contains("hair")) {
            const QJsonArray hairs = entry.value("hair").toArray();
            if (staged || bone || !entry.value("hair").isArray() || hairs.size() > maxHairs)
                return bad("hair");
            for (const QJsonValue &one : hairs) {
                Hair hair;
                QString why;
                if (!one.isObject() || !hairFromJson(one.toObject(), &hair, &why))
                    return bad(why.isEmpty() ? QStringLiteral("hair") : QStringLiteral("hair (%1)").arg(why));
                if (std::any_of(object.hairs.cbegin(), object.hairs.cend(), [&](const Hair &had) { return had.name == hair.name; }))
                    return bad(QStringLiteral("hair (two are called \"%1\")").arg(hair.name));
                object.hairs << hair;
            }
        }
        if (entry.contains("particles")) {
            const QJsonArray sets = entry.value("particles").toArray();
            if (staged || bone || !entry.value("particles").isArray() || sets.size() > maxParticleSets)
                return bad("particles");
            for (const QJsonValue &one : sets) {
                Particles set;
                QString why;
                if (!one.isObject() || !particlesFromJson(one.toObject(), &set, &why))
                    return bad(why.isEmpty() ? QStringLiteral("particles") : QStringLiteral("particles (%1)").arg(why));
                if (std::any_of(object.particles.cbegin(), object.particles.cend(), [&](const Particles &had) { return had.name == set.name; }))
                    return bad(QStringLiteral("particles (two are called \"%1\")").arg(set.name));
                object.particles << set;
            }
        }
        // The parent's place in the list, counting from 0. Kept for now as
        // the id the parent is read with, which is one more; it is checked
        // once every object is read, as a child may come before its parent.
        if (entry.value("parent").isString()) {
            parentKeys.insert(int(i), entry.value("parent").toString());
        } else if (entry.contains("parent")) {
            const double parent = entry.value("parent").toDouble(-1);
            if (!entry.value("parent").isDouble() || parent != std::floor(parent) || parent < 0 || parent >= list.size())
                return bad("parent");
            object.parent = int(parent) + 1;
        }
        if (QString wrong; !rigFromJson(entry, &object.rig, &wrong))
            return bad(wrong);
        // After the numbers, which can have keys.
        if (entry.contains("tracks") && !tracksFromJson(entry.value("tracks"), object, number, &object.tracks, error))
            return false;
        object.unmade = object.mesh.isEmpty() && isMadeMesh(object.mesh) && *meshes.made() > sceneRoom;
        if (const QJsonObject ground = entry.value("ground").toObject(); entry.contains("ground")) {
            if (!entry.value("ground").isObject() || !ground.contains("flat") || !ground.contains("made"))
                return bad("ground");
            if (!tracksFromJson(ground.value("flat"), object, number, &object.ground.flat, error) || !tracksFromJson(ground.value("made"), object, number, &object.ground.made, error))
                return false;
            const QJsonValue with = ground.value("with"), body = ground.value("body");
            if ((ground.contains("with") && !with.isArray()) || (ground.contains("body") && !body.isBool()))
                return bad("ground");
            object.ground.body = body.toBool();
            for (const QJsonValue &key : with.toArray()) {
                if (key.toString().isEmpty())
                    return bad("ground");
                object.ground.with << key.toString();
            }
            // An older Omablend keeps this as it is, also where it took the keys away.
            if (!trackFor(object.tracks, Channel::Position))
                object.ground = {};
        }
        dropLostShapes(&object);
        object.extra = unknownIn(entry, objectFields, objectParts);
        read << object;
    }
    // One named by its lasting id.
    for (auto it = parentKeys.begin(); it != parentKeys.end(); ++it) {
        const auto parent = std::find_if(read.cbegin(), read.cend(), [&](const SceneObject &o) { return o.key == it.value(); });
        if (it.value().isEmpty() || parent == read.cend()) {
            *error = {SceneError::BadField, {QString::number(it.key() + 1), "parent"}};
            return false;
        }
        read[it.key()].parent = parent->id;
    }
    // A loop of parents has no top for its objects to hang from: refused,
    // naming the first object in it.
    for (qsizetype i = 0; i < read.size(); ++i) {
        int up = read[i].parent;
        for (qsizetype steps = 0; up > 0 && steps < read.size(); ++steps) {
            if (up == read[i].id) {
                *error = {SceneError::ParentLoop, {QString::number(i + 1)}};
                return false;
            }
            up = read[up - 1].parent;
        }
    }
    if (!readCuts(&read, error))
        return false;
    withhold(&read, groups);
    settleRigs(&read);
    settleMade(&read);
    settleCuts(&read);
    setHairRate(&read, frames.fps);
    *objects = read;
    if (collections)
        *collections = groups;
    if (rules)
        *rules = promises;
    if (render)
        *render = settings;
    if (timing)
        *timing = frames;
    if (extra)
        *extra = unknownIn(root, rootFields, rootParts);
    if (fileVersion)
        *fileVersion = version.toInt();
    return true;
}
