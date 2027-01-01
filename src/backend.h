#pragma once

#include <QAbstractListModel>
#include <QByteArrayView>
#include <QColor>
#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QImage>
#include <QJsonObject>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <QQuaternion>
#include <QVector3D>
#include <QVector>
#include <functional>
#include <memory>
#include <vector>

#include "collections.h"
#include "hair.h"
#include "particles.h"
#include "rules.h"
#include "animation.h"
#include "bones.h"
#include "lights.h"
#include "meshedit.h"
#include "materiallayers.h"
#include "materialparts.h"
#include "retime.h"
#include "meshes.h"
#include "modifiers.h"
#include "sceneindex.h"
#include "shadowfit.h"
#include "texture.h"

// Takes a scene's bytes as they are written, a piece at a time, or is false to
// stop, as when a disk is full.
using SceneSink = std::function<bool(QByteArrayView)>;

// One object in the scene. Rotation is Euler angles in degrees, applied the
// way Qt Quick 3D's Node.eulerRotation and QQuaternion::fromEulerAngles(x, y, z)
// apply them. The scene is Y up, and a primitive at scale 1 is one unit across.
// The object's shape is its own mesh, in its own space, made from the
// primitive its kind names when it is added and edited freely after; the
// kind stays as a record of what it began as. A light or a camera (see
// lights.h) has no mesh, nor has a bone (see bones.h); its kind says which it
// is for good.
struct SceneState;
// What a motion was before `ground` put it on the ground, and what that made of it,
// so that it can be done again when the ground has changed, or be undone.
inline constexpr Channel groundedChannels[] = {Channel::Position, Channel::Rotation};
struct GroundMemory {
    QVector<Track> flat, made;
    // Whether it is what the legs carry rather than what stands, and what was put
    // on the ground with it, by lasting ids: of a foot the bodies that went with it,
    // of a body the feet. Two that no body is over have nothing to do with each other.
    bool body = false;
    QVector<QString> with;
    bool isSet() const { return !made.isEmpty(); }
    // As all the keys for its place were.
    void move(const QVector3D &by);
    // Of a copy: it goes with the copies of what its original went with, and with
    // none of the others.
    void goWith(const QVector<QString> &originals, const QHash<QString, QString> &copies);
    bool operator==(const GroundMemory &other) const { return flat == other.flat && made == other.made && body == other.body && with == other.with; }
};

struct SceneObject {
    int id = 0;
    // Its lasting id, kept in the file, where `id` is only the running app's
    // number for it (see sceneindex.h).
    QString key;
    QString name;
    QString kind; // One of meshKinds(), importedKind, lightKinds(), cameraKind or boneKind.
    QVector3D position;
    QVector3D rotation;
    QVector3D scale{1, 1, 1};
    QColor color{"#b8bcc4"};
    PolyMesh mesh;
    // A hidden object isn't drawn or picked in the viewport, but is still
    // saved, listed, and exported.
    bool visible = true;
    SurfaceMaterial material;
    QVector<MaterialPart> parts;

    // A light's settings (its colour is `color`), and a camera's. Each kind
    // keeps the others' at their defaults. A hidden light doesn't light the
    // scene; a hidden camera still renders, its gizmo only is hidden.
    float strength = 1;
    float spotAngle = 45;    // A spot's cone, edge to edge, in degrees.
    LightPanel panel;        // What an area light shines from.
    bool castsShadow = true;
    float fieldOfView = 50;  // Vertical, in degrees.
    // How many scene units a camera without perspective shows from top to
    // bottom, however far off they are; 0 for a camera with perspective. The
    // field of view stays beside it, for when the camera has one again.
    float parallelHeight = 0;
    // A camera's depth of field (see depthoffield.h): the distance along its
    // view that is sharp, 0 for none set, and the lens's width, 0 for off.
    float focus = 0;
    float blur = 0;
    // How far a bone goes along its own Y axis.
    float length = 1;
    // The camera chosen to render from; with none chosen, the first is.
    bool activeCamera = false;
    // The id of the object this one is parented to, or 0 for none (ids
    // start at 1). It is only a link: position, rotation and scale stay the
    // object's own place in the scene, and moving the parent carries it.
    int parent = 0;
    // Which mesh and which material it uses, by lasting id. Objects with the
    // same id share it: `mesh` and `kind`, or `color`, `material` and `parts`, are the
    // same in each, and the Backend keeps them so when one is changed. Empty
    // for what has no mesh.
    QString meshId, materialId;
    // The id of the collection it is in (see collections.h), or empty.
    QString collection;
    // Whether that is hidden, by itself or by one it is in, which hides the
    // object whatever `visible` says. Worked out by withhold(), never saved,
    // and no part of its content; shownScene() makes `visible` of the two.
    bool withheld = false;
    // False for one an export is told to leave out (Backend::exportOnly());
    // no part of its content either.
    bool wanted = true;
    // Whether it is there only to cut or join another, and is no surface to
    // be seen: worked out by settleCuts() (see cuts.h), which also hands an
    // object with booleans the pieces they name. shownScene() hides a tool
    // and says so in `outlined` where it would be seen otherwise, for the
    // window to draw its outline. None of it is content.
    bool tool = false;
    bool outlined = false;
    QVector<ModifierPiece> pieces;
    // Whether its modifiers are left out, as the scene has no room for them, or
    // what its curve, text or blend makes is (see sceneroom.h). No content.
    bool overRoom = false, unmade = false;
    // How much room what is unmade would take, or 0 while that isn't known: it
    // isn't to be made at every change to the scene only to be left out again.
    qint64 lacked = 0;
    // How far each bone of its skin is from rest, in the mesh's own space;
    // none while they are all at rest (see skin.h). No content either.
    QVector<QMatrix4x4> posed;
    bool isExported() const { return hasMesh() && wanted && !tool && !onlyEmits(*this); }
    // Whether the window shows anything of it to take hold of.
    bool inWindow() const { return visible || outlined; }
    // The modifiers on its mesh, first to last (see modifiers.h); only an
    // object with a mesh has any. `mesh` stays the base that edit mode
    // edits, and evaluatedMesh() is what is drawn, picked and exported.
    QVector<Modifier> modifiers;
    // What grows on that (see hair.h), and the scale it does so at: the one
    // at rest where an animation shows another, which is no content, and null
    // where that is `scale`.
    QVector<Hair> hairs;
    QVector3D hairScale;
    // The time it is shown at in seconds, where wind has its hair sway, and how
    // many frames there are in one (see setHairRate()). No content either.
    double hairTime = 0;
    int hairRate = 24;
    // How it stands at rest where an animation shows it otherwise, by which its
    // material varies (see vary.h). No content either.
    bool rested = false;
    QVector3D restRotation, restScale;
    // What it gives off (see particles.h).
    QVector<Particles> particles;
    // The numbers it lends those under it, the formulas that drive it, and the
    // path it follows (see rig.h).
    Rig rig;
    // Its keyframe animation, at most one track per channel, in channel
    // order (see animation.h). The fields above are the rest pose: what a
    // channel without a track shows at every frame. Keys are absolute,
    // world-space values like the rest pose; see shownscene.h for how a
    // frame is shown.
    QVector<Track> tracks;
    GroundMemory ground;
    // Fields of its entry in the file that Omablend doesn't know (a newer
    // version's, another tool's notes, a typo), kept so that saving never
    // drops them; see unknownFields() in scenefile.h.
    QJsonObject extra;
    // evaluatedMesh()'s result, kept with the object. Not part of its
    // content: it is checked against the mesh, modifiers and scale on use.
    mutable std::shared_ptr<const EvaluatedMeshCache> evaluated;
    // What was worked out and found too much for the scene, without the mesh.
    mutable std::shared_ptr<const EvaluatedMeshCache> refused;
    // Only on what is about to be written to a file, never in a scene: the texture
    // coordinates evaluatedMesh() has, corner by corner, in place of the mesh's own
    // (see varyexport.h). Pictures are laid on the finished shape, which no modifier
    // would carry them to.
    std::shared_ptr<const QVector<float>> laid;

    // Whether it has a surface; what hasn't is a light, a camera or a bone,
    // so never take one of them for another by what it isn't.
    bool hasMesh() const { return !isLightKind(kind) && !isCameraKind(kind) && !isBoneKind(kind); }
    bool isLight() const { return isLightKind(kind); }
    bool isCamera() const { return isCameraKind(kind); }
    bool isBone() const { return isBoneKind(kind); }
    // Whether its scale means anything, as it doesn't to a light or a camera.
    bool hasShapes() const { return !mesh.shapes.isEmpty(); }
    bool hasSkin() const {
        return hasMesh() && std::any_of(modifiers.cbegin(), modifiers.cend(), [](const Modifier &one) { return one.enabled && one.type == Modifier::Skin; });
    }
    bool hasScale() const { return !isLight() && !isCamera(); }

    // Everything but the ids, its own and those of what it uses: which objects
    // share is for sameScene() to compare, as only a whole list says. The parent is
    // an id too, so it compares equal only between objects of one scene.
    bool sameContent(const SceneObject &other) const {
        return parent == other.parent && collection == other.collection && name == other.name && kind == other.kind && position == other.position && rotation == other.rotation
            && scale == other.scale && color == other.color && mesh == other.mesh && visible == other.visible
            && material == other.material && parts == other.parts && strength == other.strength && spotAngle == other.spotAngle && panel == other.panel
            && castsShadow == other.castsShadow && fieldOfView == other.fieldOfView && parallelHeight == other.parallelHeight && focus == other.focus
            && blur == other.blur && length == other.length && activeCamera == other.activeCamera
            && modifiers == other.modifiers && hairs == other.hairs && particles == other.particles && tracks == other.tracks && ground == other.ground && rig == other.rig && extra == other.extra;
    }
    bool operator==(const SceneObject &other) const {
        return id == other.id && key == other.key && meshId == other.meshId && materialId == other.materialId && sameContent(other);
    }
};

// The elements picked in edit mode. Only the set for the element mode in use
// is kept; switching modes converts it.
struct ElementSelection {
    QSet<int> vertices;
    QSet<MeshEdge> edges;
    QSet<int> faces;

    bool isEmpty() const { return vertices.isEmpty() && edges.isEmpty() && faces.isEmpty(); }
    bool operator==(const ElementSelection &other) const {
        return vertices == other.vertices && edges == other.edges && faces == other.faces;
    }
};

// What was wrong with the last file action, kept as a kind and its arguments
// rather than a sentence, so Backend::error() builds the sentence in the
// language of whoever reads it, even after a language switch.
struct SceneError {
    enum Kind {
        None,
        NoFile,          // Saving a scene that has no file yet.
        ReadFailed,      // file, the system's reason
        NotJson,         // file, the parser's reason
        NotAScene,       // file
        NewerVersion,    // file
        UnknownKind,     // file, object number, kind
        BadField,        // file, object number, field
        BadMesh,         // file, object number, why, in English
        SaveFailed,      // file, the system's reason
        ChangedOnDisk,   // file: another program changed it since it was read.
        SceneBusy,       // file: another program holds its lock.
        NotSolid,        // object: its surface is open, so it has no inside.
        NothingLeft,     // object: a boolean would leave nothing of it.
        ModifiersStay,   // object, why: its modifiers can't be baked for a boolean.
        CutLoop,         // cutter, object: the one's shape depends on the other's.
        ManyCuts,        // object, the most modifiers it can have.
        ManyMaterials,   // object, the most materials it can have.
        CutMissed,       // cutter, object: the one doesn't reach into the other.
        ImportFormat,    // file: not a format Omablend imports.
        NoAgent,         // Omarchy's agent launcher isn't there.
        ExportFailed,    // file, the system's reason
        ExportOverScene, // file
        NoDialog,
        DialogFailed,    // the system's reason
        ImportTooLarge,  // file, the limit in MB
        ImportNoFaces,   // file
        ImportBadIndex,  // file, line number
        ImportBadVertex, // file, line number
        ImportBusy,
        // Lights, cameras and rendering.
        NoCamera,        // Rendering or looking through a camera with none.
        RenderNeedsGpu,
        RenderFailed,    // Qt Quick 3D gave back no image.
        RenderSaveFailed, // file, the system's reason
        RenderBusy,
        BadRenderSetting, // file, the setting
        BadCollection,    // file, collection number, field
        BadRule,          // file, rule number, field
        RenderOverScene, // the scene's file name
        ParentLoop,      // file, object number: its parents lead back to it.
        // Modifiers.
        UnknownModifier,  // file, object number, modifier number, type
        BadModifier,      // file, object number, modifier number, field
        BadRecipe,        // file, why, in English
        TooManyModifiers, // file, object number, the limit
        StagedModifiers,  // file, object number: a light or a camera has modifiers.
        // Animation.
        BadAnimation,     // file, the field of the scene's "animation"
        UnknownChannel,   // file, object number, track number, channel
        UnfitChannel,     // file, object number, kind, channel
        DuplicateChannel, // file, object number, channel
        BadTrack,         // file, object number, track number, field
        BadKey,           // file, object number, track number, key number, field
        UnknownEase,      // file, object number, track number, key number, ease
        BadCurve,         // file, object number, track number, key number: an ease of its own that isn't four numbers.
        UnsortedKeys,     // file, object number, track number, key number
        TooManyKeys,      // file, object number, track number, the limit
    };
    Kind kind = None;
    QStringList args;
};

// Where one object is put by a transform being dragged out.
struct Curve;
struct Text;

struct ObjectPlacement {
    int id = -1;
    QVector3D position, rotation, scale;
};

class FilePicker;
struct GltfCounts;
struct ObjImport;
class HeldImages;

// The scene: a list model of its objects for QML (`model: backend`), the
// selection, undo, and the file it is saved in. Everything QML shows is a
// role or a property with a NOTIFY signal.
class Backend : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    // The active object's id, or -1: the one the properties and edit mode
    // work on. Several objects can be selected, and the active one is always
    // among them; with nothing selected there is none.
    Q_PROPERTY(int selectedId READ selectedId NOTIFY selectionChanged)
    // Every selected object's id, in list order, and how many there are.
    Q_PROPERTY(QList<int> selectedIds READ selectedIds NOTIFY selectionChanged)
    Q_PROPERTY(int selectedCount READ selectedCount NOTIFY selectionChanged)
    // The active object as a map (id, name, kind, position, rotation, scale,
    // color, visible, parentId (-1 for none), parentName ("" for none),
    // metallic, roughness, emission, shading), empty with
    // nothing selected. It notifies when the selection
    // moves and when the selected object changes.
    Q_PROPERTY(QVariantMap selected READ selected NOTIFY selectedChanged)
    Q_PROPERTY(QVariantMap curve READ curve NOTIFY curveChanged)
    // Why the last formula typed in the window wasn't taken or doesn't work, or empty.
    Q_PROPERTY(QString formulaTrouble READ formulaTrouble NOTIFY formulaTroubleChanged)
    Q_PROPERTY(QVariantMap text READ text NOTIFY curveChanged)
    Q_PROPERTY(QVariantMap blend READ blend NOTIFY curveChanged)
    // The object whose material the panel shows, like `selected`: the active
    // object when it has a mesh, else the first selected one that has, and
    // empty when the selection holds no mesh (only lights and cameras).
    // Which of that object's materials it shows, and what the colour, the
    // material and the texture set by the window change: one's name, or empty
    // for the object's own.
    Q_PROPERTY(QString materialPart READ materialPart WRITE setMaterialPart NOTIFY selectedMaterialChanged)
    Q_PROPERTY(QVariantMap selectedMaterial READ selectedMaterial NOTIFY selectedMaterialChanged)
    Q_PROPERTY(QStringList kinds READ kinds CONSTANT)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY undoChanged)
    // Whether the scene differs from what was last saved or opened.
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    // The scene's file, empty for one never saved, and its name alone.
    Q_PROPERTY(QString filePath READ filePath NOTIFY fileChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY fileChanged)
    // The file was changed by another program while the scene here has work
    // that isn't saved, so neither can replace the other unasked:
    // loadFromDisk() takes the file's, as a step to undo, and keepOverDisk()
    // lets the next save write over it.
    Q_PROPERTY(bool diskConflict READ diskConflict NOTIFY diskConflictChanged)
    // What went wrong with the last file action, in the user's language, or
    // empty. The window shows it.
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    // Edit mode: whether the selected object's mesh is being edited, and
    // which elements a click picks, "vertex", "edge" or "face".
    Q_PROPERTY(bool editing READ editing NOTIFY editingChanged)
    // Sculpting it with brushes, which is edit mode without its elements: all
    // that waits for the one waits for the other. The brushes are SculptTool's.
    Q_PROPERTY(bool sculpting READ sculpting NOTIFY editingChanged)
    // The shape (see shapekeys.h) the strokes go into, or "" for the mesh itself,
    // which is what sculpting begins with.
    Q_PROPERTY(QString sculptShape READ sculptShape WRITE setSculptShape NOTIFY selectedChanged)
    Q_PROPERTY(QString elementMode READ elementMode WRITE setElementMode NOTIFY elementModeChanged)
    // The edited mesh's vertices, edges and faces, and how many of each the
    // selection covers (selectedVertices, selectedEdges, selectedFaces).
    // Empty outside edit mode.
    Q_PROPERTY(QVariantMap editCounts READ editCounts NOTIFY elementsChanged)
    Q_PROPERTY(bool hasElements READ hasElements NOTIFY elementsChanged)
    // Whether an OBJ chosen in the file dialog is still being read.
    Q_PROPERTY(bool importing READ importing NOTIFY importingChanged)
    // Something the last file action did that the user should know of but
    // that isn't an error, in the user's language, or empty: an import that
    // left faces out. It goes with the next change to the scene.
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)

    // Lights and cameras. The kinds the add menu offers after the
    // primitives; how many visible lights there are, and whether the scene
    // is lit by them (sceneLit, see sceneLit()); how many cameras, and the
    // one renders come from, by id (-1 with none) and as a map like
    // `selected`'s.
    Q_PROPERTY(QStringList lightAndCameraKinds READ lightAndCameraKindList CONSTANT)
    Q_PROPERTY(int lightCount READ lightCount NOTIFY stageChanged)
    Q_PROPERTY(bool sceneLit READ sceneLit NOTIFY stageChanged)
    // Whether the studio's key light shines as well (see studiokey.h).
    Q_PROPERTY(bool studioKey READ studioKey NOTIFY stageChanged)
    // How shadows are drawn to suit the scene's size (see shadowfit.h):
    // "scale", "sun", and "lamps" by the light's id as text.
    Q_PROPERTY(QVariantMap shadowFit READ shadowFit NOTIFY shadowFitChanged)
    Q_PROPERTY(bool showsGlass READ showsGlass NOTIFY sceneTouched)
    // Whether a picture leaves some of anything out, so that what is behind shows.
    Q_PROPERTY(bool showsHoles READ showsHoles NOTIFY sceneTouched)
    Q_PROPERTY(int cameraCount READ cameraCount NOTIFY stageChanged)
    Q_PROPERTY(int activeCameraId READ activeCameraId NOTIFY stageChanged)
    Q_PROPERTY(QVariantMap activeCamera READ activeCamera NOTIFY stageChanged)
    // The render's settings, saved with the scene; each change is a step.
    Q_PROPERTY(int renderWidth READ renderWidth NOTIFY renderSettingsChanged)
    Q_PROPERTY(int renderHeight READ renderHeight NOTIFY renderSettingsChanged)
    Q_PROPERTY(QColor renderBackground READ renderBackground NOTIFY renderSettingsChanged)
    Q_PROPERTY(bool renderTransparent READ renderTransparent NOTIFY renderSettingsChanged)
    // How the render's light becomes a picture (see pictureview.h): its
    // "exposure", "view" and "whiteBalance", and for DevelopEffect.qml
    // "plain" (nothing to do), "filmic", and the rows "red", "green" and
    // "blue" of what the light is multiplied by.
    Q_PROPERTY(QVariantMap pictureView READ pictureViewMap NOTIFY renderSettingsChanged)
    // Whether what glows has its halo, in the window and the plain render, and in
    // the traced one. A scene may have said neither (see RenderSettings::halo).
    Q_PROPERTY(bool halo READ halo WRITE setHalo NOTIFY renderSettingsChanged)
    // How much of a frame a render's shutter is open, 0 to 1.
    Q_PROPERTY(double shutter READ shutter NOTIFY renderSettingsChanged)
    // The environment (environment.h) as a map of its fields, the image
    // absolute, for the window.
    Q_PROPERTY(QVariantMap environment READ environmentMap NOTIFY renderSettingsChanged)
    // Whether a render is being written to its file.
    Q_PROPERTY(bool savingRender READ savingRender NOTIFY savingRenderChanged)

    // Keyframe animation (see animation.h and shownscene.h). The frame
    // shown, a whole frame from Timing::minFrame to maxFrame (not held to
    // the range, so a key can be set outside it); it is the view's, never
    // saved and never undone, and goes back to the first frame when a
    // scene is opened or made new. Every role, `selected`, `get()`,
    // `selectedMaterial`, `activeCamera` and objects() show the objects as
    // they are at this frame.
    Q_PROPERTY(int currentFrame READ currentFrame WRITE setCurrentFrame NOTIFY currentFrameChanged)
    // The scene's frame range and speed, saved with it; each change is a
    // step, clamped as clamped() clamps (a last before the first is moved
    // up to it).
    Q_PROPERTY(int firstFrame READ firstFrame WRITE setFirstFrame NOTIFY timingChanged)
    Q_PROPERTY(int lastFrame READ lastFrame WRITE setLastFrame NOTIFY timingChanged)
    Q_PROPERTY(int fps READ fps WRITE setFps NOTIFY timingChanged)
    Q_PROPERTY(QVariantMap change READ change NOTIFY changeNoted)
    Q_PROPERTY(QVariantList rules READ ruleList NOTIFY rulesChecked)
    Q_PROPERTY(int brokenRules READ brokenRules NOTIFY rulesChecked)
    Q_PROPERTY(QVariantList collections READ collectionList NOTIFY collectionsChanged)
    // Playback, the view's too: the frame follows the wall clock at fps,
    // from the frame it started at, and at the last frame goes round to the
    // first with loop or else stops there. Starting outside the range, or
    // on its last frame, starts from the first. It stops for edit mode and
    // for any drag.
    Q_PROPERTY(bool playing READ playing WRITE setPlaying NOTIFY playingChanged)
    Q_PROPERTY(bool loop READ loop WRITE setLoop NOTIFY loopChanged)
    // Whether any object has a key.
    Q_PROPERTY(bool animated READ animated NOTIFY keysChanged)
    // Every frame with a key on a selected object, ascending, and every
    // frame with a key only on objects not selected: the timeline's `keys`
    // and `otherKeys`. keysChanged also goes with any other change to the
    // keys, such as an ease, so a binding that calls keyEase() can name
    // keyFrames to follow it.
    Q_PROPERTY(QList<int> keyFrames READ keyFrames NOTIFY keysChanged)
    Q_PROPERTY(QList<int> otherKeyFrames READ otherKeyFrames NOTIFY keysChanged)
    // Whether a selected object has a key at the current frame.
    Q_PROPERTY(bool keyedAtFrame READ keyedAtFrame NOTIFY frameKeysChanged)
    // The active object's channels, for drawing key marks by its fields: a
    // map from each channel it can have ("position", "rotation", "scale",
    // "color", "metallic", "roughness", "emission", "strength", "fov",
    // "visible", as channelFits() allows) to "keyed" (a key at the current
    // frame), "animated" (a track, no key here) or "" (no track). Empty
    // with nothing selected.
    Q_PROPERTY(QVariantMap channelKeys READ channelKeys NOTIFY frameKeysChanged)

public:
    // A scene changed once and thrown away (the command line's, or the copy a
    // window tries an edit on) needs no undo. A step holds the whole list of
    // objects, so thousands of operations on thousands of objects would take
    // gigabytes for steps nobody can take back.
    void keepNoHistory() { m_keepsHistory = false; }
    // Between these, what is worked out from the whole scene after a change
    // (whether it differs from the file, the timeline's keys, the lights and
    // cameras) waits for the end, so ten thousand changes to ten thousand
    // objects don't each look at them all.
    void beginBatch() { m_batch = true; }
    void endBatch();

    // Finding objects without walking the list: the row of one, or -1; the
    // one with a lasting id, or -1; those with a name; and how many use the
    // same mesh or material as this one, itself included (0 for none).
    int rowOf(int id) const { return known().row(id); }
    int withKey(const QString &key) const { return known().withKey(key); }
    QList<int> named(const QString &name) const { return known().named(name); }
    int meshUsers(int id) const;
    int materialUsers(int id) const;

    enum Role { IdRole = Qt::UserRole + 1, NameRole, KindRole, PositionRole, RotationRole, ScaleRole, ColorRole, SelectedRole, MeshRole, ActiveRole, VisibleRole,
                MetallicRole, RoughnessRole, EmissionRole, TransmissionRole, IorRole, ShadingRole,
                StrengthRole, SpotAngleRole, PanelWidthRole, PanelHeightRole, PanelDiscRole, CastsShadowRole, FieldOfViewRole, ParallelHeightRole, BoneLengthRole, ActiveCameraRole,
                ParentRole, ParentNameRole, TextureRole, PartsRole, OutlinedRole, ClearcoatRole, ClearcoatRoughnessRole, VaryRole };
    enum ElementMode { VertexMode, EdgeMode, FaceMode };

    // Without a picker the choose* actions finish as not ok with an error,
    // so a test can never open a real dialog by accident; the app passes a
    // PortalFilePicker, and tests a fake. The picker isn't taken over.
    explicit Backend(QObject *parent = nullptr);
    explicit Backend(FilePicker *picker, QObject *parent = nullptr);

    // Roles: itemId, itemName, itemKind, itemPosition, itemRotation,
    // itemScale, itemColor, itemSelected (any selected object), itemActive
    // (the active one alone), itemVisible, and itemMesh, the PolyMesh in a
    // QVariant for MeshGeometry; and the material as itemMetallic,
    // itemRoughness, itemEmission, and itemShading ("auto", "flat",
    // "smooth"), as drawn: drawnShading(), so Auto is "smooth" for a mesh
    // its modifiers subdivided, while `selected` keeps the setting as chosen.
    // Prefixed so a delegate's required
    // properties never shadow a Node's own position, rotation, and scale.
    // Lights and cameras add itemStrength, itemSpotAngle, itemCastsShadow,
    // itemFieldOfView, and itemActiveCamera (the camera renders come from).
    // itemParent is the parent's id, -1 for none, and itemParentName its name.
    // itemTexture is the texture as drawn (textureMap()), empty for none.
    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return int(m_objects.size()); }
    int selectedId() const { return m_selectedId; }
    QList<int> selectedIds() const;
    int selectedCount() const { return int(m_selected.size()); }
    bool isSelected(int id) const { return m_selected.contains(id); }
    QVariantMap selected() const;
    QVariantMap selectedMaterial() const;
    QString materialPart() const;
    void setMaterialPart(const QString &name);
    int materialSourceId() const;
    QStringList kinds() const;
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    // How much memory the steps back may keep, in bytes: a large mesh edited
    // for hours would otherwise fill the computer. Past it the oldest steps
    // are let go, but never the newest.
    static qint64 defaultUndoLimit();
    qint64 undoLimit() const { return m_undoLimit; }
    void setUndoLimit(qint64 bytes);
    // What they keep now.
    qint64 undoBytes() const;
    bool dirty() const { return m_dirty; }
    QString filePath() const { return m_filePath; }
    QString fileName() const;
    // The file as it was in an older version of the format, kept by the save
    // just made; empty when there was no need.
    QString keptOld() const { return m_keptOld; }
    QString error() const;
    // The error as stored, for the command line and tests.
    SceneError errorKind() const { return m_error; }
    // The objects as shown at the current frame, a transform being dragged
    // out included: what is drawn, picked and framed. With no keys anywhere
    // it is the stored list itself. Changing the scene or the frame makes
    // it anew, so don't hold on to a reference past either.
    const QVector<SceneObject> &objects() const;
    // The objects as stored: rest poses and tracks, as saved, undone and
    // exported at rest. Without a drag open, what objects() is made from.
    const QVector<SceneObject> &storedObjects() const { return m_objects; }
    // The stored objects as shown at any frame, for renders and exports.
    QVector<SceneObject> shownAt(double frame) const;
    // For a render with motion blur (see lensrender.h): the views are shown the
    // scene as it is given, a moment while the shutter is open, so many seconds
    // after the frame, until endMoments() shows them the frame again. Nothing
    // stored changes, and the frame stays what it is.
    void showMoment(const QVector<SceneObject> &shown, double ahead);
    void endMoments();
    // What the window's renders draw: this scene, or while something may move in it as
    // the shutter is open, a copy of it at this frame, so that the window goes on
    // showing the frame and not its moments. It is here until endRenderScene(it).
    Q_INVOKABLE QObject *renderScene();
    Q_INVOKABLE void endRenderScene(QObject *scene);
    // Pictures a vary is drawn from (see varypictures.h). The window tells the
    // view it is seen in; a render waits for the pictures before it draws.
    Q_PROPERTY(QObject *varyPictures READ varyPictures CONSTANT)
    QObject *varyPictures() const;
    Q_INVOKABLE void noteVaryView(int width, int height, QVector3D eye, QQuaternion rotation, float fov, float parallel);
    // For a picture of that size through the active camera, or with the eye that
    // LookScene.qml is given.
    void prepareVaryPictures(const QSize &picture, const QVariantMap &look = {});
    bool inMoment() const { return m_inMoment; }
    double momentAhead() const { return m_inMoment ? m_momentAhead : 0; }

    bool editing() const { return m_editing; }
    QString elementMode() const;
    // A curve's controls are chosen as vertices are.
    ElementMode elementModeValue() const { return editCurve() ? VertexMode : m_elementMode; }
    QVariantMap editCounts() const;
    bool hasElements() const { return !m_elements.isEmpty(); }
    // The object in edit mode, or -1, and its mesh, or null.
    int editId() const { return m_editing && !m_sculpting ? m_selectedId : -1; }
    bool sculpting() const { return m_sculpting; }
    // The object under the brushes, or -1, as shown and as stored, or null.
    int sculptId() const { return m_sculpting ? m_selectedId : -1; }
    const SceneObject *sculptedObject() const;
    const SceneObject *sculptedStored() const;
    // A stroke is a drag that stores nothing until it ends, as one step. It ends
    // with dragEnded(), which also comes when anything else cuts it short.
    void beginStroke();
    void endStroke(const PolyMesh &mesh);
    // What the brushes work on and what is drawn meanwhile, at every frame: the
    // mesh with all of the shape chosen and nothing of the others. It holds no
    // shapes itself; endStroke() takes it back changed, and puts the change in
    // the shape or in the mesh.
    const PolyMesh &sculptMesh() const;
    QString sculptShape() const;
    void setSculptShape(const QString &name);
    const SceneObject *editObject() const;
    // The curve in edit mode, or null when it is a mesh, or nothing. What is
    // chosen of it are controls (see curve.h), in elements().vertices.
    const Curve *editCurve() const;
    const ElementSelection &elements() const { return m_elements; }
    // What the selection covers, whatever the element mode: the vertices
    // that a move moves, the edges drawn as selected, the faces tinted.
    QSet<int> coveredVertices() const;
    QSet<MeshEdge> coveredEdges() const;
    QSet<int> coveredFaces() const;

    bool importing() const { return m_importing; }
    QString notice() const;
    // Faces the last OBJ import left out because they fold back on
    // themselves; 0 when it left none, or before any import.
    int droppedFaces() const { return m_droppedFaces; }
    // What else the last import couldn't bring in, or the last USD export
    // couldn't take along, a sentence each.
    QStringList leftOut() const { return m_leftOut; }

    // Objects. Each call that changes the scene is one undo step. add() names
    // the object after its kind ("Cube", "Cube 2"), selects it, and returns
    // its id, or -1 for a kind that doesn't exist. duplicate() returns the
    // copy's id, selected and nudged aside so it is visible.
    Q_INVOKABLE int add(const QString &kind, const QVector3D &position = {});
    Q_INVOKABLE int duplicate(int id);
    // A copy that goes on sharing its original's mesh and material: changing
    // either on one changes it on all. Its modifiers are its own.
    int duplicateLinked(int id);
    // Has the objects use the mesh or the material (or both) of another, and
    // gives them back one of their own, the same as it is now. Each is one
    // step, and says whether it changed anything.
    bool link(const QList<int> &ids, int to, bool mesh, bool material);
    bool unlink(const QList<int> &ids, bool mesh, bool material);
    Q_INVOKABLE bool unlinkSelected() { return unlink(selectedIds(), true, true); }
    Q_INVOKABLE void remove(int id);
    Q_INVOKABLE void rename(int id, const QString &name);
    Q_INVOKABLE void setColor(int id, const QColor &color);
    // The same for every selected object (or every listed one), each call
    // one undo step for all of them, and none when nothing changes.
    // duplicateSelected() selects the copies, the active object's copy
    // active, and returns their ids.
    Q_INVOKABLE QList<int> duplicateSelected(bool linked = false);
    Q_INVOKABLE void removeSelected();
    Q_INVOKABLE void setColors(const QList<int> &ids, const QColor &color);
    // Hiding and showing, each an undo step. What is hidden leaves the
    // selection, so a key can't move what can't be seen; a click in the list
    // can still select it.
    Q_INVOKABLE void setVisible(int id, bool visible);
    Q_INVOKABLE void hideSelected();
    Q_INVOKABLE void showAll();
    // Moving an object carries its descendants with it (see carryDescendants()
    // in backend.cpp).
    //
    // With animation, every edit arrives as what is shown at the current
    // frame: the panel's numbers, a drag's placements, a colour, a material
    // value, a strength, a field of view, hiding and showing. A channel the
    // object has a track of takes the edit as a key at the current frame
    // (its ease kept when a key is there already, smooth for a new one),
    // and its rest value stays; a channel with no track takes it as its
    // rest value, as without animation. One edit is one step, with at most
    // one key per channel per object; a drag keys nothing until it is
    // committed, and a cancelled one leaves nothing. Values come back
    // through the parent's carry first (see placeObjects() in backend.cpp),
    // and a turn keyed from a drag is put within half a turn of the track's
    // own value, so a spin of several turns survives a nudge.
    Q_INVOKABLE void setTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale);
    // The same by a person's hand, as a drag is: a bone that a skin follows is
    // posed by a key even where it has none yet, and a foot that reaches for a
    // target takes the target with it.
    Q_INVOKABLE void typeTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale);
    // The same for a turn that was worked out, to look at something or to match
    // a view: a key takes the angles for it that turn the least from the keys on
    // either side, where setTransform() keys what was typed.
    void aim(int id, const QVector3D &position, const QVector3D &rotation);
    // The object as the map `selected` gives, empty for an unknown id.
    Q_INVOKABLE QVariantMap get(int id) const;

    // Parenting. setParent() links every listed object to parent, and
    // clearParent() unlinks them; each is one undo step, and none when
    // nothing changes. Nothing moves: a link only makes moving the parent
    // carry the child. setParent() refuses, changing nothing and returning
    // false, when the parent doesn't exist or any child is the parent itself
    // or one of its ancestors, which would make a loop. The other two are the keys':
    // Ctrl+P parents the other selected objects to the active one, Alt+P
    // clears the selected objects' parents; each says in `notice` what it
    // did, or why it did nothing.
    Q_INVOKABLE bool setParent(const QList<int> &children, int parent);
    Q_INVOKABLE void clearParent(const QList<int> &ids);
    Q_INVOKABLE bool parentSelectedToActive();
    Q_INVOKABLE void clearSelectedParents();
    using QObject::setParent;
    // The object's parent's id, or -1, and every object below it.
    int parentOf(int id) const;
    QSet<int> descendantsOf(const QSet<int> &ids) const;

    // Materials, for every listed object that has a mesh (lights and
    // cameras are passed over), each call one undo step for all of them and
    // none when nothing changes. field is "metallic", "roughness"
    // or "emission"; metallic and roughness are held to 0 to 1 and emission
    // to 0 and up, and anything that isn't a number changes nothing.
    // shading is "auto", "flat" or "smooth".
    // The fields of materiallayers.h go the same way, each number held to its
    // own range, and the colours among them through setMaterialColor().
    // Several materials on one object (see materialparts.h). Has the object's
    // part of this name changed by edit, making it when there is none, and
    // the faces given wear it; with no name the faces wear the object's own
    // again. Each of the three is one undo step, and false when it can't be.
    bool paint(int id, const QString &name, const std::function<void(MaterialPart &)> &edit, const QVector<int> &faces);
    // Its faces wear the object's own, or the recipe's of that name.
    Q_INVOKABLE bool removePart(int id, const QString &name);
    Q_INVOKABLE bool renamePart(int id, const QString &name, const QString &to);
    // One more for the selected object, as it looks itself, chosen and worn by
    // the faces selected in edit mode; and the chosen one worn by those.
    Q_INVOKABLE void addMaterialPart();
    Q_INVOKABLE void paintSelectedFaces();
    Q_INVOKABLE void setMaterial(const QList<int> &ids, const QString &field, double value);
    Q_INVOKABLE void setMaterialColor(const QList<int> &ids, const QString &field, const QColor &color);
    Q_INVOKABLE void setShading(const QList<int> &ids, const QString &shading);
    // Textures (see texture.h), one undo step each and none when nothing
    // changes. setTexture() gives each listed mesh the texture as a file's
    // "texture" field has it, its paths relative to the scene's folder or
    // absolute, or removes it with null; false, changing nothing, for one
    // textureFromJson() refuses. setTextureField() changes one field of each
    // one's texture: "image" (a path or builtin, or "" to remove the
    // texture), "normal" and "roughness" (a path or builtin, "" for none or
    // the builtin's own), "metallic", "occlusion", "emission" and "opacity"
    // (the same), "alpha" and "cutoff" (see texture.h), "size" (scene units a tile, 0 for the image's own)
    // "rotation" (degrees) or "fit" (see texturefit.h); an object with no
    // texture takes one only from a picture. chooseTextureImage() asks for the field's image through the
    // file dialog and sets it on the selected meshes; it finishes as
    // "texture".
    Q_INVOKABLE bool setTexture(const QList<int> &ids, const QVariant &texture);
    // What the material changes by itself over the surface (see vary.h), as the
    // file has it; false and nothing for one MaterialVary::read() refuses.
    bool setVary(const QList<int> &ids, const QJsonValue &value);
    Q_INVOKABLE bool setTextureField(const QList<int> &ids, const QString &field, const QVariant &value);
    Q_INVOKABLE void chooseTextureImage(const QString &field);
    // The folder a scene's relative image paths are read from: its file's,
    // or before it has one the folder set here (the working folder when
    // none is), as `edit --new` sets the new file's.
    QString imageFolder() const;
    void setImageFolder(const QString &folder) { m_imageFolder = folder; }
    // Where the images of imported models are until a save puts them beside
    // the scene (see heldimages.h). A Backend started from another shares its,
    // as what the one imported goes over to the other.
    HeldImages &heldImages() const { return *m_held; }
    // Modifiers (see modifiers.h), on an object with a mesh only. Each call
    // is one undo step, and none when it changes nothing or names no such
    // object or modifier (or one of another type). addModifier() adds one
    // of a type, "mirror", "array" or "subdivision", at the end, and returns
    // its place in the list, or -1 when it can't: a light or a camera, an
    // unknown type, or maxModifiers already. A new mirror mirrors along X; a
    // new array makes two, the second one object-width along the object's
    // own X, so it shows at once; a new subdivision has one level. The
    // setters clamp: an array's count to 1 to maxArrayCount, its offset to
    // ±maxArrayOffset, a subdivision's levels to 1 to maxSubdivisionLevel.
    // applyModifier() bakes
    // the stack up to and including this modifier into the mesh, as
    // evaluatedMesh() would make it, and removes those modifiers (a
    // disabled one among them contributed nothing, and goes too), so what
    // is drawn doesn't change; it refuses a disabled modifier. Baking a
    // subdivision into an object shaded Auto sets it Smooth in the same
    // step, as Auto drew it smooth only while the modifier did the
    // smoothing. The active
    // object's modifiers are in `selected` as "modifiers", each a map of
    // type, enabled, axes ([x, y, z]), count, offset, levels and the rest of
    // Modifier's fields by their names, with
    // "evaluatedVertices", "evaluatedFaces", "modifiersCut" (whether a
    // limit cut the result short) and "evaluatedFaceLimit" (that limit,
    // maxEvaluatedFaces).
    Q_INVOKABLE int addModifier(int id, const QString &type);
    // Booleans: `other` cut out of the object ("difference"), joined into it
    // ("union") or what the two share ("intersection"). canCut() says whether
    // it can be, as it can't when `other` is shaped by the object itself; the
    // cut need not reach, as either can be moved. addBoolean() returns its
    // place, or -1. In `selected` each has "how", "withId", "withName",
    // "keep", "brings" (whether the other's materials come along, which is as
    // usual for what it does until setBooleanBrings() says) and "trouble", what is wrong with it, in the user's language.
    // Applying one takes away what it cut by, unless that is kept or cuts
    // something else, and is refused for one that did nothing.
    Q_INVOKABLE bool canCut(int id, int other) const;
    Q_INVOKABLE int addBoolean(int id, int other, const QString &how);
    Q_INVOKABLE void setBooleanHow(int id, int index, const QString &how);
    Q_INVOKABLE void setBooleanWith(int id, int index, int other);
    Q_INVOKABLE void setBooleanKeep(int id, int index, bool keep);
    Q_INVOKABLE void setBooleanBrings(int id, int index, bool brings);
    void setBooleanWears(int id, int index, Modifier::Wears wears);
    // A recipe worn by the object (see recipe.h), its own number for an
    // input, the object an input is to be (-1 for none), and the node it
    // shows. Each does nothing for an input or a node the recipe hasn't.
    // Has the object follow bones, in place of those it followed. weigh, if
    // given, puts the weights on its mesh in the same step.
    bool setSkin(int id, const std::function<bool(SceneObject &)> &weigh, const QVector<SkinBone> &bones, SkinMethod method);
    Q_INVOKABLE void setSkinMethod(int id, int index, const QString &name);
    // Has the active object follow the other chosen ones that are bones, and
    // all bones under them, with weights found from where they lie.
    Q_INVOKABLE bool skinSelected();
    int addRecipe(int id, const std::shared_ptr<const Recipe> &recipe);
    // Those Omablend comes with, for the menu: each its "key" and "name".
    Q_PROPERTY(QVariantList builtinRecipes READ builtinRecipes CONSTANT)
    QVariantList builtinRecipes() const;
    // Gives the input of the active object's recipe the other object selected.
    Q_INVOKABLE bool useSelectedInRecipe(int index, const QString &input);
    Q_INVOKABLE int addBuiltinRecipe(int id, const QString &name);
    void setRecipe(int id, int index, const std::shared_ptr<const Recipe> &recipe);
    Q_INVOKABLE void setRecipeNumber(int id, int index, const QString &input, double number);
    Q_INVOKABLE bool setRecipeObject(int id, int index, const QString &input, int other);
    Q_INVOKABLE void setRecipeShows(int id, int index, const QString &node);
    // A recipe as a board of nodes, and a change to it: see recipegraph.h. The
    // change is {"do": "field" | "add" | "remove" | "rename" | "result" | "input" |
    // "removeInput", "node", ...}, and what comes back has "trouble", in English as
    // everything about a recipe is, and the "name" of what was changed.
    // recipeStamp is another number whenever the board would be another one, and
    // costs next to nothing, so that dragging the object leaves the board alone.
    Q_INVOKABLE int recipeStamp(int id, int index) const;
    Q_INVOKABLE QVariantMap recipeGraph(int id, int index) const;
    Q_INVOKABLE QVariantMap changeRecipe(int id, int index, const QVariantMap &change);
    Q_PROPERTY(QVariantList recipeNodeKinds READ recipeNodeKinds CONSTANT)
    QVariantList recipeNodeKinds() const;
    // The recipe of this name that an object of the scene wears, or null.
    std::shared_ptr<const Recipe> recipeNamed(const QString &name) const;
    Q_INVOKABLE void removeModifier(int id, int index);
    // Hair (see hair.h), on an object with a mesh only: addHair() gives it one
    // more, as hair starts, and returns its index, or -1 with nothing changed;
    // setHairNumber() sets its "strands", "length", "shades", "otherShare", "gust",
    // "wind", how fast that is, or "windWay", the degrees it goes from X towards Z,
    // clamped; setHairColor() its "color", "tipColor", "otherColor" or "otherTip",
    // where nothing takes any but the first away. The selected object's are in
    // `selected` as "hairs", each with its name, how many strands it has, how
    // long they came out, its wind, and its colours, empty where it has none of its own.
    Q_INVOKABLE int addHair(int id);
    Q_INVOKABLE void removeHair(int id, int index);
    Q_INVOKABLE void setHairNumber(int id, int index, const QString &field, double value);
    Q_INVOKABLE void setHairColor(int id, int index, const QString &field, const QString &value);
    // What an object with a mesh gives off (see particles.h), in the same way:
    // "rate", "count", "life", "speed" and "size", in `selected` as
    // "particles". One out of its bounds changes nothing.
    Q_INVOKABLE int addParticles(int id);
    Q_INVOKABLE void removeParticles(int id, int index);
    Q_INVOKABLE void setParticleNumber(int id, int index, const QString &field, double value);
    Q_INVOKABLE void setModifierEnabled(int id, int index, bool enabled);
    Q_INVOKABLE void setMirrorAxes(int id, int index, bool x, bool y, bool z);
    Q_INVOKABLE void setMirrorAxis(int id, int index, int axis, bool on);
    Q_INVOKABLE void setArrayCount(int id, int index, int count);
    Q_INVOKABLE void setArrayOffset(int id, int index, const QVector3D &offset);
    Q_INVOKABLE void setSubdivisionLevels(int id, int index, int levels);
    // A bevel's "width", "segments" and "angle", which has it go by the angle
    // again, and a solidify's "thickness" and "side", each clamped.
    Q_INVOKABLE void setModifierNumber(int id, int index, const QString &field, double value);
    // A solidify's "rims" and "even".
    Q_INVOKABLE void setSolidifySwitch(int id, int index, const QString &field, bool on);
    // The attribute that says which edges a bevel takes; empty for the angle.
    Q_INVOKABLE void setBevelMarks(int id, int index, const QString &name);
    Q_INVOKABLE bool applyModifier(int id, int index);

    // A material value being dragged out on a slider, shown live with no
    // undo step, any number of times; commitMaterial() makes the whole drag
    // one step, and cancelMaterial() puts every object back as it began.
    // It never joins a transform's drag: one still open becomes its own step.
    Q_INVOKABLE void previewMaterial(const QList<int> &ids, const QString &field, double value);
    Q_INVOKABLE void commitMaterial();
    Q_INVOKABLE void cancelMaterial();

    // A transform being dragged out in the viewport: previewTransform() shows
    // it live without an undo step, any number of times; commitTransform()
    // then makes the whole drag one undo step, and cancelTransform() puts the
    // object back where the drag started.
    Q_INVOKABLE void previewTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale);
    Q_INVOKABLE void commitTransform(int id);
    Q_INVOKABLE void cancelTransform(int id);
    // The same for several objects dragged together: one drag, so one step
    // or none, whichever objects each preview moves. commitTransforms() and
    // cancelTransforms() end whatever drag is open, of one object or many.
    void previewTransforms(const QVector<ObjectPlacement> &placements);
    Q_INVOKABLE void commitTransforms();
    Q_INVOKABLE void cancelTransforms();

    // Selection, which is not part of undo. select() selects one object
    // alone, and select(-1) clears it. The next and previous ones walk the
    // list and wrap around, selecting one alone. toggleSelected() adds an
    // object, making it active, or takes it out. selectObjects() selects
    // several, adding them to the selection with extend; the active object
    // stays active if it is still selected. selectAll() selects every visible
    // object.
    Q_INVOKABLE void select(int id);
    Q_INVOKABLE void selectNext();
    Q_INVOKABLE void selectPrevious();
    Q_INVOKABLE void toggleSelected(int id);
    Q_INVOKABLE void selectObjects(const QList<int> &ids, bool extend = false);
    Q_INVOKABLE void selectAll();

    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();

    // Edit mode, for the active object only, and not a hidden one. Another
    // object becoming active, or its going away, leaves it. The element selection is not an undo step,
    // but a step puts back the selection it was made from.
    // What there is to let fall (see FallDialog.qml): the objects selected as
    // "ids" and "names", every other seen thing with a surface as "others",
    // [{"id", "name"}], and in edit mode the points selected, by number.
    Q_INVOKABLE QVariantMap fallChoices() const;
    Q_INVOKABLE void setEditing(bool editing);
    Q_INVOKABLE void toggleEditing() { setEditing(!m_editing); }
    // From edit mode too, and leaving it goes back to the objects.
    Q_INVOKABLE void setSculpting(bool sculpting);
    Q_INVOKABLE void toggleSculpting() { setSculpting(!m_sculpting); }
    Q_INVOKABLE void setElementMode(const QString &mode);
    // Selects the element numbered index in the element mode's list (the
    // vertices, meshEdges() or the faces): alone, or toggled in or out of
    // the selection. Index -1 alone clears it.
    Q_INVOKABLE void selectElement(int index, bool toggle = false);
    Q_INVOKABLE void selectAllElements();
    Q_INVOKABLE void clearElements();
    void setElements(const ElementSelection &elements);
    // One undo step each; false, and no step, when nothing is selected.
    // Deleting removes what depends on the selection too: the faces on a
    // vertex or an edge. Subdividing cuts the faces the selection covers.
    Q_INVOKABLE bool deleteElements();
    Q_INVOKABLE bool subdivideElements();
    // Marks the edges the selection covers as seams, where unwrap() parts the
    // mesh, or unmarks them when all are marked already.
    Q_INVOKABLE bool toggleSeams();
    // The same for edges that are to be sharp (see smoothing.h).
    Q_INVOKABLE bool toggleSharp();
    // Lays the edited mesh out for its texture (see unwrap.h).
    Q_INVOKABLE bool unwrap();
    // Extrudes the faces the selection covers, or failing those its edges,
    // and selects the copies at the front. It is left open as a drag, so
    // the move that follows makes one step with it: commitTransform() keeps
    // both, cancelTransform() takes both back. normal is the way the faces
    // face on average in the object's space, zero for edges. False, with
    // nothing done, when there is nothing to extrude.
    bool extrude(QVector3D *normal = nullptr);
    // A changed mesh being dragged out, as previewTransform() for a
    // transform: commitTransform() and cancelTransform() end it the same. One
    // put back as it was is still what it was made from, where a changed one
    // is a plain mesh.
    void previewMesh(int id, const PolyMesh &mesh, bool asItWas = false);

    // Files. Each returns whether it worked and sets `error` when it didn't.
    // save() fails for a scene with no file yet; the window then asks for one
    // with chooseSaveAs().
    Q_INVOKABLE void newScene();
    Q_INVOKABLE bool open(const QString &path);
    // save() also refuses when another program changed the file since it was
    // read, setting diskConflict; saveAs() writes over whatever is there, as
    // the one who chose the path was asked. See backendfile.cpp.
    Q_INVOKABLE bool save();
    Q_INVOKABLE bool saveAs(const QString &path);
    // saveAs() for a caller that holds the scene's lock (scenelock.h).
    bool saveLocked(const QString &path);
    // The scene from a file's bytes, as open() reads them, path being where
    // they belong; and the bytes save() would write to a file in folder
    // (image paths absolute when it is empty), with the images in moved, by
    // path, somewhere else than here (see HeldImages::settle()).
    bool openData(const QByteArray &data, const QString &path);
    QByteArray sceneData(const QString &folder, const QHash<QString, QString> &moved = {}) const;
    // The same bytes a piece at a time. False as soon as sink is.
    bool sendScene(const SceneSink &sink, const QString &folder, const QHash<QString, QString> &moved = {}) const;
    // Work brought back after a crash (see recovery.h): opens path, if it is
    // still there, and takes the scene in data over it as one step, not
    // saved. disk is the hash of the file the work was based on, so a save
    // still asks if it has changed since.
    bool recover(const QByteArray &data, const QString &path, const QByteArray &disk);
    QByteArray diskHash() const { return m_diskHash; }
    // Gives the person's Omarchy agent something to do to the scene, which
    // must have a file (see askagent.h).
    Q_INVOKABLE bool askAgent(const QString &request);
    // Whether to follow the file as other programs change it, as the window
    // does: a scene with nothing unsaved loads the change as one step to
    // undo, and one with unsaved work sets diskConflict.
    void setWatching(bool watching);
    bool diskConflict() const { return m_diskConflict; }
    bool changedOnDisk() const;
    Q_INVOKABLE bool loadFromDisk();
    Q_INVOKABLE void keepOverDisk();
    // The file's root fields Omablend doesn't know, kept as objects' are.
    QJsonObject extraFields() const { return m_extra; }
    // For edits made on a copy (see livesession.h): startFrom() makes this
    // Backend that copy, ids and all, and takeFrom() takes a copy's scene
    // back as one step, keeping the selection where it is.
    void startFrom(const Backend &other);
    void takeFrom(const Backend &other, int operations);
    // Makes the scene this one, as one step. Its objects are numbered from 1
    // in their order, and those with an id one here has are taken for it.
    void takeState(const SceneState &state);
    // Begins as this one, whose objects are numbered already, for a Backend
    // that is only made to show it.
    void startWith(const SceneState &state);
    // Where the pictures a scene names are, which isn't part of it: for a copy
    // of the scene made on another thread.
    struct Images {
        QString folder;
        std::shared_ptr<HeldImages> held;
    };
    Images images() const { return {m_imageFolder, m_held}; }
    void startWith(const SceneState &state, const Images &images);
    // The person's own work that was done to a copy, as one undo step; unlike
    // takeState() it isn't told as a change by another.
    void takeWork(const SceneState &state);
    // Another number for every scene opened or made new here.
    int sceneNumber() const { return m_sceneNumber; }
    // What another program did to the scene since the person last worked on
    // it, or empty: {"before": whether the scene shows as it was, "steps",
    // "added", "removed", "changed": how many objects, "settings", "groups",
    // "rules": whether those changed, "file": whether the file was changed
    // rather than the open scene, "frame": the one the boxes are of,
    // "items": the first objects, each {"name", "id", "how", "deeds",
    // "old": {"center", "size"}, "now": {..}}}. Its edits add up until the
    // person dismisses them or makes a change of their own.
    const QVariantMap &change() const { return m_change; }
    // Shows the scene as it was before the change, or after it again, through
    // the same steps as undo and redo; so working on from there is working on
    // from an undone scene.
    Q_INVOKABLE void toggleChange();
    Q_INVOKABLE void dismissChange();
    // Whether a transform or a slider is being dragged out.
    bool dragging() const { return !m_dragIds.isEmpty(); }
    // Has the exports hold only these. What moves them still does.
    void exportOnly(const QSet<int> &ids);
    Q_INVOKABLE bool exportObj(const QString &path);
    // glTF as one binary .glb, and binary STL; see gltfexport.h and
    // stlexport.h. Like exportObj, never over the scene's own file.
    Q_INVOKABLE bool exportGltf(const QString &path) { return exportGltf(path, nullptr); }
    Q_INVOKABLE bool exportStl(const QString &path) { return exportStl(path, 1, nullptr, nullptr); }
    // The command line reports what went into the file as it was written.
    bool exportGltf(const QString &path, GltfCounts *counts);
    bool exportStl(const QString &path, float scale, int *triangles, QVector3D *size);
    // USD, as a .usda, a .usdc or a .usdz by the path's ending; see usdexport.h.
    // leftOut() says what isn't in it.
    Q_INVOKABLE bool exportUsd(const QString &path);
    // Adds the objects of a Wavefront OBJ file to the scene, as one undo
    // step, and selects the last; see objimport.h. A file it refuses
    // changes nothing. It reads the file before returning, so the window
    // goes through chooseImportObj(), which reads it on another thread.
    Q_INVOKABLE bool importModel(const QString &path);

    // The same through the desktop's file dialog, which answers later:
    // finished() carries which action it was ("open", "save", "export",
    // "import") and whether it worked; a dialog the user dismissed finishes
    // as not ok with no error. An import finishes once the file is read.
    Q_INVOKABLE void chooseOpen();
    Q_INVOKABLE void chooseSaveAs();
    Q_INVOKABLE void chooseExportObj();
    Q_INVOKABLE void chooseExportGltf();
    Q_INVOKABLE void chooseExportStl();
    Q_INVOKABLE void chooseExportUsd();
    Q_INVOKABLE void chooseExportUsdc();
    Q_INVOKABLE void chooseExportUsdz();
    Q_INVOKABLE void chooseImportObj();

    // Lights and cameras.
    QStringList lightAndCameraKindList() const { return lightAndCameraKinds(); }
    int lightCount() const { return m_stage.lights; }
    // The scene has a visible light of its own. The viewport's material
    // preview and renders are then lit by the scene's lights; until then
    // they use the built-in studio lighting, so a scene is never black. The
    // solid and wireframe views always use the studio lighting (see
    // Viewport.qml's sceneLights). A hidden light doesn't count.
    bool sceneLit() const { return m_stage.lights > 0; }
    bool studioKey() const { return m_stage.studioKey; }
    QVariantMap shadowFit() const;
    int cameraCount() const { return m_stage.cameras; }
    // Whether anything in the scene is glass, drawn or hidden.
    bool showsGlass() const;
    // What a render sees through which glass (see glassorder.h): "deepest", and
    // "levels" by the object's id as text. clouds are the boxes of what else is
    // soft, as ShownParticles' groups have them, and go by -1, -2 and on.
    Q_INVOKABLE QVariantMap glassOrder(const QVariantList &clouds) const;
    bool showsHoles() const;
    // The light from all around where the render's camera is: "share",
    // "reaches" and "shutIn" (see roomlight.h). Worked out each time it is asked.
    Q_INVOKABLE QVariantMap roomLight() const;
    // The camera marked active, or else the first in the list, or -1.
    // The camera looked through at the frame shown.
    int activeCameraId() const { return m_stage.activeCamera; }
    // Has the scene seen from this camera whatever it says itself, its cuts
    // between cameras too, until it is called with -1. It isn't part of the
    // scene: nothing of it is saved, undone or described.
    void lookFrom(int cameraId);
    QVariantMap activeCamera() const { return get(m_stage.activeCamera); }

    // Each sets the setting on every listed object it means something to
    // (strength and shadows on lights, the angle on spots, the field of
    // view on cameras), clamped to its range, as one step, and none when
    // nothing changes. A light's colour is set with setColors().
    Q_INVOKABLE void setStrength(const QList<int> &ids, double strength);
    Q_INVOKABLE void setSpotAngle(const QList<int> &ids, double degrees);
    // How long bones are; their children stay where they are.
    Q_INVOKABLE void setBoneLength(const QList<int> &ids, double length);
    // A bone that goes on from the tail of this one, and is its child; its id.
    Q_INVOKABLE int addBoneAfter(int id);
    // What area lights shine from (see lightpanel.h).
    Q_INVOKABLE void setPanelWidth(const QList<int> &ids, double width);
    Q_INVOKABLE void setPanelHeight(const QList<int> &ids, double height);
    Q_INVOKABLE void setPanelDisc(const QList<int> &ids, bool disc);
    Q_INVOKABLE void setCastsShadow(const QList<int> &ids, bool casts);
    Q_INVOKABLE void setFieldOfView(const QList<int> &ids, double degrees);
    // How high the picture of a camera without perspective is, in scene
    // units; 0 gives it perspective, and what keys the height has then go.
    Q_INVOKABLE void setParallelHeight(const QList<int> &ids, double height);
    // Takes a camera's perspective, so that it shows as much as before of what
    // is in the middle of its picture, or gives it back.
    Q_INVOKABLE void setParallel(const QList<int> &ids, bool parallel);
    // A camera's depth of field (see depthoffield.h and backendlens.cpp),
    // each keyed like the field of view. A blur turned on with no focus set
    // focuses where autoFocus() does, in the same step. focusOn() focuses
    // the camera on the middle of another object, false when that is
    // behind it or either isn't there.
    Q_INVOKABLE void setFocus(const QList<int> &ids, double distance);
    Q_INVOKABLE void setBlur(const QList<int> &ids, double amount);
    Q_INVOKABLE bool focusOn(int cameraId, int targetId);
    // Whether there is a camera to look through; with none it says so in
    // `error`.
    Q_INVOKABLE bool lookThroughCamera();
    // Makes a camera the one renders come from, as a step; in a scene with cuts
    // between cameras, the one they come from before the first.
    Q_INVOKABLE void setActiveCamera(int id);
    // The same for a person looking at a frame: where the scene cuts between
    // cameras it cuts to this one at the frame shown.
    Q_INVOKABLE void useCamera(int id);
    // Puts the active camera at a place and turning, as a step; with no
    // camera, adds one there and selects it. Returns the camera's id.
    Q_INVOKABLE int placeCamera(const QVector3D &position, const QVector3D &rotation);

    RenderSettings renderSettings() const { return m_render; }
    int renderWidth() const { return m_render.width; }
    int renderHeight() const { return m_render.height; }
    QColor renderBackground() const { return m_render.background; }
    bool renderTransparent() const { return m_render.transparent; }
    // Each a step when it changes something. The size is clamped to
    // RenderSettings' range; an invalid colour is ignored.
    Q_INVOKABLE void setRenderSize(int width, int height);
    Q_INVOKABLE void setRenderBackground(const QColor &color);
    Q_INVOKABLE void setRenderTransparent(bool transparent);
    void setRenderSettings(const RenderSettings &settings);
    QVariantMap pictureViewMap() const;
    // Changes the fields given ("exposure", "view", "whiteBalance"), numbers
    // clamped to their range, as a step.
    Q_INVOKABLE void setPictureView(const QVariantMap &changes);
    bool halo() const { return m_render.drawnHalo(); }
    void setHalo(bool halo);
    double shutter() const { return m_render.shutter; }
    // Clamped to its range, as a step.
    Q_INVOKABLE void setShutter(double share);
    // The colour that the view turns into this one.
    Q_INVOKABLE QColor beforeView(const QColor &color) const { return m_render.view.before(color); }
    // The environment: setEnvironment() changes the fields given (kind,
    // image, strength, rotation, visible, sunHeight), as a step, numbers
    // clamped to their range; an image path is resolved against the
    // scene's folder and a URL is ignored. chooseEnvironmentImage() asks
    // for an image through the file dialog and makes it the environment;
    // finished("environment", ok) follows.
    Environment environment() const { return m_render.environment; }
    QVariantMap environmentMap() const;
    Q_INVOKABLE void setEnvironment(const QVariantMap &changes);
    Q_INVOKABLE void chooseEnvironmentImage();

    // Rendering. The window draws the image (Qt Quick 3D needs the GPU and
    // the window's scene graph); the scene decides whether it may and
    // saves what comes back. startRender() returns whether a render can
    // start, and sets the error saying why not: no camera, then no GPU
    // (gpu is whether the window draws with one), then one still being
    // written. chooseSaveRender() asks where to save an image through the
    // file dialog, as the exports do, and writes it as PNG on another
    // thread; finished("render", ok) follows. A null image is a render
    // that failed. saveRender() writes one at once, never over the scene.
    Q_INVOKABLE bool startRender(bool gpu);
    Q_INVOKABLE void chooseSaveRender(const QVariant &image);
    bool saveRender(const QImage &image, const QString &path);
    bool savingRender() const { return m_savingRender; }
    // Says why a render went wrong, from the window or the command line.
    void setRenderError(SceneError::Kind kind) { setError(kind); }

    // Animation: the frame and the timing (see the properties above).
    int currentFrame() const { return m_frame; }
    void setCurrentFrame(int frame);
    Timing timing() const { return m_timing; }
    void setTiming(const Timing &timing);

    // The promises the scene keeps (see rules.h); a change is one step.
    const Rules &rules() const { return m_rules; }
    void setRules(const Rules &rules);
    // For the window: {key, kind, object, id, with, clear, many, axis, amount, now,
    // must, note, ok, checked}, as they were when the scene was last at rest
    // for a moment; amounts as numbers, `now` what broke one.
    QVariantList ruleList() const { return m_ruleList; }
    int brokenRules() const { return m_brokenRules; }
    // Adds a rule that the object keeps as it now is: its amount or place is
    // what it has. False when there is one just like it.
    Q_INVOKABLE bool keepRule(const QString &kind, int id, int withId = -1, const QString &axis = {});
    Q_INVOKABLE void removeRule(const QString &key);
    Q_INVOKABLE void setRuleMust(const QString &key, bool must);

    // Collections (see collections.h), each named by its lasting id; the
    // empty id is none, the scene itself. Every change is one step.
    const Collections &collections() const { return m_collections; }
    // For the views: {key, name, depth, visible (its own), shown}, each
    // after the one it is in, those in one by name.
    QVariantList collectionList() const;
    // The new one's id, or empty if the parent isn't there.
    Q_INVOKABLE QString addCollection(const QString &name = {}, const QString &parent = {});
    Q_INVOKABLE void renameCollection(const QString &key, const QString &name);
    Q_INVOKABLE void setCollectionVisible(const QString &key, bool visible);
    // Puts one in another; false for one that is in it, or itself.
    Q_INVOKABLE bool moveCollection(const QString &key, const QString &parent);
    // What is in it goes to the one it was in, or with objects, away too.
    Q_INVOKABLE void removeCollection(const QString &key, bool objects = false);
    Q_INVOKABLE void setCollection(const QList<int> &ids, const QString &key);
    Q_INVOKABLE void selectCollection(const QString &key, bool add = false);
    // The objects in it and in those in it, in list order.
    QList<int> collectionObjects(const QString &key) const;
    // Puts the selection in a new one, in the one all of it is in; its id.
    Q_INVOKABLE QString collectSelected(const QString &name = {});
    int firstFrame() const { return m_timing.first; }
    int lastFrame() const { return m_timing.last; }
    int fps() const { return m_timing.fps; }
    void setFirstFrame(int first);
    void setLastFrame(int last);
    void setFps(int fps);
    Q_INVOKABLE void setFrameRange(int first, int last);
    bool playing() const { return m_playing; }
    void setPlaying(bool playing);
    Q_INVOKABLE void togglePlaying() { setPlaying(!m_playing); }
    bool loop() const { return m_loop; }
    void setLoop(bool loop);
    // Playback's clock, in milliseconds from any start, for tests to drive
    // it by hand (with tick()) rather than wait; the app's runs on its own.
    // tick() moves the frame on to where the clock says, as the timer does.
    void setClock(std::function<qint64()> clock);
    void tick();
    bool playTimerActive() const { return m_playTimer.isActive(); }

    bool animated() const;
    QList<int> keyFrames() const { return m_keyFrames; }
    QList<int> otherKeyFrames() const { return m_otherKeyFrames; }
    bool keyedAtFrame() const { return m_keyedAtFrame; }
    QVariantMap channelKeys() const { return m_channelKeys; }

    // Key actions on the selected objects at the current frame. Each is one
    // step and returns whether it changed anything; one that changes nothing
    // makes no step. channel is a channel's name (see channelName()); for
    // insertKey() and removeKey() an empty one means position, rotation and
    // scale (scale only on objects with a mesh) for insertKey(), and every
    // channel for removeKey(). A key takes the value shown, taken back
    // through the parent's carry, so inserting a key moves nothing. A
    // channel the object can't have is passed over.
    Q_INVOKABLE bool insertKey(const QString &channel = {});
    Q_INVOKABLE bool removeKey(const QString &channel = {});
    // On the keys at these frames of the selected objects: move or copy
    // them by delta frames, replacing keys at the targets (all or nothing:
    // a target outside Timing::minFrame..maxFrame changes nothing), delete
    // them, or set their ease (a name of easeNames()).
    Q_INVOKABLE bool moveKeys(const QList<int> &frames, int delta);
    Q_INVOKABLE bool copyKeys(const QList<int> &frames, int delta);
    Q_INVOKABLE bool deleteKeys(const QList<int> &frames);
    // An ease is said as keyEase() says it: a name, or "[0.3, 0, 0.1, 1]".
    Q_INVOKABLE bool setKeyEase(const QList<int> &frames, const QString &ease);
    // A curve being pulled about, as previewTransform() for a transform: shown
    // live, any number of times, then made one step or put back.
    Q_INVOKABLE void previewKeyEase(const QList<int> &frames, const QString &ease);
    Q_INVOKABLE void commitKeyEase();
    Q_INVOKABLE void cancelKeyEase();
    // What an ease looks like: "points" from (0, 0) to (1, 1), the share of the
    // way over the share of the time, and "handles", the four numbers it is
    // shaped from (see curveNear()). Smooth's for "" and for what is no ease.
    Q_INVOKABLE QVariantMap easeCurve(const QString &ease) const;
    // The ease the selected objects' keys at these frames share, or "" when
    // they differ or there are none: the timeline's `ease`. One of a key's own
    // is given by its four numbers, "[0.3, 0, 0.1, 1]".
    Q_INVOKABLE QString keyEase(const QList<int> &frames) const;
    // Jumps to the selected objects' nearest key after or before the
    // current frame; false, staying, when there is none.
    Q_INVOKABLE bool nextKey();
    Q_INVOKABLE bool previousKey();
    // Removes every track of the selected objects. Each keeps the pose it
    // shows at the current frame as its rest pose, so nothing jumps there,
    // and its descendants are carried by the change as a rest move carries
    // them.
    Q_INVOKABLE bool clearAnimation();

    // Changes when things happen, as one step (see retime.h): the keys of these
    // objects, or of every one with nothing given, and then the scene's last
    // frame goes along unless keepLast. False with the problem, changing
    // nothing, when it can't.
    bool retime(const QList<int> &ids, const Retime &how, bool keepLast, RetimeReport *report, RetimeProblem *problem);
    // The same as the timeline asks for it: `what` is "shift", with the frames to
    // put in at `from`, or "stretch", with how many times as long `from` to `to`
    // becomes, carrying on what is after it. {"ok", "text"}, the text saying in
    // the person's language what became of it.
    Q_INVOKABLE QVariantMap retimeKeys(const QString &what, int from, int to, double amount, bool selectedOnly, bool hold);

    // For `omablend edit`, which names objects, frames and values outright
    // rather than through the selection and the frame shown. Each is one
    // step, and none when it changes nothing or can't: an unknown id, a
    // channel the object can't have, a frame out of range, a mesh that
    // isn't whole. addMesh() adds an object of importedKind with this mesh
    // (named "Mesh", selected), returning its id or -1. setKeyAt() sets one
    // key, its value as the file stores it (where it is in the scene before
    // any parent's carry), with this ease (see easeFromJson()), or what easeFor() says when it is empty.
    // removeKeyAt() removes one. setRestValue() sets a channel's rest value
    // whether or not it has a track, the value underneath the keys; a rest
    // move of position, rotation or scale carries the descendants' rest
    // poses as any rest move does.
    int addMesh(const PolyMesh &mesh);
    // Gives an object another shape, as one step, and the parts its faces are
    // numbered by where those are others than it had.
    bool setMesh(int id, const PolyMesh &mesh, const QVector<MaterialPart> *parts = nullptr);
    // Makes the object's mesh from a curve (see curve.h), which it keeps, in one
    // step; false when the curve makes none.
    bool setCurve(int id, const Curve &curve);
    // A curve being dragged out, as previewMesh() for a mesh; one that makes
    // no shape is passed over.
    void previewCurve(int id, const Curve &curve);
    // The active object's curve for the window: its radius, sides, steps,
    // closed, own (a section of its own), points, length and folds, and in edit
    // mode how many points are chosen, and their size, tilt and corner. Empty
    // for anything else.
    QVariantMap curve() const;
    // One step each, and false with none when there is nothing to do. A field
    // is "radius", "sides", "steps" or, for the chosen points, "size" or
    // "tilt".
    Q_INVOKABLE bool setCurveValue(int id, const QString &field, double value);
    Q_INVOKABLE bool toggleCurveClosed();
    // The chosen points into corners, or smooth when all are corners already.
    Q_INVOKABLE bool toggleCurveCorners();
    // Puts a point on the piece after the one numbered, so far along it, or
    // after the last (or before the first, when that is the one chosen) at a
    // place of its own, and chooses it.
    bool splitCurve(int point, float along);
    bool extendCurve(const QVector3D &at);
    // Forgets the curve, so that its mesh can be edited.
    Q_INVOKABLE bool curveToMesh(int id);
    // Makes the object's mesh from a text (see text.h), as setCurve() does.
    bool setText(int id, const Text &text);
    // The active object's text for the window: its fields as the file names
    // them, and fontMissing. Empty for anything else.
    QVariantMap text() const;
    // One field of it, in one step; false for a value it can't have.
    Q_INVOKABLE bool setTextValue(int id, const QString &field, const QVariant &value);
    // Its words while they are typed, as previewTransform() for a transform:
    // commitTransform() and cancelTransform() end it. Words there is nothing
    // to see of leave it as it is.
    Q_INVOKABLE void previewText(int id, const QString &words);
    // Forgets the words, so that its mesh can be edited.
    Q_INVOKABLE bool textToMesh(int id);
    // Gives the object the mesh blendMesh() made (see blend.h), as setCurve() does.
    bool setBlend(int id, const PolyMesh &mesh);
    // The active object's blend for the window: its soft and detail, and its
    // parts, each with its name, soft, cut and hidden. Empty for anything else.
    QVariantMap blend() const;
    // The softness or the detail of all of it, or the softness of the part
    // named, in one step; false for one it makes no mesh with.
    Q_INVOKABLE bool setBlendValue(int id, const QString &part, const QString &field, double value);
    // Forgets the parts, so that its mesh can be edited.
    Q_INVOKABLE bool blendToMesh(int id);
    // Objects from elsewhere, added at the end as one step, the last selected.
    // A parent among them is one's place in the list, from 1; 0 is none.
    // The range and speed of their keys, if given, become the scene's when it
    // has no keys of its own.
    void addObjects(QVector<SceneObject> objects, const Timing *timing = nullptr);
    // What an import will have to say once it is in this scene.
    QStringList leftOutOf(const ObjImport &model) const;
    // Has a formula set one of an object's fields, or nothing any more when it
    // is empty: "position.x", "along", "number.width" for a number of its own, or
    // "modifier.0.steps" for a recipe's. False with formulaTrouble() saying why.
    Q_INVOKABLE bool setFormula(int id, const QString &target, const QString &text);
    Q_INVOKABLE bool setNumber(int id, const QString &name, double value);
    // How much of one of its shapes an object shows (see shapekeys.h): as a step, or
    // as part of a slider's drag, which commitMaterial() ends.
    Q_INVOKABLE bool setShapeWeight(int id, const QString &name, double value);
    Q_INVOKABLE void previewShapeWeight(int id, const QString &name, double value);
    Q_INVOKABLE bool removeShape(int id, const QString &name);
    // The other one selected, where the active one can take its form as a shape, or
    // -1. The ids are an argument so that a binding goes by them.
    Q_INVOKABLE int shapeToTake(const QList<int> &ids) const;
    Q_INVOKABLE bool takeShape();
    // The curve selected along with the active object, which it could follow, or
    // -1. The selection is an argument so that a binding asks again.
    Q_INVOKABLE int pathToFollow(const QList<int> &selection) const;
    Q_INVOKABLE bool followSelected();
    Q_INVOKABLE bool stopFollowing(int id);
    // Has the active object go on facing the other one selected.
    Q_INVOKABLE bool aimSelected();
    Q_INVOKABLE bool stopAiming(int id);
    Q_INVOKABLE bool setAim(int id, const QString &field, const QVariant &value);
    // "gap" or "face" of the follow operation.
    Q_INVOKABLE bool setFollow(int id, const QString &field, const QVariant &value);
    Q_INVOKABLE bool setAlong(int id, double value);
    QString formulaTrouble() const { return m_formulaTrouble; }
    // As `selected` has them.
    QVariantList hairsOf(const SceneObject &object) const;
    QVariantList particlesOf(const SceneObject &object) const;
    // Changes the numbers, formulas or path of these as one step; edit says
    // whether it did. False when nothing changed.
    bool editRigs(const QList<int> &ids, const std::function<bool(SceneObject &)> &edit);
    // Has these aim at nothing, turned as they are seen at the current frame. One whose
    // turn has keys or formulas goes back to those, and a bone to its rest.
    bool stopAims(const QSet<int> &ids);
    // Has a recipe's input follow a formula, until it is given a number; false
    // when it can't be read.
    bool setRecipeFormula(int id, int index, const QString &name, const QString &text);
    // Edit mode: shows the edited object with this shape and selection, as a
    // drag that commitTransform() makes a step of and cancelTransform() puts
    // back, selection too.
    void previewShape(const PolyMesh &mesh, const QSet<int> &faces, const QSet<MeshEdge> &edges);
    // Object mode: cuts the other selected objects out of the active one
    // ("difference"), joins them into it ("union") or keeps what they share
    // ("intersection"); they go, and what they did to it stays, as one step.
    Q_INVOKABLE bool combineSelected(const QString &how);
    // The same with Boolean modifiers: the others stay, as outlines, and the
    // cut follows them. They become the active object's children where they
    // are nobody's, so that they go where it goes.
    Q_INVOKABLE bool cutSelected(const QString &how);
    void hangOn(int id, int parent);
    bool setKeyAt(int id, const QString &channel, int frame, const QVector3D &value, const QJsonValue &ease = QString());
    bool removeKeyAt(int id, const QString &channel, int frame);
    bool setRestValue(int id, const QString &channel, const QVector3D &value);

signals:
    void diskConflictChanged();
    // The scene was changed, saved, or replaced: anything that keeps a copy
    // of it may be out of date.
    void sceneTouched();
    void dragEnded();
    void countChanged();
    void selectionChanged();
    void selectedChanged();
    void formulaTroubleChanged();
    void curveChanged(); // Or the text, or the blend.
    void undoChanged();
    void dirtyChanged();
    void fileChanged();
    void errorChanged();
    void finished(const QString &action, bool ok);
    void editingChanged();
    void elementModeChanged();
    void elementsChanged();
    void importingChanged();
    void selectedMaterialChanged();
    void noticeChanged();
    void stageChanged();
    void shadowFitChanged();
    void renderSettingsChanged();
    void savingRenderChanged();
    void currentFrameChanged();
    void momentChanged();
    void timingChanged();
    void collectionsChanged();
    void changeNoted();
    void rulesChanged();
    void rulesChecked();
    void playingChanged();
    void loopChanged();
    void keysChanged();
    void frameKeysChanged();

private:
    // The scene as an undo step keeps it: the objects, and the selection as a
    // hint for where it lands, since selection itself isn't undone.
    struct Snapshot {
        QVector<SceneObject> objects;
        int selectedId = -1;
        // The edited object, or -1, and its element selection.
        int editId = -1;
        ElementMode elementMode = VertexMode;
        ElementSelection elements;
        QSet<int> selectedIds;
        RenderSettings render;
        Timing timing;
        Collections collections;
        Rules rules;
        // The memory that goes when this step does, near enough, and how much
        // of it could be worked out again: see weigh().
        qint64 bytes = 0, spare = 0;
    };

    const SceneIndex &known() const;
    void tell(int row);
    void tellPlaced(QVector<int> rows);
    // The objects put in their rows, each told of as changed.
    void tellMany(const std::function<void()> &work);
    void removeRowsOf(const QVector<int> &rows);
    void putRows(const QMap<int, SceneObject> &made);
    bool changeLinks(const QMap<int, SceneObject> &made);
    void followLinks(int row);
    int copyOf(int id, bool linked);
    QVariantMap toMap(int row) const;
    const SceneObject *editedStored() const;
    void changed(int row);
    QString freshName(const QString &kind) const;
    QString copyName(const QString &name, QHash<QString, int> *tried = nullptr) const;
    QString uniqueName(const QString &base) const;
    void insert(int row, const SceneObject &object);
    void insert(int row, QVector<SceneObject> objects);
    // The scene as it stands; and the same for an undo step, which is empty
    // where no history is kept.
    Snapshot whole() const;
    Snapshot snapshot() const { return m_keepsHistory ? whole() : Snapshot(); }
    bool m_keepsHistory = true;
    void record(const Snapshot &before);
    // Counts what the step keeps that the scene after it doesn't have as well.
    static void weigh(Snapshot *step, const QVector<SceneObject> &after);
    // Lets the oldest steps go, for as long as there is more than undoLimit().
    void trimUndo();
    // How many steps there have been, with those let go, which tells of a new
    // one where the length of m_undo may not.
    qsizetype stepsMade() const { return m_stepsGone + m_undo.size(); }
    void finishDrag();
    void beginDrag(const QSet<int> &ids, bool material = false, bool pending = false);
    // The material chosen in the panel, and whose it is.
    QString m_part;
    int m_partOf = -1;
    // Whether a change to these objects is one to that material.
    bool changesPart(const QList<int> &ids) const;
    void addPartsTo(QVariantMap *map, const SceneObject &object) const;
    void addMaterialTo(QVariantMap *map, const SurfaceMaterial &material) const;
    void applyMaterial(const QList<int> &ids, const QString &field, const QVariant &value, bool preview);
    bool editMaterials(const QList<int> &ids, const std::function<bool(SurfaceMaterial &)> &edit);
    bool editTextures(const QList<int> &ids, const std::function<bool(SceneTexture &)> &edit);
    void setNotice(int droppedFaces, const QString &file);
    // What the last parenting key did, for `notice`.
    enum class ParentNotice { None, Parented, Cleared, NeedsTwo, Loop };
    void setParentNotice(ParentNotice kind, int count = 0, const QString &name = {});
    // What another program did to the scene, or a file couldn't hold, for
    // `notice`.
    enum class FileNotice { None, Reloaded, EditedLive, LeftOut, NotCarried, KeptOld };
    void setFileNotice(FileNotice kind, int operations = 0);
    void startScene(const QVector<SceneObject> &objects, const RenderSettings &render, const Timing &timing,
                    const Collections &collections, const Rules &rules, const QJsonObject &extra, const QString &path);
    void takeScene(const QVector<SceneObject> &objects, const RenderSettings &render, const Timing &timing,
                   const Collections &collections, const Rules &rules, bool told = true);
    QVector<int> matchingIds(const QVector<SceneObject> &objects);
    void keepIds(QVector<SceneObject> *objects) const;
    bool writeTo(const QString &path, bool overwrite);
    void markSaved();
    void followImages(const QHash<QString, QString> &moved);
    void watchFile();
    void checkDisk();
    void setDiskConflict(bool conflict);
    bool wouldLoop(int child, int parent) const;
    bool writeScene(const QVector<SceneObject> &scene, const QList<int> &firstRows = {});
    // The scene with the aims of these ended, or what is given when none of them aims.
    QVector<SceneObject> withoutAims(const QSet<int> &ids) const;
    // Before those with these ids go, as part of the same step.
    void stopAimsAt(const QSet<int> &gone);
    void place(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale, bool aimed);
    bool setVisibility(const QList<int> &rows, bool visible);
    bool editSelectedTracks(const std::function<bool(SceneObject &object)> &edit);
    void showFrame(int frame);
    // The object in this row as its mesh is made: the stored one, whose mesh is
    // kept, unless the frame has another made.
    const SceneObject &madeAt(int row) const;
    void syncShown();
    void resetAnnounced();
    void updateKeys();
    void restoreTiming(const Timing &timing);
    void restoreCollections(const Collections &collections);
    // Makes a change to the collections one step.
    void setCollections(const Collections &collections);
    void anchorPlayback();
    qint64 now() const;
    void notifyChildren(int id);
    void cancelDrag();
    void setSelection(const QSet<int> &ids, int active);
    void pruneSelection();
    void restore(const Snapshot &target);
    void replaceAll(const QVector<SceneObject> &objects);
    void updateDirty(bool saved = false);
    void setEditedMesh(const PolyMesh &mesh, const ElementSelection &elements);
    // Marks the edges the selection covers in the attribute of this name, or
    // unmarks them when all are marked already.
    bool toggleMarks(const QString &name);
    bool setEditedCurve(const Curve &curve, QSet<int> controls);
    // Gives the object the mesh made from its curve, its text or its blend, in one step.
    bool setMadeMesh(int id, const PolyMesh &mesh);
    // Leaves it the mesh alone, in one step.
    bool forgetSource(int row);
    QSet<int> chosenPoints() const;
    bool deleteCurvePoints();
    bool splitChosenPieces();
    bool extrudeCurve();
    void checkElements();
    void trimElements();
    void leaveEditIfGone();
    void setFilePath(const QString &path);
    // A live read can fail before there are any bytes for openData().
    friend bool openAsShown(Backend *, const QString &, bool *);
    void setError(SceneError::Kind kind, const QStringList &args = {});
    void clearError();
    void choose(const QString &action);
    void chosen(const QUrl &url);
    void canceled();
    void dialogFailed(const QString &detail);
    QString dialogFolder() const;
    bool canExportTo(const QStringList &paths);
    void startImport(const QString &path);
    bool applyImport(const ObjImport &result);
    void updateStage();
    // Says so when the studio's key light goes on or off by a change to
    // anything but the lights, as to what glows.
    void updateStudioKey();
    void settleStage();
    void restoreRender(const RenderSettings &render);
    // Changes the stored object, given what it shows and the current frame,
    // and says whether it did.
    using ObjectEdit = std::function<bool(SceneObject &object, const SceneObject &shown, double value, int frame)>;
    void editObjects(const QList<int> &ids, double value, const ObjectEdit &edit);
    // One object's modifiers changed by edit(), which says whether it did,
    // as one step.
    bool editRecipe(int id, int index, const std::function<bool(Modifier &)> &edit);
    bool editModifiers(int id, const std::function<bool(SceneObject &)> &edit);
    void startSaveRender(const QString &path);

    QVector<SceneObject> m_objects;
    mutable SceneIndex m_index;
    bool m_batch = false;
    int m_batchSteps = 0; // Changes made in it so far.
    // While many objects are changed: see tellMany().
    bool m_many = false, m_materialStale = false;
    // Whether a light or a camera has come or gone: see settleStage().
    bool m_restage = false;
    bool m_stageStale = false;
    int m_lookFrom = -1; // See lookFrom().
    // How many shared the panel's object's mesh and material when it last heard.
    QPair<int, int> m_sharedSeen;
    int m_selectedId = -1;
    QSet<int> m_selected;
    int m_nextId = 1;

    QVector<Snapshot> m_undo;
    QVector<Snapshot> m_redo;
    qsizetype m_stepsGone = 0;
    qint64 m_undoLimit = defaultUndoLimit();
    // The objects being dragged, none when no drag is open, and the scene
    // from before the drag.
    QSet<int> m_dragIds;
    Snapshot m_dragStart;
    // Whether the open drag is a material slider's rather than a transform's.
    bool m_materialDrag = false;
    // In an animated scene a transform's or a material's drag is kept here,
    // the whole scene as committing it would store it, and shown from here,
    // so it keys nothing in the stored scene until it is committed.
    bool m_pendingDrag = false;
    QVector<SceneObject> m_pending;

    // The objects as last saved or opened, to tell dirty by content. A
    // mesh shares its data with the saved copy until it changes, so the
    // comparison is quick enough to make on every move of a drag.
    QVector<SceneObject> m_saved;
    bool m_dirty = false;
    QString m_filePath;
    // The file's bytes as last read or written, by hash: anything else there
    // is another program's work.
    QByteArray m_diskHash;
    // The version of the format the file is in, and where the last save kept
    // the file from before it, if it did.
    int m_diskVersion = 0;
    QString m_keptOld;
    bool m_diskConflict = false;
    bool m_diskWaiting = false;
    bool m_watching = false;
    QFileSystemWatcher m_watcher;
    QTimer m_diskTimer;
    QJsonObject m_extra;
    SceneError m_error;

    bool m_editing = false;
    bool m_sculpting = false;
    QString m_sculptShape;
    // What sculptMesh() was made from, by which shape, and what it came to.
    mutable PolyMesh m_sculptFrom, m_sculptMesh;
    mutable QString m_sculptMade;
    ElementMode m_elementMode = VertexMode;
    ElementSelection m_elements;

    QPointer<FilePicker> m_picker;
    class VaryPictureStore *m_varyPictures = nullptr;
    // The last view the window asked pictures for. A render sets its own.
    std::shared_ptr<struct VaryView> m_varyView;
    // The choose* action waiting on the dialog, or empty.
    QString m_pendingAction;
    // The texture field chooseTextureImage() asks for, and the meshes then
    // selected.
    QString m_textureField;
    QString m_imageFolder;
    int m_sceneNumber = 0;
    std::shared_ptr<HeldImages> m_held;
    QList<int> m_textureIds;
    // What an "export" through the dialog writes: "obj", "glb", "stl",
    // "usda", "usdc" or "usdz".
    QString m_exportFormat = QStringLiteral("obj");
    bool m_importing = false;
    // The notice: faces an import dropped, and the file's name.
    int m_droppedFaces = 0;
    QStringList m_leftOut;
    QString m_noticeFile;
    // The objects there is no room for, by name, for `notice` when it has nothing newer to say.
    QStringList m_roomless;
    ParentNotice m_parentNotice = ParentNotice::None;
    int m_parentNoticeCount = 0;
    FileNotice m_fileNotice = FileNotice::None;
    int m_fileNoticeCount = 0;
    QString m_parentNoticeName;

    // What the lights and cameras add up to, kept so a change notifies once.
    struct Stage {
        int lights = 0;
        bool studioKey = true;
        int cameras = 0;
        int activeCamera = -1;
        QVariantMap activeCameraMap;
        bool operator==(const Stage &other) const {
            return lights == other.lights && studioKey == other.studioKey && cameras == other.cameras && activeCamera == other.activeCamera
                && activeCameraMap == other.activeCameraMap;
        }
    };
    Stage m_stage;
    // Worked out when asked for, after a change that can change it.
    mutable MeshBoxes m_meshBoxes;
    mutable QVariantMap m_shadowFit;
    mutable bool m_shadowFitValid = false;
    // Whether everyone has been told of the last change that can change it.
    bool m_shadowFitTold = true;
    RenderSettings m_render;
    RenderSettings m_savedRender;
    // The render waiting on the file dialog, and whether one is being saved.
    QImage m_renderImage;
    bool m_savingRender = false;

    Timing m_timing;
    Timing m_savedTiming;
    Collections m_collections;
    Collections m_savedCollections;
    Rules m_rules, m_savedRules;
    // The change's first and last places among the steps to undo, and how
    // the window is told of it.
    void noteChange(qsizetype from);
    void followChange();
    QVariantMap m_change;
    qsizetype m_changeFrom = -1, m_changeTo = -1;
    bool m_togglingChange = false;
    void checkRulesNow();
    void takeRuleStates(QVariantList list, const QVector<RuleState> &states);
    bool m_checkingRules = false;
    QTimer m_ruleTimer;
    QVariantList m_ruleList;
    int m_brokenRules = 0;
    // What is cut by, or joined with, another object (see cuts.h).
    void settleCuts();
    void tellRoomless();
    // The mesh, and the parts it is numbered by, given to the object in the
    // row and those that share either.
    void putJoined(int row, const PolyMesh &mesh, const QVector<MaterialPart> &parts);
    void settleRigs();
    bool applyRigOp(int id, const QJsonObject &op);
    void addRigTo(QVariantMap *map, int row) const;
    QString m_formulaTrouble;
    void forgetLostCuts();
    bool bakeModifier(int id, int index);
    void addRecipeTo(QVariantMap *map, const Modifier &modifier, const QString &said) const;
    QString troubleOf(ModifierTrouble trouble, const QString &with) const;
    bool m_anyCuts = false;
    void cutAside();
    void tellCut(const QVector<int> &rows);
    // How long the last took, in milliseconds, and how long is too long for
    // a step of a drag.
    static constexpr qint64 slowCut = 20;
    qint64 m_cutTook = 0;
    bool m_cutting = false, m_cutAgain = false;
    int m_cutRound = 0;
    QThreadPool m_cutPool;
    // Whether any object may be hidden by its collection.
    bool m_anyWithheld = false;
    int m_frame = 1;
    bool m_playing = false;
    bool m_loop = true;
    QTimer m_playTimer;
    QElapsedTimer m_wallClock;
    std::function<qint64()> m_clock;
    // Where playback last started, or was moved: the clock then and the frame.
    qint64 m_playStartTime = 0;
    int m_playStartFrame = 1;

    // objects(): the shown objects, made when first asked for after a
    // change; with no keys anywhere the stored list stands for them.
    mutable QVector<SceneObject> m_shown;
    mutable bool m_shownValid = false;
    mutable bool m_shownIsStored = true;
    std::vector<std::unique_ptr<Backend>> m_renderCopies;
    bool m_inMoment = false;
    double m_momentAhead = 0;
    QVector<SceneObject> m_shownAtFrame; // While moments are shown.
    // The shown objects as the views were last told of them, to tell them
    // only of what a frame or a key changes; unused (the stored list stands
    // for them) while nothing is animated. m_announcing is set while
    // telling, which changes no content.
    QVector<SceneObject> m_announced;
    bool m_announcedValid = false;
    bool m_announcing = false;
    // Whether the shown objects are just those last told of.
    mutable bool m_announcedAll = false;
    // See recipeStamp().
    mutable std::shared_ptr<const Recipe> m_stamped;
    mutable QString m_stampedShows;
    mutable int m_stamp = 0;

    // The keys as last told of, to notify only on a change.
    QVector<QVector<Track>> m_seenTracks;
    QSet<int> m_seenSelected;
    int m_seenActive = -1;
    int m_seenFrame = -1;
    bool m_keysSeen = false;
    QList<int> m_keyFrames;
    QList<int> m_otherKeyFrames;
    bool m_keyedAtFrame = false;
    QVariantMap m_channelKeys;
};

// The objects that have a mesh, which is all an export writes.
QVector<SceneObject> meshObjects(const QVector<SceneObject> &objects);

// Each object's parent as its row in the list, -1 for none. Ids are the
// running app's, so two lists of the same scene compare their links this way.
QVector<int> parentRows(const QVector<SceneObject> &objects);

// Whether two lists hold the same scene, ids aside and links compared by row.
bool sameScene(const QVector<SceneObject> &a, const QVector<SceneObject> &b);
