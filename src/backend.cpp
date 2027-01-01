#include "backend.h"
#include "varypictures.h"

#include <cmath>
#include "texcoords.h"

#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <utility>

#include "backendparts.h"
#include "curve.h"
#include "text.h"
#include "cuts.h"
#include "filepicker.h"
#include "heldimages.h"
#include "meshes.h"
#include "picking.h"
#include "sceneimage.h"
#include "shownscene.h"

using namespace backendparts;

namespace {

// In more places than this, rows come or go with the whole list told of anew.
constexpr int manyRuns = 200;

// Whether a change of these roles can change what is shown: anything but
// the selection's, the active camera's and a parent's name.
bool touchesShown(const QList<int> &roles) {
    if (roles.isEmpty())
        return true;
    for (int role : roles)
        if (role != Backend::SelectedRole && role != Backend::ActiveRole && role != Backend::ActiveCameraRole
            && role != Backend::ParentNameRole && role != Backend::VaryRole && role != Backend::PartsRole)
            return true;
    return false;
}

} // namespace

namespace backendparts {

bool sameShown(const SceneObject &a, const SceneObject &b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale && a.color == b.color
        && a.visible == b.visible && a.outlined == b.outlined && a.material.metallic == b.material.metallic
        && a.material.roughness == b.material.roughness && a.material.emission == b.material.emission
        && a.strength == b.strength && a.fieldOfView == b.fieldOfView && a.parallelHeight == b.parallelHeight && a.activeCamera == b.activeCamera
        && a.hairTime == b.hairTime;
}

bool sameMade(const SceneObject &a, const SceneObject &b) {
    return a.overRoom == b.overRoom && a.pieces == b.pieces && a.posed == b.posed && a.modifiers == b.modifiers && shapeWeights(a) == shapeWeights(b)
        && (a.scale == b.scale || std::none_of(b.modifiers.cbegin(), b.modifiers.cend(), [](const Modifier &m) { return m.enabled && m.heedsScale(); }));
}

} // namespace backendparts

namespace {

bool samePlace(const SceneObject &a, const Pose &b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
}

} // namespace

void GroundMemory::move(const QVector3D &by) {
    for (QVector<Track> *tracks : {&flat, &made})
        for (Track &track : *tracks)
            if (track.channel == Channel::Position)
                for (Key &key : track.keys)
                    key.value += by;
}

void GroundMemory::goWith(const QVector<QString> &originals, const QHash<QString, QString> &copies) {
    QVector<QString> made;
    for (const QString &key : originals)
        if (const QString copy = copies.value(key); !copy.isEmpty())
            made << copy;
    with = made;
}

namespace backendparts {

// One channel of a stored object set to a value given as shown: a key at
// the frame when the object has a track of the channel, else the rest value
// by `rest`. Whether it changed anything.
bool keyOrRest(SceneObject *object, const Keyed &channel, int frame, const QVector3D &value,
               const std::function<void()> &rest) {
    if (trackFor(object->tracks, channel))
        return setKey(&object->tracks, channel, frame, value, easeFor(object->tracks, channel, frame));
    rest();
    return true;
}

QVector3D colorValue(const QColor &color) { return {float(color.redF()), float(color.greenF()), float(color.blueF())}; }

} // namespace backendparts

namespace {

// What objects that share a mesh, or a material, have the same.
bool sameMesh(const SceneObject &a, const SceneObject &b) { return a.kind == b.kind && a.mesh == b.mesh; }

bool sameMaterial(const SceneObject &a, const SceneObject &b) { return a.color == b.color && a.material == b.material && a.parts == b.parts; }

void takeMesh(SceneObject *object, const SceneObject &from) {
    object->kind = from.kind;
    object->mesh = from.mesh;
    object->meshId = from.meshId;
    dropLostShapes(object);
}

} // namespace

namespace backendparts {

void takeMaterial(SceneObject *object, const SceneObject &from) {
    object->color = from.color;
    object->material = from.material;
    object->parts = from.parts;
    object->materialId = from.materialId;
}

// After the placed objects have been put where they go in `scene`, puts
// every descendant that isn't placed itself where its nearest placed
// ancestor's change takes it, from where it was in `from`: the scene before
// the change, or the drag's start, so a drag's previews are each worked out
// afresh and never drift. A descendant under an ancestor that didn't change
// goes back to just as it was in `from`. Hidden descendants are carried
// too, so showing one finds it with the rest.
//
// This is the stored carry, from an ancestor's rest pose to its new rest
// pose, and it moves the descendants' rest poses only. An edit that lands
// in a key leaves the ancestor's rest pose as it was, so it carries nothing
// here: the descendants follow the key when a frame is shown (see
// shownscene.h), and carrying them here as well would move them twice. A
// descendant's own keys are never touched: keys are where things are in the
// scene, so a keyed channel stays where its keys put it.
void carryDescendants(QVector<SceneObject> *scene, const QVector<SceneObject> &from, const QSet<int> &placed) {
    QHash<int, int> rowOf, startRow;
    for (int row = 0; row < scene->size(); ++row)
        rowOf.insert((*scene)[row].id, row);
    for (int row = 0; row < from.size(); ++row)
        startRow.insert(from[row].id, row);
    auto parentOf = [&](int id) {
        const int row = rowOf.value(id, -1);
        return row >= 0 && rowOf.contains((*scene)[row].parent) ? (*scene)[row].parent : 0;
    };
    for (int row = 0; row < scene->size(); ++row) {
        const int id = (*scene)[row].id;
        if (placed.contains(id) || !startRow.contains(id))
            continue;
        int ancestor = parentOf(id);
        for (int steps = 0; ancestor > 0 && !placed.contains(ancestor) && steps <= scene->size(); ++steps)
            ancestor = parentOf(ancestor);
        if (ancestor <= 0 || !placed.contains(ancestor) || !startRow.contains(ancestor))
            continue;
        const SceneObject moved =
            carried(from[startRow.value(id)], from[startRow.value(ancestor)], (*scene)[rowOf.value(ancestor)]);
        SceneObject &object = (*scene)[row];
        object.position = moved.position;
        object.rotation = moved.rotation;
        object.scale = moved.scale;
    }
}

void forgetGround(SceneObject *object) {
    if (object->ground.isSet() && !trackFor(object->tracks, Channel::Position))
        object->ground = {};
}

} // namespace backendparts

namespace {

// Whether a value that came back through a parent's carry is the one the
// object had, give or take what the matrices add; a turn counts whole turns
// as nothing.
bool nearly(const QVector3D &value, const QVector3D &was, bool angles) {
    const QVector3D v = angles ? nearestTurn(value, was) : value;
    for (int i = 0; i < 3; ++i)
        if (std::abs(double(v[i]) - was[i]) > 1e-4 * std::max(1.0, std::abs(double(was[i]))))
            return false;
    return true;
}

} // namespace

namespace backendparts {

// The stored scene with objects put where placements say they are shown at
// the frame, worked out from `start`, and their descendants carried.
//
// With nothing animated this is the scene as it always was: each placed
// object at its placement (a light or a camera keeping its scale) and its
// descendants carried. Otherwise, parents first, each channel the placement
// changes from what the object showed is taken back through the parent's
// carry, D⁻¹ = M(parent rest) · M(parent shown)⁻¹, worked out with the
// parent as it is now placed; with no carry (the usual case) the value is
// stored bit for bit as given. It then goes in a key at the frame or in the
// rest pose (see Backend::setTransform()), and only rest moves carry
// descendants (see carryDescendants()).
QVector<SceneObject> placeObjects(const QVector<SceneObject> &start, const QVector<ObjectPlacement> &placements,
                                  int frame, Turns turns, const QSet<int> &posed) {
    QVector<SceneObject> scene = start;
    QHash<int, int> rows;
    for (int row = 0; row < start.size(); ++row)
        rows.insert(start[row].id, row);
    QSet<int> placed;
    for (const ObjectPlacement &placement : placements)
        if (rows.contains(placement.id))
            placed.insert(placement.id);
    if (!isAnimated(start) && !posed.intersects(placed)) {
        for (const ObjectPlacement &placement : placements) {
            if (!rows.contains(placement.id))
                continue;
            SceneObject &object = scene[rows.value(placement.id)];
            // Scale means nothing to a light or a camera, which keeps its own.
            const QVector3D scale = object.hasScale() ? placement.scale : object.scale;
            object.position = placement.position;
            object.rotation = placement.rotation;
            object.scale = scale;
        }
        carryDescendants(&scene, start, placed);
        return scene;
    }

    const QVector<int> parents = parentRows(start);
    const QVector<SceneObject> shownStart = shownScene(start, frame);
    auto depth = [&](int row) {
        int levels = 0;
        for (int at = parents[row]; at >= 0 && levels <= start.size(); at = parents[at])
            ++levels;
        return levels;
    };
    QMap<int, QVector<ObjectPlacement>> levels;
    for (const ObjectPlacement &placement : placements)
        if (rows.contains(placement.id))
            levels[depth(rows.value(placement.id))] << placement;

    const Channel channels[3] = {Channel::Position, Channel::Rotation, Channel::Scale};
    for (auto level = levels.cbegin(); level != levels.cend(); ++level) {
        // The parents as they are now, their own edits and carries made.
        const QVector<Pose> poses = shownPoses(scene, frame);
        for (const ObjectPlacement &placement : level.value()) {
            const int row = rows.value(placement.id);
            SceneObject &object = scene[row];
            const SceneObject &was = shownStart[row];
            const QVector3D target[3] = {placement.position, placement.rotation,
                                         object.hasScale() ? placement.scale : was.scale};
            const QVector3D shown[3] = {was.position, was.rotation, was.scale};
            bool changed[3], any = false;
            // One aimed again at the same thing may still have been keyed the
            // long way round before.
            const bool aimed = turns == Turns::Aimed && trackFor(object.tracks, Channel::Rotation);
            for (int c = 0; c < 3; ++c)
                any |= (changed[c] = target[c] != shown[c] || (aimed && channels[c] == Channel::Rotation));
            if (!any)
                continue;
            SceneObject goal = object;
            goal.position = target[0];
            goal.rotation = target[1];
            goal.scale = target[2];
            bool identity = true;
            if (const int parent = parents[row]; parent >= 0 && !samePlace(scene[parent], poses[parent])) {
                identity = false;
                SceneObject parentShown = scene[parent];
                parentShown.position = poses[parent].position;
                parentShown.rotation = poses[parent].rotation;
                parentShown.scale = poses[parent].scale;
                goal = carried(goal, parentShown, scene[parent]);
            }
            const QVector3D back[3] = {goal.position, goal.rotation, goal.scale};
            const Pose own = ownPose(object, frame);
            for (int c = 0; c < 3; ++c) {
                if (!changed[c])
                    continue;
                const Channel channel = channels[c];
                const QVector3D current = channelValue(own, channel);
                QVector3D value = back[c];
                const Track *track = trackFor(object.tracks, channel);
                // The turns someone typed are kept, though the way back
                // through a parent loses them.
                if (track && channel == Channel::Rotation) {
                    if (turns == Turns::Aimed)
                        value = turnAmongKeys(*track, frame, value);
                    else if (turns == Turns::Dragged)
                        value = nearestSameTurn(value, current);
                    else if (!identity)
                        value = nearestSameTurn(value, target[c]);
                }
                if (!identity && nearly(value, current, channel == Channel::Rotation && !track))
                    continue;
                if (track || posed.contains(placement.id)) {
                    setKey(&object.tracks, channel, frame, value, easeFor(object.tracks, channel, frame));
                } else if (channel == Channel::Position) {
                    object.position = value;
                } else if (channel == Channel::Rotation) {
                    object.rotation = value;
                } else {
                    object.scale = value;
                }
            }
        }
        carryDescendants(&scene, start, placed);
    }
    return scene;
}

QSet<int> posedObjects(const QVector<SceneObject> &objects) {
    QSet<QString> keys;
    for (const SceneObject &object : objects) {
        for (const Modifier &modifier : object.modifiers)
            if (modifier.type == Modifier::Skin && modifier.enabled)
                for (const SkinBone &bone : modifier.bones)
                    keys << bone.bone;
        if (object.rig.reach.isSet())
            keys << object.rig.reach.target << object.rig.reach.pole;
    }
    QSet<int> ids;
    // Most scenes have neither, and this is asked at every step of a drag.
    if (keys.isEmpty())
        return ids;
    for (const SceneObject &object : objects)
        if (keys.contains(object.key))
            ids << object.id;
    return ids;
}

QVector<ObjectPlacement> reachingPlacements(const QVector<SceneObject> &stored, const QVector<SceneObject> &shown,
                                            const QVector<ObjectPlacement> &placements) {
    QVector<ObjectPlacement> all = placements;
    if (std::none_of(stored.cbegin(), stored.cend(), [](const SceneObject &one) { return one.rig.reach.isSet(); }))
        return all;
    const QVector<RigNode> nodes = rigNodes(stored, false);
    for (const ObjectPlacement &placement : placements) {
        const auto found = std::find_if(shown.cbegin(), shown.cend(), [&](const SceneObject &one) { return one.id == placement.id; });
        const int row = int(found - shown.cbegin());
        if (found == shown.cend() || nodes[row].target < 0 || nodes[row].limb.isEmpty())
            continue;
        const SceneObject &target = shown[nodes[row].target];
        // Taken along already, it is where it is put.
        if (std::any_of(placements.cbegin(), placements.cend(), [&](const ObjectPlacement &one) { return one.id == target.id; }))
            continue;
        SceneObject to = *found;
        to.position = placement.position;
        // Its own turn is its own where it goes about with its limb.
        const bool turns = stored[row].rig.reach.turn;
        if (turns)
            to.rotation = placement.rotation;
        if (to.position == found->position && to.rotation == found->rotation)
            continue;
        const SceneObject moved = carried(target, *found, to);
        all << ObjectPlacement{target.id, moved.position, moved.rotation, target.scale};
        for (ObjectPlacement &one : all)
            if (one.id == placement.id) {
                one.position = found->position;
                if (turns)
                    one.rotation = found->rotation;
            }
    }
    return all;
}

} // namespace backendparts

Backend::Backend(QObject *parent) : Backend(nullptr, parent) {}

Backend::Backend(FilePicker *picker, QObject *parent)
    : QAbstractListModel(parent), m_picker(picker), m_varyPictures(new VaryPictureStore(this)), m_varyView(std::make_shared<VaryView>()), m_held(std::make_shared<HeldImages>()) {
    // The shown objects are made again after any change to the list, from
    // whichever path it came. Connected first, so whatever else hears of a
    // change reads the scene as it now is.
    connect(this, &QAbstractItemModel::rowsInserted, this, [this] { m_shownValid = false; });
    connect(this, &QAbstractItemModel::rowsRemoved, this, [this] { m_shownValid = false; });
    connect(this, &QAbstractItemModel::modelReset, this, [this] { m_shownValid = false; });
    connect(this, &QAbstractItemModel::dataChanged, this,
            [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                if (!m_announcing && touchesShown(roles))
                    m_shownValid = false;
            });
    // Checked once the scene has been at rest for a moment, not at every
    // step of a drag. A program with no event loop checks them itself.
    m_cutPool.setMaxThreadCount(1);
    m_ruleTimer.setSingleShot(true);
    m_ruleTimer.setInterval(150);
    connect(&m_ruleTimer, &QTimer::timeout, this, &Backend::checkRulesNow);
    const auto checkSoon = [this] {
        if (!m_rules.isEmpty() || !m_ruleList.isEmpty())
            m_ruleTimer.start();
    };
    connect(this, &Backend::sceneTouched, this, checkSoon);
    connect(this, &Backend::sceneTouched, this, [this] {
        // Only the window shows them as things change. A command that opens a scene to
        // read or edit it draws nothing, and a render asks for its own.
        if (m_varyView->known)
            m_varyPictures->request(objects(), *m_varyView);
    });
    connect(m_varyPictures, &VaryPictureStore::revisionChanged, this, [this] {
        if (m_objects.isEmpty())
            return;
        const QList<int> roles{VaryRole, PartsRole};
        emit dataChanged(index(0), index(count() - 1), roles);
    });
    connect(this, &Backend::rulesChanged, this, checkSoon);
    m_wallClock.start();
    m_playTimer.setInterval(16);
    m_playTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_playTimer, &QTimer::timeout, this, &Backend::tick);
    if (m_picker) {
        connect(m_picker, &FilePicker::chosen, this, &Backend::chosen);
        connect(m_picker, &FilePicker::canceled, this, &Backend::canceled);
        connect(m_picker, &FilePicker::failed, this, &Backend::dialogFailed);
    }
    // The lights and cameras are counted again after any change to one, from
    // whichever path it came. Not for a mesh: thousands of them change one at
    // a time, and to count for each would take as long as their number
    // squared. When rows come or go it waits for settleStage().
    const auto staged = [this](int first, int last) {
        for (int row = first; row <= last && row < count(); ++row)
            if (!m_objects[row].hasMesh())
                return true;
        return false;
    };
    const auto note = [this, staged](const QModelIndex &, int first, int last) { m_restage |= staged(first, last); };
    connect(this, &QAbstractItemModel::rowsInserted, this, note);
    connect(this, &QAbstractItemModel::rowsAboutToBeRemoved, this, note);
    connect(this, &QAbstractItemModel::modelReset, this, [this] { m_restage = true; });
    connect(this, &QAbstractItemModel::dataChanged, this, [this, staged](const QModelIndex &top, const QModelIndex &bottom) {
        if (staged(top.row(), bottom.row()))
            updateStage();
    });
    // So are the shadows' lengths, after whatever changes a shape or a place.
    // They depend on every object, and a drag of many changes them one by one,
    // so it is said once, when all of them have.
    const auto refit = [this] {
        // Those of the frame serve for its moments, or the shadows of what
        // stands still would stir.
        if (m_inMoment)
            return;
        m_shadowFitValid = false;
        if (std::exchange(m_shadowFitTold, false))
            QMetaObject::invokeMethod(this, [this] {
                m_shadowFitTold = true;
                emit shadowFitChanged();
            }, Qt::QueuedConnection);
    };
    connect(this, &QAbstractItemModel::rowsInserted, this, refit);
    connect(this, &QAbstractItemModel::rowsRemoved, this, refit);
    connect(this, &QAbstractItemModel::modelReset, this, refit);
    connect(this, &QAbstractItemModel::dataChanged, this,
            [refit](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                if (touchesShown(roles))
                    refit();
            });
    // The material the panel shows follows the selection, and any change to
    // a selected object, whichever path it came from.
    connect(this, &Backend::selectionChanged, this, &Backend::selectedMaterialChanged);
    for (auto signal : {&Backend::selectionChanged, &Backend::selectedChanged, &Backend::elementsChanged})
        connect(this, signal, this, &Backend::curveChanged);
    connect(this, &QAbstractItemModel::modelReset, this, &Backend::selectedMaterialChanged);
    connect(this, &QAbstractItemModel::dataChanged, this, [this](const QModelIndex &top, const QModelIndex &bottom) {
        if (m_many && m_materialStale)
            return;
        for (int row = top.row(); row <= bottom.row() && row < count(); ++row)
            if (m_selected.contains(m_objects[row].id)) {
                // Said once for many, by tellMany().
                if (m_many)
                    m_materialStale = true;
                else
                    emit selectedMaterialChanged();
                return;
            }
    });
}

const SceneObject &Backend::madeAt(int row) const {
    const SceneObject &shown = objects()[row], &stored = m_objects[row];
    return known().cuts() || shown.hasShapes() || !sameMade(stored, shown) ? shown : stored;
}

QObject *Backend::varyPictures() const { return m_varyPictures; }

namespace {
VaryView viewFrom(const QSize &picture, const QVector3D &eye, const QQuaternion &rotation, float fov, float parallel) {
    VaryView view;
    view.picture = picture;
    view.eye = eye;
    view.ahead = rotation.rotatedVector({0, 0, -1});
    view.right = rotation.rotatedVector({1, 0, 0});
    view.up = rotation.rotatedVector({0, 1, 0});
    view.tanHalf = std::tan(fov * 0.5f * 3.14159265f / 180);
    view.parallel = parallel;
    view.known = true;
    return view;
}
} // namespace

void Backend::noteVaryView(int width, int height, QVector3D eye, QQuaternion rotation, float fov, float parallel) {
    *m_varyView = viewFrom(QSize(std::max(1, width), std::max(1, height)), eye, rotation, fov, parallel);
    m_varyPictures->request(objects(), *m_varyView);
}

void Backend::prepareVaryPictures(const QSize &picture, const QVariantMap &look) {
    const QString how = look.value("view").toString();
    if (how == "perspective" || how == "orthographic") {
        const float perUnit = how == "orthographic" ? look.value("pixelsPerUnit").toFloat() : 0;
        m_varyPictures->prepare(objects(), viewFrom(picture, look.value("eyePosition").value<QVector3D>(), look.value("eyeRotation").value<QQuaternion>(),
                                                    look.value("fieldOfView").toFloat(), perUnit > 0 ? float(picture.height()) / perUnit : 0));
        return;
    }
    QSize full = picture;
    // A part of the camera's view fills the picture, so all of it would be larger.
    if (const QRectF part = look.value("region").toRectF(); how == "camera" && part.height() > 0)
        full = QSize(int(std::lround(picture.width() / part.width())), int(std::lround(picture.height() / part.height())));
    else if (renderWidth() > 0 && renderHeight() > 0)
        full = QSize(renderWidth(), renderHeight());
    VaryView view;
    view.picture = full;
    if (const int row = rowOf(activeCameraId()); row >= 0)
        view = varyView(objects().at(row), full);
    m_varyPictures->prepare(objects(), view);
}

int Backend::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : count(); }

QVariant Backend::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= count())
        return {};
    // As shown at the current frame; the mesh is the stored object's unless the
    // frame changes it, so no other is made again (see shownscene.h).
    const SceneObject &object = objects()[index.row()];
    switch (role) {
    case IdRole: return object.id;
    case NameRole: return object.name;
    case KindRole: return object.kind;
    case PositionRole: return object.position;
    case RotationRole: return object.rotation;
    case ScaleRole: return object.scale;
    case ColorRole: return object.color;
    case SelectedRole: return m_selected.contains(object.id);
    // One that is cut is so by what is where the frame has it, one with
    // shapes shows as much of each as the frame says, and what a recipe makes
    // of a number goes by the number at the frame. Under the brushes it is
    // the shape they work on, with nothing made of it.
    case MeshRole:
        if (object.id == sculptId())
            return QVariant::fromValue(sculptMesh());
        return QVariant::fromValue(drawnMesh(madeAt(index.row())));
    case ActiveRole: return object.id == m_selectedId;
    case VisibleRole: return object.visible;
    case OutlinedRole: return object.outlined;
    case MetallicRole: return object.material.metallic;
    case RoughnessRole: return object.material.roughness;
    case EmissionRole: return object.material.emission;
    case TransmissionRole: return object.material.transmission;
    case IorRole: return object.material.ior;
    case ClearcoatRole: return object.material.layers.clearcoat;
    case ClearcoatRoughnessRole: return object.material.layers.clearcoatRoughness;
    case ShadingRole: return shadingName(drawnShading(madeAt(index.row())));
    case StrengthRole: return object.strength;
    case SpotAngleRole: return object.spotAngle;
    case PanelWidthRole: return object.panel.width;
    case PanelHeightRole: return object.panel.tall();
    case PanelDiscRole: return object.panel.disc;
    case CastsShadowRole: return object.castsShadow;
    case FieldOfViewRole: return object.fieldOfView;
    case ParallelHeightRole: return object.parallelHeight;
    case BoneLengthRole: return object.length;
    case ActiveCameraRole: return object.id == m_stage.activeCamera;
    case ParentRole: return parentOf(object.id);
    // One that is laid by the shape would slide about under the brush.
    case TextureRole:
        if (object.id == sculptId() && !laidByItsOwn(m_objects[index.row()].mesh, object.material.texture.fit))
            return QVariantMap();
        return textureMap(object.material.texture);
    case VaryRole:
        // Pictures, or numbers, and never the formulas: the card only looks up.
        if (!object.material.vary.isSet())
            return QVariantMap();
        return m_varyPictures->drawMap(object.id, 0);
    case PartsRole: {
        if (object.id == sculptId())
            return QVariantList();
        QVariantList parts = wornMap(object);
        for (QVariant &one : parts) {
            QVariantMap map = one.toMap();
            const int part = map.value("part").toInt();
            const QVariantMap draw = m_varyPictures->drawMap(object.id, part);
            if (draw.value("constant").toBool()) {
                if (draw.value("setColor").toBool())
                    map.insert("color", draw.value("color"));
                if (draw.value("setRough").toBool())
                    map.insert("roughness", draw.value("roughness"));
                if (draw.value("setMetal").toBool())
                    map.insert("metallic", draw.value("metallic"));
                if (draw.value("setGlow").toBool())
                    map.insert("emission", draw.value("emission"));
                map.insert("vary", QVariantMap());
            } else if (draw.value("pictures").toBool()) {
                map.insert("vary", draw);
            } else {
                // Not ready, or it changes nothing: the plain material, and no
                // formula for a shader to be given.
                map.insert("vary", QVariantMap());
            }
            one = map;
        }
        return parts;
    }
    case ParentNameRole: {
        const int row = rowOf(object.parent);
        return row < 0 ? QString() : m_objects[row].name;
    }
    }
    return {};
}

QHash<int, QByteArray> Backend::roleNames() const {
    return {{IdRole, "itemId"},       {NameRole, "itemName"},         {KindRole, "itemKind"},
            {PositionRole, "itemPosition"}, {RotationRole, "itemRotation"}, {ScaleRole, "itemScale"},
            {ColorRole, "itemColor"}, {SelectedRole, "itemSelected"}, {MeshRole, "itemMesh"},
            {ActiveRole, "itemActive"}, {VisibleRole, "itemVisible"},
            {MetallicRole, "itemMetallic"}, {RoughnessRole, "itemRoughness"}, {EmissionRole, "itemEmission"},
            {TransmissionRole, "itemTransmission"}, {IorRole, "itemIor"},
            {ClearcoatRole, "itemClearcoat"}, {ClearcoatRoughnessRole, "itemClearcoatRoughness"},
            {ShadingRole, "itemShading"},
            {PanelWidthRole, "itemPanelWidth"}, {PanelHeightRole, "itemPanelHeight"}, {PanelDiscRole, "itemPanelDisc"},
            {StrengthRole, "itemStrength"}, {SpotAngleRole, "itemSpotAngle"}, {CastsShadowRole, "itemCastsShadow"},
            {FieldOfViewRole, "itemFieldOfView"}, {ParallelHeightRole, "itemParallelHeight"}, {BoneLengthRole, "itemLength"}, {ActiveCameraRole, "itemActiveCamera"},
            {ParentRole, "itemParent"}, {ParentNameRole, "itemParentName"}, {TextureRole, "itemTexture"}, {VaryRole, "itemVary"}, {PartsRole, "itemParts"},
            {OutlinedRole, "itemOutlined"}};
}

QStringList Backend::kinds() const { return meshKinds(); }

QString Backend::fileName() const { return QFileInfo(m_filePath).fileName(); }

QString Backend::error() const {
    const QStringList &a = m_error.args;
    auto arg = [&](int i) { return a.value(i); };
    switch (m_error.kind) {
    case SceneError::None: return {};
    case SceneError::NoFile: return tr("Choose where to save the scene first.");
    case SceneError::ReadFailed: return tr("Could not open %1: %2").arg(arg(0), arg(1));
    case SceneError::NotJson: return tr("%1 is not a scene file: %2").arg(arg(0), arg(1));
    case SceneError::NotAScene: return tr("%1 is not an Omablend scene.").arg(arg(0));
    case SceneError::NewerVersion: return tr("%1 was saved by a newer version of Omablend.").arg(arg(0));
    case SceneError::UnknownKind: return tr("%1: object %2 is a %3, which Omablend doesn't know.").arg(arg(0), arg(1), arg(2));
    case SceneError::BadMesh: return tr("%1: object %2 has no valid mesh: %3.").arg(arg(0), arg(1), arg(2));
    case SceneError::BadField: return tr("%1: object %2 has no valid %3.").arg(arg(0), arg(1), arg(2));
    case SceneError::SaveFailed: return tr("Could not save %1: %2").arg(arg(0), arg(1));
    case SceneError::ChangedOnDisk: return tr("%1 was changed by another program since it was opened. Nothing was saved.").arg(arg(0));
    case SceneError::SceneBusy: return tr("Another program is still changing %1. Try again.").arg(arg(0));
    case SceneError::NotSolid: return tr("%1 isn't solid: its surface has an open edge, so it has no inside to cut or join.").arg(arg(0));
    case SceneError::NothingLeft: return tr("Nothing would be left of %1.").arg(arg(0));
    case SceneError::ModifiersStay: return tr("%1's modifiers can't be applied, which it needs first: %2").arg(arg(0), arg(1));
    case SceneError::CutLoop: return tr("%1 is itself shaped by %2, so it can't shape it in turn.").arg(arg(0), arg(1));
    case SceneError::ManyCuts: return tr("%1 can have %2 modifiers at most.").arg(arg(0), arg(1));
    case SceneError::ManyMaterials: return tr("Together they have more than %2 materials, the most %1 can have.").arg(arg(0), arg(1));
    case SceneError::CutMissed: return tr("%1 doesn't reach into %2, so there is nothing to cut out.").arg(arg(0), arg(1));
    case SceneError::ImportFormat: return tr("%1 isn't a file Omablend can import: it reads glTF (.glb and .gltf), FBX, USD and OBJ.").arg(arg(0));
    case SceneError::NoAgent: return tr("Omarchy's agent launcher, omarchy-agent-prompt, didn't start.");
    case SceneError::ExportFailed: return tr("Could not export %1: %2").arg(arg(0), arg(1));
    case SceneError::ExportOverScene: return tr("Export to a file other than the scene %1.").arg(arg(0));
    case SceneError::RenderOverScene: return tr("Save the render to a file other than the scene %1.").arg(arg(0));
    case SceneError::NoDialog: return tr("The desktop's file dialog is not available.");
    case SceneError::DialogFailed: return tr("The desktop's file dialog failed: %1").arg(arg(0));
    case SceneError::ImportTooLarge: return tr("%1 is larger than %2 MB, more than Omablend imports.").arg(arg(0), arg(1));
    case SceneError::ImportNoFaces: return tr("%1 has no faces to import.").arg(arg(0));
    case SceneError::ImportBadIndex: return tr("%1: line %2 names a vertex the file doesn't have.").arg(arg(0), arg(1));
    case SceneError::ImportBadVertex: return tr("%1: line %2 is not a vertex Omablend can read.").arg(arg(0), arg(1));
    case SceneError::ImportBusy: return tr("An import is still under way.");
    case SceneError::NoCamera: return tr("No camera: Ctrl+Alt+0 adds one at this view.");
    case SceneError::RenderNeedsGpu: return tr("Rendering needs a GPU renderer, and this display draws with Qt's software one.");
    case SceneError::RenderFailed: return tr("The render came back empty.");
    case SceneError::RenderSaveFailed: return tr("Could not save the render to %1: %2").arg(arg(0), arg(1));
    case SceneError::RenderBusy: return tr("The last render is still being saved.");
    case SceneError::BadRule: return tr("%1: rule %2 has no valid %3.").arg(arg(0), arg(1), arg(2));
    case SceneError::BadCollection: return tr("%1: collection %2 has no valid %3.").arg(arg(0), arg(1), arg(2));
    case SceneError::BadRenderSetting: return tr("%1: the render settings have no valid %2.").arg(arg(0), arg(1));
    case SceneError::ParentLoop: return tr("%1: object %2 is its own parent, or its parents lead back to it.").arg(arg(0), arg(1));
    case SceneError::UnknownModifier:
        return tr("%1: object %2's modifier %3 is a %4, which Omablend doesn't know.").arg(arg(0), arg(1), arg(2), arg(3));
    case SceneError::BadRecipe: return tr("%1: a recipe can't be read. %2").arg(arg(0), arg(1));
    case SceneError::BadModifier: return tr("%1: object %2's modifier %3 has no valid %4.").arg(arg(0), arg(1), arg(2), arg(3));
    case SceneError::TooManyModifiers: return tr("%1: object %2 has more than %3 modifiers.").arg(arg(0), arg(1), arg(2));
    case SceneError::StagedModifiers: return tr("%1: object %2 is a light or a camera, which can't have modifiers.").arg(arg(0), arg(1));
    case SceneError::BadAnimation: return tr("%1: the animation settings have no valid %2.").arg(arg(0), arg(1));
    case SceneError::UnknownChannel:
        return tr("%1: object %2's track %3 animates %4, which Omablend doesn't know.").arg(arg(0), arg(1), arg(2), arg(3));
    case SceneError::UnfitChannel: return tr("%1: object %2 is a %3, which can't have a %4 track.").arg(arg(0), arg(1), arg(2), arg(3));
    case SceneError::DuplicateChannel: return tr("%1: object %2 has more than one %3 track.").arg(arg(0), arg(1), arg(2));
    case SceneError::BadTrack: return tr("%1: object %2's track %3 has no valid %4.").arg(arg(0), arg(1), arg(2), arg(3));
    case SceneError::BadKey:
        return tr("%1: key %4 of object %2's track %3 has no valid %5.").arg(arg(0), arg(1), arg(2), arg(3), arg(4));
    case SceneError::UnknownEase:
        return tr("%1: key %4 of object %2's track %3 eases %5, which Omablend doesn't know.")
            .arg(arg(0), arg(1), arg(2), arg(3), arg(4));
    case SceneError::BadCurve:
        return tr("%1: key %4 of object %2's track %3 has an ease that is no curve: that is four numbers, [x1, y1, x2, y2], with x1 and x2 from 0 to 1.")
            .arg(arg(0), arg(1), arg(2), arg(3));
    case SceneError::UnsortedKeys:
        return tr("%1: key %4 of object %2's track %3 is not after the key before it; keys go one per frame, in order.")
            .arg(arg(0), arg(1), arg(2), arg(3));
    case SceneError::TooManyKeys: return tr("%1: object %2's track %3 has more than %4 keys.").arg(arg(0), arg(1), arg(2), arg(3));
    }
    return {};
}

QString Backend::notice() const {
    if (m_droppedFaces > 0)
        return tr("%n faces of %1 fold back on themselves and were left out.", "", m_droppedFaces).arg(m_noticeFile);
    switch (m_fileNotice) {
    case FileNotice::None: break;
    case FileNotice::Reloaded: return tr("The file changed and was loaded again. Ctrl+Z goes back.");
    case FileNotice::KeptOld: return tr("Saved in the new format. The scene as it was is kept as %1.").arg(m_noticeFile);
    case FileNotice::LeftOut: return tr("%1 has things Omablend doesn't hold, which were left out.").arg(m_noticeFile);
    case FileNotice::NotCarried:
        return tr("%1 doesn't hold all that is in the scene. omablend export says what it lacks.").arg(m_noticeFile);
    case FileNotice::EditedLive:
        return tr("%n changes made from the command line. Ctrl+Z takes them back.", "", m_fileNoticeCount);
    }
    switch (m_parentNotice) {
    case ParentNotice::None:
        if (m_roomless.isEmpty())
            return {};
        return m_roomless.size() == 1 ? tr("%1 isn't shown as it should be: the whole scene is too much to work out.").arg(m_roomless.first())
                                      : tr("%1 and %n more aren't shown as they should be: the whole scene is too much to work out.", "", int(m_roomless.size()) - 1)
                                            .arg(m_roomless.first());
    case ParentNotice::Parented: return tr("Parented %n objects to %1.", "", m_parentNoticeCount).arg(m_parentNoticeName);
    case ParentNotice::Cleared: return tr("Cleared the parent of %n objects.", "", m_parentNoticeCount);
    case ParentNotice::NeedsTwo: return tr("Select the children, then the parent last, and press Ctrl+P.");
    case ParentNotice::Loop: return tr("%1 is below one of them already: parenting would make a loop.").arg(m_parentNoticeName);
    }
    return {};
}

void Backend::setParentNotice(ParentNotice kind, int count, const QString &name) {
    // A parenting notice replaces an import's: it is about what was just done.
    m_droppedFaces = 0;
    m_noticeFile.clear();
    m_fileNotice = FileNotice::None;
    m_parentNotice = kind;
    m_parentNoticeCount = count;
    m_parentNoticeName = name;
    emit noticeChanged();
}

void Backend::setNotice(int droppedFaces, const QString &file) {
    if (droppedFaces == m_droppedFaces && file == m_noticeFile && m_parentNotice == ParentNotice::None
        && m_fileNotice == FileNotice::None)
        return;
    m_fileNotice = FileNotice::None;
    m_droppedFaces = droppedFaces;
    m_noticeFile = file;
    m_parentNotice = ParentNotice::None;
    emit noticeChanged();
}

const SceneIndex &Backend::known() const {
    if (!m_index.made())
        m_index.make(m_objects);
    return m_index;
}

int Backend::meshUsers(int id) const {
    const int row = rowOf(id);
    return row < 0 ? 0 : int(known().usersOfMesh(m_objects[row].meshId).size());
}

int Backend::materialUsers(int id) const {
    const int row = rowOf(id);
    return row < 0 ? 0 : int(known().usersOfMaterial(m_objects[row].materialId).size());
}

// The object as shown at the current frame; its evaluated counts are the
// stored object's, as the mesh role's are.
QVariantMap Backend::toMap(int row) const {
    const SceneObject &object = objects()[row];
    QVariantMap map{{"id", object.id},
                    {"name", object.name},
                    {"kind", object.kind},
                    {"position", object.position},
                    {"rotation", object.rotation},
                    {"scale", object.scale},
                    {"color", object.color},
                    {"visible", object.inWindow()},
                    {"strength", object.strength},
                    {"spotAngle", object.spotAngle},
                    {"panelWidth", object.panel.width},
                    {"panelHeight", object.panel.height},
                    {"panelDisc", object.panel.disc},
                    {"castsShadow", object.castsShadow},
                    {"fieldOfView", object.fieldOfView},
                    {"parallelHeight", object.parallelHeight},
                    {"focus", object.focus},
                    {"blur", object.blur},
                    {"length", object.length},
                    {"activeCamera", object.id == m_stage.activeCamera},
                    {"parentId", parentOf(object.id)},
                    {"parentName", rowOf(object.parent) >= 0 ? m_objects[rowOf(object.parent)].name : QString()}};
    addRigTo(&map, row);
    // A light or a camera has no surface, so no material to show.
    if (object.hasMesh()) {
        map.insert("meshUsers", meshUsers(object.id));
        map.insert("materialUsers", materialUsers(object.id));
        addMaterialTo(&map, object.material);
        map.insert("shading", shadingName(object.material.shading));
        QVariantList modifiers;
        for (const Modifier &modifier : object.modifiers)
            modifiers << QVariantMap{{"type", modifierTypeName(modifier.type)},
                                     {"enabled", modifier.enabled},
                                     {"axes", QVariantList{modifier.axes[0], modifier.axes[1], modifier.axes[2]}},
                                     {"count", modifier.count},
                                     {"offset", modifier.offset},
                                     {"levels", modifier.levels},
                                     {"how", booleanName(modifier.how)},
                                     {"withId", modifier.with.isEmpty() ? -1 : withKey(modifier.with)},
                                     {"withName", rowOf(withKey(modifier.with)) < 0 ? QString() : m_objects[rowOf(withKey(modifier.with))].name},
                                     {"keep", modifier.keep},
                                     {"brings", modifier.bringsLooks()},
                                     {"bones", int(modifier.bones.size())},
                                     {"method", skinMethodName(modifier.method)},
                                     {"width", modifier.width},
                                     {"segments", modifier.segments},
                                     {"angle", modifier.angle},
                                     {"marks", modifier.marks},
                                     {"thickness", modifier.thickness},
                                     {"side", modifier.side},
                                     {"rims", modifier.rims},
                                     {"even", modifier.even}};
        const SceneObject &made = known().cuts() || object.hasShapes() ? object : m_objects[row];
        const QVector<ModifierTrouble> troubles = modifierTroubles(made);
        const QStringList said = recipeTroubles(made);
        for (qsizetype i = 0; i < modifiers.size(); ++i) {
            QVariantMap modifier = modifiers[i].toMap();
            modifier.insert("trouble", troubleOf(troubles.value(i), modifier.value(object.modifiers[i].marks.isEmpty() ? "withName" : "marks").toString()));
            // One that did some of it can still be applied.
            modifier.insert("narrow", troubles.value(i) == ModifierTrouble::Narrow);
            if (object.modifiers[i].recipe)
                addRecipeTo(&modifier, object.modifiers[i], said.value(i));
            modifiers[i] = modifier;
        }
        map.insert("modifiers", modifiers);
        map.insert("hairs", hairsOf(made));
        map.insert("particles", particlesOf(object));
        map.insert("shapesOnly", object.tool);
        bool cut = false;
        const PolyMesh evaluated = evaluatedMesh(made, &cut);
        map.insert("evaluatedVertices", int(evaluated.vertices.size()));
        map.insert("evaluatedFaces", int(evaluated.faces.size()));
        map.insert("modifiersCut", cut);
        map.insert("overRoom", made.overRoom);
        map.insert("evaluatedFaceLimit", maxEvaluatedFaces);
    }
    return map;
}

// What the panel shows of a recipe: its name, its inputs with what each is
// given, and what is wrong with it, which is said in English as it names the
// recipe's own nodes and fields.
void Backend::addRecipeTo(QVariantMap *map, const Modifier &modifier, const QString &said) const {
    const Recipe &recipe = *modifier.recipe;
    QVariantList inputs;
    for (const RecipeInput &input : recipe.inputs) {
        const int with = input.kind == RecipeInput::Object ? withKey(modifier.objects.value(input.name)) : -1;
        inputs << QVariantMap{{"name", input.name},
                              {"object", input.kind == RecipeInput::Object},
                              {"value", input.fitted(modifier.numbers.value(input.name, input.value))},
                              {"formula", modifier.formulas.value(input.name).text},
                              {"least", input.least},
                              {"most", input.most},
                              {"whole", input.whole},
                              {"about", input.about},
                              {"withId", with},
                              {"withName", rowOf(with) < 0 ? QString() : m_objects[rowOf(with)].name}};
    }
    map->insert("recipe", recipe.name);
    map->insert("about", recipe.about);
    map->insert("inputs", inputs);
    map->insert("shapes", recipe.shapes());
    map->insert("shows", modifier.shows.isEmpty() ? recipe.result : modifier.shows);
    if (!said.isEmpty())
        map->insert("trouble", QString(map->value("trouble").toString() + ' ' + said));
}

QVariantMap Backend::selected() const { return get(m_selectedId); }

// The active object when it has a mesh, else the first selected object in
// list order that has one.
int Backend::materialSourceId() const {
    if (const int row = rowOf(m_selectedId); row >= 0 && m_objects[row].hasMesh())
        return m_selectedId;
    for (const SceneObject &object : m_objects)
        if (m_selected.contains(object.id) && object.hasMesh())
            return object.id;
    return -1;
}

QVariantMap Backend::selectedMaterial() const {
    const int id = materialSourceId();
    QVariantMap map = id < 0 ? QVariantMap() : get(id);
    if (id >= 0)
        addPartsTo(&map, objects()[rowOf(id)]);
    return map;
}

void Backend::addMaterialTo(QVariantMap *map, const SurfaceMaterial &material) const {
    map->insert("metallic", material.metallic);
    map->insert("roughness", material.roughness);
    map->insert("emission", material.emission);
    map->insert("transmission", material.transmission);
    map->insert("ior", material.ior);
    for (const LayerNumber &number : layerNumbers())
        map->insert(number.name, material.layers.*number.value);
    for (const LayerColor &color : layerColors())
        map->insert(color.name, material.layers.*color.value);
    map->insert("texture", textureStatus(material.texture));
    if (material.vary.isSet())
        map->insert("vary", varyText(material.vary));
}

QList<int> Backend::selectedIds() const {
    QList<int> ids;
    for (const SceneObject &object : m_objects)
        if (m_selected.contains(object.id))
            ids << object.id;
    return ids;
}

QVariantMap Backend::get(int id) const {
    const int row = rowOf(id);
    return row < 0 ? QVariantMap() : toMap(row);
}

// What was wrong with a boolean, for its card; a limit has a line of its own.
QString Backend::troubleOf(ModifierTrouble trouble, const QString &with) const {
    switch (trouble) {
    case ModifierTrouble::None:
    case ModifierTrouble::Short: break;
    case ModifierTrouble::Lost: return tr("The other object is gone, or one of the two is scaled to nothing.");
    case ModifierTrouble::Open: return tr("This object's surface has an open edge, so it has no inside to cut or join.");
    case ModifierTrouble::OtherOpen: return tr("%1 has an open edge, so it has no inside to cut or join with.").arg(with);
    case ModifierTrouble::Missed: return tr("%1 doesn't reach into this object.").arg(with);
    case ModifierTrouble::NothingLeft: return tr("Nothing would be left, so it is shown whole.");
    case ModifierTrouble::Crowded: return tr("This object and %1 have more than %2 materials together, the most one can have.").arg(with).arg(maxMaterialParts);
    case ModifierTrouble::Unmade: return tr("This recipe can't be made.");
    case ModifierTrouble::Unheld: return tr("None of the points has a weight for any of the bones.");
    case ModifierTrouble::NoRoom: return tr("Left out: the whole scene has no more room for it.");
    case ModifierTrouble::Narrow: return tr("Narrower in places, where there is no room for more.");
    case ModifierTrouble::Unmarked: return tr("No attribute on the edges is called %1.").arg(with);
    case ModifierTrouble::Blunt: return tr("There are no such edges to bevel.");
    case ModifierTrouble::Unbevelled: return tr("The edges meet in a way that couldn't be bevelled. Try a smaller width.");
    case ModifierTrouble::Failed: return tr("These two meet in a way that couldn't be worked out. Move one a little.");
    }
    return {};
}

const QVector<SceneObject> &Backend::objects() const {
    // A drag held apart shows as it would be stored.
    const QVector<SceneObject> &stored = m_pendingDrag ? m_pending : m_objects;
    if (!m_shownValid || (!m_shownIsStored && m_shown.size() != stored.size())) {
        m_shownIsStored = !m_anyWithheld && !known().cuts() && !known().emits() && !known().sways() && (m_pendingDrag ? !isAnimated(stored) : !known().animated());
        const QVector<SceneObject> before = std::exchange(m_shown, m_shownIsStored ? QVector<SceneObject>() : shownScene(stored, m_frame));
        // A cut or a recipe takes a while to work out, so one that is as it was is kept.
        if (!m_shownIsStored) {
            const QVector<SceneObject> &shown = m_shown;
            for (qsizetype row = 0; row < std::min(before.size(), shown.size()); ++row)
                if (const auto &was = before[row].evaluated; was && was != shown[row].evaluated && before[row].id == shown[row].id && was->holdsFor(shown[row]))
                    shown[row].evaluated = was;
        }
        m_shownValid = true;
        m_announcedAll = false;
    }
    return m_shownIsStored ? stored : m_shown;
}

QVector<SceneObject> Backend::shownAt(double frame) const { return shownScene(m_objects, frame); }

void Backend::changed(int row) {
    m_shownValid = false;
    if (m_index.made())
        m_index.note(m_objects[row]);
    tell(row);
    followLinks(row);
}

// Gives the others that share this object's mesh or material what it now
// has. They were all alike before the change, so one that is like it already
// means they all are, and ten thousand that only moved cost nothing.
void Backend::followLinks(int row) {
    const SceneObject object = m_objects[row];
    if (!object.hasMesh())
        return;
    const auto spread = [&](const QSet<int> &users, const auto &alike, const auto &take) {
        if (users.size() < 2)
            return;
        for (int id : users) {
            const int other = rowOf(id);
            if (id == object.id || other < 0)
                continue;
            if (alike(m_objects[other]))
                return;
            take(m_objects[other]);
            m_shownValid = false;
            tell(other);
        }
    };
    spread(known().usersOfMesh(object.meshId), [&](const SceneObject &other) { return sameMesh(object, other); },
           [&](SceneObject &other) { takeMesh(&other, object); });
    spread(known().usersOfMaterial(object.materialId), [&](const SceneObject &other) { return sameMaterial(object, other); },
           [&](SceneObject &other) { takeMaterial(&other, object); });
}

// Says that the object in the row is another than it was.
void Backend::tell(int row) {
    // The selection is fitted to a changed mesh before anyone hears of it,
    // so nothing ever reads elements the mesh no longer has.
    const bool edited = m_objects[row].id == editId();
    if (edited)
        trimElements();
    emit dataChanged(index(row), index(row));
    if (m_objects[row].id == m_selectedId)
        emit selectedChanged();
    if (edited)
        emit elementsChanged();
    notifyChildren(m_objects[row].id);
}

// Says that the objects in the rows are in another place, and nothing else of
// them: of neighbours together, as thousands may be dragged at once.
void Backend::tellPlaced(QVector<int> rows) {
    if (rows.isEmpty())
        return;
    // With objects hidden by their collection the shown list is one of its
    // own. Where nothing is animated only these rows of it moved, and to
    // make it all again at every step of a drag is slow in a large scene.
    const bool patched = m_shownValid && !m_shownIsStored && m_announcedValid && !m_pendingDrag && !known().animated()
        && m_shown.size() == m_objects.size() && m_announced.size() == m_objects.size();
    if (patched)
        for (int row : std::as_const(rows))
            for (QVector<SceneObject> *list : {&m_shown, &m_announced}) {
                SceneObject &object = (*list)[row];
                const SceneObject &stored = m_objects.at(row);
                object.position = stored.position;
                object.rotation = stored.rotation;
                object.scale = stored.scale;
            }
    else
        m_shownValid = false;
    // Set, the views hear of it and the list is left as it is.
    const bool announcing = std::exchange(m_announcing, m_announcing || patched);
    std::sort(rows.begin(), rows.end());
    bool active = false, edited = false;
    for (qsizetype i = 0, j = 0; i < rows.size(); i = j + 1) {
        for (j = i; j + 1 < rows.size() && rows[j + 1] == rows[j] + 1;)
            ++j;
        emit dataChanged(index(rows[i]), index(rows[j]), {PositionRole, RotationRole, ScaleRole});
    }
    m_announcing = announcing;
    for (int row : std::as_const(rows)) {
        active |= m_objects.at(row).id == m_selectedId;
        edited |= m_objects.at(row).id == editId();
    }
    if (active)
        emit selectedChanged();
    if (edited)
        emit elementsChanged();
}

// A child shows its parent's name, so a change to the parent (a rename, or
// an undo that brings back another name) repaints the children's rows too.
void Backend::notifyChildren(int id) {
    for (int child : known().childrenOf(id)) {
        const int row = rowOf(child);
        if (row < 0)
            continue;
        emit dataChanged(index(row), index(row), {ParentNameRole});
        if (m_objects[row].id == m_selectedId)
            emit selectedChanged();
    }
}

// "Cube", then "Cube 2": the first number no object of the kind has. Every
// light but the sun says it is a light.
QString Backend::freshName(const QString &kind) const {
    return uniqueName(kind == "point" ? QStringLiteral("Point light")
                      : kind == "spot" ? QStringLiteral("Spot light")
                      : kind == "area" ? QStringLiteral("Area light")
                                       : kind.left(1).toUpper() + kind.mid(1));
}

// A copy is named after what it copies: Leg gives Leg 2, and Leg 2 gives
// Leg 3 rather than Leg 2 2. Of several copies made before any is in the
// scene, tried has the names given so far, each with the last number it was
// tried with.
QString Backend::copyName(const QString &name, QHash<QString, int> *tried) const {
    static const QRegularExpression numbered(QStringLiteral("^(.*\\S) \\d+$"));
    const QRegularExpressionMatch match = numbered.match(name);
    const QString base = match.hasMatch() ? match.captured(1) : name;
    if (!tried)
        return uniqueName(base);
    const auto taken = [&](const QString &one) { return tried->contains(one) || known().hasName(one); };
    int number = std::max(tried->value(base), 1);
    QString free = base;
    while (taken(free))
        free = base + u' ' + QString::number(++number);
    tried->insert(base, number);
    if (free != base)
        tried->insert(free, 1);
    return free;
}

QString Backend::uniqueName(const QString &base) const {
    return known().freeName(base);
}

void Backend::insert(int row, const SceneObject &object) { insert(row, QVector<SceneObject>{object}); }

// Puts the objects in at a row, told of as one: thousands that come one by
// one shift the rest, and are drawn, as many times.
void Backend::insert(int row, QVector<SceneObject> objects) {
    if (objects.isEmpty())
        return;
    beginInsertRows({}, row, row + int(objects.size()) - 1);
    giveIds(&objects, NewIds::Random);
    if (m_index.made() && row == count()) {
        for (qsizetype i = 0; i < objects.size(); ++i)
            m_index.add(objects[i], row + int(i));
        m_objects += objects;
    } else {
        if (row == count())
            m_objects += objects;
        else
            m_objects = m_objects.mid(0, row) + objects + m_objects.mid(row);
        m_index.forget();
    }
    endInsertRows();
    settleStage();
}

// Undo keeps whole scenes. They share all that a step didn't change, and a
// whole scene can't be put back subtly wrong the way a list of inverse edits
// can. How many there may be goes by what they do keep: see backendhistory.cpp.
Backend::Snapshot Backend::whole() const {
    return {m_objects, m_selectedId, editId(), m_elementMode, m_elements, m_selected, m_render, m_timing, m_collections, m_rules};
}

// Called after a change, with the scene from before it, to make it a step.
void Backend::record(const Snapshot &before) {
    // Whatever came in goes by this scene's frames.
    if (setHairRate(&m_objects, m_timing.fps))
        m_shownValid = false;
    // A notice is about the change before this one.
    setNotice(0, {});
    m_redo.clear();
    if (m_keepsHistory) {
        m_undo << before;
        weigh(&m_undo.last(), m_objects);
        trimUndo();
    }
    dismissChange();
    emit undoChanged();
    updateDirty();
}

// Does work that changes many objects, each told of as it is, and says once
// at the end what is said of all of them together.
void Backend::tellMany(const std::function<void()> &work) {
    const bool outer = std::exchange(m_many, true);
    work();
    if (outer)
        return;
    m_many = false;
    if (std::exchange(m_materialStale, false))
        emit selectedMaterialChanged();
}

// Removes the rows, which are in order, a run of neighbours at a time.
void Backend::removeRowsOf(const QVector<int> &rows) {
    int runs = 0;
    for (qsizetype i = 0; i < rows.size(); ++i)
        runs += !i || rows[i] != rows[i - 1] + 1;
    // Taking so many out one by one shifts the rest each time.
    if (runs > manyRuns) {
        beginResetModel();
        QVector<SceneObject> kept;
        kept.reserve(count() - rows.size());
        qsizetype next = 0;
        for (int row = 0; row < count(); ++row) {
            if (next < rows.size() && rows[next] == row)
                ++next;
            else
                kept << m_objects[row];
        }
        m_objects = kept;
        m_index.forget();
        m_shownValid = false;
        trimElements();
        endResetModel();
        resetAnnounced();
        settleStage();
        return;
    }
    for (qsizetype last = rows.size() - 1; last >= 0;) {
        qsizetype first = last;
        while (first > 0 && rows[first - 1] == rows[first] - 1)
            --first;
        beginRemoveRows({}, rows[first], rows[last]);
        m_objects.remove(rows[first], rows[last] - rows[first] + 1);
        m_index.forget();
        endRemoveRows();
        settleStage();
        last = first - 1;
    }
}

// A drag still open when something else changes the scene becomes its own
// step first, so the two never merge into one.
void Backend::finishDrag() {
    if (m_dragIds.isEmpty())
        return;
    m_dragIds.clear();
    m_materialDrag = false;
    if (std::exchange(m_pendingDrag, false)) {
        // The drag held apart becomes the stored scene, which shows just
        // what the drag showed, so the views have nothing new to hear.
        const QVector<SceneObject> pending = std::exchange(m_pending, {});
        for (int row = 0; row < count() && row < pending.size(); ++row)
            if (!(m_objects[row] == pending[row]))
                m_objects[row] = pending[row];
        m_index.forget();
        m_shownValid = false;
    }
    if (m_objects != m_dragStart.objects)
        record(m_dragStart);
    else
        updateDirty();
    emit dragEnded();
}

// Opens a drag of these objects, unless one of the same objects is open
// already; a drag of others is finished first.
void Backend::beginDrag(const QSet<int> &ids, bool material, bool pending) {
    if (ids == m_dragIds && material == m_materialDrag)
        return;
    finishDrag();
    // Playback would move the frame the drag keys at under it.
    setPlaying(false);
    m_dragIds = ids;
    m_materialDrag = material;
    m_dragStart = whole();
    m_pendingDrag = pending;
    if (pending)
        m_pending = m_objects;
}

// Puts every dragged object back as the drag found it, with no step.
void Backend::cancelDrag() {
    if (m_dragIds.isEmpty())
        return;
    const QSet<int> ids = std::exchange(m_dragIds, {});
    m_materialDrag = false;
    if (std::exchange(m_pendingDrag, false)) {
        // Nothing was stored; the views are told of what goes back.
        m_pending.clear();
        m_shownValid = false;
        updateDirty();
        emit dragEnded();
        return;
    }
    const int edited = editId();
    // An extrusion changed the selection with the mesh; it goes back too.
    if (ids.contains(edited) && m_dragStart.editId == edited && m_dragStart.elementMode == m_elementMode)
        m_elements = m_dragStart.elements;
    tellMany([&] {
        for (const SceneObject &object : std::as_const(m_dragStart.objects)) {
            const int row = ids.contains(object.id) ? rowOf(object.id) : -1;
            if (row >= 0 && !(m_objects[row] == object)) {
                m_objects[row] = object;
                changed(row);
            }
        }
    });
    if (ids.contains(edited))
        checkElements();
    updateDirty();
    emit dragEnded();
}

// Puts the scene back as it was in target with the fewest model changes, so
// the viewport keeps the delegates of objects that stay and only rebuilds
// what came or went. Steps never reorder objects, so what stays is in the
// same order on both sides; anything else falls back to a reset.
void Backend::restore(const Snapshot &target) {
    // In edit mode the elements go back to those the step was made from,
    // when it was made on this mesh in this element mode, before the mesh
    // changes under them.
    if (m_editing)
        m_elements = target.editId == m_selectedId && target.elementMode == m_elementMode ? target.elements : ElementSelection();
    const int countBefore = count();
    QSet<int> present, shown;
    for (const SceneObject &object : objects()) {
        present.insert(object.id);
        if (object.inWindow())
            shown.insert(object.id);
    }
    QSet<int> wanted;
    for (const SceneObject &object : target.objects)
        wanted.insert(object.id);

    QVector<int> gone;
    for (int row = 0; row < count(); ++row)
        if (!wanted.contains(m_objects[row].id))
            gone << row;
    removeRowsOf(gone);
    QSet<int> restored;
    // What comes back between what stayed goes in a run at a time, or, in a
    // great many places, with the whole list.
    int runs = 0;
    for (qsizetype row = 0; row < target.objects.size(); ++row) {
        const bool back = !present.contains(target.objects[row].id);
        if (back)
            restored.insert(target.objects[row].id);
        runs += back && (!row || present.contains(target.objects[row - 1].id));
    }
    bool inOrder = runs <= manyRuns;
    bool regrouped = false;
    // What is said of the selection is said once, however many are changed.
    tellMany([&] {
        for (int row = 0; row < target.objects.size() && inOrder; ++row) {
            const SceneObject &object = target.objects[row];
            if (row < count() && m_objects[row].id == object.id) {
                if (!(m_objects[row] == object)) {
                    regrouped |= m_objects[row].collection != object.collection;
                    m_objects[row] = object;
                    changed(row);
                }
            } else if (!present.contains(object.id)) {
                QVector<SceneObject> back{object};
                while (row + 1 < target.objects.size() && !present.contains(target.objects[row + 1].id))
                    back << target.objects[++row];
                insert(row + 1 - int(back.size()), back);
            } else {
                inOrder = false;
            }
        }
    });
    if (!inOrder || count() != target.objects.size())
        replaceAll(target.objects);
    if (count() != countBefore)
        emit countChanged();
    leaveEditIfGone();
    restoreRender(target.render);
    restoreTiming(target.timing);
    restoreCollections(target.collections);
    if (std::exchange(m_rules, target.rules) != target.rules)
        emit rulesChanged();
    if (regrouped)
        emit collectionsChanged();

    // Selection isn't undone, but it follows what the step touched: objects
    // that come back are selected, as they were when they went; otherwise
    // the selection keeps what still exists, or goes back to the step's own
    // if none of it does. In edit mode it stays on the mesh being edited.
    // What the step hides leaves it, as hiding does.
    QSet<int> hidden;
    for (const SceneObject &object : objects())
        if (!object.inWindow() && shown.contains(object.id))
            hidden.insert(object.id);
    setSelection(m_selected - hidden, m_selectedId);
    if (m_editing) {
        checkElements();
    } else if (!restored.isEmpty()) {
        setSelection(restored, target.selectedId);
    } else if (m_selected.isEmpty()) {
        setSelection(target.selectedIds - hidden, target.selectedId);
    }
}

void Backend::replaceAll(const QVector<SceneObject> &objects) {
    beginResetModel();
    m_objects = objects;
    m_index.forget();
    m_shownValid = false;
    trimElements();
    endResetModel();
    resetAnnounced();
    settleStage();
    leaveEditIfGone();
    pruneSelection();
}

void Backend::endBatch() {
    m_batch = false;
    if (m_stageStale)
        updateStage();
    updateDirty();
}

void Backend::updateDirty(bool saved) {
    settleRigs();
    settleCuts();
    if (m_batch)
        return;
    // Links by row, so a parent removed and made again and the child linked
    // to the new one is the same scene the file holds. While a drag goes on
    // an unsaved scene stays one until it is saved, and it is compared again
    // when the drag ends: to do so at every step is what takes long in a
    // large scene.
    const bool dirty = (m_dirty && !saved && !m_dragIds.isEmpty()) || !sameScene(m_objects, m_saved) || m_render != m_savedRender
        || m_timing != m_savedTiming || m_collections != m_savedCollections || m_rules != m_savedRules;
    if (dirty != m_dirty) {
        m_dirty = dirty;
        emit dirtyChanged();
    }
    // Every change to the scene comes through here, and what it shows at
    // the frame and the keys it has follow from it too.
    syncShown();
    updateKeys();
    updateStudioKey();
    // Another object's going or its unlinking changes how many share.
    const int source = materialSourceId();
    if (const QPair<int, int> shared{meshUsers(source), materialUsers(source)}; std::exchange(m_sharedSeen, shared) != shared)
        emit selectedMaterialChanged();
    emit sceneTouched();
}

void Backend::setFilePath(const QString &path) {
    const QString absolute = path.isEmpty() ? QString() : QFileInfo(path).absoluteFilePath();
    if (absolute == m_filePath)
        return;
    m_filePath = absolute;
    emit fileChanged();
}

void Backend::setError(SceneError::Kind kind, const QStringList &args) {
    m_error = {kind, args};
    emit errorChanged();
    // An error says what matters now; an older notice would come back
    // once it clears, about something long past.
    setNotice(0, {});
}

void Backend::clearError() {
    if (m_error.kind == SceneError::None)
        return;
    m_error = {};
    emit errorChanged();
}

int Backend::add(const QString &kind, const QVector3D &position) {
    const bool staged = isLightKind(kind) || isCameraKind(kind);
    if (!meshKinds().contains(kind) && !staged && !isBoneKind(kind) && kind != "curve" && kind != "text")
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    SceneObject object;
    object.id = m_nextId++;
    object.kind = kind;
    object.position = position;
    object.name = freshName(kind);
    object.mesh = makePrimitive(kind);
    if (kind == "curve") {
        // A bend each way, standing on the ground where a primitive would.
        object.kind = importedKind;
        Curve curve;
        for (const QVector3D &at : {QVector3D(-0.9f, -0.45f, 0), QVector3D(-0.3f, 0.35f, 0), QVector3D(0.3f, -0.15f, 0), QVector3D(0.9f, 0.45f, 0)}) {
            curve.points << CurvePoint();
            curve.points.last().at = at;
        }
        object.mesh = curveMesh(curve);
    }
    if (kind == "text") {
        object.kind = importedKind;
        Text text;
        text.string = tr("Text");
        object.mesh = textMesh(text);
        // A primitive's place is its middle, half a unit up; text stands on its own.
        object.position.setY(object.position.y() - 0.5f);
    }
    if (staged) {
        initialPlacement(kind, position, &object.position, &object.rotation);
        object.color = Qt::white;
        object.strength = initialStrength(kind);
    }
    // It stands on the ground, as its place is its lower end.
    if (isBoneKind(kind))
        object.position.setY(object.position.y() - 0.5f);
    insert(count(), object);
    emit countChanged();
    record(before);
    select(object.id);
    return object.id;
}

int Backend::addBoneAfter(int id) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].isBone())
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    const SceneObject &from = m_objects[row];
    SceneObject object;
    object.id = m_nextId++;
    object.kind = boneKind;
    object.name = copyName(from.name);
    object.position = boneTail(from.position, from.rotation, from.scale, from.length);
    object.rotation = from.rotation;
    object.scale = from.scale;
    object.length = from.length;
    object.collection = from.collection;
    object.parent = from.id;
    insert(count(), object);
    emit countChanged();
    record(before);
    select(object.id);
    return object.id;
}

namespace {

// A copy is another object; unless it is linked, what it is made of is its
// own too, however alike.
void ownIds(SceneObject *copy, bool linked) {
    copy->key = freshId();
    if (linked || !copy->hasMesh())
        return;
    copy->meshId = freshId();
    copy->materialId = freshId();
}

// A copy is nudged aside so it shows beside its original: its rest position
// and, as keys are where things are, every position key with it.
void nudgeCopy(SceneObject *object) {
    const QVector3D aside(0.5f, 0, 0.5f);
    object->position += aside;
    for (Track &track : object->tracks)
        if (track.channel == Channel::Position)
            for (Key &key : track.keys)
                key.value += aside;
    object->ground.move(aside);
}

} // namespace

int Backend::duplicate(int id) { return copyOf(id, false); }

int Backend::duplicateLinked(int id) { return copyOf(id, true); }

int Backend::copyOf(int id, bool linked) {
    const int row = rowOf(id);
    if (row < 0)
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    SceneObject object = m_objects[rowOf(id)];
    object.id = m_nextId++;
    ownIds(&object, linked);
    object.name = copyName(object.name);
    nudgeCopy(&object);
    object.ground.with.clear();
    // A copy of the active camera is another camera, not a second active one,
    // and the scene doesn't cut to it where it cuts to the first.
    object.activeCamera = false;
    dropTrack(&object.tracks, Channel::Active);
    insert(count(), object);
    emit countChanged();
    record(before);
    select(object.id);
    return object.id;
}

void Backend::remove(int id) {
    if (rowOf(id) < 0)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    stopAimsAt({id});
    const int row = rowOf(id);
    // Its children stay where they are, now children of its own parent.
    const int grandparent = m_objects[row].parent;
    beginRemoveRows({}, row, row);
    m_objects.remove(row);
    m_index.forget();
    endRemoveRows();
    settleStage();
    for (int child : known().childrenOf(id)) {
        const int r = rowOf(child);
        m_objects[r].parent = grandparent;
        changed(r);
    }
    forgetLostCuts();
    emit countChanged();
    leaveEditIfGone();
    record(before);
    pruneSelection();
}

void Backend::rename(int id, const QString &name) {
    const int row = rowOf(id);
    if (row < 0 || name.trimmed().isEmpty() || m_objects[row].name == name.trimmed())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].name = name.trimmed();
    changed(row);
    record(before);
}

QList<int> Backend::duplicateSelected(bool linked) {
    const QList<int> ids = selectedIds();
    if (ids.isEmpty())
        return {};
    finishDrag();
    const Snapshot before = snapshot();
    QList<int> copies;
    int active = -1;
    // A copy keeps its original's parent, unless that was copied too: a
    // copied child then belongs to the copied parent, so the copies hang
    // together as the originals do.
    QHash<int, int> copyOf;
    for (int id : ids)
        copyOf.insert(id, m_nextId++);
    QVector<SceneObject> made;
    QHash<QString, int> tried;
    QHash<QString, QString> copiedKeys;
    for (int id : ids) {
        SceneObject object = std::as_const(m_objects)[rowOf(id)];
        object.id = copyOf.value(id);
        ownIds(&object, linked);
        object.name = copyName(object.name, &tried);
        nudgeCopy(&object);
        object.activeCamera = false;
        dropTrack(&object.tracks, Channel::Active);
        object.parent = copyOf.value(object.parent, object.parent);
        copiedKeys.insert(std::as_const(m_objects)[rowOf(id)].key, object.key);
        made << object;
        copies << object.id;
        if (id == m_selectedId)
            active = object.id;
    }
    // A copy is cut by the copy of what cuts its original, where there is one,
    // and follows the copy of what that follows.
    for (SceneObject &object : made) {
        for (Modifier &modifier : object.modifiers)
            modifier.exchange(copiedKeys);
        exchangePaths(&object.rig, copiedKeys);
        exchangeParticles(&object.particles, copiedKeys);
        object.ground.goWith(QVector<QString>(object.ground.with), copiedKeys);
    }
    insert(count(), made);
    emit countChanged();
    record(before);
    setSelection(QSet<int>(copies.cbegin(), copies.cend()), active);
    return copies;
}

void Backend::removeSelected() {
    if (m_selected.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    stopAimsAt(QSet<int>(m_selected.cbegin(), m_selected.cend()));
    QHash<int, int> parents;
    for (const SceneObject &object : std::as_const(m_objects))
        parents.insert(object.id, object.parent);
    QVector<int> gone;
    for (int row = 0; row < count(); ++row)
        if (m_selected.contains(m_objects[row].id))
            gone << row;
    removeRowsOf(gone);
    // What stays stays where it is, linked to its nearest ancestor that
    // stays too, or to none.
    for (int row = 0; row < count(); ++row) {
        int parent = m_objects[row].parent;
        while (m_selected.contains(parent))
            parent = parents.value(parent);
        if (parent != m_objects[row].parent) {
            m_objects[row].parent = parent;
            changed(row);
        }
    }
    forgetLostCuts();
    emit countChanged();
    leaveEditIfGone();
    record(before);
    pruneSelection();
}

void Backend::putRows(const QMap<int, SceneObject> &made) {
    tellMany([&] {
        for (auto it = made.begin(); it != made.end(); ++it) {
            m_objects[it.key()] = it.value();
            changed(it.key());
        }
    });
}

// Shows or hides the objects in these rows, which show otherwise now, as
// one step: a key where visibility has a track, else the object's own.
bool Backend::setVisibility(const QList<int> &rows, bool visible) {
    QMap<int, SceneObject> made;
    for (int row : rows) {
        SceneObject object = m_objects[row];
        if (keyOrRest(&object, Channel::Visible, m_frame, {visible ? 1.0f : 0.0f, 0, 0},
                      [&] { object.visible = visible; })
            && !(object == std::as_const(m_objects)[row]))
            made.insert(row, object);
    }
    if (made.isEmpty())
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    putRows(made);
    record(before);
    return true;
}

void Backend::setVisible(int id, bool visible) {
    const int row = rowOf(id);
    if (m_pendingDrag)
        finishDrag();
    // One its collection hides may still be told to show itself or not.
    if (row < 0 || (!m_objects[row].withheld && objects()[row].inWindow() == visible))
        return;
    if (!setVisibility({row}, visible))
        return;
    if (!visible && m_selected.contains(id))
        setSelection(m_selected - QSet<int>{id}, m_selectedId);
}

void Backend::hideSelected() {
    if (m_pendingDrag)
        finishDrag();
    QList<int> rows;
    const QVector<SceneObject> &shown = objects();
    for (int row = 0; row < count(); ++row)
        if (m_selected.contains(shown[row].id) && shown[row].inWindow())
            rows << row;
    if (rows.isEmpty() || !setVisibility(rows, false))
        return;
    select(-1);
}

void Backend::showAll() {
    if (m_pendingDrag)
        finishDrag();
    QList<int> rows;
    const QVector<SceneObject> &shown = objects();
    for (int row = 0; row < count(); ++row)
        if (!shown[row].inWindow())
            rows << row;
    // Those a collection hides too, all as one step.
    const qsizetype steps = stepsMade();
    if (Collections all = m_collections; m_anyWithheld) {
        for (Collection &collection : all)
            collection.visible = true;
        setCollections(all);
        rows.removeIf([&](int row) { return objects()[row].inWindow(); });
    }
    const bool shownAny = stepsMade() > steps;
    if (!rows.isEmpty())
        setVisibility(rows, true);
    if (shownAny && stepsMade() > steps + 1 && m_undo.size() > 1)
        m_undo.removeLast();
}

void Backend::select(int id) { setSelection(id >= 0 ? QSet<int>{id} : QSet<int>(), id); }

// The one place the selection changes. Only objects that exist are kept,
// and the active one is always among them: the one asked for if it is,
// else the first selected in list order, or none.
void Backend::setSelection(const QSet<int> &ids, int active) {
    QSet<int> kept;
    int first = -1, firstRow = count();
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0)
            continue;
        kept.insert(id);
        if (row < firstRow)
            first = id, firstRow = row;
    }
    if (!kept.contains(active))
        active = first;
    if (kept == m_selected && active == m_selectedId)
        return;
    // Edit mode belongs to the active object.
    if (active != m_selectedId)
        setEditing(false);
    const QSet<int> touched = m_selected + kept + QSet<int>{m_selectedId, active};
    const int before = m_selectedId;
    m_selected = kept;
    m_selectedId = active;
    // Neighbours are told of together, as when all are selected.
    QVector<int> rows;
    for (int id : touched)
        if (const int row = rowOf(id); row >= 0)
            rows << row;
    std::sort(rows.begin(), rows.end());
    tellMany([&] {
        for (qsizetype i = 0, j = 0; i < rows.size(); i = j + 1) {
            for (j = i; j + 1 < rows.size() && rows[j + 1] == rows[j] + 1;)
                ++j;
            emit dataChanged(index(rows[i]), index(rows[j]), {SelectedRole, ActiveRole});
        }
    });
    emit selectionChanged();
    if (active != before) {
        // It was about the other object.
        if (!std::exchange(m_formulaTrouble, QString()).isEmpty())
            emit formulaTroubleChanged();
        emit selectedChanged();
    }
    updateKeys();
}

// Drops what no longer exists from the selection.
void Backend::pruneSelection() { setSelection(m_selected, m_selectedId); }

void Backend::toggleSelected(int id) {
    if (rowOf(id) < 0)
        return;
    QSet<int> ids = m_selected;
    if (ids.remove(id))
        setSelection(ids, m_selectedId);
    else
        setSelection(ids + QSet<int>{id}, id);
}

void Backend::selectObjects(const QList<int> &ids, bool extend) {
    QSet<int> chosen(ids.cbegin(), ids.cend());
    if (extend)
        chosen += m_selected;
    setSelection(chosen, m_selectedId);
}

void Backend::selectAll() {
    QSet<int> all;
    for (const SceneObject &object : objects())
        if (object.inWindow())
            all.insert(object.id);
    setSelection(all, m_selectedId);
}

void Backend::selectNext() {
    if (count())
        select(m_objects[(rowOf(m_selectedId) + 1) % count()].id);
}

void Backend::selectPrevious() {
    if (count())
        select(m_objects[(qMax(rowOf(m_selectedId), 0) + count() - 1) % count()].id);
}

void Backend::undo() {
    // Undo in the middle of a drag takes back the drag, and only that.
    if (!m_dragIds.isEmpty()) {
        cancelDrag();
        return;
    }
    if (m_undo.isEmpty())
        return;
    // A notice is about the step before; once steps are taken back or
    // redone it says nothing about the scene in front of the user.
    setNotice(0, {});
    m_redo << snapshot();
    const Snapshot target = m_undo.takeLast();
    restore(target);
    followChange();
    emit undoChanged();
    updateDirty();
}

void Backend::redo() {
    if (!m_dragIds.isEmpty() || m_redo.isEmpty())
        return;
    setNotice(0, {});
    const Snapshot target = m_redo.takeLast();
    m_undo << snapshot();
    weigh(&m_undo.last(), target.objects);
    restore(target);
    followChange();
    emit undoChanged();
    updateDirty();
}

QVector<int> parentRows(const QVector<SceneObject> &objects) {
    QHash<int, int> rows;
    for (int row = 0; row < objects.size(); ++row)
        rows.insert(objects[row].id, row);
    QVector<int> parents;
    parents.reserve(objects.size());
    for (const SceneObject &object : objects)
        parents << (object.parent > 0 ? rows.value(object.parent, -1) : -1);
    return parents;
}

namespace {

// Whether the same rows share with each other in both, whatever the ids
// they share by.
bool sharedAlike(const QVector<SceneObject> &a, const QVector<SceneObject> &b, QString SceneObject::*id) {
    bool same = true;
    for (qsizetype row = 0; same && row < a.size(); ++row)
        same = a[row].*id == b[row].*id;
    if (same)
        return true;
    QHash<QString, qsizetype> firstA, firstB;
    for (qsizetype row = 0; row < a.size(); ++row) {
        // One without an id shares with nothing.
        const auto first = [row, id](QHash<QString, qsizetype> &seen, const SceneObject &object) {
            const QString &own = object.*id;
            return own.isEmpty() ? row : *seen.tryEmplace(own, row).iterator;
        };
        if (first(firstA, a[row]) != first(firstB, b[row]))
            return false;
    }
    return true;
}

} // namespace

bool sameScene(const QVector<SceneObject> &a, const QVector<SceneObject> &b) {
    if (a.size() != b.size() || !sharedAlike(a, b, &SceneObject::meshId) || !sharedAlike(a, b, &SceneObject::materialId))
        return false;
    // Nearly every comparison is between lists that share their ids, and the
    // parent ids then say it all, with no need to look them up.
    bool sameIds = true;
    for (qsizetype i = 0; i < a.size() && sameIds; ++i)
        sameIds = a[i].id == b[i].id;
    const QVector<int> parentsA = sameIds ? QVector<int>() : parentRows(a);
    const QVector<int> parentsB = sameIds ? QVector<int>() : parentRows(b);
    for (qsizetype i = 0; i < a.size(); ++i) {
        if (sameIds) {
            if (!a[i].sameContent(b[i]))
                return false;
            continue;
        }
        SceneObject left = a[i];
        left.parent = b[i].parent;
        if (parentsA[i] != parentsB[i] || !left.sameContent(b[i]))
            return false;
    }
    return true;
}

QVector<SceneObject> meshObjects(const QVector<SceneObject> &objects) {
    QVector<SceneObject> meshes;
    for (const SceneObject &object : objects)
        if (object.isExported())
            meshes << object;
    return meshes;
}

bool Backend::link(const QList<int> &ids, int to, bool mesh, bool material) {
    if (m_pendingDrag)
        finishDrag();
    const int source = rowOf(to);
    if (source < 0 || !m_objects[source].hasMesh())
        return false;
    const SceneObject from = m_objects[source];
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || row == source || !m_objects[row].hasMesh())
            continue;
        SceneObject object = m_objects[row];
        if (mesh)
            takeMesh(&object, from);
        if (material)
            takeMaterial(&object, from);
        if (!(object == m_objects[row]))
            made.insert(row, object);
    }
    return changeLinks(made);
}

bool Backend::unlink(const QList<int> &ids, bool mesh, bool material) {
    if (m_pendingDrag)
        finishDrag();
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0)
            continue;
        SceneObject object = m_objects[row];
        if (mesh && meshUsers(id) > 1)
            object.meshId = freshId();
        if (material && materialUsers(id) > 1)
            object.materialId = freshId();
        if (!(object == m_objects[row]))
            made.insert(row, object);
    }
    return changeLinks(made);
}

bool Backend::changeLinks(const QMap<int, SceneObject> &made) {
    if (made.isEmpty())
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    putRows(made);
    record(before);
    return true;
}
