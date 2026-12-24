#include "backend.h"

#include "attributes.h"

#include <QRegularExpression>
#include <QBuffer>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QJsonValue>
#include <QMap>
#include <QImageWriter>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

#include "depthoffield.h"
#include "filepicker.h"
#include "gltfexport.h"
#include "meshes.h"
#include "modelling.h"
#include "objexport.h"
#include "objimport.h"
#include "cuts.h"
#include "picking.h"
#include "sceneimage.h"
#include "scenefile.h"
#include "shownscene.h"
#include "stlexport.h"

namespace {
// In more places than this, rows come or go with the whole list told of anew.
constexpr int manyRuns = 200;

// The roles a frame can change: everything a track drives, never the mesh.
const QList<int> shownRoles{Backend::PositionRole, Backend::RotationRole, Backend::ScaleRole,
                            Backend::ColorRole,    Backend::VisibleRole,  Backend::MetallicRole,
                            Backend::RoughnessRole, Backend::EmissionRole, Backend::StrengthRole,
                            Backend::FieldOfViewRole, Backend::OutlinedRole};

// Whether a change of these roles can change what is shown: anything but
// the selection's, the active camera's and a parent's name.
bool touchesShown(const QList<int> &roles) {
    if (roles.isEmpty())
        return true;
    for (int role : roles)
        if (role != Backend::SelectedRole && role != Backend::ActiveRole && role != Backend::ActiveCameraRole
            && role != Backend::ParentNameRole)
            return true;
    return false;
}

bool sameShown(const SceneObject &a, const SceneObject &b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale && a.color == b.color
        && a.visible == b.visible && a.outlined == b.outlined && a.material.metallic == b.material.metallic
        && a.material.roughness == b.material.roughness && a.material.emission == b.material.emission
        && a.strength == b.strength && a.fieldOfView == b.fieldOfView;
}

bool samePlace(const SceneObject &a, const Pose &b) {
    return a.position == b.position && a.rotation == b.rotation && a.scale == b.scale;
}

// The ease a key set at the frame keeps: that of the key there, or smooth.
Ease easeAt(const QVector<Track> &tracks, Channel channel, int frame) {
    if (const Track *track = trackFor(tracks, channel))
        for (const Key &key : track->keys)
            if (key.frame == frame)
                return key.ease;
    return Ease::Smooth;
}

// One channel of a stored object set to a value given as shown: a key at
// the frame when the object has a track of the channel, else the rest value
// by `rest`. Whether it changed anything.
bool keyOrRest(SceneObject *object, Channel channel, int frame, const QVector3D &value,
               const std::function<void()> &rest) {
    if (trackFor(object->tracks, channel))
        return setKey(&object->tracks, channel, frame, value, easeAt(object->tracks, channel, frame));
    rest();
    return true;
}

QVector3D colorValue(const QColor &color) { return {float(color.redF()), float(color.greenF()), float(color.blueF())}; }

// What objects that share a mesh, or a material, have the same.
bool sameMesh(const SceneObject &a, const SceneObject &b) { return a.kind == b.kind && a.mesh == b.mesh; }
bool sameMaterial(const SceneObject &a, const SceneObject &b) { return a.color == b.color && a.material == b.material; }
void takeMesh(SceneObject *object, const SceneObject &from) {
    object->kind = from.kind;
    object->mesh = from.mesh;
    object->meshId = from.meshId;
}
void takeMaterial(SceneObject *object, const SceneObject &from) {
    object->color = from.color;
    object->material = from.material;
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

// The stored scene with objects put where placements say they are shown at
// the frame, worked out from `start`, and their descendants carried. typed
// says the numbers were typed, which a key keeps as they are when nothing
// carries the object; a drag's turns are keyed nearest the track's own.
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
                                  int frame, bool typed) {
    QVector<SceneObject> scene = start;
    QHash<int, int> rows;
    for (int row = 0; row < start.size(); ++row)
        rows.insert(start[row].id, row);
    QSet<int> placed;
    for (const ObjectPlacement &placement : placements)
        if (rows.contains(placement.id))
            placed.insert(placement.id);
    if (!isAnimated(start)) {
        for (const ObjectPlacement &placement : placements) {
            if (!rows.contains(placement.id))
                continue;
            SceneObject &object = scene[rows.value(placement.id)];
            // Scale means nothing to a light or a camera, which keeps its own.
            const QVector3D scale = object.hasMesh() ? placement.scale : object.scale;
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
                                         object.hasMesh() ? placement.scale : was.scale};
            const QVector3D shown[3] = {was.position, was.rotation, was.scale};
            bool changed[3], any = false;
            for (int c = 0; c < 3; ++c)
                any |= (changed[c] = target[c] != shown[c]);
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
                if (!identity && nearly(value, current, channel == Channel::Rotation))
                    continue;
                if (trackFor(object.tracks, channel)) {
                    if (channel == Channel::Rotation && (!typed || !identity))
                        value = nearestTurn(value, current);
                    setKey(&object.tracks, channel, frame, value, easeAt(object.tracks, channel, frame));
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
} // namespace

Backend::Backend(QObject *parent) : Backend(nullptr, parent) {}

Backend::Backend(FilePicker *picker, QObject *parent) : QAbstractListModel(parent), m_picker(picker) {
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

int Backend::rowCount(const QModelIndex &parent) const { return parent.isValid() ? 0 : count(); }

QVariant Backend::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= count())
        return {};
    // As shown at the current frame; the mesh is the stored object's, so a
    // frame never makes it again (see shownscene.h).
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
    // One that is cut is so by what is where the frame has it.
    case MeshRole: return QVariant::fromValue(evaluatedMesh(known().cuts() ? object : m_objects[index.row()]));
    case ActiveRole: return object.id == m_selectedId;
    case VisibleRole: return object.visible;
    case OutlinedRole: return object.outlined;
    case MetallicRole: return object.material.metallic;
    case RoughnessRole: return object.material.roughness;
    case EmissionRole: return object.material.emission;
    case TransmissionRole: return object.material.transmission;
    case IorRole: return object.material.ior;
    case ShadingRole: return shadingName(drawnShading(m_objects[index.row()]));
    case StrengthRole: return object.strength;
    case SpotAngleRole: return object.spotAngle;
    case CastsShadowRole: return object.castsShadow;
    case FieldOfViewRole: return object.fieldOfView;
    case ActiveCameraRole: return object.id == m_stage.activeCamera;
    case ParentRole: return parentOf(object.id);
    case TextureRole: return textureMap(object.material.texture);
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
            {ShadingRole, "itemShading"},
            {StrengthRole, "itemStrength"}, {SpotAngleRole, "itemSpotAngle"}, {CastsShadowRole, "itemCastsShadow"},
            {FieldOfViewRole, "itemFieldOfView"}, {ActiveCameraRole, "itemActiveCamera"},
            {ParentRole, "itemParent"}, {ParentNameRole, "itemParentName"}, {TextureRole, "itemTexture"},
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
    case SceneError::CutLoop: return tr("%1 is itself shaped by %2, so it can't shape it in turn.").arg(arg(0), arg(1));
    case SceneError::ManyCuts: return tr("%1 can have %2 modifiers at most.").arg(arg(0), arg(1));
    case SceneError::CutMissed: return tr("%1 doesn't reach into %2, so there is nothing to cut out.").arg(arg(0), arg(1));
    case SceneError::ImportFormat: return tr("%1 isn't a file Omablend can import: it reads glTF (.glb and .gltf) and OBJ.").arg(arg(0));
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
    case FileNotice::EditedLive:
        return tr("%n changes made from the command line. Ctrl+Z takes them back.", "", m_fileNoticeCount);
    }
    switch (m_parentNotice) {
    case ParentNotice::None: return {};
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
                    {"castsShadow", object.castsShadow},
                    {"fieldOfView", object.fieldOfView},
                    {"focus", object.focus},
                    {"blur", object.blur},
                    {"activeCamera", object.id == m_stage.activeCamera},
                    {"parentId", parentOf(object.id)},
                    {"parentName", rowOf(object.parent) >= 0 ? m_objects[rowOf(object.parent)].name : QString()}};
    // A light or a camera has no surface, so no material to show.
    if (object.hasMesh()) {
        map.insert("meshUsers", meshUsers(object.id));
        map.insert("materialUsers", materialUsers(object.id));
        map.insert("metallic", object.material.metallic);
        map.insert("roughness", object.material.roughness);
        map.insert("emission", object.material.emission);
        map.insert("transmission", object.material.transmission);
        map.insert("ior", object.material.ior);
        map.insert("shading", shadingName(object.material.shading));
        map.insert("texture", textureStatus(object.material.texture));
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
                                     {"keep", modifier.keep}};
        const SceneObject &made = known().cuts() ? object : m_objects[row];
        const QVector<ModifierTrouble> troubles = modifierTroubles(made);
        for (qsizetype i = 0; i < modifiers.size(); ++i) {
            QVariantMap modifier = modifiers[i].toMap();
            modifier.insert("trouble", troubleOf(troubles.value(i), modifier.value("withName").toString()));
            modifiers[i] = modifier;
        }
        map.insert("modifiers", modifiers);
        map.insert("shapesOnly", object.tool);
        bool cut = false;
        const PolyMesh evaluated = evaluatedMesh(made, &cut);
        map.insert("evaluatedVertices", int(evaluated.vertices.size()));
        map.insert("evaluatedFaces", int(evaluated.faces.size()));
        map.insert("modifiersCut", cut);
        map.insert("evaluatedFaceLimit", maxEvaluatedFaces);
    }
    return map;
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
    return id < 0 ? QVariantMap() : get(id);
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
    case ModifierTrouble::Failed: return tr("These two meet in a way that couldn't be worked out. Move one a little.");
    }
    return {};
}

const QVector<SceneObject> &Backend::objects() const {
    // A drag held apart shows as it would be stored.
    const QVector<SceneObject> &stored = m_pendingDrag ? m_pending : m_objects;
    if (!m_shownValid || (!m_shownIsStored && m_shown.size() != stored.size())) {
        m_shownIsStored = !m_anyWithheld && !known().cuts() && (m_pendingDrag ? !isAnimated(stored) : !known().animated());
        const QVector<SceneObject> before = std::exchange(m_shown, m_shownIsStored ? QVector<SceneObject>() : shownScene(stored, m_frame));
        // A cut takes a while to work out, so one that is as it was is kept.
        if (!m_shownIsStored)
            for (int id : known().cut())
                if (const int row = rowOf(id); row >= 0 && row < before.size() && row < m_shown.size() && before[row].id == id
                    && before[row].evaluated && before[row].evaluated->holdsFor(std::as_const(m_shown)[row]))
                    std::as_const(m_shown)[row].evaluated = before[row].evaluated;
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

// "Cube", then "Cube 2": the first number no object of the kind has. A point
// or spot light says it is a light.
QString Backend::freshName(const QString &kind) const {
    return uniqueName(kind == "point" ? QStringLiteral("Point light")
                      : kind == "spot" ? QStringLiteral("Spot light")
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

// Undo keeps whole scenes. They are small, and a whole scene can't be put
// back subtly wrong the way a list of inverse edits can.
Backend::Snapshot Backend::whole() const {
    return {m_objects, m_selectedId, editId(), m_elementMode, m_elements, m_selected, m_render, m_timing, m_collections, m_rules};
}

// Called after a change, with the scene from before it, to make it a step.
void Backend::record(const Snapshot &before) {
    // A notice is about the change before this one.
    setNotice(0, {});
    if (m_keepsHistory)
        m_undo << before;
    m_redo.clear();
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
    if (!meshKinds().contains(kind) && !staged)
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    SceneObject object;
    object.id = m_nextId++;
    object.kind = kind;
    object.position = position;
    object.name = freshName(kind);
    object.mesh = makePrimitive(kind);
    if (staged) {
        initialPlacement(kind, position, &object.position, &object.rotation);
        object.color = Qt::white;
        object.strength = initialStrength(kind);
    }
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
    // A copy of the active camera is another camera, not a second active one.
    object.activeCamera = false;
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

// Without the modifiers that name an object that is gone.
void Backend::forgetLostCuts() {
    if (known().cuts())
        for (int row : dropLostCuts(&m_objects))
            changed(row);
}

// Every change ends here (see updateDirty()): the objects that are cut follow
// what cuts them. While something is dragged, a cut that takes long to work
// out is made aside, and shown when it is ready, so the drag stays smooth;
// when it ends the cut is made to where it ended.
void Backend::settleCuts() {
    if (!known().cuts() && !m_anyCuts)
        return;
    if (!m_dragIds.isEmpty() && !m_pendingDrag && m_cutTook > slowCut) {
        m_cutAgain = m_cutting;
        if (!m_cutting)
            cutAside();
        return;
    }
    m_cutAgain = false;
    ++m_cutRound; // One still being made is of no more use.
    m_anyCuts = known().cuts();
    const QVector<int> rows = ::settleCuts(&m_objects, [this](const QString &key) { return rowOf(withKey(key)); });
    if (rows.isEmpty())
        return;
    // What each took is kept with it, as one made before is only looked up.
    m_cutTook = 0;
    for (int row : rows) {
        const SceneObject &object = std::as_const(m_objects)[row];
        evaluatedMesh(object);
        if (object.evaluated)
            m_cutTook += object.evaluated->took;
    }
    tellCut(rows);
}

void Backend::tellCut(const QVector<int> &rows) {
    // As for what is dragged (see tellPlaced()), only these rows of the shown
    // list are made again where nothing else of it can have changed.
    const bool patched = m_shownValid && !m_shownIsStored && m_announcedValid && !m_pendingDrag && !known().animated()
        && m_shown.size() == m_objects.size() && m_announced.size() == m_objects.size();
    if (patched) {
        for (int row : rows)
            for (QVector<SceneObject> *list : {&m_shown, &m_announced}) {
                const SceneObject &stored = std::as_const(m_objects)[row];
                SceneObject &object = (*list)[row];
                object.pieces = stored.pieces;
                object.evaluated = stored.evaluated;
                object.tool = stored.tool;
                object.outlined = stored.tool && stored.visible && !stored.withheld;
                object.visible = stored.visible && !stored.tool && !stored.withheld;
            }
    } else {
        m_shownValid = false;
    }
    const bool announcing = std::exchange(m_announcing, m_announcing || patched);
    tellMany([&] {
        for (int row : rows)
            tell(row);
    });
    m_announcing = announcing;
}

void Backend::cutAside() {
    // Copies of the cut and what cuts them, each an object of the thread's
    // own: an object isn't to be read by two at once.
    QSet<int> ids = known().cut();
    for (int id : known().cut())
        for (const QString &key : cutBy(std::as_const(m_objects)[rowOf(id)]))
            if (const int with = withKey(key); with >= 0)
                ids.insert(with);
    auto work = std::make_shared<QVector<SceneObject>>();
    for (int id : std::as_const(ids))
        work->append(SceneObject(std::as_const(m_objects)[rowOf(id)]));
    m_cutting = true;
    m_cutPool.start([this, work, round = m_cutRound] {
        QElapsedTimer took;
        took.start();
        const QVector<int> rows = ::settleCuts(work.get());
        for (int row : rows)
            evaluatedMesh(work->at(row));
        const qint64 time = took.elapsed();
        QMetaObject::invokeMethod(this, [this, work, rows, round, time] {
            m_cutting = false;
            if (round == m_cutRound && !m_dragIds.isEmpty()) {
                m_cutTook = std::max(time, slowCut + 1);
                QVector<int> changed;
                for (int row : rows) {
                    const SceneObject &made = std::as_const(*work)[row];
                    const int at = rowOf(made.id);
                    if (at < 0)
                        continue;
                    m_objects[at].pieces = made.pieces;
                    m_objects[at].evaluated = made.evaluated;
                    changed << at;
                }
                if (!changed.isEmpty()) {
                    tellCut(changed);
                    syncShown();
                }
            }
            if (std::exchange(m_cutAgain, false))
                settleCuts();
        }, Qt::QueuedConnection);
    });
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

void Backend::setColor(int id, const QColor &color) { setColors({id}, color); }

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
        object.parent = copyOf.value(object.parent, object.parent);
        copiedKeys.insert(std::as_const(m_objects)[rowOf(id)].key, object.key);
        made << object;
        copies << object.id;
        if (id == m_selectedId)
            active = object.id;
    }
    // A copy is cut by the copy of what cuts its original, where there is one.
    for (SceneObject &object : made)
        for (Modifier &modifier : object.modifiers)
            modifier.with = copiedKeys.value(modifier.with, modifier.with);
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

void Backend::setColors(const QList<int> &ids, const QColor &color) {
    // Kept as RGB, so a colour picked as HSL compares equal to the same
    // colour read back from a file.
    const QColor rgb = color.toRgb();
    if (!color.isValid())
        return;
    if (m_pendingDrag)
        finishDrag();
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || objects()[row].color == rgb || made.contains(row))
            continue;
        SceneObject object = m_objects[row];
        if (keyOrRest(&object, Channel::Color, m_frame, colorValue(rgb), [&] { object.color = rgb; }))
            made.insert(row, object);
    }
    if (made.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    putRows(made);
    record(before);
}

void Backend::putRows(const QMap<int, SceneObject> &made) {
    tellMany([&] {
        for (auto it = made.begin(); it != made.end(); ++it) {
            m_objects[it.key()] = it.value();
            changed(it.key());
        }
    });
}

namespace {
// The material with field set to value, held to the field's range, or
// false for a field that isn't one or a value that isn't a number.
bool withField(SurfaceMaterial material, const QString &field, const QVariant &value, SurfaceMaterial *out) {
    if (field == "shading") {
        if (!shadingFromName(value.toString(), &material.shading))
            return false;
    } else {
        bool ok = false;
        const double number = value.toDouble(&ok);
        if (!ok || !std::isfinite(number))
            return false;
        if (field == "metallic")
            material.metallic = float(std::clamp(number, 0.0, 1.0));
        else if (field == "roughness")
            material.roughness = float(std::clamp(number, 0.0, 1.0));
        else if (field == "emission")
            material.emission = float(std::clamp(number, 0.0, double(SurfaceMaterial::maxEmission)));
        else if (field == "transmission")
            material.transmission = float(std::clamp(number, 0.0, 1.0));
        else if (field == "ior")
            material.ior = float(std::clamp(number, double(SurfaceMaterial::minIor), double(SurfaceMaterial::maxIor)));
        else
            return false;
    }
    *out = material;
    return true;
}
} // namespace

void Backend::setMaterial(const QList<int> &ids, const QString &field, double value) {
    applyMaterial(ids, field, value, false);
}

void Backend::setShading(const QList<int> &ids, const QString &shading) { applyMaterial(ids, "shading", shading, false); }

QString Backend::imageFolder() const {
    if (!m_filePath.isEmpty())
        return QFileInfo(m_filePath).absolutePath();
    return m_imageFolder.isEmpty() ? QDir::currentPath() : m_imageFolder;
}

// Each listed mesh's texture changed by edit, as one undo step; none when
// nothing changes.
bool Backend::editTextures(const QList<int> &ids, const std::function<bool(SceneTexture &)> &edit) {
    if (m_pendingDrag)
        finishDrag();
    QList<int> rows;
    QVector<SceneTexture> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || rows.contains(row) || !m_objects[row].hasMesh())
            continue;
        SceneTexture texture = m_objects[row].material.texture;
        if (!edit(texture))
            return false;
        if (texture != m_objects[row].material.texture)
            rows << row, made << texture;
    }
    if (rows.isEmpty())
        return true;
    const Snapshot before = snapshot();
    for (qsizetype i = 0; i < rows.size(); ++i) {
        m_objects[rows[i]].material.texture = made[i];
        changed(rows[i]);
    }
    record(before);
    return true;
}

bool Backend::setTexture(const QList<int> &ids, const QVariant &value) {
    SceneTexture texture;
    if (!value.isNull() && value.isValid()) {
        if (!textureFromJson(QJsonValue::fromVariant(value), &texture))
            return false;
        texture = absoluteTexture(texture, imageFolder());
    }
    return editTextures(ids, [&](SceneTexture &each) {
        each = texture;
        return true;
    });
}

bool Backend::setTextureField(const QList<int> &ids, const QString &field, const QVariant &value) {
    const QString path = value.toString().trimmed();
    if ((field == "image" || field == "normal" || field == "roughness") && !path.isEmpty()
        && !sceneimage::refusal(path).isEmpty())
        return false;
    const QString full = sceneimage::absolute(path, imageFolder());
    bool ok = false;
    const double number = value.toDouble(&ok);
    return editTextures(ids, [&](SceneTexture &texture) {
        if (field == "image") {
            if (path.isEmpty())
                texture = SceneTexture();
            else
                texture.image = full;
            return true;
        }
        // An object with no texture has nothing to change but its image.
        if (!texture.isSet())
            return true;
        if (field == "normal")
            texture.normal = full;
        else if (field == "roughness")
            texture.roughness = full;
        else if (field == "size" && ok && std::isfinite(number))
            texture.size = number <= 0 ? 0 : float(std::clamp(number, double(SceneTexture::minSize), double(SceneTexture::maxSize)));
        else if (field == "rotation" && ok && std::isfinite(number))
            texture.rotation = float(std::clamp(number, -360.0, 360.0));
        else
            return false;
        return true;
    });
}

void Backend::previewMaterial(const QList<int> &ids, const QString &field, double value) {
    applyMaterial(ids, field, value, true);
}

void Backend::commitMaterial() {
    if (m_materialDrag)
        finishDrag();
}

void Backend::cancelMaterial() {
    if (m_materialDrag)
        cancelDrag();
}

// One field of every listed object's material: as a step of its own, or
// as part of a slider's drag, which a transform still open ends first.
void Backend::applyMaterial(const QList<int> &ids, const QString &field, const QVariant &value, bool preview) {
    if (!preview && m_pendingDrag)
        finishDrag();
    Channel channel = Channel::Metallic;
    const bool keyable = field != "shading" && channelFromName(field, &channel);
    // Only an object with a surface has a material: a light or a camera
    // in the selection is passed over.
    QSet<int> present;
    for (int id : ids) {
        const int row = rowOf(id);
        SurfaceMaterial changed;
        if (row >= 0 && m_objects[row].hasMesh() && withField(m_objects[row].material, field, value, &changed))
            present.insert(id);
    }
    if (preview) {
        if (present.isEmpty())
            return;
        beginDrag(present, true, isAnimated(m_objects));
    }
    // A drag held apart is worked out afresh from its start each time, so a
    // value dragged back to where it began keys nothing.
    const QVector<SceneObject> &base = m_pendingDrag ? m_dragStart.objects : m_objects;
    const QVector<SceneObject> start = m_pendingDrag ? shownScene(base, m_frame) : QVector<SceneObject>();
    const QVector<SceneObject> &shown = m_pendingDrag ? start : objects();
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        SurfaceMaterial seen, rest;
        if (row < 0 || made.contains(row) || !present.contains(id) || !withField(shown[row].material, field, value, &seen)
            || seen == shown[row].material)
            continue;
        SceneObject object = base[row];
        withField(object.material, field, value, &rest);
        const float number = field == "metallic" ? seen.metallic : field == "roughness" ? seen.roughness : seen.emission;
        if (keyable ? keyOrRest(&object, channel, m_frame, {number, 0, 0}, [&] { object.material = rest; })
                    : (object.material = rest, true))
            made.insert(row, object);
    }
    if (m_pendingDrag) {
        QVector<SceneObject> scene = base;
        for (auto it = made.begin(); it != made.end(); ++it) {
            scene[it.key()] = it.value();
            for (int id : known().usersOfMaterial(it.value().materialId))
                takeMaterial(&scene[rowOf(id)], it.value());
        }
        if (scene != m_pending) {
            m_pending = scene;
            m_shownValid = false;
            updateDirty();
        }
        return;
    }
    if (!preview) {
        if (made.isEmpty())
            return;
        finishDrag();
    }
    const Snapshot before = preview ? Snapshot() : snapshot();
    putRows(made);
    if (preview)
        updateDirty();
    else
        record(before);
}

// Modifiers.

bool Backend::editModifiers(int id, const std::function<bool(SceneObject &)> &edit) {
    // A drag held apart is stored first, so the object edited is the one shown.
    if (m_pendingDrag)
        finishDrag();
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].hasMesh())
        return false;
    SceneObject changed = m_objects[row];
    if (!edit(changed) || changed.sameContent(m_objects[row]))
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row] = changed;
    this->changed(row);
    record(before);
    return true;
}

int Backend::addModifier(int id, const QString &type) {
    Modifier modifier;
    // A boolean is with another object: addBoolean().
    if (!modifierTypeFromName(type, &modifier.type) || modifier.type == Modifier::Boolean)
        return -1;
    int index = -1;
    editModifiers(id, [&](SceneObject &object) {
        if (object.modifiers.size() >= maxModifiers)
            return false;
        if (modifier.type == Modifier::Array) {
            // One object-width along its own X, as drawn so far, so the
            // copy shows at once, just touching the original.
            const PolyMesh mesh = evaluatedMesh(object);
            float low = 0, high = 0;
            for (qsizetype v = 0; v < mesh.vertices.size(); ++v) {
                const float x = mesh.vertices[v].x();
                low = v ? qMin(low, x) : x;
                high = v ? qMax(high, x) : x;
            }
            const float width = (high - low) * std::abs(object.scale.x());
            modifier.offset = {width > 0 ? float(std::round(double(width) * 1e4) / 1e4) : 1.0f, 0, 0};
        }
        object.modifiers << modifier;
        index = int(object.modifiers.size()) - 1;
        return true;
    });
    return index;
}

void Backend::removeModifier(int id, int index) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size())
            return false;
        object.modifiers.remove(index);
        return true;
    });
}

void Backend::setModifierEnabled(int id, int index, bool enabled) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size())
            return false;
        object.modifiers[index].enabled = enabled;
        return true;
    });
}

void Backend::setMirrorAxes(int id, int index, bool x, bool y, bool z) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Mirror)
            return false;
        Modifier &modifier = object.modifiers[index];
        modifier.axes[0] = x, modifier.axes[1] = y, modifier.axes[2] = z;
        return true;
    });
}

void Backend::setMirrorAxis(int id, int index, int axis, bool on) {
    const int row = rowOf(id);
    if (row < 0 || axis < 0 || axis > 2 || index < 0 || index >= m_objects[row].modifiers.size())
        return;
    const Modifier &modifier = m_objects[row].modifiers[index];
    bool axes[3] = {modifier.axes[0], modifier.axes[1], modifier.axes[2]};
    axes[axis] = on;
    setMirrorAxes(id, index, axes[0], axes[1], axes[2]);
}

void Backend::setArrayCount(int id, int index, int count) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Array)
            return false;
        object.modifiers[index].count = qBound(1, count, maxArrayCount);
        return true;
    });
}

void Backend::setArrayOffset(int id, int index, const QVector3D &offset) {
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(offset[i]))
            return;
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Array)
            return false;
        QVector3D clamped;
        for (int i = 0; i < 3; ++i)
            clamped[i] = qBound(-maxArrayOffset, offset[i], maxArrayOffset);
        object.modifiers[index].offset = clamped;
        return true;
    });
}

void Backend::setSubdivisionLevels(int id, int index, int levels) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Subdivision)
            return false;
        object.modifiers[index].levels = qBound(1, levels, maxSubdivisionLevel);
        return true;
    });
}

bool Backend::canCut(int id, int other) const {
    const int row = rowOf(id), with = rowOf(other);
    return row >= 0 && with >= 0 && m_objects[row].hasMesh() && m_objects[with].hasMesh()
        && !cutsLeadBack(m_objects, m_objects[row].key, m_objects[with].key);
}

int Backend::addBoolean(int id, int other, const QString &how) {
    Modifier modifier;
    modifier.type = Modifier::Boolean;
    if (!booleanFromName(how, &modifier.how) || !canCut(id, other))
        return -1;
    modifier.with = m_objects[rowOf(other)].key;
    int index = -1;
    editModifiers(id, [&](SceneObject &object) {
        if (object.modifiers.size() >= maxModifiers)
            return false;
        object.modifiers << modifier;
        index = int(object.modifiers.size()) - 1;
        return true;
    });
    return index;
}

void Backend::setBooleanHow(int id, int index, const QString &how) {
    editModifiers(id, [&](SceneObject &object) {
        return index >= 0 && index < object.modifiers.size() && object.modifiers[index].type == Modifier::Boolean
            && booleanFromName(how, &object.modifiers[index].how);
    });
}

void Backend::setBooleanWith(int id, int index, int other) {
    if (!canCut(id, other))
        return;
    const QString key = m_objects[rowOf(other)].key;
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Boolean)
            return false;
        object.modifiers[index].with = key;
        return true;
    });
}

void Backend::setBooleanKeep(int id, int index, bool keep) {
    editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || object.modifiers[index].type != Modifier::Boolean)
            return false;
        object.modifiers[index].keep = keep;
        return true;
    });
}

bool Backend::applyModifier(int id, int index) {
    if (m_pendingDrag)
        finishDrag();
    const int row = rowOf(id);
    if (row < 0 || index < 0 || index >= m_objects[row].modifiers.size())
        return false;
    // A boolean that came to nothing has nothing to bake, and would be lost.
    const QVector<ModifierTrouble> troubles = modifierTroubles(m_objects[row]);
    QSet<QString> used;
    for (int i = 0; i <= index; ++i) {
        const Modifier &modifier = std::as_const(m_objects)[row].modifiers[i];
        if (modifier.type != Modifier::Boolean || !modifier.enabled)
            continue;
        if (troubles.value(i) != ModifierTrouble::None)
            return false;
        if (!modifier.keep)
            used.insert(modifier.with);
    }
    const Snapshot before = snapshot();
    const QVector<Snapshot> undone = m_undo;
    if (!bakeModifier(id, index))
        return false;
    // What was there only to make the cuts that are now baked goes with them.
    for (const SceneObject &object : std::as_const(m_objects))
        for (const QString &key : cutBy(object))
            used.remove(key);
    if (used.isEmpty())
        return true;
    for (const QString &key : std::as_const(used))
        remove(withKey(key));
    m_undo = undone;
    record(before);
    return true;
}

bool Backend::bakeModifier(int id, int index) {
    return editModifiers(id, [&](SceneObject &object) {
        if (index < 0 || index >= object.modifiers.size() || !object.modifiers[index].enabled)
            return false;
        // The others that share the mesh have these modifiers themselves, and
        // would show them twice over, so the baked mesh is this object's own.
        if (meshUsers(id) > 1)
            object.meshId = freshId();
        bool smoothed = false;
        object.mesh = applyModifiers(object.mesh, object.modifiers.mid(0, index + 1), object.scale, nullptr, &smoothed, object.pieces);
        object.modifiers.remove(0, index + 1);
        // Auto draws a subdivided mesh smooth (drawnShading()); once baked
        // it is a plain mesh, so it is set smooth to go on looking the same.
        if (smoothed && object.material.shading == Shading::Auto) {
            object.material.shading = Shading::Smooth;
            if (materialUsers(id) > 1)
                object.materialId = freshId();
        }
        return true;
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
    const qsizetype steps = m_undo.size();
    if (Collections all = m_collections; m_anyWithheld) {
        for (Collection &collection : all)
            collection.visible = true;
        setCollections(all);
        rows.removeIf([&](int row) { return objects()[row].inWindow(); });
    }
    const bool shownAny = m_undo.size() > steps;
    if (!rows.isEmpty())
        setVisibility(rows, true);
    if (shownAny && m_undo.size() > steps + 1)
        m_undo.removeLast();
}

void Backend::setTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    finishDrag();
    // With nothing to carry and no key to set, only this object is touched.
    if (!known().animated() && known().childrenOf(id).isEmpty()) {
        SceneObject object = m_objects[row];
        object.position = position;
        object.rotation = rotation;
        // Scale means nothing to a light or a camera, which keeps its own.
        if (object.hasMesh())
            object.scale = scale;
        if (object == m_objects[row])
            return;
        const Snapshot before = snapshot();
        putRows({{row, object}});
        record(before);
        return;
    }
    const QVector<SceneObject> scene = placeObjects(m_objects, {{id, position, rotation, scale}}, m_frame, true);
    if (scene == m_objects)
        return;
    // The snapshot shares the list until it is written to, so the objects
    // are only taken for writing after it, which gives the list its own copy.
    const Snapshot before = snapshot();
    writeScene(scene, {row});
    record(before);
}

// Stores every object of `scene` (the stored list with some objects
// changed) that differs, the rows in firstRows first and then the rest in
// list order, each told of as changed. Whether any differed.
bool Backend::writeScene(const QVector<SceneObject> &scene, const QList<int> &firstRows) {
    bool any = false;
    auto write = [&](int row) {
        if (row < 0 || row >= count() || row >= scene.size() || m_objects[row] == scene[row])
            return;
        m_objects[row] = scene[row];
        changed(row);
        any = true;
    };
    tellMany([&] {
        const QSet<int> written(firstRows.cbegin(), firstRows.cend());
        for (int row : firstRows)
            write(row);
        for (int row = 0; row < count(); ++row)
            if (!written.contains(row))
                write(row);
    });
    return any;
}

int Backend::parentOf(int id) const {
    const int row = rowOf(id);
    return row >= 0 && rowOf(m_objects[row].parent) >= 0 ? m_objects[row].parent : -1;
}

QSet<int> Backend::descendantsOf(const QSet<int> &ids) const {
    QSet<int> found;
    // Each pass adds the children of what was found; a scene is small, and
    // links never loop, so this ends after as many passes as the deepest
    // chain is long.
    QSet<int> frontier = ids;
    while (!frontier.isEmpty()) {
        QSet<int> next;
        for (int parent : std::as_const(frontier))
            for (int child : known().childrenOf(parent))
                if (!found.contains(child) && !ids.contains(child))
                    next.insert(child);
        found += next;
        frontier = next;
    }
    return found;
}

// Whether linking child to parent would make a loop: the parent is the
// child, or the child is one of the parent's ancestors.
bool Backend::wouldLoop(int child, int parent) const {
    for (int up = parent; up > 0; up = parentOf(up))
        if (up == child)
            return true;
    return false;
}

bool Backend::setParent(const QList<int> &children, int parent) {
    if (rowOf(parent) < 0)
        return false;
    QList<int> rows;
    for (int id : children) {
        const int row = rowOf(id);
        if (row < 0)
            continue;
        if (wouldLoop(id, parent))
            return false;
        if (m_objects[row].parent != parent && !rows.contains(row))
            rows << row;
    }
    if (rows.isEmpty())
        return true;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row].parent = parent;
        changed(row);
    }
    record(before);
    return true;
}

void Backend::clearParent(const QList<int> &ids) {
    QList<int> rows;
    for (int id : ids)
        if (const int row = rowOf(id); row >= 0 && m_objects[row].parent != 0 && !rows.contains(row))
            rows << row;
    if (rows.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    for (int row : std::as_const(rows)) {
        m_objects[row].parent = 0;
        changed(row);
    }
    record(before);
}

bool Backend::parentSelectedToActive() {
    QList<int> children = selectedIds();
    children.removeAll(m_selectedId);
    if (m_selectedId < 0 || children.isEmpty()) {
        setParentNotice(ParentNotice::NeedsTwo);
        return false;
    }
    const QString name = m_objects[rowOf(m_selectedId)].name;
    if (!setParent(children, m_selectedId)) {
        setParentNotice(ParentNotice::Loop, 0, name);
        return false;
    }
    // Set after the step, which clears the notice before it.
    setParentNotice(ParentNotice::Parented, int(children.size()), name);
    return true;
}

void Backend::clearSelectedParents() {
    int linked = 0;
    for (const SceneObject &object : std::as_const(m_objects))
        if (m_selected.contains(object.id) && object.parent != 0)
            ++linked;
    if (linked == 0)
        return;
    clearParent(selectedIds());
    setParentNotice(ParentNotice::Cleared, linked);
}

void Backend::previewTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale) {
    previewTransforms({{id, position, rotation, scale}});
}

void Backend::previewTransforms(const QVector<ObjectPlacement> &placements) {
    QSet<int> ids;
    for (const ObjectPlacement &placement : placements)
        if (rowOf(placement.id) >= 0)
            ids.insert(placement.id);
    if (ids.isEmpty())
        return;
    // The drag holds what the placements carry too, the same set on every
    // preview of one drag, so cancelling it puts the descendants back with
    // their ancestors. In an animated scene it is held apart until it is
    // committed.
    const QSet<int> carriedIds = descendantsOf(ids);
    beginDrag(ids + carriedIds, false, isAnimated(m_objects));
    // With nothing carried and nothing keyed only the placed ones change, and
    // the rest of the scene needn't be looked at.
    if (!m_pendingDrag && carriedIds.isEmpty() && m_dragStart.objects.size() == count()) {
        QVector<int> moved;
        const QVector<SceneObject> &start = m_dragStart.objects;
        tellMany([&] {
            for (const ObjectPlacement &placement : placements) {
                const int row = rowOf(placement.id);
                if (row < 0)
                    continue;
                const SceneObject &from = start[row], &now = std::as_const(m_objects)[row];
                const QVector3D scale = from.hasMesh() ? placement.scale : from.scale;
                if (now.position == placement.position && now.rotation == placement.rotation && now.scale == scale)
                    continue;
                SceneObject &object = m_objects[row];
                object.position = placement.position;
                object.rotation = placement.rotation;
                object.scale = scale;
                moved << row;
            }
            tellPlaced(moved);
        });
        if (!moved.isEmpty())
            updateDirty();
        return;
    }
    // Each preview is worked out afresh from where the drag started.
    const QVector<SceneObject> scene = placeObjects(m_dragStart.objects, placements, m_frame, false);
    if (m_pendingDrag) {
        if (scene != m_pending) {
            m_pending = scene;
            m_shownValid = false;
            updateDirty();
        }
        return;
    }
    QList<int> placedRows;
    for (const ObjectPlacement &placement : placements)
        if (const int row = rowOf(placement.id); row >= 0)
            placedRows << row;
    if (writeScene(scene, placedRows))
        updateDirty();
}

void Backend::commitTransform(int id) {
    if (m_dragIds.contains(id))
        finishDrag();
}

void Backend::cancelTransform(int id) {
    if (m_dragIds.contains(id))
        cancelDrag();
}

void Backend::commitTransforms() { finishDrag(); }

void Backend::cancelTransforms() { cancelDrag(); }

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
    if (active != before)
        emit selectedChanged();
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
    m_undo << snapshot();
    const Snapshot target = m_redo.takeLast();
    restore(target);
    followChange();
    emit undoChanged();
    updateDirty();
}

void Backend::exportOnly(const QSet<int> &ids) {
    for (SceneObject &object : m_objects) {
        object.wanted = ids.contains(object.id);
        // Asked for by name, it is wanted for itself.
        object.tool = false;
    }
    m_shownValid = false;
}

bool Backend::exportObj(const QString &path) {
    const QString name = QFileInfo(path).fileName();
    // A scene whose file has gone has nothing left to overwrite.
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath(); !scene.isEmpty()) {
        for (const QString &target : {path, mtlPathFor(path)}) {
            if (QFileInfo(target).canonicalFilePath() == scene) {
                setError(SceneError::ExportOverScene, {fileName()});
                return false;
            }
        }
    }
    QString detail;
    if (!writeObj(meshObjects(m_objects), path, &detail)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}

bool Backend::exportGltf(const QString &path) {
    // Given the whole scene and its timing, which an animated export needs
    // (see writeSceneGlb()); exportWith() writes the objects with a mesh.
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::ExportOverScene, {fileName()});
        return false;
    }
    QString detail;
    if (!writeSceneGlb(m_objects, m_timing, path, &detail)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}
bool Backend::exportStl(const QString &path) { return exportWith(path, writeStl); }

// One file written by a writer that takes the whole scene, never over the
// scene's own file.
bool Backend::exportWith(const QString &path, SceneWriter write) {
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::ExportOverScene, {fileName()});
        return false;
    }
    QString detail;
    if (!write(meshObjects(m_objects), path, &detail)) {
        setError(SceneError::ExportFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}

bool Backend::importModel(const QString &path) { return applyImport(readModel(path)); }

// Reads the file on a thread of its own, so a large one doesn't stop the
// window, and adds what it read once it is done.
void Backend::startImport(const QString &path) {
    setNotice(0, {});
    m_importing = true;
    emit importingChanged();
    auto result = std::make_shared<ObjImport>();
    QThread *thread = QThread::create([path, result] { *result = readModel(path); });
    // Closing the window quits the event loop; the app stays up, windowless,
    // until the thread is done, rather than ending with it still running.
    auto locker = std::make_shared<QEventLoopLocker>();
    connect(thread, &QThread::finished, this, [this, result, locker]() mutable {
        const bool ok = applyImport(*result);
        m_importing = false;
        emit importingChanged();
        emit finished("import", ok);
        locker.reset();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

bool Backend::applyImport(const ObjImport &result) {
    if (!result.ok()) {
        setError(result.error.kind, result.error.args);
        return false;
    }
    addObjects(result.objects);
    clearError();
    // Set once the objects are in, as the step they make clears it.
    setNotice(result.droppedFaces, result.file);
    m_leftOut = result.leftOut;
    if (!m_leftOut.isEmpty() && result.droppedFaces == 0)
        setFileNotice(FileNotice::LeftOut);
    return true;
}

// Objects from elsewhere, added at the end as one step, the last selected.
void Backend::addObjects(QVector<SceneObject> objects) {
    if (objects.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    // Each is an object of its own: what is added is never linked.
    for (SceneObject &object : objects) {
        object.id = m_nextId++;
        object.parent = 0;
    }
    insert(count(), objects);
    emit countChanged();
    record(before);
    select(objects.last().id);
}

// Where a dialog starts: beside the scene, or in Documents for a new one.
QString Backend::dialogFolder() const {
    if (!m_filePath.isEmpty())
        return QFileInfo(m_filePath).absolutePath();
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return QDir(documents).exists() ? documents : QDir::homePath();
}

void Backend::chooseOpen() { choose("open"); }
void Backend::chooseSaveAs() { choose("save"); }
void Backend::chooseExportObj() { m_exportFormat = "obj", choose("export"); }
void Backend::chooseExportGltf() { m_exportFormat = "glb", choose("export"); }
void Backend::chooseExportStl() { m_exportFormat = "stl", choose("export"); }

void Backend::chooseTextureImage(const QString &field) {
    m_textureField = field;
    m_textureIds = selectedIds();
    choose("texture");
}

void Backend::chooseImportObj() {
    // The window waits on an import, so this is only a guard: a second
    // would land its objects in the middle of the first's.
    // The running one finishes for both, so the window's wait ends once.
    if (m_importing) {
        setError(SceneError::ImportBusy);
        return;
    }
    choose("import");
}

void Backend::choose(const QString &action) {
    // A new dialog replaces one still open, which then never answers, so its
    // action finishes here.
    if (!m_pendingAction.isEmpty())
        emit finished(std::exchange(m_pendingAction, QString()), false);
    if (!m_picker) {
        setError(SceneError::NoDialog);
        emit finished(action, false);
        return;
    }
    // Set before asking: a picker that can't ask answers at once.
    m_pendingAction = action;
    const QString base = m_filePath.isEmpty() ? tr("Untitled") : QFileInfo(m_filePath).completeBaseName();
    if (action == "open")
        m_picker->openScene(dialogFolder());
    else if (action == "save")
        m_picker->saveScene(m_filePath.isEmpty() ? QDir(dialogFolder()).filePath(base + ".omablend") : m_filePath);
    else if (action == "import")
        m_picker->importModel(dialogFolder());
    else if (action == "render")
        m_picker->saveRender(QDir(dialogFolder()).filePath(base + ".png"));
    else if (action == "environment")
        m_picker->openEnvironmentImage(m_render.environment.image.isEmpty()
                                           ? dialogFolder()
                                           : QFileInfo(m_render.environment.image).absolutePath());
    else if (action == "texture")
        m_picker->openImage(dialogFolder());
    else if (m_exportFormat == "glb")
        m_picker->exportGltf(QDir(dialogFolder()).filePath(base + ".glb"));
    else if (m_exportFormat == "stl")
        m_picker->exportStl(QDir(dialogFolder()).filePath(base + ".stl"));
    else
        m_picker->exportObj(QDir(dialogFolder()).filePath(base + ".obj"));
}

void Backend::chosen(const QUrl &url) {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    QString path = url.toLocalFile();
    // A name typed without an extension gets the one the dialog was for,
    // unless that would land on a file the dialog never asked about.
    const QString extension = action == "save" ? ".omablend"
        : action == "export"                   ? "." + m_exportFormat
        : action == "render"                   ? QStringLiteral(".png")
                                               : QString();
    if (!path.isEmpty() && !extension.isEmpty() && QFileInfo(path).suffix().isEmpty()
        && !QFileInfo::exists(path + extension))
        path += extension;
    bool ok = false;
    if (path.isEmpty())
        setError(SceneError::DialogFailed, {url.toString()});
    else if (action == "open")
        ok = open(path);
    else if (action == "save")
        ok = saveAs(path);
    else if (action == "import")
        return startImport(path); // Finishes once the file is read.
    else if (action == "render")
        return startSaveRender(path); // Finishes once the file is written.
    else if (action == "environment")
        ok = true, setEnvironment({{"kind", "image"}, {"image", path}});
    else if (action == "texture")
        ok = setTextureField(m_textureIds, m_textureField, path);
    else if (m_exportFormat == "glb")
        ok = exportGltf(path);
    else if (m_exportFormat == "stl")
        ok = exportStl(path);
    else
        ok = exportObj(path);
    emit finished(action, ok);
}

void Backend::canceled() {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    if (action == "render")
        m_renderImage = {};
    clearError();
    emit finished(action, false);
}

void Backend::dialogFailed(const QString &detail) {
    const QString action = std::exchange(m_pendingAction, QString());
    if (action.isEmpty())
        return;
    if (action == "render")
        m_renderImage = {};
    if (detail.isEmpty())
        setError(SceneError::NoDialog);
    else
        setError(SceneError::DialogFailed, {detail});
    emit finished(action, false);
}

// Edit mode.

QString Backend::elementMode() const {
    switch (m_elementMode) {
    case VertexMode: return "vertex";
    case EdgeMode: return "edge";
    case FaceMode: return "face";
    }
    return {};
}

// As shown, so it is placed where it is drawn; its mesh is the stored one.
const SceneObject *Backend::editObject() const {
    const int row = rowOf(editId());
    return row < 0 ? nullptr : &objects()[row];
}

// The edited object as stored, for its mesh: read the moment it changes,
// before anyone has heard of the change.
const SceneObject *Backend::editedStored() const {
    const int row = rowOf(editId());
    return row < 0 ? nullptr : &m_objects[row];
}

QSet<int> Backend::coveredVertices() const {
    const SceneObject *object = editedStored();
    if (!object)
        return {};
    switch (m_elementMode) {
    case VertexMode: return m_elements.vertices;
    case EdgeMode: return verticesOf(m_elements.edges);
    case FaceMode: return verticesOf(object->mesh, m_elements.faces);
    }
    return {};
}

QSet<MeshEdge> Backend::coveredEdges() const {
    const SceneObject *object = editedStored();
    if (!object)
        return {};
    switch (m_elementMode) {
    case VertexMode: return edgesWithin(object->mesh, m_elements.vertices);
    case EdgeMode: return m_elements.edges;
    case FaceMode: return edgesOf(object->mesh, m_elements.faces);
    }
    return {};
}

QSet<int> Backend::coveredFaces() const {
    const SceneObject *object = editedStored();
    if (!object)
        return {};
    switch (m_elementMode) {
    case VertexMode: return facesWithin(object->mesh, m_elements.vertices);
    case EdgeMode: return facesWithin(object->mesh, m_elements.edges);
    case FaceMode: return m_elements.faces;
    }
    return {};
}

QVariantMap Backend::editCounts() const {
    const SceneObject *object = editedStored();
    if (!object)
        return {};
    return {{"vertices", int(object->mesh.vertices.size())},
            {"edges", int(meshEdges(object->mesh).size())},
            {"faces", int(object->mesh.faces.size())},
            {"selectedVertices", int(coveredVertices().size())},
            {"selectedEdges", int(coveredEdges().size())},
            {"selectedFaces", int(coveredFaces().size())}};
}

// Keeps only elements the edited mesh still has, after anything that may
// have changed it, and tells the window the counts may have moved.
void Backend::checkElements() {
    trimElements();
    emit elementsChanged();
}

void Backend::trimElements() {
    const SceneObject *object = editedStored();
    if (!object) {
        m_elements = {};
    } else {
        const int vertices = int(object->mesh.vertices.size()), faces = int(object->mesh.faces.size());
        m_elements.vertices.removeIf([&](int v) { return v >= vertices; });
        m_elements.faces.removeIf([&](int f) { return f >= faces; });
        if (!m_elements.edges.isEmpty()) {
            const QVector<MeshEdge> all = meshEdges(object->mesh);
            m_elements.edges.removeIf([&](const MeshEdge &edge) {
                return !std::binary_search(all.cbegin(), all.cend(), edge, [](const MeshEdge &x, const MeshEdge &y) {
                    return x.a != y.a ? x.a < y.a : x.b < y.b;
                });
            });
        }
    }
}

// Edit mode ends with its object, or when an undo hides it.
void Backend::leaveEditIfGone() {
    const int row = rowOf(m_selectedId);
    if (m_editing && (row < 0 || !objects()[row].inWindow()))
        setEditing(false);
}

void Backend::setEditing(bool editing) {
    // A hidden mesh can't be seen to be edited, and a light or a camera has
    // none.
    if (editing && (rowOf(m_selectedId) < 0 || !objects()[rowOf(m_selectedId)].inWindow()
                    || !m_objects[rowOf(m_selectedId)].hasMesh()))
        editing = false;
    if (editing == m_editing)
        return;
    // Playback would move the mesh being edited along under the pointer.
    if (editing)
        setPlaying(false);
    // A drag belongs to the mode it began in, and one cut short by leaving
    // that mode is taken back rather than kept half done.
    cancelDrag();
    m_editing = editing;
    m_elements = {};
    emit editingChanged();
    emit elementsChanged();
}

void Backend::setElementMode(const QString &mode) {
    const ElementMode to = mode == "edge" ? EdgeMode : mode == "face" ? FaceMode : mode == "vertex" ? VertexMode : m_elementMode;
    if (to == m_elementMode)
        return;
    // What was selected carries over as what it covers: faces become their
    // edges and vertices, and vertices the edges and faces they close.
    ElementSelection converted;
    if (to == VertexMode)
        converted.vertices = coveredVertices();
    else if (to == EdgeMode)
        converted.edges = coveredEdges();
    else
        converted.faces = coveredFaces();
    m_elementMode = to;
    m_elements = converted;
    emit elementModeChanged();
    emit elementsChanged();
}

void Backend::setElements(const ElementSelection &elements) {
    m_elements = {};
    if (m_elementMode == VertexMode)
        m_elements.vertices = elements.vertices;
    else if (m_elementMode == EdgeMode)
        m_elements.edges = elements.edges;
    else
        m_elements.faces = elements.faces;
    checkElements();
}

void Backend::selectElement(int index, bool toggle) {
    const SceneObject *object = editedStored();
    if (!object)
        return;
    auto flip = [toggle](auto &set, const auto &element) {
        if (!toggle)
            set = {element};
        else if (set.contains(element))
            set.remove(element);
        else
            set.insert(element);
    };
    if (index < 0) {
        if (!toggle && !m_elements.isEmpty()) {
            m_elements = {};
            emit elementsChanged();
        }
        return;
    }
    if (m_elementMode == VertexMode && index < object->mesh.vertices.size()) {
        flip(m_elements.vertices, index);
    } else if (m_elementMode == FaceMode && index < object->mesh.faces.size()) {
        flip(m_elements.faces, index);
    } else if (m_elementMode == EdgeMode) {
        const QVector<MeshEdge> edges = meshEdges(object->mesh);
        if (index >= edges.size())
            return;
        flip(m_elements.edges, edges[index]);
    } else {
        return;
    }
    emit elementsChanged();
}

void Backend::selectAllElements() {
    const SceneObject *object = editedStored();
    if (!object)
        return;
    ElementSelection all;
    if (m_elementMode == VertexMode) {
        for (int v = 0; v < object->mesh.vertices.size(); ++v)
            all.vertices.insert(v);
    } else if (m_elementMode == EdgeMode) {
        const QVector<MeshEdge> edges = meshEdges(object->mesh);
        all.edges = QSet<MeshEdge>(edges.cbegin(), edges.cend());
    } else {
        for (int f = 0; f < object->mesh.faces.size(); ++f)
            all.faces.insert(f);
    }
    m_elements = all;
    emit elementsChanged();
}

void Backend::clearElements() {
    if (m_elements.isEmpty())
        return;
    m_elements = {};
    emit elementsChanged();
}

// A finished change to the edited mesh, as one step, with the selection it
// leaves.
void Backend::setEditedMesh(const PolyMesh &mesh, const ElementSelection &elements) {
    const int row = rowOf(editId());
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].mesh = mesh;
    m_elements = elements;
    changed(row);
    record(before);
}

bool Backend::deleteElements() {
    const SceneObject *object = editedStored();
    if (!object || m_elements.isEmpty())
        return false;
    PolyMesh mesh;
    if (m_elementMode == VertexMode)
        mesh = deleteVertices(object->mesh, m_elements.vertices);
    else if (m_elementMode == EdgeMode)
        mesh = deleteEdges(object->mesh, m_elements.edges);
    else
        mesh = deleteFaces(object->mesh, m_elements.faces);
    if (mesh == object->mesh) {
        clearElements();
        return false;
    }
    setEditedMesh(mesh, {});
    return true;
}

bool Backend::subdivideElements() {
    const SceneObject *object = editedStored();
    const QSet<int> faces = coveredFaces();
    if (!object || faces.isEmpty())
        return false;
    QSet<int> made;
    const PolyMesh mesh = subdivideFaces(object->mesh, faces, &made);
    ElementSelection elements;
    if (m_elementMode == VertexMode)
        elements.vertices = verticesOf(mesh, made);
    else if (m_elementMode == EdgeMode)
        elements.edges = edgesOf(mesh, made);
    else
        elements.faces = made;
    setEditedMesh(mesh, elements);
    return true;
}

bool Backend::toggleSeams() {
    const SceneObject *object = editedStored();
    const QSet<MeshEdge> chosen = coveredEdges();
    if (!object || chosen.isEmpty())
        return false;
    PolyMesh mesh = object->mesh;
    const QVector<MeshEdge> edges = meshEdges(mesh);
    Attribute seams{seamName, AttributeOn::Edge, AttributeType::Flag, QVector<float>(edges.size(), 0)};
    if (const Attribute *old = attributeNamed(mesh, seamName); old && old->isLike(seams))
        seams.values = old->values;
    const bool mark = std::any_of(chosen.cbegin(), chosen.cend(), [&](const MeshEdge &edge) { return seams.values[edgeNumber(edges, edge)] == 0; });
    for (const MeshEdge &edge : chosen)
        seams.values[edgeNumber(edges, edge)] = mark ? 1 : 0;
    mesh.attributes.removeIf([](const Attribute &old) { return old.name == seamName; });
    if (seams.values.contains(1.0f))
        mesh.attributes << seams;
    setEditedMesh(mesh, m_elements);
    return true;
}

bool Backend::unwrap() {
    const SceneObject *object = editedStored();
    if (!object)
        return false;
    const Unwrapped result = unwrappedAtScale(*object);
    if (!result.ok() || result.mesh == object->mesh)
        return false;
    setEditedMesh(result.mesh, m_elements);
    return true;
}

bool Backend::extrude(QVector3D *normal) {
    const SceneObject *object = editedStored();
    if (!object)
        return false;
    Extrusion extrusion;
    const QSet<int> faces = coveredFaces();
    if (!faces.isEmpty()) {
        extrusion = extrudeFaces(object->mesh, faces);
    } else if (const QSet<MeshEdge> edges = coveredEdges(); !edges.isEmpty()) {
        extrusion = extrudeEdges(object->mesh, edges);
        if (extrusion.edges.isEmpty())
            return false;
    } else {
        return false;
    }
    const int id = object->id;
    beginDrag({id});
    ElementSelection elements;
    if (m_elementMode == VertexMode)
        elements.vertices = extrusion.vertices;
    else if (m_elementMode == EdgeMode)
        elements.edges = extrusion.faces.isEmpty() ? extrusion.edges : edgesOf(extrusion.mesh, extrusion.faces);
    else
        elements.faces = extrusion.faces;
    const int row = rowOf(id);
    m_objects[row].mesh = extrusion.mesh;
    m_elements = elements;
    changed(row);
    updateDirty();
    if (normal)
        *normal = extrusion.normal;
    return true;
}

void Backend::previewMesh(int id, const PolyMesh &mesh) {
    const int row = rowOf(id);
    if (row < 0)
        return;
    beginDrag({id});
    if (m_objects[row].mesh == mesh)
        return;
    m_objects[row].mesh = mesh;
    changed(row);
    updateDirty();
}

// Lights, cameras and rendering.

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

QVariantMap Backend::shadowFit() const {
    if (!m_shadowFitValid) {
        const ShadowFit fit = fitShadows(objects(), &m_meshBoxes);
        QVariantMap lamps;
        for (auto it = fit.lamps.cbegin(); it != fit.lamps.cend(); ++it)
            lamps.insert(QString::number(it.key()), it.value());
        m_shadowFit = {{"scale", fit.scale}, {"sun", fit.sun}, {"lamps", lamps}};
        m_shadowFitValid = true;
    }
    return m_shadowFit;
}

// Called once rows have come or gone. The active camera may be another by it,
// which is said of its row, and whoever is still to hear of the rows would
// take that for a row they don't know.
void Backend::settleStage() {
    if (std::exchange(m_restage, false))
        updateStage();
}

void Backend::updateStage() {
    m_stageStale = m_batch;
    if (m_batch)
        return;
    Stage stage;
    int first = -1, marked = -1;
    // A light hidden at this frame lights nothing at it.
    for (const SceneObject &object : objects()) {
        if (object.isLight() && object.visible)
            ++stage.lights;
        if (object.isCamera()) {
            ++stage.cameras;
            if (first < 0)
                first = object.id;
            if (object.activeCamera && marked < 0)
                marked = object.id;
        }
    }
    stage.activeCamera = marked >= 0 ? marked : first;
    const int before = m_stage.activeCamera;
    m_stage.activeCamera = stage.activeCamera;
    stage.activeCameraMap = get(stage.activeCamera);
    m_stage.activeCamera = before;
    if (stage == m_stage)
        return;
    m_stage = stage;
    // The cameras' rows say which is active; a change of it repaints both.
    if (before != stage.activeCamera) {
        for (int id : {before, stage.activeCamera})
            if (const int row = rowOf(id); row >= 0)
                emit dataChanged(index(row), index(row), {ActiveCameraRole});
        if (m_selectedId == before || m_selectedId == stage.activeCamera)
            emit selectedChanged();
    }
    emit stageChanged();
}

// One setting applied to every listed object it means something to, as one
// step. edit() changes the object and says whether it did.
void Backend::editObjects(const QList<int> &ids, double value, ObjectEdit edit) {
    if (!std::isfinite(value))
        return;
    if (m_pendingDrag)
        finishDrag();
    QMap<int, SceneObject> made;
    for (int id : ids) {
        const int row = rowOf(id);
        if (row < 0 || made.contains(row))
            continue;
        SceneObject object = m_objects[row];
        if (edit(object, objects()[row], value, m_frame))
            made.insert(row, object);
    }
    if (made.isEmpty())
        return;
    finishDrag();
    const Snapshot before = snapshot();
    putRows(made);
    record(before);
}

void Backend::setStrength(const QList<int> &ids, double strength) {
    editObjects(ids, strength, [](SceneObject &object, const SceneObject &shown, double value, int frame) {
        const float clamped = qBound(0.0f, float(value), maxStrength);
        if (!object.isLight() || shown.strength == clamped)
            return false;
        return keyOrRest(&object, Channel::Strength, frame, {clamped, 0, 0}, [&] { object.strength = clamped; });
    });
}

void Backend::setSpotAngle(const QList<int> &ids, double degrees) {
    editObjects(ids, degrees, [](SceneObject &object, const SceneObject &, double value, int) {
        const float clamped = qBound(minSpotAngle, float(value), maxSpotAngle);
        if (object.kind != "spot" || object.spotAngle == clamped)
            return false;
        object.spotAngle = clamped;
        return true;
    });
}

void Backend::setCastsShadow(const QList<int> &ids, bool casts) {
    editObjects(ids, casts ? 1 : 0, [](SceneObject &object, const SceneObject &, double value, int) {
        if (!object.isLight() || object.castsShadow == (value != 0))
            return false;
        object.castsShadow = value != 0;
        return true;
    });
}

void Backend::setFieldOfView(const QList<int> &ids, double degrees) {
    editObjects(ids, degrees, [](SceneObject &object, const SceneObject &shown, double value, int frame) {
        const float clamped = qBound(minFieldOfView, float(value), maxFieldOfView);
        if (!object.isCamera() || shown.fieldOfView == clamped)
            return false;
        return keyOrRest(&object, Channel::FieldOfView, frame, {clamped, 0, 0}, [&] { object.fieldOfView = clamped; });
    });
}

bool Backend::lookThroughCamera() {
    if (m_stage.activeCamera < 0) {
        setError(SceneError::NoCamera);
        return false;
    }
    if (m_error.kind == SceneError::NoCamera)
        clearError();
    return true;
}

void Backend::setActiveCamera(int id) {
    if (m_stageStale) {
        m_batch = false;
        updateStage();
        m_batch = true;
    }
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].isCamera() || (m_stage.activeCamera == id && m_objects[row].activeCamera))
        return;
    finishDrag();
    const Snapshot before = snapshot();
    // One camera carries the mark; the rest lose it.
    for (int r = 0; r < count(); ++r) {
        SceneObject &object = m_objects[r];
        const bool active = object.id == id;
        if (object.isCamera() && object.activeCamera != active) {
            object.activeCamera = active;
            changed(r);
        }
    }
    record(before);
}

int Backend::placeCamera(const QVector3D &position, const QVector3D &rotation) {
    const int id = m_stage.activeCamera;
    if (id < 0) {
        finishDrag();
        const Snapshot before = snapshot();
        SceneObject object;
        object.id = m_nextId++;
        object.kind = cameraKind;
        object.name = freshName(cameraKind);
        object.position = position;
        object.rotation = rotation;
        object.color = Qt::white;
        insert(count(), object);
        emit countChanged();
        record(before);
        select(object.id);
        return object.id;
    }
    const QVector3D scale = objects()[rowOf(id)].scale;
    setTransform(id, position, rotation, scale);
    return id;
}

void Backend::restoreRender(const RenderSettings &render) {
    if (render == m_render)
        return;
    m_render = render;
    emit renderSettingsChanged();
}

void Backend::setRenderSettings(const RenderSettings &settings) {
    RenderSettings next = settings;
    next.width = qBound(RenderSettings::minSize, next.width, RenderSettings::maxSize);
    next.height = qBound(RenderSettings::minSize, next.height, RenderSettings::maxSize);
    // Opaque RGB, as the file writes it, so it compares equal read back:
    // see-through is the transparent setting's.
    next.background = next.background.isValid() ? next.background.toRgb() : m_render.background;
    next.background.setAlpha(255);
    if (next == m_render)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    restoreRender(next);
    record(before);
}

QVariantMap Backend::environmentMap() const {
    const Environment &e = m_render.environment;
    return {{"kind", e.kind},          {"image", e.image},         {"strength", e.strength},
            {"rotation", e.rotation},  {"visible", e.visible},     {"sunHeight", e.sunHeight},
            {"imageName", QFileInfo(e.image).fileName()}};
}

void Backend::setEnvironment(const QVariantMap &changes) {
    RenderSettings next = m_render;
    Environment &e = next.environment;
    if (changes.contains("kind") && EnvironmentFile::kinds().contains(changes.value("kind").toString()))
        e.kind = changes.value("kind").toString();
    if (changes.contains("image")) {
        const QString image = changes.value("image").toString();
        if (EnvironmentFile::isLocalPath(image))
            e.image = EnvironmentFile::resolve(image, m_filePath.isEmpty() ? QString() : QFileInfo(m_filePath).absolutePath());
    }
    auto number = [&](const char *key, double low, double high, double *to) {
        bool ok = false;
        const double value = changes.value(key).toDouble(&ok);
        if (changes.contains(key) && ok && std::isfinite(value))
            *to = std::clamp(value, low, high);
    };
    number("strength", 0, Environment::maxStrength, &e.strength);
    number("rotation", -Environment::maxRotation, Environment::maxRotation, &e.rotation);
    number("sunHeight", 0, 90, &e.sunHeight);
    if (changes.contains("visible"))
        e.visible = changes.value("visible").toBool();
    // An image environment with no image yet stays as it was until one is
    // chosen.
    if (e.isImage() && e.image.isEmpty())
        return;
    setRenderSettings(next);
}

void Backend::chooseEnvironmentImage() { choose("environment"); }

void Backend::setRenderSize(int width, int height) {
    RenderSettings next = m_render;
    next.width = width;
    next.height = height;
    setRenderSettings(next);
}

void Backend::setRenderBackground(const QColor &color) {
    if (!color.isValid())
        return;
    RenderSettings next = m_render;
    next.background = color;
    setRenderSettings(next);
}

void Backend::setRenderTransparent(bool transparent) {
    RenderSettings next = m_render;
    next.transparent = transparent;
    setRenderSettings(next);
}

bool Backend::startRender(bool gpu) {
    // No camera is said first: it is the one the user can do something
    // about on any machine.
    if (m_stage.activeCamera < 0) {
        setError(SceneError::NoCamera);
        return false;
    }
    if (!gpu) {
        setError(SceneError::RenderNeedsGpu);
        return false;
    }
    if (m_savingRender) {
        setError(SceneError::RenderBusy);
        return false;
    }
    clearError();
    return true;
}

// A variant, as QML passes a grab's image, or null when the grab failed.
void Backend::chooseSaveRender(const QVariant &rendered) {
    const QImage image = rendered.value<QImage>();
    if (image.isNull()) {
        setError(SceneError::RenderFailed);
        emit finished("render", false);
        return;
    }
    // The render is the size the scene asks for, whatever the display's
    // scale made of the grab: a fractional scale rounds, and can come back
    // a pixel or a whole factor off.
    const QSize wanted(m_render.width, m_render.height);
    m_renderImage = image.size() == wanted ? image
                                           : image.scaled(wanted, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    m_renderImage.setDevicePixelRatio(1);
    choose("render");
}

namespace {
// The PNG's bytes, or empty.
QByteArray pngBytes(const QImage &image) {
    QByteArray data;
    QBuffer buffer(&data);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, "png");
    return writer.write(image) ? data : QByteArray();
}

// Written beside the file and renamed over it, as a scene is.
bool writeFile(const QString &path, const QByteArray &data, QString *detail) {
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        *detail = file.errorString();
        return false;
    }
    return true;
}
} // namespace

bool Backend::saveRender(const QImage &image, const QString &path) {
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::RenderOverScene, {fileName()});
        return false;
    }
    const QByteArray data = image.isNull() ? QByteArray() : pngBytes(image);
    QString detail;
    if (data.isEmpty()) {
        setError(SceneError::RenderFailed);
        return false;
    }
    if (!writeFile(path, data, &detail)) {
        setError(SceneError::RenderSaveFailed, {name.isEmpty() ? path : name, detail});
        return false;
    }
    clearError();
    return true;
}

// Encodes and writes the render on a thread of its own, so a large one
// doesn't stop the window, and finishes once it is on disk.
void Backend::startSaveRender(const QString &path) {
    const QImage image = std::exchange(m_renderImage, QImage());
    const QString name = QFileInfo(path).fileName();
    if (const QString scene = QFileInfo(m_filePath).canonicalFilePath();
        !scene.isEmpty() && QFileInfo(path).canonicalFilePath() == scene) {
        setError(SceneError::RenderOverScene, {fileName()});
        emit finished("render", false);
        return;
    }
    m_savingRender = true;
    emit savingRenderChanged();
    struct Outcome {
        bool encoded = false, written = false;
        QString detail;
    };
    auto outcome = std::make_shared<Outcome>();
    QThread *thread = QThread::create([image, path, outcome] {
        const QByteArray data = pngBytes(image);
        outcome->encoded = !data.isEmpty();
        outcome->written = outcome->encoded && writeFile(path, data, &outcome->detail);
    });
    // As an import does, the app outlives its window until the file is done.
    auto locker = std::make_shared<QEventLoopLocker>();
    connect(thread, &QThread::finished, this, [this, outcome, path, name, locker]() mutable {
        if (!outcome->encoded)
            setError(SceneError::RenderFailed);
        else if (!outcome->written)
            setError(SceneError::RenderSaveFailed, {name.isEmpty() ? path : name, outcome->detail});
        else
            clearError();
        m_savingRender = false;
        emit savingRenderChanged();
        emit finished("render", outcome->written);
        locker.reset();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

// Animation: what the views are told of, the keys, the frame and playback.

// Tells the views of every object whose shown pose, material or visibility
// differs from what they were last told: after a frame changes, and after
// any change to the scene, which may move objects it didn't touch (those a
// keyed parent carries). Only the roles a track drives, a run of rows at a
// time, and never the mesh. With nothing animated before or after, the
// views have heard of every change from changed(), and nothing is done.
void Backend::syncShown() {
    const QVector<SceneObject> &shown = objects();
    if (!m_announcedValid && m_shownIsStored)
        return;
    if (m_announcedValid && m_announcedAll)
        return;
    const QVector<SceneObject> &told = m_announcedValid ? m_announced : m_objects;
    // Rows that came or went were told of as they did; the rest are matched
    // by id, which is quick when nothing moved.
    bool aligned = told.size() == shown.size();
    for (qsizetype row = 0; aligned && row < shown.size(); ++row)
        aligned = told[row].id == shown[row].id;
    QHash<int, int> toldRow;
    if (!aligned)
        for (int row = 0; row < told.size(); ++row)
            toldRow.insert(told[row].id, row);
    QList<int> rows, cut;
    for (int row = 0; row < shown.size(); ++row) {
        const int at = aligned ? row : toldRow.value(shown[row].id, -1);
        if (at >= 0 && !sameShown(told[at], shown[row]))
            rows << row;
        if (at >= 0 && told[at].pieces != shown[row].pieces)
            cut << row;
    }
    // Kept before telling anyone, as what they do on hearing may ask again.
    const QVector<SceneObject> now = shown;
    const bool animatedNow = !m_shownIsStored;
    m_announced = animatedNow ? now : QVector<SceneObject>();
    m_announcedValid = animatedNow;
    m_announcedAll = true;
    if (rows.isEmpty() && cut.isEmpty())
        return;
    bool active = false;
    m_announcing = true;
    // What cuts these moved as the frame did, or they did.
    for (int row : std::as_const(cut)) {
        emit dataChanged(index(row), index(row), {MeshRole});
        active |= row < count() && m_objects[row].id == m_selectedId;
    }
    for (qsizetype i = 0; i < rows.size();) {
        qsizetype j = i;
        while (j + 1 < rows.size() && rows[j + 1] == rows[j] + 1)
            ++j;
        emit dataChanged(index(rows[i]), index(rows[j]), shownRoles);
        for (qsizetype k = i; k <= j; ++k)
            active |= rows[k] < count() && m_objects[rows[k]].id == m_selectedId;
        i = j + 1;
    }
    m_announcing = false;
    if (active)
        emit selectedChanged();
}

// After the model is reset the views read every object afresh, so that is
// what they were last told.
void Backend::resetAnnounced() {
    m_shownValid = false;
    const QVector<SceneObject> &shown = objects();
    m_announcedValid = !m_shownIsStored;
    m_announced = m_announcedValid ? shown : QVector<SceneObject>();
}

bool Backend::animated() const { return known().animated(); }

// Works out the timeline's keys and the active object's channels again,
// telling of them only when the tracks, the selection or the frame moved.
void Backend::updateKeys() {
    if (m_batch)
        return;
    // A drag of what isn't keyed changes no keys.
    if (m_keysSeen && !m_dragIds.isEmpty() && !m_pendingDrag && m_frame == m_seenFrame && m_selected == m_seenSelected
        && m_selectedId == m_seenActive)
        return;
    QVector<QVector<Track>> tracks;
    tracks.reserve(m_objects.size());
    for (const SceneObject &object : std::as_const(m_objects))
        tracks << object.tracks;
    const bool keysMoved = !m_keysSeen || tracks != m_seenTracks || m_selected != m_seenSelected
                        || m_selectedId != m_seenActive;
    if (keysMoved) {
        m_keysSeen = true;
        m_seenTracks = tracks;
        m_seenSelected = m_selected;
        m_seenActive = m_selectedId;
        QVector<int> mine, others;
        for (const SceneObject &object : std::as_const(m_objects))
            (m_selected.contains(object.id) ? mine : others) += ::keyFrames(object.tracks);
        auto tidy = [](QVector<int> frames) {
            std::sort(frames.begin(), frames.end());
            frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
            return frames;
        };
        mine = tidy(mine);
        others = tidy(others);
        others.removeIf([&](int frame) { return std::binary_search(mine.cbegin(), mine.cend(), frame); });
        m_keyFrames = mine;
        m_otherKeyFrames = others;
        emit keysChanged();
    }
    if (!keysMoved && m_frame == m_seenFrame)
        return;
    m_seenFrame = m_frame;
    bool keyed = false;
    QVariantMap channels;
    for (const SceneObject &object : std::as_const(m_objects)) {
        if (!m_selected.contains(object.id))
            continue;
        for (const Track &track : object.tracks)
            keyed |= hasKey(object.tracks, track.channel, m_frame);
        if (object.id != m_selectedId)
            continue;
        for (int c = int(Channel::Position); c <= int(Channel::Visible); ++c) {
            const Channel channel = Channel(c);
            if (!channelFits(channel, object.hasMesh(), object.isLight(), object.isCamera()))
                continue;
            const bool track = trackFor(object.tracks, channel);
            channels.insert(channelName(channel), hasKey(object.tracks, channel, m_frame) ? QStringLiteral("keyed")
                                                  : track                                   ? QStringLiteral("animated")
                                                                                            : QString());
        }
    }
    if (keyed == m_keyedAtFrame && channels == m_channelKeys)
        return;
    m_keyedAtFrame = keyed;
    m_channelKeys = channels;
    emit frameKeysChanged();
}

void Backend::setCurrentFrame(int frame) {
    frame = std::clamp(frame, Timing::minFrame, Timing::maxFrame);
    if (frame == m_frame)
        return;
    showFrame(frame);
    // Moved by hand while playing, playback goes on from here.
    if (m_playing)
        anchorPlayback();
}

// Shows another frame: nothing stored changes, so there is no step and the
// scene is no more or less saved than it was.
void Backend::showFrame(int frame) {
    if (frame == m_frame)
        return;
    // A drag was made at its own frame; it ends there as its own step.
    finishDrag();
    m_frame = frame;
    m_shownValid = false;
    syncShown();
    emit currentFrameChanged();
    updateKeys();
}

void Backend::setTiming(const Timing &timing) {
    const Timing next = clamped(timing);
    if (next == m_timing)
        return;
    finishDrag();
    const Snapshot before = snapshot();
    restoreTiming(next);
    record(before);
}

void Backend::restoreTiming(const Timing &timing) {
    if (timing == m_timing)
        return;
    m_timing = timing;
    if (m_playing)
        anchorPlayback();
    emit timingChanged();
}

void Backend::setFirstFrame(int first) {
    Timing next = m_timing;
    next.first = first;
    setTiming(next);
}

void Backend::setLastFrame(int last) {
    Timing next = m_timing;
    next.last = last;
    setTiming(next);
}

void Backend::setFps(int fps) {
    Timing next = m_timing;
    next.fps = fps;
    setTiming(next);
}

void Backend::setFrameRange(int first, int last) {
    Timing next = m_timing;
    next.first = first;
    next.last = last;
    setTiming(next);
}

void Backend::setLoop(bool loop) {
    if (loop == m_loop)
        return;
    m_loop = loop;
    emit loopChanged();
}

void Backend::setPlaying(bool playing) {
    // Edit mode holds the frame still.
    if (playing && m_editing)
        playing = false;
    if (playing == m_playing)
        return;
    if (playing) {
        finishDrag();
        m_playing = true;
        if (m_frame < m_timing.first || m_frame >= m_timing.last)
            showFrame(m_timing.first);
        anchorPlayback();
        m_playTimer.start();
    } else {
        m_playing = false;
        m_playTimer.stop();
    }
    emit playingChanged();
}

void Backend::setClock(std::function<qint64()> clock) {
    m_clock = std::move(clock);
    if (m_playing)
        anchorPlayback();
}

qint64 Backend::now() const { return m_clock ? m_clock() : m_wallClock.elapsed(); }

void Backend::anchorPlayback() {
    m_playStartTime = now();
    m_playStartFrame = m_frame;
}

// The frame is worked out from the time since playback started, not counted
// a tick at a time, so a slow tick drops frames rather than slowing down.
void Backend::tick() {
    if (!m_playing)
        return;
    const double seconds = double(now() - m_playStartTime) / 1000;
    const double at = frameAtTime(m_timing, timeAtFrame(m_timing, m_playStartFrame) + seconds);
    qint64 frame = qint64(std::floor(at + 1e-9));
    if (frame > m_timing.last) {
        if (!m_loop) {
            showFrame(m_timing.last);
            setPlaying(false);
            return;
        }
        frame = m_timing.first + (frame - m_timing.first) % frameCount(m_timing);
    }
    showFrame(int(std::clamp<qint64>(frame, Timing::minFrame, Timing::maxFrame)));
}

// One change to the tracks of every selected object, as one step: edit()
// changes the stored object and says whether it did.
bool Backend::editSelectedTracks(const std::function<bool(SceneObject &object)> &edit) {
    finishDrag();
    QVector<SceneObject> scene = m_objects;
    QList<int> rows;
    for (int row = 0; row < count(); ++row)
        if (m_selected.contains(scene[row].id) && edit(scene[row]))
            rows << row;
    if (rows.isEmpty())
        return false;
    const Snapshot before = snapshot();
    writeScene(scene, rows);
    record(before);
    return true;
}

bool Backend::insertKey(const QString &channel) {
    QVector<Channel> channels{Channel::Position, Channel::Rotation, Channel::Scale};
    if (!channel.isEmpty()) {
        Channel named;
        if (!channelFromName(channel, &named))
            return false;
        channels = {named};
    }
    return editSelectedTracks([&](SceneObject &object) {
        // The object's own pose is what it shows taken back through its
        // parent's carry, exactly, with no matrices in between.
        const Pose own = ownPose(object, m_frame);
        bool any = false;
        for (Channel c : std::as_const(channels)) {
            if (!channelFits(c, object.hasMesh(), object.isLight(), object.isCamera()))
                continue;
            // A light's or a camera's scale is never used.
            if (channel.isEmpty() && c == Channel::Scale && !object.hasMesh())
                continue;
            QVector3D value = channelValue(own, c);
            // A camera with no focus set keys the one it renders with.
            if (c == Channel::Focus && value.x() < minFocus)
                value.setX(float(autoFocus(objects(), objects()[rowOf(object.id)])));
            any |= setKey(&object.tracks, c, m_frame, value, easeAt(object.tracks, c, m_frame));
        }
        return any;
    });
}

bool Backend::removeKey(const QString &channel) {
    Channel named = Channel::Position;
    if (!channel.isEmpty() && !channelFromName(channel, &named))
        return false;
    return editSelectedTracks([&](SceneObject &object) {
        return channel.isEmpty() ? removeKeysAt(&object.tracks, m_frame) : ::removeKey(&object.tracks, named, m_frame);
    });
}

bool Backend::moveKeys(const QList<int> &frames, int delta) {
    return editSelectedTracks([&](SceneObject &object) { return shiftKeys(&object.tracks, frames, delta, false); });
}

bool Backend::copyKeys(const QList<int> &frames, int delta) {
    return editSelectedTracks([&](SceneObject &object) { return shiftKeys(&object.tracks, frames, delta, true); });
}

bool Backend::deleteKeys(const QList<int> &frames) {
    return editSelectedTracks([&](SceneObject &object) {
        bool any = false;
        for (int frame : frames)
            any |= removeKeysAt(&object.tracks, frame);
        return any;
    });
}

bool Backend::setKeyEase(const QList<int> &frames, const QString &ease) {
    Ease value;
    if (!easeFromName(ease, &value))
        return false;
    return editSelectedTracks([&](SceneObject &object) {
        bool any = false;
        for (int frame : frames)
            any |= setEase(&object.tracks, frame, value);
        return any;
    });
}

QString Backend::keyEase(const QList<int> &frames) const {
    const QSet<int> wanted(frames.cbegin(), frames.cend());
    bool found = false;
    Ease shared = Ease::Smooth;
    for (const SceneObject &object : m_objects) {
        if (!m_selected.contains(object.id))
            continue;
        for (const Track &track : object.tracks)
            for (const Key &key : track.keys) {
                if (!wanted.contains(key.frame))
                    continue;
                if (found && key.ease != shared)
                    return {};
                found = true;
                shared = key.ease;
            }
    }
    return found ? easeName(shared) : QString();
}

bool Backend::nextKey() {
    int best = -1;
    for (const SceneObject &object : std::as_const(m_objects))
        if (m_selected.contains(object.id))
            if (const int frame = nextKeyFrame(object.tracks, m_frame); frame >= 0 && (best < 0 || frame < best))
                best = frame;
    if (best < 0)
        return false;
    setCurrentFrame(best);
    return true;
}

bool Backend::previousKey() {
    int best = -1;
    for (const SceneObject &object : std::as_const(m_objects))
        if (m_selected.contains(object.id))
            if (const int frame = previousKeyFrame(object.tracks, m_frame); frame > best)
                best = frame;
    if (best < 0)
        return false;
    setCurrentFrame(best);
    return true;
}

bool Backend::clearAnimation() {
    finishDrag();
    QVector<SceneObject> scene = m_objects;
    QList<int> rows;
    QSet<int> placed;
    for (int row = 0; row < count(); ++row) {
        SceneObject &object = scene[row];
        if (!m_selected.contains(object.id) || object.tracks.isEmpty())
            continue;
        setPose(&object, ownPose(object, m_frame));
        object.tracks.clear();
        rows << row;
        placed.insert(object.id);
    }
    if (rows.isEmpty())
        return false;
    // The new rest poses carry the descendants, as a rest move does.
    carryDescendants(&scene, m_objects, placed);
    const Snapshot before = snapshot();
    writeScene(scene, rows);
    record(before);
    return true;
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

bool Backend::setMesh(int id, const PolyMesh &mesh) {
    const int row = rowOf(id);
    if (row < 0 || !m_objects[row].hasMesh() || !isValidMesh(mesh) || mesh.faces.isEmpty())
        return false;
    finishDrag();
    const Snapshot before = snapshot();
    m_objects[row].mesh = withoutUnusedVertices(mesh);
    changed(row);
    record(before);
    return true;
}

void Backend::previewShape(const PolyMesh &mesh, const QSet<int> &faces, const QSet<MeshEdge> &edges) {
    const int id = editId(), row = rowOf(id);
    if (row < 0)
        return;
    beginDrag({id});
    m_objects[row].mesh = mesh;
    m_elements = {};
    if (m_elementMode == FaceMode)
        m_elements.faces = faces;
    else if (m_elementMode == EdgeMode)
        m_elements.edges = edges.isEmpty() ? edgesOf(mesh, faces) : edges;
    else
        m_elements.vertices = edges.isEmpty() ? verticesOf(mesh, faces) : verticesOf(edges);
    changed(row);
    updateDirty();
}

bool Backend::cutSelected(const QString &how) {
    BooleanKind kind;
    const int row = rowOf(m_selectedId);
    if (row < 0 || m_editing || m_selected.size() < 2 || !booleanFromName(how, &kind) || !m_objects[row].hasMesh())
        return false;
    finishDrag();
    const int id = m_selectedId;
    QVector<int> others;
    for (const SceneObject &other : std::as_const(m_objects))
        if (other.id != id && m_selected.contains(other.id) && other.hasMesh())
            others << other.id;
    if (others.isEmpty())
        return false;
    if (m_objects[row].modifiers.size() + others.size() > maxModifiers) {
        setError(SceneError::ManyCuts, {m_objects[row].name, QString::number(maxModifiers)});
        return false;
    }
    for (int other : std::as_const(others)) {
        const SceneObject &solid = std::as_const(m_objects)[rowOf(other)];
        if (!canCut(id, other)) {
            setError(SceneError::CutLoop, {solid.name, m_objects[row].name});
            return false;
        }
        if (!isClosedMesh(evaluatedMesh(solid))) {
            setError(SceneError::NotSolid, {solid.name});
            return false;
        }
    }
    if (!isClosedMesh(evaluatedMesh(m_objects[row]))) {
        setError(SceneError::NotSolid, {m_objects[row].name});
        return false;
    }
    clearError();
    const Snapshot before = snapshot();
    const QVector<Snapshot> undone = m_undo;
    for (int other : std::as_const(others)) {
        addBoolean(id, other, how);
        hangOn(other, id);
    }
    m_undo = undone;
    record(before);
    select(id);
    return true;
}

// A hole goes with the wall it is in: what cuts an object is made its child,
// unless it is something's child already, or something of its.
void Backend::hangOn(int id, int parent) {
    if (parentOf(id) < 0 && !descendantsOf({id}).contains(parent))
        setParent({id}, parent);
}

bool Backend::combineSelected(const QString &how) {
    BooleanKind kind;
    const int row = rowOf(m_selectedId);
    if (row < 0 || m_editing || m_selected.size() < 2 || !booleanFromName(how, &kind))
        return false;
    finishDrag();
    const SceneObject object = m_objects[row];
    QVector<SceneObject> others;
    for (const SceneObject &other : std::as_const(m_objects))
        if (other.id != object.id && m_selected.contains(other.id) && other.hasMesh())
            others << other;
    if (!object.hasMesh() || others.isEmpty())
        return false;
    for (const SceneObject &solid : QVector<SceneObject>{object} + others) {
        if (!isClosedMesh(solid.id == object.id ? solid.mesh : evaluatedMesh(solid))) {
            setError(SceneError::NotSolid, {solid.name});
            return false;
        }
    }
    const ShapeResult result = combined(object, others, kind);
    if (!result.ok()) {
        if (result.missed.isEmpty())
            setError(SceneError::NothingLeft, {object.name});
        else
            setError(SceneError::CutMissed, {result.missed, object.name});
        return false;
    }
    clearError();
    // Removing them, and the children they leave to their parents, is part
    // of the one step, so it is made by hand from before both.
    const Snapshot before = snapshot();
    const QVector<Snapshot> undone = m_undo;
    m_objects[row].mesh = withoutUnusedVertices(result.mesh);
    changed(row);
    for (const SceneObject &other : std::as_const(others))
        remove(other.id);
    m_undo = undone;
    record(before);
    select(object.id);
    return true;
}

int Backend::addMesh(const PolyMesh &mesh) {
    if (!isValidMesh(mesh) || mesh.faces.isEmpty())
        return -1;
    finishDrag();
    const Snapshot before = snapshot();
    SceneObject object;
    object.id = m_nextId++;
    object.kind = importedKind;
    object.name = freshName(importedKind);
    object.mesh = withoutUnusedVertices(mesh);
    insert(count(), object);
    emit countChanged();
    record(before);
    select(object.id);
    return object.id;
}

namespace {
// The channel a name names, if the object can have it.
bool fittingChannel(const SceneObject &object, const QString &name, Channel *channel) {
    return channelFromName(name, channel) && channelFits(*channel, object.hasMesh(), object.isLight(), object.isCamera());
}
} // namespace

bool Backend::setKeyAt(int id, const QString &channel, int frame, const QVector3D &value, const QString &ease) {
    const int row = rowOf(id);
    Channel named;
    Ease how = Ease::Smooth;
    if (row < 0 || !fittingChannel(m_objects[row], channel, &named) || (!ease.isEmpty() && !easeFromName(ease, &how)))
        return false;
    finishDrag();
    SceneObject object = m_objects[row];
    if (!::setKey(&object.tracks, named, frame, value, how))
        return false;
    const Snapshot before = snapshot();
    m_objects[row] = object;
    changed(row);
    record(before);
    return true;
}

bool Backend::removeKeyAt(int id, const QString &channel, int frame) {
    const int row = rowOf(id);
    Channel named;
    if (row < 0 || !fittingChannel(m_objects[row], channel, &named))
        return false;
    finishDrag();
    SceneObject object = m_objects[row];
    if (!::removeKey(&object.tracks, named, frame))
        return false;
    const Snapshot before = snapshot();
    m_objects[row] = object;
    changed(row);
    record(before);
    return true;
}

bool Backend::setRestValue(int id, const QString &channel, const QVector3D &value) {
    const int row = rowOf(id);
    Channel named;
    if (row < 0 || !fittingChannel(m_objects[row], channel, &named))
        return false;
    for (int i = 0; i < 3; ++i)
        if (!std::isfinite(value[i]))
            return false;
    // A light's or a camera's scale is never used, and stays as it is.
    if (named == Channel::Scale && !m_objects[row].hasMesh())
        return false;
    finishDrag();
    SceneObject object = m_objects[row];
    Pose pose = restPose(object);
    setChannelValue(&pose, named, value);
    setPose(&object, pose);
    if (object.sameContent(m_objects[row]))
        return false;
    const bool places = named == Channel::Position || named == Channel::Rotation || named == Channel::Scale;
    if (!places || known().childrenOf(id).isEmpty()) {
        const Snapshot before = snapshot();
        putRows({{row, object}});
        record(before);
        return true;
    }
    QVector<SceneObject> scene = m_objects;
    scene[row] = object;
    carryDescendants(&scene, m_objects, {id});
    const Snapshot before = snapshot();
    writeScene(scene, {row});
    record(before);
    return true;
}
