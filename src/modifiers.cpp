#include "modifiers.h"

#include "texcoords.h"

#include "attributes.h"

#include <QElapsedTimer>
#include <QMultiHash>
#include <QMutex>
#include <algorithm>
#include <cmath>
#include <deque>
#include <functional>

#include "backend.h"
#include "edgemodifiers.h"
#include "sceneroom.h"

QString modifierTypeName(Modifier::Type type) {
    switch (type) {
    case Modifier::Array: return QStringLiteral("array");
    case Modifier::Subdivision: return QStringLiteral("subdivision");
    case Modifier::Boolean: return QStringLiteral("boolean");
    case Modifier::Recipe: return QStringLiteral("recipe");
    case Modifier::Skin: return QStringLiteral("skin");
    case Modifier::Bevel: return QStringLiteral("bevel");
    case Modifier::Solidify: return QStringLiteral("solidify");
    case Modifier::Mirror: break;
    }
    return QStringLiteral("mirror");
}

qint64 modifierWork(Modifier::Type type, qint64 handled) {
    switch (type) {
    case Modifier::Boolean:
    case Modifier::Bevel: return 4 * handled;
    case Modifier::Solidify: return 2 * handled;
    default: return handled;
    }
}

bool modifierTypeFromName(const QString &name, Modifier::Type *type) {
    if (name == "mirror")
        *type = Modifier::Mirror;
    else if (name == "array")
        *type = Modifier::Array;
    else if (name == "subdivision")
        *type = Modifier::Subdivision;
    else if (name == "boolean")
        *type = Modifier::Boolean;
    else if (name == "recipe")
        *type = Modifier::Recipe;
    else if (name == "skin")
        *type = Modifier::Skin;
    else if (name == "bevel")
        *type = Modifier::Bevel;
    else if (name == "solidify")
        *type = Modifier::Solidify;
    else
        return false;
    return true;
}

QVector<QString> Modifier::uses() const {
    QVector<QString> keys;
    if (type == Boolean)
        keys << with;
    else if (type == Recipe)
        for (const QString &key : objects)
            if (!keys.contains(key))
                keys << key;
    for (const SkinBone &bone : bones)
        keys << bone.bone;
    return keys;
}

void Modifier::exchange(const QHash<QString, QString> &keys) {
    if (type == Boolean)
        with = keys.value(with, with);
    for (QString &key : objects)
        key = keys.value(key, key);
    for (SkinBone &bone : bones)
        bone.bone = keys.value(bone.bone, bone.bone);
}

QString skinMethodName(SkinMethod method) { return method == SkinMethod::Linear ? QStringLiteral("linear") : QStringLiteral("volume"); }

bool skinMethodFromName(const QString &name, SkinMethod *method) {
    if (name != "linear" && name != "volume")
        return false;
    *method = name == "linear" ? SkinMethod::Linear : SkinMethod::DualQuaternion;
    return true;
}

QString booleanName(BooleanKind kind) {
    switch (kind) {
    case BooleanKind::Union: return QStringLiteral("union");
    case BooleanKind::Intersection: return QStringLiteral("intersection");
    case BooleanKind::Difference: break;
    }
    return QStringLiteral("difference");
}

QString wearsName(Modifier::Wears wears) {
    switch (wears) {
    case Modifier::Wears::Own: return QStringLiteral("own");
    case Modifier::Wears::Other: return QStringLiteral("other");
    case Modifier::Wears::Usual: break;
    }
    return {};
}

bool wearsFromName(const QString &name, Modifier::Wears *wears) {
    if (name == "own")
        *wears = Modifier::Wears::Own;
    else if (name == "other")
        *wears = Modifier::Wears::Other;
    else
        return false;
    return true;
}

QString troubleText(ModifierTrouble trouble, const QString &with) {
    const QString other = with.isEmpty() ? QStringLiteral("what it names") : u'"' + with + u'"';
    switch (trouble) {
    case ModifierTrouble::None: break;
    case ModifierTrouble::Short: return QStringLiteral("cut short at the limit of %1 faces").arg(maxEvaluatedFaces);
    case ModifierTrouble::Lost: return other + QStringLiteral(" can't be found, or one of the two is scaled to nothing");
    case ModifierTrouble::Open: return QStringLiteral("its own surface is open, so it has no inside to cut or join");
    case ModifierTrouble::OtherOpen: return other + QStringLiteral(" has an open surface, so it has no inside to cut or join with");
    case ModifierTrouble::Missed: return other + QStringLiteral(" doesn't reach into it");
    case ModifierTrouble::NothingLeft: return QStringLiteral("nothing would be left of it");
    case ModifierTrouble::Failed: return QStringLiteral("it meets %1 in a way that couldn't be worked out; move one a little").arg(other);
    case ModifierTrouble::Crowded: return QStringLiteral("it and %1 have more than %2 materials, the most one object can have").arg(other).arg(maxMaterialParts);
    case ModifierTrouble::Unmade: return QStringLiteral("it can't be made");
    case ModifierTrouble::Unheld: return QStringLiteral("none of its points has a weight for any of its bones");
    case ModifierTrouble::Narrow: return QStringLiteral("part of it is narrower than was asked for, as there is no room for more");
    case ModifierTrouble::Unmarked: return QStringLiteral("no attribute on its edges is called %1").arg(other);
    case ModifierTrouble::Blunt: return QStringLiteral("it has no such edges to bevel");
    case ModifierTrouble::Unbevelled: return QStringLiteral("its edges meet in a way that couldn't be bevelled; a smaller width may do");
    case ModifierTrouble::NoRoom:
        return QStringLiteral("all the scene's modifiers together are over the %1 million points and faces there is room for").arg(sceneRoom / 1000000);
    }
    return {};
}

namespace {

// Whether a mesh this big can grow by so many more vertices and faces and
// stay within the limits; worked out in 64 bits, as a stack of arrays can
// ask for more than an int holds.
bool fits(const PolyMesh &mesh, qint64 moreVertices, qint64 moreFaces) {
    return qint64(mesh.vertices.size()) + moreVertices <= maxEvaluatedVertices
        && qint64(mesh.faces.size()) + moreFaces <= maxEvaluatedFaces;
}

// The mesh and its reflection along one axis, as Modifier describes.
void mirror(PolyMesh *mesh, int axis, bool *cut) {
    const qsizetype vertexCount = mesh->vertices.size(), faceCount = mesh->faces.size();
    QVector<int> copyOf(vertexCount);
    QVector<QVector3D> added;
    Origins origins = Origins::same(*mesh);
    for (qsizetype v = 0; v < vertexCount; ++v) {
        const QVector3D &point = mesh->vertices[v];
        if (std::abs(point[axis]) <= mirrorWeld) {
            copyOf[v] = int(v);
            continue;
        }
        QVector3D reflected = point;
        reflected[axis] = -reflected[axis];
        copyOf[v] = int(vertexCount + added.size());
        added << reflected;
        origins.addVertex(int(v));
    }
    FaceList faces;
    for (qsizetype f = 0; f < faceCount; ++f) {
        const Face face = mesh->faces[f];
        if (std::all_of(face.cbegin(), face.cend(), [&](int v) { return copyOf[v] == v; }))
            continue;
        // Reversed, so the reflected face still faces out.
        QVector<int> reversed;
        reversed.reserve(face.size());
        for (qsizetype c = face.size() - 1; c >= 0; --c)
            reversed << copyOf[face[c]];
        faces << reversed;
        origins.addFace(int(f));
    }
    if (!fits(*mesh, added.size(), faces.size())) {
        *cut = true;
        return;
    }
    const PolyMesh before = *mesh;
    mesh->vertices += added;
    mesh->faces += faces;
    carry(before, mesh, origins);
    if (axis == 0)
        swapSides(mesh, vertexCount);
}

// The mesh and count - 1 copies of it, each a step further along.
void array(PolyMesh *mesh, const Modifier &modifier, const QVector3D &scale, bool *cut) {
    const qsizetype vertexCount = mesh->vertices.size(), faceCount = mesh->faces.size();
    if (faceCount == 0 || modifier.count <= 1)
        return;
    QVector3D step;
    for (int i = 0; i < 3; ++i)
        step[i] = scale[i] == 0 ? 0 : modifier.offset[i] / scale[i];
    qint64 copies = modifier.count - 1;
    // As many as fit, the rest left out.
    const qint64 room = std::min((maxEvaluatedVertices - qint64(vertexCount)) / qint64(std::max<qsizetype>(vertexCount, 1)),
                                 (maxEvaluatedFaces - qint64(faceCount)) / qint64(faceCount));
    if (room < copies) {
        *cut = true;
        copies = std::max<qint64>(room, 0);
    }
    const PolyMesh before = *mesh;
    Origins origins = Origins::same(before);
    mesh->vertices.reserve(vertexCount * (copies + 1));
    mesh->faces.reserve(faceCount * (copies + 1));
    for (qint64 i = 1; i <= copies; ++i) {
        const QVector3D move = step * float(i);
        const int shift = int(vertexCount * i);
        for (qsizetype v = 0; v < vertexCount; ++v)
            mesh->vertices << mesh->vertices[v] + move;
        for (qsizetype f = 0; f < faceCount; ++f) {
            QVector<int> face = mesh->faces[f];
            for (int &corner : face)
                corner += shift;
            mesh->faces << face;
        }
        for (qsizetype v = 0; v < vertexCount; ++v)
            origins.addVertex(int(v));
        for (qsizetype f = 0; f < faceCount; ++f)
            origins.addFace(int(f));
    }
    carry(before, mesh, origins);
}

// The mesh subdivided, at the highest level up to the one asked for whose
// result stays within the limits, found from the counts before any of it is
// made.
void subdivide(PolyMesh *mesh, int levels, bool *cut, bool *subdividedOut) {
    levels = qBound(0, levels, maxSubdivisionLevel);
    int level = subdivisionLevelWithin(*mesh, levels, maxEvaluatedFaces);
    while (level > 0 && subdividedVertexCount(*mesh, level) > maxEvaluatedVertices)
        --level;
    if (level < levels)
        *cut = true;
    if (level == 0)
        return;
    *mesh = subdivided(*mesh, level);
    *subdividedOut = true;
}

// The mesh cut by, joined with or kept within the piece.
ModifierTrouble combine(PolyMesh *mesh, const Modifier &modifier, const QVector<ModifierPiece> &pieces, const QVector3D &scale, Looks *looks,
                        Joining *joining) {
    const auto piece = std::find_if(pieces.cbegin(), pieces.cend(), [&](const ModifierPiece &one) { return one.key == modifier.with; });
    if (piece == pieces.cend() || piece->mesh.isEmpty())
        return ModifierTrouble::Lost;
    if (qint64(mesh->faces.size()) + piece->mesh.faces.size() > maxEvaluatedFaces
        || qint64(mesh->vertices.size()) + piece->mesh.vertices.size() > maxEvaluatedVertices)
        return ModifierTrouble::Short;
    PolyMesh other = piece->mesh;
    for (QVector3D &vertex : other.vertices)
        vertex = piece->into.map(vertex);
    // Whether their boxes are apart, which takes no working out.
    bool apart = mesh->vertices.isEmpty();
    for (int axis = 0; axis < 3 && !apart; ++axis) {
        const auto less = [axis](const QVector3D &a, const QVector3D &b) { return a[axis] < b[axis]; };
        const auto [lowA, highA] = std::minmax_element(mesh->vertices.cbegin(), mesh->vertices.cend(), less);
        const auto [lowB, highB] = std::minmax_element(other.vertices.cbegin(), other.vertices.cend(), less);
        apart = (*lowA)[axis] > (*highB)[axis] || (*lowB)[axis] > (*highA)[axis];
    }
    if (!isClosedMesh(*mesh))
        return ModifierTrouble::Open;
    if (!isClosedMesh(other))
        return ModifierTrouble::OtherOpen;
    if (apart && modifier.how == BooleanKind::Difference)
        return ModifierTrouble::Missed;
    if (apart && modifier.how == BooleanKind::Intersection)
        return ModifierTrouble::NothingLeft;
    // Within a recipe the two are numbered alike, and nothing is brought.
    const bool brings = modifier.bringsLooks() && !piece->brought.looks.isEmpty();
    QVector<MaterialPart> parts = looks->parts;
    const ShapeResult result = brings ? joinWithLooks(*mesh, other, modifier.how, piece->brought, scale, looks->own, &parts, joining)
                                      : meshBoolean(*mesh, other, modifier.how);
    if (!result.ok())
        return result.crowded ? ModifierTrouble::Crowded : result.nothing ? ModifierTrouble::NothingLeft : ModifierTrouble::Failed;
    if (result.mesh.faces.size() > maxEvaluatedFaces || result.mesh.vertices.size() > maxEvaluatedVertices)
        return ModifierTrouble::Short;
    // One that only touches it takes nothing off.
    if (modifier.how == BooleanKind::Difference && result.faces.isEmpty()) {
        const double was = std::abs(meshVolume(*mesh));
        if (std::abs(was - std::abs(meshVolume(result.mesh))) <= was * 1e-6)
            return ModifierTrouble::Missed;
    }
    *mesh = result.mesh;
    looks->parts = parts;
    while (looks->from.size() < parts.size())
        looks->from << modifier.with;
    return ModifierTrouble::None;
}

// The recipe's shape, made with its own numbers and the pieces it names.
ModifierTrouble cook(PolyMesh *mesh, const Modifier &modifier, const QVector<ModifierPiece> &pieces, QString *said, Looks *looks, QVector<MaterialPart> *brought, qint64 *work) {
    if (!modifier.recipe) {
        *said = QStringLiteral("it has no recipe");
        return ModifierTrouble::Unmade;
    }
    RecipeGiven given;
    given.numbers = modifier.numbers;
    given.base = *mesh;
    given.parts = looks->parts;
    given.room = std::max<qint64>(0, sceneRoom - *work);
    for (auto it = modifier.objects.cbegin(); it != modifier.objects.cend(); ++it)
        for (const ModifierPiece &piece : pieces)
            if (piece.key == it.value())
                given.objects.insert(it.key(), RecipeObject{piece.mesh, piece.into});
    const RecipeMade made = makeRecipe(*modifier.recipe, given, modifier.shows);
    *work += made.work;
    // Numbers that others drive may well come to nothing for a while. Any
    // other recipe that makes nothing is a slip, and the mesh stays to be seen.
    if (made.nothing && !modifier.formulas.isEmpty()) {
        *mesh = {};
        return ModifierTrouble::None;
    }
    *said = made.trouble;
    if (!made.ok())
        return ModifierTrouble::Unmade;
    *mesh = made.mesh;
    *brought = made.parts.mid(looks->parts.size());
    looks->parts = made.parts;
    looks->from.resize(made.parts.size());
    return ModifierTrouble::None;
}

// Does what it is given to a mesh the size it has in the scene, and leaves
// it in its own again.
EdgeResult atScale(const PolyMesh &mesh, const QVector3D &scale, const std::function<EdgeResult(const PolyMesh &)> &shape) {
    QVector3D size;
    for (int axis = 0; axis < 3; ++axis)
        size[axis] = std::abs(scale[axis]) < 1e-6f ? 1 : std::abs(scale[axis]);
    if (size == QVector3D(1, 1, 1))
        return shape(mesh);
    PolyMesh sized = mesh;
    for (QVector3D &vertex : sized.vertices)
        vertex *= size;
    EdgeResult result = shape(sized);
    for (qsizetype i = 0; i < result.mesh.vertices.size(); ++i) {
        // One left where it was goes back exactly, not nearly.
        QVector3D &vertex = result.mesh.vertices[i];
        vertex = i < sized.vertices.size() && vertex == std::as_const(sized).vertices[i] ? mesh.vertices[i] : vertex / size;
    }
    return result;
}

ModifierTrouble bevel(PolyMesh *mesh, const Modifier &modifier, const QVector3D &scale, float *least) {
    BevelOptions options;
    options.width = modifier.width, options.segments = modifier.segments;
    options.angle = modifier.angle, options.marks = modifier.marks;
    options.mostFaces = maxEvaluatedFaces, options.mostVertices = maxEvaluatedVertices;
    const EdgeResult result = atScale(*mesh, scale, [&](const PolyMesh &sized) { return bevelled(sized, options); });
    switch (result.came) {
    case EdgeResult::NoEdges: return ModifierTrouble::Blunt;
    case EdgeResult::NoMarks: return ModifierTrouble::Unmarked;
    case EdgeResult::Failed: return ModifierTrouble::Unbevelled;
    case EdgeResult::TooMany:
    case EdgeResult::Made: break;
    }
    *mesh = result.mesh;
    *least = result.least * modifier.width;
    return result.came == EdgeResult::TooMany ? ModifierTrouble::Short : result.least < 0.999f ? ModifierTrouble::Narrow : ModifierTrouble::None;
}

ModifierTrouble solidify(PolyMesh *mesh, const Modifier &modifier, const QVector3D &scale, float *least) {
    // The walls, and a rim for every side of a face at the most.
    qint64 rims = 0;
    if (modifier.rims)
        for (const Face face : std::as_const(mesh->faces))
            rims += face.size();
    if (!fits(*mesh, mesh->vertices.size(), mesh->faces.size() + rims)) {
        // Then how many there are is worth finding out.
        rims = 0;
        QHash<MeshEdge, int> along;
        for (const Face face : std::as_const(mesh->faces))
            for (qsizetype c = 0; c < face.size(); ++c)
                ++along[makeEdge(face[c], face[(c + 1) % face.size()])];
        for (int faces : std::as_const(along))
            rims += modifier.rims && faces != 2 ? faces : 0;
        if (!fits(*mesh, mesh->vertices.size(), mesh->faces.size() + rims))
            return ModifierTrouble::Short;
    }
    SolidifyOptions options;
    options.thickness = modifier.thickness, options.side = modifier.side;
    options.rims = modifier.rims, options.even = modifier.even;
    const EdgeResult result = atScale(*mesh, scale, [&](const PolyMesh &sized) { return solidified(sized, options); });
    *mesh = result.mesh;
    *least = result.least * modifier.thickness;
    // Facets drawn together round a curve lose a hair of it, which is nothing.
    return result.least < 0.95f ? ModifierTrouble::Narrow : ModifierTrouble::None;
}

bool anyEnabled(const QVector<Modifier> &modifiers) {
    return std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &m) { return m.enabled; });
}

} // namespace

namespace {
// Applies the modifiers from the first to before the last to what `made` has.
void applySome(SkinBase *made, const QVector<Modifier> &modifiers, qsizetype first, qsizetype last, const QVector3D &scale,
               const QVector<ModifierPiece> &pieces) {
    PolyMesh &mesh = made->mesh;
    for (qsizetype i = first; i < last; ++i) {
        const Modifier &modifier = modifiers[i];
        // Of nothing only a recipe makes anything.
        if (!modifier.enabled || (mesh.isEmpty() && modifier.type != Modifier::Recipe))
            continue;
        ModifierTrouble &came = made->troubles[i];
        if (made->work > sceneRoom) {
            // More than a whole scene has room for, so it is left out anyway.
            came = ModifierTrouble::Short;
            made->cut = true;
            continue;
        }
        bool stopped = false;
        qint64 handled = roomOf(mesh);
        switch (modifier.type) {
        case Modifier::Mirror:
            for (int axis = 0; axis < 3; ++axis)
                if (modifier.axes[axis])
                    mirror(&mesh, axis, &stopped);
            break;
        case Modifier::Array:
            array(&mesh, modifier, scale, &stopped);
            break;
        case Modifier::Subdivision:
            subdivide(&mesh, modifier.levels, &stopped, &made->subdivided);
            break;
        case Modifier::Boolean:
            for (const ModifierPiece &piece : pieces)
                if (piece.key == modifier.with)
                    handled += roomOf(piece.mesh);
            came = combine(&mesh, modifier, pieces, scale, &made->looks, &made->looks.joinings[i]);
            stopped = came == ModifierTrouble::Short;
            // Drawn smooth throughout, the edge of a cut would be too.
            made->subdivided = made->subdivided && came != ModifierTrouble::None;
            break;
        case Modifier::Recipe:
            came = cook(&mesh, modifier, pieces, &made->said[i], &made->looks, &made->looks.recipes[i], &made->work);
            made->subdivided = made->subdivided && came != ModifierTrouble::None;
            break;
        case Modifier::Bevel:
            came = bevel(&mesh, modifier, scale, &made->leasts[i]);
            stopped = came == ModifierTrouble::Short;
            break;
        case Modifier::Solidify:
            came = solidify(&mesh, modifier, scale, &made->leasts[i]);
            stopped = came == ModifierTrouble::Short;
            break;
        case Modifier::Skin:
            break; // Between two of these: see below.
        }
        made->work += modifierWork(modifier.type, handled + roomOf(mesh));
        if (stopped)
            came = ModifierTrouble::Short;
        made->cut |= stopped;
    }
}

qsizetype skinAt(const QVector<Modifier> &modifiers) {
    for (qsizetype i = 0; i < modifiers.size(); ++i)
        if (modifiers[i].enabled && modifiers[i].type == Modifier::Skin)
            return i;
    return -1;
}

SkinBase startOf(const PolyMesh &base, const QVector<Modifier> &modifiers, const Looks &looks) {
    SkinBase made;
    made.mesh = base;
    made.troubles = QVector<ModifierTrouble>(modifiers.size(), ModifierTrouble::None);
    made.said = QStringList(modifiers.size());
    made.leasts = QVector<float>(modifiers.size(), 0);
    made.looks = looks;
    made.looks.from.resize(looks.parts.size());
    made.looks.joinings.resize(modifiers.size());
    made.looks.recipes.resize(modifiers.size());
    return made;
}

// The mesh as it comes to the skin that is the modifier in this place.
std::shared_ptr<const SkinBase> skinBaseOf(const PolyMesh &base, const QVector<Modifier> &modifiers, qsizetype skin, const QVector3D &scale,
                                           const QVector<ModifierPiece> &pieces, const Looks &looks, const SkinBase *held = nullptr) {
    auto made = std::make_shared<SkinBase>(startOf(base, modifiers, looks));
    applySome(made.get(), modifiers, 0, skin, scale, pieces);
    if (held)
        made->weights = held->weights, made->loose = held->loose;
    else
        made->weights = skinWeights(made->mesh, modifiers[skin].bones, &made->loose);
    if (made->loose == made->mesh.vertices.size())
        made->troubles[skin] = ModifierTrouble::Unheld;
    return made;
}

// The rest of it, from there on, the bones being where they are.
SkinBase fromSkin(const SkinBase &base, const QVector<Modifier> &modifiers, qsizetype skin, const QVector3D &scale,
                  const QVector<ModifierPiece> &pieces, const QVector<QMatrix4x4> &posed) {
    SkinBase made = base;
    if (!posed.isEmpty())
        made.mesh.vertices = skinned(base.mesh.vertices, base.weights, posed, modifiers[skin].method, scale);
    applySome(&made, modifiers, skin + 1, modifiers.size(), scale, pieces);
    return made;
}
} // namespace

PolyMesh applyModifiers(const PolyMesh &base, const QVector<Modifier> &modifiers, const QVector3D &scale, bool *cut,
                        bool *subdividedOut, const QVector<ModifierPiece> &pieces, QVector<ModifierTrouble> *troubles, QStringList *said,
                        Looks *looks, const QVector<QMatrix4x4> &posed, QVector<float> *leasts, qint64 *work) {
    const Looks own = looks ? *looks : Looks();
    SkinBase made;
    if (const qsizetype skin = skinAt(modifiers); skin >= 0) {
        made = fromSkin(*skinBaseOf(base, modifiers, skin, scale, pieces, own), modifiers, skin, scale, pieces, posed);
    } else {
        made = startOf(base, modifiers, own);
        applySome(&made, modifiers, 0, modifiers.size(), scale, pieces);
    }
    if (looks)
        *looks = made.looks;
    if (troubles)
        *troubles = made.troubles;
    if (said)
        *said = made.said;
    if (leasts)
        *leasts = made.leasts;
    if (work)
        *work = made.work;
    if (cut)
        *cut = made.cut;
    if (subdividedOut)
        *subdividedOut = made.subdivided;
    return made.mesh;
}

namespace {
// What objects have worked out lately, found by the mesh it was made from, so
// a thousand copies of one chair smooth it once. Only looked at while an
// object still holds the result, so nothing is kept for its own sake.
struct Lately {
    QMutex mutex;
    QMultiHash<const void *, std::weak_ptr<const EvaluatedMeshCache>> results;
    qsizetype tidyAt = 256;
};
Lately &lately() {
    static Lately all;
    return all;
}

std::shared_ptr<const EvaluatedMeshCache> keptLike(const SceneObject &object) {
    Lately &all = lately();
    const QMutexLocker lock(&all.mutex);
    const void *base = object.mesh.vertices.constData();
    for (auto it = all.results.constFind(base); it != all.results.constEnd() && it.key() == base; ++it)
        if (const auto kept = it.value().lock(); kept && kept->holdsFor(object))
            return kept;
    return nullptr;
}

void keep(const std::shared_ptr<const EvaluatedMeshCache> &made) {
    Lately &all = lately();
    const QMutexLocker lock(&all.mutex);
    if (all.results.size() >= all.tidyAt) {
        all.results.removeIf([](const auto &entry) { return entry.value().expired(); });
        all.tidyAt = std::max<qsizetype>(256, 2 * all.results.size());
    }
    all.results.insert(made->base.vertices.constData(), made);
}
} // namespace

Looks Looks::of(const SceneObject &object) {
    Looks looks;
    looks.own = ownLook(object);
    looks.parts = object.parts;
    return looks;
}

namespace {
bool bringsLooks(const QVector<Modifier> &modifiers) {
    return std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &m) { return m.enabled && m.bringsLooks(); });
}
bool sameTextures(const QVector<MaterialPart> &a, const QVector<MaterialPart> &b) {
    return std::equal(a.cbegin(), a.cend(), b.cbegin(), b.cend(),
                      [](const MaterialPart &one, const MaterialPart &other) { return one.material.texture == other.material.texture; });
}

// The mesh before the skin, as any that is alike but for its pose has it.
std::shared_ptr<const SkinBase> skinLike(const SceneObject &object) {
    if (object.evaluated && object.evaluated->skin && object.evaluated->isLike(object))
        return object.evaluated->skin;
    Lately &all = lately();
    const QMutexLocker lock(&all.mutex);
    const void *base = object.mesh.vertices.constData();
    for (auto it = all.results.constFind(base); it != all.results.constEnd() && it.key() == base; ++it)
        if (const auto kept = it.value().lock(); kept && kept->skin && kept->isLike(object))
            return kept->skin;
    return nullptr;
}

// What its bones hold is the same whatever its shapes do, as long as nothing
// comes between those and the skin, so a face that talks isn't asked again at
// every frame which bone holds what.
const SkinBase *heldAlike(const SceneObject &object, qsizetype skin) {
    const auto &kept = object.evaluated;
    const bool first = std::none_of(object.modifiers.cbegin(), object.modifiers.cbegin() + skin, [](const Modifier &m) { return m.enabled; });
    return first && kept && kept->skin && kept->modifiers == object.modifiers && kept->base == object.mesh ? kept->skin.get() : nullptr;
}
} // namespace

// Comparing with a mesh that shares its data is instant, so a cache that still
// holds costs next to nothing to confirm.
// Whether it is of the same mesh and modifiers, wherever the bones are and
// whatever its colours.
bool EvaluatedMeshCache::sameButPosed(const SceneObject &object) const {
    if (without != object.overRoom || modifiers != object.modifiers || base != object.mesh || shapes != shapeWeights(object))
        return false;
    // Only some measure anything in the scene.
    if (scale != object.scale
        && std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &m) { return m.enabled && m.heedsScale(); }))
        return false;
    // A recipe's materials are told from the object's by name.
    if (given.parts.size() != object.parts.size())
        return false;
    for (qsizetype i = 0; i < given.parts.size(); ++i)
        if (given.parts[i].name != object.parts[i].name)
            return false;
    return std::equal(pieces.cbegin(), pieces.cend(), object.pieces.cbegin(), object.pieces.cend(),
                      [](const ModifierPiece &a, const ModifierPiece &b) { return a.sameShape(b); });
}

bool EvaluatedMeshCache::sameShapeFor(const SceneObject &object) const { return posed == object.posed && sameButPosed(object); }

bool EvaluatedMeshCache::holdsFor(const SceneObject &object) const { return posed == object.posed && isLike(object); }

bool EvaluatedMeshCache::isLike(const SceneObject &object) const {
    if (!sameButPosed(object))
        return false;
    // What is joined in wears the object's own where it looks the same.
    return !bringsLooks(modifiers) || (given.own == ownLook(object) && given.parts == object.parts && pieces == object.pieces);
}

std::shared_ptr<const EvaluatedMeshCache> EvaluatedMeshCache::again(const SceneObject &object) const {
    Looks now = Looks::of(object);
    const Looks start = now;
    now.from.resize(now.parts.size());
    now.joinings = looks.joinings;
    now.recipes = looks.recipes;
    for (qsizetype i = 0; i < modifiers.size(); ++i) {
        const Modifier &modifier = modifiers[i];
        if (!modifier.enabled || troubles.value(i) != ModifierTrouble::None)
            continue;
        now.parts += looks.recipes[i];
        now.from.resize(now.parts.size());
        if (!modifier.bringsLooks())
            continue;
        const auto isIt = [&](const ModifierPiece &one) { return one.key == modifier.with; };
        const auto piece = std::find_if(object.pieces.cbegin(), object.pieces.cend(), isIt), old = std::find_if(pieces.cbegin(), pieces.cend(), isIt);
        if (piece == object.pieces.cend() || old == pieces.cend())
            return nullptr;
        const Joining &was = looks.joinings[i];
        QVector<int> numbers;
        if (piece->brought.looks.size() != was.seen.size()
            || !takeLooks(now.own, piece->brought.looks, was.seen, &now.parts, &numbers) || numbers != was.numbers)
            return nullptr;
        // Coordinates laid for a texture are for that one.
        if (was.laid && (now.own.material.texture != given.own.material.texture || !sameTextures(start.parts, given.parts)
                         || !sameTextures(piece->brought.looks, old->brought.looks)))
            return nullptr;
        while (now.from.size() < now.parts.size())
            now.from << modifier.with;
    }
    // A recipe's are told from those there were by name.
    if (now.parts.size() != looks.parts.size())
        return nullptr;
    if (std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &m) { return m.enabled && m.type == Modifier::Recipe; }))
        for (qsizetype i = 0; i < now.parts.size(); ++i)
            if (now.parts[i].name != looks.parts[i].name)
                return nullptr;
    auto fresh = std::make_shared<EvaluatedMeshCache>(*this);
    fresh->pieces = object.pieces;
    fresh->given = start;
    fresh->looks = now;
    fresh->took = 0;
    return fresh;
}

PolyMesh asLaid(const SceneObject &object, PolyMesh mesh) {
    if (!object.laid || object.laid->size() != 2 * mesh.faces.cornerCount())
        return mesh;
    mesh.attributes.removeIf([](const Attribute &one) { return one.name == uvName; });
    mesh.attributes << Attribute{uvName, AttributeOn::Corner, AttributeType::Vector2, *object.laid};
    return mesh;
}

static PolyMesh madeMesh(const SceneObject &object, bool *cut) {
    if (cut)
        *cut = false;
    const QVector<float> shapes = shapeWeights(object);
    if (!object.hasMesh() || (shapes.isEmpty() && !anyEnabled(object.modifiers)))
        return object.mesh;
    const std::shared_ptr<const EvaluatedMeshCache> &kept = object.evaluated;
    if (!kept || !kept->holdsFor(object)) {
        if (auto like = keptLike(object)) {
            object.evaluated = like;
            if (cut)
                *cut = like->cut;
            return like->result;
        }
        // What a skin starts from has its looks too, and is made with them anew.
        if (kept && !kept->skin && kept->sameShapeFor(object))
            if (auto again = kept->again(object)) {
                object.evaluated = again;
                keep(again);
                if (cut)
                    *cut = again->cut;
                return again->result;
            }
        QElapsedTimer timer;
        timer.start();
        auto fresh = std::make_shared<EvaluatedMeshCache>();
        fresh->base = object.mesh;
        fresh->shapes = shapes;
        const PolyMesh start = shapedBy(object.mesh, shapes);
        fresh->modifiers = object.modifiers;
        fresh->scale = object.scale;
        fresh->pieces = object.pieces;
        fresh->posed = object.posed;
        fresh->given = fresh->looks = Looks::of(object);
        if (object.overRoom) {
            fresh->without = fresh->cut = true;
            fresh->result = start;
            for (const Modifier &one : object.modifiers)
                fresh->troubles << (one.enabled ? ModifierTrouble::NoRoom : ModifierTrouble::None);
            fresh->said = QStringList(object.modifiers.size());
            fresh->leasts = QVector<float>(object.modifiers.size(), 0);
            fresh->looks.from.resize(fresh->looks.parts.size());
            fresh->looks.joinings.resize(object.modifiers.size());
            fresh->looks.recipes.resize(object.modifiers.size());
        } else if (const qsizetype skin = skinAt(object.modifiers); skin >= 0) {
            fresh->skin = skinLike(object);
            if (!fresh->skin)
                fresh->skin = skinBaseOf(start, object.modifiers, skin, object.scale, object.pieces, fresh->given, heldAlike(object, skin));
            const SkinBase made = fromSkin(*fresh->skin, object.modifiers, skin, object.scale, object.pieces, object.posed);
            fresh->result = made.mesh;
            fresh->cut = made.cut, fresh->subdivided = made.subdivided;
            fresh->troubles = made.troubles, fresh->said = made.said;
            fresh->leasts = made.leasts;
            fresh->looks = made.looks;
            fresh->work = made.work;
        } else {
            fresh->result = applyModifiers(start, object.modifiers, object.scale, &fresh->cut, &fresh->subdivided, object.pieces,
                                           &fresh->troubles, &fresh->said, &fresh->looks, {}, &fresh->leasts, &fresh->work);
        }
        fresh->took = timer.elapsed();
        object.evaluated = fresh;
        keep(fresh);
    }
    if (cut)
        *cut = object.evaluated->cut;
    return object.evaluated->result;
}

PolyMesh evaluatedMesh(const SceneObject &object, bool *cut) { return asLaid(object, madeMesh(object, cut)); }

namespace {
bool isBent(const SceneObject &object) {
    if (!object.posed.isEmpty())
        return true;
    const QVector<float> weights = shapeWeights(object);
    return std::any_of(weights.cbegin(), weights.cend(), [](float weight) { return weight != 0; });
}
} // namespace

PolyMesh unbentMesh(const SceneObject &object) {
    if (!isBent(object))
        return evaluatedMesh(object);
    // Asked for at every frame and the same at each, so the last few are held:
    // what holds an evaluated mesh otherwise is the object, which is another
    // one at every frame. Up to 32, and as many points as four large meshes have.
    static QMutex mutex;
    static std::deque<std::shared_ptr<const EvaluatedMeshCache>> held;
    SceneObject still = object;
    still.mesh = withoutShapes(object.mesh);
    still.posed.clear();
    still.evaluated = nullptr;
    const PolyMesh mesh = evaluatedMesh(still);
    if (const std::shared_ptr<const EvaluatedMeshCache> made = still.evaluated) {
        const QMutexLocker lock(&mutex);
        if (const auto had = std::find(held.begin(), held.end(), made); had != held.end())
            held.erase(had);
        held.push_front(made);
        qsizetype points = 0;
        size_t keep = 0;
        for (const auto &one : held) {
            points += one->result.vertices.size();
            if (keep > 0 && (points > 4000000 || keep >= 32))
                break;
            ++keep;
        }
        held.resize(keep);
    }
    return mesh;
}

PolyMesh drawnMesh(const SceneObject &object) {
    PolyMesh mesh = evaluatedMesh(object);
    if (!isBent(object))
        return mesh;
    const PolyMesh still = unbentMesh(object);
    if (still.vertices.size() == mesh.vertices.size() && still.faces == mesh.faces)
        mesh.unbent = still.vertices;
    return mesh;
}

QVector<ModifierTrouble> modifierTroubles(const SceneObject &object) {
    if (object.hasMesh() && anyEnabled(object.modifiers)) {
        evaluatedMesh(object);
        return object.evaluated->troubles;
    }
    return QVector<ModifierTrouble>(object.modifiers.size(), ModifierTrouble::None);
}

QStringList edgeTroubles(const SceneObject &object) {
    QStringList list(object.modifiers.size());
    if (std::none_of(object.modifiers.cbegin(), object.modifiers.cend(),
                     [](const Modifier &m) { return m.enabled && (m.type == Modifier::Bevel || m.type == Modifier::Solidify); }))
        return list;
    const QVector<ModifierTrouble> troubles = modifierTroubles(object);
    for (qsizetype i = 0; i < list.size(); ++i) {
        const Modifier &modifier = object.modifiers[i];
        if (!modifier.enabled || (modifier.type != Modifier::Bevel && modifier.type != Modifier::Solidify))
            continue;
        const bool wall = modifier.type == Modifier::Solidify;
        if (troubles.value(i) == ModifierTrouble::Narrow)
            list[i] = QStringLiteral("there is no room for all of its %1 everywhere: at the least it is %2, not %3")
                          .arg(wall ? QStringLiteral("thickness") : QStringLiteral("width"), QString::number(object.evaluated->leasts.value(i), 'g', 3),
                               QString::number(wall ? modifier.thickness : modifier.width));
        else if (troubles.value(i) == ModifierTrouble::Blunt)
            list[i] = modifier.marks.isEmpty() ? QStringLiteral("no edge between two faces turns by more than its angle of %1 degrees").arg(modifier.angle)
                                               : QStringLiteral("its attribute \"%1\" is above 0 on no edge between two faces").arg(modifier.marks);
        else
            list[i] = troubleText(troubles.value(i), modifier.marks);
    }
    return list;
}

QStringList recipeTroubles(const SceneObject &object) {
    if (object.hasMesh() && anyEnabled(object.modifiers)) {
        evaluatedMesh(object);
        return object.evaluated->said;
    }
    return QStringList(object.modifiers.size());
}

Shading drawnShading(const SceneObject &object) {
    const Shading chosen = object.material.shading;
    if (chosen != Shading::Auto || !object.hasMesh() || !anyEnabled(object.modifiers))
        return chosen;
    evaluatedMesh(object);
    return object.evaluated && object.evaluated->subdivided ? Shading::Smooth : chosen;
}
