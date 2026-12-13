#pragma once

#include <QAbstractListModel>
#include <QColor>
#include <QImage>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVariantMap>
#include <QVector3D>
#include <QVector>
#include <functional>

#include "lights.h"
#include "meshedit.h"
#include "meshes.h"
#include "modifiers.h"

// How an object's surface looks beyond its colour: how metallic it is and
// how rough, from 0 to 1, how strongly it glows in its own colour, from 0
// up, and how its faces are shaded. The defaults look as objects did before
// there were materials.
struct SurfaceMaterial {
    static constexpr float defaultRoughness = 0.6f;
    // Far brighter than anything needs; a guard against a typo of a few
    // extra digits rather than a limit anyone should meet.
    static constexpr float maxEmission = 1000;
    float metallic = 0;
    float roughness = defaultRoughness;
    float emission = 0;
    Shading shading = Shading::Auto;

    bool isDefault() const { return *this == SurfaceMaterial(); }
    bool operator==(const SurfaceMaterial &other) const {
        return metallic == other.metallic && roughness == other.roughness && emission == other.emission
            && shading == other.shading;
    }
    bool operator!=(const SurfaceMaterial &other) const { return !(*this == other); }
};

// One object in the scene. Rotation is Euler angles in degrees, applied the
// way Qt Quick 3D's Node.eulerRotation and QQuaternion::fromEulerAngles(x, y, z)
// apply them. The scene is Y up, and a primitive at scale 1 is one unit across.
// The object's shape is its own mesh, in its own space, made from the
// primitive its kind names when it is added and edited freely after; the
// kind stays as a record of what it began as. A light or a camera (see
// lights.h) has no mesh; its kind says which it is for good.
struct SceneObject {
    int id = 0;
    QString name;
    QString kind; // One of meshKinds(), importedKind, lightKinds() or cameraKind.
    QVector3D position;
    QVector3D rotation;
    QVector3D scale{1, 1, 1};
    QColor color{"#b8bcc4"};
    PolyMesh mesh;
    // A hidden object isn't drawn or picked in the viewport, but is still
    // saved, listed, and exported.
    bool visible = true;
    SurfaceMaterial material;

    // A light's settings (its colour is `color`), and a camera's. Each kind
    // keeps the others' at their defaults. A hidden light doesn't light the
    // scene; a hidden camera still renders, its gizmo only is hidden.
    float strength = 1;
    float spotAngle = 45;    // A spot's cone, edge to edge, in degrees.
    bool castsShadow = true;
    float fieldOfView = 50;  // Vertical, in degrees.
    // The camera chosen to render from; with none chosen, the first is.
    bool activeCamera = false;
    // The id of the object this one is parented to, or 0 for none (ids
    // start at 1). It is only a link: position, rotation and scale stay the
    // object's own place in the scene, and moving the parent carries it.
    int parent = 0;
    // The modifiers on its mesh, first to last (see modifiers.h); only an
    // object with a mesh has any. `mesh` stays the base that edit mode
    // edits, and evaluatedMesh() is what is drawn, picked and exported.
    QVector<Modifier> modifiers;
    // evaluatedMesh()'s result, kept with the object. Not part of its
    // content: it is checked against the mesh, modifiers and scale on use.
    mutable std::shared_ptr<const EvaluatedMeshCache> evaluated;

    bool hasMesh() const { return !isLightKind(kind) && !isCameraKind(kind); }
    bool isLight() const { return isLightKind(kind); }
    bool isCamera() const { return isCameraKind(kind); }

    // Everything but the id, which belongs to the running app. The parent is
    // an id too, so it compares equal only between objects of one scene.
    bool sameContent(const SceneObject &other) const {
        return parent == other.parent && name == other.name && kind == other.kind && position == other.position && rotation == other.rotation
            && scale == other.scale && color == other.color && mesh == other.mesh && visible == other.visible
            && material == other.material && strength == other.strength && spotAngle == other.spotAngle
            && castsShadow == other.castsShadow && fieldOfView == other.fieldOfView && activeCamera == other.activeCamera
            && modifiers == other.modifiers;
    }
    bool operator==(const SceneObject &other) const { return id == other.id && sameContent(other); }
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
        SaveFailed,      // file, the system's reason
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
        RenderOverScene, // the scene's file name
        ParentLoop,      // file, object number: its parents lead back to it.
        // Modifiers.
        UnknownModifier,  // file, object number, modifier number, type
        BadModifier,      // file, object number, modifier number, field
        TooManyModifiers, // file, object number, the limit
        StagedModifiers,  // file, object number: a light or a camera has modifiers.
    };
    Kind kind = None;
    QStringList args;
};

// Where one object is put by a transform being dragged out.
struct ObjectPlacement {
    int id = -1;
    QVector3D position, rotation, scale;
};

class FilePicker;
struct ObjImport;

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
    // The object whose material the panel shows, like `selected`: the active
    // object when it has a mesh, else the first selected one that has, and
    // empty when the selection holds no mesh (only lights and cameras).
    Q_PROPERTY(QVariantMap selectedMaterial READ selectedMaterial NOTIFY selectedMaterialChanged)
    Q_PROPERTY(QStringList kinds READ kinds CONSTANT)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY undoChanged)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY undoChanged)
    // Whether the scene differs from what was last saved or opened.
    Q_PROPERTY(bool dirty READ dirty NOTIFY dirtyChanged)
    // The scene's file, empty for one never saved, and its name alone.
    Q_PROPERTY(QString filePath READ filePath NOTIFY fileChanged)
    Q_PROPERTY(QString fileName READ fileName NOTIFY fileChanged)
    // What went wrong with the last file action, in the user's language, or
    // empty. The window shows it.
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    // Edit mode: whether the selected object's mesh is being edited, and
    // which elements a click picks, "vertex", "edge" or "face".
    Q_PROPERTY(bool editing READ editing NOTIFY editingChanged)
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
    Q_PROPERTY(int cameraCount READ cameraCount NOTIFY stageChanged)
    Q_PROPERTY(int activeCameraId READ activeCameraId NOTIFY stageChanged)
    Q_PROPERTY(QVariantMap activeCamera READ activeCamera NOTIFY stageChanged)
    // The render's settings, saved with the scene; each change is a step.
    Q_PROPERTY(int renderWidth READ renderWidth NOTIFY renderSettingsChanged)
    Q_PROPERTY(int renderHeight READ renderHeight NOTIFY renderSettingsChanged)
    Q_PROPERTY(QColor renderBackground READ renderBackground NOTIFY renderSettingsChanged)
    Q_PROPERTY(bool renderTransparent READ renderTransparent NOTIFY renderSettingsChanged)
    // Whether a render is being written to its file.
    Q_PROPERTY(bool savingRender READ savingRender NOTIFY savingRenderChanged)

public:
    enum Role { IdRole = Qt::UserRole + 1, NameRole, KindRole, PositionRole, RotationRole, ScaleRole, ColorRole, SelectedRole, MeshRole, ActiveRole, VisibleRole,
                MetallicRole, RoughnessRole, EmissionRole, ShadingRole,
                StrengthRole, SpotAngleRole, CastsShadowRole, FieldOfViewRole, ActiveCameraRole,
                ParentRole, ParentNameRole };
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
    int materialSourceId() const;
    QStringList kinds() const;
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    bool dirty() const { return m_dirty; }
    QString filePath() const { return m_filePath; }
    QString fileName() const;
    QString error() const;
    // The error as stored, for the command line and tests.
    SceneError errorKind() const { return m_error; }
    const QVector<SceneObject> &objects() const { return m_objects; }

    bool editing() const { return m_editing; }
    QString elementMode() const;
    ElementMode elementModeValue() const { return m_elementMode; }
    QVariantMap editCounts() const;
    bool hasElements() const { return !m_elements.isEmpty(); }
    // The object in edit mode, or -1, and its mesh, or null.
    int editId() const { return m_editing ? m_selectedId : -1; }
    const SceneObject *editObject() const;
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

    // Objects. Each call that changes the scene is one undo step. add() names
    // the object after its kind ("Cube", "Cube 2"), selects it, and returns
    // its id, or -1 for a kind that doesn't exist. duplicate() returns the
    // copy's id, selected and nudged aside so it is visible.
    Q_INVOKABLE int add(const QString &kind, const QVector3D &position = {});
    Q_INVOKABLE int duplicate(int id);
    Q_INVOKABLE void remove(int id);
    Q_INVOKABLE void rename(int id, const QString &name);
    Q_INVOKABLE void setColor(int id, const QColor &color);
    // The same for every selected object (or every listed one), each call
    // one undo step for all of them, and none when nothing changes.
    // duplicateSelected() selects the copies, the active object's copy
    // active, and returns their ids.
    Q_INVOKABLE QList<int> duplicateSelected();
    Q_INVOKABLE void removeSelected();
    Q_INVOKABLE void setColors(const QList<int> &ids, const QColor &color);
    // Hiding and showing, each an undo step. What is hidden leaves the
    // selection, so a key can't move what can't be seen; a click in the list
    // can still select it.
    Q_INVOKABLE void setVisible(int id, bool visible);
    Q_INVOKABLE void hideSelected();
    Q_INVOKABLE void showAll();
    // Moving an object carries its descendants with it (see carry()).
    Q_INVOKABLE void setTransform(int id, const QVector3D &position, const QVector3D &rotation, const QVector3D &scale);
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
    Q_INVOKABLE void setMaterial(const QList<int> &ids, const QString &field, double value);
    Q_INVOKABLE void setShading(const QList<int> &ids, const QString &shading);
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
    // type, enabled, axes ([x, y, z]), count, offset and levels, with
    // "evaluatedVertices", "evaluatedFaces", "modifiersCut" (whether a
    // limit cut the result short) and "evaluatedFaceLimit" (that limit,
    // maxEvaluatedFaces).
    Q_INVOKABLE int addModifier(int id, const QString &type);
    Q_INVOKABLE void removeModifier(int id, int index);
    Q_INVOKABLE void setModifierEnabled(int id, int index, bool enabled);
    Q_INVOKABLE void setMirrorAxes(int id, int index, bool x, bool y, bool z);
    Q_INVOKABLE void setMirrorAxis(int id, int index, int axis, bool on);
    Q_INVOKABLE void setArrayCount(int id, int index, int count);
    Q_INVOKABLE void setArrayOffset(int id, int index, const QVector3D &offset);
    Q_INVOKABLE void setSubdivisionLevels(int id, int index, int levels);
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
    Q_INVOKABLE void setEditing(bool editing);
    Q_INVOKABLE void toggleEditing() { setEditing(!m_editing); }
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
    // Extrudes the faces the selection covers, or failing those its edges,
    // and selects the copies at the front. It is left open as a drag, so
    // the move that follows makes one step with it: commitTransform() keeps
    // both, cancelTransform() takes both back. normal is the way the faces
    // face on average in the object's space, zero for edges. False, with
    // nothing done, when there is nothing to extrude.
    bool extrude(QVector3D *normal = nullptr);
    // A changed mesh being dragged out, as previewTransform() for a
    // transform: commitTransform() and cancelTransform() end it the same.
    void previewMesh(int id, const PolyMesh &mesh);

    // Files. Each returns whether it worked and sets `error` when it didn't.
    // save() fails for a scene with no file yet; the window then asks for one
    // with chooseSaveAs().
    Q_INVOKABLE void newScene();
    Q_INVOKABLE bool open(const QString &path);
    Q_INVOKABLE bool save();
    Q_INVOKABLE bool saveAs(const QString &path);
    Q_INVOKABLE bool exportObj(const QString &path);
    // glTF as one binary .glb, and binary STL; see gltfexport.h and
    // stlexport.h. Like exportObj, never over the scene's own file.
    Q_INVOKABLE bool exportGltf(const QString &path);
    Q_INVOKABLE bool exportStl(const QString &path);
    // Adds the objects of a Wavefront OBJ file to the scene, as one undo
    // step, and selects the last; see objimport.h. A file it refuses
    // changes nothing. It reads the file before returning, so the window
    // goes through chooseImportObj(), which reads it on another thread.
    Q_INVOKABLE bool importObj(const QString &path);

    // The same through the desktop's file dialog, which answers later:
    // finished() carries which action it was ("open", "save", "export",
    // "import") and whether it worked; a dialog the user dismissed finishes
    // as not ok with no error. An import finishes once the file is read.
    Q_INVOKABLE void chooseOpen();
    Q_INVOKABLE void chooseSaveAs();
    Q_INVOKABLE void chooseExportObj();
    Q_INVOKABLE void chooseExportGltf();
    Q_INVOKABLE void chooseExportStl();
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
    int cameraCount() const { return m_stage.cameras; }
    // The camera marked active, or else the first in the list, or -1.
    int activeCameraId() const { return m_stage.activeCamera; }
    QVariantMap activeCamera() const { return get(m_stage.activeCamera); }

    // Each sets the setting on every listed object it means something to
    // (strength and shadows on lights, the angle on spots, the field of
    // view on cameras), clamped to its range, as one step, and none when
    // nothing changes. A light's colour is set with setColors().
    Q_INVOKABLE void setStrength(const QList<int> &ids, double strength);
    Q_INVOKABLE void setSpotAngle(const QList<int> &ids, double degrees);
    Q_INVOKABLE void setCastsShadow(const QList<int> &ids, bool casts);
    Q_INVOKABLE void setFieldOfView(const QList<int> &ids, double degrees);
    // Whether there is a camera to look through; with none it says so in
    // `error`.
    Q_INVOKABLE bool lookThroughCamera();
    // Makes a camera the one renders come from, as a step.
    Q_INVOKABLE void setActiveCamera(int id);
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

signals:
    void countChanged();
    void selectionChanged();
    void selectedChanged();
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
    void renderSettingsChanged();
    void savingRenderChanged();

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
    };

    int rowOf(int id) const;
    QVariantMap toMap(const SceneObject &object) const;
    void changed(int row);
    QString freshName(const QString &kind) const;
    QString copyName(const QString &name) const;
    QString uniqueName(const QString &base) const;
    void insert(int row, const SceneObject &object);
    Snapshot snapshot() const;
    void record(const Snapshot &before);
    void finishDrag();
    void beginDrag(const QSet<int> &ids, bool material = false);
    void applyMaterial(const QList<int> &ids, const QString &field, const QVariant &value, bool preview);
    void setNotice(int droppedFaces, const QString &file);
    // What the last parenting key did, for `notice`.
    enum class ParentNotice { None, Parented, Cleared, NeedsTwo, Loop };
    void setParentNotice(ParentNotice kind, int count = 0, const QString &name = {});
    bool wouldLoop(int child, int parent) const;
    bool carry(const QVector<SceneObject> &from, const QVector<ObjectPlacement> &placements);
    void notifyChildren(int id);
    void cancelDrag();
    void setSelection(const QSet<int> &ids, int active);
    void pruneSelection();
    void restore(const Snapshot &target);
    void replaceAll(const QVector<SceneObject> &objects);
    void updateDirty();
    void setEditedMesh(const PolyMesh &mesh, const ElementSelection &elements);
    void checkElements();
    void trimElements();
    void leaveEditIfGone();
    void setFilePath(const QString &path);
    void setError(SceneError::Kind kind, const QStringList &args = {});
    void clearError();
    void choose(const QString &action);
    void chosen(const QUrl &url);
    void canceled();
    void dialogFailed(const QString &detail);
    QString dialogFolder() const;
    using SceneWriter = bool (*)(const QVector<SceneObject> &, const QString &, QString *);
    bool exportWith(const QString &path, SceneWriter write);
    void startImport(const QString &path);
    bool applyImport(const ObjImport &result);
    void addObjects(QVector<SceneObject> objects);
    void updateStage();
    void restoreRender(const RenderSettings &render);
    using ObjectEdit = bool (*)(SceneObject &object, double value);
    void editObjects(const QList<int> &ids, double value, ObjectEdit edit);
    // One object's modifiers changed by edit(), which says whether it did,
    // as one step.
    bool editModifiers(int id, const std::function<bool(SceneObject &)> &edit);
    void startSaveRender(const QString &path);

    QVector<SceneObject> m_objects;
    int m_selectedId = -1;
    QSet<int> m_selected;
    int m_nextId = 1;

    QVector<Snapshot> m_undo;
    QVector<Snapshot> m_redo;
    // The objects being dragged, none when no drag is open, and the scene
    // from before the drag.
    QSet<int> m_dragIds;
    Snapshot m_dragStart;
    // Whether the open drag is a material slider's rather than a transform's.
    bool m_materialDrag = false;

    // The objects as last saved or opened, to tell dirty by content. A
    // mesh shares its data with the saved copy until it changes, so the
    // comparison is quick enough to make on every move of a drag.
    QVector<SceneObject> m_saved;
    bool m_dirty = false;
    QString m_filePath;
    SceneError m_error;

    bool m_editing = false;
    ElementMode m_elementMode = VertexMode;
    ElementSelection m_elements;

    QPointer<FilePicker> m_picker;
    // The choose* action waiting on the dialog, or empty.
    QString m_pendingAction;
    // What an "export" through the dialog writes: "obj", "glb" or "stl".
    QString m_exportFormat = QStringLiteral("obj");
    bool m_importing = false;
    // The notice: faces an import dropped, and the file's name.
    int m_droppedFaces = 0;
    QString m_noticeFile;
    ParentNotice m_parentNotice = ParentNotice::None;
    int m_parentNoticeCount = 0;
    QString m_parentNoticeName;

    // What the lights and cameras add up to, kept so a change notifies once.
    struct Stage {
        int lights = 0;
        int cameras = 0;
        int activeCamera = -1;
        QVariantMap activeCameraMap;
        bool operator==(const Stage &other) const {
            return lights == other.lights && cameras == other.cameras && activeCamera == other.activeCamera
                && activeCameraMap == other.activeCameraMap;
        }
    };
    Stage m_stage;
    RenderSettings m_render;
    RenderSettings m_savedRender;
    // The render waiting on the file dialog, and whether one is being saved.
    QImage m_renderImage;
    bool m_savingRender = false;
};

// The objects that have a mesh, which is all an export writes.
QVector<SceneObject> meshObjects(const QVector<SceneObject> &objects);

// Each object's parent as its row in the list, -1 for none. Ids are the
// running app's, so two lists of the same scene compare their links this way.
QVector<int> parentRows(const QVector<SceneObject> &objects);

// Whether two lists hold the same scene, ids aside and links compared by row.
bool sameScene(const QVector<SceneObject> &a, const QVector<SceneObject> &b);
